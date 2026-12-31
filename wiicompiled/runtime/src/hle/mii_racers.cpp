// mkw100: CPU racers race as Miis, each a different one, from Mii files the player adds.
//
// [local_vs] cpu_miis = "none" (default) / "some" (every second CPU) / "all"; F10, Racers.
// Miis come from UserData/Miis: Wii Mii files of 74 bytes (RFLCharData, what Mii editors save as
// .mii / .miigx / .mae) or 76 bytes (RFLStoreData: the same with its checksum), and RFL_DB.dat, the
// Wii's own Mii database (100 of them). No Mii is written to a save or to the console's database,
// and none is shipped. Without usable files the CPUs get made-up Miis. docs/mkw100/mii-racers.md.
//
// How a racer becomes a Mii: a Racedata player slot holds a character id (Mii bodies are 0x18-0x2B)
// and, at +0x14, a Mii object. OnInitRace fills both in the menu scenario, which InitRace copies to
// the race; the game then loads that body's kart archive, and MiiHeadsModel (0x807DBE0C) builds the
// head from the menu slot's Mii. The body and the vehicle's weight class follow the Mii's height and
// weight, as they do for a player's Mii.
//
// Memory: a head's textures are 262,976 bytes with the 7 expressions a local racer has, 66,176 with
// the one an online racer has (kind 1). CPU Miis are built as kind 1. Racers with the same Mii share
// one set (ScnRfl::ReplaceCharModel, as the game shares between a head's two scene objects).
//
// Files are untrusted: only the sizes above are read, and a Mii must pass the checks the game's own
// Mii library makes (RFL iCheckValidInfo 0x800CA8C0) before the game sees it; one that fails is
// skipped with a log line. A slot gets a Mii body only when the game loaded the Mii: a Mii body
// without one makes the head's callback write over OS memory.
//
// The game's random numbers are never touched. The deal is fixed for a series; a direct-boot race
// (tests) deals the same way each run. MKW100_TEST_CPU_MIIS=none/some/all/N (the first N CPUs)
// overrides the setting, MKW100_TEST_MII_FACES=N caps the different faces in a race.

#include "hle/base_skins.h"
#include "hle/mii_racers.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "boot_race.h"
#include "guest_abi/player_slots.h"
#include "guest_function_imports.h"
#include "local_vs.h"
#include "memory.h"
#include "netplay.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"
#include "settings_menu.h"


#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <numeric>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace MiiRacers {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kRawSize = 74;     // RFLCharData
constexpr uint32_t kStoreSize = 76;   // RFLStoreData: + CRC16
constexpr uint32_t kDatabaseMiis = 100;
constexpr uint32_t kMaxFiles = 10000;
constexpr uint32_t kMaxPool = 2000;
constexpr uintmax_t kMaxDatabaseSize = 4u << 20;

constexpr uint32_t kRace = 0x20, kMenu = 0xC10, kAward = 0x1800;  // Racedata's scenarios
constexpr uint32_t kAwardRacers = 12, kAwardMode = 11;
constexpr uint32_t kVehicle = 0x8, kCharacter = 0xC, kType = 0x10, kSlotMii = 0x14;
constexpr uint32_t kCpu = 1;
constexpr uint32_t kGameMode = 0xB50;

constexpr uint32_t kMiiObject = 0xB8;        // sizeof(Mii)
constexpr uint32_t kMiiVtable = 0x808B3148;
constexpr uint32_t kMiiStoreType = 6;        // made from RFLStoreData
constexpr uint32_t kMiiStore = 0x10;
constexpr uint32_t kMiiInfo = 0x9C;          // top bit: female
constexpr uint32_t kMiiLoaded = 0xA4;
constexpr uint32_t kMiiBuild = 0xA8;         // 1 small, 0 medium, 2 large
constexpr uint32_t kMiiStandIn = 0xAE;       // s8, the substitute shown for a stranger's Mii; -1 none

constexpr uint32_t kFirstMiiCharacter = 0x18, kEndMiiCharacter = 0x2C;
constexpr uint32_t kVehicles = 36;

constexpr std::array<const char*, 3> kKeys{{"none", "some", "all"}};

using StoreData = std::array<uint8_t, kStoreSize>;

// --- Mii data ---------------------------------------------------------------------------------

uint32_t U16(const uint8_t* d, uint32_t at) { return uint32_t(d[at]) << 8 | d[at + 1]; }

// CRC-16 (0x1021, start 0), as RFLiCalculateCRC.
uint16_t Checksum(const uint8_t* data, uint32_t size) {
    uint32_t crc = 0;
    for (uint32_t i = 0; i < size; ++i) {
        crc ^= uint32_t(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit) crc = (crc & 0x8000) ? (crc << 1 ^ 0x1021) & 0xFFFF : crc << 1;
    }
    return uint16_t(crc);
}

