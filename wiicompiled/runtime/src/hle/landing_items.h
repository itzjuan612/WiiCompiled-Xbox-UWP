#pragma once

#include <cstdint>

struct CpuContext;

// mkw100: every item can lie on the road (chaos option `all_land`, landing_items.cpp). Base game, offline, by default with more
// than 12 racers: with 12 a race stays the original's.
namespace LandingItems {

bool On();                                             // in this race
void OnItemProperties(uint32_t properties, uint32_t racers);  // the race's Item::ObjProperties[15], fresh, before anything reads them (item_limits.cpp)
void Frame(CpuContext* ctx, uint32_t manager);         // once a race step, before the racers' items (chaos.cpp)
void CloudFrom(CpuContext* ctx, uint32_t manager, uint32_t racers, float x, float z);  // item rain: a Thunder Cloud for the racer closest to there

} // namespace LandingItems
