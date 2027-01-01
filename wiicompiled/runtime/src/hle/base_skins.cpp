// mkw100: CPU racers in the base game wear character skins from a Retro Rewind or Character
// Expansion folder, so a big field is not just the same 24 looks over and over.
//
// Retro Rewind keeps a race archive per vehicle, character and skin in its Character folder,
// "<kart>-<char>-<n>.szs" next to the disc's Race/Kart/<kart>-<char>.szs, and maps that folder onto
// /Race/Kart. Character Expansion is a bigger set in the same layout. Here the chosen folder
// (F10, Racers, "Custom characters"; [local_vs] cpu_skins = "off" / "retro_rewind" /
// "character_expansion") is added to the disc index under /mkw100/skins/ at DVDInit (dvd.cpp), and
// ArchiveMgr::LoadKartArchive (0x80540E3C) and its second-array twin (0x80540F90) load a CPU racer's
// skin instead of the stock archive: both build the path with snprintf (0x80011938, returning to
// 0x80540EF8 / 0x8054104C) as "Race/Kart/<kart><colour>-<char><detail>", which is rewritten to the
// skin. Only the full-detail archive without a team colour has skins, so team battles and split
// screen keep the stock look, and a skinned CPU keeps the full-detail models (kart_lod.cpp).
//
// The folders: [paths] skins_retro_rewind / skins_character_expansion (a Character folder, a
// RetroRewind6 folder or the folder holding it), else the installer's stages next to this one
// (play-rr, play-rr-cx, or a stage named after them such as play-rr-cx-094). No skin files are shipped. Off by default; the choice applies from the next
// start, as the disc index is built once. Base game product only: the mods have their own skins.
//
// Every racer of a character draws from that character's skins for its vehicle plus the stock
// look. In a menu series the draw changes every series; a direct-boot race (tests) draws the same
// way each run. MKW100_TEST_CPU_SKINS=rr / cx / 0 overrides the setting, and so does --race-skins=rr / cx / off for one run
// (boot_race.cpp, scripts/mkw100/start-race.ps1).
//
// Each skin is a file of its own in memory and has only full-detail models, so past 255 racers no more than 255 of them wear
// one, spread evenly over the field. --race-skins=cx:<racers> asks for more: from the 256th file on, racers wear one that is
// in memory already (kart_archive_share.cpp shares it), or the stock look where their vehicle and character has none there.
// --race-skins=cx:<racers>:ends gives them to the first and the last of the grid, half each, for a race filmed from the back at the
// start and from first place later: the racers with the highest numbers start in front.

// --race-skins=cx:all makes every computer racer one of the folder's characters, all of them equally often: the nth computer racer
// is character n of the list, on one vehicle of its own, so 389 characters are 389 files however many racers wear them. Their full
// driver model takes 20 KB a racer, which 10,000 have no room for: everybody gets the light one of the same file ("model_lod", 2 to 4 KB,
// in one piece without animations, like the game's own low-detail drivers). The minimap shows the folder's own heads (Map/<char>-<n>.tpl).

//
// --race-own-skin=<char>-<n> (fk-23) is the first player's own: the race has to give that player the character (Funky Kong for fk) and a
// vehicle the folder has it on. With the full models, and the head on the minimap.

//
// A kind of computer racers can have one certain skin (rivals.h: F10, Racers, or --race-rivals=fk-23:any:500,mr-5:any:500). The folder is
// then read whatever "Custom characters" says; with that off, Character Expansion's if it is there, else Retro Rewind's. The skin is one
// file for each vehicle, which all of them share past 255 racers, and there they have the light driver of that file, as with cx:all.
// Without the folder, the skin or the vehicle they keep the character's normal look, and the log says why.

#include "hle/base_skins.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "hle/my_stuff.h"
#include "hle/netplay.h"
#include "hle/rivals.h"
#include "local_vs.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "save_state.h"
#include "runtime_product.h"
#include "settings_menu.h"


#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);
void KartLod_KeepFullDetail(uint32_t racer);  // kart_lod.cpp

namespace BaseSkins {
uint32_t g_resultRacer = 0;
uint32_t g_showPicture = 0;  // the GXTexObj MiiGroup::GetMiiTexObj gives now (mii_racers.cpp)
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kNameTables = 0x808B3960;              // LoadKartArchive's r29
constexpr uint32_t kCharacterNames = kNameTables + 304;   // const char*[character]: "mr", "bpc", ...
constexpr uint32_t kKartNames = kNameTables + 496;        // const char*[kart < 36]: "sdf_kart", ...
constexpr uint32_t kKarts = 36;
constexpr uint32_t kCharacters = 24;                      // Miis have no skins
constexpr uint32_t kNoColour = 2;
constexpr uint32_t kFullDetail = 0;
constexpr uint32_t kRacedata = 0x809BD728;                // RaceConfig::spInstance
constexpr uint32_t kRacerCount = 0x24;
constexpr uint32_t kPlayerType = 0x38;                    // 1: CPU
constexpr uint32_t kCpuType = 1;
constexpr uint32_t kPathReturn = 0x80540EF8;              // snprintf in LoadKartArchive
constexpr uint32_t kPathReturn2 = 0x8054104C;             // and in its twin
constexpr uint32_t kMaxSkin = 100;
constexpr uint32_t kMostSkinned = 255;  // racers, unless --race-skins says otherwise
constexpr uint32_t kMostFiles = 255;    // different skins in memory
constexpr uint32_t kMostFilesEnds = 360;  // with fewer racers in full detail there is room for more
constexpr const char* kDiscPrefix = "/mkw100/skins/";

enum Source : int { kOff = 0, kRetroRewind = 1, kCharacterExpansion = 2, kEverybody = 3 /* the same folder, --race-skins=cx:all */ };
constexpr std::array<const char*, 4> kKeys{{"off", "retro_rewind", "character_expansion", "character_expansion_all"}};
constexpr std::array<const char*, 4> kNames{{"Off", "Retro Rewind", "Character Expansion", "Character Expansion, every racer"}};
constexpr std::array<const char*, 3> kStages{{"", "play-rr", "play-rr-cx"}};

int ParseSource(const std::string& value) {
    for (int i = 0; i < int(kKeys.size()); ++i) {
        if (value == kKeys[i]) return i;
    }
    return kOff;
}

int ConfiguredSource() {
    return ParseSource(RuntimeConfigFile::Get().localVsCpuSkins.value_or("off"));
}

// The source the disc index was built with: the setting at start, or MKW100_TEST_CPU_SKINS.
int g_thisRun = -1;  // --race-skins
uint32_t g_mostSkinned = kMostSkinned;
bool g_atEnds = false;
bool g_everyone = false;  // --race-skins=cx:all
int BootSource() {
    static const int source = [] {
        if (g_thisRun >= 0) return g_thisRun;
        if (const char* v = std::getenv("MKW100_TEST_CPU_SKINS")) {
            const std::string s = v;
            return s == "rr" ? int(kRetroRewind) : s == "cx" ? int(kCharacterExpansion) : int(kOff);
        }
        const int configured = ConfiguredSource();
        if (configured != kEverybody) return configured;
        g_everyone = true;
        g_mostSkinned = 10240;
        return int(kCharacterExpansion);
    }();
    return source;
}

std::atomic<int> g_chosen{-1};  // the settings page's choice (BootSource until changed)

// A Character folder: the folder itself, its RetroRewind6/Character or its Character.
fs::path CharacterFolder(const fs::path& base) {
    std::error_code ec;
    for (const fs::path& candidate : {base / "RetroRewind6" / "Character", base / "Character", base}) {
        if (fs::is_directory(candidate, ec) && candidate.filename() == "Character") return candidate;
    }
    return fs::is_directory(base, ec) ? base : fs::path{};
}

fs::path SourceFolder(int source) {
    if (source <= kOff || source >= int(kKeys.size())) return {};
    const auto& config = RuntimeConfigFile::Get();
    const std::optional<std::string>& configured =
        source == kRetroRewind ? config.skinsRetroRewind : config.skinsCharacterExpansion;
    if (configured && !configured->empty()) {
        return CharacterFolder(RuntimeConfigFile::ResolveRelativeToConfig(*configured));
    }
    const auto exe = RuntimeConfigFile::ExecutableDirectory();
    if (!exe) return {};
    // The installer's stage next to this one, or one named after it ("play-rr-cx-094").
    const fs::path stages = exe->parent_path();
    const auto stageFolder = [](const fs::path& stage) {
        const fs::path folder = CharacterFolder(stage);
        return folder.filename() == "Character" ? folder : fs::path{};
    };
    fs::path folder = stageFolder(stages / kStages[source]);
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(stages, fs::directory_options::skip_permission_denied, ec)) {
        if (!folder.empty()) break;
        const std::string name = entry.path().filename().string();
        if (name.rfind(std::string(kStages[source]) + "-", 0) == 0) folder = stageFolder(entry.path());
    }
    return folder;
}

