// mkw100: the number of laps of offline GP and VS races ([local_vs] laps, F10 "Laps", --race-laps), or of Lap KO (knockout.cpp).
//
// The race scenario has a lap count (RacedataSettings +0x25, 3 from the menu), but the game reads it
// only when the race's mode flags have bit 0x4 (the competition bit; about 50 other functions test
// it: UI, objects, HUD); otherwise it uses a fixed 3. The places that pick between the two:
//  - Raceinfo::__ct (0x805327A0) passes the count to RaceinfoPlayer's constructor (0x80533ED8, r5);
//  - a getter (0x805336A4), used by the HUD, the AI and others;
//  - four functions with the same choice inline (0x80532F88, 0x805342E8, 0x805349B8, 0x80534CCC).
// Here the constructor gets the count in r5, the getter returns it, and the four inline ones run
// with the bit set and the count stored, the bit cleared again afterwards. Three of them end a
// racer's race (RaceinfoPlayer::EndRace, 0x805347F4), and what that calls does test the bit: a
// finished kart of a competition ignores its buttons (0x8058F04C), and the race ends by another rule
// (GMDataVS::CanRaceEnd, 0x80536054). So EndRace runs with the race's own flags again
// (RaceLaps_EndRace). Without that every kart, the player's too, rolled to a stop just past the
// line in a GP with a changed lap count: at 10240 racers a heap no one got through (23.12.2026).
// The constructor takes any count (it allocates a split time per lap), so the setting goes to 99.
// Base game only (see RaceLaps_Wanted).

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/knockout.h"
#include "local_vs.h"
#include "rank_icons.h"
#include "rr_ko_modes.h"
#include "memory.h"
#include "runtime_product.h"
#include "runtime_log.h"
#include "save_state.h"
#include "start_grid.h"

#include <cstdint>

namespace {
constexpr uint32_t kRaceLapsRacedata = 0x809BD728;
constexpr uint32_t kRaceLapsRaceinfo = 0x809BD730;     // stage at +0x28: 2 from GO on
constexpr uint32_t kRaceLapsScenario = 0x20;           // race scenario in Racedata
constexpr uint32_t kRaceLapsGameMode = 0xB48 + 0x08;   // 0 GP, 1 VS
constexpr uint32_t kRaceLapsGameType = 0xB48 + 0x0C;   // 0 a race (5: course intro)
constexpr uint32_t kRaceLapsCount = 0xB48 + 0x25;
constexpr uint32_t kRaceLapsModeFlags = 0xB48 + 0x28;
constexpr uint32_t kRaceLapsCompetition = 0x4;

// The laps for this race, or 0 to leave the game alone.
uint32_t RaceLaps_Wanted(uint32_t* race = nullptr) {
    const int lapKo = int(Knockout::Laps());
    const int n = lapKo != 0 ? lapKo : LocalVs::Laps();
    // Base game only: in Retro Rewind (and Item Fever, the same Pulsar loader) a 2-lap race was won
    // in 0:52 against 2:14 for 3 laps, so Pulsar's own lap code disagrees with these hooks.
    if (n <= 0 || RuntimeProduct::IsRetroRewind()) return 0;
    const uint32_t rd = Memory::Read32(kRaceLapsRacedata);
    if (rd == 0) return 0;
    const uint32_t scenario = rd + kRaceLapsScenario;
    if (Memory::Read32(scenario + kRaceLapsGameMode) > 1 || Memory::Read32(scenario + kRaceLapsGameType) != 0) return 0;
    if (race) *race = scenario;
    return uint32_t(n);
}

uint32_t g_raceLapsReading = 0;   // the race scenario while an inline reader runs with the bit set
uint32_t g_raceLapsOwnFlags = 0;  // its mode flags without the bit
MKW_SAVE_STATE(g_raceLapsReading, g_raceLapsOwnFlags);

// Runs an inline reader with the competition bit set and the count stored.
template <typename Next>
void RaceLaps_WithCount(CpuContext* ctx, Next next) {
    uint32_t race = 0;
    const uint32_t n = RaceLaps_Wanted(&race);
    if (n == 0) {
        next(ctx);
        return;
    }
    const uint32_t flags = Memory::Read32(race + kRaceLapsModeFlags);
    Memory::Write8(race + kRaceLapsCount, uint8_t(n));
    Memory::Write32(race + kRaceLapsModeFlags, flags | kRaceLapsCompetition);
    const uint32_t outer = g_raceLapsReading, outerFlags = g_raceLapsOwnFlags;
    g_raceLapsReading = race;
    g_raceLapsOwnFlags = flags;
    next(ctx);
    g_raceLapsReading = outer;
    g_raceLapsOwnFlags = outerFlags;
    Memory::Write32(race + kRaceLapsModeFlags, flags);
}
}  // namespace

