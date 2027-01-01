#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
struct CpuContext;
namespace LocalVs {
void Initialize();
// Offline races of this many racers and more, of the normal game and with one player, take the shortcuts patchzyy made for the largest ones.
// 256: measured 30.12.2026 on Luigi Circuit, real grid: 384 racers 42 -> 60 steps a second, 504 racers 26 -> 54. A race of up to 255 stays
// step for step what it is without them.
inline constexpr uint32_t kLargeField = 256;
// The number that counts. Tests: MKW100_TEST_LARGE_FIELD=<13 or more> takes them from another one on, to find where they begin to pay.
// Never with 12 racers. Pictures (half_pictures_from), far looks and the crowd's rule have numbers of their own.
inline uint32_t LargeFieldFrom() {
    static const uint32_t from = [] {
        const char* const text = std::getenv("MKW100_TEST_LARGE_FIELD");
        return text != nullptr ? uint32_t(std::max(std::atoi(text), 13)) : kLargeField;
    }();
    return from;
}
bool LargeField();
// Of all that, only how the scene and the karts are drawn (scene_groups.cpp), the heads on the minimap (child_draw_order.cpp), and one
// copy of a kart archive for everybody with that kart and character (kart_archive_share.cpp), which karts need to be drawn together:
// already from this many racers on. Nothing of the race changes with it, so a race of up to 255 stays step for step what it was, and
// racer numbers stay bytes. A smaller race with the whole pack in view was slower than a race of 1,000 before (Ryzen 7 PRO 6850U,
// countdown: 110 steps a second at 100, 81 at 150, 65 at 200, 53 at 250). Not taken along: the 11 threads, which cost 6 % at 250.
// Not online, not in a mod's build, not with a second player.
// Tests: MKW100_TEST_DRAW_TOGETHER=<13 or more>; 256 is as it was.
inline constexpr uint32_t kDrawTogether = 100;
inline uint32_t DrawTogetherFrom() {
    static const uint32_t from = [] {
        const char* const text = std::getenv("MKW100_TEST_DRAW_TOGETHER");
        return std::min(LargeFieldFrom(), text != nullptr ? uint32_t(std::max(std::atoi(text), 13)) : kDrawTogether);
    }();
    return from;
}
bool DrawsTogether();
bool SharesKarts();  // the same for a race that is still loading: Raceinfo does not have to be there yet
// Whether a race of so many needs racer numbers past a byte (guest_abi/wide_bytes.h). LargeField asks for them, so a lower start of it
// needs them too. Shared kart archives, without which karts cannot be drawn together, do not: SharesKarts.
inline bool NeedsWideBytes(uint32_t racers) { return racers > 0xFF || (LargeFieldFrom() <= 0xFF && racers >= LargeFieldFrom()); }
bool HideNames();  // no names above the racers in this race ([local_vs] big_race_names)
bool SimulationOnlyTick();
// From this many racers on only every second picture is drawn, the race itself the same (F10, Screen and sound, Advanced;
// [local_vs] half_pictures_from, 0 never). The default is here only.
inline constexpr int kHalfPicturesFrom = 0;  // never
void BindSettings();  // for the F10 menu (settings_menu.h): these, and those of the files that only have a few
void DrawHud();
void TestItems(CpuContext* ctx, uint32_t raceinfo);
// F10 "Finish race / battle now" and MKW100_TEST_FINISH, polled every race frame.
void PollFinishNow(CpuContext* ctx);
// Everybody still racing finishes now, in the order they are in, from this race time on (knockout.cpp).
void FinishRace(CpuContext* ctx, uint32_t ms);
// --race-end-after-first=<seconds>: offline, the race ends this long after the first racer finished; the others finish in their places.
bool ParseEndAfterFirst(std::string_view arg);
// Adaptive frame skip past 12 racers: 30 FPS rendering while the race cannot keep 60, every race frame.
void AdaptiveFramerate(CpuContext* ctx);
// As a frame begins: one that is late does not wait for the next retrace.
void LateFrame(CpuContext* ctx);
// The running race at half rendering rate (on) or as AdaptiveFramerate has it (off), for a netplay
// watcher catching up (netplay.cpp). ctx null: only lets AdaptiveFramerate decide again.
void ForceHalfRate(CpuContext* ctx, bool on);
void PrepareRace(uint32_t racedata);
// After RaceConfig::InitRace: past 12 racers in GP, every racer's start position from the cup standings.
void AfterInitRace(uint32_t racedata);
// Raceinfo was built: the position counters' first pictures (rank_icons.cpp) are composed while the race loads.
void ExpectStartPlaces(uint32_t raceinfo);
bool UnlocksEnabled();
// The menu series whose CPU roster is dealt (1, 2, ...; 0 before the first). Direct-boot races keep 0.
uint32_t SeriesId();
// "Impossible CPUs": Hard CPUs get the faster speed and always-on action tables of ai_impossible.cpp.
bool ImpossibleCpus();  // CpuTier() > 0
// Above Hard (ai_impossible.cpp): 0 none, 1 Very Hard, 2 Impossible. The CPU row's top options.
int CpuTier();
void SetCpuTier(int tier);
// The CPU speed added above Hard (ai_impossible.cpp) for tier 1 (Very Hard) and 2 (Impossible), F10.
int CpuSpeedBoost(int tier);
// Retro Rewind Lap KO past 12 racers: knockouts per lap, 1-25, or 0 for Retro Rewind's own setting (F10).
int LapKoPerLap();  // --race-very-hard / --race-impossible, for this run only
// Racers for the next single-player VS series, 1..PlayerSlots::kMaxPlayers (F10 and the VS rules page).
int DesiredCount();
// Coin Runners always has 12 racers: with more the game crashes while it loads, or the battle never ends. DesiredCount itself stays.
constexpr uint32_t kCoinRacers = 12;
// DesiredCount for what the menus are set to: at most kCoinRacers once Coin Runners is picked. For the battle's team screen (team_ui.cpp).
uint32_t MenuRacers();
// A sentence on the screen for some seconds, a new line at each \n. NoteCoinRacers: why Coin Runners has fewer racers than asked for.
void Note(std::string text);
void NoteCoinRacers();
// The setting itself and the most it may hold: past MaxRacers it counts from the next start of the game (F10, the racers row of the rules pages).
int WantedCount();
int MaxSetting();
// The most racers this start of this product runs.
int MaxRacers();
// The same online, where nobody has tried more than 255.
int MaxOnlineRacers();
// What this start of the game is made for: up to 255 racers, or the racers setting (or --race-players)
// rounded up to a multiple of 2048. The renderer's frame buffers and the second extra RAM (guest_abi/memory.h) are
// made once, so MaxRacers stays there until the next start. Called once, before the guest memory and
// the renderer are made; without it MaxRacers stays at 2048.
uint32_t PlanStart(uint32_t bootPlayers);
// The renderer's frame buffers for that, in bytes (0: its own sizes), and how many staging buffers
// hold all of them together. [local_vs] graphics_memory: "save" makes 2 of those instead of 5, "full"
// never does, "auto" does past 2048 racers on a PC with less than 24 GB.
struct FrameBuffers { uint64_t vertex, uniform, index, storage; uint32_t staging; };
FrameBuffers StartFrameBuffers();
// Local players in the menu scenario (slots 0-3 of type 0), for split screen.
uint32_t LocalPlayers();
// Local players the menus were entered with (1P-4P): the section's own count, 0 without a section.
uint32_t SectionLocalPlayers();
// [local_vs] speedometer (F10): the race HUD speedometer (hud_speedometer.cpp; ImGui in mod products).
bool SpeedometerEnabled();
// [local_vs] warnings (F10): which items coming from behind get the icon and the beep (shell_warning.cpp).
enum class Warnings : uint32_t { All, Nearest, OnlyBlue };
Warnings ItemWarnings();
void SetDesiredCount(int count);
// Retro Rewind KO past 12 (rr_ko_modes.cpp): the series goes on with these racers of the last race,
// in this order (the menu scenario was compacted the same way).
void KoKeep(const std::vector<uint32_t>& kept);
// [local_vs] laps (F10): laps for offline GP and VS races, 1..9; 0 keeps the game's 3 (race_laps.cpp).
int Laps();
// [local_vs] crowd (F10): what karts in a crowd near the camera do (far_pairs.cpp), in races of kCrowdRacers and more. With fewer, all
// karts are solid everywhere.
constexpr uint32_t kCrowdRacers = 600;
enum class CrowdRule { Push, Through, Solid };
CrowdRule Crowd();
CrowdRule CrowdRuleOf(std::string_view name);  // "push", "through" or "solid"; the default for anything else
// [local_vs] items_out (F10): how many items may be out in the whole race before the boxes stop giving triple shells and bananas
// (item_limits.cpp): the game's 30, 30 up to 255 racers and then more, up to as many as the field from 1,000, or always as many as the field.
enum class ItemsOut { Original, Some, Field };
constexpr ItemsOut kItemsOutDefault = ItemsOut::Some;
ItemsOut CurrentItemsOut();
std::vector<uint32_t> PlayerCharacters();  // of the human racers, 1 to 4, as the menus have them
bool CarefulCpus();  // computer racers fall off and get stuck less (cpu_way.cpp)
void CarefulCpusThisRun();  // --race-careful-cpus
bool PlainMap();    // every head on the minimap drawn on its own, as the game does ([local_vs] plain_map)
bool PlaceSound();  // the sound when a player's place changes, in any race (rank_sound_pitch.cpp)
void SetBootLaps(int laps);  // --race-laps, for this run only
// The results after the race roll by themselves from your place up to the winner ([local_vs] results_scroll, F10; --race-results=scroll for
// one run). A recorded video goes on until they are there (race_recorder.cpp).
void ScrollResultsThisRun();
void NewRaceResults();
bool ResultsStillScroll();
void HideListDpad(uint32_t holder);  // a pad was updated: its D-pad moves the results list, not a pack's names and times
// The run's --race-laps (0: none) and --race-very-hard / --race-impossible tier (0: none), and back to
// none (netplay applies the host's instead).
int BootLaps();
int BootCpuTier();
void ResetBootOptions();
// Expanded (13+) offline VS balancing, F10 and Config.toml [local_vs] scoring / item_distribution.
enum class Scoring : uint32_t { Steps, ClassicSpread, ClassicTop12, Linear };
// F10 "Show the minimap" ([local_vs] minimap, default on); display only.
bool ShowMinimap();
// F10 "Your own Thunder Cloud makes you giant" ([local_vs] mega_cloud, default off): on, offline, and no mod that may have its own.
bool MegaCloud();
enum class ItemDistribution : uint32_t { Even, Generous, Tight, ClassicTop11 };
ItemDistribution CurrentItemDistribution();
// Debug item cycler (runtime/src/hle/item_cycler.cpp), any offline race.
enum class ItemCycler : uint32_t { Off, Debug, Infinite };
ItemCycler CurrentItemCycler();
// Points for finishing `place` (1-based) of `count` racers under the current scoring.
uint32_t PointsFor(uint32_t place, uint32_t count);
// A racer's series points. The game's fields (menu and race scenario player +0xDA, before the last race +0xD8) are u16, and a
// win among 10,240 racers is 12,800 points: they stop at 65,535 and the whole number is kept here. `field` is what the game has.
uint32_t SeriesTotal(uint32_t racer, uint32_t field);
// The next race: the totals become the points before it, as +0xDA -> +0xD8.
void AdvanceSeriesTotals();
// The awards: the whole points of the racers in slots 0 to 11, which the page shows.
void SetAwardTotals(std::vector<uint32_t> totals);
// The 0-based ItemSlot.bin row (of `rows`) that race position `position` (0-based) of `count` draws from.
uint32_t ItemRowFor(uint32_t position, uint32_t count, uint32_t rows);
uint32_t ItemRowFor(uint32_t position, uint32_t count, uint32_t rows, ItemDistribution distribution);
}