// Where chosen skins come from: the folder everybody's come from, else the bigger one of those there are.
int ChoiceSource() {
    static const int source = [] {
        if (const int boot = BootSource(); boot != kOff) return boot;
        return SourceFolder(kCharacterExpansion).empty() && !SourceFolder(kRetroRewind).empty() ? int(kRetroRewind) : int(kCharacterExpansion);
    }();
    return source;
}
// The folder this run reads: also with "Custom characters" off, when a kind of racers has a skin.
int UsedSource() {
    static const int source = BootSource() != kOff ? BootSource() : Rivals::WithSkins() && !RuntimeProduct::IsRetroRewind() ? ChoiceSource() : int(kOff);
    return source;
}

// Skins in a folder ("<kart>-<char>-<n>.szs"), counted once per source for the settings page.
uint32_t CountSkins(int source) {
    static std::mutex mutex;
    static std::map<int, uint32_t> counts;
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = counts.find(source);
    if (found != counts.end()) return found->second;
    uint32_t count = 0;
    const fs::path folder = SourceFolder(source);
    std::error_code ec;
    if (!folder.empty()) {
        for (const auto& entry : fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec)) {
            if (entry.path().extension() == ".szs") ++count;
        }
    }
    counts[source] = count;
    return count;
}

bool g_active = false;  // the disc index has the chosen skins

std::string GuestString(uint32_t address, uint32_t max) {
    std::string text;
    if (address < 0x80000000u) return text;
    for (uint32_t i = 0; i < max; ++i) {
        const char c = char(Memory::Read8(address + i));
        if (c == 0) break;
        text.push_back(c);
    }
    return text;
}

bool IsCpu(uint32_t racer) {
    const uint32_t racedata = Memory::Read32(kRacedata);
    return racedata >= 0x80000000u && racer < WideBytes::Read(racedata + kRacerCount) &&
           Memory::Read32(racedata + MKW100_PlayerSlotOffset(racer) + kPlayerType) == kCpuType;
}

// The skins of one vehicle and character, by number.
const std::vector<uint8_t>& SkinsFor(const std::string& kart, const std::string& character) {
    static std::map<std::string, std::vector<uint8_t>> cache;
    const std::string key = kart + "-" + character;
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    std::vector<uint8_t>& skins = cache[key];
    for (uint32_t n = 1; n <= kMaxSkin; ++n) {
        if (MKW100_DvdPathExists(std::string(kDiscPrefix) + key + "-" + std::to_string(n) + ".szs")) {
            skins.push_back(uint8_t(n));
        }
    }
    return skins;
}

uint32_t Hash(uint32_t racer, uint32_t character, uint32_t seed) {
    uint32_t x = racer * 0x9E3779B1u ^ (character + 1) * 0x85EBCA77u ^ seed * 0xC2B2AE3Du;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 12;
    x *= 0x297A2D39u;
    x ^= x >> 15;
    return x;
}

uint32_t SeriesSeed() {
    static const uint32_t process = std::random_device{}();
    const uint32_t series = LocalVs::SeriesId();
    return series == 0 ? 0 : process ^ (series * 0x27D4EB2Fu);
}

// The skins this race has in memory, past 255 racers, by vehicle and character.
std::map<std::string, std::vector<uint8_t>> g_inUse;
uint32_t g_filesInUse = 0, g_lastRacer = 0, g_wearing = 0;

