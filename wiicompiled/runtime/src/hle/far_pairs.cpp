// mkw100: no kart-vs-kart collision between two karts both far from every camera.
//
// MKW100_TEST_FAR_PAIRS=<distance>: Kart::Collision::CheckKartCollision (0x8056F7F0, through
// teams.cpp's wrapper) is skipped for a pair when both karts are farther than <distance> from every
// screen's camera (ClipInfo per-screen squared distance, Player +0x6C, +0xC + 4 * screen), in races
// of more than 12. Everything else (driving, the course, items, AI) stays simulated, so far karts
// only lose bumping each other. A kart in a star, a mega mushroom or a Bullet Bill never counts as
// far: this check is also what makes those hit, and far CPUs' stars did not (r1k-star-w45). Kart-vs-kart is the one cost that grows with the square of the racer
// count (fps-limits.md), and at large counts most pairs are far from the camera.
//
// On by default (distance 3000) in races of LocalVs::kCrowdRacers (600) and more; until 28.12.2026 past 255. It saves 8-10% of the game
// thread at 1024 (nothing measurable at 512 and 750). With every kart solid everywhere, races jam from about 750 racers on: of 750 on
// Rainbow Road 104 had no lap after 150 seconds, of 600 14, of 504 2 (racers-1024.md). MKW100_TEST_FAR_PAIRS=0 turns it off; any other value sets the distance and
// applies past 12. Never online: each PC's camera differs, so lockstep peers would skip
// different pairs and desync.
//
// The search for the karts near a kart (entity_manager.cpp, FarPairs_Units) leaves those pairs out itself. Skipping them one by
// one in the wrapper cost more than everything else in a crowd: of the 14.7 million pairs a frame of 10240 racers in one heap, 98%
// were far from the camera, and they took 5 of the 5.5 seconds of that frame (23.12.2026).
//
// Near the camera, karts in a crowd pass through each other too. Far karts drive through each other, so they reach the camera in
// any number and on top of each other. Solid at once there, they threw each other into the air and piled up round the player, who
// stayed in it: 10240 racers on Rainbow Road, up to 950 karts within 3000 units, no way forward in 40 seconds (23.12.2026).
//
// A kart passes through others while it is in a crowd: kMany others are within kClose of it, or it is that close to a kart with so
// many (so that the edge of a crowd is no wall either). In races of 512 a kart has 0 to 2 others that close, 6 or more in the thick of
// a start; in the jam above 5 to 14 (Tests: MKW100_TEST_POSITIONS). It turns solid again once at most kFew are that close and none
// is within kRoom, where karts would be inside each other. A kart that comes near the camera, or has stood for a second (the player's
// too: then until it has driven for two seconds), is treated the same. Karts push each other from about 200 units on. Two karts pass
// through each other only if both are like that; everybody else is solid. Only where far pairs are skipped: from kCrowdRacers on, offline.
// With fewer, every kart is solid, near and far, so none can arrive inside another (the user, 28.12.2026).
//
// With computer racers on the same line that can last for the whole race: a train of karts inside each other (the user, 28.12.2026).
// So the F10 setting "Karts in a crowd" ([local_vs] crowd) has three ways:
//  - "push" (LocalVs::CrowdRule::Push): passing through is only for a jam (a kart that has stood for a second, or crawled for
//    kCrawlAfter frames in the thick of a crowd, until it has driven for two seconds) and for karts that come from far away. Those are
//    moved apart sideways, at most kPush units a frame, never up and never to where there is no floor, and are solid once no
//    other such kart is within kSolid. A dense crowd that drives bumps as usual. The computer racers also keep lanes of their own
//    across the road (FarPairs_Lane), so that they do not come as one block.
//  - "through": as described above.
//  - "solid" (the default since 28.12.2026): always solid near the camera.
// MKW100_TEST_CROWD=push|through|solid (or 0, as solid) overrides it; MKW100_TEST_LANES=0 leaves out the lanes. The [far-pairs] log
// counts the karts inside each other near the camera and how long that lasts, in the first two ways.
//
// So whom the camera films decides a little how a race goes: the same race filmed from another view (tv_camera.cpp) goes another way.
// --race-same-in-every-view measures from the player's kart and from the leader's instead of from the camera, whatever is filmed: for a
// race recorded once from each. The crowd view may then show karts that drive through each other.

