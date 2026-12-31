#include "fiber_manager.h"
#include "fiber_state.h"
#include "memory.h"
#include "abi_bridge.h"
#include "hle_stubs.h"
#include "host_context.h"
#include "guest_callback_state.h"
#include "runtime_log.h"

extern "C" void OSExitThread_HLE_801aa0f0(CpuContext* ctx);
extern "C" int32_t OS__RestoreInterrupts_801a65d4(int32_t level);
void OS_HLE_RestoreInterruptMirror(bool enabled) noexcept;

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>

namespace Fiber {

std::mutex GuestFiberManager::s_mutex;
std::unordered_map<uint32_t, GuestFiber> GuestFiberManager::s_fibers;
std::unordered_map<uint32_t, uint64_t> GuestFiberManager::s_threadGenerations;
uint64_t GuestFiberManager::s_nextThreadGeneration = 1;
std::vector<void*> GuestFiberManager::s_fibersPendingDelete;
void* GuestFiberManager::s_schedulerFiber = nullptr;
void* GuestFiberManager::s_besideFiber = nullptr;
uint32_t GuestFiberManager::s_currentGuestThread = 0;
bool GuestFiberManager::s_initialized = false;
uint64_t GuestFiberManager::s_threadChanges = 0;

namespace {
constexpr size_t kHostStackSize = 1024 * 1024;  // of a guest thread, see CreateGuestFiber

void SwitchKeepingAmbientContext(void* target) {
    CpuContext* const ambient = TryGetCpuContext();
    const uint32_t fpControl = MkwGetHostFpControl();
    const bool nandDraining = GuestCallbacks::nandDraining;
    HostContext::Switch(target);
    GuestCallbacks::nandDraining = nandDraining;
    g_currentCpuContext = ambient;
    if (ambient) {
        MkwApplyHostNiMode(ambient->fpscr);
    } else {
        MkwRestoreHostMxcsr(fpControl);
    }
}
} // namespace

void GuestFiberManager::PurgePendingFibers() {
    std::vector<void*> toDelete;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        toDelete.swap(s_fibersPendingDelete);
    }
    std::vector<void*> stillRunning;
    for (void* f : toDelete) {
        if (f && HostContext::IsCurrent(f)) {
            stillRunning.push_back(f);
        } else if (f) {
            HostContext::Destroy(f);
        }
    }
    if (!stillRunning.empty()) {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_fibersPendingDelete.insert(s_fibersPendingDelete.end(), stillRunning.begin(), stillRunning.end());
    }
}

// Global VI retrace counter
std::atomic<uint32_t> g_viRetracePendingCount{0};

