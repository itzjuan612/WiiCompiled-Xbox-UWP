// mkw100: every item can lie on the road (landing_items.h). The idea is an old one of the Mario Kart Wii modding community ("All Items Can
// Land"); this is our own code, from what the game itself does.
//
// The game drops whatever a racer holds when it is hit (Item::PlayerInventory::EjectItems), all kinds alike. Whether an item stays is one
// byte of its kind's properties, Item::ObjProperties +0x58: 1 for shells, bananas, mushrooms, stars, fake boxes and Bob-ombs; the others
// vanish as soon as they touch the ground. Here it is 1 for these too.
//
// An item on the road never goes into a hand: a kart that touches it gets hit, or gets its effect at once, by a table with a function for
// each kind (0x808B5468, called by Kart::Collision::CheckItemCollision). A mushroom and a star have one. All those that vanish share a function
// that does nothing (0x80573170), but for the blue shell (0x805731B0), which explodes. For an item that was dropped they come here now:
//  - Mega Mushroom, Bullet Bill, lightning, Blooper, POW Block: at once, as for the racer who uses it.
//  - Golden Mushroom, blue shell: into an empty hand, as there is nothing to do with them at once. With full hands the Golden Mushroom is
//    one long boost (LandingLongBoost), the blue shell is lost.
//    The game would let the shell explode at a touch, before the function in the table; a dropped one just goes, like any other item.
//  - A Mega Mushroom or Bullet Bill for a kart that can't take it now (Lakitu, cannon, in a Bullet Bill): into an empty hand, else lost.
//
// Lightning and the like change other karts, and karts may run on several threads (kart_loops.cpp): the touch is only noted, in the
// game's order, and the next race step hands it out.
//
// The Thunder Cloud is no item that can lie anywhere: its object belongs to a racer from the start (Item::ObjKumo), and nobody holds one
// that could drop. Item rain lets one come down on a racer with the game's own spawn, which begins 600 units above the kart.
//
// The limits of each kind stay, with two more of each of these: there is only one lightning in the game, and while it lies on the road no
// item box could give one. For the same reason they are gone after 20 seconds. The game itself takes away the oldest of a kind that
// has lain for 300 steps (0x8079FE30) when all there may be of it are out, or too many items in all (ItemLimits_ItemsOut).

#include "hle/landing_items.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/base_skins.h"
#include "hle/chaos.h"
#include "hle/knockout.h"
#include "hle/mod_build.h"
#include "hle/netplay.h"
#include "hle/race_moments.h"
#include "kart_workers.h"
#include "memory.h"
#include "runtime_log.h"
#include "runtime_product.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

void ItemLimits_PickedUp(uint32_t itemPlayer, uint32_t object);  // item_limits.cpp

namespace {

constexpr uint32_t kLandingRaceinfo = 0x809BD730;     // Raceinfo*: players +0xC
constexpr uint32_t kLandingItemManager = 0x809C3618;  // Item::Manager*: Item::Player array +0x14, Item::ObjHolder[15] +0x48
constexpr uint32_t kLandingGessoManager = 0x809C3648, kLandingPowManager = 0x809C3660, kLandingSlotData = 0x809C3670;
constexpr uint32_t kLandingPlayerSize = 0x248, kLandingHolderSize = 0x24, kLandingPropertiesSize = 0x74;
constexpr uint32_t kLandingCan = 0x58, kLandingLimit = 0x4;  // of Item::ObjProperties
constexpr uint32_t kLandingNoItem = 0x14;
constexpr uint32_t kLandingStays = 1200;  // race steps
constexpr uint32_t kLandingExtra = 2;
// s16, 90: the race steps that Kart::Movement::ActivateMushroom (0x8057F3D8) gives a boost, its immunity to off-road, its flag and its smoke.
// Nothing else reads it.
constexpr uint32_t kLandingMushroomSteps = 0x808B5B28;
constexpr uint16_t kLandingLongBoostSteps = 240;
constexpr uint32_t kLandingFlagSteps = 0x188;  // Kart::Movement: s16, steps left of the flag "in a mushroom's boost"

// Item::ItemObjId
constexpr uint32_t kBlueShellObj = 5, kLightningObj = 6, kMegaObj = 8, kBlooperObj = 10, kPowObj = 11, kGoldenObj = 12, kBulletObj = 13, kCloudObj = 14;
constexpr std::array<uint32_t, 7> kLandingKinds{{kBlueShellObj, kLightningObj, kMegaObj, kBlooperObj, kPowObj, kGoldenObj, kBulletObj}};
constexpr std::array<const char*, 15> kLandingNames{{"green shell", "red shell", "banana", "mushroom", "star", "blue shell", "lightning", "fake box",
    "mega", "Bob-omb", "Blooper", "POW", "golden mushroom", "Bullet Bill", "Thunder Cloud"}};
// Item::ItemId, what a hand holds
constexpr uint32_t kBlueShellItem = 7, kGoldenItem = 10, kMegaItem = 11, kBulletItem = 15;

struct LandingTouch { uint32_t racer, kind; };
std::vector<LandingTouch> g_landingTouches;  // since the last race step
std::array<uint32_t, 15> g_landingTaken{}, g_landingLost{}, g_landingGone{};  // for the log
uint32_t g_landingSteps = 0;
std::vector<uint32_t> g_landingBoosts;  // the racers with a long boost
bool g_landingOn = false;  // in this race
MKW_SAVE_STATE(g_landingTouches, g_landingBoosts, g_landingOn);

void LandingCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5;
    InvokeIndirectCpu(function, ctx);
    *ctx = saved;
}

