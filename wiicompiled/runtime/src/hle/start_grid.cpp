// mkw100: start grid positions for more than 12 karts.
//
// KMP::Holder<KTPT>::CalcCoordinates (0x80514B24: holder, Vec3* pos, Vec3* rot, rank 1-based,
// player count) places a kart on the grid from two static byte tables [count - 1][12] in StaticR
// (0x8088F8E8: lateral column per rank, its first entry the field's width; +0x90: row per rank).
// Up to 12 karts the grid is 3 per row over 4 rows, rank 1 in front, columns -10 -2 6 -6 2 10
// repeating. With more karts the tables are read past their end (24 karts: racers 12, 14, 16, 18
// and 22 started thousands of units off the course, never moved and got no finish time).
//
// For more than 12 karts the 12-kart grid repeats in blocks of 12: rank r takes the 12-kart slot
// of rank (r - 1) % 12 + 1 in block (r - 1) / 12, and the game's own function computes the slot.
// Blocks sit in block rows, each one block depth behind the last (4 kart rows, twice the step
// from rank 1 to rank 7, slope included), and side by side within a block row, one block width
// apart (the 12-kart grid's 6 columns, so the column spacing carries on). Block 0 is the 12-kart
// grid; later blocks take the next placement, row by row and outwards from the middle, alternating
// sides, whose 12 slots all lie inside the course's checkpoint quads (CKPT) with a margin each
// side. Stacked straight back, 100 karts filled 9 block rows, the last 46,000 units behind the
// start and past course 0x08's start straight onto two narrow split paths; the race took 7,326
// frames, the slowest kart 2:04.7. Side by side they take 3 block rows of 4 on that straight,
// 16,000 units back at most: 5,932 frames, slowest 1:42.9 (M5 Pro, `--lockstep`).
// Checkpoint quads are flat, so a gap or level change inside one is not seen; a course whose
// checkpoints leave no room falls back to straight block rows. Up to 12 karts the game's function
// runs unchanged.

#include "start_grid.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "boot_race.h"
#include "hle/chaos.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t kGridKarts = 12;
constexpr uint32_t kGridCalcCoordinates = 0x80514B24;
constexpr uint32_t kGridFrontRank = 1;     // column -10, row 0 of the 12-kart grid
constexpr uint32_t kGridThirdRowRank = 7;  // column -10, row 2
constexpr uint32_t kGridColumns = 6;       // columns -10 -6 -2 2 6 10
constexpr uint32_t kGridFrame = 0x20;      // guest stack bytes for one Vec3 output
// Blocks tried per block row: the middle one and up to 4 each side. Course 0x08 fits 4.
constexpr int kGridMaxSide = 4;
// Block rows tried before falling back to straight rows: 100 karts need 9 blocks, 1024 karts 86.
constexpr uint32_t kGridMaxRows = 96;
// Room kept between a slot and a checkpoint quad's side, about a kart's width.
constexpr float kGridMargin = 300.0f;

// KMP (Pulsar KMP/KMPManager.hpp, KMP/CKPT.hpp)
constexpr uint32_t kKmpManager = 0x809BD6E8;  // KMP::Manager::sInstance
constexpr uint32_t kKmpCkptSection = 0x20;    // Section<CKPT>*: Holder** at +0, u16 count at +4
constexpr uint32_t kKmpCkphSection = 0x1C;    // the same of the checkpoint groups (CKPH), f32 1 / how many deep they go at +0xC
constexpr uint32_t kKtptRotation = 0xC;       // KTPT: Vec3 position, Vec3 rotation (degrees)
constexpr uint32_t kCkptRight = 0x8;          // CKPT: Vec2 left (x, z), Vec2 right
constexpr uint32_t kCkptNext = 0x13;          // u8, 0xFF on the last checkpoint
constexpr float kGridPi = 3.14159265358979f;

// The maths library's float functions differ in the last bit between systems: at 2,500 racers on Luigi Circuit the Mac's grid was not
// the one of Windows (30.12.2026). GridHypot uses only operations that every system rounds the same way. The other three in double and
// rounded to float at the end agree too, except when a result lies almost exactly between two floats. Use these in this file
// instead of std::hypot, std::atan2, std::sin and std::cos.
float GridHypot(float a, float b) { return float(std::sqrt(double(a) * double(a) + double(b) * double(b))); }
float GridAtan2(float a, float b) { return float(std::atan2(double(a), double(b))); }
float GridSin(float a) { return float(std::sin(double(a))); }
float GridCos(float a) { return float(std::cos(double(a))); }

using GridVec = std::array<float, 3>;

GridVec ReadVec(uint32_t address) {
    return {Memory::ReadFloat32(address), Memory::ReadFloat32(address + 4), Memory::ReadFloat32(address + 8)};
}

float Cross(float ax, float az, float bx, float bz, float px, float pz) {
    return (bx - ax) * (pz - az) - (bz - az) * (px - ax);
}

// Whether (x, z) lies in a checkpoint quad: checkpoint i's left and right points and its next one's.
bool OnCourse(uint32_t section, float x, float z) {
    if (section == 0) {
        return false;
    }
    const uint32_t count = Memory::Read16(section + 4);
    const uint32_t holders = Memory::Read32(section);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t raw = Memory::Read32(Memory::Read32(holders + i * 4));
        uint32_t next = Memory::Read8(raw + kCkptNext);
        next = next >= count ? 0 : next;
        const uint32_t to = Memory::Read32(Memory::Read32(holders + next * 4));
        const float qx[4] = {Memory::ReadFloat32(raw), Memory::ReadFloat32(raw + kCkptRight),
                             Memory::ReadFloat32(to + kCkptRight), Memory::ReadFloat32(to)};
        const float qz[4] = {Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + kCkptRight + 4),
                             Memory::ReadFloat32(to + kCkptRight + 4), Memory::ReadFloat32(to + 4)};
        bool negative = false;
        bool positive = false;
        for (int e = 0; e < 4; ++e) {
            const float side = Cross(qx[e], qz[e], qx[(e + 1) % 4], qz[(e + 1) % 4], x, z);
            negative = negative || side < 0.0f;
            positive = positive || side > 0.0f;
        }
        if (!(negative && positive)) {
            return true;
        }
    }
    return false;
}

// The checkpoint quads as the game links them: KMP::Holder<CKPT> has its record at +0, u16 next holders at +4 (one every
// 0x18 bytes from +0x38), u16 previous ones at +6 (from +0x20), its index at +0x1A. OnCourse above takes the record's own
// "next", which a path's last checkpoint does not have: it made quads across the course from there to checkpoint 0
// and left holes where paths split and join.
constexpr uint32_t kNoCheckpoint = 0xFFFF;

class Checkpoints {
public:
    explicit Checkpoints(uint32_t section) {
        if (section == 0) return;
        const uint32_t count = Memory::Read16(section + 4), holders = Memory::Read32(section);
        next_.resize(count);
        previous_.resize(count);
        ReadShares(count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t holder = Memory::Read32(holders + 4 * i), raw = Memory::Read32(holder);
            for (uint32_t k = 0; k < std::min<uint32_t>(6, Memory::Read16(holder + 4)); ++k) {
                const uint32_t to = Memory::Read32(holder + 0x38 + 0x18 * k);
                if (to == 0 || Memory::Read16(to + 0x1A) >= count) continue;
                const uint32_t there = Memory::Read32(to);
                next_[i].push_back(Memory::Read16(to + 0x1A));
                quads_.push_back({i, {Memory::ReadFloat32(raw), Memory::ReadFloat32(raw + kCkptRight), Memory::ReadFloat32(there + kCkptRight), Memory::ReadFloat32(there)},
                                  {Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + kCkptRight + 4), Memory::ReadFloat32(there + kCkptRight + 4), Memory::ReadFloat32(there + 4)},
                                  {Memory::ReadFloat32(holder + 0x10), Memory::ReadFloat32(holder + 0x14)}, {Memory::ReadFloat32(to + 0x10), Memory::ReadFloat32(to + 0x14)}});
            }
            for (uint32_t k = 0; k < std::min<uint32_t>(6, Memory::Read16(holder + 6)); ++k) {
                const uint32_t from = Memory::Read32(holder + 0x20 + 4 * k);
                if (from != 0 && Memory::Read16(from + 0x1A) < count) previous_[i].push_back(Memory::Read16(from + 0x1A));
            }
        }
    }
    // In any quad.
    bool OnCourse(float x, float z) const {
        for (const Quad& quad : quads_) if (Inside(quad, x, z)) return true;
        return false;
    }
    // The checkpoint whose quad holds (x, z), looked for from `from` on: up to `back` links back, then up to `ahead` links
    // ahead; kNoCheckpoint if none of those.
    uint32_t Near(uint32_t from, float x, float z, uint32_t back, uint32_t ahead) const {
        if (from >= next_.size()) return kNoCheckpoint;
        if (Holds(from, x, z)) return from;
        for (const auto& [links, steps] : {std::pair{&previous_, back}, std::pair{&next_, ahead}}) {
            std::vector<uint32_t> at{from}, seen{from};
            for (uint32_t step = 0; step < steps; ++step) {
                std::vector<uint32_t> there;
                for (const uint32_t a : at) {
                    for (const uint32_t b : (*links)[a]) {
                        if (std::find(seen.begin(), seen.end(), b) != seen.end()) continue;
                        if (Holds(b, x, z)) return b;
                        seen.push_back(b);
                        there.push_back(b);
                    }
                }
                at = std::move(there);
            }
        }
        return kNoCheckpoint;
    }
    // The game's lap progress at (x, z) in that checkpoint, 0 from the start line on to 1 back at it: what the place counter goes by
    // (RaceinfoPlayer::UpdateCheckPoint 0x80534DF8 and Update 0x80535304). Every depth of groups has the same share of the lap, every
    // checkpoint of a group the same share of that, however long they are, and in a checkpoint it is how far (x, z) is between its line
    // and the next one's. In the game's single precision, step by step: the grid gives its places out in this order.
    float Progress(uint32_t checkpoint, float x, float z) const {
#pragma clang fp contract(off)
        if (checkpoint >= base_.size()) return 0;
        float part = 0;
        bool found = false;
        for (const Quad& quad : quads_) {
            if (quad.checkpoint != checkpoint) continue;
            const bool holds = Inside(quad, x, z);
            if (!holds && found) continue;
            const float from = quad.ahead[0] * (x - quad.x[1]) + quad.ahead[1] * (z - quad.z[1]);
            const float to = quad.aheadThere[0] * (x - quad.x[3]) + quad.aheadThere[1] * (z - quad.z[3]);
            const float is = from / (from - to);
            part = is >= 0 ? std::min(is, 1.0f) : 0.0f;
            found = true;
            if (holds) break;
        }
        const float on = share_[checkpoint] * part;
        return base_[checkpoint] + on;
    }
    // The checkpoint whose quad holds (x, z) at about that progress: for a place that Near does not get to by the links, on another
    // road beside this one. kNoCheckpoint if none is within a twentieth of the lap.
    uint32_t About(float progress, float x, float z) const {
        uint32_t about = kNoCheckpoint;
        float least = 0.05f;
        for (const Quad& quad : quads_) {
            if (!Inside(quad, x, z)) continue;
            const float off = std::fabs(std::remainder(Progress(quad.checkpoint, x, z) - progress, 1.0f));
            if (off < least) { least = off; about = quad.checkpoint; }
        }
        return about;
    }

private:
    // Per checkpoint its share of the lap and the progress at its line. A group's holder has its record at +0 (u8 first checkpoint,
    // u8 how many), its depth (s8) at +4 and 1 / how many (f32) at +8; the first group that has a checkpoint counts (0x80515014).
    void ReadShares(uint32_t count) {
#pragma clang fp contract(off)
        base_.assign(count, 0);
        share_.assign(count, 0);
        const uint32_t manager = Memory::Read32(kKmpManager), groups = manager ? Memory::Read32(manager + kKmpCkphSection) : 0;
        if (groups == 0) return;
        const float depth = Memory::ReadFloat32(groups + 0xC);
        for (uint32_t g = Memory::Read16(groups + 4); g-- > 0;) {
            const uint32_t holder = Memory::Read32(Memory::Read32(groups) + 4 * g), raw = Memory::Read32(holder);
            const uint32_t first = Memory::Read8(raw), many = Memory::Read8(raw + 1);
            const float share = Memory::ReadFloat32(holder + 8) * depth, start = float(int8_t(Memory::Read8(holder + 4))) * depth;
            for (uint32_t i = first; i < std::min(first + many, count); ++i) {
                const float before = share * float(i - first);
                share_[i] = share;
                base_[i] = start + before;
            }
        }
    }
    struct Quad { uint32_t checkpoint; float x[4], z[4], ahead[2], aheadThere[2]; };  // ahead: across its line, and the next one's
    static bool Inside(const Quad& quad, float x, float z) {
        bool negative = false, positive = false;
        for (int e = 0; e < 4; ++e) {
            const float side = Cross(quad.x[e], quad.z[e], quad.x[(e + 1) % 4], quad.z[(e + 1) % 4], x, z);
            negative = negative || side < 0.0f;
            positive = positive || side > 0.0f;
        }
        return !(negative && positive);
    }
    bool Holds(uint32_t checkpoint, float x, float z) const {
        for (const Quad& quad : quads_) if (quad.checkpoint == checkpoint && Inside(quad, x, z)) return true;
        return false;
    }
    std::vector<Quad> quads_;  // one per link
    std::vector<std::vector<uint32_t>> next_, previous_;
    std::vector<float> base_, share_;
};

