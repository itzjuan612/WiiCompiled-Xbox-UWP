// Fewer pictures while there is too much work for them: what is a sign of that, how many, for how long, and never fewer
// than the game's steps.
#include <gtest/gtest.h>

#include "gfx/picture_budget.hpp"

#include <concepts>

namespace aurora::gfx {
namespace {
constexpr uint64_t Second = 1'000'000'000;

// Pictures one after the other, or plain frames when there are none, on a display with `rate` times a second.
class Show {
public:
  explicit Show(uint32_t rate, uint32_t longest) : m_rate{rate}, m_longest{longest} {}

  // For so long. `tooMuch` is asked about each picture, with the seconds since the start.
  template <std::invocable<double> TooMuch>
  void run(double seconds, TooMuch tooMuch) {
    const uint64_t end = m_now + static_cast<uint64_t>(seconds * static_cast<double>(Second));
    while (m_now < end) {
      step(tooMuch);
    }
  }

  // Until the stride changes. Returns the seconds that took, or `most`.
  template <std::invocable<double> TooMuch>
  double until_change(TooMuch tooMuch, double most = 1000.0) {
    const uint32_t before = budget.stride();
    const uint64_t start = m_now;
    while (budget.stride() == before && since(start) < most) {
      step(tooMuch);
    }
    return since(start);
  }

  // A graphics card that manages `possible` times of the display for one picture.
  double until_change(uint32_t possible, double most = 1000.0) {
    return until_change([this, possible](double) { return budget.stride() < possible; }, most);
  }

  void pause(double seconds) { m_now += static_cast<uint64_t>(seconds * static_cast<double>(Second)); }
  void limit(uint32_t longest) { m_longest = longest; }

  PictureBudget budget;

private:
  [[nodiscard]] double since(uint64_t start) const {
    return static_cast<double>(m_now - start) / static_cast<double>(Second);
  }

  template <std::invocable<double> TooMuch>
  void step(TooMuch tooMuch) {
    if (const uint32_t stride = budget.stride(); stride == 0) {
      m_now += Second / 60;
      budget.note_plain_frame(m_now);
    } else {
      m_now += Second * stride / m_rate;
      budget.note(tooMuch(since(Start)), m_longest, m_now);
    }
  }