// --race-skins=cx:all: the folder's characters, in the order they are dealt.
struct Dealt { uint32_t character, vehicle; uint8_t skin; std::string head; bool full = false; };
// Files of Character Expansion whose light driver is not that character (the author left the one of the game's own driver, or of
// another, in the file), by name and size: another version of the file is taken as good. They get their full driver, and are left out
// of races with no room for that.
struct WrongLight { std::string_view head; uint32_t size; };
constexpr std::array<WrongLight, 98> kWrongLight{{
    {"wl-1",114602}, {"bds-1",157942}, {"bmr-1",233493}, {"fk-1",215419}, {"bmr-2",198399}, {"ys-2",207383}, {"pc-2",358001},
    {"mr-3",182845}, {"bmr-3",194942}, {"nk-3",200765}, {"fk-3",194594}, {"mr-4",133126}, {"ka-4",154802}, {"jr-4",213866},
    {"rs-4",217599}, {"bds-5",176843}, {"ys-5",182329}, {"kt-5",118891}, {"kp-6",191732}, {"ds-6",314272}, {"pc-6",194842},
    {"dd-6",178743}, {"jr-6",157688}, {"dk-7",168519}, {"wr-7",175464}, {"nk-7",158230}, {"ds-7",163573}, {"bk-7",183954},
    {"rs-7",195912}, {"mr-8",183525}, {"ko-8",139787}, {"dd-8",165697}, {"kt-8",186374}, {"fk-8",197395}, {"kp-9",184309},
    {"ka-9",206813}, {"bk-9",225140}, {"mr-10",197841}, {"nk-10",141379}, {"fk-10",195162}, {"mr-11",113929}, {"ka-11",129425},
    {"ys-11",102760}, {"ds-11",204082}, {"dd-11",188824}, {"kt-11",174836}, {"fk-11",254295}, {"mr-12",164881}, {"kp-12",166059},
    {"bmr-12",175015}, {"lg-12",141855}, {"blg-12",174244}, {"ds-12",302499}, {"fk-12",190935}, {"bmr-13",145569}, {"ca-13",129235},
    {"kt-13",124197}, {"rs-13",195305}, {"bpc-14",131170}, {"wl-14",174082}, {"kp-14",192740}, {"bmr-14",185962}, {"lg-14",198261},
    {"dk-14",171545}, {"wr-14",157582}, {"fk-14",192177}, {"mr-15",149915}, {"kp-15",136107}, {"bds-15",182241}, {"ys-15",175736},
    {"wl-16",199448}, {"kp-16",153574}, {"bds-16",297717}, {"dk-16",167385}, {"wr-16",137632}, {"jr-16",168440}, {"fk-16",231516},
    {"rs-16",190607}, {"ko-17",174398}, {"dk-17",213612}, {"ds-17",160566}, {"fk-17",198251}, {"wr-18",152670}, {"lg-19",209693},
    {"wr-19",212943}, {"mr-20",180607}, {"mr-21",168038}, {"lg-21",188005}, {"wr-21",147102}, {"fk-21",149466}, {"mr-22",145447},
    {"lg-22",176433}, {"wr-22",228557}, {"fk-22",159057}, {"mr-23",186301}, {"wl-23",122143}, {"fk-24",178338}, {"mr-25",110279},
}};
constexpr uint32_t kMostWithFullDrivers = 4096;  // racers
constexpr uint32_t kFullDrivers = 1024;          // of them, with chosen skins: about as many as cx:all gives one in a field of 4096
std::vector<Dealt> g_dealt;
uint32_t g_firstDealt = 1;                 // the first computer racer
std::string g_own;                         // --race-own-skin: "fk-23", or empty
std::map<std::string, uint32_t> g_headPictures;  // this scene's: "fk-23" -> GXTexObj (0: none)
MKW_SAVE_STATE(g_headPictures);

// The chosen skins of the race: one for each computer racer from g_firstWorn on.
std::vector<Worn> g_worn, g_wornKinds;     // the second: each character and vehicle with a skin once (skin 0: not always the same one)
uint32_t g_firstWorn = 1, g_wornHeads = 0, g_wornFiles = 0;
MKW_SAVE_STATE(g_worn, g_wornKinds, g_firstWorn, g_wornHeads, g_wornFiles);
bool g_voicesOn = false;
uint32_t g_lightController = 0;  // the DriverController being built, if its racer gets a skin's light driver

// By character and by vehicle id, as in the names of the files (the game's own tables at kNameTables, which are not there yet when the
// command line is read).
constexpr std::array<const char*, kCharacters> kSkinCharacters{{"mr", "bpc", "wl", "kp", "bds", "ka", "bmr", "lg", "ko", "dk", "ys", "wr",
    "blg", "kk", "nk", "ds", "pc", "ca", "dd", "kt", "jr", "bk", "fk", "rs"}};
int SkinCharacter(std::string_view name) {
    if (name == "ma") return 0;
    const auto found = std::find(kSkinCharacters.begin(), kSkinCharacters.end(), name);
    return found == kSkinCharacters.end() ? -1 : int(found - kSkinCharacters.begin());
}
std::string SkinVehicle(uint32_t vehicle) {
    constexpr std::array<const char*, 6> kinds{{"df", "a", "b", "c", "d", "e"}};
    return std::string(1, "sml"[vehicle % 3]) + kinds[size_t(vehicle % 18 / 3)] + (vehicle < 18 ? "_kart" : "_bike");
}

std::vector<Skin> ReadSkins() {
    std::vector<Skin> skins;
    const fs::path folder = RuntimeProduct::IsRetroRewind() ? fs::path{} : SourceFolder(ChoiceSource());
    if (folder.empty()) return skins;
    std::map<std::string, uint32_t, std::less<>> vehicles;
    for (uint32_t v = 0; v < kKarts; ++v) vehicles[SkinVehicle(v)] = v;
    struct Found { uint64_t vehicles = 0; bool wrong = false; };
    std::map<std::pair<uint32_t, uint32_t>, Found> found;  // character, number
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec)) {
        if (entry.path().extension() != ".szs") continue;
        const std::string name = entry.path().stem().string();
        const size_t dash = name.find('-');
        uint32_t character = 0, number = 0;
        if (dash == std::string::npos || !ParseSkin(std::string_view(name).substr(dash + 1), character, number)) continue;
        const auto vehicle = vehicles.find(std::string_view(name).substr(0, dash));
        if (vehicle == vehicles.end()) continue;
        Found& skin = found[{character, number}];
        skin.vehicles |= uint64_t(1) << vehicle->second;
        // The list names one file of each such character; the others of that character are made the same way.
        const std::string head = SkinName(character, number);
        const auto wrong = std::find_if(kWrongLight.begin(), kWrongLight.end(), [&](const WrongLight& w) { return w.head == head; });
        if (wrong != kWrongLight.end() && entry.file_size(ec) == wrong->size) skin.wrong = true;
    }
    const auto mine = MyStuff::ActiveFolder();  // a corrected copy there takes the file's place
    for (const auto& [who, skin] : found) {
        Skin one{who.first, who.second, skin.vehicles, 0};
        for (uint32_t v = 0; skin.wrong && v < kKarts; ++v) {
            if (!(skin.vehicles >> v & 1)) continue;
            if (mine && fs::exists(*mine / (SkinVehicle(v) + "-" + SkinName(who.first, who.second) + ".szs"), ec)) continue;
            one.wrongLight |= uint64_t(1) << v;
        }
        skins.push_back(one);
    }
    RT_LOGF("base-skins", "%zu skins to choose from in %s\n", skins.size(), folder.string().c_str());
    return skins;
}

