// mkw100 racers-1024: CPUs that head for a place behind a wall get a route point they can reach.
//
// A CPU's route controller drives to one ENPT point after the other, and picks the branch where the road splits. A CPU that is
// pushed onto another branch keeps heading for its old point, straight through whatever stands between: on Coconut Mall's upper
// floor (three corridors side by side) one stood against the rail of the right corridor for minutes, its point was in the left
// one (the user's race with 10,000 racers, 25.12.2026). With 12 racers hardly anybody is pushed that far.
//
// Here, past 255 racers, every CPU is looked at once a second. One that has hardly moved for two seconds and has a wall close by on
// the straight way to its point gets the next route point ahead of it that it can drive to: floor all along and no wall. The game's
// own 0x8073BB50 sets it, as after a respawn (Lakitu's points name a route point too).
// MKW100_TEST_CPU_WAY=0 only counts them, =none does not even look, to compare.
//
// "Computer racers drive more carefully" ([local_vs] careful_cpus, F10, --race-careful-cpus; off by default, offline only) goes
// further, in a race of any size (the user, 27.12.2026: they fall off and get stuck too often):
//  - one that hardly moves is looked at after one second instead of two, and again after three instead of five;
//  - one that has stood at a wall for kGiveUp seconds goes back with Lakitu, as after a fall;
//  - one that is about to leave the road (no floor where it is in kSoon frames) drives to the middle of the route, not to its own
//    side of it. Pushes and jumps stay: it only steers.
// MKW100_TEST_DRIVERS=1 counts falls and the seconds spent standing, by route point, with the option on or off ([drivers] in the log
// every 30 seconds of the race and a table of the worst points).

#include "start_route.h"
#include "knockout.h"
#include "start_grid.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "boot_race.h"
#include "guest_function_imports.h"
#include "hle/netplay.h"
#include "local_vs.h"
#include "kart_workers.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cpu_way {
constexpr uint32_t kRacedata = 0x809BD728;     // scenario at +0x20: count (wbyte) at +0x24
constexpr uint32_t kKmpManager = 0x809BD6E8;   // KMP::Manager*: ENPH at +0xC, ENPT at +0x10
constexpr uint32_t kKartManager = 0x809C18F8;  // Kart::Manager*: KartPlayer** at +0x20
constexpr uint32_t kAiManager = 0x809C2BE8;    // AI::Manager*: AI::EnemyRouteHolder at +0x88, its controllers from +4
constexpr uint32_t kSetPoint = 0x8073BB50;     // (AI::EnemyRouteController, a respawn's settings: the route point, u8, at +0x28)
constexpr uint32_t kEvery = 60;                // race frames between two looks at a CPU
constexpr uint32_t kAgain = 300;               // and after its way was looked at
constexpr float kSlow = 600.0f;                // units in that time; driving is about 5000
constexpr float kWallNear = 1000.0f;           // how far ahead a wall counts
constexpr float kNoWay = 1.0e30f;
constexpr uint32_t kLeaveCourse = 0x80573B00;  // Kart::Collision::ActivateOOB(collision, 0, 0, 0, 0): back with Lakitu
constexpr uint32_t kCarefulAgain = 180;
constexpr uint32_t kGiveUp = 8;                // seconds
constexpr uint32_t kSteerEvery = 10;           // race frames between two looks at where a CPU will be
constexpr float kSoon = 25.0f;                 // frames ahead
constexpr float kFast = 40.0f;                 // units a frame; slower ones do not fall by driving
constexpr uint32_t kMostSteers = 60;           // looks a frame
constexpr float kSamePlace = 500.0f;           // stuck again so close to the last time, and so soon (frames; it gives up every 8
constexpr uint32_t kSameTry = 900;             // seconds): trying again did not help

struct Point {
    StartGrid::Place at;
    bool usable;
    float toLine;
    std::vector<uint32_t> next;
    MKW_SAVE_STATE_FIELDS(at, usable, toLine, next)
};
struct Racer { float x = 0, z = 0; uint32_t slow = 0, again = 0, wall = 0; };
std::vector<Point> g_points;
std::vector<Racer> g_racers;
std::vector<StartGrid::Place> g_steerFrom;  // SteerBack: where each racer was at its last look, and when
std::vector<uint32_t> g_steerFrame;
float g_lap = 0;
uint32_t g_raceinfo = 0, g_looked = 0, g_behindWall = 0, g_given = 0;
MKW_SAVE_STATE(g_points, g_racers, g_lap, g_raceinfo, g_looked, g_behindWall, g_given, g_steerFrom, g_steerFrame);
struct Stuck { StartGrid::Place at{}; uint32_t frame = 0; };
std::optional<Stuck> g_ownStuck;  // where and when your racer last tried again to get free (CpuWay_StuckGoesBack)
MKW_SAVE_STATE(g_ownStuck);