struct Grid {
    std::array<GridVec, kGridKarts> slots;  // the 12-kart grid, rank 1 first
    GridVec rowShift;                       // one block row back
    GridVec sideShift;                      // one block width across
    float sideX;                            // unit vector across the start heading
    float sideZ;
};

// Interactive grids follow the course's linked CPU driving line backwards (BuildRoadGrid below).
constexpr float kGridLaneSpacing = 300.0f;
constexpr float kGridRowDepth = 350.0f;

// KMP::Manager::FindAREA(manager, Vec3* position, s16 last, type) (0x80516808): the index of an
// AREA of `type` holding the position, or -1. Type 10 is a fall boundary: a kart inside one is out
// of the course (0x80571D04 -> Kart::Collision::ActivateOOB) and is put back on the course 90
// frames later. At 1024 racers, slots of the road grid's outer lanes in Luigi Circuit's last bend
// stood in one: 53 to 61 karts went back to the start line right after the start.
constexpr uint32_t kGridFindArea = 0x80516808;
constexpr uint32_t kGridFallBoundary = 10;

bool InFallBoundary(CpuContext* ctx, float x, float y, float z) {
    const uint32_t manager = Memory::Read32(kKmpManager);
    if (manager == 0) return false;
    const CpuContext entry = *ctx;
    ctx->gpr[1] -= kGridFrame;
    const uint32_t vec = ctx->gpr[1] + 0x10;
    Memory::WriteFloat32(vec, x);
    Memory::WriteFloat32(vec + 4, y);
    Memory::WriteFloat32(vec + 8, z);
    ctx->gpr[3] = manager;
    ctx->gpr[4] = vec;
    ctx->gpr[5] = 0xFFFFFFFFu;
    ctx->gpr[6] = kGridFallBoundary;
    InvokeIndirectCpu(kGridFindArea, ctx);
    const bool inside = int16_t(ctx->gpr[3] & 0xFFFF) >= 0;
    *ctx = entry;
    return inside;
}

// The road grid, built once per race (every kart asks for its own slot): rows every
// kGridRowDepth back along the CPU route from 700 units behind the line. Each row measures the
// road across the route there, in kGridProbe steps out to kGridReach each side, as far as the
// checkpoint quads (CKPT) reach and no fall-boundary AREA starts (and up to the off-road, while the field is
// small enough for that: kGridRoadPart), keeps kGridEdge from either edge, and takes as many lanes as fit at kGridLaneSpacing (1 to kGridMaxRoadLanes). A row on a
// stretch too steep for a kart to stand (a jump, a drop: the route's height changes more than
// kGridMaxSlope per unit) or with no road found moves on along the route instead.
// The old rows had the start line's width everywhere, so their outer lanes ran off the road where
// it narrowed: at 1024 racers on Luigi Circuit the two outer lanes of every row from rank 268 on
// stood on the infield's fall floor and 52 karts went back to the line at the start.
constexpr float kGridProbe = 100.0f;
constexpr float kGridReach = 4000.0f;
constexpr float kGridEdge = 250.0f;
constexpr uint32_t kGridMaxRoadLanes = 12;
constexpr float kGridMaxSlope = 0.35f;
constexpr float kGridHalfKart = 75.0f;  // a kart is about 150 wide and 200 long
constexpr float kGridFront = 700.0f;    // from the start line to the first row
constexpr float kGridJam = 0.6f;         // of a kart's own usual distances: where karts nearly touch
constexpr float kGridClosest = 0.3f;    // of the usual distances: no closer, however small the karts

// point: the route point ahead (ENPT); back: units back from the start line along the route; side: units
// to the side of it, positive where the game's own offsets are. checkpoint: the one of this stretch of the
// road, kNoCheckpoint without. ownGoal, goal, way (how far the CPU gets on the road): SetGoals.
// road: 0 for the grid's own way, else the branch of the route it is on, from 1; row: of that road. progress: the game's (Checkpoints).
struct RoadSlot {
    float x, y, z, heading;
    uint32_t point;
    float back, side;
    uint32_t checkpoint;
    uint32_t road = 0, row = 0;
    float progress = 0;
    bool ownGoal = false;
    GridVec goal{};
    float way = -1;
};

// CourseMgr::IsColliding (0x8078F500; mkw-sp CollisionDirector::checkSphereFull): r3 the course
// collision (0x809C2F44), r4 position, r5 previous position (the game passes 0x809C3C04), r6 the
// KCL types to test (bit per type), r7 collision info, r8 types found (both may be null), r9 time
// offset, f1 radius; true when a sphere there touches a triangle of those types.
// Flat checkpoint quads span gaps and jumps: on Rainbow Road 796 of 1024 karts stood over the void
// behind the line and fell. Here a column above and below the route's height is probed for the
// first floor: a drivable one gives the slot its height, a fall floor or none drops the slot.
constexpr uint32_t kGridCourseColl = 0x809C2F44;
constexpr uint32_t kGridIsColliding = 0x8078F500;
constexpr uint32_t kGridPrevPos = 0x809C3C04;
// Road, sand, off-road, boost panel and ramp, jump pad, item road (0x00-0x09), half-pipe ramp
// (0x13), moving and sticky road, road 2 (0x15-0x17), rotating road (0x1D).
constexpr uint32_t kGridDrivable = 0x3FFu | (1u << 0x13) | (7u << 0x15) | (1u << 0x1D);
constexpr uint32_t kGridFallTypes = (1u << 0x0A) | (1u << 0x10);  // solid fall, fall boundary
// Weak, normal and heavy off-road (0x02-0x04): grass, the sand and the shallow water beside the road.
constexpr uint32_t kGridOffRoad = 7u << 0x02;
constexpr float kGridColumnTop = 800.0f, kGridColumnBottom = 3000.0f, kGridColumnStep = 150.0f;
constexpr float kGridProbeRadius = 150.0f;

// The sea of GCN Peach Beach goes up and down (Psea, 20 s), the only race course with one. A kart whose lowest wheel is more than 260
// units under it is out of the course (Kart::Movement::UpdateFromPseaVenice, 0x8058677C), which no collision shows: of 2,500 racers
// 100 were off the road at GO and 108 put back, on the beach that is dry only at low tide (1.1.2027).
// The least height for a place there, at the highest tide; false without a sea. The floors found can be kGridProbeRadius too high.
constexpr uint32_t kGridObjectsMgr = 0x809C4330, kGridObjectsSea = 0x50;
constexpr uint32_t kSeaLevelPart = 0xC0, kSeaRise = 0xC8;  // Psea: the part its own height follows, how far it goes up and down
constexpr uint32_t kSeaPartMiddle = 0xB0, kSeaAbovePart = 0x808D8220;  // f32 9590.4: Psea::Update (0x8082C634) adds it to the part's height
constexpr float kSeaDeep = 260.0f;

bool LowestGround(float& lowest) {
    const auto ram = [](uint32_t at) { return at >= 0x80000000u && at < 0xA0000000u; };
    const uint32_t objects = Memory::Read32(kGridObjectsMgr), sea = ram(objects) ? Memory::Read32(objects + kGridObjectsSea) : 0;
    const uint32_t part = ram(sea) ? Memory::Read32(sea + kSeaLevelPart) : 0;
    if (!ram(part)) return false;
    const float middle = Memory::ReadFloat32(part + kSeaPartMiddle) + Memory::ReadFloat32(kSeaAbovePart);
    const float rise = std::fabs(Memory::ReadFloat32(sea + kSeaRise));
    lowest = middle + rise - kSeaDeep + kGridProbeRadius;
    RT_LOGF("start-grid", "the sea here is at %.0f, up and down %.0f: no places below %.0f\n", middle, rise, lowest);
    return true;
}

bool Touches(CpuContext* ctx, float x, float y, float z, uint32_t types, float radius = kGridProbeRadius) {
    const uint32_t course = Memory::Read32(kGridCourseColl);
    if (course == 0) return false;
    const CpuContext entry = *ctx;
    ctx->gpr[1] -= kGridFrame;
    const uint32_t vec = ctx->gpr[1] + 0x10;
    Memory::WriteFloat32(vec, x);
    Memory::WriteFloat32(vec + 4, y);
    Memory::WriteFloat32(vec + 8, z);
    ctx->gpr[3] = course;
    ctx->gpr[4] = vec;
    ctx->gpr[5] = kGridPrevPos;
    ctx->gpr[6] = types;
    ctx->gpr[7] = 0;
    ctx->gpr[8] = 0;
    ctx->gpr[9] = 0;
    ctx->fpr[1].d = radius;
    InvokeIndirectCpu(kGridIsColliding, ctx);
    const bool hit = (ctx->gpr[3] & 0xFF) != 0;
    *ctx = entry;
    return hit;
}

// Whether a sphere there touches a wall that stops a kart driving along (ux, uz). The collision counts the back of a triangle too, up to
// some 300 units behind it: over a bridge, stairs or an escalator whose underside is a wall every place "touches" one, though the road is
// free (Coconut Mall, N64 Bowser's Castle, 29.12.2026). So here a wall is one that pushes against the way. r7, the collision info: the box
// around all the pushes, least at +0 and most at +0xC, set to 0 by the call itself; +0x58 a pointer it follows if there is one.
constexpr uint32_t kGridInfoFrame = 0x90;
bool WallAgainst(CpuContext* ctx, float x, float y, float z, uint32_t types, float radius, float ux, float uz) {
    const uint32_t course = Memory::Read32(kGridCourseColl);
    if (course == 0) return false;
    const CpuContext entry = *ctx;
    ctx->gpr[1] -= kGridInfoFrame;
    const uint32_t vec = ctx->gpr[1] + 0x10, info = ctx->gpr[1] + 0x20;
    for (uint32_t at = 0; at < 0x60; at += 4) Memory::Write32(info + at, 0);
    Memory::WriteFloat32(vec, x);
    Memory::WriteFloat32(vec + 4, y);
    Memory::WriteFloat32(vec + 8, z);
    ctx->gpr[3] = course;
    ctx->gpr[4] = vec;
    ctx->gpr[5] = kGridPrevPos;
    ctx->gpr[6] = types;
    ctx->gpr[7] = info;
    ctx->gpr[8] = 0;
    ctx->gpr[9] = 0;
    ctx->fpr[1].d = radius;
    InvokeIndirectCpu(kGridIsColliding, ctx);
    const bool hit = (ctx->gpr[3] & 0xFF) != 0;
    const float px = Memory::ReadFloat32(info) + Memory::ReadFloat32(info + 0xC), pz = Memory::ReadFloat32(info + 8) + Memory::ReadFloat32(info + 0x14);
    *ctx = entry;
    const float push = GridHypot(px, pz);
    return hit && push > 1.0f && -(px * ux + pz * uz) > 0.3f * push;
}

// The floor under (x, z) from y + top down to y - bottom: false over a gap or a fall floor.
bool FloorAt(CpuContext* ctx, float x, float y, float z, float& floor, float top = kGridColumnTop,
             float bottom = kGridColumnBottom) {
    for (float h = y + top; h >= y - bottom; h -= kGridColumnStep) {
        if (!Touches(ctx, x, h, z, kGridDrivable | kGridFallTypes)) continue;
        if (Touches(ctx, x, h, z, kGridFallTypes)) return false;
        floor = h;
        return true;
    }
    return false;
}

// The column reaches kGridColumnBottom below the route's height at the route itself, but only
// kGridAcross up and down from the floor next to it across the road: on Rainbow Road the deep column
// found the road one level below beyond the edge, rows came out 4,000 wide, and their outer karts
// stood on that lower road, driving off it towards the upper road's route points.
constexpr float kGridAcross = 300.0f;

bool RoadOk(CpuContext* ctx, const Checkpoints& course, float x, float y, float z, float* floor = nullptr, bool across = false) {
    if (!course.OnCourse(x, z) || InFallBoundary(ctx, x, y, z)) return false;
    if (Memory::Read32(kGridCourseColl) == 0) return true;  // no course collision yet: the old test
    float h = y;
    if (!(across ? FloorAt(ctx, x, y, z, h, kGridAcross, kGridAcross) : FloorAt(ctx, x, y, z, h))) return false;
    if (floor) *floor = h;
    return true;
}

// Walls, as a kart on the floor `y` meets them: wall, invisible wall, wall 2, player-only wall, weak wall, half-pipe's
// invisible wall, special wall, invisible wall 2.
constexpr float kGridWallHeight = 100.0f, kGridWallRadius = 75.0f;
constexpr uint32_t kGridWalls = (3u << 0x0C) | (1u << 0x0F) | (1u << 0x14) | (1u << 0x19) | (1u << 0x1C) | (3u << 0x1E);

bool WallAt(CpuContext* ctx, float x, float y, float z) {
    return Touches(ctx, x, y + kGridWallHeight, z, kGridWalls, kGridWallRadius);
}

// The rows stay on the road as long as the field then takes no more than this part of the lap: 100 or 255 racers do not need the
// grass beside it, a big field does (the user's note, 24.12.2026). kGridGrassEdge: room to the grass, which is no drop.
constexpr float kGridRoadPart = 0.5f, kGridGrassEdge = 100.0f;

