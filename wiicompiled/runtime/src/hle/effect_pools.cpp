// mkw100: room for particle effects in big races.
//
// Effect::EffectManager::createInstance (0x8067B4C8) has EGG::EffectManager::CreateMemoryManager
// (0x80224768) carve the nw4r effect pools out of a heap once, at boot, for 150 effects, 250
// emitters, 250 particle managers and 1500 particles: enough for 12 karts. Every kart keeps
// exhaust and drift effects going, so past a few dozen racers the pools ran dry and
// nw4r::ef::EffectSystem::CreateEffect returned null: a lightning strike flashed on only some
// of the field, and other one-off effects went missing the same way. The pools are made up to
// kScale times larger (about 0.5 MB per step, once for the session), as far as the heap keeps
// kHeadroom free; with the 14.5 MB the boot heap has free in all three products that is 2x.
// Measured headless: 128 racers with items had over 1,000 failed effect creations at 1x and none
// at 2x, 3x or 4x; 255 racers and Item Fever / Retro Rewind at 100 none at 2x. Shortages
// are counted in the log.
//
// Room for what matters. An effect is made of emitters, each with a particle manager, and particles; whatever finds no
// place in its pool is left out without a word. Past 12 racers one rule decides who may take the last places, for all four
// pools and at every request (effect, child emitter, particle), by the effect's group:
//   everything that is no racer's own (explosions, items, POW, course objects) and the racer a screen follows: always;
//   the kNearRacers nearest racers in view: while more than 1/8 of the pool is free;
//   all others: while more than 1/4 is free.
// "No place" is an answer the game knows. Pictures only: nothing of the race asks whether an effect is there.
// MKW100_TEST_EFFECT_RULE=0 turns the rule off for comparisons; MKW100_TRACE_EFFECTS=1 logs the counts every ten seconds,
// otherwise they are logged only when something was left out.
//
// Lightning strikes every racer within six frames (Effects::Player::UpdateThunderEffects, 0x8069DBA4), and one bolt
// (rk_thunder) has four child emitters: 255 racers want some 1,275 emitters, the doubled pool has 500. The racers come one
// after the other, so by the rule alone the bolts would go to the lowest numbers: past 12 racers only the screens' racers and
// the kNearRacers nearest in view get one. Who is hit and for how long is untouched.
//
// The orange ball of a bomb car, a Bob-omb and a blue shell is a model (bombCore.brres), not one of these effects.

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {

constexpr uint32_t kScale = 4;  // 3x already left no failed effects at 128 racers with items
constexpr uint32_t kCountFields[] = {0x4, 0x8, 0xC, 0x10};  // effects, emitters, particle managers, particles
constexpr uint32_t kUnitBytes[] = {160, 312, 220, 232};      // their sizes in CreateMemoryManager
constexpr uint32_t kHeadroom = 13u << 20;  // left free: Item Fever later needs about 12.3 MB in one block (5x crashed it)
constexpr uint32_t kExpHeapMagic = 0x45585048;  // 'EXPH', MEMiHeapHead
constexpr uint32_t kAllocatableForExpHeap = 0x80199180;  // MEM::GetAllocatableSizeForExpHeapEx(heap, align)

constexpr uint32_t kEffectSystemAt = 0x802AB4F8;   // nw4r::ef::EffectSystem; its first field is the MemoryManager*
constexpr uint32_t kNearRacers = 48;               // per screen
constexpr uint32_t kBoltFrames = 70;               // the strike's part of the two timers
constexpr uint32_t kBoltRacedata = 0x809BD728;     // Racedata*: racer count +0x24
constexpr uint32_t kBoltManager = 0x809C21D0;      // Effects::Mgr*: screens +0x4, an order per screen +0x9D8 (effects_order.cpp)
constexpr uint32_t kBoltHidden = 0x4;              // Effects::Player: u8, no item effects while set
constexpr uint32_t kBoltTimer = 0x4C;              // frames since the strike; +0x50 the same for a second one
constexpr uint32_t kBoltUpdates = 0x130;           // counts up every frame
constexpr uint32_t kBoltRacer = 0x12E;
constexpr uint32_t kKartGroups = 8;                // nw4r groups before racer 0's, then 4 a racer (effect_groups.cpp)
constexpr uint32_t kPoolFree = 0xC;                // u16, places left
constexpr uint32_t kActivityCountAt = kEffectSystemAt + 0xC014, kActivityListsAt = kEffectSystemAt + 0xC018;  // effect_groups.cpp
constexpr uint32_t kActivityBytes = 0x1C;
constexpr uint32_t kNoGroup = 0xFFFFFFFF;
constexpr uint32_t kReportFrames = 600;

enum EffectPool : uint32_t { kEffects, kEmitters, kManagers, kParticles, kPools };
constexpr uint32_t kPoolAt[kPools] = {0xC, 0x18, 0x24, 0x30};  // nw4r::ef::MemoryManager; the pool's size 8 bytes before
enum EffectRank : uint32_t { kFarRacer, kNearRacer, kFirstRank, kRanks };  // kFirstRank: no racer's own, or a screen's racer

uint32_t g_poolLowest[kPools] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
uint32_t g_poolRefused[kPools][kRanks] = {}, g_poolEmpty[kPools][kRanks] = {};  // by the rule; pool empty
uint32_t g_queueFull = 0;
uint32_t g_effectFrame = 0;                        // counts the orders of screen 0
uint32_t g_creatingGroup = kNoGroup;               // an effect gets its group only after its first emitter

// By racer: rank for effects as of g_rankFrame. Pictures only, so not in save states.
std::vector<uint8_t> g_racerRank;
uint32_t g_rankFrame = 0;
std::vector<uint8_t> g_boltShown;                  // the last strike's
uint32_t g_boltUpdate = 0, g_boltLast = 0;

uint32_t BoltRacers() {
    const uint32_t racedata = Memory::Read32(kBoltRacedata);
    return Memory::IsObjectRam(racedata) ? WideBytes::Read(racedata + 0x24) : 0;
}

struct BoltScreen { uint32_t state, distance; };
uint32_t BoltScreens(BoltScreen (&out)[4]) {
    const uint32_t manager = Memory::Read32(kBoltManager);
    if (!Memory::IsObjectRam(manager)) return 0;
    const uint32_t orders = Memory::Read32(manager + 0x9D8), count = std::min<uint32_t>(Memory::Read32(manager + 0x4), 4);
    if (!Memory::IsObjectRam(orders)) return 0;
    uint32_t found = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t order = Memory::Read32(orders + 4 * i);
        if (Memory::IsObjectRam(order)) out[found++] = {Memory::Read32(order + 0xC), Memory::Read32(order + 0x8)};
    }
    return found;
}

