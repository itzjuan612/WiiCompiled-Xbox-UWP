// mkw100: karts on several threads (kart_loops.cpp). The game functions below change what all karts share: sounds, effects, items,
// random numbers. Called from a kart, they first wait until every kart before it in the game's order is done, so they run in that
// order; anywhere else they run as before. Functions with a native wrapper of their own do the same there.

#include "abi_bridge.h"
#include "guest_abi/access_trace.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "memory.h"
#include "start_grid.h"
#include "guest_abi/wide_bytes.h"
#include "runtime_log.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>
#include <vector>

namespace {
// MKW100_TEST_BOOSTS (cpu_way.cpp): each time a kart starts or ends a boost effect on racer 0, which kart it was. The kart is found
// by its Kart::Move, which the callers keep in one of r25 to r31. Past 255 racers another racer's number cut to a byte shows here.
bool KartGateRam(uint32_t a) { return (a >= 0x80000000u && a < 0x81800000u) || (a >= 0x90000000u && a < 0xA0000000u); }
void KartGateWho(const CpuContext* ctx, const char* what) {
    static const bool on = std::getenv("MKW100_TEST_BOOSTS") != nullptr;
    if (!on) return;
    const uint32_t effects = Memory::Read32(0x809C21D0), players = KartGateRam(effects) ? Memory::Read32(effects + 0x68) : 0;
    const uint32_t manager = Memory::Read32(0x809C18F8), karts = KartGateRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    if (!KartGateRam(players) || !KartGateRam(karts) || Memory::Read32(players) != ctx->gpr[3]) return;
    int racer = -1;
    for (int r = 25; r < 32 && racer < 0; ++r) {
        const uint32_t move = ctx->gpr[r], link = KartGateRam(move) ? Memory::Read32(move) : 0, values = KartGateRam(link) ? Memory::Read32(link) : 0;
        if (!KartGateRam(values)) continue;
        const uint32_t id = WideBytes::Read(values + 0x10);
        const uint32_t kart = id < 0x4000 ? Memory::Read32(karts + 4 * id) : 0;
        if (KartGateRam(kart) && KartGateRam(Memory::Read32(kart)) && Memory::Read32(Memory::Read32(kart) + 0x28) == move) racer = int(id);
    }
    static std::atomic<uint32_t> own{0}, others{0};
    const uint32_t mine = racer == 0 ? ++own : own.load(), wrong = racer > 0 ? ++others : others.load();
    RT_LOGF("boosts", "%s on racer 0 by racer %d, lr %08X, value %d; so far %u of its own, %u of other racers\n", what, racer, ctx->lr, int(ctx->gpr[4]), mine, wrong);
}
} // namespace

bool EffectsOrder_Hidden(uint32_t holder);
bool FarCpu_MutedKart(uint32_t actor);

extern "C" void KartGate_RandomNextFloatLimited_805556a8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(805556A8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805556A8, KartGate_RandomNextFloatLimited_805556a8, "KartGate_RandomNextFloatLimited_805556a8");

extern "C" void KartGate_EffectsItemVan_8068d5e8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8068D5E8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8068D5E8, KartGate_EffectsItemVan_8068d5e8, "KartGate_EffectsItemVan_8068d5e8");

