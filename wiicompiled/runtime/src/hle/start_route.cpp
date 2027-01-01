// mkw100 racers-1024: CPUs start towards the route point ahead of their own grid slot.
//
// KartAIController's setup (0x8072A21C) gives its route tracker (controller +0x3C -> +0x14) the
// start route point through 0x8073C5F8: a u8 at tracker +8 (the CPU route point, ENPT, it drives
// to) from Raceinfo::GetStartENPT (0x80536828; 0 in every race), and the racer at +0x30. With 12
// karts the grid sits right behind point 0. Past 255 racers the grid (start_grid.cpp) reaches far
// back, round the last bends, and those CPUs first drove across the infield towards point 0, then
// turned round once they noticed (seen at 1024 racers on Luigi Circuit).
//
// Here, on the road grid from 13 racers on and on every grid past 255, the trackers are recorded as
// the game sets them up, and while the race has not started (Raceinfo stage below 2: karts stand on the
// grid) each CPU's +8 is set to the
// route point ahead of its kart: the nearest point, or the next one along the route (ENPH) when the
// kart already stands past the nearest. ENPTController::Init (0x8073C644) works out the rest of
// the tracker from +8 (the points before and after it, the target position and its offset) right
// after the start point is set, so a new +8 alone left those on point 0 and the CPUs still drove
// straight at it (play-test 21.12.2026): Init runs again with its own arguments (r4, f1, recorded
// below) whenever +8 changes. Up to 12 racers, and on the block grid up to 255, nothing changes.
//
// Until 30.12.2026 this was for races past 255 racers only. The road grid of a smaller field reaches round bends too: of 255
// racers on Wario's Gold Mine 58 drove or were pushed off the road at the start, 27 with this. With karts that pass through
// each other (MKW100_TEST_FAR_PAIRS=1), so that nobody is pushed, it was 41 and 0 (racers-1024.md, "Smaller fields").
//
// Init's f1 is how far to the side of the route the CPU drives. The game takes it from the grid column
// (start place modulo 3: left, middle, right of the route, a share of the point's width). In a grid as
// wide as the road that sent every row across itself at GO, so here it is the slot's own distance from
// the route; Init keeps it within the point's width. A slot whose straight way to the point ahead leaves the
// road has a goal of its own (StartGrid::FirstGoalAt), which goes over the target Init worked out.

#include "start_route.h"
#include "start_grid.h"
#include "battle_grid.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <array>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace start_route {

constexpr uint32_t kRacedata = 0x809BD728;     // scenario at +0x20: count (wbyte) at +0x24
constexpr uint32_t kKartManager = 0x809C18F8;  // Kart::Manager*: KartPlayer** at +0x20
constexpr uint32_t kKmpManager = 0x809BD6E8;   // KMP::Manager*: ENPH at +0xC, ENPT at +0x10
constexpr uint32_t kTrackerPoint = 0x8;        // u8: the ENPT point the CPU drives to
constexpr uint32_t kTrackerTarget = 0x14;      // Vec3: where exactly
constexpr uint32_t kStageRace = 2;

std::unordered_map<uint32_t, uint32_t> g_trackers;  // racer -> route tracker
std::unordered_map<uint32_t, uint32_t> g_watched;   // the same, kept during the race (MKW100_TEST_START_WATCH)
struct InitArgs { uint32_t r4; double f1; };
std::unordered_map<uint32_t, InitArgs> g_initArgs;  // tracker -> ENPTController::Init arguments
uint32_t g_setFor = 0;                              // Raceinfo the points were last set for
bool g_logged = false;
MKW_SAVE_STATE(g_trackers, g_watched, g_initArgs, g_setFor, g_logged);

// MKW100_TEST_NO_START_ROUTE (tests): leave the game's start points alone.
bool Off() {
    static const bool off = std::getenv("MKW100_TEST_NO_START_ROUTE") != nullptr;
    return off;
}

bool Ram(uint32_t a) { return Memory::IsObjectRam(a); }
uint32_t Raw(uint32_t section, uint32_t index) { return Memory::Read32(Memory::Read32(Memory::Read32(section) + index * 4)); }

// A racer's Kart::Physics: position at +0x68, the velocity gravity and pushes add to at +0x74. 0 without one.
uint32_t KartPhysics(uint32_t racer) {
    const uint32_t manager = Memory::Read32(kKartManager);
    if (!Ram(manager)) return 0;
    const uint32_t karts = Memory::Read32(manager + 0x20);
    if (!Ram(karts)) return 0;
    const uint32_t kart = Memory::Read32(karts + 4 * racer);
    if (!Ram(kart)) return 0;
    const uint32_t pointers = Memory::Read32(kart);
    if (!Ram(pointers)) return 0;
    const uint32_t body = Memory::Read32(pointers + 8);
    if (!Ram(body)) return 0;
    const uint32_t holder = Memory::Read32(body + 0x90);
    if (!Ram(holder)) return 0;
    const uint32_t physics = Memory::Read32(holder + 4);
    return Ram(physics) ? physics : 0;
}

