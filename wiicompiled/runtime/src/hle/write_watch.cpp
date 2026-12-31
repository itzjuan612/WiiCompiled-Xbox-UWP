// mkw100 debugging: a hardware write watch on one guest word, for stray writes (memory stomps).
//
// MKW100_WATCH_WRITE=<guest address> watches the aligned word there; MKW100_WATCH_ARM=<value> waits
// until the word holds that value (an object's vtable, say) before arming; MKW100_WATCH_RACE=<n>
// arms only in the series' n-th race. Checked once a race
// frame (race_oracle.cpp). Armed, every host thread gets the x64 debug registers on the word (and
// its uncached 0xC0000000 and physical 0x00000000 aliases); each write logs the new value and the
// host stack, named through the translated function registry ([write-watch] in the log). Without
// the variable nothing happens. Windows only.

#include "write_watch.h"

#include "abi_bridge.h"
#include "guest_abi/dispatch.h"
#include "guest_abi/flat_memory.h"
#include "memory.h"
#include "runtime_log.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#include <winapifamily.h>
#endif
// The hardware write watch uses Toolhelp32/thread-context/VEH APIs that are
// desktop-only; the UWP AppContainer build falls back to the no-op paths.
#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#include <windows.h>
#include <tlhelp32.h>
#define MKW100_WRITE_WATCH_DESKTOP 1
#endif

