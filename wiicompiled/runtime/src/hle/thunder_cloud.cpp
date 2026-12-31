// mkw100: Thunder Cloud (Item::ObjKumo, ItemObjId 14) test probe for races of more than 12.
//
// How a cloud changes hands (PAL addresses):
//  - Kart::Collision (0x80570DA8, run for both karts of a kart-kart bump) calls
//    Item::Manager 0x8079A578(manager, holder, other): for each active cloud (list +0x244, count
//    +0x254) whose owner is `holder`, ObjKumo 0x807B0B4C(cloud, other).
//  - 0x807B0B4C refuses while the cloud's pass cooldown (+0x1D4, 45 frames after a pass) runs, when
//    both racers have the same race team (Racedata player +0xCC; 2 = none, compared without the
//    team flag, 0x807B0B9C), when the cloud is about to strike (timer +0x1D8 >= 598), or when the
//    other kart is in a state that can't take it; otherwise ObjKumo::SetOwner 0x807B1108(cloud,
//    other): previous owner byte +0x1A4, owner Kart::Link +0x1A0, timer = min(timer, 480).
//  - The roulette spawns a cloud with 0x8079A298(manager, racer) (0x80798014), not through the
//    inventory.
// The team test is what broke passing past 12: the menu gives "no team" to its 12 slots only, so
// racers 12+ were all red (0) and could not pass the cloud among themselves, and the boot race
// (headless, netplay) made every racer red, so nobody could. Teams::OnInitRace now stores "no
// team" for every racer of a GP or plain VS race.
// None of the functions above compare with 12. The 12s in Item::ObjKumo::Update (807AFD54, 807AFEF8) and its
// strike helper (807AF704) test the previous-owner byte against 12, the "no previous owner" value
// the cloud starts with (807AF284); when it strikes, a previous owner gets +1 on a hit counter and
// the struck owner +1 on another (0x805918BC / 0x805918E0, stats only). Past 12, racer 12 as the
// previous owner misses that count, nothing else. 807AFDAC passes 12 as "no racer" in the online
// item event of the strike.
//
// MKW100_TEST_KUMO=<a>,<b>,<c>,...: from race frame 900 racer a gets a cloud (as the roulette gives
// it); each time a cloud held by one racer in the list can be passed, the next racer bumps into it
// (0x8079A578, as a kart-kart bump does) and the log says whether it moved. With one racer, that
// racer gets a cloud whenever it holds none (every 300 frames at most) and only the race's own
// bumps pass it. MKW100_TEST_KUMO_LOG=1
// logs every pass attempt of the race (cloud handler entries with the cooldown at 0) and every pass.

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_function_imports.h"
#include "hle/teams.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kKumoItemManager = 0x809C3618;   // Item::Manager::sInstance
constexpr uint32_t kKumoCloudList = 0x244;          // ObjKumo*[] in the cloud holder (+0x240)
constexpr uint32_t kKumoCloudCount = 0x254;
constexpr uint32_t kKumoOwnerLink = 0x1A0;          // Kart::Link*: racer id byte at +0x18
constexpr uint32_t kKumoPreviousOwner = 0x1A4;      // u8, 12 = none
constexpr uint32_t kKumoPasses = 0x1A8;             // 255: passing off
constexpr uint32_t kKumoTarget = 0x1C4;             // online: kart the cloud is flying to
constexpr uint32_t kKumoCooldown = 0x1D4;
constexpr uint32_t kKumoTimer = 0x1D8;              // strikes at 600
constexpr uint32_t kKumoRacedata = 0x809BD728;
constexpr uint32_t kKumoTeamOffset = 0xCC;          // RacedataPlayer team: 0 red, 1 blue, 2 none

uint32_t g_kumoFrame = 0;
MKW_SAVE_STATE(g_kumoFrame);

bool KumoLogAll() {
    static const bool on = std::getenv("MKW100_TEST_KUMO_LOG") != nullptr;
    return on;
}

const std::vector<uint32_t>& KumoChain() {
    static const std::vector<uint32_t> chain = [] {
        std::vector<uint32_t> out;
        if (const char* text = std::getenv("MKW100_TEST_KUMO")) {
            for (char* end = nullptr; *text; text = *end ? end + 1 : end) {
                out.push_back(uint32_t(std::strtoul(text, &end, 0)));
                if (end == text) break;
            }
        }
        return out;
    }();
    return chain;
}