// =============================================================================
// Guest OS memory layout constants
// =============================================================================
namespace {
constexpr uint32_t kOSCurrentContextAddr = 0x800000d4u;
constexpr uint32_t kOSRunningContextAddr = 0x800000e4u;  // OSGetCurrentThread reads this
const uint32_t kThreadQueueArrayAddr = MKW_GADDR(803477b0);
const uint32_t kSchedulerPendingFlagAddr = MKW_GADDR(80386920);
const uint32_t kSchedulerReschedCounterAddr = MKW_GADDR(8038691c);
const uint32_t kSchedulerIdleFlagAddr = MKW_GADDR(80386918);

// OSThread structure offsets
constexpr uint32_t kThreadStateOffset = 0x2C8u;
constexpr uint32_t kThreadAttrOffset = 0x2CAu;
constexpr uint32_t kThreadSuspendOffset = 0x2CCu;
constexpr uint32_t kThreadPriorityOffset = 0x2D0u;
constexpr uint32_t kThreadExitValueOffset = 0x2D8u;
constexpr uint32_t kThreadNextOffset = 0x2E0u;
constexpr uint32_t kThreadPrevOffset = 0x2E4u;
constexpr uint32_t kThreadQueueOffset = 0x2DCu;
constexpr uint32_t kThreadJoinQueueOffset = 0x2E8u;

// OSContext offsets (for saving/loading fiber context)
constexpr uint32_t kCtxGprOffset = 0x00u;
constexpr uint32_t kCtxCrOffset = 0x80u;
constexpr uint32_t kCtxLrOffset = 0x84u;
constexpr uint32_t kCtxCtrOffset = 0x88u;
constexpr uint32_t kCtxXerOffset = 0x8Cu;
constexpr uint32_t kCtxSrr0Offset = 0x198u;
constexpr uint32_t kCtxSrr1Offset = 0x19Cu;
constexpr uint32_t kCtxGqrOffset = 0x1A8u;

void ClearPendingMaskForEmptyGuestQueue(uint32_t queueEntry)
{
    if (queueEntry < kThreadQueueArrayAddr ||
        ((queueEntry - kThreadQueueArrayAddr) % 8u) != 0) {
        return;
    }

    const uint32_t priority = (queueEntry - kThreadQueueArrayAddr) / 8u;
    if (priority >= 32 || Memory::Read32(queueEntry) != 0) {
        return;
    }

    const uint32_t pending = Memory::Read32(kSchedulerPendingFlagAddr);
    Memory::Write32(kSchedulerPendingFlagAddr, pending & ~(1u << (31u - priority)));
}

void RemoveGuestThreadFromQueue(uint32_t threadPtr)
{
    const uint32_t queuePtr = Memory::Read32(threadPtr + kThreadQueueOffset);
    if (queuePtr == 0) {
        return;
    }

    const uint32_t next = Memory::Read32(threadPtr + kThreadNextOffset);
    const uint32_t prev = Memory::Read32(threadPtr + kThreadPrevOffset);

    if (next != 0) {
        Memory::Write32(next + kThreadPrevOffset, prev);
    } else {
        Memory::Write32(queuePtr + 4u, prev);
    }

    if (prev != 0) {
        Memory::Write32(prev + kThreadNextOffset, next);
    } else {
        Memory::Write32(queuePtr, next);
    }

    Memory::Write32(threadPtr + kThreadQueueOffset, 0);
    Memory::Write32(threadPtr + kThreadNextOffset, 0);
    Memory::Write32(threadPtr + kThreadPrevOffset, 0);
    ClearPendingMaskForEmptyGuestQueue(queuePtr);
}

void WakeGuestThreadsOnQueueNoSwitch(uint32_t queueAddr)
{
    constexpr int kMaxWake = 256;

    for (int woke = 0; woke < kMaxWake; ++woke) {
        const uint32_t thread = Memory::Read32(queueAddr);
        if (thread == 0) {
            return;
        }

        const uint32_t next = Memory::Read32(thread + kThreadNextOffset);
        if (next == 0) {
            Memory::Write32(queueAddr + 4u, 0);
        } else {
            Memory::Write32(next + kThreadPrevOffset, 0);
        }
        Memory::Write32(queueAddr, next);
        Memory::Write32(thread + kThreadNextOffset, 0);
        Memory::Write32(thread + kThreadPrevOffset, 0);

        const uint16_t state = Memory::Read16(thread + kThreadStateOffset);
        if (state == 0 || state == 8) {
            Memory::Write32(thread + kThreadQueueOffset, 0);
            continue;
        }

        Memory::Write16(thread + kThreadStateOffset, 1);
        const int32_t suspend = static_cast<int32_t>(Memory::Read32(thread + kThreadSuspendOffset));
        if (suspend >= 1) {
            Memory::Write32(thread + kThreadQueueOffset, 0);
            continue;
        }

        int32_t priority = static_cast<int32_t>(Memory::Read32(thread + kThreadPriorityOffset));
        priority = std::clamp(priority, 0, 31);

        const uint32_t runQueue = kThreadQueueArrayAddr + static_cast<uint32_t>(priority) * 8u;
        const uint32_t tail = Memory::Read32(runQueue + 4u);
        if (tail == 0) {
            Memory::Write32(runQueue, thread);
        } else {
            Memory::Write32(tail + kThreadNextOffset, thread);
        }
        Memory::Write32(thread + kThreadPrevOffset, tail);
        Memory::Write32(thread + kThreadNextOffset, 0);
        Memory::Write32(runQueue + 4u, thread);
        Memory::Write32(thread + kThreadQueueOffset, runQueue);

        const uint32_t pending = Memory::Read32(kSchedulerPendingFlagAddr);
        Memory::Write32(kSchedulerPendingFlagAddr, pending | (1u << (31u - static_cast<uint32_t>(priority))));
        Memory::Write32(kSchedulerReschedCounterAddr, 1);

        GuestFiberManager::ResumeGuestThread(thread);
    }

    RT_LOG(RT_TAG_OS) << "WakeGuestThreadsOnQueueNoSwitch: hit safety limit at 0x"
              << std::hex << queueAddr << std::dec << std::endl;
}
} // namespace

// =============================================================================
// GuestFiberManager Implementation
// =============================================================================

void GuestFiberManager::Initialize() {
    std::lock_guard<std::mutex> lock(s_mutex);
    
    if (s_initialized) {
        return;
    }
    
    if (!HostContext::InitializeScheduler(&s_schedulerFiber)) {
        RT_LOG(RT_TAG_OS) << "FATAL: Failed to initialize scheduler context!" << std::endl;
        ShowRuntimeFatalPopup("guest scheduler initialization failed",
                              "The host could not create the scheduler context required to run guest threads.");
        std::abort();
    }
    
    s_currentGuestThread = 0;
    s_initialized = true;
}

void GuestFiberManager::Shutdown() {
    PurgePendingFibers();
    std::lock_guard<std::mutex> lock(s_mutex);

    for (auto& [addr, fiber] : s_fibers) {
        if (fiber.fiber && !fiber.isSchedulerFiber) {
            HostContext::Destroy(fiber.fiber);
            fiber.fiber = nullptr;
        }
    }
    s_fibers.clear();
    s_threadGenerations.clear();

    if (s_besideFiber) {
        HostContext::Destroy(s_besideFiber);
        s_besideFiber = nullptr;
    }

    if (s_schedulerFiber) {
        HostContext::ShutdownScheduler(s_schedulerFiber);
        s_schedulerFiber = nullptr;
    }

    s_initialized = false;
}

