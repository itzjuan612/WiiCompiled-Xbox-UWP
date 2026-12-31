#include "capture.hpp"

#include "render_worker.hpp"
#include "../internal.hpp"
#include "../webgpu/gpu_prof.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <magic_enum.hpp>
#include <tracy/Tracy.hpp>

namespace aurora::gfx::capture {
namespace {
using namespace std::string_view_literals;
using webgpu::g_device;
using webgpu::g_instance;

constexpr Module Log{"aurora::gfx::capture"};

// A copy is read back a frame or two after its frame; past that the render worker waits for one.
constexpr size_t BufferCount = 4;
constexpr auto BufferTimeout = std::chrono::seconds{5};

constexpr std::string_view ShaderSource = R"(
@group(0) @binding(0) var s: sampler;
@group(0) @binding(1) var t: texture_2d<f32>;

struct VertexOutput {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
};

@vertex
fn vs_main(@builtin(vertex_index) index: u32) -> VertexOutput {
    let corner = vec2<f32>(f32((index << 1u) & 2u), f32(index & 2u));
    var out: VertexOutput;
    out.pos = vec4<f32>(corner.x * 2.0 - 1.0, 1.0 - corner.y * 2.0, 0.0, 1.0);
    out.uv = corner;
    return out;
}

// The average of the source under one output pixel: four bilinear samples, set apart by how much the picture
// shrinks (none at full size, so it stays sharp there).
fn color(uv: vec2<f32>) -> vec3<f32> {
    let size = vec2<f32>(textureDimensions(t));
    let shrink = fwidth(uv) * size;
    let d = clamp(min((shrink - 1.0) * 0.5, shrink * 0.25), vec2<f32>(0.0), vec2<f32>(8.0)) / size;
    return 0.25 * (textureSampleLevel(t, s, uv + vec2<f32>(-d.x, -d.y), 0.0).rgb +
                   textureSampleLevel(t, s, uv + vec2<f32>(d.x, -d.y), 0.0).rgb +
                   textureSampleLevel(t, s, uv + vec2<f32>(-d.x, d.y), 0.0).rgb +
                   textureSampleLevel(t, s, uv + vec2<f32>(d.x, d.y), 0.0).rgb);
}

// BT.709 with the video range (16 to 235, chroma 16 to 240).
const LumaWeights = vec3<f32>(0.2126, 0.7152, 0.0722);

@fragment
fn fs_luma(in: VertexOutput) -> @location(0) vec4<f32> {
    let y = dot(color(in.uv), LumaWeights);
    return vec4<f32>((16.0 + 219.0 * y) / 255.0, 0.0, 0.0, 1.0);
}

@fragment
fn fs_chroma(in: VertexOutput) -> @location(0) vec4<f32> {
    let c = color(in.uv);
    let y = dot(c, LumaWeights);
    let cb = (c.b - y) / 1.8556;
    let cr = (c.r - y) / 1.5748;
    return vec4<f32>((128.0 + 224.0 * cb) / 255.0, (128.0 + 224.0 * cr) / 255.0, 0.0, 1.0);
}
)"sv;

struct Plane {
  wgpu::Texture texture;
  wgpu::TextureView view;
};

struct ReadBuffer {
  wgpu::Buffer buffer;
  uint64_t size = 0;
  bool busy = false;
};

struct Copy {
  Request request;
  ReadBuffer* buffer = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
};

// The next frame's request, and the series it belongs to.
std::mutex g_requestMutex;
Request g_series;
std::optional<Request> g_request;

// Everything below is only used on the render worker.
wgpu::BindGroupLayout g_bindGroupLayout;
wgpu::RenderPipeline g_lumaPipeline;
wgpu::RenderPipeline g_chromaPipeline;
wgpu::Sampler g_sampler;
uint32_t g_pictureSeries = 0;
uint32_t g_width = 0;
uint32_t g_height = 0;
Plane g_luma;
Plane g_chroma;
std::array<ReadBuffer, BufferCount> g_buffers;
std::vector<Copy> g_encoded;

void create_pipelines() {
  wgpu::ShaderSourceWGSL source{};
  source.code = ShaderSource;
  const wgpu::ShaderModuleDescriptor moduleDescriptor{.nextInChain = &source, .label = "Capture module"};
  const auto module = g_device.CreateShaderModule(&moduleDescriptor);
  const std::array layoutEntries{
      wgpu::BindGroupLayoutEntry{
          .binding = 0,
          .visibility = wgpu::ShaderStage::Fragment,
          .sampler = wgpu::SamplerBindingLayout{.type = wgpu::SamplerBindingType::Filtering},
      },
      wgpu::BindGroupLayoutEntry{
          .binding = 1,
          .visibility = wgpu::ShaderStage::Fragment,
          .texture =
              wgpu::TextureBindingLayout{
                  .sampleType = wgpu::TextureSampleType::Float,
                  .viewDimension = wgpu::TextureViewDimension::e2D,
              },
      },
  };
  const wgpu::BindGroupLayoutDescriptor bindGroupLayoutDescriptor{
      .label = "Capture bind group layout",
      .entryCount = layoutEntries.size(),
      .entries = layoutEntries.data(),
  };
  g_bindGroupLayout = g_device.CreateBindGroupLayout(&bindGroupLayoutDescriptor);
  const wgpu::PipelineLayoutDescriptor layoutDescriptor{
      .bindGroupLayoutCount = 1,
      .bindGroupLayouts = &g_bindGroupLayout,
  };
  const auto layout = g_device.CreatePipelineLayout(&layoutDescriptor);
  const auto create = [&](const char* label, const char* entryPoint, wgpu::TextureFormat format) {
    const wgpu::ColorTargetState target{.format = format};
    const wgpu::FragmentState fragment{
        .module = module,
        .entryPoint = entryPoint,
        .targetCount = 1,
        .targets = &target,
    };
    const wgpu::RenderPipelineDescriptor descriptor{
        .label = label,
        .layout = layout,
        .vertex = wgpu::VertexState{.module = module, .entryPoint = "vs_main"},
        .primitive = wgpu::PrimitiveState{.topology = wgpu::PrimitiveTopology::TriangleList},
        .multisample = wgpu::MultisampleState{.count = 1, .mask = UINT32_MAX},
        .fragment = &fragment,
    };
    return g_device.CreateRenderPipeline(&descriptor);
  };
  g_lumaPipeline = create("Capture luma pipeline", "fs_luma", wgpu::TextureFormat::R8Unorm);
  g_chromaPipeline = create("Capture chroma pipeline", "fs_chroma", wgpu::TextureFormat::RG8Unorm);
  const wgpu::SamplerDescriptor samplerDescriptor{
      .label = "Capture sampler",
      .addressModeU = wgpu::AddressMode::ClampToEdge,
      .addressModeV = wgpu::AddressMode::ClampToEdge,
      .addressModeW = wgpu::AddressMode::ClampToEdge,
      .magFilter = wgpu::FilterMode::Linear,
      .minFilter = wgpu::FilterMode::Linear,
  };
  g_sampler = g_device.CreateSampler(&samplerDescriptor);
}

Plane create_plane(const char* label, uint32_t width, uint32_t height, wgpu::TextureFormat format) {
  const wgpu::TextureDescriptor descriptor{
      .label = label,
      .usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::CopySrc,
      .dimension = wgpu::TextureDimension::e2D,
      .size = {.width = width, .height = height, .depthOrArrayLayers = 1},
      .format = format,
      .mipLevelCount = 1,
      .sampleCount = 1,
  };
  auto texture = g_device.CreateTexture(&descriptor);
  auto view = texture.CreateView();
  return {.texture = std::move(texture), .view = std::move(view)};
}

// Half the pixels carry chroma each way, so a picture has even sides.
uint32_t even(double value) { return std::max(2u, static_cast<uint32_t>(std::lround(value * 0.5)) * 2u); }

void begin_series(const Request& request, const wgpu::Extent3D& drawn, const webgpu::Viewport& viewport) {
  if (!g_lumaPipeline) {
    create_pipelines();
  }
  const double scale = std::min({std::max(1.0, drawn.height / static_cast<double>(viewport.height)),
                                 request.maxWidth / static_cast<double>(viewport.width),
                                 request.maxHeight / static_cast<double>(viewport.height)});
  const uint32_t width = even(viewport.width * scale);
  const uint32_t height = even(viewport.height * scale);
  if (width != g_width || height != g_height || !g_luma.view) {
    g_luma = create_plane("Capture luma", width, height, wgpu::TextureFormat::R8Unorm);
    g_chroma = create_plane("Capture chroma", width / 2, height / 2, wgpu::TextureFormat::RG8Unorm);
    g_width = width;
    g_height = height;
  }
  g_pictureSeries = request.series;
  Log.info("Capturing {}x{} pictures of a game picture drawn at {}x{} and shown at {:.0f}x{:.0f}", width, height,
           drawn.width, drawn.height, viewport.width, viewport.height);
}

ReadBuffer* acquire_buffer(uint64_t size) {
  const auto deadline = std::chrono::steady_clock::now() + BufferTimeout;
  while (true) {
    for (auto& candidate : g_buffers) {
      if (candidate.busy) {
        continue;
      }
      if (!candidate.buffer || candidate.size != size) {
        const wgpu::BufferDescriptor descriptor{
            .label = "Capture read buffer",
            .usage = wgpu::BufferUsage::MapRead | wgpu::BufferUsage::CopyDst,
            .size = size,
        };
        candidate.buffer = g_device.CreateBuffer(&descriptor);
        candidate.size = size;
      }
      candidate.busy = true;
      return &candidate;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return nullptr;
    }
    ZoneScopedN("Wait for capture buffer");
    g_instance.ProcessEvents();
    std::this_thread::sleep_for(std::chrono::microseconds{200});
  }
}

void hand_over(const Copy& copy, const uint8_t* data) {
  const AuroraCapturedFrame frame{
      .data = data,
      .stride = copy.stride,
      .width = copy.width,
      .height = copy.height,
      .stamp = copy.request.stamp,
  };
  copy.request.callback(&frame, copy.request.user);
}

void draw_plane(const wgpu::CommandEncoder& encoder, const char* label, const wgpu::RenderPipeline& pipeline,
                const wgpu::BindGroup& bindGroup, const Plane& plane, const wgpu::Color& blackLevel, float left, float top,
                float width, float height, bool black) {
  const wgpu::RenderPassColorAttachment attachment{
      .view = plane.view,
      .loadOp = wgpu::LoadOp::Clear,
      .storeOp = wgpu::StoreOp::Store,
      .clearValue = blackLevel,
  };
  const wgpu::RenderPassDescriptor descriptor{
      .label = label,
      .colorAttachmentCount = 1,
      .colorAttachments = &attachment,
      .timestampWrites = webgpu::gpu_prof::pass_writes(label),
  };
  const auto pass = encoder.BeginRenderPass(&descriptor);
  if (!black) {
    pass.SetPipeline(pipeline);
    pass.SetBindGroup(0, bindGroup, 0, nullptr);
    pass.SetViewport(left, top, width, height, 0.f, 1.f);
    pass.Draw(3);
  }
  pass.End();
}

void copy_plane(const wgpu::CommandEncoder& encoder, const Plane& plane, uint32_t width, uint32_t height,
                const wgpu::Buffer& buffer, uint64_t offset, uint32_t stride) {
  const wgpu::TexelCopyTextureInfo source{.texture = plane.texture};
  const wgpu::TexelCopyBufferInfo destination{
      .layout = {.offset = offset, .bytesPerRow = stride, .rowsPerImage = height},
      .buffer = buffer,
  };
  const wgpu::Extent3D extent{.width = width, .height = height, .depthOrArrayLayers = 1};
  encoder.CopyTextureToBuffer(&source, &destination, &extent);
}
} // namespace

