// mkw100 racers-1024: the forced finish past 255 racers without nesting.
//
// Once racer 0 (local player 0) finishes a GP or VS race, the race ends for everyone
// (GMDataVS/GMDataGP::CanRaceEnd, vf_0x8, return racer 0's finished bit). Each finish goes through
// Raceinfo::EndPlayerRace (0x80533C6C), which then calls the mode's vf_0x24 (GMData base,
// 0x80533C34) with the number of finished racers and the racer count. While racers are still out,
// vf_0x24 calls vf_0xC (GMData::UpdateLocalPlayer, 0x80535DE8): a loop over all racers that gives
// each one still racing an estimated time (0x805342E8, then RaceinfoPlayer::EndRace 0x805347F4).
// Those finishes go through EndPlayerRace too, so vf_0x24 starts the loop again, one level deeper:
// the game nests one level per racer still out. With 12 racers that is at most 11 levels.
//
// Past 255 racers it is up to a thousand. Each level takes 0xB0 bytes of the 64 KiB guest main
// stack (0x80389180..0x80399180), so beyond about 330 levels the stack runs over the DOL's .sdata2,
// .sbss, .sdata and .bss. At 1024 racers with racer 0 finishing near the front the host stack also
// overflows (exception 0xC00000FD); racer 0 finishing 423rd (about 600 levels) still fit the host
// stack but already ran over the guest one.
//
// Here, past 255 racers, a nested vf_0x24 that would start the loop again returns 0 at once. The
// loop one level up is still running and gives the next racer still out its time, in the order the
// nested loops would (both go by racer index and skip finished racers), so the times come out the
// same. Returning 0 instead of the game's 1 keeps EndPlayerRace from setting the race stage (3) at
// that level; as in the game, it is first set when the last racer's finish finds everyone finished.
//
// The game's estimate (0x805342E8) is elapsed time x (laps + 1) / completion, and for a racer not
// yet across the start line 100 minutes x (laps + 2 - completion), offline. Past 255 racers a
// thousand karts start behind the line, so many results showed 99:59.999 (the display's cap), and
// the estimates did not follow the places: a racer could get a slower time than ones placed behind.
// Past 255 racers the forced times are therefore set again once the loop is done: the time of the
// last racer to finish by itself, plus the distance still to go (laps + 1 - completion, the
// completion as it was when the loop started) at the winner's pace per lap; then, in place order,
// each forced time is at least 1 ms more than the one before.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "hle/knockout.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace forced_finish {
uint32_t g_depth = 0;      // vf_0x24 calls running (the outer one runs the loop)
uint32_t g_flattened = 0;  // nested loop starts skipped since the outer call began
MKW_SAVE_STATE(g_depth, g_flattened);

constexpr uint32_t kRaceinfo = 0x809BD730;  // Raceinfo*: RaceinfoPlayer** at +0xC
constexpr uint32_t kPlayers = 0xC;
constexpr uint32_t kCompletion = 0x0C;      // RaceinfoPlayer: f32 race completion (laps, from 1)
constexpr uint32_t kPlace = 0x20;           // wbyte
constexpr uint32_t kFlags = 0x38;           // bit 1: finished
constexpr uint32_t kFinishTimer = 0x40;     // Timer*: minutes u16 +4, seconds u8 +6, ms u16 +8, valid +0xA
constexpr uint32_t kMaxMs = 99u * 60000u + 59u * 1000u + 998u;
constexpr uint32_t kRacedata = 0x809BD728;  // race scenario at +0x20, its settings at +0xB48
constexpr uint32_t kLapCount = 0x20 + 0xB48 + 0x25;  // u8, what race_laps.cpp sets

bool Ram(uint32_t a) { return Memory::IsObjectRam(a); }

uint32_t PlayerAt(uint32_t players, uint32_t id) { return Memory::Read32(players + 4 * id); }
bool Finished(uint32_t p) { return (Memory::Read32(p + kFlags) & 2) != 0; }
uint32_t TimeMs(uint32_t p) {
    const uint32_t t = Memory::Read32(p + kFinishTimer);
    if (!Ram(t) || !Memory::Read8(t + 0xA)) return 0;
    return Memory::Read16(t + 4) * 60000u + Memory::Read8(t + 6) * 1000u + Memory::Read16(t + 8);
}
void SetTimeMs(uint32_t p, uint32_t ms) {
    const uint32_t t = Memory::Read32(p + kFinishTimer);
    if (!Ram(t)) return;
    ms = std::min(ms, kMaxMs);
    Memory::Write16(t + 4, uint16_t(ms / 60000));
    Memory::Write8(t + 6, uint8_t(ms / 1000 % 60));
    Memory::Write16(t + 8, uint16_t(ms % 1000));
    Memory::Write8(t + 0xA, 1);
}