#include "abi_bridge.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "local_vs.h"
#include "memory.h"
#include "netplay.h"
#include "hle/knockout.h"
#include "hle/race_studio.h"
#include "hle/start_grid.h"
#include "hle/tv_camera.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace {

bool Pair_InRam(uint32_t a) { return Memory::IsObjectRam(a); }

// Distance for a race of `racers`; 0: off.
float Pair_Distance(uint32_t racers) {
    static const char* const v = std::getenv("MKW100_TEST_FAR_PAIRS");
    if (Netplay::Active()) return 0.0f;
    if (RaceStudio::NoBumps()) return 1.0f;  // everybody is farther away than that
    if (v) return racers > 12 ? float(std::atof(v)) : 0.0f;
    if (racers < LocalVs::kCrowdRacers) return 0.0f;  // everybody is solid
    return LocalVs::LargeField() ? 1100.0f : 3000.0f;
}

// 1 for a kart that passes through others (far from every camera, or in a crowd), by its unit in the EntityManager's pool
// (entity_manager.cpp), which its pointers have at +0x4C.
std::vector<uint8_t> g_farUnits(65536);
std::vector<uint32_t> g_farSet;  // the units set in it
uint32_t g_farVersion = 0;       // counts the changes
MKW_SAVE_STATE(g_farUnits, g_farSet);
std::atomic<uint64_t> g_pairCalls{0}, g_pairSkipped{0}, g_pairLeftOut{0};  // karts may run on several threads

bool g_sameInEveryView = false;             // --race-same-in-every-view
constexpr float kCameraBehind = 700.0f;     // the camera is about this far from its kart: what is near it is near the kart, too

struct PairPoint { float x, y, z; };
// Where a kart is, from its unit; false if it has none.
bool Pair_Position(uint32_t players, uint32_t racer, PairPoint& at) {
    const uint32_t player = Memory::Read32(players + 4 * racer), pointers = Pair_InRam(player) ? Memory::Read32(player) : 0;
    const uint32_t unit = Pair_InRam(pointers) ? Memory::Read32(pointers + 0x4C) : 0;  // in the shadow window, not in the game's heaps
    const uint32_t position = unit != 0 ? Memory::Read32(unit) : 0;
    if (!Pair_InRam(position)) return false;
    at = {Memory::ReadFloat32(position), Memory::ReadFloat32(position + 4), Memory::ReadFloat32(position + 8)};
    return true;
}

constexpr float kStands = 5.0f;        // slower than this a kart stands
constexpr uint8_t kFreeAfter = 120;    // frames it has to drive then
constexpr float kRoom = 120.0f;        // karts on the start grid are 150 or more apart, karts inside each other less than 100
constexpr float kClose = 250.0f;
// MKW100_TEST_CROWD_SIZES=<many>,<few>,<stuck>,<alone> tries other ones.
struct CrowdSizes {
    uint32_t many = 6;    // others within kClose: a crowd
    uint32_t few = 2;     // no crowd any more
    uint32_t stuck = 60;  // frames a kart in a crowd has stood
    uint32_t alone = 60;  // and one with fewer others; both at most 255
};
const CrowdSizes& Crowd_Sizes() {
    static const CrowdSizes sizes = [] {
        CrowdSizes s;
        if (const char* v = std::getenv("MKW100_TEST_CROWD_SIZES")) {
            const int read = std::sscanf(v, "%u,%u,%u,%u", &s.many, &s.few, &s.stuck, &s.alone);
            s.stuck = std::clamp(s.stuck, 1u, 255u);
            s.alone = std::clamp(s.alone, 1u, 255u);
            RT_LOGF("far-pairs", "test: %d crowd sizes read: many %u, few %u, stuck %u, alone %u\n", read, s.many, s.few, s.stuck, s.alone);
        }
        return s;
    }();
    return sizes;
}
// The push apart. Driving is about 80 units a frame, so kPush bends a kart's way by three degrees.
constexpr float kCrawls = 20.0f;       // slower than this in the thick of a crowd: a jam
constexpr uint8_t kCrawlAfter = 40;    // frames of that
constexpr float kApart = 180.0f;       // so far apart they are moved
constexpr float kSolid = 150.0f;       // and from here on they are solid again
constexpr float kPush = 4.0f;          // units a frame at most
constexpr float kReach = 130.0f;       // so far to the side there has to be a floor
constexpr uint32_t kLookAgain = 8;     // frames that answer holds
constexpr uint32_t kMostLooks = 48;    // sides looked at in a frame
constexpr float kInside = 100.0f;      // karts nearer than this are inside each other

