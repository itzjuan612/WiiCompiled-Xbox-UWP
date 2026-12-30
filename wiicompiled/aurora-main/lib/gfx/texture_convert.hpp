#pragma once

#include "texture.hpp"
#include "../webgpu/gpu.hpp"

namespace aurora::gfx {
inline bool is_pc_texture_format(u32 gxFormat) noexcept {
  return (gxFormat & _GX_TF_PC) != 0;
}

inline bool uses_direct_texture_upload(u32 gxFormat) noexcept {
  switch (gxFormat) {
  case GX_TF_R8_PC:
  case GX_TF_RG8_PC:
    return webgpu::g_textureComponentSwizzleSupported;
  case GX_TF_RGBA8_PC:
    return true;
  case GX_TF_BC1_PC:
    return webgpu::g_bcTexturesSupported;
  default:
    return false;
  }
}

inline wgpu::TextureFormat to_wgpu(u32 gxFormat) noexcept {
  switch (gxFormat) {
  case GX_TF_R8_PC:
    return uses_direct_texture_upload(gxFormat) ? wgpu::TextureFormat::R8Unorm : wgpu::TextureFormat::RGBA8Unorm;
  case GX_TF_RG8_PC:
    return uses_direct_texture_upload(gxFormat) ? wgpu::TextureFormat::RG8Unorm : wgpu::TextureFormat::RGBA8Unorm;
  case GX_TF_C4:
  case GX_TF_C8:
  case GX_TF_C14X2:
    return wgpu::TextureFormat::R16Sint;
  case GX_TF_BC1_PC:
    return uses_direct_texture_upload(gxFormat) ? wgpu::TextureFormat::BC1RGBAUnorm : wgpu::TextureFormat::RGBA8Unorm;
  default:
    return wgpu::TextureFormat::RGBA8Unorm;
  }
}

// Storage format of a static (guest-memory or replacement) texture. Unmipped GX_TF_I8 is stored as one byte per
// texel and expanded by an RRRR view swizzle (I8 is R=G=B=A=I); everything else matches to_wgpu, which EFB copy
// conversion targets still rely on.
inline wgpu::TextureFormat static_texture_format(u32 gxFormat, uint32_t mips) noexcept {
  if (gxFormat == GX_TF_I8 && mips == 1 && webgpu::g_textureComponentSwizzleSupported) {
    return wgpu::TextureFormat::R8Unorm;
  }
  return to_wgpu(gxFormat);
}

struct ConvertedTexture {
  wgpu::TextureFormat format;
  uint32_t width;
  uint32_t height;
  uint32_t mips = 1;
  ByteBuffer data;
  bool hasArbitraryMips = false;
};

// Returns converted bytes when Aurora must transform the source layout before upload.
// Empty data means callers should upload the original bytes directly using to_wgpu(format).
// hasArbitraryMips is only meaningful for decoded RGBA8 GC formats; PC formats skip that check.
ConvertedTexture convert_texture(u32 format, uint32_t width, uint32_t height, uint32_t mips, ArrayRef<uint8_t> data);
// Same, producing `targetFormat`: to_wgpu(format), or R8Unorm for GX_TF_I8 (see static_texture_format).
ConvertedTexture convert_texture(u32 format, wgpu::TextureFormat targetFormat, uint32_t width, uint32_t height,
                                 uint32_t mips, ArrayRef<uint8_t> data);
ConvertedTexture convert_texture_palette(u32 textureFormat, uint32_t width, uint32_t height, uint32_t mips,
                                         ArrayRef<uint8_t> textureData, GXTlutFmt tlutFormat, uint16_t tlutEntries,
                                         ArrayRef<uint8_t> tlutData);
ConvertedTexture convert_tlut(u32 format, uint32_t width, ArrayRef<uint8_t> data);
// Source bytes of one tiled GX_TF_I8 level, partial edge tiles included.
size_t i8_tiled_size(uint32_t width, uint32_t height) noexcept;
// Detiles one GX_TF_I8 level of i8_tiled_size bytes into `dst`, rows `rowPitch` bytes apart, as RGBA8 when `rgba`
// is set and one byte per texel (R8) otherwise.
void decode_i8_level(bool rgba, uint32_t width, uint32_t height, const uint8_t* data, uint8_t* dst,
                     size_t rowPitch) noexcept;
GXTexFmt tlut_texture_format(GXTlutFmt format) noexcept;
} // namespace aurora::gfx
