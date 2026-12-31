#pragma once

#include <cstdint>

// heap_free_index.cpp: the free blocks of the game's heaps by address, so that an allocation past 255 racers
// does not walk a heap's whole free list.
namespace HeapFreeIndex {
// After anything but the game's own allocate and free changed the heap's free list, or made it anew.
void Forget(uint32_t heap);
void ForgetAll();
// Logs what it did since the last call (MKW100_HEAP_TIMING, MKW100_TEST_HEAP_VERIFY).
void Report();
} // namespace HeapFreeIndex
