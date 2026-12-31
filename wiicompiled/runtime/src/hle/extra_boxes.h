#pragma once

#include <cstdint>

// mkw100 chaos option extra_boxes: more rows of item boxes on the track (extra_boxes.cpp).
namespace ExtraBoxes {
uint32_t Added();  // to this race's track (balloon_battle.cpp makes room for them in the game's object lists)
}