// Dropped, by a racer or by item rain, falling or at rest: only the game's two functions for that (0x807A6F74, 0x807A71E4) set this bit. The one
// next to it for "in the air" (4) goes when it comes to rest (Item::ObjThrowable::OnFinishThrow).
bool LandingDropped(uint32_t object) { return (Memory::Read32(object + 0x78) & 0x8000u) != 0; }

// True: the touch is noted, and the game does nothing about it.
bool LandingTouched(uint32_t collision, uint32_t object) {
    if (!LandingItems::On() || !LandingDropped(object)) return false;
    const uint32_t kind = Memory::Read32(object + 0x4);
    if (kind >= kLandingNames.size()) return false;
    KartWorkers::WaitForEarlier();  // the hit itself has waited already (kart_gates.cpp); one entry after the other
    g_landingTouches.push_back({WideBytes::Read(Memory::Read32(Memory::Read32(collision + 0x4)) + 0x10), kind});
    return true;
}

bool LandingIntoHand(CpuContext* ctx, uint32_t player, uint32_t item) {
    if (Memory::Read32(player + 0x58) != 0 || Memory::Read32(player + 0x8C) != kLandingNoItem) return false;  // the slot spins, or holds something
    LandingCall(ctx, 0x807BC940, player + 0x88, item, 0);  // Item::PlayerInventory::SetItem
    return true;
}

// A kart that can start neither a Bullet Bill nor a mega now, as for the Thunder Cloud's strike (thunder_cloud.cpp).
bool LandingBusy(uint32_t player) {
    const uint32_t pointers = Memory::Read32(player), state = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 4) : 0;
    return !Memory::IsObjectRam(state) || (Memory::Read32(state + 4) & 0x10u) != 0 || (Memory::Read32(state + 8) & 0x11Fu) != 0 ||
           (Memory::Read32(state + 0xC) & 0x0A0C6000u) != 0;
}

// Out, or over the finish line.
bool LandingDone(uint32_t racer) {
    const uint32_t raceinfo = Memory::Read32(kLandingRaceinfo), players = Memory::IsObjectRam(raceinfo) ? Memory::Read32(raceinfo + 0xC) : 0;
    const uint32_t info = Memory::IsObjectRam(players) ? Memory::Read32(players + 4 * racer) : 0;
    return !Memory::IsObjectRam(info) || Knockout::Out(racer) || (Memory::Read32(info + 0x38) & 2) != 0;
}

// What a racer's kart has at `offset` of its Kart::Link pointers: +4 its state, +0x28 its Kart::Movement. 0: nothing.
uint32_t LandingPart(uint32_t player, uint32_t offset) {
    const uint32_t pointers = Memory::Read32(player), part = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + offset) : 0;
    return Memory::IsObjectRam(part) ? part : 0;
}

