// Local offline VS integration. Guest memory is only touched on the game thread.
#include "hle/item_waits.h"
#include "kart_workers.h"
#include "local_vs.h"
#include "abi_bridge.h"
#include "boot_race.h"
#include "guest_function_imports.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "hle/custom_messages.h"
#include "hle_stubs.h"
#include "hle/teams.h"
#include "hle/rank_icons.h"
#include "hle/auto_driver.h"
#include "hle/base_skins.h"
#include "hle/chaos.h"
#include "hle/knockout.h"
#include "hle/mii_racers.h"
#include "hle/my_stuff.h"
#include "hle/race_display.h"
#include "hle/rivals.h"
#include "hle/tv_camera.h"
#include "hle/mod_build.h"
#include "hle/netplay.h"
#include "hle/netplay_vr.h"
#include "hle/splitscreen8.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_product.h"
#include "race_recorder.h"
#include "runtime_log.h"
#include "save_state.h"
#include "far_cpu.h"
#include "settings_menu.h"
#include "rr_ko_modes.h"
#include <SDL3/SDL_cpuinfo.h>
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <charconv>
#include <climits>
#include <stdexcept>
#include <string_view>
#include <numeric>
#include <random>
#include <array>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

bool HudSpeedometerNative();  // hud_speedometer.cpp

namespace local_vs_detail {
std::atomic<int> desiredCount{100};
std::atomic<bool> unlocks{true};
std::atomic<bool> diversity{true};
std::atomic<int> halfPicturesFrom{LocalVs::kHalfPicturesFrom};
std::atomic<bool> adaptiveFps{true};
std::atomic<bool> plainMap{false};
std::atomic<bool> simplePlace{false};   // DrawHud's digits in place of the game's counter
std::atomic<bool> bigRaceNames{false};  // names above the racers from LocalVs::kLargeField racers on
std::atomic<bool> instantBoxes{true};
std::atomic<int> laps{0};      // [local_vs] laps; 0: the game's count
// [local_vs] start_position: your place on the grid of a series' first race. 0: last (the game's
// way), kRandomStart: anywhere, else that position (past the field: last).
constexpr int kRandomStart = 65535;
std::atomic<int> startPosition{0};
// The place it gives you in the series' first race (PrepareRace; AfterInitRace puts you there), 0: the
// game's own grid.
uint32_t firstRaceStart = 0;
// [local_vs] crowd: from kCrowdRacers on, karts in a crowd (far_pairs.cpp). Solid shows the fewest karts inside each other, and the
// player gets on as well as with the others (racers-1024.md, 28.12.2026).
constexpr LocalVs::CrowdRule kCrowdDefault = LocalVs::CrowdRule::Solid;
constexpr std::array<const char*, 3> kCrowdNames = {"push", "through", "solid"};  // by CrowdRule
std::atomic<LocalVs::CrowdRule> crowd{kCrowdDefault};
constexpr std::array<const char*, 3> kItemsOutNames = {"original", "some", "field"};  // by ItemsOut
std::atomic<LocalVs::ItemsOut> itemsOut{LocalVs::kItemsOutDefault};
std::atomic<bool> carefulCpus{false};  // [local_vs] careful_cpus: computer racers fall off and get stuck less, offline (cpu_way.cpp)
std::atomic<bool> resultsScroll{false};  // [local_vs] results_scroll: the results roll up to the winner by themselves
std::atomic<bool> racerTotal{false};  // [local_vs] racer_total: past 255 racers, the count under your place
std::atomic<bool> placeSound{true};  // [local_vs] place_sound: the sound when your place changes (rank_sound_pitch.cpp)
std::atomic<int> bootLaps{0};  // --race-laps
// [local_vs] cpu_difficulty (F10): 0 the rules page's CPU row, 1 Easy, 2 Normal, 3 Hard, 4 Very Hard,
// 5 Impossible.
std::atomic<int> cpuDifficulty{0};
// [local_vs] very_hard_boost / impossible_boost (F10): the speed ai_impossible.cpp adds above Hard.
constexpr int kMaxCpuBoost = 200;
std::atomic<int> veryHardBoost{40};
std::atomic<int> impossibleBoost{80};
// [local_vs] lap_ko_per_lap (F10, Retro Rewind): Lap KO knockouts per lap past 12 racers; 0 its own setting.
constexpr int kMaxLapKoPerLap = 25;
std::atomic<int> lapKoPerLap{0};
std::atomic<int> cpuTier{0};   // this race: 1 Very Hard, 2 Impossible, from the CPU row (PrepareRace)
std::atomic<int> bootTier{0};  // --race-very-hard / --race-impossible; Initialize runs after arguments and must not clear it
std::atomic<uint32_t> scoring{uint32_t(LocalVs::Scoring::Steps)};
std::atomic<bool> minimap{true};     // [local_vs] minimap
std::atomic<bool> megaCloud{false};  // [local_vs] mega_cloud (thunder_cloud.cpp)
// Generous by default: with Even at 255 racers the top 21 got first-place items and the top ~42
// the two weakest rows (user report); Generous gives the first row to the top 2.
std::atomic<uint32_t> itemDistribution{uint32_t(LocalVs::ItemDistribution::Generous)};
std::atomic<uint32_t> itemCycler{uint32_t(LocalVs::ItemCycler::Off)};
constexpr std::array<const char*,3> cyclerKeys{{"off","debug","infinite"}};
// Config.toml values for the two balancing options, in enum order.
constexpr std::array<const char*,4> scoringKeys{{"steps","classic_spread","classic_top12","linear"}};
constexpr std::array<const char*,4> itemKeys{{"even","generous","tight","classic_top11"}};
// The game's 12-player VS points (row 12 of the u8[12][12] table at 0x80890030).
constexpr std::array<uint32_t,12> classicPoints{{15,12,10,8,7,6,5,4,3,2,1,0}};
template <size_t N>
uint32_t ParseKey(const std::optional<std::string>& value, const std::array<const char*,N>& keys) {
    if (value) for (uint32_t i=0;i<N;++i) if (*value==keys[i]) return i;
    return 0;
}
std::atomic<uint32_t> hudRank{0};
std::atomic<int64_t> hudTime{0};
std::atomic<bool> hudIcons{false};  // the race counter has pictures; the overlay only shows game speed
std::atomic<uint32_t> simulationRate{0};
// Speedometer: player 0's kart speed, from its position change over race frames (game units a
// frame, as the speedometer codes show: 150cc top speed about 84). Written on the game thread.
std::atomic<bool> speedometer{true};
std::atomic<uint32_t> itemWarnings{uint32_t(LocalVs::Warnings::Nearest)};
constexpr std::array<const char*,3> warningKeys{{"all", "nearest", "blue"}};
std::atomic<float> hudSpeed{0.0f};
std::atomic<int64_t> hudSpeedTime{0};
std::atomic<bool> finishRaceNow{false};  // F10 debug button: finish everyone on the next race frame
// How old the HUD values above may get before the overlay stops showing them (no race on screen): 250 ms,
// more while the race's own frames take that long (past 4096 racers a second and more each).
std::atomic<int64_t> hudStep{0};
int64_t NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
uint32_t seriesCount = 0;
struct Entry { uint32_t id, character, place, earned, total; };
std::mutex standingsMutex;
std::vector<Entry> standings;
MKW_SAVE_STATE(seriesCount, standings);
constexpr std::array<uint32_t,24> weights{{1,0,2,2,0,0,0,1,0,2,1,2,0,0,0,1,1,1,1,2,1,2,2,2}};
// CPU characters and vehicles of the current menu series (racers 12+, and all CPUs with the varied
// roster): dealt at random when a series starts and kept for its races, so every series brings a
// new field. Characters come from a shuffled set of all 24, each once before any repeats; a vehicle
// is one of the 12 of the character's weight class. Direct-boot races (tests) never come here and
// keep their fixed roster. seriesId counts the deals (0: none yet), for rr_skins.cpp.
std::array<uint8_t, PlayerSlots::kMaxPlayers> seriesCharacter{};
std::array<uint8_t, PlayerSlots::kMaxPlayers> seriesVehicle{};
std::atomic<uint32_t> seriesId{0};
bool seriesRivals = false;  // the player chose who they are (rivals.h): counts for racers 2-12 too
// firstCpu, racers: the slots of the series' computer racers.
void DealSeriesRoster(uint32_t firstCpu, uint32_t racers) {
    std::mt19937 random(uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) ^ (seriesId.load() * 0x9E3779B9u));
    std::array<uint8_t, 24> bag{};
    uint32_t left = 0;
    for (uint32_t i = 0; i < seriesCharacter.size(); ++i) {
        if (left == 0) {
            std::iota(bag.begin(), bag.end(), uint8_t(0));
            std::shuffle(bag.begin(), bag.end(), random);
            left = uint32_t(bag.size());
        }
        seriesCharacter[i] = bag[--left];
        seriesVehicle[i] = uint8_t(random() % 12);
    }
    const std::vector<Rivals::Pick> rivals = Rivals::DealForMenuRace(racers > firstCpu ? racers - firstCpu : 0, uint32_t(random()), LocalVs::PlayerCharacters(), firstCpu);
    seriesRivals = !rivals.empty();
    for (uint32_t i = 0; i < rivals.size() && firstCpu + i < seriesCharacter.size(); ++i) {
        seriesCharacter[firstCpu + i] = uint8_t(rivals[i].character);
        seriesVehicle[firstCpu + i] = uint8_t(rivals[i].vehicle / 3);  // which one of its weight class
    }
    for (uint32_t i = firstCpu; i < racers && i < seriesCharacter.size(); ++i) {  // F10: every racer a custom character
        const auto look = BaseSkins::EveryoneLook(i - firstCpu, racers, firstCpu);
        if (!look) break;
        seriesRivals = true;
        seriesCharacter[i] = uint8_t(look->character);
        seriesVehicle[i] = uint8_t(look->vehicle / 3);
    }
    seriesId.fetch_add(1);
}
constexpr std::array<const char*,24> names{{"Mario","Baby Peach","Waluigi","Bowser","Baby Daisy","Dry Bones","Baby Mario","Luigi","Toad","Donkey Kong","Yoshi","Wario","Baby Luigi","Toadette","Koopa Troopa","Daisy","Peach","Birdo","Diddy Kong","King Boo","Bowser Jr.","Dry Bowser","Funky Kong","Rosalina"}};
uint32_t Player(uint32_t scenario, uint32_t id) {
    return PlayerSlots::PlayerAddress(Memory::Read32(MKW_GADDR(809BD728)), scenario, id);
}
uint32_t RaceCount() {
    const auto rd = Memory::Read32(MKW_GADDR(809BD728));
    return rd ? WideBytes::Read(rd + 0x24) : 0;
}
// This game's own racer: racer 0, or in netplay its slot (racer 0 is slot 0's human on every game; a
// joiner whose own racer is another slot saw the results open around slot 0's, ww-play-g).
uint32_t OwnRacer() {
    return Netplay::Active() ? Netplay::LocalSlot() : 0;
}

bool ExpandedOffline() {
    const auto rd = Memory::Read32(MKW_GADDR(809BD728));
    return rd && RaceCount() > 12 && RaceCount() <= PlayerSlots::kMaxPlayers &&
           Memory::Read32(rd + 0x20 + 0xB50) <= 1 && Memory::Read32(rd + 0x20 + 0xB54) == 0;  // GP (0) or VS (1)
}
}

namespace LocalVs {
bool HideNames() { return !local_vs_detail::bigRaceNames.load() && LargeField(); }

bool SimulationOnlyTick() {
    const uint32_t system = Memory::Read32(0x80385FC8);
    return system && Memory::Read16(system + 0x68) == 0x0101;
}

// The race set up in Racedata: offline, of the normal game, one player, VS or Grand Prix, `from` racers or more.
static bool FieldFrom(uint32_t from) {
    if (Netplay::Active() || ModBuild::Current() != ModBuild::Kind::None) return false;
    const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728));
    if (!rd || WideBytes::Read(rd + 0x24) < from || Memory::Read8(rd + 0x26) > 1) return false;
    const uint32_t type = Memory::Read32(rd + 0xB74);
    return Memory::Read32(rd + 0xB70) <= 1 && (type == 0 || type == 5);
}

bool LargeField() {
    if (!WideBytes::Enabled()) return false;
    // Racedata keeps the last race's count and mode in the menus after it. Raceinfo is there only while a race is: without this the
    // vehicle in the course menu before the next race of a VS was drawn as one of the racers, and was missing.
    return Memory::Read32(MKW_GADDR(809BD730)) && FieldFrom(LargeFieldFrom());
}
bool DrawsTogether() { return Memory::Read32(MKW_GADDR(809BD730)) && FieldFrom(DrawTogetherFrom()); }
bool SharesKarts() { return WideBytes::Enabled() || FieldFrom(DrawTogetherFrom()); }

