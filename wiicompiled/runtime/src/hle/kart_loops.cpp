// mkw100: Kart::Manager::Update (0x8058FFE8) as native loops, the karts on several threads.
//
// The game updates its karts in three loops: a reset, Kart::Player::UpdateKartSub (0x8058EEB4: input, AI,
// movement) for every kart, then Kart::Player::Update2 (0x8058EEBC: physics, course and kart collision) for
// every kart. The last two are half of the game thread in the biggest races (docs/mkw100/parallel-karts.md). Here
// they run from native code in the same order with the same calls, so that
//  - an MKW100_ACCESS_TRACE build knows which kart every guest access belongs to and can list what karts
//    touch of each other (kart_access_trace.cpp);
//  - karts that do not touch each other can run on several threads.
//
// How the loops run on several threads (kart_workers.h keeps every kart's view that of the game's order):
//  - Which karts wait for which: EntityManager_KartPairs. A kart moves another one only after the search, or through an item or a
//    course object both are at. In the first loop CPU drivers also look at karts elsewhere: KartLoops_DriverPairs.
//  - UpdateSlipStream (0x80586FA8) looks at every kart, but only for the kart that Raceinfo +0x38 names: that one runs alone.
//  - A helper thread has its own CPU context, guest stack, search results and copy of the scratch memory (kart_scratch.h).
//  - Sounds, effects, items and random numbers wait for the karts before; one kart at a time asks a moving floor (kart_gates.cpp).
//  - A CPU driver at a route point asks where on the road all others are heading (0x8073C394): KartLoops_RoutePlace answers from notes.
//  - Karts can share scene lights (light_pool.cpp) and changing one's models calls the game, so lights are set after the loop.
//  - The last kart runs on the game's thread after all others, so shared scratch memory ends up as the game leaves it.
//  - Two karts that both touch a third one keep their order too (KartLoops_Neighbours): float sums in another order differ.
//  - The search for shared memory (kart_access_trace.cpp) covered parts of one race with 255 karts. A gap it did not meet would
//    show more often with more karts. Online the loops stay on one thread, always.
// MKW100_TEST_KART_PHASES=1/2/3: only the first loop / the second / both (default) in parallel.
//
// On by default ([local_vs] several_cores, F10). It runs where KartLoops_MayShare says so: offline GP and VS races of more than 12 in
// the base game. Everywhere else the game's own function runs.
// Tests: MKW100_TEST_KART_THREADS=<n> sets the number of threads, 1 for none; MKW100_TEST_KART_LOOPS=1 runs the native loops on one
// thread (the race must come out the same); an MKW100_ACCESS_TRACE build always uses them, and records race frames as
// MKW100_TEST_KART_TRACE says.

#include "abi_bridge.h"
#include "guest_abi/access_trace.h"
#include "hle/chaos.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "hle_stubs.h"
#include "light_pool.h"
#include "local_vs.h"
#include "memory.h"
#include "mod_build.h"
#include "netplay.h"
#include "runtime_log.h"
#include "teams.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

void GxSendKartDmaWrites();  // gx_objects.cpp

[[clang::require_constant_initialization]] thread_local uint32_t t_kartScratch = 0;  // guest_abi/kart_scratch.h

namespace AccessTrace {  // kart_access_trace.cpp
void KartPlan(const uint8_t* ordered, uint32_t count);
void KartOrdered();
}  // namespace AccessTrace
// entity_manager.cpp
void EntityManager_OwnResults(int thread, bool on);
void EntityManager_KartPairs(const std::vector<uint32_t>& units, std::vector<std::pair<uint32_t, uint32_t>>& pairs);
// kart_gates.cpp
void KartGates_BeginFloors(CpuContext* ctx, uint32_t karts);
void KartGates_NoteClouds(uint32_t karts);
void KartGates_EndFloors();
void KartSums_Note(uint32_t phase, uint32_t players, uint32_t count);  // kart_sums.cpp, tests only
void ScnGroups_Check();                                                 // scene_groups.cpp, tests only

void OS_HLE_RescheduleAfterKartLoop(CpuContext* cpu);  // os_scheduler.cpp