void DealAll(bool fullDrivers) {
    static int done = -1;
    if (done == int(fullDrivers)) return;
    done = int(fullDrivers);
    g_dealt.clear();
    uint32_t leftOut = 0;
    const fs::path folder = SourceFolder(BootSource());
    if (folder.empty()) return;
    std::map<std::string, uint32_t> karts, characters;
    for (uint32_t i = 0; i < kKarts; ++i) karts[GuestString(Memory::Read32(kKartNames + i * 4), 32)] = i;
    for (uint32_t i = 0; i < kCharacters; ++i) characters[GuestString(Memory::Read32(kCharacterNames + i * 4), 16)] = i;
    struct File { uint64_t size; uint32_t vehicle; };
    std::map<std::pair<uint32_t, uint32_t>, std::vector<File>> found;  // number, character -> its vehicles
    std::map<uint32_t, std::string> names;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec)) {
        if (entry.path().extension() != ".szs") continue;
        const std::string name = entry.path().stem().string();
        const size_t last = name.rfind('-'), first = name.find('-');
        if (last == std::string::npos || first == last) continue;
        const auto kart = karts.find(name.substr(0, first));
        const auto character = characters.find(name.substr(first + 1, last - first - 1));
        const uint32_t number = uint32_t(std::atoi(name.c_str() + last + 1));
        if (kart == karts.end() || character == characters.end() || number < 1 || number > kMaxSkin) continue;
        names[character->second] = character->first;
        found[{number, character->second}].push_back({uint64_t(entry.file_size(ec)), kart->second});
    }
    for (auto& [who, files] : found) {
        // One of the smaller third of its files, in turn, so there are many vehicles. The same one with and without those left out.
        std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.size != b.size ? a.size < b.size : a.vehicle < b.vehicle; });
        const File& file = files[(g_dealt.size() + leftOut) % ((files.size() + 2) / 3)];
        const std::string head = names[who.second] + "-" + std::to_string(who.first);
        const std::string archive = GuestString(Memory::Read32(kKartNames + file.vehicle * 4), 32) + "-" + head + ".szs";
        const auto mine = MyStuff::ActiveFolder();  // a corrected copy there takes the file's place
        const bool full = std::any_of(kWrongLight.begin(), kWrongLight.end(), [&](const WrongLight& w) { return w.head == head && w.size == file.size; }) &&
                          !(mine && fs::exists(*mine / archive, ec));
        if (full && !fullDrivers) {
            ++leftOut;
            continue;
        }
        g_dealt.push_back({who.second, file.vehicle, uint8_t(who.first), head, full});
    }
    RT_LOGF("base-skins", "everybody: %zu characters from %s, %zu of them with the full driver, %u left out\n", g_dealt.size(), folder.string().c_str(),
            size_t(std::count_if(g_dealt.begin(), g_dealt.end(), [](const Dealt& d) { return d.full; })), leftOut);
}

// The racer's chosen skin, or null. At the award ceremony the slots are others: there the character and vehicle say it, if they can.
const Worn* WornBy(uint32_t racer) {
    if (g_worn.empty() || !g_active || Netplay::Active() || !IsCpu(racer)) return nullptr;
    const uint32_t slot = Memory::Read32(kRacedata) + MKW100_PlayerSlotOffset(racer);
    const uint32_t vehicle = Memory::Read32(slot + 0x30), character = Memory::Read32(slot + 0x34);
    const auto fits = [&](const Worn& worn) { return worn.vehicle == vehicle && worn.character == character; };
    if (racer >= g_firstWorn && racer - g_firstWorn < g_worn.size()) {
        if (const Worn& worn = g_worn[racer - g_firstWorn]; fits(worn)) return worn.skin != 0 ? &worn : nullptr;
    }
    const auto kind = std::find_if(g_wornKinds.begin(), g_wornKinds.end(), fits);
    return kind != g_wornKinds.end() && kind->skin != 0 ? &*kind : nullptr;
}
bool WearsLight(const Worn& worn) { return !worn.full && WideBytes::Read(Memory::Read32(kRacedata) + kRacerCount) > kMostSkinned; }

const Dealt* DealtTo(uint32_t racer) {
    if (!g_everyone || !g_worn.empty() || g_dealt.empty() || racer < g_firstDealt || !IsCpu(racer)) return nullptr;
    const Dealt& dealt = g_dealt[(racer - g_firstDealt) % g_dealt.size()];
    const uint32_t slot = Memory::Read32(kRacedata) + MKW100_PlayerSlotOffset(racer);  // it may be a race that was not dealt
    return Memory::Read32(slot + 0x30) == dealt.vehicle && Memory::Read32(slot + 0x34) == dealt.character ? &dealt : nullptr;
}

// The number of the first player's own skin, 0 without one or with another character.
uint32_t OwnSkin(uint32_t racer) {
    if (g_own.empty() || racer != 0 || !g_active) return 0;
    const size_t dash = g_own.find('-');
    const uint32_t character = Memory::Read32(Memory::Read32(kRacedata) + MKW100_PlayerSlotOffset(0) + 0x34);
    if (character >= kCharacters || GuestString(Memory::Read32(kCharacterNames + character * 4), 16) != g_own.substr(0, dash)) return 0;
    return uint32_t(std::atoi(g_own.c_str() + dash + 1));
}

