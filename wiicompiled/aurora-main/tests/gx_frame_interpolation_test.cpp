#include "gx/frame_interpolation.hpp"
#include "gfx/recording.hpp"
#include "internal.hpp"

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <vector>

// --- Renderer symbols frame_interpolation.cpp reaches for ---
namespace aurora {
AuroraConfig g_config{};
void log_internal(AuroraLogLevel, const char*, const char*, unsigned int) noexcept {}
} // namespace aurora

auto fmt::formatter<AuroraLogLevel>::format(AuroraLogLevel level, format_context& ctx) const
    -> format_context::iterator {
  return fmt::format_to(ctx.out(), "{}", static_cast<int>(level));
}

namespace aurora::gx {
GXState g_gxState{};
} // namespace aurora::gx

namespace aurora::gx {
namespace {
constexpr size_t kProjectionOffset = 16;
constexpr size_t kPositionOffset = kProjectionOffset + sizeof(Mat4x4<float>);
constexpr size_t kNormalOffset = kPositionOffset + sizeof(Mat3x4<float>) * (MaxPnMtx + MaxTexMtx);
constexpr size_t kColorOffset = kNormalOffset + sizeof(Mat3x4<float>) * MaxPnMtx;
constexpr size_t kUniformSize = kColorOffset + sizeof(Vec4<float>);
constexpr size_t kTextureOffset = kPositionOffset + sizeof(Mat3x4<float>) * MaxPnMtx;

Mat3x4<float> translation(float x, float y, float z) {
  return {{1.f, 0.f, 0.f, x}, {0.f, 1.f, 0.f, y}, {0.f, 0.f, 1.f, z}};
}

Mat3x4<float> rotation_z(float degrees, float x, float y, float z) {
  const float radians = degrees * 3.14159265f / 180.f;
  const float c = std::cos(radians);
  const float s = std::sin(radians);
  return {{c, -s, 0.f, x}, {s, c, 0.f, y}, {0.f, 0.f, 1.f, z}};
}

Mat4x4<float> projection(float depthOffset = 0.f) {
  return {{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, -1.f, depthOffset}, {0.f, 0.f, -1.f, 0.f}};
}

using Place = std::array<float, 3>;
// A quad that the game calculated for an object: its corners as they are in the vertices.
struct Quad {
  uint64_t owner = 0;
  std::array<Place, 4> corners{};
};
// One that faces the camera.
Quad particle(uint64_t owner, float x, float y, float z, float size = 10.f) {
  return {owner,
          {{{x - size, y + size, z}, {x + size, y + size, z}, {x + size, y - size, z}, {x - size, y - size, z}}}};
}

struct Draw {
  HashType geometry = 1;
  HashType texture = 1;
  std::vector<Mat3x4<float>> slots; // one entry: ordinary draw; more: matrix palette
  Mat4x4<float> projection = gx::projection();
  bool palette = false;
  HashType material = 7;
  // A texture matrix and a color, if the draw blends them.
  std::optional<Mat3x4<float>> textureMatrix;
  bool reflects = false;
  float color = 1.f;
  // Where the matrix was loaded from, and whether that is right before the draw.
  uint64_t source = 0;
  bool loads = true;
  bool flat = false;
  std::vector<Quad> quads;
  // After it the game copies what it has drawn, and keeps that picture or makes it anew in every frame.
  std::optional<bool> copied;
  bool depth = false;
};
// After its place a vertex has the number of its texture coordinate.
constexpr size_t kVertexStride = 16;

// A frame's staging, in plain memory.
class PlainBytes final : public gfx::StagedBytes {
public:
  std::optional<uint32_t> reserve(size_t size, size_t alignment, size_t spare) override {
    const size_t begin = AURORA_ALIGN(m_bytes.size(), alignment);
    if (begin + size + spare > capacity) {
      return std::nullopt;
    }
    m_bytes.resize(begin + size);
    return static_cast<uint32_t>(begin);
  }
  void write(size_t offset, const void* data, size_t size) noexcept override {
    std::memcpy(m_bytes.data() + offset, data, size);
  }
  uint32_t append(const std::span<const uint8_t> data) {
    const auto offset = static_cast<uint32_t>(m_bytes.size());
    m_bytes.insert(m_bytes.end(), data.begin(), data.end());
    return offset;
  }
  void clear() { m_bytes.clear(); }
  const uint8_t* at(size_t offset) const { return m_bytes.data() + offset; }

  size_t capacity = SIZE_MAX;

private:
  std::vector<uint8_t> m_bytes;
};

class FrameInterpolationTest : public ::testing::Test {
protected:
  void SetUp() override {
    set_frame_interpolation_fps(120);
    // Two frames flush any history left by an earlier test.
    run_frame({});
    run_frame({});
  }
  void TearDown() override {
    enable_pane_handover(false); set_frame_interpolation_fps(0); }

  // Records a frame that is shown at `weights` and returns, per draw, the block its first picture is drawn with.
  std::vector<const uint8_t*> run_frame(const std::vector<Draw>& draws, std::vector<float> weights = {0.5f, 1.f}) {
    m_uniforms.clear();
    m_own.clear();
    m_vertices.clear();
    m_ownVertices.clear();
    begin_frame_interpolation(true);
    for (const Draw& draw : draws) {
      const bool indexed = draw.palette || draw.slots.size() > 1;
      std::vector<uint8_t> uniform(kUniformSize);
      std::memcpy(uniform.data() + kProjectionOffset, &draw.projection, sizeof(draw.projection));
      uint16_t mask = 0;
      for (size_t slot = 0; slot < draw.slots.size(); ++slot) {
        g_gxState.pnMtx[slot].pos = draw.slots[slot];
        g_gxState.pnMtx[slot].nrm = draw.slots[slot];
        std::memcpy(uniform.data() + kPositionOffset + slot * sizeof(Mat3x4<float>), &draw.slots[slot],
                    sizeof(Mat3x4<float>));
        std::memcpy(uniform.data() + kNormalOffset + slot * sizeof(Mat3x4<float>), &draw.slots[slot],
                    sizeof(Mat3x4<float>));
        mask |= 1u << slot;
      }
      const Vec4<float> color{draw.color, draw.color, draw.color, 1.f};
      std::memcpy(uniform.data() + kColorOffset, &color, sizeof(color));
      BlendedFields fields;
      fields.add_floats(kColorOffset, 4);
      if (draw.textureMatrix) {
        std::memcpy(uniform.data() + kTextureOffset, &*draw.textureMatrix, sizeof(*draw.textureMatrix));
        fields.add_texture_matrix({.offset = kTextureOffset, .period = {1, 1}, .coordinates = !draw.reflects});
      }
      g_gxState.currentPnMtx = 0;
      if (draw.loads) {
        g_gxState.pnMtxSources[0] = {.address = draw.source};
      }
      m_own.push_back(m_uniforms.append(uniform));
      const uint32_t number = record_interpolation_draw(
          InterpolatedDraw{
              .identity = make_interpolation_draw_identity(draw.geometry, draw.material, draw.texture, indexed ? 3 : 0),
              .projection = draw.projection,
              .usedPnMtxMask = mask,
              .vertices = 3,
              .solid = draw.quads.empty(),
              .flat = draw.flat,
              .owned = !draw.quads.empty(),
              .textures = textures_of(draw.texture),
          },
          InterpolatedUniformLayout{
              .sourceUniformData = uniform.data(),
              .uniformSize = kUniformSize,
              .stagedOffset = m_own.back(),
              .projectionOffset = kProjectionOffset,
              .positionOffset = kPositionOffset,
              .normalOffset = kNormalOffset,
              .fields = &fields,
              .indexedMatrices = indexed,
          });
      EXPECT_EQ(number + 1, m_own.size());
      m_ownVertices.push_back(m_vertices.append({}));
      for (const auto& quad : draw.quads) {
        std::array<uint8_t, 4 * kVertexStride> vertices{};
        for (size_t corner = 0; corner < 4; ++corner) {
          for (size_t axis = 0; axis < 3; ++axis) {
            const uint32_t bits = bswap(std::bit_cast<uint32_t>(quad.corners[corner][axis]));
            std::memcpy(vertices.data() + corner * kVertexStride + axis * 4, &bits, sizeof(bits));
          }
          vertices[corner * kVertexStride + 12] = static_cast<uint8_t>(corner);
        }
        record_interpolation_quad(quad.owner, vertices, m_vertices.append(vertices));
      }
      if (draw.copied) {
        note_interpolation_copy(*draw.copied, draw.depth);
      }
    }
    m_moves = finalize_frame_interpolation(weights, m_uniforms, 256, m_copies, m_vertices, m_vertexCopies, m_textures);
    std::vector<const uint8_t*> staged;
    for (size_t draw = 0; draw < draws.size(); ++draw) {
      staged.push_back(block(draw, 0, weights.size()));
    }
    return staged;
  }

  // The block a draw has in a picture: a copy of its own, or the frame's.
  const uint8_t* block(size_t draw, size_t picture, size_t pictures) const {
    const uint32_t copy = picture + 1 < pictures ? m_copies[picture * m_own.size() + draw] : NoBlendedCopy;
    return m_uniforms.at(copy != NoBlendedCopy ? copy : m_own[draw]);
  }

  // What stands for the textures of a draw, and those that it has in a picture instead of its own, if any.
  static WGPUBindGroup textures_of(HashType texture) { return reinterpret_cast<WGPUBindGroup>(texture * 16); }
  WGPUBindGroup other_textures(size_t draw, size_t picture) const {
    return m_textures.empty() ? nullptr : m_textures[picture * m_own.size() + draw];
  }

