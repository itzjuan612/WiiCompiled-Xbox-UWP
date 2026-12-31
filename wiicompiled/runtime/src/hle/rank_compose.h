#pragma once

#include <cstdint>
#include <vector>

// rank_compose.cpp: position icons drawn at run time from digit glyphs (rank_icons/rank_glyphs.bin),
// 13th and up. Plain C++, no runtime dependencies.
namespace RankCompose {

// Reads the glyph file's bytes; false (and nothing loaded) when they are not a valid glyph file.
bool LoadGlyphs(const std::vector<uint8_t>& file);
bool Loaded();

// The icon for `place` in a race of `racers`: 180x128 RGBA (straight alpha, row-major), and the
// same as a one-image RGB5A3 TPL like the game's own. Empty when no glyphs are loaded. The colour
// says how far up the field the place is (PaletteFor). With `showRacers` the place is drawn smaller,
// with "/<racers>" under it.
std::vector<uint8_t> Rgba(uint32_t place, uint32_t racers, bool showRacers = false);
std::vector<uint8_t> Tpl(uint32_t place, uint32_t racers, bool showRacers = false);

} // namespace RankCompose
