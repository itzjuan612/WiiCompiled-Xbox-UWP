// mkw100: see tv_sound.h.
//
// Audio::KartActor keeps whether its kart is a local player's (+0xE0): only such a kart has its engine, drift, road, boost and
// collision sounds in full; others play fewer and quieter ones. Its screen's number (+0xB3, -1 for the others) goes with it. Set
// once, when the race is loaded; here they follow the camera. Sound only: nothing in the race reads them. The voices stay (the
// game loads all of a character's lines for local players only).

#include "hle/tv_sound.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "hle/knockout.h"
#include "hle/netplay.h"
#include "hle/tv_camera.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace {

constexpr uint32_t kTvsRaceinfo = 0x809BD730;  // Raceinfo*: players +0xC, each: finished +0x38 bit 1
constexpr uint32_t kTvsRacedata = 0x809BD728, kTvsLapCount = 0x20 + 0xB48 + 0x25;  // u8, what race_laps.cpp sets
constexpr uint32_t kTvsLap = 0xDB;            // KartActor: u8, its racer's lap as UpdateLapSounds saw it last
constexpr uint32_t kTvsFlags = 0x60;           // KartActor: how its sounds are played; Link sets these two for a local one
constexpr uint32_t kTvsOwnFlags = 0x300;
constexpr uint32_t kTvsScreen = 0xB3, kTvsLink = 0xDC, kTvsOwn = 0xE0, kTvsGhost = 0xE1;

std::atomic<bool> g_tvsUsed{false};

bool TvsWanted() {  // MKW100_TEST_TV_SOUND=0: as before, to compare
    static const bool on = [] { const char* v = std::getenv("MKW100_TEST_TV_SOUND"); return v == nullptr || std::atoi(v) != 0; }();
    return on && !Netplay::Active() && LocalVs::LocalPlayers() <= 1;
}

// KartActor -> Kart::Link -> its kart's pointers -> settings.
uint32_t TvsRacer(uint32_t actor) { return WideBytes::Read(Memory::Read32(Memory::Read32(Memory::Read32(actor + kTvsLink))) + 0x10); }

void TvsSet(uint32_t actor, bool own) {
    Memory::Write8(actor + kTvsOwn, own ? 1 : 0);
    Memory::Write8(actor + kTvsScreen, own ? 0 : 0xFF);
}

// The only player is knocked out while others still race. The finished bit (knockout.cpp) is no finish then: the race's music goes on.
bool TvsPlayerOut() {
    const uint32_t raceinfo = Memory::Read32(kTvsRaceinfo);
    return raceinfo != 0 && Memory::Read32(raceinfo + 0x28) < 4 && !Netplay::Active() && LocalVs::LocalPlayers() <= 1 && Knockout::Out(0);
}

int g_tvsItems = 0;  // whose items are heard
uint32_t g_tvsMusic = 0;  // the race's music: 5 the last lap's jingle, 6 its music, 7 the finish (Audio::RaceMgr +0x40)
MKW_SAVE_STATE(g_tvsUsed, g_tvsItems, g_tvsMusic);

} // namespace

// Item::Player keeps its racer's screen (+0x234; below 4: a local player): only such a one plays the item sounds (the roulette's
// spin and stop, and the use of an item). Nothing else reads it.
void TvSound::RaceFrame() {
    const int shown = std::max(TvCamera::Shown(), 0);
    if (shown == g_tvsItems && shown == 0) return;
    const uint32_t manager = Memory::Read32(0x809C3618), players = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x14) : 0;
    if (!TvsWanted() || !Memory::IsObjectRam(players)) { g_tvsItems = 0; return; }
    const auto set = [&](int racer, uint32_t screen) { if (uint32_t(racer) < WideBytes::Read(0x809C38B8)) Memory::Write32(players + uint32_t(racer) * 0x248 + 0x234, screen); };
    if (shown != g_tvsItems) set(g_tvsItems, 0xFFFFFFFFu);
    set(shown, 0);
    g_tvsItems = shown;
}

