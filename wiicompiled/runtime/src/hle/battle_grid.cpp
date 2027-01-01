// mkw100: start places of a battle past 12 karts.
//
// Raceinfo::GetInitialPhysicsValues (0x805362DC: raceinfo, Vec3* position, Vec3* rotation in degrees, racer) puts a racer of a
// battle on one of the arena's own start points (KTPT), six for each team, in turn. Past 12 karts a point is taken more than once: with
// 160 there were up to 14 karts on each, one inside the other. They pushed each other apart during the countdown, by thousands of units,
// and some over the edge (Retro Rewind's GCN Baby Park, 160 racers: 19 to 26 had no floor under them at GO, 30.12.2026).
//
// Here the first kart of a point keeps it, and the others get places of their own near it, facing the way the point does. The arena's
// floor is walked outwards from all points at once, nearest first, from place to place of a square pattern with a kart's room between
// them. A place counts when a kart could drive there from the one before (floor all the way, no wall) and can stand there: floor on
// all sides, no wall, no fall boundary, no boost panel or jump pad. Every racer then takes the free place nearest to its point, so the teams
// stay on their sides. When the arena is too small the places move closer, to half a kart's room; whoever still has none shares one, as
// in the game. Up to 12 karts nothing changes.
//
// The way there is worked out in double and only the result is rounded, so that every computer of a friend room has the same places
// (and compiled without fast-math, runtime/CMakeLists.txt).

#include "battle_grid.h"
#include "start_grid.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/chaos.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <queue>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#pragma clang fp contract(off)

