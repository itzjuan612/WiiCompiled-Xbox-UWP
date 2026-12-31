// mkw100: MKW100_TEST_PROFILE (with MKW100_TEST_PERF): a sampling profiler for test races. A
// thread suspends the game thread and the GX worker about every half millisecond and records each
// one's call stack (walked with the x64 unwind tables, so samples inside Dawn, the D3D12 runtime or
// the GPU driver keep the game function that called them). When the perf run ends the file the
// variable names gets:
//   module <base> <size> <path>        every loaded module
//   thread <name> <cpu ms> <wall ms>   CPU time of every thread in the process over the sampled span
//   samples <thread> <count>
//   s <thread> <pc0> <pc1> ...         one line per sample, leaf first, absolute addresses
// Exe addresses resolve against `llvm-nm -n WiiCompiled.exe` once rebased (the exe's preferred base
// is 0x140000000; the module line gives the real one). scripts/mkw100/profile_report.py does that.
//
// Windows and Apple silicon Macs; elsewhere the variables do nothing. On a Mac the stack is walked by
// frame pointers, which the arm64 ABI keeps in every function that calls another one.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <vector>
#include <atomic>
#include <thread>
#include <chrono>
#include <string>

#if defined(_WIN32)
#include <winapifamily.h>
#endif
// The sampling profiler uses Toolhelp32/psapi desktop APIs; the UWP build
// compiles the no-profiler stubs below.
#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#define MKW_TEST_PROFILER 1
#elif defined(__APPLE__) && defined(__aarch64__)
#include <cstring>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#define MKW_TEST_PROFILER 1
#endif

namespace GxWorker { void* NativeThreadHandle(); }
void GxVertexStats(uint64_t out[3]);

namespace {
std::atomic<bool> g_running{false};
int g_profileIntervalUs = 500;

#ifdef MKW_TEST_PROFILER
#ifdef _WIN32
using ThreadHandle = HANDLE;
constexpr ThreadHandle kNoThread = nullptr;
#else
using ThreadHandle = thread_act_t;
constexpr ThreadHandle kNoThread = MACH_PORT_NULL;
#endif

struct Target {
    const char* name;
    ThreadHandle handle = kNoThread;
    std::vector<uint64_t> stacks;  // per sample: depth, then depth pcs
    uint64_t samples = 0;
};
struct ThreadTimes {
    uint64_t id;
    std::string name;
    uint64_t cpuStart;
};

constexpr int kMaxDepth = 64;
const char* g_profilePath = nullptr;  // the file the dump goes to
std::thread g_sampler;
Target g_targets[] = {{"game"}, {"gx"}, {"fifo"}};
std::vector<ThreadTimes> g_threads;
std::chrono::steady_clock::time_point g_wallStart;

#ifdef _WIN32
uint64_t CpuNanos(HANDLE h) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u)) return 0;
    const uint64_t kn = (uint64_t(k.dwHighDateTime) << 32) | k.dwLowDateTime;
    const uint64_t un = (uint64_t(u.dwHighDateTime) << 32) | u.dwLowDateTime;
    return (kn + un) * 100;
}

std::string Describe(HANDLE h) {
    PWSTR desc = nullptr;
    std::string out;
    if (SUCCEEDED(GetThreadDescription(h, &desc)) && desc != nullptr) {
        for (const wchar_t* p = desc; *p; ++p) out.push_back(*p < 128 && *p > 32 ? char(*p) : '_');
        LocalFree(desc);
    }
    return out;
}

template <typename F> void ForEachThread(F&& f) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    const DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
        if (h == nullptr) continue;
        f(te.th32ThreadID, h);
        CloseHandle(h);
    }
    CloseHandle(snap);
}