bool GuestFiberManager::IsInitialized() {
    return s_initialized;
}

bool GuestFiberManager::CreateGuestFiber(uint32_t guestThreadAddr, uint32_t entryPoint,
                                          uint32_t entryArg, uint32_t stackBase) {
    if (!s_initialized) {
        RT_LOG(RT_TAG_OS) << "CreateGuestFiber called before initialization!" << std::endl;
        return false;
    }
    
    std::lock_guard<std::mutex> lock(s_mutex);
    
    // Check if fiber already exists for this thread - if so, reset it
    ++s_threadChanges;
    s_threadGenerations.erase(guestThreadAddr);
    auto existingIt = s_fibers.find(guestThreadAddr);
    if (existingIt != s_fibers.end()) {
        // Delete the old fiber if it exists and is not the scheduler fiber
        if (existingIt->second.fiber && !existingIt->second.isSchedulerFiber) {
            if (HostContext::IsCurrent(existingIt->second.fiber)) {
                s_fibersPendingDelete.push_back(existingIt->second.fiber);
                s_currentGuestThread = 0;
            } else {
                HostContext::Destroy(existingIt->second.fiber);
            }
        }
        s_fibers.erase(existingIt);
    }
    
    GuestFiber gf;
    gf.entryPoint = entryPoint;
    gf.entryArg = entryArg;
    gf.state = ThreadState::WAITING; // Starts suspended
    gf.terminated = false;
    gf.isSchedulerFiber = false;
    
    // Initialize CPU context with entry point info
    std::memset(&gf.cpuContext, 0, sizeof(CpuContext));
    gf.cpuContext.gpr[1] = stackBase; // Stack pointer
    gf.cpuContext.gpr[3] = entryArg;  // First argument
    gf.cpuContext.lr = 0;             // No return address
    gf.cpuContext.pc = entryPoint;
    gf.cpuContext.srr0 = entryPoint;
    
    // The host stack models only translated host calls; the guest stack starts
    // at stackBase in the CPU context above. 64 KiB is too small for deep
    // translated/HLE call chains (notably NW4R's sound worker), and on macOS
    // it can exhaust the guarded coroutine stack as unrelated host work (such
    // as a window resize) adds a little more nesting. Keep enough headroom for
    // those chains while the guest stack remains separately bounded.
    gf.fiber = HostContext::Create(kHostStackSize, FiberProc,
                                   reinterpret_cast<void*>(static_cast<uintptr_t>(guestThreadAddr)));
    
    if (!gf.fiber) {
        RT_LOG(RT_TAG_OS) << "Failed to create host context for thread 0x"
                  << std::hex << guestThreadAddr << std::dec << std::endl;
        return false;
    }

    s_fibers[guestThreadAddr] = gf;
    
    
    return true;
}

void GuestFiberManager::ResumeGuestThread(uint32_t guestThreadAddr) {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto it = s_fibers.find(guestThreadAddr);
    if (it == s_fibers.end()) {
        RT_LOG(RT_TAG_OS) << "ResumeGuestThread: no fiber for 0x"
                  << std::hex << guestThreadAddr << std::dec << std::endl;
        return;
    }
    
    if (it->second.terminated) {
        RT_LOG(RT_TAG_OS) << "ResumeGuestThread: thread 0x"
                  << std::hex << guestThreadAddr << " already terminated" << std::dec << std::endl;
        return;
    }
    
    it->second.state = ThreadState::READY;

}

void GuestFiberManager::SuspendGuestThread(uint32_t guestThreadAddr) {
    std::lock_guard<std::mutex> lock(s_mutex);
    
    auto it = s_fibers.find(guestThreadAddr);
    if (it == s_fibers.end()) {
        return;
    }
    
    it->second.state = ThreadState::WAITING;
    
}

void GuestFiberManager::ExitGuestThread(uint32_t guestThreadAddr, ThreadState finalState) {
    std::lock_guard<std::mutex> lock(s_mutex);
    ++s_threadChanges;
    s_threadGenerations.erase(guestThreadAddr);
    
    auto it = s_fibers.find(guestThreadAddr);
    if (it == s_fibers.end()) {
        return;
    }
    
    it->second.state = finalState;
    it->second.terminated = true;
    if (s_currentGuestThread == guestThreadAddr) {
        s_currentGuestThread = 0;
    }
    
    if (it->second.fiber && !it->second.isSchedulerFiber) {
        if (HostContext::IsCurrent(it->second.fiber)) {
            s_fibersPendingDelete.push_back(it->second.fiber);
        } else {
            HostContext::Destroy(it->second.fiber);
        }
        it->second.fiber = nullptr;
    }
}

