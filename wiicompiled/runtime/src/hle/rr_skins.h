#pragma once

#include <cstdint>

// mkw100: Retro Rewind character skins on CPU racers (rr_skins.cpp).
namespace RrSkins {

// The Retro Rewind skin CPU `racer` wears as `character` in this race, 0 for the stock look. Only
// with Retro Rewind code this exe knows (ModBuild::HasKnownRetroRewindCode).
uint8_t CpuRaceSkin(uint32_t racer, uint32_t character);

} // namespace RrSkins
