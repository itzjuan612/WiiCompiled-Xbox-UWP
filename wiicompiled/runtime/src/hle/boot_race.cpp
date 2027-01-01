#include "boot_race.h"
#include "hle/base_skins.h"
#include "hle/chaos.h"
#include "hle/mixed_karts.h"
#include "hle/race_studio.h"
#include "hle/rivals.h"
#include "hle/tv_camera.h"
#include "hle/race_display.h"
#include "hle/netplay.h"

#include "abi_bridge.h"
#include "guest_abi/access_trace.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/guest_region.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "local_vs.h"
#include "memory.h"
#include "race_recorder.h"
#include "runtime_log.h"
#include <dolphin/pad.h> // R25_GAMEPAD_AUTOBIND

#include <algorithm>
#include <array>
#include <cstdlib>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

bool FarPairs_ParseArgument(std::string_view arg);  // far_pairs.cpp: --race-same-in-every-view

namespace ItemWaits { bool ParseArgument(std::string_view arg); }  // item_waits.cpp: --item-waits=
bool ItemSlots_ParseArgument(std::string_view arg);  // item_slots.cpp: --item-odds=
namespace {

constexpr std::string_view kOption = "--race";
constexpr uint32_t kLuigiCircuit = 0x08;
constexpr uint32_t kLastRaceCourse = 0x1F;

// Racedata (menu scenario, copied into the race scenario by Racedata::InitRace)
constexpr uint32_t kRaceScenarioOffset = 0x20;
constexpr uint32_t kMenuScenarioOffset = 0xC10;
constexpr uint32_t kAwardScenarioEnd = 0x1800 + 0xBF0;
constexpr uint32_t kPlayersOffset = 0x8;
constexpr uint32_t kPlayerSize = 0xF0;
constexpr uint32_t kPlayerKartOffset = 0x8;
constexpr uint32_t kPlayerCharacterOffset = 0xC;
constexpr uint32_t kPlayerTypeOffset = 0x10;
constexpr uint32_t kPlayerControllerChannelOffset = 0x6;
constexpr uint32_t kPlayerTeamOffset = 0xCC;         // 0 red, 1 blue
constexpr uint32_t kSettingsModeFlags = 0x28;       // bit 0x2: team mode
constexpr uint32_t kPlayerCount = 12;
constexpr uint32_t kSettingsOffset = 0xB48;

constexpr uint32_t kSectionPadOffset = 0x34;
constexpr uint32_t kFirstGcnControllerId = 0x124;
constexpr uint32_t kSectionP1Vs = 0x20;
constexpr uint32_t kSectionP1TeamVs = 0x24;  // --race-teams: the Team VS flow and its team results

enum : uint32_t { kPlayerRealLocal = 0, kPlayerCpu = 1, kPlayerNone = 5 };
enum : uint32_t { kGameModeVs = 1, kCc150 = 2, kCpuHard = 2, kItemsBalanced = 0 };

struct Racer {
    uint32_t character;
    uint32_t kart;
};

// Standard kart matching each character's weight class.
constexpr std::array<Racer, 12> kRacers{{
    {0x00, 0x01}, // Mario
    {0x07, 0x01}, // Luigi
    {0x10, 0x01}, // Peach
    {0x0A, 0x01}, // Yoshi
    {0x0F, 0x01}, // Daisy
    {0x08, 0x00}, // Toad
    {0x06, 0x00}, // Baby Mario
    {0x0E, 0x00}, // Koopa Troopa
    {0x03, 0x02}, // Bowser
    {0x09, 0x02}, // Donkey Kong
    {0x0B, 0x02}, // Wario
    {0x16, 0x02}, // Funky Kong
}};

// MKW100 R24: opt-in visual roster variety. OFF by default to preserve
// the official fixed-seed 12/24/100 oracle baselines exactly.
// Character weight IDs and vehicle IDs taken from Pulsar GameSource's
// MarioKartWii/System/Identifiers.hpp and UI/Page/Menu/KartSelect.hpp.
// Avoid Mii/alternate costume IDs in this first test.
struct DiverseRacer {
    uint32_t character;
    uint32_t weight; // 0 = small, 1 = medium, 2 = large
};
constexpr std::array<DiverseRacer, 24> kDiverseCharacters{{
    {0x00, 1}, {0x01, 0}, {0x02, 2}, // Mario, Baby Peach, Waluigi
    {0x07, 1}, {0x04, 0}, {0x03, 2}, // Luigi, Baby Daisy, Bowser
    {0x0A, 1}, {0x05, 0}, {0x09, 2}, // Yoshi, Dry Bones, Donkey Kong
    {0x0F, 1}, {0x06, 0}, {0x0B, 2}, // Daisy, Baby Mario, Wario
    {0x10, 1}, {0x08, 0}, {0x13, 2}, // Peach, Toad, King Boo
    {0x11, 1}, {0x0C, 0}, {0x15, 2}, // Birdo, Baby Luigi, Dry Bowser
    {0x12, 1}, {0x0D, 0}, {0x16, 2}, // Diddy Kong, Toadette, Funky Kong
    {0x14, 1}, {0x0E, 0}, {0x17, 2}, // Bowser Jr, Koopa, Rosalina
}};
// Each column is a legitimate vehicle for that weight class; karts + bikes.
constexpr std::array<std::array<uint32_t, 12>, 3> kDiverseVehicles{{
    {{0x00, 0x03, 0x06, 0x09, 0x0C, 0x0F, 0x12, 0x15, 0x18, 0x1B, 0x1E, 0x21}},
    {{0x01, 0x04, 0x07, 0x0A, 0x0D, 0x10, 0x13, 0x16, 0x19, 0x1C, 0x1F, 0x22}},
    {{0x02, 0x05, 0x08, 0x0B, 0x0E, 0x11, 0x14, 0x17, 0x1A, 0x1D, 0x20, 0x23}},
}};
bool g_diverseRoster = false;
// --race-roster=varied: the diverse roster without the characters the --race-player racers drive
// (netplay rooms: the humans' picks), so the CPUs all differ from them and, up to 24, from each other.
bool g_variedRoster = false;
// --race-player=N:CHAR:VEHICLE (repeatable): racer N drives this character and vehicle (game ids,
// e.g. 0:0x16:0x17 is Funky Kong on the Flame Runner). Netplay clients all get the host's, and each
// human's own choice for its racer (BootRace::SetRacer).
std::vector<std::optional<Racer>> g_racerOverrides(PlayerSlots::kMaxPlayers);
Racer SelectDiverseRacer(uint32_t index) {
    const auto& racer = kDiverseCharacters[index % kDiverseCharacters.size()];
    // Advances the kart/bike every three racers; repeated characters in a
    // 100-racer field also change vehicle on later 24-racer cycles.
    return Racer{racer.character, kDiverseVehicles[racer.weight][(index / 3u) % 12u]};
}

std::optional<uint32_t> g_course;
// Set when ArgumentParser::parse picked the race section, for Pulsar's boot hook below.
bool g_raceSectionPicked = false;
bool g_startedInRace = false;  // for the whole run: the title screen and the licence page were skipped
bool g_raceAfterNotice = false;  // the game shows a page about the save file first (BootRace::AfterNotice)
uint32_t g_players = kPlayerCount;
bool g_cpuDriven = false;
bool g_teams = false;  // --race-teams: the game's own red/blue team mode
std::optional<uint32_t> g_itemChoice; // --race-items: the rules page's item choice
bool g_mirror = false; // --race-mirror: the Mirror flag, a 200cc race with cc200.cpp's toggle on
// --race-battle[=coin]: a balloon (or coin) battle on Block Plaza (or the --race=0x20..0x29 arena);
// battles are always red / blue teams.
bool g_battle = false;
uint32_t g_battleType = 0;  // 0 balloon, 1 coin
bool g_coinHeld = false;    // Coin Runners was asked for with more than its 12 racers, and the player has not been told yet
constexpr uint32_t kSectionP1Battle = 0x28;
// --race-gp: a Grand Prix race (gameMode 0, the 1P GP section) on the given course.
bool g_gp = false;
constexpr uint32_t kSectionP1Gp = 0x1E;
constexpr uint32_t kGameModeGp = 0;
constexpr uint32_t kBlockPlaza = 0x21;
constexpr uint32_t kLastArena = 0x29;
constexpr uint32_t kGameModeBattle = 3;
bool g_autoDriven = false;
bool g_studio = false;      // --race-studio
uint32_t g_startPlace = 0;  // --race-start
uint32_t g_raceNumber = 0;  // --race-number
// --race-locals=N: players 1..N are local (split screen), the rest CPUs. The game's own sections go to 4
// players (P1VS + 0..3); MKWii 8P Splitscreen races 5-8 locals in the 4-player section on 6 or 8 screens.
uint32_t g_locals = 1;
constexpr uint32_t kMaxLocals = 8;
uint32_t RaceSection() {
    // A netplay watcher's race runs in the game's own live view (sections 0x6A VS, 0x6E battle:
    // GlobeSearch::PrepareLiveView's), with its own simulation (docs/mkw100/netplay.md, "Watching a
    // race"). MKW100_NETPLAY_WATCH_SECTION=N: section N instead (0: the race's usual section).
    static const int watchSection = [] {
        const char* value = std::getenv("MKW100_NETPLAY_WATCH_SECTION");
        return value ? int(std::strtoul(value, nullptr, 0)) : -1;
    }();
    if (watchSection != 0 && Netplay::Watching()) return watchSection > 0 ? uint32_t(watchSection) : g_battle ? 0x6Eu : 0x6Au;
    // DIAG MKW100_TEST_RACE_SECTION=N: an offline test race runs in section N (0x6A: a watcher's live
    // view; with MKW100_TEST_LIVE_CAMERAS=1 for its cameras).
    static const uint32_t testSection = [] {
        const char* value = std::getenv("MKW100_TEST_RACE_SECTION");
        return value ? uint32_t(std::strtoul(value, nullptr, 0)) : 0u;
    }();
    if (testSection != 0 && !Netplay::Active()) return testSection;
    // Netplay's own view: one screen, whatever the number of humans (see InitScreens below).
    const uint32_t extra = Netplay::OwnView() ? 0 : std::min<uint32_t>(g_locals, 4) - 1;
    return g_battle ? kSectionP1Battle + extra : g_gp ? kSectionP1Gp : g_teams ? kSectionP1TeamVs + extra : kSectionP1Vs + extra;
}
bool g_lockstep = false;
bool g_heapCheck = false;
std::optional<uint32_t> g_bootMenuLicense;  // --boot-menu[=LICENSE]

constexpr std::string_view kPlayersOption = "--race-players=";

uint32_t ParsePlayers(std::string_view text) {
    uint32_t players = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), players);
    // The pack (and so its own limit, LocalVs::MaxRacers) is not known yet while the arguments are
    // read; SetUpMenuScenario applies it.
    const uint32_t most = PlayerSlots::kMaxPlayers;
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || players < 1 || players > most) {
        throw std::invalid_argument("--race-players expects 1 to " + std::to_string(most));
    }
    return players;
}

