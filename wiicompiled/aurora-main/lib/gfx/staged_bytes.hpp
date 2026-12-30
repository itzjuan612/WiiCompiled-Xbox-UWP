#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace aurora::gfx {
// What a frame has staged for one of the shared buffers, while it can still change. Frame interpolation adds a frame's
// other pictures to it, and blends what is there already.
class StagedBytes {
public:
  // Room for `size` more bytes, from a multiple of `alignment` on and with `spare` bytes left behind them. Returns
  // where it is, or nothing if there isn't as much.
  virtual std::optional<uint32_t> reserve(size_t size, size_t alignment, size_t spare) = 0;
  // Replaces what is at `offset`. Several threads may do so at once, each in its own place.
  virtual void write(size_t offset, const void* data, size_t size) noexcept = 0;

protected:
  ~StagedBytes() = default;
};
} // namespace aurora::gfx