void Initialize() {
    const auto& c = RuntimeConfigFile::Get();
    local_vs_detail::desiredCount = std::clamp(int(c.localVsPlayers.value_or(100)), 1, int(PlayerSlots::kMaxPlayers));
    if (NeedsWideBytes(uint32_t(local_vs_detail::desiredCount))) WideBytes::Enable(true);  // guest_abi/wide_bytes.h
    local_vs_detail::unlocks = c.localVsUnlocks.value_or(true);
    local_vs_detail::diversity = c.localVsDiversity.value_or(true);
    local_vs_detail::halfPicturesFrom = std::clamp(int(c.localVsHalfPicturesFrom.value_or(kHalfPicturesFrom)), 0, int(PlayerSlots::kMaxPlayers));
    local_vs_detail::adaptiveFps = c.localVsAdaptiveFps.value_or(false);
    local_vs_detail::plainMap = c.localVsPlainMap.value_or(false);
    local_vs_detail::simplePlace = c.localVsSimplePlace.value_or(false);
    local_vs_detail::bigRaceNames = c.localVsBigRaceNames.value_or(false);
    KartWorkers::SetAllowed(c.localVsSeveralCores.value_or(true));
    local_vs_detail::instantBoxes = c.localVsInstantBoxes.value_or(true);
    local_vs_detail::laps = std::clamp(int(c.localVsLaps.value_or(0)), 0, 99);
    local_vs_detail::startPosition = std::clamp(int(c.localVsStartPosition.value_or(0)), 0, local_vs_detail::kRandomStart);
    local_vs_detail::crowd = c.localVsCrowd ? CrowdRuleOf(*c.localVsCrowd)
        : c.localVsCrowdThrough.value_or(true) ? local_vs_detail::kCrowdDefault : CrowdRule::Solid;
    for (size_t i = 0; c.localVsItemsOut && i < local_vs_detail::kItemsOutNames.size(); ++i) {
        if (*c.localVsItemsOut == local_vs_detail::kItemsOutNames[i]) local_vs_detail::itemsOut = ItemsOut(i);
    }
    if (c.localVsCarefulCpus.value_or(false)) local_vs_detail::carefulCpus = true;  // --race-careful-cpus may have set it
    if (c.localVsResultsScroll.value_or(false)) local_vs_detail::resultsScroll = true;  // --race-results may have set it
    local_vs_detail::racerTotal = c.localVsRacerTotal.value_or(false);
    local_vs_detail::placeSound = c.localVsPlaceSound.value_or(true);
    RaceDisplay::SetLabelFromConfig(c.localVsViewLabel.value_or(""));
    local_vs_detail::cpuDifficulty = std::clamp(int(c.localVsCpuDifficulty.value_or(0)), 0, 5);
    local_vs_detail::veryHardBoost = std::clamp(int(c.localVsVeryHardBoost.value_or(40)), 0, local_vs_detail::kMaxCpuBoost);
    local_vs_detail::impossibleBoost = std::clamp(int(c.localVsImpossibleBoost.value_or(80)), 0, local_vs_detail::kMaxCpuBoost);
    local_vs_detail::lapKoPerLap = std::clamp(int(c.localVsLapKoPerLap.value_or(0)), 0, local_vs_detail::kMaxLapKoPerLap);
    local_vs_detail::speedometer = c.localVsSpeedometer.value_or(true);
    if (c.localVsWarnings) local_vs_detail::itemWarnings = local_vs_detail::ParseKey(c.localVsWarnings, local_vs_detail::warningKeys);
    local_vs_detail::minimap = c.localVsMinimap.value_or(true);
    local_vs_detail::megaCloud = c.localVsMegaCloud.value_or(false);
    local_vs_detail::scoring = local_vs_detail::ParseKey(c.localVsScoring, local_vs_detail::scoringKeys);
    local_vs_detail::itemDistribution = c.localVsItemDistribution
        ? local_vs_detail::ParseKey(c.localVsItemDistribution, local_vs_detail::itemKeys)
        : uint32_t(LocalVs::ItemDistribution::Generous);
    local_vs_detail::itemCycler = local_vs_detail::ParseKey(c.localVsItemCycler, local_vs_detail::cyclerKeys);
    Teams::Initialize(c.localVsTeams.value_or(0));
}
int CpuTier() { return std::max(local_vs_detail::cpuTier.load(), local_vs_detail::bootTier.load()); }
bool ImpossibleCpus() { return CpuTier() > 0; }
void SetCpuTier(int tier) { local_vs_detail::bootTier = tier; }
int LapKoPerLap() { return local_vs_detail::lapKoPerLap.load(); }
int CpuSpeedBoost(int tier) { return tier >= 2 ? local_vs_detail::impossibleBoost.load() : local_vs_detail::veryHardBoost.load(); }
ItemCycler CurrentItemCycler() { return ItemCycler(local_vs_detail::itemCycler.load()); }
ItemDistribution CurrentItemDistribution() { return ItemDistribution(local_vs_detail::itemDistribution.load()); }
bool ShowMinimap() { return local_vs_detail::minimap.load(); }
static bool MegaCloudGame() {  // Retro Rewind and others have one of their own
    const ModBuild::Kind kind = ModBuild::Current();
    return (kind == ModBuild::Kind::None || kind == ModBuild::Kind::GeckoCodes) && !RuntimeProduct::IsRetroRewind();
}
bool MegaCloud() { return local_vs_detail::megaCloud.load() && MegaCloudGame() && !Netplay::Active(); }
// Clean steps from last place (0 points) up: +1 a place, then +2, then +3, then +5 within the top group (3% of the field, at least 3), and
// the winner 10 ahead of 2nd. The parts with +1, +2 and +3 are as equal as they can be with a multiple of 10 for the winner; of two equally
// good ways the one with more points. 24 racers: 60, 50, 45, 40 ...; 255: 540, 530, 525, 520 ...; 10,000: 20,900, 20,890 ...
namespace {
struct StepParts { int count = 0, top = 0, threes = 0, twos = 0, ones = 0; };
StepParts SplitSteps(int count) {
    StepParts best;
    best.count = count;
    best.top = std::max(3, (count * 3 + 50) / 100);
    const int steps = count - best.top - 1, base = 10 + 5 * (best.top - 1);
    const int threes = steps / 3, twos = (steps - threes) / 2, ones = steps - threes - twos;
    std::array<int, 3> bestKey{{INT_MAX, 0, 0}};
    for (int a = std::max(1, threes - 5); a <= threes + 5; ++a) {
        for (int b = std::max(1, twos - 10); b <= twos + 10; ++b) {
            const int c = steps - a - b, first = base + 3 * a + 2 * b + c;
            if (c < 1 || first % 10 != 0) continue;
            const int da = std::abs(a - threes), db = std::abs(b - twos), dc = std::abs(c - ones);
            const std::array<int, 3> key{{std::max({da, db, dc}), da + db + dc, -first}};
            if (key < bestKey) { bestKey = key; best.threes = a; best.twos = b; best.ones = c; }
        }
    }
    return best;
}
} // namespace
static uint32_t StepPoints(uint32_t place, uint32_t count) {
    thread_local StepParts parts;  // the split is worked out once for each racer count
    if (parts.count != int(count)) parts = SplitSteps(int(count));
    const int behind = int(count - place), low = std::min(behind, parts.ones + parts.twos + parts.threes);
    const int one = std::min(low, parts.ones), two = std::min(low - one, parts.twos);
    return uint32_t(one + 2 * two + 3 * (low - one - two) + 5 * (behind - low) + (place == 1 ? 5 : 0));
}
uint32_t PointsFor(uint32_t place, uint32_t count) {
    using namespace local_vs_detail;
    if (place<1 || place>count) return 0;
    if (Scoring(scoring.load()) == Scoring::Steps && count > 12) return StepPoints(place, count);
    switch (Scoring(scoring.load())) {
    case Scoring::Linear:
        return count-place+1+(place==1 ? 3 : place==2 ? 1 : 0);
    case Scoring::ClassicTop12:
        return place<=classicPoints.size() ? classicPoints[place-1] : 0;
    case Scoring::Steps:  // up to 12 racers: the game's own points
    case Scoring::ClassicSpread:
    default: {
        // The 12-player curve stretched over the field (1st..last -> 15..0) and scaled by
        // count / 12, so it keeps its steep top at any size. 12 racers give the stock table.
        if (count<2) return classicPoints[0];
        const double x=double(place-1)*double(classicPoints.size()-1)/double(count-1);
        const uint32_t i=std::min<uint32_t>(uint32_t(x), uint32_t(classicPoints.size()-2));
        const double v=classicPoints[i]+(double(classicPoints[i+1])-double(classicPoints[i]))*(x-i);
        return uint32_t(v*double(count)/double(classicPoints.size())+0.5);
    }
    }
}
namespace {
constexpr uint32_t kFieldFull = 0xFFFF;
struct SeriesPoints { uint32_t before = 0, total = 0; };
std::vector<SeriesPoints> seriesPoints;  // by racer
std::vector<uint32_t> awardTotals;       // by slot
MKW_SAVE_STATE(seriesPoints, awardTotals);
// The kept number counts only while the game's field is full: whatever else sets the field (a new series, a KO round) wins.
uint32_t WholePoints(uint32_t field, uint32_t kept) { return field == kFieldFull ? std::max(field, kept) : field; }
uint32_t PointsBefore(uint32_t racer, uint32_t field) {
    return WholePoints(field, racer < seriesPoints.size() ? seriesPoints[racer].before : 0);
}
void KeepPoints(uint32_t racer, uint32_t before, uint32_t total) {
    if (racer >= seriesPoints.size()) seriesPoints.resize(racer + 1);
    seriesPoints[racer] = {before, total};
}
}
uint32_t SeriesTotal(uint32_t racer, uint32_t field) {
    return WholePoints(field, racer < seriesPoints.size() ? seriesPoints[racer].total : 0);
}
void AdvanceSeriesTotals() { for (SeriesPoints& p : seriesPoints) p.before = p.total; }
void SetAwardTotals(std::vector<uint32_t> totals) { awardTotals = std::move(totals); }
uint32_t ItemRowFor(uint32_t position, uint32_t count, uint32_t rows) {
    return ItemRowFor(position, count, rows, CurrentItemDistribution());
}
uint32_t ItemRowFor(uint32_t position, uint32_t count, uint32_t rows, ItemDistribution distribution) {
    if (rows==0 || count==0) return 0;
    const double t=double(position)/double(count);  // 0 for the leader, < 1 for last
    uint32_t row;
    switch (distribution) {
    case ItemDistribution::Generous: row=uint32_t(double(rows)*std::sqrt(t)); break;  // back rows reach further forward
    case ItemDistribution::Tight:    row=uint32_t(double(rows)*t*t); break;           // back rows only near the back
    case ItemDistribution::ClassicTop11: row=position; break;                         // 1..11 stock, the rest last place
    case ItemDistribution::Even:
    default: row=position*rows/count; break;
    }
    return std::min(row, rows-1);
}
// Retro Rewind is capped at 100 for now: its per-racer skins (rr_skins.cpp) give every racer its
// own kart archive, and at 128 one no longer fits in memory (Pulsar ArchiveFile::Decompress fails,
// then ARCInitHandle panics).
// The mod product once stopped at 100 (Retro Rewind's per-racer skin archives ran out of memory at
// 128); rr_skins.cpp now budgets the skins, so every product goes to 128.
// The base game goes to 255 (docs/mkw100/255-racers.md), and so does Item Fever: its shadows
// (array-sites.txt) hold racers 12..254, its guards compare with 255, and race_heap's arena (now
// made for the Pulsar packs too) takes the kart archives Pulsar's loader could not fit past 128
// ("Decompress allocation failed"). Retro Rewind goes to 160: at 200, on both of its courses tried
// (0x08, 0x01), 46 racers in the last grid blocks (and two slots of some others) never left the
// grid and the race never ended (start_grid.cpp's blocks past about 150 karts on those courses).
constexpr int kItemFeverMaxRacers = 255;
constexpr int kRetroRewindMaxRacers = 160;
// MKWii 8P Splitscreen's vanilla module keeps the base game's loader and kart archives; its own
// per-racer state is per local player (8), and its loops over the 12 Racedata slots only look for locals.
constexpr int kSplitScreen8MaxRacers = 255;
// A pack build MKW100's pack fixes were not measured on (mod_build.h) keeps the game's 12.
constexpr int kUnknownModMaxRacers = 12;
// A start is made for up to 255 racers, or for a multiple of 2048 (local_vs.h).
constexpr uint32_t kSmallStart = 255;
constexpr uint32_t kStartStep = 2048;
static uint32_t startRacers = kStartStep;
// [local_vs] graphics_memory.
static bool SaveGraphicsMemory() {
    const std::string mode = RuntimeConfigFile::Get().localVsGraphicsMemory.value_or("auto");
    if (mode == "save") return true;
    return mode != "full" && startRacers > kStartStep && SDL_GetSystemRAM() < 24 * 1024;
}
uint32_t PlanStart(uint32_t bootPlayers) {
    startRacers = kSmallStart;  // the packs stay there: MaxRacers
    if (!RuntimeProduct::IsRetroRewind()) {
        const uint32_t wanted = std::clamp(std::max(bootPlayers, RuntimeConfigFile::Get().localVsPlayers.value_or(100)),
                                           1u, PlayerSlots::kMaxPlayers);
        if (wanted > kSmallStart) startRacers = std::min((wanted + kStartStep - 1) / kStartStep * kStartStep, PlayerSlots::kMaxPlayers);
    }
    PlayerSlots::g_capacity = std::max(PlayerSlots::g_capacity, startRacers);
    return startRacers;
}
FrameBuffers StartFrameBuffers() {
    // The renderer's own sizes hold 2048 racers (44, 27 and 64 of 64 vertex, 32 index and 96 storage
    // MiB). 4096 filled 65, 39 and 95 MiB and 64 of uniforms on Luigi Circuit; past that in proportion with
    // a quarter to spare. ghost valley 2 fills them (80, 48, 125 and 76 at 4096).
    const uint64_t k = startRacers / kStartStep, mib = 1u << 20;
    FrameBuffers b{0, 0, 0, 0, SaveGraphicsMemory() ? 2u : 5u};
    if (k == 0) b = {48 * mib, 96 * mib, 24 * mib, 48 * mib, b.staging};  // up to 255 racers; every staging buffer holds all four
    if (k >= 2) {
        b.vertex = std::max<uint64_t>(128, 40 * k) * mib;
        b.uniform = std::max<uint64_t>(192, 40 * k) * mib;
        b.index = std::max<uint64_t>(64, 24 * k) * mib;
        b.storage = std::max<uint64_t>(192, 60 * k) * mib;
    }
    // Tests: MKW100_TEST_FRAME_BUFFERS=<percent> of these sizes, so that few racers fill them.
    if (const char* percent = std::getenv("MKW100_TEST_FRAME_BUFFERS")) {
        const uint64_t part = uint64_t(std::clamp(std::atoi(percent), 1, 100));
        const auto shrink = [&](uint64_t& size, uint64_t own) {
            size = std::max<uint64_t>((size != 0 ? size / mib : own) * part / 100, 2) * mib;
        };
        shrink(b.vertex, 64);
        shrink(b.uniform, 96);
        shrink(b.index, 32);
        shrink(b.storage, 96);
        RT_LOGF("local-vs", "test: frame buffers of %llu vertex, %llu uniform, %llu index and %llu storage MiB\n",
                (unsigned long long)(b.vertex / mib), (unsigned long long)(b.uniform / mib),
                (unsigned long long)(b.index / mib), (unsigned long long)(b.storage / mib));
    }
    if (k >= 2 || b.staging != 5) {
        RT_LOGF("local-vs", "started for %u racers: %llu MiB of frame buffers, %u staging buffers\n", startRacers,
                (unsigned long long)((b.vertex + b.uniform + b.index + b.storage) / mib), b.staging);
    }
    return b;
}
int MaxRacers() {
    if (!RuntimeProduct::IsRetroRewind()) return int(startRacers);
    switch (ModBuild::Current()) {
    case ModBuild::Kind::ItemFever: return kItemFeverMaxRacers;
    case ModBuild::Kind::SplitScreen8: return kSplitScreen8MaxRacers;
    case ModBuild::Kind::Unknown: return kUnknownModMaxRacers;
    default: return kRetroRewindMaxRacers;
    }
}
bool SpeedometerEnabled() { return local_vs_detail::speedometer.load(); }
Warnings ItemWarnings() { return Warnings(local_vs_detail::itemWarnings.load()); }
uint32_t LocalPlayers() {
    const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728));
    if (!rd) return 1;
    uint32_t humans = 0;
    for (uint32_t i = 0; i < 4; ++i) humans += Memory::Read32(local_vs_detail::Player(rd + 0xC10, i) + 0x10) == 0;
    return humans;
}
CrowdRule Crowd() { return local_vs_detail::crowd.load(); }
ItemsOut CurrentItemsOut() { return local_vs_detail::itemsOut.load(); }
CrowdRule CrowdRuleOf(std::string_view name) {
    for (size_t i = 0; i < local_vs_detail::kCrowdNames.size(); ++i) if (name == local_vs_detail::kCrowdNames[i]) return CrowdRule(i);
    return local_vs_detail::kCrowdDefault;
}
std::vector<uint32_t> PlayerCharacters() {
    const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728));
    std::vector<uint32_t> characters(std::clamp<uint32_t>(LocalPlayers(), 1, 4), 0xFF);
    for (uint32_t i = 0; rd != 0 && i < characters.size(); ++i) characters[i] = Memory::Read32(local_vs_detail::Player(rd + 0xC10, i) + 0xC);
    return characters;
}
bool CarefulCpus() { return local_vs_detail::carefulCpus.load(); }
void CarefulCpusThisRun() { local_vs_detail::carefulCpus = true; }
bool PlainMap() { return local_vs_detail::plainMap.load(std::memory_order_relaxed); }
bool PlaceSound() { return local_vs_detail::placeSound.load(); }

// SectionMgr (0x809C1E38) +0x98 -> +0x124, low byte.
uint32_t SectionLocalPlayers() {
    const uint32_t mgr = Memory::Read32(0x809C1E38);
    const uint32_t section = mgr ? Memory::Read32(mgr + 0x98) : 0;
    return section ? Memory::Read8(section + 0x124 + 3) : 0;
}
int Laps() { return local_vs_detail::bootLaps.load() ? local_vs_detail::bootLaps.load() : local_vs_detail::laps.load(); }
void SetBootLaps(int n) { local_vs_detail::bootLaps = std::clamp(n, 1, 99); }
int BootLaps() { return local_vs_detail::bootLaps.load(); }
int BootCpuTier() { return local_vs_detail::bootTier.load(); }
void ResetBootOptions() {
    local_vs_detail::bootLaps = 0;
    local_vs_detail::bootTier = 0;
}
int MaxOnlineRacers() { return std::min(MaxRacers(), 0xFF); }
int DesiredCount() { return std::min(local_vs_detail::desiredCount.load(), MaxRacers()); }
// What the setting may hold: past MaxRacers it needs a restart of the game.
int MaxSetting() { return RuntimeProduct::IsRetroRewind() ? MaxRacers() : int(PlayerSlots::kMaxPlayers); }
int WantedCount() { return std::min(local_vs_detail::desiredCount.load(), MaxSetting()); }
void SetDesiredCount(int count) {
    count = std::clamp(count, 1, MaxSetting());
    local_vs_detail::desiredCount = count;
    if (LocalVs::NeedsWideBytes(uint32_t(DesiredCount()))) WideBytes::Enable(true);
    RuntimeConfigFile::WriteSetting("local_vs", "players", std::to_string(count));
}
void KoKeep(const std::vector<uint32_t>& kept) {
    using namespace local_vs_detail;
    if (seriesCount == 0) return;  // direct-boot races have no series roster
    const auto character = seriesCharacter;
    const auto vehicle = seriesVehicle;
    for (uint32_t k = 0; k < kept.size() && k < seriesCharacter.size(); ++k) {
        seriesCharacter[k] = character[kept[k]];
        seriesVehicle[k] = vehicle[kept[k]];
    }
    seriesCount = uint32_t(kept.size());
    RT_LOGF("local-vs", "series goes on with %u racers (KO)\n", seriesCount);
}
bool UnlocksEnabled() { return !BootRace::Scripted() && local_vs_detail::unlocks.load(); }
uint32_t SeriesId() { return local_vs_detail::seriesId.load(); }
} // namespace LocalVs
void ItemSlots_BindSettings();  // item_slots.cpp
namespace LocalVs {
// ---- The F10 menu (settings_menu.h; the names and the order are in settings_menu_table.cpp)
namespace {
using MenuValue = SettingsMenu::Value;

void SaveSetting(const char* key, const std::string& value) { RuntimeConfigFile::WriteSetting("local_vs", key, value); }
MenuValue SwitchSetting(std::atomic<bool>& value, const char* key, bool normal) {
    return {.get = [at = &value] { return at->load() ? 1 : 0; },
            .set = [at = &value, key](int to) { *at = to != 0; SaveSetting(key, to != 0 ? "true" : "false"); },
            .normal = normal ? 1 : 0};
}
MenuValue NumberSetting(std::atomic<int>& value, const char* key, int normal, int low, int high) {
    return {.get = [at = &value] { return at->load(); },
            .set = [at = &value, key](int to) { *at = to; SaveSetting(key, std::to_string(to)); },
            .normal = normal, .low = low, .high = high};
}
// One of a few words in Config.toml, by its number here.
template <class T, size_t N>
MenuValue WordSetting(std::atomic<T>& value, const char* key, const std::array<const char*, N>& words, T normal) {
    return {.get = [at = &value] { return int(at->load()); },
            .set = [at = &value, key, all = &words](int to) { *at = T(to); SaveSetting(key, RuntimeConfigFile::FormatString((*all)[size_t(to)])); },
            .normal = int(normal), .high = int(N) - 1};
}

bool RacersNeedRestart() { return WantedCount() > MaxRacers(); }
std::string GroupedNumber(int number) {  // 10,240
    std::string text = std::to_string(number);
    if (number >= 1000) text.insert(text.size() - 3, ",");
    return text;
}

int g_typedRacers = 0;
bool g_typingRacers = false;
// Typed, but neither Enter nor another field came after it: the menu was closed.
void KeepTypedRacers() {
    if (g_typingRacers) SetDesiredCount(g_typedRacers);
    g_typingRacers = false;
}

// The racer count, first in the menu and the plainest thing in it (the user, 28.12.2026: "given its the key feature i think it should be
// clearest"): a large light field to type in, - and +, and buttons for the usual counts.
void DrawRacerCount(float width) {
    using namespace local_vs_detail;
    int& typed = g_typedRacers;
    if (!g_typingRacers) typed = desiredCount.load();
    const float right = ImGui::GetCursorPosX() + width;
    SettingsMenu::PushBig();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Racers");
    ImGui::SameLine();
    const float side = ImGui::GetFrameHeight();
    if (ImGui::Button("-", ImVec2(side, side)) && desiredCount.load() > 1) SetDesiredCount(typed = desiredCount.load() - 1);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("0000000").x + 2 * ImGui::GetStyle().FramePadding.x);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.96f, 0.96f, 0.96f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.05f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, ImVec4(0.55f, 0.75f, 1.0f, 1.0f));
    ImGui::InputInt("##count", &typed, 0, 0, ImGuiInputTextFlags_AutoSelectAll);
    ImGui::PopStyleColor(3);
    // It counts once Enter is pressed or the field is left (5000 is not 5, 50 and 500 first), also by closing the menu.
    const bool active = ImGui::IsItemActive();
    if (g_typingRacers && !active) SetDesiredCount(typed);
    g_typingRacers = active;
    ImGui::SameLine();
    if (ImGui::Button("+", ImVec2(side, side)) && desiredCount.load() < MaxSetting()) SetDesiredCount(typed = desiredCount.load() + 1);
    SettingsMenu::PopBig();
    bool first = true;
    for (const int count : {12, 24, 50, 100, 255, 500, 1000, 2000, 5000, 10000}) {
        if (count > MaxSetting()) break;
        const std::string label = count < 1000 ? std::to_string(count) : std::to_string(count / 1000) + ",000";
        if (!first) {
            ImGui::SameLine();
            if (ImGui::GetCursorPosX() + ImGui::CalcTextSize(label.c_str()).x + 2 * ImGui::GetStyle().FramePadding.x > right) ImGui::NewLine();
        }
        first = false;
        const bool chosen = desiredCount.load() == count;
        if (chosen) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.02f, 0.13f, 0.12f, 1.0f));
        }
        if (ImGui::Button(label.c_str())) SetDesiredCount(typed = count);
        if (chosen) ImGui::PopStyleColor(2);
    }
    if (RacersNeedRestart()) {
        const std::string wanted = GroupedNumber(desiredCount.load()), now = GroupedNumber(MaxRacers());
        SettingsMenu::Warning("Restart the game to race with " + wanted + " racers. Until then: " + now + ".");
    } else {
        ImGui::TextWrapped("Type any number up to %s. From the next VS race or cup you start.", GroupedNumber(MaxSetting()).c_str());
    }
}

// Your grid position in a series' first race (later GP races go by the standings).
void SetStartPosition(int start) {
    local_vs_detail::startPosition = start;
    SaveSetting("start_position", std::to_string(start));
}
void DrawStartPosition(float width) {
    using namespace local_vs_detail;
    int start = startPosition.load();
    int mode = start == 0 ? 0 : start == 1 ? 1 : start == kRandomStart ? 2 : 3;
    const char* const modes[] = {"Last", "First", "Random", "A position I choose"};
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(mode == 3 ? (width - gap) * 0.5f : width);
    if (ImGui::Combo("##start", &mode, modes, 4)) {
        SetStartPosition(mode == 0 ? 0 : mode == 1 ? 1 : mode == 2 ? kRandomStart : std::max(2, std::min(int(desiredCount.load()), 12)));
    } else if (mode == 3) {
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth((width - gap) * 0.5f);
        if (ImGui::InputInt("##startpos", &start, 1, 100)) SetStartPosition(std::clamp(start, 1, int(PlayerSlots::kMaxPlayers)));
    }
}

int& GraphicsMemory() {
    static int mode = [] {
        const std::string set = RuntimeConfigFile::Get().localVsGraphicsMemory.value_or("auto");
        return set == "save" ? 1 : set == "full" ? 2 : 0;
    }();
    return mode;
}

std::string ScoringNote() {
    const uint32_t n = uint32_t(std::max(13, DesiredCount()));
    std::string text = local_vs_detail::scoring.load() == uint32_t(Scoring::Steps) ? "From the back: +1 a place, then +2, then +3, +5 at the top. 1st gets 10 more than 2nd. " : "";
    return text + "At " + std::to_string(n) + " racers: 1st " + std::to_string(PointsFor(1, n)) + ", 2nd " + std::to_string(PointsFor(2, n)) + ", 3rd " +
           std::to_string(PointsFor(3, n)) + ", middle " + std::to_string(PointsFor((n + 1) / 2, n)) + ", last " + std::to_string(PointsFor(n, n)) + ".";
}
std::string DistributionNote() {
    static constexpr std::array<const char*, 4> kHelp{{
        "Even: the game's 12 position rows are spread evenly over the field.",
        "Generous: more of the field gets back-of-the-pack items.",
        "Tight: strong items only for the back of the field.",
        "Classic top 11: places 1-11 use the stock rows; everyone behind gets last-place items."}};
    return kHelp[std::min<size_t>(local_vs_detail::itemDistribution.load(), kHelp.size() - 1)];
}