// Without the floors that belong to objects: ObjectsKCLMgr::IsColliding (0x8081BE48, kart_gates.cpp),
// the second half of CourseMgr::IsColliding, finds nothing, as if the course had none. Ghost Valley 2's road has
// 602 loose blocks along its edges (obakeblockSFC) that drop once karts are on them: with the grid's
// outer lanes on them most of a 4096-racer field fell at GO (3143 respawns in 20 s, the user's race,
// 22.12.2026). The grid takes the course's own floor and uses the objects' only for a field that
// does not fit on it.
// Only for the thread that asks. Until 30.12.2026 the count itself was 0 meanwhile: while one kart had the places of a respawn point
// worked out, karts on other threads found no moving floors either (RespawnPlaces; Rainbow Road, Delfino Square, Ghost Valley 2).
thread_local bool t_courseFloorOnly = false;

class CourseFloorOnly {
public:
    explicit CourseFloorOnly(bool on) : before_(t_courseFloorOnly) { t_courseFloorOnly |= on; }
    ~CourseFloorOnly() { t_courseFloorOnly = before_; }
    CourseFloorOnly(const CourseFloorOnly&) = delete;
    CourseFloorOnly& operator=(const CourseFloorOnly&) = delete;

private:
    const bool before_;
};

float g_roadLap = 0;  // the lap the last grid was laid along, 0 if the route does not lead back to the start
std::vector<uint32_t> g_roadWalk;  // the route points it went back along, the one ahead of the start line first
float g_roadStart = 0;             // how far between the point before that one and it the start line is, 0 to 1

// The CPU route as one way round the lap: ENPT points in ENPH paths (u8 first point, u8 points, u8 previous[6], u8 next[6],
// 0xFF for none).
struct RouteWay {
    std::vector<uint32_t> before, after;  // of each point, the point count for none
    uint32_t startEnd = 0;                // the point ahead of the start line,
    float startFraction = 0;              // and where between the one before it and it the line is, 0 to 1
    // The other paths CPUs can take from the start line without an item: each with the point before it, its own points
    // (`own` of them, the first at `first`) and up to eight after it. back: how far behind the start line it is over, once a grid
    // has rows on it.
    struct Branch { std::vector<uint32_t> points; uint32_t own = 0, first = 0; float back = 0; };
    std::vector<Branch> branches;
};

// At a fork the first path that CPUs can take without an item and that comes from the start line. A point with setting 1
// (ENPT +0x10) = 1 needs a mushroom. Until 23.12.2026 it was the first path whatever it was: the grids of Rainbow Road, Dry
// Dry Ruins, Koopa Cape, DS Delfino Square and DS Peach Gardens were laid along such shortcuts (on Rainbow Road the CPUs on
// it drove into its gap), and on DS Peach Gardens the way back ended in a path of one point.
bool FindRouteWay(uint32_t section, uint32_t paths, const GridVec& start, RouteWay& way) {
    struct Path { uint32_t first = 0, points = 0; std::array<uint8_t, 6> previous{}, next{}; bool item = false; };
    const uint32_t count = Memory::Read16(section + 4), groups = Memory::Read16(paths + 4);
    auto point = [&](uint32_t i) { return Memory::Read32(Memory::Read32(Memory::Read32(section) + 4 * i) + 4); };
    std::vector<Path> path(groups);
    std::vector<uint32_t> pathOf(count, groups);
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t raw = Memory::Read32(Memory::Read32(Memory::Read32(paths) + 4 * g));
        Path& p = path[g];
        p.first = Memory::Read8(raw);
        p.points = Memory::Read8(raw + 1);
        if (p.first + p.points > count) p.points = 0;
        for (uint32_t k = 0; k < 6; ++k) {
            p.previous[k] = Memory::Read8(raw + 2 + k);
            p.next[k] = Memory::Read8(raw + 8 + k);
        }
        for (uint32_t i = p.first; i < p.first + p.points; ++i) {
            pathOf[i] = g;
            p.item = p.item || Memory::Read16(point(i) + 0x10) == 1;
        }
    }
    auto usable = [&](uint32_t g) { return g < groups && path[g].points != 0; };
    auto last = [&](uint32_t g) { return path[g].first + path[g].points - 1; };

    // The segment nearest to the start line.
    float best = 1.0e30f;
    uint32_t startBefore = count;
    auto consider = [&](uint32_t from, uint32_t to) {
        const GridVec a = ReadVec(point(from)), b = ReadVec(point(to));
        const float dx = b[0] - a[0], dz = b[2] - a[2], length2 = dx * dx + dz * dz;
        if (length2 < 1) return;
        const float t = std::clamp(((start[0] - a[0]) * dx + (start[2] - a[2]) * dz) / length2, 0.0f, 1.0f);
        const float ex = a[0] + t * dx - start[0], ez = a[2] + t * dz - start[2], error = ex * ex + ez * ez;
        if (error >= best) return;
        best = error;
        way.startFraction = t;
        way.startEnd = to;
        startBefore = from;
    };
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t g = pathOf[i];
        if (g >= groups || path[g].item) continue;
        if (i > path[g].first) { consider(i - 1, i); continue; }
        for (const uint32_t from : path[g].previous) if (usable(from) && !path[from].item) consider(last(from), i);
    }
    if (startBefore == count) return false;

    // The paths that come from the start line without an item.
    std::vector<uint8_t> round(groups, 0);
    round[pathOf[way.startEnd]] = 1;
    for (bool more = true; more;) {
        more = false;
        for (uint32_t g = 0; g < groups; ++g) {
            if (round[g] || !usable(g) || path[g].item) continue;
            for (const uint32_t from : path[g].previous) {
                if (!usable(from) || !round[from]) continue;
                round[g] = 1;
                more = true;
                break;
            }
        }
    }
    auto pick = [&](const std::array<uint8_t, 6>& links) {
        uint32_t chosen = groups, rating = 0;
        for (const uint32_t g : links) {
            if (!usable(g)) continue;
            const uint32_t is = round[g] ? 3 : path[g].item ? 1 : 2;
            if (is > rating) { rating = is; chosen = g; }
        }
        return chosen;
    };
    way.before.assign(count, count);
    way.after.assign(count, count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t g = pathOf[i];
        if (g >= groups) continue;
        const uint32_t from = i > path[g].first ? groups : pick(path[g].previous), to = i < last(g) ? groups : pick(path[g].next);
        way.before[i] = i > path[g].first ? i - 1 : from < groups ? last(from) : count;
        way.after[i] = i < last(g) ? i + 1 : to < groups ? path[to].first : count;
    }
    way.before[way.startEnd] = startBefore;
    std::vector<uint8_t> onWay(groups, 0);
    for (uint32_t i = way.startEnd, guard = 0; i < count && guard < count; i = way.before[i], ++guard) onWay[pathOf[i]] = 1;
    way.branches.clear();
    for (uint32_t g = 0; g < groups; ++g) {
        if (onWay[g] || !round[g] || path[g].item) continue;
        RouteWay::Branch branch;
        branch.own = path[g].points;
        if (const uint32_t before = way.before[path[g].first]; before < count) branch.points.push_back(before);
        branch.first = uint32_t(branch.points.size());
        for (uint32_t i = path[g].first, k = 0; i < count && k < path[g].points + 8; i = way.after[i], ++k) branch.points.push_back(i);
        way.branches.push_back(std::move(branch));
    }
    return true;
}

RouteWay g_roadWay;  // the last grid's

// A kart cannot make a jump from a standing start: on Rainbow Road the ones on the ramp before the hairpin fell into the gap
// behind it, from up to 2,500 units before its edge and though it is a boost ramp (23.12.2026). From 13 racers on (until 1.2.0 past
// 255) the rows keep that far from a gap in the road ahead; a jump pad needs no speed.
constexpr float kGridRunUp = 3000.0f, kGridJump = 300.0f;
constexpr uint32_t kGridJumpPad = 1u << 0x08;
bool g_gridRunUp = false;

// Where the road splits behind the start line the grid uses the other roads too (the user's wish, 31.12.2026: Wario's Gold Mine, Grumble
// Volcano): 20 of the 32 courses have one within the field of 2,500 racers, 11 within that of 1,000. All that need no item; the field is
// that much shorter. Its rows are laid on the grid's own way first, then on each other road as far back as those go, but not on ground that
// is taken already: many a "path" of the route is only another lane of the same road. Only for a field that its own road would hold in more
// than kGridOneRoad units, and only where CPUs get their first goal from their slot (start_route.cpp): any other drives straight for the
// route's first point.
constexpr float kGridOneRoad = 3500.0f;  // ten rows
constexpr float kGridTaken = 400.0f;     // of the usual distances: room to a place on another road
bool g_gridRoads = false;

class TakenGround {
public:
    TakenGround(const std::vector<RoadSlot>& slots, float room) : room_(room) {
        for (const RoadSlot& slot : slots) cells_[Key(Cell(slot.x), Cell(slot.z))].push_back({slot.x, slot.y, slot.z});
    }
    bool At(float x, float y, float z) const {
        for (int32_t ix = Cell(x) - 1; ix <= Cell(x) + 1; ++ix) {
            for (int32_t iz = Cell(z) - 1; iz <= Cell(z) + 1; ++iz) {
                const auto cell = cells_.find(Key(ix, iz));
                if (cell == cells_.end()) continue;
                for (const GridVec& at : cell->second) {
                    const float dx = at[0] - x, dz = at[2] - z;
                    if (dx * dx + dz * dz < room_ * room_ && std::fabs(at[1] - y) < 400.0f) return true;
                }
            }
        }
        return false;
    }

private:
    int32_t Cell(float v) const { return int32_t(std::floor(v / room_)); }
    static uint64_t Key(int32_t x, int32_t z) { return uint64_t(uint32_t(x)) << 32 | uint32_t(z); }
    float room_;
    std::unordered_map<uint64_t, std::vector<GridVec>> cells_;
};

// The walk back along one of the roads, with its rows. It leaves what it knew at each route point it came past, for the roads that join there.
struct RoadRows {
    struct Passed { bool is = false; float back = 0; uint32_t checkpoint = 0; float gapFrom = -1, runUpTo = 0, progress = 1; };
    CpuContext* ctx;
    const Checkpoints& course;
    std::vector<RoadSlot>& slots;
    std::vector<Passed>& passed;  // per route point (ENPT)
    uint32_t section = 0, count = 0;
    float squeeze = 1, lap = 0;
    bool roadOnly = false;
    uint32_t road = 0;  // 0: the grid's own way, else a branch of g_roadWay, from 1
    uint32_t end = 0;             // the route point ahead,
    float fraction = 0;           // and where between the one before it and it the walk is, 0 to 1
    float walked = 0, step = 0;   // units back from the start line, and to the next row
    uint32_t checkpoint = 0;      // of the last row, followed back from the start line's
    float gapFrom = -1, runUpTo = 0;  // units back: where the gap it is in ends for the karts, how far the last one's run-up goes
    uint32_t row = 0, skipped = 0, runUps = 0;
    float progressThere = 1;  // the game's lap progress where the walk begins: 1 at the start line, less where another road joins

    uint32_t Previous(uint32_t i) const {
        if (road == 0) return g_roadWay.before[i];
        const RouteWay::Branch& branch = g_roadWay.branches[road - 1];
        for (size_t k = branch.first + branch.own; k > 0; --k) if (branch.points[k] == i) return branch.points[k - 1];
        return count;  // the road begins
    }
    void Lay(uint32_t karts, float maxWalk);
};

