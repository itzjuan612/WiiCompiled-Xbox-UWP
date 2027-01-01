#pragma once

#include <cstdint>
#include <vector>

struct CpuContext;

// start_grid.cpp: the start grid of a race past 12 karts (the road grid: rows back along the CPU route).
namespace StartGrid {
// Where a CPU on the road grid drives first.
struct FirstGoal {
    uint32_t point = 0;     // the route point ahead; with a goal of its own, the one before that goal
    float side = 0;         // units to the side of the route, signed as a CPU's own offset (ENPTController +0x28)
    bool own = false;       // a goal of its own, on the way to the next route point: at x, y, z
    float x = 0, y = 0, z = 0;
};
// That of the slot a kart stands on (within 400 units across and 600 up or down): false without one.
// `slot`: its own grid slot (SlotOf), looked at first.
bool FirstGoalAt(uint32_t slot, float x, float y, float z, FirstGoal& goal);
// How far a CPU on this slot gets on the road by its first goal and the route after it (4500 is all that is looked at), -1
// if nobody looked.
float ClearAhead(uint32_t slot);
// The checkpoint (CKPT index) of the grid slot a kart stands on (within 50 units), 0xFFFF for none.
uint32_t CheckpointAt(uint32_t slot, float x, float z);
// Where the racer set to start at `place` starts: there, but for MKW100_TEST_START_PLACE.
uint32_t PlaceOf(uint32_t place, uint32_t racers);
// Its grid slot (1 in front): that place, but for MKW100_TEST_GRID_FOR.
uint32_t SlotOf(uint32_t place, uint32_t racers);
// The slots the grid has: one per racer, but for MKW100_TEST_GRID_FOR.
uint32_t SlotsFor(uint32_t racers);
// Whether this race's grid is the road grid, not the block grid behind the line.
bool OnRoad();
// How far back that slot is, in laps: near 1 for the last rows of a grid that goes round the whole
// lap and ends just past the start line. 0 without a road grid.
float LapsBack(uint32_t place, uint32_t racers);
// More places to put karts back at a respawn point (at) than the game's twelve, nearest first: rows further back and
// columns further out, where the road goes on (respawn_point.cpp). back: the way the game's rows go.
struct Place { float x, y, z; };
std::vector<Place> RespawnPlaces(CpuContext* ctx, const Place& at, float backX, float backZ);
// Whether this thread asks for the course's own floor just now, without those that belong to objects (kart_gates.cpp).
bool OnlyCourseFloor();
// The floor under (x, z), looked for from y down to y - depth, to 20 units.
bool FloorBelow(CpuContext* ctx, float x, float y, float z, float depth, float& floor);
// Whether a ball there touches the road or a wall one can see (tv_camera.cpp).
bool Meets(CpuContext* ctx, float x, float y, float z, float radius);
// A wall on the straight way between two places, at most `most` units from the first (cpu_way.cpp).
bool WallAhead(CpuContext* ctx, const Place& from, const Place& to, float most);
// A straight way with floor all along and no wall, up to the floor `to` is on.
bool WayFree(CpuContext* ctx, const Place& from, const Place& to);
// Straight on from `from` (y: the floor there) to (x, z): false when a wall or a gap is in the way. floor: its height there (battle_grid.cpp).
bool Reach(CpuContext* ctx, const Place& from, float x, float z, float& floor);
// Whether a kart can stand on that floor: it goes on for `edge` units on all sides, with no wall, no fall boundary and nothing that
// boosts a kart or throws it up.
bool CanStand(CpuContext* ctx, float x, float floor, float z, float edge);
// Places on the road: `rows` rows round the lap, evenly but not within 1500 units of `taken`, with up to `across` places each,
// from one side of the road to the other. y is the floor there. Fewer where there is no room (extra_boxes.cpp).
std::vector<Place> AcrossRoad(CpuContext* ctx, uint32_t rows, uint32_t across, std::vector<Place> taken);
} // namespace StartGrid