StoreData WithChecksum(const uint8_t* raw) {
    StoreData store{};
    std::copy(raw, raw + kRawSize, store.begin());
    const uint16_t crc = Checksum(store.data(), kRawSize);
    store[kRawSize] = uint8_t(crc >> 8);
    store[kRawSize + 1] = uint8_t(crc);
    return store;
}

// What is wrong with a Mii, or nullptr: the limits of the game's own check, so that no value reaches
// its texture tables out of range.
const char* Problem(const uint8_t* d) {
    const auto bits = [d](uint32_t at, uint32_t shift, uint32_t count) { return U16(d, at) >> shift & ((1u << count) - 1); };
    if (bits(0x00, 15, 1)) return "marked invalid";
    const uint32_t month = bits(0x00, 10, 4), day = bits(0x00, 5, 5);
    constexpr std::array<uint32_t, 13> days{{0, 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31}};
    if (month > 12 || (month == 0) != (day == 0) || (month && day > days[month])) return "birthday";
    if (bits(0x00, 1, 4) > 11) return "favourite colour";
    if (U16(d, 0x02) == 0) return "no name";
    if (d[0x16] >= 0x80 || d[0x17] >= 0x80) return "height or weight";
    if (std::all_of(d + 0x18, d + 0x1C, [](uint8_t b) { return b == 0; })) return "no Mii ID";
    if (bits(0x20, 13, 3) > 7 || bits(0x20, 10, 3) > 5 || bits(0x20, 6, 4) > 11) return "face";
    if (!(d[0x18] & 0x80) && !bits(0x20, 2, 1)) return "special Mii that may mingle";
    if (bits(0x22, 9, 7) > 71) return "hair";
    if (bits(0x24, 11, 5) > 23 || bits(0x24, 6, 5) > 11) return "eyebrows";
    if (bits(0x26, 9, 4) > 8 || bits(0x26, 4, 5) < 3 || bits(0x26, 4, 5) > 18 || bits(0x26, 0, 4) > 12) return "eyebrows";
    if (bits(0x28, 10, 6) > 47 || bits(0x28, 5, 5) > 7 || bits(0x28, 0, 5) > 18) return "eyes";
    if (bits(0x2A, 13, 3) > 5 || bits(0x2A, 9, 4) > 7 || bits(0x2A, 5, 4) > 12) return "eyes";
    if (bits(0x2C, 12, 4) > 11 || bits(0x2C, 8, 4) > 8 || bits(0x2C, 3, 5) > 18) return "nose";
    if (bits(0x2E, 11, 5) > 23 || bits(0x2E, 9, 2) > 2 || bits(0x2E, 5, 4) > 8 || bits(0x2E, 0, 5) > 18) return "mouth";
    if (bits(0x30, 12, 4) > 8 || bits(0x30, 9, 3) > 5 || bits(0x30, 5, 4) > 7 || bits(0x30, 0, 5) > 20) return "glasses";
    if (bits(0x32, 9, 3) > 7 || bits(0x32, 5, 4) > 8 || bits(0x32, 0, 5) > 16) return "moustache";
    if (bits(0x34, 11, 4) > 8 || bits(0x34, 6, 5) > 30 || bits(0x34, 1, 5) > 16) return "mole";
    return nullptr;
}

std::string Name(const StoreData& mii) {
    std::string name;
    for (uint32_t i = 0; i < 10; ++i) {
        const uint32_t c = U16(mii.data(), 2 + 2 * i);
        if (c == 0) break;
        name.push_back(c >= 0x20 && c < 0x7F ? char(c) : '?');
    }
    return name;
}

// A made-up Mii: ordinary values of every part, `index` in its ID and its name.
StoreData MakeUp(std::mt19937& random, uint32_t index) {
    const auto pick = [&random](uint32_t low, uint32_t high) { return low + uint32_t(random() % (high - low + 1)); };
    std::array<uint8_t, kRawSize> d{};
    const auto put = [&d](uint32_t at, uint32_t value) { d[at] = uint8_t(value >> 8); d[at + 1] = uint8_t(value); };
    const uint32_t girl = pick(0, 1);
    put(0x00, girl << 14 | pick(0, 11) << 1);
    const std::string name = "Mii " + std::to_string(index + 1);
    for (uint32_t i = 0; i < name.size() && i < 10; ++i) put(2 + 2 * i, uint8_t(name[i]));
    d[0x16] = uint8_t(pick(0, 127));
    d[0x17] = uint8_t(pick(0, 127));
    put(0x18, 0x8000 | index >> 16);
    put(0x1A, index + 1);
    put(0x1C, 0x4D4B);
    put(0x1E, 0x5731);
    const uint32_t hairColour = pick(0, 7);
    put(0x20, pick(0, 7) << 13 | pick(0, 5) << 10 | (pick(0, 3) == 0 ? pick(0, 11) : 0) << 6 | 1 << 2);
    put(0x22, pick(0, 71) << 9 | hairColour << 6 | pick(0, 1) << 5);
    put(0x24, pick(0, 23) << 11 | pick(4, 8) << 6);
    put(0x26, hairColour << 13 | pick(3, 5) << 9 | pick(9, 11) << 4 | pick(1, 3));
    put(0x28, pick(0, 47) << 10 | pick(2, 5) << 5 | pick(11, 13));
    put(0x2A, pick(0, 5) << 13 | pick(3, 5) << 9 | pick(1, 3) << 5);
    put(0x2C, pick(0, 11) << 12 | pick(3, 5) << 8 | pick(8, 10) << 3);
    put(0x2E, pick(0, 23) << 11 | pick(0, 2) << 9 | pick(3, 5) << 5 | pick(12, 14));
    put(0x30, (pick(0, 3) == 0 ? pick(1, 8) : 0) << 12 | pick(0, 5) << 9 | 4 << 5 | 10);
    const bool hairy = !girl && pick(0, 3) == 0;
    put(0x32, (hairy ? pick(0, 3) : 0) << 14 | (hairy ? pick(0, 3) : 0) << 12 | hairColour << 9 | 4 << 5 | 10);
    put(0x34, (pick(0, 7) == 0 ? 1u : 0u) << 15 | 4 << 11 | 20 << 6 | 2 << 1);
    return WithChecksum(d.data());
}