LocalVs::CrowdRule Crowd_Rule() {
    static const std::optional<LocalVs::CrowdRule> test = []() -> std::optional<LocalVs::CrowdRule> {
        const char* v = std::getenv("MKW100_TEST_CROWD");
        if (v == nullptr) return std::nullopt;
        if (v[0] == '0') return LocalVs::CrowdRule::Solid;
        return LocalVs::CrowdRuleOf(v);
    }();
    return test ? *test : LocalVs::Crowd();
}

struct CrowdKart {
    uint8_t stood = 0;     // frames in a row, up to CrowdSizes::alone
    uint8_t toDrive = 0;   // frames left to drive after having been stuck
    bool through = false;  // passes through others like it
    bool packed = false;   // in a crowd, or at the edge of one, a frame ago
    uint8_t sides = 0;     // there is a floor on its left (1), right (2)
    uint8_t looked[2] = {};  // frames that answer still holds, by side
    uint32_t seen = 0;     // the last frame it was near a camera, and where it was then
    float x = 0, z = 0;
    uint32_t inside = 0;   // frames in a row inside another kart
};
struct NearKart {
    uint32_t kart, unit;
    float x, y, z;
    bool hits;             // Pair_Hits
    uint32_t others = 0;   // within kClose
    bool room = true;      // none within kRoom
    bool edge = false;     // within kClose of a kart in a crowd
    // For the push apart:
    bool through = false;  // CrowdKart::through before this frame's answer
    bool apart = true;     // no other one that passes through is within kSolid
    uint32_t physics = 0;  // 0: not to be moved (in the air, at Lakitu's, in a cannon, hits)
    float dirX = 0, dirZ = 0;  // the way it drives, 0 if it hardly moves
    float push = 0;        // to its right
};
std::vector<CrowdKart> g_crowd;  // by kart
std::vector<NearKart> g_near;    // this frame's karts near a camera
uint32_t g_crowdNow = 0;
uint32_t g_crowdFrame = 0;       // counts FarPairs_Frame
MKW_SAVE_STATE(g_crowd, g_near, g_crowdNow, g_crowdFrame);

// For the log, since its last line.
struct CrowdCounts {
    uint32_t inside = 0, standing = 0, near = 0;  // karts, summed up over the frames
    uint32_t times = 0, longest = 0, long2 = 0;   // times a kart was inside others: how many, the longest, those over two seconds
    uint64_t frames = 0;                          // and how long together
    uint32_t pushed = 0, noFloor = 0, looks = 0;
};
CrowdCounts g_crowdCounts;
MKW_SAVE_STATE(g_crowdCounts);

