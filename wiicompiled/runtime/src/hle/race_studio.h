#pragma once

#include <cstdint>
#include <string_view>

struct CpuContext;

// mkw100 race studio: what a race recorded for a video needs, for everybody. scripts/mkw100/start-race.ps1 starts a race
// with the track, character, vehicle and racers of your choice; the panel here (F9) and its keys help the player's racer
// while it runs: give any item, keep a star going, look back, let the computer drive, no bumping. Offline races only,
// nothing of it is on by itself, and a race with its help is not a clean result (docs/mkw100/race-studio.md).
namespace RaceStudio {

// --race-help=<lap>:<item or repeat=...>,...: help for the player's racer from a lap on (boot_race.cpp).
bool ParseArgument(std::string_view arg);

void BindSettings();  // for the F10 menu (settings_menu.h)

// The window and the keys (settings_overlay.cpp).
void DrawPanel();
void HandleKey(uint32_t scancode, bool down);  // SDL_Scancode

// Game thread: around Item::Player::Update of every racer (item_cycler.cpp).
void BeforeItems(CpuContext* ctx, uint32_t itemPlayer);
void AfterItems(CpuContext* ctx, uint32_t itemPlayer);

// While the player's camera is updated (tv_camera.cpp): the look-back button is down if it should be. Gives the buttons there were
// before, to be put back with LookedBack; -1 if there is nothing to do.
int LookBack(CpuContext* ctx);
void LookedBack(CpuContext* ctx, int before, bool looks);  // looks: the camera did

// The computer steers the player's racer (auto_driver.cpp) while the race runs; everywhere else the pad is the player's.
bool ComputerDrives();
// Karts pass through each other, all of them (far_pairs.cpp).
bool NoBumps();

} // namespace RaceStudio