// A whole Golden Mushroom at once: the game's own mushroom, only longer. False if the kart can't have a boost now (hit, Lakitu, cannon, Bullet Bill).
bool LandingLongBoost(CpuContext* ctx, uint32_t player, uint32_t racer) {
    const uint32_t movement = LandingPart(player, 0x28);
    if (movement == 0) return false;
    const uint16_t usual = Memory::Read16(kLandingMushroomSteps);
    Memory::Write16(kLandingMushroomSteps, kLandingLongBoostSteps);
    LandingCall(ctx, 0x8079864C, player);  // Item::Player::ActivateMushroom
    Memory::Write16(kLandingMushroomSteps, usual);
    if (Memory::Read16(movement + kLandingFlagSteps) != kLandingLongBoostSteps) return false;
    if (std::find(g_landingBoosts.begin(), g_landingBoosts.end(), racer) == g_landingBoosts.end()) g_landingBoosts.push_back(racer);
    return true;
}

// The game itself ends a boost when the kart is hit, falls or gets into a cannon, but not its flag, which would stay for the rest of the four
// seconds: with it a kart takes balloons and jumps farther. A Bullet Bill ends neither, so both end here.
void LandingLongBoosts(uint32_t items) {
    std::erase_if(g_landingBoosts, [&](uint32_t racer) {
        const uint32_t player = items + racer * kLandingPlayerSize, state = LandingPart(player, 4), movement = LandingPart(player, 0x28);
        if (state == 0 || movement == 0) return true;
        const bool runs = (Memory::Read16(movement + 0x118) & 4) != 0;  // Kart::Boost: the kinds that run, this one's steps left are at +0x110
        if (runs && (Memory::Read32(state + 0xC) & 0x08000000u) == 0) return false;
        if (runs) Memory::Write16(movement + 0x110, 1);  // over in the kart's next step, as is the flag
        if (int16_t(Memory::Read16(movement + kLandingFlagSteps)) > 1) Memory::Write16(movement + kLandingFlagSteps, 1);
        return true;
    });
}

bool LandingGive(CpuContext* ctx, uint32_t player, uint32_t racer, uint32_t kind) {
    const uint32_t slots = Memory::Read32(kLandingSlotData);
    switch (kind) {
    case kLightningObj:
        LandingCall(ctx, 0x807B7C20, racer);  // Item::ObjThunder::ApplyToPlayers
        if (Memory::IsObjectRam(slots)) LandingCall(ctx, 0x807BB9BC, slots);  // as the item: no other one from a box for a while
        ItemLimits_PickedUp(player, kind);
        RaceMoments::Lightning();
        return true;
    case kBlooperObj:
        LandingCall(ctx, 0x807A9128, Memory::Read32(kLandingGessoManager), racer);  // Item::GessoMgr::DeployBlooper; one at a time
        if (Memory::IsObjectRam(slots)) LandingCall(ctx, 0x807BB9D4, slots);
        ItemLimits_PickedUp(player, kind);
        return true;
    case kPowObj:
        LandingCall(ctx, 0x807B1DB4, Memory::Read32(kLandingPowManager), racer);  // Item::PowMgr::DeployPow; one at a time
        if (Memory::IsObjectRam(slots)) LandingCall(ctx, 0x807BB9E0, slots);
        ItemLimits_PickedUp(player, kind);
        return true;
    case kMegaObj:
        if (LandingBusy(player)) return LandingIntoHand(ctx, player, kMegaItem);
        LandingCall(ctx, 0x807986B4, player);  // Item::Player::ActivateMega
        return true;
    case kBulletObj:
        if (racer == 0 && BaseSkins::HasOwnSkin()) return false;  // that look has no Bullet Bill
        if (LandingBusy(player)) return LandingIntoHand(ctx, player, kBulletItem);
        LandingCall(ctx, 0x807986E4, player);  // Item::Player::ActivateBullet
        return true;
    case kGoldenObj:
        return LandingIntoHand(ctx, player, kGoldenItem) || LandingLongBoost(ctx, player, racer);
    case kBlueShellObj:
        return LandingIntoHand(ctx, player, kBlueShellItem);
    default:
        return false;
    }
}