int TeamsBy() { return Teams::CustomSizes() ? 2 : Teams::TeamSize() != 0 ? 1 : 0; }
void SetTeamsBy(int by) {
    const uint32_t size = Teams::TeamSize();
    Teams::SetCustomSizes(by == 2);
    if (by == 0) Teams::SetTeamSize(0);
    if (by == 1) Teams::SetTeamSize(std::max<uint32_t>(size, 4));
}
ImVec4 TeamColourText(const Teams::Colour& colour) { return ImVec4(colour.r / 255.f, colour.g / 255.f, colour.b / 255.f, 1.f); }
void DrawTeamSizes(float width) {
    uint32_t sum = 0, used = 0;
    for (uint32_t k = 0; k < Teams::kMaxTeams; ++k) {
        const auto& colour = Teams::ColourByIndex(k);
        int racers = int(Teams::ColourSize(k));
        ImGui::PushID(int(k));
        ImGui::SetNextItemWidth(std::min(width * 0.6f, ImGui::GetFontSize() * 18.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, TeamColourText(colour));
        if (ImGui::SliderInt(colour.name, &racers, 0, int(PlayerSlots::kMaxPlayers))) Teams::SetColourSize(k, uint32_t(std::max(racers, 0)));
        ImGui::PopStyleColor();
        ImGui::PopID();
        sum += uint32_t(std::max(racers, 0));
        used += racers > 0;
    }
    ImGui::Text("%u teams, %u racers set; scaled to the field when that differs (0 = colour unused).", used, sum);
}
void DrawTeamStandings(float width) {
    ImGui::PushTextWrapPos(-1.0f);  // text in a table's columns does not wrap
    if (ImGui::BeginTable("Team standings", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg, ImVec2(std::min(width, ImGui::GetFontSize() * 34.0f), 0.0f))) {
        ImGui::TableSetupColumn("Team"); ImGui::TableSetupColumn("Members");
        ImGui::TableSetupColumn("Points"); ImGui::TableSetupColumn("Average"); ImGui::TableHeadersRow();
        for (const auto& s : Teams::LastStandings()) {
            const auto& colour = Teams::ColourOf(s.team);
            ImGui::TableNextRow(); ImGui::TableNextColumn();
            ImGui::TextColored(TeamColourText(colour), "%s", colour.name);
            ImGui::TableNextColumn(); ImGui::Text("%u", s.members);
            ImGui::TableNextColumn(); ImGui::Text("%u", s.total);
            ImGui::TableNextColumn(); ImGui::Text("%.2f", s.average);
        }
        ImGui::EndTable();
    }
    ImGui::PopTextWrapPos();
}

bool HaveResults() {
    std::lock_guard lock(local_vs_detail::standingsMutex);
    return !local_vs_detail::standings.empty();
}
void DrawResults(float width) {
    using namespace local_vs_detail;
    std::vector<Entry> copy;
    { std::lock_guard lock(standingsMutex); copy = standings; }
    const float em = ImGui::GetFontSize();
    ImGui::PushTextWrapPos(-1.0f);
    if (ImGui::BeginTable("Full race results", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY, ImVec2(std::min(width, em * 40.0f), em * 22.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Place"); ImGui::TableSetupColumn("Racer");
        ImGui::TableSetupColumn("Earned"); ImGui::TableSetupColumn("Total"); ImGui::TableHeadersRow();
        ImGuiListClipper clipper;  // up to 10,240 lines
        clipper.Begin(int(copy.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const Entry& e = copy[size_t(i)];
                ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::Text("%u", e.place);
                ImGui::TableNextColumn(); ImGui::Text("%s #%u%s", e.character < names.size() ? names[e.character] : "Mii", e.id + 1, e.id == OwnRacer() ? " (you)" : "");
                ImGui::TableNextColumn(); ImGui::Text("%+d", int32_t(e.earned));
                ImGui::TableNextColumn(); ImGui::Text("%u", e.total);
            }
        }
        ImGui::EndTable();
    }
    ImGui::PopTextWrapPos();
}
} // namespace

void BindSettings() {
    using namespace local_vs_detail;
    const auto bind = [](const char* key, MenuValue value) { SettingsMenu::Bind(std::string("local_vs.") + key, std::move(value)); };
    const auto never = [] { return false; };
    const auto notRetroRewind = [] { return !RuntimeProduct::IsRetroRewind(); };
    bind("players", {.get = [] { return desiredCount.load(); }, .set = [](int to) { SetDesiredCount(to); }, .normal = 100, .low = 1, .high = int(PlayerSlots::kMaxPlayers),
                     .draw = DrawRacerCount, .waiting = RacersNeedRestart, .leave = KeepTypedRacers});
    MenuValue lapCount = NumberSetting(laps, "laps", 0, 0, 99);
    lapCount.shown = notRetroRewind;
    bind("laps", lapCount);
    MenuValue perLap = NumberSetting(lapKoPerLap, "lap_ko_per_lap", 0, 0, kMaxLapKoPerLap);
    perLap.shown = [] { return RuntimeProduct::IsRetroRewind() && ModBuild::HasKnownRetroRewindCode(); };
    bind("lap_ko_per_lap", perLap);
    bind("start_position", {.get = [] { return startPosition.load(); }, .set = SetStartPosition, .high = kRandomStart, .draw = DrawStartPosition});
    bind("cpu_difficulty", NumberSetting(cpuDifficulty, "cpu_difficulty", 0, 0, 5));
    bind("very_hard_boost", NumberSetting(veryHardBoost, "very_hard_boost", 40, 0, kMaxCpuBoost));
    bind("impossible_boost", NumberSetting(impossibleBoost, "impossible_boost", 80, 0, kMaxCpuBoost));
    bind("crowd", WordSetting(crowd, "crowd", kCrowdNames, kCrowdDefault));
    bind("careful_cpus", SwitchSetting(carefulCpus, "careful_cpus", false));
    MenuValue points = WordSetting(scoring, "scoring", scoringKeys, uint32_t(Scoring::Steps));
    points.note = ScoringNote;
    bind("scoring", points);
    bind("results", {.shown = HaveResults, .draw = DrawResults});
    bind("several_cores", {.get = [] { return KartWorkers::Allowed() ? 1 : 0; },
                           .set = [](int to) { KartWorkers::SetAllowed(to != 0); SaveSetting("several_cores", to != 0 ? "true" : "false"); }, .normal = 1});
    bind("finish_now", {.set = [](int) { finishRaceNow = true; }});

    bind("diverse_roster", SwitchSetting(diversity, "diverse_roster", true));
    bind("unlock_all", SwitchSetting(unlocks, "unlock_all", true));
    // Teams made of the kinds of racers (rivals.h) come first: then how many teams there are and how big is up to those.
    const auto byNumber = [] { return !Rivals::TeamsInMenuRaces(); };
    const auto byNumberNote = [] { return std::string(Rivals::TeamsInMenuRaces() ? "\"Team against team\" is on: its teams count instead." : ""); };
    bind("teams_by", {.get = TeamsBy, .set = SetTeamsBy, .high = 2, .live = byNumber, .note = byNumberNote});
    bind("teams", {.get = [] { return int(Teams::Count()); }, .set = [](int to) { Teams::SetCount(uint32_t(to)); }, .normal = 2, .low = 2, .high = int(Teams::kMaxTeams),
                   .shown = [] { return TeamsBy() == 0; }, .live = byNumber, .note = byNumberNote});
    bind("team_size", {.get = [] { return int(Teams::TeamSize()); }, .set = [](int to) { Teams::SetTeamSize(uint32_t(to)); }, .normal = 4, .low = 2, .high = 64,
                       .shown = [] { return TeamsBy() == 1; }, .live = byNumber, .changed = never, .note = byNumberNote});
    bind("team_sizes", {.shown = [] { return TeamsBy() == 2; }, .live = byNumber, .changed = never, .note = byNumberNote, .draw = DrawTeamSizes});
    bind("team_colour", {.get = [] { return Teams::PlayerColour() < Teams::kMaxTeams ? int(Teams::PlayerColour()) + 1 : 0; },
                         .set = [](int to) { Teams::SetPlayerColour(to == 0 ? Teams::kNoTeam : uint32_t(to - 1)); }, .high = int(Teams::kMaxTeams)});
    bind("team_scoring", {.get = [] { return Teams::ScoreByAverage() ? 0 : 1; }, .set = [](int to) { Teams::SetScoreByAverage(to == 0); }});
    bind("team_hits", {.get = [] { return Teams::TeamHits() ? 1 : 0; }, .set = [](int to) { Teams::SetTeamHits(to != 0); }, .normal = 1});
    bind("team_standings", {.shown = [] { return !Teams::LastStandings().empty(); }, .draw = DrawTeamStandings});

    MenuValue spread = WordSetting(itemDistribution, "item_distribution", itemKeys, uint32_t(ItemDistribution::Generous));
    spread.note = DistributionNote;
    bind("item_distribution", spread);
    bind("instant_boxes", SwitchSetting(instantBoxes, "instant_boxes", true));
    MenuValue cloud = SwitchSetting(megaCloud, "mega_cloud", false);
    cloud.shown = MegaCloudGame;
    bind("mega_cloud", cloud);
    bind("items_out", WordSetting(itemsOut, "items_out", kItemsOutNames, kItemsOutDefault));
    bind("item_cycler", WordSetting(itemCycler, "item_cycler", cyclerKeys, uint32_t(ItemCycler::Off)));

    bind("minimap", SwitchSetting(minimap, "minimap", true));
    bind("speedometer", SwitchSetting(speedometer, "speedometer", true));
    bind("racer_total", SwitchSetting(racerTotal, "racer_total", false));
    bind("plain_map", SwitchSetting(plainMap, "plain_map", false));
    bind("simple_place", SwitchSetting(simplePlace, "simple_place", false));
    bind("big_race_names", SwitchSetting(bigRaceNames, "big_race_names", false));
    bind("results_scroll", SwitchSetting(resultsScroll, "results_scroll", false));
    bind("warnings", WordSetting(itemWarnings, "warnings", warningKeys, uint32_t(Warnings::Nearest)));
    bind("place_sound", SwitchSetting(placeSound, "place_sound", true));
    bind("adaptive_30fps", SwitchSetting(adaptiveFps, "adaptive_30fps", false));
    // The right end, a step past the most racers there are, is never (0 in the file).
    static constexpr int kNever = int(PlayerSlots::kMaxPlayers) + 1;
    bind("half_pictures_from", {.get = [] { const int from = halfPicturesFrom.load(); return from == 0 ? kNever : std::max(from, 13); },
                                .set = [](int to) { halfPicturesFrom = to >= kNever ? 0 : to; SaveSetting("half_pictures_from", std::to_string(halfPicturesFrom.load())); },
                                .normal = kHalfPicturesFrom == 0 ? kNever : kHalfPicturesFrom, .low = 13, .high = kNever});
    bind("graphics_memory", {.get = [] { return GraphicsMemory(); },
                             .set = [](int to) {
                                 static constexpr std::array<const char*, 3> kModes{{"auto", "save", "full"}};
                                 GraphicsMemory() = to;
                                 SaveSetting("graphics_memory", RuntimeConfigFile::FormatString(kModes[size_t(to)]));
                             },
                             .high = 2});

    SettingsMenu::Bind("netplay.gp_races", {.get = [] { return int(Netplay::GpRacesSetting()); }, .set = [](int to) { Netplay::SetGpRacesSetting(uint32_t(to)); },
                                            .normal = int(Netplay::kWfcGpRaces), .low = 1, .high = int(Netplay::kWfcGpRacesMax)});
    FarCpu::BindSettings();
    Rivals::BindSettings();
    BaseSkins::BindSettings();
    MiiRacers::BindSettings();
    MyStuff::BindSettings();
    ItemSlots_BindSettings();
    ItemWaits::BindSettings();
}

// The stock position counter is a layout animation with twelve pictures, and the game's
// pictures may not be redistributed, so places past 12 are drawn here: slanted seven-segment
// digits with an outline, gold for the podium, shading to blue towards last. Everything is
// sized from the window height, so it stays sharp at any resolution.
namespace {
// Segments a b c d e f g per digit, the usual seven-segment layout.
constexpr std::array<uint8_t,10> kSegments{{0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F}};

void DrawSegmentDigit(ImDrawList* list, ImVec2 origin, float height, uint32_t digit, ImU32 fill, ImU32 outline) {
    const float w = height * 0.5f, t = height * 0.14f, slant = height * 0.12f;
    // Segment rectangles in a unit box (x right, y down, 0..1), slanted afterwards.
    struct Seg { float x0, y0, x1, y1; };
    const float h = 0.5f, tw = t / w, th = t / height;
    const Seg segs[7] = {{tw,0,1-tw,th},{1-tw,th,1,h-th/2},{1-tw,h+th/2,1,1-th},{tw,1-th,1-tw,1},
                         {0,h+th/2,tw,1-th},{0,th,tw,h-th/2},{tw,h-th/2,1-tw,h+th/2}};
    auto point = [&](float x, float y) { return ImVec2(origin.x + x*w + (1-y)*slant, origin.y + y*height); };
    for (int pass = 0; pass < 2; ++pass) {
        const float grow = pass == 0 ? t * 0.35f : 0.0f;
        for (int i = 0; i < 7; ++i) {
            if (!(kSegments[digit] >> i & 1)) continue;
            const Seg& g = segs[i];
            const float gx = grow / w, gy = grow / height;
            const ImVec2 q[4] = {point(g.x0-gx,g.y0-gy), point(g.x1+gx,g.y0-gy), point(g.x1+gx,g.y1+gy), point(g.x0-gx,g.y1+gy)};
            list->AddConvexPolyFilled(q, 4, pass == 0 ? outline : fill);
        }
    }
}

float DrawSegmentNumber(ImDrawList* list, ImVec2 origin, float height, uint32_t value, ImU32 fill, ImU32 outline) {
    char text[8];
    std::snprintf(text, sizeof text, "%u", value);
    for (const char* c = text; *c; ++c) {
        DrawSegmentDigit(list, origin, height, uint32_t(*c - '0'), fill, outline);
        origin.x += height * 0.72f;
    }
    return origin.x;
}
}

void DrawSpeedometer() {
    using namespace local_vs_detail;
    if (::HudSpeedometerNative()) return;  // the base game draws it in its own HUD (hud_speedometer.cpp)
    if (!speedometer.load() || NowMs() - hudSpeedTime.load() > 250 + 2 * hudStep.load()) return;
    const auto* vp = ImGui::GetMainViewport();
    ImDrawList* list = ImGui::GetForegroundDrawList();
    char text[32];
    std::snprintf(text, sizeof text, "%.0f", hudSpeed.load());
    const float size = vp->Size.y * 0.06f;
    ImFont* font = ImGui::GetFont();
    const ImVec2 at(vp->Pos.x + vp->Size.x * 0.04f, vp->Pos.y + vp->Size.y * 0.86f);
    for (int dx = -2; dx <= 2; dx += 2)
        for (int dy = -2; dy <= 2; dy += 2)
            if (dx || dy) list->AddText(font, size, ImVec2(at.x + dx, at.y + dy), IM_COL32(15, 15, 30, 235), text);
    list->AddText(font, size, at, IM_COL32(255, 255, 255, 255), text);
    const float w = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
    list->AddText(font, size * 0.45f, ImVec2(at.x + w + size * 0.15f, at.y + size * 0.48f), IM_COL32(230, 230, 230, 230), "speed");
}

// The sentence of Note: written on the game thread, drawn here. Its time runs from the first picture that shows it.
static std::mutex g_noteMutex;
static std::string g_note;
static bool g_noteNew = false;
constexpr double kNoteSeconds = 10.0;

void Note(std::string text) {
    std::lock_guard lock(g_noteMutex);
    g_note = std::move(text);
    g_noteNew = true;
}

void NoteCoinRacers() {
    Note("Coin Runners has 12 racers: with more it can crash.\nYour racer count stays for all other modes.");
}

static void DrawNote() {
    static double until = 0.0;
    std::lock_guard lock(g_noteMutex);
    if (g_note.empty()) return;
    const double now = ImGui::GetTime();
    if (std::exchange(g_noteNew, false)) until = now + kNoteSeconds;
    if (now >= until) {
        g_note.clear();
        return;
    }
    const auto* vp = ImGui::GetMainViewport();
    ImDrawList* list = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float size = vp->Size.y * 0.035f;
    const ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0.0f, g_note.c_str());
    const float middle = vp->Pos.x + vp->Size.x / 2, top = vp->Pos.y + vp->Size.y * 0.78f;
    list->AddRectFilled(ImVec2(middle - box.x / 2 - size / 2, top - size / 4), ImVec2(middle + box.x / 2 + size / 2, top + box.y + size / 4),
                        IM_COL32(15, 15, 30, 170), size / 4);
    float y = top;
    for (size_t at = 0; at <= g_note.size();) {
        const size_t end = std::min(g_note.find('\n', at), g_note.size());
        const std::string line = g_note.substr(at, end - at);
        list->AddText(font, size, ImVec2(middle - font->CalcTextSizeA(size, FLT_MAX, 0.0f, line.c_str()).x / 2, y), IM_COL32(235, 235, 235, 255), line.c_str());
        y += size;
        at = end + 1;
    }
}

// Coin Runners in the menu scenario's settings: a battle (mode 3) whose type (0 Balloon Battle) is the other one.
static bool CoinBattle(uint32_t menu) { return Memory::Read32(menu + 0xB50) == 3 && Memory::Read32(menu + 0xB58) != 0; }

uint32_t MenuRacers() {
    const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728)), racers = uint32_t(DesiredCount());
    return rd != 0 && CoinBattle(rd + 0xC10) ? std::min(racers, kCoinRacers) : racers;
}

void DrawHud() {
    using namespace local_vs_detail;
    DrawNote();
    DrawSpeedometer();
    const uint32_t packed=hudRank.load();
    if (!packed || NowMs()-hudTime.load()>250+2*hudStep.load()) return;
    const uint32_t rank = packed & 0xFFFF, count = packed >> 16;  // both up to 1024 (LocalVs_Rank_807f4a08)
    const auto* vp=ImGui::GetMainViewport();
    ImDrawList* list = ImGui::GetForegroundDrawList();
    if (hudIcons.load()) {  // the game's counter shows the place; keep the game speed readout
        const uint32_t rate = simulationRate.load();
        if (rate) {
            char speed[32];
            std::snprintf(speed, sizeof speed, "Game speed %u%%", rate*100/60);
            list->AddText(ImVec2(vp->Pos.x + vp->Size.x*0.96f - ImGui::CalcTextSize(speed).x, vp->Pos.y + vp->Size.y*0.95f),
                          IM_COL32(235,235,235,200), speed);
        }
        return;
    }
    const float big = vp->Size.y * 0.13f, small = big * 0.38f;
    // Gold for 1st to 3rd, then from white-blue to deep blue towards last.
    const float f = count > 1 ? float(rank - 1) / float(count - 1) : 0.0f;
    const ImU32 fill = rank <= 3 ? IM_COL32(255, 205, 40, 255)
        : IM_COL32(int(230 - 190*f), int(240 - 150*f), 255, 255);
    const ImU32 outline = IM_COL32(15, 15, 30, 235);
    // Where the game's counter stands: its foot at 93% of the height, over the speedometer (one drawn here is taller than the HUD's).
    const float foot = speedometer.load() && !::HudSpeedometerNative() ? 0.85f : 0.93f;
    const ImVec2 at(vp->Pos.x + vp->Size.x * 0.06f, vp->Pos.y + vp->Size.y * foot - big);
    const float end = DrawSegmentNumber(list, at, big, rank, fill, outline);
    // "/N" in small digits on the baseline.
    const ImVec2 slash0(end + small*0.25f, at.y + big), slash1(end + small*0.65f, at.y + big - small);
    list->AddLine(slash0, slash1, outline, small * 0.22f);
    list->AddLine(slash0, slash1, IM_COL32(235,235,235,255), small * 0.12f);
    DrawSegmentNumber(list, ImVec2(end + small*0.75f, at.y + big - small), small, count, IM_COL32(235,235,235,255), outline);
    // Game speed stays in a small corner readout.
    const uint32_t rate = simulationRate.load();
    if (rate) {
        char speed[32];
        std::snprintf(speed, sizeof speed, "Game speed %u%%", rate*100/60);
        list->AddText(ImVec2(vp->Pos.x + vp->Size.x*0.96f - ImGui::CalcTextSize(speed).x, vp->Pos.y + vp->Size.y*0.95f), IM_COL32(235,235,235,200), speed);
    }
}

// Opt-in integration exercise using real race objects, never enabled by a launcher.
void TestItems(CpuContext* ctx, uint32_t info) {
    static uint32_t observedInfo=0, lastFrame=0;
    static int64_t lastTime=0;
    const int64_t now=local_vs_detail::NowMs();
    const uint32_t frame=Memory::Read32(info+0x20);
    if (observedInfo!=info || frame<lastFrame || (Memory::Read32(0x809C1874)&1)) {
        observedInfo=info; lastFrame=frame; lastTime=now;
    } else if (now-lastTime>=1000) {
        local_vs_detail::simulationRate=uint32_t((frame-lastFrame)*1000/(now-lastTime));
        lastFrame=frame; lastTime=now;
    }
    // Tests: MKW100_TEST_POW=<race frame> fires a POW Block of the racer in last place there, with any number of racers.
    static const uint32_t powFrame = [] { const char* t = std::getenv("MKW100_TEST_POW"); return t ? uint32_t(std::strtoul(t, nullptr, 0)) : 0u; }();
    if (powFrame != 0 && frame == powFrame && Memory::Read32(info + 0x28) == 2 && BootRace::Scripted()) {
        const uint32_t manager = Memory::Read32(0x809C3660u), racers = local_vs_detail::RaceCount();
        uint32_t owner = 0;
        for (uint32_t i = 1, last = 0; i < racers; ++i) {
            const uint32_t place = WideBytes::Read(Memory::Read32(Memory::Read32(info + 0xC) + 4 * i) + 0x20);
            if (place > last) { last = place; owner = i; }
        }
        const CpuContext saved = *ctx;
        ctx->gpr[3] = manager; ctx->gpr[4] = owner;
        InvokeIndirectCpu(MKW_GADDR(807B1DB4), ctx);
        *ctx = saved;
        RT_LOGF("local-vs", "race frame %u: test POW from racer %u\n", frame, owner);
    }
    static const bool enabled=std::getenv("MKW100_TEST_ITEMS")!=nullptr;
    static bool fired=false;
    MKW_SAVE_STATE_OWN(observedInfo, lastFrame, fired);
    if (!enabled || !BootRace::Scripted() || fired || !local_vs_detail::ExpandedOffline() ||
        Memory::Read32(info+0x28)!=2 || Memory::Read32(info+0x20)<600) return;
    fired=true;
    const CpuContext saved=*ctx;
    const uint32_t count=local_vs_detail::RaceCount();
    ctx->gpr[3]=count-1;
    MKW_GUEST_FUNC(807B7C20)(ctx);
    *ctx=saved;
    const uint32_t manager=Memory::Read32(0x809C3660); // PAL PowMgr singleton
    const uint32_t players=Memory::Read32(info+0xC);
    uint32_t powOwner=12, worstPlace=0;
    for (uint32_t i=12;i<count;++i) {
        const uint32_t place=WideBytes::Read(Memory::Read32(players+4*i)+0x20);
        if (place>worstPlace) { worstPlace=place; powOwner=i; }
    }
    ctx->gpr[3]=manager; ctx->gpr[4]=powOwner;
    InvokeIndirectCpu(MKW_GADDR(807B1DB4),ctx); // exercise the patched entry, not the base translation
    *ctx=saved;
    RT_LOGF("local-vs", "mechanics test injected lightning from slot %u and POW from slot %u (place %u)\n",count-1,powOwner,worstPlace);
}