uint32_t PoolSize(uint32_t manager, EffectPool which) { return Memory::Read32(manager + kPoolAt[which] - 8); }

uint32_t PoolFree(uint32_t manager, EffectPool which) {
    const uint32_t pool = Memory::Read32(manager + kPoolAt[which]);
    return pool != 0 ? Memory::Read16(pool + kPoolFree) : 0;
}

// Ranks every racer: a screen's own, the kNearRacers nearest in view of each screen, the rest.
void RankRacers(uint32_t racers) {
    BoltScreen screens[4];
    const uint32_t count = BoltScreens(screens);
    g_racerRank.assign(racers, uint8_t(count == 0 ? kFirstRank : kFarRacer));
    static std::vector<float> nearest;
    for (uint32_t s = 0; s < count; ++s) {
        nearest.clear();
        for (uint32_t i = 0; i < racers; ++i) {
            if (Memory::Read32(screens[s].state + 4 * i) == 1) nearest.push_back(Memory::ReadFloat32(screens[s].distance + 4 * i));
        }
        float limit = -1.0f;
        if (!nearest.empty()) {
            const std::size_t last = std::min<std::size_t>(nearest.size(), kNearRacers) - 1;
            std::nth_element(nearest.begin(), nearest.begin() + std::ptrdiff_t(last), nearest.end());
            limit = nearest[last];
        }
        for (uint32_t i = 0; i < racers; ++i) {
            const uint32_t state = Memory::Read32(screens[s].state + 4 * i);
            const EffectRank rank = state == 0 ? kFirstRank
                                    : state == 1 && Memory::ReadFloat32(screens[s].distance + 4 * i) <= limit ? kNearRacer : kFarRacer;
            g_racerRank[i] = std::max(g_racerRank[i], uint8_t(rank));
        }
    }
}

EffectRank RankOf(uint32_t group) {
    if (group < kKartGroups) return kFirstRank;
    const uint32_t racers = BoltRacers(), racer = (group - kKartGroups) / 4;
    if (racers <= 12 || racer >= racers) return kFirstRank;
    if (g_rankFrame != g_effectFrame || g_racerRank.size() != racers) {
        RankRacers(racers);
        g_rankFrame = g_effectFrame;
    }
    return EffectRank(g_racerRank[racer]);
}