uint32_t ParseCourse(std::string_view text) {
    int base = 10;
    if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
        base = 16;
    }
    uint32_t course = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), course, base);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || course > kLastArena) {
        throw std::invalid_argument("--race expects a course id from 0 to 0x1F, or an arena 0x20 to 0x29 with --race-battle");
    }
    return course;
}

void SetUpMenuScenario(uint32_t course) {
    if (g_battle && course <= kLastRaceCourse) course = kBlockPlaza;  // --race-cpu may have picked Luigi Circuit
    const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
    if (racedata == 0) {
        throw std::runtime_error("--race: Racedata does not exist yet at SectionMgr::Init");
    }
    const uint32_t scenario = racedata + kMenuScenarioOffset;
    if (std::exchange(g_coinHeld, false)) LocalVs::NoteCoinRacers();
    const uint32_t most = static_cast<uint32_t>(LocalVs::MaxRacers());
    if (g_players > most) {
        throw std::invalid_argument("--race-players: this build goes to " + std::to_string(most) + " racers");
    }
    if (g_locals > g_players || (g_locals > 1 && g_gp)) {
        throw std::invalid_argument("--race-locals: at most --race-players, and not with --race-gp (1P only)");
    }
    // Netplay: the real local racer is Netplay::LocalRacer (racer 0); every other human is a CPU-type
    // racer fed by netplay.
    const bool netplayOwn = Netplay::Active() && g_locals == 1;
    const uint32_t localRacer = netplayOwn ? Netplay::LocalRacer() : 0;
    // Players 12+ live in the overflow slots (guest_abi/player_slots.h); the roster repeats.
    std::vector<DiverseRacer> varied;
    if (g_variedRoster) {
        for (const DiverseRacer& candidate : kDiverseCharacters) {
            bool taken = false;
            for (const auto& override : g_racerOverrides) taken = taken || (override && override->character == candidate.character);
            if (!taken) varied.push_back(candidate);
        }
        if (varied.empty()) varied.assign(kDiverseCharacters.begin(), kDiverseCharacters.end());
    }
    uint32_t cpu = 0;  // the varied roster's CPUs so far
    std::vector<Rivals::Pick> rivals;  // --race-rivals
    if (!Netplay::Active() && g_players > g_locals) {
        std::vector<uint32_t> humans;
        for (uint32_t i = 0; i < g_locals; ++i) humans.push_back(i < g_racerOverrides.size() && g_racerOverrides[i] ? g_racerOverrides[i]->character : 0xFF);
        rivals = Rivals::DealForStartedRace(g_players - g_locals, humans);
    }
    for (uint32_t i = 0; i < std::max(g_players, kPlayerCount); ++i) {
        const uint32_t player = PlayerSlots::PlayerAddress(racedata, scenario, i);
        Racer racer = g_diverseRoster ? SelectDiverseRacer(i) : kRacers[i % kRacers.size()];
        if (g_variedRoster && !(i < g_racerOverrides.size() && g_racerOverrides[i])) {
            // Every character once, then again with the next kart or bike of its weight class.
            const DiverseRacer& pick = varied[cpu % varied.size()];
            racer = Racer{pick.character, kDiverseVehicles[pick.weight][(cpu * 5u + cpu / varied.size()) % 12u]};
            ++cpu;
        }
        if (i >= g_locals && i - g_locals < rivals.size()) racer = Racer{rivals[i - g_locals].character, rivals[i - g_locals].vehicle};
        if (i >= g_locals && !Netplay::Active()) {  // --race-skins=cx:all
            if (const auto look = BaseSkins::EveryoneLook(i - g_locals, g_players, g_locals)) racer = Racer{look->character, look->vehicle};
        }
        if (i < g_racerOverrides.size() && g_racerOverrides[i]) racer = *g_racerOverrides[i];
        Memory::Write32(player + kPlayerKartOffset, racer.kart);
        Memory::Write32(player + kPlayerCharacterOffset, racer.character);
        Memory::Write32(player + kPlayerTypeOffset,
                        i >= g_players                ? kPlayerNone
                        : netplayOwn                  ? (i == localRacer ? kPlayerRealLocal : kPlayerCpu)
                        : i < g_locals                ? kPlayerRealLocal
                                                      : kPlayerCpu);
        // 2: no team, as the game's menu stores it outside team modes (0 made everyone red).
        Memory::Write32(player + kPlayerTeamOffset, g_teams || g_battle ? i % 2 : 2);
    }
    const uint32_t settings = scenario + kSettingsOffset;
    Memory::Write32(settings + 0x00, course);
    Memory::Write32(settings + 0x04, g_battle ? 0 : kCc150);  // battle sets 50cc, which battle code ignores
    Memory::Write32(settings + 0x08, g_battle ? kGameModeBattle : g_gp ? kGameModeGp : kGameModeVs);
    Memory::Write32(settings + 0x0C, 0);
    Memory::Write32(settings + 0x10, g_battleType);
    Memory::Write32(settings + 0x14, kCpuHard);
    Memory::Write32(settings + 0x18, kItemsBalanced);
    Memory::Write8(settings + 0x24, 0);
    Memory::Write8(settings + 0x25, 3);
    Memory::Write32(settings + kSettingsModeFlags, (g_teams || g_battle ? 2 : 0) | (g_mirror ? 1 : 0));
}