  // A corner of a draw's quad in a picture.
  Place corner(size_t draw, size_t picture, size_t pictures, size_t quad, size_t number) const {
    const uint32_t copy = picture + 1 < pictures ? m_vertexCopies[picture * m_own.size() + draw] : NoBlendedCopy;
    const uint8_t* vertex =
        m_vertices.at((copy != NoBlendedCopy ? copy : m_ownVertices[draw]) + (quad * 4 + number) * kVertexStride);
    EXPECT_EQ(vertex[12], number);
    Place place{};
    for (size_t axis = 0; axis < 3; ++axis) {
      uint32_t bits = 0;
      std::memcpy(&bits, vertex + axis * 4, sizeof(bits));
      place[axis] = std::bit_cast<float>(bswap(bits));
    }
    return place;
  }
  void expect_corners(const std::array<Place, 4>& expected, size_t draw, size_t picture, size_t pictures,
                      size_t quad = 0) const {
    for (size_t number = 0; number < 4; ++number) {
      const auto place = corner(draw, picture, pictures, quad, number);
      for (size_t axis = 0; axis < 3; ++axis) {
        EXPECT_NEAR(place[axis], expected[number][axis], 2e-3f) << "corner " << number << ", axis " << axis;
      }
    }
  }

  PlainBytes m_uniforms;
  std::vector<uint32_t> m_own;
  std::vector<uint32_t> m_copies;
  bool m_moves = false;
  PlainBytes m_vertices;
  std::vector<uint32_t> m_ownVertices;
  std::vector<uint32_t> m_vertexCopies;
  std::vector<WGPUBindGroup> m_textures;
};

Mat3x4<float> staged_position(const uint8_t* uniform, size_t slot = 0) {
  Mat3x4<float> matrix{};
  std::memcpy(static_cast<void*>(&matrix), uniform + kPositionOffset + slot * sizeof(Mat3x4<float>), sizeof(matrix));
  return matrix;
}

Mat3x4<float> staged_normal(const uint8_t* uniform) {
  return staged_position(uniform + (kNormalOffset - kPositionOffset));
}

Mat3x4<float> staged_texture_matrix(const uint8_t* uniform) {
  return staged_position(uniform + (kTextureOffset - kPositionOffset));
}

float staged_color(const uint8_t* uniform) {
  float color = 0.f;
  std::memcpy(&color, uniform + kColorOffset, sizeof(color));
  return color;
}

void expect_turned(const Mat3x4<float>& matrix, float degrees) {
  const auto expected = rotation_z(degrees, 0.f, 0.f, 0.f);
  for (size_t column = 0; column < 3; ++column) {
    EXPECT_NEAR(matrix.m0[column], expected.m0[column], 1e-4f) << degrees;
    EXPECT_NEAR(matrix.m1[column], expected.m1[column], 1e-4f) << degrees;
  }
}

Mat4x4<float> staged_projection(const uint8_t* uniform) {
  Mat4x4<float> matrix{};
  std::memcpy(static_cast<void*>(&matrix), uniform + kProjectionOffset, sizeof(matrix));
  return matrix;
}

TEST_F(FrameInterpolationTest, AnimatedTextureKeepsDrawHistory) {
  run_frame({{.texture = 10, .slots = {translation(0.f, 0.f, -500.f)}}});
  const auto staged = run_frame({{.texture = 11, .slots = {translation(100.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(staged[0]).m0.w(), 50.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, EveryPictureShowsItsOwnMoment) {
  // As on a 165 Hz display: three pictures, the last of which is the frame itself before its end.
  run_frame({{.slots = {translation(0.f, 0.f, -500.f)}}});
  run_frame({{.slots = {translation(100.f, 0.f, -500.f)}}}, {0.1f, 0.45f, 0.82f});
  EXPECT_NEAR(staged_position(block(0, 0, 3)).m0.w(), 10.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(0, 1, 3)).m0.w(), 45.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(0, 2, 3)).m0.w(), 82.f, 1e-3f);
  // The next frame starts from where the object was, not from what was shown.
  run_frame({{.slots = {translation(200.f, 0.f, -500.f)}}}, {0.5f});
  EXPECT_NEAR(staged_position(block(0, 0, 1)).m0.w(), 150.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, PicturesMayBeAhead) {
  // Half a step further than the frame: everything goes on as it did, but nothing turns inside out.
  const auto shrunk = [](float scale, float x) {
    return Mat3x4<float>{{scale, 0.f, 0.f, x}, {0.f, scale, 0.f, 0.f}, {0.f, 0.f, scale, -500.f}};
  };
  const auto puff = [](float x, float size, float color) {
    return Draw{.slots = {translation(0.f, 0.f, 0.f)}, .color = color, .quads = {particle(1, x, 0.f, -500.f, size)}};
  };
  run_frame({{.slots = {rotation_z(0.f, 0.f, 0.f, -500.f)}, .color = 0.5f},
             {.geometry = 2, .slots = {shrunk(1.f, 0.f)}},
             puff(0.f, 10.f, 0.2f)});
  run_frame({{.slots = {rotation_z(10.f, 100.f, 0.f, -500.f)}, .color = 0.9f},
             {.geometry = 2, .slots = {shrunk(0.1f, 10.f)}},
             puff(20.f, 2.f, 0.f)},
            {0.7f, 1.5f});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 70.f, 1e-2f);
  // The last one is the frame itself, in its own place.
  EXPECT_NEAR(staged_position(block(0, 1, 2)).m0.w(), 150.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(0, 1, 2)).m0.x(), std::cos(15.f * 3.14159265f / 180.f), 1e-3f);
  EXPECT_NEAR(staged_color(block(0, 1, 2)), 1.f, 1e-6f);
  EXPECT_NEAR(staged_position(block(1, 1, 2)).m0.x(), 0.f, 1e-6f);
  EXPECT_NEAR(staged_position(block(1, 1, 2)).m0.w(), 15.f, 1e-3f);
  expect_corners(particle(1, 30.f, 0.f, -500.f, 0.f).corners, 2, 1, 2);
  EXPECT_NEAR(staged_color(block(2, 1, 2)), 0.f, 1e-6f);
}

TEST_F(FrameInterpolationTest, PicturesThatTheGameKeepsShowTheFrame) {
  // An icon with a particle on it, and after its copy the scene.
  const auto icon = [](float x, float color, bool kept) {
    return Draw{.slots = {translation(x, 0.f, -500.f)}, .color = color, .copied = kept};
  };
  const auto puff = [](float x) {
    return Draw{.slots = {translation(0.f, 0.f, 0.f)}, .quads = {particle(1, x, 0.f, -500.f)}};
  };
  const auto scene = [](float x) { return Draw{.geometry = 2, .slots = {translation(x, 0.f, -500.f)}}; };
  run_frame({puff(0.f), icon(0.f, 0.2f, true), scene(0.f)});
  run_frame({puff(20.f), icon(10.f, 0.8f, true), scene(-10.f)}, {0.3f, 0.7f});
  for (const size_t draw : {size_t{0}, size_t{1}}) {
    EXPECT_EQ(m_copies[draw], NoBlendedCopy);
    EXPECT_EQ(m_vertexCopies[draw], NoBlendedCopy);
  }
  expect_corners(particle(1, 20.f, 0.f, -500.f).corners, 0, 1, 2);
  EXPECT_EQ(staged_position(block(1, 1, 2)).m0.w(), 10.f);
  EXPECT_EQ(staged_color(block(1, 1, 2)), 0.8f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), -3.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 1, 2)).m0.w(), -7.f, 1e-3f);
  // Nothing goes on from a kept picture: something like it is new, and comes along with the scene.
  run_frame({puff(60.f), icon(50.f, 0.8f, false), scene(-20.f)}, {0.3f, 0.7f});
  expect_corners(particle(1, 67.f, 0.f, -500.f).corners, 0, 0, 2);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 57.f, 1e-3f);
  run_frame({icon(60.f, 0.8f, false), scene(-30.f)}, {0.3f, 0.7f});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 53.f, 1e-3f);
  // And a kept picture takes nothing from something that looks like it.
  run_frame({icon(61.f, 0.8f, true), icon(80.f, 0.8f, false), scene(-40.f)}, {0.3f, 0.7f});
  EXPECT_EQ(m_copies[0], NoBlendedCopy);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 66.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, RetainedCopyIncludesEarlierUnclearedDraws) {
  const auto draw = [](float x) { return Draw{.slots = {translation(x, 0.f, -500.f)}, .copied = false}; };
  const Draw last{.geometry = 2, .slots = {translation(0.f, 0.f, -500.f)}, .copied = true};
  run_frame({draw(0.f), last});
  run_frame({draw(10.f), last}, {0.3f, 0.7f});
  EXPECT_EQ(staged_position(block(0, 1, 2)).m0.w(), 10.f);
}

TEST_F(FrameInterpolationTest, WhatDoesNotMoveNeedsNoCopy) {
  const Draw still{.slots = {translation(5.f, 6.f, -500.f)}};
  run_frame({still, {.geometry = 2, .slots = {translation(0.f, 0.f, -500.f)}}});
  run_frame({still, {.geometry = 2, .slots = {translation(10.f, 0.f, -500.f)}}});
  EXPECT_EQ(m_copies[0], NoBlendedCopy);
  EXPECT_NE(m_copies[1], NoBlendedCopy);
}

