#pragma once

#include <cstdint>

#include <dolphin/pad.h>

namespace AutoDriver {
// `--race-auto`: replace GameCube port 1's status for this frame with the scripted driver's input
// (runtime/src/hle/auto_driver.cpp). Does nothing in any other mode. Game thread only.
// `player` is the local racer it steers (0, or the netplay slot).
void FillPad(PADStatus& status, uint32_t player = 0);
// Tests: MKW100_TEST_SPLIT_PADS=<2 to 4> drives players 2 to 4 of a split screen the same way (--race-auto --race-locals), pads 2 to 4.
void FillLocalPads(PADStatus* statuses);
// Tests: MKW100_TEST_MENU_AUTO, the scripted driver without a boot race (menus, then races).
bool MenuAuto();
// MKW100_TEST_MENU_KEYS (input/pad.cpp) is through its steps: from here MKW100_TEST_MENU_AUTO presses.
void MenuKeysDone();
} // namespace AutoDriver
