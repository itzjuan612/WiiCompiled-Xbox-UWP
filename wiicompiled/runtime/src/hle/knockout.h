#pragma once

#include <cstdint>

struct CpuContext;

// mkw100 knockout: every so many seconds the racers at the back go out, until one is left (chaos.h: knockout, knockout_racers,
// knockout_me), or at the end of each lap (Lap KO: knockout_lap, knockout_lap_racers); and whoever falls off or is hit goes out at once (knockout_fall, knockout_hit), with or without the rounds. Offline Grand Prix and VS races with any number of racers.
namespace Knockout {

void NewRace();  // a race is set up: nobody is out (chaos.cpp)
void PlanLaps(uint32_t racedata);  // and, once its options are known: the laps and rounds of Lap KO (chaos.cpp)
uint32_t Laps();  // Lap KO: the laps of this race, 0 without it (race_laps.cpp)
// Game thread, once a race step after Raceinfo::Update (race_oracle.cpp).
void RaceFrame(CpuContext* ctx, uint32_t raceinfo);

// The rest from any thread while the race steps.
void Hit(uint32_t racer, uint32_t kind);  // a hit counted: out after this step, if the race has that (chaos.h: knockout_hit)
// Which hits are a blue shell's: the kind of a hit is the same as a Bob-omb's. Round Kart::Collision::CheckItemCollision (teams.cpp):
void ItemsBegin(uint32_t collision);
void ItemsEnd();
void Exploded(bool blueShell);    // the kart touches the explosion of one, its hit comes next (landing_items.cpp)
bool ByBlueShell(bool any);       // the hit that is being given is one that does not count (chaos.h: knockout_no_blue); any: the game's "also when mega"
bool Any();                       // somebody is out
uint32_t StillIn(uint32_t racers);  // how many of them are not
// For what a place is worth (the items in a box): the place in the whole field with as large a share of it ahead. 500th of 1,000 still
// in is 4,991st of 10,000. The last of the last few counts for less than the last of many, as in the game's own table for few racers.
uint32_t PlaceInField(uint32_t place, uint32_t racers);
bool Out(uint32_t racer);         // this one is
double PlaceKey(uint32_t racer);  // for race_positions.cpp: below everybody still in, the later out the higher
// Out, and its kart has vanished: nothing of it needs calculating any more.
bool Gone(uint32_t racer);
bool GoneKart(uint32_t kart);     // a Kart::Player*

void DrawHud();  // how many are left and when the next ones go (settings_overlay.cpp)

} // namespace Knockout
