#pragma once

#include <cstdint>

struct CpuContext;

// race_heap.cpp: the race scene's heap fallback past 12 players.

// The current scene's EGG::ExpHeap* at a GameScene field (0xC88 structsMem1, 0xC8C structsMem2,
// 0xC90 structsDebug), 0 without a scene.
uint32_t RaceHeap_CurrentSceneHeap(uint32_t field);

// Free bytes the fallback still has behind the EGG::ExpHeap `egg` in races of more than 12 players
// (0 otherwise, and for heaps it does not cover), for pack code that checks free space before it
// allocates. Calls guest code through `ctx` and restores it.
uint32_t RaceHeap_FallbackFree(CpuContext* ctx, uint32_t egg);

// Tests (race_oracle.cpp, at race start and finish): logs `[race-heap] <when>:` with the race scene's
// archive and struct heaps' free bytes and the arena in use, to measure memory per racer.
void RaceHeap_LogUse(CpuContext* ctx, const char* when);

// Tests with MKW100_HEAP_CHECK (race_oracle.cpp, every 30 race frames): checks the race scene's
// struct heaps' block lists and logs the first broken header and the block in front of it.
void RaceHeap_Check(const char* when);
