#pragma once

#include "blended_fields.hpp"
#include "gx.hpp"

namespace aurora::gx {
ShaderInfo build_shader_info(const ShaderConfig& config) noexcept;
gfx::Range build_uniform(const ShaderInfo& info) noexcept;
// Builds the block in `scratch` and stages a copy, for callers that read it back: the frame's
// staging memory is write-combined and very slow to read. `fields` receives what of it can be blended.
gfx::Range build_uniform(const ShaderInfo& info, const ShaderConfig& config, ByteBuffer& scratch,
                         BlendedFields& fields) noexcept;
u8 color_channel(GXChannelID id) noexcept;
}; // namespace aurora::gx