// Before the loop: the racers still out and their completion.
std::vector<std::pair<uint32_t, float>> StillOut(uint32_t racers) {
    std::vector<std::pair<uint32_t, float>> out;
    const uint32_t info = Memory::Read32(kRaceinfo);
    const uint32_t players = Ram(info) ? Memory::Read32(info + kPlayers) : 0;
    if (!Ram(players)) return out;
    for (uint32_t id = 0; id < racers; ++id) {
        const uint32_t p = PlayerAt(players, id);
        if (Ram(p) && !Finished(p)) out.emplace_back(id, Memory::ReadFloat32(p + kCompletion));
    }
    return out;
}

void Retime(uint32_t racers, const std::vector<std::pair<uint32_t, float>>& before) {
    const uint32_t info = Memory::Read32(kRaceinfo);
    const uint32_t players = Ram(info) ? Memory::Read32(info + kPlayers) : 0;
    if (!Ram(players) || before.empty()) return;
    std::vector<bool> forced(racers, false);
    for (const auto& [id, completion] : before) forced[id] = true;
    // Racers that finished by themselves (not those a knockout sent out): the last finish time and the winner's time.
    uint32_t last = 0, best = 0;
    for (uint32_t id = 0; id < racers; ++id) {
        const uint32_t p = PlayerAt(players, id);
        if (!Ram(p) || forced[id] || !Finished(p) || Knockout::Out(id)) continue;
        const uint32_t ms = TimeMs(p);
        if (ms == 0) continue;
        last = std::max(last, ms);
        best = best == 0 ? ms : std::min(best, ms);
    }
    if (last == 0) return;
    // The race's own lap count: finishers keep driving, so their completion overstates it (a 1-lap
    // race read as 2 laps, which doubled the distance left and gave the racer just behind the last
    // finisher half a minute more).
    const uint32_t racedata = Memory::Read32(kRacedata);
    const float lapCount = float(std::max<uint32_t>(1, Ram(racedata) ? Memory::Read8(racedata + kLapCount) : 3));
    const double pace = double(best) / lapCount;  // ms per lap
    struct Entry { uint32_t place, id, ms; };
    std::vector<Entry> entries;
    for (const auto& [id, completion] : before) {
        const uint32_t p = PlayerAt(players, id);
        if (!Ram(p) || !Finished(p)) continue;
        const double toGo = std::clamp(double(lapCount) + 1.0 - double(completion), 0.0, double(lapCount) + 1.0);
        entries.push_back({WideBytes::Read(p + kPlace), id, last + uint32_t(std::lround(toGo * pace))});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.place < b.place; });
    uint32_t previous = last;
    for (Entry& e : entries) {
        e.ms = std::max(e.ms, previous + 1);
        previous = e.ms;
        SetTimeMs(PlayerAt(players, e.id), e.ms);
    }
    if (!entries.empty())
        RT_LOGF("forced-finish", "%zu forced times from %u:%02u.%03u to %u:%02u.%03u (pace %.0f ms a lap)\n",
                entries.size(), last / 60000, last / 1000 % 60, last % 1000, previous / 60000, previous / 1000 % 60,
                previous % 1000, pace);
}
}  // namespace forced_finish

// --race-end-after-first (local_vs.cpp): the same times when `finish` ends the race for all who are still out.
void ForcedFinish_WithTimes(uint32_t racers, void (*finish)(CpuContext*), CpuContext* ctx) {
    const auto before = forced_finish::StillOut(racers);
    finish(ctx);
    forced_finish::Retime(racers, before);
}