void GuestFiberManager::SwitchToThread(uint32_t guestThreadAddr, CpuContext* cpu, bool interrupted) {
    PurgePendingFibers();
    if (!s_initialized) {
        RT_LOG(RT_TAG_OS) << "SwitchToThread called before initialization!" << std::endl;
        return;
    }

    if (!cpu) {
        cpu = TryGetCpuContext();
        if (!cpu) {
            cpu = &GetPersistentCpuContext();
        }
    }
    CpuContext* const threadFile = &GetPersistentCpuContext();
    // Callback scratch registers do not replace the interrupted register file.
    const bool fromScratch = cpu != threadFile;
    CpuContext interruptedFile{};
    if (fromScratch) {
        interruptedFile = *threadFile;
    }
    const bool interruptsEnabledAtSwitch = OS_HLE_InterruptsEnabled();
    const uint32_t hostFpControl = MkwGetHostFpControl();
    
    void* fiberHandle = nullptr;
    uint32_t previousThread = 0;
    CpuContext callerContext{};
    const bool haveCallerContext = (cpu != nullptr);
    CpuContext targetContext{};
    bool haveTargetContext = false;

    if (cpu) {
        callerContext = *cpu;
    }
    
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        
        auto it = s_fibers.find(guestThreadAddr);
        if (it == s_fibers.end()) {
            RT_LOG(RT_TAG_OS) << "SwitchToThread: no fiber for 0x"
                      << std::hex << guestThreadAddr << std::dec << std::endl;
            return;
        }
        
        fiberHandle = it->second.fiber;
        
        if (!fiberHandle || it->second.terminated) {
            RT_LOG(RT_TAG_OS) << "SwitchToThread: invalid fiber for 0x"
                      << std::hex << guestThreadAddr << std::dec << std::endl;
            return;
        }
        
        // Remember what thread we're switching from
        previousThread = s_currentGuestThread;
        
        // Save current thread's CPU context if switching from a guest thread
        if (s_currentGuestThread != 0 && cpu) {
            auto currentIt = s_fibers.find(s_currentGuestThread);
            if (currentIt != s_fibers.end()) {
                currentIt->second.cpuContext = *cpu;
                currentIt->second.interrupted = interrupted;
            }
        }
        
        // Update current thread
        s_currentGuestThread = guestThreadAddr;
        it->second.state = ThreadState::RUNNING;

        if (cpu) {
            targetContext = it->second.cpuContext;
            haveTargetContext = true;
        }
    }
    
    // Check if we're already on the target fiber (e.g., switching to main thread
    // when we're already on the scheduler fiber)
    if (HostContext::IsCurrent(fiberHandle)) {
        // Already executing on the target host fiber. This is common for the
        // default guest thread, which also owns the scheduler fiber. Keep the
        // live CPU context instead of restoring a possibly stale saved copy
        // from before the guest thread slept.
        return;
    }

    if (cpu && haveTargetContext) {
        *threadFile = targetContext;
        // FPSCR travels with the guest-thread context, and its NI bit is
        // modeled through the per-host-thread MXCSR; every context restore
        // must re-mirror it.
        MkwApplyHostNiMode(targetContext.fpscr);
    }

    // Switch to the target fiber (the target fiber will load its own context)
    SwitchKeepingAmbientContext(fiberHandle);

    if (fromScratch) {
        *threadFile = interruptedFile;
    }

    // When we return here, the fiber that issued SwitchToThread has resumed.
    // That does not automatically mean the previous guest thread became runnable
    // again; a different thread may simply have yielded back to the scheduler.
    bool resumedPreviousThread = false;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        uint32_t runningContext = 0;
        uint32_t currentContext = 0;
        try {
            runningContext = Memory::Read32(kOSRunningContextAddr);
            currentContext = Memory::Read32(kOSCurrentContextAddr);
        } catch (const Memory::AccessViolation&) {
            runningContext = 0;
            currentContext = 0;
        }

        resumedPreviousThread =
            previousThread != 0 &&
            runningContext == previousThread &&
            currentContext == previousThread;

        if (resumedPreviousThread) {
            auto it = s_fibers.find(previousThread);
            if (it != s_fibers.end()) {
                if (cpu) {
                    *cpu = it->second.cpuContext;
                    MkwApplyHostNiMode(cpu->fpscr);
                }
                it->second.state = ThreadState::RUNNING;
            }
            s_currentGuestThread = previousThread;
        } else {
            if (cpu && haveCallerContext) {
                *cpu = callerContext;
                MkwApplyHostNiMode(cpu->fpscr);
            }
            s_currentGuestThread = 0;
        }
    }
    if (resumedPreviousThread) {
        OS__RestoreInterrupts_801a65d4(interruptsEnabledAtSwitch ? 1 : 0);
    } else {
        OS_HLE_RestoreInterruptMirror(interruptsEnabledAtSwitch);
    }
    if (CpuContext* ambient = TryGetCpuContext()) {
        MkwApplyHostNiMode(ambient->fpscr);
    } else {
        MkwRestoreHostMxcsr(hostFpControl);
    }
    PurgePendingFibers();
}

