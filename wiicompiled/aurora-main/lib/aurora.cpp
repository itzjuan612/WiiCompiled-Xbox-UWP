#include <aurora/aurora.h>
#include <aurora/time.hpp>
#include "audio.hpp"
#include "video.hpp"

#ifdef AURORA_ENABLE_GX
#include "dawn/BackendBinding.hpp"
#include "gfx/resources.hpp"
#include "gfx/presentation.hpp"
#include <dolphin/gx.h>
#include <aurora/texture.hpp>
#include "gfx/frame.hpp"
#include "gfx/capture.hpp"
#include "gfx/depth_peek.hpp"
#include "gfx/recording.hpp"
#include "gfx/render_worker.hpp"
#include "gx/command_processor.hpp"
#include "gx/fifo.hpp"
#include "gx/frame_interpolation.hpp"
#include "gx/gx.hpp"
#include "gx/texture.hpp"
#include "imgui.hpp"
#include "webgpu/gpu.hpp"
#include "webgpu/gpu_prof.hpp"
#include "webgpu/metalfx.hpp"
#include <webgpu/webgpu_cpp.h>
#endif

#ifdef AURORA_ENABLE_RMLUI
#include "rmlui.hpp"
#endif

#include "gamepad.hpp"
#include "internal.hpp"
#include "io.hpp"
#include "thread.hpp"
#include "window.hpp"

#include <SDL3/SDL_filesystem.h>
#include <magic_enum.hpp>

#include "system_info.hpp"
#include "tracy/Tracy.hpp"