// --- the folder -------------------------------------------------------------------------------

fs::path Folder() { return RuntimeConfigFile::ResolveConfigPath().parent_path() / "Miis"; }

struct Pool {
    std::vector<StoreData> miis;
    uint32_t skipped = 0;
    bool read = false;
};
Pool g_pool;                          // the game thread's
std::atomic<int> g_poolCount{-1};     // for the settings page
std::atomic<uint32_t> g_poolSkipped{0};

std::string FileName(const fs::path& path) {
    const std::u8string text = path.filename().u8string();
    return std::string(text.begin(), text.end());
}

void Skip(Pool& pool, const std::string& file, const std::string& why) {
    if (++pool.skipped <= 50) RT_LOGF("mii-racers", "skipped %s: %s\n", file.c_str(), why.c_str());
}

std::vector<uint8_t> ReadFile(const fs::path& path, uintmax_t size) {
    std::vector<uint8_t> data(static_cast<size_t>(size));
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(data.data()), std::streamsize(size))) data.clear();
    return data;
}

// Adds a Mii of 74 raw bytes when it is sound and not in the pool yet.
bool Add(Pool& pool, std::set<StoreData>& seen, const uint8_t* raw, const std::string& file) {
    if (const char* problem = Problem(raw)) {
        Skip(pool, file, std::string("not a valid Wii Mii (") + problem + ")");
        return false;
    }
    const StoreData store = WithChecksum(raw);
    if (pool.miis.size() < kMaxPool && seen.insert(store).second) pool.miis.push_back(store);
    return true;
}

void ReadPool() {
    Pool pool;
    pool.read = true;
    std::set<StoreData> seen;
    const fs::path folder = Folder();
    std::error_code ec;
    fs::create_directories(folder, ec);
    std::vector<fs::path> files;
    for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code type;
        if (it->is_regular_file(type) && files.size() < kMaxFiles) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());  // the same pool on every start
    for (const fs::path& path : files) {
        const std::string file = FileName(path);
        const uintmax_t size = fs::file_size(path, ec);
        if (ec) { Skip(pool, file, "cannot be read"); continue; }
        const bool database = size >= 4 + kDatabaseMiis * kRawSize && size <= kMaxDatabaseSize;
        if (size != kRawSize && size != kStoreSize && !database) {
            const bool later = size == 92 || size == 96 || size == 72 || size == 88 || size == 48 || size == 68;
            Skip(pool, file, later ? "looks like a 3DS, Wii U or Switch Mii; only Wii Miis work"
                                   : "not a Wii Mii file (74 or 76 bytes) or RFL_DB.dat");
            continue;
        }
        const std::vector<uint8_t> data = ReadFile(path, size);
        if (data.empty()) { Skip(pool, file, "cannot be read"); continue; }
        if (!database) {
            if (size == kStoreSize && Checksum(data.data(), kStoreSize) != 0) {
                Skip(pool, file, "damaged (its checksum is wrong)");
                continue;
            }
            Add(pool, seen, data.data(), file);
            continue;
        }
        if (data[0] != 'R' || data[1] != 'N' || data[2] != 'O' || data[3] != 'D') {
            Skip(pool, file, "not a Wii Mii database");
            continue;
        }
        uint32_t found = 0;
        for (uint32_t i = 0; i < kDatabaseMiis; ++i) {
            const uint8_t* raw = data.data() + 4 + i * kRawSize;
            if (std::all_of(raw + 0x18, raw + 0x1C, [](uint8_t b) { return b == 0; })) continue;  // an empty place
            found += Add(pool, seen, raw, file + " Mii " + std::to_string(i + 1));
        }
        RT_LOGF("mii-racers", "%s: %u Miis\n", file.c_str(), found);
    }
    if (pool.skipped > 50) RT_LOGF("mii-racers", "%u files or Miis skipped in all\n", pool.skipped);
    RT_LOGF("mii-racers", "%zu Miis from %zu files in the Miis folder\n", pool.miis.size(), files.size());
    g_poolCount = int(pool.miis.size());
    g_poolSkipped = pool.skipped;
    g_pool = std::move(pool);
}