TEST_F(FrameInterpolationTest, WithoutRoomForItsCopiesADrawShowsTheEndOfTheFrame) {
  const auto scene = [](float x) {
    return std::vector<Draw>{
        {.slots = {translation(x, 0.f, -500.f)}},
        {.geometry = 2, .slots = {translation(0.f, 0.f, 0.f)}, .quads = {particle(1, x, 0.f, -500.f)}},
    };
  };
  // The two blocks of the frame, one copy, and behind it as much as the largest block takes.
  static_assert(kUniformSize % 256 == 0);
  constexpr size_t Enough = 3 * kUniformSize + MaxUniformSize;
  for (const size_t capacity : {Enough, Enough - 1}) {
    m_uniforms.capacity = SIZE_MAX;
    run_frame(scene(0.f));
    m_uniforms.capacity = capacity;
    run_frame(scene(100.f), {0.25f, 0.9f});
    EXPECT_EQ(m_copies[0] != NoBlendedCopy, capacity == Enough);
    EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), capacity == Enough ? 25.f : 100.f, 1e-3f);
    EXPECT_NEAR(staged_position(block(0, 1, 2)).m0.w(), capacity == Enough ? 90.f : 100.f, 1e-3f);
    // The vertices have room of their own.
    expect_corners(particle(1, 25.f, 0.f, -500.f).corners, 1, 0, 2);
  }
}

TEST_F(FrameInterpolationTest, AWheelAtSpeedTurnsAndMovesWithItsKart) {
  // 138 degrees in a frame: a wheel of 35 units at 84 units a frame. The course and the kart don't turn.
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  run_frame({course, {.slots = {rotation_z(0.f, 0.f, 0.f, -500.f)}}});
  run_frame({course, {.slots = {rotation_z(138.f, 80.f, 0.f, -500.f)}}}, {0.25f, 0.5f, 0.75f});
  for (const auto& [picture, weight] : {std::pair{size_t{0}, 0.25f}, {size_t{1}, 0.5f}, {size_t{2}, 0.75f}}) {
    const auto position = staged_position(block(1, picture, 3));
    expect_turned(position, 138.f * weight);
    expect_turned(staged_normal(block(1, picture, 3)), 138.f * weight);
    EXPECT_NEAR(position.m0.w(), 80.f * weight, 1e-3f);
    EXPECT_NEAR(position.m2.w(), -500.f, 1e-3f);
  }
}