bool Ram(uint32_t a) { return Memory::IsObjectRam(a); }
float Flat(const StartGrid::Place& a, const StartGrid::Place& b) { return std::hypot(a.x - b.x, a.z - b.z); }

// The route's points, how they follow each other (all branches) and how far it is from each to the start line.
bool LoadPoints() {
    g_points.clear();
    g_lap = 0;
    const uint32_t kmp = Memory::Read32(kKmpManager);
    const uint32_t points = Ram(kmp) ? Memory::Read32(kmp + 0x10) : 0, paths = Ram(kmp) ? Memory::Read32(kmp + 0xC) : 0;
    if (!Ram(points) || !Ram(paths)) return false;
    const uint32_t count = Memory::Read16(points + 4), groups = Memory::Read16(paths + 4);
    if (count < 2 || count > 255 || groups == 0) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t raw = Memory::Read32(Memory::Read32(Memory::Read32(points) + 4 * i) + 4);
        // +0x10: 0 for everyone; else only with a mushroom and the like.
        g_points.push_back({{Memory::ReadFloat32(raw), Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + 8)}, Memory::Read16(raw + 0x10) == 0, kNoWay, {}});
    }
    const uint32_t list = Memory::Read32(paths);
    const auto path = [&](uint32_t g) { return Memory::Read32(Memory::Read32(list + 4 * g)); };
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t start = Memory::Read8(path(g)), length = Memory::Read8(path(g) + 1);
        if (length == 0 || start + length > count) continue;
        for (uint32_t i = start; i + 1 < start + length; ++i) g_points[i].next.push_back(i + 1);
        for (uint32_t k = 0; k < 6; ++k) {
            const uint32_t to = Memory::Read8(path(g) + 8 + k);
            if (to < groups && Memory::Read8(path(to)) < count) g_points[start + length - 1].next.push_back(Memory::Read8(path(to)));
        }
    }
    // From the line back, until nothing gets shorter. Point 0 comes right after it.
    bool shorter = true;
    for (uint32_t round = 0; shorter && round <= count; ++round) {
        shorter = false;
        for (Point& p : g_points) {
            for (const uint32_t n : p.next) {
                const float rest = n == 0 ? 0 : g_points[n].toLine, all = Flat(p.at, g_points[n].at) + rest;
                if (rest >= kNoWay || all >= p.toLine - 1.0f) continue;
                p.toLine = all;
                shorter = true;
            }
        }
    }
    g_lap = g_points[0].toLine;
    return g_lap < kNoWay && g_lap > 0;
}

// From one distance to the line to another, the shorter way round: above 0 for further on.
float Further(float from, float to) {
    float further = from - to;
    if (further > g_lap / 2) further -= g_lap;
    if (further < -g_lap / 2) further += g_lap;
    return further;
}

// How far from the line this place is, by the stretch of route it is beside: kNoWay without one close by.
float ToLine(const StartGrid::Place& at) {
    float best = 5000.0f, line = kNoWay;
    for (const Point& a : g_points) {
        for (const uint32_t n : a.next) {
            const Point& b = g_points[n];
            const float dx = b.at.x - a.at.x, dz = b.at.z - a.at.z, square = dx * dx + dz * dz;
            if (square < 1.0f || a.toLine >= kNoWay) continue;
            const float t = std::clamp(((at.x - a.at.x) * dx + (at.z - a.at.z) * dz) / square, 0.0f, 1.0f);
            const float up = std::fabs(a.at.y + t * (b.at.y - a.at.y) - at.y);
            const float off = std::hypot(at.x - a.at.x - t * dx, at.z - a.at.z - t * dz) + up;
            if (up > 800.0f || off >= best) continue;
            best = off;
            line = a.toLine - t * std::sqrt(square);
        }
    }
    return line;
}

