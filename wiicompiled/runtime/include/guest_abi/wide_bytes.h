#pragma once

// mkw100 past 255 racers (docs/mkw100/past-255.md): racer counts, racer ids and places the game
// keeps in u8 fields. The wbyte sites in projects/mkwii/mkw100/array-sites.txt (the byte loads and
// stores the `!trace-ubyte` research build found following the racer count) go through
// MKW100_WideLoad / MKW100_WideStore: the byte itself stays where the game keeps it, and a value
// of 0x100..kLimit-1 is also kept here, by guest address. A load returns the kept value while the
// byte still holds its low 8 bits; once anything else writes the byte, the byte wins again.
//
// All of this is off unless a race of more than 255 racers was asked for (Enable): up to 255 the
// sites behave exactly like the plain byte access they replace.
//
// Known limit: a value of exactly 255 is the game's "none" (0xFF) and stays a plain byte, so
// racer 255 can read as "none" wherever the game checks for 0xFF.

#include <cstdint>

namespace WideBytes {

inline constexpr uint32_t kLimit = 0x4000;  // above PlayerSlots::kMaxPlayers, which is a count too

// Whether values past 255 are kept (a race of more than 255 racers was asked for).
bool Enabled();
void Enable(bool on);

// The byte at `address`, or the value kept for it while the byte still matches its low 8 bits.
uint32_t Read(uint32_t address);
// Writes the low byte of `value` and keeps `value` when it is 0x100..kLimit-1.
void Write(uint32_t address, uint32_t value);
// Asks the processor early for the value kept for the byte at `address`, for a loop that comes to it soon. Only a hint.
void Ask(uint32_t address);
// Forgets every value kept in [address, address + size): a block given out again.
void Forget(uint32_t address, uint32_t size);
// Kept values of [src, src + size) follow a block copy to dst.
void Copy(uint32_t dst, uint32_t src, uint32_t size);
// Kept values of [a, a + size) and [b, b + size) change places along with the blocks (no overlap).
void Swap(uint32_t a, uint32_t b, uint32_t size);
// Debugging (MKW100_HEAP_GUARD, race_heap.cpp): marks or clears guest words in RAM that a Write must
// not touch; a Write into a marked word logs the address, the value and the host stack.
void Trap(uint32_t address, uint32_t words, bool on);
// Whether any word of [address, address + size) is marked by Trap.
bool Trapped(uint32_t address, uint32_t size);

// A u8 racer id, count or place a guest function got in a register: past 255 racers the whole
// value a wbyte load gave, else its low byte as the game's code would use it.
inline uint32_t Racer(uint32_t reg) { return Enabled() && reg < kLimit ? reg : reg & 0xFF; }

} // namespace WideBytes

// wbyte sites: `lbz rD, disp(base)` / `lbzx` becomes rD = MKW100_WideLoad(base, disp); `stb` / `stbx`
// becomes MKW100_WideStore(rS, base, disp).
extern "C" uint32_t MKW100_WideLoad(uint32_t base, int32_t disp);
extern "C" void MKW100_WideStore(uint32_t value, uint32_t base, int32_t disp);
// wtrunc sites, and scale sites that are `rlwinm` byte extracts: `rlwinm rA, rS, shift, 24 - shift,
// 31 - shift` (or `andi. rA, rS, 0xFF`, shift 0) on a racer value becomes rA = MKW100_WideTrunc(rS,
// shift): the low byte shifted, except that past 255 racers a value of 0x100..kLimit-1 keeps its bits.
extern "C" uint32_t MKW100_WideTrunc(uint32_t value, uint32_t shift);
// wclear sites: a halfword or word store (or stmw) over kept racer bytes, a zero fill or a reset,
// first forgets the values kept in [base + disp, base + disp + size).
extern "C" void MKW100_WideForget(uint32_t base, int32_t disp, uint32_t size);
// Diagnostic builds only (`!trace-trunc`): called before every other byte extract, extsb and byte
// store with the value it cuts (site: instruction address, bit 0 a store, bit 1 not); lists in
// MKW100_TRACE_TRUNC the sites that cut a value of 0x100..kLimit-1.
extern "C" void MKW100_TraceTrunc(uint32_t value, uint32_t site);
// Diagnostic builds only (`!trace-wide`): called before every other load and store of 1, 2 or 4
// bytes (site: instruction address, bit 0 store, bit 1 not a byte); lists in MKW100_TRACE_WIDE the
// sites that touched a byte holding a kept value.
extern "C" void MKW100_TraceWide(uint32_t base, int32_t disp, uint32_t size, uint32_t site);