extern "C" void KartGate_EffectsBoostA_806a3948(CpuContext* ctx) {
    if (EffectsOrder_Hidden(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    KartGateWho(ctx, "boost effect A");
    MKW_GUEST_NEXT(806A3948)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806A3948, KartGate_EffectsBoostA_806a3948, "KartGate_EffectsBoostA_806a3948");

extern "C" void KartGate_EffectsBoostB_806a3ac4(CpuContext* ctx) {
    if (EffectsOrder_Hidden(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    KartGateWho(ctx, "boost effect B");
    MKW_GUEST_NEXT(806A3AC4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806A3AC4, KartGate_EffectsBoostB_806a3ac4, "KartGate_EffectsBoostB_806a3ac4");

extern "C" void KartGate_EffectsHit_806a65ec(CpuContext* ctx) {
    if (EffectsOrder_Hidden(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806A65EC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806A65EC, KartGate_EffectsHit_806a65ec, "KartGate_EffectsHit_806a65ec");

extern "C" void KartGate_EffectsMegaA_806aa1c8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AA1C8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AA1C8, KartGate_EffectsMegaA_806aa1c8, "KartGate_EffectsMegaA_806aa1c8");

extern "C" void KartGate_EffectsMegaB_806aa4cc(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AA4CC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AA4CC, KartGate_EffectsMegaB_806aa4cc, "KartGate_EffectsMegaB_806aa4cc");

extern "C" void KartGate_EffectsMegaC_806aa988(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AA988)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AA988, KartGate_EffectsMegaC_806aa988, "KartGate_EffectsMegaC_806aa988");

extern "C" void KartGate_EffectsOutOfCourse_806ab6b0(CpuContext* ctx) {
    if (EffectsOrder_Hidden(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AB6B0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AB6B0, KartGate_EffectsOutOfCourse_806ab6b0, "KartGate_EffectsOutOfCourse_806ab6b0");

extern "C" void KartGate_EffectsWater_806ab8a0(CpuContext* ctx) {
    if (EffectsOrder_Hidden(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AB8A0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AB8A0, KartGate_EffectsWater_806ab8a0, "KartGate_EffectsWater_806ab8a0");

extern "C" void KartGate_EffectsVenice_806abb1c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806ABB1C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806ABB1C, KartGate_EffectsVenice_806abb1c, "KartGate_EffectsVenice_806abb1c");

extern "C" void KartGate_EffectsRespawn_806ac400(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806AC400)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806AC400, KartGate_EffectsRespawn_806ac400, "KartGate_EffectsRespawn_806ac400");

extern "C" void KartGate_EffectsRespawnBoost_806b2964(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    KartGateWho(ctx, "respawn boost effect");
    MKW_GUEST_NEXT(806B2964)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B2964, KartGate_EffectsRespawnBoost_806b2964, "KartGate_EffectsRespawnBoost_806b2964");

extern "C" void KartGate_EffectsBoostEnd_806b2dac(CpuContext* ctx) {
    if (EffectsOrder_Hidden(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    KartGateWho(ctx, "boost effect end");
    MKW_GUEST_NEXT(806B2DAC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B2DAC, KartGate_EffectsBoostEnd_806b2dac, "KartGate_EffectsBoostEnd_806b2dac");

extern "C" void KartGate_EffectsOneTime_806b5b28(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806B5B28)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B5B28, KartGate_EffectsOneTime_806b5b28, "KartGate_EffectsOneTime_806b5b28");

extern "C" void KartGate_SoundHold_80708040(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708040)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708040, KartGate_SoundHold_80708040, "KartGate_SoundHold_80708040");

extern "C" void KartGate_SoundStart_807082d8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(807082D8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807082D8, KartGate_SoundStart_807082d8, "KartGate_SoundStart_807082d8");

extern "C" void KartGate_SoundGround_80708b44(CpuContext* ctx) {
    // apply the guest's early exits before waiting for shared audio.
    if (KartWorkers::CurrentThread() >= 0 && (ctx->gpr[4] > 7 ||
        (!Memory::Read8(ctx->gpr[3] + 0xE0) && Memory::Read32(0x809C26AC) - 0x32u > 2))) return;
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708B44)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708B44, KartGate_SoundGround_80708b44, "KartGate_SoundGround_80708b44");

extern "C" void KartGate_SoundBoost_80708bac(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() >= 0 && FarCpu_MutedKart(ctx->gpr[3])) return;
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708BAC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708BAC, KartGate_SoundBoost_80708bac, "KartGate_SoundBoost_80708bac");

extern "C" void KartGate_SoundRamp_80708d48(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80708D48)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80708D48, KartGate_SoundRamp_80708d48, "KartGate_SoundRamp_80708d48");

extern "C" void KartGate_SoundCannon_80709150(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80709150)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80709150, KartGate_SoundCannon_80709150, "KartGate_SoundCannon_80709150");

extern "C" void KartGate_SoundBush_8070b09c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8070B09C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8070B09C, KartGate_SoundBush_8070b09c, "KartGate_SoundBush_8070b09c");

extern "C" void KartGate_SoundHorn_807091ac(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(807091AC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807091AC, KartGate_SoundHorn_807091ac, "KartGate_SoundHorn_807091ac");

extern "C" void KartGate_SoundNewLimited_80709980(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80709980)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80709980, KartGate_SoundNewLimited_80709980, "KartGate_SoundNewLimited_80709980");

extern "C" void KartGate_SoundOtherKart_8070c8e4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8070C8E4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8070C8E4, KartGate_SoundOtherKart_8070c8e4, "KartGate_SoundOtherKart_8070c8e4");

extern "C" void KartGate_SoundObject_808204fc(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808204FC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808204FC, KartGate_SoundObject_808204fc, "KartGate_SoundObject_808204fc");

extern "C" void KartGate_VoiceConditional_808646f0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808646F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808646F0, KartGate_VoiceConditional_808646f0, "KartGate_VoiceConditional_808646f0");

extern "C" void KartGate_VoiceA_80865050(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865050)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865050, KartGate_VoiceA_80865050, "KartGate_VoiceA_80865050");