bool KartPosition(uint32_t racer, float& x, float& y, float& z) {
    const uint32_t physics = KartPhysics(racer);
    if (physics == 0) return false;
    x = Memory::ReadFloat32(physics + 0x68);
    y = Memory::ReadFloat32(physics + 0x6C);
    z = Memory::ReadFloat32(physics + 0x70);
    return true;
}

// Kart::State +4, bit 18: a wheel or the body on a floor.
uint32_t KartState(uint32_t racer) {
    const uint32_t state = Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(kKartManager) + 0x20) + 4 * racer)) + 4);
    return Ram(state) ? state : 0;
}
bool StateOnGround(uint32_t state) { return state != 0 && (Memory::Read32(state + 4) & 0x40000) != 0; }
bool OnGround(uint32_t racer) { return StateOnGround(KartState(racer)); }

struct Route {
    std::vector<float> x, y, z;
    std::vector<uint32_t> next;  // the point after each one (first next path for a path's last point)
    MKW_SAVE_STATE_FIELDS(x, y, z, next)
};

bool LoadRoute(Route& route) {
    const uint32_t kmp = Memory::Read32(kKmpManager);
    if (!Ram(kmp)) return false;
    const uint32_t points = Memory::Read32(kmp + 0x10), paths = Memory::Read32(kmp + 0xC);
    if (!Ram(points) || !Ram(paths)) return false;
    const uint32_t count = Memory::Read16(points + 4), groups = Memory::Read16(paths + 4);
    if (count == 0 || count > 255 || groups == 0) return false;
    route.x.resize(count); route.y.resize(count); route.z.resize(count); route.next.assign(count, 0);
    for (uint32_t i = 0; i < count; ++i) {
        // A point's holder starts with a vtable, its record is at +4 (a path's at +0). Read at +0 until 23.12.2026, so
        // a CPU that stood on no road grid got any point; MKW100_TEST_START_COLUMNS keeps that, to compare.
        static const uint32_t record = std::getenv("MKW100_TEST_START_COLUMNS") ? 0 : 4;
        const uint32_t raw = Memory::Read32(Memory::Read32(Memory::Read32(points) + 4 * i) + record);
        route.x[i] = Memory::ReadFloat32(raw);
        route.y[i] = Memory::ReadFloat32(raw + 4);
        route.z[i] = Memory::ReadFloat32(raw + 8);
        route.next[i] = i + 1 < count ? i + 1 : 0;
    }
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t group = Raw(paths, g);
        const uint32_t start = Memory::Read8(group), length = Memory::Read8(group + 1);
        if (length == 0 || start + length > count) continue;
        const uint32_t to = Memory::Read8(group + 8);  // first next path, 0xFF for none
        route.next[start + length - 1] = to < groups ? Memory::Read8(Raw(paths, to)) : 0;
    }
    return true;
}

uint32_t PointAhead(const Route& route, float x, float y, float z) {
    uint32_t nearest = 0;
    float best = 3.4e38f;
    for (uint32_t i = 0; i < route.x.size(); ++i) {
        const float dx = route.x[i] - x, dy = route.y[i] - y, dz = route.z[i] - z;
        const float d = dx * dx + dy * dy + dz * dz;
        if (d < best) { best = d; nearest = i; }
    }
    // Past the nearest point (towards the next one) already: drive to the next.
    const uint32_t n = route.next[nearest];
    const float ax = route.x[n] - route.x[nearest], az = route.z[n] - route.z[nearest];
    const float kx = x - route.x[nearest], kz = z - route.z[nearest];
    return ax * kx + az * kz > 0 ? n : nearest;
}

Route g_route;
std::vector<uint16_t> g_chosen;  // per racer: the point, +0x100 with its lane's offset, +0x200 with a goal of its own; 0xFFFF not chosen yet
MKW_SAVE_STATE(g_route, g_chosen);

} // namespace start_route

// The route tracker's start point (tracker r3, racer r4).
extern "C" void StartRoute_SetStart_8073c5f8(CpuContext* ctx) {
    const uint32_t tracker = ctx->gpr[3], racer = ctx->gpr[4];
    MKW_GUEST_NEXT(8073C5F8)(ctx);
    if (start_route::Off()) return;
    start_route::g_trackers[racer] = tracker;
    // A new race sets its trackers up: nothing chosen for the last one counts any more. One left before GO never came to
    // stage 2, and the next one's Raceinfo can be at the same address.
    start_route::g_setFor = 0;
}
REGISTER_NATIVE_WRAPPER_AS(0x8073C5F8, StartRoute_SetStart_8073c5f8, "StartRoute_SetStart_8073c5f8");