// --race-players and --race-battle=coin come in any order.
void HoldCoinRacers() {
    if (!g_battle || g_battleType != 1 || g_players <= LocalVs::kCoinRacers) return;
    RT_LOGF("boot-race", "Coin Runners: %u racers instead of %u\n", LocalVs::kCoinRacers, g_players);
    g_players = LocalVs::kCoinRacers;
    g_coinHeld = true;
}

} // namespace

namespace BootRace {

bool ParseArgument(std::string_view arg) {
    if (arg == "--race-roster=diverse") {
        g_diverseRoster = true;
        return true;
    }
    if (arg == "--race-roster=standard") {
        g_diverseRoster = false;
        g_variedRoster = false;
        return true;
    }
    if (arg == "--race-roster=varied") {
        g_variedRoster = true;
        return true;
    }
    if (arg.starts_with(kPlayersOption)) {
        g_players = ParsePlayers(arg.substr(kPlayersOption.size()));
        HoldCoinRacers();
        if (LocalVs::NeedsWideBytes(uint32_t(g_players))) WideBytes::Enable(true);  // guest_abi/wide_bytes.h
        return true;
    }
    if (arg.starts_with("--race-laps=")) {
        const std::string_view text = arg.substr(sizeof("--race-laps=") - 1);
        int laps = 0;
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), laps);
        if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || laps < 1 || laps > 99) {
            throw std::invalid_argument("--race-laps expects 1 to 99");
        }
        LocalVs::SetBootLaps(laps);
        return true;
    }
    if (arg == "--race-studio") {
        g_studio = true;
        return true;
    }
    if (arg.starts_with("--race-start=")) {
        const std::string_view text = arg.substr(sizeof("--race-start=") - 1);
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), g_startPlace);
        if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || g_startPlace < 1 || g_startPlace > PlayerSlots::kMaxPlayers) {
            throw std::invalid_argument("--race-start expects a place from 1 to " + std::to_string(PlayerSlots::kMaxPlayers));
        }
        return true;
    }
    if (constexpr std::string_view kNumber = "--race-number="; arg.starts_with(kNumber)) {
        const std::string_view text = arg.substr(kNumber.size());
        if (text == "random") {
            g_raceNumber = 1 + std::random_device{}() % 999999;
        } else {
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), g_raceNumber);
            if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || g_raceNumber < 1 || g_raceNumber > 999999) {
                throw std::invalid_argument("--race-number expects random or a number from 1 to 999999");
            }
        }
        return true;
    }
    if (MixedKarts::ParseArgument(arg) || Chaos::ParseArgument(arg) || RaceStudio::ParseArgument(arg) || TvCamera::ParseArgument(arg) || RaceDisplay::ParseArgument(arg) || FarPairs_ParseArgument(arg) || BaseSkins::ParseArgument(arg) || Rivals::ParseArgument(arg)) return true;
    if (LocalVs::ParseEndAfterFirst(arg) || ItemSlots_ParseArgument(arg) || ItemWaits::ParseArgument(arg)) return true;
    if (constexpr std::string_view kItems = "--race-items="; arg.starts_with(kItems)) {
        constexpr std::array<std::string_view, 4> kChoices{{"recommended", "frantic", "basic", "none"}};
        const auto choice = std::find(kChoices.begin(), kChoices.end(), arg.substr(kItems.size()));
        if (choice == kChoices.end()) throw std::invalid_argument("--race-items expects recommended, frantic, basic or none");
        g_itemChoice = uint32_t(choice - kChoices.begin());
        return true;
    }
    if (arg == "--race-careful-cpus") {
        LocalVs::CarefulCpusThisRun();
        return true;
    }
    if (arg == "--race-results=scroll") {
        LocalVs::ScrollResultsThisRun();
        return true;
    }
    if (arg == "--race-record") {
        RaceRecorder::RecordThisRun();
        return true;
    }
    if (arg == "--lockstep") {
        g_lockstep = true;
        return true;
    }
    if (arg == "--race-impossible") {
        LocalVs::SetCpuTier(2);
        return true;
    }
    if (arg == "--race-very-hard") {
        LocalVs::SetCpuTier(1);
        return true;
    }
    if (arg == "--race-mirror") {
        g_mirror = true;
        return true;
    }
    if (arg == "--race-battle" || arg == "--race-battle=coin") {
        g_battle = true;
        g_battleType = arg.ends_with("coin") ? 1 : 0;
        if (!g_course) g_course = kBlockPlaza;
        HoldCoinRacers();
        return true;
    }
    if (arg == "--race-gp") {
        g_gp = true;
        return true;
    }
    if (arg.starts_with("--race-locals=")) {
        const std::string_view text = arg.substr(sizeof("--race-locals=") - 1);
        uint32_t locals = 0;
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), locals);
        if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || locals < 1 || locals > kMaxLocals) {
            throw std::invalid_argument("--race-locals expects 1 to 8");
        }
        g_locals = locals;
        return true;
    }
    if (arg == "--race-teams") {
        g_teams = true;
        return true;
    }
    if (arg == "--heap-check") {
        g_heapCheck = true;
        return true;
    }
    if (arg == "--boot-menu" || arg.starts_with("--boot-menu=")) {
        uint32_t license = 0;
        if (arg.size() > sizeof("--boot-menu") - 1) {
            const std::string_view text = arg.substr(sizeof("--boot-menu=") - 1);
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), license);
            if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || license > 3) {
                throw std::invalid_argument("--boot-menu expects a license from 0 to 3");
            }
        }
        g_bootMenuLicense = license;
        return true;
    }
    if (arg.starts_with("--race-player=")) {
        // N:CHAR:VEHICLE, each decimal or 0x hex.
        std::string_view rest = arg.substr(sizeof("--race-player=") - 1);
        uint32_t values[3]{};
        for (uint32_t k = 0; k < 3; ++k) {
            const size_t colon = rest.find(':');
            std::string_view field = rest.substr(0, colon);
            int base = 10;
            if (field.starts_with("0x") || field.starts_with("0X")) {
                field.remove_prefix(2);
                base = 16;
            }
            const auto [end, ec] = std::from_chars(field.data(), field.data() + field.size(), values[k], base);
            if (field.empty() || ec != std::errc{} || end != field.data() + field.size() || (k < 2) == (colon == std::string_view::npos)) {
                throw std::invalid_argument("--race-player expects N:CHARACTER:VEHICLE, e.g. 0:0x16:0x17");
            }
            rest = colon == std::string_view::npos ? std::string_view{} : rest.substr(colon + 1);
        }
        if (values[0] >= PlayerSlots::kMaxPlayers || values[1] > 0x2F || values[2] > 0x23) {
            throw std::invalid_argument("--race-player: racer 0-" + std::to_string(PlayerSlots::kMaxPlayers - 1) + ", character 0-0x2F, vehicle 0-0x23");
        }
        g_racerOverrides[values[0]] = Racer{values[1], values[2]};
        MixedKarts::Use(int(values[1]), int(values[2]));
        return true;
    }
    if (arg == "--race-auto") {
        g_autoDriven = true;
        if (!g_course) {
            g_course = kLuigiCircuit;
        }
        return true;
    }
    if (arg == "--race-cpu") {
        g_cpuDriven = true;
        if (!g_course) {
            g_course = kLuigiCircuit;
        }
        return true;
    }
    if (!arg.starts_with(kOption)) {
        return false;
    }
    const std::string_view rest = arg.substr(kOption.size());
    if (rest.empty()) {
        g_course = kLuigiCircuit;
    } else if (rest.front() == '=') {
        g_course = ParseCourse(rest.substr(1));
    } else {
        return false;
    }
    return true;
}