namespace {

constexpr uint32_t KartLoops_Players = 0x20;           // Kart::Manager: Kart::Player**
constexpr uint32_t KartLoops_Count = 0x24;             // u8, kept wide past 255
constexpr uint32_t KartLoops_FrameSize = 0x30;         // the guest function's stack frame
constexpr uint32_t KartLoops_PowTimer = 0x809C189A;    // s16, counted down by Kart::Damage::UpdatePOWParams
constexpr uint32_t KartLoops_PowActive = 0x809C1898;   // u8
constexpr uint32_t KartLoops_CameraMgr = 0x809C19B8;   // RaceCameraMgr*
constexpr uint32_t KartLoops_Raceinfo = 0x809BD730;    // Raceinfo*: race frames at +0x20

std::atomic<bool> g_kartAllowed{true};

// How many threads run karts. More than six gained nothing (docs/mkw100/parallel-karts.md), and the graphics thread and the sound need
// a core too: of the real cores, taken as half of the threads the PC has, one stays free. The trace build notes who touches what in
// the game's order, so it stays on one thread.
int KartLoops_Threads() {
    static const int forced = [] {
        const char* v = std::getenv("MKW100_TEST_KART_THREADS");
        return AccessTrace::kEnabled ? 1 : v == nullptr ? 0 : std::clamp(std::atoi(v), 1, 16);
    }();
    static const int available = int(std::thread::hardware_concurrency()) / 2 - 1;
    const int own = std::clamp(available, 1, LocalVs::LargeField() ? 11 : 6);
    return forced != 0 ? forced : g_kartAllowed.load() ? own : 1;
}
// MKW100_TEST_KART_TRACE_PLAN=1 in the recorder build: the loops as a helper thread runs them, but on this one, in order; recorded
// are only accesses of two karts that neither the plan nor a wait keeps in order. Each is a possible difference between runs.
bool KartLoops_CheckPlan() {
    static const bool check = AccessTrace::kEnabled && std::getenv("MKW100_TEST_KART_TRACE_PLAN") != nullptr;
    return check;
}
bool KartLoops_Parallel(int phase) {
    static const int phases = [] {
        const char* v = std::getenv("MKW100_TEST_KART_PHASES");
        return v != nullptr ? std::atoi(v) : 3;
    }();
    return (KartLoops_Threads() > 1 || KartLoops_CheckPlan()) && (phases >> phase & 1) != 0;
}

bool KartLoops_Forced() {
    static const bool on = [] {
        const char* v = std::getenv("MKW100_TEST_KART_LOOPS");
        return AccessTrace::kEnabled || (v != nullptr && std::atoi(v) > 0);
    }();
    return on;
}

// Whether this frame is recorded: MKW100_TEST_KART_TRACE=<first race frame>,<every>,<how many>.
struct KartTracePlan {
    uint32_t first = 300, every = 120, frames = 10, done = 0;
};
KartTracePlan& KartLoops_Plan() {
    static KartTracePlan plan = [] {
        KartTracePlan p;
        if (const char* v = std::getenv("MKW100_TEST_KART_TRACE")) std::sscanf(v, "%u,%u,%u", &p.first, &p.every, &p.frames);
        if (p.every == 0) p.every = 1;
        return p;
    }();
    return plan;
}
bool KartLoops_RecordFrame() {
    if (!AccessTrace::kEnabled) return false;
    const KartTracePlan& p = KartLoops_Plan();
    const uint32_t info = Memory::Read32(KartLoops_Raceinfo);
    const uint32_t frame = Memory::IsObjectRam(info) ? Memory::Read32(info + 0x20) : 0;
    return p.done < p.frames && frame >= p.first && (frame - p.first) % p.every == 0;
}

// One of the game's two loops. The guest reads the count again for every kart, and so does this.
template <typename Call>
void KartLoops_ForEach(CpuContext* ctx, uint32_t mgr, bool record, int phase, uint32_t returnAddress, Call call) {
    const uint32_t players = Memory::Read32(mgr + KartLoops_Players);
    if (record) AccessTrace::KartPhase(phase, ctx->gpr[1]);
    for (uint32_t i = 0; i < WideBytes::Read(mgr + KartLoops_Count); ++i) {
        ctx->gpr[3] = Memory::Read32(players + 4 * i);
        ctx->lr = returnAddress;
        if (record) AccessTrace::KartBegin(int(i));
        call(ctx);
        if (record) AccessTrace::KartEnd();
    }
}

using KartLoops_Guest = void (*)(CpuContext*);

// Guest memory of the helper threads (region MKW100_KART_THREADS in memory.cpp), 128 KiB each: at the bottom their copy of the memory the
// karts' code keeps between two calls (kart_scratch.h), above it the stack.
constexpr uint32_t kThreadMemory = 0xF0000000, kThreadMemoryEach = 0x20000;
constexpr uint32_t kScratchFrom = 0x809C18D8;                            // sits at +0x8D8 of a thread's memory
// Objects the code reaches through a pointer at a fixed address and keeps notes in. Their own sit behind the scratch memory.
constexpr uint32_t kCourseMgr = 0x809C2F44, kCourseMgrSize = 0x14, kOwnCourseMgr = 0x4400;    // the soft wall it collects for
constexpr uint32_t kObjectsMgr = 0x809C4330, kObjectsMgrSize = 0x160, kOwnObjectsMgr = 0x4420;  // the course objects a kart hits:
constexpr std::pair<uint32_t, uint32_t> kOwnHitLists[] = {{0x40, 0x4600}, {0x44, 0x4A00}, {0x48, 0x5400}};  // 200 of 4, 12, 4 bytes
constexpr std::pair<uint32_t, uint32_t> kScratch[] = {{0x809C18D8, 0x4}, {0x809C38D8, 0x30C}, {0x809C44F8, 0x40}};
constexpr uint32_t kScratchClosest = 0x809C3BDC;                         // points into the second
constexpr uint32_t kKclManager = 0x809C3C10, kKclManagerSize = 0x10, kKclSize = 0x2A4;
constexpr uint32_t kOwnKclManager = 0x4000, kOwnKcl = 0x4100;

// What is there as the loop begins, taken by the game's thread before any kart runs: a kart may read what the last one before the
// loop left behind.
struct KartLoops_Scratch {
    uint8_t fixed[3][0x30C];
    uint8_t manager[kKclManagerSize], kcl[kKclSize];  // the map's collision: the triangles near the last place it was asked about
    uint8_t course[kCourseMgrSize], objects[kObjectsMgrSize];
    uint32_t closest, managerAt, kclAt, courseAt, objectsAt;  // where they were; 0: none
};
KartLoops_Scratch g_kartScratch;

void KartLoops_TakeScratch(KartLoops_Scratch& t) {
    for (size_t i = 0; i < std::size(kScratch); ++i) std::memcpy(t.fixed[i], Memory::GetPointer(kScratch[i].first, kScratch[i].second), kScratch[i].second);
    t.closest = Memory::Read32(kScratchClosest);
    t.managerAt = Memory::Read32(kKclManager);
    if (!Memory::IsObjectRam(t.managerAt)) t.managerAt = 0;
    t.kclAt = t.managerAt != 0 ? Memory::Read32(t.managerAt) : 0;
    if (!Memory::IsObjectRam(t.kclAt)) t.kclAt = 0;
    if (t.managerAt != 0) std::memcpy(t.manager, Memory::GetPointer(t.managerAt, kKclManagerSize), kKclManagerSize);
    if (t.kclAt != 0) std::memcpy(t.kcl, Memory::GetPointer(t.kclAt, kKclSize), kKclSize);
    t.courseAt = Memory::Read32(kCourseMgr);
    if (!Memory::IsObjectRam(t.courseAt)) t.courseAt = 0;
    if (t.courseAt != 0) std::memcpy(t.course, Memory::GetPointer(t.courseAt, kCourseMgrSize), kCourseMgrSize);
    t.objectsAt = Memory::Read32(kObjectsMgr);
    if (!Memory::IsObjectRam(t.objectsAt)) t.objectsAt = 0;
    if (t.objectsAt != 0) std::memcpy(t.objects, Memory::GetPointer(t.objectsAt, kObjectsMgrSize), kObjectsMgrSize);
}

// Back to where it was taken from.
void KartLoops_PutScratchBack(const KartLoops_Scratch& t) {
    const auto put = [](uint32_t to, const uint8_t* from, uint32_t size) { if (to != 0) std::memcpy(Memory::GetPointer(to, size), from, size); };
    for (size_t i = 0; i < std::size(kScratch); ++i) put(kScratch[i].first, t.fixed[i], kScratch[i].second);
    put(t.managerAt, t.manager, kKclManagerSize);
    put(t.kclAt, t.kcl, kKclSize);
    put(t.courseAt, t.course, kCourseMgrSize);
    put(t.objectsAt, t.objects, kObjectsMgrSize);
}

// A helper thread's copies. `own`: its memory.
void KartLoops_GiveScratch(uint32_t own) {
    const KartLoops_Scratch& t = g_kartScratch;
    const uint32_t delta = own + (kScratchFrom & 0xFFF) - kScratchFrom;
    const auto put = [](uint32_t to, const uint8_t* from, uint32_t size) { std::memcpy(Memory::GetPointer(to, size), from, size); };
    for (size_t i = 0; i < std::size(kScratch); ++i) put(kScratch[i].first + delta, t.fixed[i], kScratch[i].second);
    if (t.closest - kScratch[1].first < kScratch[1].second) Memory::Write32(kScratchClosest + delta, t.closest + delta);
    Memory::Write32(kKclManager + delta, t.managerAt != 0 ? own + kOwnKclManager : 0);
    if (t.managerAt != 0) put(own + kOwnKclManager, t.manager, kKclManagerSize);
    if (t.kclAt != 0) {
        put(own + kOwnKcl, t.kcl, kKclSize);
        Memory::Write32(own + kOwnKclManager, own + kOwnKcl);
        for (const uint32_t at : {0x68u, 0x28Cu, 0x290u}) {  // pointers into itself
            const uint32_t inside = Memory::Read32(own + kOwnKcl + at) - t.kclAt;
            if (inside < kKclSize) Memory::Write32(own + kOwnKcl + at, own + kOwnKcl + inside);
        }
    }
    Memory::Write32(kCourseMgr + delta, t.courseAt != 0 ? own + kOwnCourseMgr : 0);
    if (t.courseAt != 0) put(own + kOwnCourseMgr, t.course, kCourseMgrSize);
    Memory::Write32(kObjectsMgr + delta, t.objectsAt != 0 ? own + kOwnObjectsMgr : 0);
    if (t.objectsAt != 0) {
        put(own + kOwnObjectsMgr, t.objects, kObjectsMgrSize);
        for (const auto& [field, list] : kOwnHitLists) Memory::Write32(own + kOwnObjectsMgr + field, own + list);
    }
    t_kartScratch = delta;
}

struct KartLoops_Shared {
    CpuContext start;            // the game thread's as the loop begins
    uint32_t players, returnAddress;
    KartLoops_Guest call;
    uint32_t hostFp;
};
KartLoops_Shared g_kartLoop;
struct alignas(64) KartLoops_Helper {
    CpuContext ctx;
    std::optional<CpuContextScope> scope;
};
KartLoops_Helper g_kartHelpers[32];
CpuContext* g_kartGameCtx = nullptr;

void KartLoops_Around(void*, int thread, bool begin) {
    if (thread == 0) return;
    KartLoops_Helper& h = g_kartHelpers[thread];
    if (begin) {
        h.ctx = g_kartLoop.start;
        h.ctx.gpr[1] = kThreadMemory + kThreadMemoryEach * uint32_t(thread + 1) - 0x100;
        Memory::Write32(h.ctx.gpr[1], 0);  // the end of the back chain
        MkwSetHostFpControl(g_kartLoop.hostFp);
        h.scope.emplace(&h.ctx);
        KartLoops_GiveScratch(kThreadMemory + kThreadMemoryEach * uint32_t(thread));
    } else {
        t_kartScratch = 0;
        h.scope.reset();
    }
    EntityManager_OwnResults(thread, begin);
}

// AI::EnemyRouteHolder's list of all racers' AI::EnemyRouteController, as 0x8073C394 reads it: which route point each heads for,
// where on the road's width, and whether that counts yet. `before`: as the loop begins, what a kart sees of the ones after it;
// `after`: noted as each kart is done, what it sees of the ones before it.
struct KartLoops_Route { uint8_t point, counts; float offset; };
struct KartLoops_Routes {
    uint32_t holder = 0;                 // 0: not in use
    std::vector<uint32_t> controllers;
    std::vector<KartLoops_Route> before, after;
};
KartLoops_Routes g_kartRoutes;
constexpr uint32_t KartLoops_AiMgr = 0x809C2BE8;       // AI::Manager*: racers +0x14, controllers +0x24, humans' +0x54, route +0x88
uint32_t KartLoops_AiController(uint32_t ai, uint32_t field, uint32_t i) {
    const uint32_t base = i < ArrayOverflow::kInlineSlots ? ai + 4 * i : ArrayOverflow::Window(ArrayOverflow::kClasses[0], i);
    return MemoryInline::FlatRead32(base + field);
}
KartLoops_Route KartLoops_ReadRoute(uint32_t controller) {
    using namespace MemoryInline;
    const uint32_t point = FlatRead32(controller + 0x14);
    return {FlatRead8(point + 0xA), FlatRead8(controller + 0x20), std::bit_cast<float>(FlatRead32(point + 0x28))};
}

// 0x8073C394(r3 holder, r4 the asking kart's route point) -> f1: how far from the road's middle to drive, a place nobody else at the
// same point heads for if there is one. Twelve places across the road.
// Exact arithmetic: the runtime is built with -ffast-math, whose other rounding moved karts (the last bit of a place, seen 50 frames later).
#pragma float_control(push)
#pragma float_control(precise, on)
bool KartLoops_RoutePlace(CpuContext* ctx) {
    const KartLoops_Routes& r = g_kartRoutes;
    if (KartWorkers::CurrentThread() < 0 || r.holder == 0 || ctx->gpr[3] != r.holder) return false;
    const uint32_t me = KartWorkers::CurrentKart(), own = ctx->gpr[4], count = uint32_t(r.controllers.size());
    if (Memory::Read32(r.controllers[me] + 0x14) != own) return false;
    constexpr uint32_t kTable = 0x808A27C0;
    const float half = Memory::ReadFloat32(kTable + 0x18), places = Memory::ReadFloat32(kTable + 0xC0);
    const float width = Memory::ReadFloat32(own + 0x24), offset = Memory::ReadFloat32(own + 0x28);
    const auto place = [&](float at) {
        const float part = at / width;  // one rounding a step, as the game
        const float scaled = places * part;
        const float x = scaled - half;
        // fctiwz, and the game's 32-bit sum
        const int32_t whole = std::isnan(x) || x < -2147483648.0f ? INT32_MIN : x >= 2147483648.0f ? INT32_MAX : int32_t(x);
        return std::clamp(int32_t(uint32_t(whole) + 6), 0, 11);
    };
    const uint8_t point = Memory::Read8(own + 0xA);
    uint32_t taken = 0;
    constexpr uint32_t kAll = 0xFFF;
    const auto look = [&](const KartLoops_Route& route) {
        if (route.point == point && route.counts != 0) taken |= 1u << place(route.offset);
        return taken == kAll;
    };
    // With all twelve places taken the answer is the kart's own place, whoever else is there. In a large field that is so nearly always,
    // and the karts after this one, or those before it that are done already, are enough to see it: then the walk through the notes ends
    // early. It saves no waiting: whoever asks for a place has drawn a random number just before (0x8073996C), and that draw has
    // waited for all earlier karts (kart_gates.cpp).
    const auto later = [&] {
        for (uint32_t at = me + 1; at < count; ++at) if (look(r.before[at])) return true;
        return false;
    };
    const auto earlier = [&](bool onlyDone) {
        for (uint32_t at = 0; at < me; ++at) if ((!onlyDone || KartWorkers::IsDone(at)) && look(r.after[at])) return true;
        return false;
    };
    if (!later() && (count < 1000 || !earlier(true))) {
        KartWorkers::WaitForEarlier();
        earlier(false);
    }
    const int32_t mine = place(offset);
    float result = offset;
    if ((taken >> mine & 1) != 0) {
        for (uint32_t i = 0; i < 20; ++i) {
            const int32_t other = std::clamp(int32_t(uint32_t(mine) + Memory::Read32(kTable + 0x70 + 4 * i)), 0, 11);
            if ((taken >> other & 1) != 0) continue;
            const float from = half + float(other - 6);
            const float part = from / places;
            result = width * part;
            break;
        }
    }
    ctx->fpr[1].d = double(result);
    return true;
}
#pragma float_control(pop)

// The light each kart asked for in the loop (Kart::Link::SetLightObjIdx).
struct KartLoops_Light { uint32_t link = 0; uint8_t index = 0; };
std::vector<KartLoops_Light> g_kartLights;
bool KartLoops_KeepLight(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() < 0) return false;
    g_kartLights[KartWorkers::CurrentKart()] = {ctx->gpr[3], uint8_t(ctx->gpr[4])};
    return true;
}
// What LightPool::Show has shown of each kart, as long as nobody else changes a light: most karts keep theirs, and with thousands of them
// the look into the list of lights is a good part of what one core does here.
std::vector<KartLoops_Light> g_kartLightsShown;
uint32_t g_kartLightsChanges = ~0u;
void KartLoops_SetLights() {
    if (g_kartLightsShown.size() != g_kartLights.size() || g_kartLightsChanges != LightPool::Changes()) g_kartLightsShown.assign(g_kartLights.size(), {});
    for (size_t kart = 0; kart < g_kartLights.size(); ++kart) {
        KartLoops_Light& l = g_kartLights[kart];
        if (l.link == 0) continue;
        const uint32_t pointers = Memory::Read32(l.link);
        for (const uint32_t light : {0x44u, 0x48u}) Memory::Write8(Memory::Read32(pointers + light) + 0x21, l.index);
        KartLoops_Light& shown = g_kartLightsShown[kart];
        if (shown.link != l.link || shown.index != l.index) LightPool::Show(g_kartGameCtx, Memory::Read32(pointers + 0x44), l.index);
        shown = l;
        l.link = 0;
    }
    g_kartLightsChanges = LightPool::Changes();
}