// AI::ENPTController::Init(tracker r3, u8 r4, float f1).
extern "C" void StartRoute_Init_8073c644(CpuContext* ctx) {
    if (!start_route::Off()) start_route::g_initArgs[ctx->gpr[3]] = {ctx->gpr[4], ctx->fpr[1].d};
    MKW_GUEST_NEXT(8073C644)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8073C644, StartRoute_Init_8073c644, "StartRoute_Init_8073c644");

namespace StartRoute {
void RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    namespace sr = start_route;
    if (sr::g_trackers.empty()) return;
    const uint32_t stage = Memory::Read32(raceinfo + 0x28);
    if (stage >= sr::kStageRace) {
        // Racing: the next race records its own trackers (this race's are freed with its scene).
        sr::g_setFor = 0;
        if (std::getenv("MKW100_TEST_START_WATCH") != nullptr) sr::g_watched = sr::g_trackers;
        sr::g_trackers.clear();
        sr::g_initArgs.clear();
        return;
    }
    const uint32_t racedata = Memory::Read32(sr::kRacedata);
    if (!sr::Ram(racedata)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24);
    // In a battle the game takes the route point that belongs to the racer's start point (0x80536828), and OnRoad still tells of the
    // last race that had a road grid.
    if (racers <= 12 || BattleGrid::IsBattle(racedata)) return;
    if (racers <= 0xFF && !StartGrid::OnRoad()) return;
    if (sr::g_setFor != raceinfo) {
        sr::g_route = sr::Route{};
        if (!sr::LoadRoute(sr::g_route)) return;
        sr::g_chosen.assign(racers, 0xFFFF);
        sr::g_setFor = raceinfo;
        RT_LOGF("start-route", "%zu route trackers, %zu route points\n", sr::g_trackers.size(),
                sr::g_route.x.size());
    }
    uint32_t moved = 0, unchanged = 0, badTracker = 0, noPosition = 0, reinit = 0;
    // In a first race racer i starts in place racers - i: racers 1 to 11 are in the last row, next to the
    // player, and need their point like everyone else (until 23.12.2026 they were taken for the first row
    // and left on point 0).
    // MKW100_TEST_START_SKIP12: as before, to compare results.
    static const uint32_t skipped = std::getenv("MKW100_TEST_START_SKIP12") ? 12 : 0;
    // MKW100_TEST_START_COLUMNS: the game's offset, to compare.
    static const bool lanes = std::getenv("MKW100_TEST_START_COLUMNS") == nullptr;
    // Init below draws from the race's random numbers, so the order counts. From the last racer to the first: that is how
    // libc++'s unordered_map gave them (Windows and Mac) when this went through the map itself; another library may not.
    for (uint32_t racer = racers; racer-- > skipped;) {
        const auto found = sr::g_trackers.find(racer);
        if (found == sr::g_trackers.end()) continue;
        const uint32_t tracker = found->second;
        if (!sr::Ram(tracker) || Memory::Read32(tracker + 0x30) != racer) { ++badTracker; continue; }
        // Chosen again every frame: the karts stand on the grid only once the intro has placed them
        // (on the first frames of the scene every CPU's point ahead was point 0).
        float x, y, z;
        if (!sr::KartPosition(racer, x, y, z)) { ++noPosition; continue; }
        StartGrid::FirstGoal goal;
        const uint32_t start = WideBytes::Read(PlayerSlots::PlayerAddress(racedata, racedata + 0x20, racer) + 0xE1);
        const bool onGrid = StartGrid::FirstGoalAt(StartGrid::SlotOf(start, racers), x, y, z, goal);
        const uint8_t point = uint8_t(onGrid && goal.point < sr::g_route.x.size() ? goal.point : sr::PointAhead(sr::g_route, x, y, z));
        const uint16_t chosen = uint16_t(point | (onGrid && lanes ? goal.own ? 0x300 : 0x100 : 0));
        if (chosen == sr::g_chosen[racer]) { ++unchanged; continue; }
        ++moved;
        sr::g_chosen[racer] = chosen;
        Memory::Write8(tracker + sr::kTrackerPoint, point);
        const auto args = sr::g_initArgs.find(tracker);
        if (args != sr::g_initArgs.end()) {
            const CpuContext saved = *ctx;
            ctx->gpr[3] = tracker;
            ctx->gpr[4] = args->second.r4;
            ctx->fpr[1].d = (chosen & 0x100) != 0 ? goal.side : args->second.f1;
            ctx->lr = saved.lr;
            InvokeIndirectCpu(0x8073C644u, ctx);
            *ctx = saved;
            ++reinit;
            if ((chosen & 0x200) != 0) {
                Memory::WriteFloat32(tracker + sr::kTrackerTarget, goal.x);
                Memory::WriteFloat32(tracker + sr::kTrackerTarget + 4, goal.y);
                Memory::WriteFloat32(tracker + sr::kTrackerTarget + 8, goal.z);
            }
        }
    }
    static uint32_t s_reports = 0, s_stage = 0xFFFFFFFF;
    MKW_SAVE_STATE_OWN(s_reports, s_stage);
    if ((moved || badTracker || noPosition || stage != s_stage) && s_reports < 16) {
        ++s_reports;
        s_stage = stage;
        RT_LOGF("start-route", "stage %u: %u CPUs given another route point ahead (%u set up again), %u kept theirs, %u trackers not theirs, %u karts without a position\n",
                stage, moved, reinit, unchanged, badTracker, noPosition);
    }
}
} // namespace StartRoute