void PrepareRace(uint32_t rd) {
    using namespace local_vs_detail;
    const uint32_t lastFirstRaceStart = std::exchange(firstRaceStart, 0u);
    if (BootRace::Requested()) return; // keep the deterministic direct-boot instrument separate
    const uint32_t menu = rd + 0xC10;
    RT_LOGF("local-vs", "prepare: mode=%u type=%u flags=0x%X p0=%u p1=%u raceNumber=%u\n",
        Memory::Read32(menu+0xB50),Memory::Read32(menu+0xB54),Memory::Read32(menu+0xB70),
        Memory::Read32(Player(menu,0)+0x10),Memory::Read32(Player(menu,1)+0x10),Memory::Read8(menu+0xB6C));
    // Tests: MKW100_TEST_MENU_AUTO taps A through the menus, which picks 50cc; race 150cc instead
    // (settings +0x4, engine class: 0 50cc, 1 100cc, 2 150cc), or MKW100_TEST_MENU_CC's class.
    if (AutoDriver::MenuAuto()) {
        const char* cc = std::getenv("MKW100_TEST_MENU_CC");
        const uint32_t engineClass = cc ? std::min<uint32_t>(uint32_t(std::atoi(cc)), 2) : 2;
        Memory::Write32(menu+0xB4C, engineClass);
    }
    // The CPU row reads, by the game's stored option (vs_racers_option.cpp relabels the buttons):
    //   1P (3 buttons, 0-2):    Hard, Very Hard, Impossible
    //   2-4P (4 options, 0-3):  Normal, Hard, Very Hard, Impossible ("Off", the game's no-CPUs)
    // Very Hard and Impossible race Hard CPUs with ai_impossible.cpp's tables (tier 1 and 2); with
    // the stored option "Off" the slots the game left empty get CPUs.
    // Up to 8 local players: MKWii 8P Splitscreen makes slots 4-7 local in InitRace after this runs, and
    // its locals stay local in the menu scenario for the series' later races (the game's own are 0-3).
    uint32_t humans=0;
    for (uint32_t i=0;i<8;++i) humans += Memory::Read32(Player(menu,i)+0x10)==0;
    const uint32_t cpuOption=Memory::Read32(menu+0xB5C);
    // The game's own value is written back below (1 Normal, 2 Hard), and it is read again before
    // the race after the course intro and before every later race: read as the CPU row, Hard and
    // Very Hard became Impossible there (1P). The row's choice is kept from the series' first
    // course intro, or whenever the value is not the one written here (the rules page set it).
    static uint32_t written = ~0u;
    static uint32_t keptShown = 1;
    const bool fresh = cpuOption != written || (Memory::Read8(menu+0xB6C) == 0 && Memory::Read32(menu+0xB54) == 5);
    if (fresh) keptShown = humans<=1 ? std::min<uint32_t>(cpuOption, 2) + 1 : std::min<uint32_t>(cpuOption, 3);
    // shown: 0 Normal, 1 Hard, 2 Very Hard, 3 Impossible
    const uint32_t shown = keptShown;
    cpuTier = shown >= 2 ? int(shown) - 1 : 0;
    uint32_t engine = shown == 0 ? 1u : 2u;  // the game's value: 0 Easy, 1 Normal, 2 Hard
    // F10 "CPU difficulty" overrides the row: 1 Easy, 2 Normal, 3 Hard, 4 Very Hard, 5 Impossible.
    if (const int f10 = cpuDifficulty.load(); f10 > 0) {
        engine = uint32_t(std::min(f10 - 1, 2));
        cpuTier = std::max(f10 - 3, 0);
    }
    Memory::Write32(menu+0xB5C, engine);
    written = engine;
    if (cpuTier.load() > 0) {
        const uint32_t base=Memory::Read32(Player(menu,0)+0xC);
        for (uint32_t i=1;i<12;++i) {
            const uint32_t p=Player(menu,i);
            if (Memory::Read32(p+0x10)!=5) continue;
            const uint32_t character=(base+i)%24;
            Memory::Write32(p+0x10,1); Memory::Write32(p+0xC,character); Memory::Write32(p+8,weights[character]);
        }
        RT_LOGF("local-vs", "%s CPUs this race\n", cpuTier.load() == 2 ? "impossible" : "very hard");
    }
    const uint32_t gameType=Memory::Read32(menu+0xB54);
    const uint32_t firstType=Memory::Read32(Player(menu,0)+0x10);
    const bool preview=gameType==5;
    // 1-8 local players (slots 0..humans-1, type 0), the rest CPUs or empty: split screen too.
    const uint32_t locals = std::max<uint32_t>(humans, 1);
    bool solo = firstType == 0 || (preview && firstType == 1);
    for (uint32_t i=locals;i<12;++i) solo = solo && Memory::Read32(Player(menu,i)+0x10) != 0;
    // Offline VS, solo or Team VS (past 12 racers teams.cpp takes it over after InitRace).
    const bool teamVs = (Memory::Read32(menu+0xB70)&2)!=0;
    // Offline GP, VS or battle (gameMode 0, 1, 3: battles are always red/blue teams; balloon_battle.cpp).
    const uint32_t mode = Memory::Read32(menu+0xB50);
    const bool eligible = solo && (mode==0 || mode==1 || mode==3) && (gameType==0 || preview);
    // Retro Rewind's "restart race" restarts the race scene with the same scenario and no course
    // intro: restarting a series' first race looks like a new series (race 0 again). It keeps the
    // series' deal, or the race waited for karts of a new roster the intro never loaded (freeze).
    // Only the same kind of race again: a VS or Balloon Battle after Coin Runners has its own racer count.
    static bool lastWasFirstRace = false;
    static uint32_t lastKind = 0;
    const bool coin = CoinBattle(menu);
    const uint32_t kind = mode * 2 + (coin ? 1 : 0);
    const bool restart = lastWasFirstRace && kind == lastKind && !preview && Memory::Read8(menu+0xB6C)==0 && seriesCount!=0;
    lastKind = kind;
    lastWasFirstRace = eligible && !preview && Memory::Read8(menu+0xB6C)==0;
    if (!eligible) {
        for (uint32_t i=12;i<PlayerSlots::Capacity();++i) Memory::Write32(Player(menu,i)+0x10,5);
        seriesCount=0;
        return;
    }
    if (restart) {
        firstRaceStart = lastFirstRaceStart;
        RT_LOGF("local-vs", "race restarted: series %u keeps its roster\n", seriesId.load());
    }
    const bool first = !restart && (Memory::Read8(menu+0xB6C)==0 || seriesCount==0);
    if (first) {
        seriesCount=uint32_t(LocalVs::DesiredCount());
        // Every local player races: with fewer racers than players the slots past the count were
        // emptied below (4 players with Racers on 2 raced as 2 players). The section's count too:
        // the course intro may not have the players in its slots yet, and it loads the karts.
        const uint32_t players = std::max({locals, std::min<uint32_t>(SectionLocalPlayers(), 4),
                                           std::min<uint32_t>(SplitScreen8::MenuLocals(), 8)});
        if (seriesCount < players) {
            RT_LOGF("local-vs", "%u local players: %u racers instead of %u\n", players, players, seriesCount);
            seriesCount = players;
        }
        // 5-8 local players (MKWii 8P Splitscreen): at most SplitScreen8::kWideMaxRacers racers.
        if (SplitScreen8::MenuLocals() > 4 && seriesCount > SplitScreen8::kWideMaxRacers) {
            RT_LOGF("local-vs", "%u local players: %u racers instead of %u\n", SplitScreen8::MenuLocals(),
                    unsigned(SplitScreen8::kWideMaxRacers), seriesCount);
            seriesCount=SplitScreen8::kWideMaxRacers;
        }
        const bool held = coin && seriesCount > kCoinRacers;
        if (held) {
            RT_LOGF("local-vs", "Coin Runners: %u racers instead of %u\n", kCoinRacers, seriesCount);
            seriesCount = kCoinRacers;
        }
        { std::lock_guard lock(standingsMutex); standings.clear(); }
        // The course intro (gameType 5) and the race after it are both race 0 and the intro loads
        // the karts: the race keeps the intro's deal, or it waited for karts never loaded (black
        // screen after the intro).
        static bool rosterDealtInPreview = false;
        if (held && (!rosterDealtInPreview || preview)) NoteCoinRacers();  // once, not again after the intro
        if (!rosterDealtInPreview || preview) DealSeriesRoster(locals, seriesCount);
        rosterDealtInPreview = preview;
    }
    for (uint32_t i=0;i<PlayerSlots::Capacity();++i) {
        const uint32_t p=Player(menu,i);
        Memory::Write32(p+0x10, i>=seriesCount ? 5 : i==0 ? firstType : i<locals ? Memory::Read32(p+0x10) : 1);
        if (i>=locals && i<seriesCount && (diversity.load() || seriesRivals || i>=12)) {
            // The series' deal (DealSeriesRoster); any vehicle of the character's weight, battles
            // too: a vehicle without team-coloured archives loads its normal one there
            // (LocalVs_BattleKartArchive below).
            const uint32_t character=seriesCharacter[i];
            const uint32_t vehicle = weights[character]+3*seriesVehicle[i];
            Memory::Write32(p+0xC,character); Memory::Write32(p+8,vehicle);
        }
        if (first) {
            Memory::Write16(p+0xD8,0); Memory::Write16(p+0xDA,0);
            WideBytes::Write(p+0xE1, i<seriesCount ? seriesCount-i : 0);
            WideBytes::Write(p+0xE2, i<seriesCount ? seriesCount-i : 0);
        }
    }
    if (first && startPosition.load() != 0) {
        firstRaceStart = uint32_t(startPosition.load());
        if (firstRaceStart == uint32_t(kRandomStart)) {
            std::mt19937 random(uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
            firstRaceStart = std::uniform_int_distribution<uint32_t>(1, seriesCount)(random);
        }
    }
    // The course preview (gameType 5) and the battle after it are both race 0: the preview's deal
    // stands, or karts (loaded with the preview's colours) and balloons (the battle's) disagreed.
    static bool battleDealtInPreview = false;
    const bool keepPreviewDeal = (battleDealtInPreview && !preview) || restart;
    battleDealtInPreview = false;
    if (teamVs && mode==3 && seriesCount>12 && first && !keepPreviewDeal) {
        battleDealtInPreview = preview;
        // Battle past 12: red/blue by the battle settings (Teams::BattleRedFor, BattleTeamChoice).
        const uint32_t choice=Teams::BattleTeamChoice();
        const uint32_t dealt=Memory::Read32(Player(menu,0)+0xCC);
        const uint32_t mine=choice==1 ? 0 : choice==2 ? 1 : (dealt<2 ? dealt : 0);
        const uint32_t red=Teams::BattleRedFor(seriesCount);
        // Players 2-4 keep the red/blue they picked on the game's team screen.
        uint32_t redHumans=mine==0 ? 1 : 0;
        for (uint32_t h=1;h<locals;++h) redHumans += Memory::Read32(Player(menu,h)+0xCC)==0;
        std::vector<uint32_t> cpus(seriesCount-locals);
        std::iota(cpus.begin(),cpus.end(),locals);
        std::mt19937 random(uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::shuffle(cpus.begin(),cpus.end(),random);
        const uint32_t redCpus=std::min<uint32_t>(uint32_t(cpus.size()), red>redHumans ? red-redHumans : 0);
        Memory::Write32(Player(menu,0)+0xCC,mine);
        for (uint32_t k=0;k<cpus.size();++k) Memory::Write32(Player(menu,cpus[k])+0xCC,k<redCpus ? 0 : 1);
        RT_LOGF("local-vs", "battle teams: red %u blue %u (you %s)\n", redCpus+redHumans, seriesCount-redCpus-redHumans,
                mine==0 ? "red" : "blue");
    } else if (teamVs && mode==3 && seriesCount>12) {
        // Later battles of the series, and the battle after its preview, keep the teams dealt first.
    } else if (teamVs) {
        // The team page assigns the first 12; the rest join whichever team is smaller.
        uint32_t size[2] = {0, 0};
        for (uint32_t i=0;i<12 && i<seriesCount;++i) { const uint32_t t=Memory::Read32(Player(menu,i)+0xCC); if (t<2) ++size[t]; }
        for (uint32_t i=12;i<seriesCount;++i) {
            const uint32_t t = size[0] <= size[1] ? 0 : 1;
            Memory::Write32(Player(menu,i)+0xCC,t); ++size[t];
        }
        RT_LOGF("local-vs", "team vs: red %u blue %u\n", size[0], size[1]);
    }
    RT_LOGF("local-vs", "menu race: course=0x%02X racers=%u raceNumber=%u humanCharacter=%u series=%u\n",
            Memory::Read32(menu+0xB48),seriesCount,Memory::Read8(menu+0xB6C),Memory::Read32(Player(menu,0)+0xC),
            seriesId.load());
}
}

namespace {
// Your start position in the series' first race (F10): you swap grid places with the racer there. It
// has to wait until the game has set the race up: Scenario::InitRace (0x8052FCD4) gives every racer of
// race 1 its place itself, racer i the place count - i, so you started last whatever PrepareRace had
// written before it (a 10240-racer GP set to 5120, 23.12.2026).
void PlaceInFirstRace(uint32_t race) {
    using namespace local_vs_detail;
    const uint32_t count = RaceCount();
    if (firstRaceStart == 0 || count < 2 || count > PlayerSlots::kMaxPlayers) return;
    const uint32_t want = std::min(firstRaceStart, count);
    const uint32_t me = Player(race, 0), mine = WideBytes::Read(me + 0xE1);
    for (uint32_t i = 1; i < count && mine != want; ++i) {
        const uint32_t them = Player(race, i);
        if (WideBytes::Read(them + 0xE1) != want) continue;
        WideBytes::Write(me + 0xE1, want);
        WideBytes::Write(them + 0xE1, mine);
        break;
    }
    RT_LOGF("local-vs", "start position: you start %u of %u\n", WideBytes::Read(me + 0xE1), count);
}
} // namespace

// GP: between races the game recomputes each racer's start position (race scenario player +0xE1)
// from the cup points, for racers 0-11 only; the rest kept their first-race value and collided
// with those (race_positions.cpp: "racer 13 has rank 11 of 24"). Past 12 every racer's start
// position is set here instead: by series total (+0xDA), ties by the last race's place (+0xE2).
namespace LocalVs {
void AfterInitRace(uint32_t rd) {
    using namespace local_vs_detail;
    const uint32_t race = rd + 0x20;
    const uint32_t gameMode = Memory::Read32(race + 0xB50);  // 0 GP, 1 VS
    if (Memory::Read8(race + 0xB6C) == 0) {
        if (gameMode <= 1) PlaceInFirstRace(race);
        return;
    }
    if (gameMode != 0) return;
    const uint32_t count = RaceCount();
    if (count <= 12 || count > PlayerSlots::kMaxPlayers) return;
    std::vector<uint32_t> order(count);
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        const uint32_t ta = SeriesTotal(a, Memory::Read16(Player(race, a) + 0xDA)), tb = SeriesTotal(b, Memory::Read16(Player(race, b) + 0xDA));
        if (ta != tb) return ta > tb;
        return WideBytes::Read(Player(race, a) + 0xE2) < WideBytes::Read(Player(race, b) + 0xE2);
    });
    for (uint32_t k = 0; k < count; ++k) WideBytes::Write(Player(race, order[k]) + 0xE1, k + 1);
    RT_LOGF("local-vs", "gp grid: %u racers by standings (leader racer %u)\n", count, order[0]);
}
} // namespace LocalVs

// The vanilla function has a 12-entry stack array and indexes pointsRoom[12][12].
// Never call it for expanded offline VS, even to repair the result afterward.
// Offline battle (mode 3) past 12 racers went to the vanilla function too: its u16 array of 12 at
// sp+8 ran over the saved r14-r31 (120 racers: BattleLeaderboardTotal::FillRows returned with r29 = 0
// and Page::Activate called through *(0 + 0x38), right after the battle totals page). Done here as
// the vanilla battle path: total = previous + battle score, the place kept, the rating clamped.
namespace {
bool ExpandedOfflineBattle() {
    using namespace local_vs_detail;
    const auto rd = Memory::Read32(MKW_GADDR(809BD728));
    return rd && RaceCount() > 12 && RaceCount() <= PlayerSlots::kMaxPlayers &&
           Memory::Read32(rd + 0x20 + 0xB50) == 3 && Memory::Read32(rd + 0x20 + 0xB54) == 0;
}

// The after-race and standings pages past 12 racers. A stock battle has pages of its own, but Retro Rewind shows a battle without teams
// on these two. The game's own standings page makes room for its 12 rows and then writes one for every racer, over the list of its row
// controls: 60 and 160 racers, crash "Missing indirect jump target" (issue 47).
bool ExpandedResults() { return local_vs_detail::ExpandedOffline() || ExpandedOfflineBattle(); }
} // namespace

// Between races RacedataScenario::AdvanceRace (0x8052E770) counts the race number up and, for each
// racer, makes the total the previous score (+0xDA -> +0xD8) and the last place the next start
// position (+0xE2 -> +0xE1): unrolled for players 0-11 only. Past 12 the other racers' previous
// score stayed 0, and UpdatePoints (total = previous + earned) showed their totals of race 2 on as
// if the series started then. The rest of the slots are done here the same way.
extern "C" void LocalVs_AdvanceRace_8052e770(CpuContext* ctx) {
    const uint32_t scenario = ctx->gpr[3];
    MKW_GUEST_NEXT(8052E770)(ctx);
    if (Memory::Read32(MKW_GADDR(809BD728)) == 0) return;
    for (uint32_t i = 12; i < PlayerSlots::Capacity(); ++i) {
        const uint32_t p = local_vs_detail::Player(scenario, i);
        WideBytes::Write(p + 0xE1, WideBytes::Read(p + 0xE2));  // places past 255 (racers-1024)
        Memory::Write16(p + 0xD8, Memory::Read16(p + 0xDA));
    }
    LocalVs::AdvanceSeriesTotals();
}
REGISTER_NATIVE_WRAPPER_AS(0x8052E770, LocalVs_AdvanceRace_8052e770, "LocalVs_AdvanceRace_8052e770");

// Worldwide (Netplay::VrRace): the race scores VR, as the game's online modes do in UpdatePoints, but
// past 9999 (netplay_vr.h, docs/mkw100/netplay.md "VR past 9999"): up to 1,000,000, Retro Rewind's
// spline for every pair of racers (the stock pairwise functions 0x8052D118 / 0x8052D1C0 read the u16
// Rating and stop at 9999), scaled past 12 racers by sqrt(11 / (racers - 1)). The winner gains at
// least 1. Every game has the same VRs (the host's Start) and places, so the same changes. The
// results pages show VR before, the change and VR after from the rows (u32: FillScore prints up to 7
// digits); the menu scenario's u16 fields (+0xD8, +0xDA, the Rating at +0xE4 / +0xE8) get at most
// 9999, as the stock code expects. Once per race: this function runs again from the results page.
namespace {
void ScoreVr(CpuContext* ctx, uint32_t menu, uint32_t rd, uint32_t info, std::vector<local_vs_detail::Entry>& rows) {
    using namespace local_vs_detail;
    (void)ctx; (void)rd;
    static uint64_t scored = 0;
    static std::vector<std::pair<uint32_t, int32_t>> result;  // VR before, change
    MKW_SAVE_STATE_OWN(scored, result);
    // The room's race number: the scenario's stayed the same between the room's races (wfc15-vr).
    const uint64_t key = (uint64_t(info) << 32) | Netplay::RoomRace();
    if (key != scored || result.size() != rows.size()) {
        scored = key;
        result.assign(rows.size(), {0, 0});
        std::vector<uint32_t> vrs(rows.size(), NetplayVr::kStartVr), places(rows.size(), 0);
        for (const Entry& e : rows) {
            if (e.id >= rows.size()) continue;
            vrs[e.id] = Netplay::RacerVr(e.id);
            places[e.id] = e.place;
            result[e.id].first = vrs[e.id];
        }
        for (const Entry& e : rows) {
            if (e.id < rows.size()) result[e.id].second = NetplayVr::Change(vrs, places, e.id);
        }
        const uint32_t own = Netplay::LocalSlot();
        if (own < result.size()) {
            const auto& [before, change] = result[own];
            Netplay::SetOwnVr(NetplayVr::Clamp(int64_t(before) + change));
        }
        for (const Entry& e : rows) {
            if (e.id >= rows.size() || (!Netplay::IsRemoteHuman(e.id) && e.id != own)) continue;
            RT_LOGF("local-vs", "worldwide: racer %u place %u, VR %u -> %u (%+d), %zu racers\n", e.id, e.place,
                    result[e.id].first, NetplayVr::Clamp(int64_t(result[e.id].first) + result[e.id].second),
                    result[e.id].second, rows.size());
        }
    }
    for (Entry& e : rows) {
        if (e.id >= result.size()) continue;
        const auto& [before, change] = result[e.id];
        const uint32_t after = NetplayVr::Clamp(int64_t(before) + change);
        const uint32_t p = Player(menu, e.id);
        Memory::Write16(p + 0xD8, NetplayVr::LicenceVr(before));
        Memory::Write16(p + 0xDA, NetplayVr::LicenceVr(after));
        Memory::Write16(p + 0xE8, NetplayVr::LicenceVr(after));
        e.earned = uint32_t(int32_t(after) - int32_t(before));  // signed, as the "+N" message (1315) shows it
        e.total = after;
    }
}
} // namespace