uint32_t EffectGroupOf(uint32_t effect) { return g_creatingGroup != kNoGroup ? g_creatingGroup : Memory::Read32(effect + 0x40); }

// Whether a request of `group` may take a place in this pool.
bool RoomFor(uint32_t manager, EffectPool which, uint32_t group) {
    const uint32_t free = PoolFree(manager, which), size = PoolSize(manager, which);
    g_poolLowest[which] = std::min(g_poolLowest[which], free);
    if (free * 4 > size) return true;
    const EffectRank rank = RankOf(group);
    if (free == 0) {
        ++g_poolEmpty[which][rank];
        return true;  // the game finds that out itself
    }
    static const char* const testRule = std::getenv("MKW100_TEST_EFFECT_RULE");
    if (rank == kFirstRank || (rank == kNearRacer && free * 8 > size) || (testRule && testRule[0] == '0')) return true;
    ++g_poolRefused[which][rank];
    return false;
}

void EffectsReport() {
    static const bool trace = std::getenv("MKW100_TRACE_EFFECTS") != nullptr;
    static const char* const names[kPools] = {"effects", "emitters", "managers", "particles"};
    bool any = g_queueFull != 0;
    for (uint32_t p = 0; p < kPools; ++p) {
        for (uint32_t r = 0; r < kRanks; ++r) any = any || g_poolRefused[p][r] != 0 || g_poolEmpty[p][r] != 0;
    }
    const uint32_t manager = Memory::Read32(kEffectSystemAt);
    if ((any || trace) && manager != 0) {
        for (uint32_t p = 0; p < kPools; ++p) {
            if (g_poolLowest[p] == 0xFFFF) continue;
            RT_LOGF("effects", "%s: at least %u of %u free; kept back for more important ones: %u far, %u near; pool empty: %u far, %u near, %u important\n",
                    names[p], g_poolLowest[p], PoolSize(manager, EffectPool(p)), g_poolRefused[p][kFarRacer], g_poolRefused[p][kNearRacer],
                    g_poolEmpty[p][kFarRacer], g_poolEmpty[p][kNearRacer], g_poolEmpty[p][kFirstRank]);
        }
        const uint32_t lists = Memory::Read32(kActivityListsAt), groups = Memory::Read32(kActivityCountAt);
        uint32_t others = 0, held[kRanks] = {};
        for (uint32_t g = 0; lists != 0 && g < groups; ++g) {
            const uint32_t list = lists + g * kActivityBytes, count = Memory::Read16(list + 0x8) + Memory::Read16(list + 0x14);
            if (g < kKartGroups) others += count;
            else if (count != 0) held[RankOf(g)] += count;
        }
        RT_LOGF("effects", "effects now: %u of far racers, %u of near ones, %u of the screens' racers, %u of no racer; queue full %u times\n",
                held[kFarRacer], held[kNearRacer], held[kFirstRank], others, g_queueFull);
    }
    std::fill_n(g_poolLowest, uint32_t(kPools), 0xFFFFu);
    for (uint32_t p = 0; p < kPools; ++p) {
        std::fill_n(g_poolRefused[p], uint32_t(kRanks), 0u);
        std::fill_n(g_poolEmpty[p], uint32_t(kRanks), 0u);
    }
    g_queueFull = 0;
}

// Who gets a bolt from the strike that starts now.
void BoltChoose(uint32_t racers) {
    RankRacers(racers);
    g_rankFrame = g_effectFrame;
    g_boltShown.assign(racers, 0);
    uint32_t shown = 0;
    for (uint32_t i = 0; i < racers; ++i) {
        g_boltShown[i] = g_racerRank[i] != kFarRacer ? 1 : 0;
        shown += g_boltShown[i];
    }
    const uint32_t manager = Memory::Read32(kEffectSystemAt);
    if (manager != 0) {
        RT_LOGF("effects", "lightning: bolts for %u of %u racers; pools free: %u effects, %u emitters, %u managers, %u particles\n", shown, racers,
                PoolFree(manager, kEffects), PoolFree(manager, kEmitters), PoolFree(manager, kManagers), PoolFree(manager, kParticles));
    }
}

} // namespace

// Once a frame, before the race's effects: the screen's order of the racers is worked out (effects_order.cpp).
void EffectPools_Frame() {
    if (++g_effectFrame % kReportFrames == 0) EffectsReport();
}