// Walks the suspended thread's stack. Frames without unwind data are treated as leaf functions
// (return address at rsp), and the walk stops once rsp leaves the thread's stack.
void Walk(const CONTEXT& start, Target& t) {
    CONTEXT c = start;
    const size_t at = t.stacks.size();
    t.stacks.push_back(0);
    uint64_t depth = 0;
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(reinterpret_cast<void*>(c.Rsp), &region, sizeof(region)) || region.State != MEM_COMMIT) return;
    const uint64_t rspLow = c.Rsp, rspHigh = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
    while (depth < kMaxDepth && c.Rip > 0x10000) {
        t.stacks.push_back(c.Rip);
        ++depth;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &imageBase, nullptr);
        const uint64_t prevRsp = c.Rsp;
        if (fn == nullptr) {
            if (depth != 1 || c.Rsp < rspLow || c.Rsp + 8 > rspHigh) break;
            c.Rip = *reinterpret_cast<const uint64_t*>(c.Rsp);
            c.Rsp += 8;
        } else {
            // only unwind a frame pointer that still points into this stack
            const auto* info = reinterpret_cast<const uint8_t*>(imageBase + fn->UnwindData);
            const unsigned frameReg = info[3] & 15;
            if (frameReg && (frameReg != 5 || c.Rbp < rspLow || c.Rbp >= rspHigh)) break;
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, c.Rip, fn, &c, &handlerData, &establisher, nullptr);
        }
        if (c.Rsp <= prevRsp || c.Rsp >= rspHigh) break;
    }
    t.stacks[at] = depth;
}

bool OpenTargets() {
    constexpr DWORD kAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_targets[0].handle, kAccess,
                         FALSE, 0))
        return false;
    if (HANDLE gx = static_cast<HANDLE>(GxWorker::NativeThreadHandle())) {
        DuplicateHandle(GetCurrentProcess(), gx, GetCurrentProcess(), &g_targets[1].handle, kAccess, FALSE, 0);
    }
    return true;
}

void RaiseSamplerPriority() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); }

void Sample(Target& t) {
    if (SuspendThread(t.handle) == DWORD(-1)) return;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (GetThreadContext(t.handle, &c)) {
        Walk(c, t);
        ++t.samples;
    }
    ResumeThread(t.handle);
}

void WriteModules(FILE* f) {
    HMODULE mods[1024];
    DWORD needed = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &needed)) return;
    for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 1024; ++i) {
        MODULEINFO mi{};
        char name[MAX_PATH] = {};
        K32GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof(mi));
        GetModuleFileNameA(mods[i], name, MAX_PATH);
        for (char* p = name; *p; ++p) if (*p == ' ') *p = '_';
        std::fprintf(f, "module %llx %lx %s\n", (unsigned long long)(uintptr_t)mi.lpBaseOfDll, (unsigned long)mi.SizeOfImage, name);
    }
}
#else  // Apple silicon
uint64_t CpuNanos(thread_act_t h) {
    thread_basic_info_data_t info{};
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(h, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info), &count) != KERN_SUCCESS) return 0;
    const auto nanos = [](const time_value_t& t) { return uint64_t(t.seconds) * 1000000000u + uint64_t(t.microseconds) * 1000u; };
    return nanos(info.user_time) + nanos(info.system_time);
}

std::string Describe(thread_act_t h) {
    thread_extended_info_data_t info{};
    mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
    if (thread_info(h, THREAD_EXTENDED_INFO, reinterpret_cast<thread_info_t>(&info), &count) != KERN_SUCCESS) return {};
    std::string out;
    for (const char* p = info.pth_name; p != info.pth_name + sizeof(info.pth_name) && *p; ++p)
        out.push_back(*p > 32 ? *p : '_');
    return out;
}

template <typename F> void ForEachThread(F&& f) {
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t threadCount = 0;
    if (task_threads(mach_task_self(), &threads, &threadCount) != KERN_SUCCESS) return;
    for (mach_msg_type_number_t i = 0; i < threadCount; ++i) {
        thread_identifier_info_data_t info{};
        mach_msg_type_number_t count = THREAD_IDENTIFIER_INFO_COUNT;
        if (thread_info(threads[i], THREAD_IDENTIFIER_INFO, reinterpret_cast<thread_info_t>(&info), &count) == KERN_SUCCESS)
            f(info.thread_id, threads[i]);
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    mach_vm_deallocate(mach_task_self(), reinterpret_cast<mach_vm_address_t>(threads), threadCount * sizeof(*threads));
}

bool OpenTargets() {
    g_targets[0].handle = mach_thread_self();
    g_targets[1].handle = static_cast<thread_act_t>(reinterpret_cast<uintptr_t>(GxWorker::NativeThreadHandle()));
    return g_targets[0].handle != kNoThread;
}

void RaiseSamplerPriority() { pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0); }

