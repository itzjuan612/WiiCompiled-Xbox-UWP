#pragma once

#include <cstdint>
#include <string_view>

struct CpuContext;

// mkw100: a race can be watched from behind somebody else: the leader, the middle of the biggest crowd, or like on TV with a new
// view every few seconds. For races the computer drives (F9, --race-camera, scripts/mkw100/start-race.ps1). Only the picture
// and the race's display change (race_display.h: place, item, lap, time and map marker are those of the racer filmed), not the race.
// Offline, one player. In split screen only for those who are knocked out: they watch the leader on their own part of the screen.
namespace TvCamera {

enum View : int { kYou, kLeader, kCrowd, kTv, kViews };
const char* Name(int view);
int ByWord(std::string_view word);  // you, leader, crowd or tv; -1 for anything else

bool ParseArgument(std::string_view arg);  // --race-camera=you|leader|crowd|tv (boot_race.cpp)

// Any thread.
void Set(int view);
int Current();
void DrawSettings();  // when it changes over, for the leader's view; until the game is closed (race_studio.cpp's panel)

// Game thread.
void RaceFrame(uint32_t raceinfo);  // once a race step: who is shown (race_oracle.cpp)
int Shown();                        // the racer filmed in the player's place; -1: the game's own camera
int ShownOn(uint32_t screen);       // the same for one part of a split screen (0: the first player's)
struct Filming { View who; bool tv; };  // for the leader, the crowd or you; tv: one of the TV view's turns
Filming Films();                    // while Shown() >= 0
uint32_t Leader(uint32_t raceinfo, uint32_t racers);  // the racer in the best place who is still driving, whatever is filmed
// The race camera's view is about to be worked out from its position and target: puts them behind the kart to show, and says
// whether it did (chaos.cpp's wrapper of EGG::LookAtCamera::DoUpdateMatrix).
bool Place(CpuContext* ctx, uint32_t camera);

} // namespace TvCamera
