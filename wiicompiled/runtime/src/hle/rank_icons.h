#pragma once

#include <cstdint>

struct CpuContext;

// mkw100 position icons for 13th and up (runtime/src/hle/rank_icons.cpp).
namespace RankIcons {

// The race HUD position counter `control` (CtrlRaceRankNum) of a racer whose place is `place` now, once a frame after the counter's
// own update. It shows the place the game's counter takes when it is turned away: for 13+ its texture pattern's 12th entry
// is the place's icon, for 1..12 the stock texture. With `showRacers` the picture has "/<racers>" under the place.
// A picture that is not ready leaves the earlier one of this race; without one the counter is hidden until then.
// `atOnce`: the place the game has taken was set by us (another racer is filmed), so it is shown without a turn.
// Allocates in the race scene's heap through `ctx` and restores it.
enum class Counter {
    Picture,    // the counter shows one
    Waiting,    // hidden for a moment, the picture is on its way: draw nothing instead
    NoPicture,  // hidden, and there will be none (no glyph file, or no memory): draw the place some other way
};
Counter Show(CpuContext* ctx, uint32_t control, uint32_t place, uint32_t racers, bool showRacers = false, bool atOnce = false);

// Before the counter's own update: at rest with another place than the game has taken, the game is told so and turns it again.
void BeforeUpdate(uint32_t control);

// Hides the counter until the next Show: the place is drawn some other way ([local_vs] simple_place).
Counter Hide(uint32_t control);

// `place` (any, from 1st) is about to be shown: composes its picture ahead of time. At most one place per counter.
void Expect(uint32_t place, uint32_t racers, bool showRacers = false);

// The race HUD lap counter `control` (CtrlRaceLap) shows `lap` of `laps` in a race of more than 8, the most its own pictures go to:
// numbers put together from the race clock's digits. Once a frame, after the counter's own update.
void ShowLaps(CpuContext* ctx, uint32_t control, uint32_t lap, uint32_t laps);

// A race is being built (Raceinfo's constructor): forget the last race's buffers and counters,
// which lived in its scene heaps.
void NewRace();

} // namespace RankIcons