bool StartedInRace() { return g_startedInRace; }
bool Requested() {
    return g_course.has_value();
}

uint32_t Players() { return Requested() ? g_players : 0; }

bool BootMenu() {
    return g_bootMenuLicense.has_value();
}

std::vector<std::string> SetupArguments() {
    std::vector<std::string> args;
    char text[48];
    std::snprintf(text, sizeof(text), "--race=0x%02X", unsigned(g_course.value_or(kLuigiCircuit)));
    args.emplace_back(text);
    args.push_back("--race-players=" + std::to_string(g_players));
    if (g_diverseRoster) args.emplace_back("--race-roster=diverse");
    if (g_variedRoster) args.emplace_back("--race-roster=varied");
    if (g_mirror) args.emplace_back("--race-mirror");
    if (g_teams) args.emplace_back("--race-teams");
    if (g_gp) args.emplace_back("--race-gp");
    if (g_battle) args.emplace_back(g_battleType ? "--race-battle=coin" : "--race-battle");
    if (LocalVs::BootLaps()) args.push_back("--race-laps=" + std::to_string(LocalVs::BootLaps()));
    if (LocalVs::BootCpuTier() == 1) args.emplace_back("--race-very-hard");
    if (LocalVs::BootCpuTier() == 2) args.emplace_back("--race-impossible");
    for (uint32_t racer = 0; racer < g_racerOverrides.size(); ++racer) {
        if (!g_racerOverrides[racer]) continue;
        std::snprintf(text, sizeof(text), "--race-player=%u:0x%02X:0x%02X", racer, unsigned(g_racerOverrides[racer]->character),
                      unsigned(g_racerOverrides[racer]->kart));
        args.emplace_back(text);
    }
    return args;
}

void ResetSetup() {
    g_players = kPlayerCount;
    std::fill(g_racerOverrides.begin(), g_racerOverrides.end(), std::nullopt);
    g_diverseRoster = false;
    g_variedRoster = false;
    g_mirror = false;
    g_teams = false;
    g_gp = false;
    g_battle = false;
    g_battleType = 0;
    g_coinHeld = false;
    LocalVs::ResetBootOptions();
}

void SetRacer(uint32_t racer, uint32_t character, uint32_t vehicle) {
    if (racer < g_racerOverrides.size()) g_racerOverrides[racer] = Racer{character, vehicle};
}

std::optional<std::pair<uint32_t, uint32_t>> RacerFor(uint32_t racer) {
    if (racer >= g_racerOverrides.size() || !g_racerOverrides[racer]) return std::nullopt;
    return std::make_pair(g_racerOverrides[racer]->character, g_racerOverrides[racer]->kart);
}

bool CpuDriven() {
    return g_cpuDriven;
}

bool AutoDriven() {
    return g_autoDriven && !g_cpuDriven;
}

bool Scripted() {
    // Netplay clients run the same instrumented paths (race oracle, test options) whether a human
    // or the scripted driver plays, so every client takes the same branches.
    return ((g_cpuDriven || g_autoDriven) && !g_studio) || Netplay::Active();
}

bool Studio() { return g_studio; }

uint32_t StartPlace() { return g_startPlace; }
uint32_t RaceNumber() { return g_raceNumber; }
uint32_t RaceNumberMix() { return Netplay::Active() ? 0 : g_raceNumber * 0x9E3779B9u; }

bool Lockstep() {
    return g_lockstep;
}

bool HeapCheck() {
    return g_heapCheck;
}

uint32_t Section() {
    return RaceSection();
}

// No controller expected for player 1 (a headless --boot-menu game; a player always has one): the
// GameCube pad on port 1, as the boot race binds it, or the race waits for one at its start. Done at
// the menu race's start, again at InitScreens, and at the race's controller check: something on the
// way into the race can clear it (joiner-a: a real gamepad plugged into the PC), and the bot's race
// then waited on "connect a controller" while everyone else waited on the bot.
static bool BindMenuRacePad(CpuContext* ctx, const char* where) {
    const uint32_t sectionMgr = Memory::Read32(MKW_GADDR(809C1E38));
    if (sectionMgr == 0 || Memory::Read32(sectionMgr + kSectionPadOffset + 4) != 0) return false;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = sectionMgr + kSectionPadOffset;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = kFirstGcnControllerId;
    MKW_GUEST_FUNC(8061B490)(ctx);
    ctx->gpr[3] = sectionMgr + kSectionPadOffset;
    MKW_GUEST_FUNC(8061B5A4)(ctx);
    *ctx = saved;
    static uint32_t logged = 0;
    if (++logged <= 20) {
        RT_LOGF("boot-race", "netplay: no controller for player 1 (%s); GameCube pad on port 1 (id 0x%X)\n", where,
                Memory::Read32(sectionMgr + kSectionPadOffset + 4));
    }
    return true;
}

static int g_seriesRace = -1;

void SetSeriesRace(int index) {
    g_seriesRace = index;
}

// Player fields of the menu scenario the results pages score with (local_vs.cpp: UpdatePoints,
// AdvanceRace): the total before this race (+0xD8, u16), the total after it (+0xDA, u16); the race
// number of the series at scenario +0xB6C.
// The series' totals and last places after each race, kept here: between the room's races the stock
// vote pages write their own online room's points into the same fields (play-test ww-play-d: totals
// went 0 -> 18 -> 11), so AdvanceRace's +0xDA -> +0xD8 would carry those on.
std::vector<uint16_t> g_seriesTotals;
std::vector<uint8_t> g_seriesPlaces;

// The series so far into the menu scenario: each racer's previous score (+0xD8) and total (+0xDA),
// the start position from the last race (+0xE1), and the race number (+0xB6C).
// The last place goes into +0xE2 too: RaceConfig::Scenario::initRace (player_slots.cpp, past 12)
// copies +0xE2 over +0xE1 as the race starts. A friend room newcomer who only watched the last race
// had none there (play-test 18.12.2026, watch100-a): every start rank 0, which Raceinfo's ctor
// indexes its position table with (one entry before it: the heap's corruption in the play-test),
// then "racer 0 has rank 0 of 100".
static void WriteSeriesPoints(uint32_t racedata) {
    const uint32_t scenario = racedata + kMenuScenarioOffset;
    for (uint32_t i = 0; i < std::max(g_players, kPlayerCount); ++i) {
        const uint32_t player = PlayerSlots::PlayerAddress(racedata, scenario, i);
        const uint16_t total = g_seriesRace > 0 && i < g_seriesTotals.size() ? g_seriesTotals[i] : 0;
        Memory::Write16(player + 0xD8, total);
        Memory::Write16(player + 0xDA, total);
        if (g_seriesRace > 0 && i < g_seriesPlaces.size() && g_seriesPlaces[i] != 0) {
            Memory::Write8(player + 0xE1, g_seriesPlaces[i]);
            Memory::Write8(player + 0xE2, g_seriesPlaces[i]);
        }
    }
    Memory::Write8(scenario + 0xB6C, uint8_t(g_seriesRace));
}

