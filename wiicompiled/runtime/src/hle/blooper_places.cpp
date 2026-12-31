// mkw100: the Blooper past 12 racers: places 13-16, and the racers from number 12 on.
//
// Item::GessoMgr::ApplyBlooper (0x807A972C), outside team battles (flag 0x809C38BB), walks the
// places ahead of the Blooper's user and gives each racer there ink strength 3 - (place - 1) / 4:
// 3 for 1st-4th, 2 for 5th-8th, 1 for 9th-12th. Everything after it only asks whether the strength
// is non-zero (ink or no ink). Past 12 the formula reaches 0 at places 13-16, so those racers were
// never inked, while 17th and below go negative and are inked again. This runs after the original
// and gives the racers it left at 0 in places 13-16 12th place's strength, with the original's
// exclusions (team-mates in team VS, racers the game protects: star, mega, already squished...),
// and points their screen ink at them the way the original's second loop does. A race of 12 or
// fewer has no 13th place, so nothing changes there.
//
// The ink reaches the karts in Item::GessoMgr::Update (0x807A92B0): a few frames after the Blooper's start, another number for
// each racer, it calls Kart::Movement::ApplyInk and clears the strength. That loop ends at racer 11, so all others were marked and
// never inked. BlooperInkRest does it for them, right after Item::Manager::Update.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "runtime_log.h"

#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"

#include <cstdint>
#include <cstdio>

namespace {

constexpr uint32_t kRacedata = 0x809BD728;         // RaceConfig*: player slots, team at +0xF4
constexpr uint32_t kRaceinfo = 0x809BD730;         // Raceinfo*: players** +0xC, place->player u8 +0x18
constexpr uint32_t kKartManager = 0x809C18F8;      // KartPlayer** at +0x20
constexpr uint32_t kTeamBattleFlag = 0x809C38BB;   // non-zero: every rival gets strength 2
constexpr uint32_t kTeamCheckFlag = 0x809C38BD;    // non-zero: team-mates are left out
constexpr uint32_t kItemManager = 0x809C3618;      // item players at +0x14, 0x248 apart
constexpr uint32_t kItemPlayerStride = 0x248;
constexpr uint32_t kScreenDistance = 0x808A5860;   // f32[3] by weight class
constexpr uint32_t kScreenScale = 0x808A586C;      // f32[3] by weight class
constexpr uint32_t kGessoManager = 0x809C3648;
constexpr uint32_t kItemPlayerCount = 0x809C38B8;  // the racers
constexpr uint32_t kInkDelays = 0x808D1DA0;        // s32[12]: a racer's ink comes three times that many frames after the start
constexpr uint32_t kTwelfthStrength = 1;           // 3 - (12 - 1) / 4

uint32_t InkAddress(uint32_t mgr, uint32_t player) {
    if (player < ArrayOverflow::kInlineSlots) {
        return mgr + 0x10 + 4 * player;
    }
    const ArrayOverflow::ArrayClass& c = ArrayOverflow::Class(7);
    return ArrayOverflow::Window(c, player) + c.arraysBegin;
}

uint32_t Team(uint32_t player) {
    return Memory::Read32(Memory::Read32(kRacedata) + MKW100_PlayerSlotOffset(player) + 0xF4);
}

// The original's per-target checks (0x807A9868..0x807A9918).
bool LeftOut(uint32_t user, uint32_t player) {
    if (Memory::Read8(kTeamCheckFlag) != 0) {
        const uint32_t userTeam = Team(user);
        const uint32_t team = Team(player);
        if (userTeam != 2 && team != 2 && userTeam == team) {
            return true;
        }
    }
    const uint32_t itemPlayer = Memory::Read32(Memory::Read32(kItemManager) + 0x14) + player * kItemPlayerStride;
    const uint32_t state = Memory::Read32(Memory::Read32(itemPlayer) + 4);
    const uint32_t flags8 = Memory::Read32(state + 8);
    const uint32_t flags12 = Memory::Read32(state + 12);
    if ((flags8 & 2) != 0 || (flags12 & 0x86000) != 0) {
        return true;
    }
    if (static_cast<int32_t>(Memory::Read32(itemPlayer + 0x240)) > 0) {
        return true;
    }
    return (flags8 & 0x80000010) != 0 || (flags12 & 0x8008000) != 0;
}

// The original's second loop (0x807A9980..0x807A99E8) for one racer: a local racer's screen ink.
void PointScreen(CpuContext* ctx, uint32_t mgr, uint32_t player) {
    const uint32_t kart = Memory::Read32(Memory::Read32(Memory::Read32(kKartManager) + 0x20) + 4 * player);
    const uint32_t local = Memory::Read32(Memory::Read32(kart) + 0x24);
    if (local == 0) {
        return;
    }
    const uint32_t screenIndex = Memory::Read32(Memory::Read32(local + 0x8C) + 0x68);
    const uint32_t screen = Memory::Read32(mgr + 0x44 + 4 * screenIndex);
    Memory::Write16(screen + 0xE, static_cast<uint16_t>(player));
    const uint32_t character =
        Memory::Read32(Memory::Read32(kRacedata) + MKW100_PlayerSlotOffset(player) + 0x34);
    CpuContext saved = *ctx;
    ctx->gpr[3] = character;
    MKW_GUEST_FUNC(8081CD3C)(ctx);  // GetCharacterWeightClass
    const uint32_t weightClass = ctx->gpr[3];
    *ctx = saved;
    if (weightClass > 2) {
        return;
    }
    Memory::Write32(screen + 0xC8, Memory::Read32(kScreenDistance + 4 * weightClass));
    Memory::Write32(screen + 0xCC, Memory::Read32(kScreenScale + 4 * weightClass));
}

} // namespace