// The point to drive to from `at` instead of `target`: the next one ahead with a free way, else the nearest behind. -1: none.
int32_t Reachable(CpuContext* ctx, const StartGrid::Place& at, uint32_t target) {
    const float here = ToLine(at);
    if (here >= kNoWay || g_points[target].toLine >= kNoWay || Further(g_points[target].toLine, here) > 0.3f * g_lap) return -1;
    std::vector<std::pair<float, uint32_t>> points;
    for (uint32_t i = 0; i < g_points.size(); ++i) {
        const Point& p = g_points[i];
        const float away = Flat(p.at, at);
        if (!p.usable || p.toLine >= kNoWay || away < 600.0f || away > 7000.0f || std::fabs(p.at.y - at.y) > 1500.0f) continue;
        const float further = Further(here, p.toLine);
        if (further < -6000.0f || further > 12000.0f) continue;
        points.push_back({further > 500.0f ? further : 20000.0f - further, i});
    }
    std::sort(points.begin(), points.end());
    for (size_t k = 0; k < points.size() && k < 10; ++k) {
        if (StartGrid::WayFree(ctx, at, g_points[points[k].second].at)) return int32_t(points[k].second);
    }
    return -1;
}

struct Kart { uint32_t state = 0, physics = 0, collision = 0, tracker = 0, controller = 0; };
// A racer's kart and route tracker; no state without a kart, no tracker without one of its own.
Kart KartOf(uint32_t karts, uint32_t holder, uint32_t racer) {
    Kart k;
    const uint32_t kart = Memory::Read32(karts + 4 * racer), link = Ram(kart) ? Memory::Read32(kart) : 0;
    if (!Ram(link)) return k;
    const uint32_t state = Memory::Read32(link + 4), body = Memory::Read32(link + 8);
    const uint32_t parts = Ram(body) ? Memory::Read32(body + 0x90) : 0, physics = Ram(parts) ? Memory::Read32(parts + 4) : 0;
    if (!Ram(state) || !Ram(physics)) return k;
    k.state = state;
    k.physics = physics;
    k.collision = Memory::Read32(link + 0x30);
    k.controller = Memory::Read32(holder + MKW100_IndexScaled(4 * racer, 3, 4) + 4);
    const uint32_t tracker = Ram(k.controller) ? Memory::Read32(k.controller + 0x14) : 0;
    if (Ram(tracker) && Memory::Read32(tracker + 0x30) == racer) k.tracker = tracker;
    return k;
}
bool IsCpu(uint32_t racedata, uint32_t racer) {
    return Memory::Read32(PlayerSlots::PlayerAddress(racedata, racedata + 0x20, racer) + 0x10) == 1;
}
StartGrid::Place PlaceOf(const Kart& k) {
    return {Memory::ReadFloat32(k.physics + 0x68), Memory::ReadFloat32(k.physics + 0x6C), Memory::ReadFloat32(k.physics + 0x70)};
}
constexpr uint32_t kOnFloor = 0x40000, kWithLakitu = 0x10;  // Kart::State +4

// Tests: falls and standing, by the route point ahead.
struct Count { uint32_t falls = 0, stood = 0; };
std::vector<Count> g_counts;
std::vector<StartGrid::Place> g_second;   // where each racer was a second ago
std::vector<uint8_t> g_fell;
uint32_t g_falls = 0, g_stood = 0, g_steered = 0, g_backs = 0;
// Why they fell: what happened in the two seconds before, the first that is true.
enum FallWhy { kFellHit, kFellAir, kFellSteered, kFellSlow, kFellOther, kFallWhys };
std::array<uint32_t, kFallWhys> g_why{};
std::vector<uint32_t> g_lastHit, g_lastFloor, g_lastSteer;
MKW_SAVE_STATE(g_counts, g_second, g_fell, g_falls, g_stood, g_steered, g_backs, g_why, g_lastHit, g_lastFloor, g_lastSteer);

