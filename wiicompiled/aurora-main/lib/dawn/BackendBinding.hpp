#pragma once

#include <cstdint>
#include <memory>
#include <webgpu/webgpu_cpp.h>

struct SDL_Window;

namespace aurora::webgpu::utils {

std::shared_ptr<wgpu::ChainedStruct> SetupWindowAndGetSurfaceDescriptor(SDL_Window* window);

} // namespace aurora::webgpu::utils

namespace aurora::webgpu {

// Metal says when the display has shown an image of the window. They have numbers: that of the last one the window gave
// (0 where nothing is known about it), and whom to tell when one was seen, or 0 if never. That may be on any thread.
// Without somebody to tell nobody asks.
uint32_t last_window_image() noexcept;
using WindowImageCallback = void (*)(uint32_t number, uint64_t seenNanos) noexcept;
void set_window_image_callback(WindowImageCallback callback) noexcept;

} // namespace aurora::webgpu