namespace aurora {
AuroraConfig g_config;
uint32_t g_sdlCustomEventsStart;
char g_gameName[4];

namespace {
constexpr Module Log{"aurora"};

#ifdef AURORA_ENABLE_GX
// GPU
using webgpu::g_device;
using webgpu::g_queue;
using webgpu::g_surface;

std::atomic<bool> g_metalfxRequested{false};
std::atomic<bool> g_metalfxSupported{false};
std::atomic<AuroraMetalFXStatus> g_metalfxStatus{AURORA_METALFX_DISABLED};

struct MetalFXSlot {
  webgpu::metalfx::Size size{};
  std::unique_ptr<webgpu::metalfx::SpatialScaler> scaler;
  wgpu::BindGroup bindGroup;
};
// As many as the graphics card may have in hand at once.
std::array<MetalFXSlot, 6> g_metalfxSlots;
size_t g_metalfxNextSlot = 0;
webgpu::metalfx::SpatialScaler* g_metalfxPendingOutput = nullptr;
bool g_metalfxFailed = false;

void metalfx_failed(const std::string& reason) {
  Log.warn("MetalFX spatial upscaling disabled: {}; using normal presentation", reason);
  g_metalfxFailed = true;
  g_metalfxStatus.store(AURORA_METALFX_ERROR);
  g_metalfxPendingOutput = nullptr;
  g_metalfxSlots = {};
}

wgpu::BindGroup upscale_presentation(wgpu::CommandEncoder& encoder,
                                     const webgpu::TextureWithSampler& source,
                                     const webgpu::Viewport& viewport, bool enabled) {
  if (!enabled) {
    g_metalfxSlots = {};
    g_metalfxFailed = false;
    g_metalfxStatus.store(AURORA_METALFX_DISABLED);
    return {};
  }
  if (!g_metalfxSupported.load()) {
    g_metalfxStatus.store(AURORA_METALFX_UNSUPPORTED);
    return {};
  }
  if (g_metalfxFailed) return {};
  const webgpu::metalfx::Size size{
      source.size.width, source.size.height,
      static_cast<uint32_t>(viewport.width), static_cast<uint32_t>(viewport.height),
      webgpu::g_graphicsConfig.surfaceConfiguration.format,
  };
  // The existing copy path samples perceptual values from unorm game images.
  // Do not introduce implicit sRGB decoding or downscaling into MetalFX.
  if (!size.inputWidth || !size.inputHeight || size.inputWidth >= size.outputWidth ||
      size.inputHeight >= size.outputHeight ||
      (source.format != wgpu::TextureFormat::RGBA8Unorm && source.format != wgpu::TextureFormat::BGRA8Unorm)) {
    g_metalfxStatus.store(AURORA_METALFX_NOT_UPSCALING);
    return {};
  }
  auto& slot = g_metalfxSlots[g_metalfxNextSlot++ % g_metalfxSlots.size()];
  if (!slot.scaler || !(slot.size == size)) {
    slot = {};
    std::string error;
    slot.scaler = webgpu::metalfx::create(webgpu::g_instance, g_device, size, error);
    if (!slot.scaler) {
      if (error.empty()) g_metalfxStatus.store(AURORA_METALFX_NOT_UPSCALING);
      else metalfx_failed(error);
      return {};
    }
    slot.size = size;
    wgpu::SamplerDescriptor samplerDescriptor{};
    samplerDescriptor.magFilter = wgpu::FilterMode::Linear;
    samplerDescriptor.minFilter = wgpu::FilterMode::Linear;
    webgpu::TextureWithSampler output{};
    output.view = slot.scaler->output_view();
    output.sampler = g_device.CreateSampler(&samplerDescriptor);
    slot.bindGroup = webgpu::create_copy_bind_group(output);
    Log.info("MetalFX spatial slot: {}x{} -> {}x{}", size.inputWidth, size.inputHeight,
             size.outputWidth, size.outputHeight);
  }
  if (!slot.scaler->begin_input()) {
    metalfx_failed(slot.scaler->error());
    return {};
  }
  const wgpu::RenderPassColorAttachment attachment{
      .view = slot.scaler->input_view(),
      .loadOp = wgpu::LoadOp::Clear,
      .storeOp = wgpu::StoreOp::Store,
  };
  const wgpu::RenderPassDescriptor descriptor{
      .label = "MetalFX input copy",
      .colorAttachmentCount = 1,
      .colorAttachments = &attachment,
  };
  auto pass = encoder.BeginRenderPass(&descriptor);
  pass.SetPipeline(webgpu::g_CopyPipeline);
  pass.SetBindGroup(0, webgpu::create_copy_bind_group(source));
  pass.SetViewport(0, 0, static_cast<float>(size.inputWidth), static_cast<float>(size.inputHeight), 0, 1);
  pass.Draw(3);
  pass.End();
  // Submit the sealed scene and input copy before crossing to the native queue.
  // The replacement encoder composites the upscaled image and ImGui normally.
  auto buffer = encoder.Finish();
  g_queue.Submit(1, &buffer);
  encoder = g_device.CreateCommandEncoder();
  if (!slot.scaler->upscale()) {
    metalfx_failed(slot.scaler->error());
    return {};
  }
  g_metalfxPendingOutput = slot.scaler.get();
  g_metalfxStatus.store(AURORA_METALFX_ACTIVE);
  return slot.bindGroup;
}


uint32_t clamp_scissor_coord(double value, uint32_t maximum) noexcept {
  if (!std::isfinite(value)) {
    return 0;
  }

  return static_cast<uint32_t>(std::clamp(value, 0.0, static_cast<double>(maximum)));
}

void set_present_viewport(const wgpu::RenderPassEncoder& pass, const gfx::Viewport& viewport, uint32_t surfaceWidth,
                          uint32_t surfaceHeight) noexcept {
  pass.SetViewport(viewport.left, viewport.top, viewport.width, viewport.height, viewport.znear, viewport.zfar);
  const auto scissorX = clamp_scissor_coord(std::floor(viewport.left), surfaceWidth);
  const auto scissorY = clamp_scissor_coord(std::floor(viewport.top), surfaceHeight);
  const auto scissorRight = clamp_scissor_coord(std::ceil(viewport.left + viewport.width), surfaceWidth);
  const auto scissorBottom = clamp_scissor_coord(std::ceil(viewport.top + viewport.height), surfaceHeight);
  pass.SetScissorRect(scissorX, scissorY, scissorRight - scissorX, scissorBottom - scissorY);
}
#endif

#ifdef AURORA_ENABLE_GX
constexpr std::array PreferredBackendOrder{
#ifdef ENABLE_BACKEND_WEBGPU
    BACKEND_WEBGPU,
#endif
#ifdef DAWN_ENABLE_BACKEND_D3D12
    BACKEND_D3D12,
#endif
#ifdef DAWN_ENABLE_BACKEND_METAL
    BACKEND_METAL,
#endif
#ifdef DAWN_ENABLE_BACKEND_VULKAN
    BACKEND_VULKAN,
#endif
#ifdef DAWN_ENABLE_BACKEND_D3D11
    BACKEND_D3D11,
#endif
// #ifdef DAWN_ENABLE_BACKEND_DESKTOP_GL
//     BACKEND_OPENGL,
// #endif
#ifdef DAWN_ENABLE_BACKEND_OPENGLES
    BACKEND_OPENGLES,
#endif
#ifdef DAWN_ENABLE_BACKEND_NULL
    BACKEND_NULL,
#endif
};
#else
constexpr std::array<AuroraBackend, 0> PreferredBackendOrder{};
#endif

bool g_initialFrame = false;
// Graphics setup can fail before the renderer exists; shutdown must not tear down what never started.
bool g_gxInitialized = false;

constexpr const char* backend_name(AuroraBackend backend) noexcept {
  switch (backend) {
  case BACKEND_AUTO:
    return "Auto";
  case BACKEND_D3D11:
    return "D3D11";
  case BACKEND_D3D12:
    return "D3D12";
  case BACKEND_METAL:
    return "Metal";
  case BACKEND_VULKAN:
    return "Vulkan";
  case BACKEND_OPENGL:
    return "OpenGL";
  case BACKEND_OPENGLES:
    return "OpenGLES";
  case BACKEND_WEBGPU:
    return "WebGPU";
  case BACKEND_NULL:
    return "Null";
  }
  return "Unknown";
}
#ifdef AURORA_ENABLE_GX
texture::ReplacementGroup g_textureReplacements;
#endif

AuroraInfo initialize(int argc, char* argv[], const AuroraConfig& config) noexcept {
  g_config = config;
  Log.info("Aurora initializing");
  log_system_information();

  if (g_config.appName == nullptr) {
    g_config.appName = "Aurora";
  } else {
    g_config.appName = strdup(g_config.appName);
  }

  if (g_config.userPath == nullptr) {
    g_config.userPath = SDL_GetPrefPath(nullptr, g_config.appName);
  } else {
    g_config.userPath = strdup(g_config.userPath);
  }

  if (g_config.cachePath == nullptr) {
    g_config.cachePath = SDL_GetPrefPath(nullptr, g_config.appName);
  } else {
    g_config.cachePath = strdup(g_config.cachePath);
  }

  if (g_config.resourcesPath == nullptr) {
    g_config.resourcesPath = SDL_GetBasePath();
  } else {
    g_config.resourcesPath = strdup(g_config.resourcesPath);
  }

  if (g_config.msaa == 0) {
    g_config.msaa = 1;
  }

  if (g_config.maxTextureAnisotropy == 0) {
    g_config.maxTextureAnisotropy = 16;
  }

  AURORA_ASSERT(window::initialize(), "Error initializing window");

  if (!audio::initialize()) {
    Log.warn("Error initializing audio: {}", SDL_GetError());
  }

  g_sdlCustomEventsStart = SDL_RegisterEvents(2);
  AURORA_ASSERT(g_sdlCustomEventsStart, "Failed to allocate user events: {}", SDL_GetError());
  AURORA_ASSERT(window::initialize_event_watch(), "Error initializing SDL event watch");

#ifdef AURORA_ENABLE_GX
  /* Attempt to create a window using the calling application's desired backend */
  const AuroraBackend requestedBackend = config.desiredBackend;
  AuroraBackend selectedBackend = requestedBackend;
  bool windowCreated = false;
  std::string firstGraphicsError;
  const auto rememberGraphicsError = [&] {
    if (firstGraphicsError.empty() && *SDL_GetError() != '\0') {
      firstGraphicsError = SDL_GetError();
    }
  };

  if (selectedBackend != BACKEND_AUTO) {
    Log.info("Requested graphics backend: {}", backend_name(selectedBackend));
    if (window::create_window(selectedBackend)) {
      if (webgpu::initialize(selectedBackend, config.allowCpuAdapter)) {
        windowCreated = true;
      } else {
        rememberGraphicsError();
        window::destroy_window();
      }
    } else {
      rememberGraphicsError();
    }
    if (!windowCreated) {
      // An unavailable requested backend falls back to the automatic search instead of aborting.
      Log.error("Requested graphics backend {} is unavailable; falling back to automatic selection",
                backend_name(requestedBackend));
    }
  }

  if (!windowCreated) {
    for (const auto backendType : PreferredBackendOrder) {
      selectedBackend = backendType;

      if (!window::create_window(selectedBackend)) {
        rememberGraphicsError();
        continue;
      }

      if (webgpu::initialize(selectedBackend, config.allowCpuAdapter)) {
        windowCreated = true;
        break;
      } else {
        rememberGraphicsError();
        window::destroy_window();
      }
    }
  }

  if (!windowCreated) {
    if (const auto cpuAdapter = webgpu::ignored_cpu_adapter(); !cpuAdapter.empty()) {
      // Only a software renderer (llvmpipe inside a Flatpak without the host's GPU driver) was found.
      firstGraphicsError = fmt::format(
          "No graphics card driver is available; only the software renderer {} was found. Install or update "
          "your GPU driver. When running inside Flatpak, also install the Flatpak GL driver extension that "
          "matches your host driver.",
          cpuAdapter);
    } else if (firstGraphicsError.empty()) {
      firstGraphicsError = "No supported graphics backend is available";
    }
    SDL_SetError("%s", firstGraphicsError.c_str());
    Log.error("Graphics initialization failed: {}", firstGraphicsError);
    return {
        .initializationStatus = AURORA_INITIALIZATION_GRAPHICS_UNAVAILABLE,
        .initializationError = SDL_GetError(),
    };
  }
  if (requestedBackend != BACKEND_AUTO && selectedBackend != requestedBackend) {
    Log.error("Graphics backend fallback in effect: requested {}, running on {}",
              backend_name(requestedBackend), backend_name(selectedBackend));
  }

  // Initialize SDL_Renderer for ImGui when we can't use a Dawn backend
  if (webgpu::g_backendType == wgpu::BackendType::Null) {
    AURORA_ASSERT(window::create_renderer(), "Failed to initialize SDL renderer: {}", SDL_GetError());
  }
#else
  AuroraBackend selectedBackend = BACKEND_NULL;
  AURORA_ASSERT(window::create_window(BACKEND_NULL), "Error creating window: {}", SDL_GetError());
  AURORA_ASSERT(window::create_renderer(), "Failed to initialize SDL renderer: {}", SDL_GetError());
#endif

  if (!g_config.startHidden) {
    window::show_window();
  }
  thread::set_current({
      .name = "Main thread",
      .affinity = thread::Affinity::SharedCache,
  });

#ifdef AURORA_ENABLE_GX
  g_metalfxSupported.store(webgpu::metalfx::supported(g_device, webgpu::g_backendType));
  g_metalfxStatus.store(AURORA_METALFX_DISABLED);
  gfx::initialize();
  gx::fifo::init();
  imgui::create_context();
#endif
  const auto size = window::get_window_size();
  Log.info("Using framebuffer size {}x{} scale {}", size.fb_width, size.fb_height, size.scale);
#ifdef AURORA_ENABLE_GX
  if (g_config.imGuiInitCallback != nullptr) {
    g_config.imGuiInitCallback(&size);
  }

  imgui::initialize();

  if (g_config.allowTextureReplacements) {
    g_textureReplacements =
        texture::load_replacement_directory(io::fs_path_from_string(g_config.userPath) / "texture_replacements");
  }
#endif

#ifdef AURORA_ENABLE_RMLUI
  rmlui::initialize(size);
#endif

#ifdef AURORA_ENABLE_GX
  g_gxInitialized = true;
#endif
  g_initialFrame = true;
  g_config.desiredBackend = selectedBackend;
  return {
      .backend = selectedBackend,
      .userPath = g_config.userPath,
      .cachePath = g_config.cachePath,
      .window = window::get_sdl_window(),
      .windowSize = size,
  };
}

void shutdown() noexcept {
  video::shutdown();
  audio::shutdown();
#ifdef AURORA_ENABLE_GX
  if (g_gxInitialized) {
    g_gxInitialized = false;
    gx::fifo::shutdown();
    gfx::render_worker::synchronize();
#ifdef AURORA_ENABLE_RMLUI
    rmlui::shutdown();
#endif
    g_metalfxSlots = {};
    g_metalfxPendingOutput = nullptr;
    g_metalfxNextSlot = 0;
    g_metalfxFailed = false;
    g_metalfxRequested.store(false);
    g_metalfxSupported.store(false);
    g_metalfxStatus.store(AURORA_METALFX_DISABLED);
    imgui::shutdown();
    gfx::shutdown();
    webgpu::shutdown();
  }
#endif
  gamepad::shutdown();
  window::shutdown();
}

const AuroraEvent* update() noexcept {
  ZoneScoped;

  if (g_initialFrame) {
    g_initialFrame = false;
    gamepad::initialize();
  }
  const auto* events = window::poll_events();
  gamepad::update();
  return events;
}

bool begin_frame_window() noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  {
    if (!window::is_presentable()) {
      webgpu::release_surface();
      return false;
    }

    if (window::is_paused()) {
      return false;
    }

    if (!g_surface) {
      webgpu::refresh_surface(true);

      if (!g_surface) {
        return false;
      }
    }
  }