void CountDrivers(uint32_t racedata, uint32_t karts, uint32_t holder, uint32_t racers, uint32_t frame) {
    for (uint32_t i = 0; i < racers; ++i) {
        if (Knockout::Out(i) || !IsCpu(racedata, i)) continue;
        const Kart k = KartOf(karts, holder, i);
        if (k.state == 0) continue;
        const uint32_t point = k.tracker ? std::min<uint32_t>(Memory::Read8(k.tracker + 0xA), 255) : 255;
        const bool fell = (Memory::Read32(k.state + 4) & kWithLakitu) != 0;
        const uint32_t kart = Memory::Read32(karts + 4 * i), damage = Memory::Read32(Memory::Read32(kart) + 0x2C);
        if (Ram(damage) && Memory::Read32(damage + 0x1C) != 0xFFFFFFFF) g_lastHit[i] = frame;
        if ((Memory::Read32(k.state + 4) & kOnFloor) != 0) g_lastFloor[i] = frame;
        if (fell && !g_fell[i]) {
            ++g_falls;
            ++g_counts[point].falls;
            const uint32_t floor = g_lastFloor[i];  // the last moment it could still steer
            ++g_why[g_lastHit[i] != 0 && g_lastHit[i] + 120 >= floor ? kFellHit : floor + 150 < frame ? kFellAir
                    : g_lastSteer[i] != 0 && g_lastSteer[i] + 60 >= floor ? kFellSteered : Flat(PlaceOf(k), g_second[i]) < kSlow ? kFellSlow : kFellOther];
        }
        g_fell[i] = fell;
        if (frame % 60 != i % 60) continue;
        const StartGrid::Place at = PlaceOf(k);
        if (!fell && frame > 300 && Flat(at, g_second[i]) < kSlow) { ++g_stood; ++g_counts[point].stood; }
        g_second[i] = at;
    }
    if (frame % 1800 != 0) return;
    RT_LOGF("drivers", "frame %u: %u racers, careful %d: %u falls, %u seconds standing; %u steered back, %u sent back with Lakitu\n", frame, racers,
            int(LocalVs::CarefulCpus()), g_falls, g_stood, g_steered, g_backs);
    RT_LOGF("drivers", "why they fell: %u hit just before, %u long in the air, %u steered back in vain, %u slow, %u none of these\n", g_why[kFellHit],
            g_why[kFellAir], g_why[kFellSteered], g_why[kFellSlow], g_why[kFellOther]);
    for (const bool falls : {true, false}) {
        std::vector<std::pair<uint32_t, uint32_t>> worst;
        for (uint32_t p = 0; p < g_counts.size(); ++p) worst.push_back({falls ? g_counts[p].falls : g_counts[p].stood, p});
        std::sort(worst.rbegin(), worst.rend());
        std::string line;
        for (size_t n = 0; n < 6 && worst[n].first != 0; ++n) line += " " + std::to_string(worst[n].second) + ":" + std::to_string(worst[n].first);
        if (!line.empty()) RT_LOGF("drivers", "most %s, route point:count%s\n", falls ? "falls" : "standing", line.c_str());
    }
}

// Those that leave the road in a moment, a tenth of the field each frame.
void SteerBack(CpuContext* ctx, uint32_t racedata, uint32_t karts, uint32_t holder, uint32_t racers, uint32_t frame, std::optional<KartScratch::Kept>& kept) {
    uint32_t looks = kMostSteers;
    // Past kMostSteers * kSteerEvery racers everybody gets a turn, only later.
    const uint32_t every = std::max(kSteerEvery, racers / kMostSteers + 1);
    for (uint32_t i = frame % every; i < racers && looks != 0; i += every) {
        if (Knockout::Out(i) || !IsCpu(racedata, i)) continue;
        const Kart k = KartOf(karts, holder, i);
        if (k.state == 0 || k.tracker == 0) continue;
        const uint32_t flags = Memory::Read32(k.state + 4);
        if ((flags & kOnFloor) == 0 || (flags & kWithLakitu) != 0 || (Memory::Read32(k.state + 0xC) & 0x08002000) != 0) continue;
        const uint32_t point = Memory::Read8(k.tracker + 0xA);
        if (point >= g_points.size()) continue;
        const StartGrid::Place at = PlaceOf(k);
        // The way it drives: from where it was at its last look.
        StartGrid::Place& before = g_steerFrom[i];
        const uint32_t since = frame - g_steerFrame[i];
        const float dx = at.x - before.x, dy = at.y - before.y, dz = at.z - before.z;
        before = at;
        g_steerFrame[i] = frame;
        if (since == 0 || since > 2 * every) continue;
        const float speed = std::hypot(dx, dz) / float(since);
        if (speed < kFast || speed > 400.0f) continue;
        --looks;
        const float ahead = kSoon / float(since);
        if (!kept) kept.emplace();
        float floor = 0;
        const float y = at.y + std::min(0.0f, dy * ahead);
        if (StartGrid::FloorBelow(ctx, at.x + dx * ahead, std::max(at.y, at.y + dy * ahead) + 150.0f, at.z + dz * ahead, 600.0f + at.y - y, floor)) continue;
        // The route itself has no floor there either: a jump. Leave it.
        const StartGrid::Place& middle = g_points[point].at;
        const float away = Flat(at, middle);
        if (away < 300.0f) continue;
        const float step = std::min(away, speed * kSoon);
        if (!StartGrid::FloorBelow(ctx, at.x + (middle.x - at.x) * step / away, std::max(at.y, middle.y) + 150.0f, at.z + (middle.z - at.z) * step / away, 1200.0f, floor)) continue;
        Memory::WriteFloat32(k.tracker + 0x14, middle.x);
        Memory::WriteFloat32(k.tracker + 0x18, middle.y);
        Memory::WriteFloat32(k.tracker + 0x1C, middle.z);
        Memory::WriteFloat32(k.tracker + 0x28, 0.0f);
        ++g_steered;
        g_lastSteer[i] = frame;
    }
}