  static constexpr uint64_t Start = 1000 * Second;
  uint32_t m_rate;
  uint32_t m_longest;
  uint64_t m_now = Start;
};

constexpr auto Never = [](double) { return false; };
constexpr auto Always = [](double) { return true; };

TEST(PictureBudgetTest, StaysWhileTheComputerKeepsUp) {
  Show show{165, 2};
  EXPECT_GE(show.until_change(1, 200.0), 200.0);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, SinglePicturesDoNotCount) {
  // One of twelve is left out: still better than half of them. One of six is too many.
  Show few{165, 2};
  int number = 0;
  few.run(100.0, [&](double) { return ++number % 12 == 0; });
  EXPECT_EQ(few.budget.stride(), 1u);
  Show many{165, 2};
  EXPECT_LT(many.until_change([&](double) { return ++number % 6 == 0; }, 60.0), 2.2);
  EXPECT_EQ(many.budget.stride(), 2u);
}

TEST(PictureBudgetTest, OneBadSecondIsNoOverload) {
  // Wherever it falls, and at every rate.
  for (const uint32_t rate : {75u, 120u, 165u, 240u, 360u}) {
    for (int part = 0; part < 50; ++part) {
      Show show{rate, std::max((rate - 1) / 60, 1u)};
      const double from = 5.0 + 0.01 * part;
      show.run(10.0, [&](double at) { return at >= from && at < from + 1.0; });
      EXPECT_EQ(show.budget.stride(), 1u) << rate << " a second, from " << from;
    }
  }
}

TEST(PictureBudgetTest, TwoAndAHalfBadSecondsAre) {
  for (const uint32_t rate : {75u, 120u, 165u, 240u, 360u}) {
    for (int part = 0; part < 50; ++part) {
      Show show{rate, std::max((rate - 1) / 60, 1u)};
      const double from = 5.0 + 0.01 * part;
      show.run(from + 2.5, [&](double at) { return at >= from; });
      EXPECT_NE(show.budget.stride(), 1u) << rate << " a second, from " << from;
    }
  }
}

TEST(PictureBudgetTest, TroubleHalfOfTheTimeIsAnOverload) {
  Show show{120, 1};
  EXPECT_LT(show.until_change([](double at) { return static_cast<int>(at) % 2 == 0; }, 60.0), 6.0);
  EXPECT_EQ(show.budget.stride(), 0u);
}

TEST(PictureBudgetTest, ABadSecondNowAndThenIsNot) {
  Show show{120, 1};
  show.run(300.0, [](double at) { return static_cast<int>(at) % 5 == 0; });
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, WhatWasBeforeAPauseDoesNotCount) {
  for (int part = 0; part < 50; ++part) {
    Show show{120, 1};
    for (int i = 0; i < 10; ++i) {
      show.run(1.0 + 0.01 * part, Always);
      show.pause(20.0);
    }
    EXPECT_EQ(show.budget.stride(), 1u) << part;
  }
}

TEST(PictureBudgetTest, AtLeastAsManyPicturesAsSteps) {
  // 165 pictures a second and 60 steps: every second time is 82.5, every third would be 55.
  Show show{165, 2};
  EXPECT_NEAR(show.until_change(9), 2.0, 0.2);
  EXPECT_EQ(show.budget.stride(), 2u);
  EXPECT_NEAR(show.until_change(9), 1.0, 0.1);
  EXPECT_EQ(show.budget.stride(), 0u);
}

TEST(PictureBudgetTest, TriesAgainLessAndLessOften) {
  Show show{165, 2};
  show.until_change(9);
  show.until_change(9);
  ASSERT_EQ(show.budget.stride(), 0u);
  for (const double patience : {10.0, 20.0, 40.0, 80.0, 160.0, 160.0}) {
    EXPECT_NEAR(show.until_change(9), patience, 0.1);
    EXPECT_EQ(show.budget.stride(), 2u);
    EXPECT_NEAR(show.until_change(9), 1.0, 0.1);
    EXPECT_EQ(show.budget.stride(), 0u);
  }
}

TEST(PictureBudgetTest, ComesBackWhenTheComputerIsFree) {
  Show show{240, 3};
  show.until_change(9);
  show.until_change(9);
  show.until_change(9);
  ASSERT_EQ(show.budget.stride(), 0u);
  EXPECT_NEAR(show.until_change(1), 10.0, 0.1);
  EXPECT_EQ(show.budget.stride(), 3u);
  EXPECT_NEAR(show.until_change(1), 5.0, 0.6);
  EXPECT_EQ(show.budget.stride(), 2u);
  EXPECT_NEAR(show.until_change(1), 5.0, 0.6);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, ABadSecondIsNoTimeForMore) {
  // Fewer pictures, and it goes well until just before it would be time for more.
  Show show{240, 3};
  show.until_change(2);
  ASSERT_EQ(show.budget.stride(), 2u);
  show.run(4.2, Never);
  show.run(1.0, Always);
  EXPECT_EQ(show.budget.stride(), 2u);
  EXPECT_LT(show.until_change(1), 1.1);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, ATryIsNotJudgedByItsFirstMoment) {
  // The graphics card has saved power until now.
  Show show{120, 1};
  show.until_change(9);
  ASSERT_EQ(show.budget.stride(), 0u);
  show.until_change(1);
  ASSERT_EQ(show.budget.stride(), 1u);
  show.run(0.4, Always);
  show.run(20.0, Never);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, ATryThatWentWellSurvivesABadSecond) {
  Show show{120, 1};
  show.until_change(9);
  show.until_change(1);
  ASSERT_EQ(show.budget.stride(), 1u);
  show.run(1.5, Never);
  show.run(1.0, Always);
  show.run(5.0, Never);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, PicturesStillOnTheirWayDoNotCount) {
  // They were given to the graphics card before there were none.
  Show show{120, 1};
  show.until_change(9);
  ASSERT_EQ(show.budget.stride(), 0u);
  for (int i = 0; i < 100; ++i) {
    show.budget.note(true, 1, 1010 * Second);
  }
  EXPECT_EQ(show.budget.stride(), 0u);
  show.until_change(1);
  ASSERT_EQ(show.budget.stride(), 1u);
  show.run(5.0, Never);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, ASlowDisplayHasNothingToSpare) {
  // 50 pictures a second for 60 steps: leaving some out would only make it worse.
  Show show{50, 0};
  show.run(40.0, Always);
  EXPECT_EQ(show.budget.stride(), 1u);
}

TEST(PictureBudgetTest, FollowsALowerLimit) {
  // From a display with 240 pictures a second to one with 120.
  Show show{240, 3};
  show.until_change(9);
  show.until_change(9);
  ASSERT_EQ(show.budget.stride(), 3u);
  show.limit(1);
  show.run(0.1, Never);
  EXPECT_EQ(show.budget.stride(), 1u);
  EXPECT_NEAR(show.until_change(9), 1.0, 0.1);
  EXPECT_EQ(show.budget.stride(), 0u);
}

TEST(PictureBudgetTest, AnotherRateStartsAfresh) {
  Show show{120, 1};
  show.until_change(9);
  ASSERT_EQ(show.budget.stride(), 0u);
  show.budget.reset();
  EXPECT_EQ(show.budget.stride(), 1u);
  EXPECT_NEAR(show.until_change(9), 2.0, 0.2);
}

// Due at 1,000, and at 3,000 beyond hope.
constexpr PictureOutcome outcome(uint64_t done, uint64_t unfinished, bool threadBusy, bool cardBusy = false) {
  return {.doneNanos = done,
          .unfinishedNanos = unfinished,
          .overdueNanos = 1000,
          .lostNanos = 3000,
          .threadBusy = threadBusy,
          .cardBusy = cardBusy};
}

TEST(PictureOutcomeTest, LateWithoutARestIsTooMuchWork) {
  EXPECT_TRUE(outcome(1200, 1100, true).shows_too_much_work());
  EXPECT_TRUE(outcome(1200, 1100, false, true).shows_too_much_work());
}

TEST(PictureOutcomeTest, LateAfterARestIsNot) {
  // A Mac at 120 pictures a second with less than half of its graphics card in use: it waited for an image that was
  // still on the screen, for picture after picture. Counted as too much work, it went back to 60 again and again.
  EXPECT_FALSE(outcome(1200, 1100, false).shows_too_much_work());
  EXPECT_FALSE(outcome(2900, 2800, false).shows_too_much_work());
}

TEST(PictureOutcomeTest, SoLateIsTooMuchWorkInAnyCase) {
  EXPECT_TRUE(outcome(3200, 3100, false).shows_too_much_work());
}

TEST(PictureOutcomeTest, InTimeIsNot) {
  EXPECT_FALSE(outcome(900, 800, true).shows_too_much_work());
  // Nobody has looked from 950 to 1,300, and from 2,950 to 3,300.
  EXPECT_FALSE(outcome(1300, 950, true).shows_too_much_work());
  EXPECT_FALSE(outcome(3300, 2950, false).shows_too_much_work());
}
} // namespace
} // namespace aurora::gfx