// Karts that start out of bounds: past 12 racers the grid (start_grid.cpp) keeps every slot inside
// the checkpoint quads, which are flat, so a slot can stand over a drop, water or a wall and the
// kart falls and respawns at the start line (seen at 1024 racers, GP race 2). For the first
// 20 seconds of a race past 12 racers, a kart that moves more than 1500 units in one frame is
// logged with its grid position; the count is logged at the end of that window.
namespace start_check {
// Race frames. MKW100_TEST_START_WINDOW=<frames>: longer, and every fall counts, not each racer's first one (what CPUs
// do on any lap, to compare the start with).
const uint32_t kWindow = [] { const char* t = std::getenv("MKW100_TEST_START_WINDOW"); return t ? uint32_t(std::atoi(t)) : 1200u; }();
const bool kEveryFall = std::getenv("MKW100_TEST_START_WINDOW") != nullptr;
constexpr float kJump = 1500.0f;
constexpr float kStanding = 1000.0f;
uint32_t g_raceinfo = 0, g_lastFrame = 0, g_count = 0, g_logged = 0;
bool g_done = false;
std::vector<std::array<float, 3>> g_last, g_first;
std::vector<std::array<float, 4>> g_road;  // where each racer last was on the ground, and the frame
std::vector<uint32_t> g_jumped;  // frame of the racer's last respawn, 0 for none
// Each racer's Kart::Physics and Kart::State, the same for the whole race. They lie behind five pointers and four, and with 10,000
// racers following them twice took 3.3 ms a step, for a check that only writes to the log.
struct KartAt {
    uint32_t physics, state;
    MKW_SAVE_STATE_FIELDS(physics, state)
};
std::vector<KartAt> g_karts;
bool g_placesLogged = false;
MKW_SAVE_STATE(g_raceinfo, g_lastFrame, g_count, g_logged, g_done, g_last, g_first, g_road, g_jumped, g_karts, g_placesLogged);

// MKW100_TEST_START_WATCH="x y z radius": every racer on that stretch of road, every 4 frames.
bool Watched(float x, float y, float z) {
    static const std::array<float, 4> at = [] {
        std::array<float, 4> v{0, 0, 0, 0};
        if (const char* t = std::getenv("MKW100_TEST_START_WATCH")) std::sscanf(t, "%f %f %f %f", &v[0], &v[1], &v[2], &v[3]);
        return v;
    }();
    return at[3] > 0 && std::hypot(x - at[0], z - at[2]) < at[3] && std::fabs(y - at[1]) < at[3];
}

// Past 12 racers, once per race as the countdown starts: every racer's place against the one it starts
// in. The grid gives its places out in the counter's order (start_grid.cpp), so only a kart that rolled a little on its slot
// is a place or two off; more than that and the game sees them elsewhere on the lap than the grid put them (the last 260 of
// 10240 were 1st to 260th, race_laps.cpp).
void LogPlaces(uint32_t raceinfo, uint32_t racedata, uint32_t racers) {
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    uint32_t any = 0, few = 0, misplaced = 0, most = 0, mostRacer = 0, crossed = 0, ownStart = 0, ownPlace = 0;
    for (uint32_t r = 0; r < racers; ++r) {
        const uint32_t player = Memory::Read32(players + 4 * r);
        const uint32_t start = WideBytes::Read(PlayerSlots::PlayerAddress(racedata, racedata + 0x20, r) + 0xE1);
        const uint32_t set = StartGrid::PlaceOf(start, racers), place = WideBytes::Read(player + 0x20);
        const uint32_t off = place > set ? place - set : set - place;
        any += off > 0;
        few += off > 5;
        misplaced += off > 50;
        if (off > most) { most = off; mostRacer = r; }
        crossed += int16_t(Memory::Read16(player + 0x24)) > 0;
        if (r == 0) { ownStart = set; ownPlace = place; }
    }
    RT_LOGF("start-check", "places at the countdown: %u racers, racer 0 starts %u and is %u; %u racers are more than 50 places off their start, at most %u (racer %u), %u count as over the line; %u are off at all, %u by more than 5\n",
            racers, ownStart, ownPlace, misplaced, most, mostRacer, crossed, any, few);
}

// MKW100_START_TRACE=<racers, by comma>: their positions every 10 updates from the pan over the grid to frame 460.
void Trace(uint32_t racers, uint32_t stage, uint32_t frame) {
    static const std::vector<uint32_t> traced = [] {
        std::vector<uint32_t> list;
        for (const char* text = std::getenv("MKW100_START_TRACE"); text && *text;) {
            char* end = nullptr;
            const unsigned long racer = std::strtoul(text, &end, 10);
            if (end == text) break;
            list.push_back(uint32_t(racer));
            text = *end ? end + 1 : end;
        }
        return list;
    }();
    static uint32_t s_updates = 0;
    MKW_SAVE_STATE_OWN(s_updates);
    if (traced.empty() || ++s_updates % 10 != 0) return;
    for (const uint32_t r : traced) {
        float x, y, z;
        if (r >= racers || !start_route::KartPosition(r, x, y, z)) continue;
        RT_LOGF("start-trace", "stage %u frame %u racer %u (%.0f, %.0f, %.0f)%s\n", stage, frame, r, x, y, z, start_route::OnGround(r) ? "" : ", in the air");
    }
}

// The pan over the grid and the countdown (stages 0 and 1). g_placed: where each kart was put.
bool g_waiting = false;
std::vector<std::array<float, 3>> g_placed;
MKW_SAVE_STATE(g_waiting, g_placed);

// A kart put down on a banked stretch of the road can get a push from the slope, and until GO a kart falls at only 1.3 units a
// frame: on DS Yoshi Falls four light bikes of 512 floated off the inner edge of a bend at 15 units a frame and dropped at GO
// (23.12.2026). The game's own grids are 12 places on a straight. On the road grid a kart stays within kHold of its place until GO,
// from 13 racers on; until 1.2.0 past 255, and of 255 racers 79 moved more than 100 units on all 32 courses together, up to 1,865 on
// Wario's Gold Mine. MKW100_TEST_START_SLIDE lets them go.
constexpr float kHold = 60.0f;

void BeforeGo(uint32_t racers, bool battle) {
    namespace sr = start_route;
    if (!g_waiting || g_placed.size() != racers) {
        g_waiting = true;
        g_placed.assign(racers, {0, 0, 0});
        for (uint32_t r = 0; r < racers; ++r) sr::KartPosition(r, g_placed[r][0], g_placed[r][1], g_placed[r][2]);
        return;
    }
    static const bool slide = std::getenv("MKW100_TEST_START_SLIDE") != nullptr;
    if (slide || battle || !StartGrid::OnRoad()) return;
    for (uint32_t r = 0; r < racers; ++r) {
        const uint32_t physics = sr::KartPhysics(r);
        if (physics == 0) continue;
        const float dx = Memory::ReadFloat32(physics + 0x68) - g_placed[r][0], dz = Memory::ReadFloat32(physics + 0x70) - g_placed[r][2];
        const float moved = float(std::sqrt(double(dx) * double(dx) + double(dz) * double(dz)));  // the same on every system, as GridHypot
        if (moved <= kHold) continue;
        Memory::WriteFloat32(physics + 0x68, g_placed[r][0] + dx * kHold / moved);
        Memory::WriteFloat32(physics + 0x70, g_placed[r][2] + dz * kHold / moved);
        Memory::WriteFloat32(physics + 0x74, 0);
        Memory::WriteFloat32(physics + 0x7C, 0);
    }
}

// At GO: how far the karts got from their places.
void LogMoved(uint32_t racedata, uint32_t racers) {
    namespace sr = start_route;
    uint32_t moved = 0, fell = 0, farthest = 0;
    float most = 0;
    for (uint32_t r = 0; r < racers && r < g_placed.size(); ++r) {
        float x, y, z;
        if (!sr::KartPosition(r, x, y, z)) continue;
        const auto& from = g_placed[r];
        const float distance = std::hypot(x - from[0], z - from[2]);
        moved += distance > 100;
        if (distance > most) { most = distance; farthest = r; }
        if (sr::OnGround(r) || (distance < 300 && std::fabs(y - from[1]) < 300)) continue;
        if (++fell > 12) continue;
        const uint32_t player = PlayerSlots::PlayerAddress(racedata, racedata + 0x20, r);
        RT_LOGF("start-check", "racer %u (character 0x%X, vehicle 0x%X) is off the road at GO: from (%.0f, %.0f, %.0f) to (%.0f, %.0f, %.0f)\n",
                r, Memory::Read32(player + 0xC), Memory::Read32(player + 8), from[0], from[1], from[2], x, y, z);
    }
    RT_LOGF("start-check", "before GO: %u of %u karts moved more than 100 units, the farthest %.0f (racer %u); %u are off the road\n",
            moved, racers, most, farthest, fell);
}
} // namespace start_check