// --- the setting ------------------------------------------------------------------------------

int ParseChoice(const std::string& value) {
    for (int i = 0; i < int(kKeys.size()); ++i)
        if (value == kKeys[i]) return i;
    return 0;
}

const char* TestChoice() {
    static const char* const value = std::getenv("MKW100_TEST_CPU_MIIS");
    return value;
}

std::atomic<int> g_choice{-1};
std::atomic<bool> g_rescan{false};

int Choice() {
    int choice = g_choice.load();
    if (choice < 0) {
        choice = ParseChoice(RuntimeConfigFile::Get().localVsCpuMiis.value_or("none"));
        g_choice = choice;
    }
    return choice;
}

// Whether the k-th CPU of the race (from 0) is a Mii.
bool Wanted(uint32_t k) {
    if (const char* test = TestChoice()) {
        const std::string value = test;
        if (!value.empty() && value[0] >= '0' && value[0] <= '9') return k < uint32_t(std::atoi(test));
        const int choice = ParseChoice(value);
        return choice == 2 || (choice == 1 && k % 2 == 0);
    }
    return Choice() == 2 || (Choice() == 1 && k % 2 == 0);
}

bool AnyWanted() { return Wanted(0); }

constexpr uint32_t kMostFaces = 255;  // different Miis in one race

uint32_t MaxFaces() {
    static const uint32_t faces = [] {
        const char* value = std::getenv("MKW100_TEST_MII_FACES");
        return value ? std::clamp(uint32_t(std::max(std::atoi(value), 1)), 1u, kMostFaces) : kMostFaces;
    }();
    return faces;
}

// --- the race ---------------------------------------------------------------------------------

bool GuestRamAt(uint32_t address) { return Memory::IsObjectRam(address); }

uint32_t Racedata() {
    const uint32_t racedata = Memory::Read32(PlayerSlots::kRacedataGlobal);
    return GuestRamAt(racedata) ? racedata : 0;
}

struct Given {
    bool active = false;
    uint32_t character = 0, vehicle = 0;        // what the slot got
    uint32_t oldCharacter = 0, oldVehicle = 0;  // what it had
};
std::array<Given, PlayerSlots::kMaxPlayers> g_given;
bool g_anyGiven = false;
int g_keepSlots = 0;
std::map<uint64_t, uint32_t> g_icons;  // this scene's pictures: a Mii's key -> its GXTexObj
uint32_t g_iconWork = 0;               // this scene's buffer to build a picture's model in
uint32_t g_iconModel = 0;              // that buffer while RFLMakeIcon asks for one
std::map<uint64_t, uint32_t> g_faces;  // this scene's heads: a Mii's ID -> its first ScnRfl
uint32_t g_faceShares = 0;

uint32_t IfMii(uint32_t slot) {
    const uint32_t character = Memory::Read32(slot + kCharacter);
    return Memory::Read32(slot + kType) == kCpu && character >= kFirstMiiCharacter && character < kEndMiiCharacter &&
                   Memory::Read32(slot + kSlotMii + 4) == kMiiStoreType && Memory::Read8(slot + kSlotMii + kMiiLoaded) != 0
               ? slot : 0;
}

// The menu scenario's slot of a CPU racer that races as one of our Miis, or 0. By the slot itself:
// the award ceremony moves the racers to other slots.
uint32_t MiiSlot(uint32_t racer) {
    if (!g_anyGiven || racer >= PlayerSlots::kMaxPlayers) return 0;
    const uint32_t racedata = Racedata();
    if (!racedata) return 0;
    return IfMii(PlayerSlots::PlayerAddress(racedata, racedata + kMenu, racer));
}

// The same for the award ceremony's final ranking, which lists the award scenario's slots.
uint32_t AwardSlot(uint32_t index) {
    const uint32_t racedata = g_anyGiven && index < kAwardRacers ? Racedata() : 0;
    return racedata && Memory::Read32(racedata + kRace + kGameMode) == kAwardMode
               ? IfMii(racedata + kAward + 8 + index * 0xF0) : 0;
}