// The item roulette asks every kart whether it is a Bullet Bill (Item::SlotData::DecideItem, one there: no second one). Of the karts
// after the one that asks, which may have run already, it gets what they were as the loop began, as in the game's order.
std::vector<uint32_t> g_kartStates;                                    // Kart state +0xC of each kart
constexpr uint32_t kOwnStandIn = 0x5800;                               // a kart with nothing but that word: player, pointers, state
thread_local bool t_kartDecides = false;
void KartLoops_NoteStates(uint32_t players, uint32_t count) {
    using MemoryInline::FlatRead32;
    g_kartStates.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        g_kartStates[i] = FlatRead32(FlatRead32(FlatRead32(FlatRead32(players + 4 * i)) + 4) + 0xC);
    }
}
// Chaos option "bullets": more than one racer in a Bullet Bill. While there are fewer than that, the roulette finds nobody in one.
thread_local bool t_billsHidden = false;
bool KartLoops_FewerBillsThan(uint32_t wanted) {
    const uint32_t mgr = Memory::Read32(0x809C18F8), players = Memory::Read32(mgr + KartLoops_Players), count = WideBytes::Read(mgr + KartLoops_Count);
    const bool inLoop = KartWorkers::CurrentThread() >= 0 && count <= g_kartStates.size();
    uint32_t bills = 0;
    for (uint32_t i = 0; i < count && bills < wanted; ++i) {
        const uint32_t state = inLoop && i > KartWorkers::CurrentKart() ? g_kartStates[i]
            : Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(players + 4 * i)) + 4) + 0xC);
        bills += (state & 0x08000000u) != 0;
    }
    return bills < wanted;
}
bool KartLoops_StandIn(CpuContext* ctx) {
    if (t_billsHidden) {
        const uint32_t player = ArrayOverflow::kMenuText + 0x2140;  // as below, with nothing in its state
        Memory::Write32(player, player + 0x10);
        Memory::Write32(player + 0x14, player + 0x20);
        Memory::Write32(player + 0x2C, 0);
        ctx->gpr[3] = player;
        return true;
    }
    const uint32_t kart = ctx->gpr[4];
    if (!t_kartDecides || KartWorkers::CurrentThread() < 0 || kart <= KartWorkers::CurrentKart() || kart >= g_kartStates.size()) return false;
    const uint32_t player = kThreadMemory + kThreadMemoryEach * uint32_t(KartWorkers::CurrentThread()) + kOwnStandIn;
    Memory::Write32(player, player + 0x10);
    Memory::Write32(player + 0x14, player + 0x20);
    Memory::Write32(player + 0x2C, g_kartStates[kart]);
    ctx->gpr[3] = player;
    return true;
}