extern "C" void KartGate_VoiceB_80865138(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() >= 0 && !Memory::Read8(ctx->gpr[3] + 0x6FA)) {
        ctx->gpr[3] = 0;
        return;
    }
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865138)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865138, KartGate_VoiceB_80865138, "KartGate_VoiceB_80865138");

extern "C" void KartGate_VoiceCollision_80865448(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865448)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865448, KartGate_VoiceCollision_80865448, "KartGate_VoiceCollision_80865448");

extern "C" void KartGate_VoiceC_808654a8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808654A8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808654A8, KartGate_VoiceC_808654a8, "KartGate_VoiceC_808654a8");

extern "C" void KartGate_VoiceD_80865518(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865518)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865518, KartGate_VoiceD_80865518, "KartGate_VoiceD_80865518");

extern "C" void KartGate_VoiceE_80865534(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80865534)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80865534, KartGate_VoiceE_80865534, "KartGate_VoiceE_80865534");

extern "C" void KartGate_VoiceF_808655b4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(808655B4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808655B4, KartGate_VoiceF_808655b4, "KartGate_VoiceF_808655b4");

extern "C" void KartGate_ItemTetherEnd_80798a0c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80798A0C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80798A0C, KartGate_ItemTetherEnd_80798a0c, "KartGate_ItemTetherEnd_80798a0c");

extern "C" void KartGate_ItemHitEvent_8079c3c4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8079C3C4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079C3C4, KartGate_ItemHitEvent_8079c3c4, "KartGate_ItemHitEvent_8079c3c4");

extern "C" void KartGate_ItemLostEvent_8079c6e4(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8079C6E4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079C6E4, KartGate_ItemLostEvent_8079c6e4, "KartGate_ItemLostEvent_8079c6e4");

extern "C" void KartGate_ItemTable_807ba9d8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(807BA9D8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807BA9D8, KartGate_ItemTable_807ba9d8, "KartGate_ItemTable_807ba9d8");

extern "C" void KartGate_KillerSetup_8059d97c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8059D97C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8059D97C, KartGate_KillerSetup_8059d97c, "KartGate_KillerSetup_8059d97c");

extern "C" void KartGate_KillerCancel_8059c118(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8059C118)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8059C118, KartGate_KillerCancel_8059c118, "KartGate_KillerCancel_8059c118");

extern "C" void KartGate_SeqSoundShutdown_8009a7c0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8009A7C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8009A7C0, KartGate_SeqSoundShutdown_8009a7c0, "KartGate_SeqSoundShutdown_8009a7c0");

extern "C" void KartGate_WaveSoundShutdown_800ad5f0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(800AD5F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800AD5F0, KartGate_WaveSoundShutdown_800ad5f0, "KartGate_WaveSoundShutdown_800ad5f0");

extern "C" void KartGate_SoundShutdown_8008f2c0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8008F2C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8008F2C0, KartGate_SoundShutdown_8008f2c0, "KartGate_SoundShutdown_8008f2c0");

extern "C" void KartGate_Sound3DSetup_8009c410(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(8009C410)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8009C410, KartGate_Sound3DSetup_8009c410, "KartGate_Sound3DSetup_8009c410");