// Puts `store` in the slot's Mii through the game's own Mii::Load, and gives the slot the matching
// body and vehicle. False (nothing changed) when the game refuses the Mii.
bool GiveMii(CpuContext* ctx, uint32_t slot, const StoreData& store, uint32_t outfit, Given& given) {
    const CpuContext saved = *ctx;
    const uint32_t sp = saved.gpr[1] - 0x140;
    const uint32_t mii = sp + 0x40;
    for (uint32_t i = 0; i < kMiiObject; i += 4) Memory::Write32(mii + i, 0);
    // As MiiManager::CreateMii(RFLStoreData) (0x80529330) makes one, but on the stack.
    Memory::Write32(mii, kMiiVtable);
    Memory::Write32(mii + 0x4, kMiiStoreType);
    Memory::Write8(mii + 0x9, 0xFF);
    Memory::Write32(mii + 0xC, kMiiStoreType);
    for (uint32_t i = 0; i < kStoreSize; ++i) Memory::Write8(mii + kMiiStore + i, store[i]);
    ctx->gpr[1] = sp;
    ctx->gpr[3] = mii;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = ~0u;
    MKW_GUEST_FUNC(80526020)(ctx);  // Mii::Load(this, 0, -1)
    *ctx = saved;
    const uint32_t build = Memory::Read32(mii + kMiiBuild);
    if (Memory::Read8(mii + kMiiLoaded) == 0 || build > 2) return false;
    // Load picks a stand-in for a Mii that is not on this console (parental controls apart, what
    // the game shows for strangers). These are the player's own files: show them.
    Memory::Write8(mii + kMiiStandIn, 0xFF);
    Memory::Write32(mii + 0xB0, 0);
    Memory::Write32(mii + 0xB4, kMiiStoreType);
    for (uint32_t i = 4; i < kMiiObject; i += 4) Memory::Write32(slot + kSlotMii + i, Memory::Read32(mii + i));
    if (Memory::Read32(slot + kSlotMii) == 0) Memory::Write32(slot + kSlotMii, kMiiVtable);

    constexpr std::array<uint32_t, 3> weightOfBuild{{1, 0, 2}};  // vehicles: 0 small, 1 medium, 2 large
    const uint32_t weight = weightOfBuild[build];
    const uint32_t female = Memory::Read32(mii + kMiiInfo) >> 31;
    given.oldCharacter = Memory::Read32(slot + kCharacter);
    given.oldVehicle = Memory::Read32(slot + kVehicle);
    given.character = kFirstMiiCharacter + 6 * weight + 2 * outfit + female;
    given.vehicle = given.oldVehicle < kVehicles ? weight + 3 * (given.oldVehicle / 3) : weight;
    given.active = true;
    Memory::Write32(slot + kCharacter, given.character);
    Memory::Write32(slot + kVehicle, given.vehicle);
    return true;
}

// The slots still holding what an earlier race here gave them get their own character back.
void TakeBack(uint32_t racedata) {
    if (!g_anyGiven) return;
    for (uint32_t i = 0; i < PlayerSlots::kMaxPlayers; ++i) {
        Given& given = g_given[i];
        const uint32_t slot = PlayerSlots::PlayerAddress(racedata, racedata + kMenu, i);
        if (given.active && Memory::Read32(slot + kCharacter) == given.character) {
            Memory::Write32(slot + kCharacter, given.oldCharacter);
            if (Memory::Read32(slot + kVehicle) == given.vehicle) Memory::Write32(slot + kVehicle, given.oldVehicle);
        }
        given.active = false;
    }
    g_anyGiven = false;
}

uint32_t DealSeed() {
    static const uint32_t process = std::random_device{}();
    const uint32_t series = BootRace::Requested() ? 0 : LocalVs::SeriesId();
    return series == 0 ? 1 : process ^ (series * 0x27D4EB2Fu);
}

uint64_t FaceKey(uint32_t mii) {
    // The whole Mii, not its ID: files edited from one another can share an ID.
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < kStoreSize; ++i) hash = (hash ^ Memory::Read8(mii + kMiiStore + i)) * 0x100000001B3ull;
    return hash;
}

uint32_t g_building = 0;  // the menu slot whose head MiiHeadsModel is building

// MKW100_TEST_MII_MEMORY=1 logs what each head takes from the heap it is built in.
bool LogMemory() {
    static const bool on = std::getenv("MKW100_TEST_MII_MEMORY") != nullptr;
    return on;
}

// The free bytes of the expanded heap behind a MEMAllocator, as MEMGetTotalFreeSizeForExpHeap (0x80199104).
uint32_t FreeBytes(uint32_t allocator) {
    const uint32_t heap = GuestRamAt(allocator) ? Memory::Read32(allocator + 4) : 0;
    if (!GuestRamAt(heap) || Memory::Read32(heap) != 0x45585048) return 0;  // 'EXPH'
    uint32_t free = 0;
    for (uint32_t block = Memory::Read32(heap + 0x3C), n = 0; GuestRamAt(block) && n < 100000; block = Memory::Read32(block + 0xC), ++n)
        free += Memory::Read32(block + 4);
    return free;
}

