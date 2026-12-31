#pragma once

// mkw100 overflow player slots (docs/mkw100/DESIGN.md, layout decision).
//
// RacedataScenario keeps its 12 inline RacedataPlayer slots (stride 0xF0) because 185 functions
// read the settings behind them at fixed displacements. Players 12..kMaxPlayers-1 live in a guest
// region of their own: player i gets a kWindow-sized window at kOverflowBase + (i - 12) * kWindow,
// laid out like the Racedata object itself, so one slot exists per scenario (race, menu, award)
// at the same offset it would have had in Racedata.
//
// The translator rewrites every `mulli rD, rA, 0xF0` that provably indexes a Racedata player slot
// (projects/mkwii/mkw100/player-slot-sites.txt, scripts/mkw100/slot_sites.py) into
// MKW100_PlayerSlotOffset(rA). The game then adds that to Racedata or a scenario pointer and
// dereferences a slot field: for i < 12 the result is i * 0xF0 exactly (the N=12 race is
// unchanged); for i >= 12 it is the delta that moves Racedata + i * 0xF0 + disp into player i's
// window at the same offset.

#include <cstdint>

namespace PlayerSlots {

inline constexpr uint32_t kInlineSlots = 12;
inline constexpr uint32_t kStride = 0xF0;
// Capacity, not the race size: the race uses as many slots as have a player type set.
// Racer counts and ids are u8 in the game, and 0xFF means "none". Past 127 the game's signed racer
// bytes are rewritten sites (array-sites.txt, kind sbyte; docs/mkw100/255-racers.md); past 255 the
// byte loads and stores of racer values are (kind wbyte, guest_abi/wide_bytes.h,
// docs/mkw100/past-255.md).
inline constexpr uint32_t kMaxPlayers = 10240;
// One window per overflow player; must cover Racedata's three scenarios (Racedata + 0x23F0; the
// last player field ends at 0x18F8).
inline constexpr uint32_t kWindow = 0x2400;
// Above the locked cache (0xE0000000, 1 MiB and a page); nothing on a Wii maps it, and the GPU never
// reads a slot. 90 MiB: 10228 windows of 9 KiB. (Up to 4096 racers they were at 0xA0000000, where the
// second extra RAM is now, guest_abi/memory.h.)
inline constexpr uint32_t kOverflowBase = 0xE1000000;
inline constexpr uint32_t kOverflowSize = 0x5A00000;
static_assert((kMaxPlayers - kInlineSlots) * kWindow <= kOverflowSize);
static_assert(kWindow >= 0x23F0);

inline constexpr uint32_t kRacedataGlobal = 0x809BD728;  // System::RaceConfig::spInstance
inline constexpr uint32_t kScenarioOffsets[3] = {0x20, 0xC10, 0x1800};  // race, menu, award
inline constexpr uint32_t kPlayersOffset = 0x8;  // inside a scenario

// The racers this game was started for (LocalVs::PlanStart), at least 4096: what sets up every slot or
// array element stops there, so a start for few racers does not build 10240 of everything.
inline uint32_t g_capacity = 4096;
inline uint32_t Capacity() { return g_capacity; }

// Guest address of scenario-relative player `index` (any index) of the scenario at `scenario`.
uint32_t PlayerAddress(uint32_t racedata, uint32_t scenario, uint32_t index);

} // namespace PlayerSlots

// Called by translated code at each rewritten 0xF0 site; see above.
extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

// Called at each `deref` site instead of computing slot + displacement: `slot` is a Racedata or
// scenario pointer plus a rewritten product for player i (inline or in i's window), and the access
// lands in player i + k's slot (an unrolled loop's later players). Returns the field's address in
// player i + k's slot; for i + k < 12 that is slot + displacement exactly.
extern "C" uint32_t MKW100_PlayerSlotAddress(uint32_t slot, uint32_t displacement);