// From GO on (before it everybody stands), once a frame for a kart: true while it is stuck.
// In the thick of a crowd crawling is enough for the push apart.
bool Crowd_Stuck(CrowdKart& c, uint32_t pointers, bool push) {
    const bool crawls = push && c.packed;
    const uint32_t movement = Memory::Read32(pointers + 0x28);
    if (!Pair_InRam(movement)) return false;
    const float speed = std::abs(Memory::ReadFloat32(movement + 0x20));
    g_crowdCounts.standing += speed < kStands;
    const uint8_t after = crawls ? kCrawlAfter : uint8_t(c.packed ? Crowd_Sizes().stuck : Crowd_Sizes().alone);
    if (speed < (crawls ? kCrawls : kStands)) {
        if (c.stood < after) ++c.stood;
        if (c.stood >= after) c.toDrive = kFreeAfter;
    } else {
        c.stood = 0;
        if (c.toDrive > 0) --c.toDrive;
    }
    return c.toDrive > 0;
}

// Every two karts of g_near (sorted by x) less than `most` apart.
template <class Visit>
void Crowd_Pairs(float most, Visit&& visit) {
    for (size_t i = 0; i < g_near.size(); ++i) {
        NearKart& a = g_near[i];
        for (size_t k = i + 1; k < g_near.size() && g_near[k].x - a.x < most; ++k) {
            NearKart& b = g_near[k];
            const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z, d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < most * most) visit(a, b, d2);
        }
    }
}

// Counts the karts close to each kart in g_near (sorts it by x).
void Crowd_Count() {
    std::sort(g_near.begin(), g_near.end(), [](const NearKart& a, const NearKart& b) { return a.x < b.x; });
    Crowd_Pairs(kClose, [](NearKart& a, NearKart& b, float d2) {
        ++a.others; ++b.others;
        if (d2 < kRoom * kRoom) a.room = b.room = false;
        if (a.through && b.through && d2 < kSolid * kSolid) a.apart = b.apart = false;
    });
    const uint32_t many = Crowd_Sizes().many;
    Crowd_Pairs(kClose, [many](NearKart& a, NearKart& b, float) {
        if (a.others >= many) b.edge = true;
        if (b.others >= many) a.edge = true;
    });
}

// Its Kart::Physics (position at +0x68) if the push apart may move this kart: on a floor, not at Lakitu's or in a cannon. Else 0.
uint32_t Crowd_Physics(uint32_t pointers) {
    const uint32_t state = Memory::Read32(pointers + 4);
    if (!Pair_InRam(state) || (Memory::Read32(state + 4) & 0x40010) != 0x40000 || (Memory::Read32(state + 8) & 0x10) != 0) return 0;
    const uint32_t body = Memory::Read32(pointers + 8), holder = Pair_InRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Pair_InRam(holder) ? Memory::Read32(holder + 4) : 0;
    return Pair_InRam(physics) ? physics : 0;
}