namespace {

constexpr uint32_t kBattleGridRacedata = 0x809BD728;  // u8 racers +0x24, the race's mode +0xB70
constexpr uint32_t kBattleGridKarts = 12;
constexpr double kBattleGridAcross = 300.0, kBattleGridAlong = 350.0;  // a usual kart's room, as on the road grid (start_grid.cpp)
constexpr double kBattleGridClosest = 0.5;   // of it, in an arena too small for the field
constexpr double kBattleGridSmallest = 0.3;  // of a usual kart's room, however small the karts
constexpr double kBattleGridEdge = 130.0;    // floor on all sides of a place
constexpr float kBattleGridDrop = 60.0f;     // how high above the floor a kart is put, as on the road grid
constexpr int32_t kBattleGridMost = 400;     // places from the middle of the pattern, each way

using BattleVec = std::array<float, 3>;

struct BattlePoint { BattleVec at; double heading; bool floorFound; float floor; };
struct BattleKart { BattleVec own, place; };  // where the game puts it, and where it starts

std::vector<BattleKart> g_battleKarts;  // by racer; empty: not worked out for this race

BattleVec BattleReadVec(uint32_t address) {
    return {Memory::ReadFloat32(address), Memory::ReadFloat32(address + 4), Memory::ReadFloat32(address + 8)};
}

// The modes whose racers start on the arena's points (the game's own table, 0x808B32E8): battle offline, and the two online.
bool BattleMode(uint32_t mode) { return mode == 3 || mode == 9 || mode == 10; }

// Where the game puts `racer`, and which way it looks.
void GameStart(CpuContext* ctx, uint32_t raceinfo, uint32_t racer, BattleVec& at, double& heading) {
    const CpuContext entry = *ctx;
    ctx->gpr[1] -= 0x30;
    const uint32_t out = ctx->gpr[1] + 0x10;
    ctx->gpr[3] = raceinfo;
    ctx->gpr[4] = out;
    ctx->gpr[5] = out + 0xC;
    ctx->gpr[6] = racer;
    MKW_GUEST_NEXT(805362DC)(ctx);
    at = BattleReadVec(out);
    heading = double(Memory::ReadFloat32(out + 0xC + 4));
    *ctx = entry;
}

// Up to `needed` places on the arena's floor, `apart` times the usual room from each other and from the points, nearest to a point first.
std::vector<StartGrid::Place> FindBattlePlaces(CpuContext* ctx, const std::vector<BattlePoint>& points, double apart, size_t needed) {
    const double heading = points[0].heading * 3.14159265358979323846 / 180.0;
    const double fx = std::sin(heading), fz = std::cos(heading);  // along the pattern; across it: fz, -fx
    const double across = kBattleGridAcross * apart, along = kBattleGridAlong * apart, least = 0.9 * across;
    const float edge = float(kBattleGridEdge * std::clamp(apart, 0.5, 1.5));
    const auto at = [&](int32_t i, int32_t j) {
        return std::pair<float, float>{float(double(points[0].at[0]) + i * across * fz + j * along * fx),
                                       float(double(points[0].at[2]) - i * across * fx + j * along * fz)};
    };
    struct Cell { double far; int32_t i, j; float floor; };  // far: from the nearest point, squared
    struct Later {
        bool operator()(const Cell& a, const Cell& b) const { return std::tie(a.far, a.j, a.i) > std::tie(b.far, b.j, b.i); }
    };
    std::priority_queue<Cell, std::vector<Cell>, Later> open;
    std::unordered_set<uint32_t> seen;
    const auto go = [&](const StartGrid::Place& from, int32_t i, int32_t j) {
        if (std::abs(i) > kBattleGridMost || std::abs(j) > kBattleGridMost) return;
        const uint32_t key = uint32_t(i + kBattleGridMost) << 16 | uint32_t(j + kBattleGridMost);
        if (seen.contains(key)) return;
        const auto [x, z] = at(i, j);
        float floor = 0;
        if (!StartGrid::Reach(ctx, from, x, z, floor)) return;  // perhaps from another side
        seen.insert(key);
        double far = 1.0e30;
        for (const BattlePoint& p : points) {
            const double dx = double(x) - double(p.at[0]), dz = double(z) - double(p.at[2]);
            far = std::min(far, dx * dx + dz * dz);
        }
        open.push({far, i, j, floor});
    };
    for (const BattlePoint& p : points) {
        if (!p.floorFound) continue;
        const double dx = double(p.at[0]) - double(points[0].at[0]), dz = double(p.at[2]) - double(points[0].at[2]);
        const int32_t i = int32_t(std::floor((dx * fz - dz * fx) / across)), j = int32_t(std::floor((dx * fx + dz * fz) / along));
        for (int32_t k = 0; k < 4; ++k) go({p.at[0], p.floor, p.at[2]}, i + (k & 1), j + (k >> 1));
    }
    std::vector<StartGrid::Place> places;
    while (!open.empty() && places.size() < needed) {
        const Cell cell = open.top();
        open.pop();
        const auto [x, z] = at(cell.i, cell.j);
        if (cell.far >= least * least && StartGrid::CanStand(ctx, x, cell.floor, z, edge)) places.push_back({x, cell.floor, z});
        for (const auto& [i, j] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) go({x, cell.floor, z}, cell.i + i, cell.j + j);
    }
    return places;
}

void PlaceBattle(CpuContext* ctx, uint32_t raceinfo, uint32_t racers) {
    const auto began = std::chrono::steady_clock::now();
    g_battleKarts.assign(racers, {});
    std::vector<BattlePoint> points;
    std::vector<uint32_t> pointOf(racers);
    std::vector<bool> first(racers, false);
    for (uint32_t r = 0; r < racers; ++r) {
        BattlePoint point{};
        GameStart(ctx, raceinfo, r, point.at, point.heading);
        g_battleKarts[r] = {point.at, point.at};
        const auto known = std::find_if(points.begin(), points.end(), [&](const BattlePoint& p) { return p.at == point.at; });
        pointOf[r] = uint32_t(known - points.begin());
        if (known != points.end()) continue;
        first[r] = true;
        point.floorFound = StartGrid::FloorBelow(ctx, point.at[0], point.at[1] + 100.0f, point.at[2], 1500.0f, point.floor);
        points.push_back(point);
    }
    const size_t needed = racers - points.size();
    const double size = std::max(double(Chaos::FieldSize()), kBattleGridSmallest);
    const double closest = std::max(size * kBattleGridClosest, kBattleGridSmallest);
    double apart = size;
    std::vector<StartGrid::Place> places;
    for (;;) {
        places = FindBattlePlaces(ctx, points, apart, needed);
        if (places.size() >= needed || apart <= closest) break;
        const double fits = 0.95 * std::sqrt(double(places.size()) / double(needed));  // that try says how much too small the arena is
        apart = std::max(closest, apart * std::min(0.9, fits));
    }
    // Everybody else takes the free place nearest to its point.
    std::vector<std::vector<uint32_t>> nearest(points.size());
    for (size_t p = 0; p < points.size(); ++p) {
        std::vector<double> far(places.size());
        for (size_t k = 0; k < places.size(); ++k) {
            const double dx = double(places[k].x) - double(points[p].at[0]), dz = double(places[k].z) - double(points[p].at[2]);
            far[k] = dx * dx + dz * dz;
        }
        nearest[p].resize(places.size());
        std::iota(nearest[p].begin(), nearest[p].end(), 0u);
        std::stable_sort(nearest[p].begin(), nearest[p].end(), [&](uint32_t a, uint32_t b) { return far[a] < far[b]; });
    }
    std::vector<bool> taken(places.size(), false);
    std::vector<size_t> next(points.size(), 0);
    uint32_t shared = 0;
    double farthest = 0;
    for (uint32_t r = 0; r < racers; ++r) {
        if (first[r] || places.empty()) continue;
        const uint32_t p = pointOf[r];
        while (next[p] < places.size() && taken[nearest[p][next[p]]]) ++next[p];
        const uint32_t k = next[p] < places.size() ? nearest[p][next[p]] : shared++ % uint32_t(places.size());
        taken[k] = true;
        g_battleKarts[r].place = {places[k].x, places[k].y + kBattleGridDrop, places[k].z};
        farthest = std::max(farthest, std::hypot(double(places[k].x) - double(points[p].at[0]), double(places[k].z) - double(points[p].at[2])));
    }
    RT_LOGF("battle-grid", "%u racers on %zu points of the arena: %zu more places, %.2f times the usual room, at most %.0f from the point, %u share one (%.0f ms)\n",
            racers, points.size(), places.size(), apart, farthest, places.empty() ? uint32_t(needed) : shared,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
}

} // namespace

namespace BattleGrid {
bool IsBattle(uint32_t racedata) { return BattleMode(Memory::Read32(racedata + 0xB70)); }
void NewRace() { g_battleKarts.clear(); }
} // namespace BattleGrid

extern "C" void BattleGrid_InitialPlace_805362dc(CpuContext* ctx) {
    const uint32_t raceinfo = ctx->gpr[3], position = ctx->gpr[4], racer = WideBytes::Racer(ctx->gpr[6]);
    const uint32_t racedata = Memory::Read32(kBattleGridRacedata);
    const uint32_t racers = racedata ? WideBytes::Read(racedata + 0x24) : 0;
    MKW_GUEST_NEXT(805362DC)(ctx);
    if (racers <= kBattleGridKarts || racer >= racers || position == 0 || !BattleGrid::IsBattle(racedata)) return;
    // MKW100_TEST_BATTLE_STACK: as the game does it, to compare.
    static const bool stacked = std::getenv("MKW100_TEST_BATTLE_STACK") != nullptr;
    if (stacked) return;
    const BattleVec own = BattleReadVec(position);
    // Worked out once a race; again if the game's own point is another one now (other teams).
    if (g_battleKarts.size() != racers || g_battleKarts[racer].own != own) PlaceBattle(ctx, raceinfo, racers);
    if (g_battleKarts[racer].own != own) return;
    for (uint32_t k = 0; k < 3; ++k) Memory::WriteFloat32(position + 4 * k, g_battleKarts[racer].place[k]);
}
REGISTER_NATIVE_WRAPPER_AS(0x805362DC, BattleGrid_InitialPlace_805362dc, "BattleGrid_InitialPlace_805362dc");