void RoadRows::Lay(uint32_t karts, float maxWalk) {
    const uint32_t holders = Memory::Read32(section);
    auto pointAt = [&](uint32_t i) { return ReadVec(Memory::Read32(Memory::Read32(holders + 4*i)+4)); };
    auto previous = [&](uint32_t i) { return Previous(i); };
    float lowest = 0;
    const bool sea = LowestGround(lowest);
    auto offRoad = [&](float x, float y, float z) { return (sea && y < lowest) || (roadOnly && Touches(ctx, x, y, z, kGridOffRoad)); };
    static const bool noRunUp = std::getenv("MKW100_TEST_START_NO_RUN_UP") != nullptr;  // to compare
    const TakenGround taken(road == 0 ? std::vector<RoadSlot>() : slots, kGridTaken * squeeze);
    float progress = progressThere, progressAt = walked;  // the game's at the last row, and where that was
    while (slots.size() < karts && walked < maxWalk) {
        // Move `step` units back.
        bool ok = true;
        float remaining = step;
        for (uint32_t guard=0; guard<count*4; ++guard) {
            const auto prev=previous(end); if (prev>=count) { ok=false; break; }
            const auto a=pointAt(prev), b=pointAt(end);
            const float length=std::sqrt((b[0]-a[0])*(b[0]-a[0])+(b[2]-a[2])*(b[2]-a[2]));
            if (length>1 && remaining<=length*fraction) { fraction-=remaining/length; break; }
            remaining-=length*fraction; end=prev; fraction=1;
            if (road == 0) g_roadWalk.push_back(end);
            if (!passed[end].is) {
                const float back = walked + (step - remaining);
                passed[end] = {true, back, checkpoint, gapFrom, runUpTo, lap > 0 ? progress - (back - progressAt) / lap : progress};
            }
        }
        if (!ok) break;  // the route ends: as a lap that is full
        walked += step;
        const auto prev=previous(end);
        const auto a=pointAt(prev), b=pointAt(end);
        const float dx=b[0]-a[0], dz=b[2]-a[2], length=std::sqrt(dx*dx+dz*dz);
        if (length < 1) { step = kGridProbe; continue; }
        const float cx=a[0]+fraction*dx, cy=a[1]+fraction*(b[1]-a[1])+50.0f, cz=a[2]+fraction*dz;
        const float nx=dz/length, nz=-dx/length;  // across the route
        const bool steep = std::fabs(b[1]-a[1]) > kGridMaxSlope*length;
        float lo = 0, hi = 0;
        float floorY = cy;
        // Another road may lie over this one or under it: there the floor next to the route's own height counts, if there is one.
        const bool onRoad = road == 0 ? RoadOk(ctx, course, cx, cy, cz, &floorY)
                                      : RoadOk(ctx, course, cx, cy, cz, &floorY, true) || (RoadOk(ctx, course, cx, cy, cz, &floorY) && std::fabs(floorY - cy) < kGridColumnTop);
        if (!onRoad && gapFrom < 0) gapFrom = walked;
        if (onRoad && gapFrom >= 0) {
            if (walked - gapFrom >= kGridJump && g_gridRunUp && !noRunUp && !Touches(ctx, cx, floorY, cz, kGridJumpPad)) {
                runUpTo = walked + kGridRunUp;
                ++runUps;
            }
            gapFrom = -1;
        }
        bool centre = !steep && onRoad && walked >= runUpTo && !WallAt(ctx, cx, floorY, cz) && !offRoad(cx, floorY, cz);
        float edgeHi = kGridEdge, edgeLo = kGridEdge;
        // Floors across the road, kGridProbe apart, each found near the one before it, as far as a wall: there is
        // often more floor behind it (on DS Yoshi Falls the outer lanes stood on the grass outside the course's
        // invisible walls, a third of the lap long, 23.12.2026).
        std::vector<std::pair<float, float>> floors;  // lateral, floor
        if (centre) {
            floors.push_back({0.0f, floorY});
            for (float h = floorY, next; hi + kGridProbe <= kGridReach &&
                 RoadOk(ctx, course, cx+(hi+kGridProbe)*nx, h, cz+(hi+kGridProbe)*nz, &next, true) &&
                 !WallAt(ctx, cx+(hi+kGridProbe)*nx, next, cz+(hi+kGridProbe)*nz); h = next) {
                if (offRoad(cx+(hi+kGridProbe)*nx, next, cz+(hi+kGridProbe)*nz)) {
                    edgeHi = kGridGrassEdge;
                    break;
                }
                hi += kGridProbe;
                floors.push_back({hi, next});
            }
            for (float h = floorY, next; -lo + kGridProbe <= kGridReach &&
                 RoadOk(ctx, course, cx+(lo-kGridProbe)*nx, h, cz+(lo-kGridProbe)*nz, &next, true) &&
                 !WallAt(ctx, cx+(lo-kGridProbe)*nx, next, cz+(lo-kGridProbe)*nz); h = next) {
                if (offRoad(cx+(lo-kGridProbe)*nx, next, cz+(lo-kGridProbe)*nz)) {
                    edgeLo = kGridGrassEdge;
                    break;
                }
                lo -= kGridProbe;
                floors.push_back({lo, next});
            }
        }
        uint32_t here = course.Near(checkpoint, cx, cz, 6, 2);
        if (here == kNoCheckpoint && lap > 0) here = course.About(progress - (walked - progressAt) / lap, cx, cz);
        if (here != kNoCheckpoint) {
            checkpoint = here;
            progress = course.Progress(here, cx, cz);
            progressAt = walked;
        }
        auto floorNear = [&](float lateral) {
            float best = 1.0e30f, y = floorY;
            for (const auto& [at, h] : floors) {
                if (std::fabs(at - lateral) < best) { best = std::fabs(at - lateral); y = h; }
            }
            return y;
        };
        if (const float room = (hi - edgeHi) - (lo + edgeLo); squeeze > 1.0f && room > 0) {
            const float more = std::min(kGridHalfKart * (squeeze - 1.0f), room / 2);
            edgeHi += more;
            edgeLo += more;
        }
        const float width = (hi - edgeHi) - (lo + edgeLo);
        if (!centre || width < 0) {
            ++skipped;
            step = kGridProbe;
            continue;
        }
        // MKW100_GRID_SPACING (tests): another lane spacing.
        static const float laneSpacing = [] {
            const char* v = std::getenv("MKW100_GRID_SPACING");
            return v ? std::max(150.0f, float(std::atof(v))) : kGridLaneSpacing;
        }();
        // Half a unit more: a road just wide enough for two karts must not lose one to rounding.
        const uint32_t most = std::max(1u, uint32_t(float(kGridMaxRoadLanes) / squeeze));
        const uint32_t lanes = std::min(most, uint32_t((width + (squeeze > 1.0f ? 0.5f : 0.0f)) / (laneSpacing * squeeze)) + 1);
        const float spacing = lanes > 1 ? width / float(lanes - 1) : 0;
        const float first = lanes > 1 ? lo + edgeLo : (lo + hi) / 2;
        const float shift = lanes > 1 ? (row % 2 ? 0.25f : -0.25f) * spacing : 0;
        const float heading = GridAtan2(dx, dz) * 180.0f / kGridPi;
        for (uint32_t lane = 0; lane < lanes && slots.size() < karts; ++lane) {
            float lateral = first + spacing * float(lane) + shift;
            lateral = std::clamp(lateral, lo + edgeLo, hi - edgeHi);
            const float x = cx+lateral*nx, z = cz+lateral*nz;
            float y = floorNear(lateral);
            if (!RoadOk(ctx, course, x, y, z, &y, true)) continue;  // a hole inside the row
            if (road != 0 && taken.At(x, y + 60.0f, z)) continue;
            RoadSlot slot{x, y + 60.0f, z, heading, end, walked, -lateral, course.Near(checkpoint, x, z, 3, 3), road, row};
            if (slot.checkpoint == kNoCheckpoint) slot.checkpoint = course.About(progress, x, z);
            slot.progress = slot.checkpoint == kNoCheckpoint ? progress : course.Progress(slot.checkpoint, x, z);
            if (road != 0 && walked < 0.25f * lap && slot.progress < 0.5f) continue;  // past the line, where this road is over beside it
            slots.push_back(slot);
            if (std::getenv("MKW100_START_TRACE") && (slots.size() == 13 || slots.size() == 301 || slots.size() == 501 || slots.size() == 901)) {
                std::fprintf(stderr, "[start-grid] slot %zu: (%.0f, %.0f, %.0f) route height %.0f, row %u lanes %u width %.0f fall nearby %d\n",
                             slots.size(), x, y + 60.0f, z, cy, row, lanes, width,
                             int(Touches(ctx, x, y + 60.0f, z, kGridFallTypes)) + 2 * int(Touches(ctx, x, y - 300.0f, z, kGridFallTypes)));
            }
        }
        ++row;
        step = kGridRowDepth * squeeze;
    }
}

// `squeeze`: rows and lanes that much closer, for a field that needs more than the whole lap; above 1 that much farther apart, for
// karts that much bigger (chaos.h), which keep more room to the edges too, down to one lane in the middle of a narrow road.
// `lapFull`: false came from that, and a smaller squeeze may do.
// `roadPart`: above 0 no slots on the off-road, and at most that part of the lap.
bool BuildRoadGrid(CpuContext* ctx, uint32_t ktpt, uint32_t karts, std::vector<RoadSlot>& slots, float squeeze, bool& lapFull, float roadPart) {
    const bool roadOnly = roadPart > 0;
    lapFull = false;
    g_roadLap = 0;
    const uint32_t manager = Memory::Read32(kKmpManager);
    const uint32_t section = manager ? Memory::Read32(manager + 0x10) : 0;
    const uint32_t ckpt = manager ? Memory::Read32(manager + kKmpCkptSection) : 0;
    if (!section || !ckpt) return false;
    const uint32_t count = Memory::Read16(section + 4), holders = Memory::Read32(section);
    if (!count || count > 255) return false;
    auto holderAt = [&](uint32_t i) { return Memory::Read32(holders + 4*i); };
    auto pointAt = [&](uint32_t i) { return ReadVec(Memory::Read32(holderAt(i)+4)); };
    auto between = [&](uint32_t from, uint32_t to) {
        const auto a = pointAt(from), b = pointAt(to);
        return std::sqrt((b[0]-a[0])*(b[0]-a[0]) + (b[2]-a[2])*(b[2]-a[2]));
    };
    const uint32_t paths = Memory::Read32(manager + 0xC);
    if (!paths || !FindRouteWay(section, paths, ReadVec(ktpt), g_roadWay)) return false;
    auto previous = [&](uint32_t i) { return g_roadWay.before[i]; };
    const uint32_t startEnd = g_roadWay.startEnd;
    const float startFraction = g_roadWay.startFraction;
    slots.clear();
    // The lap along the same links, 0 if they do not lead back to the start: past it the walk would
    // put karts on the first rows again (4096 racers need 120,000 units at 12 lanes, Ghost Valley 2's
    // lap is 140,013 and its road narrower).
    float lap = 0;
    for (uint32_t at = startEnd, guard = 0;; ++guard) {
        const auto prev = previous(at);
        if (prev >= count || guard >= count) { lap = 0; break; }
        lap += between(prev, at);
        if ((at = prev) == startEnd) break;
    }
    g_roadLap = lap;
    // Walk back along the route: the segment (prev -> end) and the fraction along it.
    g_roadWalk.assign(1, startEnd);
    g_roadStart = startFraction;
    const Checkpoints course(ckpt);
    const float front = std::max(kGridFront, kGridRowDepth * squeeze);
    // Up to 700 units short of the start: the front row stays free of the last one.
    const float maxWalk = (lap > 0 ? lap - front : 400000.0f) * (roadOnly ? roadPart : 1.0f);
    static const bool oneRoad = std::getenv("MKW100_TEST_GRID_ONE_ROAD") != nullptr;  // to compare
    const bool roads = g_gridRoads && !oneRoad && lap > 0;
    float others = 0;
    for (const RouteWay::Branch& branch : g_roadWay.branches) {
        for (size_t k = 1; roads && k <= branch.first + branch.own && k < branch.points.size(); ++k) others += between(branch.points[k - 1], branch.points[k]);
    }
    if (roadOnly && float(karts) > (maxWalk + others) / (kGridRowDepth * squeeze) * std::max(1.0f, float(kGridMaxRoadLanes) / squeeze)) {
        lapFull = true;
        return false;
    }
    std::vector<RoadRows::Passed> passed(count);
    passed[startEnd] = {true, (startFraction - 1.0f) * between(previous(startEnd), startEnd)};  // that much past the line
    RoadRows own{ctx, course, slots, passed, section, count, squeeze, lap, roadOnly};
    own.end = startEnd;
    own.fraction = startFraction;
    own.step = front;
    own.Lay(karts, maxWalk);
    // The other roads as far back as that, the one that joins nearest to the line first: a road may join another one of these.
    const float reach = std::min(maxWalk, own.walked);
    std::vector<uint8_t> laid(g_roadWay.branches.size(), 0);
    while (roads && reach > kGridOneRoad) {
        const auto joins = [&](size_t b) { return g_roadWay.branches[b].points[g_roadWay.branches[b].first + g_roadWay.branches[b].own]; };
        size_t next = laid.size();
        for (size_t b = 0; b < laid.size(); ++b) {
            const RouteWay::Branch& branch = g_roadWay.branches[b];
            if (laid[b] || branch.points.size() <= branch.first + branch.own || !passed[joins(b)].is || passed[joins(b)].back >= reach) continue;
            if (next == laid.size() || passed[joins(b)].back < passed[joins(next)].back) next = b;
        }
        if (next == laid.size()) break;
        laid[next] = 1;
        const RoadRows::Passed& at = passed[joins(next)];
        g_roadWay.branches[next].back = at.back;
        RoadRows rows{ctx, course, slots, passed, section, count, squeeze, lap, roadOnly, uint32_t(next + 1)};
        rows.end = joins(next);
        rows.fraction = 1;
        rows.walked = at.back;
        rows.step = std::max(kGridRowDepth * squeeze, front - at.back);
        rows.checkpoint = at.checkpoint;
        rows.gapFrom = at.gapFrom;
        rows.runUpTo = at.runUpTo;
        rows.progressThere = at.progress;
        rows.Lay(0xFFFFFFFFu, reach);
        own.skipped += rows.skipped;
        own.runUps += rows.runUps;
        own.row += rows.row;
    }
    lapFull = slots.size() < karts;
    // The places in the order the place counter has them (the user, 31.12.2026: start place and counter never quite agreed), the ones
    // nearest to the line. Until 1.2.0 they went by row and lane: neighbours in a row, and rows in a bend, are often the other way round for
    // the game, on GCN DK Mountain by up to 384 places.
    // MKW100_TEST_GRID_ROW_ORDER: as before, to compare.
    static const bool rowOrder = std::getenv("MKW100_TEST_GRID_ROW_ORDER") != nullptr;
    std::vector<uint32_t> order(slots.size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return rowOrder ? slots[a].back < slots[b].back : slots[a].progress > slots[b].progress; });
    std::vector<RoadSlot> sorted;
    uint32_t elsewhere = 0, moved = 0, most = 0;
    float walked = 0;
    for (uint32_t i = 0; i < order.size() && i < karts; ++i) {
        const RoadSlot& slot = sorted.emplace_back(slots[order[i]]);
        elsewhere += slot.road != 0;
        moved += order[i] != i;
        most = std::max(most, order[i] > i ? order[i] - i : i - order[i]);
        walked = std::max(walked, slot.back);
    }
    slots = std::move(sorted);
    uint32_t beside = 0;
    for (const RoadSlot& slot : slots) beside += Touches(ctx, slot.x, slot.y - 60.0f, slot.z, kGridOffRoad, 75.0f);
    std::fprintf(stderr, "[start-grid] road grid: %zu slots in %u rows, %.0f units back of a %.0f lap, %u positions skipped (no road, steep, before %u jumps), %s%u at the off-road%s\n",
                 slots.size(), own.row, walked, lap, own.skipped, own.runUps, roadOnly ? "road only, " : "", beside, Memory::Read32(kGridCourseColl) ? "" : " (no course collision)");
    std::fprintf(stderr, "[start-grid] %u of the places are on other roads (%zu of them, its own way %.0f units back); the place counter's order: %u are not where rows and lanes had them, at most %u places off\n",
                 elsewhere, size_t(std::count(laid.begin(), laid.end(), uint8_t(1))), reach, moved, most);
    return !lapFull;
}

