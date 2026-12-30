// What blends in a draw's uniform block: where the numbers are, and how they get from one frame to the next.
#include <gtest/gtest.h>

#include "gfx/frame.hpp"
#include "gfx/frame_packet.hpp"
#include "gfx/recording.hpp"
#include "gfx/resources.hpp"
#include "gx/blended_fields.hpp"
#include "gx/shader_info.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace aurora::gx {
namespace {
Mat3x4<float> shifted(float right, float down, float scale = 1.f) {
  return {{scale, 0.f, 0.f, right}, {0.f, scale, 0.f, down}, {0.f, 0.f, 1.f, 0.f}};
}

template <typename T>
std::vector<uint8_t> bytes_of(const T& value) {
  std::vector<uint8_t> bytes(sizeof(value));
  std::memcpy(bytes.data(), &value, sizeof(value));
  return bytes;
}

template <typename T>
T read(const std::vector<uint8_t>& bytes, size_t offset) {
  T value{};
  std::memcpy(static_cast<void*>(&value), bytes.data() + offset, sizeof(value));
  return value;
}

// Follows one texture matrix through frames, shown halfway.
class Texture {
public:
  explicit Texture(uint8_t period, bool coordinates = true) {
    m_fields.add_texture_matrix({.offset = 0, .period = {period, period}, .coordinates = coordinates});
  }
  Mat3x4<float> next(const Mat3x4<float>& matrix, float weight = 0.5f, bool samePicture = true) {
    const auto current = bytes_of(matrix);
    auto block = current;
    if (!m_last.empty()) {
      FieldBlender blender;
      std::array<float, 2> steps{NAN, NAN};
      const auto changes = blender.compare(m_fields, m_last.data(), current.data(), m_steps, steps, true, samePicture);
      blender.write(changes, current.data(), weight, block.data());
      m_steps = steps;
    }
    m_last = current;
    return read<Mat3x4<float>>(block, 0);
  }

private:
  BlendedFields m_fields;
  std::vector<uint8_t> m_last;
  std::array<float, 2> m_steps{NAN, NAN};
};

TEST(FieldBlenderTest, WholeTilesAreNoMovement) {
  Texture repeated{1};
  repeated.next(shifted(0.98f, -3.1f));
  const auto shown = repeated.next(shifted(-0.99f, 0.95f));
  EXPECT_NEAR(shown.m0.w(), -1.005f, 1e-5f);
  EXPECT_NEAR(shown.m1.w(), 0.925f, 1e-5f);

  Texture mirrored{2};
  mirrored.next(shifted(1.98f, 0.f));
  EXPECT_NEAR(mirrored.next(shifted(0.02f, 1.f)).m0.w(), 0.f, 1e-5f);

  // Where the picture's edge stays, a tile more is another picture.
  Texture clamped{0};
  clamped.next(shifted(0.f, 0.f));
  EXPECT_NEAR(clamped.next(shifted(1.f, 0.f)).m0.w(), 0.5f, 1e-5f);
}

TEST(FieldBlenderTest, TheThirdColumnShiftsCoordinatesToo) {
  // A picture twenty times across a surface: the animation starts over after a twentieth in the game's numbers,
  // which is a whole tile here.
  Texture texture{1};
  auto matrix = shifted(0.5f, 0.f, 20.f);
  matrix.m0.z() = 0.49f;
  texture.next(matrix);
  matrix.m0.z() = -0.49f;
  const auto shown = texture.next(matrix);
  // From 0.99 to 1.01.
  EXPECT_NEAR(std::remainder(shown.m0.w() + shown.m0.z(), 1.f), 0.f, 1e-5f);
}

TEST(FieldBlenderTest, AGlintThatStartsOverIsNotSweptBack) {
  Texture glint{0};
  glint.next(shifted(-1.f, 0.f));
  glint.next(shifted(-0.95f, 0.f));
  EXPECT_NEAR(glint.next(shifted(-0.9f, 0.f)).m0.w(), -0.925f, 1e-5f);
  // Two tiles back, after steps of a twentieth.
  EXPECT_NEAR(glint.next(shifted(-3.f, 0.f), 0.9f).m0.w(), -0.9f, 1e-5f);
  EXPECT_NEAR(glint.next(shifted(-2.95f, 0.f)).m0.w(), -2.975f, 1e-5f);
}

TEST(FieldBlenderTest, AheadOfTheFrameAPictureOfAnAnimationIsTheNewOne) {
  Texture frames{1};
  frames.next(shifted(0.25f, 0.f));
  frames.next(shifted(0.25f, 0.f));
  EXPECT_NEAR(frames.next(shifted(0.5f, 0.f), 1.2f).m0.w(), 0.5f, 1e-6f);
  // One that runs goes on.
  Texture running{1};
  running.next(shifted(0.1f, 0.f));
  EXPECT_NEAR(running.next(shifted(0.2f, 0.f), 1.5f).m0.w(), 0.25f, 1e-6f);
}

TEST(FieldBlenderTest, AnotherPictureHasItsOwnSizeAndPlace) {
  // The whole of a flash, and then a quarter of the next one, mirrored on all sides.
  Texture flash{2};
  flash.next(shifted(0.f, 0.f, 1.f));
  const auto shown = flash.next(shifted(0.f, 0.f, 2.f), 0.5f, false);
  EXPECT_FLOAT_EQ(shown.m0.x(), 2.f);
  EXPECT_FLOAT_EQ(shown.m1.y(), 2.f);
  // The next one at another place, and larger while it stays the same.
  EXPECT_FLOAT_EQ(flash.next(shifted(0.25f, 0.f, 2.f), 0.5f, false).m0.w(), 0.25f);
  EXPECT_FLOAT_EQ(flash.next(shifted(0.25f, 0.f, 2.5f), 0.5f, true).m0.x(), 2.25f);
  // Water flows on while its pictures change.
  Texture water{1};
  water.next(shifted(0.f, 0.01f, 4.f));
  water.next(shifted(0.f, 0.02f, 4.f));
  EXPECT_NEAR(water.next(shifted(0.f, 0.03f, 4.f), 0.5f, false).m1.w(), 0.025f, 1e-6f);
}

TEST(FieldBlenderTest, NumbersThatAreNoneStayWhatTheyAre) {
  Texture texture{1};
  texture.next(shifted(std::numeric_limits<float>::infinity(), 0.25f));
  const auto shown = texture.next(shifted(0.5f, std::numeric_limits<float>::quiet_NaN()));
  EXPECT_FLOAT_EQ(shown.m0.w(), 0.5f);
  EXPECT_TRUE(std::isnan(shown.m1.w()));
}

struct LitBlock {
  std::array<float, 4> before{};
  std::array<Light, GX::MaxLights> lights;
  std::array<uint32_t, 4> used{};
};

LitBlock lamp(Vec4<float> place, Vec4<float> color, uint32_t used = 1) {
  LitBlock block;
  block.lights[0].pos = place;
  block.lights[0].color = color;
  // Not used by the draw.
  block.lights[1].pos = {place[0], 0.f, 0.f, 0.f};
  block.used[0] = used;
  return block;
}

// The first light halfway between two frames, and whether a second one changed.
std::pair<Light, bool> between(const LitBlock& before, const LitBlock& after) {
  BlendedFields fields;
  fields.lights = offsetof(LitBlock, lights);
  const auto previous = bytes_of(before);
  const auto current = bytes_of(after);
  auto block = current;
  FieldBlender blender;
  const auto changes = blender.compare(fields, previous.data(), current.data(), {}, {}, true, true);
  blender.write(changes, current.data(), 0.5f, block.data());
  const auto shown = read<LitBlock>(block, 0);
  return {shown.lights[0], std::memcmp(&shown.lights[1], &after.lights[1], sizeof(Light)) != 0};
}

TEST(FieldBlenderTest, LightsMoveUnlessTheyAreOthers) {
  const Vec4<float> white{1.f, 1.f, 1.f, 1.f};
  const Vec4<float> dim{0.9f, 0.9f, 0.9f, 1.f};
  const Vec4<float> red{1.f, 0.f, 0.f, 1.f};
  const auto [moved, unused] = between(lamp({0.f, 0.f, -500.f, 0.f}, white), lamp({100.f, 0.f, -500.f, 0.f}, dim));
  EXPECT_NEAR(moved.pos[0], 50.f, 1e-3f);
  EXPECT_NEAR(moved.color[0], 0.95f, 1e-5f);
  EXPECT_FALSE(unused);
  // Another color, another direction from far away, and the draw using another light than before.
  EXPECT_NEAR(between(lamp({0.f, 0.f, -500.f, 0.f}, white), lamp({100.f, 0.f, -500.f, 0.f}, red)).first.pos[0], 100.f,
              1e-3f);
  EXPECT_NEAR(between(lamp({0.f, 0.f, -1e5f, 0.f}, white), lamp({1e5f, 0.f, -1e5f, 0.f}, white)).first.pos[0], 1e5f,
              1e-1f);
  EXPECT_NEAR(between(lamp({0.f, 0.f, -500.f, 0.f}, white, 3), lamp({100.f, 0.f, -500.f, 0.f}, white)).first.pos[0],
              100.f, 1e-3f);
  // The sun, seen from a camera that turns a little.
  EXPECT_NEAR(between(lamp({0.f, 0.f, -1e5f, 0.f}, white), lamp({1e4f, 0.f, -1e5f, 0.f}, white)).first.pos[0], 5e3f,
              1e-1f);
}

TEST(FieldBlenderTest, LeavesTheRestAsItIs) {
  BlendedFields fields;
  fields.add_floats(8, 2);
  const auto previous = bytes_of(std::array<float, 5>{9.f, 9.f, 1.f, 2.f, 9.f});
  const auto current = bytes_of(std::array<float, 5>{0.f, 0.f, 3.f, 6.f, 0.f});
  FieldBlender blender;
  const auto changes = blender.compare(fields, previous.data(), current.data(), {}, {}, true, true);
  auto block = current;
  blender.write(changes, current.data(), 0.25f, block.data());
  EXPECT_EQ(block, bytes_of(std::array<float, 5>{0.f, 0.f, 1.5f, 3.f, 0.f}));
}

class BlendedFieldsTest : public ::testing::Test {
protected:
  void SetUp() override {
    gfx::detail::resources().limits.minUniformBufferOffsetAlignment = 256;
    gfx::detail::resources().limits.minStorageBufferOffsetAlignment = 256;
    gfx::detail::testing::suppress_render_worker(true);
    m_frame.uniforms.chunks = {{.data = m_memory.data(), .size = m_memory.size()}};
    gfx::detail::begin_recording(m_frame, 0);
    // Every number is one of its own.
    float number = 1.f;
    const auto fill = [&number](auto& values) {
      for (size_t i = 0; i < sizeof(values) / sizeof(float); ++i, ++number) {
        std::memcpy(reinterpret_cast<uint8_t*>(&values) + i * sizeof(float), &number, sizeof(number));
      }
    };
    fill(g_gxState.texMtxs);
    fill(g_gxState.ptTexMtxs);
    fill(g_gxState.colorRegs);
    fill(g_gxState.kcolors);
    for (auto& channel : g_gxState.colorChannelState) {
      fill(channel.matColor);
      fill(channel.ambColor);
    }
    fill(g_gxState.fog.color);
    fill(g_gxState.fog.a);
    fill(g_gxState.fog.b);
    fill(g_gxState.fog.c);
    for (auto& light : g_gxState.lights) {
      fill(light.pos);
    }
  }
  void TearDown() override {
    gfx::detail::shutdown_recording();
    g_gxState = {};
  }