void GuestFiberManager::SwitchToScheduler() {
    CpuContext* const cpu = TryGetCpuContext();
    CpuContext* const threadFile = &GetPersistentCpuContext();
    const CpuContext savedThreadFile = *threadFile;
    const CpuContext savedContext = cpu ? *cpu : savedThreadFile;
    const uint32_t previousThread = s_currentGuestThread;
    const bool interruptsEnabledAtSwitch = OS_HLE_InterruptsEnabled();

    SwitchKeepingAmbientContext(s_schedulerFiber);

    *threadFile = savedThreadFile;
    if (cpu) {
        *cpu = savedContext;
        MkwApplyHostNiMode(cpu->fpscr);
    }
    s_currentGuestThread = previousThread;
    OS__RestoreInterrupts_801a65d4(interruptsEnabledAtSwitch ? 1 : 0);
    PurgePendingFibers();
}

uint32_t GuestFiberManager::GetCurrentGuestThread() {
    return s_currentGuestThread;
}

GuestFiber* GuestFiberManager::GetFiber(uint32_t guestThreadAddr) {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto it = s_fibers.find(guestThreadAddr);
    return it != s_fibers.end() ? &it->second : nullptr;
}

bool GuestFiberManager::HasFiber(uint32_t guestThreadAddr) {
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_fibers.count(guestThreadAddr) > 0;
}

bool GuestFiberManager::IsTerminated(uint32_t guestThreadAddr) {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto it = s_fibers.find(guestThreadAddr);
    return it != s_fibers.end() && it->second.terminated;
}

uint64_t GuestFiberManager::GetThreadGeneration(uint32_t guestThreadAddr) {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto [it, inserted] = s_threadGenerations.try_emplace(guestThreadAddr, 0);
    if (inserted) {
        if (s_nextThreadGeneration == 0) std::abort();
        it->second = s_nextThreadGeneration++;
    }
    return it->second;
}

// --- Save states

namespace {
struct KeptFiber {
    uint32_t thread = 0;
    GuestFiber fiber;
    HostContext::Copied copied;
};
std::vector<KeptFiber> g_keptFibers;
uint32_t g_keptCurrent = 0;
uint32_t g_keptPendingRetraces = 0;

void* g_besideBack = nullptr;
void (*g_besideWork)() = nullptr;

#if defined(_WIN32)
void CALLBACK RunBeside(void*)
#else
void RunBeside(void*)
#endif
{
    for (;;) {
        g_besideWork();
        HostContext::Switch(g_besideBack);
    }
}
} // namespace

const char* GuestFiberManager::SaveStateBusy() {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto main = s_fibers.find(s_currentGuestThread);
    if (main == s_fibers.end() || !main->second.isSchedulerFiber || !HostContext::IsCurrent(s_schedulerFiber)) {
        return "the game's main thread does not run";
    }
    for (const auto& [thread, fiber] : s_fibers) {
        if (fiber.terminated || fiber.fiber == nullptr || fiber.isSchedulerFiber) continue;
        // Its stack may hold what our functions have in use for a moment. A thread that waits, or was woken and has had no turn yet, is
        // where it called the system to wait. In a race of 1,024 the sound thread is nearly always the latter.
        if (fiber.interrupted && Memory::Read16(thread + kThreadStateOffset) == uint16_t(ThreadState::READY) &&
            static_cast<int32_t>(Memory::Read32(thread + kThreadSuspendOffset)) < 1) {
            RT_LOGF("save-state", "thread 0x%08X (from 0x%08X, priority %u) is at work, at 0x%08X\n", thread, fiber.entryPoint,
                    Memory::Read32(thread + kThreadPriorityOffset), fiber.cpuContext.lr);
            return "another thread of the game is at work";
        }
    }
    return nullptr;
}

bool GuestFiberManager::SaveStateBeside(void (*work)()) {
    if (s_besideFiber == nullptr) s_besideFiber = HostContext::Create(1024 * 1024, RunBeside, nullptr);
    if (s_besideFiber == nullptr) return false;
    PurgePendingFibers();
    g_besideWork = work;
    g_besideBack = s_schedulerFiber;
    HostContext::Switch(s_besideFiber);
    return true;
}

bool GuestFiberManager::SaveStateTake(const void* mainTop) {
    std::lock_guard<std::mutex> lock(s_mutex);
    g_keptFibers.clear();
    for (const auto& [thread, fiber] : s_fibers) {
        KeptFiber& kept = g_keptFibers.emplace_back();
        kept.thread = thread;
        kept.fiber = fiber;
        if (fiber.fiber == nullptr) continue;
        if (!HostContext::Copy(fiber.fiber, fiber.isSchedulerFiber ? mainTop : nullptr, kept.copied)) {
            g_keptFibers.clear();
            return false;
        }
    }
    g_keptCurrent = s_currentGuestThread;
    g_keptPendingRetraces = g_viRetracePendingCount;
    return true;
}