// Moves the karts that pass through each other apart, across their way: each takes half of what is missing to kApart, at most kPush.
void Crowd_PushApart(CpuContext* ctx) {
    Crowd_Pairs(kApart, [](NearKart& a, NearKart& b, float) {
        if (!a.through || !b.through) return;
        if (a.dirX * b.dirX + a.dirZ * b.dirZ < 0.5f) return;  // one of them stands, or their ways cross: that ends by itself
        const float wayX = a.dirX + b.dirX, wayZ = a.dirZ + b.dirZ, length = std::hypot(wayX, wayZ);
        const float rightX = -wayZ / length, rightZ = wayX / length;
        const float dx = b.x - a.x, dz = b.z - a.z;
        const float across = dx * rightX + dz * rightZ, along = (dx * wayX + dz * wayZ) / length;
        if (along * along >= kApart * kApart) return;
        const float missing = std::sqrt(kApart * kApart - along * along) - std::abs(across);
        if (missing <= 0) return;
        // Side by side to a unit: the lower number goes left, so that both sides are the same in every run.
        const bool right = std::abs(across) >= 1.0f ? across > 0 : b.kart > a.kart;
        const float half = 0.5f * missing;
        a.push += right ? -half : half;
        b.push += right ? half : -half;
    });
    uint32_t looks = kMostLooks;
    std::optional<KartScratch::Kept> kept;  // the game does not ask about these places
    for (NearKart& k : g_near) {
        if (k.push == 0 || k.physics == 0) continue;
        CrowdKart& c = g_crowd[k.kart];
        const uint32_t side = k.push > 0 ? 1 : 0;
        const float rightX = -k.dirZ, rightZ = k.dirX;
        if (c.looked[side] == 0) {
            if (looks == 0) continue;
            --looks;
            ++g_crowdCounts.looks;
            if (!kept) kept.emplace();
            const float reach = side ? kReach : -kReach;
            float floor;
            const bool there = StartGrid::FloorBelow(ctx, k.x + reach * rightX, k.y + 80.0f, k.z + reach * rightZ, 260.0f, floor);
            c.sides = uint8_t((c.sides & ~(1u << side)) | (uint32_t(there) << side));
            c.looked[side] = kLookAgain;
        }
        if ((c.sides >> side & 1) == 0) { ++g_crowdCounts.noFloor; continue; }
        const float push = std::clamp(k.push, -kPush, kPush);
        // The game's own collision with walls comes after this, as for a kart that drives there.
        Memory::WriteFloat32(k.physics + 0x68, Memory::ReadFloat32(k.physics + 0x68) + push * rightX);
        Memory::WriteFloat32(k.physics + 0x70, Memory::ReadFloat32(k.physics + 0x70) + push * rightZ);
        ++g_crowdCounts.pushed;
    }
}

// How many karts are inside each other now, and for how long each has been.
void Crowd_CountInside() {
    static std::vector<uint8_t> inside;
    inside.assign(g_crowd.size(), 0);
    Crowd_Pairs(kInside, [](NearKart& a, NearKart& b, float) {
        if (a.unit != 65535 && b.unit != 65535 && g_farUnits[a.unit] && g_farUnits[b.unit]) inside[a.kart] = inside[b.kart] = 1;
    });
    CrowdCounts& n = g_crowdCounts;
    n.near += uint32_t(g_near.size());
    for (size_t i = 0; i < g_crowd.size(); ++i) {
        CrowdKart& c = g_crowd[i];
        if (inside[i]) { ++c.inside; ++n.inside; continue; }
        if (c.inside == 0) continue;
        ++n.times;
        n.frames += c.inside;
        n.longest = std::max(n.longest, c.inside);
        n.long2 += c.inside > 120;
        c.inside = 0;
    }
}

uint32_t Pair_Unit(uint32_t pointers) {
    const uint32_t unit = (Memory::Read32(pointers + 0x4C) - ArrayOverflow::kEntityUnits) / 0x20;
    return std::min<uint32_t>(unit, 65535);  // no kart has the last one
}

// In a star (state +8), a mega mushroom or a Bullet Bill (+0xC), as CheckKartCollision reads them.
bool Pair_Hits(uint32_t pointers) {
    if (!Pair_InRam(pointers)) return false;
    const uint32_t state = Memory::Read32(pointers + 4);
    if (!Pair_InRam(state)) return false;
    return (Memory::Read32(state + 8) & 0x80000000u) != 0 || (Memory::Read32(state + 0xC) & 0x08008000u) != 0;
}

}  // namespace

bool FarPairs_ParseArgument(std::string_view arg) {
    if (arg != "--race-same-in-every-view") return false;
    g_sameInEveryView = true;
    return true;
}

bool FarPairs_SameInEveryView() { return g_sameInEveryView; }

void FarPairs_Reset() {
    for (const uint32_t unit : g_farSet) g_farUnits[unit] = 0;
    g_farSet.clear();
    ++g_farVersion;
}

// For a new EntityManager, whose units start over.
void FarPairs_NewRace() {
    FarPairs_Reset();
    g_crowd.assign(PlayerSlots::kMaxPlayers, CrowdKart{});
    g_crowdFrame = 0;
    g_crowdCounts = {};
}