static void SetUpSeriesRace(CpuContext*) {
    if (g_seriesRace < 0) return;
    const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
    if (racedata == 0) return;
    const uint32_t scenario = racedata + kMenuScenarioOffset;
    if (g_seriesRace == 0) {
        g_seriesTotals.clear();
        g_seriesPlaces.clear();
    }
    WriteSeriesPoints(racedata);
    {  // the grid each game sets up (start positions +0xE1): a newcomer's must match the racers'
        const uint32_t count = std::max(g_players, kPlayerCount);
        uint32_t unset = 0, hash = 2166136261u;
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t place = Memory::Read8(PlayerSlots::PlayerAddress(racedata, scenario, i) + 0xE1);
            unset += place == 0 || place > count ? 1 : 0;
            hash = (hash ^ place) * 16777619u;
        }
        RT_LOGF("boot-race", "netplay series: start places racer 0 %u, racer 1 %u, racer 2 %u; %u of %u out of range; grid hash %08X\n",
                Memory::Read8(PlayerSlots::PlayerAddress(racedata, scenario, 0) + 0xE1),
                Memory::Read8(PlayerSlots::PlayerAddress(racedata, scenario, 1) + 0xE1),
                Memory::Read8(PlayerSlots::PlayerAddress(racedata, scenario, 2) + 0xE1), unset, count, hash);
    }
    RT_LOGF("boot-race", "netplay series: race %d (race number %u), points so far: racer 0 %u, racer 1 %u, racer 2 %u\n",
            g_seriesRace + 1, Memory::Read8(scenario + 0xB6C),
            Memory::Read16(PlayerSlots::PlayerAddress(racedata, scenario, 0) + 0xD8),
            Memory::Read16(PlayerSlots::PlayerAddress(racedata, scenario, 1) + 0xD8),
            Memory::Read16(PlayerSlots::PlayerAddress(racedata, scenario, 2) + 0xD8));
}

bool StartMenuRace(CpuContext* ctx) {
    const uint32_t sectionMgr = Memory::Read32(MKW_GADDR(809C1E38));
    if (!g_course || sectionMgr == 0) return false;
    SetUpMenuScenario(*g_course);
    SetUpSeriesRace(ctx);
    // A friend room's battle: its rounds are the room's GP, not the menus' battle set, which ends once
    // a team's wins (menu global context, SectionMgr +0x98: +0x68 red, +0x6C blue) reach +0x64
    // (f7-balloon2: 2, so round 2's results left for section 0x38). The wins asked for are the GP's
    // rounds, so no set ends before the GP does; a new GP starts with none.
    if (g_battle && g_seriesRace >= 0 && Netplay::WfcRoom()) {
        const uint32_t global = Memory::Read32(sectionMgr + 0x98);
        if (global != 0) {
            Memory::Write32(global + 0x64, Netplay::GpRaces());
            if (g_seriesRace == 0) {
                Memory::Write32(global + 0x68, 0);
                Memory::Write32(global + 0x6C, 0);
            }
            RT_LOGF("boot-race", "netplay battle: round %d of %u (team wins red %u, blue %u)\n", g_seriesRace + 1,
                    Netplay::GpRaces(), Memory::Read32(global + 0x68), Memory::Read32(global + 0x6C));
        }
    }
    const uint32_t section = RaceSection();
    const CpuContext saved = *ctx;
    BindMenuRacePad(ctx, "race start");
    // SectionMgr::SetNextSection(this, id, animDirection), then RequestSceneChange(this, delay, fade
    // colour), as a menu page leaves for the race (Pulsar's MiscNetwork.cpp does the same).
    ctx->gpr[3] = sectionMgr;
    ctx->gpr[4] = section;
    ctx->gpr[5] = 0;
    MKW_GUEST_NEXT(80635A3C)(ctx);
    // SetNextSection keeps a pending section of higher priority; this race goes first.
    if (Memory::Read32(sectionMgr + 0xC) != section) {
        RT_LOGF("boot-race", "netplay: next section was 0x%02X, set to 0x%02X\n", Memory::Read32(sectionMgr + 0xC), section);
        Memory::Write32(sectionMgr + 0xC, section);
    }
    ctx->gpr[3] = sectionMgr;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = 0xFF;
    MKW_GUEST_NEXT(80635AC8)(ctx);
    *ctx = saved;
    RT_LOGF("boot-race", "netplay race from the menu: section 0x%02X, course 0x%02X, %u racers\n", section, *g_course, g_players);
    return true;
}

void EndMenuRace() {
    // A series race's results are in the menu scenario now (LocalVs's UpdatePoints): keep them.
    const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
    if (g_seriesRace >= 0 && g_course && racedata != 0) {
        const uint32_t scenario = racedata + kMenuScenarioOffset;
        const uint32_t count = std::max(g_players, kPlayerCount);
        g_seriesTotals.assign(count, 0);
        g_seriesPlaces.assign(count, 0);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t player = PlayerSlots::PlayerAddress(racedata, scenario, i);
            g_seriesTotals[i] = Memory::Read16(player + 0xDA);
            g_seriesPlaces[i] = Memory::Read8(player + 0xE2);
        }
        RT_LOGF("boot-race", "netplay series: after race %d, totals racer 0 %u, racer 1 %u, racer 2 %u\n", g_seriesRace + 1,
                g_seriesTotals[0], g_seriesTotals[1], g_seriesTotals[2]);
    }
    g_course.reset();
}

std::vector<uint8_t> SeriesBytes() {
    std::vector<uint8_t> bytes;
    bytes.reserve(g_seriesTotals.size() * 3);
    for (size_t i = 0; i < g_seriesTotals.size(); ++i) {
        bytes.push_back(uint8_t(g_seriesTotals[i]));
        bytes.push_back(uint8_t(g_seriesTotals[i] >> 8));
        bytes.push_back(i < g_seriesPlaces.size() ? g_seriesPlaces[i] : 0);
    }
    return bytes;
}

void SetSeriesState(const uint8_t* data, size_t size) {
    const size_t count = size / 3;
    g_seriesTotals.assign(count, 0);
    g_seriesPlaces.assign(count, 0);
    for (size_t i = 0; i < count; ++i) {
        g_seriesTotals[i] = uint16_t(data[i * 3] | data[i * 3 + 1] << 8);
        g_seriesPlaces[i] = data[i * 3 + 2];
    }
    RT_LOGF("boot-race", "netplay series: the host's points so far for %u racers (racer 0 %u, racer 1 %u)\n", unsigned(count),
            count > 0 ? g_seriesTotals[0] : 0u, count > 1 ? g_seriesTotals[1] : 0u);
}

void ReapplyMenuRace() {
    if (!g_course || !Netplay::WfcRoom() || !Netplay::MenuRace()) return;
    const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
    if (racedata == 0) return;
    const uint32_t settings = racedata + kMenuScenarioOffset + kSettingsOffset;
    const uint32_t mode = Memory::Read32(settings + 0x08);
    SetUpMenuScenario(*g_course);
    if (g_seriesRace >= 0) WriteSeriesPoints(racedata);
    if (mode != Memory::Read32(settings + 0x08)) {
        RT_LOGF("boot-race", "netplay: the menus had changed the race (game mode %u); set up again\n", mode);
    }
}

} // namespace BootRace