void BlooperInkMidPlaces(CpuContext* ctx, uint32_t mgr) {
    if (mgr == 0 || Memory::Read8(kTeamBattleFlag) != 0) {
        return;
    }
    const uint32_t raceinfo = Memory::Read32(kRaceinfo);
    const uint32_t user = Memory::Read16(mgr + 4);
    // Places and racer ids past 255 live in the wide-byte side table (guest_abi/wide_bytes.h).
    const uint32_t userPlace = WideBytes::Read(Memory::Read32(Memory::Read32(raceinfo + 0xC) + 4 * user) + 0x20);
    const uint32_t places = Memory::Read32(raceinfo + 0x18);
    static bool logged = false;
    for (uint32_t place = 13; place <= 16 && place < userPlace; ++place) {
        const uint32_t player = WideBytes::Read(places + place - 1);
        if (player >= ArrayOverflow::kMaxPlayers || LeftOut(user, player)) {
            continue;
        }
        const uint32_t ink = InkAddress(mgr, player);
        if (Memory::Read32(ink) != 0) {
            continue;
        }
        Memory::Write32(ink, kTwelfthStrength);
        PointScreen(ctx, mgr, player);
        if (!logged) {
            logged = true;
            std::fprintf(stderr, "[blooper] place %u (racer %u) inked like 12th\n", place, player);
        }
    }
}

// `timer`: the Blooper's frame counter (mgr +8) as Item::Manager::Update found it; it starts at the value at +0xC.
void BlooperInkRest(CpuContext* ctx, uint32_t timer) {
    const uint32_t racers = WideBytes::Read(kItemPlayerCount), mgr = Memory::Read32(kGessoManager);
    if (racers <= ArrayOverflow::kInlineSlots || mgr == 0 || static_cast<int32_t>(timer) <= 0) {
        return;
    }
    const uint32_t since = timer - Memory::Read32(mgr + 0xC), user = Memory::Read16(mgr + 4);
    if (since > 3 * 11) {
        return;
    }
    uint32_t inked = 0;
    for (uint32_t player = ArrayOverflow::kInlineSlots; player < racers; ++player) {
        const uint32_t ink = InkAddress(mgr, player);
        if (since != 3 * Memory::Read32(kInkDelays + 4 * (player % 12)) || Memory::Read32(ink) == 0) {
            continue;
        }
        Memory::Write32(ink, 0);
        if (LeftOut(user, player)) {
            continue;
        }
        const uint32_t itemPlayer = Memory::Read32(Memory::Read32(kItemManager) + 0x14) + player * kItemPlayerStride;
        const uint32_t movement = Memory::Read32(Memory::Read32(itemPlayer) + 0x28);
        CpuContext saved = *ctx;
        ctx->gpr[3] = movement;
        ctx->gpr[4] = player == user ? 1 : 0;
        InvokeIndirectCpu(Memory::Read32(Memory::Read32(movement + 0xC) + 0x20), ctx);  // Kart::Movement::ApplyInk
        *ctx = saved;
        ++inked;
    }
    if (inked != 0) {
        RT_LOGF("local-vs", "Blooper of racer %u: ink on %u racers from number 12 on\n", user, inked);
    }
}

uint32_t BlooperTimer() {
    const uint32_t mgr = Memory::Read32(kGessoManager);
    return mgr == 0 ? 0 : Memory::Read32(mgr + 8);
}