// A CPU drives straight at its goal and takes the next one from 1000 units before it on (EnemyRouteController
// +0x30). On a 12-kart grid the first goal is straight ahead; a slot round a bend may have the void between
// itself and the route point ahead: on Rainbow Road the inner lanes of the hairpin before the line
// drove over the edge a second after GO. Where the straight way leaves the road, the CPU gets a goal of
// its own on the route's line that it reaches on the road.
constexpr float kGoalReached = 1000.0f;
constexpr float kWayLooked = 4500.0f, kWayStep = 100.0f;
constexpr float kWayMargins[] = {250.0f, 180.0f, 100.0f};  // floor on both sides, the first that a way has all along
constexpr float kWayMarginNear = 180.0f;                    // no more than that for the first 600 units
constexpr float kRouteWidth = 50.0f;  // units either side per unit of an ENPT point's width

// The road in cells of kWayStep, each looked up once: thousands of ways run over the same ones.
class Ground {
public:
    Ground(CpuContext* ctx, const Checkpoints& course) : ctx_(ctx), course_(course) {}
    struct Cell { bool road = false, wall = false; float floor = 0; };
    // The floor within 300 units above or below `y`.
    const Cell& At(float x, float z, float y) {
        const int32_t ix = int32_t(std::floor(x / kWayStep)), iz = int32_t(std::floor(z / kWayStep)), iy = int32_t(std::lround(y / 150.0f));
        const uint64_t key = uint64_t(uint32_t(ix + 0x80000) & 0xFFFFF) | uint64_t(uint32_t(iz + 0x80000) & 0xFFFFF) << 20 |
                             uint64_t(uint32_t(iy + 0x80000) & 0xFFFFF) << 40;
        const auto [at, added] = cells_.try_emplace(key);
        if (added) {
            Cell& cell = at->second;
            const float cx = (float(ix) + 0.5f) * kWayStep, cz = (float(iz) + 0.5f) * kWayStep;
            cell.road = RoadOk(ctx_, course_, cx, float(iy) * 150.0f, cz, &cell.floor, true);
            cell.wall = cell.road && WallAt(ctx_, cx, cell.floor, cz);
        }
        return at->second;
    }
    size_t Cells() const { return cells_.size(); }

private:
    CpuContext* ctx_;
    const Checkpoints& course_;
    std::unordered_map<uint64_t, Cell> cells_;
};

// How far the way over `goals` stays on the road with `edge` to spare, up to kWayLooked (also when it ends before that).
float ClearWay(Ground& ground, GridVec at, const std::vector<GridVec>& goals, float edge) {
    float clear = 0;
    for (const GridVec& goal : goals) {
        float dx = goal[0] - at[0], dz = goal[2] - at[2];
        const float length = std::sqrt(dx * dx + dz * dz);
        if (length <= kGoalReached) continue;
        dx /= length;
        dz /= length;
        const float drive = std::min(length - kGoalReached, kWayLooked - clear);
        for (float d = 0; d < drive; d += kWayStep) {
            const float x = at[0] + d * dx, z = at[2] + d * dz, margin = clear + d < 600.0f ? std::min(edge, kWayMarginNear) : edge;
            const Ground::Cell& cell = ground.At(x, z, at[1]);
            if (!cell.road || (cell.wall && clear + d > 300.0f)) return clear + d;
            at[1] = cell.floor;
            if (!ground.At(x - margin * dz, z + margin * dx, at[1]).road || !ground.At(x + margin * dz, z - margin * dx, at[1]).road) return clear + d;
        }
        clear += drive;
        at[0] += drive * dx;
        at[2] += drive * dz;
        if (clear >= kWayLooked) break;
    }
    return kWayLooked;
}

// A stretch of the CPU route in driving order.
class GoalRoute {
public:
    void Add(uint32_t index) {
        const uint32_t section = Memory::Read32(Memory::Read32(kKmpManager) + 0x10);
        const uint32_t raw = Memory::Read32(Memory::Read32(Memory::Read32(section) + 4 * index) + 4);
        const GridVec at = ReadVec(raw);
        const float along = points_.empty() ? 0 : points_.back().along + GridHypot(at[0] - points_.back().at[0], at[2] - points_.back().at[2]);
        points_.push_back({index, at, Memory::ReadFloat32(raw + 0xC) * kRouteWidth, along});
    }
    size_t Size() const { return points_.size(); }
    uint32_t Index(size_t i) const { return points_[i].index; }
    float Along(size_t i) const { return points_[i].along; }
    // The first point past `along`.
    size_t Ahead(float along) const {
        size_t ahead = 0;
        while (ahead + 1 < points_.size() && points_[ahead].along <= along) ++ahead;
        return ahead;
    }
    // The place `along` units on, `side` units to the side but within the route's width there. from: the point before it.
    GridVec At(float along, float side, size_t& from) const {
        from = 0;
        while (from + 2 < points_.size() && points_[from + 1].along <= along) ++from;
        const Point &a = points_[from], &b = points_[from + 1];
        const float length = std::max(1.0f, b.along - a.along), t = std::clamp((along - a.along) / length, 0.0f, 1.0f);
        const float width = a.width + t * (b.width - a.width), out = std::clamp(side, -width, width);
        const float ux = (b.at[0] - a.at[0]) / length, uz = (b.at[2] - a.at[2]) / length;
        return GridVec{a.at[0] + t * (b.at[0] - a.at[0]) - out * uz, a.at[1] + t * (b.at[1] - a.at[1]), a.at[2] + t * (b.at[2] - a.at[2]) + out * ux};
    }
    // How far (x, y, z) is from the first `segments` of it, and where beside it that is.
    float Beside(float x, float y, float z, size_t segments, float& along, float& side) const {
        float best = 1.0e30f;
        for (size_t i = 0; i + 1 < points_.size() && i < segments; ++i) {
            const Point &a = points_[i], &b = points_[i + 1];
            const float dx = b.at[0] - a.at[0], dz = b.at[2] - a.at[2], length = GridHypot(dx, dz);
            if (length < 1) continue;
            const float px = x - a.at[0], pz = z - a.at[2], t = std::clamp((px * dx + pz * dz) / (length * length), 0.0f, 1.0f);
            const float off = GridHypot(px - t * dx, pz - t * dz);
            if (off >= best || std::fabs(a.at[1] + t * (b.at[1] - a.at[1]) - y) > 1200.0f) continue;
            best = off;
            along = a.along + t * length;
            side = (pz * dx - px * dz) / length;
        }
        return best;
    }

private:
    struct Point { uint32_t index; GridVec at; float width, along; };
    std::vector<Point> points_;
};

struct FirstWay { float clear = 0; bool own = false; GridVec goal{}; uint32_t point = 0; };

// The first goal from `start`, which is `along` the route and `side` units beside it: the route point ahead, or the farthest
// place on the route's line whose way stays on the road.
FirstWay FindFirstWay(Ground& ground, const GridVec& start, const GoalRoute& route, float along, float side) {
    FirstWay way;
    std::vector<GridVec> goals;
    auto pointsFrom = [&](size_t first) {
        for (size_t i = first; i < route.Size() && i < first + 5; ++i) {
            size_t unused;
            goals.push_back(route.At(route.Along(i), side, unused));
        }
    };
    const size_t ahead = route.Ahead(along);
    for (const float edge : kWayMargins) {
        goals.clear();
        pointsFrom(ahead);
        way = {ClearWay(ground, start, goals, edge), false, {}, route.Index(ahead)};
        for (const float distance : {3500.0f, 2800.0f, 2200.0f, 1700.0f, 1300.0f}) {
            if (way.clear >= kWayLooked) break;
            for (const float share : {1.0f, 0.5f, 0.0f}) {
                if (along + distance >= route.Along(route.Size() - 1)) continue;
                size_t from = 0;
                const GridVec goal = route.At(along + distance, share * side, from);
                goals.assign(1, goal);
                pointsFrom(from + 1);
                const float clear = ClearWay(ground, start, goals, edge);
                if (clear < way.clear + kWayStep) continue;
                way = {clear, true, goal, route.Index(from)};
            }
        }
        if (way.clear >= kWayLooked) break;
    }
    return way;
}

constexpr float kBranchNear = 1500.0f;  // a slot no further beside a branch may take it

// The grid's own route: from the point before the last row to a few past the start line, which is `line` units along it.
bool OwnRoute(uint32_t section, GoalRoute& route, float& line) {
    const uint32_t count = Memory::Read16(section + 4);
    if (g_roadWalk.empty()) return false;
    if (const uint32_t before = g_roadWay.before[g_roadWalk.back()]; before < count) route.Add(before);
    for (size_t k = g_roadWalk.size(); k-- > 0;) route.Add(g_roadWalk[k]);
    if (route.Size() < 2) return false;
    const float last = route.Along(route.Size() - 2);
    line = last + g_roadStart * (route.Along(route.Size() - 1) - last);
    for (uint32_t k = 0, i = g_roadWay.after[g_roadWalk.front()]; k < 4 && i < count; ++k, i = g_roadWay.after[i]) route.Add(i);
    return true;
}

// The roads of the grid by their number (RoadSlot): its own way, then the branches of g_roadWay. line: where the start line is along it
// (of a branch only once the grid has rows on it); segments: how many of its first ones a slot can be beside.
struct Road { GoalRoute route; float line = 0; size_t segments = SIZE_MAX; };

std::vector<Road> Roads(uint32_t section) {
    std::vector<Road> roads(1);
    if (!OwnRoute(section, roads[0].route, roads[0].line)) return {};
    for (const RouteWay::Branch& branch : g_roadWay.branches) {
        Road& road = roads.emplace_back();
        for (const uint32_t i : branch.points) road.route.Add(i);
        const size_t over = branch.first + branch.own;
        if (over < road.route.Size()) road.line = road.route.Along(over) + branch.back;
        road.segments = branch.own + 1;
    }
    return roads;
}

void SetGoals(CpuContext* ctx, std::vector<RoadSlot>& slots) {
    const uint32_t manager = Memory::Read32(kKmpManager);
    const uint32_t section = manager ? Memory::Read32(manager + 0x10) : 0;
    const uint32_t ckpt = manager ? Memory::Read32(manager + kKmpCkptSection) : 0;
    if (!section || !ckpt || Memory::Read32(kGridCourseColl) == 0) return;
    const std::vector<Road> roads = Roads(section);
    if (roads.empty()) return;
    static const bool noBranches = std::getenv("MKW100_TEST_START_ONE_WAY") != nullptr;  // to compare
    const Checkpoints course(ckpt);
    Ground ground(ctx, course);
    uint32_t direct = 0, own = 0, off = 0, branched = 0, elsewhere = 0, elsewhereOff = 0;
    for (RoadSlot& slot : slots) {
        const GridVec start{slot.x, slot.y - 60.0f, slot.z};
        FirstWay way = FindFirstWay(ground, start, roads[slot.road].route, roads[slot.road].line - slot.back, slot.side);
        // At a fork the rows go across all branches, and the grid's own way is only one of them: on Rainbow Road the karts on
        // the other one drove into the wall between the two and stood there until the game put them back after 13 seconds
        // (23.12.2026).
        bool other = false;
        for (uint32_t r = 0; r < roads.size() && !noBranches; ++r) {
            if (way.clear >= kWayLooked) break;
            float along = 0, side = 0;
            if (r == slot.road || roads[r].route.Size() < 2) continue;
            if (roads[r].route.Beside(slot.x, slot.y, slot.z, roads[r].segments, along, side) > kBranchNear) continue;
            const FirstWay there = FindFirstWay(ground, start, roads[r].route, along, side);
            if (there.clear < kWayLooked && there.clear < way.clear + 500.0f) continue;
            way = there;
            slot.side = side;
            other = true;
        }
        if (way.own || other) slot.point = way.point;
        slot.ownGoal = way.own;
        slot.goal = way.goal;
        slot.way = way.clear;
        branched += other;
        elsewhere += slot.road != 0;
        elsewhereOff += slot.road != 0 && way.clear < kWayLooked;
        ++(way.clear < kWayLooked ? off : way.own ? own : direct);
    }
    std::fprintf(stderr, "[start-grid] first goals: %u CPUs go straight for the route point ahead, %u get a goal of their own, %u find no way that stays on the road for %.0f units; %u take another branch of the route (%zu cells); of the %u on other roads %u find no such way\n",
                 direct, own, off, kWayLooked, branched, ground.Cells(), elsewhere, elsewhereOff);
}