// MKW100_TEST_BOOSTS=1 (the Bowser's Castle report, 29.12.2026): racer 0's boosts, stops and falls in the log, with what started
// them, and how many karts have a boost although they stand. A Kart::Move has its Boost at +0x108: frames left by kind (mini-turbo
// and start +4, mushroom and boost panel +8, trick and zipper +0xC), the kinds that run at +0x10.
constexpr uint32_t kBoostLakitu = 0x10;  // Kart::State +4: out of the course, until Lakitu has it
struct BoostLook { uint32_t kinds = 0, lakitu = 0, starts = 0, standing = 0, falls = 0; int32_t still = 0; };
BoostLook g_boostYou;
std::array<uint32_t, 5> g_boostStands{};  // kart frames: standing, and of those with a mini-turbo, mushroom, trick boost, charging
std::vector<uint8_t> g_boostBefore;
uint32_t g_boostStarts[2] = {};           // boosts that began, at any speed and below 10 units a frame
MKW_SAVE_STATE(g_boostYou, g_boostStands, g_boostBefore, g_boostStarts);

void WatchBoosts(uint32_t karts, uint32_t racers, uint32_t frame) {
    if (frame <= 1 || g_boostBefore.size() != racers) { g_boostBefore.assign(racers, 0); g_boostYou = {}; g_boostStands = {}; g_boostStarts[0] = g_boostStarts[1] = 0; }
    for (uint32_t i = 0; i < racers; ++i) {
        const uint32_t kart = Memory::Read32(karts + 4 * i), link = Ram(kart) ? Memory::Read32(kart) : 0;
        if (!Ram(link)) continue;
        const uint32_t state = Memory::Read32(link + 4), move = Memory::Read32(link + 0x28);
        if (!Ram(state) || !Ram(move)) continue;
        // MKW100_TEST_HOLD=<race frame>: from then on racer 0 is held in place, to see what the game does with it, up to MKW100_TEST_HOLD_END.
        static const uint32_t hold = [] { const char* v = std::getenv("MKW100_TEST_HOLD"); return v ? uint32_t(std::atoi(v)) : 0u; }();
        static const uint32_t holdEnd = [] { const char* v = std::getenv("MKW100_TEST_HOLD_END"); return v ? uint32_t(std::atoi(v)) : ~0u; }();
        static float held[3];
        if (i == 0 && hold != 0 && frame >= hold && frame < holdEnd && (Memory::Read32(state + 4) & kBoostLakitu) == 0) {
            const uint32_t physics = Memory::Read32(Memory::Read32(Memory::Read32(link + 8) + 0x90) + 4);
            for (uint32_t a = 0; a < 3; ++a) {
                if (frame == hold) held[a] = Memory::ReadFloat32(physics + 0x68 + 4 * a);
                else if (g_boostYou.falls == 0) Memory::WriteFloat32(physics + 0x68 + 4 * a, held[a]);
            }
        }
        const float speed = Memory::ReadFloat32(move + 0x20);
        const uint32_t kinds = Memory::Read16(move + 0x118), now = Memory::Read32(state + 4);
        if (i == 0) {
            const uint32_t body = Memory::Read32(Memory::Read32(Memory::Read32(link + 8) + 0x90) + 4);
            static float was[3];
            float at[3];
            for (uint32_t a = 0; a < 3; ++a) at[a] = Memory::ReadFloat32(body + 0x68 + 4 * a);
            const float leap = std::hypot(at[0] - was[0], at[1] - was[1], at[2] - was[2]);
            if (frame > 2 && leap > 400.0f) RT_LOGF("boosts", "race frame %u: racer 0 jumps %.0f units, from (%.0f, %.0f, %.0f) to (%.0f, %.0f, %.0f), state %08X\n", frame, leap, was[0], was[1], was[2], at[0], at[1], at[2], Memory::Read32(state + 4));
            for (uint32_t a = 0; a < 3; ++a) was[a] = at[a];
        }
        const bool stands = std::abs(speed) < 5.0f, lakitu = (now & kBoostLakitu) != 0;
        if (kinds != 0 && g_boostBefore[i] == 0) { ++g_boostStarts[0]; if (std::abs(speed) < 10.0f) ++g_boostStarts[1]; }
        g_boostBefore[i] = kinds != 0;
        if (stands && !lakitu) {
            ++g_boostStands[0];
            g_boostStands[1] += kinds & 1;
            g_boostStands[2] += kinds >> 2 & 1;
            g_boostStands[3] += kinds >> 4 & 1;
            g_boostStands[4] += Memory::Read16(move + 0x14C) != 0;
        }
        if (i != 0) continue;
        BoostLook& you = g_boostYou;
        const auto tell = [&](const char* what) {
            RT_LOGF("boosts", "race frame %u: %s; speed %.1f, kinds %02X, frames %d/%d/%d, state %08X %08X %08X, charge %u, at (%.0f, %.0f, %.0f)\n", frame, what, speed, kinds,
                    int16_t(Memory::Read16(move + 0x10C)), int16_t(Memory::Read16(move + 0x110)), int16_t(Memory::Read16(move + 0x114)), now, Memory::Read32(state + 8),
                    Memory::Read32(state + 0xC), Memory::Read16(move + 0x14C), Memory::ReadFloat32(Memory::Read32(Memory::Read32(Memory::Read32(link + 8) + 0x90) + 4) + 0x68),
                    Memory::ReadFloat32(Memory::Read32(Memory::Read32(Memory::Read32(link + 8) + 0x90) + 4) + 0x6C),
                    Memory::ReadFloat32(Memory::Read32(Memory::Read32(Memory::Read32(link + 8) + 0x90) + 4) + 0x70));
        };
        if (kinds != you.kinds) { if (kinds & ~you.kinds) ++you.starts; tell(kinds & ~you.kinds ? "boost starts" : "boost ends"); }
        you.falls += lakitu && you.lakitu == 0;
        if (lakitu != (you.lakitu != 0)) tell(lakitu ? "goes back with Lakitu" : "is back");
        you.still = stands && !lakitu ? you.still + 1 : 0;
        you.standing += stands && !lakitu;
        if (you.still == 60) tell("stands for a second");
        if (frame % 60 == 0 && std::abs(speed) < 30.0f) tell("slow");
        you.kinds = kinds;
        you.lakitu = lakitu;
    }
    if (frame % 1800 == 0) {
        RT_LOGF("boosts", "race frame %u: racer 0 had %u boosts and stood %u frames; all karts: %u frames standing, with a mini-turbo or start boost %u, mushroom or panel %u, trick or zipper %u, "
                "charging on the spot %u; %u boosts began, %u of them below 10 units a frame\n", frame, g_boostYou.starts, g_boostYou.standing, g_boostStands[0], g_boostStands[1],
                g_boostStands[2], g_boostStands[3], g_boostStands[4], g_boostStarts[0], g_boostStarts[1]);
    }
}
} // namespace cpu_way

