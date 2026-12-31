#pragma once
// mkw100: the voices of custom characters in big races (cx_voices.cpp).

#include <cstdint>

namespace CxVoices {

// Bytes at the start of the extra RAM (memory.h) that hold the clips being heard; 0 in a run without custom voices. Known before the
// first scene is made (race_heap.cpp's arena begins behind them).
uint32_t PoolSize();

} // namespace CxVoices
