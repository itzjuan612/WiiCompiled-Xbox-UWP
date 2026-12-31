#pragma once

#include <cstdint>
#include <string>

// mkw100: what happened to the player's racer while a race is recorded, with the time in the video, as a text file next to it
// (race_recorder.h): "0:42 Bullet Bill", "1:10 Lightning". Good for finding a place again, and for chapters under a video.
namespace RaceMoments {

// Game thread, after RaceRecorder::RaceStep (race_oracle.cpp).
void RaceFrame(uint32_t raceinfo);

// Something that just happened; any thread. Gets the time of the next race step. Lost if no race is recorded.
void Add(std::string text);
// Lightning strikes everybody.
void Lightning();

} // namespace RaceMoments