std::string LandingCounts(const std::array<uint32_t, 15>& counts) {
    std::string text;
    for (uint32_t i = 0; i < counts.size(); ++i) {
        if (counts[i] != 0) text += std::string(text.empty() ? "" : ", ") + kLandingNames[i] + " " + std::to_string(counts[i]);
    }
    return text.empty() ? "none" : text;
}

} // namespace

bool LandingItems::On() { return g_landingOn; }

// Retro Rewind and Item Fever have their own way with items on the road.
static bool LandingWanted(uint32_t racers) {
    const int wanted = Chaos::Value(Chaos::kAllLand);  // -1: nothing chosen
    if (!Chaos::OfflineRace() || Netplay::Active() || wanted == 0 || (wanted < 0 && racers <= 12)) return false;
    const ModBuild::Kind kind = ModBuild::Current();
    return (kind == ModBuild::Kind::None || kind == ModBuild::Kind::GeckoCodes) && !RuntimeProduct::IsRetroRewind();
}

void LandingItems::OnItemProperties(uint32_t properties, uint32_t racers) {
    g_landingOn = LandingWanted(racers);
    g_landingTouches.clear();
    g_landingBoosts.clear();
    g_landingTaken = g_landingLost = g_landingGone = {};
    g_landingSteps = 0;
    if (!g_landingOn) return;
    for (const uint32_t kind : kLandingKinds) {
        const uint32_t own = properties + kind * kLandingPropertiesSize;
        Memory::Write8(own + kLandingCan, 1);
        Memory::Write32(own + kLandingLimit, Memory::Read32(own + kLandingLimit) + kLandingExtra);
    }
    RT_LOGF("landing-items", "every item can lie on the road\n");
}

void LandingItems::Frame(CpuContext* ctx, uint32_t manager) {
    if (!On()) return;
    const uint32_t items = Memory::Read32(manager + 0x14);
    if (!Memory::IsObjectRam(items)) return;
    LandingLongBoosts(items);
    const std::vector<LandingTouch> touches = std::exchange(g_landingTouches, {});
    for (const LandingTouch& touch : touches) {
        const bool given = !LandingDone(touch.racer) && LandingGive(ctx, items + touch.racer * kLandingPlayerSize, touch.racer, touch.kind);
        ++(given ? g_landingTaken : g_landingLost)[touch.kind];
        if (touch.racer == 0) RT_LOGF("landing-items", "you touch a %s: %s\n", kLandingNames[touch.kind], given ? "yours" : "lost");
    }
    for (const uint32_t kind : kLandingKinds) {
        const uint32_t holder = manager + 0x48 + kind * kLandingHolderSize, list = Memory::Read32(holder + 0x4), out = Memory::Read32(holder + 0x10);
        if (!Memory::IsObjectRam(list)) continue;
        for (uint32_t i = 0; i < out; ++i) {
            const uint32_t object = Memory::Read32(list + 4 * i);
            if (!Memory::IsObjectRam(object) || !LandingDropped(object)) continue;
            if ((Memory::Read32(object + 0x78) & 0xC0u) != 0 || Memory::Read32(object + 0x160) <= kLandingStays) continue;  // 0xC0: about to go already
            LandingCall(ctx, 0x807A6C14, object, 1);  // Item::Obj::DisappearDueToExcess
            ++g_landingGone[kind];
        }
    }
    if (++g_landingSteps % 600 == 0) {
        RT_LOGF("landing-items", "step %u: taken %s; lost %s; gone after a while %s\n", g_landingSteps, LandingCounts(g_landingTaken).c_str(),
                LandingCounts(g_landingLost).c_str(), LandingCounts(g_landingGone).c_str());
    }
}