extern "C" void LocalVs_UpdatePoints_8052e950(CpuContext* ctx) {
    using namespace local_vs_detail;
    if (ExpandedOfflineBattle() && Memory::Read32(ctx->gpr[3] + 0xB54) == 0) {
        const uint32_t menu = ctx->gpr[3];
        const uint32_t infos = Memory::Read32(Memory::Read32(MKW_GADDR(809BD730)) + 0xC);
        const uint32_t count = RaceCount();
        std::vector<Entry> rows;  // for ExpandedResults' pages
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t p = Player(menu, i), info = Memory::Read32(infos + 4 * i);
            const uint32_t place = WideBytes::Read(info + 0x20);
            if (place != 0) {
                WideBytes::Write(p + 0xE2, place);
                Memory::Write16(p + 0xDA, uint16_t(Memory::Read16(p + 0xD8) + Memory::Read16(info + 0x22)));
            }
            const uint32_t rating = Memory::Read16(p + 0xE8);  // RKSYS::Rating::AddPoints(+0xE4, 0)
            Memory::Write16(p + 0xE8, uint16_t(std::clamp(rating, 1u, 9999u)));
            const uint32_t before = Memory::Read16(p + 0xD8), total = Memory::Read16(p + 0xDA);
            rows.push_back({i, Memory::Read32(p + 0xC), place != 0 ? place : count, total - before, total});
        }
        std::stable_sort(rows.begin(), rows.end(), [](const Entry& a, const Entry& b) { return a.place < b.place; });
        { std::lock_guard lock(standingsMutex); standings = std::move(rows); }
        RT_LOGF("local-vs", "battle: scored %u racers without the vanilla 12-entry array\n", count);
        return;
    }
    if (!ExpandedOffline()) { MKW_GUEST_NEXT(8052E950)(ctx); return; }
    const uint32_t menu=ctx->gpr[3], rd=Memory::Read32(MKW_GADDR(809BD728));
    const uint32_t info=Memory::Read32(MKW_GADDR(809BD730));
    const uint32_t infos=Memory::Read32(info+0xC), count=RaceCount();
    std::vector<Entry> rows;
    for (uint32_t i=0;i<count;++i) {
        const uint32_t p=Player(menu,i), raceP=Player(rd+0x20,i);
        const uint32_t place=WideBytes::Read(Memory::Read32(infos+4*i)+0x20);
        // MKW100_TEST_POINTS=<n> (tests): n times the points, for the room of the results' numbers.
        static const uint32_t testPoints=[] { const char* t=std::getenv("MKW100_TEST_POINTS"); return t ? uint32_t(std::max(1,std::atoi(t))) : 1u; }();
        const uint32_t earned=LocalVs::PointsFor(place,count)*testPoints;
        const uint32_t previous=LocalVs::PointsBefore(i,Memory::Read16(raceP+0xD8));
        const uint32_t total=previous+earned;
        LocalVs::KeepPoints(i,previous,total);
        Memory::Write16(p+0xD8,uint16_t(std::min(LocalVs::kFieldFull,previous)));
        Memory::Write16(p+0xDA,uint16_t(std::min(LocalVs::kFieldFull,total)));
        WideBytes::Write(p+0xE2,place);  // places past 255 (racers-1024): the next start rank
        rows.push_back({i,Memory::Read32(raceP+0xC),place,earned,total});
    }
    if (Netplay::VrRace()) ScoreVr(ctx, menu, rd, info, rows);
    std::stable_sort(rows.begin(),rows.end(),[](const Entry& a,const Entry& b){return a.place<b.place;});
    { std::lock_guard lock(standingsMutex); standings=std::move(rows); }
    RT_LOGF("local-vs", "scored %u racers without vanilla 12-player table\n",count);
    {
        std::string line;
        { std::lock_guard lock(standingsMutex); for (size_t n = 0; n < standings.size() && n < 24; ++n) line += " " + std::to_string(standings[n].earned) + "=" + std::to_string(standings[n].total); }
        RT_LOGF("local-vs", "points by place, this race=total:%s\n", line.c_str());
    }
    if (Teams::Active()) {
        std::vector<std::pair<uint32_t, uint32_t>> totals;
        { std::lock_guard lock(standingsMutex); for (const auto& e : standings) totals.emplace_back(e.id, e.total); }
        Teams::SetStandings(Teams::Rank(totals));
        Teams::Log("series totals", totals);
    }
    // GP: the game ends UpdatePoints by adding each human racer's driving score for the race
    // (RaceinfoPlayer::ComputeGPRank 0x805368F8, into +0xDE; docs/mkw100/gp-rank.md). Without it
    // the GP rank past 12 racers had no driving score at all.
    // This function also runs again from the results page (LocalVs_UpdateRows); the score adds, so
    // once per race (Raceinfo instance and race number).
    static uint64_t scoredRace = 0;
    MKW_SAVE_STATE_OWN(scoredRace);
    const uint64_t raceKey = (uint64_t(info) << 8) | Memory::Read8(rd + 0x20 + 0xB6C);
    if (Memory::Read32(rd + 0x20 + 0xB50) == 0 && raceKey != scoredRace) {
        scoredRace = raceKey;
        const CpuContext saved = *ctx;
        for (uint32_t i = 0; i < count; ++i) {
            if (Memory::Read32(rd + MKW100_PlayerSlotOffset(i) + 0x38) != 0) continue;  // humans only, as the game
            *ctx = saved;
            ctx->gpr[3] = Memory::Read32(infos + 4 * i);
            InvokeIndirectCpu(MKW_GADDR(805368F8), ctx);
        }
        *ctx = saved;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8052E950, LocalVs_UpdatePoints_8052e950, "LocalVs_UpdatePoints_8052e950");

// Only twelve native rows exist; the pages below scroll a 12-row window over the whole field.
extern "C" void LocalVs_RowCount_8085c4f4(CpuContext* ctx) {
    MKW_GUEST_NEXT(8085C4F4)(ctx);
    ctx->gpr[3]=std::min(ctx->gpr[3],12u);
}
REGISTER_NATIVE_WRAPPER_AS(0x8085C4F4, LocalVs_RowCount_8085c4f4, "LocalVs_RowCount_8085c4f4");

// Text::PaneHandler::Init(handler, text box) makes room for as many characters as the text box's own buffer holds (its size in
// bytes at +0xFC). The results rows' "+N" box ("get_point") holds five: the winner of 10240 racers gets 12800 points and showed
// "+1280" (23.12.2026). Past 255 racers it gets room for eight.
extern "C" void LocalVs_TextRoom_805cdbe4(CpuContext* ctx) {
    constexpr uint32_t kPaneName = 0xBC, kBufferBytes = 0xFC;  // nw4r::lyt::Pane, TextBox
    constexpr uint16_t kRoom = 2 * (8 + 1);                    // with the terminator
    const uint32_t box = ctx->gpr[4];
    const uint16_t bytes = Memory::Read16(box + kBufferBytes);
    bool points = bytes != 0 && bytes < kRoom && local_vs_detail::ExpandedOffline() && local_vs_detail::RaceCount() > 255;
    constexpr char kName[] = "get_point";
    for (uint32_t i = 0; points && i < sizeof kName; ++i) points = Memory::Read8(box + kPaneName + i) == uint8_t(kName[i]);
    if (points) Memory::Write16(box + kBufferBytes, kRoom);
    MKW_GUEST_NEXT(805CDBE4)(ctx);
    if (points) Memory::Write16(box + kBufferBytes, bytes);
}
REGISTER_NATIVE_WRAPPER_AS(0x805CDBE4, LocalVs_TextRoom_805cdbe4, "LocalVs_TextRoom_805cdbe4");

// Scrolling results. Both leaderboard pages (after each race: GPVSLeaderboardUpdate, by place;
// series standings: GPVSLeaderboardTotal, by total) keep the game's 12 CtrlRaceResult rows and
// show a 12-row window of the whole field. Up/down on the D-pad or the stick moves the window a row
// (holding repeats, faster after a second), D-pad left/right a page; the view opens around the local
// player. Every controller works: the game puts the D-pad of a Wii Remote (held sideways), a Nunchuk's
// remote, a Classic/Pro Controller and a GameCube pad, and with them a PC pad or the keyboard, into the
// same UIState actions (0x8051FBE0, 0x8051FA7C, 0x8051F410, 0x805201B0). Rows come from this
// race's scoring (standings: place, points earned, total), not Raceinfo's place table. A scroll
// refills place, final total and name or time only: re-arming a row's score animation or the
// page's frame counter (+0x44) meets the page's end condition and leaves the page. Places past 12
// have no message (BMG 1300 + place covers 1st..12th), so their place text box gets a runtime
// message, "13th", "21st", ... in 12th's font (custom_messages.cpp); text set directly is lost,
// the row's message holder re-applies its message when drawn. The "+N" box (get_point) is set
// with message 1315 and the racer's points on every fill: FillScoreDiff only runs on the first
// fill, because re-arming its animation ends the page.
//
// How long a page stays: Leaderboard::AfterControlUpdate (0x8085C0C4) ends it on the frame its
// state's frame counter (+0x1C) equals its duration (+0x44, 600 frames: 10 s); A ends it at once.
// 10 s showed about 800 of 4096 racers (the user's race, 22.12.2026). Past 12 racers a page stays
// kPageSeconds, counted again from each scroll, in real time: a big field runs at a few frames a
// second. Online the room's results clock decides (netplay.cpp kNetplayResultsTime) and the pages
// keep the game's time.
namespace results_scroll {
constexpr uint32_t kRows = 12;
constexpr uint32_t kStateFrames = 0x1C, kDuration = 0x44;  // Page: frames in this state; Leaderboard: its length
constexpr float kPageSeconds = 60.0f;
constexpr uint32_t kPositionPane = 0x808AA470;  // "position", CtrlRaceResult's place text box
constexpr uint32_t kGetPointPane = 0x808AF204;  // "get_point", hidden on the standings page
constexpr uint32_t kNumberMessage = 1313;       // FillScore's style message ("pts")
constexpr uint32_t kVrMessage = 1343;           // "VR", as WWLeaderboardUpdate::FillRows (1344: BR)
constexpr uint32_t kOnlineVs = 8;               // Racedata game mode: online VS
constexpr uint32_t kIntegerMessage = 1314;      // Race.bmg: just integer 0 (the score's number)
constexpr uint32_t kPointsPane = 0x808AA416;     // "get_point", the "+N" text box
constexpr uint32_t kSignedMessage = 1315;       // Race.bmg: signed integer 0 ("+N")
constexpr uint32_t kNamePane = 0x808AA39F;       // "player_name"
uint32_t page = 0;       // the leaderboard page being scrolled, 0 when none
bool standingsPage = false;
uint32_t offset = 0;
uint32_t count = 0;
using Clock = std::chrono::steady_clock;
Clock::time_point keptSince{};   // the page opened, or was scrolled last
Clock::time_point heldSince{};   // the stick is held since then; none when it is let go
Clock::time_point lastFrame{};
float heldRows = 0;              // rows a held stick still has to move
bool expired = false;            // the page's time is up
// By itself, in frames of the game, so that a recorded video shows it smoothly however slow the race is: a look at the own place, up
// through the field, slower towards the top, and a look at the winner.
constexpr uint32_t kRollWait = 180, kRollTop = 300;
uint32_t rollFrames = 0, rollTopFrames = 0;
double rollRows = 0;
bool rollDone = false;
bool teamsSeen = false;          // a recording of a team race: the page with the teams' averages was up long enough
bool rollDown = false;           // the own place is at the top already: down to the last one instead
// Pulsar packs: the pad whose D-pad moves the list, and for how many more of its updates (HideListDpad).
uint32_t listPad = 0, listPadUpdates = 0;
std::array<uint32_t, 12> rowPlayer{};  // racer shown in each row, for the team tint re-applied each frame
MKW_SAVE_STATE(page, standingsPage, offset, count, keptSince, heldSince, lastFrame, heldRows, expired, rollFrames, rollTopFrames, rollRows,
               rollDone, teamsSeen, rollDown, listPad, listPadUpdates, rowPlayer);

// Names or finish times on the page after a VS race, for any number of racers and with the game's own 12 rows too: L or R (minus on a
// Wii Remote or Nunchuk) switches, and the choice stays for the next races. Grand Prix always shows times. Retro Rewind has the same
// switch with the D-pad as well, but begins with names again on every page: its rows are filled again here, so that the choice stays.
// Its KO races, where rows say who is out, its online races and every other pack keep the pack's own switch alone.
bool showTimes = false;
uint32_t switchPage = 0, switchVtable = 0;  // the page whose rows can switch, 0 when none
uint32_t switchRows = 0;
uint32_t switchRefill = 0;                  // frames its rows are still filled again: a pack fills them too, before or after
constexpr uint32_t kSwitchFrames = 300;     // a page of the game's own stays at least so long after a switch
MKW_SAVE_STATE(switchPage, switchVtable, switchRows, switchRefill);

uint32_t Control(uint32_t pg, uint32_t row) { return Memory::Read32(Memory::Read32(pg + 0x1A0) + 4 * row); }

void Call(CpuContext* ctx, const CpuContext& saved, uint32_t fn, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0,
          uint32_t r6 = 0) {
    *ctx = saved;
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6;
    InvokeIndirectCpu(fn, ctx);
}

// LayoutUIControl::SetTextBoxMessage(control, pane, bmg, info) with intToPass[0] = value; the
// Text::Info sits below the caller's stack (the message holder copies it, as FillScore's does).
void SetPaneMessage(CpuContext* ctx, const CpuContext& saved, uint32_t control, uint32_t pane, uint32_t bmg,
                    uint32_t value) {
    const uint32_t info = (saved.gpr[1] - 0x200) & ~0xFu;
    for (uint32_t i = 0; i < 0xC4; i += 4) Memory::Write32(info + i, 0);
    Memory::Write32(info, value);
    *ctx = saved;
    ctx->gpr[1] = info - 0x80;
    ctx->gpr[3] = control; ctx->gpr[4] = pane; ctx->gpr[5] = bmg; ctx->gpr[6] = info;
    InvokeIndirectCpu(0x8063DCBC, ctx);
}

// CtrlRaceResult::Fill(control, place, player) with the place text set for any place.
void FillPlace(CpuContext* ctx, const CpuContext& saved, uint32_t control, uint32_t place, uint32_t player) {
    Call(ctx, saved, 0x807F5FEC, control, std::min(place, kRows), player);
    if (place <= kRows) return;
    const uint32_t ordinal = CustomMessages::PlaceBmg(place);
    SetPaneMessage(ctx, saved, control, kPositionPane, ordinal ? ordinal : kIntegerMessage, place);
}

std::vector<local_vs_detail::Entry> StandingsByPlace() {
    std::vector<local_vs_detail::Entry> rows;
    { std::lock_guard lock(local_vs_detail::standingsMutex); rows = local_vs_detail::standings; }
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.place < b.place; });
    return rows;
}

constexpr uint32_t kFillName = 0x807F52F4, kFillFinishTime = 0x807F595C;  // CtrlRaceResult: each empties the other's text box
// The rows' point count-up (CtrlRaceResult::OnUpdate), floats: +384 still to count, +388 the
// step a frame, +392 the shown value x10; +396 (int) the target x10.
constexpr uint32_t kCountLeft = 384, kCountStep = 388, kCountShown = 392, kCountTarget = 396;
constexpr float kLongestCount = 75;  // pictures, the +15 of a win against eleven at 0.2 points a picture

// A row of the after-race page: place, score before the race and what it earned, name or time.
void FillRaceRow(CpuContext* ctx, const CpuContext& saved, uint32_t pg, uint32_t row, bool animate,
                 const std::vector<local_vs_detail::Entry>& byPlace) {
    if (offset + row >= byPlace.size()) return;
    const auto& e = byPlace[offset + row];
    const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728));
    const uint32_t place = e.place;
    const uint32_t player = e.id;
    const uint32_t control = Control(pg, row);
    const uint32_t after = e.total;
    const uint32_t before = e.total - e.earned;
    FillPlace(ctx, saved, control, place, player);
    const bool vr = Netplay::VrRace();
    Call(ctx, saved, 0x807F56D4, control, animate ? before : after, vr ? kVrMessage : kNumberMessage);  // FillScore
    if (animate) {
        // Worldwide: FillScoreDiff's online timing (game modes 7..10: the change over a set time, up
        // or down). Its offline step is a fixed amount a frame, so +289 VR was cut off by the results
        // pages' timeout (ww-play-f) and a change down never ended the page (wfc15-vr).
        const uint32_t mode = Memory::Read32(rd + 0xB70);
        if (vr) Memory::Write32(rd + 0xB70, kOnlineVs);
        Call(ctx, saved, 0x807F579C, control, after - before, row == 0 ? 1 : 0);  // FillScoreDiff
        if (vr) Memory::Write32(rd + 0xB70, mode);
        // Past 12 racers a place earns hundreds of points: +866 counted for over a minute. Bigger steps, as the game takes for VR;
        // whole numbers, or a rounding rest between "done" and "one more step" would keep the page waiting.
        else if (const float left = Memory::ReadFloat32(control + kCountLeft); left > kLongestCount * Memory::ReadFloat32(control + kCountStep))
            Memory::WriteFloat32(control + kCountStep, std::ceil(left / kLongestCount));
    }
    SetPaneMessage(ctx, saved, control, kPointsPane, kSignedMessage, e.earned);  // "+N" of this racer
    const bool times = Memory::Read32(rd + 0xB70) == 0 || (showTimes && pg == switchPage);
    Call(ctx, saved, times ? kFillFinishTime : kFillName, control, player);
    rowPlayer[row] = player;
    Teams::TintResultRow(ctx, control, player);
    *ctx = saved;
}

// A team row of the standings page: team place, its best racer's icon, team name, average.
void FillTeamRow(CpuContext* ctx, const CpuContext& saved, uint32_t pg, uint32_t row, uint32_t place,
                 const Teams::Standing& s, const std::vector<local_vs_detail::Entry>& rows) {
    uint32_t best = 0;
    for (const auto& e : rows) if (Teams::TeamOf(e.id) == s.team) { best = e.id; break; }  // rows: best total first
    const uint32_t control = Control(pg, row);
    FillPlace(ctx, saved, control, place, best);
    Call(ctx, saved, 0x807F56D4, control, s.Score(), kNumberMessage);  // FillScore: average or total
    Call(ctx, saved, 0x8063DEEC, control, kGetPointPane);
    SetPaneMessage(ctx, saved, control, kNamePane, CustomMessages::TeamNameBmg(Teams::ColourIndexOf(s.team), Teams::ScoreByAverage()), 0);
    rowPlayer[row] = best;
    Teams::TintResultRow(ctx, control, best);
    *ctx = saved;
}

void FillStandingsRows(CpuContext* ctx, const CpuContext& saved, uint32_t pg,
                       const std::vector<local_vs_detail::Entry>& rows) {
    const auto teams = Teams::Active() ? Teams::LastStandings() : std::vector<Teams::Standing>{};
    for (uint32_t row = 0; row < kRows && offset + row < teams.size() + rows.size(); ++row) {
        if (offset + row < teams.size()) {
            FillTeamRow(ctx, saved, pg, row, offset + row + 1, teams[offset + row], rows);
            continue;
        }
        const uint32_t index = offset + row - uint32_t(teams.size());
        const auto& e = rows[index];
        const uint32_t control = Control(pg, row);
        const uint32_t entry = Memory::Read32(pg + 0x1A4) + 12 * row;
        Memory::Write32(entry, e.total); Memory::Write32(entry + 4, e.earned); WideBytes::Write(entry + 8, e.id);
        FillPlace(ctx, saved, control, index + 1, e.id);
        Call(ctx, saved, 0x807F56D4, control, e.total, Netplay::VrRace() ? kVrMessage : kNumberMessage);
        Call(ctx, saved, 0x8063DEEC, control, kGetPointPane);  // as the game's standings page does
        Call(ctx, saved, 0x807F52F4, control, e.id);           // FillName
        rowPlayer[row] = e.id;
        Teams::TintResultRow(ctx, control, e.id);
        *ctx = saved;
    }
}

