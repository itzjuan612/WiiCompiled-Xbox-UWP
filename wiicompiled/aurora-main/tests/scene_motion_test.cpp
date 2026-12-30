#include "gx/scene_motion.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <numbers>

namespace aurora::gx {
namespace {
constexpr float Near = 1.3f;
constexpr float Far = 200000.f;

// A camera at `eye`, turned by `yaw` about the vertical axis, looking along -z.
Mat3x4<float> view(float yaw, float x, float y, float z) {
  const float c = std::cos(yaw);
  const float s = std::sin(yaw);
  const auto turned = [&](float a, float b, float d) { return -(a * x + b * y + d * z); };
  return {{c, 0, -s, turned(c, 0, -s)}, {0, 1, 0, turned(0, 1, 0)}, {s, 0, c, turned(s, 0, c)}};
}

Mat3x4<float> placed(float yaw, float scale, float x, float y, float z) {
  const float c = std::cos(yaw) * scale;
  const float s = std::sin(yaw) * scale;
  return {{c, 0, s, x}, {0, scale, 0, y}, {-s, 0, c, z}};
}

Mat3x4<float> model_view(const Mat3x4<float>& camera, const Mat3x4<float>& model) {
  return Affine::from(camera).after(Affine::from(model)).to_float();
}

// As the shader gets it: x and y as in GX, depth 1 at the near plane and 0 at the far one.
Mat4x4<float> perspective(float fieldOfView, float aspect) {
  const float f = 1.f / std::tan(fieldOfView / 2.f);
  const float a = Near / (Far - Near);
  return {{f / aspect, 0, 0, 0}, {0, f, 0, 0}, {0, 0, a, Far * Near / (Far - Near)}, {0, 0, -1, 0}};
}

// The same picture turned around, as in Mirror Mode.
Mat4x4<float> mirrored(Mat4x4<float> projection) {
  projection.m0[0] = -projection.m0[0];
  return projection;
}

const Mat3x4<float> Before = view(0.10f, 100.f, 40.f, 900.f);
const Mat3x4<float> Now = view(0.13f, 130.f, 41.f, 820.f);
} // namespace

TEST(SceneMotion, InverseUndoesScaledTransforms) {
  const auto transform = Affine::from(placed(0.7f, 0.02f, 5000.f, -30.f, 42000.f));
  const auto inverse = transform.inverse();
  ASSERT_TRUE(inverse);
  const auto identity = inverse->after(transform);
  for (size_t r = 0; r < 3; ++r) {
    for (size_t c = 0; c < 4; ++c) {
      EXPECT_NEAR(identity.rows[r][c], r == c ? 1.0 : 0.0, 1e-6);
    }
  }
}

TEST(SceneMotion, HasNoInverseWithoutVolume) {
  EXPECT_FALSE(Affine::from({{1, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 1, 0}}).inverse());
}

TEST(SceneMotion, CameraIsWhatTheStandingGeometryAgreesOn) {
  CameraMotionVote vote;
  // The course in pieces with different placements, and a kart that rides along with more vertices than any of them.
  for (const auto& model :
       {placed(0.f, 1.f, 0, 0, 0), placed(0.65f, 1.f, 3000, 0, -20000), placed(1.f, 0.1f, 9, 9, 9)}) {
    vote.add(model_view(Before, model), model_view(Now, model), 1000);
  }
  const auto kart = placed(0.f, 1.f, 0.f, -60.f, -300.f);
  vote.add(kart, kart, 2500);
  const auto motion = vote.decide();
  ASSERT_TRUE(motion);
  const auto expected = Affine::from(Before).after(*Affine::from(Now).inverse());
  for (size_t r = 0; r < 3; ++r) {
    for (size_t c = 0; c < 4; ++c) {
      EXPECT_NEAR(motion->rows[r][c], expected.rows[r][c], c == 3 ? 0.05 : 1e-5);
    }
  }
}

TEST(SceneMotion, SkyDoesNotVote) {
  CameraMotionVote vote;
  vote.add(view(0.1f, 0, 0, 0), view(0.2f, 0, 0, 0), 100000);
  EXPECT_FALSE(vote.decide());
}

TEST(SceneMotion, NoticesACameraThatLooksElsewhere) {
  for (const auto& projection : {perspective(1.f, 1.78f), mirrored(perspective(1.f, 1.78f))}) {
    const auto turned_by = [&](float degrees) {
      const float yaw = degrees * std::numbers::pi_v<float> / 180.f;
      const auto now = view(yaw, 100.f, 50.f, -300.f);
      const auto before = view(0.f, 130.f, 50.f, -340.f);
      return looks_elsewhere(projection, Affine::from(before).after(*Affine::from(now).inverse()));
    };
    // Driving, however hard the turn.
    EXPECT_FALSE(turned_by(0.f));
    EXPECT_FALSE(turned_by(15.f));
    EXPECT_FALSE(turned_by(-30.f));
    // Another camera, and looking behind and back again.
    EXPECT_TRUE(turned_by(80.f));
    EXPECT_TRUE(turned_by(-80.f));
    EXPECT_TRUE(turned_by(180.f));
    EXPECT_TRUE(turned_by(-120.f));
  }
}

// A kart in view space: its body, its driver, and four wheels that turn about their axles. All of it moved since the
// previous frame, and is drawn `scale` times as large.
class PartsAroundTest : public ::testing::Test {
protected:
  using Place = PartsAround::Place;