  imgui::new_frame(window::get_window_size());
#endif
  return true;
}

bool begin_frame_gx() noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  gx::update();
  window::apply_pending_surface_changes();
  if (!gfx::begin_frame()) {
    return false;
  }

  gx::fifo::begin_frame();
  gx::flush_texture_destructions();
#endif
  return true;
}

bool begin_frame() noexcept { return begin_frame_window() && begin_frame_gx(); }

void end_frame_gx(imgui::DrawData imguiDrawData) noexcept {
  ZoneScoped;
#ifdef AURORA_ENABLE_GX
  gx::flush_texture_destructions();
  gx::fifo::drain();
  gx::fifo::end_frame();
  gx::texture::end_frame();
  gfx::finish();

  // A display copy (the XFB) is what reaches the screen; post-copy EFB draws must not leak in.
  webgpu::TextureWithSampler presentSource = webgpu::present_source();
  gfx::TextureHandle displayCopy;
  if (gx::g_gxState.displayCopyProduced && gx::g_gxState.displayCopyTexture) {
    displayCopy = gx::g_gxState.displayCopyTexture;
    presentSource.texture = displayCopy->texture;
    presentSource.view = displayCopy->sampleTextureView;
    presentSource.size = displayCopy->size;
    presentSource.format = displayCopy->format;
  }
  gx::g_gxState.displayCopyProduced = false;
  const auto surfaceWidth = webgpu::g_graphicsConfig.surfaceConfiguration.width;
  const auto surfaceHeight = webgpu::g_graphicsConfig.surfaceConfiguration.height;
  float presentAspect = 0.f;
  const auto viewport =
      window::get_present_aspect_ratio(presentAspect)
          ? webgpu::calculate_present_viewport_for_aspect(surfaceWidth, surfaceHeight, presentAspect)
          : webgpu::calculate_present_viewport(surfaceWidth, surfaceHeight, presentSource.size.width,
                                               presentSource.size.height);

  wgpu::BindGroup rmlBindGroup;
  bool rmlOverlay = false;
#if AURORA_ENABLE_RMLUI
  if (rmlui::is_initialized()) {
    auto rmlFrame = rmlui::record_frame(viewport);
    rmlBindGroup = std::move(rmlFrame.bindGroup);
    rmlOverlay = rmlFrame.overlay;
  }
#endif

  const auto schedule = gfx::presentation::present_schedule();
  const bool black = video::is_black();
  const float brightness = video::brightness();
  const bool metalfxEnabled = g_metalfxRequested.load();
  const auto captureRequest = gfx::capture::take_request();
  gfx::end_frame([black, brightness, metalfxEnabled, rmlBindGroup = std::move(rmlBindGroup), rmlOverlay, viewport, presentSource,
                  displayCopy = std::move(displayCopy), schedule, captureRequest,
                  imguiDrawData = std::move(imguiDrawData)](
                     wgpu::CommandEncoder& encoder, std::vector<gfx::AfterSubmitCallback> afterSubmitCallbacks,
                     const gfx::InterpolationReplay& replay) {
    const auto presentMode = webgpu::g_graphicsConfig.surfaceConfiguration.presentMode;
    const bool blockingPresent = presentMode == wgpu::PresentMode::Fifo || presentMode == wgpu::PresentMode::FifoRelaxed;
    // A window has few images. With Metal and Vulkan it may take until the display shows another one before the next is
    // free, without V-Sync as well. Direct3D 12 only waits for the graphics card then.
    const bool imageMayBeAwaited = webgpu::g_backendType != wgpu::BackendType::D3D12;
    // A Mac's window gives an image back while it is still on the screen, and the graphics card has to wait for that.
    // It is often busy with nothing else.
    const bool cardWaitsForWindow = webgpu::g_backendType == wgpu::BackendType::Metal;
    // A headless window never reaches the screen: render and submit as usual, but skip the acquire, blit and present.
    const bool headless = window::is_headless();
    // When the last present called Present, 0 if it did not.
    uint64_t lastPresentCallNanos = 0;
    if (captureRequest) {
      gfx::capture::encode(encoder, *captureRequest, presentSource, viewport, black);
    }
    // Only once: later it would take what the next frame has encoded for submitted as well.
    bool afterSubmitDone = false;
    const auto after_submit = [&] {
      if (std::exchange(afterSubmitDone, true)) {
        return;
      }
      for (auto& callback : afterSubmitCallbacks) {
        if (callback) {
          callback();
        }
      }
      gfx::capture::after_submit();
      gfx::depth_peek::after_submit();
    };
    // Set for the last picture of a frame: how long after it the next one comes. Meanwhile that frame can be encoded.
    uint64_t pictureInterval = 0;
    // Frame interpolation: the planned picture being presented, when the last one was handed over and how long this
    // thread waited before, and since when the frame's first one is being prepared (0 once it is).
    const gfx::BlendedPicture* planned = nullptr;
    static uint64_t s_lastPictureNanos = 0;
    static uint64_t s_restNanos = 0;
    uint64_t preparedSince = 0;
    // `presentAt` is when the image should reach the surface (0: immediately). All GPU work,
    // including the surface acquire and blit, is submitted first and only the Present call waits, so
    // that work's variable cost cannot push the present late. Holding the acquired texture across the
    // wait is safe: every surface reconfiguration path synchronizes with this worker first.
    const auto present = [&](wgpu::CommandEncoder& encoder, bool finalPresent, bool show, uint64_t presentAt,
                             bool reportNativeReady, uint64_t contentNanos) {
      lastPresentCallNanos = 0;
      show = show && !headless;
      gfx::presentation::PictureSubmission submission;
      const bool sceneFirst = show && (blockingPresent || (planned != nullptr && imageMayBeAwaited));
      uint32_t sceneNumber = 0;
      if (planned != nullptr) {
        // To hand a picture over takes a moment as well, so that less than this is no rest.
        constexpr uint64_t LeastRest = 500'000;
        submission = {.overdueNanos = planned->overdueNanos,
                      .lostNanos = planned->lostNanos,
                      .first = preparedSince != 0,
                      .threadBusy = std::exchange(s_restNanos, 0) < LeastRest,
                      .cardBusy = !cardWaitsForWindow && gfx::presentation::is_graphics_card_busy()};
      }
      if (sceneFirst) {
        // The graphics card can go ahead with the scene while the window's next image is still on the screen.
        const wgpu::CommandBufferDescriptor sceneDescriptor{.label = "Scene command buffer"};
        const auto sceneCommands = encoder.Finish(&sceneDescriptor);
        g_queue.Submit(1, &sceneCommands);
        if (planned != nullptr) {
          submission.submitNanos = gfx::presentation::now_nanos();
          sceneNumber = gfx::presentation::note_scene_submitted();
          g_queue.OnSubmittedWorkDone(wgpu::CallbackMode::AllowSpontaneous,
                                      [sceneNumber](wgpu::QueueWorkDoneStatus, wgpu::StringView) {
                                        gfx::presentation::note_scene_done(sceneNumber);
                                      });
        }

        const wgpu::CommandEncoderDescriptor presentDescriptor{.label = "Present encoder"};
        encoder = g_device.CreateCommandEncoder(&presentDescriptor);
      }

      wgpu::Texture currentTexture;
      wgpu::TextureView currentView;
      uint32_t windowImage = 0;
      auto surfaceStatus = wgpu::SurfaceGetCurrentTextureStatus::Error;
      uint64_t surfaceWaitNanos = 0;
      uint64_t acquireNanos = 0;
      uint64_t acquireStartNanos = 0;
      if (show) {
        window::SurfaceLock surfaceLock;

        if (window::is_presentable() && g_surface) {
          ZoneScopedN("Acquire texture");
          wgpu::SurfaceTexture surfaceTexture;
          const uint64_t acquireStart = gfx::presentation::now_nanos();
          g_surface.GetCurrentTexture(&surfaceTexture);
          surfaceWaitNanos = gfx::presentation::now_nanos() - acquireStart;
          acquireNanos = surfaceWaitNanos;
          acquireStartNanos = acquireStart;
          surfaceStatus = surfaceTexture.status;

          // A suboptimal texture can still be presented; the swapchain is rebuilt afterwards.
          if (surfaceStatus == wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal ||
              surfaceStatus == wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal) {
            currentTexture = std::move(surfaceTexture.texture);
            currentView = currentTexture.CreateView();
            windowImage = webgpu::last_window_image();
          }
          if (surfaceStatus == wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal) {
            Log.info("Surface texture is SuccessSuboptimal, reconfiguring swapchain");
            window::push_custom_event(window::CustomEvent::RefreshSurface);
          }
        }
      }

      if (planned != nullptr && sceneFirst) {
        constexpr uint64_t LongWait = 500'000;
        submission.awaitedImage = acquireNanos > LongWait && gfx::presentation::is_scene_done(sceneNumber);
      }

      const bool canPresent = currentTexture && currentView;

      if (canPresent) {
        wgpu::BindGroup presentBindGroup;

        if (rmlBindGroup && !rmlOverlay) {
          presentBindGroup = rmlBindGroup;
        } else {
          presentBindGroup = upscale_presentation(encoder, presentSource, viewport, metalfxEnabled);
          if (!presentBindGroup) {
            const auto& resampledSource = webgpu::resample_present_source(encoder, viewport, presentSource);
            presentBindGroup = webgpu::create_copy_bind_group(resampledSource);
          }
        }

        {
          const std::array attachments{
              wgpu::RenderPassColorAttachment{
                  .view = currentView,
                  .loadOp = wgpu::LoadOp::Clear,
                  .storeOp = wgpu::StoreOp::Store,
              },
          };

          const wgpu::RenderPassDescriptor renderPassDescriptor{
              .label = "EFB copy render pass",
              .colorAttachmentCount = attachments.size(),
              .colorAttachments = attachments.data(),
              .timestampWrites = webgpu::gpu_prof::pass_writes("Present blit"),
          };

          const auto pass = encoder.BeginRenderPass(&renderPassDescriptor);
          // Copy EFB -> XFB (swapchain)
          if (brightness < 1.0f) {
            pass.SetPipeline(webgpu::g_CopyDimmedPipeline);
            const wgpu::Color blend{brightness, brightness, brightness, 1.0};
            pass.SetBlendConstant(&blend);
          } else {
            pass.SetPipeline(webgpu::g_CopyPipeline);
          }

          pass.SetBindGroup(0, presentBindGroup, 0, nullptr);
          set_present_viewport(pass, viewport, webgpu::g_graphicsConfig.surfaceConfiguration.width,
                               webgpu::g_graphicsConfig.surfaceConfiguration.height);

          if (!black) {
            pass.Draw(3);
          }

          if (rmlBindGroup && rmlOverlay) {
            pass.SetPipeline(webgpu::g_CopyPremultipliedAlphaPipeline);
            pass.SetBindGroup(0, rmlBindGroup, 0, nullptr);
            pass.Draw(3);
          }

          pass.End();
        }

        if (imguiDrawData) {
          const std::array attachments{
              wgpu::RenderPassColorAttachment{
                  .view = currentView,
                  .loadOp = wgpu::LoadOp::Load,
                  .storeOp = wgpu::StoreOp::Store,
              },
          };

          const wgpu::RenderPassDescriptor renderPassDescriptor{
              .label = "ImGui render pass",
              .colorAttachmentCount = attachments.size(),
              .colorAttachments = attachments.data(),
              .timestampWrites = webgpu::gpu_prof::pass_writes("ImGui"),
          };

          const auto pass = encoder.BeginRenderPass(&renderPassDescriptor);
          pass.SetViewport(0.f, 0.f, static_cast<float>(webgpu::g_graphicsConfig.surfaceConfiguration.width),
                           static_cast<float>(webgpu::g_graphicsConfig.surfaceConfiguration.height), 0.f, 1.f);
          imgui::render(pass, imguiDrawData);
          pass.End();
        }
      } else if (show) {
        Log.info("Skipping present; window not presentable");
      }

      if (finalPresent) {
        webgpu::gpu_prof::frame_end(encoder);
      }
      const wgpu::CommandBufferDescriptor cmdBufDescriptor{.label = "Redraw command buffer"};
      const auto buffer = encoder.Finish(&cmdBufDescriptor);
      {
        ZoneScopedN("Queue Submit");
        g_queue.Submit(1, &buffer);
      }
      uint32_t pictureNumber = 0;
      if (planned != nullptr) {
        (sceneFirst ? submission.restNanos : submission.submitNanos) = gfx::presentation::now_nanos();
        if (submission.first) {
          // Without the wait for the window's image, if that came before.
          const uint64_t taken = submission.submitNanos - preparedSince;
          gfx::presentation::report_preparation(taken - std::min(taken, sceneFirst ? 0 : acquireNanos));
          preparedSince = 0;
        }
        pictureNumber = gfx::presentation::note_picture_submitted(submission);
        g_queue.OnSubmittedWorkDone(wgpu::CallbackMode::AllowSpontaneous,
                                    [pictureNumber](wgpu::QueueWorkDoneStatus, wgpu::StringView) {
                                      gfx::presentation::note_picture_done(pictureNumber);
                                    });
      }

      if (g_metalfxPendingOutput) {
        if (!g_metalfxPendingOutput->end_output()) metalfx_failed(g_metalfxPendingOutput->error());
        g_metalfxPendingOutput = nullptr;
      }
      if (finalPresent) {
        webgpu::gpu_prof::after_submit();
      }
      if (canPresent && g_surface) {
        ZoneScopedN("Present");
        const uint64_t readyNanos = gfx::presentation::now_nanos();
        if (reportNativeReady) {
          gfx::presentation::report_native_ready(schedule, readyNanos);
        }
        if (pictureInterval != 0 && presentAt != 0) {
          // The first picture of the next frame needs that frame encoded, in no more time than there is between any
          // two. This thread has nothing else to do until it hands over this picture, so it starts on that now. What it
          // has begun it has to finish, though, and it must be back in time.
          constexpr uint64_t LeastReserve = 1'000'000;
          const uint64_t reserve = std::max(pictureInterval / 3, LeastReserve);
          after_submit();
          const uint64_t deadline = presentAt - reserve;
          // Asks for the graphics card's progress now and then, to know how long it takes for a picture.
          constexpr uint64_t Look = 250'000;
          while (gfx::presentation::now_nanos() + Look < deadline &&
                 !gfx::presentation::is_picture_done(pictureNumber)) {
            const uint64_t until = gfx::presentation::now_nanos() + Look;
            gfx::render_worker::run_ahead(std::chrono::steady_clock::time_point{std::chrono::nanoseconds{until}});
            gfx::presentation::wait_until(until);
          }
          gfx::render_worker::run_ahead(std::chrono::steady_clock::time_point{std::chrono::nanoseconds{deadline}});
        }
        const uint64_t restSince = gfx::presentation::now_nanos();
        if (planned != nullptr) {
          gfx::presentation::wait_for_picture(pictureNumber, presentAt);
        } else {
          gfx::presentation::wait_until(presentAt);
        }
        const uint64_t wakeNanos = gfx::presentation::now_nanos();
        wgpu::ConvertibleStatus status = wgpu::Status::Error;
        uint64_t presentCallNanos = 0;
        {
          window::SurfaceLock surfaceLock;

          // Another thread may have released the surface since it was checked above.
          if (window::is_presentable() && g_surface) {
            if (planned != nullptr && windowImage != 0) {
              gfx::presentation::note_image(windowImage, planned->showNanos);
            }
            presentCallNanos = gfx::presentation::now_nanos();
            status = g_surface.Present();
            surfaceWaitNanos += gfx::presentation::now_nanos() - presentCallNanos;
          }
        }
        if (blockingPresent) {
          gfx::presentation::report_display_present_wait(surfaceWaitNanos);
        }
        if (planned != nullptr) {
          gfx::presentation::report_picture_wait(surfaceWaitNanos, planned->latestNanos);
          s_restNanos = wakeNanos - restSince + surfaceWaitNanos;
        }

        if (status) {
          gfx::after_present();
          gfx::presentation::record_present(false, !finalPresent, surfaceWaitNanos, presentAt,
                                            planned != nullptr ? planned->latestNanos : presentAt, readyNanos,
                                            wakeNanos, presentCallNanos, acquireNanos, acquireStartNanos, contentNanos);
          lastPresentCallNanos = presentCallNanos;
        } else {
          Log.warn("Surface present failed");
          webgpu::release_surface();
        }
      } else if (show && g_surface) {
        switch (surfaceStatus) {
        case wgpu::SurfaceGetCurrentTextureStatus::Timeout:
          Log.warn("Surface texture acquisition timed out");
          break;
        case wgpu::SurfaceGetCurrentTextureStatus::Outdated:
          Log.info("Surface texture is {}, reconfiguring swapchain", magic_enum::enum_name(surfaceStatus));
          window::push_custom_event(window::CustomEvent::RefreshSurface);
          break;
        case wgpu::SurfaceGetCurrentTextureStatus::Lost:
          Log.warn("Surface texture is {}, releasing surface", magic_enum::enum_name(surfaceStatus));
          webgpu::release_surface();
          break;
        case wgpu::SurfaceGetCurrentTextureStatus::Error:
          Log.warn("Surface texture is {}, dropping surface", magic_enum::enum_name(surfaceStatus));
          // Other threads read and reconfigure the surface under the surface lock.
          webgpu::drop_surface();
          break;
        default:
          if (!window::is_presentable()) {
            webgpu::release_surface();
          } else {
            Log.error("Failed to get surface texture: {}", magic_enum::enum_name(surfaceStatus));
          }

          break;
        }
      }
    };

    // Frame interpolation: the frame is shown several times, or once, or not at all, as gfx/picture_clock.hpp planned
    // it.
    if (replay.planned) {
      preparedSince = std::max(replay.completeNanos, s_lastPictureNanos);
      // Whether a picture can still be shown when it should. If nothing was for a while, the frame's own is better than
      // nothing: that one is drawn in any case. Another would only cost the time that is missing.
      const auto in_time = [&](const gfx::BlendedPicture& picture, uint64_t spacing) {
        const uint64_t now = gfx::presentation::now_nanos();
        return now <= picture.latestNanos + spacing / 4 ||
               (&picture == &replay.pictures.back() && now > s_lastPictureNanos + 2 * spacing);
      };
      const auto show = [&](wgpu::CommandEncoder& pictureEncoder, const gfx::BlendedPicture& picture, bool last,
                            bool shown) {
        planned = shown ? &picture : nullptr;
        present(pictureEncoder, last, shown, picture.presentNanos, false, picture.showNanos);
        planned = nullptr;
        s_lastPictureNanos = lastPresentCallNanos != 0 ? lastPresentCallNanos : s_lastPictureNanos;
      };
      const auto& pictures = replay.pictures;
      const auto spacing_after = [&](size_t index) {
        return index + 1 < pictures.size() ? pictures[index + 1].showNanos - pictures[index].showNanos
               : index != 0                ? pictures[index].showNanos - pictures[index - 1].showNanos
                                           : schedule.intervalNanos;
      };
      for (size_t i = 0; i + 1 < pictures.size(); ++i) {
        if (gfx::presentation::take_display_full()) {
          // Each would wait for the one before it to be shown, and be late itself. Without this one there is room. Now
          // and then that is because the display is not quite as fast as it says. If it is often, there is too much
          // work.
          gfx::presentation::record_skipped_slot(true);
          gfx::presentation::report_skipped_picture();
          continue;
        }
        if (!in_time(pictures[i], spacing_after(i))) {
          gfx::presentation::record_skipped_slot(false);
          gfx::presentation::report_skipped_picture();
          continue;
        }
        const wgpu::CommandEncoderDescriptor pictureDescriptor{.label = "Blended picture encoder"};
        auto pictureEncoder = g_device.CreateCommandEncoder(&pictureDescriptor);
        replay.encode(pictureEncoder, static_cast<uint32_t>(i));
        show(pictureEncoder, pictures[i], false, true);
      }
      if (pictures.empty()) {
        // The display shows nothing between this frame and the next one. What the frame leaves behind is needed.
        present(encoder, true, false, 0, false, 0);
      } else {
        const size_t last = pictures.size() - 1;
        const bool shown = in_time(pictures[last], spacing_after(last));
        if (!shown) {
          gfx::presentation::record_skipped_slot(false);
          gfx::presentation::report_skipped_picture();
        }
        pictureInterval = spacing_after(last);
        show(encoder, pictures[last], true, shown);
      }
    } else {
      gfx::presentation::report_plain_frame();
      // The native frame holds a steady phase on the retrace grid.
      const bool steady = schedule.intervalNanos != 0;
      const uint64_t deadline = steady ? gfx::presentation::native_present_deadline(schedule) : 0;
      const bool admitted = !blockingPresent || gfx::presentation::admit_display_present(
                                                    std::max(deadline, gfx::presentation::now_nanos()));
      present(encoder, true, admitted, deadline, steady, deadline);
    }

    after_submit();

    TracyPlotConfig("aurora: lastVertSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastUniformSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastIndexSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastStorageSize", tracy::PlotFormatType::Memory, false, true, 0);
    TracyPlotConfig("aurora: lastTextureUploadSize", tracy::PlotFormatType::Memory, false, true, 0);

    const auto& stats = gfx::detail::resources().stats;
    TracyPlot("aurora: queuedPipelines", static_cast<int64_t>(stats.queuedPipelines));
    TracyPlot("aurora: createdPipelines", static_cast<int64_t>(stats.createdPipelines));
    TracyPlot("aurora: drawCallCount", static_cast<int64_t>(stats.drawCallCount));
    TracyPlot("aurora: mergedDrawCallCount", static_cast<int64_t>(stats.mergedDrawCallCount));
    TracyPlot("aurora: lastVertSize", static_cast<int64_t>(stats.lastVertSize));
    TracyPlot("aurora: lastUniformSize", static_cast<int64_t>(stats.lastUniformSize));
    TracyPlot("aurora: lastIndexSize", static_cast<int64_t>(stats.lastIndexSize));
    TracyPlot("aurora: lastStorageSize", static_cast<int64_t>(stats.lastStorageSize));
    TracyPlot("aurora: lastTextureUploadSize", static_cast<int64_t>(stats.lastTextureUploadSize));
  });

#endif
}