std::vector<local_vs_detail::Entry> StandingsByTotal() {
    std::vector<local_vs_detail::Entry> rows;
    { std::lock_guard lock(local_vs_detail::standingsMutex); rows = local_vs_detail::standings; }
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.total > b.total; });
    return rows;
}

float Seconds(Clock::time_point from, Clock::time_point to) { return std::chrono::duration<float>(to - from).count(); }

void ResetScroll() {
    keptSince = lastFrame = Clock::now();
    heldSince = Clock::time_point{};
    heldRows = 0;
    expired = false;
    rollFrames = rollTopFrames = 0;
    rollRows = 0;
}

// The after-race page has scrolled through. The teams' averages are on the next page, above the first place: a recording goes on to it by itself.
void RollEnds() {
    rollDone = true;
    if (Teams::Active() && RaceRecorder::Recording()) expired = true;
}

// The rows to go up this frame (less than 0: down); the after-race page only.
int RollRows(Clock::time_point now) {
    if (rollDone || standingsPage || Netplay::Active() || !local_vs_detail::resultsScroll.load()) return 0;
    keptSince = now;
    if (++rollFrames <= kRollWait) return 0;
    if (rollDown) {
        const uint32_t last = count - kRows;
        if (offset >= last) {
            if (++rollTopFrames >= kRollWait) {
                RollEnds();
                RT_LOGF("local-vs", "results: at the last place after %u frames\n", rollFrames);
            }
            return 0;
        }
        rollRows += (double(std::min(offset, last - offset)) * 1.2 + 30.0) / 60.0;  // slow at both ends
        const int down = std::min(int(rollRows), int(last - offset));
        rollRows -= double(down);
        return -down;
    }
    if (offset == 0) {
        if (++rollTopFrames >= kRollTop) {
            RollEnds();
            RT_LOGF("local-vs", "results: at the winner after %u frames\n", rollFrames);
        }
        return 0;
    }
    const double start = std::min(1.0, double(rollFrames - kRollWait) / 60.0);
    rollRows += (double(offset) * 0.5 + 8.0) * start / 60.0;
    const int rows = std::min(int(rollRows), int(offset));
    rollRows -= double(rows);
    return rows;
}

// Once a frame: the page's end (a test for equality) stays two frames ahead until its time is up.
void KeepPageOpen(uint32_t pg, Clock::time_point now) {
    if (count <= kRows || Netplay::MenuRace() || expired) return;
    if (Seconds(keptSince, now) >= kPageSeconds) {
        expired = true;
        if (standingsPage) rollDone = teamsSeen = true;  // the last page: a recording ends with it
        RT_LOGF("local-vs", "results page of %u rows ends: %.0f s without a scroll\n", count, kPageSeconds);
        return;
    }
    Memory::Write32(pg + kDuration, Memory::Read32(pg + kStateFrames) + 2);
}

// The rows a held stick moves this frame: from 0.2 s on 15 a second, and after another second as
// many as cross the whole field in 20 s (205 a second at 4096 racers, still 15 up to 300).
int HeldRows(Clock::time_point now) {
    if (heldSince == Clock::time_point{}) heldSince = now;
    const float held = Seconds(heldSince, now);
    if (held < 0.2f) return 0;
    const float rate = held < 1.2f ? 15.0f : std::max(15.0f, float(count) / 20.0f);
    heldRows += rate * std::min(Seconds(lastFrame, now), 0.5f);
    const int rows = int(heldRows);
    heldRows -= float(rows);
    return rows;
}

constexpr uint32_t kPadType = 0xC8, kPadClassic = 2;  // ControllerHolder: 0 Wii Remote, 1 Nunchuk, 2 Classic, 3 GameCube
constexpr uint32_t kPadRaw = 0x2E;                    // its inputStates[0].buttonRaw, this frame's
constexpr uint32_t kPadRawBefore = 0x46;              // inputStates[1].buttonRaw, the frame before

// The after-race page is being filled: whether its rows can switch.
void OpenSwitch(uint32_t pg) {
    const bool vs = Memory::Read32(Memory::Read32(MKW_GADDR(809BD728)) + 0xB70) == 1;
    const bool ours = !RuntimeProduct::IsRetroRewind() ||
                      (ModBuild::HasKnownRetroRewindCode() && !Netplay::Active() && !RrKoModes::KoRace());
    switchPage = vs && ours ? pg : 0;
    switchVtable = Memory::Read32(pg);
    switchRows = std::min(local_vs_detail::RaceCount(), kRows);
    switchRefill = switchPage != 0 && showTimes ? 2 : 0;
}

// The raw buttons of a controller that switch.
uint32_t SwitchButtons(uint32_t type) {
    const bool pack = RuntimeProduct::IsRetroRewind();
    if (type < kPadClassic) return 0x1000 | (pack ? 0x000F : 0);           // minus
    if (type == kPadClassic) return 0x2200 | (pack ? 0xC003 : 0);          // L, R
    return 0x0060 | (pack ? 0x000F : 0);                                   // GameCube, a PC controller or the keyboard: L, R
}

// Every frame of a leaderboard page.
void SwitchNamesAndTimes(CpuContext* ctx, uint32_t pg) {
    if (switchPage == 0 || pg != switchPage || Memory::Read32(pg) != switchVtable) return;
    const CpuContext saved = *ctx;
    // Any local player; a pack listens to the first one only.
    const uint32_t players = RuntimeProduct::IsRetroRewind() ? 1 : std::clamp<uint32_t>(LocalVs::LocalPlayers(), 1, 4);
    bool pressed = false;
    for (uint32_t p = 0; p < players; ++p) {
        Call(ctx, saved, 0x805EEE0C, p);  // ManipulatorManager::GetControllerHolder(p)
        const uint32_t holder = ctx->gpr[3];
        if (holder < 0x80000000u) continue;
        const uint32_t now = Memory::Read16(holder + kPadRaw), before = Memory::Read16(holder + kPadRawBefore);
        pressed = pressed || (now & ~before & SwitchButtons(Memory::Read32(holder + kPadType))) != 0;
    }
    *ctx = saved;
    if (pressed) {
        showTimes = !showTimes;
        switchRefill = 2;
        keptSince = Clock::now();
        if (local_vs_detail::RaceCount() <= kRows && !Netplay::MenuRace()) {
            const uint32_t until = Memory::Read32(pg + kStateFrames) + kSwitchFrames;
            if (Memory::Read32(pg + kDuration) < until) Memory::Write32(pg + kDuration, until);
        }
        RT_LOGF("local-vs", "results: %s\n", showTimes ? "finish times" : "names");
    }
    if (switchRefill == 0) return;
    --switchRefill;
    for (uint32_t row = 0; row < switchRows; ++row) Call(ctx, saved, showTimes ? kFillFinishTime : kFillName, Control(pg, row), rowPlayer[row]);
    *ctx = saved;
}

// The window that shows place `place` (1-based) about mid-screen.
uint32_t OffsetAround(uint32_t place, uint32_t total) {
    if (total <= kRows || place == 0) return 0;
    const uint32_t wanted = place > kRows / 2 ? place - kRows / 2 : 0;
    return std::min(wanted, total - kRows);
}
} // namespace results_scroll

// GPVSLeaderboardUpdate::FillRows: score the race once, then fill a window around the player.
extern "C" void LocalVs_UpdatePoints_8052e950(CpuContext* ctx);
extern "C" void LocalVs_UpdateRows_8085c858(CpuContext* ctx) {
    using namespace results_scroll;
    const uint32_t pg = ctx->gpr[3];
    if (!ExpandedResults()) {
        MKW_GUEST_NEXT(8085C858)(ctx);
        page = 0;  // no list to scroll
        OpenSwitch(pg);
        const uint32_t ranking = Memory::Read32(Memory::Read32(MKW_GADDR(809BD730)) + 0x18);  // Raceinfo: the racer in each place, as the game's rows
        for (uint32_t row = 0; row < switchRows && switchPage != 0; ++row) rowPlayer[row] = WideBytes::Read(ranking + row);
        return;
    }
    OpenSwitch(pg);
    const CpuContext saved = *ctx;
    ctx->gpr[3] = Memory::Read32(MKW_GADDR(809BD728)) + 0xC10;  // menu scenario
    LocalVs_UpdatePoints_8052e950(ctx);
    const auto byPlace = StandingsByPlace();
    uint32_t mine = 0;
    for (const auto& e : byPlace) if (e.id == local_vs_detail::OwnRacer()) mine = e.place;
    page = pg; standingsPage = false; count = uint32_t(byPlace.size()); ResetScroll();
    offset = OffsetAround(mine, count);
    rollDown = offset == 0;
    for (uint32_t row = 0; row < kRows && row < count; ++row) FillRaceRow(ctx, saved, pg, row, true, byPlace);
    *ctx = saved;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(pg) + 0x6C), ctx);  // vf 0x6c, as the game's FillRows ends
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x8085C858, LocalVs_UpdateRows_8085c858, "LocalVs_UpdateRows_8085c858");

// GPVSLeaderboardTotal::FillRows: the series standings, by total, around the player.
extern "C" void LocalVs_TotalRows_8085cae8(CpuContext* ctx) {
    using namespace results_scroll;
    if (ctx->gpr[3] == switchPage) switchPage = 0;  // no times in the series standings
    if (!ExpandedResults()) { MKW_GUEST_NEXT(8085CAE8)(ctx); return; }
    const uint32_t pg = ctx->gpr[3];
    const auto rows = StandingsByTotal();
    {
        // Retro Rewind's KO::Mgr::ProcessKOs runs inside the vanilla function this replaces.
        std::vector<RrKoModes::Standing> standings;
        for (const auto& e : rows) standings.push_back({e.id, e.place, e.total});
        RrKoModes::OnSeriesStandings(ctx, standings);
    }
    uint32_t mine = 0;
    for (uint32_t i = 0; i < rows.size(); ++i) if (rows[i].id == local_vs_detail::OwnRacer()) mine = i + 1;
    page = pg; standingsPage = true; ResetScroll();
    count = uint32_t(rows.size() + (Teams::Active() ? Teams::LastStandings().size() : 0));
    {
        const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728));
        for (uint32_t i = 0; i < rows.size(); ++i) WideBytes::Write(rd + MKW100_PlayerSlotOffset(rows[i].id) + 0xCF8, i + 1);
    }
    // With teams the page opens at the top, on the team standings; otherwise around the player.
    offset = Teams::Active() ? 0 : OffsetAround(mine, count);
    const CpuContext saved = *ctx;
    FillStandingsRows(ctx, saved, pg, rows);
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x8085CAE8, LocalVs_TotalRows_8085cae8, "LocalVs_TotalRows_8085cae8");

// Leaderboard::AfterControlUpdate: scroll the page set up above with the local player's input.
namespace {
// Scrolling refills rows with final values, so their counting stops (it ran past them before);
// A finishes every row's count: one step left, so the game writes the final number next frame.
void LocalVsFinishCounting(uint32_t pg, bool showFinal) {
    using namespace results_scroll;
    for (uint32_t row = 0; row < results_scroll::kRows; ++row) {
        const uint32_t c = results_scroll::Control(pg, row);
        // Counting up (points, VR) or down (VR, Worldwide): left and step have the change's sign.
        const float left = Memory::ReadFloat32(c + kCountLeft);
        if (!(left != 0.0f)) continue;
        if (!showFinal) { Memory::WriteFloat32(c + kCountLeft, 0.0f); continue; }
        const float raw = Memory::ReadFloat32(c + kCountStep);
        const float step = left > 0.0f ? std::max(raw, 1.0f) : std::min(raw, -1.0f);
        Memory::WriteFloat32(c + kCountShown, float(int32_t(Memory::Read32(c + kCountTarget))) - step);
        Memory::WriteFloat32(c + kCountLeft, step);
    }
}
} // namespace

extern "C" void LocalVs_LeaderboardScroll_8085c0c4(CpuContext* ctx) {
    using namespace results_scroll;
    const uint32_t pg = ctx->gpr[3];
    MKW_GUEST_NEXT(8085C0C4)(ctx);
    SwitchNamesAndTimes(ctx, pg);
    if (pg != page || !ExpandedResults()) return;
    if (Teams::Active()) {  // the rows' own animations repaint them every frame
        const CpuContext before = *ctx;
        for (uint32_t row = 0; row < kRows && row < count; ++row) Teams::TintResultRow(ctx, Control(pg, row), rowPlayer[row]);
        *ctx = before;
    }
    if (count <= kRows) return;
    const auto frameTime = Clock::now();
    const int roll = RollRows(frameTime);
    KeepPageOpen(pg, frameTime);
    if (standingsPage && !teamsSeen && Teams::Active() && ++rollTopFrames >= kRollTop) {
        rollDone = teamsSeen = true;
        RT_LOGF("local-vs", "results: the teams were up for %u frames\n", rollTopFrames);
    }
    const CpuContext saved = *ctx;
    Call(ctx, saved, 0x805EEE0C, 0);  // ManipulatorManager::GetControllerHolder(0)
    const uint32_t holder = ctx->gpr[3];
    *ctx = saved;
    if (holder < 0x80000000u) return;
    const uint32_t now = Memory::Read16(holder + 0x5C), before = Memory::Read16(holder + 0x90);  // UIState actions
    // MKW100_TEST_RESULTS_HOLD (tests): as if the stick was held down until the last row shows.
    static const bool testHold = std::getenv("MKW100_TEST_RESULTS_HOLD") != nullptr;
    const float stickY = testHold && offset + kRows < count ? -1.0f : Memory::ReadFloat32(holder + 0x64);
    const auto pressed = [&](uint32_t bit) { return (now & bit) != 0 && (before & bit) == 0; };
    if (pressed(0x1)) {  // A: skip the count-up; the page closes
        LocalVsFinishCounting(pg, true);
        if (standingsPage) rollDone = teamsSeen = true;
    }
    int step = 0;
    // Pulsar packs (Retro Rewind, Item Fever) switch the rows between names and times with L, R or any
    // D-pad press. Here the D-pad scrolls and L/R still switch; a Wii Remote has no L/R, so its
    // left/right go on switching and only up/down scroll.
    const bool pack = RuntimeProduct::IsRetroRewind();
    const bool pages = !pack || Memory::Read32(holder + kPadType) >= kPadClassic;
    if (pack) { listPad = holder; listPadUpdates = 8; }
    const bool up = (now & 0x8) != 0 || stickY > 0.6f, down = (now & 0x10) != 0 || stickY < -0.6f;
    if (pressed(0x8) || pressed(0x10)) {
        step = pressed(0x8) ? -1 : 1;
        heldSince = frameTime;
        heldRows = 0;
    } else if (pages && pressed(0x20)) step = -int(kRows);
    else if (pages && pressed(0x40)) step = int(kRows);
    else if (up != down) {
        const int rows = HeldRows(frameTime);
        step = up ? -rows : rows;
    } else {
        heldSince = Clock::time_point{};
        heldRows = 0;
    }
    lastFrame = frameTime;
    if (step != 0) rollDone = teamsSeen = true;  // the player scrolls
    else step = -roll;
    if (step == 0) return;
    keptSince = frameTime;
    const int last = int(count - kRows);
    const uint32_t moved = uint32_t(std::clamp(int(offset) + step, 0, last));
    if (moved == offset) return;
    static const bool logRows = std::getenv("MKW100_TEST_RESULTS_DPAD") != nullptr;
    if (logRows && rollDone) RT_LOGF("local-vs", "results: row %u to %u of %u\n", offset, moved, count);
    offset = moved;
    if (testHold && int(offset) == last) RT_LOGF("local-vs", "results: last row after %.1f s of holding\n", Seconds(heldSince, frameTime));
    if (standingsPage) FillStandingsRows(ctx, saved, pg, StandingsByTotal());
    else {
        const auto byPlace = StandingsByPlace();
        for (uint32_t row = 0; row < kRows; ++row) FillRaceRow(ctx, saved, pg, row, false, byPlace);
    }
    LocalVsFinishCounting(pg, false);
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x8085C0C4, LocalVs_LeaderboardScroll_8085c0c4, "LocalVs_LeaderboardScroll_8085c0c4");

// After a pad's update (splitscreen8.cpp). Pulsar's checkLeaderboardDisplaySwapInputs switches names and
// times when a D-pad button is new in the pad's raw buttons, so the presses that move the list are taken
// out of those; the menus' own actions, which the list reads, stay.
void LocalVs::HideListDpad(uint32_t holder) {
    using namespace results_scroll;
    if (listPadUpdates == 0 || holder != listPad) return;
    --listPadUpdates;
    const uint32_t type = Memory::Read32(holder + kPadType);
    if (type < kPadClassic && (Memory::Read16(holder + 0x5C) & 0x18) == 0) return;  // a Wii Remote's left/right
    const uint16_t dpad = type == kPadClassic ? 0xC003 : 0x000F;
    const uint16_t raw = Memory::Read16(holder + kPadRaw);
    if (raw & dpad) Memory::Write16(holder + kPadRaw, uint16_t(raw & ~dpad));
}

void LocalVs::ScrollResultsThisRun() { local_vs_detail::resultsScroll = true; }
void LocalVs::NewRaceResults() { results_scroll::rollDone = results_scroll::teamsSeen = false; }
bool LocalVs::ResultsStillScroll() {
    const bool more = !results_scroll::rollDone || (Teams::Active() && !results_scroll::teamsSeen);
    return local_vs_detail::resultsScroll.load() && more && !Netplay::Active() && local_vs_detail::ExpandedOffline() &&
           local_vs_detail::RaceCount() > results_scroll::kRows;
}

extern "C" void LocalVs_CharacterUnlocked_8054fed8(CpuContext* ctx) {
    if (LocalVs::UnlocksEnabled()) ctx->gpr[3]=1; else MKW_GUEST_NEXT(8054FED8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8054FED8, LocalVs_CharacterUnlocked_8054fed8, "LocalVs_CharacterUnlocked_8054fed8");
extern "C" void LocalVs_KartUnlocked_805500cc(CpuContext* ctx) {
    if (LocalVs::UnlocksEnabled()) ctx->gpr[3]=1; else MKW_GUEST_NEXT(805500CC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805500CC, LocalVs_KartUnlocked_805500cc, "LocalVs_KartUnlocked_805500cc");
extern "C" void LocalVs_CupUnlocked_8054fc44(CpuContext* ctx) {
    if (LocalVs::UnlocksEnabled()) ctx->gpr[3]=1; else MKW_GUEST_NEXT(8054FC44)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8054FC44, LocalVs_CupUnlocked_8054fc44, "LocalVs_CupUnlocked_8054fc44");

// The stock rank animation only contains twelve pictures. Past 12th the counter shows a rank icon
// (rank_icons.cpp) when rank_icons/ is installed; otherwise the overlay draws the number. The
// overlay never reads guest objects that may be destroyed.
namespace {
// This game's kart position (Kart::Manager players[own racer] -> pointers -> body +0x90 holder -> physics,
// position at +0x68; as auto_driver.cpp reads it).
bool LocalVsKartPosition(float& x, float& y, float& z) {
    const auto ram = [](uint32_t a) { return Memory::IsObjectRam(a); };
    const uint32_t manager = Memory::Read32(MKW_GADDR(809C18F8));
    if (!ram(manager)) return false;
    const uint32_t players = Memory::Read32(manager + 0x20);
    if (!ram(players)) return false;
    const uint32_t kart = Memory::Read32(players + 4 * local_vs_detail::OwnRacer());  // this game's racer
    if (!ram(kart)) return false;
    const uint32_t pointers = Memory::Read32(kart);
    if (!ram(pointers)) return false;
    const uint32_t body = Memory::Read32(pointers + 8);
    if (!ram(body)) return false;
    const uint32_t holder = Memory::Read32(body + 0x90);
    if (!ram(holder)) return false;
    const uint32_t physics = Memory::Read32(holder + 4);
    if (!ram(physics)) return false;
    x = Memory::ReadFloat32(physics + 0x68);
    y = Memory::ReadFloat32(physics + 0x6C);
    z = Memory::ReadFloat32(physics + 0x70);
    return true;
}

// Debug: every racer still racing finishes now, in its current place (RaceinfoPlayer::EndRace
// 0x805347F4 with a Timer: minutes u16 +4, seconds u8 +6, ms u16 +8, valid +0xA). Times step up a
// millisecond a place from the current race time, so the results keep that order.
void LocalVsFinishRaceNow(CpuContext* ctx, uint64_t from = 0) {
    const uint32_t info = Memory::Read32(MKW_GADDR(809BD730));
    if (info < 0x80000000u || Memory::Read32(info + 0x28) != 2) return;  // racing
    const uint32_t count = local_vs_detail::RaceCount();
    const uint32_t players = Memory::Read32(info + 0xC);
    std::vector<std::pair<uint32_t, uint32_t>> racing;  // (place, racer)
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t p = Memory::Read32(players + 4 * i);
        if (p < 0x80000000u || (Memory::Read32(p + 0x38) & 2)) continue;
        racing.emplace_back(WideBytes::Read(p + 0x20), i);
    }
    std::sort(racing.begin(), racing.end());
    const uint32_t timer = ArrayOverflow::kMenuText + 0x2100;
    const uint64_t base = from != 0 ? from : uint64_t(Memory::Read32(info + 0x20)) * 1000 / 60;
    const CpuContext saved = *ctx;
    uint32_t k = 0;
    for (const auto& [place, racer] : racing) {
        const uint64_t ms = base + (++k);
        Memory::Write16(timer + 4, uint16_t(std::min<uint64_t>(ms / 60000, 99)));
        Memory::Write8(timer + 6, uint8_t(ms / 1000 % 60));
        Memory::Write16(timer + 8, uint16_t(ms % 1000));
        Memory::Write8(timer + 0xA, 1);
        *ctx = saved;
        ctx->gpr[3] = Memory::Read32(players + 4 * racer);
        ctx->gpr[4] = timer;
        InvokeIndirectCpu(MKW_GADDR(805347F4), ctx);
    }
    *ctx = saved;
    RT_LOGF("local-vs", "finish race now: %u racers finished\n", k);
}

void LocalVsSampleSpeed() {
    static uint32_t lastFrame = 0;
    static float lx = 0, ly = 0, lz = 0;
    static float smooth = 0;
    MKW_SAVE_STATE_OWN(lastFrame, lx, ly, lz, smooth);
    const uint32_t info = Memory::Read32(MKW_GADDR(809BD730));
    if (info < 0x80000000u) return;
    const uint32_t frame = Memory::Read32(info + 0x20);
    float x, y, z;
    if (!LocalVsKartPosition(x, y, z)) return;
    if (frame == lastFrame + 1) {
        const float d = std::sqrt((x - lx) * (x - lx) + (y - ly) * (y - ly) + (z - lz) * (z - lz));
        smooth = d < 400.0f ? smooth * 0.7f + d * 0.3f : smooth;  // a respawn jump is not speed
        local_vs_detail::hudSpeed = smooth;
        local_vs_detail::hudSpeedTime = local_vs_detail::NowMs();
    } else if (frame != lastFrame) {
        smooth = 0;
    }
    if (frame != lastFrame) { lastFrame = frame; lx = x; ly = y; lz = z; }
}
} // namespace

void ForcedFinish_WithTimes(uint32_t racers, void (*finish)(CpuContext*), CpuContext* ctx);  // forced_finish.cpp
namespace LocalVs {
void FinishRace(CpuContext* ctx, uint32_t ms) { LocalVsFinishRaceNow(ctx, ms); }

static int g_endAfterFirst = -1;  // seconds, -1: off
static struct { uint32_t info, frame, ended; } g_firstFinish{};  // the race, the race frame its first racer had finished at, 1: ended
MKW_SAVE_STATE(g_firstFinish);

bool ParseEndAfterFirst(std::string_view arg) {
    constexpr std::string_view kEnd = "--race-end-after-first=";
    if (!arg.starts_with(kEnd)) return false;
    const std::string_view text = arg.substr(kEnd.size());
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), g_endAfterFirst);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || g_endAfterFirst < 0 || g_endAfterFirst > 600) {
        throw std::invalid_argument("--race-end-after-first expects seconds from 0 to 600");
    }
    return true;
}

