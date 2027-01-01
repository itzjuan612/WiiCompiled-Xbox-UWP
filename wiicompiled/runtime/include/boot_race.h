#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct CpuContext;

// `--race[=<course id>]`: boot straight into a 1P VS race instead of the title screen.
// `--race-cpu`: the same, with the local racer driven by the CPU.
// `--race-players=N`: race with N racers (default 12); 13+ use the overflow player slots.
namespace BootRace {
// False when `arg` is not a boot-race option; throws on a malformed one.
bool ParseArgument(std::string_view arg);
bool Requested();
// This run of the game began in a race: the title screen and the licence page were skipped, so the player has no licence and no name.
bool StartedInRace();
// The racers a requested boot race asks for (--race-players, 12 by default), 0 without one.
uint32_t Players();
// `--boot-menu[=LICENSE]`: the game starts in the main menu with that save license (default 0) and a
// GameCube pad on port 1, as after the title screen, through the game's own developer boot arguments
// (-s -l -p). No boot race; for the in-game room's tests (--netplay-auto-*).
bool BootMenu();
// Netplay (a host sends its race to everyone): the race's options as arguments ParseArgument takes
// (course, racers, mode, laps, CPU tier, racer choices), and back to the defaults before a joiner
// parses the host's. Who drives (--race-auto, --race-cpu) and --lockstep stay.
std::vector<std::string> SetupArguments();
void ResetSetup();
// Racer `racer` drives this character and vehicle (a human's own choice), or the override, if any.
void SetRacer(uint32_t racer, uint32_t character, uint32_t vehicle);
std::optional<std::pair<uint32_t, uint32_t>> RacerFor(uint32_t racer);
// `--race-cpu`: every racer is CPU driven with fixed RNG seeds, so the race is repeatable.
bool CpuDriven();
// `--race-auto`: player 0 stays a real local racer, driven by a scripted GameCube pad
// (runtime/src/hle/auto_driver.cpp), with the same fixed RNG seeds, so human-only code paths are
// tested and the race is repeatable.
bool AutoDriven();
// `--race-cpu` or `--race-auto`: a repeatable test race (fixed seeds, race oracle, lockstep allowed).
bool Scripted();
// `--race-studio`: a race to play or to watch, not a test, whoever drives (hle/race_studio.h, scripts/mkw100/start-race.ps1):
// the grid along the road, the player's own frame rate settings, and the game goes on after the race.
bool Studio();
// `--race-start=<place>`: the place the player's racer starts in, 0 for the usual one (last).
uint32_t StartPlace();
// `--race-number=<1..999999>` or `random` (one for this start of the game): other random numbers from the start on, so another race with the
// same settings; the same number is the same race again (computer-driven; it is in the log and in a video's list of moments). 0 without.
uint32_t RaceNumber();
uint32_t RaceNumberMix();  // to mix into a random generator's fixed start value; 0 without, and online
// `--lockstep` (with --race-cpu or --race-auto): from the first race frame on, VI retraces follow produced frames
// instead of the wall clock (VI_HLE_EnableLockstep), so a slow host cannot change the race.
bool Lockstep();
// `--heap-check`: walk every ExpHeap whenever the game switches heap group ids (between the
// race scene's subsystem creations) and name the group whose work broke a heap
// (runtime/src/hle/heap_check.cpp). A diagnostic for N-player overruns; slow.
bool HeapCheck();
// The section the boot race runs in (1P VS, Team VS, battle or GP).
uint32_t Section();
// SectionMgr::SetNextSection's section, or the boot race's if the game has shown the page that makes the save file first (boot_race.cpp).
uint32_t AfterNotice(CpuContext* ctx, uint32_t section);
// Netplay's in-game room: the race its host set up (the options above, from the host's Start),
// started from the main menu like the boot race (the same menu scenario, then the race section).
// False when no race is set up. EndMenuRace: back to no boot race once the game is in the menus again.
bool StartMenuRace(CpuContext* ctx);
void EndMenuRace();
// Racedata::InitRace (player_slots.cpp), before it copies the menu scenario: a race of netplay's
// online-pages room writes its setup again, as the stock vote pages may have written their online
// race over it after StartMenuRace (wfc9-modes: page 0x90 opened as the race began; GMDataOnlineVS
// with 14 players crashed).
void ReapplyMenuRace();
// Netplay's online-pages room: the next menu race is race `index` (from 0) of a series whose points
// add up (a GP of the room's races). Race 0 clears every racer's points; a later race carries the
// totals on as the game does between offline VS races (RacedataScenario::AdvanceRace). -1: not a
// series (every race on its own, the in-game panel's room).
void SetSeriesRace(int index);
// The series so far, as the host's Start carries it to the room (netplay_protocol.h): per racer its
// points total (u16, little-endian) and its place in the last race (u8). SetSeriesState: a newcomer
// takes the host's.
std::vector<uint8_t> SeriesBytes();
void SetSeriesState(const uint8_t* data, size_t size);
} // namespace BootRace
