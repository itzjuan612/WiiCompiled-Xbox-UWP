// A window whose images are all on their way, and pictures that are ready just when the system takes one.
#include <gtest/gtest.h>

#include "gfx/window_watch.hpp"

#include <algorithm>
#include <vector>

namespace aurora::gfx {
namespace {
using Advice = WindowWatch::Advice;
constexpr uint64_t Second = 1'000'000'000;
constexpr uint64_t Millisecond = 1'000'000;
constexpr uint64_t Period = Second / 120;

TEST(WindowCadence, FractionalRefreshDoesNotTriggerRepeatedCorrections) {
  WindowWatch watch;
  unsigned corrections = 0;
  for (uint64_t i = 1; i < 900; ++i) {
    const auto show = i * Period * 4 / 3;
    const auto seen = ((show + Period - 1) / Period) * Period;
    corrections += watch.note(show, seen, Period, show + 25 * Millisecond) != Advice::None;
  }
  EXPECT_LE(corrections, 1u);
}

class Window {
public:
  // For so long. `after` says how long after its moment picture `number` is seen, in milliseconds, or -1 for never.
  // Returns all advice.
  template <typename After>
  std::vector<Advice> run(double seconds, After after) {
    std::vector<Advice> advice;
    for (const uint64_t end = m_now + static_cast<uint64_t>(seconds * Second); m_now < end; m_now += Period) {
      const double milliseconds = after(m_number++);
      const uint64_t seen = milliseconds < 0 ? 0 : m_now + static_cast<uint64_t>(milliseconds * Millisecond);
      // It is known a little later.
      const auto next = m_watch.note(m_now, seen, Period, m_now + 25 * Millisecond);
      if (next != Advice::None) {
        advice.push_back(next);
      }
    }
    return advice;
  }

  std::vector<Advice> steady(double seconds, double milliseconds) {
    return run(seconds, [=](int) { return milliseconds; });
  }

  // `full` times of the display too late. One less each time a picture is left out, which shows a little later.
  std::vector<Advice> queue(double seconds, double milliseconds, int full) {
    std::vector<Advice> all;
    for (int i = 0, change = 0; i < static_cast<int>(seconds * 120); ++i) {
      full -= change != 0 && --change == 0 && full != 0 ? 1 : 0;
      for (const auto advice : steady(1.0 / 120, milliseconds + full * 1000.0 / 120)) {
        all.push_back(advice);
        change = advice == Advice::LeaveOneOut ? 4 : change;
      }
    }
    return all;
  }