// From kart_loops.cpp's wrapper of 0x8073C394, which a CPU asks at each route point how far from the middle of the road to drive.
// The game knows twelve places across the road and leaves a CPU where it is if all are taken, as they always are in a big field. It
// also cuts that distance to the road's width at each point, so a narrow stretch brings all onto the same line, and they stayed there.
// Here a CPU that was left where it is goes on towards a lane of its own, a share of the road's width, kLaneStep units a route point.
// `tracker`: AI::ENPTController, the racer at +0x30, half the width at +0x24, its distance at +0x28.
double FarPairs_Lane(uint32_t tracker, double place) {
    static const bool off = [] { const char* v = std::getenv("MKW100_TEST_LANES"); return v && v[0] == '0'; }();
    constexpr float kLaneStep = 150.0f, kShare = 0.8f;
    if (off || !WideBytes::Enabled() || Netplay::Active() || Crowd_Rule() != LocalVs::CrowdRule::Push) return place;
    const uint32_t rd = Memory::Read32(0x809BD728);
    if (!Pair_InRam(rd) || Pair_Distance(WideBytes::Read(rd + 0x24)) <= 0) return place;  // the same races as the rest
    const uint32_t raceinfo = Memory::Read32(0x809BD730);
    if (!Pair_InRam(raceinfo) || Memory::Read32(raceinfo + 0x28) < 2) return place;  // on the grid: start_route.cpp says where to
    const float own = Memory::ReadFloat32(tracker + 0x28), half = Memory::ReadFloat32(tracker + 0x24);
    if (float(place) != own) return place;  // the game found it a free place
    // Racers one after the other get lanes far from each other: steps of the golden ratio, in whole numbers.
    const uint32_t lane = Memory::Read32(tracker + 0x30) * 2654435769u >> 16;
    const float goal = half * kShare * (float(lane) / 32767.5f - 1.0f);
    return double(own + std::clamp(goal - own, -kLaneStep, kLaneStep));
}