extern "C" void KartGate_ItemSlotReset_80798848(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(80798848)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80798848, KartGate_ItemSlotReset_80798848, "KartGate_ItemSlotReset_80798848");

// Item::Obj::CheckKartCollision(this, kart, distance only): only a hit goes on to change items. For the exact shape it fills in one
// ball that all items share (*0x809C3628), so one kart at a time; nothing in there waits for another kart.
extern "C" void KartGate_ItemHit_807a14d4(CpuContext* ctx) {
    static std::atomic<bool> busy{false};
    const bool shared = KartWorkers::CurrentThread() >= 0 && ctx->gpr[5] == 0;
    if (shared) while (busy.exchange(true, std::memory_order_acquire)) KartWorkers::Relax();
    MKW_GUEST_NEXT(807A14D4)(ctx);
    if (shared) busy.store(false, std::memory_order_release);
    if (ctx->gpr[3] != 0) KartWorkers::WaitForEarlier();
}
REGISTER_NATIVE_WRAPPER_AS(0x807A14D4, KartGate_ItemHit_807a14d4, "KartGate_ItemHit_807a14d4");

// Item::Manager, from two karts that touched: goes through all thunder clouds for the one to pass on.
// Nothing happens unless the racer in r4 has a cloud. Who has one is noted as the loop begins, and as one is passed on: only a kart that
// touches a racer can pass one to them, and of the karts round a racer each waits for the one before it. With 100,000 solid karts each
// touch waited for all karts before while there was a single cloud in the race: 4 s of a loop's 13 s of work.
namespace {
constexpr uint32_t kItemManager = 0x809C3618, kCloudArray = 0x244, kCloudCount = 0x254;  // Item::Manager*: its thunder clouds in use
std::vector<uint8_t> g_hasCloud;    // by racer; in a parallel loop only
std::atomic<bool> g_cloudsMoved{false};  // a cloud came in the loop in another way: every touch waits
}
void KartGates_NoteClouds(uint32_t karts) {
    g_hasCloud.assign(karts, 0);
    g_cloudsMoved = false;
    const uint32_t manager = Memory::Read32(kItemManager);
    if (!Memory::IsObjectRam(manager)) return;
    const uint32_t clouds = Memory::Read32(manager + kCloudArray), count = Memory::Read32(manager + kCloudCount);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t racer = WideBytes::Read(Memory::Read32(Memory::Read32(clouds + 4 * i) + 0x1A0) + 0x18);
        if (racer < karts) g_hasCloud[racer] = 1; else g_cloudsMoved = true;
    }
}
void KartGates_NewCloud() {  // Item::Manager gives a racer one (item_limits.cpp)
    if (KartWorkers::CurrentThread() < 0) return;
    KartWorkers::WaitForEarlier();
    g_cloudsMoved = true;
}
extern "C" void KartGate_PassCloud_8079a578(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() >= 0) {
        const uint32_t from = ctx->gpr[4], to = ctx->gpr[5];
        if (!g_cloudsMoved && from < g_hasCloud.size() && to < g_hasCloud.size()) {
            if (g_hasCloud[from] == 0) return;
            g_hasCloud[to] = 1;
        }
        if (Memory::Read32(Memory::Read32(kItemManager) + kCloudCount) != 0) KartWorkers::WaitForEarlier();
    }
    MKW_GUEST_NEXT(8079A578)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079A578, KartGate_PassCloud_8079a578, "KartGate_PassCloud_8079a578");

