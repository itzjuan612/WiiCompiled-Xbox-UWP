// mkw100: CPU racers in the base game wear character skins from a Retro Rewind or Character
// Expansion folder (base_skins.cpp).
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

struct CpuContext;

namespace BaseSkins {

// The disc folder the chosen skins are registered under, and the host folder holding them; nullopt
// when skins are off, the folder is missing, or this is a mod product (dvd.cpp, at DVDInit).
struct DiscFolder {
    std::filesystem::path host;
    std::string prefix;  // "/mkw100/skins/"
};
std::optional<DiscFolder> ChosenDiscFolder();

// --race-skins=off|rr|cx: this run only, instead of the setting.
bool ParseArgument(std::string_view arg);

// ArchiveMgr::LoadKartArchive and its second-array twin, before the game's code: r4 racer, r5 kart,
// r6 character, r7 colour, r8 detail level. True when this racer gets a skin (it then keeps the
// full-detail archive: the skins have no low-detail set).
bool OnLoadKartArchive(CpuContext* ctx);

// --race-skins=rr|cx:all: every computer racer is one of the folder's characters, each as often as the others and always on the
// same vehicle. The nth computer racer's stock character and vehicle (nullopt when that is off, or the folder has none).
struct Look { uint32_t character, vehicle; };
std::optional<Look> EveryoneLook(uint32_t computerRacer, uint32_t racers, uint32_t players);  // players: how many people race, in the first slots

// With :all, the racer's own head for the minimap (a GXTexObj*), or 0. `racer` counts from 0, the players included.
// The first player has a skin of their own (--race-own-skin): the item rain drops no Bullet Bills then, which would hide it.
bool Everybody();   // --race-skins=cx:all
bool HasOwnSkin();

// The folder with the custom voices (empty: not in this run), and the custom character a racer is, "fk-23", or empty (cx_voices.cpp).
std::filesystem::path VoiceFolder();
std::string VoiceOf(uint32_t racer);

uint32_t HeadPicture(CpuContext* ctx, uint32_t racer);
// Which of the dealt heads the racer's is, from 1 to HeadGroups(); 0: the game's own (child_draw_order.cpp draws equal ones together).
uint32_t HeadGroup(uint32_t racer);
uint32_t HeadGroups();
void OnNewScene();

// With :all, the racer wears a skin with the light driver model (kart_lod.cpp).
bool LightDriver(uint32_t racer);
bool FullDriver(uint32_t racer);  // one whose light driver is faulty in the file
extern uint32_t g_resultRacer;  // whose results row is being filled (netplay.cpp)
extern uint32_t g_showPicture;  // what MiiGroup::GetMiiTexObj gives while a head is set, 0 otherwise (mii_racers.cpp)

// "Custom characters" in the F10 menu (settings_menu.h).
void BindSettings();

} // namespace BaseSkins

// dvd.cpp: true when the disc index has this path.
bool MKW100_DvdPathExists(const std::string& dvdPath);