bool g_kartRecord = false;  // KartLoops_CheckPlan: this loop is recorded
void KartLoops_Kart(void*, int thread, uint32_t kart) {
    CpuContext* ctx = thread == 0 ? g_kartGameCtx : &g_kartHelpers[thread].ctx;
    ctx->gpr[3] = MemoryInline::FlatRead32(g_kartLoop.players + 4 * kart);
    ctx->lr = g_kartLoop.returnAddress;
    if (g_kartRecord) AccessTrace::KartBegin(int(kart));
    g_kartLoop.call(ctx);
    if (g_kartRecord) AccessTrace::KartEnd();
    if (g_kartRoutes.holder != 0) g_kartRoutes.after[kart] = KartLoops_ReadRoute(g_kartRoutes.controllers[kart]);
}

using KartLoops_Pairs = std::vector<std::pair<uint32_t, uint32_t>>;
void KartLoops_AddPair(KartLoops_Pairs& pairs, uint32_t a, uint32_t b, uint32_t count) {
    if (a != b && a < count && b < count) pairs.emplace_back(std::min(a, b), std::max(a, b));
}

// The karts CPU drivers look at wherever they are, in the first loop only. fences: human drivers, whom every CPU looks at.
void KartLoops_DriverPairs(const std::vector<uint32_t>& status, uint32_t count, KartLoops_Pairs& pairs, std::vector<uint32_t>& fences) {
    using MemoryInline::FlatRead32;
    KartLoops_Routes& routes = g_kartRoutes;
    routes.holder = 0;
    const uint32_t ai = FlatRead32(KartLoops_AiMgr);
    if (!Memory::IsObjectRam(ai)) return;
    const uint32_t all = FlatRead32(ai + 0x14);
    // read routes in the same pass as rivals. parallel driving requires one route per racer in order.
    const uint32_t holder = FlatRead32(ai + 0x88);
    bool note = KartLoops_Parallel(0) && Memory::IsObjectRam(holder) && FlatRead32(holder + 0x34) == count;
    if (note) {
        routes.controllers.resize(count);
        routes.before.resize(count);
        routes.after.resize(count);
    }
    const auto racer = [](uint32_t link) { return WideBytes::Read(FlatRead32(FlatRead32(link)) + 0x10); };
    const uint32_t humans = Memory::Read8(FlatRead32(0x809BD728) + 0x26);  // Racedata: local players
    for (uint32_t i = 0; i < humans; ++i) {
        const uint32_t human = KartLoops_AiController(ai, 0x54, i);
        if (human != 0 && racer(human) < count) fences.push_back(racer(human));
    }
    if (humans == 0) for (uint32_t i = 0; i < 12; ++i) KartLoops_AddPair(pairs, FlatRead32(ai + 0x98), i, count);  // 0x80729944
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t controller = KartLoops_AiController(ai, 0x24, i);
        const uint32_t player = Memory::IsObjectRam(controller) ? FlatRead32(controller + 0x10) : 0;
        if (!Memory::IsObjectRam(player)) {
            note = false;
            continue;
        }
        const uint32_t driving = FlatRead32(player + 0x144);
        if (note) {
            const uint32_t base = i < ArrayOverflow::kInlineSlots ? holder + 4 * i : ArrayOverflow::Window(ArrayOverflow::kClasses[2], i);
            const uint32_t route = FlatRead32(base + 4);
            note = Memory::IsObjectRam(route) && Memory::IsObjectRam(driving) && FlatRead32(driving + 0x3C) == route;
            if (note) {
                routes.controllers[i] = route;
                routes.before[i] = KartLoops_ReadRoute(route);
            }
        }
        const auto nextTwo = [&](uint32_t at) {
            for (const uint32_t other : {at, all != 0 ? (at + 1) % all : at}) KartLoops_AddPair(pairs, i, other, count);
        };
        // The kinds of AI::Player differ in what they have there; these two name an object whose first field is the controller.
        const auto of = [&](uint32_t object, uint32_t field) {
            const uint32_t owner = Memory::IsObjectRam(object) ? FlatRead32(object + field) : 0;
            return Memory::IsObjectRam(owner) && FlatRead32(owner) == controller;
        };
        const uint32_t character = FlatRead32(player + 0x158);
        if (of(character, 0x1F0)) {  // AI::Character: a rival to look at
            if (const uint32_t rival = FlatRead32(character + 0x1F8); rival != 0) KartLoops_AddPair(pairs, i, racer(rival), count);
            nextTwo(FlatRead32(character + 0x204));
        }
        if ((status[i] & 0x20008000) != 0 && Memory::IsObjectRam(driving)) {  // with a star or as a mega: karts to run into (0x80726E78)
            const uint32_t aim = FlatRead32(driving + 0x48);
            if (of(aim, 0x114)) nextTwo(FlatRead32(aim + 0x154));
        }
    }
    if (note) routes.holder = holder;
}