// The course's moving floors (ObjectsKCLMgr). What they share between karts, all in a floor's own memory:
//  - its place: a question (r3 manager) works out where the floor is in the frame it is asked about, notes that in the floor and goes on
//    from there. The karts of a loop all ask about the same frame, so any of them may do it, one at a time;
//  - its lists of the triangles near a kart: every kart makes its own before its questions (UpdateKCL), over the last kart's. Here each
//    kart's are kept and laid back into the floor when that kart asks again.
// So one kart at a time has a floor, but in any order. Until 30.12.2026 each kart at a floor waited for all karts before it.
namespace {
constexpr uint32_t kFloorMgr = 0x809C4310;  // ObjectsKCLMgr*: u16 count +4, array +8
constexpr int kMaxControllers = 4;
// A floor's controllers (ObjectKCLController*), by its class (vtable) or else by what the class makes its lists with (vtable +0xE0).
// These are all the game's functions that call ObjectKCLController::Update; classes with another one there have no lists.
// `end`: of what working out its place can change in the floor (from kFloorFrom on), never past the object.
constexpr struct { uint32_t is, end, controllers[kMaxControllers]; } kFloorKinds[] = {
    {0x808D5150, 0x16C, {0xAC, 0x16C, 0x170, 0x174}},  // a VolcanoPiece that puts its +0x174 to +0xAC once it falls
    {0x808044C0, 0x16C, {0xAC, 0x16C, 0x170}},         // VolcanoPiece
    {0x808135F4, 0x158, {0xAC, 0x150, 0x154}},         // moving walks
    {0x806807E8, 0x104, {0xAC}},                       // ObjectExternKCL, most floors
    {0x80802D98, 0x104, {0xAC}},
    {0x8086BB34, 0x104, {0xAC}},                       // the roulette wheel
};
constexpr uint32_t kPlaceSize = 0x68;       // of a controller: its matrices and scale; its lists' KCLController* is at +0
constexpr uint32_t kControllerSize = 0x74;  // with the way it moves in this frame
constexpr uint32_t kListsSize = 0x2A4;      // KCLController
constexpr uint32_t kFloorFrom = 0x2C, kFloorMostEnd = 0x16C;
constexpr uint32_t kFloorUnit = 0x24, kUnitFlags = 0xC;  // its entry in the EntityManager: a VolcanoPiece takes itself out of the searches

struct Floor {
    KartWorkers::Turn turn;  // all below is for its holder
    uint32_t address = 0;
    uint32_t end = 0;        // kFloorKinds
    int count = 0;           // of controllers
    uint32_t controllers[kMaxControllers] = {}, lists[kMaxControllers] = {};
    bool placed = false, scaled = false;  // a question of this loop has worked it out, or would find it as it is
    std::vector<uint32_t> karts;          // those that made lists, in no order, and their lists. Entry 0: none, before the loop
    std::vector<uint8_t> kept;
    size_t inside = 0, last = 0;          // whose lists are in the floor; the highest kart's

