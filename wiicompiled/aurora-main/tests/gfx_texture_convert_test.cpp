#include "gfx/texture_convert.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace aurora {
AuroraConfig g_config{};

void log_internal(AuroraLogLevel level, const char* module, const char* message, unsigned int len) noexcept {
  fprintf(stderr, "[%d] %s: %.*s\n", static_cast<int>(level), module, len, message);
}

namespace webgpu {
bool g_bcTexturesSupported = false;
bool g_textureComponentSwizzleSupported = true;
} // namespace webgpu
} // namespace aurora

auto fmt::formatter<AuroraLogLevel>::format(AuroraLogLevel level, format_context& ctx) const
    -> format_context::iterator {
  return fmt::format_to(ctx.out(), "{}", static_cast<int>(level));
}

namespace aurora::gfx {
namespace {
size_t i8_source_size(uint32_t width, uint32_t height, uint32_t mips) {
  size_t total = 0;
  for (uint32_t mip = 0; mip < mips; ++mip) {
    const uint32_t w = std::max(width >> mip, 1u);
    const uint32_t h = std::max(height >> mip, 1u);
    total += static_cast<size_t>((w + 7) / 8) * ((h + 3) / 4) * 32;
  }
  return total;
}

std::vector<uint8_t> random_bytes(size_t size, uint32_t seed) {
  std::vector<uint8_t> bytes(size);
  for (auto& byte : bytes) {
    seed = seed * 1664525u + 1013904223u;
    byte = static_cast<uint8_t>(seed >> 24);
  }
  return bytes;
}

// Transcription of the generic per-texel DecodeTiled<TextureDecoderI8> that the I8 conversion replaced (oracle).
std::vector<uint8_t> reference_i8_rgba8(uint32_t width, uint32_t height, uint32_t mips, const uint8_t* data) {
  size_t texelCount = static_cast<size_t>(width) * height;
  for (uint32_t w = width, h = height, i = mips; i > 1; --i) {
    if (w > 1) {
      w /= 2;
    }
    if (h > 1) {
      h /= 2;
    }
    texelCount += static_cast<size_t>(w) * h;
  }
  std::vector<uint8_t> buf(texelCount * 4);
  uint32_t w = width;
  uint32_t h = height;
  uint8_t* targetMip = buf.data();
  const uint8_t* in = data;
  for (uint32_t mip = 0; mip < mips; ++mip) {
    const uint32_t bwidth = (w + 7) / 8;
    const uint32_t bheight = (h + 3) / 4;
    for (uint32_t by = 0; by < bheight; ++by) {
      const uint32_t baseY = by * 4;
      const uint32_t numRows = std::min(h - baseY, 4u);
      for (uint32_t bx = 0; bx < bwidth; ++bx) {
        const uint32_t baseX = bx * 8;
        for (uint32_t y = 0; y < numRows; ++y) {
          uint8_t* target = targetMip + ((baseY + y) * w + baseX) * 4;
          const auto n = std::min(w - baseX, 8u);
          for (uint32_t x = 0; x < n; ++x) {
            target[x * 4 + 0] = in[x];
            target[x * 4 + 1] = in[x];
            target[x * 4 + 2] = in[x];
            target[x * 4 + 3] = in[x];
          }
          in += 8;
        }
        in += 8 * (4 - numRows);
      }
    }
    targetMip += static_cast<size_t>(w) * h * 4;
    if (w > 1) {
      w /= 2;
    }
    if (h > 1) {
      h /= 2;
    }
  }
  return buf;
}

struct Case {
  uint32_t width;
  uint32_t height;
  uint32_t mips;
};

constexpr Case kCases[] = {
    {8, 4, 1},   {16, 8, 1},  {672, 736, 1}, {336, 368, 1}, {1, 1, 1},   {3, 5, 1},  {7, 3, 1},
    {9, 5, 1},   {13, 7, 1},  {17, 1, 1},    {1, 17, 1},    {640, 1, 1}, {16, 16, 5}, {32, 16, 6},
    {24, 12, 3}, {13, 21, 4}, {5, 64, 7},    {64, 5, 3},
};

TEST(GfxTextureConvert, DirectI8PreservesPaddingAndPartialTiles) {
  for (uint32_t width : {1u, 15u, 16u, 17u, 24u, 33u, 672u}) {
    constexpr uint32_t height = 7;
    const auto source = random_bytes(i8_source_size(width, height, 1) + 1, width);
    const auto rgba = reference_i8_rgba8(width, height, 1, source.data() + 1);
    for (size_t channels : {1u, 4u}) {
      const size_t pitch = width * channels + 19;
      std::vector<uint8_t> dst(pitch * height + 2, 0xa5);
      auto expected = dst;
      for (size_t y = 0; y < height; ++y) {
        for (size_t x = 0; x < width; ++x) {
          std::fill_n(expected.data() + 1 + y * pitch + x * channels, channels, rgba[(y * width + x) * 4]);
        }
      }
      decode_i8_level(channels == 4, width, height, source.data() + 1, dst.data() + 1, pitch);
      EXPECT_EQ(dst, expected) << width << " x " << channels;
    }
  }
}

TEST(GfxTextureConvert, I8Rgba8MatchesGenericDecoder) {
  uint32_t seed = 1;
  for (const auto& c : kCases) {
    const auto source = random_bytes(i8_source_size(c.width, c.height, c.mips), seed++);
    const auto expected = reference_i8_rgba8(c.width, c.height, c.mips, source.data());
    for (const bool explicitTarget : {false, true}) {
      const auto converted =
          explicitTarget ? convert_texture(GX_TF_I8, wgpu::TextureFormat::RGBA8Unorm, c.width, c.height, c.mips,
                                           {source.data(), source.size()})
                         : convert_texture(GX_TF_I8, c.width, c.height, c.mips, {source.data(), source.size()});
      SCOPED_TRACE(::testing::Message() << c.width << "x" << c.height << " mips " << c.mips);
      EXPECT_EQ(converted.format, wgpu::TextureFormat::RGBA8Unorm);
      ASSERT_EQ(converted.data.size(), expected.size());
      EXPECT_TRUE(std::equal(expected.begin(), expected.end(), converted.data.data()));
    }
  }
}

TEST(GfxTextureConvert, I8R8IsFirstChannelOfRgba8) {
  uint32_t seed = 100;
  for (const auto& c : kCases) {
    const auto source = random_bytes(i8_source_size(c.width, c.height, c.mips), seed++);
    const auto expected = reference_i8_rgba8(c.width, c.height, c.mips, source.data());
    const auto converted = convert_texture(GX_TF_I8, wgpu::TextureFormat::R8Unorm, c.width, c.height, c.mips,
                                           {source.data(), source.size()});
    SCOPED_TRACE(::testing::Message() << c.width << "x" << c.height << " mips " << c.mips);
    EXPECT_EQ(converted.format, wgpu::TextureFormat::R8Unorm);
    EXPECT_FALSE(converted.hasArbitraryMips);
    ASSERT_EQ(converted.data.size() * 4, expected.size());
    for (size_t i = 0; i < converted.data.size(); ++i) {
      ASSERT_EQ(converted.data.data()[i], expected[i * 4]) << "texel " << i;
    }
  }
}

TEST(GfxTextureConvert, StaticTextureFormatOnlyNarrowsUnmippedI8) {
  webgpu::g_textureComponentSwizzleSupported = true;
  EXPECT_EQ(static_texture_format(GX_TF_I8, 1), wgpu::TextureFormat::R8Unorm);
  EXPECT_EQ(static_texture_format(GX_TF_I8, 2), wgpu::TextureFormat::RGBA8Unorm);
  EXPECT_EQ(static_texture_format(GX_TF_I4, 1), wgpu::TextureFormat::RGBA8Unorm);
  EXPECT_EQ(static_texture_format(GX_TF_IA8, 1), wgpu::TextureFormat::RGBA8Unorm);
  EXPECT_EQ(static_texture_format(GX_TF_C8, 1), to_wgpu(GX_TF_C8));
  EXPECT_EQ(static_texture_format(GX_TF_R8_PC, 1), wgpu::TextureFormat::R8Unorm);
  // EFB copy conversion targets keep their RGBA8 format.
  EXPECT_EQ(to_wgpu(GX_TF_I8), wgpu::TextureFormat::RGBA8Unorm);

  webgpu::g_textureComponentSwizzleSupported = false;
  EXPECT_EQ(static_texture_format(GX_TF_I8, 1), wgpu::TextureFormat::RGBA8Unorm);
  webgpu::g_textureComponentSwizzleSupported = true;
}
} // namespace
} // namespace aurora::gfx