std::optional<Request> take_request() noexcept {
  std::lock_guard lock{g_requestMutex};
  return std::exchange(g_request, std::nullopt);
}

void encode(const wgpu::CommandEncoder& encoder, const Request& request, const webgpu::TextureWithSampler& source,
            const webgpu::Viewport& viewport, bool black) {
  ZoneScopedN("Encode capture");
  Copy copy{.request = request};
  if (!source.view || viewport.width < 1.f || viewport.height < 1.f) {
    hand_over(copy, nullptr);
    return;
  }
  if (request.series != g_pictureSeries) {
    begin_series(request, source.size, viewport);
  }
  copy.width = g_width;
  copy.height = g_height;
  copy.stride = AURORA_ALIGN(g_width, 256);
  const uint64_t lumaSize = static_cast<uint64_t>(copy.stride) * g_height;
  copy.buffer = acquire_buffer(lumaSize + lumaSize / 2);
  if (copy.buffer == nullptr) {
    Log.warn("A captured picture was dropped: no copy came back for {} s", BufferTimeout.count());
    hand_over(copy, nullptr);
    return;
  }

  const std::array bindGroupEntries{
      wgpu::BindGroupEntry{.binding = 0, .sampler = g_sampler},
      wgpu::BindGroupEntry{.binding = 1, .textureView = source.view},
  };
  const wgpu::BindGroupDescriptor bindGroupDescriptor{
      .label = "Capture bind group",
      .layout = g_bindGroupLayout,
      .entryCount = bindGroupEntries.size(),
      .entries = bindGroupEntries.data(),
  };
  const auto bindGroup = g_device.CreateBindGroup(&bindGroupDescriptor);
  // Every picture of a series has one size. A window changed since leaves black bars.
  const double scale = std::min(g_width / static_cast<double>(viewport.width), g_height / static_cast<double>(viewport.height));
  const uint32_t width = std::min(g_width, even(viewport.width * scale));
  const uint32_t height = std::min(g_height, even(viewport.height * scale));
  const uint32_t left = (g_width - width) / 4 * 2;
  const uint32_t top = (g_height - height) / 4 * 2;
  constexpr double BlackLuma = 16.0 / 255.0;
  constexpr double NoChroma = 128.0 / 255.0;
  draw_plane(encoder, "Capture luma", g_lumaPipeline, bindGroup, g_luma, {BlackLuma, 0.0, 0.0, 1.0},
             static_cast<float>(left), static_cast<float>(top), static_cast<float>(width), static_cast<float>(height),
             black);
  draw_plane(encoder, "Capture chroma", g_chromaPipeline, bindGroup, g_chroma, {NoChroma, NoChroma, 0.0, 1.0},
             static_cast<float>(left / 2), static_cast<float>(top / 2), static_cast<float>(width / 2),
             static_cast<float>(height / 2), black);
  copy_plane(encoder, g_luma, g_width, g_height, copy.buffer->buffer, 0, copy.stride);
  copy_plane(encoder, g_chroma, g_width / 2, g_height / 2, copy.buffer->buffer, lumaSize, copy.stride);
  g_encoded.push_back(std::move(copy));
}