void GuestFiberManager::SaveStatePut() {
    std::lock_guard<std::mutex> lock(s_mutex);
    for (const KeptFiber& kept : g_keptFibers) {
        s_fibers[kept.thread] = kept.fiber;
        if (kept.copied.context != nullptr) HostContext::PutBack(kept.copied);
    }
    s_currentGuestThread = g_keptCurrent;
    g_viRetracePendingCount = g_keptPendingRetraces;
}

void GuestFiberManager::SaveStateDrop() {
    g_keptFibers.clear();
    g_keptFibers.shrink_to_fit();
}

namespace {
// Contexts for the threads of a file, by guest thread, until SaveStatePutIn.
struct MadeRoom {
    void* context = nullptr;
    bool ours = false;  // made for it, the thread has none here
};
std::unordered_map<uint32_t, MadeRoom> g_madeRoom;

void DropRoom() {
    for (const auto& [thread, room] : g_madeRoom) {
        if (room.ours) HostContext::Destroy(room.context);
    }
    g_madeRoom.clear();
}

// Its stack, and the context itself: code that began a thread may still have its handle at hand.
void AddThreadPlaces(std::vector<HostContext::Place>& places, uint32_t thread, void* context, const void* mainTop) {
    HostContext::Place place = HostContext::StackOf(context);
    // Of the main thread's the part below `mainTop`. What is above moves on its own, see SaveState_Run.
    if (mainTop != nullptr) place.size = reinterpret_cast<uintptr_t>(mainTop) - place.from;
    place.name = "stack " + std::to_string(thread);
    places.push_back(std::move(place));
    places.push_back({"context " + std::to_string(thread), reinterpret_cast<uintptr_t>(context), 1, 0});
}
} // namespace

bool GuestFiberManager::SaveStateTakeOut(const void* mainTop, GuestThreadsKept& out, std::vector<HostContext::Place>& places) {
    std::lock_guard<std::mutex> lock(s_mutex);
    out = {};
    for (const auto& [address, fiber] : s_fibers) {
        GuestThreadsKept::Thread& thread = out.threads.emplace_back();
        thread.address = address;
        thread.fiber = fiber;
        const auto generation = s_threadGenerations.find(address);
        thread.generation = generation != s_threadGenerations.end() ? generation->second : 0;
        if (fiber.fiber == nullptr || fiber.terminated) continue;
        const void* const top = fiber.isSchedulerFiber ? mainTop : nullptr;
        if (!HostContext::Copy(fiber.fiber, top, thread.stack)) return false;
        thread.hasStack = true;
        AddThreadPlaces(places, address, fiber.fiber, top);
    }
    out.current = s_currentGuestThread;
    out.pendingRetraces = g_viRetracePendingCount;
    out.nextGeneration = s_nextThreadGeneration;
    return true;
}

const char* GuestFiberManager::SaveStateMakeRoom(const GuestThreadsKept& kept, const void* mainTop, std::vector<HostContext::Place>& places) {
    std::lock_guard<std::mutex> lock(s_mutex);
    DropRoom();
    const char* why = nullptr;
    bool hasMain = false;
    for (const GuestThreadsKept::Thread& thread : kept.threads) {
        if (!thread.hasStack) continue;
        const auto here = s_fibers.find(thread.address);
        const bool main = thread.fiber.isSchedulerFiber;
        if (main) {
            if (here == s_fibers.end() || !here->second.isSchedulerFiber) why = "the game's main thread is another one";
            hasMain = true;
        }
        if (why != nullptr) break;
        MadeRoom room;
        if (here != s_fibers.end() && here->second.fiber != nullptr && here->second.isSchedulerFiber == main) {
            room.context = here->second.fiber;
        } else {
            room.context = HostContext::Create(kHostStackSize, FiberProc, reinterpret_cast<void*>(static_cast<uintptr_t>(thread.address)));
            room.ours = true;
        }
        if (room.context == nullptr) {
            why = "not enough memory";
            break;
        }
        g_madeRoom[thread.address] = room;
        AddThreadPlaces(places, thread.address, room.context, main ? mainTop : nullptr);
        // The main thread runs right now, so what is known of its stack is from its last turn: the caller has made sure of the room.
        if (!main && !HostContext::CanPutMoved(thread.stack, room.context, nullptr)) {
            why = "the threads look different";
            break;
        }
    }
    if (why == nullptr && !hasMain) why = "the game's main thread is missing";
    if (why != nullptr) DropRoom();
    return why;
}

bool GuestFiberManager::SaveStateFitsMain(const GuestThreadsKept& kept, const void* mainTop) {
    std::lock_guard<std::mutex> lock(s_mutex);
    for (const GuestThreadsKept::Thread& thread : kept.threads) {
        const auto room = g_madeRoom.find(thread.address);
        if (thread.hasStack && thread.fiber.isSchedulerFiber) {
            return room != g_madeRoom.end() && HostContext::CanPutMoved(thread.stack, room->second.context, mainTop);
        }
    }
    return false;
}

void GuestFiberManager::SaveStateDropRoom() {
    std::lock_guard<std::mutex> lock(s_mutex);
    DropRoom();
}

