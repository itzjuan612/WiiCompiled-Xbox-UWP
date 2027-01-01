#pragma once

#include <cstdint>

// battle_grid.cpp: the start places of a battle past 12 karts.
namespace BattleGrid {
// The racers of this race (Racedata*) start on the arena's own points, not on a start grid.
bool IsBattle(uint32_t racedata);
// A race is being built (Raceinfo's constructor, balloon_battle.cpp): its places are worked out when the first kart asks for its own.
void NewRace();
} // namespace BattleGrid