    void Copy(size_t entry, bool out) {
        const size_t each = size_t(count) * kListsSize;
        if (kept.size() < (entry + 1) * each) kept.resize(2 * (entry + 1) * each);
        for (int i = 0; i < count; ++i) {
            uint8_t* const mine = kept.data() + entry * each + size_t(i) * kListsSize;
            uint8_t* const floor = Memory::GetPointer(lists[i], kListsSize);
            std::memcpy(out ? mine : floor, out ? floor : mine, kListsSize);
        }
    }
    void LayIn(size_t entry) {
        if (inside == entry) return;
        Copy(inside, true);
        Copy(entry, false);
        inside = entry;
    }
    size_t Add(uint32_t kart) {
        const size_t entry = karts.size();
        karts.push_back(kart);
        if (last == 0 || kart > karts[last]) last = entry;
        // The same start for all, so that no result depends on which thread came first.
        LayIn(0);
        Copy(0, true);
        inside = entry;
        return entry;
    }
};
std::deque<Floor> g_floors;
// Per kart, only for the thread that runs it: the floors it made lists of in this loop, and which entry they are there.
std::vector<std::vector<std::pair<Floor*, size_t>>> g_kartFloors;

Floor* FindFloor(uint32_t address) {
    for (Floor& f : g_floors) if (f.address == address) return &f;
    return nullptr;
}

size_t EntryOf(const Floor& f, uint32_t kart) {  // 0: none
    for (const auto& [floor, entry] : g_kartFloors[kart]) if (floor == &f) return entry;
    return 0;
}

// One kart at a time has a floor. The recorder of what karts share (kart_access_trace.cpp) has to know.
void TakeFloor(Floor& f) {
    KartWorkers::TakeTurn(f.turn);
    if constexpr (!AccessTrace::kEnabled) return;
    std::pair<uint32_t, uint32_t> memory[1 + 2 * kMaxControllers] = {{f.address, f.end}};
    int count = 1;
    for (int i = 0; i < f.count; ++i) {
        memory[count++] = {f.controllers[i], kControllerSize};
        memory[count++] = {f.lists[i], kListsSize};
    }
    AccessTrace::KartHolds(memory, count);
}
void LeaveFloor() {
    KartWorkers::EndTurn();
    if constexpr (AccessTrace::kEnabled) AccessTrace::KartHolds(nullptr, 0);
}

// The running kart is about to ask `f`. A kart that made no lists of it in this loop finds those of the last kart that did: only that
// one has to wait for all karts before it.
void AskFloor(Floor& f) {
    if (f.count == 0) { KartWorkers::WaitForEarlier(); return; }  // of a class not above: in the game's order, as before
    TakeFloor(f);
    const uint32_t kart = KartWorkers::CurrentKart();
    size_t entry = EntryOf(f, kart);
    if (entry == 0) {
        KartWorkers::WaitForEarlier();
        for (size_t i = 1; i < f.karts.size(); ++i) {
            if (f.karts[i] < kart && (entry == 0 || f.karts[i] > f.karts[entry])) entry = i;
        }
    }
    f.LayIn(entry);
}

// The running kart is about to make its lists of `f` (UpdateKCL), where the last question left the floor. In the game's order the first
// karts of a frame still find a floor that moves where it was a frame ago, the ones from the first question on where it is now. So a kart
// before which nobody has asked yet waits for the earlier ones, to see whether one of them does.
void ListFloor(Floor& f) {
    if (f.count == 0) { KartWorkers::WaitForEarlier(); return; }
    TakeFloor(f);
    if (!f.placed || !f.scaled) KartWorkers::WaitForEarlier();
    const uint32_t kart = KartWorkers::CurrentKart();
    if (const size_t entry = EntryOf(f, kart); entry != 0) f.LayIn(entry);
    else g_kartFloors[kart].push_back({&f, f.Add(kart)});
}

thread_local int t_floorQuestions = 0;
thread_local bool t_listsFloors = false;

struct FloorQuestion {
    explicit FloorQuestion(const CpuContext* ctx, bool knownFirst) {
        ++t_floorQuestions;
        if (!knownFirst || KartWorkers::CurrentThread() < 0 || Memory::Read16(ctx->gpr[3] + 4) == 0 || ctx->gpr[7] == 0) return;
        const uint32_t known = Memory::Read32(ctx->gpr[7] + 0x58);
        if (known == 0 || (Memory::Read32(known) & 0x100) == 0) return;
        const uint32_t floor = Memory::Read32(known + 4);
        if (Floor* f = FindFloor(floor)) AskFloor(*f);
        else if (floor != 0) KartWorkers::WaitForEarlier();
    }
    ~FloorQuestion() {
        if (--t_floorQuestions == 0) LeaveFloor();
    }
};

// After a question worked something out.
void NoteFloor(uint32_t address, bool Floor::*what) {
    if (KartWorkers::CurrentThread() < 0) return;
    if (Floor* f = FindFloor(address)) f->*what = true;
}

// Would a question find the floor where it is already? Asks it, looks and puts everything back.
void LookWhetherItMoves(CpuContext* ctx, Floor& f) {
    uint8_t floor[kFloorMostEnd - kFloorFrom], before[kMaxControllers][kControllerSize];
    const uint32_t size = f.end - kFloorFrom, unit = Memory::Read32(f.address + kFloorUnit);
    uint8_t* const at = Memory::GetPointer(f.address + kFloorFrom, size);
    std::memcpy(floor, at, size);
    const uint32_t flags = unit != 0 ? Memory::Read32(unit + kUnitFlags) : 0;
    for (int i = 0; i < f.count; ++i) std::memcpy(before[i], Memory::GetPointer(f.controllers[i], kControllerSize), kControllerSize);
    const auto same = [&] {
        for (int i = 0; i < f.count; ++i) if (std::memcmp(before[i], Memory::GetPointer(f.controllers[i], kPlaceSize), kPlaceSize) != 0) return false;
        return true;
    };
    const CpuContext start = *ctx;
    bool* const found[] = {&f.placed, &f.scaled};
    for (const uint32_t function : {0x120u, 0x124u}) {
        ctx->gpr[3] = f.address;
        ctx->gpr[4] = 0;  // frames back
        InvokeIndirectCpu(Memory::Read32(Memory::Read32(f.address) + function), ctx);
        *found[function == 0x124u] = same();
        *ctx = start;
        for (int i = 0; i < f.count; ++i) std::memcpy(Memory::GetPointer(f.controllers[i], kControllerSize), before[i], kControllerSize);
        std::memcpy(at, floor, size);
        if (unit != 0) Memory::Write32(unit + kUnitFlags, flags);
    }
}
}  // namespace