void GuestFiberManager::SaveStatePutIn(const GuestThreadsKept& kept, const void* mainTop, const std::vector<HostContext::Move>& moves) {
    std::lock_guard<std::mutex> lock(s_mutex);
    std::unordered_map<uint32_t, GuestFiber> fibers;
    s_threadGenerations.clear();
    for (const GuestThreadsKept::Thread& thread : kept.threads) {
        GuestFiber fiber = thread.fiber;
        fiber.fiber = nullptr;
        if (const auto room = g_madeRoom.find(thread.address); thread.hasStack && room != g_madeRoom.end()) {
            fiber.fiber = room->second.context;
            HostContext::PutMoved(thread.stack, fiber.fiber, fiber.isSchedulerFiber ? mainTop : nullptr, moves);
            room->second.ours = false;
        }
        fibers.emplace(thread.address, fiber);
        if (thread.generation != 0) s_threadGenerations.emplace(thread.address, thread.generation);
    }
    // Threads that the state does not have.
    for (const auto& [address, fiber] : s_fibers) {
        const auto now = fibers.find(address);
        if (fiber.fiber != nullptr && !fiber.isSchedulerFiber && (now == fibers.end() || now->second.fiber != fiber.fiber)) {
            HostContext::Destroy(fiber.fiber);
        }
    }
    s_fibers = std::move(fibers);
    s_currentGuestThread = kept.current;
    g_viRetracePendingCount = kept.pendingRetraces;
    s_nextThreadGeneration = kept.nextGeneration;
    ++s_threadChanges;  // a state in memory from before this does not fit any more
    DropRoom();
}

bool GuestFiberManager::RegisterMainThreadAsFiber(uint32_t guestThreadAddr, CpuContext* cpu) {
    if (!s_initialized) {
        RT_LOG(RT_TAG_OS) << "RegisterMainThreadAsFiber called before initialization!" << std::endl;
        return false;
    }
    
    std::lock_guard<std::mutex> lock(s_mutex);
    
    // Check if already registered
    if (s_fibers.count(guestThreadAddr)) {
        return true;
    }
    
    // Register the current host fiber (scheduler fiber) as this guest thread's fiber
    GuestFiber gf;
    gf.fiber = s_schedulerFiber;  // The main fiber IS the scheduler fiber
    gf.entryPoint = 0;
    gf.entryArg = 0;
    gf.state = ThreadState::RUNNING;
    gf.terminated = false;
    gf.isSchedulerFiber = true;  // This is special - it's both scheduler AND main thread
    
    // Copy current CPU context
    if (cpu) {
        gf.cpuContext = *cpu;
    }
    
    s_fibers[guestThreadAddr] = gf;
    s_currentGuestThread = guestThreadAddr;
    
    return true;
}

void GuestFiberManager::ProcessTimerEvents(CpuContext* cpu) {
    constexpr uint32_t kMaxRetracesPerSlice = 16;
    const uint32_t pending = g_viRetracePendingCount.exchange(0, std::memory_order_acq_rel);
    if (pending == 0) {
        return;
    }

    const uint32_t retracesToProcess = std::min(pending, kMaxRetracesPerSlice);
    const uint32_t remaining = pending - retracesToProcess;
    if (remaining != 0) {
        g_viRetracePendingCount.fetch_add(remaining, std::memory_order_release);
    }

    for (uint32_t i = 0; i < retracesToProcess; ++i) {
        VI_HLE_ForceRetrace(cpu);
    }
}

