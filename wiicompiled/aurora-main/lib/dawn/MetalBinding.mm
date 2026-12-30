#include "BackendBinding.hpp"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <SDL3/SDL_metal.h>
#include <SDL3/SDL_properties.h>
#import <objc/runtime.h>

#include <atomic>
#include <chrono>
#include <time.h>

namespace aurora::webgpu {
namespace {
std::atomic<WindowImageCallback> g_imageCallback = nullptr;
uint32_t g_images = 0;
std::atomic_uint32_t g_lastImage = 0;

using NextDrawable = id<CAMetalDrawable> (*)(id, SEL);
NextDrawable g_nextDrawable = nullptr;

id<CAMetalDrawable> next_drawable(id self, SEL command) {
  id<CAMetalDrawable> drawable = g_nextDrawable(self, command);
  const auto callback = g_imageCallback.load(std::memory_order_acquire);
  if (drawable == nil || callback == nullptr) {
    g_lastImage.store(0, std::memory_order_relaxed);
    return drawable;
  }
  const uint32_t number = ++g_images;
  g_lastImage.store(number, std::memory_order_relaxed);
  [drawable addPresentedHandler:^(id<MTLDrawable> seen) {
    // In seconds, on the clock that stands still while the Mac sleeps. 0 if the display never showed it.
    const double at = seen.presentedTime;
    if (at <= 0.0) {
      callback(number, 0);
      return;
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto ago = static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) - static_cast<int64_t>(at * 1e9);
    callback(number, static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count() - ago));
  }];
  return drawable;
}

// Gives the window's layer a class of its own, which only adds that, and only while somebody wants to know.
void watch_images(CAMetalLayer* layer) {
  static const Class watched = [] {
    const Class plain = NSClassFromString(@"CAMetalLayer");
    const Class made = objc_allocateClassPair(plain, "AuroraMetalLayer", 0);
    if (made != Nil) {
      g_nextDrawable = reinterpret_cast<NextDrawable>(class_getMethodImplementation(plain, @selector(nextDrawable)));
      class_addMethod(made, @selector(nextDrawable), reinterpret_cast<IMP>(next_drawable), "@@:");
      objc_registerClassPair(made);
    }
    return made;
  }();
  if (watched != Nil && object_getClass(layer) == class_getSuperclass(watched)) {
    object_setClass(layer, watched);
  }
}
} // namespace

uint32_t last_window_image() noexcept { return g_lastImage.load(std::memory_order_relaxed); }

void set_window_image_callback(WindowImageCallback callback) noexcept {
  g_imageCallback.store(callback, std::memory_order_release);
}
} // namespace aurora::webgpu

namespace aurora::webgpu::utils {
namespace {
constexpr const char* MetalViewProperty = "aurora.metal_view";

void SDLCALL destroy_metal_view(void*, void* value) {
  if (value != nullptr) {
    SDL_Metal_DestroyView(static_cast<SDL_MetalView>(value));
  }
}
} // namespace

std::shared_ptr<wgpu::ChainedStruct> SetupWindowAndGetSurfaceDescriptorCocoa(SDL_Window* window) {
  const auto properties = SDL_GetWindowProperties(window);
  auto view = static_cast<SDL_MetalView>(SDL_GetPointerProperty(properties, MetalViewProperty, nullptr));
  if (view == nullptr) {
    view = SDL_Metal_CreateView(window);
    if (view == nullptr ||
        !SDL_SetPointerPropertyWithCleanup(properties, MetalViewProperty, view, destroy_metal_view, nullptr)) {
      if (view != nullptr) {
        SDL_Metal_DestroyView(view);
      }
      return nullptr;
    }
  }
  std::shared_ptr<wgpu::SurfaceSourceMetalLayer> desc = std::make_shared<wgpu::SurfaceSourceMetalLayer>();
  desc->layer = SDL_Metal_GetLayer(view);
  if (desc->layer == nullptr) {
    return nullptr;
  }
  watch_images((__bridge CAMetalLayer*)desc->layer);
  return std::move(desc);
}
} // namespace aurora::webgpu::utils