  void pause(double seconds) { m_now += static_cast<uint64_t>(seconds * Second); }
  [[nodiscard]] bool gave_up() const { return m_watch.gave_up(m_now); }

private:
  WindowWatch m_watch;
  uint64_t m_now = 1000 * Second;
  int m_number = 0;
};

const std::vector<Advice> Nothing;
const std::vector<Advice> Once{Advice::LeaveOneOut};

TEST(WindowWatchTest, TriesOnceAtFirst) {
  // Nobody knows yet whether these pictures could be seen earlier.
  Window window;
  EXPECT_EQ(window.steady(60.0, 12.0), Once);
}

TEST(WindowWatchTest, LeavesOneOutWhenAllImagesAreOnTheirWay) {
  Window window;
  window.steady(3.0, 12.0);
  // A hiccup, and all pictures are seen a time of the display later from then on.
  EXPECT_EQ(window.steady(0.9, 20.3), Once);
  // It helped. Perhaps another one does as well, but not a third.
  EXPECT_EQ(window.steady(30.0, 12.0), Once);
}

TEST(WindowWatchTest, TwoTimesTooLateNeedTwo) {
  Window window;
  window.steady(3.0, 12.0);
  EXPECT_EQ(window.steady(0.9, 28.7), Once);
  EXPECT_EQ(window.steady(0.7, 20.3), Once);
  EXPECT_EQ(window.steady(0.7, 12.0), Once);
  EXPECT_EQ(window.steady(30.0, 12.0), Nothing);
}

TEST(WindowWatchTest, GivesUpWhenItDoesNotHelp) {
  Window window;
  window.steady(3.0, 12.0);
  EXPECT_EQ(window.steady(60.0, 20.3), Once);
}

TEST(WindowWatchTest, ASlowDriftCostsOnePicture) {
  // The display is not quite as fast as it says. Once in this time a picture just misses it: that looks the same as
  // when all images are on their way.
  Window window;
  window.steady(3.0, 14.9);
  EXPECT_EQ(window.run(60.0, [](int number) { return 7.0 + 8.0 * (1.0 - number / 8000.0); }), Nothing);
  EXPECT_EQ(window.steady(60.0, 15.2), Once);
}

TEST(WindowWatchTest, SeenAtTwoDistancesIsUneven) {
  // One time of the display after the other, and back: whichever comes first in a half second.
  for (const int first : {0, 1}) {
    Window window;
    const auto two = [=](int number) { return number % 2 == first ? 7.0 : 15.3; };
    EXPECT_EQ(window.run(1.4, two), Nothing) << first;
    EXPECT_EQ(window.run(0.9, two), (std::vector<Advice>{Advice::LeaveOneOut, Advice::MoveOn})) << first;
  }
}

TEST(WindowWatchTest, AFewOddOnesAreNothing) {
  // One of thirty is not seen, or later. One of twelve is trouble.
  for (const double odd : {-1.0, 15.3}) {
    Window few;
    EXPECT_EQ(few.run(30.0, [=](int number) { return number % 30 == 29 ? odd : 7.0; }), Once) << odd;
    Window many;
    many.steady(3.0, 7.0);
    EXPECT_GE(many.run(5.0, [=](int number) { return number % 12 == 11 ? odd : 7.0; }).size(), 2u) << odd;
  }
}

TEST(WindowWatchTest, AHiccupIsNothing) {
  Window window;
  window.steady(3.0, 12.0);
  for (int i = 0; i < 20; ++i) {
    EXPECT_EQ(window.run(0.2, [](int number) { return number % 3 == 0 ? -1.0 : 28.0; }), Nothing);
    EXPECT_EQ(window.steady(2.0, 12.0), Nothing);
  }
}

TEST(WindowWatchTest, MovesPicturesThatAreShownInPairs) {
  // Two come between two times of the display, and only the second one is seen.
  Window window;
  const auto pairs = [](int number) { return number % 2 == 0 ? -1.0 : 7.0; };
  EXPECT_EQ(window.run(1.4, pairs), Nothing);
  EXPECT_EQ(window.run(0.7, pairs), Once);
  EXPECT_EQ(window.run(0.2, pairs), std::vector<Advice>{Advice::MoveOn});
  // It helped. Now it is tried once whether they could be seen earlier.
  EXPECT_EQ(window.steady(60.0, 13.0), Once);
}

TEST(WindowWatchTest, StopsMovingWhenNothingHelps) {
  Window window;
  const auto pairs = [](int number) { return number % 2 == 0 ? -1.0 : 7.0; };
  const std::vector<Advice> all{Advice::LeaveOneOut, Advice::MoveOn,      Advice::LeaveOneOut,
                                Advice::MoveOn,      Advice::LeaveOneOut, Advice::MoveOn};
  EXPECT_EQ(window.run(10.0, pairs), all);
  EXPECT_TRUE(window.gave_up());
  EXPECT_EQ(window.run(14.0, pairs), Nothing);
  EXPECT_EQ(window.run(12.0, pairs), all);
  window.steady(1.5, 7.0);
  EXPECT_FALSE(window.gave_up());
}

TEST(WindowWatchTest, MovesWhenTheImagesRunOutAgainAndAgain) {
  Window window;
  window.steady(3.0, 7.0);
  std::vector<Advice> all;
  for (int i = 0; i < 3; ++i) {
    for (const double after : {15.3, 7.0}) {
      const auto advice = window.steady(1.4, after);
      all.insert(all.end(), advice.begin(), advice.end());
    }
  }
  EXPECT_EQ(std::count(all.begin(), all.end(), Advice::MoveOn), 1);
}

TEST(WindowWatchTest, StaysWhenTheImagesRunOutNowAndThen) {
  Window window;
  window.steady(3.0, 7.0);
  for (int i = 0; i < 6; ++i) {
    // It helped, and another one didn't.
    EXPECT_EQ(window.queue(16.0, 7.0, 1), (std::vector<Advice>{Advice::LeaveOneOut, Advice::LeaveOneOut})) << i;
  }
}

TEST(WindowWatchTest, AHalfSecondOfBothTellsNothing) {
  // One was left out, but that showed later than expected. What was before it is no proof that it helped.
  Window window;
  window.steady(3.0, 7.0);
  EXPECT_EQ(window.steady(0.9, 15.3), Once);
  window.steady(0.2, 15.3);
  EXPECT_EQ(window.steady(20.0, 7.0), Nothing);
}

TEST(WindowWatchTest, UnevenlySeenInFullScreen) {
  // Without a window server each picture goes on the screen by itself, and one of six later by 3.5 ms. No trouble.
  Window window;
  window.steady(3.0, 2.4);
  EXPECT_EQ(window.run(60.0, [](int number) { return number % 6 == 0 ? 5.9 : 2.4; }), Nothing);
}

TEST(WindowWatchTest, AHiddenWindowIsNothing) {
  Window window;
  window.steady(3.0, 12.0);
  EXPECT_EQ(window.steady(60.0, -1.0), Nothing);
  EXPECT_EQ(window.steady(10.0, 12.0), Nothing);
}

TEST(WindowWatchTest, WhatWasBeforeAPauseDoesNotCount) {
  // Each time a bit of trouble, too short to do something about it.
  Window window;
  window.steady(3.0, 12.0);
  for (int i = 0; i < 20; ++i) {
    window.pause(5.0);
    EXPECT_EQ(window.run(1.2, [](int number) { return number % 2 == 0 ? -1.0 : 12.0; }), Nothing) << i;
  }
  // And a half second that was not over before the pause: its pictures were seen later than those after it.
  window.steady(3.0, 12.0);
  for (int i = 0; i < 20; ++i) {
    window.steady(0.3, 20.3);
    window.pause(5.0);
    EXPECT_EQ(window.steady(2.2, 12.0), Nothing) << i;
  }
}
} // namespace
} // namespace aurora::gfx