// ArgumentParser::parse, picks the boot section in SectionMgr::Init.
// Netplay and --race-auto with --race-locals: players 2-4 get GameCube pads on ports 2-4, like
// player 1 on port 1. A controller id is 0x?24: GameCube (0x20 | 0x04) on channel ? - 1. SectionPad
// keeps one 16-byte slot per player (SectionPad::SetID 0x8061B490 writes slot*16 + 4).
// 0x8061B5A4 then binds every slot, from the SectionPad it is called on: InputManager holder i gets
// slot i's controller. So it must be called on the SectionPad itself, once all ids are set: called on
// slot 1's address it bound holder 0 (player 1) to port 2, and player 1 drove with player 2's input.
// Without the ids those players have no controller and their inputs never reach a kart.
static bool ExtraLocalPadsWanted() {
    return g_locals > 1 && (g_autoDriven || Netplay::Active());
}

static void BindExtraLocalPads(CpuContext* ctx, uint32_t sectionMgr) {
    if (!ExtraLocalPadsWanted()) return;
    const uint32_t sectionPad = sectionMgr + kSectionPadOffset;
    for (uint32_t slot = 1; slot < std::min<uint32_t>(g_locals, 4); ++slot) {
        ctx->gpr[3] = sectionPad;
        ctx->gpr[4] = slot;
        ctx->gpr[5] = kFirstGcnControllerId + slot * 0x100;
        MKW_GUEST_FUNC(8061B490)(ctx);
        RT_LOGF("boot-race", "local player %u: GameCube pad on port %u (id 0x%X)\n", slot + 1, slot + 1,
                Memory::Read32(sectionPad + slot * 16 + 4));
    }
    ctx->gpr[3] = sectionPad;
    MKW_GUEST_FUNC(8061B5A4)(ctx);
}

static void BindBootPads(CpuContext* ctx, uint32_t sectionMgr) {
    ctx->gpr[3] = sectionMgr + kSectionPadOffset;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = kFirstGcnControllerId;
    MKW_GUEST_FUNC(8061B490)(ctx);
    // ActivatePad only records the expected ID. The normal menu flow also
    // calls 8061B5A4 to bind that ID to InputManager's local input holder.
    // Without it SectionPad sees an expected GC pad but an unbound holder.
    ctx->gpr[3] = sectionMgr + kSectionPadOffset;
    MKW_GUEST_FUNC(8061B5A4)(ctx);
    BindExtraLocalPads(ctx, sectionMgr);
}

// SectionMgr::Init takes the race's section only when it has none yet. On a new installation it has: without a save file
// RKSYSRequester::Init (0x80620C5C) picks the page that makes one (section 0x10), which leads to the title screen (0x8061FBC0). So the
// very first start with --race never got to its race and the second one did (31.12.2026, found on a Mac). The way from that page to the
// title leads to the race now, and so it does from the pages about a broken save or Mii file (0x11 to 0x18), if they go on at all. The
// race's setup is still there: only the title screen (0x8063AD7C) resets it.
uint32_t BootRace::AfterNotice(CpuContext* ctx, uint32_t section) {
    constexpr uint32_t kTitle = 0x3F;
    if (!g_raceAfterNotice || section != kTitle) return section;
    g_raceAfterNotice = false;
    const uint32_t sectionMgr = Memory::Read32(MKW_GADDR(809C1E38));
    if (!g_cpuDriven && sectionMgr != 0) {  // the page looks for a controller of its own
        const CpuContext saved = *ctx;
        BindBootPads(ctx, sectionMgr);
        *ctx = saved;
    }
    RT_LOGF("boot-race", "after the page about the save file: on to the race (section 0x%02X)\n", RaceSection());
    return RaceSection();
}

// --boot-menu: the game's own developer boot arguments (NdevArgsExtractor::ExtractAllArgs reads
// SystemManager::ndevArg: -s section, -l license, -p SectionPad controller id), as Pulsar's "boot into
// Wiimmfi" sets them (BootIntoSection.cpp): the main menu with a license, no title screen.
const uint32_t kSystemManager = MKW_GADDR(80386000);  // SystemManager*: ndevArg at +0x98
constexpr uint32_t kSystemManagerNdevArg = 0x98;
constexpr uint32_t kSectionMainMenuFromLicense = 0x43;
constexpr uint32_t kRacedataGhost1End = 0x73F0;  // Racedata: ghosts[1] (unused at boot) ends here

static void BootIntoMenu(CpuContext* ctx) {
    const uint32_t system = Memory::Read32(kSystemManager);
    const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
    if (system < 0x80000000u || system >= 0x81800000u || racedata == 0) {
        throw std::runtime_error("--boot-menu: SystemManager or Racedata does not exist at SectionMgr::Init");
    }
    char text[32];
    std::snprintf(text, sizeof(text), "-s%u -l%u -p%u", kSectionMainMenuFromLicense, *g_bootMenuLicense, kFirstGcnControllerId);
    const uint32_t buffer = racedata + kRacedataGhost1End - 0x40;
    for (uint32_t i = 0; i < 0x40; ++i) Memory::Write8(buffer + i, i < std::strlen(text) ? uint8_t(text[i]) : 0);
    const uint32_t previous = Memory::Read32(system + kSystemManagerNdevArg);
    Memory::Write32(system + kSystemManagerNdevArg, buffer);
    MKW_GUEST_FUNC(805B9344)(ctx);
    Memory::Write32(system + kSystemManagerNdevArg, previous);
    for (uint32_t i = 0; i < 0x40; ++i) Memory::Write8(buffer + i, 0);
    // Player 1's GameCube pad, as the boot race binds it (a player always has a controller; without
    // one the race waits at its start for one to be connected).
    const uint32_t result = ctx->gpr[3];
    const uint32_t sectionMgr = Memory::Read32(MKW_GADDR(809C1E38));
    if (sectionMgr != 0) {
        ctx->gpr[3] = sectionMgr + kSectionPadOffset;
        ctx->gpr[4] = 0;
        ctx->gpr[5] = kFirstGcnControllerId;
        MKW_GUEST_FUNC(8061B490)(ctx);
        ctx->gpr[3] = sectionMgr + kSectionPadOffset;
        MKW_GUEST_FUNC(8061B5A4)(ctx);
    }
    ctx->gpr[3] = result;
    RT_LOGF("boot-race", "booting into the main menu (section 0x%02X from \"%s\"), license %u\n", ctx->gpr[3], text,
            *g_bootMenuLicense);
}

