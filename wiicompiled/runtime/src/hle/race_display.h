#pragma once

#include <cstdint>
#include <string_view>

struct CpuContext;

// mkw100: while the camera films another racer (tv_camera.h), the race display is that racer's: place, item, lap, time, speed and the
// "you" marker on the map. Only what is shown changes: the race goes on reading the player's own racer.
namespace RaceDisplay {

// Before the position counter's update: another racer's place is there at once, without the change of place (and its sound).
void PlaceCounter(CpuContext* ctx, uint32_t control, uint32_t ownRacer);
// After it: without the counter while the label takes its place; says whether it is hidden.
bool HidePlaceCounter(uint32_t control);

// The label that says whose view it is: "1st place view", "Crowd view"; nothing while the camera is on the player's own racer.
// With the place counter, in its place, or not at all: [local_vs] view_label, --race-view-label=, F9.
enum Label : int { kLabelWith, kLabelInstead, kLabelOff, kLabels };
bool ParseArgument(std::string_view arg);        // --race-view-label=with|instead|off, for this run (boot_race.cpp)
void SetLabelFromConfig(std::string_view word);
void RaceFrame(uint32_t raceinfo);               // once a race step, after TvCamera::RaceFrame
void RaceLeft();                                 // the race is quit or over and another scene comes (race_oracle.cpp)
bool Left();                                     // since then, until the next race's first step: its texts are gone
void DrawHud();                                  // on the screen (settings_overlay.cpp); a video has it from race_recorder.h
void DrawSetting();                              // in the race controls (F9)
void BindSettings();                             // for the F10 menu (settings_menu.h)

uint32_t ClockControl();                         // CtrlRaceTime of the first screen in this race, 0 before its first update

// While a map marker is placed: the racer shown looks like the local player on the map, and the player's own like the others.
class MapMarker {
public:
    MapMarker(CpuContext* ctx, uint32_t marker, uint32_t racer);
    ~MapMarker();
    MapMarker(const MapMarker&) = delete;
    MapMarker& operator=(const MapMarker&) = delete;
private:
    uint32_t m_type = 0, m_was = 0;
};

// While a part of the display is updated: the warnings of a shell on its way to the player are not for the racer shown.
class ItemWarning {
public:
    explicit ItemWarning(uint32_t control);
    ~ItemWarning();
    ItemWarning(const ItemWarning&) = delete;
    ItemWarning& operator=(const ItemWarning&) = delete;
private:
    uint32_t m_control = 0, m_paused = 0;
    uint8_t m_was = 0;
};

} // namespace RaceDisplay
