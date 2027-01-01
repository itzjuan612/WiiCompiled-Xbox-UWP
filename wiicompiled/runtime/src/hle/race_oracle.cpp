// mkw100 race oracle: the regression instrument for the N-player engine rewrite.
//
// Active only with `--race-cpu`, whose racers are all CPU driven with fixed RNG seeds
// (boot_race.cpp), so one build and course must give one result every run. After every
// Raceinfo::Update it folds each racer's position, lap, race completion and state flags into
// a running FNV-1a hash (the trajectory), printed every kCheckpointFrames so a divergence can
// be bisected to a frame window. When the race reaches RACESTAGE_FINISHED it prints every
// racer's place and finish time, a hash of those (the result) and the final trajectory hash,
// then exits 0. A race that never finishes, or that restarts without a finish, exits 2.
//
// Layouts from Pulsar's GameSource (Raceinfo.hpp, Racedata.hpp, Timer.hpp), PAL addresses.

#include "abi_bridge.h"
#include "boot_race.h"
#include "hle/auto_driver.h"
#include "hle/race_heap.h"
#include "hle/start_route.h"
#include "hle/write_watch.h"
#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "hle_stubs.h"
#include "guest_abi/wide_bytes.h"
#include "kart_workers.h"
#include "memory.h"
#include "places_ahead.h"
#include "race_recorder.h"
#include "recomp_mod_loader.h"
#include "runtime_exit.h"
#include "runtime_log.h"
#include "save_state.h"
#include "local_vs.h"
#include "hle/teams.h"
#include "hle/item_fever.h"
#include "hle/knockout.h"
#include "hle/race_moments.h"
#include "hle/tv_camera.h"
#include "hle/tv_sound.h"
#include "hle/race_display.h"
#include "hle/rr_item_fever.h"
#include "hle/thunder_cloud.h"
#include "hle/race_oracle.h"
#include "hle/netplay.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <thread>
#include <vector>

void TestProfiler_Start();  // test_profiler.cpp
void TestProfiler_Dump();

namespace {

// Raceinfo (sInstance 809bd730), size 0x4c
constexpr uint32_t kRaceinfoPlayers = 0x0C;   // RaceinfoPlayer** indexed by player id
constexpr uint32_t kRaceinfoFrames = 0x20;    // u32 race frames
constexpr uint32_t kRaceinfoStage = 0x28;     // RaceStage
constexpr uint32_t kStageRace = 2;
constexpr uint32_t kStageFinished = 4;

// RaceinfoPlayer, size 0x54
constexpr uint32_t kPlayerCompletion = 0x0C;  // f32 race completion
constexpr uint32_t kPlayerPosition = 0x20;    // u8, 1 is first (wbyte past 255 racers)
constexpr uint32_t kPlayerLap = 0x24;         // u16
constexpr uint32_t kPlayerStateFlags = 0x38;  // u32
constexpr uint32_t kPlayerFinishTime = 0x40;  // Timer*

// Timer, size 0xc
constexpr uint32_t kTimerMinutes = 0x4;       // u16
constexpr uint32_t kTimerSeconds = 0x6;       // u8
constexpr uint32_t kTimerMilliseconds = 0x8;  // u16
constexpr uint32_t kTimerActive = 0xA;        // bool

// Racedata (sInstance 809bd728): race scenario at +0x20, its player count at +0x4.
constexpr uint32_t kRacedataRaceScenarioPlayerCount = 0x20 + 0x4;

// 600 frames is 10 s of race: fine enough to bisect, few enough lines to read.
constexpr uint32_t kCheckpointFrames = 600;
// Diagnostic: print every racer's raw state for the first kTraceFrames race frames, to find
// the first frame two runs disagree on. 0 in normal use.
// MKW100_TEST_TRACE_FRAMES=<n> sets it for a run (netplay desync hunting).
const uint32_t kTraceFrames = [] {
    const char* text = std::getenv("MKW100_TEST_TRACE_FRAMES");
    return text ? uint32_t(std::strtoul(text, nullptr, 0)) : 0u;
}();
// Diagnostic: MKW100_TEST_TRACE_EVERY=<n> prints every racer's state every n race frames for the
// whole race (play-tests: a desync's first racer and frame, at n-frame resolution). 0 in normal use.
const uint32_t kTraceEvery = [] {
    const char* text = std::getenv("MKW100_TEST_TRACE_EVERY");
    return text ? uint32_t(std::strtoul(text, nullptr, 0)) : 0u;
}();
// Diagnostic, MKW100_TEST_HOST_DELAY=<microseconds>: sleep this long in every race frame to simulate
// a host too slow for 60 fps, the situation 100 karts will create. At 40000 both hashes matched the
// baseline with and without --lockstep (10.11.2026). 0 in normal use.
const uint32_t kHostDelayMicros = [] {
    const char* v = std::getenv("MKW100_TEST_HOST_DELAY");
    return v ? uint32_t(std::strtoul(v, nullptr, 0)) : 0u;
}();

// VI retrace counter (vi.cpp kViRetraceCountAddr). Without --lockstep guest time is wall-clock
// driven, so a race frame the host produced late spans 2+ retraces: a lag frame, logged and
// counted. Lag does not change this race: with kHostDelayMicros 40000 and no lockstep, 6,015 of
// 6,255 race frames lagged (mostly 3 retraces each) and both hashes matched the baseline
// (M5 Pro, 10.11.2026). The race simulation steps once per frame, not once per retrace. The
// count stays as a check on --lockstep, which must report 0. (An earlier divergence blamed on
// lag was a missing save file: a fresh NAND has no rksys.dat and the boot race goes elsewhere.)
const uint32_t kRetraceCountAddr = MKW_GADDR(80386BE4);
// Luigi Circuit at 150cc finishes in about 2 min; 10 min means the race is stuck. Longer races
// (50 laps take about 25 min) set MKW100_TEST_FRAME_LIMIT.
const uint32_t kFrameLimit = [] {
    const char* v = std::getenv("MKW100_TEST_FRAME_LIMIT");
    const long n = v ? std::atol(v) : 0;
    return n > 0 ? uint32_t(n) : uint32_t(60 * 60 * 10);
}();

constexpr uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr uint64_t kFnvPrime = 0x100000001B3ull;

void Fold(uint64_t& hash, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        hash ^= (value >> shift) & 0xFF;
        hash *= kFnvPrime;
    }
}