TEST_F(FrameInterpolationTest, HalfATurnHasNoDirection) {
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  run_frame({course, {.slots = {rotation_z(0.f, 0.f, 0.f, -500.f)}}});
  run_frame({course, {.slots = {rotation_z(177.f, 80.f, 0.f, -500.f)}}});
  expect_turned(staged_position(block(1, 0, 2)), 177.f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 40.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, AFlippedViewIsNotSweptThrough) {
  // Looking behind: everything turns at once, with the only wheel in the picture among it.
  run_frame({{.geometry = 1, .slots = {rotation_z(0.f, 300.f, 0.f, -500.f)}},
             {.geometry = 2, .slots = {rotation_z(20.f, 200.f, 0.f, -500.f)}},
             {.geometry = 3, .slots = {rotation_z(50.f, 100.f, 0.f, -500.f)}}});
  run_frame({{.geometry = 1, .slots = {rotation_z(180.f, -300.f, 0.f, -500.f)}},
             {.geometry = 2, .slots = {rotation_z(200.f, -200.f, 0.f, -500.f)}},
             {.geometry = 3, .slots = {rotation_z(190.f, -100.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), -300.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), -200.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), -100.f, 1e-3f);
  expect_turned(staged_position(block(2, 0, 2)), 190.f);
}

TEST_F(FrameInterpolationTest, TexturesAndColorsMoveInAStillPicture) {
  const std::vector<Mat3x4<float>> place{translation(0.f, 0.f, -500.f)};
  // The texture runs on by a twentieth of a tile, over the edge where the game takes off a whole one.
  run_frame({{.slots = place, .textureMatrix = translation(0.98f, 0.25f, 0.f), .color = 0.5f}});
  run_frame({{.slots = place, .textureMatrix = translation(0.03f, 0.25f, 0.f), .color = 0.7f}}, {0.4f, 0.9f});
  EXPECT_NEAR(staged_texture_matrix(block(0, 0, 2)).m0.w(), 0.f, 1e-5f);
  EXPECT_NEAR(staged_texture_matrix(block(0, 1, 2)).m0.w(), 0.025f, 1e-5f);
  EXPECT_NEAR(staged_texture_matrix(block(0, 0, 2)).m1.w(), 0.25f, 1e-5f);
  EXPECT_NEAR(staged_color(block(0, 0, 2)), 0.58f, 1e-5f);
  EXPECT_NEAR(staged_color(block(0, 1, 2)), 0.68f, 1e-5f);
  // The next frame goes on from the true state.
  run_frame({{.slots = place, .textureMatrix = translation(0.08f, 0.25f, 0.f), .color = 0.7f}}, {0.5f});
  EXPECT_NEAR(staged_texture_matrix(block(0, 0, 1)).m0.w(), 0.055f, 1e-5f);
  EXPECT_NEAR(staged_color(block(0, 0, 1)), 0.7f, 1e-6f);
}

TEST_F(FrameInterpolationTest, ATextureOfSinglePicturesDoesNotSlide) {
  const std::vector<Mat3x4<float>> place{translation(0.f, 0.f, -500.f)};
  const auto texture_at = [&](float offset, float weight) {
    run_frame({{.slots = place, .textureMatrix = translation(offset, 0.f, 0.f)}}, {weight});
    return staged_texture_matrix(block(0, 0, 1)).m0.w();
  };
  texture_at(0.25f, 0.5f);
  EXPECT_NEAR(texture_at(0.25f, 0.5f), 0.25f, 1e-6f);
  // The next picture of four: it comes when the frame does.
  EXPECT_NEAR(texture_at(0.5f, 0.9f), 0.25f, 1e-6f);
  EXPECT_NEAR(texture_at(0.5f, 0.1f), 0.5f, 1e-6f);
}

TEST_F(FrameInterpolationTest, OnlyTheSameMaterialLendsItsColors) {
  const auto moved = [](float x) { return std::vector<Mat3x4<float>>{translation(x, 0.f, -500.f)}; };
  run_frame({{.slots = moved(0.f), .color = 0.f}});
  const auto staged = run_frame({{.slots = moved(100.f), .material = 8, .color = 1.f}});
  EXPECT_NEAR(staged_color(staged[0]), 1.f, 1e-6f);
}

TEST_F(FrameInterpolationTest, ReflectionsTurnWithTheirPart) {
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  const auto wheel = [](float degrees) {
    return Draw{.slots = {rotation_z(degrees, 0.f, 0.f, -500.f)},
                .textureMatrix = rotation_z(degrees, 0.f, 0.f, 0.f),
                .reflects = true};
  };
  run_frame({course, wheel(0.f)});
  run_frame({course, wheel(120.f)}, {0.25f, 1.f});
  expect_turned(staged_texture_matrix(block(1, 0, 2)), 30.f);
  // A slow turn blends number by number, which shortens it a little.
  run_frame({course, wheel(120.f)});
  run_frame({course, wheel(130.f)});
  const auto slow = staged_texture_matrix(block(1, 0, 2));
  const auto between = rotation_z(125.f, 0.f, 0.f, 0.f);
  EXPECT_NEAR(slow.m0.x(), between.m0.x(), 5e-3f);
  EXPECT_NEAR(slow.m1.x(), between.m1.x(), 5e-3f);
}

TEST_F(FrameInterpolationTest, PanesAreKnownByTheirPlaceInMemory) {
  // Two name tags with the same picture, which cross each other and are drawn in the other order.
  const auto tag = [](uint64_t source, float x) {
    return Draw{.slots = {translation(x, 0.f, 0.f)}, .source = source, .flat = true};
  };
  run_frame({tag(0x1000, 0.f), tag(0x2000, 50.f)});
  run_frame({tag(0x2000, 10.f), tag(0x1000, 40.f)});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 30.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 20.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, APaneShowsSomethingElseOnItsWay) {
  // A digit of a clock that slides in: another picture, and so another material, with a text of two draws.
  const auto digit = [](HashType material, float x, float color) {
    return Draw{.geometry = material,
                .slots = {translation(x, 0.f, 0.f)},
                .material = material,
                .color = color,
                .source = 0x1000,
                .flat = true};
  };
  auto second = digit(20, 0.f, 0.f);
  second.loads = false;
  run_frame({digit(10, 0.f, 0.f), second});
  auto next = digit(21, 60.f, 1.f);
  next.loads = false;
  run_frame({digit(11, 60.f, 1.f), next});
  for (const size_t draw : {0, 1}) {
    EXPECT_NEAR(staged_position(block(draw, 0, 2)).m0.w(), 30.f, 1e-3f);
    EXPECT_NEAR(staged_color(block(draw, 0, 2)), 1.f, 1e-6f);
  }
}

TEST_F(FrameInterpolationTest, APanePutElsewhereIsNotSweptThere) {
  const auto pane = [](float x) { return Draw{.slots = {translation(x, 0.f, 0.f)}, .source = 0x1000, .flat = true}; };
  run_frame({pane(-200.f)});
  run_frame({pane(200.f)});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 200.f, 1e-3f);
  // The same quad in the scene is a different matter.
  run_frame({{.slots = {translation(-200.f, 0.f, -500.f)}}});
  run_frame({{.slots = {translation(200.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 0.f, 1e-3f);
}

// The item roulette: an upper and a lower pane, each with a background and a picture on it, as sides of a drum whose
// upper one has come this far, in degrees.
std::vector<Draw> roulette(float degrees, HashType upperPicture, HashType lowerPicture, float x = -300.f) {
  constexpr float Radius = 42.f;
  constexpr float Size = 2.1f;
  const float sine = std::sin(degrees * 3.14159265f / 180.f);
  const float cosine = std::cos(degrees * 3.14159265f / 180.f);
  const auto pane = [&](uint64_t source, HashType geometry, HashType picture, float open, float middle, float color) {
    return Draw{.geometry = geometry,
                .texture = picture,
                .slots = {{{Size, 0.f, 0.f, x}, {0.f, Size * open, 0.f, middle}, {0.f, 0.f, 1.f, 0.f}}},
                .color = color,
                .source = source,
                .flat = true};
  };
  constexpr HashType Background = 50;
  // The background is a little higher, and seen from the side as much less so.
  return {pane(0x1000, 5, Background, sine, 200.f + (Radius + 2.f) * cosine, 1.f),
          pane(0x1200, 6, upperPicture, sine, 200.f + Radius * cosine, 0.2f),
          pane(0x1400, 5, Background, cosine, 200.f - (Radius - 2.f) * sine, 0.5f),
          pane(0x1600, 6, lowerPicture, cosine, 200.f - Radius * sine, 0.6f)};
}

TEST_F(FrameInterpolationTest, DepthCopyKeepsTheNativePoseWhileReplaysMove) {
  run_frame({{.slots = {translation(0.f, 0.f, -500.f)}}});
  run_frame({{.slots = {translation(60.f, 0.f, -500.f)}, .copied = false, .depth = true}}, {0.5f, 1.5f});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 30.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(0, 1, 2)).m0.w(), 60.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, AheadDoesNotReverseBeforeDepthReadback) {
  run_frame({{.slots = {translation(0.f, 0.f, -500.f)}}});
  run_frame({{.slots = {translation(60.f, 0.f, -500.f)}, .copied = false, .depth = true}}, {1.4f, 1.8f});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m0.w(), 60.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(0, 1, 2)).m0.w(), 60.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, PaneTexturesStayLocalByDefault) {
  run_frame(roulette(60.f, 12, 11));
  run_frame(roulette(10.f, 13, 12), {0.3f, 0.6f});
  EXPECT_EQ(other_textures(1, 0), nullptr);
}

TEST_F(FrameInterpolationTest, ARouletteTurnsOnWhileItsPanesHandOnTheirPictures) {
  enable_pane_handover(true);
  constexpr HashType Star = 11;
  constexpr HashType Shell = 12;
  constexpr HashType Mushroom = 13;
  const std::vector weights{0.25f, 0.5f, 0.875f, 1.f};
  run_frame(roulette(60.f, Shell, Star, -300.f));
  run_frame(roulette(10.f, Mushroom, Shell, -292.f), weights);
  EXPECT_TRUE(m_moves);
  // 40 degrees on, and 30 of them until the shell goes on in the lower pane.
  const std::array degrees{70.f, 80.f, 5.f};
  for (size_t picture = 0; picture < degrees.size(); ++picture) {
    const auto expected = roulette(degrees[picture], 0, 0, -300.f + 8.f * weights[picture]);
    for (size_t draw = 0; draw < expected.size(); ++draw) {
      const auto position = staged_position(block(draw, picture, weights.size()));
      EXPECT_NEAR(position.m0.w(), expected[draw].slots[0].m0.w(), 1e-3f) << draw << " in picture " << picture;
      EXPECT_NEAR(position.m0.x(), 2.1f, 1e-6f);
      EXPECT_NEAR(position.m1.y(), expected[draw].slots[0].m1.y(), 5e-3f) << draw << " in picture " << picture;
      EXPECT_NEAR(position.m1.w(), expected[draw].slots[0].m1.w(), 0.05f) << draw << " in picture " << picture;
    }
    const bool handedOn = picture == 2;
    EXPECT_EQ(other_textures(1, picture), handedOn ? nullptr : textures_of(Shell));
    EXPECT_EQ(other_textures(3, picture), handedOn ? nullptr : textures_of(Star));
    EXPECT_EQ(other_textures(0, picture), nullptr);
    EXPECT_EQ(other_textures(2, picture), nullptr);
  }
  // The shell gets darker on its way, and the others stay as they are.
  EXPECT_NEAR(staged_color(block(1, 0, 4)), 0.3f, 1e-5f);
  EXPECT_NEAR(staged_color(block(3, 0, 4)), 0.6f, 1e-5f);
  EXPECT_NEAR(staged_color(block(1, 2, 4)), 0.2f, 1e-5f);
  EXPECT_NEAR(staged_color(block(3, 2, 4)), 0.55f, 1e-5f);
  // The frame itself is as the game made it, and the next one goes on from there.
  EXPECT_NEAR(staged_position(block(3, 3, 4)).m1.y(), roulette(10.f, 0, 0)[3].slots[0].m1.y(), 1e-6f);
  run_frame(roulette(50.f, Mushroom, Shell, -292.f));
  EXPECT_TRUE(m_textures.empty());
  const float between = (std::sin(0.17453293f) + std::sin(0.87266463f)) / 2.f * 2.1f;
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m1.y(), between, 1e-3f);
}

TEST_F(FrameInterpolationTest, ARouletteMayShowTheSamePictureTwice) {
  enable_pane_handover(true);
  // After the shell comes another one, and then it is the other way round.
  for (const auto& [upper, lower, next] : {std::array<HashType, 3>{12, 11, 12}, std::array<HashType, 3>{12, 12, 13}}) {
    run_frame({});
    run_frame(roulette(60.f, upper, lower));
    run_frame(roulette(10.f, next, upper), {0.25f, 1.f});
    EXPECT_NEAR(staged_position(block(1, 0, 2)).m1.y(), roulette(70.f, 0, 0)[1].slots[0].m1.y(), 5e-3f);
    EXPECT_NEAR(staged_position(block(3, 0, 2)).m1.y(), roulette(70.f, 0, 0)[3].slots[0].m1.y(), 5e-3f);
  }
}

TEST_F(FrameInterpolationTest, ARouletteHasOnlyItsOwnPicturesInTheFrameItself) {
  enable_pane_handover(true);
  run_frame(roulette(60.f, 12, 11));
  // Its last picture comes before the panes hand on theirs, but the frame has the new ones.
  run_frame(roulette(10.f, 13, 12), {0.3f, 0.6f});
  EXPECT_EQ(other_textures(1, 0), textures_of(12));
  EXPECT_NEAR(staged_position(block(1, 1, 2)).m1.y(), 0.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(3, 1, 2)).m1.y(), 2.1f, 1e-3f);
}

TEST_F(FrameInterpolationTest, ARouletteThatTurnedTooFarStaysAsItIs) {
  enable_pane_handover(true);
  run_frame(roulette(60.f, 12, 11));
  // Another picture has gone by in between.
  run_frame(roulette(10.f, 14, 13));
  EXPECT_TRUE(m_textures.empty());
  for (size_t draw = 0; draw < 4; ++draw) {
    EXPECT_NEAR(staged_position(block(draw, 0, 2)).m1.y(), roulette(10.f, 0, 0)[draw].slots[0].m1.y(), 1e-6f);
  }
}

TEST_F(FrameInterpolationTest, OtherPanesMayExchangeTheirPictures) {
  // The second item goes to the first one's place, while both slide in: no drum.
  const auto slots = [](HashType first, HashType second, float y) {
    return std::vector<Draw>{
        {.texture = first, .slots = {translation(0.f, y + 60.f, 0.f)}, .source = 0x1000, .flat = true},
        {.texture = second, .slots = {translation(0.f, y, 0.f)}, .source = 0x1200, .flat = true}};
  };
  run_frame(slots(11, 12, 0.f));
  run_frame(slots(13, 11, 20.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m1.w(), 70.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m1.w(), 10.f, 1e-3f);
  EXPECT_TRUE(m_textures.empty());
}

TEST_F(FrameInterpolationTest, LookAlikesKeepTheirPlaceInMemory) {
  // Two coins whose models change between two places for their matrices, and pass each other within a frame.
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  const auto coin = [](uint64_t source, float x) {
    return Draw{.slots = {translation(x, 0.f, -500.f)}, .source = source};
  };
  run_frame({course, coin(0x1000, 0.f), coin(0x1400, 100.f)});
  run_frame({course, coin(0x1060, 80.f), coin(0x1460, 20.f)});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 40.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), 60.f, 1e-3f);
  // From one place for all, which says nothing: each is close to where one was.
  run_frame({course, coin(0x5000, 0.f), coin(0x5000, 100.f)});
  run_frame({course, coin(0x5000, 90.f), coin(0x5000, 10.f)});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 95.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), 5.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, NamesTellLookAlikesApart) {
  // The game has two copies of every model and shows them in turns, so their places in memory say little.
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  const auto box = [](uint64_t object, float x) {
    return Draw{.slots = {translation(x, 0.f, -500.f)}, .source = object_matrix(object, 3)};
  };
  run_frame({course, box(1, 0.f), box(2, 100.f)});
  run_frame({course, box(2, 20.f), box(1, 80.f)});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 60.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), 40.f, 1e-3f);
  // The first one goes out of sight, and a new one is where it was.
  run_frame({course, box(2, 20.f), box(3, 80.f)});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 20.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), 80.f, 1e-3f);
  // An item that was used up comes back as another one, far away and close to where a look-alike has just vanished.
  run_frame({course, box(4, 3000.f), box(5, 0.f)});
  run_frame({course, box(5, 2900.f)});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 2900.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, AnObjectWithOtherGeometryMovesOn) {
  // Another level of detail, or vertices that are animated.
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  const uint64_t name = object_matrix(1, 0);
  run_frame({course, {.geometry = 5, .slots = {translation(0.f, 0.f, -500.f)}, .source = name}});
  run_frame({course,
             {.geometry = 6, .slots = {translation(90.f, 0.f, -500.f)}, .material = 8, .source = name},
             {.geometry = 7, .slots = {translation(90.f, 0.f, -500.f)}, .material = 9, .source = name}});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 45.f, 1e-3f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), 45.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, TwoCamerasMayShareAView) {
  // As in the award ceremony. One of them is put elsewhere.
  const auto frame = [](float first, float second) {
    std::vector<Draw> draws;
    for (HashType geometry = 1; geometry <= 3; ++geometry) {
      draws.push_back({.geometry = geometry, .slots = {translation(3000.f * geometry, 0.f, first)}});
      draws.push_back({.geometry = geometry + 10,
                       .slots = {translation(100.f * geometry, 0.f, second)},
                       .projection = projection(-0.5f)});
    }
    return draws;
  };
  run_frame(frame(-9000.f, -500.f));
  run_frame(frame(-8920.f, -500.f));
  run_frame(frame(-7520.f, -480.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -7520.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m2.w(), -490.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, ItSaysWhetherAnythingMoves) {
  const auto pane = [](float x) { return Draw{.slots = {translation(x, 0.f, 0.f)}, .source = 0x1000, .flat = true}; };
  const Draw dust{.slots = {translation(0.f, 0.f, 0.f)}, .quads = {particle(1, 0.f, 0.f, -500.f)}};
  run_frame({pane(5.f), dust});
  run_frame({pane(5.f), dust});
  EXPECT_FALSE(m_moves);
  run_frame({pane(6.f), dust});
  EXPECT_TRUE(m_moves);
  run_frame({pane(6.f), {.slots = {translation(0.f, 0.f, 0.f)}, .quads = {particle(1, 0.f, 1.f, -500.f)}}});
  EXPECT_TRUE(m_moves);
}

TEST_F(FrameInterpolationTest, AnObjectThatChangesItsMaterialMovesOn) {
  // As a kart does that takes a star. Its color starts anew.
  const Draw course{.geometry = 2, .slots = {translation(0.f, 0.f, -900.f)}};
  run_frame({course, {.slots = {translation(0.f, 0.f, -500.f)}, .color = 0.f, .source = 0x1000}});
  run_frame({course, {.slots = {translation(90.f, 0.f, -500.f)}, .material = 8, .color = 1.f, .source = 0x1030}});
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 45.f, 1e-3f);
  EXPECT_NEAR(staged_color(block(1, 0, 2)), 1.f, 1e-6f);
}

TEST_F(FrameInterpolationTest, NewcomersMoveWithWhatIsAroundThem) {
  // The camera goes 60 units forward, a kart ahead 80.
  const auto course = [](float z) { return Draw{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}}; };
  const auto kart = [](float z) { return Draw{.geometry = 3, .slots = {translation(0.f, 0.f, z)}}; };
  run_frame({course(-900.f), course(-1900.f), kart(-500.f)});
  run_frame({course(-840.f),
             course(-1840.f),
             kart(-520.f),
             // A flame behind the kart, and a tree that comes into view.
             {.geometry = 4, .slots = {translation(0.f, 10.f, -420.f)}},
             {.geometry = 5, .slots = {translation(-2000.f, 0.f, -4000.f)}},
             {.geometry = 6, .slots = {translation(-2000.f, 0.f, -5000.f), translation(-2000.f, 90.f, -5000.f)}}},
            {0.25f, 1.f});
  EXPECT_NEAR(staged_position(block(3, 0, 2)).m2.w(), -405.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(4, 0, 2)).m2.w(), -4045.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(5, 0, 2), 0).m2.w(), -5045.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(5, 0, 2), 1).m2.w(), -5045.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(5, 0, 2), 1).m1.w(), 90.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, AnotherModelGoesOnAsTheOneBefore) {
  // A kart that keeps its place ahead of the camera is shown with another model from the third frame on. A sign that
  // comes into view at the same time stands still in the world.
  const auto course = [](float z) { return Draw{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}}; };
  const auto kart = [](HashType model) {
    return Draw{
        .geometry = model, .texture = model, .slots = {translation(20.f, -100.f, -600.f)}, .material = 10 + model};
  };
  run_frame({course(-9000.f), kart(3)});
  run_frame({course(-8900.f), kart(3)});
  run_frame({course(-8800.f), kart(4), {.geometry = 5, .slots = {translation(-2000.f, 0.f, -4000.f)}, .material = 20}});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -8850.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m2.w(), -600.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m0.w(), 20.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m2.w(), -4050.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, ACameraPutElsewhereCutsThePicture) {
  // On a course that looks the same everywhere, and with a clock over it.
  const auto frame = [](float z, float clock) {
    return std::vector<Draw>{{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}},
                             {.geometry = 3, .slots = {translation(0.f, 0.f, z)}},
                             {.geometry = 4, .slots = {translation(clock, 0.f, 0.f)}, .source = 0x1000, .flat = true}};
  };
  run_frame(frame(-9000.f, 0.f));
  run_frame(frame(-8920.f, 10.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -8960.f, 1e-2f);
  // From 80 to 500 units a frame: a cannon. From there to 2000: another place.
  run_frame(frame(-8420.f, 20.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -8670.f, 1e-2f);
  run_frame(frame(-6420.f, 30.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -6420.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(1, 0, 2)).m2.w(), -6420.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(2, 0, 2)).m0.w(), 25.f, 1e-3f);
  // And on from there.
  run_frame(frame(-6340.f, 40.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -6380.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, ACannonFromAStandingStartIsNoCut) {
  const auto frame = [](float z) {
    return std::vector<Draw>{{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}},
                             {.geometry = 3, .slots = {translation(0.f, 0.f, z)}}};
  };
  run_frame(frame(-9000.f));
  run_frame(frame(-8980.f));
  run_frame(frame(-8480.f));
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -8730.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, EverythingGoesTwiceAsFarAtThirtyFramesPerSecond) {
  // Fence posts that all look the same, and a cannon.
  const auto frame = [](float z) {
    std::vector<Draw> draws{{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}}};
    for (int post = 0; post < 2; ++post) {
      draws.push_back({.geometry = 3,
                       .slots = {translation(4000.f * static_cast<float>(post), 0.f, z)},
                       .source = object_matrix(static_cast<uint32_t>(post + 1), 0)});
    }
    return draws;
  };
  const auto cannon = [&](float first, float second) {
    run_frame({});
    run_frame(frame(-20000.f));
    run_frame(frame(-19760.f));
    run_frame(frame(-19760.f + first));
    const float start = staged_position(block(1, 0, 2)).m2.w();
    run_frame(frame(-19760.f + first + second));
    return std::pair{start, staged_position(block(1, 0, 2)).m2.w()};
  };
  const float z = -19760.f;
  EXPECT_NEAR(cannon(1300.f, 1600.f).first, z + 1300.f, 1e-2f);
  set_step_retraces(2);
  const auto [start, further] = cannon(1300.f, 1600.f);
  set_step_retraces(1);
  EXPECT_NEAR(start, z + 650.f, 1e-2f);
  EXPECT_NEAR(further, z + 1300.f + 800.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, ParticlesAreFollowedOneByOne) {
  const auto view = translation(0.f, 0.f, 0.f);
  // Two in one draw. In the next frame the second is drawn first, on its own because it fades.
  run_frame({{.slots = {view}, .quads = {particle(1, 0.f, 0.f, -500.f), particle(2, 100.f, 0.f, -500.f)}}});
  run_frame({{.slots = {view}, .color = 0.5f, .quads = {particle(2, 100.f, 20.f, -480.f)}},
             {.slots = {view}, .quads = {particle(1, 40.f, 0.f, -500.f, 30.f)}}},
            {0.25f, 0.5f});
  expect_corners(particle(2, 100.f, 5.f, -495.f).corners, 0, 0, 2);
  expect_corners(particle(1, 10.f, 0.f, -500.f, 15.f).corners, 1, 0, 2);
  // The last picture is the frame itself, in its own place.
  expect_corners(particle(2, 100.f, 10.f, -490.f).corners, 0, 1, 2);
  expect_corners(particle(1, 20.f, 0.f, -500.f, 20.f).corners, 1, 1, 2);
  // Its matrix stays, and its color goes on from the draw that had it.
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), 0.f, 1e-6f);
  EXPECT_NEAR(staged_color(block(0, 0, 2)), 0.875f, 1e-5f);
}