// From kart_loops.cpp, around a loop on several threads.
void KartGates_BeginFloors(CpuContext* ctx, uint32_t karts) {
    const uint32_t manager = Memory::Read32(kFloorMgr), floors = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 8) : 0;
    const uint32_t count = Memory::IsObjectRam(floors) ? Memory::Read16(manager + 4) : 0;
    if (g_floors.size() != count) g_floors.clear(), g_floors.resize(count);
    g_kartFloors.resize(karts);
    for (auto& k : g_kartFloors) k.clear();
    for (uint32_t i = 0; i < count; ++i) {
        Floor& f = g_floors[i];
        f.address = Memory::Read32(floors + 4 * i);
        f.end = 0;
        f.count = 0;
        f.karts.assign(1, 0);
        f.inside = f.last = 0;
        const uint32_t vtable = Memory::Read32(f.address), makes = Memory::Read32(vtable + 0xE0);
        for (const auto& kind : kFloorKinds) {
            if (kind.is != vtable && kind.is != makes) continue;
            f.end = kind.end;
            for (const uint32_t field : kind.controllers) {
                const uint32_t controller = field != 0 ? Memory::Read32(f.address + field) : 0;
                if (controller == 0) continue;
                f.controllers[f.count] = controller;
                f.lists[f.count++] = Memory::Read32(controller);
            }
            break;
        }
        if (f.count != 0) LookWhetherItMoves(ctx, f);
    }
}
// A floor is left with the lists of the last kart that made some.
void KartGates_EndFloors() {
    for (Floor& f : g_floors) f.LayIn(f.last);
}

// A floor works out its place (vtable +0x120) and its scale (+0x124): the functions of all classes above.
extern "C" void KartGate_FloorPlace_8081ad6c(CpuContext* ctx) {
    const uint32_t floor = ctx->gpr[3];
    MKW_GUEST_NEXT(8081AD6C)(ctx);
    NoteFloor(floor, &Floor::placed);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081AD6C, KartGate_FloorPlace_8081ad6c, "KartGate_FloorPlace_8081ad6c");

extern "C" void KartGate_FloorPlace_80812850(CpuContext* ctx) {
    const uint32_t floor = ctx->gpr[3];
    MKW_GUEST_NEXT(80812850)(ctx);
    NoteFloor(floor, &Floor::placed);
}
REGISTER_NATIVE_WRAPPER_AS(0x80812850, KartGate_FloorPlace_80812850, "KartGate_FloorPlace_80812850");

extern "C" void KartGate_FloorPlace_80818334(CpuContext* ctx) {
    const uint32_t floor = ctx->gpr[3];
    MKW_GUEST_NEXT(80818334)(ctx);
    NoteFloor(floor, &Floor::placed);
}
REGISTER_NATIVE_WRAPPER_AS(0x80818334, KartGate_FloorPlace_80818334, "KartGate_FloorPlace_80818334");

extern "C" void KartGate_FloorScale_8081af28(CpuContext* ctx) {
    const uint32_t floor = ctx->gpr[3];
    MKW_GUEST_NEXT(8081AF28)(ctx);
    NoteFloor(floor, &Floor::scaled);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081AF28, KartGate_FloorScale_8081af28, "KartGate_FloorScale_8081af28");

extern "C" void KartGate_FloorScale_80818674(CpuContext* ctx) {
    const uint32_t floor = ctx->gpr[3];
    MKW_GUEST_NEXT(80818674)(ctx);
    NoteFloor(floor, &Floor::scaled);
}
REGISTER_NATIVE_WRAPPER_AS(0x80818674, KartGate_FloorScale_80818674, "KartGate_FloorScale_80818674");

