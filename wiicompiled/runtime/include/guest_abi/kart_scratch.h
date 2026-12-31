#pragma once

// mkw100: memory the karts' update code keeps at a fixed address between two calls (what the ground under a wheel was, the map
// collision's list of near triangles). Karts that run at the same time (runtime/src/hle/kart_loops.cpp) need one each, so the
// instructions that use it are sites (kind scratch, projects/mkwii/mkw100/array-sites.txt) and add the thread's offset: 0 on the
// game's own thread, else the way to that thread's copy.

#include <cstdint>

[[clang::require_constant_initialization]] extern thread_local uint32_t t_kartScratch;

inline uint32_t MKW100_KartScratch(uint32_t address) { return address + t_kartScratch; }
inline uint32_t MKW100_KartScratchBack(uint32_t address) { return address - t_kartScratch; }