extern "C" void ArgumentParser_Parse_805b9344(CpuContext* ctx) {
    static bool consumed = false;
    if (g_bootMenuLicense && !consumed) {
        consumed = true;
        g_course.reset();  // --race-auto picked Luigi Circuit; the room's races set their own
        BootIntoMenu(ctx);
        return;
    }
    if (!g_course || consumed) {
        MKW_GUEST_FUNC(805B9344)(ctx);
        return;
    }
    consumed = true;
    SetUpMenuScenario(*g_course);
    // Analysis builds (MKW100_ACCESS_TRACE): watch the race, menu and award scenarios.
    if (AccessTrace::kEnabled) {
        const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
        AccessTrace::SetRange(racedata + kRaceScenarioOffset, racedata + kAwardScenarioEnd);
    }

    if (!g_cpuDriven) {
        // R25_GAMEPAD_AUTOBIND: WiiCompiled uses GameCube PAD for SDL/XInput devices.
        // If the host did not assign any device to P1 yet, bind controller 0.
        // Never steal a currently assigned P1 device or affect CPU-oracle runs.
        if (PADGetIndexForPort(0) < 0 && PADCount() != 0) {
            PADSetPortForIndex(0, 0);
            RT_LOGF("boot-race", "R25 auto-bound first detected gamepad to GC port 1\n");
        }
        const uint32_t sectionMgr = Memory::Read32(MKW_GADDR(809C1E38));
        if (sectionMgr == 0) {
            throw std::runtime_error("--race: SectionMgr instance is not set at SectionMgr::Init");
        }
        RT_LOGF("r26-input", "human boot: sectionMgr=0x%08X PADCount=%u port0_index=%d requestedGcnId=0x%X\n",
                sectionMgr, PADCount(), PADGetIndexForPort(0), kFirstGcnControllerId);
        BindBootPads(ctx, sectionMgr);
        const uint32_t inputMgr = Memory::Read32(MKW_GADDR(809BD70C));
        RT_LOGF("r27-input", "connected P1: expected=0x%X holder=0x%08X\n",
                Memory::Read32(sectionMgr + kSectionPadOffset + 4),
                inputMgr ? Memory::Read32(inputMgr + 8) : 0);
    }

    RT_LOGF("boot-race", "booting into %uP %s on course 0x%02X with %u racers%s\n", g_locals, g_battle ? "battle" : g_gp ? "GP" : "VS",
            g_battle && *g_course <= kLastRaceCourse ? kBlockPlaza : *g_course, g_players,
            g_cpuDriven ? " (CPU driven)" : g_autoDriven ? " (scripted human)" : "");
    if (g_teams) RT_LOGF("boot-race", "team mode: racers alternate red / blue\n");
    g_raceSectionPicked = true;
    g_startedInRace = true;
    // SectionMgr +4: the section to start in, chosen before this call when there is something to say about the save file.
    if (const uint32_t mgr = Memory::Read32(MKW_GADDR(809C1E38)); mgr != 0 && Memory::Read32(mgr + 4) != 0xFFFFFFFFu) {
        g_raceAfterNotice = true;
        RT_LOGF("boot-race", "a page about the save file comes first (section 0x%02X)\n", Memory::Read32(mgr + 4));
    }
    ctx->gpr[3] = RaceSection();
}
REGISTER_NATIVE_FUNCTION_AS(0x805B9344, ArgumentParser_Parse_805b9344, "ArgumentParser_Parse_805b9344");