// A head's picture file (one TPL image, RGB5A3 or C4 with a palette) as RGB5A3 pixels of whole blocks, or empty.
std::vector<uint8_t> ReadHead(const fs::path& path, uint32_t& width, uint32_t& height) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<uint8_t> b((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto u32 = [&](size_t at) { return at + 4 <= b.size() ? uint32_t(b[at]) << 24 | uint32_t(b[at + 1]) << 16 | uint32_t(b[at + 2]) << 8 | b[at + 3] : 0u; };
    if (u32(0) != 0x0020AF30 || u32(4) == 0) return {};
    const uint32_t image = u32(u32(8)), palette = u32(u32(8) + 4);
    height = u32(image) >> 16;
    width = u32(image) & 0xFFFF;
    const uint32_t format = u32(image + 4), data = u32(image + 8);
    if (width == 0 || height == 0 || width > 128 || height > 128) return {};
    const uint32_t blocksX = (width + 3) / 4, blocksY = (height + 3) / 4;
    std::vector<uint8_t> out(size_t(blocksX) * blocksY * 32, 0);
    if (format == 5) {
        if (data + out.size() > b.size()) return {};
        std::copy_n(b.begin() + data, out.size(), out.begin());
        return out;
    }
    if (format != 8 || palette == 0 || (u32(palette + 4) != 2)) return {};  // C4, with RGB5A3 colours
    const uint32_t colours = u32(palette + 8), across = (width + 7) / 8;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t from = data + (size_t(y / 8) * across + x / 8) * 32 + (y % 8) * 4 + (x % 8) / 2;
            if (from >= b.size()) return {};
            const uint32_t index = x % 2 == 0 ? b[from] >> 4 : b[from] & 15;
            const size_t to = (size_t(y / 4) * blocksX + x / 4) * 32 + ((y % 4) * 4 + x % 4) * 2;
            if (colours + index * 2 + 1 >= b.size()) return {};
            out[to] = b[colours + index * 2];
            out[to + 1] = b[colours + index * 2 + 1];
        }
    }
    return out;
}

uint8_t g_pendingSkin = 0;  // the skin the next archive path of this load gets

} // namespace
static bool FindSkin(CpuContext* ctx);
} // namespace BaseSkins

const std::vector<BaseSkins::Skin>& BaseSkins::Skins() {
    static const std::vector<Skin> skins = ReadSkins();
    return skins;
}

std::string BaseSkins::SkinName(uint32_t character, uint32_t number) {
    return (character < kCharacters ? std::string(kSkinCharacters[character]) : std::string("?")) + "-" + std::to_string(number);
}

bool BaseSkins::ParseSkin(std::string_view text, uint32_t& character, uint32_t& number) {
    const size_t dash = text.find('-');
    if (dash == std::string_view::npos) return false;
    const int who = SkinCharacter(text.substr(0, dash));
    const std::string_view digits = text.substr(dash + 1);
    if (who < 0 || digits.empty() || digits.size() > 3) return false;
    uint32_t value = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + uint32_t(c - '0');
    }
    if (value < 1 || value > kMaxSkin) return false;
    character = uint32_t(who);
    number = value;
    return true;
}

uint32_t BaseSkins::FullDriverRoom(uint32_t field) { return field <= kMostSkinned ? field : field <= kMostWithFullDrivers ? kFullDrivers : 0; }

BaseSkins::Wearable BaseSkins::WearableOn(uint32_t character, uint32_t number, int vehicle, uint32_t racers, uint32_t field, uint32_t players, uint32_t& fullRoom) {
    const auto no = [](std::string why) { return Wearable{0, 0, std::move(why)}; };
    if (RuntimeProduct::IsRetroRewind()) return no("the Retro Rewind version has its own skins");
    const std::vector<Skin>& skins = Skins();
    if (skins.empty()) return no("there is no Retro Rewind or Character Expansion folder: put it next to the game's, or name it under [paths] in Config.toml");
    const auto skin = std::find_if(skins.begin(), skins.end(), [&](const Skin& s) { return s.character == character && s.number == number; });
    const std::string name = SkinName(character, number);
    if (skin == skins.end()) return no(std::string("the ") + kNames[size_t(ChoiceSource())] + " folder has no " + name);
    uint64_t vehicles = skin->vehicles;
    if (vehicle >= 0) vehicles &= uint64_t(1) << vehicle;
    if (vehicles == 0) return no(name + " is not there for this vehicle");
    if (!g_active) return no("the skins are read when the game starts: they are there after a restart");
    if (players > 1) return no("split screen has the normal looks only");
    if (field <= kMostSkinned) return {vehicles, 0, {}};  // everybody has the full driver
    if (const uint64_t good = vehicles & ~skin->wrongLight; good != 0) return {good, 0, {}};
    if (racers > fullRoom) return no("the simple driver model in the files of " + name + " is another character's, and there is no room for " + std::to_string(racers) + " full ones");
    fullRoom -= racers;
    return {vehicles, vehicles, {}};
}

void BaseSkins::Wear(std::vector<Worn> racers, uint32_t first) {
    g_wornKinds.clear();
    g_wornHeads = g_wornFiles = 0;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> heads;               // character, skin
    std::map<std::pair<uint32_t, uint32_t>, std::vector<Worn>> different;  // character, vehicle
    for (Worn& worn : racers) {
        if (worn.skin != 0) {
            const auto [head, isNew] = heads.try_emplace({worn.character, worn.skin}, uint32_t(heads.size()) + 1);
            worn.head = uint8_t(head->second);
        }
        std::vector<Worn>& same = different[{worn.character, worn.vehicle}];
        if (std::none_of(same.begin(), same.end(), [&](const Worn& w) { return w.skin == worn.skin; })) same.push_back(worn);
    }
    for (const auto& [who, same] : different) {
        g_wornFiles += uint32_t(std::count_if(same.begin(), same.end(), [](const Worn& w) { return w.skin != 0; }));
        if (same.size() == 1 && same.front().skin != 0) g_wornKinds.push_back(same.front());
    }
    g_wornHeads = uint32_t(heads.size());
    g_firstWorn = first;
    g_worn = std::move(racers);
    if (g_wornHeads != 0) RT_LOGF("base-skins", "chosen skins: %u different ones, %u files\n", g_wornHeads, g_wornFiles);
}

bool BaseSkins::SkinsChosen() { return g_active && g_wornHeads != 0 && !Netplay::Active(); }
bool BaseSkins::VoicesOn() { return g_voicesOn; }

bool BaseSkins::HeadPixels(uint32_t character, uint32_t number, uint32_t& width, uint32_t& height, std::vector<uint8_t>& rgba) {
    const fs::path folder = SourceFolder(ChoiceSource());
    if (folder.empty()) return false;
    const std::vector<uint8_t> blocks = ReadHead(folder / "Map" / (SkinName(character, number) + ".tpl"), width, height);
    if (blocks.empty()) return false;
    rgba.assign(size_t(width) * height * 4, 0);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t from = (size_t(y / 4) * ((width + 3) / 4) + x / 4) * 32 + ((y % 4) * 4 + x % 4) * 2;
            const uint32_t v = uint32_t(blocks[from]) << 8 | blocks[from + 1];
            uint8_t* const to = &rgba[(size_t(y) * width + x) * 4];
            const bool solid = (v & 0x8000) != 0;  // RGB5, else 3 bits of alpha and RGB4
            for (uint32_t c = 0; c < 3; ++c) to[c] = uint8_t(solid ? (v >> (10 - 5 * c) & 31) * 255 / 31 : (v >> (8 - 4 * c) & 15) * 17);
            to[3] = uint8_t(solid ? 255 : (v >> 12 & 7) * 255 / 7);
        }
    }
    return true;
}