  static Affine turned(double degrees, const std::array<double, 3>& about, char axis) {
    const double angle = degrees * std::numbers::pi / 180.0;
    const double c = std::cos(angle);
    const double s = std::sin(angle);
    Affine out;
    if (axis == 'x') {
      out.rows = {{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}}};
    } else {
      out.rows = {{{c, 0, s, 0}, {0, 1, 0, 0}, {-s, 0, c, 0}}};
    }
    for (size_t r = 0; r < 3; ++r) {
      out.rows[r][3] = about[r] - (out.rows[r][0] * about[0] + out.rows[r][1] * about[1] + out.rows[r][2] * about[2]);
    }
    return out;
  }
  void add(const Affine& toPrevious, const Place& place, float scale) {
    const auto now = placed(0.f, scale, place[0], place[1], place[2]);
    m_parts.add(0, toPrevious.after(Affine::from(now)).to_float(), now);
  }
  // `kart` leads to where the kart was.
  void add_kart(const Affine& kart, double wheelsTurn, float scale = 1.f) {
    const auto at = [scale](float x, float y, float z) {
      return Place{x * scale, -100.f + y * scale, -600.f + z * scale};
    };
    add(kart, at(0.f, 0.f, 0.f), scale);
    add(kart, at(10.f, 40.f, 5.f), scale);
    for (const float z : {-55.f, 45.f}) {
      for (const float x : {-50.f, 50.f}) {
        const auto place = at(x, -15.f, z);
        add(kart.after(turned(wheelsTurn, {place[0], place[1], place[2]}, 'x')), place, scale);
      }
    }
  }
  static void expect_place(const std::optional<Affine>& motion, const Place& now, const std::array<double, 3>& before,
                           double tolerance = 1e-2) {
    ASSERT_TRUE(motion.has_value());
    for (size_t r = 0; r < 3; ++r) {
      const auto& m = motion->rows[r];
      EXPECT_NEAR(m[0] * now[0] + m[1] * now[1] + m[2] * now[2] + m[3], before[r], tolerance);
    }
  }
  static std::array<double, 3> moved(const Affine& motion, const Place& at) {
    std::array<double, 3> out{};
    for (size_t r = 0; r < 3; ++r) {
      const auto& m = motion.rows[r];
      out[r] = m[0] * at[0] + m[1] * at[1] + m[2] * at[2] + m[3];
    }
    return out;
  }

  PartsAround m_parts;
  // The camera goes 120 units forward.
  Affine m_camera{{{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, -120}}}};
};

TEST_F(PartsAroundTest, AFlameFollowsTheKartAndNotAWheel) {
  // The kart turns a little against the camera, and its wheels turn a lot. The flame is right behind one of them.
  const auto kart = turned(3.0, {0.0, -100.0, -600.0}, 'y');
  const Place flame{-50.f, -105.f, -535.f};
  for (const double wheels : {5.0, 30.0, 60.0, 140.0}) {
    m_parts.clear();
    add_kart(kart, wheels);
    expect_place(m_parts.motion_at(0, flame, &m_camera), flame, moved(kart, flame));
  }
}

TEST_F(PartsAroundTest, AKartThatHasGrownReachesFurther) {
  const auto kart = turned(2.0, {0.0, -100.0, -600.0}, 'y');
  const Place flame{52.f, -190.f, -240.f};
  add_kart(kart, 30.0);
  EXPECT_FALSE(m_parts.motion_at(0, flame, &m_camera).has_value());
  m_parts.clear();
  add_kart(kart, 30.0, 2.2f);
  expect_place(m_parts.motion_at(0, flame, &m_camera), flame, moved(kart, flame));
}

TEST_F(PartsAroundTest, WhatSpinsAloneOnlyTellsWhereItWent) {
  // A shell with something in its trail: that goes along, but does not circle around it.
  const Place shell{0.f, -100.f, -600.f};
  Affine way;
  way.rows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 40}}};
  add(way.after(turned(35.0, {shell[0], shell[1], shell[2]}, 'y')), shell, 1.f);
  const Place trail{0.f, -100.f, -550.f};
  expect_place(m_parts.motion_at(0, trail, &m_camera), trail, {0.0, -100.0, -510.0});
  // Without a camera too.
  m_parts.clear();
  add(way.after(turned(35.0, {shell[0], shell[1], shell[2]}, 'y')), shell, 1.f);
  expect_place(m_parts.motion_at(0, trail, nullptr), trail, {0.0, -100.0, -510.0});
}

TEST_F(PartsAroundTest, SamePartSeenThroughTwoCameras) {
  const Place center{0.f, 0.f, -500.f};
  const Place tip{10.f, 0.f, -500.f};
  const auto camera = turned(90.0, {0.0, 0.0, -500.0}, 'z');
  add(camera, center, 1.f);
  expect_place(m_parts.motion_at(0, tip, nullptr), tip, {10.0, 0.0, -500.0});
  expect_place(m_parts.motion_at(0, tip, &camera), tip, moved(camera, tip));
}

TEST_F(PartsAroundTest, EveryKartHasItsOwnParts) {
  // Side by side, one faster than the other.
  Affine slow;
  slow.rows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 10}}};
  Affine fast;
  fast.rows = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 40}}};
  add_kart(slow, 40.0);
  for (const auto& [x, y, z] :
       {Place{150.f, -100.f, -600.f}, Place{160.f, -60.f, -595.f}, Place{100.f, -115.f, -555.f}}) {
    add(fast, {x, y, z}, 1.f);
  }
  const Place left{-20.f, -105.f, -540.f};
  const Place right{120.f, -105.f, -540.f};
  expect_place(m_parts.motion_at(0, left, &m_camera), left, {-20.0, -105.0, -530.0});
  expect_place(m_parts.motion_at(0, right, &m_camera), right, {120.0, -105.0, -500.0});
  // In another view there is nothing.
  EXPECT_FALSE(m_parts.motion_at(1, left, &m_camera).has_value());
  EXPECT_FALSE(m_parts.motion_at(0, {-2000.f, 0.f, -4000.f}, &m_camera).has_value());
}
} // namespace aurora::gx