TEST_F(FrameInterpolationTest, ParticlesThatRestNeedNoCopy) {
  const Draw dust{.slots = {translation(0.f, 0.f, 0.f)}, .quads = {particle(1, 0.f, 0.f, -500.f)}};
  run_frame({dust});
  run_frame({dust});
  EXPECT_EQ(m_copies[0], NoBlendedCopy);
  EXPECT_EQ(m_vertexCopies[0], NoBlendedCopy);
}

TEST_F(FrameInterpolationTest, ParticlesMayHaveAMatrix) {
  // The numbers in the vertices are those of an emitter that turned a quarter, and the camera moved.
  const auto turned = rotation_z(90.f, 0.f, 0.f, -400.f);
  run_frame({{.slots = {translation(0.f, 0.f, -500.f)}, .quads = {particle(1, 0.f, 50.f, 0.f)}}});
  run_frame({{.slots = {turned}, .quads = {particle(1, 0.f, 50.f, 0.f)}}});
  // It went from (0, 50, -500) to (-50, 0, -400), and its corners turned an eighth: seen through the new matrix.
  Place middle{};
  for (size_t number = 0; number < 4; ++number) {
    const auto place = corner(0, 0, 2, 0, number);
    for (size_t axis = 0; axis < 3; ++axis) {
      middle[axis] += place[axis] / 4.f;
    }
  }
  EXPECT_NEAR(middle[0], 25.f, 1e-3f);
  EXPECT_NEAR(middle[1], 25.f, 1e-3f);
  EXPECT_NEAR(middle[2], -50.f, 1e-3f);
  for (size_t number = 0; number < 4; ++number) {
    const auto place = corner(0, 0, 2, 0, number);
    EXPECT_NEAR(std::hypot(place[0] - middle[0], place[1] - middle[1]), std::sqrt(200.f), 1e-3f);
  }
}