std::optional<BaseSkins::DiscFolder> BaseSkins::ChosenDiscFolder() {
    if (RuntimeProduct::IsRetroRewind()) return std::nullopt;
    const int source = UsedSource();
    if (source == kOff) return std::nullopt;
    const fs::path folder = SourceFolder(source);
    if (folder.empty() && BootSource() == kOff) {
        RT_LOGF("base-skins", "a kind of racers has a skin, but there is no Retro Rewind or Character Expansion folder: they keep the normal look\n");
        return std::nullopt;
    }
    if (folder.empty()) {
        RT_LOGF("base-skins", "no %s skins folder found; CPU racers keep the stock look\n", kNames[source]);
        return std::nullopt;
    }
    g_active = true;
    g_voicesOn = !VoiceFolder().empty();
    if (BootSource() == kOff) RT_LOGF("base-skins", "chosen skins come from %s (%s)\n", kNames[source], folder.string().c_str());
    else RT_LOGF("base-skins", "CPU racers wear %s skins from %s\n", kNames[source], folder.string().c_str());
    return DiscFolder{folder, kDiscPrefix};
}

bool BaseSkins::ParseArgument(std::string_view arg) {
    if (constexpr std::string_view kOwn = "--race-own-skin="; arg.starts_with(kOwn)) {
        g_own = arg.substr(kOwn.size());
        const size_t dash = g_own.find('-');
        const int number = dash == std::string::npos ? 0 : std::atoi(g_own.c_str() + dash + 1);
        if (number < 1 || number > int(kMaxSkin)) throw std::invalid_argument("--race-own-skin expects <character>-<number> as in the skins folder's file names, such as fk-23");
        return true;
    }
    constexpr std::string_view kStart = "--race-skins=";
    if (!arg.starts_with(kStart)) return false;
    std::string_view value = arg.substr(kStart.size());
    if (const size_t colon = value.find(':'); colon != std::string_view::npos) {
        std::string_view many = value.substr(colon + 1);
        constexpr std::string_view kEnds = ":ends";
        if (many.ends_with(kEnds)) {
            g_atEnds = true;
            many.remove_suffix(kEnds.size());
        }
        if (many == "all" && value.substr(0, colon) != "off") {
            g_everyone = true;
            many = "10240";
        }
        uint32_t racers = 0;
        for (const char c : many) racers = c >= '0' && c <= '9' && racers <= 10240 ? racers * 10 + uint32_t(c - '0') : 99999;
        if (many.empty() || racers < 1 || racers > 10240) throw std::invalid_argument("--race-skins expects off, rr or cx, and how many racers wear one after a colon: all, or 1 to 10240 (with :ends, those at both ends of the grid)");
        g_mostSkinned = racers;
        value = value.substr(0, colon);
    }
    if (value != "off" && value != "rr" && value != "cx") throw std::invalid_argument("--race-skins expects off, rr or cx");
    g_thisRun = value == "rr" ? int(kRetroRewind) : value == "cx" ? int(kCharacterExpansion) : int(kOff);
    return true;
}

bool BaseSkins::OnLoadKartArchive(CpuContext* ctx) {
    g_pendingSkin = 0;
    if (!FindSkin(ctx)) return false;
    KartLod_KeepFullDetail(ctx->gpr[4]);  // in the race before this one the racer may have had the low-detail set
    return true;
}

bool BaseSkins::FindSkin(CpuContext* ctx) {
    if (!g_active || ctx->gpr[8] != kFullDetail) return false;
    const uint32_t racer = ctx->gpr[4], kart = ctx->gpr[5], character = ctx->gpr[6];
    if (kart >= kKarts || character >= kCharacters) return false;
    if (const Worn* worn = WornBy(racer); worn != nullptr && worn->vehicle == kart && worn->character == character) {
        const std::vector<uint8_t>& skins = SkinsFor(SkinVehicle(kart), kSkinCharacters[character]);
        if (std::find(skins.begin(), skins.end(), worn->skin) != skins.end()) {
            ctx->gpr[7] = kNoColour;  // skins have no red and blue version
            g_pendingSkin = worn->skin;
            return true;
        }
        static uint32_t logged = 0;
        if (logged++ < 4) RT_LOGF("base-skins", "%s-%s is not among the files the game found at the start: normal look\n", SkinVehicle(kart).c_str(), SkinName(character, worn->skin).c_str());
        return false;
    }
    if (ctx->gpr[7] != kNoColour) return false;
    if (const uint32_t own = OwnSkin(racer)) {
        const std::vector<uint8_t>& skins = SkinsFor(GuestString(Memory::Read32(kKartNames + kart * 4), 32), GuestString(Memory::Read32(kCharacterNames + character * 4), 16));
        if (std::find(skins.begin(), skins.end(), uint8_t(own)) != skins.end()) {
            g_pendingSkin = uint8_t(own);
            return true;
        }
        RT_LOGF("base-skins", "the folder has no %s on this vehicle\n", g_own.c_str());
    }
    if (!IsCpu(racer)) return false;
    if (const Dealt* dealt = DealtTo(racer)) {
        g_pendingSkin = dealt->skin;
        return true;
    }
    if (g_everyone || BootSource() == kOff) return false;
    bool big = false;
    uint32_t files = kMostFiles;
    if (const uint32_t racers = WideBytes::Read(Memory::Read32(kRacedata) + kRacerCount); racers > kMostSkinned + 1) {
        big = true;
        const auto before = [&](uint32_t r) { return uint64_t(r) * std::min(g_mostSkinned, racers) / racers; };
        const uint32_t half = std::min(g_mostSkinned, racers) / 2;
        if (racer == 0 || (g_atEnds ? racer > half && racer + half < racers : before(racer) == before(racer - 1))) return false;
        if (g_atEnds) files = racer <= half ? kMostFilesEnds / 2 : kMostFilesEnds;
        files -= std::min(files, g_wornFiles);  // the chosen ones are in memory too
    }
    const std::string kartName = GuestString(Memory::Read32(kKartNames + kart * 4), 32);
    const std::string characterName = GuestString(Memory::Read32(kCharacterNames + character * 4), 16);
    if (kartName.empty() || characterName.empty()) return false;
    const std::vector<uint8_t>& skins = SkinsFor(kartName, characterName);
    if (skins.empty()) return false;
    const uint32_t pick = Hash(racer, character, SeriesSeed()) % uint32_t(skins.size() + 1);  // 0: stock
    if (pick == 0) return false;
    uint8_t skin = skins[pick - 1];
    if (big) {
        if (racer < g_lastRacer) {  // the next race
            g_inUse.clear();
            g_filesInUse = g_wearing = 0;
        }
        g_lastRacer = racer;
        std::vector<uint8_t>& used = g_inUse[kartName + "-" + characterName];
        if (std::find(used.begin(), used.end(), skin) == used.end()) {
            if (g_filesInUse < files) {
                used.push_back(skin);
                ++g_filesInUse;
            } else if (used.empty()) {
                return false;
            } else {
                skin = used[pick % used.size()];
            }
        }
        if (++g_wearing % 50 == 0) RT_LOGF("base-skins", "%u racers wear a skin, of %u different ones\n", g_wearing, g_filesInUse);
    }
    g_pendingSkin = skin;
    return true;
}