// A block from the scene's heap, as MiiGroup::Init (0x805FA04C) takes its textures; `ctx` is changed.
uint32_t SceneAlloc(CpuContext* ctx, uint32_t size) {
    InvokeIndirectCpu(0x8051BED0, ctx);  // GameScene::GetCurrent
    if (!GuestRamAt(ctx->gpr[3])) return 0;
    ctx->gpr[4] = Memory::Read32(ctx->gpr[3] + 0xC98);
    ctx->gpr[3] = size;
    ctx->gpr[5] = 0x20;
    InvokeIndirectCpu(0x80229E04, ctx);
    return GuestRamAt(ctx->gpr[3]) ? ctx->gpr[3] : 0;
}

// The picture of a slot's Mii (GXTexObj*) for the minimap and the results, or 0: drawn once a scene
// with the Mii library's own RFLMakeIcon (0x800C4E00), which the game has but never calls.
uint32_t Icon(CpuContext* ctx, uint32_t mii) {
    const uint64_t key = FaceKey(mii);
    if (const auto found = g_icons.find(key); found != g_icons.end()) return found->second;
    constexpr uint32_t kSide = 64, kTexture = kSide * kSide * 2, kHeader = 0x40, kWork = 0x14000;
    const CpuContext saved = *ctx;
    const uint32_t frame = (saved.gpr[1] - 0x80) & ~0x1Fu;
    const auto call = [&](uint32_t function, std::initializer_list<uint32_t> arguments) {
        uint32_t reg = 3;
        for (const uint32_t value : arguments) ctx->gpr[reg++] = value;
        InvokeIndirectCpu(function, ctx);
        return ctx->gpr[3];
    };
    ctx->gpr[1] = frame - 0x40;
    uint32_t icon = 0;
    if (g_iconWork == 0) g_iconWork = SceneAlloc(ctx, kWork);
    if (g_iconWork != 0) icon = SceneAlloc(ctx, kHeader + kTexture);
    if (icon != 0) {
        for (uint32_t i = 0; i < kHeader; i += 4) Memory::Write32(icon + i, 0);
        // Mii::GetRFLArgs(this, 0, 0, store data, &database, &source, &index)
        const uint32_t database = frame, source = frame + 4, index = frame + 8, setting = frame + 0x10;
        call(0x80526460, {mii, 0, 0, kMiiStoreType, database, source, index});
        Memory::Write32(setting, kSide << 16 | kSide);  // u16 width, height
        Memory::Write32(setting + 0x4, 1);              // the background colour given here: none
        Memory::Write32(setting + 0x8, 0);
        Memory::Write32(setting + 0xC, 0);
        g_iconModel = g_iconWork;
        const uint32_t error = call(0x800C4E00, {icon + kHeader, Memory::Read32(source), Memory::Read32(database),
                                                 Memory::Read16(index), 0, setting});
        g_iconModel = 0;
        if (error == 0) {
            call(0x801707F8, {icon, icon + kHeader, kSide, kSide, 5, 0, 0, 0});  // GXInitTexObj, RGB5A3
        } else {
            RT_LOGF("mii-racers", "no picture for a Mii: error %u\n", error);
            icon = 0;
        }
    }
    *ctx = saved;
    g_icons[key] = icon;
    return icon;
}

} // namespace

KeepSlots::KeepSlots() { ++g_keepSlots; }
KeepSlots::~KeepSlots() { --g_keepSlots; }

void OnNewScene() {
    g_faces.clear();
    g_icons.clear();
    g_iconWork = 0;
    BaseSkins::OnNewScene();
}

static void SlotNameOnPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t slot) {
    if (slot == 0 || Netplay::Active() || !GuestRamAt(control)) return;
    const CpuContext saved = *ctx;
    const uint32_t info = (saved.gpr[1] - 0x200) & ~0xFu;  // Text::Info
    for (uint32_t i = 0; i < 0xC4; i += 4) Memory::Write32(info + i, 0);
    Memory::Write32(info + 0x48, slot + kSlotMii);
    ctx->gpr[1] = info - 0x80;
    ctx->gpr[3] = control;
    ctx->gpr[4] = pane;
    ctx->gpr[5] = 0x251D;  // the message that is the Mii's name
    ctx->gpr[6] = info;
    InvokeIndirectCpu(0x8063DCBC, ctx);  // LayoutUIControl::SetTextBoxMessage
    *ctx = saved;
}

void NameOnPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t racer) {
    SlotNameOnPane(ctx, control, pane, MiiSlot(racer));
}