namespace write_watch {

uint32_t g_address = 0;   // the watched word, 0 when off
uint32_t g_range = 0;     // ArmRange: the first of 32 watched bytes, 0 when not used
uint32_t g_arm = 0;
bool g_hasArm = false;
bool g_read = false;
bool g_armed = false;
uint32_t g_last = 0;
uint32_t g_changes = 0;
uint32_t g_onlyRace = 0;  // MKW100_WATCH_RACE: arm only in that race of the series (1 = first)
uint32_t g_race = 0;
uint32_t g_lastStage = 0xFFFFFFFF;
std::atomic<uint32_t> g_hits{0};
constexpr uint32_t kMaxHits = 64;

uint32_t ParseHex(const char* s) { return s ? uint32_t(std::strtoul(s, nullptr, 0)) : 0; }

#if defined(MKW100_WRITE_WATCH_DESKTOP)
void* g_handler = nullptr;

void Name(uint64_t rip, char* out, size_t size) {
    if (auto info = FindTranslatedFunctionByHostAddress(uintptr_t(rip)); info && info->name && *info->name) {
        std::snprintf(out, size, "%s+0x%llX", info->name,
                      (unsigned long long)(rip - reinterpret_cast<uint64_t>(info->entryPoint)));
        return;
    }
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(rip), &module) && module) {
        std::snprintf(out, size, "module %p+0x%llX", (void*)module,
                      (unsigned long long)(rip - reinterpret_cast<uint64_t>(module)));
        return;
    }
    std::snprintf(out, size, "0x%llX", (unsigned long long)rip);
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = info->ContextRecord;
    if ((c->Dr6 & 0x7) == 0) return EXCEPTION_CONTINUE_SEARCH;
    c->Dr6 = 0;
    const uint32_t hit = ++g_hits;
    if (hit > (g_range != 0 ? 400u : kMaxHits)) return EXCEPTION_CONTINUE_EXECUTION;
    if (g_range != 0) {
        std::fprintf(stderr, "[write-watch] hit %u: 0x%08X = %08X %08X %08X %08X %08X %08X %08X %08X (thread %lu)\n", hit,
                     g_range, Memory::Read32(g_range), Memory::Read32(g_range + 4), Memory::Read32(g_range + 8),
                     Memory::Read32(g_range + 12), Memory::Read32(g_range + 16), Memory::Read32(g_range + 20),
                     Memory::Read32(g_range + 24), Memory::Read32(g_range + 28), GetCurrentThreadId());
    } else {
        std::fprintf(stderr, "[write-watch] hit %u: word 0x%08X = 0x%08X (thread %lu)\n", hit, g_address,
                     Memory::Read32(g_address), GetCurrentThreadId());
    }
    CONTEXT w = *c;
    const uint64_t rspHigh = w.Rsp + (uint64_t(8) << 20);
    for (int depth = 0; depth < (g_range != 0 ? 8 : 14) && w.Rip > 0x10000; ++depth) {
        char name[256];
        Name(w.Rip, name, sizeof(name));
        std::fprintf(stderr, "[write-watch]   #%d %s\n", depth, name);
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(w.Rip, &imageBase, nullptr);
        const uint64_t prevRsp = w.Rsp;
        if (fn == nullptr) {
            w.Rip = *reinterpret_cast<const uint64_t*>(w.Rsp);
            w.Rsp += 8;
        } else {
            void* handlerData = nullptr;
            DWORD64 establisher = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, w.Rip, fn, &w, &handlerData, &establisher, nullptr);
        }
        if (w.Rsp <= prevRsp || w.Rsp >= rspHigh) break;
    }
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Sets DR0-2 on every thread of the process but the one doing it (a helper, so the game thread
// is a waiting thread that can be suspended).
void ArmAllThreads() {
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    const uint64_t base = reinterpret_cast<uint64_t>(MKW_FLAT_GUEST_BASE);
    const uint32_t offset = g_address & 0x3FFFFFFF;
    uint64_t addresses[4] = {base + g_address, base + (0xC0000000u | offset), base + offset, 0};
    // L0-L2 on; RW = 01 (writes), LEN = 11 (4 bytes) for each.
    uint64_t dr7 = 0x15 | (0xDull << 16) | (0xDull << 20) | (0xDull << 24);
    if (g_range != 0) {  // 3 x 8 bytes from g_range (8-byte aligned): L0-L2, RW 01, LEN 10
        for (int i = 0; i < 3; ++i) addresses[i] = base + g_range + 8u * i;
        dr7 = 0x15 | (0x9ull << 16) | (0x9ull << 20) | (0x9ull << 24);
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    uint32_t armed = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
        if (h == nullptr) continue;
        if (SuspendThread(h) != DWORD(-1)) {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(h, &c)) {
                c.Dr0 = addresses[0];
                c.Dr1 = addresses[1];
                c.Dr2 = addresses[2];
                c.Dr3 = addresses[3];
                c.Dr7 = dr7;
                armed += SetThreadContext(h, &c) ? 1 : 0;
            }
            ResumeThread(h);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    std::fprintf(stderr, "[write-watch] armed on %u threads\n", armed);
    std::fflush(stderr);
}
#endif

} // namespace write_watch

namespace write_watch_trap {
#if defined(MKW100_WRITE_WATCH_DESKTOP)
struct PageState { uint32_t refs = 0; DWORD old = 0; };
std::mutex g_mutex;
std::unordered_map<uint64_t, PageState> g_pages;   // host page -> trap references
std::unordered_set<uint32_t> g_words;              // trapped guest words (canonical 0x8/0x9 addresses)
thread_local uint64_t t_stepping = 0;               // the page this thread writes through, 0 when none
thread_local uint32_t t_context = 0;                // WriteWatch::SetContext
std::atomic<uint32_t> g_logged{0}, g_heapWrites{0};
void* g_handler = nullptr;

uint32_t Canonical(uint32_t guest) {
    if (guest >= 0xC0000000u) guest -= 0x40000000u;       // uncached alias
    else if (guest < 0x40000000u) guest |= 0x80000000u;   // physical alias
    return guest;
}

bool HeapCode(const char* name) {
    return std::strncmp(name, "MEM_", 4) == 0 || std::strncmp(name, "func_8019", 9) == 0 ||
           std::strstr(name, "ExpHeap") != nullptr || std::strncmp(name, "func_80226", 10) == 0;
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    CONTEXT* c = info->ContextRecord;
    if (code == EXCEPTION_SINGLE_STEP && t_stepping != 0) {
        const uint64_t page = t_stepping;
        t_stepping = 0;
        {
            std::lock_guard lock(g_mutex);
            if (auto it = g_pages.find(page); it != g_pages.end() && it->second.refs != 0) {
                DWORD was = 0;
                VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_READONLY, &was);
            }
        }
        c->EFlags &= ~0x100u;
        return (c->Dr6 & 0x7) != 0 ? EXCEPTION_CONTINUE_SEARCH : EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != EXCEPTION_ACCESS_VIOLATION || info->ExceptionRecord->NumberParameters < 2 ||
        info->ExceptionRecord->ExceptionInformation[0] != 1) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const uint64_t host = info->ExceptionRecord->ExceptionInformation[1];
    const uint64_t page = host & ~uint64_t(0xFFF);
    const uint64_t base = reinterpret_cast<uint64_t>(MKW_FLAT_GUEST_BASE);
    bool trappedWord = false;
    {
        std::lock_guard lock(g_mutex);
        if (g_pages.find(page) == g_pages.end()) return EXCEPTION_CONTINUE_SEARCH;
        if (host >= base && host - base < 0x100000000ull) {
            const uint32_t guest = Canonical(uint32_t(host - base));
            trappedWord = g_words.count(guest & ~3u) != 0;
        }
        DWORD was = 0;
        VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_READWRITE, &was);
    }
    if (trappedWord) {
        char names[6][256] = {};
        CONTEXT w = *c;
        int depth = 0;
        const uint64_t rspHigh = w.Rsp + (uint64_t(8) << 20);
        for (; depth < 6 && w.Rip > 0x10000; ++depth) {
            write_watch::Name(w.Rip, names[depth], sizeof(names[depth]));
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(w.Rip, &imageBase, nullptr);
            const uint64_t prevRsp = w.Rsp;
            if (fn == nullptr) {
                w.Rip = *reinterpret_cast<const uint64_t*>(w.Rsp);
                w.Rsp += 8;
            } else {
                void* handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, w.Rip, fn, &w, &handlerData, &establisher, nullptr);
            }
            if (w.Rsp <= prevRsp || w.Rsp >= rspHigh) { ++depth; break; }
        }
        bool heap = false;
        for (int i = 0; i < depth && i < 4; ++i) heap = heap || HeapCode(names[i]);
        if (heap) {
            ++g_heapWrites;
        } else if (++g_logged <= 60) {
            const uint32_t guest = Canonical(uint32_t(host - base));
            std::fprintf(stderr, "[heap-trap] write %u to sealed word 0x%08X (byte 0x%08X, word now %08X, thread %lu)\n",
                         g_logged.load(), guest & ~3u, guest, Memory::Read32(guest & ~3u), GetCurrentThreadId());
            for (int i = 0; i < depth; ++i) std::fprintf(stderr, "[heap-trap]   #%d %s\n", i, names[i]);
            const uint32_t m = t_context;
            if (m >= 0x80000000u && m < 0x9FFFFFF0u) {
                std::fprintf(stderr, "[heap-trap]   model 0x%08X: vt %08X +4 %08X +8 %08X, header %08X %08X %08X %08X\n", m,
                             Memory::Read32(m), Memory::Read32(m + 4), Memory::Read32(m + 8), Memory::Read32(m - 0x10),
                             Memory::Read32(m - 0xC), Memory::Read32(m - 8), Memory::Read32(m - 4));
                std::fprintf(stderr, "[heap-trap]   model words:");
                for (uint32_t o = 0; o < 0x100; o += 4) std::fprintf(stderr, " %08X", Memory::Read32(m + o));
                std::fprintf(stderr, "\n");
            }
            std::fflush(stderr);
        }
    }
    t_stepping = page;
    c->EFlags |= 0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