std::optional<BaseSkins::Look> BaseSkins::EveryoneLook(uint32_t computerRacer, uint32_t racers, uint32_t players) {
    if (!g_everyone || !g_active || !g_worn.empty()) return std::nullopt;  // skins the player chose go first
    DealAll(racers <= kMostWithFullDrivers);
    g_firstDealt = players;
    if (g_dealt.empty()) return std::nullopt;
    const Dealt& dealt = g_dealt[computerRacer % g_dealt.size()];
    return Look{dealt.character, dealt.vehicle};
}

void BaseSkins::OnNewScene() { g_headPictures.clear(); }

uint32_t BaseSkins::HeadPicture(CpuContext* ctx, uint32_t racer) {
    const Dealt* dealt = DealtTo(racer);
    const Worn* worn = WornBy(racer);
    if (dealt == nullptr && worn == nullptr && OwnSkin(racer) == 0) return 0;
    const std::string which = dealt != nullptr ? dealt->head : worn != nullptr ? SkinName(worn->character, worn->skin) : g_own;
    if (const auto found = g_headPictures.find(which); found != g_headPictures.end()) return found->second;
    uint32_t& picture = g_headPictures[which];
    uint32_t width = 0, height = 0;
    const std::vector<uint8_t> pixels = ReadHead(SourceFolder(UsedSource()) / "Map" / (which + ".tpl"), width, height);
    if (pixels.empty()) {
        RT_LOGF("base-skins", "no minimap head for %s\n", which.c_str());
        return picture = 0;
    }
    constexpr uint32_t kHeader = 0x40;
    const CpuContext saved = *ctx;
    InvokeIndirectCpu(0x8051BED0, ctx);  // GameScene::GetCurrent
    if (Memory::IsObjectRam(ctx->gpr[3])) {
        ctx->gpr[4] = Memory::Read32(ctx->gpr[3] + 0xC98);
        ctx->gpr[3] = kHeader + uint32_t(pixels.size());
        ctx->gpr[5] = 0x20;
        InvokeIndirectCpu(0x80229E04, ctx);
        if (const uint32_t object = ctx->gpr[3]; Memory::IsObjectRam(object)) {
            for (uint32_t i = 0; i < kHeader; i += 4) Memory::Write32(object + i, 0);
            for (size_t i = 0; i < pixels.size(); ++i) Memory::Write8(object + kHeader + uint32_t(i), pixels[i]);
            const std::array<uint32_t, 8> arguments{{object, object + kHeader, width, height, 5, 0, 0, 0}};
            *ctx = saved;
            for (size_t i = 0; i < arguments.size(); ++i) ctx->gpr[3 + i] = arguments[i];
            InvokeIndirectCpu(0x801707F8, ctx);  // GXInitTexObj, RGB5A3
            picture = object;
        }
    }
    *ctx = saved;
    return picture;
}

uint32_t BaseSkins::HeadGroups() { return !g_worn.empty() ? g_wornHeads : g_everyone ? uint32_t(g_dealt.size()) : 0; }
uint32_t BaseSkins::HeadGroup(uint32_t racer) {
    if (const Worn* worn = WornBy(racer)) return worn->head;
    const Dealt* dealt = DealtTo(racer);
    return dealt != nullptr ? uint32_t(dealt - g_dealt.data()) + 1 : 0;
}

std::filesystem::path BaseSkins::VoiceFolder() {
    if (!g_everyone && g_own.empty() && !Rivals::WithSkins()) return {};
    const fs::path character = SourceFolder(UsedSource());
    std::error_code ec;
    return !character.empty() && fs::is_directory(character / "Sound", ec) ? character / "Sound" : fs::path{};
}
std::string BaseSkins::VoiceOf(uint32_t racer) {
    if (!Memory::IsObjectRam(Memory::Read32(kRacedata))) return {};
    if (racer == 0) return OwnSkin(0) != 0 ? g_own : std::string{};
    if (const Worn* worn = WornBy(racer)) return SkinName(worn->character, worn->skin);
    const Dealt* dealt = DealtTo(racer);
    return dealt != nullptr ? dealt->head : std::string{};
}
bool BaseSkins::Everybody() { return g_active && g_everyone; }
bool BaseSkins::HasOwnSkin() { return g_active && !g_own.empty(); }
bool BaseSkins::LightDriver(uint32_t racer) {
    if (const Worn* worn = WornBy(racer)) return WearsLight(*worn);
    const Dealt* dealt = DealtTo(racer);
    return dealt != nullptr && !dealt->full;
}
void BaseSkins::OnCreateDriver(uint32_t controller, uint32_t racer) { g_lightController = LightDriver(racer) ? controller : 0; }
bool BaseSkins::FullDriver(uint32_t racer) {
    if (const Worn* worn = WornBy(racer)) return !WearsLight(*worn);
    const Dealt* dealt = DealtTo(racer);
    return dealt != nullptr && dealt->full;
}

