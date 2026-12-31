#pragma once

#include <cstdint>

namespace PowBlock {
inline constexpr int32_t kNoPow = 0x7FFF;
// Race frames until the last shock of the POW Block in use (0: this frame, negative: it has been); kNoPow without one or when
// `racer` is not one of its targets.
int32_t FramesUntilSmash(uint32_t racer);
} // namespace PowBlock
