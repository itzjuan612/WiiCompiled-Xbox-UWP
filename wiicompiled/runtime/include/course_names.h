#pragma once

#include <array>
#include <cstdint>

// The race courses of the base game: game ids and names, in cup order as the game lists them.
struct CourseName {
    uint32_t id;
    const char* name;
};
inline constexpr std::array<CourseName, 32> kCourseNames{{
    {0x08, "Luigi Circuit"}, {0x01, "Moo Moo Meadows"}, {0x02, "Mushroom Gorge"}, {0x04, "Toad's Factory"},
    {0x00, "Mario Circuit"}, {0x05, "Coconut Mall"}, {0x06, "DK Summit"}, {0x07, "Wario's Gold Mine"},
    {0x09, "Daisy Circuit"}, {0x0F, "Koopa Cape"}, {0x0B, "Maple Treeway"}, {0x03, "Grumble Volcano"},
    {0x0E, "Dry Dry Ruins"}, {0x0A, "Moonview Highway"}, {0x0C, "Bowser's Castle"}, {0x0D, "Rainbow Road"},
    {0x10, "GCN Peach Beach"}, {0x14, "DS Yoshi Falls"}, {0x19, "SNES Ghost Valley 2"}, {0x1A, "N64 Mario Raceway"},
    {0x1B, "N64 Sherbet Land"}, {0x1F, "GBA Shy Guy Beach"}, {0x17, "DS Delfino Square"}, {0x12, "GCN Waluigi Stadium"},
    {0x15, "DS Desert Hills"}, {0x1E, "GBA Bowser Castle 3"}, {0x1D, "N64 DK's Jungle Parkway"}, {0x11, "GCN Mario Circuit"},
    {0x18, "SNES Mario Circuit 3"}, {0x16, "DS Peach Gardens"}, {0x13, "GCN DK Mountain"}, {0x1C, "N64 Bowser's Castle"},
}};