  void describe(const ShaderConfig& config) {
    ByteBuffer block;
    build_uniform(build_shader_info(config), config, block, fields);
    bytes.assign(block.data(), block.data() + block.size());
  }
  template <typename T>
  T at(size_t offset) const {
    return read<T>(bytes, offset);
  }

  BlendedFields fields;
  std::vector<uint8_t> bytes;

private:
  gfx::detail::FramePacket m_frame;
  std::vector<uint8_t> m_memory = std::vector<uint8_t>(gfx::detail::StagingChunkSize);
};

// A lit and fogged surface with a wandering picture and a reflection.
ShaderConfig surface() {
  ShaderConfig config;
  config.tevStageCount = 2;
  config.tevStages[0].texCoordId = GX_TEXCOORD0;
  config.tevStages[0].texMapId = GX_TEXMAP2;
  config.tevStages[0].channelId = GX_COLOR0A0;
  config.tevStages[0].colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_C1};
  config.tevStages[0].alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_KONST, GX_CA_ZERO};
  config.tevStages[0].kaSel = GX_TEV_KASEL_K2_A;
  config.tevStages[1].texCoordId = GX_TEXCOORD1;
  config.tevStages[1].texMapId = GX_TEXMAP0;
  config.tevStages[1].colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_ONE, GX_CC_CPREV};
  config.tevStages[1].alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
  config.colorChannels[GX_COLOR0] = {.matSrc = GX_SRC_REG, .ambSrc = GX_SRC_REG, .lightingEnabled = true};
  config.colorChannels[GX_ALPHA0] = {.matSrc = GX_SRC_REG, .ambSrc = GX_SRC_REG};
  config.tcgs[0] = {.type = GX_TG_MTX2x4, .src = GX_TG_TEX0, .mtx = GX_IDENTITY, .postMtx = GX_PTTEXMTX3};
  config.tcgs[1] = {.type = GX_TG_MTX3x4, .src = GX_TG_NRM, .mtx = GX_TEXMTX4, .postMtx = GX_PTTEXMTX1};
  config.fogType = GX_FOG_PERSP_LIN;
  return config;
}