struct KartLoops_Inputs {
    std::vector<uint32_t> units, status, inked;
};

// Karts that share a light change its darkness in turn while one of them has ink on it (Kart::Movement::UpdateCharacterInk).
void KartLoops_InkPairs(uint32_t players, uint32_t count, std::vector<uint32_t>& inked, KartLoops_Pairs& pairs) {
    static std::vector<std::pair<uint32_t, uint32_t>> owners;  // light, kart
    const auto pointersOf = [&](uint32_t i) { return Memory::Read32(Memory::Read32(players + 4 * i)); };
    if (inked.empty()) return;
    std::sort(inked.begin(), inked.end());
    owners.clear();
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t light = Memory::Read32(pointersOf(i) + 0x44);
        if (std::binary_search(inked.begin(), inked.end(), light)) owners.emplace_back(light, i);
    }
    std::sort(owners.begin(), owners.end());
    for (size_t i = 1; i < owners.size(); ++i) if (owners[i].first == owners[i - 1].first) KartLoops_AddPair(pairs, owners[i - 1].second, owners[i].second, count);
}

// Karts near the same kart push it, one after the other, and floats do not add up the same in another order. So of all karts round
// a kart, itself among them, each waits for the one before it.
void KartLoops_Neighbours(KartLoops_Pairs& pairs, uint32_t count) {
    static std::vector<uint32_t> first, around;
    first.assign(count + 2, 0);
    for (const auto& [a, b] : pairs) ++first[a + 2], ++first[b + 2];
    for (uint32_t i = 0; i < count; ++i) first[i + 2] += first[i + 1];
    around.resize(2 * pairs.size());
    for (const auto& [a, b] : pairs) around[first[a + 1]++] = b, around[first[b + 1]++] = a;
    for (uint32_t i = 0; i < count; ++i) {
        std::sort(around.begin() + first[i], around.begin() + first[i + 1]);
        for (uint32_t n = first[i] + 1; n < first[i + 1]; ++n) KartLoops_AddPair(pairs, around[n - 1], around[n], count);
    }
}

void KartLoops_FillPlan(KartWorkers::Plan& plan, const KartLoops_Pairs& pairs, uint32_t count) {
    // bucket by waiting kart, then compact duplicate dependencies within each bucket.
    plan.first.assign(count + 2, 0);
    for (const auto& pair : pairs) ++plan.first[pair.second + 2];
    for (uint32_t i = 0; i < count; ++i) plan.first[i + 2] += plan.first[i + 1];
    plan.waits.resize(pairs.size());
    for (const auto& [a, b] : pairs) plan.waits[plan.first[b + 1]++] = a;
    plan.first.pop_back();
    static std::vector<uint32_t> seen;
    seen.assign(count, count);
    uint32_t out = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t begin = std::exchange(plan.first[i], out);
        for (uint32_t p = begin; p < plan.first[i + 1]; ++p) {
            const uint32_t other = plan.waits[p];
            if (std::exchange(seen[other], i) != i) plan.waits[out++] = other;
        }
    }
    plan.first[count] = out;
    plan.waits.resize(out);
    std::sort(plan.fences.begin(), plan.fences.end());
    plan.fences.erase(std::unique(plan.fences.begin(), plan.fences.end()), plan.fences.end());
}

// Who waits for whom this frame, per loop. The boxes the search uses do not change in either.
struct KartLoops_Plans { KartWorkers::Plan drive, physics; };
KartLoops_Plans& KartLoops_MakePlans(uint32_t players, uint32_t count, KartLoops_Inputs& inputs) {
    static KartLoops_Plans plans;
    static KartLoops_Pairs pairs;
    EntityManager_KartPairs(inputs.units, pairs);
    KartLoops_Neighbours(pairs, count);
    plans.physics.fences.clear();
    KartLoops_FillPlan(plans.physics, pairs, count);
    plans.drive.fences.clear();
    const uint32_t info = Memory::Read32(KartLoops_Raceinfo);
    if (Memory::IsObjectRam(info)) {
        const uint32_t looks = uint32_t(std::countl_zero(Memory::Read32(info + 0x38)));  // compared with the whole id (wtrunc site)
        if (looks < count) plans.drive.fences.push_back(looks);
    }
    KartLoops_DriverPairs(inputs.status, count, pairs, plans.drive.fences);
    KartLoops_InkPairs(players, count, inputs.inked, pairs);
    KartLoops_FillPlan(plans.drive, pairs, count);
    return plans;
}