void Protect(uint64_t page, bool on) {
    auto& state = g_pages[page];
    if (on) {
        if (state.refs++ == 0) VirtualProtect(reinterpret_cast<void*>(page), 0x1000, PAGE_READONLY, &state.old);
        return;
    }
    if (state.refs == 0) return;
    if (--state.refs == 0) {
        DWORD was = 0;
        VirtualProtect(reinterpret_cast<void*>(page), 0x1000, state.old ? state.old : PAGE_READWRITE, &was);
        g_pages.erase(page);
    }
}
#endif
} // namespace write_watch_trap

namespace WriteWatch {
void SetContext(uint32_t guest) {
#if defined(MKW100_WRITE_WATCH_DESKTOP)
    write_watch_trap::t_context = guest;
#else
    (void)guest;
#endif
}

void TrapWords(uint32_t guest, uint32_t words, bool on) {
#if defined(MKW100_WRITE_WATCH_DESKTOP)
    namespace wt = write_watch_trap;
    static std::once_flag added;
    std::call_once(added, [] { wt::g_handler = AddVectoredExceptionHandler(1, wt::Handler); });
    const uint64_t base = reinterpret_cast<uint64_t>(MKW_FLAT_GUEST_BASE);
    std::lock_guard lock(wt::g_mutex);
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t word = (guest & ~3u) + 4 * i;
        if (on) wt::g_words.insert(word); else wt::g_words.erase(word);
    }
    // The pages under the first and last word, in each of the three views.
    std::unordered_set<uint64_t> pages;
    for (const uint32_t at : {guest & ~3u, (guest & ~3u) + 4 * (words ? words - 1 : 0)}) {
        const uint32_t offset = at & 0x3FFFFFFFu;
        for (const uint32_t view : {at, 0xC0000000u | offset, offset}) pages.insert((base + view) & ~uint64_t(0xFFF));
    }
    for (const uint64_t page : pages) wt::Protect(page, on);
#else
    (void)guest;
    (void)words;
    (void)on;
#endif
}

