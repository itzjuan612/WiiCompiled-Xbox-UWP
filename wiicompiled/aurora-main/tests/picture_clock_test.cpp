#include "gfx/picture_clock.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <vector>

namespace aurora::gfx {
namespace {
constexpr uint64_t Second = 1'000'000'000;
constexpr uint64_t Step = 16'666'000; // what the runtime's retraces are apart
constexpr uint64_t Start = 5 * Second;

struct Shown {
  double at = 0.0;       // ms
  double position = 0.0; // steps
  double lag = 0.0;      // ms since the step that ends after this picture was complete
};

struct Run {
  std::vector<Shown> pictures;
  double delay = 0.0;
  uint64_t stalls = 0;
  size_t mostPerStep = 0;
};

// Plays `steps` steps. `complete(i, before)` tells when step i is complete, given the one before.
Run play(const DisplayGrid& grid, size_t steps, const std::function<uint64_t(size_t, uint64_t)>& complete,
         uint64_t work = 1'500'000) {
  PictureClock clock;
  Run run;
  uint64_t at = Start;
  for (size_t i = 0; i < steps; ++i) {
    at = complete(i, at);
    const auto pictures = clock.advance(at, at + work, Step, grid);
    run.mostPerStep = std::max(run.mostPerStep, pictures.size());
    for (const auto& picture : pictures) {
      EXPECT_GE(picture.showNanos, at + work) << "shown before it is ready, step " << i;
      EXPECT_GE(picture.weight, 0.f);
      EXPECT_LE(picture.weight, 1.f);
      run.pictures.push_back({
          .at = static_cast<double>(picture.showNanos - Start) / 1e6,
          .position = static_cast<double>(i) - 1.0 + picture.weight,
          .lag = static_cast<double>(picture.showNanos - at) / 1e6,
      });
    }
  }
  run.delay = clock.delay_nanos() / 1e6;
  run.stalls = clock.stalls();
  return run;
}

uint64_t steady(size_t, uint64_t before) { return before + Step; }

DisplayGrid display(double hertz, bool phase = true, double wanted = 0.0) {
  const auto period = static_cast<uint64_t>(std::llround(1e9 / hertz));
  return {
      .periodNanos = period,
      .phaseNanos = phase ? Second + 1'234'567 : 0,
      .spacingNanos = wanted > 0.0 ? static_cast<uint64_t>(std::llround(1e9 / wanted)) : period,
      .free = !phase,
  };
}

// From `after` ms on: every picture of the display is used, and each moves on by what belongs to its time.
void expect_even(const Run& run, double period, double stepMs, double after, double tolerance = 0.02) {
  ASSERT_GT(run.pictures.size(), 10u);
  for (size_t i = 1; i < run.pictures.size(); ++i) {
    const auto& before = run.pictures[i - 1];
    const auto& now = run.pictures[i];
    ASSERT_GT(now.at, before.at);
    ASSERT_GE(now.position, before.position - 1e-6) << "backwards at " << now.at;
    if (before.at < after) {
      continue;
    }
    ASSERT_NEAR(now.at - before.at, period, period * 0.01) << "a gap at " << now.at << " ms";
    const double expected = period / stepMs;
    ASSERT_NEAR(now.position - before.position, expected, expected * tolerance + 0.005) << "uneven at " << now.at;
  }
}
} // namespace

TEST(PictureClock, EveryPictureOfADisplayMovesTheSame) {
  for (const double hertz :
       {75.0, 90.0, 100.0, 120.0, 144.0, 165.0, 170.0, 175.0, 180.0, 200.0, 240.0, 280.0, 360.0, 480.0}) {
    for (const bool phase : {true, false}) {
      SCOPED_TRACE(hertz);
      SCOPED_TRACE(phase);
      const auto run = play(display(hertz, phase), 1200, steady);
      expect_even(run, 1000.0 / hertz, Step / 1e6, 1000.0);
      EXPECT_EQ(run.stalls, 0u);
      EXPECT_LE(run.mostPerStep, static_cast<size_t>(std::ceil(hertz / 60.0 - 0.01)) + 1);
    }
  }
}

TEST(PictureClock, SlowerDisplaysGetTheRightMomentsToo) {
  for (const double hertz : {24.0, 30.0, 50.0, 59.94}) {
    SCOPED_TRACE(hertz);
    const auto run = play(display(hertz), 1500, steady);
    expect_even(run, 1000.0 / hertz, Step / 1e6, 1500.0);
  }
}

TEST(PictureClock, TheDelayIsAsShortAsItCanBe) {
  // Ready 1.5 ms after each step. The end of a step comes after the pictures before it, the first of which can be shown
  // then or up to a period later, when the display has its next time for it.
  for (const double hertz : {120.0, 144.0, 165.0, 240.0, 360.0}) {
    for (const bool phase : {true, false}) {
      SCOPED_TRACE(hertz);
      SCOPED_TRACE(phase);
      const auto run = play(display(hertz, phase), 2400, steady);
      const double period = 1000.0 / hertz;
      EXPECT_GE(run.delay, Step / 1e6 + 1.5 - period - 0.1);
      EXPECT_LE(run.delay, Step / 1e6 + 1.5 + 0.5);
      if (!phase && std::fmod(hertz, 60.0) == 0.0) {
        // Any time will do, and a step holds a whole number of pictures: the first is shown at once.
        EXPECT_LE(run.delay, Step / 1e6 + 1.5 - period + 0.9);
      }
    }
  }
}

TEST(PictureClock, UnsteadyWorkDoesNotShow) {
  std::mt19937 random{7};
  std::uniform_int_distribution<int64_t> jitter{-700'000, 700'000};
  for (const double hertz : {120.0, 144.0, 165.0, 240.0}) {
    SCOPED_TRACE(hertz);
    const auto run = play(display(hertz), 3600, [&](size_t i, uint64_t) {
      return Start + (i + 1) * Step + static_cast<uint64_t>(800'000 + jitter(random));
    });
    expect_even(run, 1000.0 / hertz, Step / 1e6, 4000.0);
  }
}

TEST(PictureClock, ThePeriodicHeavyStepIsExpected) {
  // Once in a second a step takes 4 ms longer.
  const auto run = play(display(165.0), 3600,
                        [](size_t i, uint64_t) { return Start + (i + 1) * Step + (i % 60 == 59 ? 4'000'000u : 0u); });
  expect_even(run, 1000.0 / 165.0, Step / 1e6, 4000.0);
}

TEST(PictureClock, AHitchIsAPauseAndNoLeap) {
  const auto run = play(display(165.0), 1800,
                        [](size_t i, uint64_t before) { return before + Step + (i == 900 ? 60'000'000u : 0u); });
  size_t gaps = 0;
  for (size_t i = 200; i < run.pictures.size(); ++i) {
    const double time = run.pictures[i].at - run.pictures[i - 1].at;
    const double way = run.pictures[i].position - run.pictures[i - 1].position;
    gaps += time > 7.0 ? 1 : 0;
    // It goes on where it stopped.
    EXPECT_LT(way, 6.06 / 16.666 * 1.03);
    EXPECT_GE(way, 0.0);
  }
  EXPECT_EQ(gaps, 1u);
  // The delay the pause left behind is gone again after a while.
  EXPECT_LE(run.delay, Step / 1e6 + 1.5 + 0.8);
}

TEST(PictureClock, A30FpsGameIsSpreadOverItsWholeStep) {
  const auto run = play(display(165.0), 900, [](size_t, uint64_t before) { return before + 2 * Step; });
  expect_even(run, 1000.0 / 165.0, 2 * Step / 1e6, 3000.0);
}

TEST(PictureClock, AGameThatFallsBehindStaysSmooth) {
  // 50 steps a second, and 45 in turns of one and two retraces.
  const auto slow = play(display(165.0), 1200, [](size_t, uint64_t before) { return before + 20'000'000; });
  expect_even(slow, 1000.0 / 165.0, 20.0, 4000.0);
  const auto turns =
      play(display(165.0), 1200, [](size_t i, uint64_t before) { return before + (i % 2 == 0 ? Step : 2 * Step); });
  expect_even(turns, 1000.0 / 165.0, 1.5 * Step / 1e6, 4000.0);
}

TEST(PictureClock, ChangingBetween60And30SettlesQuickly) {
  const auto run = play(display(165.0), 2400,
                        [](size_t i, uint64_t before) { return before + (i / 600 % 2 == 0 ? Step : 2 * Step); });
  size_t gaps = 0;
  for (size_t i = 200; i < run.pictures.size(); ++i) {
    gaps += run.pictures[i].at - run.pictures[i - 1].at > 7.0 ? 1 : 0;
    ASSERT_GE(run.pictures[i].position, run.pictures[i - 1].position - 1e-6);
  }
  EXPECT_LE(gaps, 45u);
}

TEST(PictureClock, FewerPicturesThanTheDisplayShows) {
  // 120 on a display with 165: not even, but each at a time the display has, and at the place that belongs to it.
  const auto run = play(display(165.0, true, 120.0), 1800, steady);
  const double period = 1000.0 / 165.0;
  const double first = run.pictures[300].at;
  size_t count = 0;
  for (size_t i = 301; i < run.pictures.size(); ++i) {
    const double time = run.pictures[i].at - run.pictures[i - 1].at;
    const double periods = time / period;
    ASSERT_NEAR(periods, std::round(periods), 0.01);
    ASSERT_GE(periods, 0.99);
    ASSERT_LE(periods, 2.01);
    ASSERT_NEAR(run.pictures[i].position - run.pictures[i - 1].position, time / (Step / 1e6), 0.02);
    ++count;
  }
  EXPECT_NEAR(static_cast<double>(count) / (run.pictures.back().at - first) * 1000.0, 120.0, 0.5);
}

TEST(PictureClock, NoMorePicturesThanFitIntoAStep) {
  // 1000 a second would be 33 in a step at 30 FPS, and 540 would be 27 at 20 FPS.
  const auto every = [](uint64_t retraces) {
    return [retraces](size_t, uint64_t before) { return before + retraces * Step; };
  };
  const auto wanted = play(display(1000.0, false), 400, every(2));
  EXPECT_LE(wanted.mostPerStep, PictureClock::MostPictures);
  expect_even(wanted, 2.0 * Step / 1e6 / (PictureClock::MostPictures - 1), 2.0 * Step / 1e6, 2000.0);
  const auto shown = play(display(540.0), 400, every(3));
  EXPECT_LE(shown.mostPerStep, PictureClock::MostPictures);
  for (size_t i = 1; i < shown.pictures.size(); ++i) {
    const auto& before = shown.pictures[i - 1];
    const auto& now = shown.pictures[i];
    ASSERT_GE(now.position, before.position);
    if (before.at > 2000.0) {
      ASSERT_NEAR(now.position - before.position, (now.at - before.at) / (3.0 * Step / 1e6), 0.002) << now.at;
    }
  }
}

TEST(PictureClock, TheDisplaysOwnClockMayDrift) {
  // 0.02% off what was measured, and corrected with every report of a vblank.
  PictureClock clock;
  uint64_t at = Start;
  uint64_t vblank = Start;
  constexpr uint64_t Period = 6'060'606;
  std::vector<uint64_t> shows;
  for (size_t i = 0; i < 6000; ++i) {
    at += Step;
    while (vblank + Period + 1212 <= at) {
      vblank += Period + 1212;
    }
    for (const auto& picture : clock.advance(at, at + 1'500'000, Step, {Period, vblank, Period, false})) {
      shows.push_back(picture.showNanos);
    }
  }
  for (size_t i = 300; i < shows.size(); ++i) {
    ASSERT_NEAR(static_cast<double>(shows[i] - shows[i - 1]), static_cast<double>(Period), 20'000.0);
  }
  EXPECT_EQ(clock.stalls(), 0u);
}

// The game can only begin a frame when one of three slots is free, and those are kept until their pictures are shown.
// Returns the steps a second at the end, after `slow` steps that took `slowWork`.
double steps_after_slowdown(double hertz, size_t slow, uint64_t slowWork, bool tellsWaits) {
  PictureClock clock;
  const auto grid = display(hertz);
  constexpr size_t Steps = 1500;
  constexpr size_t Slots = 3;
  constexpr uint64_t Work = 7'000'000;
  std::vector<uint64_t> completed;
  std::vector<uint64_t> lastShown;
  uint64_t before = Start;
  uint64_t due = Start;
  uint64_t waited = 0;
  for (size_t i = 0; i < Steps; ++i) {
    uint64_t begun = before;
    if (i >= Slots && lastShown[i - Slots] > begun) {
      waited += lastShown[i - Slots] - begun;
      begun = lastShown[i - Slots];
    }
    // With the retrace, or at once if that has passed.
    const uint64_t start = std::max(before, due);
    due = start + Step;
    before = std::max(start, begun) + (i >= 300 && i < 300 + slow ? slowWork : Work);
    completed.push_back(before);
    const auto pictures = clock.advance(before, before + 3'000'000, Step, grid, tellsWaits ? waited : 0);
    lastShown.push_back(pictures.empty() ? before : pictures.back().showNanos);
  }
  return 600.0 / (static_cast<double>(completed.back() - completed[Steps - 601]) / 1e9);
}

TEST(PictureClock, AShortSlowdownEnds) {
  for (const double hertz : {75.0, 120.0, 144.0, 165.0, 240.0, 360.0}) {
    EXPECT_NEAR(steps_after_slowdown(hertz, 4, 26'000'000, true), 60.0, 0.3) << hertz;
    EXPECT_NEAR(steps_after_slowdown(hertz, 90, 33'000'000, true), 60.0, 0.3) << hertz;
  }
  // What the waits are told for.
  EXPECT_LT(steps_after_slowdown(165.0, 4, 26'000'000, false), 58.0);
}

TEST(PictureClock, EverythingCanBeALittleLater) {
  // A display whose rate is known, but not its moments. After two seconds all pictures come 2 ms later.
  PictureClock clock;
  const uint64_t period = Second / 120;
  const DisplayGrid grid{.periodNanos = period, .spacingNanos = period};
  std::vector<uint64_t> shown;
  std::vector<double> positions;
  uint64_t at = Start;
  size_t movedAt = 0;
  for (size_t i = 0; i < 240; ++i) {
    at += Step;
    if (i == 120) {
      clock.move(2'000'000);
      movedAt = shown.size();
    }
    for (const auto& picture : clock.advance(at, at + 4'000'000, Step, grid)) {
      EXPECT_GE(picture.showNanos, at + 4'000'000);
      shown.push_back(picture.showNanos);
      positions.push_back(static_cast<double>(i) + picture.weight);
    }
  }
  ASSERT_GT(movedAt, 200u);
  for (size_t i = 20; i + 1 < shown.size(); ++i) {
    EXPECT_EQ(shown[i + 1] - shown[i], i + 1 == movedAt ? period + 2'000'000 : period) << i;
    // No leap: each picture moves on by about what belongs to one time of the display.
    EXPECT_NEAR(positions[i + 1] - positions[i], 0.5, 0.02) << i;
  }
}

TEST(PictureClock, ALongPauseStartsAnew) {
  PictureClock clock;
  const auto grid = display(165.0);
  uint64_t at = Start;
  for (size_t i = 0; i < 300; ++i) {
    at += Step;
    clock.advance(at, at + 1'000'000, Step, grid);
  }
  at += 3 * Second;
  const auto pictures = clock.advance(at, at + 1'000'000, Step, grid);
  ASSERT_FALSE(pictures.empty());
  EXPECT_LT(pictures.front().showNanos, at + 1'000'000 + 6'100'000);
  // From where the game stood still.
  EXPECT_LE(pictures.front().weight, 6.1f / 16.666f);
}

TEST(PictureClock, NothingWithoutADisplay) {
  PictureClock clock;
  EXPECT_TRUE(clock.advance(Start, Start, Step, {}).empty());
  EXPECT_TRUE(clock.advance(Start, Start, 0, display(165.0)).empty());
}
} // namespace aurora::gfx