void OnInitRace(CpuContext* ctx, uint32_t racedata) {
    g_faces.clear();  // a new scene; the last one's heads are gone
    g_faceShares = 0;
    if (g_keepSlots > 0) return;
    TakeBack(racedata);
    if (!AnyWanted() || RuntimeProduct::IsRetroRewind() || Netplay::Active()) return;
    const uint32_t menu = racedata + kMenu;
    const uint32_t mode = Memory::Read32(menu + kGameMode);
    if (mode != 0 && mode != 1 && mode != 3) return;  // GP, VS, battle

    if (!g_pool.read || g_rescan.exchange(false)) ReadPool();
    std::mt19937 random(DealSeed());
    std::vector<StoreData> miis = g_pool.miis;
    const bool madeUp = miis.empty();
    if (madeUp)
        for (uint32_t i = 0; i < kMostFaces; ++i) miis.push_back(MakeUp(random, i));
    std::shuffle(miis.begin(), miis.end(), random);
    if (miis.size() > MaxFaces()) miis.resize(MaxFaces());

    uint32_t cpus = 0, given = 0, next = 0;
    std::set<uint32_t> used;
    for (uint32_t i = 0; i < PlayerSlots::kMaxPlayers; ++i) {
        const uint32_t slot = PlayerSlots::PlayerAddress(racedata, menu, i);
        if (Memory::Read32(slot + kType) != kCpu) continue;
        const uint32_t outfit = random() & 1;  // drawn for every CPU: a refused Mii changes nobody else
        if (!Wanted(cpus++)) continue;
        // Every Mii once before any comes twice; one the game refuses leaves the pool.
        while (!miis.empty()) {
            const uint32_t at = next % uint32_t(miis.size());
            if (GiveMii(ctx, slot, miis[at], outfit, g_given[i])) {
                used.insert(at);
                ++next;
                ++given;
                g_anyGiven = true;
                break;
            }
            RT_LOGF("mii-racers", "the game does not load the Mii \"%s\"\n", Name(miis[at]).c_str());
            miis.erase(miis.begin() + at);
            used.clear();
        }
    }
    RT_LOGF("mii-racers", "%u of %u CPUs race as Miis: %zu different%s\n", given, cpus,
            std::min<size_t>(given, miis.size()), madeUp ? ", made up (no Miis in the folder)" : "");
}

void BindSettings() {
    const auto shown = [] { return !RuntimeProduct::IsRetroRewind(); };
    SettingsMenu::Bind("local_vs.cpu_miis", {
        .get = [] { return Choice(); },
        .set = [](int to) {
            g_choice = to;
            g_rescan = true;
            RuntimeConfigFile::WriteSetting("local_vs", "cpu_miis", RuntimeConfigFile::FormatString(kKeys[size_t(to)]));
        },
        .high = int(kKeys.size()) - 1,
        .shown = shown,
        .note = [] {
            const int count = g_poolCount.load();
            if (count < 0) return std::string();
            if (count == 0) return std::string("No Miis found there: the computer racers get made-up ones.");
            return std::to_string(count) + " Miis read, " + std::to_string(g_poolSkipped.load()) + " skipped (the log says why).";
        }});
    SettingsMenu::Bind("local_vs.cpu_miis.read", {.set = [](int) { g_rescan = true; }, .shown = shown});
}

} // namespace MiiRacers

// MiiHeadsModel::__ct(this, kind, body, ?, racer, ...): a CPU Mii's head with one expression
// (kind 1, the online racers'), a quarter of the memory of the seven a local racer's has (kind 0).
extern "C" void MiiRacers_HeadCt_807dbe0c(CpuContext* ctx) {
    const uint32_t kind = ctx->gpr[4];
    const uint32_t racer = WideBytes::Enabled() && ctx->gpr[7] < WideBytes::kLimit ? ctx->gpr[7] : ctx->gpr[7] & 0xFF;
    const uint32_t slot = kind <= 1 ? MiiRacers::MiiSlot(racer) : 0;
    if (slot == 0) {
        MKW_GUEST_NEXT(807DBE0C)(ctx);
        return;
    }
    ctx->gpr[4] = 1;
    MiiRacers::g_building = slot + MiiRacers::kSlotMii;
    MKW_GUEST_NEXT(807DBE0C)(ctx);
    MiiRacers::g_building = 0;
}
REGISTER_NATIVE_WRAPPER_AS(0x807DBE0C, MiiRacers_HeadCt_807dbe0c, "MiiRacers_HeadCt_807dbe0c");

// Mii::CreateScnRfl(this, allocator, resolution, flags, shareFrom, ...): the scene object of a head.
// The second racer with the same Mii shares the first one's face.
extern "C" void MiiRacers_CreateScnRfl_8052663c(CpuContext* ctx) {
    const uint32_t mii = ctx->gpr[3];
    if (MiiRacers::g_building == 0 || mii != MiiRacers::g_building || ctx->gpr[7] != 0) {
        MKW_GUEST_NEXT(8052663C)(ctx);
        return;
    }
    const uint64_t key = MiiRacers::FaceKey(mii);
    const auto found = MiiRacers::g_faces.find(key);
    if (found != MiiRacers::g_faces.end()) {
        ctx->gpr[7] = found->second;
        ++MiiRacers::g_faceShares;
    }
    const uint32_t allocator = ctx->gpr[4];
    const uint32_t before = MiiRacers::LogMemory() ? MiiRacers::FreeBytes(allocator) : 0;
    MKW_GUEST_NEXT(8052663C)(ctx);
    if (MiiRacers::LogMemory()) {
        const uint32_t after = MiiRacers::FreeBytes(allocator);
        RT_LOGF("mii-racers", "head: %d bytes%s, %u left in heap 0x%08X, result 0x%08X\n", int(before - after),
                found != MiiRacers::g_faces.end() ? " (shares a face)" : "", after, Memory::Read32(allocator + 4), ctx->gpr[3]);
    }
    if (found == MiiRacers::g_faces.end() && MiiRacers::GuestRamAt(ctx->gpr[3])) MiiRacers::g_faces[key] = ctx->gpr[3];
}
REGISTER_NATIVE_WRAPPER_AS(0x8052663C, MiiRacers_CreateScnRfl_8052663c, "MiiRacers_CreateScnRfl_8052663c");

