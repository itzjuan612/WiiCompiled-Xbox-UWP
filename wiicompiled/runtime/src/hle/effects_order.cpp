// mkw100 past 255 racers (docs/mkw100/past-255.md): Effects::Sub9d8, one per screen (Effects::Mgr
// +0x9D8), orders the race's karts by their distance from the screen's camera. The order picks the
// karts whose effects stay on: Effects::Mgr::UpdatePlayersVisibility (0x8067CE44) turns them off
// for a kart in view (state 1) past the manager's limit (+0x3C). Layout:
//   +0x0  u8 rank[player]     the kart's place in the order, 0 for the screen's own kart
//   +0x4  u8 order[rank]      the kart at each place
//   +0x8  float distance[player]
//   +0xC  u32 state[player]   0 own kart, 1 in view, 2 far, 3 clipped
//   +0x10 u16 0 + 1 + ... + (count - 1), +0x14 s32 count (the ctor, 0x8067DD58)
// Update (0x8067DE14) measures every kart, has the rank repair (0x8067E0BC) give a kart without a
// rank the one that is missing (the u16 sum less all ranks), then moves each kart in view one place
// ahead when it is nearer than the kart there or that kart is far or clipped.
//
// Both work in bytes. Past 255 racers a rank of 256 reads as "no rank" (256 - 1 is 0xFF, -1 to the
// signed byte), the repair sums the ranks through plain byte loads, the u16 sum wraps from 362
// racers, and the repaired rank then indexes order[] far outside it (300 racers: some 11 KiB past
// it, a heap block's header). With more than 255 racers Update runs here: the same steps in 32 bits,
// ranks and karts kept as wide bytes (the visibility pass reads rank[] through a wbyte site), the
// repair's sum computed, not read, and its stores kept inside the arrays. The ctor's stores of
// rank[i] = order[i] = i are wbyte sites. Up to 255 racers the game's code runs.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "effects_ahead.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

void EffectPools_Frame();  // effect_pools.cpp

namespace {

// Effects::Sub9d8
constexpr uint32_t kRank = 0x0;
constexpr uint32_t kOrder = 0x4;
constexpr uint32_t kDistance = 0x8;
constexpr uint32_t kState = 0xC;
constexpr uint32_t kCount = 0x14;

constexpr uint32_t kOwnKart = 0;
constexpr uint32_t kInView = 1;
constexpr uint32_t kFar = 2;
constexpr uint32_t kClipped = 3;

// What Update reads (addresses as the translated 0x8067DE14 resolves them).
constexpr uint32_t kScreens = 0x809C19B8;        // +0x18: screen*[4]; a screen's +0x9C: u8 kart shown
constexpr uint32_t kScreenList = 0x18;
constexpr uint32_t kScreenKart = 0x9C;
constexpr uint32_t kKartManager = 0x809C18F8;    // Kart::Manager*, Kart::Player*[] at +0x20
constexpr uint32_t kKartPlayers = 0x20;
constexpr uint32_t kKartClip = 0x50;             // Kart::Link::GetClipInfo: *(*player + 0x50)
constexpr uint32_t kClipFlags = 0x20;            // u8 per screen, bit 0: clipped
constexpr uint32_t kClipDistance = 0xC;          // float per screen
constexpr uint32_t kConstants = 0x8089B778;      // floats: +0x34 own kart, +0x38 clipped, +0x3C far
constexpr uint32_t kFarDistance = 0x808C0F34;    // float: from here a kart is far
constexpr uint32_t kRacedata = 0x809BD728;       // RaceConfig*, s8 hudPlayerIds[4] at +0xB84
constexpr uint32_t kHudPlayers = 0xB84;

struct Order {
    uint32_t rank;
    uint32_t order;
    uint32_t distance;
    uint32_t state;
    int32_t count;
};

int32_t Get(uint32_t address) { return static_cast<int32_t>(WideBytes::Read(address)); }
void Put(uint32_t address, int32_t value) { WideBytes::Write(address, static_cast<uint32_t>(value)); }
// A u8 racer id the game reads as a signed byte: 0xFF is none (-1).
int32_t RacerId(uint32_t address) {
    const uint32_t value = WideBytes::Read(address);
    return value == 0xFF ? -1 : static_cast<int32_t>(value);
}
uint32_t State(const Order& o, int32_t i) { return Memory::Read32(o.state + 4u * static_cast<uint32_t>(i)); }
float Distance(const Order& o, int32_t i) { return Memory::ReadFloat32(o.distance + 4u * static_cast<uint32_t>(i)); }

uint32_t Clip(int32_t kart) {
    const uint32_t players = Memory::Read32(Memory::Read32(kKartManager) + kKartPlayers);
    const uint32_t player = Memory::Read32(players + 4u * static_cast<uint32_t>(kart));
    return Memory::Read32(Memory::Read32(player) + kKartClip);
}

// 0x8067E0BC: unless exactly one kart has rank 0, the last kart in view with rank 0 gets the rank
// no kart has.
void RepairRank(const Order& o) {
    int32_t zeros = 0;
    int32_t kart = -1;
    for (int32_t i = 0; i < o.count; ++i) {
        if (Get(o.rank + i) == 0) {
            ++zeros;
            if (State(o, i) != 0) kart = i;
        }
    }
    if (zeros == 1) return;
    int64_t sum = 0;
    for (int32_t i = 0; i < o.count; ++i) sum += Get(o.rank + i);
    const int64_t missing = int64_t(o.count) * (o.count - 1) / 2 - sum;
    if (kart < 0 || missing < 0 || missing >= o.count) return;
    Put(o.rank + kart, static_cast<int32_t>(missing));
    Put(o.order + static_cast<uint32_t>(missing), kart);
}

bool g_logged = false;

} // namespace