static void EndAfterFirst(CpuContext* ctx, uint32_t info) {
    const uint32_t stage = Memory::Read32(info + 0x28), frame = Memory::Read32(info + 0x20);
    if (info != g_firstFinish.info || stage < 2) g_firstFinish = {info, 0, 0};
    if (stage != 2 || g_firstFinish.ended != 0) return;
    const uint32_t players = Memory::Read32(info + 0xC), count = local_vs_detail::RaceCount();
    for (uint32_t i = 0; i < count && g_firstFinish.frame == 0; ++i) {
        const uint32_t p = Memory::Read32(players + 4 * i);
        if (p >= 0x80000000u && (Memory::Read32(p + 0x38) & 2) && !Knockout::Out(i)) g_firstFinish.frame = frame;  // who was knocked out has that bit too
    }
    if (g_firstFinish.frame == 0 || frame < g_firstFinish.frame + uint32_t(g_endAfterFirst) * 60) return;
    g_firstFinish.ended = 1;
    RT_LOGF("local-vs", "race frame %u: the first racer finished at %u, ending the race\n", frame, g_firstFinish.frame);
    ForcedFinish_WithTimes(count, [](CpuContext* c) { LocalVsFinishRaceNow(c); }, ctx);
}

// Every race frame (Raceinfo::Update, race_oracle.cpp), any mode: battles have no position counter.
void PollFinishNow(CpuContext* ctx) {
    // Tests: MKW100_TEST_FINISH=<race frame> finishes every race at that frame (scripted runs only). With commas, "400,0,400", one for each
    // race of a series, the last for all that follow; 0: that race runs to its end.
    static const std::vector<uint32_t> testFinish = [] {
        std::vector<uint32_t> all;
        const char* text = std::getenv("MKW100_TEST_FINISH");
        while (text != nullptr) {
            all.push_back(uint32_t(std::strtoul(text, nullptr, 10)));
            text = std::strchr(text, ',');
            if (text != nullptr) ++text;
        }
        return all;
    }();
    const uint32_t info = Memory::Read32(MKW_GADDR(809BD730));
    if (!testFinish.empty() && (BootRace::Scripted() || AutoDriver::MenuAuto()) && info >= 0x80000000u) {
        const size_t race = Memory::Read8(Memory::Read32(MKW_GADDR(809BD728)) + 0x20 + 0xB6C);
        const uint32_t at = testFinish[std::min(race, testFinish.size() - 1)];
        if (at != 0 && Memory::Read32(info + 0x20) == at) local_vs_detail::finishRaceNow = true;
    }
    // Netplay: the race ends as online races do: once every racer but one has finished (the last
    // place is decided), 30 s after the leader finished, or 5:00 after the start, so a frozen or lost
    // racer cannot hold up everyone. The rest finish in their places. Every client sees the same
    // race, so every client ends it at the same race frame.
    if (Netplay::Active() && info >= 0x80000000u) {
        static uint32_t lastInfo = 0, startFrame = 0, leaderFrame = 0;
        static bool ended = false;
        constexpr uint32_t kAfterLeader = 30 * 60, kRaceLimit = 5 * 60 * 60;
        const uint32_t stage = Memory::Read32(info + 0x28);
        // A new race: the in-game room's next race may get the same Raceinfo address.
        if (info != lastInfo || stage < 2) { lastInfo = info; startFrame = 0; leaderFrame = 0; ended = false; }
        const uint32_t frame = Memory::Read32(info + 0x20);
        if (stage == 2 && !ended) {  // racing
            if (startFrame == 0) startFrame = frame;
            const uint32_t players = Memory::Read32(info + 0xC);
            const uint32_t count = local_vs_detail::RaceCount();
            uint32_t finished = 0;
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t p = Memory::Read32(players + 4 * i);
                if (p >= 0x80000000u && (Memory::Read32(p + 0x38) & 2)) ++finished;
            }
            if (leaderFrame == 0 && finished != 0) leaderFrame = frame;
            const uint32_t testLimit = Netplay::RaceSeconds() * 60;  // the host's, the same on every game
            const char* why = nullptr;
            if (count >= 2 && finished != 0 && finished + 1 >= count) why = "every racer but one finished";
            else if (leaderFrame && frame == leaderFrame + kAfterLeader) why = "30 s after the leader finished";
            else if (testLimit && frame == startFrame + testLimit) why = "the host's test limit (MKW100_NETPLAY_TEST_RACE_SECONDS)";
            else if (frame == startFrame + kRaceLimit) why = "5:00 limit";
            if (why) {
                RT_LOGF("netplay", "race frame %u: %s, ending the race\n", frame, why);
                ended = true;
                local_vs_detail::finishRaceNow = true;
            }
        }
    }
    if (g_endAfterFirst >= 0 && !Netplay::Active() && info >= 0x80000000u) EndAfterFirst(ctx, info);
    if (local_vs_detail::finishRaceNow.exchange(false)) LocalVsFinishRaceNow(ctx);
    // Tests: MKW100_TEST_FINAL makes this race the series' last (scripted runs only). The menu's
    // global context (SectionMgr +0x98) counts it: VS ends when +0x60 equals +0x64 (Pages::Leaderboard
    // 0x8085BC10), battle when a team's wins (+0x68, +0x6C) reach +0x64.
    static const bool testFinal = std::getenv("MKW100_TEST_FINAL") != nullptr;
    if (testFinal && BootRace::Scripted() && info >= 0x80000000u && Memory::Read32(info + 0x20) == 1) {
        const uint32_t mgr = Memory::Read32(0x809C1E38);
        const uint32_t global = mgr != 0 ? Memory::Read32(mgr + 0x98) : 0;
        if (global != 0) {
            const bool battle = Memory::Read32(Memory::Read32(MKW_GADDR(809BD728)) + 0x20 + 0xB50) == 3;
            if (battle) Memory::Write32(global + 0x64, 1);
            else Memory::Write32(global + 0x60, Memory::Read32(global + 0x64));
            RT_LOGF("local-vs", "test: last race of the series (+0x60 %u +0x64 %u +0x68 %u +0x6C %u)\n",
                    Memory::Read32(global + 0x60), Memory::Read32(global + 0x64), Memory::Read32(global + 0x68),
                    Memory::Read32(global + 0x6C));
        }
    }
}
} // namespace LocalVs

// Raceinfo's constructor gives every racer its start position as its place (GM player +0x20, from the race
// scenario's +0xE1), seconds before the counters appear.
void LocalVs::ExpectStartPlaces(uint32_t raceinfo) {
    if (!raceinfo || !ExpandedResults()) return;
    const uint32_t players=Memory::Read32(raceinfo+0xC), count=local_vs_detail::RaceCount();
    if (!players) return;
    const uint32_t scenario=Memory::Read32(MKW_GADDR(809BD728))+0x20;
    const bool total=count>0xFF && local_vs_detail::racerTotal.load();
    // Each split-screen player has a counter (racers 0..3, player type 0); this game's own racer last: its picture comes first.
    const uint32_t own=local_vs_detail::OwnRacer();
    for (uint32_t id=Netplay::Active() ? 0 : 4;id-->0;)
        if (id!=own && Memory::Read32(local_vs_detail::Player(scenario,id)+0x10)==0)
            RankIcons::Expect(WideBytes::Read(Memory::Read32(players+4*id)+0x20),count,total);
    if (own<count) RankIcons::Expect(WideBytes::Read(Memory::Read32(players+4*own)+0x20),count,total);
}

static void LocalVsRank(CpuContext* ctx, bool placeSet) {
    const uint32_t self=ctx->gpr[3];
    MKW_GUEST_NEXT(807F4A08)(ctx);
    // Any race, the first local player's counter (netplay: this game's own racer, not always racer 0; the racer filmed).
    const int shown=TvCamera::Shown();
    const uint32_t mine=shown>=0 ? uint32_t(shown) : local_vs_detail::OwnRacer();
    if (Memory::Read32(self+0x19C)==mine) LocalVsSampleSpeed();
    // A stock battle has no such counter; Retro Rewind's battle without teams does, and everybody from 13th on was 12th there.
    const bool battle=ExpandedOfflineBattle();
    if (!battle && !local_vs_detail::ExpandedOffline()) return;
    const uint32_t id=Memory::Read32(self+0x19C);  // the counter's racer (each split-screen player)
    const uint32_t info=Memory::Read32(MKW_GADDR(809BD730));
    if (id>=local_vs_detail::RaceCount()) return;
    const uint32_t player=Memory::Read32(Memory::Read32(info+0xC)+4*id);
    const uint32_t rank=WideBytes::Read(player+0x20);
    if (!rank || rank>local_vs_detail::RaceCount()) return;
    const uint32_t count=local_vs_detail::RaceCount();
    // The overlay has one player's digits, where a battle shows the score, and a recorded video has none of the overlay.
    const bool simple=local_vs_detail::simplePlace.load() && !battle && LocalVs::LocalPlayers()<=1 && !RaceRecorder::Enabled();
    const RankIcons::Counter counter=simple ? RankIcons::Hide(self)
        : RankIcons::Show(ctx,self,rank,count,count>0xFF && local_vs_detail::racerTotal.load(),placeSet);
    // Without pictures in this race Show hid the counter, and the overlay draws player 1's number. Not while it only waits for one.
    if (id!=mine) return;  // other local players: the picture, or no counter
    local_vs_detail::hudIcons=counter!=RankIcons::Counter::NoPicture;
    // 16 bits each: with 8 for the place, 1021st of 1024 showed as "253/1027".
    local_vs_detail::hudRank=rank | (local_vs_detail::RaceCount()<<16);
    const int64_t now=local_vs_detail::NowMs(), step=now-local_vs_detail::hudTime.exchange(now);
    local_vs_detail::hudStep=step<10000 ? step : 0;  // longer: the first frame of a race
}
extern "C" void LocalVs_Rank_807f4a08(CpuContext* ctx) {
    const uint32_t self=ctx->gpr[3];
    RankIcons::BeforeUpdate(self);
    const uint32_t before=WideBytes::Read(self+0x198);
    RaceDisplay::PlaceCounter(ctx,self,local_vs_detail::OwnRacer());
    LocalVsRank(ctx,WideBytes::Read(self+0x198)!=before);
    if (RaceDisplay::HidePlaceCounter(self)) local_vs_detail::hudIcons=true;  // nor the number DrawHud draws without an icon
}
REGISTER_NATIVE_WRAPPER_AS(0x807F4A08, LocalVs_Rank_807f4a08, "LocalVs_Rank_807f4a08");

// Equivalent to preventing the inactive-state store in Anarion's instant-box
// patch (PAL 80828EDC). Keep the original collision, roulette and sound behavior.
// Reference: https://mariokartwii.com/showthread.php?tid=2206 (Unnamed, credits Anarion).
extern "C" void LocalVs_ItemBox_80828cb8(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): in the game's order
    const uint32_t self=ctx->gpr[3];
    // Expanded offline GP, VS and battle (battle arenas have item boxes too).
    const uint32_t rd=Memory::Read32(MKW_GADDR(809BD728));
    const uint32_t mode=rd ? Memory::Read32(rd+0x20+0xB50) : 0;
    const bool expanded=rd && local_vs_detail::RaceCount()>12 && (mode<=1 || mode==3) && Memory::Read32(rd+0x20+0xB54)==0;
    const bool instant=expanded && local_vs_detail::instantBoxes.load();
    const uint32_t active=Memory::Read32(self+0xB0);
    MKW_GUEST_NEXT(80828CB8)(ctx);
    if (instant && active==1) Memory::Write32(self+0xB0,1);
}
REGISTER_NATIVE_WRAPPER_AS(0x80828CB8, LocalVs_ItemBox_80828cb8, "LocalVs_ItemBox_80828cb8");

// The normal effect function retains star/bullet/other immunity handling.
// Only replace the rank-to-duration lookup, whose stock guard rejects rank >12.
extern "C" void LocalVs_Lightning_80580438(CpuContext* ctx) {
    const uint32_t self=ctx->gpr[3];
    if (Knockout::GoneKart(self)) { ctx->gpr[3]=0; return; }  // chaos option
    if (!local_vs_detail::ExpandedOffline()) { MKW_GUEST_NEXT(80580438)(ctx); return; }
    const uint32_t id=WideBytes::Read(Memory::Read32(Memory::Read32(self))+0x10);
    const uint32_t count=local_vs_detail::RaceCount();
    if (id>=count) { ctx->gpr[3]=0; return; }
    const uint32_t info=Memory::Read32(MKW_GADDR(809BD730));
    const uint32_t place=WideBytes::Read(Memory::Read32(Memory::Read32(info+0xC)+4*id)+0x20);
    if (!place || place>count) { ctx->gpr[3]=0; return; }
    const uint32_t row=(place-1)*11/(count-1);
    const uint32_t frames=Chaos::LightningFrames(Memory::Read16(0x80891A20u+2*row)+72); // PAL duration table; chaos option
    ctx->gpr[4]=frames; ctx->gpr[5]=0; ctx->gpr[6]=0;
    MKW_GUEST_FUNC(80580778)(ctx);
    static const bool logAll=std::getenv("MKW100_TEST_ITEMS")!=nullptr; // run-hash.ps1 reads them
    if (count<=255 || logAll || id<4) RT_LOGF("local-vs", "lightning: slot=%u place=%u duration=%u applied=%u\n",id,place,frames,ctx->gpr[3]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80580438, LocalVs_Lightning_80580438, "LocalVs_Lightning_80580438");

// RKSystem's existing half-rate path alternates a simulation-only iteration
// with a rendered iteration. menus keep their own cadence.
namespace {
uint32_t g_framerateScene = 0;    // GameScene::SetFramerate's `this` for the running race
bool g_framerateHalf = false;     // as last set
bool g_framerateAdapting = false; // AdaptiveFramerate's own call
bool g_framerateForced = false;   // LocalVs::ForceHalfRate holds half rate
bool g_framerateFixed = false;    // this race has enough racers for [local_vs] half_pictures_from
bool g_framerateSlow = false;     // half rate because this race got slow (AdaptiveFramerate)
MKW_SAVE_STATE(g_framerateScene, g_framerateHalf, g_framerateAdapting, g_framerateForced, g_framerateFixed, g_framerateSlow);

void SetSceneHalfRate(CpuContext* ctx, bool half) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = g_framerateScene;
    ctx->gpr[4] = half ? 1 : 0;
    g_framerateAdapting = true;
    InvokeIndirectCpu(MKW_GADDR(8051AF84), ctx);
    g_framerateAdapting = false;
    *ctx = saved;
    g_framerateHalf = half;
}
} // namespace

void LocalVs::ForceHalfRate(CpuContext* ctx, bool on) {
    g_framerateForced = on;
    if (!ctx || g_framerateScene == 0 || on == g_framerateHalf) return;
    SetSceneHalfRate(ctx, on);
    RT_LOGF("local-vs", "frame skip %s\n", on ? "forced: 30 FPS rendering" : "no longer forced: back to 60");
}

extern "C" void LocalVs_Framerate_8051af84(CpuContext* ctx) {
    if (g_framerateAdapting) { MKW_GUEST_NEXT(8051AF84)(ctx); return; }
    const bool scripted = BootRace::Scripted();
    const char* thirty = std::getenv("MKW100_TEST_30FPS");  // 0 is off
    const bool test30 = scripted && thirty && std::atoi(thirty) != 0;
    const int from = local_vs_detail::halfPicturesFrom.load();
    // Not while the race is recorded: a video takes its time and should have every picture.
    const bool half = from != 0 && local_vs_detail::RaceCount() >= uint32_t(from) && !RaceRecorder::Enabled();
    g_framerateFixed = local_vs_detail::ExpandedOffline() && (test30 || half);
    if (g_framerateFixed) {
        ctx->gpr[4] = 1;
        RT_LOGF("local-vs", "alternate-frame rendering enabled\n");
    }
    g_framerateScene = ctx->gpr[3];
    g_framerateHalf = ctx->gpr[4] != 0;
    g_framerateSlow = false;
    MKW_GUEST_NEXT(8051AF84)(ctx);
}

uint64_t GameThreadCpuNanos();  // thread_cpu_time.cpp

// Adaptive frame skip (F10 / [local_vs] adaptive_30fps) in races of more than 12: once
// the race has run under 56 frames a second for two seconds, the game's own half-rate path takes over
// (GameScene::SetFramerate(scene, 1): one simulation-only frame, then a simulated and rendered one;
// the simulation itself is unchanged). It goes back to 60 once the game has been busy (not waiting in
// game thread's CPU time) under 45% of the time for three seconds: full rate then needs at most twice that.
// Off in races that half_pictures_from halves anyway, and in headless test races unless MKW100_TEST_ADAPTIVE is set.
void LocalVs::AdaptiveFramerate(CpuContext* ctx) {
    using namespace local_vs_detail;
    using Clock = std::chrono::steady_clock;
    static uint32_t scene = 0, frames = 0, slow = 0, fast = 0;
    static Clock::time_point start;
    static uint64_t cpuStart = 0;
    static const bool test = std::getenv("MKW100_TEST_ADAPTIVE") != nullptr;
    if (g_framerateForced) return;
    if (g_framerateSlow && !adaptiveFps.load()) {  // switched off in the race
        g_framerateSlow = false;
        if (g_framerateHalf && g_framerateScene != 0) SetSceneHalfRate(ctx, false);
        RT_LOGF("local-vs", "adaptive frame skip: switched off, back to 60\n");
    }
    if (!adaptiveFps.load() || (BootRace::Scripted() && !test) || g_framerateFixed || RaceCount() <= 12 ||
        g_framerateScene == 0)
        return;
    const auto now = Clock::now();
    if (scene != g_framerateScene) {  // a new race
        scene = g_framerateScene;
        frames = slow = fast = 0;
        start = now;
        cpuStart = GameThreadCpuNanos();
        return;
    }
    ++frames;
    const double seconds = std::chrono::duration<double>(now - start).count();
    if (seconds < 1.0) return;
    const double rate = frames / seconds;
    const double busy = double(GameThreadCpuNanos() - cpuStart) * 1e-9 / seconds;
    frames = 0;
    start = now;
    cpuStart = GameThreadCpuNanos();
    bool half = g_framerateHalf;
    if (!half) {
        slow = rate < 56.0 ? slow + 1 : 0;
        if (slow >= 2) half = true;
    } else {
        fast = busy < 0.45 ? fast + 1 : 0;
        if (fast >= 3) half = false;
    }
    if (half == g_framerateHalf) return;
    slow = fast = 0;
    RT_LOGF("local-vs", "adaptive frame skip: %s (%.1f frames/s, busy %.0f%%)\n",
            half ? "30 FPS rendering" : "back to 60", rate, busy * 100.0);
    SetSceneHalfRate(ctx, half);
    g_framerateSlow = half;
}
REGISTER_NATIVE_WRAPPER_AS(0x8051AF84, LocalVs_Framerate_8051af84, "LocalVs_Framerate_8051af84");