// The race's Mii names and icons come from SectionParams' group of the players' Miis (+0x188, 12
// entries by racer), which has none for our CPUs: names from the slot, and
// pictures of our own.
namespace {
uint32_t MiiRacers_GroupSlot(uint32_t group, uint32_t racer) {
    if (!MiiRacers::g_anyGiven || Netplay::Active()) return 0;
    const uint32_t manager = Memory::Read32(MKW_GADDR(809C1E38));
    const uint32_t params = MiiRacers::GuestRamAt(manager) ? Memory::Read32(manager + 0x98) : 0;
    if (params == 0 || group != params + 0x188) return 0;
    const uint32_t award = MiiRacers::AwardSlot(racer);
    return award != 0 ? award : MiiRacers::MiiSlot(racer);
}
} // namespace

// MiiGroup::GetMii(this, index)
extern "C" void MiiRacers_GetMii_805fa930(CpuContext* ctx) {
    // SectionParams::CopyMiisToRacedata fills the slots from the group: it gets the group's own.
    const bool toSlots = ctx->lr >= 0x805E39D8 && ctx->lr < 0x805E3B98;
    if (const uint32_t slot = toSlots ? 0 : MiiRacers_GroupSlot(ctx->gpr[3], ctx->gpr[4])) {
        ctx->gpr[3] = slot + MiiRacers::kSlotMii;
        return;
    }
    MKW_GUEST_NEXT(805FA930)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805FA930, MiiRacers_GetMii_805fa930, "MiiRacers_GetMii_805fa930");

// MiiGroup::GetMiiTexObj(this, index, size): 0 leaves the picture pane as it is.
extern "C" void MiiRacers_GetMiiTexObj_805fa964(CpuContext* ctx) {
    if (BaseSkins::g_showPicture != 0) {
        ctx->gpr[3] = BaseSkins::g_showPicture;
        return;
    }
    if (const uint32_t slot = MiiRacers_GroupSlot(ctx->gpr[3], ctx->gpr[4])) {
        ctx->gpr[3] = MiiRacers::Icon(ctx, slot + MiiRacers::kSlotMii);
        return;
    }
    MKW_GUEST_NEXT(805FA964)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805FA964, MiiRacers_GetMiiTexObj_805fa964, "MiiRacers_GetMiiTexObj_805fa964");

// RFLiAlloc32 (0x800BC3B0) and RFLiFree (0x800BC3D0): the Mii library's own heap is sized for what
// the game loads, so the model of a picture goes to our buffer.
extern "C" void MiiRacers_LibraryAlloc_800bc3b0(CpuContext* ctx) {
    if (MiiRacers::g_iconModel != 0 && ctx->gpr[3] <= 0x14000) {
        ctx->gpr[3] = MiiRacers::g_iconModel;
        MiiRacers::g_iconModel = 0;
        return;
    }
    MKW_GUEST_NEXT(800BC3B0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800BC3B0, MiiRacers_LibraryAlloc_800bc3b0, "MiiRacers_LibraryAlloc_800bc3b0");
extern "C" void MiiRacers_LibraryFree_800bc3d0(CpuContext* ctx) {
    if (MiiRacers::g_iconWork != 0 && ctx->gpr[3] == MiiRacers::g_iconWork) return;
    MKW_GUEST_NEXT(800BC3D0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800BC3D0, MiiRacers_LibraryFree_800bc3d0, "MiiRacers_LibraryFree_800bc3d0");

// AwardDemoResultItem::SetValues(item, index, teams, r6): the ceremony's ranking names a CPU by its
// character, which a Mii has not.
extern "C" void MiiRacers_AwardItem_805bbbd0(CpuContext* ctx) {
    const uint32_t item = ctx->gpr[3], index = ctx->gpr[4];
    MKW_GUEST_NEXT(805BBBD0)(ctx);
    MiiRacers::SlotNameOnPane(ctx, item, 0x80892C57, MiiRacers::AwardSlot(index));  // "mii_name"
}
REGISTER_NATIVE_WRAPPER_AS(0x805BBBD0, MiiRacers_AwardItem_805bbbd0, "MiiRacers_AwardItem_805bbbd0");