extern "C" void EffectsOrder_Update_8067de14(CpuContext* ctx) {
    if (ctx->gpr[4] == 0) EffectPools_Frame();
    if (!WideBytes::Enabled()) {
        MKW_GUEST_NEXT(8067DE14)(ctx);
        return;
    }
    if (LocalVs::LargeField() && LocalVs::SimulationOnlyTick()) return;
    const uint32_t self = ctx->gpr[3];
    const uint32_t screen = ctx->gpr[4];
    const Order o{Memory::Read32(self + kRank), Memory::Read32(self + kOrder), Memory::Read32(self + kDistance),
                  Memory::Read32(self + kState), static_cast<int32_t>(Memory::Read32(self + kCount))};
    if (!g_logged) {
        g_logged = true;
        RT_LOGF("effects-order", "past 255 racers: screen %u orders %d karts natively\n", screen, o.count);
    }

    const float ownDistance = Memory::ReadFloat32(kConstants + 0x34);
    const float clippedDistance = Memory::ReadFloat32(kConstants + 0x38);
    const float farDistance = Memory::ReadFloat32(kConstants + 0x3C);
    const float farLimit = Memory::ReadFloat32(kFarDistance);
    const uint32_t screenObject = Memory::Read32(Memory::Read32(Memory::Read32(kScreens) + kScreenList) + 4u * screen);
    const int32_t shown = RacerId(screenObject + kScreenKart);
    for (int32_t i = 0; i < o.count; ++i) {
        const uint32_t at = 4u * static_cast<uint32_t>(i);
        if (i == shown) {
            Memory::WriteFloat32(o.distance + at, ownDistance);
            Memory::Write32(o.state + at, kOwnKart);
            Put(o.rank + i, 0);
            Put(o.order, i);
            continue;
        }
        const uint32_t clip = Clip(i);
        if (Memory::Read8(clip + screen + kClipFlags) & 1) {
            Memory::WriteFloat32(o.distance + at, clippedDistance);
            Memory::Write32(o.state + at, kClipped);
            continue;
        }
        const float distance = Memory::ReadFloat32(clip + 4u * screen + kClipDistance);
        Memory::WriteFloat32(o.distance + at, distance);
        if (distance >= farLimit) {
            Memory::Write32(o.state + at, kFar);
            Memory::WriteFloat32(o.distance + at, farDistance);
        } else {
            Memory::Write32(o.state + at, kInView);
        }
    }

    RepairRank(o);

    const uint32_t racedata = Memory::Read32(kRacedata);
    for (int32_t i = 0; i < o.count; ++i) {
        if (State(o, i) != kInView) continue;
        int32_t ahead = Get(o.rank + i) - 1;
        if (ahead == -1) {
            // No rank: the kart takes the place the screen's own kart had at the start.
            Put(o.rank + i, RacerId(racedata + kHudPlayers + screen));
            ahead = Get(o.rank + i) - 1;
            Put(o.order + screen, i);
        }
        // The game skips place 1 only (it stays behind the own kart); a rank outside the order is no place.
        if (ahead <= 0 || ahead + 1 >= o.count) continue;
        const int32_t other = Get(o.order + static_cast<uint32_t>(ahead));
        if (other < 0 || other >= o.count) continue;
        const uint32_t otherState = State(o, other);
        const bool passes = otherState == kFar || otherState == kClipped ||
                            (otherState == kInView && Distance(o, i) < Distance(o, other));
        if (!passes) continue;
        Put(o.rank + i, Get(o.rank + i) - 1);
        Put(o.rank + other, Get(o.rank + other) + 1);
        Put(o.order + static_cast<uint32_t>(ahead), i);
        Put(o.order + static_cast<uint32_t>(ahead) + 1, other);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8067DE14, EffectsOrder_Update_8067de14, "EffectsOrder_Update_8067de14");

static bool EffectsOrder_IsHidden(uint32_t holder, bool largeField) {
    static const bool enabled = [] {
        const char* v = std::getenv("MKW100_TEST_FAST_FX");
        return !v || std::atoi(v) != 0;
    }();
    // let the visibility transition retire existing effects before throttling
    return enabled && (largeField || LocalVs::LargeField()) && Memory::Read8(holder + 7) && Memory::Read8(holder + 8);
}
bool EffectsOrder_Hidden(uint32_t holder) { return EffectsOrder_IsHidden(holder, false); }

static void AdvanceThunderTimers(CpuContext* ctx, uint32_t holder) {
    using namespace MemoryInline;
    // both strike timers run independently of the holder's frame count.
    const uint32_t bolt = FlatRead32(holder + 0x4C);
    const uint32_t cloud = FlatRead32(holder + 0x50);
    if (bolt == 70 || cloud == 70) {
        // let the game retire the flash and switch to the shrink effect on time.
        MKW_GUEST_FUNC(8069DBA4)(ctx);
        return;
    }
    if (bolt < 690) FlatWrite32(holder + 0x4C, bolt + 1);
    if (cloud < 540) FlatWrite32(holder + 0x50, cloud + 1);
}

static void TraceThunderEffects(uint32_t holder) {
    const uint32_t info = Memory::Read32(MKW_GADDR(809BD730));
    if (!info || Memory::Read32(info + 0x28) != 2) return;
    const uint32_t tick = Memory::Read32(info + 0x20);
    static uint32_t last, total, bolts, clouds, live, overdue;
    if (tick != last) {
        if (total && ((last >= 598 && last <= 680) || last % 60 == 0)) {
            RT_LOGF("effects-order", "tick %u: holders %u, strikes %u, clouds %u, live flashes %u, overdue %u\n",
                    last, total, bolts, clouds, live, overdue);
        }
        last = tick;
        total = bolts = clouds = live = overdue = 0;
    }
    const bool bolt = Memory::Read32(holder + 0x4C) <= 70;
    const bool cloud = Memory::Read32(holder + 0x50) <= 70;
    const bool flash = Memory::Read8(holder + 0xBC) != 0;
    ++total;
    bolts += bolt;
    clouds += cloud;
    live += flash;
    overdue += flash && !bolt && !cloud;
}

// Inside Effects::Mgr::Update, which asks for every racer, twice: answered once a step.
static int g_effectsLargeField = -1;  // -1: outside
void EffectsOrder_Step(bool begins) { g_effectsLargeField = begins ? LocalVs::LargeField() : -1; }

bool EffectsOrder_Skips(uint32_t holder) {
    if (g_effectsLargeField == 0) return false;
    if (LocalVs::SimulationOnlyTick() && (g_effectsLargeField == 1 || LocalVs::LargeField())) return true;
    // stagger offscreen emitters and keep their clocks in step with the race
    return EffectsOrder_IsHidden(holder, g_effectsLargeField == 1) && (Memory::Read32(holder + 0x130) + (holder >> 3)) % 15 != 0;
}

extern "C" void EffectsOrder_PlayerUpdate_80693d84(CpuContext* ctx) {
    EffectsAhead_Begin(ctx);
    const uint32_t holder = ctx->gpr[3];
    static const bool trace = std::getenv("MKW100_TEST_ITEMS") != nullptr;
    if (EffectsOrder_Skips(holder)) {
        Memory::Write32(holder + 0x130, Memory::Read32(holder + 0x130) + 1);
        AdvanceThunderTimers(ctx, holder);
        if (trace) TraceThunderEffects(holder);
        return;
    }
    EffectsAhead_PlayerUpdate(ctx, MKW_GUEST_NEXT(80693D84));
    if (trace) TraceThunderEffects(holder);
}
REGISTER_NATIVE_WRAPPER_AS(0x80693D84, EffectsOrder_PlayerUpdate_80693d84, "EffectsOrder_PlayerUpdate_80693d84");