// RaceinfoPlayer's setup (0x80534194), with every kart on the grid: its first checkpoint (+0xA, and the respawn point that goes
// with it, +0x21) is the first one outward from the start line whose quad holds the kart from above. The road grid of a big
// field goes round the lap, and on 17 of the 32 courses parts of the road pass over others (a quarter of the lap on
// Maple Treeway and GCN DK Mountain): a racer there could get the other road's checkpoint, and with it a place far from its
// own (33 of 512 on Rainbow Road, up to 240 places, 23.12.2026). On the road grid it is the one of the kart's own slot.
extern "C" void StartCheck_RacerSetup_80534194(CpuContext* ctx) {
    namespace sr = start_route;
    const uint32_t player = ctx->gpr[3];
    MKW_GUEST_NEXT(80534194)(ctx);
    start_check::g_waiting = false;  // a new race scene: BeforeGo notes the karts' places anew
    const uint32_t racedata = Memory::Read32(sr::kRacedata), kmp = Memory::Read32(sr::kKmpManager);
    if (!sr::Ram(racedata) || !sr::Ram(kmp)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24), racer = WideBytes::Read(player + 8);
    const uint32_t checkpoints = Memory::Read32(kmp + 0x20);
    float x, y, z;
    if (racers <= 12 || racer >= racers || BattleGrid::IsBattle(racedata) || !sr::Ram(checkpoints) || !sr::KartPosition(racer, x, y, z)) return;
    const uint32_t start = WideBytes::Read(PlayerSlots::PlayerAddress(racedata, racedata + 0x20, racer) + 0xE1);
    const uint32_t checkpoint = StartGrid::CheckpointAt(StartGrid::SlotOf(start, racers), x, z);
    if (checkpoint >= Memory::Read16(checkpoints + 4) || checkpoint == Memory::Read16(player + 0xA)) return;
    static uint32_t s_logged = 0;
    if (s_logged < 8) {
        ++s_logged;
        RT_LOGF("start-check", "racer %u starts in checkpoint %u, not %u (both hold it from above)\n", racer, checkpoint, Memory::Read16(player + 0xA));
    }
    Memory::Write16(player + 0xA, uint16_t(checkpoint));
    Memory::Write8(player + 0x21, Memory::Read8(sr::Raw(checkpoints, checkpoint) + 0x10));
}
REGISTER_NATIVE_WRAPPER_AS(0x80534194, StartCheck_RacerSetup_80534194, "StartCheck_RacerSetup_80534194");