TEST_F(FrameInterpolationTest, NewParticlesComeOutOfWhatIsNear) {
  // The camera goes 60 units forward, a kart ahead 80. One puff is new at the kart, one far from it.
  const auto course = [](float z) { return Draw{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}}; };
  const auto kart = [](float z) { return Draw{.geometry = 3, .slots = {translation(0.f, 0.f, z)}}; };
  const auto view = translation(0.f, 0.f, 0.f);
  run_frame({course(-900.f), course(-1900.f), kart(-500.f)});
  run_frame(
      {course(-840.f),
       course(-1840.f),
       kart(-520.f),
       {.geometry = 4, .slots = {view}, .quads = {particle(1, 0.f, 10.f, -430.f), particle(2, -2000.f, 0.f, -4000.f)}}},
      {0.25f, 1.f});
  expect_corners(particle(1, 0.f, 10.f, -415.f).corners, 3, 0, 2, 0);
  expect_corners(particle(2, -2000.f, 0.f, -4045.f).corners, 3, 0, 2, 1);
}

TEST_F(FrameInterpolationTest, NewParticlesLeaveTheWheelsAlone) {
  // A kart that keeps its place ahead of the camera, and the flame of its exhaust, right behind a wheel that turned by
  // 40 degrees. Its parts are drawn with a matrix each.
  const auto wheel = [](float x, float z, float degrees) {
    auto pose = rotation_z(degrees, x, -115.f, z);
    std::swap(pose.m0, pose.m2); // Any axle will do: this one lies along x.
    pose.m0 = {1.f, 0.f, 0.f, x};
    const float radians = degrees * 3.14159265f / 180.f;
    pose.m1 = {0.f, std::cos(radians), -std::sin(radians), -115.f};
    pose.m2 = {0.f, std::sin(radians), std::cos(radians), z};
    return pose;
  };
  const auto frame = [&](float course, float degrees, std::vector<Quad> flames) {
    return std::vector<Draw>{{.geometry = 2, .slots = {translation(3000.f, 0.f, course)}},
                             {.geometry = 3, .slots = {translation(0.f, -100.f, -600.f)}},
                             {.geometry = 4, .slots = {translation(0.f, -60.f, -595.f)}},
                             {.geometry = 5, .slots = {wheel(-50.f, -555.f, degrees)}},
                             {.geometry = 6, .slots = {wheel(50.f, -555.f, degrees)}},
                             {.geometry = 7, .slots = {translation(0.f, 0.f, 0.f)}, .quads = std::move(flames)}};
  };
  run_frame(frame(-9000.f, 0.f, {particle(1, -50.f, -105.f, -520.f)}));
  run_frame(frame(-8900.f, 40.f, {particle(2, -50.f, -105.f, -520.f)}));
  expect_corners(particle(2, -50.f, -105.f, -520.f).corners, 5, 0, 2);
}

TEST_F(FrameInterpolationTest, WhatHasAPlaceWasNoEffectInTheViewsSpace) {
  // The camera goes 60 units forward and a kart ahead 80, always. Effects without a name are drawn with the same quad:
  // most of them as the camera sees them, with one matrix that says nothing. A ring around the kart has its own.
  const auto view = translation(0.f, 0.f, 0.f);
  const auto effect = [&](const Mat3x4<float>& pose, uint64_t source) {
    return Draw{.geometry = 4, .slots = {pose}, .source = source};
  };
  const auto frame = [&](float way, size_t effects, float ring) {
    std::vector<Draw> draws{{.geometry = 2, .slots = {translation(3000.f, 0.f, way - 900.f)}},
                            {.geometry = 2, .slots = {translation(3000.f, 0.f, way - 1900.f)}},
                            {.geometry = 3, .slots = {translation(0.f, 0.f, -500.f - way / 3.f)}}};
    draws.insert(draws.end(), effects, effect(view, 0x1000));
    if (ring != 0.f) {
      draws.push_back(effect(translation(0.f, 40.f, ring), 0x5000));
    }
    return draws;
  };
  run_frame(frame(0.f, 3, 0.f));
  // One effect is over, and the ring is new: it comes with the kart.
  run_frame(frame(60.f, 2, -520.f));
  EXPECT_NEAR(staged_position(block(5, 0, 2)).m2.w(), -510.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(5, 0, 2)).m1.w(), 40.f, 1e-2f);
  // Another one is over. The ring is still the ring.
  run_frame(frame(120.f, 1, -540.f));
  EXPECT_NEAR(staged_position(block(4, 0, 2)).m2.w(), -530.f, 1e-2f);
  EXPECT_NEAR(staged_position(block(4, 0, 2)).m1.w(), 40.f, 1e-2f);
  // And with nothing else to be mistaken for: an effect ends where another ring begins.
  run_frame({effect(view, 0x1000)});
  run_frame({effect(translation(0.f, 40.f, -500.f), 0x1000)});
  EXPECT_NEAR(staged_position(block(0, 0, 2)).m2.w(), -500.f, 1e-2f);
}

TEST_F(FrameInterpolationTest, NewParticlesDoNotComeFromTheCamera) {
  // As above, with stars that are new beside the ring, and a snowflake that is new right in front of the camera.
  const auto view = translation(0.f, 0.f, 0.f);
  const auto effect = [&](const Mat3x4<float>& pose) { return Draw{.geometry = 4, .slots = {pose}}; };
  const auto course = [](float z) { return Draw{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}}; };
  const auto kart = [](float z) { return Draw{.geometry = 3, .slots = {translation(0.f, 0.f, z)}}; };
  run_frame({course(-900.f), course(-1900.f), kart(-500.f), effect(view), effect(view)});
  run_frame(
      {course(-840.f),
       course(-1840.f),
       kart(-520.f),
       effect(view),
       effect(translation(0.f, 40.f, -500.f)),
       {.geometry = 7, .slots = {view}, .quads = {particle(1, 0.f, 60.f, -480.f), particle(2, 20.f, 0.f, -100.f)}}},
      {0.25f, 1.f});
  expect_corners(particle(1, 0.f, 60.f, -465.f).corners, 5, 0, 2, 0);
  expect_corners(particle(2, 20.f, 0.f, -145.f).corners, 5, 0, 2, 1);
}

TEST_F(FrameInterpolationTest, ParticlesOnTheScreenAreFollowedToo) {
  // Puffs of mist on a 2D layer, in one draw as long as they have the same color. Another one appears before them, and
  // the camera moves behind.
  const auto view = translation(0.f, 0.f, 0.f);
  const auto course = [](float z) { return Draw{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}}; };
  const auto mist = [&](float color, std::vector<Quad> puffs) {
    return Draw{.geometry = 9, .slots = {view}, .color = color, .flat = true, .quads = std::move(puffs)};
  };
  run_frame({course(-900.f), mist(0.8f, {particle(1, -200.f, 0.f, 0.f, 100.f), particle(2, 100.f, 50.f, 0.f, 80.f)})});
  run_frame({course(-840.f), mist(0.f, {particle(3, 300.f, 90.f, 0.f, 60.f)}),
             mist(0.6f, {particle(1, -180.f, 0.f, 0.f, 100.f), particle(2, 110.f, 50.f, 0.f, 90.f)})});
  // The new one is where it is and as faint as it is.
  expect_corners(particle(3, 300.f, 90.f, 0.f, 60.f).corners, 1, 0, 2);
  EXPECT_NEAR(staged_color(block(1, 0, 2)), 0.f, 1e-6f);
  expect_corners(particle(1, -190.f, 0.f, 0.f, 100.f).corners, 2, 0, 2, 0);
  expect_corners(particle(2, 105.f, 50.f, 0.f, 85.f).corners, 2, 0, 2, 1);
  EXPECT_NEAR(staged_color(block(2, 0, 2)), 0.7f, 1e-5f);
  // What starts again somewhere else is not swept there.
  run_frame({course(-780.f), mist(0.6f, {particle(1, 250.f, 0.f, 0.f, 100.f)})});
  expect_corners(particle(1, 250.f, 0.f, 0.f, 100.f).corners, 1, 0, 2);
}

TEST_F(FrameInterpolationTest, ParticlesOnTheScreenStayWhenTheCameraIsPutElsewhere) {
  const auto frame = [](float z, float x) {
    return std::vector<Draw>{
        {.geometry = 2, .slots = {translation(3000.f, 0.f, z)}},
        {.geometry = 3, .slots = {translation(0.f, 0.f, z)}},
        {.geometry = 9, .slots = {translation(0.f, 0.f, 0.f)}, .flat = true, .quads = {particle(1, x, 0.f, 0.f)}}};
  };
  run_frame(frame(-9000.f, 0.f));
  run_frame(frame(-8920.f, 20.f));
  run_frame(frame(-6420.f, 40.f));
  expect_corners(particle(1, 30.f, 0.f, 0.f).corners, 2, 0, 2);
}