// The largest free block of the EGG heap at `heap` (0 if it is not an expanded heap).
static uint32_t HeapAllocatable(CpuContext* ctx, uint32_t heap) {
    if (heap < 0x80000000u) return 0;
    const uint32_t rvl = Memory::Read32(heap + 0x10);  // EGG::Heap: MEMiHeapHead*
    if (rvl < 0x80000000u || Memory::Read32(rvl) != kExpHeapMagic) return 0;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = rvl;
    ctx->gpr[4] = 32;
    InvokeIndirectCpu(kAllocatableForExpHeap, ctx);
    const uint32_t size = ctx->gpr[3];
    *ctx = saved;
    return size;
}

// EGG::EffectManager::CreateMemoryManager(this, r4 config {heap, effects, emitters, managers, particles})
// The factor is the largest up to kScale that still leaves kHeadroom free in the heap: Item Fever
// fills its boot heap more than the base game, and the full 6x starved it (an archive load then
// called through a stomped pointer). MKW100_TEST_EFFECT_SCALE (tests only) forces a factor.
extern "C" void EffectPools_CreateMemoryManager_80224768(CpuContext* ctx) {
    const uint32_t config = ctx->gpr[4];
    static const char* const testScale = std::getenv("MKW100_TEST_EFFECT_SCALE");
    if (config >= 0x80000000u) {
        uint32_t heap = Memory::Read32(config);
        if (heap == 0) heap = Memory::Read32(0x8038CC00 - 23904);  // the game's default (r13 - 0x5D60)
        uint64_t base = 544;
        for (int i = 0; i < 4; ++i) base += uint64_t(Memory::Read32(config + kCountFields[i]) & 0xFFFF) * kUnitBytes[i] + 32;
        const uint32_t free = HeapAllocatable(ctx, heap);
        uint32_t scale = kScale;
        if (testScale) {
            scale = uint32_t(std::max(1, std::atoi(testScale)));
        } else {
            while (scale > 1 && base * scale + kHeadroom > free) --scale;
        }
        uint32_t counts[4];
        for (int i = 0; i < 4; ++i) {
            const uint32_t field = config + kCountFields[i];
            counts[i] = std::min<uint32_t>(Memory::Read32(field) * scale, 0xFFFF);
            Memory::Write32(field, counts[i]);
        }
        RT_LOGF("effects", "effect pools x%u (heap %u KB free): %u effects, %u emitters, %u particle managers, %u particles\n",
                scale, free >> 10, counts[0], counts[1], counts[2], counts[3]);
    }
    MKW_GUEST_NEXT(80224768)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80224768, EffectPools_CreateMemoryManager_80224768,
                           "EffectPools_CreateMemoryManager_80224768");

// nw4r::ef::EffectSystem::CreateEffect(this, resource, group, ...) -> Effect* or null
// Every effect starts here, and takes its place from lists that all effects share. So with karts on several threads (kart_loops.cpp) a kart
// waits its turn here. kart_gates.cpp covers the effects of the karts themselves; until 1.2.0 those of course objects that a kart touches
// did not wait: smoke of the mine carts, oil, Cataquacks, boulders, penguins. Two at once could close a list to a circle, a freeze.
extern "C" void EffectPools_CreateEffect_80027380(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    const uint32_t group = ctx->gpr[5], manager = Memory::Read32(ctx->gpr[3]);
    // Its first emitter and that one's particle manager come with it.
    if (manager != 0 && !(RoomFor(manager, kEffects, group) && RoomFor(manager, kEmitters, group) && RoomFor(manager, kManagers, group))) {
        ctx->gpr[3] = 0;
        return;
    }
    const uint32_t before = g_creatingGroup;
    g_creatingGroup = group;
    MKW_GUEST_NEXT(80027380)(ctx);
    g_creatingGroup = before;
}
REGISTER_NATIVE_WRAPPER_AS(0x80027380, EffectPools_CreateEffect_80027380, "EffectPools_CreateEffect_80027380");

// nw4r::ef::Effect::CreateEmitter(this, resource, ...) -> Emitter* or null: the emitters other emitters start
extern "C" void EffectPools_CreateEmitter_80026680(CpuContext* ctx) {
    const uint32_t effect = ctx->gpr[3], manager = Memory::Read32(Memory::Read32(effect + 0x20)), group = EffectGroupOf(effect);
    if (manager != 0 && !(RoomFor(manager, kEmitters, group) && RoomFor(manager, kManagers, group))) {
        ctx->gpr[3] = 0;
        return;
    }
    MKW_GUEST_NEXT(80026680)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80026680, EffectPools_CreateEmitter_80026680, "EffectPools_CreateEmitter_80026680");