void LandingItems::CloudFrom(CpuContext* ctx, uint32_t manager, uint32_t racers, float x, float z) {
    if (!On()) return;
    const uint32_t items = Memory::Read32(manager + 0x14);
    const uint32_t clouds = Memory::Read32(manager + 0x48 + kCloudObj * kLandingHolderSize + 0x4);
    const uint32_t out = Memory::Read32(manager + 0x48 + kCloudObj * kLandingHolderSize + 0x10);
    if (!Memory::IsObjectRam(items) || !Memory::IsObjectRam(clouds)) return;
    const auto hasCloud = [&](uint32_t player) {
        for (uint32_t i = 0; i < out; ++i) {
            const uint32_t cloud = Memory::Read32(clouds + 4 * i);
            if (Memory::IsObjectRam(cloud) && Memory::Read32(cloud + 0x1A0) == player) return true;
        }
        return false;
    };
    float nearest = 4000.0f * 4000.0f;
    uint32_t chosen = racers;
    for (uint32_t racer = 0; racer < racers; ++racer) {
        const uint32_t player = items + racer * kLandingPlayerSize, pointers = Memory::Read32(player);
        const uint32_t body = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 8) : 0;
        const uint32_t frame = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
        const uint32_t physics = Memory::IsObjectRam(frame) ? Memory::Read32(frame + 4) : 0;
        if (!Memory::IsObjectRam(physics)) continue;
        const float dx = Memory::ReadFloat32(physics + 0x68) - x, dz = Memory::ReadFloat32(physics + 0x70) - z;
        if (dx * dx + dz * dz >= nearest || LandingDone(racer) || LandingBusy(player) || hasCloud(player)) continue;
        nearest = dx * dx + dz * dz;
        chosen = racer;
    }
    if (chosen == racers) return;
    // As the roulette does at 0x80798014, if there is room for another one.
    const CpuContext saved = *ctx;
    ctx->gpr[3] = 14;
    InvokeIndirectCpu(0x80799BE8, ctx);  // Item::Manager::IsThereCapacityForItem
    const bool room = (ctx->gpr[3] & 0xFF) != 0;
    *ctx = saved;
    if (!room) return;
    LandingCall(ctx, 0x8079A298, manager, chosen);  // Item::Manager::SpawnCloudForLocal
    ++g_landingTaken[kCloudObj];
}

// Kart::Collision::HandleNoopCollision(this, object): the kinds that do nothing to a kart. -1: no hit.
extern "C" void LandingItems_Noop_80573170(CpuContext* ctx) {
    if (LandingTouched(ctx->gpr[3], ctx->gpr[4])) { ctx->gpr[3] = 0xFFFFFFFFu; return; }
    MKW_GUEST_NEXT(80573170)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80573170, LandingItems_Noop_80573170, "LandingItems_Noop_80573170");

// Kart::Collision::HandleBlueShellCollision(this, object)
extern "C" void LandingItems_BlueShell_805731b0(CpuContext* ctx) {
    if (LandingTouched(ctx->gpr[3], ctx->gpr[4])) { ctx->gpr[3] = 0xFFFFFFFFu; return; }
    MKW_GUEST_NEXT(805731B0)(ctx);
    Knockout::Exploded(ctx->gpr[3] == 7);
}
REGISTER_NATIVE_WRAPPER_AS(0x805731B0, LandingItems_BlueShell_805731b0, "LandingItems_BlueShell_805731b0");

// The same for a Bob-omb: its explosion is no blue shell's (knockout.cpp).
extern "C" void LandingItems_Bomb_805731c8(CpuContext* ctx) {
    MKW_GUEST_NEXT(805731C8)(ctx);
    Knockout::Exploded(false);
}
REGISTER_NATIVE_WRAPPER_AS(0x805731C8, LandingItems_Bomb_805731c8, "LandingItems_Bomb_805731c8");

// Item::ObjKouraTogezo::OnKill(this): the explosion. A dropped one goes the way of the other items, Item::Obj::OnKill.
extern "C" void LandingItems_BlueShellKill_807ae414(CpuContext* ctx) {
    const uint32_t object = ctx->gpr[3];
    if (LandingItems::On() && LandingDropped(object)) {
        // Its state from now on: Item::Obj::UpdateKill, a member function pointer. The caller (Item::Obj::KillObj) sets it for the kinds without an end of their own.
        if ((Memory::Read32(object + 0x78) & 0xC0u) == 0) {
            for (uint32_t i = 0; i < 3; ++i) Memory::Write32(object + 0x168 + 4 * i, Memory::Read32(0x808D1C38 + 4 * i));
        }
        InvokeIndirectCpu(0x8079DCBC, ctx);
        return;
    }
    MKW_GUEST_NEXT(807AE414)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807AE414, LandingItems_BlueShellKill_807ae414, "LandingItems_BlueShellKill_807ae414");