void after_submit() {
  for (auto& copy : std::exchange(g_encoded, {})) {
    const auto buffer = copy.buffer->buffer;
    const uint64_t size = copy.buffer->size;
    // Only from ProcessEvents, so on the render worker and in the order of the frames.
    buffer.MapAsync(wgpu::MapMode::Read, 0, size, wgpu::CallbackMode::AllowProcessEvents,
                    [copy = std::move(copy), size](wgpu::MapAsyncStatus status, wgpu::StringView message) {
                      ZoneScopedN("Hand over capture");
                      const bool mapped = status == wgpu::MapAsyncStatus::Success;
                      if (!mapped) {
                        Log.warn("Capture mapping {}: {}", magic_enum::enum_name(status), message);
                      }
                      hand_over(copy, mapped ? static_cast<const uint8_t*>(copy.buffer->buffer.GetConstMappedRange(0, size))
                                             : nullptr);
                      if (mapped) {
                        copy.buffer->buffer.Unmap();
                      }
                      copy.buffer->busy = false;
                    });
  }
}

void shutdown() noexcept {
  g_encoded.clear();
  for (auto& buffer : g_buffers) {
    buffer.buffer = {};
    buffer.size = 0;
  }
  g_luma = {};
  g_chroma = {};
  g_pictureSeries = 0;
  g_lumaPipeline = {};
  g_chromaPipeline = {};
  g_bindGroupLayout = {};
  g_sampler = {};
}
} // namespace aurora::gfx::capture

void aurora_begin_capture(AuroraCaptureCallback callback, void* user, uint32_t maxWidth, uint32_t maxHeight) {
  using namespace aurora::gfx::capture;
  std::lock_guard lock{g_requestMutex};
  g_series = {
      .callback = callback,
      .user = user,
      .series = g_series.series + 1,
      .maxWidth = std::max(maxWidth, 2u),
      .maxHeight = std::max(maxHeight, 2u),
  };
}

void aurora_capture_frame(uint64_t stamp) {
  using namespace aurora::gfx::capture;
  std::lock_guard lock{g_requestMutex};
  if (g_series.callback != nullptr) {
    g_request = g_series;
    g_request->stamp = stamp;
  }
}

void aurora_poll_captures() {
  using namespace aurora;
  if (!gfx::render_worker::is_idle()) {
    return;
  }
  gfx::render_worker::enqueue_work([] {
    if (webgpu::g_instance) {
      webgpu::g_instance.ProcessEvents();
    }
  });
}
