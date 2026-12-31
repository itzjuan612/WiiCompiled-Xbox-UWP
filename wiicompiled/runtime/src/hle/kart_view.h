#pragma once

#include <cstdint>

inline thread_local bool gFastRaceSceneTasks = false;

namespace KartView {
bool World(uint32_t object, uint32_t parent, bool simple);
bool Calculate(uint32_t object, uint32_t camera);
}
