// mkw100: CPU racers in the base game wear character skins from a Retro Rewind or Character
// Expansion folder (base_skins.cpp).
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

// One certain skin for each kind of computer racers (rivals.h): "fk-23" is Funky Kong number 23, as in the folder's file names.
struct Skin {
    uint32_t character, number;
    uint64_t vehicles;      // the ones it is there for: bit 0 to 35
    uint64_t wrongLight;    // of those, the ones whose simple driver model is another character's: they need the full one
};
const std::vector<Skin>& Skins();  // all in the folder, by character and number. Empty without one
std::string SkinName(uint32_t character, uint32_t number);
bool ParseSkin(std::string_view text, uint32_t& character, uint32_t& number);  // "fk-23"; "ma" is Mario too, whose files say "mr"
// What `racers` of a field may drive with that skin. No vehicle: they keep the character's normal look, for the reason in `why`.
struct Wearable { uint64_t vehicles = 0, full = 0; std::string why; };
uint32_t FullDriverRoom(uint32_t field);  // how many racers may have the full driver model of a skin
Wearable WearableOn(uint32_t character, uint32_t number, int vehicle /* -1: any */, uint32_t racers, uint32_t field, uint32_t players, uint32_t& fullRoom);
// Who wears what in the next race: one for each computer racer from slot `first` on, skin 0 for none. Empty: nobody has a chosen skin.
struct Worn { uint32_t character, vehicle; uint8_t skin, head /* which of the different skins, from 1 */; bool full; };
void Wear(std::vector<Worn> racers, uint32_t first);
bool SkinsChosen();   // this race has kinds with a skin of their own
bool VoicesOn();      // the custom voices were read when the game started
// A skin's head as RGBA pixels, for the F10 menu. False: there is no picture.
bool HeadPixels(uint32_t character, uint32_t number, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba);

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
void OnCreateDriver(uint32_t controller, uint32_t racer);  // DriverController::CreateModelDirectors, before the game's code
extern uint32_t g_resultRacer;  // whose results row is being filled (netplay.cpp)
extern uint32_t g_showPicture;  // what MiiGroup::GetMiiTexObj gives while a head is set, 0 otherwise (mii_racers.cpp)

// "Custom characters" in the F10 menu (settings_menu.h).
void BindSettings();

} // namespace BaseSkins

// dvd.cpp: true when the disc index has this path.
bool MKW100_DvdPathExists(const std::string& dvdPath);