// From far_cpu.cpp's Kart::Manager::Update wrapper, before the karts update.
void FarPairs_Frame(CpuContext* ctx, uint32_t mgr) {
    FarPairs_Reset();
    if (!Pair_InRam(mgr)) return;
    const uint32_t rd = Memory::Read32(0x809BD728);
    if (!Pair_InRam(rd)) return;
    const uint32_t racers = WideBytes::Read(rd + 0x24);
    float D = Pair_Distance(racers);
    if (D <= 0) return;
    const uint32_t players = Memory::Read32(mgr + 0x20);
    const uint32_t count = WideBytes::Read(mgr + 0x24);
    const uint32_t screens = std::clamp<uint32_t>(LocalVs::LocalPlayers(), 1, 4);
    const LocalVs::CrowdRule rule = Crowd_Rule();
    const bool crowd = rule != LocalVs::CrowdRule::Solid && !g_crowd.empty(), push = crowd && rule == LocalVs::CrowdRule::Push;
    ++g_crowdFrame;
    const uint32_t raceinfo = Memory::Read32(0x809BD730);
    const bool racing = Pair_InRam(raceinfo) && Memory::Read32(raceinfo + 0x28) >= 2;
    const bool grid = !racing && LocalVs::LargeField();
    // Without bumps everybody is far anyway.
    PairPoint from[2];
    uint32_t points = 0;
    if (g_sameInEveryView && !RaceStudio::NoBumps() && Pair_InRam(players) && Pair_InRam(raceinfo)) {
        points += Pair_Position(players, 0, from[points]);
        points += Pair_Position(players, TvCamera::Leader(raceinfo, std::min<uint32_t>(racers, PlayerSlots::kMaxPlayers)), from[points]);
        if (points > 0) D += kCameraBehind;
        if (static bool told = false; racing && !std::exchange(told, true)) {
            RT_LOGF("far-pairs", "the same race in every view: near is measured from %u karts%s\n", points, points == 0 ? ", so NOT: from the camera" : "");
        }
    }
    const auto passThrough = [](uint32_t unit) {
        g_farSet.push_back(unit);
        g_farUnits[unit] = 1;
        ++g_farVersion;
    };
    g_near.clear();
    g_crowdNow = 0;
    // How far the karts are, for choosing <distance>: counts past 3000 / 6000 / 10000 / 20000.
    static uint32_t frame = 0;
    MKW_SAVE_STATE_OWN(frame);
    uint32_t past[4] = {}, seen = 0;
    const float marks[4] = {3000, 6000, 10000, 20000};
    for (uint32_t i = 0; i < std::min<uint32_t>(count, PlayerSlots::kMaxPlayers); ++i) {
        const uint32_t player = Memory::Read32(players + 4 * i);
        if (!Pair_InRam(player)) continue;
        const uint32_t clip = Memory::Read32(player + 0x6C);
        if (!Pair_InRam(clip)) continue;
        float d2 = 1e30f;
        if (PairPoint at; points > 0 && Pair_Position(players, i, at)) {
            for (uint32_t p = 0; p < points; ++p) {
                const float dx = at.x - from[p].x, dy = at.y - from[p].y, dz = at.z - from[p].z;
                d2 = std::min(d2, dx * dx + dy * dy + dz * dz);
            }
        } else if (points == 0) {
            for (uint32_t s = 0; s < screens; ++s) d2 = std::min(d2, Memory::ReadFloat32(clip + 0xC + 4 * s));
        }
        ++seen;
        for (int k = 0; k < 4; ++k) past[k] += d2 > marks[k] * marks[k];
        const uint32_t pointers = Memory::Read32(player);
        if (!Pair_InRam(pointers)) continue;
        const uint32_t unit = Pair_Unit(pointers);
        if (unit == 65535) continue;
        if (grid || Knockout::Gone(i)) { passThrough(unit); continue; }
        const bool hits = Pair_Hits(pointers), away = d2 > D * D;
        if (away && !hits) passThrough(unit);
        if (!crowd) continue;
        CrowdKart& c = g_crowd[i];
        if ((racing && Crowd_Stuck(c, pointers, push)) || away) c.through = true;
        c.packed = false;
        if (d2 > (D + 200) * (D + 200)) continue;
        const uint32_t position = Memory::Read32(Memory::Read32(pointers + 0x4C));
        if (!Pair_InRam(position)) continue;
        g_near.push_back({i, away ? 65535 : unit, Memory::ReadFloat32(position), Memory::ReadFloat32(position + 4),
                          Memory::ReadFloat32(position + 8), hits});
        if (!push) continue;
        NearKart& k = g_near.back();
        k.through = c.through && !hits;
        k.physics = racing && k.through ? Crowd_Physics(pointers) : 0;
        for (uint8_t& frames : c.looked) if (frames > 0) --frames;
        const bool known = c.seen + 1 == g_crowdFrame;
        const float dx = k.x - c.x, dz = k.z - c.z, step = std::hypot(dx, dz);
        if (known && step > kStands && step < 400.0f) { k.dirX = dx / step; k.dirZ = dz / step; }
        if (!known) c.looked[0] = c.looked[1] = 0;
        c.seen = g_crowdFrame;
        c.x = k.x;
        c.z = k.z;
    }
    if (crowd) Crowd_Count();
    for (const NearKart& k : g_near) {
        CrowdKart& c = g_crowd[k.kart];
        if (k.unit == 65535) continue;  // away: done above
        const bool packed = k.edge || k.others >= Crowd_Sizes().many;
        c.packed = packed;
        if (racing && packed && !push) c.through = true;
        if (!c.through) continue;
        const bool free = push ? k.apart : !packed && k.room && k.others <= Crowd_Sizes().few;
        if (c.toDrive == 0 && free) { c.through = false; continue; }
        ++g_crowdNow;
        if (!k.hits) passThrough(k.unit);
    }
    if (push && racing) Crowd_PushApart(ctx);
    if (crowd && racing) Crowd_CountInside();
    if (++frame % 600 == 0) {
        if (const CrowdCounts& n = g_crowdCounts; crowd && racing) {
            RT_LOGF("far-pairs", "crowd (%s), a frame: %.1f karts near, %.1f inside others, %.1f of all standing; %u times inside others were over, %.0f frames on average, the longest %u, %u of more than 120; %u pushes, %u not made without a floor, %u looks\n",
                    push ? "push" : "through", n.near / 600.0, n.inside / 600.0, n.standing / 600.0, n.times,
                    n.times ? double(n.frames) / n.times : 0.0, n.longest, n.long2, n.pushed, n.noFloor, n.looks);
        }
        g_crowdCounts = {};
        RT_LOGF("far-pairs", "karts %u, far %zu; past 3000/6000/10000/20000: %u/%u/%u/%u; pair checks %llu, skipped %llu (%.1f%%); %llu left out of the search; %u of %zu near ones in a crowd\n",
                seen, g_farSet.size(), past[0], past[1], past[2], past[3], (unsigned long long)g_pairCalls,
                (unsigned long long)g_pairSkipped, g_pairCalls ? 100.0 * double(g_pairSkipped) / double(g_pairCalls) : 0.0,
                (unsigned long long)g_pairLeftOut, g_crowdNow, g_near.size());
    }
}