TEST_F(BlendedFieldsTest, PointsToTheRightNumbers) {
  g_gxState.loadedTextures[GX_TEXMAP2].mode0 = GX_REPEAT | (GX_MIRROR << 2);
  for (size_t i = 0; i < g_gxState.colorChannelConfig.size(); ++i) {
    g_gxState.colorChannelConfig[i] = surface().colorChannels[i];
  }
  describe(surface());

  ASSERT_EQ(fields.textureMatricesUsed, 3);
  const auto& picture = fields.textureMatrices[0];
  EXPECT_EQ(at<Mat3x4<float>>(picture.offset), g_gxState.ptTexMtxs[3]);
  EXPECT_TRUE(picture.coordinates);
  EXPECT_EQ(picture.period, (std::array<uint8_t, 2>{1, 2}));
  EXPECT_EQ(at<Mat3x4<float>>(fields.textureMatrices[1].offset), g_gxState.texMtxs[4]);
  EXPECT_FALSE(fields.textureMatrices[1].coordinates);
  EXPECT_EQ(at<Mat3x4<float>>(fields.textureMatrices[2].offset), g_gxState.ptTexMtxs[1]);
  EXPECT_FALSE(fields.textureMatrices[2].coordinates);

  // The second register, then the colors of the channel and the third constant, then the fog.
  ASSERT_EQ(fields.floatsUsed, 3);
  EXPECT_EQ(fields.floats[0].count, 4);
  EXPECT_EQ(at<Vec4<float>>(fields.floats[0].offset), g_gxState.colorRegs[GX_TEVREG1]);
  EXPECT_EQ(fields.floats[1].count, 4 * 4);
  EXPECT_EQ(at<Vec4<float>>(fields.floats[1].offset), g_gxState.colorChannelState[GX_COLOR0].ambColor);
  EXPECT_EQ(at<Vec4<float>>(fields.floats[1].offset + 3 * sizeof(Vec4<float>)), g_gxState.kcolors[GX_KCOLOR2]);
  EXPECT_EQ(fields.floats[2].count, 7);
  EXPECT_EQ(at<Vec4<float>>(fields.floats[2].offset), g_gxState.fog.color);
  EXPECT_EQ(at<float>(fields.floats[2].offset + 6 * sizeof(float)), g_gxState.fog.c);
  ASSERT_NE(fields.lights, 0);
  EXPECT_EQ(at<Vec4<float>>(fields.lights + 7 * sizeof(Light)), g_gxState.lights[7].pos);
}

