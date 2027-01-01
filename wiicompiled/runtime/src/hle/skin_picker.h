// mkw100: the list of skins in the F10 menu, for one kind of computer racers (rivals.cpp): each with its head, its character and number.
#pragma once

#include <cstdint>

namespace SkinPicker {

// The vehicles that skin is there for, bit 0 to 35. All of them for the normal look, or a skin that is not in the folder.
uint64_t Vehicles(int character, uint32_t skin);

// Draws it, `width` wide. True when something was chosen: `skin` (0: the normal look) and its character, and any vehicle if the one
// there was does not go with it. nameOf: a character's name; fits: whether a character is one of `character` (that may be a group).
bool Draw(int& character, int& vehicle, uint32_t& skin, float width, const char* (*nameOf)(int), bool (*fits)(int character, uint32_t one));

} // namespace SkinPicker