// The licence page puts the player's Mii in SectionParams::localPlayerMiis, and a race started from the command line (Start-Race.cmd)
// never sees that page. The course menu after the race then builds the kart models with no Mii, whose callback writes over the running
// thread's address at 0x800000D4: no thread could be switched to any more, and the game hung at its next wait for the save (29.12.2026).
// So a default Mii stands in, before the first menu section. SectionMgr::LoadSection(this): the section to load is at +0xC.
extern "C" void SectionMgr_LoadSection_80634fbc(CpuContext* ctx) {
    constexpr uint32_t kFirstMenuSection = 0x3F, kParams = 0x98, kLocalPlayerMiis = 0x238, kMiis = 0x4;
    const uint32_t mgr = ctx->gpr[3];
    if (g_startedInRace && !Netplay::Active() && Memory::Read32(mgr + 0xC) >= kFirstMenuSection && Memory::Read32(mgr + 0xC) < 0x100) {
        const uint32_t params = Memory::Read32(mgr + kParams);
        for (uint32_t i = 0; i < std::clamp(g_locals, 1u, 4u) && Memory::IsObjectRam(params); ++i) {
            const uint32_t miis = Memory::Read32(params + kLocalPlayerMiis + kMiis);
            if (!Memory::IsObjectRam(miis) || Memory::IsObjectRam(Memory::Read32(miis + i * 4))) continue;
            const CpuContext saved = *ctx;
            ctx->gpr[3] = params + kLocalPlayerMiis;
            ctx->gpr[4] = i;
            ctx->gpr[5] = i;
            MKW_GUEST_NEXT(805FA748)(ctx);  // MiiGroup::LoadDefaultMii(group, slot, which)
            *ctx = saved;
            RT_LOGF("boot-race", "no licence page before this menu: a default Mii for player %u\n", i + 1);
        }
    }
    MKW_GUEST_NEXT(80634FBC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80634FBC, SectionMgr_LoadSection_80634fbc, "SectionMgr_LoadSection_80634fbc");

// Retro Rewind (Pulsar) replaces SectionMgr::Init's parse call with 0x8184EC74, which calls
// ArgumentParser::parse but returns its own boot section (-1, or 0x55 for a pending license),
// so --race booted to the title screen. Keep the race section when parse picked it.
// The base game never calls 0x8184EC74.
extern "C" void Pulsar_BootSection_8184ec74(CpuContext* ctx) {
    MKW_GUEST_NEXT(8184EC74)(ctx);
    if (g_raceSectionPicked) {
        g_raceSectionPicked = false;
        ctx->gpr[3] = RaceSection();
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8184EC74, Pulsar_BootSection_8184ec74, "Pulsar_BootSection_8184ec74");

// Item Fever (Pulsar) hooks the same SectionMgr::Init call (0x80634F20) with its own boot-section
// function at 0x8180D180. Retro Rewind has no function there, so this never runs under it.
extern "C" void ItemFever_BootSection_8180d180(CpuContext* ctx) {
    MKW_GUEST_NEXT(8180D180)(ctx);
    if (g_raceSectionPicked) {
        g_raceSectionPicked = false;
        ctx->gpr[3] = RaceSection();
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8180D180, ItemFever_BootSection_8180d180, "ItemFever_BootSection_8180d180");

// --race-cpu hands the local racer to the CPU driver while it keeps its camera and HUD.

// RacedataScenario::InitScreens; local racers keep no real controller channel.
extern "C" void RacedataScenario_InitScreens_8052f4e8(CpuContext* ctx) {
    if (!g_cpuDriven) {
        const uint32_t scenario = ctx->gpr[3], screens = ctx->gpr[4];
        if (g_course) {
            const uint32_t sectionMgr = Memory::Read32(MKW_GADDR(809C1E38));
            if (Netplay::AutoMenu()) BootRace::BindMenuRacePad(ctx, "InitScreens");
            if (sectionMgr && Memory::Read32(sectionMgr + kSectionPadOffset + 4) == kFirstGcnControllerId) {
                // InputManager is reset during the transition into a race.
                // Restore the selected binding before InitScreens reads its type.
                const CpuContext saved = *ctx;
                ctx->gpr[3] = sectionMgr + kSectionPadOffset;
                MKW_GUEST_FUNC(8061B5A4)(ctx);
                *ctx = saved;
            }
        }
        MKW_GUEST_NEXT(8052F4E8)(ctx);
        if (g_course && Netplay::OwnView()) {
            // Netplay: the race's one screen (the 1-player section) shows this client's racer. Racer 0
            // is the only real local racer; the other humans are CPU-type racers driven by their
            // owners' inputs (hle/netplay.cpp), so screen 0 may follow a CPU-type racer.
            Memory::Write8(scenario + kSettingsOffset + 0x1C, uint8_t(Netplay::LocalSlot()));
        }
        if (g_course) {
            RT_LOGF("r27-input", "InitScreens: P1 channel=%u controllerType=%d; %u screens, player 2 of type %u\n",
                    unsigned(Memory::Read8(scenario + kPlayersOffset + kPlayerControllerChannelOffset)),
                    int32_t(Memory::Read32(scenario + kPlayersOffset + 0xD0)), screens,
                    Memory::Read32(scenario + kPlayersOffset + kPlayerSize + kPlayerTypeOffset));
        }
        return;
    }
    const uint32_t players = ctx->gpr[3] + kPlayersOffset;
    std::array<uint8_t, kPlayerCount> channels{};
    for (uint32_t i = 0; i < kPlayerCount; ++i) {
        channels[i] = Memory::Read8(players + i * kPlayerSize + kPlayerControllerChannelOffset);
    }
    MKW_GUEST_NEXT(8052F4E8)(ctx);
    for (uint32_t i = 0; i < kPlayerCount; ++i) {
        const uint32_t player = players + i * kPlayerSize;
        if (Memory::Read32(player + kPlayerTypeOffset) == kPlayerRealLocal) {
            Memory::Write8(player + kPlayerControllerChannelOffset, channels[i]);
        }
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8052F4E8, RacedataScenario_InitScreens_8052f4e8, "RacedataScenario_InitScreens_8052f4e8");

// KartAIController::IsCPU
extern "C" void KartAIController_IsCPU_8072624c(CpuContext* ctx) {
    const uint32_t controller = ctx->gpr[3];
    MKW_GUEST_FUNC(8072624C)(ctx);
    if (g_cpuDriven) {
        ctx->gpr[3] = 1;
    } else if (Netplay::Active() && ctx->gpr[3] != 0 && Netplay::RaceSceneRunning()) {
        // Netplay: a remote human's racer is CPU-type but driven by its owner's input, not the AI.
        // Only once the race runs (countdown on): during race setup AI::Manager registers every
        // non-CPU racer as a human, and its human list overflowed with 7 of them.
        const uint32_t result = ctx->gpr[3];
        ctx->gpr[3] = controller;
        MKW_GUEST_FUNC(80590A5C)(ctx);  // Kart::Link::GetPlayerIdx
        const uint32_t racer = ctx->gpr[3] & 0xFF;
        ctx->gpr[3] = Netplay::IsRemoteHuman(racer) ? 0 : result;
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x8072624C, KartAIController_IsCPU_8072624c, "KartAIController_IsCPU_8072624c");

// MKW100_NETPLAY_CPU_PATHS=1 (tests): netplay's remote humans keep the CPU answers below, for a
// before/after comparison in one build.
static bool NetplayHumanPaths() {
    static const bool cpuPaths = std::getenv("MKW100_NETPLAY_CPU_PATHS") != nullptr;
    return Netplay::Active() && !cpuPaths;
}

// Kart::Link::IsCPU; bit 0 marks a CPU racer, bit 1 the local one.
extern "C" void KartLink_IsCPU_80590664(CpuContext* ctx) {
    const uint32_t link = ctx->gpr[3];
    const uint32_t caller = ctx->lr;
    MKW_GUEST_FUNC(80590664)(ctx);
    if (g_cpuDriven) {
        ctx->gpr[3] = ctx->gpr[0] & 3;
    } else if (NetplayHumanPaths() && ctx->gpr[3] != 0 && caller >= 0x80570000u && caller < 0x805A0000u) {
        // Netplay: a remote human's kart simulation takes the human paths, as a real online
        // racer's does (Kart::Move 0x8057A8B4: a CPU's boost speed factor jumps to its target where a
        // human's ramps up; 0x8057B9BC, 0x80587D68, Kart::Status 0x805959D4, 0x80597A88). Only for
        // these Kart callers: effects (Effects::Player::__ct allocates by the racer's raw type) keep
        // the CPU answer; reporting not CPU there crashed UpdateNonItemEffects on a null object.
        const uint32_t racer = Memory::Read8(Memory::Read32(Memory::Read32(link)) + 0x10);
        if (Netplay::IsRemoteHuman(racer)) ctx->gpr[3] = 0;
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x80590664, KartLink_IsCPU_80590664, "KartLink_IsCPU_80590664");

// DriverMgr::IsPlayerComputer (0x807BD5BC; despite the name true for a human: the racer's type is
// not CPU, ghost-less none or online-remote). Item::Player::Init stores it as the item player's human
// flag (+0x19), which picks the human item odds in ItemSlotData::DecideItem; DriverController::Load
// reads it too. Netplay: a remote human's racer is CPU-type, so without this it rolled CPU items.
extern "C" void DriverMgr_IsHuman_807bd5bc(CpuContext* ctx) {
    const uint32_t racer = ctx->gpr[3];
    MKW_GUEST_NEXT(807BD5BC)(ctx);
    if (NetplayHumanPaths() && Netplay::IsRemoteHuman(racer & 0xFF)) ctx->gpr[3] = 1;
}
REGISTER_NATIVE_WRAPPER_AS(0x807BD5BC, DriverMgr_IsHuman_807bd5bc, "DriverMgr_IsHuman_807bd5bc");

// RacedataScenario::InitRNG; fixed seeds keep --race-cpu runs repeatable for benchmarking.
extern "C" void RacedataScenario_InitRng_8052f924(CpuContext* ctx) {
    const uint32_t scenario = ctx->gpr[3];
    MKW_GUEST_FUNC(8052F924)(ctx);
    // A Grand Prix takes its course from the cup and the race number (0x8052F1E0, earlier in the scenario's Init), so
    // --race-gp ran on Luigi Circuit whatever --race said. A boot race's first race keeps --race's.
    if (g_gp && g_course && !Netplay::Active() && Memory::Read8(scenario + 0xB6C) == 0) {
        Memory::Write32(scenario + kSettingsOffset, *g_course);
    }
    if (g_itemChoice && g_course && !Netplay::Active()) Memory::Write32(scenario + kSettingsOffset + 0x18, *g_itemChoice);
    // Netplay clients must agree on every random draw, so they use the same fixed seeds.
    const uint32_t mix = BootRace::RaceNumberMix();
    if (g_cpuDriven || g_autoDriven || Netplay::Active() || mix != 0) {
        Memory::Write32(scenario + kSettingsOffset + 0x2C, 0x74A1B095u ^ mix);
        Memory::Write32(scenario + kSettingsOffset + 0x30, 0x1234567u ^ mix);
        if (static bool told = false; mix != 0 && !std::exchange(told, true)) RT_LOGF("boot-race", "race number %u\n", g_raceNumber);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x8052F924, RacedataScenario_InitRng_8052f924, "RacedataScenario_InitRng_8052f924");

// SectionPad::GetFirstDeactivatedPad; a CPU driven racer needs no controller.
extern "C" void SectionPad_GetFirstDeactivatedPad_8061b9bc(CpuContext* ctx) {
    const uint32_t sectionPad = ctx->gpr[3];
    MKW_GUEST_FUNC(8061B9BC)(ctx);
    // A headless room bot's player 1 lost its pad: bind it again instead of pausing for one.
    if (g_course && !g_cpuDriven && Netplay::AutoMenu() && ctx->gpr[3] == 0 && BootRace::BindMenuRacePad(ctx, "controller check")) {
        ctx->gpr[3] = sectionPad;
        MKW_GUEST_FUNC(8061B9BC)(ctx);
    }
    if (g_course && !g_cpuDriven) {
        static uint32_t calls = 0;
        static uint32_t previous = 0xFFFFFFFEu;
        const uint32_t result = ctx->gpr[3];
        if (++calls <= 3000 && (calls == 1 || result != previous)) {
            RT_LOGF("r27-input", "connection check: disconnected=%d expected=0x%X actual=0x%X mode=%u mask=0x%X\n",
                    int32_t(result), Memory::Read32(sectionPad + 4),
                    Memory::Read32(sectionPad + 8), Memory::Read32(sectionPad + 12),
                    Memory::Read32(sectionPad + 88));
        }
        previous = result;
    }
    // CPU-driven racers need no controller; nor do --race-locals' players 2-8, who have none headless
    // (a disconnected local pauses the race).
    if (g_cpuDriven || (g_course && g_locals > 1)) {
        ctx->gpr[3] = static_cast<uint32_t>(-1);
    }
}
REGISTER_NATIVE_FUNCTION_AS(0x8061B9BC, SectionPad_GetFirstDeactivatedPad_8061b9bc,
                            "SectionPad_GetFirstDeactivatedPad_8061b9bc");