// For the search from a kart's unit: 1 by unit number for the karts that pass through others, null if this kart is not one (it
// gets all of them then).
const uint8_t* FarPairs_Units(uint32_t unit) { return unit < g_farUnits.size() && g_farUnits[unit] ? g_farUnits.data() : nullptr; }

// Another number whenever the karts in it are others.
uint32_t FarPairs_Version() { return g_farVersion; }

void FarPairs_LeftOut(uint32_t pairs) { g_pairLeftOut.fetch_add(pairs, std::memory_order_relaxed); }

// ScnMgrRace::CalcSelf, after a step: the game leaves ClipInfoMgr::Update out when the step gets no picture (30 FPS rendering), and
// the camera distances stay those of the step before. Karts near the border were solid or not one step late then, so a race of
// kCrowdRacers and more went another way than with every step drawn, and a third way when the first picture was the other one.
// Where the distances decide that, they are brought up to date on every step.
extern "C" void FarPairs_CameraDistances_805b1c78(CpuContext* ctx) {
    MKW_GUEST_NEXT(805B1C78)(ctx);
    if (!LocalVs::SimulationOnlyTick() || g_sameInEveryView || RaceStudio::NoBumps()) return;
    const uint32_t rd = Memory::Read32(0x809BD728), clips = Memory::Read32(0x809C2EF8);
    if (!Pair_InRam(rd) || !Pair_InRam(clips) || Pair_Distance(WideBytes::Read(rd + 0x24)) <= 0) return;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = clips;
    InvokeIndirectCpu(0x80787774, ctx);
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x805B1C78, FarPairs_CameraDistances_805b1c78, "FarPairs_CameraDistances_805b1c78");

// From teams.cpp's CheckKartCollision wrapper: r3 Kart::Collision (own kart pointers +4), r4 the
// other kart (its pointers +0). True: skip the check.
bool FarPairs_Skip(uint32_t collision, uint32_t other) {
    if (Pair_InRam(other) && Knockout::GoneKart(other)) return true;
    if (g_farSet.empty()) return false;
    g_pairCalls.fetch_add(1, std::memory_order_relaxed);
    if (!Pair_InRam(collision) || !Pair_InRam(other)) return false;
    const uint32_t own = Memory::Read32(collision + 4), its = Memory::Read32(other);
    const bool skip = Pair_InRam(own) && Pair_InRam(its) && g_farUnits[Pair_Unit(own)] && g_farUnits[Pair_Unit(its)];
    if (skip) g_pairSkipped.fetch_add(1, std::memory_order_relaxed);
    return skip;
}