void end_frame() noexcept {
#ifdef AURORA_ENABLE_GX
  end_frame_gx(imgui::freeze());
#endif
}
} // namespace
} // namespace aurora

struct AuroraImguiFrame {
  aurora::imgui::DrawData drawData;
};

// C API bindings
AuroraInfo aurora_initialize(int argc, char* argv[], const AuroraConfig* config) {
  return aurora::initialize(argc, argv, *config);
}

void aurora_shutdown() { aurora::shutdown(); }

const AuroraEvent* aurora_update() { return aurora::update(); }

bool aurora_begin_frame() { return aurora::begin_frame(); }

void aurora_end_frame() { aurora::end_frame(); }

bool aurora_begin_frame_window() { return aurora::begin_frame_window(); }

bool aurora_begin_frame_gx() { return aurora::begin_frame_gx(); }

AuroraImguiFrame* aurora_end_frame_window() {
#ifdef AURORA_ENABLE_GX
  auto drawData = aurora::imgui::freeze();
  return drawData ? new AuroraImguiFrame{std::move(drawData)} : nullptr;
#else
  return nullptr;
#endif
}

void aurora_release_imgui_frame(AuroraImguiFrame* frame) { delete frame; }

void aurora_end_frame_gx(AuroraImguiFrame* frame) {
  std::unique_ptr<AuroraImguiFrame> owned{frame};
  aurora::end_frame_gx(owned ? std::move(owned->drawData) : aurora::imgui::DrawData{});
}