uint32_t KumoOwner(uint32_t cloud) {
    const uint32_t link = Memory::Read32(cloud + kKumoOwnerLink);
    return link ? Memory::Read8(link + 0x18) : 0xFF;
}

uint32_t KumoTeam(uint32_t racer) {
    const uint32_t racedata = Memory::Read32(kKumoRacedata);
    if (!racedata) return 0xFF;
    return Memory::Read32(PlayerSlots::PlayerAddress(racedata, racedata + PlayerSlots::kScenarioOffsets[0], racer) +
                          kKumoTeamOffset);
}

std::string KumoCloudState(uint32_t cloud) {
    char text[160];
    const uint32_t target = Memory::Read32(cloud + kKumoTarget);
    std::snprintf(text, sizeof text, "cooldown %d timer %d passes %u previous %u target %d",
                  int32_t(Memory::Read32(cloud + kKumoCooldown)), int32_t(Memory::Read32(cloud + kKumoTimer)),
                  Memory::Read32(cloud + kKumoPasses), Memory::Read8(cloud + kKumoPreviousOwner),
                  target ? int(Memory::Read8(target + 0x18)) : -1);
    return text;
}

} // namespace

// Item::ObjKumo pass handler (cloud, other racer), called from the kart-kart bump.
extern "C" void ObjKumo_OnBump_807b0b4c(CpuContext* ctx) {
    if (!KumoLogAll() && KumoChain().empty()) {
        MKW_GUEST_NEXT(807B0B4C)(ctx);
        return;
    }
    const uint32_t cloud = ctx->gpr[3];
    const uint32_t other = ctx->gpr[4] & 0xFF;
    const uint32_t owner = KumoOwner(cloud);
    const bool attempt = int32_t(Memory::Read32(cloud + kKumoCooldown)) <= 0;
    const std::string before = KumoCloudState(cloud);
    MKW_GUEST_NEXT(807B0B4C)(ctx);
    const uint32_t after = KumoOwner(cloud);
    if (attempt || after != owner) {
        RT_LOGF("kumo", "f%u bump: racer %u (team %u) holds, racer %u (team %u) bumps: %s; %s\n", g_kumoFrame, owner,
                KumoTeam(owner), other, KumoTeam(other), after == other ? "PASSED" : "kept", before.c_str());
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x807B0B4C, ObjKumo_OnBump_807b0b4c, "ObjKumo_OnBump_807b0b4c");

// Item::ObjKumo::SetOwner(cloud, racer).
extern "C" void ObjKumo_SetOwner_807b1108(CpuContext* ctx) {
    const uint32_t cloud = ctx->gpr[3];
    const uint32_t to = ctx->gpr[4];
    const uint32_t from = KumoOwner(cloud);
    MKW_GUEST_NEXT(807B1108)(ctx);
    if (KumoLogAll() || !KumoChain().empty()) {
        RT_LOGF("kumo", "f%u pass: racer %u -> racer %u (now owner %u, previous %u)\n", g_kumoFrame, from, to, KumoOwner(cloud),
                Memory::Read8(cloud + kKumoPreviousOwner));
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x807B1108, ObjKumo_SetOwner_807b1108, "ObjKumo_SetOwner_807b1108");

namespace ThunderCloud {

// Every race frame (race_oracle.cpp), after the race's own update.
void RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    g_kumoFrame = Memory::Read32(raceinfo + 0x20);
    const std::vector<uint32_t>& chain = KumoChain();
    if (chain.empty() || Memory::Read32(raceinfo + 0x28) != 2) return;  // racing
    const uint32_t manager = Memory::Read32(kKumoItemManager);
    if (!manager) return;
    const uint32_t racers = Memory::Read8(manager + 0x10);
    static size_t step = 0;
    static uint32_t given = 0, tries = 0;
    MKW_SAVE_STATE_OWN(step, given, tries);
    if (chain.size() > 1 && step + 1 >= chain.size()) return;
    for (const uint32_t racer : chain) {
        if (racer >= racers) {
            static bool told = false;
            if (!told) RT_LOGF("kumo", "test: racer %u is past the race's %u racers\n", racer, racers);
            told = true;
            return;
        }
    }
    const uint32_t count = Memory::Read32(manager + kKumoCloudCount);
    const uint32_t list = Memory::Read32(manager + kKumoCloudList);
    uint32_t cloud = 0;
    for (uint32_t i = 0; i < count && list; ++i) {
        const uint32_t candidate = Memory::Read32(list + 4 * i);
        if (candidate && KumoOwner(candidate) == chain[step]) cloud = candidate;
    }
    if (!cloud) {
        if (step == 0 && g_kumoFrame >= 900 && g_kumoFrame >= given + 300) {
            // As the roulette does at 0x80798014, once its holder has room for another cloud.
            const CpuContext saved = *ctx;
            ctx->gpr[3] = 14;
            InvokeIndirectCpu(0x80799BE8, ctx);  // Item::Manager::IsThereCapacityForItem
            const bool room = (ctx->gpr[3] & 0xFF) != 0;
            *ctx = saved;
            if (room) {
                ctx->gpr[3] = manager;
                ctx->gpr[4] = chain[0];
                InvokeIndirectCpu(0x8079A298, ctx);
                *ctx = saved;
            }
            given = g_kumoFrame;
            RT_LOGF("kumo", "test: f%u racer %u gets a cloud (%s); %u clouds out\n", g_kumoFrame, chain[0],
                    room ? "spawned" : "no room", Memory::Read32(manager + kKumoCloudCount));
        } else if (step > 0 && ++tries == 120) {
            RT_LOGF("kumo", "test: f%u racer %u's cloud is gone (struck?) before its pass to racer %u\n", g_kumoFrame,
                    chain[step], chain[step + 1]);
            step = chain.size();
        }
        return;
    }
    if (chain.size() == 1) return;  // one racer: only the race's own bumps
    // Passable: cooldown over, not about to strike, settled for a few frames.
    if (int32_t(Memory::Read32(cloud + kKumoCooldown)) > 0 || int32_t(Memory::Read32(cloud + kKumoTimer)) < 60 ||
        int32_t(Memory::Read32(cloud + kKumoTimer)) >= 560) {
        return;
    }
    const uint32_t from = chain[step], to = chain[step + 1];
    const CpuContext saved = *ctx;
    ctx->gpr[3] = manager;
    ctx->gpr[4] = from;
    ctx->gpr[5] = to;
    InvokeIndirectCpu(0x8079A578, ctx);
    *ctx = saved;
    const bool passed = KumoOwner(cloud) == to;
    RT_LOGF("kumo", "test: f%u bump racer %u -> racer %u: %s (%s)\n", g_kumoFrame, from, to, passed ? "PASS OK" : "NOT PASSED",
            KumoCloudState(cloud).c_str());
    if (passed) {
        ++step;
        tries = 0;
        if (step + 1 >= chain.size()) RT_LOGF("kumo", "test: chain done, %zu passes\n", chain.size() - 1);
    } else if (++tries >= 60) {
        RT_LOGF("kumo", "test: giving up on racer %u -> racer %u\n", from, to);
        step = chain.size();
    }
}

} // namespace ThunderCloud

// The strike of a Thunder Cloud on the kart that holds it (Kart::Link*), when its time is up: ObjKumo has let go of the kart by now. The
// game leaves out a kart that can't be hit and shrinks the others (Kart::Movement 0x805805EC). With "Thunder Cloud makes you giant" (F10,
// off by default, base game, offline) the kart gets the Mega Mushroom's effect instead, as from the item (Item::Player::ActivateMega).
// Not in a Bullet Bill, a cannon or Lakitu's hands: nothing happens there. A bump still passes the cloud on, for everybody.
extern "C" void ThunderCloud_Strike_807987ec(CpuContext* ctx) {
    if (!LocalVs::MegaCloud()) { MKW_GUEST_NEXT(807987EC)(ctx); return; }
    const uint32_t pointers = Memory::Read32(ctx->gpr[3]), state = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 4) : 0;
    if (!Memory::IsObjectRam(state)) return;
    const bool busy = (Memory::Read32(state + 4) & 0x10u) != 0 || (Memory::Read32(state + 8) & 0x11Fu) != 0 || (Memory::Read32(state + 0xC) & 0x0A0C6000u) != 0;
    static uint32_t strikes = 0;
    if ((++strikes & (strikes - 1)) == 0) RT_LOGF("thunder-cloud", "strike %u: %s\n", strikes, busy ? "the kart can't take it now" : "giant");
    if (!busy) InvokeIndirectCpu(0x807986B4, ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807987EC, ThunderCloud_Strike_807987ec, "ThunderCloud_Strike_807987ec");