#if defined(_WIN32)
void CALLBACK GuestFiberManager::FiberProc(void* param)
#else
void GuestFiberManager::FiberProc(void* param)
#endif
{
    uint32_t guestThreadAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param));


    // Get our fiber info
    void* fiberHandle = nullptr;
    uint32_t entryPoint = 0;
    uint32_t entryArg = 0;
    
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        auto it = s_fibers.find(guestThreadAddr);
        if (it == s_fibers.end()) {
            RT_LOG(RT_TAG_OS) << "FiberProc: fiber not found!" << std::endl;
        } else {
            fiberHandle = it->second.fiber;
            entryPoint = it->second.entryPoint;
            entryArg = it->second.entryArg;
        }
    }
    if (!fiberHandle) {
        SwitchToScheduler();
        std::abort();
    }
    
    // Get the CPU context
    CpuContext* cpu = &GetPersistentCpuContext();
    
    // Guest OSContext: r2 (TOC/SDA2) at 0x08, r13 (SDA) at 0x34. Both must load correctly or
    // translated code loses access to global/static data.
    try {
        // Load r2 (TOC/SDA2 pointer)
        cpu->gpr[2] = Memory::Read32(guestThreadAddr + 0x08u);
        // Load r13 (SDA pointer) - this is CRITICAL for global data access
        cpu->gpr[13] = Memory::Read32(guestThreadAddr + 0x34u);
        // Load stack pointer from guest context
        cpu->gpr[1] = Memory::Read32(guestThreadAddr + 0x04u);
        // Load saved LR
        cpu->lr = Memory::Read32(guestThreadAddr + 0x84u);
        cpu->srr1 = Memory::Read32(guestThreadAddr + kCtxSrr1Offset);
        
    } catch (const Memory::AccessViolation& e) {
        RT_LOG(RT_TAG_OS) << "Failed to load guest context from 0x" << std::hex << guestThreadAddr
                  << ": " << e.what() << std::dec << std::endl;
    }
    
    // Set up context for thread entry
    cpu->gpr[3] = entryArg;
    cpu->pc = entryPoint;
    cpu->srr0 = entryPoint;
    
    // Create a CpuContextScope for this fiber
    // A new host stack has no enclosing CPU scope.
    g_currentCpuContext = nullptr;
    GuestCallbacks::nandDraining = false;
    CpuContextScope scope(cpu);
    OS__RestoreInterrupts_801a65d4((cpu->srr1 & 0x8000u) != 0 ? 1 : 0);
    PurgePendingFibers();
    
    int startDeferAttempts = 0;
    while (entryPoint == MKW_GADDR(8024373c)) { // EGG::Thread::start
        uint32_t vtable = 0;
        uint32_t startFn = 0;
        try {
            vtable = Memory::Read32(entryArg);
            if (vtable >= 0x80000000u) {
                startFn = Memory::Read32(vtable + 0x0Cu);
            }
        } catch (const Memory::AccessViolation&) {
            vtable = 0;
            startFn = 0;
        }


        if (vtable >= 0x80000000u && startFn >= 0x80000000u) {
            break;
        }

        if (startDeferAttempts++ > 50) {
            RT_LOG(RT_TAG_OS) << "EGG::Thread::start target still invalid (vtable=0x" << std::hex << vtable
                      << ", fn=0x" << startFn << ") after retries; continuing anyway." << std::dec << std::endl;
            break;
        }
        SwitchToScheduler();
    }

    cpu->gpr[3] = entryArg;
    cpu->pc = entryPoint;
    cpu->srr0 = entryPoint;

    
    // Call the translated thread entry function
    const auto* info = TranslatedFunctionRegistry::FindByAddressPtr(entryPoint);
    if (info) {
        InvokeIndirectCpu(entryPoint, cpu);
    } else {
        RT_LOG(RT_TAG_OS) << "Thread entry 0x" << std::hex << entryPoint
                  << " not found in registry!" << std::dec << std::endl;
    }
    
    bool ownsThread = false;
    bool alreadyTerminated = false;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        const auto it = s_fibers.find(guestThreadAddr);
        ownsThread = it != s_fibers.end() && it->second.fiber == fiberHandle;
        alreadyTerminated = it != s_fibers.end() && it->second.terminated;
    }
    // A reused OSThread belongs to its replacement, even while this stack retires.
    if (!ownsThread && !alreadyTerminated) {
        SwitchToScheduler();
        std::abort();
    }

    const uint32_t returnValue = cpu->gpr[3];
    bool isRunningThread = false;
    if (!alreadyTerminated) {
        try {
            isRunningThread = Memory::Read32(kOSRunningContextAddr) == guestThreadAddr;
        } catch (const Memory::AccessViolation&) {
        }
    }
    if (isRunningThread) {
        OSExitThread_HLE_801aa0f0(cpu);
    }

    try {
        if (!isRunningThread && !alreadyTerminated) {
            RemoveGuestThreadFromQueue(guestThreadAddr);
            const uint16_t attributes = Memory::Read16(guestThreadAddr + kThreadAttrOffset);
            const bool detached = (attributes & 1u) != 0;
            const uint16_t finalState = detached ? 0u : static_cast<uint16_t>(ThreadState::MORIBUND);
            if (!detached) {
                Memory::Write32(guestThreadAddr + kThreadExitValueOffset, returnValue);
            }
            Memory::Write16(guestThreadAddr + kThreadStateOffset, finalState);
            WakeGuestThreadsOnQueueNoSwitch(guestThreadAddr + kThreadJoinQueueOffset);
            ExitGuestThread(guestThreadAddr, detached ? ThreadState::WAITING : ThreadState::MORIBUND);
        }
        if (Memory::Read32(kOSRunningContextAddr) == guestThreadAddr) {
            Memory::Write32(kOSRunningContextAddr, 0);
        }
        if (Memory::Read32(kOSCurrentContextAddr) == guestThreadAddr) {
            Memory::Write32(kOSCurrentContextAddr, 0);
        }
        Memory::Write32(kSchedulerReschedCounterAddr, 1);
    } catch (const Memory::AccessViolation& e) {
        RT_LOG(RT_TAG_OS) << "Thread return cleanup failed for 0x" << std::hex
                  << guestThreadAddr << " at 0x" << e.address() << std::dec
                  << " (" << e.reason() << ")" << std::endl;
    }
    
    // Return to scheduler
    SwitchToScheduler();
    std::abort();
}

} // namespace Fiber
