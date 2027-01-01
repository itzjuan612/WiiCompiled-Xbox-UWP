#pragma once

#include <array>
#include <cstdint>
#include <string_view>

struct CpuContext;

// mkw100 chaos options: speed, gravity, size and weight of the karts, items and more, for offline races. Everything is at its
// normal value by default, and then nothing here touches the game. The ranges are wide on purpose: what is far out may well
// break a race (docs/mkw100/race-studio.md). F10 (Items, Elimination and Chaos), Config.toml [chaos], and --chaos=<name>:<value>,... for one run.
namespace Chaos {

enum Option : uint32_t {
    kCc, kGravity, kSize, kMySize, kSizeMix, kSizeWave, kBulletSize, kWeight, kMyWeight, kHandling, kAcceleration, kGrip, kOffRoad, kItem, kBullets,
    kEveryone, kEveryoneFirst, kEveryoneAgain, kEveryoneWho, kRandomHits, kGo, kItemsEvery, kRain, kAllLand, kRainCloud, kRainPower, kLightning, kLightningLength, kExplosions, kBlueShells, kBombsEvery, kBombsRacers, kExtraBoxes, kBoxRain, kKnockout, kKnockoutRacers, kKnockoutLap, kKnockoutLapRacers, kKnockoutMe, kKnockoutFall, kKnockoutHit, kKnockoutNoBlue, kKnockoutStill, kKnockoutPlayers, kMegaSwap, kOptions
};
struct Entry {
    const char* key;     // in Config.toml and --chaos
    int low, high, normal;
    const char* label;   // what it is, for who reads this file: the F10 menu has names of its own (settings_menu_table.cpp)
    const char* help;
};
extern const std::array<Entry, kOptions> kEntries;

void BindSettings();                       // for the F10 menu (settings_menu.h)
bool ParseArgument(std::string_view arg);  // --chaos=

// Game thread.
void OnInitRace(uint32_t racedata);        // a race is set up: takes the settings for it (cc200.cpp)
int Value(Option option);                  // of the race that runs
bool OfflineRace();                        // the race that runs is one these options are for
int Cc();                                  // the engine class of this race, 0 for the game's own
float SpeedFactor(int cc);                 // against 150cc
float Gravity();                           // 1.0 normal
void Stats(uint32_t stats, uint32_t racer);  // the stats of this racer's kart, just made
uint32_t ItemFor(uint32_t item);           // the item a box gives
float FieldSize();                         // the biggest kart on the start grid but yours, 1.0 the usual size (start_grid.cpp)
float OwnSize();                           // yours there
float RacerSize(uint32_t racer);           // now, 1.0 the usual size (tv_camera.cpp)
uint32_t BlueShellsAtOnce();  // room for so many (item_limits.cpp), 0 without that option
uint32_t BombsAtOnce(uint32_t racers);     // Bob-ombs there has to be room for
uint32_t LightningFrames(uint32_t usual);  // how long lightning keeps a kart small (local_vs.cpp past 12 racers)
uint32_t BulletsAtOnce();                  // racers in a Bullet Bill before the item boxes give no more, 0 the game's own rule: one
int OnlyItem();  // the one item of every box, -1 without that option
bool AlwaysAccelerate();
void RacerFrame(CpuContext* ctx, uint32_t itemPlayer);  // each racer's items, once a frame (item_cycler.cpp)

} // namespace Chaos
