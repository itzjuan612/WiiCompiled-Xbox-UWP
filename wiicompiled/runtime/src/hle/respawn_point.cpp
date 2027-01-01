// mkw100: respawn positions for players past the 12th.
//
// KMP::Holder<JGPT>::GetPosition (0x8051896C: holder, Vec3* dest, player id) spreads the karts
// that respawn at one point: it adds the point's x and z axes scaled by two s8 factors from a
// static table of 12 pairs, [player id * 2] at 0x8088FA08 in StaticR. A player id past 11 reads
// past the table (100 karts, M5 Pro: racers 12, 52 and 16 others were put back over the course's
// edge, fell, and respawned in a loop until the race ended without them).
//
// Players past the 12th take the pair of player id % 12, so with 100 players up to 9 karts share
// one respawn spot and two that respawn at one point at once start overlapped. Up to 12
// players the game's function runs unchanged.
//
// Past 255 racers twelve places are too few. CPUs fall off Rainbow Road about once a lap each, and in a field as dense as
// 10240 racers make it (2048 of them, 23.12.2026) 76% of the karts put back would have come down where somebody had been
// put within the last 200 frames, up to 14 on one place. There a respawn point has more places (StartGrid::RespawnPlaces:
// rows further back, columns further out, up to 96 with the game's), and a kart gets the nearest one nobody was put on in the
// last kPlaceFree frames, or the one free the longest: 4%. MKW100_TEST_RESPAWN12 leaves the twelve, to compare.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "kart_workers.h"
#include "memory.h"
#include "start_grid.h"
#include "save_state.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t kRespawnPlayers = 12;  // pairs in the spread table
constexpr uint32_t kRespawnRaceinfo = 0x809BD730, kRespawnRacedata = 0x809BD728;
constexpr uint32_t kRespawnFrame = 0x20;                   // Raceinfo: race frame
constexpr uint32_t kRespawnRacers = 0x24;                  // Racedata: how many race
constexpr uint32_t kRespawnMode = 0xB70;                   // Racedata: 2 time trial, 5 ghost race: the point itself, no spread
constexpr uint32_t kRespawnBack = 0x10;                    // Holder<JGPT>: the way its rows go (Vec3); its record at +0
constexpr uint32_t kPlaceFree = 200;                       // frames: about 120 in the air, then it has to drive off

struct RespawnPoint {
    StartGrid::Place at{};
    std::vector<StartGrid::Place> more;                    // past the game's twelve
    std::vector<uint32_t> used;                            // the race frame each was last given, 0 for never: the twelve, then those
    MKW_SAVE_STATE_FIELDS(at, more, used)
};
std::unordered_map<uint32_t, RespawnPoint> g_respawnPoints;  // of this race, by holder
uint32_t g_respawnLast = 0;                                // the race frame of the last one put back
MKW_SAVE_STATE(g_respawnPoints, g_respawnLast);

// The place for a kart that is put back at this point now: below twelve one of the game's.
uint32_t PickRespawnPlace(CpuContext* ctx, uint32_t holder, RespawnPoint*& point) {
    const uint32_t race = Memory::Read32(kRespawnRaceinfo), frame = race ? Memory::Read32(race + kRespawnFrame) : 0;
    if (frame < g_respawnLast) g_respawnPoints.clear();
    g_respawnLast = frame;
    const uint32_t raw = Memory::Read32(holder);
    const StartGrid::Place at{Memory::ReadFloat32(raw), Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + 8)};
    RespawnPoint& own = g_respawnPoints[holder];
    if (own.used.empty() || own.at.x != at.x || own.at.y != at.y || own.at.z != at.z) {
        own.at = at;
        own.more = StartGrid::RespawnPlaces(ctx, at, Memory::ReadFloat32(holder + kRespawnBack), Memory::ReadFloat32(holder + kRespawnBack + 8));
        own.used.assign(kRespawnPlayers + own.more.size(), 0);
        std::fprintf(stderr, "[respawn] point (%.0f, %.0f, %.0f): %zu places\n", at.x, at.y, at.z, own.used.size());
    }
    uint32_t best = 0;
    for (uint32_t i = 0; i < own.used.size(); ++i) {
        if (own.used[i] == 0 || frame - own.used[i] >= kPlaceFree) { best = i; break; }
        if (own.used[i] < own.used[best]) best = i;
    }
    own.used[best] = std::max(frame, 1u);
    point = &own;
    return best;
}

} // namespace

extern "C" void JGPT_GetPosition_8051896c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): places are given out in the game's order
    // u8 player id, 0xFF none. Past 255 racers 0xFF is racer 255 (a none id then takes pair 3).
    const uint32_t player = WideBytes::Racer(ctx->gpr[5]);
    static const bool twelve = std::getenv("MKW100_TEST_RESPAWN12") != nullptr;
    // This race's racers, not whether wide numbers are on: they stay on in every race of a player whose setting asks for more than 255.
    // Online such a player's game put fallen karts on other places than everybody else's.
    const uint32_t racedata = Memory::Read32(kRespawnRacedata);
    const bool past255 = WideBytes::Enabled() && racedata != 0 && WideBytes::Read(racedata + kRespawnRacers) > 0xFF;
    if (past255 && !twelve) {
        const uint32_t mode = Memory::Read32(racedata + kRespawnMode);
        if (mode != 2 && mode != 5) {
            RespawnPoint* point = nullptr;
            const uint32_t place = PickRespawnPlace(ctx, ctx->gpr[3], point);
            if (place >= kRespawnPlayers) {
                const StartGrid::Place& at = point->more[place - kRespawnPlayers];
                const uint32_t dest = ctx->gpr[4];
                Memory::WriteFloat32(dest, at.x);
                Memory::WriteFloat32(dest + 4, at.y);
                Memory::WriteFloat32(dest + 8, at.z);
                return;
            }
            ctx->gpr[5] = place;
            MKW_GUEST_NEXT(8051896C)(ctx);
            return;
        }
    }
    if ((player != 0xFF || past255) && player >= kRespawnPlayers) {
        ctx->gpr[5] = player % kRespawnPlayers;
    }
    MKW_GUEST_NEXT(8051896C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8051896C, JGPT_GetPosition_8051896c, "JGPT_GetPosition_8051896c");