// nw4r::ef::ParticleManager::CreateParticle(this, ...) -> Particle* or null; +0x20 the emitter, whose effect is at +0xBC
extern "C" void EffectPools_CreateParticle_80033780(CpuContext* ctx) {
    const uint32_t effect = Memory::Read32(Memory::Read32(ctx->gpr[3] + 0x20) + 0xBC);
    const uint32_t manager = Memory::Read32(Memory::Read32(effect + 0x20));
    if (manager != 0 && !RoomFor(manager, kParticles, EffectGroupOf(effect))) {
        ctx->gpr[3] = 0;
        return;
    }
    MKW_GUEST_NEXT(80033780)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80033780, EffectPools_CreateParticle_80033780, "EffectPools_CreateParticle_80033780");

// nw4r::ef::CreationQueue: what emitters and particles start during a frame waits here, 1,024 at most; the rest is dropped.
extern "C" void EffectPools_QueueParticle_80037bf0(CpuContext* ctx) {
    if (int32_t(Memory::Read32(ctx->gpr[3])) >= 1024) ++g_queueFull;
    MKW_GUEST_NEXT(80037BF0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80037BF0, EffectPools_QueueParticle_80037bf0, "EffectPools_QueueParticle_80037bf0");
extern "C" void EffectPools_QueueEmitter_80037d70(CpuContext* ctx) {
    if (int32_t(Memory::Read32(ctx->gpr[3])) >= 1024) ++g_queueFull;
    MKW_GUEST_NEXT(80037D70)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80037D70, EffectPools_QueueEmitter_80037d70, "EffectPools_QueueEmitter_80037d70");

// Effects::Player::UpdateThunderEffects(this): both timers start at 0 when lightning strikes (Item::Player, 0x80798728).
extern "C" void EffectPools_Thunder_8069dba4(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3], racers = BoltRacers();
    if (racers <= 12) {
        MKW_GUEST_NEXT(8069DBA4)(ctx);
        return;
    }
    const uint32_t first = Memory::Read32(self + kBoltTimer), second = Memory::Read32(self + kBoltTimer + 4);
    const uint32_t racer = WideBytes::Read(self + kBoltRacer);
    if ((first >= kBoltFrames && second >= kBoltFrames) || racer >= racers) {
        MKW_GUEST_NEXT(8069DBA4)(ctx);
        return;
    }
    if (first == 0 || second == 0) {  // the strike's first frame: the racers come here one after the other
        const uint32_t update = Memory::Read32(self + kBoltUpdates);
        if (update != g_boltUpdate || racer <= g_boltLast || g_boltShown.size() != racers) BoltChoose(racers);
        g_boltUpdate = update;
        g_boltLast = racer;
    }
    if (racer >= g_boltShown.size() || g_boltShown[racer]) {
        MKW_GUEST_NEXT(8069DBA4)(ctx);
        if (racer == 0 && (first == 15 || second == 15)) {
            // EGG::Effect +0x74: the handle, {id, effect*}; the effect's own id is at +0x8.
            const uint32_t bolt = Memory::Read32(self + (first == 15 ? 0x210 : 0x214));
            const uint32_t effect = bolt != 0 ? Memory::Read32(bolt + 0x78) : 0;
            const bool there = effect != 0 && Memory::Read32(effect + 0x8) == Memory::Read32(bolt + 0x74);
            const uint32_t manager = Memory::Read32(kEffectSystemAt);
            RT_LOGF("effects", "lightning: racer 0's own bolt is %s; %u emitters free\n", there ? "there" : "MISSING",
                    manager != 0 ? PoolFree(manager, kEmitters) : 0);
        }
        return;
    }
    const uint8_t hidden = Memory::Read8(self + kBoltHidden);
    Memory::Write8(self + kBoltHidden, 1);
    MKW_GUEST_NEXT(8069DBA4)(ctx);
    Memory::Write8(self + kBoltHidden, hidden);
}
REGISTER_NATIVE_WRAPPER_AS(0x8069DBA4, EffectPools_Thunder_8069dba4, "EffectPools_Thunder_8069dba4");
