#include "gx/turning_drum.hpp"

#include <gtest/gtest.h>

#include <cmath>

namespace aurora::gx {
namespace {
constexpr float Radius = 42.f;

// The sides of a drum whose upper one has come this far, in degrees.
DrumSides sides(float degrees, float axis = 100.f) {
  const float angle = degrees * 3.14159265f / 180.f;
  return {.upper = {.open = std::sin(angle), .middle = axis + Radius * std::cos(angle)},
          .lower = {.open = std::cos(angle), .middle = axis - Radius * std::sin(angle)}};
}
void expect_sides(const DrumSides& actual, const DrumSides& expected) {
  EXPECT_NEAR(actual.upper.open, expected.upper.open, 1e-3f);
  EXPECT_NEAR(actual.upper.middle, expected.upper.middle, 0.05f);
  EXPECT_NEAR(actual.lower.open, expected.lower.open, 1e-3f);
  EXPECT_NEAR(actual.lower.middle, expected.lower.middle, 0.05f);
}

TEST(TurningDrum, TurnsOnEvenlyThroughTheHandover) {
  const auto turn = DrumTurn::between(sides(60.f), sides(10.f));
  ASSERT_TRUE(turn);
  // 40 degrees in all, 30 of them until the upper side is fully open.
  EXPECT_NEAR(turn->handover(), 0.75f, 1e-3f);
  expect_sides(turn->at(0.f), sides(60.f));
  expect_sides(turn->at(0.25f), sides(70.f));
  expect_sides(turn->at(0.5f), sides(80.f));
  expect_sides(turn->at(0.875f), sides(5.f));
  expect_sides(turn->at(1.f), sides(10.f));
}

TEST(TurningDrum, NothingJumpsAtTheHandover) {
  const auto turn = DrumTurn::between(sides(85.f), sides(80.f));
  ASSERT_TRUE(turn);
  const auto last = turn->at(turn->handover() - 1e-4f);
  const auto first = turn->at(turn->handover() + 1e-4f);
  // The side that was the upper one is the lower one now, in the same place, and the others are closed.
  EXPECT_NEAR(last.upper.open, 1.f, 1e-3f);
  EXPECT_NEAR(first.lower.open, 1.f, 1e-3f);
  EXPECT_NEAR(last.upper.middle, first.lower.middle, 0.05f);
  EXPECT_NEAR(last.lower.open, 0.f, 1e-3f);
  EXPECT_NEAR(first.upper.open, 0.f, 1e-3f);
}

TEST(TurningDrum, MayMoveMeanwhile) {
  const auto turn = DrumTurn::between(sides(6.f, 800.f), sides(9.f, 720.f));
  ASSERT_TRUE(turn);
  expect_sides(turn->at(0.5f), sides(52.5f, 760.f));
}

TEST(TurningDrum, StopsAtTheNextHandover) {
  const auto turn = DrumTurn::between(sides(60.f), sides(70.f));
  ASSERT_TRUE(turn);
  expect_sides(turn->at(1.1f), sides(80.f));
  // What comes in then is not known yet.
  expect_sides(turn->at(1.5f), {.upper = {1.f, 100.f}, .lower = {0.f, 100.f - Radius}});
}

TEST(TurningDrum, TellsOtherPanesApart) {
  // Two that only grow and shrink, one that is hidden, and two drums that are not the same.
  EXPECT_FALSE(DrumTurn::between({.upper = {0.5f, 120.f}, .lower = {0.5f, 80.f}}, sides(30.f)));
  EXPECT_FALSE(DrumTurn::between({.upper = {0.f, 120.f}, .lower = {0.f, 80.f}}, sides(30.f)));
  auto other = sides(30.f);
  other.upper.middle += 40.f;
  EXPECT_FALSE(DrumTurn::between(sides(60.f), other));
  // It stands still.
  EXPECT_FALSE(DrumTurn::between(sides(90.f), sides(0.f)));
}
} // namespace
} // namespace aurora::gx