void TvSound::BeforeKart(CpuContext* ctx) {
    const int shown = TvCamera::Shown();
    if (shown >= 0) g_tvsUsed.store(true, std::memory_order_relaxed);
    else if (!g_tvsUsed.load(std::memory_order_relaxed)) return;
    const uint32_t actor = ctx->gpr[3];
    if (Memory::Read8(actor + kTvsGhost) != 0 || !TvsWanted()) return;
    const uint32_t racer = TvsRacer(actor);
    const bool own = racer == uint32_t(shown >= 0 ? shown : 0);
    if ((Memory::Read8(actor + kTvsOwn) != 0) == own) return;
    // What it plays right now was started the old way: again from this frame on.
    KartWorkers::WaitForEarlier();
    CpuContext call = *ctx;
    call.gpr[4] = 5;
    InvokeIndirectCpu(0x80707F7C, &call);  // StopAllSound(this, frames to fade)
    const uint32_t flags = Memory::Read32(actor + kTvsFlags);
    Memory::Write32(actor + kTvsFlags, own ? flags | kTvsOwnFlags : flags & ~kTvsOwnFlags);
    TvsSet(actor, own);
    if (!own) return;
    RT_LOGF("tv-sound", "racer %u has the player's sounds\n", racer);
    // The lap it was heard in last (+0xDB) may be an old one, as far karts' sounds rest: no lap jingle for a mere change of the racer.
    // In the last lap it stays until that lap's music is on; after that every new leader would bring its jingle again.
    const uint32_t player = Memory::Read32(Memory::Read32(Memory::Read32(kTvsRaceinfo) + 0xC) + 4 * racer);
    const uint8_t lap = Memory::Read8(player + 0x26);
    if (g_tvsMusic >= 5 || lap != Memory::Read8(Memory::Read32(kTvsRacedata) + kTvsLapCount)) Memory::Write8(actor + kTvsLap, lap);
}

// Audio::KartActor::UpdateLapSounds(this): the lap jingle and the last lap's music for the racer filmed. Who has finished is the
// game's business as always: it turns the course's sounds down by the number of the screen, which only the player has.
extern "C" void TvSound_LapSounds_8070b250(CpuContext* ctx) {
    const uint32_t actor = ctx->gpr[3];
    // Out is not finished: no goal jingle, and the course's sounds stay up. Its turn comes when the race is over.
    if (TvsPlayerOut() && Memory::Read8(actor + kTvsGhost) == 0 && TvsRacer(actor) == 0) return;
    if (g_tvsUsed.load(std::memory_order_relaxed) && Memory::Read8(actor + kTvsGhost) == 0 && TvsWanted()) {
        const uint32_t racer = TvsRacer(actor);
        const bool own = Memory::Read8(actor + kTvsOwn) != 0;
        const uint32_t player = own != (racer == 0) ? Memory::Read32(Memory::Read32(Memory::Read32(kTvsRaceinfo) + 0xC) + 4 * racer) : 0;
        if (player != 0 && (Memory::Read32(player + 0x38) & 2) != 0) {
            TvsSet(actor, racer == 0);
            MKW_GUEST_NEXT(8070B250)(ctx);
            TvsSet(actor, own);
            return;
        }
    }
    MKW_GUEST_NEXT(8070B250)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8070B250, TvSound_LapSounds_8070b250, "TvSound_LapSounds_8070b250");

// Audio::RaceMgr::UpdateLocalPlayerParams(this), every step: the best placed local player (+0x3F), their lap (+0x3C, the last step's in
// +0x3D) and place (+0x3E) decide on the race's music. The search starts with place 255 and racer 255, so a player further back is never
// found, and racer 255's laps and finish counted instead. The same search past 255 racers, without that start.
extern "C" void TvSound_LocalParams_80711514(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    MKW_GUEST_NEXT(80711514)(ctx);
    const uint32_t racedata = Memory::Read32(kTvsRacedata), raceinfo = Memory::Read32(kTvsRaceinfo);
    if (racedata == 0 || raceinfo == 0 || WideBytes::Read(racedata + 0x24) <= 255) return;
    uint32_t best = 0, place = UINT32_MAX;
    for (uint32_t i = 0; i < std::min<uint32_t>(Memory::Read8(mgr + 0x4C), 4); ++i) {
        const auto racer = int8_t(Memory::Read8(racedata + 0xB84 + i));  // of the i-th screen, -1 none
        if (racer < 0) continue;
        const uint32_t player = Memory::Read32(Memory::Read32(raceinfo + 0xC) + 4 * uint32_t(racer)), at = WideBytes::Read(player + 0x20);
        if (at <= place) { place = at; best = uint32_t(racer); }
    }
    if (place == UINT32_MAX || place <= 255) return;  // the game found them itself
    static const bool off = [] { const char* v = std::getenv("MKW100_TEST_FINISH_MUSIC"); return v != nullptr && std::atoi(v) == 0; }();
    if (off) return;
    Memory::Write8(mgr + 0x3C, Memory::Read8(Memory::Read32(Memory::Read32(raceinfo + 0xC) + 4 * best) + 0x26));
    WideBytes::Write(mgr + 0x3E, place);
    Memory::Write8(mgr + 0x3F, uint8_t(best));
}
REGISTER_NATIVE_WRAPPER_AS(0x80711514, TvSound_LocalParams_80711514, "TvSound_LocalParams_80711514");