namespace StartCheck {
void RaceFrame(uint32_t raceinfo) {
    namespace sc = start_check;
    namespace sr = start_route;
    const uint32_t stage = Memory::Read32(raceinfo + 0x28), frame = Memory::Read32(raceinfo + 0x20);
    const uint32_t racedata = Memory::Read32(sr::kRacedata);
    if (!sr::Ram(racedata)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24);
    if (racers <= 12 || racers > PlayerSlots::kMaxPlayers) return;
    if (stage < 2) {
        sc::g_raceinfo = 0;
        sc::BeforeGo(racers, BattleGrid::IsBattle(racedata));
        sc::Trace(racers, stage, frame);
    } else if (sc::g_waiting) {
        sc::g_waiting = false;
        sc::LogMoved(racedata, racers);
    }
    if (stage == 0) { sc::g_placesLogged = false; return; }
    if (!sc::g_placesLogged) {
        sc::g_placesLogged = true;
        if (!BattleGrid::IsBattle(racedata)) sc::LogPlaces(raceinfo, racedata, racers);
    }
    if (stage < 2) return;
    if (sc::g_raceinfo != raceinfo || frame < sc::g_lastFrame) {
        sc::g_raceinfo = raceinfo;
        sc::g_done = false;
        sc::g_count = 0;
        sc::g_logged = 0;
        sc::g_last.assign(racers, {0, 0, 0});
        sc::g_jumped.assign(racers, 0);
        sc::g_first.assign(racers, {0, 0, 0});
        sc::g_road.assign(racers, {0, 0, 0, 0});
        sc::g_karts.assign(racers, {0, 0});
        for (uint32_t r = 0; r < racers; ++r) {
            float x, y, z;
            if (!sr::KartPosition(r, x, y, z)) continue;
            sc::g_last[r] = sc::g_first[r] = {x, y, z};
            sc::g_karts[r] = {sr::KartPhysics(r), sr::KartState(r)};
        }
    }
    sc::g_lastFrame = frame;
    if (sc::g_done) return;
    if (frame > sc::kWindow) {
        sc::g_done = true;
        uint32_t standing = 0;
        for (uint32_t r = 0; r < racers; ++r) {
            float x, y, z;
            if (!sr::KartPosition(r, x, y, z)) continue;
            if (std::hypot(x - sc::g_first[r][0], z - sc::g_first[r][2]) >= sc::kStanding) continue;
            if (++standing <= 12) {
                RT_LOGF("start-check", "racer %u stands at (%.0f, %.0f, %.0f), started at (%.0f, %.0f, %.0f)%s\n", r, x, y, z,
                        sc::g_first[r][0], sc::g_first[r][1], sc::g_first[r][2], sc::g_jumped[r] ? ", respawned" : "");
            }
        }
        RT_LOGF("start-check", "%u racers: %u respawned in the first %u frames, %u stand within %.0f units of their slot\n",
                racers, sc::g_count, sc::kWindow, standing, sc::kStanding);
        return;
    }
    if (frame <= 460) sc::Trace(racers, stage, frame);
    for (uint32_t r = 0; r < racers; ++r) {
#if defined(__clang__) || defined(__GNUC__)
        if (r + 12 < racers) {
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + sc::g_karts[r + 12].physics + 0x68);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + sc::g_karts[r + 12].state + 4);
        }
#endif
        const uint32_t physics = sc::g_karts[r].physics;
        if (physics == 0) continue;
        const float x = Memory::ReadFloat32(physics + 0x68), y = Memory::ReadFloat32(physics + 0x6C), z = Memory::ReadFloat32(physics + 0x70);
        auto& last = sc::g_last[r];
        const float dx = x - last[0], dy = y - last[1], dz = z - last[2];
        if ((!sc::g_jumped[r] || (sc::kEveryFall && frame > sc::g_jumped[r] + 60)) && std::sqrt(dx * dx + dy * dy + dz * dz) > sc::kJump) {
            sc::g_jumped[r] = frame;
            ++sc::g_count;
            if (sc::g_logged++ < (sc::kEveryFall ? 2000u : 120u)) {
                const uint32_t player = PlayerSlots::PlayerAddress(racedata, racedata + 0x20, r);
                const auto& first = sc::g_first[r];
                const auto& road = sc::g_road[r];
                RT_LOGF("start-check", "racer %u (grid %u) respawned at frame %u: from (%.0f, %.0f, %.0f) to (%.0f, %.0f, %.0f), started at (%.0f, %.0f, %.0f), last on the road at frame %.0f at (%.0f, %.0f, %.0f), way %.0f\n",
                        r, sr::Ram(player) ? WideBytes::Read(player + 0xE1) : 0, frame, last[0], last[1], last[2], x, y, z,
                        first[0], first[1], first[2], road[3], road[0], road[1], road[2], StartGrid::ClearAhead(StartGrid::SlotOf(sr::Ram(player) ? WideBytes::Read(player + 0xE1) : 0, racers)));
            }
        }
        if ((!sc::g_jumped[r] || (sc::kEveryFall && frame > sc::g_jumped[r] + 60)) && sr::StateOnGround(sc::g_karts[r].state)) sc::g_road[r] = {x, y, z, float(frame)};
        if (sc::Watched(x, y, z) && frame % 4 == 0) {
            const uint32_t state = Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(sr::kKartManager) + 0x20) + 4 * r)) + 4);
            const auto tracker = sr::g_watched.find(r);
            const uint32_t t = tracker == sr::g_watched.end() ? 0 : tracker->second;
            RT_LOGF("start-watch", "f%u r%u v%u at %.0f %.0f %.0f step %.1f %.1f %.1f flags %08X %08X to %u %.0f %.0f side %.0f\n", frame, r,
                    Memory::Read32(PlayerSlots::PlayerAddress(racedata, racedata + 0x20, r) + 8), x, y, z, dx, dy, dz, Memory::Read32(state + 4), Memory::Read32(state + 8),
                    t ? Memory::Read8(t + 0xA) : 0, t ? Memory::ReadFloat32(t + 0x14) : 0, t ? Memory::ReadFloat32(t + 0x1C) : 0, t ? Memory::ReadFloat32(t + 0x28) : 0);
        }
        last = {x, y, z};
    }
}
} // namespace StartCheck