// DriverController::CreateModelDirectors for a dealt racer (kart_lod.cpp sets +0xA8, "build model_cpu"): the folder's files have no
// "model_cpu", and the game falls back to "model". Their "model_lod" is the same kind of thing: the driver in one piece, one bone.
extern "C" void BaseSkins_LoadWithAnm_8055c0e8(CpuContext* ctx) {
    if ((BaseSkins::g_everyone || BaseSkins::g_lightController != 0) && ctx->lr == 0x807D22C0 && BaseSkins::GuestString(ctx->gpr[4], 8) == "model") ctx->gpr[4] += 6;  // the next name
    MKW_GUEST_NEXT(8055C0E8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8055C0E8, BaseSkins_LoadWithAnm_8055c0e8, "BaseSkins_LoadWithAnm_8055c0e8");

// DriverController::LoadBones(this) keeps 36 bones, 33 of them for the names it knows. A "model_lod" has one bone, but 33 of the 389
// characters have up to 17 with names of their own, which went over whatever comes after the table. One is enough for a driver in one piece.
extern "C" void BaseSkins_LoadBones_807c7e7c(CpuContext* ctx) {
    const uint32_t controller = ctx->gpr[3];
    uint32_t counter = 0, count = 0;
    if ((BaseSkins::g_everyone || controller == BaseSkins::g_lightController) && Memory::Read8(controller + 0xA8) != 0) {
        const uint32_t director = Memory::Read32(controller + 0x6C);
        const uint32_t model = Memory::IsObjectRam(director) ? Memory::Read32(director + 0xC) : 0;
        const uint32_t bones = Memory::IsObjectRam(model) ? Memory::Read32(model + 0x14) : 0;
        if (bones != 0) {
            counter = model + bones + 4;
            count = Memory::Read32(counter);
            if (count > 3) Memory::Write32(counter, 3);
        }
    }
    MKW_GUEST_NEXT(807C7E7C)(ctx);
    if (count > 3) Memory::Write32(counter, count);
}
REGISTER_NATIVE_WRAPPER_AS(0x807C7E7C, BaseSkins_LoadBones_807c7e7c, "BaseSkins_LoadBones_807c7e7c");

// CtrlRace2DMapCharacter::InitSelf sets the head's picture on three panes with LayoutUIControl::SetPicturePane(this, pane, icon);
// a dealt racer's goes the way of a Mii's picture (SetMiiPane, whose GetMiiTexObj then gives ours).
extern "C" void BaseSkins_SetPicturePane_8063e0f0(CpuContext* ctx) {
    const uint32_t from = ctx->lr, marker = ctx->gpr[3];
    const bool map = from == 0x807EB18C || from == 0x807EB19C || from == 0x807EB1AC;
    const bool result = from == 0x807F60D8 || from == 0x807F60E8;  // CtrlRaceResult::Fill: the same head in the results
    if ((BaseSkins::g_everyone || !BaseSkins::g_own.empty() || BaseSkins::g_wornHeads != 0) && (map || result)) {
        const uint32_t racer = map ? WideBytes::Read(marker + 0x1B4) : BaseSkins::g_resultRacer;
        if (const uint32_t picture = BaseSkins::HeadPicture(ctx, racer)) {
            BaseSkins::g_showPicture = picture;
            ctx->gpr[5] = 0;
            ctx->gpr[6] = racer;
            ctx->gpr[7] = 5;
            InvokeIndirectCpu(0x8063E3DC, ctx);
            BaseSkins::g_showPicture = 0;
            return;
        }
    }
    MKW_GUEST_NEXT(8063E0F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8063E0F0, BaseSkins_SetPicturePane_8063e0f0, "BaseSkins_SetPicturePane_8063e0f0");

// snprintf(buffer, size, format, ...): the archive path of a skinned racer.
extern "C" void BaseSkins_Snprintf_80011938(CpuContext* ctx) {
    const uint32_t from = ctx->lr, buffer = ctx->gpr[3], size = ctx->gpr[4];
    MKW_GUEST_NEXT(80011938)(ctx);
    if (BaseSkins::g_pendingSkin == 0 || (from != BaseSkins::kPathReturn && from != BaseSkins::kPathReturn2)) return;
    const uint8_t skin = BaseSkins::g_pendingSkin;
    BaseSkins::g_pendingSkin = 0;
    std::string path = BaseSkins::GuestString(buffer, size);
    static const std::string kStock = "Race/Kart/";
    if (path.compare(0, kStock.size(), kStock) != 0) return;
    std::string name = path.substr(kStock.size()), extension;
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".szs") == 0) {
        extension = ".szs";
        name.resize(name.size() - 4);
    }
    const std::string skinned = std::string(BaseSkins::kDiscPrefix + 1) + name + "-" + std::to_string(skin) + extension;
    if (skinned.size() + 1 > size) return;
    for (size_t i = 0; i < skinned.size(); ++i) Memory::Write8(buffer + uint32_t(i), uint8_t(skinned[i]));
    Memory::Write8(buffer + uint32_t(skinned.size()), 0);
    ctx->gpr[3] = uint32_t(skinned.size());
    static uint32_t logged = 0;
    if (logged++ == 0) RT_LOGF("base-skins", "first skinned CPU: %s -> %s\n", path.c_str(), skinned.c_str());
}
REGISTER_NATIVE_WRAPPER_AS(0x80011938, BaseSkins_Snprintf_80011938, "BaseSkins_Snprintf_80011938");

void BaseSkins::BindSettings() {
    static const auto booted = [] { return BootSource() == kCharacterExpansion && g_everyone ? int(kEverybody) : BootSource(); };
    static const auto chosen = [] { return g_chosen.load() < 0 ? booted() : g_chosen.load(); };
    SettingsMenu::Bind("local_vs.cpu_skins", {
        .get = [] { return chosen(); },
        .set = [](int to) {
            g_chosen = to;
            RuntimeConfigFile::WriteSetting("local_vs", "cpu_skins", RuntimeConfigFile::FormatString(kKeys[size_t(to)]));
        },
        .high = int(kKeys.size()) - 1,
        .shown = [] { return !RuntimeProduct::IsRetroRewind(); },
        .note = [] {
            const int choice = chosen(), folder = choice == kEverybody ? int(kCharacterExpansion) : choice;
            if (choice == kOff) return std::string("Off: they have the game's 24 looks.");
            const uint32_t count = CountSkins(folder);
            if (count == 0) {
                return std::string("No ") + kNames[size_t(folder)] + " folder found: set [paths] " +
                       (choice == kRetroRewind ? "skins_retro_rewind" : "skins_character_expansion") + " in Config.toml.";
            }
            return std::to_string(count) + (choice == kEverybody
                ? " skins. All computer racers are custom characters, with their own heads and voices. In a big race each has a simple model far away."
                : " skins. Computer racers past 12 with a skin keep full-detail models.");
        }});
}
