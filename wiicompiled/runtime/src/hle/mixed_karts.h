#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// mkw100: any character in any vehicle (mixed_karts.cpp), for races started straight away: --race-any-vehicle.
namespace MixedKarts {

bool ParseArgument(std::string_view arg);  // --race-any-vehicle, before --race-rivals and --race-player
bool On();

// This run may race this character (-1: any) in this vehicle. Remembered when their weight classes differ.
void Use(int character, int vehicle);

struct Files {
    std::optional<std::filesystem::path> folder;  // to be read as /Race/Kart; none: nothing to add
    std::string error;                            // not empty: they could not be made
};
Files Make(const std::filesystem::path& discRoot);  // dvd.cpp, at DVDInit

} // namespace MixedKarts
