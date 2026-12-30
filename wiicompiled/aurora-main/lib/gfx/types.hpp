#pragma once

#include "hash.hpp"
#include "../internal.hpp"
#include "../webgpu/gpu.hpp"

#include <aurora/gfx.h>
#include <aurora/gfx.hpp>
#include <aurora/math.hpp>
#include <dolphin/gx/GXEnum.h>
#include <webgpu/webgpu_cpp.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace aurora::gfx {
using BindGroupRef = HashType;
using PipelineRef = HashType;
using SamplerRef = HashType;
using ShaderRef = HashType;

struct ClipRect {
  int32_t x;
  int32_t y;
  int32_t width;
  int32_t height;

  bool operator==(const ClipRect& rhs) const { return memcmp(this, &rhs, sizeof(*this)) == 0; }
  bool operator!=(const ClipRect& rhs) const { return !(*this == rhs); }
};

using webgpu::Viewport;

struct TextureRef;
using TextureHandle = std::shared_ptr<TextureRef>;
using AfterSubmitCallback = std::function<void()>;
// A picture that blends a frame with the one before.
struct BlendedPicture {
  // When the display shows it, and when it has to be handed over for that: from `presentNanos` until `latestNanos`.
  uint64_t showNanos = 0;
  uint64_t presentNanos = 0;
  uint64_t latestNanos = 0;
  // Not done by the first of these, it is late enough to ask whether there is too much work. By the second it is so
  // late that nothing else can be the reason.
  uint64_t overdueNanos = 0;
  uint64_t lostNanos = 0;
  float weight = 1.f;
};
// What is shown of a frame, and the frame itself.
struct InterpolationReplay {
  // Whether frame interpolation decides what is shown and when. If there are no pictures then, nothing is.
  bool planned = false;
  // In order. The last one is the frame's own encoder.
  std::span<const BlendedPicture> pictures;
  // Encodes the frame once more, as picture `index`.
  std::function<void(wgpu::CommandEncoder& cmd, uint32_t index)> encode;
  // When the guest completed the frame.
  uint64_t completeNanos = 0;
};
using EndFrameCallback =
    std::function<void(wgpu::CommandEncoder&, std::vector<AfterSubmitCallback>, const InterpolationReplay&)>;
} // namespace aurora::gfx