// ObjectsKCLMgr::UpdateKCL: goes through the floors near the kart, and each makes its lists.
extern "C" void KartGate_ListFloors_8081b7cc(CpuContext* ctx) {
    t_listsFloors = true;
    MKW_GUEST_NEXT(8081B7CC)(ctx);
    t_listsFloors = false;
    LeaveFloor();
}
MKW_NATIVE_KEEPS_FPRS(KartGate_ListFloors_8081b7cc);
REGISTER_NATIVE_WRAPPER_AS(0x8081B7CC, KartGate_ListFloors_8081b7cc, "KartGate_ListFloors_8081b7cc");

// From entity_manager.cpp: the running kart has found a floor near it and goes on to it, in a question or in UpdateKCL. Nothing else
// looks for floors.
void KartGates_FoundFloor(uint32_t address) {
    if (KartWorkers::CurrentThread() < 0) return;
    Floor* const f = FindFloor(address);
    if (f == nullptr) { KartWorkers::WaitForEarlier(); return; }  // not one of the manager's
    if (t_listsFloors) ListFloor(*f);
    else AskFloor(*f);
}

extern "C" void KartGate_Floor_8081b870(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081B870)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081B870, KartGate_Floor_8081b870, "KartGate_Floor_8081b870");

extern "C" void KartGate_Floor_8081b940(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081B940)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081B940, KartGate_Floor_8081b940, "KartGate_Floor_8081b940");

extern "C" void KartGate_Floor_8081ba10(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081BA10)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BA10, KartGate_Floor_8081ba10, "KartGate_Floor_8081ba10");

extern "C" void KartGate_Floor_8081bb54(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081BB54)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BB54, KartGate_Floor_8081bb54, "KartGate_Floor_8081bb54");

extern "C" void KartGate_Floor_8081bc98(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081BC98)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BC98, KartGate_Floor_8081bc98, "KartGate_Floor_8081bc98");

extern "C" void KartGate_Floor_8081bd70(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081BD70)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BD70, KartGate_Floor_8081bd70, "KartGate_Floor_8081bd70");

extern "C" void KartGate_Floor_8081be48(CpuContext* ctx) {
    if (StartGrid::OnlyCourseFloor()) { ctx->gpr[3] = 0; return; }  // what it answers on a course without moving floors
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081BE48)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BE48, KartGate_Floor_8081be48, "KartGate_Floor_8081be48");

extern "C" void KartGate_Floor_8081bfa0(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081BFA0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081BFA0, KartGate_Floor_8081bfa0, "KartGate_Floor_8081bfa0");

extern "C" void KartGate_Floor_8081c0f8(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081C0F8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C0F8, KartGate_Floor_8081c0f8, "KartGate_Floor_8081c0f8");

extern "C" void KartGate_Floor_8081c1e8(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081C1E8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C1E8, KartGate_Floor_8081c1e8, "KartGate_Floor_8081c1e8");

extern "C" void KartGate_Floor_8081c2d8(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081C2D8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C2D8, KartGate_Floor_8081c2d8, "KartGate_Floor_8081c2d8");

extern "C" void KartGate_Floor_8081c43c(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081C43C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C43C, KartGate_Floor_8081c43c, "KartGate_Floor_8081c43c");

extern "C" void KartGate_Floor_8081c5a0(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081C5A0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C5A0, KartGate_Floor_8081c5a0, "KartGate_Floor_8081c5a0");

extern "C" void KartGate_Floor_8081c6b4(CpuContext* ctx) {
    const FloorQuestion question(ctx, false);
    MKW_GUEST_NEXT(8081C6B4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C6B4, KartGate_Floor_8081c6b4, "KartGate_Floor_8081c6b4");

extern "C" void KartGate_Floor_8081c7c8(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081C7C8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8081C7C8, KartGate_Floor_8081c7c8, "KartGate_Floor_8081c7c8");

extern "C" void KartGate_Floor_8081c958(CpuContext* ctx) {
    const FloorQuestion question(ctx, true);
    MKW_GUEST_NEXT(8081C958)(ctx);
}
MKW_NATIVE_KEEPS_FPRS(KartGate_Floor_8081c958);
REGISTER_NATIVE_WRAPPER_AS(0x8081C958, KartGate_Floor_8081c958, "KartGate_Floor_8081c958");