SDL_Window* aurora_get_window() { return aurora::window::get_sdl_window(); }

AuroraWindowSize aurora_get_window_size() {
  return aurora::window::get_sdl_window() != nullptr ? aurora::window::get_window_size() : AuroraWindowSize{};
}

AuroraBackend aurora_get_backend() { return aurora::g_config.desiredBackend; }

const AuroraBackend* aurora_get_available_backends(size_t* count) {
  if (count != nullptr) {
    *count = aurora::PreferredBackendOrder.size();
  }

  return aurora::PreferredBackendOrder.data();
}

void aurora_set_frame_buffers(uint64_t vertex, uint64_t uniform, uint64_t index, uint64_t storage,
                              uint32_t stagingBuffers) {
  aurora::gfx::set_frame_buffers(vertex, uniform, index, storage, stagingBuffers);
}
void aurora_set_log_level(AuroraLogLevel level) { aurora::g_config.logLevel = level; }

void aurora_set_pause_on_focus_lost(bool value) { aurora::g_config.pauseOnFocusLost = value; }

void aurora_set_display_mode(AuroraDisplayMode mode) { aurora::window::set_display_mode(mode); }

AuroraDisplayMode aurora_get_display_mode() { return aurora::window::get_display_mode(); }

double aurora_get_display_refresh_rate() {
  const uint64_t period = aurora::window::refresh_period_nanos();
  return period != 0 ? 1e9 / static_cast<double>(period) : 0.0;
}

