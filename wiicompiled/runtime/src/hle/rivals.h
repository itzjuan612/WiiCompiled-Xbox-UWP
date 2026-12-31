#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

// mkw100: who the computer racers are. A mix of kinds, each a character (or any), a vehicle (or any that fits) and a share of the
// field: all Funky Kongs on the Flame Runner, all on the Quacker, half Bowsers and half Daisies, 100 Bowsers against 100 Marios.
// Offline Grand Prix, VS and battle: F10, Racers ([local_vs] rivals in Config.toml) for races from the menus, --race-rivals= for a race
// started straight away (boot_race.cpp, scripts/mkw100/start-race.ps1). Off by default.
//
// Written as <character>:<vehicle>:<share>,... with the game's ids or the word any, and "together" as one more entry: each kind then
// starts in one block, the first in front, instead of mixed. "3:any:100,0:any:100" is half Bowsers, half Marios. A character may also be
// light, medium or heavy: any of that weight.
//
// Team VS past 12 racers: with a fourth part, a team colour (1 red, 2 orange, 3 yellow, 4 green, 5 blue ... as in teams.cpp), a kind is on
// that team, and several kinds may be on one: "0:any:1000:1,7:any:1000:4" is 1000 red Marios against 1000 green Luigis. The word teams
// makes every kind without a colour a team of its own.
namespace Rivals {

struct Pick { uint32_t character, vehicle; };

bool ParseArgument(std::string_view arg);  // --race-rivals=

// One for each of `racers` computer racers in the order of their slots, which start back to front. Empty: no mix is set.
// `players`: the characters of the human racers, who are in the team of theirs, or of the colour they chose in F10, or in the first.
std::vector<Pick> DealForMenuRace(uint32_t racers, uint32_t seed, const std::vector<uint32_t>& players);  // seed: another order of "any" for each series
std::vector<Pick> DealForStartedRace(uint32_t racers, const std::vector<uint32_t>& players);              // the same each time

// The teams of a field of `racers`: each one's colour, the players first. Empty: the kinds are no teams. teams.cpp asks when a series
// starts, after the kinds were dealt, and for the team screen before that (`menu`): then only how many are in each team is right.
std::vector<uint8_t> TeamColours(uint32_t racers, bool menu);
bool TeamsInMenuRaces();  // F10

void BindSettings();  // for the F10 menu (settings_menu.h)

} // namespace Rivals
