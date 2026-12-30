#include <gtest/gtest.h>

#include "internal.hpp"
#include "webgpu/gpu.hpp"
#include "window.hpp"

#include <SDL3/SDL_error.h>

#include <cstdlib>
#include <string>

namespace {
using namespace aurora;

TEST(VulkanSurface, ReconfigureKeepsSurface) {
  const std::string cachePath = testing::TempDir();
  g_config = {
      .appName = "vulkan_surface_test",
      .cachePath = cachePath.c_str(),
      .msaa = 1,
      .maxTextureAnisotropy = 16,
      .startHidden = true,
  };
  if (!window::initialize() || !window::create_window(BACKEND_VULKAN) || !webgpu::initialize(BACKEND_VULKAN, true)) {
    // CI sets this so a missing driver or display cannot hide the test.
    ASSERT_EQ(std::getenv("AURORA_TEST_REQUIRE_VULKAN"), nullptr) << SDL_GetError();
    GTEST_SKIP() << "No Vulkan device or display";
  }

  // A window takes one live Vulkan surface, so rebuilding the swapchain must not make another.
  // Losing the device on the way aborts the test.
  wgpu::Surface surface = webgpu::g_surface;
  const auto size = window::get_window_size();
  webgpu::resize_swapchain(size.fb_width, size.fb_height, size.native_fb_width, size.native_fb_height, true);
  EXPECT_EQ(webgpu::g_surface.Get(), surface.Get());
  EXPECT_TRUE(webgpu::refresh_surface(false));
  EXPECT_EQ(webgpu::g_surface.Get(), surface.Get());

  surface = {};
  webgpu::shutdown();
  window::shutdown();
}
} // namespace