// The longest chain of karts that have to run one after another, for the log: count / it is the most any number of threads gains.
uint32_t KartLoops_LongestChain(const KartWorkers::Plan& plan, uint32_t count) {
    static std::vector<uint32_t> depth;
    depth.assign(count, 0);
    uint32_t longest = 0, floor = 0;
    size_t f = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const bool fence = f < plan.fences.size() && plan.fences[f] == i;
        uint32_t d = fence ? longest : floor;
        for (uint32_t w = plan.first[i]; w < plan.first[i + 1]; ++w) d = std::max(d, depth[plan.waits[w]]);
        depth[i] = d + 1;
        longest = std::max(longest, depth[i]);
        if (fence) { floor = depth[i]; ++f; }
    }
    return longest;
}

// Per kart and per lower kart: is that one done before this one runs at all?
const uint8_t* KartLoops_Ordered(const KartWorkers::Plan& plan, uint32_t count) {
    static std::vector<uint8_t> ordered;
    ordered.assign(size_t(count) * count, 0);
    size_t f = 0;
    uint32_t fenced = 0;  // karts below this one are done, because of the last fence
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t* row = &ordered[size_t(i) * count];
        const bool fence = (f < plan.fences.size() && plan.fences[f] == i) || i == count - 1;
        std::fill_n(row, fence ? i : fenced, uint8_t(1));
        for (uint32_t w = plan.first[i]; w < plan.first[i + 1]; ++w) {
            const uint8_t* other = &ordered[size_t(plan.waits[w]) * count];
            for (uint32_t k = 0; k < plan.waits[w]; ++k) row[k] |= other[k];
            row[plan.waits[w]] = 1;
        }
        if (fence) fenced = i + 1, ++f;
    }
    return ordered.data();
}

void KartLoops_RunParallel(CpuContext* ctx, uint32_t mgr, const KartWorkers::Plan& plan, uint32_t returnAddress, KartLoops_Guest call, int phase, bool record) {
    KartWorkers::SetThreads(KartLoops_Threads());
    g_kartGameCtx = ctx;
    g_kartLoop = {*ctx, Memory::Read32(mgr + KartLoops_Players), returnAddress, call, MkwGetHostFpControl()};
    KartLoops_TakeScratch(g_kartScratch);
    const uint32_t count = WideBytes::Read(mgr + KartLoops_Count);
    if (phase == 1) KartLoops_NoteStates(g_kartLoop.players, count);
    g_kartLights.assign(count, {});
    KartGates_BeginFloors(ctx, count);
    KartGates_NoteClouds(count);
    if (KartLoops_CheckPlan()) {
        g_kartRecord = record;
        AccessTrace::KartPlan(KartLoops_Ordered(plan, count), count);
        if (record) AccessTrace::KartPhase(phase, ctx->gpr[1]);
        KartWorkers::RunAlone(count, KartLoops_Kart, KartLoops_Around, nullptr, [] { AccessTrace::KartOrdered(); });
        AccessTrace::KartPlan(nullptr, 0);
    } else {
        KartWorkers::Run(plan, count, KartLoops_Kart, KartLoops_Around, nullptr, true);
    }
    KartGates_EndFloors();
    GxSendKartDmaWrites();
    g_kartRoutes.holder = 0;
    KartLoops_SetLights();
    OS_HLE_RescheduleAfterKartLoop(ctx);
}

void KartLoops_Report(const KartLoops_Plans& plans, uint32_t count, double planSeconds) {
    static uint32_t frames = 0;
    static double planned = 0;
    planned += planSeconds;
    const uint32_t every = count > 2048 ? 30 : 600;  // a frame of a huge race takes about a second
    if (++frames % every != 0) return;
    const KartWorkers::Stats s = KartWorkers::TakeStats();
    if (s.loops == 0) return;
    const double loops = double(s.loops);
    RT_LOGF("kart-loops", "%d threads, %u karts: %.2f ms a loop, work %.2f ms, waiting %.2f ms over all threads, plans %.2f ms a frame; "
            "%.1f waits and %.1f ordered calls a loop; pairs %zu / %zu, longest chain %u / %u\n", KartLoops_Threads(), count,
            1000 * s.wallSeconds / loops, 1000 * s.workSeconds / loops, 1000 * s.waitSeconds / loops, 1000 * planned / every,
            double(s.waits) / loops, double(s.laterWaits) / loops, plans.drive.waits.size(), plans.physics.waits.size(),
            KartLoops_LongestChain(plans.drive, count), KartLoops_LongestChain(plans.physics, count));
    planned = 0;
    std::string who;
    for (size_t i = 0; i < std::min<size_t>(s.later.size(), 10); ++i) {
        char text[128];
        std::snprintf(text, sizeof text, "%s%s %.2f a loop, %.3f ms", i ? "; " : "", s.later[i].who, double(s.later[i].count) / loops, 1000 * s.later[i].seconds / loops);
        who += text;
    }
    RT_LOGF("kart-loops", "waited for all karts before: %s\n", who.c_str());
}

// Which races may use several threads: offline GP, VS and balloon battle races of more than 12 in the base game. Not online (never
// tried there), not with teams (teams.cpp sets a global flag round every hit), not with a mod's or Gecko codes' own kart code, which
// may share memory that nobody has looked for, not with several people at one PC, which no test has covered.
bool KartLoops_MayShare(uint32_t count) {
    if (count <= 12 || (KartLoops_Threads() <= 1 && !KartLoops_CheckPlan())) return false;
    if (Netplay::Active() || Teams::Active() || ModBuild::Current() != ModBuild::Kind::None) return false;
    const uint32_t race = Memory::Read32(0x809BD728);  // Racedata: local players +0x26, the race's mode +0xB70 (0 GP, 1 VS, 3 battle)
    const uint32_t mode = Memory::Read32(race + 0xB70);
    return Memory::Read8(race + 0x26) <= 1 && (mode <= 1 || mode == 3);
}

}  // namespace

namespace {
// ObjectsKCLMgr: the course's moving floors (escalators and the like), u16 count +4, array +8. The first question of a frame works out
// where such a floor is then (0x8081AD6C) and notes the frame (+0xFC, +0x100): asked before the floor has moved, all karts of that
// frame found it where it was a frame ago. Its place is also in its controller (+0xAC): two matrices from +4 on.
constexpr uint32_t kKeptFloorMgr = 0x809C4310, kKeptFloorFrom = 0x2C, kFloorSize = 0x104 - kKeptFloorFrom, kFloorControllerSize = 0x64;
KartLoops_Scratch g_keptScratch;
std::vector<std::pair<uint32_t, std::vector<uint8_t>>> g_keptFloors;

void KartLoops_KeepFloor(uint32_t address, uint32_t size) {
    const uint8_t* const from = Memory::GetPointer(address, size);
    g_keptFloors.push_back({address, std::vector<uint8_t>(from, from + size)});
}
}  // namespace