void aurora_set_metalfx_spatial(bool enabled) {
#ifdef AURORA_ENABLE_GX
  aurora::g_metalfxRequested.store(enabled);
#endif
}
bool aurora_get_metalfx_spatial() {
#ifdef AURORA_ENABLE_GX
  return aurora::g_metalfxRequested.load();
#else
  return false;
#endif
}
bool aurora_is_metalfx_spatial_supported() {
#ifdef AURORA_ENABLE_GX
  return aurora::g_metalfxSupported.load();
#else
  return false;
#endif
}
AuroraMetalFXStatus aurora_get_metalfx_status() {
#ifdef AURORA_ENABLE_GX
  return aurora::g_metalfxStatus.load();
#else
  return AURORA_METALFX_UNSUPPORTED;
#endif
}

void aurora_set_background_input(bool value) {
  aurora::g_config.allowJoystickBackgroundEvents = value;
  aurora::window::set_background_input(value);
}

void aurora_set_resampler(AuroraSampler sampler) {
#ifdef AURORA_ENABLE_GX
  aurora::webgpu::set_resampler(sampler);
#else
  (void)sampler;
#endif
}

void aurora_set_timescale(float scale) { aurora::time::set_scale(scale); }

float aurora_get_timescale() { return aurora::time::scale(); }
