#pragma once

#include <cstdint>
#include <string_view>

struct CpuContext;

// mkw100: how long after GO, and after one was used, the item boxes give no lightning, blue shell, Blooper or POW Block (item_waits.cpp).
namespace ItemWaits {

bool ParseArgument(std::string_view arg);  // --item-waits=lightning:60,pow:0, for this run (boot_race.cpp)
void BeforeUpdate();                       // round Item::Manager::Update (item_fever.cpp), which counts the waits down
void AfterUpdate();
void BeforeChoice(uint32_t slotData);      // before an item is chosen for a box (item_limits.cpp)
int32_t Frames(uint32_t at);                // the wait that belongs to this place in ItemSlotData, for the human racers' own (item_limits.cpp)
void BindSettings();                       // for the F10 menu (settings_menu.h)

} // namespace ItemWaits