namespace CpuWay {
void RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    namespace cw = cpu_way;
    static const bool off = [] { const char* t = std::getenv("MKW100_TEST_CPU_WAY"); return t && t[0] == '0'; }();
    static const bool none = [] { const char* t = std::getenv("MKW100_TEST_CPU_WAY"); return t && t[0] == 'n'; }();
    static const bool counts = std::getenv("MKW100_TEST_DRIVERS") != nullptr;
    if (Memory::Read32(raceinfo + 0x28) != 2) cw::g_ownStuck.reset();  // from an earlier race
    const bool careful = LocalVs::CarefulCpus() && !Netplay::Active();
    if ((!WideBytes::Enabled() || none) && !careful && !counts) return;
    if (Memory::Read32(raceinfo + 0x28) != 2) { cw::g_raceinfo = 0; return; }
    const uint32_t frame = Memory::Read32(raceinfo + 0x20), racedata = Memory::Read32(cw::kRacedata);
    const uint32_t ai = Memory::Read32(cw::kAiManager), manager = Memory::Read32(cw::kKartManager);
    if (!cw::Ram(racedata) || !cw::Ram(ai) || !cw::Ram(manager)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24), holder = Memory::Read32(ai + 0x88), karts = Memory::Read32(manager + 0x20);
    static const bool boosts = std::getenv("MKW100_TEST_BOOSTS") != nullptr;
    if (boosts && cw::Ram(karts) && racers != 0) cw::WatchBoosts(karts, racers, frame);
    const bool big = racers > 0xFF && !none;
    if (racers < 2 || (!big && !careful && !counts) || !cw::Ram(holder) || Memory::Read32(holder + 0x34) != racers || !cw::Ram(karts)) return;
    if (cw::g_raceinfo != raceinfo) {
        cw::g_raceinfo = raceinfo;
        cw::g_racers.assign(racers, {});
        cw::g_looked = cw::g_behindWall = cw::g_given = 0;
        cw::g_falls = cw::g_stood = cw::g_steered = cw::g_backs = 0;
        cw::g_counts.assign(256, {});
        cw::g_second.assign(racers, {});
        cw::g_fell.assign(racers, 0);
        cw::g_why = {};
        for (auto* one : {&cw::g_lastHit, &cw::g_lastFloor, &cw::g_lastSteer}) one->assign(racers, 0);
        cw::g_steerFrom.assign(racers, {});
        cw::g_steerFrame.assign(racers, 0);
        if (!cw::LoadPoints()) cw::g_points.clear();
    }
    if (cw::g_racers.size() != racers) return;
    if (counts) cw::CountDrivers(racedata, karts, holder, racers, frame);
    if (cw::g_points.empty() || (!big && !careful)) return;
    uint32_t looks = 2 + racers / 1000, searches = 1 + racers / 2500;
    std::optional<KartScratch::Kept> kept;  // the game does not ask about these ways
    for (uint32_t i = frame % cw::kEvery; i < racers; i += cw::kEvery) {
        if (Knockout::Out(i)) continue;
        const cw::Kart k = cw::KartOf(karts, holder, i);
        const uint32_t state = k.state, controller = k.controller, tracker = k.tracker;
        if (state == 0) continue;
        const StartGrid::Place at = cw::PlaceOf(k);
        cw::Racer& racer = cw::g_racers[i];
        racer.slow = std::hypot(at.x - racer.x, at.z - racer.z) < cw::kSlow ? racer.slow + 1 : 0;
        if (racer.slow == 0) racer.wall = 0;
        racer.x = at.x;
        racer.z = at.z;
        // On a floor; no Bullet Bill, not at Lakitu's.
        const bool drives = (Memory::Read32(state + 4) & 0x40000) != 0 && (Memory::Read32(state + 0xC) & 0x08002000) == 0;
        if (racer.slow < (careful ? 1u : 2u) || !drives || frame < racer.again || looks == 0 || searches == 0) continue;
        if (tracker == 0) continue;
        const uint32_t point = Memory::Read8(tracker + 0xA);
        if (point >= cw::g_points.size()) continue;
        --looks;
        ++cw::g_looked;
        racer.again = frame + (careful ? cw::kCarefulAgain : cw::kAgain);
        const StartGrid::Place target{Memory::ReadFloat32(tracker + 0x14), Memory::ReadFloat32(tracker + 0x18), Memory::ReadFloat32(tracker + 0x1C)};
        if (!kept) kept.emplace();
        if (!StartGrid::WallAhead(ctx, at, target, cw::kWallNear)) continue;
        ++cw::g_behindWall;
        if (off) continue;
        if (careful && !(i == 0 && BootRace::CpuDriven()) && ++racer.wall >= 2 && racer.slow >= cw::kGiveUp && frame > 600 && cw::Ram(k.collision) && cw::IsCpu(racedata, i)) {
            const CpuContext saved = *ctx;
            ctx->gpr[1] -= 0x40;
            ctx->gpr[3] = k.collision;
            ctx->gpr[4] = ctx->gpr[5] = ctx->gpr[6] = ctx->gpr[7] = 0;
            InvokeIndirectCpu(cw::kLeaveCourse, ctx);
            *ctx = saved;
            racer = {};
            ++cw::g_backs;
            continue;
        }
        --searches;
        const int32_t other = cw::Reachable(ctx, at, point);
        if (other < 0 || uint32_t(other) == point) continue;
        ++cw::g_given;
        const CpuContext saved = *ctx;
        ctx->gpr[1] -= 0x40;
        ctx->gpr[3] = controller;
        ctx->gpr[4] = ctx->gpr[1] + 0x10;
        Memory::Write8(ctx->gpr[4] + 0x28, uint8_t(other));
        InvokeIndirectCpu(cw::kSetPoint, ctx);
        *ctx = saved;
        if (cw::g_given <= 12) {
            RT_LOGF("cpu-way", "frame %u: racer %u at (%.0f, %.0f, %.0f) headed for route point %u behind a wall, now for %d\n", frame, i, at.x, at.y, at.z, point, other);
        }
    }
    if (careful) cw::SteerBack(ctx, racedata, karts, holder, racers, frame, kept);
    if (frame % 1800 == 0) {
        RT_LOGF("cpu-way", "frame %u: %u looks at CPUs that hardly moved, %u had a wall in front of their route point, %u of them got another one\n", frame,
                cw::g_looked, cw::g_behindWall, cw::g_given);
    }
}
} // namespace CpuWay