// Before EGG::AsyncDisplay::beginFrame (0x8020FE24), offline races of more than 12: it sleeps until a retrace, again and again until as
// many as a frame lasts (this +0x8) have passed since the last frame began (+0x68 and +0x6C: the counts then and now). Retraces that
// came due while the frame was made wake it only once, all together. So a picture of two steps (30 FPS rendering) always waited for
// the next one on the clock, 9% of the time with 1024 racers. Now they are counted first, and a late picture gets one more at once,
// which the clock does not count: each still takes two of the clock's, so there are never more than 60 steps a second. At full rate one
// that is due is enough already. The race counts steps, not retraces, and stays the same. MKW100_TEST_FRAME_WAIT=1 waits as before.
void LocalVs::LateFrame(CpuContext* ctx) {
    static const bool wait = std::getenv("MKW100_TEST_FRAME_WAIT") != nullptr;
    if (wait || !local_vs_detail::ExpandedOffline()) return;
    const uint32_t display = ctx->gpr[3], lasts = Memory::Read8(display + 0x8);
    if (lasts < 2) return;
    VI_HLE_ProcessRetracesDeferred(8);
    if (Memory::Read32(display + 0x6C) - Memory::Read32(display + 0x68) >= lasts) VI_HLE_RetraceWhenIdle();
}

// GPVSLeaderboardUpdate::GetNextPage (0x8085C974): the Team VS sections go on to the team columns
// page (0x32, TeamVSLeaderboardTotal: six rows a team); a teams race past 12 goes to the scrolling
// standings page (0x30) instead, which lists the teams first (FillStandingsRows). A Worldwide race
// (Netplay::VrRace) has no series total, as the game's online results (one VR page): it goes on to
// the next race / quit menu (0x22, GPVSLeaderboardTotal::GetNextPage's) at once.
extern "C" void LocalVs_NextPage_8085c974(CpuContext* ctx) {
    MKW_GUEST_NEXT(8085C974)(ctx);
    if (ctx->gpr[3] == 0x32 && Teams::Active()) ctx->gpr[3] = 0x30;
    if (ctx->gpr[3] == 0x30 && Netplay::VrRace()) ctx->gpr[3] = 0x22;
}
REGISTER_NATIVE_WRAPPER_AS(0x8085C974, LocalVs_NextPage_8085c974, "LocalVs_NextPage_8085c974");

// Section::CreateSectionPages (0x8062C3A4, this, section id) builds a section's pages; the Team VS
// sections have the team columns page (0x32) but no standings page (0x30), so the redirect above
// would activate a page that was never built. Such a section also gets 0x30
// (Section::CreateAndInitPage 0x80622D08; pages[id] at section + 8 + id * 4).
extern "C" void LocalVs_SectionPages_8062c3a4(CpuContext* ctx) {
    const uint32_t section = ctx->gpr[3];
    MKW_GUEST_NEXT(8062C3A4)(ctx);
    Netplay::WfcSectionPages(ctx, section);  // a room race's results countdown
    constexpr uint32_t kPages = 0x8;
    if (section == 0 || Memory::Read32(section + kPages + 0x32 * 4) == 0 || Memory::Read32(section + kPages + 0x30 * 4) != 0) return;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = section;
    ctx->gpr[4] = 0x30;
    InvokeIndirectCpu(MKW_GADDR(80622D08), ctx);
    *ctx = saved;
    RT_LOGF("local-vs", "team vs section: added the standings page\n");
}
REGISTER_NATIVE_WRAPPER_AS(0x8062C3A4, LocalVs_SectionPages_8062c3a4, "LocalVs_SectionPages_8062c3a4");

// Pages::AwardResults::PrepareResultItems (0x805BCDC4): the ceremony's final ranking has 12 result
// items (page +1532, 0x174 each). The racers of the award scenario's first slots (+5999 of them,
// 12 at most) each fill the item of their final rank (player +0xE0): item rank - 1, or with teams
// (+5996) item rank - 1 of their team's six, blue's (team 1) after red's. Nothing checks the rank,
// so one that does not fit filled whatever follows the items (100-racer GP: a call through an
// empty control; 13-racer Team VS, ranks 1-12 over two teams: SetTextBoxMessage called through
// text). Racedata_InitAwards (player_slots.cpp) hands out ranks that fit; should one not fit all
// the same, that racer is left out here, the game's loops otherwise as they are.
//
// After a teams series (Teams::AwardRows) the items list the teams instead: item k is the team in
// place k + 1 (1st-6th left, 7th-12th right), filled from its racer's slot as the game does (place,
// icon, the player frame for a local player's team), then its name becomes the team's (the "avg"
// name under average scoring), its points the team's score and its bar the team's colour. Items
// past the teams are hidden. The page's best local place (+5997), which picked the message above
// the list and picks the trophy next, follows the local players' team: first (a tie counts) is
// "CONGRATULATIONS!" (Race.bmg 1219), anything else "BETTER LUCK NEXT TIME!" (1222), as the scene.
namespace {
constexpr uint32_t kAwardNamePane = 0x80892C57;   // "mii_name": the name text box of an item
constexpr uint32_t kAwardPointPane = 0x80892C69;  // "point": its score
constexpr uint32_t kAwardMessage = 0x488;         // the page's congratulations control
constexpr uint32_t kSetMessageAll = 0x8063DDB4;   // LayoutUIControl::SetMessageAll(control, bmg, info)

void LocalVsAwardTeamRows(CpuContext* ctx, uint32_t page, const std::vector<Teams::AwardRow>& rows) {
    constexpr uint32_t kItems = 12;
    const uint32_t mode = Memory::Read8(page + 5998);
    const uint32_t flag = (int32_t((mode | ~2u) - ((mode - 2u) >> 1)) < 0) ? 1u : 0u;  // the game's r30
    const CpuContext saved = *ctx;
    for (uint32_t k = 0; k < kItems; ++k) {
        const uint32_t item = page + 1532 + k * 372;
        if (k >= rows.size() || rows[k].slot >= kItems) {
            Memory::Write8(item + 0x80, 1);  // hidden, as SetValues leaves an empty slot's item
            continue;
        }
        results_scroll::Call(ctx, saved, MKW_GADDR(805BBBD0), item, rows[k].slot, 0, flag);  // SetValues
        results_scroll::Call(ctx, saved, 0x8063DCBC, item, kAwardNamePane,
                             CustomMessages::TeamNameBmg(rows[k].colour, Teams::ScoreByAverage()), 0);
        results_scroll::SetPaneMessage(ctx, saved, item, kAwardPointPane, results_scroll::kIntegerMessage, rows[k].score);
        *ctx = saved;
        Teams::TintAwardRow(ctx, item, rows[k].colour, rows[k].local);
    }
    const bool won = Teams::AwardWon();
    Memory::Write8(page + 5997, won ? 1 : 12);
    results_scroll::Call(ctx, saved, kSetMessageAll, page + kAwardMessage, won ? 1219 : 1222, 0);
    *ctx = saved;
}
} // namespace

extern "C" void LocalVs_AwardResultItems_805bcdc4(CpuContext* ctx) {
    constexpr uint32_t kItems = 12, kTeamItems = 6;
    const uint32_t page = ctx->gpr[3];
    if (const auto rows = Teams::AwardRows(); !rows.empty()) {
        LocalVsAwardTeamRows(ctx, page, rows);
        return;
    }
    const uint32_t count = std::min<uint32_t>(Memory::Read8(page + 5999), kItems);
    const uint32_t teams = Memory::Read8(page + 5996);
    const uint32_t award = Memory::Read32(MKW_GADDR(809BD728)) + 6144;
    // The item racer `i` fills, kItems when its rank has none.
    const auto itemOf = [&](uint32_t i) {
        const uint32_t slot = award + i * 240;
        const uint32_t index = uint32_t(Memory::Read8(slot + 232)) - 1;  // rank 0: no item
        if (teams == 0) return index < kItems ? index : kItems;
        if (index >= kTeamItems) return kItems;
        return Memory::Read32(slot + 212) == 1 ? index + kTeamItems : index;
    };
    bool fits = true;
    for (uint32_t i = 0; i < count; ++i) fits = fits && itemOf(i) < kItems;
    const CpuContext saved = *ctx;
    // Points past the game's u16 (SeriesTotal).
    const auto wholePoints = [&] {
        const CpuContext after = *ctx;
        for (uint32_t i = 0; i < count && i < LocalVs::awardTotals.size(); ++i) {
            const uint32_t item = itemOf(i);
            if (item >= kItems || LocalVs::awardTotals[i] <= LocalVs::kFieldFull) continue;
            results_scroll::SetPaneMessage(ctx, saved, page + 1532 + item * 372, kAwardPointPane, results_scroll::kIntegerMessage,
                                           LocalVs::awardTotals[i]);
        }
        *ctx = after;
    };
    if (fits) { MKW_GUEST_NEXT(805BCDC4)(ctx); wholePoints(); return; }
    RT_LOGF("local-vs", "award results: a rank without an item, that racer is left out\n");
    const uint32_t mode = Memory::Read8(page + 5998);
    const uint32_t flag = (int32_t((mode | ~2u) - ((mode - 2u) >> 1)) < 0) ? 1u : 0u;  // the game's r30
    const auto setValues = [&](uint32_t item, uint32_t player) {
        *ctx = saved;
        ctx->gpr[3] = page + 1532 + item * 372;
        ctx->gpr[4] = player;
        ctx->gpr[5] = teams;
        ctx->gpr[6] = flag;
        InvokeIndirectCpu(MKW_GADDR(805BBBD0), ctx);  // AwardDemoResultItem::SetValues(item, player, teams, r6)
    };
    // As the game: with teams every item starts as slot 11's (hidden when that slot is empty);
    // without, the items past the racers take the empty slots of their own number.
    if (teams != 0) for (uint32_t k = 0; k < kItems; ++k) setValues(k, kItems - 1);
    for (uint32_t i = 0; i < count; ++i)
        if (const uint32_t item = itemOf(i); item < kItems) setValues(item, i);
    if (teams == 0) for (uint32_t k = count; k < kItems; ++k) setValues(k, k);
    *ctx = saved;
    wholePoints();
}
REGISTER_NATIVE_WRAPPER_AS(0x805BCDC4, LocalVs_AwardResultItems_805bcdc4, "LocalVs_AwardResultItems_805bcdc4");

// RacedataPlayer::ComputeGPRank (0x8052DAF0): the GP rank (3 stars .. E) adds a driving score
// (+0xDE, s16, 1000/700/400/200/0) and the cup points (+0xDA, u16: 60/52/40/20, made for 12 racers'
// scoring, 4 wins = 60); 0 is 3 stars, 7 is E. Past 12 racers the points are scaled to that range
// for the call: points * 60 / (first place's points * 4 races).
extern "C" void LocalVs_ComputeGpRank_8052daf0(CpuContext* ctx) {
    const uint32_t player = ctx->gpr[3];
    const uint32_t count = local_vs_detail::RaceCount();
    if (count <= 12 || player < 0x80000000u) { MKW_GUEST_NEXT(8052DAF0)(ctx); return; }
    const uint32_t best = std::max<uint32_t>(LocalVs::PointsFor(1, count) * 4, 1);
    const uint32_t total = Memory::Read16(player + 0xDA);
    uint32_t whole = total;
    if (total == LocalVs::kFieldFull) {  // more than the field holds (4 wins of 10,000 racers are 83,600): the number kept for this slot
        const uint32_t racedata = Memory::Read32(MKW_GADDR(809BD728));
        for (uint32_t slot = 0; slot < 12; ++slot) {
            if (player != local_vs_detail::Player(racedata + 0x20, slot) && player != local_vs_detail::Player(racedata + 0xC10, slot)) continue;
            whole = std::max(total, slot < LocalVs::awardTotals.size() ? LocalVs::awardTotals[slot] : LocalVs::SeriesTotal(slot, total));
            break;
        }
    }
    Memory::Write16(player + 0xDA, uint16_t(std::min<uint32_t>(whole * 60 / best, 60)));
    MKW_GUEST_NEXT(8052DAF0)(ctx);
    Memory::Write16(player + 0xDA, uint16_t(total));
}
REGISTER_NATIVE_WRAPPER_AS(0x8052DAF0, LocalVs_ComputeGpRank_8052daf0, "LocalVs_ComputeGpRank_8052daf0");

// Battles load each kart from a team-coloured archive (Race/Kart/<kart>_red-<char>.szs, _blue), which
// the disc has only for the standard kart and bike (S/M/L: KartId 0-2, 18-20). Any other vehicle
// asked for an archive that does not exist (Kart::BRRESHandle::LoadKartBRRES then read a null file).
// ArchiveMgr::LoadKartArchive(this, player, kart, character, colour 0 red / 1 blue / 2 none, ...)
// and its second-array twin load such a vehicle's normal archive instead: it keeps its own colours,
// and its team still shows on the balloons, minimap and name tags.
namespace {
bool TeamColouredKart(uint32_t kart) { return kart <= 2 || (kart >= 18 && kart <= 20); }
} // namespace
void KartLod_OnLoadKartArchive(CpuContext* ctx);  // kart_lod.cpp: CPUs' low-detail models
extern "C" void LocalVs_BattleKartArchive_80540e3c(CpuContext* ctx) {
    if (ctx->gpr[7] < 2 && !TeamColouredKart(ctx->gpr[5])) ctx->gpr[7] = 2;
    if (!BaseSkins::OnLoadKartArchive(ctx)) KartLod_OnLoadKartArchive(ctx);  // a skin has no low-detail set
    MKW_GUEST_NEXT(80540E3C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80540E3C, LocalVs_BattleKartArchive_80540e3c, "LocalVs_BattleKartArchive_80540e3c");
extern "C" void LocalVs_BattleKartArchive2_80540f90(CpuContext* ctx) {
    if (ctx->gpr[7] < 2 && !TeamColouredKart(ctx->gpr[5])) ctx->gpr[7] = 2;
    BaseSkins::OnLoadKartArchive(ctx);
    MKW_GUEST_NEXT(80540F90)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80540F90, LocalVs_BattleKartArchive2_80540f90, "LocalVs_BattleKartArchive2_80540f90");

// GP class page: Pages::GPClassSelect::OnButtonClick (0x8083F988) copies the button's vehicle
// restriction (table 0x808AD148: 50cc karts only 0, 100cc bikes only 1, the rest both 2) to the
// global context (SectionMgr +0x98, +0x74), which the vehicle menus read. Every class races with
// karts and bikes: the restriction is raised to both after the click (the labels: vs_racers_option.cpp).
extern "C" void LocalVs_GpClassClick_8083f988(CpuContext* ctx) {
    MKW_GUEST_NEXT(8083F988)(ctx);
    const uint32_t mgr = Memory::Read32(MKW_GADDR(809C1E38));
    const uint32_t global = mgr ? Memory::Read32(mgr + 0x98) : 0;
    if (global != 0 && Memory::Read32(global + 0x74) < 2) Memory::Write32(global + 0x74, 2);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083F988, LocalVs_GpClassClick_8083f988, "LocalVs_GpClassClick_8083f988");

// The vehicle menus in a battle: the preview models came from Scene/Model/Kart/<char>-allkart_BT.szs
// (red and blue standard kart and bike only) as <kart>_red/_blue.brres, so every other vehicle
// showed a "?", and MultiKartSelect listed only the standard kart and bike. IsBattle (0x80860A8C)
// reads false for exactly those callers in an offline battle: the menus load the normal allkart
// archive and offer every vehicle. (The race itself still loads team colours where they exist.)
extern "C" void LocalVs_IsBattle_80860a8c(CpuContext* ctx) {
    switch (ctx->lr) {
    case 0x805F55A0: case 0x805F563C:  // Pages::ModelRenderer::OnActivate: team colour, archive colour
    case 0x805F5778: case 0x805F5834:  // LoadKartModelsByCharacter and its twin: archive colour
    case 0x8081E594: case 0x8081EDF8:  // MenuModelBRRESHandle::BindKartBRRES / LoadKartModel: names
    case 0x8084A46C: case 0x8084A618:  // MultiKartSelect::FillPossibleKarts and its count
        if (const uint32_t rd = Memory::Read32(MKW_GADDR(809BD728)); rd != 0 && Memory::Read32(rd + 0x1760) == 3) {
            ctx->gpr[3] = 0;
            ctx->cr = (ctx->cr & 0x0FFFFFFFu) | 0x20000000u;  // cr0 = eq, as the vanilla cmpwi r0, 0
            return;
        }
        break;
    default: break;
    }
    MKW_GUEST_NEXT(80860A8C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80860A8C, LocalVs_IsBattle_80860a8c, "LocalVs_IsBattle_80860a8c");

// Battle balloons on any vehicle: Kart::Link::GetBalloonsPosition (0x8059098C) returns the vehicle's
// balloon anchor from its parameters (kart +0x20 -> +0x140, bike +0x24 -> +0xA0), and only the
// standard kart and bike have one; every other vehicle's is (0, 0, 0), so its balloons sat at the
// vehicle's origin, low in the body. A zero anchor takes the standard vehicle's of the same type and
// weight class (KartId: karts 0-17, bikes 18-35, small/medium/large = id % 3), as the disc has it.
extern "C" void LocalVs_BalloonsPosition_8059098c(CpuContext* ctx) {
    const uint32_t kart = Memory::Read32(Memory::Read32(Memory::Read32(ctx->gpr[3])) + 4);
    MKW_GUEST_NEXT(8059098C)(ctx);
    const uint32_t v = ctx->gpr[3];
    if (kart >= 36 || TeamColouredKart(kart) || Memory::Read32(v) != 0 || Memory::Read32(v + 4) != 0 ||
        Memory::Read32(v + 8) != 0)
        return;
    static constexpr float kStandard[2][3][3] = {
        {{165.f, -40.f, 140.f}, {180.f, -50.f, 180.f}, {200.f, -60.f, 225.f}},   // Standard Kart S/M/L
        {{160.f, -60.f, 185.f}, {170.f, -65.f, 230.f}, {185.f, -65.f, 280.f}}};  // Standard Bike S/M/L
    const float* s = kStandard[kart >= 18][(kart >= 18 ? kart - 18 : kart) % 3];
    for (uint32_t k = 0; k < 3; ++k) {
        uint32_t u;
        std::memcpy(&u, &s[k], 4);
        Memory::Write32(v + 4 * k, u);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8059098C, LocalVs_BalloonsPosition_8059098c, "LocalVs_BalloonsPosition_8059098c");

// Retro Rewind's leaderboard display (rr-pulsar UI/Leaderboard/LeaderboardDisplay.cpp; L/R or the
// d-pad toggles names and times) refills every result row after the page is filled:
// fillLeaderboardResults gives row i the racer in place i + 1 (Raceinfo playerIdInEachPosition)
// through fillLeaderboardResult (0x81859FDC, CtrlRaceResult&, playerId), which calls FillName or
// FillFinishTime. Past 12 racers the rows show a window (149th-160th), so each row got the name of
// a top-12 racer under another racer's icon and place (the player's own row a CPU's skin name;
// the series standings page, which Retro Rewind does not refill, was right). The row's racer is
// the one this page shows in it. Known Retro Rewind build only.
extern "C" void LocalVs_RrFillLeaderboardResult_81859fdc(CpuContext* ctx) {
    using namespace results_scroll;
    if (ModBuild::HasKnownRetroRewindCode() && page != 0 && count > kRows) {
        for (uint32_t row = 0; row < kRows; ++row) {
            if (Control(page, row) == ctx->gpr[3]) {
                static uint32_t logged = 0;
                if (ctx->gpr[4] != rowPlayer[row] && logged < 24) {
                    ++logged;
                    RT_LOGF("local-vs", "leaderboard row %u: racer %u (Retro Rewind's display gave %u)\n", row,
                            rowPlayer[row], ctx->gpr[4]);
                }
                ctx->gpr[4] = rowPlayer[row];
                break;
            }
        }
    }
    MKW_GUEST_NEXT(81859FDC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x81859FDC, LocalVs_RrFillLeaderboardResult_81859fdc, "LocalVs_RrFillLeaderboardResult_81859fdc");