// Along the straight way in steps of 60 units, on the floor: how far until a wall, or until the floor ends if `needFloor` (else a
// kart in the air keeps its height); `most` at the end. floor: its height there.
float GridWalk(CpuContext* ctx, const StartGrid::Place& from, const StartGrid::Place& to, float most, bool needFloor, float& floor) {
    const float dx = to.x - from.x, dz = to.z - from.z, length = std::max(1.0f, GridHypot(dx, dz)), end = std::min(length, most);
    floor = from.y;
    if (!StartGrid::FloorBelow(ctx, from.x, from.y + 50.0f, from.z, 700.0f, floor) && needFloor) return 0;
    for (float d = 60.0f; d < end; d += 60.0f) {
        const float x = from.x + d * dx / length, z = from.z + d * dz / length;
        if (WallAgainst(ctx, x, floor + 70.0f, z, kGridWalls, 40.0f, dx / length, dz / length)) return d;
        if (!StartGrid::FloorBelow(ctx, x, floor + 80.0f, z, 380.0f, floor) && needFloor) return d;
    }
    return most;
}

// Every kart of a row looks along the route beside it, so just before a bend the outer ones stood with their nose to the wall (Bowser's
// Castle, the user's picture, 29.12.2026). Where a wall is that close ahead the kart looks along its own way round the bend instead: at a
// place further on along the route, the smallest turn with a free road ahead. All others keep their direction.
constexpr float kFaceNear = 1000.0f, kFaceFree = 2000.0f;

void TurnFromWalls(CpuContext* ctx, std::vector<RoadSlot>& slots, uint32_t field) {
    static const bool off = std::getenv("MKW100_TEST_START_NO_TURN") != nullptr;  // to compare: only counts
    const uint32_t manager = Memory::Read32(kKmpManager), section = manager ? Memory::Read32(manager + 0x10) : 0;
    if (!section || Memory::Read32(kGridCourseColl) == 0) return;
    const std::vector<Road> roads = Roads(section);
    if (roads.empty()) return;
    const auto free = [&](const RoadSlot& slot, float degrees, float most, bool needFloor) {
        const float turn = degrees * kGridPi / 180.0f;
        float floor = 0;
        return GridWalk(ctx, {slot.x, slot.y, slot.z}, {slot.x + 9000.0f * GridSin(turn), slot.y, slot.z + 9000.0f * GridCos(turn)}, most, needFloor, floor);
    };
    const auto between = [](float a, float b) { return std::remainder(a - b, 360.0f); };
    uint32_t facing = 0, turned = 0, left = 0, at = 0, told = 0, boxed = 0;
    float most = 0;
    for (RoadSlot& slot : slots) {
        ++at;
        const float now = free(slot, slot.heading, kFaceNear, false);
        if (now >= kFaceNear) continue;
        ++facing;
        std::vector<float> ways;
        const auto look = [&](const GoalRoute& on, float along, float side) {
            for (const float distance : {1300.0f, 1700.0f, 2200.0f, 2800.0f, 3500.0f}) {
                if (along + distance >= on.Along(on.Size() - 1)) break;
                for (const float share : {1.0f, 0.5f, 0.0f}) {
                    size_t unused = 0;
                    const GridVec to = on.At(along + distance, share * side, unused);
                    ways.push_back(GridAtan2(to[0] - slot.x, to[2] - slot.z) * 180.0f / kGridPi);
                }
            }
        };
        look(roads[slot.road].route, roads[slot.road].line - slot.back, slot.side);
        for (uint32_t r = 0; r < roads.size(); ++r) {
            float along = 0, side = 0;
            if (r == slot.road || roads[r].route.Size() < 2) continue;
            if (roads[r].route.Beside(slot.x, slot.y, slot.z, roads[r].segments, along, side) < kBranchNear) look(roads[r].route, along, side);
        }
        const float ahead = ways.empty() ? slot.heading : ways[std::min<size_t>(5, ways.size() - 1)];  // round the bend, on the route's line
        const auto nearer = [&](float to) { return [&, to](float a, float b) { return std::fabs(between(a, to)) < std::fabs(between(b, to)); }; };
        std::stable_sort(ways.begin(), ways.end(), nearer(slot.heading));
        std::vector<float> others;  // none of them free: any direction, the nearest to the route's first
        for (float turn = 10.0f; turn <= 100.0f; turn += 10.0f) others.insert(others.end(), {slot.heading + turn, slot.heading - turn});
        std::stable_sort(others.begin(), others.end(), nearer(ahead));
        ways.insert(ways.end(), others.begin(), others.end());
        float best = now, heading = slot.heading;
        for (const float way : ways) {
            if (best >= kFaceFree) break;
            if (std::fabs(between(way, slot.heading)) > 120.0f) continue;
            if (const float is = free(slot, way, kFaceFree, true); is > best + 200.0f) { best = is; heading = way; }
        }
        const float turn = between(heading, slot.heading);
        left += best < kFaceNear;
        turned += turn != 0;
        most = std::max(most, std::fabs(turn));
        if (told++ < 12) {
            std::fprintf(stderr, "[start-grid] place %u of %u faces a wall %.0f units ahead at (%.0f, %.0f, %.0f): turns %.0f degrees, then free for %.0f\n", at, field, now, slot.x, slot.y, slot.z, turn, best);
        }
        if (best < kFaceNear && boxed++ < 16) {  // walls all round, or a check that is wrong here
            std::string round;
            for (int k = 0; k < 8; ++k) {
                const float way = slot.heading + 45.0f * float(k);
                round += " " + std::to_string(int(free(slot, way, kFaceNear, false))) + "/" + std::to_string(int(free(slot, way, kFaceNear, true)));
            }
            float floor = 0;
            const bool has = StartGrid::FloorBelow(ctx, slot.x, slot.y + 50.0f, slot.z, 700.0f, floor);
            uint32_t walls = 0, here = 0;
            for (uint32_t type = 0; type < 32; ++type) {
                if (has && Touches(ctx, slot.x, floor + 70.0f, slot.z, 1u << type, 40.0f)) walls |= 1u << type;
                if (has && Touches(ctx, slot.x, floor, slot.z, 1u << type, 30.0f)) here |= 1u << type;
            }
            std::fprintf(stderr, "[start-grid] boxed in: place %u of %u at (%.0f, %.0f, %.0f), floor %.0f, types there %08X, at the kart's height %08X; free every 45 degrees, wall/floor:%s\n",
                         at, field, slot.x, slot.y, slot.z, has ? floor : -1.0f, here, walls, round.c_str());
        }
        if (!off) slot.heading = heading;
    }
    std::fprintf(stderr, "[start-grid] facing: %u of %zu places of %u racers face a wall within %.0f units; %u turn away from it, by %.0f degrees at most, %u have a wall that near whichever way%s\n",
                 facing, slots.size(), field, kFaceNear, turned, most, left, off ? " (off)" : "");
}

std::vector<RoadSlot> g_roadSlots;
bool g_roadOk = false;

// Room for one kart that is `own` times the usual size in a grid laid at `distance` times the usual distances: it takes `place`,
// in the middle of the road, and the slots it would stand on go. False: fewer than `karts` are left.
bool ClearAround(std::vector<RoadSlot>& slots, uint32_t karts, uint32_t place, float distance, float own) {
    if (place == 0 || place > karts || place > slots.size()) return false;
    const auto middle = [&](size_t at) {  // of the row that slot is in
        RoadSlot m = slots[at];
        const RoadSlot *a = &slots[at], *b = &slots[at];
        for (const RoadSlot& s : slots) {
            if (s.road != m.road || s.row != m.row) continue;
            if (s.side < a->side) a = &s;
            if (s.side > b->side) b = &s;
        }
        m.x = (a->x + b->x) / 2; m.y = (a->y + b->y) / 2; m.z = (a->z + b->z) / 2; m.side = (a->side + b->side) / 2;
        return m;
    };
    const float reach = (own + distance) / 2 * 0.98f;  // half of each kart's own room
    size_t at = place - 1;
    RoadSlot mine = middle(at);
    const auto inTheWay = [&](const RoadSlot& s) {
        if (s.road != mine.road) return GridHypot(s.x - mine.x, s.z - mine.z) < reach * kGridRowDepth && std::fabs(s.y - mine.y) < 1000.0f;
        return std::fabs(s.back - mine.back) < reach * kGridRowDepth && std::fabs(s.side - mine.side) < reach * kGridLaneSpacing;
    };
    for (uint32_t tries = 0; tries < 8; ++tries) {  // the slots that go ahead of it move it back
        const size_t gone = size_t(std::count_if(slots.begin(), slots.begin() + ptrdiff_t(at), inTheWay));
        const size_t next = std::min(place - 1 + gone, slots.size() - 1);
        if (next == at) break;
        at = next;
        mine = middle(at);
    }
    std::erase_if(slots, inTheWay);
    if (slots.size() + 1 < karts) return false;
    slots.insert(slots.begin() + ptrdiff_t(std::min<size_t>(place - 1, slots.size())), mine);
    slots.resize(karts);
    return true;
}

// The place of the player's racer on the grid, as Raceinfo::GetInitialPhysicsValues asks for it. Only until GO: later its place in the race.
uint32_t OwnPlace(uint32_t racers) {
    const uint32_t raceinfo = Memory::Read32(0x809BD730);
    const uint32_t players = raceinfo ? Memory::Read32(raceinfo + 0xC) : 0, own = players ? Memory::Read32(players) : 0;
    if (own == 0 || Memory::Read32(raceinfo + 0x28) >= 2) return 0;
    return StartGrid::SlotOf(WideBytes::Read(own + 0x20), racers);
}

// The CPUs' first route point and goal come from their slot (SetGoals, start_route.cpp).
bool GuidedStart(uint32_t racers) { return racers > kGridKarts; }

// Karts of other sizes (chaos.h). 2 to 12 racers take the game's own grid unless one of them is bigger than usual.
constexpr float kGridGiant = 1.2f;  // a kart this much bigger than the grid's distances are for gets room of its own
bool BiggerThanUsual() { return Chaos::FieldSize() > 1.01f || Chaos::OwnSize() > kGridGiant; }

