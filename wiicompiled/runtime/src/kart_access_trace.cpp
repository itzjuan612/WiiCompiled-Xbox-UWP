// mkw100 analysis builds (MKW100_ACCESS_TRACE): what the karts of one update loop touch of each other.
//
// For every guest byte a kart touches, a table keeps the last kart that wrote it and which karts read it, for
// one loop of one frame. In the order the game runs them, a conflict is one of
//   RAW  a kart reads what an earlier kart wrote in this loop: a real dependency. The later kart has to wait
//        for the earlier one, or the race comes out differently.
//   WAR  a kart writes what an earlier kart read: running them at the same time could hand the earlier one a
//        value from its future.
//   WW   two karts write the same place and nobody else's value is read there: scratch memory that every
//        thread needs its own copy of.
// Places are grouped by the code that makes the later access. scripts/mkw100/kart_trace_report.py names it.

#include "guest_abi/access_trace.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <execinfo.h>
#include <mach-o/dyld.h>
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace AccessTrace {

constinit thread_local int t_kart = -1;

namespace {

constexpr int kTraceFrames = 6;
constexpr uint32_t kStackSize = 0x10000;  // more than the game thread's stack goes below the kart loops
constexpr int kNone = -1, kSeveral = -2;

struct Touched {  // one guest byte in the current phase
    uint32_t address = 0;
    uint32_t epoch = 0;  // another epoch: the slot is free
    int32_t writer = kNone;
    int32_t reader = kNone;  // kSeveral: more than one
    int32_t readerBefore = kNone;  // plan check: the reader before the last
    int32_t holder = kNone;        // the last kart that touched it while it had the floor (KartHolds)
};

enum Kind { kRaw, kWar, kWw, kKinds };
constexpr const char* kKindNames[kKinds] = {"RAW", "WAR", "WW"};

struct PlaceKey {
    int phase;
    int kind;
    std::array<uintptr_t, kTraceFrames> pcs;
    bool operator<(const PlaceKey& o) const { return std::tie(phase, kind, pcs) < std::tie(o.phase, o.kind, o.pcs); }
};
struct Place {
    uint64_t count = 0;
    uint32_t loop = 0;  // the first
    uint32_t lo = ~0u, hi = 0;
    std::set<std::pair<int, int>> pairs;  // (earlier kart, later kart), up to kMaxPairs
};
constexpr size_t kMaxPairs = 4096;

// Only the game thread runs karts, so none of this is locked.
std::vector<Touched> g_table(1u << 22);
uint32_t g_epoch = 0, g_used = 0;
int g_phase = 0;
uint32_t g_stackTop = 0;
uint64_t g_accesses[2][2] = {};  // phase, write
std::map<PlaceKey, Place> g_places;

Touched* FindSlot(std::vector<Touched>& table, uint32_t address) {
    const size_t mask = table.size() - 1;
    size_t i = (address * 0x9E3779B1u) >> 7 & mask;
    while (table[i].epoch == g_epoch && table[i].address != address) i = (i + 1) & mask;
    return &table[i];
}

void GrowTable() {
    std::vector<Touched> bigger(g_table.size() * 2);
    for (const Touched& t : g_table) {
        if (t.epoch == g_epoch) *FindSlot(bigger, t.address) = t;
    }
    g_table.swap(bigger);
}

// MKW100_TEST_KART_TRACE_ONE=<kart>: only what this kart reads that another kart of the loop wrote before or writes later.
int OnlyKart() {
    static const int kart = [] {
        const char* v = std::getenv("MKW100_TEST_KART_TRACE_ONE");
        return v != nullptr ? std::atoi(v) : -1;
    }();
    return kart;
}

const uint8_t* g_ordered = nullptr;  // KartPlan; null: every conflict counts
uint32_t g_orderedCount = 0;
std::pair<uint32_t, uint32_t> g_held[16];  // KartHolds: address, size
int g_heldCount = 0;
int g_waited = kNone;  // the kart that has waited for all before it
bool g_checked = false;
uint32_t g_loop = 0;                 // recorded loops so far, for the first place a conflict turns up

// Karts on several threads: is `earlier` done before the running kart gets here?
bool Ordered(int earlier) { return g_waited == t_kart || g_ordered[size_t(t_kart) * g_orderedCount + size_t(earlier)] != 0; }

#ifdef __APPLE__
// The return addresses above `skip` frames, as the program file has them.
[[gnu::noinline]] void CallersInFile(int skip, uintptr_t* pcs) {
    void* frames[kTraceFrames + 3] = {};
    const int n = backtrace(frames, skip + kTraceFrames);
    static const auto slide = uintptr_t(_dyld_get_image_vmaddr_slide(0));
    for (int i = skip; i < n; ++i) pcs[i - skip] = reinterpret_cast<uintptr_t>(frames[i]) - slide;
}
#endif

struct Stack { uintptr_t pcs[kTraceFrames]; };
std::map<uint32_t, Stack> g_onlyReads;  // the code of that kart's first read of each byte, in this phase

bool Conflict(int kind, int earlier, uint32_t address) {
    if (g_ordered != nullptr && (earlier < 0 || Ordered(earlier))) return false;
    if (const int only = OnlyKart(); only >= 0 && !(kind == kRaw && t_kart == only) && !(kind == kWar && earlier == only)) return false;
    PlaceKey key{g_phase, kind, {}};
#ifdef _WIN32
    void* frames[kTraceFrames] = {};
    // Past this function and KartAccess.
    const USHORT n = RtlCaptureStackBackTrace(2, USHORT(kTraceFrames), frames, nullptr);
    static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    for (USHORT i = 0; i < n; ++i) key.pcs[i] = reinterpret_cast<uintptr_t>(frames[i]) - base + 0x140000000ull;
#elif defined(__APPLE__)
    CallersInFile(3, key.pcs.data());  // past these two functions and KartAccess
#endif
    if (OnlyKart() >= 0 && kind == kWar) {  // the reader's code, not the writer's
        const Stack& read = g_onlyReads[address];
        std::copy(std::begin(read.pcs), std::end(read.pcs), std::begin(key.pcs));
    }
    Place& p = g_places[key];
    if (p.count++ == 0) p.loop = g_loop;
    p.lo = std::min(p.lo, address);
    p.hi = std::max(p.hi, address);
    if (p.pairs.size() < kMaxPairs) p.pairs.emplace(earlier, t_kart);
    return true;
}

}  // namespace

void KartPhase(int phase, uint32_t stackTop) {
    g_phase = phase;
    g_stackTop = stackTop;
    ++g_epoch;
    ++g_loop;
    g_waited = kNone;
    g_used = 0;
    g_onlyReads.clear();
}

// The next two are for kart_loops.cpp alone, which declares them itself. KartOrdered: the running kart has waited for all before it.
// KartPlan: ordered[later * count + earlier] != 0: `later` waits for `earlier`; null: no check.
void KartOrdered() { g_waited = t_kart; }
// For kart_gates.cpp: from now on the running kart alone has this memory; null: no longer. What it does there is in no order.
void KartHolds(const std::pair<uint32_t, uint32_t>* memory, int count) {
    g_heldCount = 0;
    for (int i = 0; i < count && memory != nullptr; ++i) g_held[g_heldCount++] = memory[i];
}
void KartPlan(const uint8_t* ordered, uint32_t count) {
    g_ordered = ordered;
    g_checked |= ordered != nullptr;
    g_orderedCount = count;
}

void KartAccess(uint32_t address, uint32_t size, bool isWrite) {
    if (g_ordered != nullptr && address - 0xF0000000u < 0x400000u) return;  // each thread's own stack and scratch (kart_loops.cpp)
    // The guest stack is each thread's own. For one kart (MKW100_TEST_KART_TRACE_ONE): does it read there what another kart left?
    const bool stack = g_stackTop - address <= kStackSize;
    if (stack && OnlyKart() < 0) return;
    const int kart = t_kart;
    ++g_accesses[g_phase & 1][isWrite];
    bool told[kKinds] = {};  // one conflict of a kind per access, not per byte
    bool held = false;
    for (int i = 0; i < g_heldCount; ++i) held |= address - g_held[i].first < g_held[i].second;
    for (uint32_t a = address; a < address + size; ++a) {
        if (g_used * 2 > g_table.size()) GrowTable();
        Touched& t = *FindSlot(g_table, a);
        if (t.epoch != g_epoch) {
            t = {a, g_epoch, kNone, kNone};
            ++g_used;
        }
        if (held) {  // one kart at a time: only touching it without the floor is a conflict
            if (t.writer != kNone && t.writer != kart && !told[kRaw]) told[kRaw] = Conflict(kRaw, t.writer, a);
            if (isWrite && t.reader != kNone && t.reader != kart && !told[kWar]) told[kWar] = Conflict(kWar, t.reader, a);
            t.holder = kart;
            continue;
        }
        if (t.holder != kNone && t.holder != kart && !told[kRaw]) told[kRaw] = Conflict(kRaw, t.holder, a);
        const bool otherWrote = t.writer != kNone && t.writer != kart;
        if (isWrite) {
            const bool otherRead = t.reader != kNone && t.reader != kart;
            if (g_ordered != nullptr) {
                if (t.readerBefore != kNone && t.readerBefore != kart && !told[kWar]) told[kWar] = Conflict(kWar, t.readerBefore, a);
            }
            if (otherRead && !stack && !told[kWar]) told[kWar] = Conflict(kWar, t.reader, a);
            if (otherWrote && !told[kWw]) told[kWw] = Conflict(kWw, t.writer, a);
            t.writer = kart;
        } else {
            // A kart that wrote the byte itself is its last writer here, so this value is another kart's.
            if (otherWrote && !told[kRaw]) told[kRaw] = Conflict(kRaw, t.writer, a);
            if (const int only = OnlyKart(); only >= 0) {
                if (kart != only || t.reader == only) continue;
                t.reader = only;
#ifdef _WIN32
                void* frames[kTraceFrames] = {};
                const USHORT n = RtlCaptureStackBackTrace(1, USHORT(kTraceFrames), frames, nullptr);
                static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                Stack& read = g_onlyReads[a];
                for (USHORT i = 0; i < n; ++i) read.pcs[i] = reinterpret_cast<uintptr_t>(frames[i]) - base + 0x140000000ull;
#elif defined(__APPLE__)
                CallersInFile(2, g_onlyReads[a].pcs);
#endif
                continue;
            }
            if (g_ordered != nullptr) {
                if (t.reader != kart) t.readerBefore = t.reader, t.reader = kart;
                continue;
            }
            t.reader = t.reader == kNone || t.reader == kart ? kart : kSeveral;
        }
    }
}

void KartDump(uint32_t frames, uint32_t karts) {
    if (!kEnabled) return;
    std::printf("[kart-trace] frames %u karts %u accesses sub %llu/%llu physics %llu/%llu (read/write) places %zu\n", frames, karts,
                static_cast<unsigned long long>(g_accesses[0][0]), static_cast<unsigned long long>(g_accesses[0][1]),
                static_cast<unsigned long long>(g_accesses[1][0]), static_cast<unsigned long long>(g_accesses[1][1]), g_places.size());
    for (const auto& [key, p] : g_places) {
        std::printf("[kart-trace] phase %d %s count %llu pairs %zu%s addresses %08x..%08x pc", key.phase, kKindNames[key.kind],
                    static_cast<unsigned long long>(p.count), p.pairs.size(), p.pairs.size() == kMaxPairs ? "+" : "", p.lo, p.hi);
        for (uintptr_t pc : key.pcs) std::printf(" %llx", static_cast<unsigned long long>(pc));
        if (OnlyKart() >= 0 || g_checked) {
            std::printf(" | karts");
            int left = 12;
            for (const auto& [earlier, later] : p.pairs) if (left-- > 0) std::printf(" %d>%d", earlier, later);
            if (g_checked) std::printf(" loop %u", p.loop);
        }
        std::printf("\n");
    }
    std::fflush(stdout);
}

}  // namespace AccessTrace
