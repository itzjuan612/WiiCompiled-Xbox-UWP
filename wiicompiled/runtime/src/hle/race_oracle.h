#pragma once

#include <cstdint>

namespace RaceOracle {
// The running trajectory hash of a scripted race (every racer's place, lap, progress and state flags
// folded in each race frame; race_oracle.cpp). The same on every client of a netplay race that has
// not desynced.
uint64_t Trajectory();
// Before each race of netplay's in-game room: a fresh check, as for the first race.
void Reset();
} // namespace RaceOracle