// Audio::RaceMgr::CheckRaceState(this), every step. With the last lap's music on (state 6) it only waits for the player's finished bit,
// then the music stops and the finish's begins (state 7). A player knocked out has the bit as well: that waits for the race's end.
extern "C" void TvSound_RaceState_807125d4(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3], raceinfo = Memory::Read32(kTvsRaceinfo);
    // Told for reports of music that stops.
    if (const uint32_t state = Memory::Read32(mgr + 0x40); state != g_tvsMusic) {
        g_tvsMusic = state;
        RT_LOGF("tv-sound", "race frame %u: the race's music is in state %u, by racer %u%s\n", raceinfo ? Memory::Read32(raceinfo + 0x20) : 0, state,
                Memory::Read8(mgr + 0x3F), TvsPlayerOut() ? ", player 1 is out" : "");
    }
    if (Memory::Read32(mgr + 0x40) == 6 && TvsPlayerOut()) return;
    MKW_GUEST_NEXT(807125D4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807125D4, TvSound_RaceState_807125d4, "TvSound_RaceState_807125d4");

// Effects::Player's hit by another kart (this, place, the other racer): it plays the knock too, but only where it has a spark to show
// (+0x29C), and only the player's racer has one. For the racer filmed: the knock without the spark, a sixth of a second apart.
// The spark goes into the list that all effects share, so with karts on several threads it waits its turn like those in kart_gates.cpp.
// Until 1.2.0 it did not: two karts that bumped the player at once could close that list to a circle, and the game stood still (found by
// IchNukeDichWeg, 4 of 16 races of 400 racers on a busy Mac).
extern "C" void TvSound_KartsBump_806a6428(CpuContext* ctx) {
    const uint32_t effects = ctx->gpr[3];
    if (Memory::Read32(effects + 0x29C) != 0) KartWorkers::WaitForEarlier();
    MKW_GUEST_NEXT(806A6428)(ctx);
    const int shown = TvCamera::Shown();
    if (shown <= 0 || Memory::Read32(effects + 0x29C) != 0 || !TvsWanted()) return;
    const uint32_t link = Memory::Read32(effects + 0x118);
    if (link == 0 || WideBytes::Read(Memory::Read32(Memory::Read32(link)) + 0x10) != uint32_t(shown)) return;
    if (Memory::ReadFloat32(effects + 0x6E8) < 20.0f) return;  // hardly moving, as the game has it
    KartWorkers::WaitForEarlier();
    static uint32_t last = 0, count = 0;
    const uint32_t frame = Memory::Read32(Memory::Read32(kTvsRaceinfo) + 0x20);
    if (frame >= last && frame - last < 10) return;
    last = frame;
    if ((count++ & (count - 1)) == 0) RT_LOGF("tv-sound", "race frame %u: the filmed racer bumps (%u so far)\n", frame, count);
    CpuContext call = *ctx;
    call.gpr[3] = link;
    InvokeIndirectCpu(0x80590794, &call);  // GetKartActor
    if (call.gpr[3] != 0) InvokeIndirectCpu(0x8070C8E4, &call);  // PlayOtherKartCollisionSound
}
REGISTER_NATIVE_WRAPPER_AS(0x806A6428, TvSound_KartsBump_806a6428, "TvSound_KartsBump_806a6428");