// Lakitu::Player::StartRespawnAction(this, ...): which code sends a kart back (start-check above
// saw 53 far-back karts at 1024 racers respawned together right after the start). Past 12 racers,
// the first 24 calls are logged with their guest call chain.
extern "C" void StartCheck_LakituStartRespawn_807223a4(CpuContext* ctx) {
    static uint32_t logged = 0;
    const uint32_t racedata = Memory::Read32(start_route::kRacedata);
    if (logged < 24 && start_route::Ram(racedata) && WideBytes::Read(racedata + 0x24) > 12) {
        ++logged;
        uint32_t chain[6] = {ctx->lr, 0, 0, 0, 0, 0};
        uint32_t sp = ctx->gpr[1];
        for (int i = 1; i < 6; ++i) {
            if (sp < 0x80000000u || sp >= 0x81800000u) break;
            sp = Memory::Read32(sp);
            if (sp < 0x80000000u || sp >= 0x81800000u) break;
            chain[i] = Memory::Read32(sp + 4);
        }
        RT_LOGF("start-check", "respawn: lakitu 0x%08X r4 0x%X r5 0x%X from %08X %08X %08X %08X %08X %08X\n", ctx->gpr[3],
                ctx->gpr[4], ctx->gpr[5], chain[0], chain[1], chain[2], chain[3], chain[4], chain[5]);
    }
    MKW_GUEST_NEXT(807223A4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807223A4, StartCheck_LakituStartRespawn_807223a4, "StartCheck_LakituStartRespawn_807223a4");

// Kart::Collision::ActivateOOB(this, ...) (0x80573B00): the kart is out of the course and goes back
// 90 frames later. Its callers tell why: Kart::Collision::CheckTriggersAndOOB (0x80571634, a fall
// floor of the course collision), 0x80571D04 (a fall boundary AREA), 0x80571D98, or
// Kart::Collision::UpdateRespawn. Past 12 racers the first 24 calls are logged with the caller and
// the kart's +0x6C AREA index.
// MKW100_TEST_BOOSTS (cpu_way.cpp): every call for racer 0, and how many by reason for all. The game sends a computer racer back from
// 0x807456C0, the last step of its driver's recovery (AI vtable 0x808CB678): 0x80744DAC looks every 31 frames, and 15 looks in a row
// with less than 200 units between them are enough, on the road too; so are 600 frames of trying to get free (0x807451D8).
extern "C" void StartCheck_ActivateOOB_80573b00(CpuContext* ctx) {
    static const bool all = std::getenv("MKW100_TEST_BOOSTS") != nullptr;
    if (all && start_route::Ram(ctx->gpr[3])) {
        uint32_t chain[6]{}, sp = ctx->gpr[1];
        for (uint32_t& c : chain) {
            if (!start_route::Ram(sp)) break;
            sp = Memory::Read32(sp);
            if (!start_route::Ram(sp)) break;
            c = Memory::Read32(sp + 4);
        }
        const uint32_t self = ctx->gpr[3], link = Memory::Read32(self + 4), manager = Memory::Read32(0x809C18F8);
        const uint32_t karts = start_route::Ram(manager) ? Memory::Read32(manager + 0x20) : 0, kart = start_route::Ram(karts) ? Memory::Read32(karts) : 0;
        const bool stuck = ctx->lr == 0x807456E8 || chain[0] == 0x807456E8 || chain[1] == 0x807456E8, you = start_route::Ram(kart) && Memory::Read32(kart) == link;
        static uint32_t calls = 0, sent = 0;
        ++calls;
        sent += stuck;
        if (you || calls % 500 == 0) {
            RT_LOGF("boosts", "%s out of course%s: lr %08X from %08X %08X %08X %08X %08X, area %d, collision %08X %08X %08X; so far %u of all karts, %u by the driver's recovery\n",
                    you ? "racer 0" : "a kart", stuck ? " (the driver's recovery: stuck)" : "", ctx->lr, chain[0], chain[1], chain[2], chain[3], chain[4],
                    int(int16_t(Memory::Read16(self + 0x6C))), Memory::Read32(self + 0x2C), Memory::Read32(self + 0x70), Memory::Read32(self + 0x74), calls, sent);
        }
    }
    static uint32_t logged = 0;
    const uint32_t racedata = Memory::Read32(start_route::kRacedata);
    if (logged < 24 && start_route::Ram(racedata) && WideBytes::Read(racedata + 0x24) > 12) {
        ++logged;
        const uint32_t self = ctx->gpr[3];
        uint32_t caller = 0;
        const uint32_t sp = ctx->gpr[1];
        if (sp >= 0x80000000u && sp < 0x81800000u) {
            const uint32_t back = Memory::Read32(sp);
            if (back >= 0x80000000u && back < 0x81800000u) caller = Memory::Read32(back + 4);
        }
        RT_LOGF("start-check", "out of course: collision 0x%08X r4 0x%X r5 0x%X lr %08X caller %08X area %d\n", self,
                ctx->gpr[4], ctx->gpr[5], ctx->lr, caller,
                start_route::Ram(self) ? int(int16_t(Memory::Read16(self + 108))) : -2);
    }
    MKW_GUEST_NEXT(80573B00)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80573B00, StartCheck_ActivateOOB_80573b00, "StartCheck_ActivateOOB_80573b00");