bool PlaceRoadGrid(CpuContext* ctx, uint32_t ktpt, uint32_t rank, uint32_t racers, uint32_t position, uint32_t rotation) {
    const uint32_t karts = StartGrid::SlotsFor(racers);
    std::vector<RoadSlot>& slots = g_roadSlots;
    bool& builtOk = g_roadOk;
    static uint32_t builtFor = 0, builtKarts = 0, builtManager = 0, builtPlace = 0;
    static float builtSize = 1, builtOwn = 1;
    const uint32_t manager = Memory::Read32(kKmpManager);
    const float size = Chaos::FieldSize(), own = Chaos::OwnSize();
    const bool alone = own > std::max(size, kGridClosest) * kGridGiant;  // the player's kart is a giant among smaller ones
    uint32_t place = alone ? OwnPlace(racers) : 0;
    if (alone && place == 0) place = builtPlace;
    if (builtFor != ktpt || builtKarts != karts || builtManager != manager || builtSize != size || builtOwn != own || builtPlace != place) {
        builtFor = ktpt; builtKarts = karts; builtManager = manager; builtSize = size; builtOwn = own; builtPlace = place;
        // MKW100_TEST_GRID_SQUEEZE=<0.5 to 1>: starts with that distance, to see a big field's crowding in a
        // smaller one.
        static const float widest = [] { const char* t = std::getenv("MKW100_TEST_GRID_SQUEEZE"); return t ? float(std::atof(t)) : 1.0f; }();
        static const bool noRoadOnly = std::getenv("MKW100_TEST_GRID_OFF_ROAD") != nullptr;  // to compare
        // Too many karts for one lap: closer rows and lanes (a kart is about 150 wide and 200 long). 10240 fit
        // at 0.6 on all but Wario's Gold Mine.
        auto build = [&](uint32_t field) {
            bool lapFull = false;
            const CourseFloorOnly courseOnly(true);
            return widest >= 1.0f && !noRoadOnly && BuildRoadGrid(ctx, ktpt, field, slots, 1.0f, lapFull, kGridRoadPart);
        };
        // The grid of a field; how far apart it stands, 0 if it does not fit. Bigger karts stand that much farther apart, or as far
        // as there is room for: on the road first, then as the big fields do. A try that does not fit says about how far that is.
        // Smaller karts stand closer, as far as their size allows, before anybody goes on the grass or the field takes more of the lap.
        const auto layOut = [&](uint32_t field) {
            bool lapFull = false;
            const auto nextTry = [&](float distance, float least) {
                const float fits = slots.empty() ? 0.9f : 1.1f * std::sqrt(float(slots.size()) / float(field));
                return std::max(least, distance * std::min(0.9f, fits));
            };
            for (float distance = size; distance > 1.01f && widest >= 1.0f && !noRoadOnly;) {
                const CourseFloorOnly courseOnly(true);
                if (BuildRoadGrid(ctx, ktpt, field, slots, distance, lapFull, kGridRoadPart) || BuildRoadGrid(ctx, ktpt, field, slots, distance, lapFull, 0)) {
                    std::fprintf(stderr, "[start-grid] karts of %.2f times the usual size: %.2f times the usual distances\n", size, distance);
                    return distance;
                }
                if (!lapFull) break;
                distance = nextTry(distance, 1.0f);
            }
            if (build(field)) return 1.0f;
            // A lap too short even so (10,240 karts of half the size on Baby Park): as close as the biggest fields of usual karts, kGridJam.
            const float least = std::max(size, kGridClosest), jam = std::max(size * kGridJam, kGridClosest);
            const std::array<std::array<float, 3>, 4> tries{{{kGridRoadPart, 1.0f, least}, {1.0f, 1.0f, least},  // part of the lap, first distance, closest
                                                             {kGridRoadPart, 0.95f * least, jam}, {1.0f, 0.95f * least, jam}}};
            for (const auto& [part, first, closest] : tries) {
                if (least > 0.95f || widest < 1.0f || noRoadOnly) break;
                if (first < closest) break;
                for (float distance = first;; distance = nextTry(distance, closest)) {
                    const CourseFloorOnly courseOnly(true);
                    if (BuildRoadGrid(ctx, ktpt, field, slots, distance, lapFull, part)) {
                        std::fprintf(stderr, "[start-grid] karts of %.2f times the usual size: %.2f times the usual distances\n", size, distance);
                        return distance;
                    }
                    if (!lapFull || distance <= closest) break;
                }
            }
            for (const bool objectFloors : {false, true}) {
                lapFull = false;
                for (const float squeeze : {1.0f, 0.85f, 0.7f, 0.6f, 0.55f, 0.5f}) {
                    if (squeeze > widest + 0.01f) continue;
                    const CourseFloorOnly courseOnly(!objectFloors);
                    if (BuildRoadGrid(ctx, ktpt, field, slots, squeeze, lapFull, 0)) return squeeze;
                    if (!lapFull) break;
                    std::fprintf(stderr, "[start-grid] %u karts do not fit one lap at %.2f of the usual distances%s\n", field, squeeze,
                                 objectFloors ? ", object floors included" : "");
                }
            }
            return 0.0f;
        };
        // MKW100_TEST_GRID_COUNTS=<racers>,...: lays the grids of these fields first, for their log lines.
        if (const char* counts = std::getenv("MKW100_TEST_GRID_COUNTS")) {
            for (const char* at = counts; *at != 0; at += *at == ',') {
                char* rest = nullptr;
                const uint32_t field = uint32_t(std::strtoul(at, &rest, 10));
                if (rest == at) break;
                at = rest;
                g_gridRunUp = g_gridRoads = GuidedStart(field);
                if (size > 1.01f || size < 0.95f) std::fprintf(stderr, "[start-grid] %u racers: %.2f times the usual distances\n", field, layOut(field));
                else {
                    const bool road = build(field);
                    std::fprintf(stderr, "[start-grid] %u racers: %s\n", field, road ? "on the road" : "need the off-road");
                    if (!road && layOut(field) == 0) continue;
                    if (GuidedStart(field)) SetGoals(ctx, slots);
                    TurnFromWalls(ctx, slots, field);
                }
            }
        }
        g_gridRunUp = g_gridRoads = GuidedStart(racers);
        float distance = layOut(karts);
        builtOk = distance > 0;
        if (builtOk && alone && place != 0 && own > distance * kGridGiant) {
            // Again, with a slot more for each that the giant takes away.
            const float across = 2 * std::ceil((own + distance) / 2 / distance) + 1;
            const uint32_t more = uint32_t(1.3f * across * std::min(across, std::max(1.0f, float(kGridMaxRoadLanes) / distance)));
            distance = layOut(karts + more);
            const bool room = distance > 0 && ClearAround(slots, karts, place, distance, own);
            std::fprintf(stderr, "[start-grid] your kart, %.2f times the usual size, in place %u: %s\n", own, place, room ? "room around it" : "no room to spare");
            if (!room) builtOk = layOut(karts) > 0;
        }
        // MKW100_TEST_START_STRAIGHT: every CPU straight for the route point ahead, to compare
        // (MKW100_TEST_START_COLUMNS, start_route.cpp, too).
        if (builtOk && GuidedStart(racers) && std::getenv("MKW100_TEST_START_STRAIGHT") == nullptr &&
            std::getenv("MKW100_TEST_START_COLUMNS") == nullptr) {
            SetGoals(ctx, slots);
        }
        if (builtOk) TurnFromWalls(ctx, slots, racers);
    }
    if (!builtOk || rank == 0 || rank > slots.size()) return false;
    const RoadSlot& slot = slots[rank - 1];
    Memory::WriteFloat32(position, slot.x);
    Memory::WriteFloat32(position + 4, slot.y);
    Memory::WriteFloat32(position + 8, slot.z);
    if (rotation) {
        Memory::WriteFloat32(rotation, 0);
        Memory::WriteFloat32(rotation + 4, slot.heading);
        Memory::WriteFloat32(rotation + 8, 0);
    }
    return true;
}

bool BlockFits(uint32_t section, const Grid& grid, uint32_t row, int side) {
    for (const GridVec& slot : grid.slots) {
        const float x = slot[0] + grid.rowShift[0] * row + grid.sideShift[0] * side;
        const float z = slot[2] + grid.rowShift[2] * row + grid.sideShift[2] * side;
        if (!OnCourse(section, x - grid.sideX * kGridMargin, z - grid.sideZ * kGridMargin) ||
            !OnCourse(section, x + grid.sideX * kGridMargin, z + grid.sideZ * kGridMargin)) {
            return false;
        }
    }
    return true;
}

// Block `block` (1 or more): its row and side among the placements that fit, or straight rows.
// The placements found are kept for the race's next karts (every kart asks for its own block, and
// past 255 karts the search from the front took seconds).
void PlaceBlock(const Grid& grid, uint32_t block, uint32_t& row, int& side) {
    const uint32_t manager = Memory::Read32(kKmpManager);
    const uint32_t section = manager == 0 ? 0 : Memory::Read32(manager + kKmpCkptSection);
    struct Placement { uint32_t row; int side; };
    static std::vector<Placement> found;
    static uint32_t foundSection = 0;
    static GridVec foundFront{};
    static uint32_t nextRow = 0;
    static int nextK = 0;
    if (foundSection != section || foundFront != grid.slots[0]) {
        found.clear();
        foundSection = section;
        foundFront = grid.slots[0];
        nextRow = 0;
        nextK = 0;
    }
    for (; found.size() < block && nextRow < kGridMaxRows; ++nextRow, nextK = 0) {
        for (; nextK <= 2 * kGridMaxSide && found.size() < block; ++nextK) {
            const int s = (nextK + 1) / 2 * (nextK % 2 == 1 ? 1 : -1);  // 0, 1, -1, 2, -2, ...
            if ((nextRow == 0 && s == 0) || !BlockFits(section, grid, nextRow, s)) {
                continue;
            }
            found.push_back({nextRow, s});
        }
        if (found.size() >= block) break;
    }
    if (block <= found.size()) {
        row = found[block - 1].row;
        side = found[block - 1].side;
        return;
    }
    row = block;
    side = 0;
}

} // namespace