TEST_F(BlendedFieldsTest, ClampedConsumerPreventsTileAdjustment) {
  auto config = surface();
  config.tevStages[1].texCoordId = GX_TEXCOORD0;
  g_gxState.loadedTextures[GX_TEXMAP2].mode0 = GX_REPEAT | (GX_REPEAT << 2);
  g_gxState.loadedTextures[GX_TEXMAP0].mode0 = GX_CLAMP | (GX_MIRROR << 2);
  describe(config);
  ASSERT_GT(fields.textureMatricesUsed, 0);
  EXPECT_EQ(fields.textureMatrices[0].period, (std::array<uint8_t, 2>{0, 2}));
  fields.add_texture_matrix({.offset = fields.textureMatrices[0].offset, .period = {1, 0}});
  EXPECT_EQ(fields.textureMatrices[0].period, (std::array<uint8_t, 2>{0, 0}));
}

TEST_F(BlendedFieldsTest, ProjectiveCoordinatesDoNotRepeatBeforeDivision) {
  auto config = surface();
  config.tcgs[0].type = GX_TG_MTX3x4;
  g_gxState.loadedTextures[GX_TEXMAP2].mode0 = GX_REPEAT | (GX_REPEAT << 2);
  describe(config);
  ASSERT_GT(fields.textureMatricesUsed, 0);
  EXPECT_EQ(fields.textureMatrices[0].period, (std::array<uint8_t, 2>{0, 0}));
}