KartScratch::Kept::Kept() {
    KartLoops_TakeScratch(g_keptScratch);
    EntityManager_OwnResults(0, true);  // the search for moving floors; no kart runs now, and thread 0 never has its own
    g_keptFloors.clear();
    const uint32_t manager = Memory::Read32(kKeptFloorMgr), floors = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 8) : 0;
    const uint32_t count = Memory::IsObjectRam(floors) ? Memory::Read16(manager + 4) : 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t floor = Memory::Read32(floors + 4 * i), controller = Memory::IsObjectRam(floor) ? Memory::Read32(floor + 0xAC) : 0;
        if (!Memory::IsObjectRam(controller)) continue;
        KartLoops_KeepFloor(floor + kKeptFloorFrom, kFloorSize);
        KartLoops_KeepFloor(controller, kFloorControllerSize);
    }
}

KartScratch::Kept::~Kept() {
    for (const auto& [address, bytes] : g_keptFloors) std::memcpy(Memory::GetPointer(address, uint32_t(bytes.size())), bytes.data(), bytes.size());
    EntityManager_OwnResults(0, false);
    KartLoops_PutScratchBack(g_keptScratch);
}

bool KartWorkers::Allowed() { return g_kartAllowed; }
void KartWorkers::SetAllowed(bool on) { g_kartAllowed = on; }

namespace {
struct KartLoops_Free {
    CpuContext start;  // the game thread's
    const uint32_t* objects;
    uint32_t count, hostFp;
    KartLoops_Guest call;
    void (*byIndex)(CpuContext*, uint32_t);
    uint32_t atOnce;  // handing out each one alone costs about as much as the call
};
KartLoops_Free g_kartFree;

void KartLoops_FreeAround(void*, int thread, bool begin) {
    if (thread == 0) return;
    KartLoops_Helper& h = g_kartHelpers[thread];
    if (!begin) { h.scope.reset(); return; }
    h.ctx = g_kartFree.start;
    h.ctx.gpr[1] = kThreadMemory + kThreadMemoryEach * uint32_t(thread + 1) - 0x100;
    Memory::Write32(h.ctx.gpr[1], 0);  // the end of the back chain
    MkwSetHostFpControl(g_kartFree.hostFp);
    h.scope.emplace(&h.ctx);
}

void KartLoops_FreeSome(void*, int thread, uint32_t part) {
    CpuContext* const c = thread == 0 ? g_kartGameCtx : &g_kartHelpers[thread].ctx;
    for (uint32_t i = part * g_kartFree.atOnce; i < std::min((part + 1) * g_kartFree.atOnce, g_kartFree.count); ++i) {
        if (g_kartFree.byIndex != nullptr) { g_kartFree.byIndex(c, i); continue; }
        c->gpr[3] = g_kartFree.objects[i];
        g_kartFree.call(c);
    }
}
bool KartLoops_FreeAll(CpuContext* ctx, const uint32_t* objects, uint32_t count, KartLoops_Guest call, void (*byIndex)(CpuContext*, uint32_t), uint32_t atOnce) {
    if (AccessTrace::kEnabled || !KartLoops_MayShare(count)) return false;
    KartWorkers::SetThreads(KartLoops_Threads());
    g_kartGameCtx = ctx;
    g_kartFree = {*ctx, objects, count, MkwGetHostFpControl(), call, byIndex, atOnce};
    KartWorkers::RunFree((count + atOnce - 1) / atOnce, KartLoops_FreeSome, KartLoops_FreeAround, nullptr);
    *ctx = g_kartFree.start;
    return true;
}
}  // namespace

bool KartWorkers::ForEachObject(CpuContext* ctx, const uint32_t* objects, uint32_t count, void (*function)(CpuContext*)) {
    return KartLoops_FreeAll(ctx, objects, count, function, nullptr, 16);
}
bool KartWorkers::ForEachIndex(CpuContext* ctx, uint32_t count, void (*function)(CpuContext*, uint32_t), uint32_t atOnce) {
    return KartLoops_FreeAll(ctx, nullptr, count, nullptr, function, atOnce);
}
bool KartWorkers::SharesWalks() {
    static const uint32_t from = [] {
        const char* v = std::getenv("MKW100_TEST_SHARE_WALKS");
        return v != nullptr ? uint32_t(std::max(std::atoi(v), 0)) : 900u;
    }();
    const uint32_t race = Memory::Read32(0x809BD728);
    return race != 0 && WideBytes::Read(race + 0x24) >= from;
}

