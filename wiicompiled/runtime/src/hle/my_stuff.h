// mkw100: the My Stuff folder: replacement files the player drops next to the game (my_stuff.cpp).
#pragma once

#include <filesystem>
#include <optional>

namespace MyStuff {

// The My Stuff folder when the setting is on and the folder exists, else nullopt. dvd.cpp applies
// it at DVDInit after every mod overlay, so its files win over the mod's and the disc's.
std::optional<std::filesystem::path> ActiveFolder();

// "My Stuff folder" in the F10 menu (settings_menu.h).
void BindSettings();

// dvd.cpp reports what it replaced, for the settings page.
void SetReplacedCount(unsigned replaced, unsigned unmatched);

} // namespace MyStuff