TEST_F(BlendedFieldsTest, OnlyTheEndOfTheWayRepeats) {
  // A texture matrix before another one, and one on its own.
  auto config = surface();
  config.tcgs[0].mtx = GX_TEXMTX0;
  config.tcgs[1] = {.type = GX_TG_MTX2x4, .src = GX_TG_TEX1, .mtx = GX_TEXMTX1};
  g_gxState.loadedTextures[GX_TEXMAP2].mode0 = GX_REPEAT | (GX_REPEAT << 2);
  g_gxState.loadedTextures[GX_TEXMAP0].mode0 = GX_CLAMP | (GX_REPEAT << 2);
  describe(config);
  ASSERT_EQ(fields.textureMatricesUsed, 3);
  EXPECT_EQ(at<Mat3x4<float>>(fields.textureMatrices[0].offset), g_gxState.texMtxs[0]);
  EXPECT_EQ(fields.textureMatrices[0].period, (std::array<uint8_t, 2>{0, 0}));
  EXPECT_EQ(at<Mat3x4<float>>(fields.textureMatrices[1].offset), g_gxState.ptTexMtxs[3]);
  EXPECT_EQ(fields.textureMatrices[1].period, (std::array<uint8_t, 2>{1, 1}));
  EXPECT_EQ(at<Mat3x4<float>>(fields.textureMatrices[2].offset), g_gxState.texMtxs[1]);
  EXPECT_EQ(fields.textureMatrices[2].period, (std::array<uint8_t, 2>{0, 1}));
}

TEST_F(BlendedFieldsTest, VerticesMayChooseAnyReflection) {
  auto config = surface();
  config.attrs[GX_VA_TEX1MTXIDX].attrType = GX_DIRECT;
  describe(config);
  // The picture, the end of the reflection's way, and all ten it may start with.
  ASSERT_EQ(fields.textureMatricesUsed, 2 + MaxTexMtx);
  for (size_t i = 0; i < MaxTexMtx; ++i) {
    EXPECT_EQ(at<Mat3x4<float>>(fields.textureMatrices[2 + i].offset), g_gxState.texMtxs[i]);
    EXPECT_FALSE(fields.textureMatrices[2 + i].coordinates);
  }
}
} // namespace
} // namespace aurora::gx