// From far_cpu.cpp's wrapper. False: the caller runs the game's own function.
bool KartLoops_Update(CpuContext* ctx) {
    // MKW100_TEST_KART_SWITCH=<n>: every n frames as if someone clicked the F10 checkbox.
    static const uint32_t switchEvery = [] {
        const char* v = std::getenv("MKW100_TEST_KART_SWITCH");
        return v != nullptr ? uint32_t(std::max(std::atoi(v), 0)) : 0u;
    }();
    if (static uint32_t frames = 0; switchEvery != 0 && ++frames % switchEvery == 0) KartWorkers::SetAllowed(!KartWorkers::Allowed());
    const uint32_t mgr = ctx->gpr[3];
    const uint32_t count = WideBytes::Read(mgr + KartLoops_Count);
    const bool parallel = KartLoops_MayShare(count);
    if (static int told = 0; parallel && told != KartLoops_Threads()) {
        told = KartLoops_Threads();
        RT_LOGF("kart-loops", "karts run on %d threads\n", told);
    }
    if (!parallel && !KartLoops_Forced()) return false;
    const uint32_t callerLr = ctx->lr;
    const bool record = KartLoops_RecordFrame();

    // The callees get the stack they have under the guest function: same depth, a valid back chain.
    const uint32_t callerSp = ctx->gpr[1];
    Memory::Write32(callerSp - KartLoops_FrameSize, callerSp);
    Memory::Write32(callerSp + 4, callerLr);
    ctx->gpr[1] = callerSp - KartLoops_FrameSize;

    const uint32_t players = Memory::Read32(mgr + KartLoops_Players);
    static KartLoops_Inputs inputs;
    if (parallel) {
        inputs.units.resize(count);
        inputs.status.resize(count);
        inputs.inked.clear();
    }
    using MemoryInline::FlatRead32;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t pointers = FlatRead32(FlatRead32(players + 4 * i));  // Kart::Link accessor
        const uint32_t state = FlatRead32(pointers + 4);
        MemoryInline::FlatWrite16(state + 0x84, 0);
        // collect plan inputs while the kart and state are already in cache.
        if (parallel) {
            inputs.units[i] = FlatRead32(pointers + 0x4C);
            inputs.status[i] = FlatRead32(state + 0xC);
            if ((inputs.status[i] & 0x10000000) != 0 || MemoryInline::FlatRead8(FlatRead32(pointers + 0x28) + 0x190) != 0) {
                inputs.inked.push_back(FlatRead32(pointers + 0x44));
            }
        }
        const uint32_t collision = FlatRead32(pointers + 0x30);
        for (uint32_t o = 0x30; o <= 0x44; o += 4) MemoryInline::FlatWrite32(collision + o, 0);  // six floats, 0.0
    }

    // Through the dispatch, so that a native wrapper at either address runs (knockout.cpp skips karts that are out).
    const auto sub = [](CpuContext* c) { InvokeIndirectCpu(MKW_GADDR(8058EEB4), c); };
    const auto update2 = [](CpuContext* c) { InvokeIndirectCpu(MKW_GADDR(8058EEBC), c); };
    const auto from = std::chrono::steady_clock::now();
    const KartLoops_Plans* plans = parallel ? &KartLoops_MakePlans(players, count, inputs) : nullptr;
    const bool drive = plans != nullptr && g_kartRoutes.holder != 0;
    if (static bool told = false; plans != nullptr && KartLoops_Parallel(0) && !drive && !told) {
        told = true;
        RT_LOGF("kart-loops", "the drivers' route list is not one entry per racer: driving stays on one thread\n");
    }
    const double planSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
    if (drive) KartLoops_RunParallel(ctx, mgr, plans->drive, 0x80590084u, sub, 0, record);
    else KartLoops_ForEach(ctx, mgr, record, 0, 0x80590084u, sub);
    KartSums_Note(0, players, count);
    // The sound wants a new block every 3 ms, and one can only be mixed when the one before is done. After both loops of a big field two or
    // three are due at once and the game's thread waits in between, about 0.24 ms a step at 1,024 racers (31.12.2026). Here the first one
    // goes off early. Same sound. MKW100_TEST_SOUND_BETWEEN=0 leaves this out.
    static const bool soundBetween = [] {
        const char* v = std::getenv("MKW100_TEST_SOUND_BETWEEN");
        return v == nullptr || *v != '0';
    }();
    const bool large = count >= LocalVs::LargeFieldFrom() && LocalVs::LargeField();
    if (large && soundBetween) Audio_HLE_PollDeferred();
    if (plans != nullptr && KartLoops_Parallel(1)) KartLoops_RunParallel(ctx, mgr, plans->physics, 0x805900B0u, update2, 1, record);
    else KartLoops_ForEach(ctx, mgr, record, 1, 0x805900B0u, update2);
    KartSums_Note(1, players, count);
    if (large) Audio_HLE_PollDeferred();
    ScnGroups_Check();
    if (plans != nullptr) KartLoops_Report(*plans, count, planSeconds);

    // Kart::Damage::UpdatePOWParams (0x80567594)
    const int16_t timer = int16_t(Memory::Read16(KartLoops_PowTimer) - 1);
    Memory::Write16(KartLoops_PowTimer, timer < 0 ? 0 : uint16_t(timer));
    if (timer < 0) Memory::Write8(KartLoops_PowActive, 0);  // not when it reaches 0

    ctx->gpr[3] = Memory::Read32(KartLoops_CameraMgr);
    ctx->lr = 0x805900D8u;
    InvokeIndirectCpu(MKW_GADDR(805A9430), ctx);
    ctx->gpr[1] = callerSp;
    ctx->lr = callerLr;

    if (record) {
        KartTracePlan& plan = KartLoops_Plan();
        if (++plan.done == plan.frames) AccessTrace::KartDump(plan.done, WideBytes::Read(mgr + KartLoops_Count));
    }
    return true;
}

// From item_limits.cpp, round DecideItem.
void KartLoops_Decides(bool on) {
    t_kartDecides = on;
    const uint32_t bills = on ? Chaos::BulletsAtOnce() : 0;
    t_billsHidden = bills != 0 && KartLoops_FewerBillsThan(bills);
}

// Kart::Manager::GetKartPlayer(this, index)
extern "C" void KartLoops_GetPlayer_80590100(CpuContext* ctx) {
    if (!KartLoops_StandIn(ctx)) MKW_GUEST_NEXT(80590100)(ctx);
}
MKW_NATIVE_KEEPS_FPRS(KartLoops_GetPlayer_80590100);
REGISTER_NATIVE_WRAPPER_AS(0x80590100, KartLoops_GetPlayer_80590100, "KartLoops_GetPlayer_80590100");

// AI::EnemyRouteHolder: the place across the road that no other racer heading for the same route point has.
double FarPairs_Lane(uint32_t tracker, double place);  // far_pairs.cpp: a lane of its own from 1,000 racers on
extern "C" void KartLoops_RoutePlace_8073c394(CpuContext* ctx) {
    const uint32_t tracker = ctx->gpr[4];
    if (!KartLoops_RoutePlace(ctx)) MKW_GUEST_NEXT(8073C394)(ctx);
    ctx->fpr[1].d = FarPairs_Lane(tracker, ctx->fpr[1].d);
}
REGISTER_NATIVE_WRAPPER_AS(0x8073C394, KartLoops_RoutePlace_8073c394, "KartLoops_RoutePlace_8073c394");

// Kart::Link::SetLightObjIdx(this, index)
extern "C" void KartLoops_SetLight_8059197c(CpuContext* ctx) {
    if (KartLoops_KeepLight(ctx)) return;
    const uint32_t link = ctx->gpr[3], number = ctx->gpr[4] & 0xFF;
    MKW_GUEST_NEXT(8059197C)(ctx);
    LightPool::Show(ctx, Memory::Read32(Memory::Read32(link) + 0x44), number);
}
MKW_NATIVE_KEEPS_FPRS(KartLoops_SetLight_8059197c);
REGISTER_NATIVE_WRAPPER_AS(0x8059197C, KartLoops_SetLight_8059197c, "KartLoops_SetLight_8059197c");

// Kart::Link::InitLights(this, index): the same without the soft change, as after a fall.
extern "C" void KartLoops_InitLights_80591924(CpuContext* ctx) {
    const uint32_t link = ctx->gpr[3], number = ctx->gpr[4] & 0xFF;
    const bool later = KartLoops_KeepLight(ctx);
    MKW_GUEST_NEXT(80591924)(ctx);
    if (!later) LightPool::Show(ctx, Memory::Read32(Memory::Read32(link) + 0x44), number);
}
REGISTER_NATIVE_WRAPPER_AS(0x80591924, KartLoops_InitLights_80591924, "KartLoops_InitLights_80591924");