void LogHostStack(int depth) {
#if defined(MKW100_WRITE_WATCH_DESKTOP)
    void* frames[24] = {};
    const USHORT count = RtlCaptureStackBackTrace(1, USHORT(depth < 24 ? depth : 24), frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        char name[256];
        write_watch::Name(reinterpret_cast<uint64_t>(frames[i]), name, sizeof(name));
        RT_LOGF("heap-guard", "  #%u %s\n", unsigned(i), name);
    }
#else
    (void)depth;
#endif
}

void ArmRange(uint32_t guest) {
    namespace ww = write_watch;
#if defined(MKW100_WRITE_WATCH_DESKTOP)
    ww::g_range = guest & ~7u;
    std::fprintf(stderr, "[write-watch] watching 24 bytes from 0x%08X\n", ww::g_range);
    if (ww::g_handler == nullptr) ww::g_handler = AddVectoredExceptionHandler(1, ww::Handler);
    std::thread(ww::ArmAllThreads).join();
#else
    (void)guest;
#endif
}

void RaceFrame(uint32_t raceinfo) {
    namespace ww = write_watch;
    if (!ww::g_read) {
        ww::g_read = true;
        ww::g_address = ww::ParseHex(std::getenv("MKW100_WATCH_WRITE")) & ~3u;
        if (const char* arm = std::getenv("MKW100_WATCH_ARM")) { ww::g_arm = ww::ParseHex(arm); ww::g_hasArm = true; }
        ww::g_onlyRace = ww::ParseHex(std::getenv("MKW100_WATCH_RACE"));
        if (ww::g_address) {
            std::fprintf(stderr, "[write-watch] watching 0x%08X%s\n", ww::g_address, ww::g_hasArm ? " (arms on value)" : "");
            ww::g_last = Memory::Read32(ww::g_address);
        }
    }
    if (ww::g_address == 0) return;
    const uint32_t stage = Memory::Read32(raceinfo + 0x28);
    if (stage < 2 && (ww::g_lastStage == 0xFFFFFFFF || ww::g_lastStage >= 2)) {
        ++ww::g_race;
        std::fprintf(stderr, "[write-watch] race %u begins\n", ww::g_race);
    }
    ww::g_lastStage = stage;
    const uint32_t value = Memory::Read32(ww::g_address);
    if (value != ww::g_last && ww::g_changes < 200) {
        ++ww::g_changes;
        std::fprintf(stderr, "[write-watch] frame %u stage %u: 0x%08X -> 0x%08X\n", Memory::Read32(raceinfo + 0x20),
                     Memory::Read32(raceinfo + 0x28), ww::g_last, value);
        std::fflush(stderr);
    }
    ww::g_last = value;
#if defined(MKW100_WRITE_WATCH_DESKTOP)
    if (ww::g_armed || (ww::g_hasArm && value != ww::g_arm)) return;
    if (ww::g_onlyRace != 0 && ww::g_race != ww::g_onlyRace) return;
    ww::g_armed = true;
    if (ww::g_handler == nullptr) ww::g_handler = AddVectoredExceptionHandler(1, ww::Handler);
    std::thread(ww::ArmAllThreads).join();
#else
    (void)raceinfo;
#endif
}
} // namespace WriteWatch
