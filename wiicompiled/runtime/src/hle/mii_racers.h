// mkw100: CPU racers race as Miis from files the player puts in UserData/Miis (mii_racers.cpp).
#pragma once

#include <cstdint>

struct CpuContext;

namespace MiiRacers {

// Racedata::InitRace, before the game's code and after the CPUs' characters are set: gives the
// menu scenario's CPU slots their Miis (or takes them back when the setting is off).
void OnInitRace(CpuContext* ctx, uint32_t racedata);

// While one lives, OnInitRace leaves the slots alone: the award ceremony moves the racers to other
// slots and runs InitRace on them, and each keeps the Mii it raced as.
struct KeepSlots {
    KeepSlots();
    ~KeepSlots();
};

// A new scene is being made: the last one's faces and pictures are gone.
void OnNewScene();

// Writes the racer's Mii name on a text pane when that racer is one of our CPU Miis: the game's name
// tags have only character names for CPUs.
void NameOnPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t racer);

// "Computer racers as Miis" in the F10 menu (settings_menu.h).
void BindSettings();

} // namespace MiiRacers