// Past 255 racers several karts cross the line in the same frame. The game gives them places in the
// order it updates them but times them within the frame; its next ranking (race_positions.cpp) puts
// them in order of time. The race's last frame may have no next ranking, so the racers that finished
// in a frame get their places by time at its end (Raceinfo::Update, race_oracle.cpp).
namespace FinishOrder {
namespace {
constexpr uint32_t kRacedataPlayers = 0x20 + 0x4;  // Racedata: race scenario's player count (wbyte)
constexpr uint32_t kRanking = 0x18;               // Raceinfo: u8* racer by place - 1 (wbyte)
std::vector<bool> g_seen;
uint32_t g_raceinfo = 0;
MKW_SAVE_STATE(g_seen, g_raceinfo);
}  // namespace

void RaceFrame(uint32_t raceinfo) {
    namespace ff = forced_finish;
    const uint32_t racedata = Memory::Read32(ff::kRacedata);
    const uint32_t racers = ff::Ram(racedata) ? WideBytes::Read(racedata + kRacedataPlayers) : 0;
    if (racers <= 255 || !ff::Ram(raceinfo)) return;
    const uint32_t players = Memory::Read32(raceinfo + ff::kPlayers);
    const uint32_t ranking = Memory::Read32(raceinfo + kRanking);
    if (!ff::Ram(players) || !ff::Ram(ranking)) return;
    if (g_raceinfo != raceinfo || g_seen.size() != racers) {
        g_raceinfo = raceinfo;
        g_seen.assign(racers, false);
    }
    struct Finisher { uint32_t id, place, ms; };
    std::vector<Finisher> now;
    uint32_t finished = 0;
    for (uint32_t id = 0; id < racers; ++id) {
        const uint32_t p = ff::PlayerAt(players, id);
        if (!ff::Ram(p) || !ff::Finished(p)) continue;
        ++finished;
        if (g_seen[id]) continue;
        g_seen[id] = true;
        if (Knockout::Out(id)) continue;  // its place is set
        now.push_back({id, WideBytes::Read(p + ff::kPlace), ff::TimeMs(p)});
    }
    if (finished == 0) std::fill(g_seen.begin(), g_seen.end(), false);  // a new race in the same Raceinfo
    if (now.size() < 2) return;
    std::vector<uint32_t> places;
    for (const Finisher& f : now) places.push_back(f.place);
    std::sort(places.begin(), places.end());
    std::stable_sort(now.begin(), now.end(), [](const Finisher& a, const Finisher& b) {
        return a.ms != b.ms ? a.ms < b.ms : a.place < b.place;
    });
    uint32_t moved = 0;
    for (size_t i = 0; i < now.size(); ++i) {
        if (now[i].place == places[i] || places[i] == 0 || places[i] > racers) continue;
        WideBytes::Write(ff::PlayerAt(players, now[i].id) + ff::kPlace, places[i]);
        WideBytes::Write(ranking + places[i] - 1, now[i].id);
        ++moved;
    }
    static uint32_t logged = 0;
    if (moved != 0 && logged < 5) {
        ++logged;
        RT_LOGF("finish-order", "%zu racers finished in one frame: %u places given again by time\n", now.size(), moved);
    }
}
}  // namespace FinishOrder

extern "C" void GMData_EndRaceIfAllOut_80533c34(CpuContext* ctx) {
    namespace ff = forced_finish;
    if (!WideBytes::Enabled()) {
        MKW_GUEST_NEXT(80533C34)(ctx);
        return;
    }
    const uint32_t finished = ctx->gpr[4];
    const uint32_t racers = ctx->gpr[5];
    if (ff::g_depth > 0 && finished < racers) {
        ++ff::g_flattened;
        ctx->gpr[3] = 0;
        return;
    }
    // The race itself past 255 racers (WideBytes is also on when the settings ask for more).
    const bool outer = ff::g_depth == 0 && finished < racers && racers > 0xFF;
    const auto before = outer ? ff::StillOut(racers) : std::vector<std::pair<uint32_t, float>>{};
    ++ff::g_depth;
    MKW_GUEST_NEXT(80533C34)(ctx);
    --ff::g_depth;
    if (outer) ff::Retime(racers, before);
    if (ff::g_depth == 0 && ff::g_flattened != 0) {
        RT_LOGF("forced-finish", "past 255 racers: %u racers given their time without nesting\n",
                ff::g_flattened);
        ff::g_flattened = 0;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80533C34, GMData_EndRaceIfAllOut_80533c34, "GMData_EndRaceIfAllOut_80533c34");