extern "C" void KTPT_CalcCoordinates_80514b24(CpuContext* ctx) {
    // u8 rank and count; past 255 karts the whole values the wbyte loads give (guest_abi/wide_bytes.h).
    const auto racerValue = [](uint32_t value) {
        return WideBytes::Enabled() && value < WideBytes::kLimit ? value : value & 0xFF;
    };
    const uint32_t count = racerValue(ctx->gpr[7]);
    uint32_t rank = racerValue(ctx->gpr[6]);
    rank = StartGrid::SlotOf(rank, count);
    const uint32_t holder = ctx->gpr[3];
    const uint32_t position = ctx->gpr[4];
    const uint32_t rotation = ctx->gpr[5];
    // MKW100_TEST_ROAD_GRID: CPU-driven test races take the interactive (road) grid too, so a
    // performance case starts like a real race.
    static const bool roadInTests = std::getenv("MKW100_TEST_ROAD_GRID") != nullptr;
    const bool road = !BootRace::CpuDriven() || BootRace::Studio() || roadInTests;
    static bool reading = false;  // the 12-kart grid is read below, through this same function
    if (count <= kGridKarts || rank == 0) {
        MKW_GUEST_NEXT(80514B24)(ctx);
        // The minimap asks for a grid of one: the start line.
        if (count > 1 && rank != 0 && position != 0 && road && !reading && BiggerThanUsual()) {
            PlaceRoadGrid(ctx, Memory::Read32(holder), rank, count, position, rotation);
        }
        return;
    }
    const uint32_t block = (rank - 1) / kGridKarts;
    const uint32_t slot = (rank - 1) % kGridKarts;
    // The kart's own column and row within the 12-kart grid, rotation included.
    ctx->gpr[6] = slot + 1;
    ctx->gpr[7] = kGridKarts;
    const CpuContext entry = *ctx;
    MKW_GUEST_NEXT(80514B24)(ctx);
    if ((block == 0 && !road) || position == 0) {
        return;
    }
    const CpuContext after = *ctx;
    // Every slot of the 12-kart grid, written to a frame below the caller's stack.
    Grid grid{};
    *ctx = entry;
    ctx->gpr[1] -= kGridFrame;
    const uint32_t out = ctx->gpr[1] + 0x10;
    const CpuContext probe = *ctx;
    reading = true;
    for (uint32_t i = 0; i < kGridKarts; ++i) {
        *ctx = probe;
        ctx->gpr[4] = out;
        ctx->gpr[5] = 0;
        ctx->gpr[6] = i + 1;
        InvokeIndirectCpu(kGridCalcCoordinates, ctx);
        grid.slots[i] = ReadVec(out);
    }
    reading = false;
    *ctx = after;

    const uint32_t ktpt = Memory::Read32(holder);
    const float heading = Memory::ReadFloat32(ktpt + kKtptRotation + 4) * kGridPi / 180.0f;
    const float fx = GridSin(heading);
    const float fz = GridCos(heading);
    grid.sideX = fz;
    grid.sideZ = -fx;
    float least = 0.0f;
    float most = 0.0f;
    for (uint32_t i = 0; i < kGridKarts; ++i) {
        const float across = grid.slots[i][0] * grid.sideX + grid.slots[i][2] * grid.sideZ;
        least = i == 0 || across < least ? across : least;
        most = i == 0 || across > most ? across : most;
    }
    if (road && PlaceRoadGrid(ctx, ktpt, rank, count, position, rotation)) {
        return;
    }
    if (block == 0) {
        return;  // no route found: ranks 1..12 keep the slot the game's function wrote
    }
    const float width = (most - least) * kGridColumns / (kGridColumns - 1);
    const GridVec& front = grid.slots[kGridFrontRank - 1];
    const GridVec& third = grid.slots[kGridThirdRowRank - 1];
    for (int k = 0; k < 3; ++k) {
        grid.rowShift[k] = 2.0f * (third[k] - front[k]);
    }
    grid.sideShift = {grid.sideX * width, 0.0f, grid.sideZ * width};

    uint32_t row = 0;
    int side = 0;
    PlaceBlock(grid, block, row, side);
    const GridVec& own = grid.slots[slot];
    for (uint32_t k = 0; k < 3; ++k) {
        Memory::WriteFloat32(position + k * 4,
                             own[k] + grid.rowShift[k] * static_cast<float>(row) + grid.sideShift[k] * static_cast<float>(side));
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80514B24, KTPT_CalcCoordinates_80514b24, "KTPT_CalcCoordinates_80514b24");

namespace StartGrid {
bool Meets(CpuContext* ctx, float x, float y, float z, float radius) {
    constexpr uint32_t kSeen = kGridDrivable | kGridOffRoad | (1u << 0x0C) | (1u << 0x0F) | (1u << 0x19) | (1u << 0x1E);  // walls but the invisible ones
    return Touches(ctx, x, y, z, kSeen, radius);
}
bool FloorBelow(CpuContext* ctx, float x, float y, float z, float depth, float& floor) {
    for (float h = y; h >= y - depth; h -= 20.0f) {
        if (!Touches(ctx, x, h, z, kGridDrivable, 10.0f)) continue;
        floor = h;
        return true;
    }
    return false;
}

bool WallAhead(CpuContext* ctx, const Place& from, const Place& to, float most) {
    float floor = 0;
    return GridWalk(ctx, from, to, most, false, floor) < most;
}

bool WayFree(CpuContext* ctx, const Place& from, const Place& to) {
    float floor = 0;
    return GridWalk(ctx, from, to, 1.0e9f, true, floor) >= 1.0e9f && std::fabs(floor - to.y) < 400.0f;
}

bool Reach(CpuContext* ctx, const Place& from, float x, float z, float& floor) {
    const CourseFloorOnly courseOnly(true);
    return GridWalk(ctx, from, {x, from.y, z}, 1.0e9f, true, floor) >= 1.0e9f && FloorBelow(ctx, x, floor + 80.0f, z, 380.0f, floor);
}

bool CanStand(CpuContext* ctx, float x, float floor, float z, float edge) {
    constexpr uint32_t kThrown = (7u << 0x06) | (1u << 0x13);  // boost panel, boost ramp, jump pad, half-pipe ramp
    const CourseFloorOnly courseOnly(true);
    if (InFallBoundary(ctx, x, floor + 50.0f, z) || Touches(ctx, x, floor, z, kGridFallTypes | kThrown, 100.0f)) return false;
    if (Touches(ctx, x, floor + kGridWallHeight, z, kGridWalls, kGridWallRadius)) {  // under a bridge the wall above only pushes down
        for (const auto& [ux, uz] : {std::pair{1.0f, 0.0f}, std::pair{-1.0f, 0.0f}, std::pair{0.0f, 1.0f}, std::pair{0.0f, -1.0f}})
            if (WallAgainst(ctx, x, floor + kGridWallHeight, z, kGridWalls, kGridWallRadius, ux, uz)) return false;
    }
    for (const int dx : {-1, 0, 1}) {
        for (const int dz : {-1, 0, 1}) {
            float beside = 0;
            if ((dx != 0 || dz != 0) && (!FloorBelow(ctx, x + float(dx) * edge, floor + 80.0f, z + float(dz) * edge, 160.0f, beside) ||
                                         std::fabs(beside - floor) > 80.0f)) return false;
        }
    }
    return true;
}

std::vector<Place> AcrossRoad(CpuContext* ctx, uint32_t rows, uint32_t across, std::vector<Place> taken) {
    constexpr float kEdge = 200.0f, kAway = 1500.0f, kLeast = 250.0f, kMost = 450.0f;  // kLeast, kMost: from one place to the next
    std::vector<Place> places;
    const uint32_t manager = Memory::Read32(kKmpManager);
    const uint32_t starts = manager ? Memory::Read32(manager + 0x8) : 0, paths = manager ? Memory::Read32(manager + 0xC) : 0;
    const uint32_t section = manager ? Memory::Read32(manager + 0x10) : 0, ckpt = manager ? Memory::Read32(manager + kKmpCkptSection) : 0;
    if (!starts || !paths || !section || !ckpt || rows == 0 || Memory::Read16(starts + 4) == 0 || Memory::Read32(kGridCourseColl) == 0) return places;
    const uint32_t count = Memory::Read16(section + 4);
    RouteWay way;
    if (count == 0 || count > 255 || !FindRouteWay(section, paths, ReadVec(Memory::Read32(Memory::Read32(Memory::Read32(starts)))), way)) return places;
    const auto pointAt = [&](uint32_t i) { return ReadVec(Memory::Read32(Memory::Read32(Memory::Read32(section) + 4 * i) + 4)); };
    // The lap, back from the start line.
    struct Stretch { GridVec from, to; float back, length; };  // to: nearer to the line, `back` units before it
    std::vector<Stretch> lap;
    float all = 0;
    for (uint32_t at = way.startEnd, guard = 0; guard < count; ++guard) {
        const uint32_t before = way.before[at];
        if (before >= count) break;
        const GridVec from = pointAt(before);
        GridVec to = pointAt(at);
        if (guard == 0) for (int k = 0; k < 3; ++k) to[k] = from[k] + way.startFraction * (to[k] - from[k]);
        const float length = GridHypot(to[0] - from[0], to[2] - from[2]);
        if (length > 1) lap.push_back({from, to, all, length});
        all += length;
        if ((at = before) == way.startEnd) break;
    }
    if (lap.empty()) return places;
    const Checkpoints course(ckpt);
    const auto row = [&](float back, bool grass) {
        const auto it = std::find_if(lap.begin(), lap.end(), [&](const Stretch& s) { return back < s.back + s.length; });
        if (back < 0 || it == lap.end()) return false;
        const Stretch& s = *it;
        const float dx = s.to[0] - s.from[0], dy = s.to[1] - s.from[1], dz = s.to[2] - s.from[2], t = 1.0f - (back - s.back) / s.length;
        const float cx = s.from[0] + t * dx, cy = s.from[1] + t * dy + 50.0f, cz = s.from[2] + t * dz, nx = dz / s.length, nz = -dx / s.length;
        const auto beside = std::find_if(taken.begin(), taken.end(), [&](const Place& p) { return GridHypot(p.x - cx, p.z - cz) < kAway && std::fabs(p.y - cy) < 1500.0f; });
        float middle = cy;
        const auto bad = [&](float x, float y, float z) { return WallAt(ctx, x, y, z) || (!grass && Touches(ctx, x, y, z, kGridOffRoad)); };
        if (beside != taken.end() || std::fabs(dy) > kGridMaxSlope * s.length || !RoadOk(ctx, course, cx, cy, cz, &middle) || bad(cx, middle, cz)) return false;
        std::vector<std::pair<float, float>> floors{{0.0f, middle}};  // lateral, floor
        std::array<float, 2> reach{0, 0};
        for (const int side : {0, 1}) {
            float h = middle, next = middle;
            for (float out = kGridProbe; out <= kGridReach; out += kGridProbe, h = next) {
                const float l = side == 0 ? -out : out;
                if (!RoadOk(ctx, course, cx + l * nx, h, cz + l * nz, &next, true) || bad(cx + l * nx, next, cz + l * nz)) break;
                floors.push_back({l, next});
                reach[size_t(side)] = l;
            }
        }
        const float width = reach[1] - reach[0] - 2 * kEdge;
        if (width < 0) return false;
        const uint32_t many = std::min(across, uint32_t(width / kLeast) + 1);
        const float apart = many > 1 ? std::min(kMost, width / float(many - 1)) : 0.0f;
        const size_t had = places.size();
        for (uint32_t i = 0; i < many; ++i) {
            const float l = (reach[0] + reach[1]) / 2 + (float(i) - float(many - 1) / 2) * apart;
            const auto floor = std::min_element(floors.begin(), floors.end(), [&](const auto& a, const auto& b) { return std::fabs(a.first - l) < std::fabs(b.first - l); });
            Place place{cx + l * nx, 0, cz + l * nz};
            if (FloorBelow(ctx, place.x, floor->second + 150.0f, place.z, 500.0f, place.y)) places.push_back(place);
        }
        if (places.size() == had) return false;
        taken.push_back({cx, cy, cz});
        return true;
    };
    const float apart = all / float(rows);
    for (uint32_t i = 0; i < rows; ++i) {
        const float due = (float(i) + 0.5f) * apart;
        bool found = false;
        for (const bool grass : {false, true}) {  // on tracks that are off-road from side to side
            for (float off = 0; !found && off < 0.45f * apart; off += 200.0f) found = row(due + off, grass) || (off > 0 && row(due - off, grass));
        }
    }
    return places;
}

// MKW100_TEST_START_PLACE=<place>: the racer in the last place (racer 0 in a boot race) swaps grid
// slots with that place, so a test's camera starts inside the field. --race-start=<place> does the same.
uint32_t PlaceOf(uint32_t place, uint32_t racers) {
    static const uint32_t testPlace = [] { const char* t = std::getenv("MKW100_TEST_START_PLACE"); return t ? uint32_t(std::atoi(t)) : BootRace::StartPlace(); }();
    if (testPlace == 0 || testPlace >= racers) return place;
    return place == racers ? testPlace : place == testPlace ? racers : place;
}

// MKW100_TEST_GRID_FOR=<slots>: lays the grid of a field that big and spreads this race's racers evenly
// over it, so a short race with few racers tries all of a big grid (docs/mkw100/racers-1024.md).
// MKW100_TEST_GRID_FIRST=<slot>, with it: they take the slots from this one on instead, next to each
// other, so that part of the grid is as full as in the big race.
uint32_t SlotsFor(uint32_t racers) {
    static const uint32_t testSlots = [] { const char* t = std::getenv("MKW100_TEST_GRID_FOR"); return t ? uint32_t(std::atoi(t)) : 0u; }();
    return racers > 1 && testSlots > racers ? testSlots : racers;
}

uint32_t SlotOf(uint32_t place, uint32_t racers) {
    const uint32_t at = PlaceOf(place, racers), slots = SlotsFor(racers);
    if (slots == racers || at == 0 || at > racers) return at;
    static const uint32_t first = [] { const char* t = std::getenv("MKW100_TEST_GRID_FIRST"); return t ? uint32_t(std::atoi(t)) : 0u; }();
    if (first != 0) return std::min(first, slots - racers + 1) + at - 1;
    return 1 + uint32_t(uint64_t(at - 1) * (slots - 1) / (racers - 1));
}

bool OnRoad() {
    return g_roadOk;
}

float LapsBack(uint32_t place, uint32_t racers) {
    const uint32_t slot = SlotOf(place, racers);
    if (!g_roadOk || g_roadLap <= 0 || slot == 0 || slot > g_roadSlots.size()) return 0;
    return g_roadSlots[slot - 1].back / g_roadLap;
}

bool OnlyCourseFloor() { return t_courseFloorOnly; }

// The game's twelve places are three rows of four, 300 units apart, the first across the point. Here the rows go on to
// kRows and the columns out to 1050 units, each column as far back as the road goes on at its height, without a wall and
// kSide units from its edges, so that a kart can drive straight on to the point. Above a place there must be room for the drop.
std::vector<Place> RespawnPlaces(CpuContext* ctx, const Place& at, float backX, float backZ) {
    constexpr int kRows = 12, kColumns = 4, kStep = 100;  // columns: on each side
    constexpr float kApart = 300.0f, kSide = 200.0f, kDrop = 750.0f;
    std::vector<Place> places;
    const uint32_t manager = Memory::Read32(kKmpManager);
    const float length = GridHypot(backX, backZ);
    if (manager == 0 || length < 0.01f || Memory::Read32(kGridCourseColl) == 0) return places;
    backX /= length;
    backZ /= length;
    const CourseFloorOnly floors(true);
    const Checkpoints course(Memory::Read32(manager + kKmpCkptSection));
    float middle = 0;
    if (!RoadOk(ctx, course, at.x, at.y, at.z, &middle)) return places;
    const auto road = [&](float back, float side, float& floor) {  // on from a floor next to it
        const float x = at.x + back * backX + side * backZ, z = at.z + back * backZ - side * backX, last = floor;
        return RoadOk(ctx, course, x, last, z, &floor, true) && !WallAt(ctx, x, floor, z);
    };
    struct Found { int row, column; Place place; };
    std::vector<Found> found;
    for (const int hand : {-1, 1}) {
        float across = middle, out = 0;
        for (int column = 0; column < kColumns; ++column) {
            const float side = hand * (0.5f + column) * kApart;
            bool ok = true;
            for (; ok && out < std::fabs(side); out += 50.0f) ok = road(0, hand * (out + 50.0f), across);
            if (!ok) break;
            float floor = across, edge = across;
            if (!road(0, side + hand * kSide, edge)) break;
            for (int row = 0; row < kRows; ++row) {
                for (int step = kStep; ok && row > 0 && step <= int(kApart); step += kStep) ok = road((row - 1) * kApart + step, side, floor);
                for (const int to : {-1, 1}) {
                    edge = floor;
                    ok = ok && road(row * kApart, side + to * kSide, edge);
                }
                if (!ok) break;
                if (row < 3 && column < 2) continue;  // the game's own
                const float x = at.x + row * kApart * backX + side * backZ, z = at.z + row * kApart * backZ - side * backX;
                bool room = true;
                for (float above = 2 * kGridColumnStep; room && above <= kDrop; above += kGridColumnStep)
                    room = !Touches(ctx, x, floor + above, z, kGridDrivable | kGridFallTypes | kGridWalls);
                if (room) found.push_back({row, column, {x, floor - kGridColumnStep / 2, z}});
            }
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.row != b.row ? a.row < b.row : a.column < b.column; });
    for (const Found& one : found) places.push_back(one.place);
    return places;
}

float ClearAhead(uint32_t slot) { return g_roadOk && slot != 0 && slot <= g_roadSlots.size() ? g_roadSlots[slot - 1].way : -1; }

uint32_t CheckpointAt(uint32_t slot, float x, float z) {
    if (!g_roadOk || slot == 0 || slot > g_roadSlots.size()) return kNoCheckpoint;
    const RoadSlot& own = g_roadSlots[slot - 1];
    return GridHypot(own.x - x, own.z - z) < 50.0f ? own.checkpoint : kNoCheckpoint;
}

// On Rainbow Road the back of the grid lies under the start line, and the nearest route point in 3D
// was the line's own, one level up, so CPUs drove off the edge at it.
bool FirstGoalAt(uint32_t slot, float x, float y, float z, FirstGoal& goal) {
    if (!g_roadOk) return false;
    const RoadSlot* on = nullptr;
    // Within 50 units of its own slot the kart stands on it. Searching all slots for every kart, on
    // every update until GO, was 105 million distances an update at 10240 racers.
    if (slot != 0 && slot <= g_roadSlots.size()) {
        const RoadSlot& own = g_roadSlots[slot - 1];
        if (GridHypot(own.x - x, own.z - z) < 50.0f && std::fabs(own.y - y) < 600.0f) on = &own;
    }
    if (on == nullptr) {
        float best = 400.0f * 400.0f;
        for (const RoadSlot& other : g_roadSlots) {
            const float dx = other.x - x, dz = other.z - z, d = dx * dx + dz * dz;
            if (d < best && std::fabs(other.y - y) < 600.0f) { best = d; on = &other; }
        }
    }
    if (on == nullptr) return false;
    goal = {on->point, on->side, on->ownGoal, on->goal[0], on->goal[1], on->goal[2]};
    return true;
}
} // namespace StartGrid