// RaceinfoPlayer::EndRace, from its one wrapper (0x805347F4, netplay.cpp): with the race's own flags.
void RaceLaps_EndRace(CpuContext* ctx, void (*next)(CpuContext*)) {
    const uint32_t race = g_raceLapsReading, own = g_raceLapsOwnFlags;
    if (race == 0) {
        next(ctx);
        return;
    }
    g_raceLapsReading = 0;
    Memory::Write32(race + kRaceLapsModeFlags, own);
    next(ctx);
    Memory::Write32(race + kRaceLapsModeFlags, own | kRaceLapsCompetition);
    g_raceLapsReading = race;
    g_raceLapsOwnFlags = own;
}

extern "C" void RaceinfoPlayer_ct_80533ed8(CpuContext* ctx) {
    if (const uint32_t n = RaceLaps_Wanted()) {
        static uint32_t logged = 0;
        if (logged != n) {
            logged = n;
            RT_LOGF("race-laps", "%u laps\n", n);
        }
        ctx->gpr[5] = n;
    } else if (RuntimeProduct::IsRetroRewind()) {
        if (const uint32_t laps = RrKoModes::LapKoLaps(ctx)) ctx->gpr[5] = laps;
    }
    MKW_GUEST_NEXT(80533ED8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80533ED8, RaceinfoPlayer_ct_80533ed8, "RaceinfoPlayer_ct_80533ed8");

extern "C" void Raceinfo_GetLapCount_805336a4(CpuContext* ctx) {
    if (const uint32_t n = RaceLaps_Wanted()) {
        ctx->gpr[3] = n;
        return;
    }
    MKW_GUEST_NEXT(805336A4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805336A4, Raceinfo_GetLapCount_805336a4, "Raceinfo_GetLapCount_805336a4");

extern "C" void RaceLaps_80532f88(CpuContext* ctx) {
    RaceLaps_WithCount(ctx, MKW_GUEST_NEXT(80532F88));
}
REGISTER_NATIVE_WRAPPER_AS(0x80532F88, RaceLaps_80532f88, "RaceLaps_80532f88");

extern "C" void RaceLaps_805342e8(CpuContext* ctx) {
    RaceLaps_WithCount(ctx, MKW_GUEST_NEXT(805342E8));
}
REGISTER_NATIVE_WRAPPER_AS(0x805342E8, RaceLaps_805342e8, "RaceLaps_805342e8");

// RaceinfoPlayer::EndLap: a racer comes over the start line. Every racer starts in lap 0, and the game
// runs this on a racer's first frame too when it stands in the start line's own checkpoint
// (0x805350C0: its lap progress "fell" from the constructor's 0.999999 to under 0.05), so it is a lap
// ahead of the racers behind the line. On the 12-kart grid nobody stands there. Past about 4900
// racers the grid (start_grid.cpp) goes round the whole lap and its last rows do: at 10240 racers on
// Luigi Circuit the last 260 were 1st to 260th before the countdown, the player at the very back 260th,
// with a lap less to drive than the racers just ahead of them (the user's race, 23.12.2026). A racer
// that far back on the grid stays in lap 0 until GO, last; its first lap starts when it comes round to
// the line, as for the rest of the field.
namespace {
bool RaceLaps_EndOfLongGrid(uint32_t player) {
    if (!WideBytes::Enabled()) return false;  // up to 255 racers the game decides
    const uint32_t rd = Memory::Read32(kRaceLapsRacedata), info = Memory::Read32(kRaceLapsRaceinfo);
    if (rd == 0 || info == 0 || Memory::Read32(info + 0x28) >= 2) return false;
    const uint32_t race = rd + kRaceLapsScenario, id = WideBytes::Read(player + 8);
    const uint32_t start = WideBytes::Read(PlayerSlots::PlayerAddress(rd, race, id) + 0xE1);
    return StartGrid::LapsBack(start, WideBytes::Read(race + 4)) > 0.5f;
}
}  // namespace

extern "C" void RaceLaps_805349b8(CpuContext* ctx) {
    if (RaceLaps_EndOfLongGrid(ctx->gpr[3])) {
        Memory::Write8(ctx->gpr[3] + 0x28, 0);  // its highest key checkpoint of the lap: the line's, as after a crossing
        return;
    }
    RaceLaps_WithCount(ctx, MKW_GUEST_NEXT(805349B8));
}
REGISTER_NATIVE_WRAPPER_AS(0x805349B8, RaceLaps_805349b8, "RaceLaps_805349b8");

extern "C" void RaceLaps_80534ccc(CpuContext* ctx) {
    RaceLaps_WithCount(ctx, MKW_GUEST_NEXT(80534CCC));
}
REGISTER_NATIVE_WRAPPER_AS(0x80534CCC, RaceLaps_80534ccc, "RaceLaps_80534ccc");

// CtrlRaceLap (the HUD lap counter, Init 0x807EF6E8, OnUpdate 0x807EF810) sets the frames of its two
// number animations (this lap, and the race's laps) through 0x8063CB20; the frame is the number. The
// game's lap_number has the digits 0..8 only, so past 8 laps a frame past them read whatever followed
// (garbage texture: an unmapped read, then a panic). Retro Rewind's two-digit RRp_number (chosen past
// 9 laps, the name at 0x808A9CC7) goes to 50. The frame is kept within the counter's numbers; the
// game's counter then gets a picture of the number itself (RankIcons::ShowLaps).
// Called by the one wrapper of 0x8063CB20 (team_ui.cpp) before the game's function.
void RaceLaps_ClampLapCounterFrame(CpuContext* ctx) {
    const uint32_t lr = ctx->lr;
    if (lr == 0x807EF768 || lr == 0x807EF7A0 || lr == 0x807EF8B8) {
        // 'R': Retro Rewind's RRp_number.
        const uint8_t counter = Memory::Read8(0x808A9CC7);
        const bool twoDigit = counter == 'R';
        const double most = twoDigit ? 50.0 : 8.0;
        if (lr == 0x807EF7A0) RT_LOGF("laps", "lap counter: %g laps, counter goes to %g\n", ctx->fpr[1].d, most);
        if (ctx->fpr[1].d > most) ctx->fpr[1].d = most;
    }
}

// CtrlRaceLap::OnUpdate(this): the lap shown is at +0x198.
extern "C" void RaceLaps_LapCounter_807ef810(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3];
    MKW_GUEST_NEXT(807EF810)(ctx);
    if (const uint32_t n = RaceLaps_Wanted(); n > 8) RankIcons::ShowLaps(ctx, control, Memory::Read8(control + 0x198), n);
}
REGISTER_NATIVE_WRAPPER_AS(0x807EF810, RaceLaps_LapCounter_807ef810, "RaceLaps_LapCounter_807ef810");
