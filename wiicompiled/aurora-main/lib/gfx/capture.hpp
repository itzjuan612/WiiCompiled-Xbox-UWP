#pragma once

#include <aurora/gfx.h>

#include <cstdint>
#include <optional>

#include "../webgpu/gpu.hpp"

// mkw100: copies the finished picture of chosen frames, without the overlay, to memory for a race recording
// (aurora_begin_capture in aurora/gfx.h).
namespace aurora::gfx::capture {
struct Request {
  AuroraCaptureCallback callback = nullptr;
  void* user = nullptr;
  uint64_t stamp = 0;
  uint32_t series = 0;
  uint32_t maxWidth = 0;
  uint32_t maxHeight = 0;
};

// The request for the frame that is ending, if there is one.
std::optional<Request> take_request() noexcept;

// Both on the render worker: the copy goes at the end of the frame's commands, and reading it back starts once they
// are submitted.
void encode(const wgpu::CommandEncoder& encoder, const Request& request, const webgpu::TextureWithSampler& source,
            const webgpu::Viewport& viewport, bool black);
void after_submit();

void shutdown() noexcept;
} // namespace aurora::gfx::capture