// Two words of the stopped thread's stack. Through the kernel, because the game thread runs guest fibers on
// stacks of their own and a frame pointer can be anything in the middle of a switch.
bool ReadFrame(uint64_t fp, uint64_t (&frame)[2]) {
    mach_vm_size_t got = 0;
    return mach_vm_read_overwrite(mach_task_self(), fp, sizeof(frame), reinterpret_cast<mach_vm_address_t>(frame), &got) ==
               KERN_SUCCESS && got == sizeof(frame);
}

void Sample(Target& t) {
    constexpr uint64_t kAddress = 0x00007FFFFFFFFFFFull;  // without a signed return address' upper bits
    if (thread_suspend(t.handle) != KERN_SUCCESS) return;
    arm_thread_state64_t state{};
    mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(t.handle, ARM_THREAD_STATE64, reinterpret_cast<thread_state_t>(&state), &count) == KERN_SUCCESS) {
        const size_t at = t.stacks.size();
        t.stacks.push_back(0);
        t.stacks.push_back(arm_thread_state64_get_pc(state) & kAddress);
        uint64_t depth = 1, fp = arm_thread_state64_get_fp(state), frame[2];
        const uint64_t lr = arm_thread_state64_get_lr(state) & kAddress;
        bool ok = fp != 0 && fp % 8 == 0 && ReadFrame(fp, frame);
        // A leaf function has no frame: its caller is only in lr. In any other function lr can still hold the
        // return address of its last call, which then names that function a second time.
        if (lr > 0x10000 && (!ok || lr != (frame[1] & kAddress))) {
            t.stacks.push_back(lr);
            ++depth;
        }
        while (ok && depth < kMaxDepth && (frame[1] & kAddress) > 0x10000) {
            t.stacks.push_back(frame[1] & kAddress);
            ++depth;
            if (frame[0] <= fp || frame[0] % 8 != 0) break;  // the stack's end; callers are higher up
            fp = frame[0];
            ok = ReadFrame(fp, frame);
        }
        t.stacks[at] = depth;
        ++t.samples;
    }
    thread_resume(t.handle);
}

// The game first: profile_report.py takes the first module for the executable.
void WriteModules(FILE* f) {
    for (const bool wantExe : {true, false}) {
        for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
            const auto* header = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(i));
            const char* path = _dyld_get_image_name(i);
            if (header == nullptr || path == nullptr || (header->filetype == MH_EXECUTE) != wantExe) continue;
            unsigned long size = 0;
            if (getsegmentdata(header, "__TEXT", &size) == nullptr) continue;
            std::string name = path;
            for (char& c : name) if (c == ' ') c = '_';
            std::fprintf(f, "module %llx %lx %s\n", (unsigned long long)reinterpret_cast<uintptr_t>(header), size, name.c_str());
        }
    }
}
#endif
#endif
} // namespace

namespace {
void ProfilerStartSampling(const char* path, int intervalUs);
}

void TestProfiler_Start() {
    if (g_running || std::getenv("MKW100_TEST_PROFILE") == nullptr) return;
    ProfilerStartSampling(std::getenv("MKW100_TEST_PROFILE"), 500);
}

// MKW100_TEST_PROFILE_LOAD=file (tests): the same sampler over the loading, every 10 ms, from the
// first GameScene::enter to the first race's start (race_heap.cpp), to see what takes minutes past
// 1024 racers.
void TestProfiler_StartLoad() {
    const char* path = std::getenv("MKW100_TEST_PROFILE_LOAD");
    if (g_running || path == nullptr) return;
    ProfilerStartSampling(path, 10000);
}
bool TestProfiler_LoadMode() { return g_running && g_profileIntervalUs == 10000; }

