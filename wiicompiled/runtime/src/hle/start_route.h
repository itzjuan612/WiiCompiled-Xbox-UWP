#pragma once

#include <cstdint>

struct CpuContext;

// start_route.cpp: on the road grid from 13 racers on and on every grid past 255, each CPU starts towards the route
// point ahead of its grid slot.
namespace StartRoute {
// Every Raceinfo::Update (race_oracle.cpp), any race.
void RaceFrame(CpuContext* ctx, uint32_t raceinfo);
} // namespace StartRoute

// Past 255 racers: CPUs that stand at a wall because their route point is behind it get one they can reach (cpu_way.cpp).
namespace CpuWay {
void RaceFrame(CpuContext* ctx, uint32_t raceinfo);
} // namespace CpuWay

// start_route.cpp: past 12 racers, karts that respawn in a race's first 20 seconds are logged
// ([start-check]), with their grid position.
namespace StartCheck {
// Every Raceinfo::Update (race_oracle.cpp).
void RaceFrame(uint32_t raceinfo);
} // namespace StartCheck

namespace PositionTrace {  // position_trace.cpp
void RaceFrame(uint32_t raceinfo);  // tests: MKW100_TEST_POSITIONS
}

namespace StarTrace {  // star_trace.cpp
void RaceFrame(CpuContext* ctx, uint32_t raceinfo);  // tests: MKW100_TEST_STAR_TRACE
}

// Past 255 racers: racers finishing in the same frame placed in order of time (forced_finish.cpp).
namespace FinishOrder {
void RaceFrame(uint32_t raceinfo);
} // namespace FinishOrder