// The game sends a computer racer back with Lakitu that has stayed within 200 units for about 8 seconds, on the road too, or has tried to get
// free for 10 (AI vtable 0x808CB678; 0x807456C0 is how that step of its driver begins, at +0x90 of the driver; +0x64 is the one that tries to get
// free, +4 the step to go to next). For the player's own racer with the computer driving (--race-cpu, "Driver: computer") it looks like a
// fault: it stands on the road and is taken away (the user, 29.12.2026, Bowser's Castle with 5,000 racers). It tries to get free again
// instead. Stuck once more in the same place, it goes back like the others: on DK's Jungle Parkway with 255 racers it stood at one wall
// from frame 1680 to the end of the race and tried 11 times (30.12.2026). MKW100_TEST_STUCK_BACK=1 leaves it to the game, to compare.
extern "C" void CpuWay_StuckGoesBack_807456c0(CpuContext* ctx) {
    namespace cw = cpu_way;
    static const bool game = std::getenv("MKW100_TEST_STUCK_BACK") != nullptr;
    const uint32_t driver = ctx->gpr[3];
    if (!game && BootRace::CpuDriven() && !Netplay::Active() && cw::Ram(driver)) {
        const uint32_t manager = Memory::Read32(0x809C18F8), karts = cw::Ram(manager) ? Memory::Read32(manager + 0x20) : 0;
        const uint32_t kart = cw::Ram(karts) ? Memory::Read32(karts) : 0;
        const uint32_t owner = Memory::Read32(driver + 0xBC), link = cw::Ram(owner) ? Memory::Read32(owner) : 0;
        if (cw::Ram(kart) && cw::Ram(link) && Memory::Read32(link) == Memory::Read32(kart)) {
            const uint32_t raceinfo = Memory::Read32(0x809BD730), frame = cw::Ram(raceinfo) ? Memory::Read32(raceinfo + 0x20) : 0;
            const uint32_t ai = Memory::Read32(cw::kAiManager), holder = cw::Ram(ai) ? Memory::Read32(ai + 0x88) : 0;
            const cw::Kart own = cw::Ram(holder) ? cw::KartOf(karts, holder, 0) : cw::Kart{};
            const StartGrid::Place at = own.state != 0 ? cw::PlaceOf(own) : StartGrid::Place{};
            const bool again = own.state != 0 && cw::g_ownStuck && frame - cw::g_ownStuck->frame <= cw::kSameTry &&
                               cw::Flat(cw::g_ownStuck->at, at) < cw::kSamePlace;
            cw::g_ownStuck.reset();
            if (again) {
                RT_LOGF("drivers", "your racer is stuck in the same place again: it goes back\n");
                MKW_GUEST_NEXT(807456C0)(ctx);
                return;
            }
            cw::g_ownStuck = cw::Stuck{at, frame};
            for (const uint32_t counter : {0xE4u, 0xE8u, 0xECu, 0xF0u, 0xF4u, 0xF8u}) Memory::Write32(driver + counter, 0);
            Memory::Write32(driver + 4, driver + 0x64);
            RT_LOGF("drivers", "your racer is stuck: it tries again to get free, not sent back\n");
            return;
        }
    }
    MKW_GUEST_NEXT(807456C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807456C0, CpuWay_StuckGoesBack_807456c0, "CpuWay_StuckGoesBack_807456c0");
