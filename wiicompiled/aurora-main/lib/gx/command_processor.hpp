#pragma once

#include "../internal.hpp"

#include <cstdint>
#include <span>

namespace aurora::gx::fifo {

struct ProcessResult {
  uint32_t bytesProcessed;
  bool drawDone;
  bool drawSync = false;
  uint16_t token = 0;
};

// Process GX FIFO commands until the next draw done event or end of buffer
ProcessResult process(const uint8_t* data, uint32_t size) noexcept;
std::span<const uint16_t> static_indices() noexcept;
void clear_draw_cache() noexcept;
void clear_staged_arrays() noexcept;

} // namespace aurora::gx::fifo