// The trace's kart position bits (x, z): Kart::Manager (0x809C18F8) +0x20 karts, then as
// auto_driver.cpp's KartPose. Battles have no completion, so their trace needs where the karts are.
bool OracleKartXZ(uint32_t id, uint32_t& x, uint32_t& z) {
    const auto ram = [](uint32_t a) { return Memory::IsObjectRam(a); };
    const uint32_t manager = Memory::Read32(0x809C18F8);
    const uint32_t karts = ram(manager) ? Memory::Read32(manager + 0x20) : 0;
    const uint32_t kart = ram(karts) ? Memory::Read32(karts + id * 4) : 0;
    const uint32_t pointers = ram(kart) ? Memory::Read32(kart) : 0;
    const uint32_t body = ram(pointers) ? Memory::Read32(pointers + 8) : 0;
    const uint32_t holder = ram(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = ram(holder) ? Memory::Read32(holder + 4) : 0;
    if (!ram(physics)) return false;
    x = Memory::Read32(physics + 0x68);
    z = Memory::Read32(physics + 0x70);
    return true;
}

uint32_t FloatBits(float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

uint64_t g_trajectory = kFnvOffset;
uint32_t g_framesSeen = 0;
uint32_t g_lastRetrace = 0;
uint32_t g_lagFrames = 0;
uint32_t g_raceinfo = 0;
bool g_done = false;
// MKW100_TEST_SERIES=<races>: a series test (a Retro Rewind KO series, rr_ko_modes.cpp). Each
// race is checked and reported as usual; the run then stays for the results pages and the next
// race (--race-auto taps through them) and ends after <races> races, or when the series does.
uint32_t g_seriesRaces = 0;
bool g_seriesWait = false;
MKW_SAVE_STATE(g_trajectory, g_framesSeen, g_lastRetrace, g_lagFrames, g_raceinfo, g_done, g_seriesRaces, g_seriesWait);
// A recorded test race (race_recorder.cpp) goes on until its video has the seconds after the finish.
bool g_exitAfterVideo = false;
void ExitOnceRecorded() {
    if (g_exitAfterVideo && !RaceRecorder::CurrentStatus().recording) RuntimeFlushAndExit(EXIT_SUCCESS);
}
uint32_t SeriesLimit() {
    static const uint32_t limit = [] {
        const char* value = std::getenv("MKW100_TEST_SERIES");
        return value ? uint32_t(std::max(std::atoi(value), 0)) : 0u;
    }();
    return limit;
}

uint32_t PlayerCount() {
    const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
    return racedata ? WideBytes::Read(racedata + kRacedataRaceScenarioPlayerCount) : 0;
}

void Finish(uint32_t raceinfo, uint32_t playerCount) {
    const uint32_t players = Memory::Read32(raceinfo + kRaceinfoPlayers);
    uint64_t result = kFnvOffset;
    Fold(result, playerCount);
    std::printf("[race-oracle] finished at race frame %u, %u racers\n",
                Memory::Read32(raceinfo + kRaceinfoFrames), playerCount);
    for (uint32_t id = 0; id < playerCount; ++id) {
        const uint32_t player = Memory::Read32(players + id * 4);
        const uint32_t position = WideBytes::Read(player + kPlayerPosition);
        const uint32_t timer = Memory::Read32(player + kPlayerFinishTime);
        const bool timed = timer && Memory::Read8(timer + kTimerActive);
        const uint32_t minutes = timed ? Memory::Read16(timer + kTimerMinutes) : 0;
        const uint32_t seconds = timed ? Memory::Read8(timer + kTimerSeconds) : 0;
        const uint32_t milliseconds = timed ? Memory::Read16(timer + kTimerMilliseconds) : 0;
        Fold(result, id);
        Fold(result, position);
        Fold(result, timed ? (minutes * 60000 + seconds * 1000 + milliseconds) : 0xFFFFFFFFu);
        if (timed) {
            std::printf("[race-oracle] racer %2u place %2u time %u:%02u.%03u\n", id, position, minutes, seconds,
                        milliseconds);
        } else {
            std::printf("[race-oracle] racer %2u place %2u time none\n", id, position);
        }
    }
    if (Teams::Active()) {
        std::vector<std::pair<uint32_t, uint32_t>> points;
        for (uint32_t id = 0; id < playerCount; ++id) {
            const uint32_t position = WideBytes::Read(Memory::Read32(players + id * 4) + kPlayerPosition);
            points.emplace_back(id, LocalVs::PointsFor(position, playerCount));
        }
        Teams::Log("race", points);
    }
    std::printf("[race-oracle] lag frames %u of %u\n", g_lagFrames, g_framesSeen);
    std::printf("[race-oracle] result %016llx trajectory %016llx\n", static_cast<unsigned long long>(result),
                static_cast<unsigned long long>(g_trajectory));
    std::fflush(stdout);
    std::fflush(stderr);
    Netplay::LetPeersFinish();  // a netplay host: its relay exits with it
    if (Netplay::MenuRace()) {
        // A race of netplay's in-game room: the results pages, then back to the room.
        std::printf("[race-oracle] netplay room race done; the game goes on\n");
        std::fflush(stdout);
        return;
    }
    if (SeriesLimit() != 0) {
        ++g_seriesRaces;
        std::printf("[race-oracle] series race %u done\n", g_seriesRaces);
        std::fflush(stdout);
        if (g_seriesRaces >= SeriesLimit()) RuntimeFlushAndExit(EXIT_SUCCESS);
        g_seriesWait = true;
        return;
    }
    // MKW100_TEST_RESULTS=<seconds>: keep running past the finish so the results and standings
    // pages are exercised too (the scripted driver taps A through them); a crash there fails the
    // case. Then exit as usual.
    if (const char* stay = std::getenv("MKW100_TEST_RESULTS"); stay && std::atoi(stay) > 0) {
        const int seconds = std::atoi(stay);
        std::printf("[race-oracle] staying %d s for the results pages\n", seconds);
        std::fflush(stdout);
        std::thread([seconds] {
            std::this_thread::sleep_for(std::chrono::seconds(seconds));
            std::printf("[race-oracle] results pages survived %d s\n", seconds);
            RuntimeFlushAndExit(EXIT_SUCCESS);
        }).detach();
        return;
    }
    if (RaceRecorder::CurrentStatus().recording) {
        g_exitAfterVideo = true;
        return;
    }
    // Skips teardown of the audio and GX worker threads, which the oracle does not need.
    RuntimeFlushAndExit(EXIT_SUCCESS);
}

} // namespace

uint64_t RaceOracle::Trajectory() {
    return g_trajectory;
}

void RaceOracle::Reset() {
    g_done = false;
    g_framesSeen = 0;
    g_lagFrames = 0;
    g_lastRetrace = 0;
    g_raceinfo = 0;
    g_trajectory = kFnvOffset;
    g_seriesWait = false;
}

namespace {
// every racer asks for the same course length during the race update
struct CourseLength {
    uint32_t checkpoints = 0;
    double distance = 0;
};
struct RaceUpdate {
    CourseLength length;
    uint32_t raceinfo = 0;
    bool looked = false;  // LookAtSectors ran
    uint32_t karts = 0;
    uint32_t playerCount = 0;
    uint32_t checkpoints = 0;
    uint32_t checkpointCount = 0;
    bool checkDirection = false;

    void PrepareSectors() {
        const uint32_t course = Memory::Read32(0x809BD6E8);
        const uint32_t manager = Memory::Read32(0x809C18F8);
        if (!course || !manager) return;
        const uint32_t paths = Memory::Read32(course + 0x1C);
        const uint32_t points = Memory::Read32(course + 0x20);
        const uint32_t stage = Memory::Read32(course + 0x3C);
        if (!paths || !Memory::Read16(paths + 4) || !points || !stage || !Memory::Read16(stage + 4)) return;
        const uint32_t stageInfo = Memory::Read32(Memory::Read32(stage));
        checkDirection = Memory::Read8(Memory::Read32(stageInfo)) != 0;
        checkpoints = Memory::Read32(points);
        checkpointCount = Memory::Read16(points + 4);
        playerCount = PlayerCount();
        karts = Memory::Read32(manager + 0x20);
    }
};
thread_local RaceUpdate* currentUpdate = nullptr;

// Guest memory is mapped twice (guest_flat_memory.h). This loop reads the one that the game's own code reads: for a processor the other
// one's are different pages, and with this many racers it has to look nearly each of them up again.
float RaceinfoFloat(uint32_t address) { return std::bit_cast<float>(MemoryInline::FlatRead32(address)); }

// What UpdateInSector read for each racer in the last step. The karts' threads wrote it last, so each racer waited for it to come
// over from another core. Only a hint, to ask for it early.
struct SectorAhead { uint32_t player, kart, pointers, state, body, holder, physics; };
std::vector<SectorAhead> g_sectorsAhead;
constexpr uint32_t kSectorsAhead = 12;

void AskSectorAhead(uint32_t id) {
#if defined(__clang__) || defined(__GNUC__)
    if (id + kSectorsAhead >= g_sectorsAhead.size() || !AsksAhead()) return;
    const SectorAhead& ahead = g_sectorsAhead[id + kSectorsAhead];
    for (const uint32_t address : {ahead.player, ahead.player + 0x38, ahead.kart, ahead.pointers + 4, ahead.state + 4, ahead.body + 0x90,
                                   ahead.holder + 4, ahead.holder + 0xA4, ahead.holder + 0xC4, ahead.physics + 0x68})
        __builtin_prefetch(MKW_FLAT_GUEST_BASE + address);
    // Past 255 the racer's number and place are kept elsewhere (guest_abi/wide_bytes.h).
    WideBytes::Ask(ahead.player + 8);
    WideBytes::Ask(ahead.player + kPlayerPosition);
#endif
}

// most karts stay in the same sector. leave transitions, forks and respawns to the game.
bool UpdateInSector(const RaceUpdate& frame, uint32_t player) {
    using namespace MemoryInline;
    const uint32_t id = MKW100_WideLoad(player, 8);
    if (!id || id >= frame.playerCount) return false;
    AskSectorAhead(id);
    const uint32_t flags = FlatRead32(player + kPlayerStateFlags);
    const uint32_t index = FlatRead16(player + 0xA);
    const float factor = RaceinfoFloat(player + 0x14);
    if ((flags & 3) != 1 || index >= frame.checkpointCount || !(factor >= 0)) return false;
    const uint32_t cp = FlatRead32(frame.checkpoints + 4 * index);
    if (!cp || FlatRead16(cp + 4) != 1) return false;
    const uint32_t next = FlatRead32(cp + 0x38);
    if (!next) return false;

    const uint32_t kart = FlatRead32(frame.karts + 4 * id);
    if (!kart) return false;
    const uint32_t pointers = FlatRead32(kart);
    const uint32_t state = FlatRead32(pointers + 4);
    if (FlatRead32(state + 4) & 0x10) return false;
    const uint32_t body = FlatRead32(pointers + 8);
    const uint32_t holder = FlatRead32(body + 0x90);
    const uint32_t physics = FlatRead32(holder + 4);
    g_sectorsAhead[id] = {player, kart, pointers, state, body, holder, physics};
    const float x = RaceinfoFloat(physics + 0x68);
    const float z = RaceinfoFloat(physics + 0x70);

    // the two side tests and distance ratio from 80510d7c, before any search scratch is needed
    const uint32_t start = FlatRead32(cp);
    const uint32_t end = FlatRead32(next);
    const float dx = x - RaceinfoFloat(start + 8);
    const float dz = z - RaceinfoFloat(start + 0xC);
    const float nx = x - RaceinfoFloat(end);
    const float nz = z - RaceinfoFloat(end + 4);
    if (RaceinfoFloat(cp + 0x3C) * nz < RaceinfoFloat(cp + 0x40) * nx ||
        RaceinfoFloat(cp + 0x48) * dx < RaceinfoFloat(cp + 0x44) * dz) return false;
    const float dirX = RaceinfoFloat(cp + 0x10);
    const float dirZ = RaceinfoFloat(cp + 0x14);
    const float from = dirX * dx + dirZ * dz;
    const float to = RaceinfoFloat(next + 0x10) * nx + RaceinfoFloat(next + 0x14) * nz;
    const float ratio = from / (from - to);
    if (!(ratio > 0 && ratio < 1)) return false;

    if (MKW100_WideLoad(player, kPlayerPosition) == 1)
        FlatWrite32(player + 0x30, FlatRead32(player + 0x30) + 1);
    FlatWrite32(player + 0x2C, FlatRead32(player + 0x2C) + 1);
    const float lap = static_cast<int16_t>(FlatRead16(player + kPlayerLap));
    const float progress = std::min(lap + (RaceinfoFloat(player + 0x18) + factor * ratio), lap + 0.99999f);
    FlatWriteFloat32Native(player + kPlayerCompletion, progress);
    if (progress > RaceinfoFloat(player + 0x10)) FlatWriteFloat32Native(player + 0x10, progress);
    if (frame.checkDirection) {
        const float fx = RaceinfoFloat(holder + 0xA4);
        const float fz = RaceinfoFloat(holder + 0xC4);
        if (fx != 0 || fz != 0) {
            const bool wrongWay = dirX * fx + dirZ * fz <= -0.5f * std::sqrt(fx * fx + fz * fz);
            const uint32_t updated = wrongWay ? flags | 4u : flags & ~4u;
            if (updated != flags) FlatWrite32(player + kPlayerStateFlags, updated);
        }
    }
    return true;
}
}

namespace {
// UpdateInSector writes nothing but its own racer, so the karts' threads do it for all racers before the first one's turn. The others
// (a new sector, a fork, a respawn) then follow one by one, as in the game. Only a finish looks at the other racers: the second to
// last one's ends the race, and the last racer's time is estimated from how far it has come. SectorsAhead_TakeBack is for that.
enum class SectorTurn : uint8_t { Game, Done, Open };  // the game's own update, done ahead, or still to do (taken back)
struct SectorBefore {
    uint32_t player = 0, best = 0, completion = 0, frames = 0, framesFirst = 0, flags = 0;
};
const RaceUpdate* g_sectorUpdate = nullptr;
std::vector<SectorTurn> g_sectorTurns;  // by racer; empty: nothing was done ahead
std::vector<SectorBefore> g_sectorsBefore;
uint32_t g_sectorTurn = 0;  // whose turn it is

void LookAtSectors(CpuContext* ctx, RaceUpdate& frame) {
    frame.looked = true;
    if (g_sectorsAhead.size() != frame.playerCount) g_sectorsAhead.assign(frame.playerCount, {});
    if (!KartWorkers::SharesWalks()) return g_sectorTurns.clear();
    g_sectorTurns.assign(frame.playerCount, SectorTurn::Game);
    g_sectorsBefore.resize(frame.playerCount);
    g_sectorUpdate = &frame;
    if (!KartWorkers::ForEachIndex(ctx, frame.playerCount, [](CpuContext*, uint32_t i) {
            using MemoryInline::FlatRead32;
            const uint32_t player = FlatRead32(FlatRead32(g_sectorUpdate->raceinfo + kRaceinfoPlayers) + 4 * i);
            if (MKW100_WideLoad(player, 8) != i) return;
            g_sectorsBefore[i] = {player, FlatRead32(player + 0x10), FlatRead32(player + kPlayerCompletion), FlatRead32(player + 0x2C),
                                  FlatRead32(player + 0x30), FlatRead32(player + kPlayerStateFlags)};
            if (UpdateInSector(*g_sectorUpdate, player)) g_sectorTurns[i] = SectorTurn::Done;
        }, 64)) g_sectorTurns.clear();
}
}  // namespace

// The racers whose turn is still to come, as they were before it.
void SectorsAhead_TakeBack() {
    if (!currentUpdate || !currentUpdate->looked) return;
    for (size_t i = size_t(g_sectorTurn) + 1; i < g_sectorTurns.size(); ++i) {
        if (g_sectorTurns[i] != SectorTurn::Done) continue;
        const SectorBefore& before = g_sectorsBefore[i];
        Memory::Write32(before.player + 0x10, before.best);
        Memory::Write32(before.player + kPlayerCompletion, before.completion);
        Memory::Write32(before.player + 0x2C, before.frames);
        Memory::Write32(before.player + 0x30, before.framesFirst);
        Memory::Write32(before.player + kPlayerStateFlags, before.flags);
        g_sectorTurns[i] = SectorTurn::Open;
    }
}

extern "C" void RaceinfoPlayer_Update_80535304(CpuContext* ctx) {
    if (currentUpdate && currentUpdate->karts) {
        const uint32_t player = ctx->gpr[3], id = WideBytes::Read(player + 8);
        if (!currentUpdate->looked) LookAtSectors(ctx, *currentUpdate);
        g_sectorTurn = id;
        const SectorTurn turn = id < g_sectorTurns.size() ? g_sectorTurns[id] : SectorTurn::Open;
        if (turn == SectorTurn::Done || (turn == SectorTurn::Open && UpdateInSector(*currentUpdate, player))) return;
    }
    MKW_GUEST_NEXT(80535304)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80535304, RaceinfoPlayer_Update_80535304, "RaceinfoPlayer_Update_80535304");

bool LapLength_Known(CpuContext* ctx);  // lap_length.cpp: inside AI::Manager::Update
void LapLength_Answered(CpuContext* ctx, uint32_t section);

extern "C" void CourseLength_80512370(CpuContext* ctx) {
    auto* cache = currentUpdate ? &currentUpdate->length : nullptr;
    const uint32_t checkpoints = ctx->gpr[3];
    if (cache && checkpoints && cache->checkpoints == checkpoints) {
        ctx->fpr[1].d = cache->distance;
        return;
    }
    if (!LapLength_Known(ctx)) {
        MKW_GUEST_NEXT(80512370)(ctx);
        LapLength_Answered(ctx, checkpoints);
    }
    if (cache) *cache = {checkpoints, ctx->fpr[1].d};
}
REGISTER_NATIVE_WRAPPER_AS(0x80512370, CourseLength_80512370, "CourseLength_80512370");

// Raceinfo::Update
extern "C" void Raceinfo_Update_805331b4(CpuContext* ctx) {
    const uint32_t raceinfo = ctx->gpr[3];
    // Tests: MKW100_TEST_LOAD_ONLY ends the run at the race scene's first update, to see whether a field loads on a course, and
    // with how much memory ([race-heap] arena).
    static const bool loadOnly = std::getenv("MKW100_TEST_LOAD_ONLY") != nullptr;
    if (loadOnly) {
        std::printf("[race-oracle] loaded, %u racers\n", PlayerCount());
        std::fflush(stdout);
        RuntimeFlushAndExit(EXIT_SUCCESS);
    }
    static const bool fastSectors = std::getenv("MKW100_TEST_PLAIN_RACEINFO") == nullptr;
    RaceUpdate frame;
    frame.raceinfo = raceinfo;
    const bool large = LocalVs::LargeField();
    if (large) Audio_HLE_PollDeferred();
    currentUpdate = large ? &frame : nullptr;
    if (currentUpdate && fastSectors && Memory::Read32(raceinfo + kRaceinfoStage) == kStageRace)
        frame.PrepareSectors();
    MKW_GUEST_NEXT(805331B4)(ctx);
    currentUpdate = nullptr;
    // Tests: MKW100_TEST_HEARTBEAT=<n> logs the race stage and frame every n updates (to stderr,
    // flushed), so a stuck headless race shows where it stopped.
    static const uint32_t heartbeat = [] {
        const char* v = std::getenv("MKW100_TEST_HEARTBEAT");
        return v ? uint32_t(std::atol(v)) : 0u;
    }();
    if (heartbeat != 0) {
        static std::atomic<uint32_t> updates{0};
        // Once updates stop for 5 s, sample what the game thread runs: the active translation, its
        // LR and the first saved LRs of the guest stack's back chain.
        static const bool watchdog = [ctx] {
            std::thread([ctx] {
                uint32_t last = 0;
                int quiet = 0;
                for (;;) {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    const uint32_t now = updates.load();
                    quiet = now == last ? quiet + 1 : 0;
                    last = now;
                    if (quiet != 5) continue;
                    for (int s = 0; s < 12; ++s) {
                        uint32_t sp = ctx->gpr[1];
                        std::fprintf(stderr, "[race-oracle] stalled at update %u: active 0x%08X lr 0x%08X chain", now,
                                     RecompMod::CurrentTranslatedExecutionAddress(), ctx->lr);
                        for (int f = 0; f < 6 && sp >= 0x80000000u && sp < 0x81800000u; ++f) {
                            sp = Memory::Read32(sp);
                            if (sp < 0x80000000u || sp >= 0x81800000u) break;
                            std::fprintf(stderr, " 0x%08X", Memory::Read32(sp + 4));
                        }
                        std::fprintf(stderr, "\n");
                        std::fflush(stderr);
                        std::this_thread::sleep_for(std::chrono::milliseconds(150));
                    }
                }
            }).detach();
            return true;
        }();
        (void)watchdog;
        if (++updates % heartbeat == 0) {
            std::fprintf(stderr, "[race-oracle] heartbeat: update %u stage %u race frame %u\n", updates.load(),
                         Memory::Read32(raceinfo + kRaceinfoStage), Memory::Read32(raceinfo + kRaceinfoFrames));
            std::fflush(stderr);
        }
    }
    // How many race scene updates came before the countdown (stage 0: the course's intro). Course
    // objects already run then, so every game of a netplay race needs the same count (watcher desync
    // hunting: a watcher's live view section against the racers' VS one).
    {
        static uint32_t introScene = 0, introUpdates = 0;
        static bool introLogged = false;
        MKW_SAVE_STATE_OWN(introScene, introUpdates, introLogged);
        const uint32_t introStage = Memory::Read32(raceinfo + kRaceinfoStage);
        if (raceinfo != introScene || (introLogged && introStage == 0)) {
            introScene = raceinfo;
            introUpdates = 0;
            introLogged = false;
        }
        if (introStage == 0) {
            ++introUpdates;
        } else if (!introLogged) {
            introLogged = true;
            RT_LOGF("race-oracle", "intro: %u race scene updates before the countdown (now stage %u, race frame %u)\n", introUpdates,
                    introStage, Memory::Read32(raceinfo + kRaceinfoFrames));
        }
    }
    // How long the countdown's 240 steps took: a second each 60, whatever the number of racers and pictures.
    {
        using Clock = std::chrono::steady_clock;
        static uint32_t race = 0, last = 0;
        static Clock::time_point marks[5], before;
        static double longest = 0.0;
        MKW_SAVE_STATE_OWN(race, last);
        const uint32_t frame = Memory::Read32(raceinfo + kRaceinfoFrames);
        const auto now = Clock::now();
        const auto seconds = [](Clock::time_point from, Clock::time_point to) { return std::chrono::duration<double>(to - from).count(); };
        if (raceinfo != race || frame < last) race = 0;
        if (Memory::Read32(raceinfo + kRaceinfoStage) == 1 && race == 0 && frame <= 1) {
            race = raceinfo;
            marks[0] = before = now;
            longest = 0.0;
        } else if (race != 0 && frame != last && frame <= 240) {
            longest = std::max(longest, seconds(before, now));
            before = now;
            if (frame % 60 == 0) marks[frame / 60] = now;
            if (frame == 240)
                RT_LOGF("race-oracle", "countdown: %.2f s to GO, its seconds took %.2f, %.2f, %.2f and %.2f; longest step %.0f ms\n",
                        seconds(marks[0], now), seconds(marks[0], marks[1]), seconds(marks[1], marks[2]), seconds(marks[2], marks[3]),
                        seconds(marks[3], now), longest * 1000.0);
        }
        last = frame;
    }
    Netplay::TestWatchFast(ctx, Memory::Read32(raceinfo + kRaceinfoFrames));
    LocalVs::TestItems(ctx, raceinfo);
    ItemFever::RaceFrame(ctx, raceinfo);
    RrItemFever::TestGiveItem(ctx, raceinfo);
    ThunderCloud::RaceFrame(ctx, raceinfo);
    StartRoute::RaceFrame(ctx, raceinfo);  // the road grid from 13 racers on, any past 255
    CpuWay::RaceFrame(ctx, raceinfo);  // past 255 racers only
    StarTrace::RaceFrame(ctx, raceinfo);   // tests (MKW100_TEST_STAR_TRACE)
    StartCheck::RaceFrame(raceinfo);  // past 12 racers: start respawns logged
    PositionTrace::RaceFrame(raceinfo);  // tests (MKW100_TEST_POSITIONS)
    FinishOrder::RaceFrame(raceinfo);  // past 255 racers: same-frame finishers by time
    WriteWatch::RaceFrame(raceinfo);  // MKW100_WATCH_WRITE only
    if (Memory::Read32(raceinfo + kRaceinfoFrames) % 30 == 0) RaceHeap_Check("race frame");  // MKW100_HEAP_CHECK only
    Knockout::RaceFrame(ctx, raceinfo);  // chaos option
    TvCamera::RaceFrame(raceinfo);
    TvSound::RaceFrame();
    RaceDisplay::RaceFrame(raceinfo);  // whose view it is, after the camera chose
    LocalVs::PollFinishNow(ctx);
    LocalVs::AdaptiveFramerate(ctx);
    RaceRecorder::RaceStep(raceinfo);
    RaceMoments::RaceFrame(raceinfo);
    SaveState::RaceFrame(raceinfo);
    ExitOnceRecorded();
    if (g_done && g_seriesWait && Memory::Read32(raceinfo + kRaceinfoStage) < kStageRace) {
        // The series' next race: check it like the first.
        g_seriesWait = false;
        g_done = false;
        g_framesSeen = 0;
        g_lagFrames = 0;
        g_raceinfo = 0;
        g_trajectory = kFnvOffset;
    }
    // MKW100_TEST_MENU_AUTO (auto_driver.cpp): races started from the menus are checked too.
    if (!(BootRace::Scripted() || AutoDriver::MenuAuto()) || g_done) {
        return;
    }
    // Boot and loading keep wall-clock retraces (they wait on retraces before any frame is
    // presented); lockstep takes over from the race scene's first update, before the countdown.
    if (BootRace::Lockstep()) {
        VI_HLE_EnableLockstep();
    }
    const uint32_t stage = Memory::Read32(raceinfo + kRaceinfoStage);
    // A second race, or this one rewinding, means the finish was never observed: with lag the
    // game was seen to leave the race scene and start another without Update reporting stage 4.
    if (g_framesSeen > 0 && (raceinfo != g_raceinfo || stage < kStageRace) && !Netplay::MenuRace()) {
        g_done = true;
        std::printf("[race-oracle] FAIL: race restarted at race frame %u without a finish, lag %u\n",
                    g_framesSeen, g_lagFrames);
        RuntimeFlushAndExit(2);
    }
    if (stage < kStageRace) {
        return;
    }
    g_raceinfo = raceinfo;
    if (g_framesSeen == 0) RaceHeap_LogUse(ctx, "race start");
    // MKW100_TEST_PERF=<frames>: the performance run ends there; any number up to 120: after 1200.
    static const uint32_t performanceFrames = [] {
        const char* v = std::getenv("MKW100_TEST_PERF");
        const int n = v ? std::atoi(v) : 0;
        return v == nullptr ? 0u : n > 120 ? uint32_t(n) : 1200u;
    }();
    static const auto performanceStart = std::chrono::steady_clock::now();
    const uint32_t retrace = Memory::Read32(kRetraceCountAddr);
    if (g_framesSeen > 0 && retrace - g_lastRetrace != 1) {
        ++g_lagFrames;
        std::printf("[race-oracle] lag at race frame %u stage %u: %u retraces\n", g_framesSeen, stage,
                    retrace - g_lastRetrace);
    }
    g_lastRetrace = retrace;
    const uint32_t playerCount = PlayerCount();
    const uint32_t players = Memory::Read32(raceinfo + kRaceinfoPlayers);
    // With MKW100_TEST_TRACE_EVERY: every racer every frame for 2 s after any racer finishes (the
    // play-test desyncs began at a human's finish).
    static uint32_t traceUntil = 0;
    static std::vector<uint32_t> lastFlags;
    MKW_SAVE_STATE_OWN(traceUntil, lastFlags);
    if (g_framesSeen == 0) {
        traceUntil = 0;
        lastFlags.assign(playerCount, 0);
    }
    if (lastFlags.size() < playerCount) lastFlags.resize(playerCount, 0);
    for (uint32_t id = 0; id < playerCount; ++id) {
        const uint32_t player = Memory::Read32(players + id * 4);
        Fold(g_trajectory, WideBytes::Read(player + kPlayerPosition));
        Fold(g_trajectory, Memory::Read16(player + kPlayerLap));
        Fold(g_trajectory, FloatBits(Memory::ReadFloat32(player + kPlayerCompletion)));
        Fold(g_trajectory, Memory::Read32(player + kPlayerStateFlags));
        const uint32_t flags = Memory::Read32(player + kPlayerStateFlags);
        if (kTraceEvery != 0 && (flags & 2) && !(lastFlags[id] & 2)) traceUntil = g_framesSeen + 120;
        lastFlags[id] = flags;
        if (g_framesSeen < kTraceFrames || (kTraceEvery != 0 && (g_framesSeen % kTraceEvery == 0 || g_framesSeen < traceUntil))) {
            uint32_t kx = 0, kz = 0;
            OracleKartXZ(id, kx, kz);
            std::printf("[race-trace] f%u r%u pos %u lap %u comp %08x flags %08x score %u xz %08x %08x\n", g_framesSeen, id,
                        WideBytes::Read(player + kPlayerPosition), Memory::Read16(player + kPlayerLap),
                        FloatBits(Memory::ReadFloat32(player + kPlayerCompletion)),
                        Memory::Read32(player + kPlayerStateFlags),
                        unsigned(Memory::Read16(player + 0x22)), kx, kz);  // RaceinfoPlayer battle score (coins)
        }
    }
    if (g_framesSeen < kTraceFrames) {
        std::printf("[race-trace] f%u raceFrames %u stage %u\n", g_framesSeen,
                    Memory::Read32(raceinfo + kRaceinfoFrames), stage);
    }
    ++g_framesSeen;
    SaveState::TestFrame(g_framesSeen, g_trajectory);  // tests (MKW100_TEST_SAVE_STATE)
    static std::chrono::steady_clock::time_point sampleStart;
    if (performanceFrames != 0 && g_framesSeen == 120) {
        TestProfiler_Start();
        sampleStart = std::chrono::steady_clock::now();
    }
    if (performanceFrames != 0 && g_framesSeen == performanceFrames) {
        const auto end = std::chrono::steady_clock::now();
        const double seconds = std::chrono::duration<double>(end - performanceStart).count();
        const auto nanos = [](auto time) {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
        };
        std::printf("[race-perf] racers=%u sampled_ticks=%u start_ns=%lld end_ns=%lld\n",
                    playerCount, g_framesSeen - 120, nanos(sampleStart), nanos(end));
        TestProfiler_Dump();
        std::printf("[race-perf] frames=%u seconds=%.3f simulation_hz=%.2f trajectory=%016llx\n",
            g_framesSeen,seconds,g_framesSeen/seconds,static_cast<unsigned long long>(g_trajectory));
        RuntimeFlushAndExit(0);
    }
    if (kHostDelayMicros != 0) {
        std::this_thread::sleep_for(std::chrono::microseconds(kHostDelayMicros));
    }
    if (g_framesSeen % kCheckpointFrames == 0) {
        uint32_t finished = 0;  // a stalled race shows whether racers stop finishing or the race does not end
        for (uint32_t id = 0; id < playerCount; ++id) {
            finished += (Memory::Read32(Memory::Read32(players + id * 4) + kPlayerStateFlags) & 0x2) != 0;
        }
        std::printf("[race-oracle] frame %u trajectory %016llx lag %u finished %u/%u\n", g_framesSeen,
                    static_cast<unsigned long long>(g_trajectory), g_lagFrames, finished, playerCount);
        std::fflush(stdout);
    }
    if (stage >= kStageFinished) {
        g_done = true;
        RaceHeap_LogUse(ctx, "race end");
        Finish(raceinfo, playerCount);
    }
    if (g_framesSeen >= kFrameLimit && !Netplay::MenuRace()) {  // the room's races end at 5:00 anyway
        g_done = true;
        std::printf("[race-oracle] FAIL: no finish after %u frames, stage %u\n", g_framesSeen, stage);
        for (uint32_t id = 0, shown = 0; id < playerCount && shown < 64; ++id) {  // who is still racing
            const uint32_t player = Memory::Read32(players + id * 4);
            if ((Memory::Read32(player + kPlayerStateFlags) & 0x2) != 0) continue;
            ++shown;
            std::printf("[race-oracle] unfinished racer %u pos %u lap %u comp %.3f flags %08x\n", id,
                        WideBytes::Read(player + kPlayerPosition), Memory::Read16(player + kPlayerLap),
                        Memory::ReadFloat32(player + kPlayerCompletion), Memory::Read32(player + kPlayerStateFlags));
        }
        std::fflush(stdout);
        RuntimeFlushAndExit(2);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805331B4, Raceinfo_Update_805331b4, "Raceinfo_Update_805331b4");

// MKW100_TEST_RESULTS: log every page activation and section change, to see which screens a
// headless race reaches after its finish.
namespace {
bool ResultsTrace() {
    static const bool on = std::getenv("MKW100_TEST_RESULTS") != nullptr;
    return on;
}
} // namespace

// Page::Activate(this). A page that cannot be activated (null, or its vtable or input manager's not
// code) is skipped and the caller logged. (The 120-racer battle crash here was a clobbered r29 from
// the vanilla UpdatePoints' stack array, fixed in local_vs.cpp; this check catches such a page only
// when it is already broken on entry.)
namespace {
// MEM1 plus the Kamek module overlay above it (memory.cpp: 0x81800000, 2 MiB), where Retro Rewind's
// and Item Fever's Code.pul live with their own page classes (Pulsar's character select, page 0x6B,
// has its vtable there; leaving the overlay out blanked that screen, issue #17).
bool GuestCode(uint32_t a) { return a >= 0x80000000 && a < 0x81A00000; }
bool GuestData(uint32_t a) {
    return (a >= 0x80000000 && a < 0x81A00000) || Memory::IsObjectRam(a);
}
// A page Activate can run: its vtable and its input manager's vtable (called at +0x28) are code.
bool ActivatablePage(uint32_t page) {
    if (!GuestData(page) || !GuestCode(Memory::Read32(page))) return false;
    const uint32_t input = Memory::Read32(page + 0x38);
    if (input == 0) return true;
    if (!GuestData(input)) return false;
    const uint32_t vt = Memory::Read32(input);
    return GuestCode(vt) && GuestCode(Memory::Read32(vt + 0x28));
}
} // namespace

extern "C" void RaceOracle_PageActivate_80601aec(CpuContext* ctx) {
    if (!ActivatablePage(ctx->gpr[3])) {
        static uint32_t logged = 0;
        const uint32_t page = ctx->gpr[3];
        if (logged++ < 8) {
            RT_LOGF("pages", "skipped activating a broken page 0x%08X (id 0x%X, input 0x%08X, lr=0x%08X)\n", page,
                    GuestData(page) ? Memory::Read32(page + 4) : 0, GuestData(page) ? Memory::Read32(page + 0x38) : 0,
                    ctx->lr);
        }
        return;
    }
    if (ResultsTrace()) {
        std::printf("[race-oracle] page 0x%02X activated (0x%08X, input 0x%08X, lr 0x%08X)\n",
                    Memory::Read32(ctx->gpr[3] + 4), ctx->gpr[3], Memory::Read32(ctx->gpr[3] + 0x38), ctx->lr);
        std::fflush(stdout);
    } else if (const uint32_t rd = Memory::Read32(0x809BD728); rd != 0 && WideBytes::Read(rd + 0x24) > 12) {
        // Past 12 racers every page change is logged, to place a stuck screen (battle results).
        RT_LOGF("pages", "page 0x%02X activated\n", Memory::Read32(ctx->gpr[3] + 4));
    }
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(80601AEC)(ctx);
    Netplay::WfcPageActivated(ctx, page);  // a room race's results countdown over the last results page
}
REGISTER_NATIVE_WRAPPER_AS(0x80601AEC, RaceOracle_PageActivate_80601aec, "RaceOracle_PageActivate_80601aec");

// SectionMgr::SetNextSection(this, id, animDirection)
extern "C" void RaceOracle_SetNextSection_80635a3c(CpuContext* ctx) {
    RaceRecorder::RaceLeft();
    SaveState::RaceLeft();
    RaceDisplay::RaceLeft();
    ExitOnceRecorded();
    ctx->gpr[4] = BootRace::AfterNotice(ctx, ctx->gpr[4]);  // a first start with --race: the page that makes the save file, then the race
    // Netplay: the online buttons open the in-game room's panel; after a race of the room, back to it.
    if (const uint32_t routed = Netplay::RouteSection(ctx->gpr[4]); routed != ctx->gpr[4]) {
        if (routed == Netplay::kRouteHold) return;
        ctx->gpr[4] = routed;
        MKW_GUEST_NEXT(80635A3C)(ctx);
        return;
    }
    ctx->gpr[4] = Teams::AwardSection(ctx->gpr[4]);  // the ceremony of a teams series
    // Series tests: after a race the next one starts straight away in the boot race's section
    // (same course; the menu scenario carries the series on), not through the menus.
    // Any other section after a race (the series is over: back to the menus) ends the test.
    // Menu series (MKW100_TEST_MENU_AUTO) follow the game's own sections (a Grand Prix's next race
    // goes through 0x19) and end after their races are counted.
    constexpr uint32_t kSectionNextRace = 0x4B;
    if (AutoDriver::MenuAuto()) {
        MKW_GUEST_NEXT(80635A3C)(ctx);
        return;
    }
    if (SeriesLimit() != 0 && g_seriesWait && ctx->gpr[4] != kSectionNextRace && ctx->gpr[4] != BootRace::Section()) {
        std::printf("[race-oracle] series over after %u races (next section 0x%02X)\n", g_seriesRaces, ctx->gpr[4]);
        RuntimeFlushAndExit(EXIT_SUCCESS);
    }
    if (SeriesLimit() != 0 && g_seriesWait && ctx->gpr[4] == kSectionNextRace) {
        // The menu scenario's game type (+0xB54) is 5 here: the fly-over before a race, which has one screen for all
        // (0x8052FC88). The game shows it (section 0x1F) and only then sets the race up, with type 0 and a screen for each
        // player. Straight into the race section with type 5, players 2-4 had no screen and the race crashed.
        // MKW100_TEST_SERIES_INTRO=1 goes the game's way, through the fly-over.
        static const bool intro = std::getenv("MKW100_TEST_SERIES_INTRO") != nullptr;
        const uint32_t next = intro ? 0x1Fu : BootRace::Section();
        const uint32_t racedata = Memory::Read32(0x809BD728);
        if (!intro && racedata != 0) Memory::Write32(racedata + 0xC10 + 0xB54, 0);
        // The fly-over's end picks the race section by the menus' player count, which a race started from the command line never set.
        if (const uint32_t manager = Memory::Read32(0x809C1E38), params = manager ? Memory::Read32(manager + 0x98) : 0; intro && params != 0)
            Memory::Write32(params + 0x124, BootRace::Section() - 0x20 + 1);
        std::printf("[race-oracle] series: next section 0x%02X -> section 0x%02X\n", ctx->gpr[4], next);
        ctx->gpr[4] = next;
    }
    if (ResultsTrace()) std::printf("[race-oracle] next section 0x%02X\n", ctx->gpr[4]);
    MKW_GUEST_NEXT(80635A3C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80635A3C, RaceOracle_SetNextSection_80635a3c, "RaceOracle_SetNextSection_80635a3c");