namespace {
void ProfilerStartSampling([[maybe_unused]] const char* path, [[maybe_unused]] int intervalUs) {
#ifdef MKW_TEST_PROFILER
    for (auto& target : g_targets) {
        target.stacks.clear();
        target.samples = 0;
    }
    g_profilePath = path;
    g_profileIntervalUs = intervalUs;
    if (!OpenTargets()) return;
    g_threads.clear();
    ForEachThread([](uint64_t id, ThreadHandle h) {
        g_threads.push_back({id, Describe(h), CpuNanos(h)});
#ifdef _WIN32
        constexpr DWORD kFifoAccess = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;
        if (g_threads.back().name == "Aurora_FIFO_processor" && g_targets[2].handle == kNoThread)
            g_targets[2].handle = OpenThread(kFifoAccess, FALSE, DWORD(id));
#endif
    });
    g_wallStart = std::chrono::steady_clock::now();
    g_running = true;
    g_sampler = std::thread([] {
        RaiseSamplerPriority();
        while (g_running) {
            for (Target& t : g_targets) {
                // No allocation while the thread is stopped: it may hold the process heap's lock, and both
                // would wait for good (the 5120-racer load of 23.12.2026, once loading allocated all the time).
                if (t.stacks.capacity() - t.stacks.size() < kMaxDepth + 1) t.stacks.reserve(2 * t.stacks.capacity() + 65536);
                if (t.handle != kNoThread) Sample(t);
            }
            if (g_profileIntervalUs >= 1000) {  // the load mode: no core spinning for half an hour
                std::this_thread::sleep_for(std::chrono::microseconds(g_profileIntervalUs));
                continue;
            }
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(g_profileIntervalUs);
            while (std::chrono::steady_clock::now() < until) std::this_thread::yield();
        }
    });
#endif
}
} // namespace

void TestProfiler_Dump() {
#ifdef MKW_TEST_PROFILER
    if (!g_running) return;
    g_running = false;
    g_sampler.join();
    for (auto& target : g_targets) {
#ifdef _WIN32
        if (target.handle != kNoThread) CloseHandle(target.handle);
#endif
        target.handle = kNoThread;
    }
    const double wallMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_wallStart).count();
    const char* path = g_profilePath;
    FILE* f = path == nullptr ? nullptr : std::fopen(path, "w");
    if (f == nullptr) return;
    WriteModules(f);
    ForEachThread([&](uint64_t id, ThreadHandle h) {
        uint64_t start = 0;
        std::string name = Describe(h);
        for (const auto& t : g_threads) if (t.id == id) start = t.cpuStart;
        if (name.empty()) name = "tid" + std::to_string(id);
        std::fprintf(f, "thread %s %.1f %.1f\n", name.c_str(), (CpuNanos(h) - start) * 1e-6, wallMs);
    });
    for (const Target& t : g_targets) {
        std::fprintf(f, "samples %s %llu\n", t.name, (unsigned long long)t.samples);
        for (size_t i = 0; i < t.stacks.size();) {
            const uint64_t n = t.stacks[i++];
            std::fprintf(f, "s %s", t.name);
            for (uint64_t k = 0; k < n; ++k) std::fprintf(f, " %llx", (unsigned long long)t.stacks[i + k]);
            std::fputc('\n', f);
            i += n;
        }
    }
    std::fclose(f);
    uint64_t v[3];
    GxVertexStats(v);
    std::printf("[race-perf] vertex state: %llu queries, %llu synced, %llu wrong\n",
                (unsigned long long)v[0], (unsigned long long)v[1], (unsigned long long)v[2]);
    std::printf("[race-perf] profile: %llu game / %llu gx samples -> %s\n", (unsigned long long)g_targets[0].samples,
                (unsigned long long)g_targets[1].samples, path);
#endif
}