TEST_F(FrameInterpolationTest, ParticlesDoNotCrossACut) {
  const auto frame = [](float z, float puff) {
    return std::vector<Draw>{{.geometry = 2, .slots = {translation(3000.f, 0.f, z)}},
                             {.geometry = 3, .slots = {translation(0.f, 0.f, z)}},
                             {.slots = {translation(0.f, 0.f, 0.f)}, .quads = {particle(1, 0.f, 0.f, puff)}}};
  };
  run_frame(frame(-9000.f, -900.f));
  run_frame(frame(-8920.f, -820.f));
  expect_corners(particle(1, 0.f, 0.f, -860.f).corners, 2, 0, 2);
  run_frame(frame(-7920.f, -100.f));
  expect_corners(particle(1, 0.f, 0.f, -100.f).corners, 2, 0, 2);
}

TEST_F(FrameInterpolationTest, AFrameThatIsNotShownStillCounts) {
  // A display slower than the game.
  run_frame({{.slots = {translation(0.f, 0.f, -500.f)}}});
  run_frame({{.slots = {translation(100.f, 0.f, -500.f)}}}, {});
  EXPECT_NEAR(staged_position(m_uniforms.at(m_own[0])).m0.w(), 100.f, 1e-3f);
  run_frame({{.slots = {translation(200.f, 0.f, -500.f)}}}, {0.25f});
  EXPECT_NEAR(staged_position(block(0, 0, 1)).m0.w(), 125.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, SwappedTexturesStayOnTheirOwnInstance) {
  // Two static look-alikes whose textures trade places, like a flashing animation.
  run_frame({{.texture = 10, .slots = {translation(0.f, 0.f, -500.f)}},
             {.texture = 11, .slots = {translation(1200.f, 0.f, -500.f)}}});
  const auto staged = run_frame({{.texture = 11, .slots = {translation(0.f, 0.f, -500.f)}},
                                 {.texture = 10, .slots = {translation(1200.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(staged[0]).m0.w(), 0.f, 1e-3f);
  EXPECT_NEAR(staged_position(staged[1]).m0.w(), 1200.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, PanKeepsLookAlikesOnTheirOwnTextures) {
  // The first frame of a pan has no motion history; nearest-first would cross the two.
  // A third look-alike far away animates its texture meanwhile.
  run_frame({{.texture = 10, .slots = {translation(0.f, 0.f, -500.f)}},
             {.texture = 11, .slots = {translation(100.f, 0.f, -500.f)}},
             {.texture = 12, .slots = {translation(3000.f, 0.f, -500.f)}}});
  const auto staged = run_frame({{.texture = 10, .slots = {translation(90.f, 0.f, -500.f)}},
                                 {.texture = 11, .slots = {translation(190.f, 0.f, -500.f)}},
                                 {.texture = 13, .slots = {translation(3090.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(staged[0]).m0.w(), 45.f, 1e-3f);
  EXPECT_NEAR(staged_position(staged[1]).m0.w(), 145.f, 1e-3f);
  EXPECT_NEAR(staged_position(staged[2]).m0.w(), 3045.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, FlashingLookAlikeKeepsItsHistoryWhileANeighborMoves) {
  run_frame({{.texture = 10, .slots = {translation(70.f, 27.f, -500.f)}},
             {.texture = 11, .slots = {translation(59.f, 10.f, -500.f)}}});
  const auto staged = run_frame({{.texture = 11, .slots = {translation(70.f, 27.f, -500.f)}},
                                 {.texture = 11, .slots = {translation(67.f, 29.f, -500.f)}}});
  EXPECT_NEAR(staged_position(staged[0]).m0.w(), 70.f, 1e-3f);
  EXPECT_NEAR(staged_position(staged[1]).m0.w(), 63.f, 1e-3f);
}

TEST_F(FrameInterpolationTest, CoLocatedLayersKeepTheirTexturePartner) {
  // Same mesh and transform, told apart only by texture and a projection depth offset.
  const Draw base{.texture = 10, .slots = {translation(0.f, 0.f, -500.f)}, .projection = projection(0.f)};
  const Draw decal{.texture = 11, .slots = {translation(0.f, 0.f, -500.f)}, .projection = projection(-0.5f)};
  run_frame({base, decal});
  const auto staged = run_frame({decal, base});
  EXPECT_FLOAT_EQ(staged_projection(staged[0]).m2.w(), -0.5f);
  EXPECT_FLOAT_EQ(staged_projection(staged[1]).m2.w(), 0.f);
}

TEST_F(FrameInterpolationTest, AnimationResetKeepsTheWholeMeshAtFullSize) {
  // A symmetric part whose animation loops with a 120 degree jump, dragging its parent 60
  // degrees; an unrelated mesh turning slowly in the same frame.
  const auto rest = rotation_z(0.f, 0.f, 0.f, -500.f);
  run_frame({{.geometry = 1, .slots = {rest, rest}}, {.geometry = 2, .slots = {rest, rest}}});
  const auto staged = run_frame({{.geometry = 1,
                                  .slots = {rotation_z(60.f, 20.f, 0.f, -500.f), rotation_z(120.f, 20.f, 0.f, -500.f)}},
                                 {.geometry = 2,
                                  .slots = {rotation_z(10.f, 20.f, 0.f, -500.f), rotation_z(10.f, 20.f, 0.f, -500.f)}}});

  for (const auto& [slot, degrees] : {std::pair{size_t{0}, 60.f}, std::pair{size_t{1}, 120.f}}) {
    const auto reset = staged_position(staged[0], slot);
    const auto expected = rotation_z(degrees, 10.f, 0.f, -500.f);
    for (size_t column = 0; column < 3; ++column) {
      EXPECT_NEAR(reset.m0[column], expected.m0[column], 1e-5f);
      EXPECT_NEAR(reset.m1[column], expected.m1[column], 1e-5f);
    }
    EXPECT_NEAR(reset.m0.w(), 10.f, 1e-4f);
  }

  const auto blended = staged_position(staged[1], 0);
  const auto current = rotation_z(10.f, 0.f, 0.f, 0.f);
  EXPECT_NEAR(blended.m0.x(), (1.f + current.m0.x()) * 0.5f, 1e-5f);
  EXPECT_NEAR(blended.m1.x(), current.m1.x() * 0.5f, 1e-5f);
  EXPECT_NEAR(blended.m0.w(), 10.f, 1e-4f);
}

TEST_F(FrameInterpolationTest, ChunksSharingATurnedBoneAgree) {
  // A mesh split into two draws; the second chunk only uses the spinning bone.
  const auto spinBefore = rotation_z(0.f, 0.f, 0.f, -500.f);
  const auto spinAfter = rotation_z(120.f, 20.f, 0.f, -500.f);
  const auto slowBefore = rotation_z(0.f, 50.f, 0.f, -500.f);
  const auto slowAfter = rotation_z(10.f, 70.f, 0.f, -500.f);
  run_frame({{.geometry = 1, .slots = {spinBefore, slowBefore}}, {.geometry = 2, .slots = {spinBefore}, .palette = true}});
  const auto staged =
      run_frame({{.geometry = 1, .slots = {spinAfter, slowAfter}}, {.geometry = 2, .slots = {spinAfter}, .palette = true}});
  const auto first = staged_position(staged[0], 0);
  const auto second = staged_position(staged[1], 0);
  EXPECT_NEAR(first.m0.w(), 10.f, 1e-4f);
  EXPECT_NEAR(second.m0.w(), 10.f, 1e-4f);
  EXPECT_NEAR(second.m0.x(), first.m0.x(), 1e-6f);
}

TEST_F(FrameInterpolationTest, ResetReachesChunksJoinedThroughOtherChunks) {
  // Chunks [A, B] and [B, C] of one mesh; only A turns past 90 degrees.
  const auto a = rotation_z(120.f, 20.f, 0.f, -500.f);
  const auto b = rotation_z(60.f, 70.f, 0.f, -500.f);
  const auto c = rotation_z(60.f, 120.f, 0.f, -500.f);
  run_frame({{.geometry = 1, .slots = {rotation_z(0.f, 0.f, 0.f, -500.f), rotation_z(0.f, 50.f, 0.f, -500.f)}},
             {.geometry = 2, .slots = {rotation_z(0.f, 50.f, 0.f, -500.f), rotation_z(0.f, 100.f, 0.f, -500.f)}}});
  const auto staged = run_frame({{.geometry = 1, .slots = {a, b}}, {.geometry = 2, .slots = {b, c}}});
  const auto joined = staged_position(staged[1], 1);
  EXPECT_NEAR(joined.m0.x(), c.m0.x(), 1e-5f);
  EXPECT_NEAR(joined.m1.x(), c.m1.x(), 1e-5f);
  EXPECT_NEAR(joined.m0.w(), 110.f, 1e-4f);
}

TEST_F(FrameInterpolationTest, HiddenBonesDoNotJoinMeshes) {
  const Mat3x4<float> hidden{};
  const auto slow = rotation_z(30.f, 70.f, 0.f, -500.f);
  run_frame({{.geometry = 1, .slots = {rotation_z(0.f, 0.f, 0.f, -500.f), hidden}},
             {.geometry = 2, .slots = {rotation_z(0.f, 50.f, 0.f, -500.f), hidden}}});
  const auto staged = run_frame(
      {{.geometry = 1, .slots = {rotation_z(120.f, 20.f, 0.f, -500.f), hidden}}, {.geometry = 2, .slots = {slow, hidden}}});
  EXPECT_NEAR(staged_position(staged[1], 0).m0.x(), (1.f + slow.m0.x()) * 0.5f, 1e-5f);
}

TEST_F(FrameInterpolationTest, SharedBoneVotesOnceForAViewFlip) {
  // Five chunks share one spinning bone; the mesh's other bone turns slowly, so the view
  // did not flip and the spinning bone still blends its translation.
  const auto spinBefore = rotation_z(0.f, 0.f, 0.f, -500.f);
  const auto spinAfter = rotation_z(120.f, 20.f, 0.f, -500.f);
  std::vector<Draw> before;
  std::vector<Draw> after;
  for (HashType geometry = 1; geometry <= 5; ++geometry) {
    before.push_back({.geometry = geometry, .slots = {spinBefore}, .palette = true});
    after.push_back({.geometry = geometry, .slots = {spinAfter}, .palette = true});
  }
  before.push_back({.geometry = 6, .slots = {spinBefore, rotation_z(0.f, 50.f, 0.f, -500.f)}});
  after.push_back({.geometry = 6, .slots = {spinAfter, rotation_z(10.f, 70.f, 0.f, -500.f)}});
  run_frame(before);
  const auto staged = run_frame(after);
  EXPECT_NEAR(staged_position(staged[0], 0).m0.w(), 10.f, 1e-4f);
}

TEST_F(FrameInterpolationTest, PaletteTurningAsAWholeRepeatsTheCurrentPose) {
  // Every slot turning together is the view flipping; blending translations would sweep
  // the mesh through the camera.
  run_frame({{.slots = {rotation_z(0.f, 300.f, 0.f, -500.f), rotation_z(0.f, 340.f, 0.f, -500.f)}}});
  const auto staged =
      run_frame({{.slots = {rotation_z(180.f, -300.f, 0.f, -500.f), rotation_z(180.f, -340.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(staged[0], 0).m0.w(), -300.f, 1e-4f);
  EXPECT_NEAR(staged_position(staged[0], 1).m0.w(), -340.f, 1e-4f);
  EXPECT_NEAR(staged_position(staged[0], 1).m0.x(), -1.f, 1e-5f);
}

TEST_F(FrameInterpolationTest, ViewFlipFreezesChunksJoinedToTheFlippedMesh) {
  // The second chunk only shares the one bone that did not turn.
  std::vector<Mat3x4<float>> before;
  std::vector<Mat3x4<float>> after;
  for (int bone = 0; bone < 4; ++bone) {
    before.push_back(rotation_z(0.f, 300.f + 40.f * bone, 0.f, -500.f));
    after.push_back(rotation_z(180.f, -300.f - 40.f * bone, 0.f, -500.f));
  }
  before.push_back(translation(50.f, 0.f, -500.f));
  after.push_back(translation(70.f, 0.f, -500.f));
  run_frame({{.geometry = 1, .slots = before}, {.geometry = 2, .slots = {before.back()}, .palette = true}});
  const auto staged = run_frame({{.geometry = 1, .slots = after}, {.geometry = 2, .slots = {after.back()}, .palette = true}});
  EXPECT_NEAR(staged_position(staged[0], 4).m0.w(), 70.f, 1e-4f);
  EXPECT_NEAR(staged_position(staged[1], 0).m0.w(), 70.f, 1e-4f);
}

TEST_F(FrameInterpolationTest, HiddenBoneDoesNotHideAViewFlip) {
  const Mat3x4<float> hidden{};
  run_frame({{.slots = {rotation_z(0.f, 300.f, 0.f, -500.f), hidden, rotation_z(0.f, 340.f, 0.f, -500.f)}}});
  const auto staged = run_frame(
      {{.slots = {rotation_z(180.f, -300.f, 0.f, -500.f), hidden, rotation_z(180.f, -340.f, 0.f, -500.f)}}});
  EXPECT_NEAR(staged_position(staged[0], 0).m0.w(), -300.f, 1e-4f);
  EXPECT_NEAR(staged_position(staged[0], 2).m0.w(), -340.f, 1e-4f);
}

TEST(FrameInterpolationTransform, IndexedSlotTurnedPastNinetyDegreesKeepsCurrentBasis) {
  Mat3x4<float> output{};
  const auto previous = rotation_z(0.f, 0.f, 0.f, 0.f);
  const auto current = rotation_z(135.f, 40.f, 0.f, 0.f);
  ASSERT_TRUE(interpolate_indexed_transform(previous, current, 0.5f, output));
  EXPECT_NEAR(output.m0.x(), current.m0.x(), 1e-6f);
  EXPECT_NEAR(output.m1.x(), current.m1.x(), 1e-6f);
  EXPECT_NEAR(output.m0.w(), 20.f, 1e-5f);

  const auto gentle = rotation_z(60.f, 40.f, 0.f, 0.f);
  ASSERT_TRUE(interpolate_indexed_transform(previous, gentle, 0.5f, output));
  EXPECT_NEAR(output.m0.x(), (1.f + gentle.m0.x()) * 0.5f, 1e-6f);
}

TEST(FrameInterpolationTransform, IndexedTurnIsFoundThroughAScaleChange) {
  const Mat3x4<float> previous{{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}};
  const Mat3x4<float> current{{-20.f, 0.f, 0.f, 0.f}, {0.f, -20.f, 0.f, 0.f}, {0.f, 0.f, 20.f, 0.f}};
  Mat3x4<float> output{};
  ASSERT_TRUE(interpolate_indexed_transform(previous, current, 0.5f, output));
  EXPECT_NEAR(output.m0.x(), -20.f, 1e-5f);
}

TEST(FrameInterpolationTransform, FlattenedBoneTurnIsStillFound) {
  // 120 degrees about the diagonal, with one axis squashed to 1%.
  const Mat3x4<float> previous{{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 0.01f, 0.f}};
  const Mat3x4<float> current{{0.f, 0.f, 0.01f, 0.f}, {1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}};
  Mat3x4<float> output{};
  ASSERT_TRUE(interpolate_indexed_transform(previous, current, 0.5f, output));
  EXPECT_NEAR(output.m1.x(), 1.f, 1e-6f);
  EXPECT_NEAR(output.m0.x(), 0.f, 1e-6f);
}

TEST(FrameInterpolationTransform, IndexedTurnIsMeasuredByAngleNotByColumn) {
  // 100 degrees about the (1,1,1) diagonal keeps every basis column within 90 degrees.
  const float angle = 100.f * 3.14159265f / 180.f;
  const float c = std::cos(angle);
  const float s = std::sin(angle);
  const float k = 1.f / std::sqrt(3.f);
  const float t = 1.f - c;
  const Mat3x4<float> current{{t * k * k + c, t * k * k - s * k, t * k * k + s * k, 40.f},
                              {t * k * k + s * k, t * k * k + c, t * k * k - s * k, 0.f},
                              {t * k * k - s * k, t * k * k + s * k, t * k * k + c, 0.f}};
  Mat3x4<float> output{};
  ASSERT_TRUE(interpolate_indexed_transform(rotation_z(0.f, 0.f, 0.f, 0.f), current, 0.5f, output));
  EXPECT_NEAR(output.m0.x(), current.m0.x(), 1e-6f);
  EXPECT_NEAR(output.m0.w(), 20.f, 1e-5f);
}

TEST(FrameInterpolationTransform, IndexedShearAndMirrorAreJudgedByTheirColumns) {
  // A sheared basis turned 80 degrees: no column swings past 90, so it still blends.
  const float c = std::cos(80.f * 3.14159265f / 180.f);
  const float s = std::sin(80.f * 3.14159265f / 180.f);
  const Mat3x4<float> sheared{{1.f, 0.f, 1.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 0.2f, 0.f}};
  const Mat3x4<float> turned{{c, -s, c, 0.f}, {s, c, s, 0.f}, {0.f, 0.f, 0.2f, 0.f}};
  Mat3x4<float> output{};
  ASSERT_TRUE(interpolate_indexed_transform(sheared, turned, 0.5f, output));
  EXPECT_NEAR(output.m0.x(), (1.f + c) * 0.5f, 1e-6f);

  // A mirrored axis would collapse to nothing at the midpoint.
  const Mat3x4<float> mirrored{{-1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}};
  ASSERT_TRUE(interpolate_indexed_transform(rotation_z(0.f, 0.f, 0.f, 0.f), mirrored, 0.5f, output));
  EXPECT_NEAR(output.m0.x(), -1.f, 1e-6f);
}

TEST(FrameInterpolationTransform, SmallShearChangingSignStillBlends) {
  // A projected shadow whose slight shear crosses zero has not turned.
  const Mat3x4<float> previous{{1.f, 0.f, 0.01f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 0.f}};
  const Mat3x4<float> current{{1.f, 0.f, -0.01f, 20.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 0.f}};
  Mat3x4<float> output{};
  // An ordinary draw keeps blending even when the shear is large.
  const Mat3x4<float> sheared{{1.f, 0.f, 0.12f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 0.f}};
  const Mat3x4<float> flipped{{1.f, 0.f, -0.12f, 20.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 0.f}};
  ASSERT_TRUE(interpolate_transform(sheared, flipped, 0.5f, output));
  EXPECT_NEAR(output.m0.z(), 0.f, 1e-6f);
  EXPECT_NEAR(output.m0.w(), 10.f, 1e-5f);
  ASSERT_TRUE(interpolate_indexed_transform(previous, current, 0.5f, output));
  EXPECT_NEAR(output.m0.z(), 0.f, 1e-6f);
  EXPECT_NEAR(output.m0.w(), 10.f, 1e-5f);
}
} // namespace
} // namespace aurora::gx
