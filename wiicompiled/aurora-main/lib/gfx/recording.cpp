#include "recording.hpp"

#include "encoding.hpp"
#include "depth_peek.hpp"
#include "color_peek.hpp"
#include "frame.hpp"
#include "lru_cache.hpp"
#include "resource_cache.hpp"

#include "clear.hpp"
#include "pipeline_cache.hpp"
#include "readback/readback.hpp"
#include "render_worker.hpp"
#include "tex_copy_conv.hpp"
#include "tex_palette_conv.hpp"
#include "texture.hpp"
#include "../gx/fifo.hpp"
#include "../gx/frame_interpolation.hpp"
#include "../gx/gx.hpp"
#include "../gx/pipeline.hpp"
#ifdef AURORA_ENABLE_RMLUI
#include "../rmlui/pipeline.hpp"
#endif
#include "../window.hpp"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <cstdlib>
#include <array>
#include <cstring>
#include <new>
#include <optional>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <magic_enum.hpp>
#include <tracy/Tracy.hpp>

namespace aurora::gfx {
using namespace detail;

namespace {
constexpr Module Log{"aurora::gfx"};

struct FrameRecorder {
  FramePacket* packet = nullptr;
  size_t frameSlot = 0;
  uint32_t currentRenderPass = UINT32_MAX;
  uint32_t drawCallCount = 0;
  uint32_t mergedDrawCallCount = 0;
  bool inOffscreen = false;
  std::optional<RenderPass> suspendedEfbPass;
  Viewport suspendedEfbViewport;
  ClipRect suspendedEfbScissor;
  webgpu::TextureWithSampler offscreenColor;
  webgpu::TextureWithSampler offscreenDepth;
  Viewport cachedViewport;
  ClipRect cachedScissor;
  RenderTargetLayout cachedLayout;
  bool suppressRenderWorker = false;
  bool normalRequested = false;
#ifdef AURORA_GFX_DEBUG_GROUPS
  std::vector<std::string> debugGroupStack;
#endif

  [[nodiscard]] bool active() const noexcept { return packet != nullptr; }

  FramePacket& frame() const {
    CHECK(packet != nullptr, "No active recording session");
    return *packet;
  }

  RenderPassList& passes() const { return frame().renderPasses; }
};

FrameRecorder g_recorder;

std::string pass_label(std::string_view kind) {
#ifdef AURORA_GFX_DEBUG_GROUPS
  if (!g_recorder.debugGroupStack.empty()) {
    return fmt::format("{} ({})", kind, g_recorder.debugGroupStack.back());
  }
#endif
  return std::string{kind};
}

void set_efb_targets(RenderPass& pass) {
  const auto layout = scene_render_target_layout();
  pass.colorAttachmentCount = layout.colorAttachmentCount;
  auto& sceneColor = pass.colorAttachments[SceneColorAttachmentIndex];
  sceneColor.semantic = ColorAttachmentSemantic::SceneColor;
  sceneColor.format = layout.colorAttachments[SceneColorAttachmentIndex].format;
  sceneColor.size = webgpu::g_frameBuffer.size;
  sceneColor.view = webgpu::g_frameBuffer.view;
  sceneColor.resolveView = layout.sampleCount > 1 ? webgpu::g_frameBufferResolved.view : nullptr;
  for (uint32_t i = SceneColorAttachmentIndex + 1; i < layout.colorAttachmentCount; ++i) {
    auto& color = pass.colorAttachments[i];
    color.semantic = layout.colorAttachments[i].semantic;
    color.format = layout.colorAttachments[i].format;
    if (color.semantic == ColorAttachmentSemantic::Normal) {
      color.size = webgpu::g_normalBuffer.size;
      color.view = webgpu::g_normalBuffer.view;
    } else {
      AURORA_ASSERT(false, "Scene render-target attachment {} has no backing texture", i);
    }
  }
  pass.depthStencilView = webgpu::g_depthBuffer.view;
  pass.depthStencilFormat = layout.depthStencilFormat;
  pass.copySourceTexture =
      webgpu::g_graphicsConfig.msaaSamples > 1 ? webgpu::g_frameBufferResolved.texture : webgpu::g_frameBuffer.texture;
  pass.copySourceView =
      webgpu::g_graphicsConfig.msaaSamples > 1 ? webgpu::g_frameBufferResolved.view : webgpu::g_frameBuffer.view;
  pass.copySourceDepthView = webgpu::g_depthBuffer.view;
  if (webgpu::g_graphicsConfig.normalBuffer) {
    pass.copySourceNormalTexture = webgpu::g_normalBuffer.texture;
  }
  pass.msaaSamples = layout.sampleCount;
  pass.hasDepth = true;
  pass.hasStencil = false;
}

void set_single_color_target(RenderPass& pass, wgpu::TextureFormat format, const wgpu::Extent3D size,
                             wgpu::TextureView view, wgpu::TextureView resolveView = {}) {
  auto& color = pass.colorAttachments[SceneColorAttachmentIndex];
  color.semantic = ColorAttachmentSemantic::SceneColor;
  color.format = format;
  color.size = size;
  color.view = std::move(view);
  color.resolveView = std::move(resolveView);
  pass.colorAttachmentCount = 1;
}

struct OffscreenCacheKey {
  uint32_t width;
  uint32_t height;
  wgpu::TextureFormat colorFormat;
  wgpu::TextureFormat depthFormat;

  bool operator==(const OffscreenCacheKey&) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const OffscreenCacheKey& key) {
    return H::combine(std::move(h), key.width, key.height, key.colorFormat, key.depthFormat);
  }
};
struct OffscreenCacheEntry {
  webgpu::TextureWithSampler color;
  webgpu::TextureWithSampler depth;

  uint64_t size_bytes() const {
    return calc_texture_size(color.format, color.size.width, color.size.height, 1) +
           calc_texture_size(depth.format, depth.size.width, depth.size.height, 1);
  }
};
LruCache<OffscreenCacheKey, OffscreenCacheEntry> g_offscreenCache{RenderTextureCacheLimits};

// Pooled destinations for the public resolve_pass API. Entries are recycled
// per frame slot: a slot is only re-acquired after the render worker has
// submitted its previous frame, and queue serialization orders the new frame's
// copies after the old frame's reads.
struct PassSnapshotEntry {
  webgpu::TextureWithSampler color;
  webgpu::TextureWithSampler depth; // R32Float raw depth
  webgpu::TextureWithSampler normal;
};
struct PassSnapshotPool {
  std::vector<PassSnapshotEntry> entries;
  size_t used = 0;
};
std::array<PassSnapshotPool, FrameSlotCount> g_passSnapshotPools;

PassSnapshotEntry& acquire_pass_snapshot(uint32_t width, uint32_t height, bool wantColor, bool wantDepth,
                                         bool wantNormal) {
  auto& pool = g_passSnapshotPools[g_recorder.frameSlot];
  if (pool.used == pool.entries.size()) {
    pool.entries.emplace_back();
  }
  auto& entry = pool.entries[pool.used++];
  const wgpu::Extent3D size{width, height, 1};
  if (wantColor && (!entry.color.texture || entry.color.size.width != width || entry.color.size.height != height ||
                    entry.color.format != webgpu::g_graphicsConfig.surfaceConfiguration.format)) {
    const auto format = webgpu::g_graphicsConfig.surfaceConfiguration.format;
    const wgpu::TextureDescriptor desc{
        .label = "Pass Snapshot Color",
        .usage = wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc,
        .dimension = wgpu::TextureDimension::e2D,
        .size = size,
        .format = format,
        .mipLevelCount = 1,
        .sampleCount = 1,
    };
    auto texture = webgpu::g_device.CreateTexture(&desc);
    auto view = texture.CreateView();
    entry.color = webgpu::TextureWithSampler{
        .texture = std::move(texture),
        .view = std::move(view),
        .size = size,
        .format = format,
    };
  }
  if (wantDepth && (!entry.depth.texture || entry.depth.size.width != width || entry.depth.size.height != height)) {
    const wgpu::TextureDescriptor desc{
        .label = "Pass Snapshot Depth",
        .usage =
            wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc,
        .dimension = wgpu::TextureDimension::e2D,
        .size = size,
        .format = wgpu::TextureFormat::R32Float,
        .mipLevelCount = 1,
        .sampleCount = 1,
    };
    auto texture = webgpu::g_device.CreateTexture(&desc);
    auto view = texture.CreateView();
    entry.depth = webgpu::TextureWithSampler{
        .texture = std::move(texture),
        .view = std::move(view),
        .size = size,
        .format = wgpu::TextureFormat::R32Float,
    };
  }
  if (wantNormal && (!entry.normal.texture || entry.normal.size.width != width || entry.normal.size.height != height)) {
    const wgpu::TextureDescriptor desc{
        .label = "Pass Snapshot Normal",
        .usage = wgpu::TextureUsage::CopyDst | wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc,
        .dimension = wgpu::TextureDimension::e2D,
        .size = size,
        .format = webgpu::NormalBufferFormat,
        .mipLevelCount = 1,
        .sampleCount = 1,
    };
    auto texture = webgpu::g_device.CreateTexture(&desc);
    auto view = texture.CreateView();
    entry.normal = webgpu::TextureWithSampler{
        .texture = std::move(texture),
        .view = std::move(view),
        .size = size,
        .format = webgpu::NormalBufferFormat,
    };
  }
  return entry;
}

FramePacket& current_frame_packet() { return g_recorder.frame(); }

RenderPassList& current_render_passes() { return g_recorder.passes(); }

FrameOp capture_frame_op(FramePacket& frame, FrameOpType type, uint32_t index) {
  return {
      .type = type,
      .index = index,
      .renderPass =
          type == FrameOpType::RenderPass && index < frame.renderPasses.size() ? &frame.renderPasses[index] : nullptr,
      .textureCopy = type == FrameOpType::TextureCopy && index < frame.textureCopies.size()
                         ? &frame.textureCopies[index]
                         : nullptr,
      .encoderTask =
          type == FrameOpType::EncoderTask && index < frame.encoderTasks.size() ? &frame.encoderTasks[index] : nullptr,
      .readbackTask =
          type == FrameOpType::Readback && index < frame.readbackTasks.size() ? &frame.readbackTasks[index] : nullptr,
      // Ops encode in order, so each copies just the uploads queued since the previous one.
      .textureUploads = std::exchange(frame.textureUploads, {}),
  };
}

void seal_pass(FramePacket& frame, uint32_t passIndex) {
  if (passIndex >= frame.renderPasses.size()) {
    return;
  }
  auto& pass = frame.renderPasses[passIndex];
  if (pass.sealed) {
    return;
  }
  pass.sealed = true;
}

// Returns null when the staging buffer could not be mapped (memory pressure); the caller drops the write.
StagingBuffer* add_staging_buffer(std::vector<StagingBuffer>& buffers, size_t size) {
  StagingBuffer staging = acquire_staging_buffer(size);
  if (staging.data == nullptr) {
    ++resources().stats.totalNullMapWrites;
    return nullptr;
  }
  return &buffers.emplace_back(std::move(staging));
}

// Ensures chunks exist through logical byte `end`; a failed map is retried by the next write instead of aborting.
bool ensure_region_chunks(StagingRegion& region, size_t end) {
  while (region.chunks.size() * StagingChunkSize < end) {
    if (add_staging_buffer(region.chunks, StagingChunkSize) == nullptr) {
      return false;
    }
  }
  return true;
}

// Writes at logical offset `begin`, across the edges of chunks. Returns false when a chunk could not be mapped.
bool copy_into(StagingRegion& region, size_t begin, const uint8_t* data, size_t length) {
  if (length == 0) {
    return true;
  }
  const size_t end = begin + length;
  if (!ensure_region_chunks(region, end)) {
    return false;
  }
  for (size_t at = begin; at < end;) {
    const size_t bytes = std::min(end - at, StagingChunkSize - at % StagingChunkSize);
    uint8_t* dst = region.chunks[at / StagingChunkSize].data + at % StagingChunkSize;
    std::memcpy(dst, data, bytes);
    data += bytes;
    at += bytes;
  }
  return true;
}

// CPU sink for a texture upload whose staging chunk could not be mapped; the upload is dropped but callers still get
// writable memory (a null base would fault in the row memcpys).
uint8_t* upload_scratch(size_t bytes) {
  static thread_local std::vector<uint8_t> scratch;
  if (scratch.size() < bytes) {
    try {
      scratch.resize(bytes);
    } catch (...) {
      return nullptr;
    }
  }
  return scratch.data();
}

Range push(StagingRegion& region, const uint8_t* data, size_t length, size_t alignment) {
  const size_t begin = alignment != 0 ? AURORA_ALIGN(region.size, alignment) : region.size;
  const size_t end = begin + length;
  AURORA_ASSERT(end <= region.capacity, "Staging region overflow: {} of {} bytes", end, region.capacity);
  if (!copy_into(region, begin, data, length)) {
    return {};
  }
  region.size = end;
  return {static_cast<uint32_t>(begin), static_cast<uint32_t>(length)};
}

// Where `length` contiguous mapped bytes begin: at the next chunk when they would straddle the edge of this one.
size_t contiguous_begin(const StagingRegion& region, size_t length, size_t alignment) noexcept {
  const size_t begin = AURORA_ALIGN(region.size, alignment);
  return begin % StagingChunkSize + length <= StagingChunkSize ? begin : AURORA_ALIGN(begin, StagingChunkSize);
}

// For our public API, warn instead of fatal-ing when called outside an active recording frame.
bool check_recording(const char* name) {
  if (!g_recorder.active())
    UNLIKELY {
      Log.warn("{}: called outside an active frame", name);
      return false;
    }
  return true;
}

void push_command(CommandType type, const Command::Data& data) {
  if (g_recorder.currentRenderPass == UINT32_MAX)
    UNLIKELY {
      Log.warn("Dropping command {}", magic_enum::enum_name(type));
      return;
    }
  auto& renderPass = current_render_passes()[g_recorder.currentRenderPass];
  AURORA_ASSERT(!renderPass.sealed, "Attempted to append command {} to sealed render pass {}",
                magic_enum::enum_name(type), g_recorder.currentRenderPass);
  if (type == CommandType::Draw || type == CommandType::CustomDraw) {
    renderPass.hasDraws = true;
  }
  renderPass.commands.push_back({
      .type = type,
#ifdef AURORA_GFX_DEBUG_GROUPS
      .debugGroupStack = g_recorder.debugGroupStack,
#endif
      .data = data,
  });
}

template <class T>
concept InlinePayload =
    std::is_trivially_copyable_v<T> && std::is_aggregate_v<T> && std::is_trivially_destructible_v<T>;

template <InlinePayload T>
T& inline_payload(void* ptr) noexcept {
  // C++20 equivalent of C++23's std::start_lifetime_as
  return *std::launder(static_cast<T*>(std::memmove(ptr, ptr, sizeof(T))));
}

template <auto Renderer, InlinePayload T>
void encode_draw(void* payload, const wgpu::RenderPassEncoder& pass, const RenderPass& passInfo) {
  const T& data = inline_payload<T>(payload);
  if constexpr (std::is_invocable_v<decltype(Renderer), const T&, const wgpu::RenderPassEncoder&,
                                    const wgpu::Extent3D&>) {
    Renderer(data, pass, passInfo.colorAttachments[SceneColorAttachmentIndex].size);
  } else {
    static_assert(std::is_invocable_v<decltype(Renderer), const T&, const wgpu::RenderPassEncoder&>);
    Renderer(data, pass);
  }
}

template <auto Renderer, InlinePayload T>
DrawCommand make_draw_command(const T& data) {
  static_assert(sizeof(T) <= InlineDrawPayloadSize);
  static_assert(alignof(T) <= alignof(std::max_align_t));
  DrawCommand command{.encoder = encode_draw<Renderer, T>};
  std::memcpy(command.payload.data(), &data, sizeof(data));
  return command;
}

void push_draw_command(DrawCommand data) {
  push_command(CommandType::Draw, Command::Data{.draw = data});
  ++g_recorder.drawCallCount;
}

OffscreenCacheEntry get_offscreen_textures(uint32_t width, uint32_t height) {
  const auto colorFormat = webgpu::g_graphicsConfig.surfaceConfiguration.format;
  const auto depthFormat = webgpu::g_graphicsConfig.depthFormat;
  const OffscreenCacheKey key{width, height, colorFormat, depthFormat};
  if (const auto* entry = g_offscreenCache.find(key)) {
    return *entry;
  }
  const wgpu::Extent3D size{width, height, 1};
  const wgpu::TextureDescriptor colorDesc{
      .label = "Offscreen Color",
      .usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopySrc |
               wgpu::TextureUsage::CopyDst,
      .dimension = wgpu::TextureDimension::e2D,
      .size = size,
      .format = colorFormat,
      .mipLevelCount = 1,
      .sampleCount = 1,
  };
  auto colorTexture = webgpu::g_device.CreateTexture(&colorDesc);
  auto colorView = colorTexture.CreateView();
  webgpu::TextureWithSampler color{
      .texture = std::move(colorTexture),
      .view = std::move(colorView),
      .size = size,
      .format = colorFormat,
  };
  const wgpu::TextureDescriptor depthDesc{
      .label = "Offscreen Depth",
      .usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding,
      .dimension = wgpu::TextureDimension::e2D,
      .size = size,
      .format = depthFormat,
      .mipLevelCount = 1,
      .sampleCount = 1,
  };
  auto depthTexture = webgpu::g_device.CreateTexture(&depthDesc);
  auto depthView = depthTexture.CreateView();
  webgpu::TextureWithSampler depth{
      .texture = std::move(depthTexture),
      .view = std::move(depthView),
      .size = size,
      .format = depthFormat,
  };
  OffscreenCacheEntry entry{
      .color = std::move(color),
      .depth = std::move(depth),
  };
  g_offscreenCache.insert(key, entry, entry.size_bytes());
  return entry;
}

void enqueue_pass(FramePacket& frame, uint32_t passIndex);

void resume_efb_pass_loading(const RenderPass& prevPass) {
  RenderPass newPass{
      .label = pass_label("EFB"),
      .colorAttachments = prevPass.colorAttachments,
      .colorAttachmentCount = prevPass.colorAttachmentCount,
      .depthStencilView = prevPass.depthStencilView,
      .depthStencilFormat = prevPass.depthStencilFormat,
      .copySourceTexture = prevPass.copySourceTexture,
      .copySourceView = prevPass.copySourceView,
      .copySourceDepthView = prevPass.copySourceDepthView,
      .copySourceNormalTexture = prevPass.copySourceNormalTexture,
      .msaaSamples = prevPass.msaaSamples,
      .clearDepth = false,
      .hasDepth = prevPass.hasDepth,
      .hasStencil = prevPass.hasStencil,
  };
  for (uint32_t i = 0; i < newPass.colorAttachmentCount; ++i) {
    newPass.colorAttachments[i].loadOp = wgpu::LoadOp::Undefined;
    newPass.colorAttachments[i].clear = false;
  }
  newPass.commands.reserve(2048);
  current_render_passes().emplace_back(std::move(newPass));
  ++g_recorder.currentRenderPass;
  push_command(CommandType::SetViewport, Command::Data{.setViewport = g_recorder.cachedViewport});
  push_command(CommandType::SetScissor, Command::Data{.setScissor = g_recorder.cachedScissor});
}

void suspend_efb() {
  AURORA_ASSERT(g_recorder.active() && g_recorder.currentRenderPass != UINT32_MAX,
                "suspend_efb called outside of an active recording frame");
  AURORA_ASSERT(!g_recorder.inOffscreen, "suspend_efb called while offscreen rendering is active");
  AURORA_ASSERT(!g_recorder.suspendedEfbPass, "suspend_efb called with an EFB pass already suspended");

  auto& currentPass = current_render_passes()[g_recorder.currentRenderPass];
  if (!currentPass.has_consumer()) {
    g_recorder.suspendedEfbPass = std::move(currentPass);
    current_render_passes().pop_back();
    --g_recorder.currentRenderPass;
  } else {
    enqueue_pass(current_frame_packet(), g_recorder.currentRenderPass);
  }
  g_recorder.suspendedEfbViewport = g_recorder.cachedViewport;
  g_recorder.suspendedEfbScissor = g_recorder.cachedScissor;
}

void finish_current_offscreen() {
  AURORA_ASSERT(g_recorder.active() && g_recorder.currentRenderPass != UINT32_MAX,
                "finish_current_offscreen called outside of an active recording frame");
  AURORA_ASSERT(g_recorder.inOffscreen, "finish_current_offscreen called without an active offscreen pass");

  auto& offscreenPass = current_render_passes()[g_recorder.currentRenderPass];
  offscreenPass.discardable = !offscreenPass.has_consumer();
  enqueue_pass(current_frame_packet(), g_recorder.currentRenderPass);
  g_recorder.offscreenColor = {};
  g_recorder.offscreenDepth = {};
}

void start_offscreen(uint32_t width, uint32_t height) {
  AURORA_ASSERT(width != 0 && height != 0, "start_offscreen requires nonzero dimensions ({}x{})", width, height);
  AURORA_ASSERT(g_recorder.active(), "start_offscreen called outside of an active recording frame");

  auto offscreenEntry = get_offscreen_textures(width, height);
  g_recorder.offscreenColor = std::move(offscreenEntry.color);
  g_recorder.offscreenDepth = std::move(offscreenEntry.depth);

  RenderPass newPass{
      .label = pass_label("Offscreen"),
      .depthStencilView = g_recorder.offscreenDepth.view,
      .depthStencilFormat = g_recorder.offscreenDepth.format,
      .copySourceTexture = g_recorder.offscreenColor.texture,
      .copySourceView = g_recorder.offscreenColor.view,
      .copySourceDepthView = g_recorder.offscreenDepth.view,
      .msaaSamples = 1,
      .clearDepthValue = gx::UseReversedZ ? 0.f : 1.f,
      .clearDepth = true,
      .hasDepth = true,
      .hasStencil = false,
      .requireReadyPipelines = true,
  };
  set_single_color_target(newPass, g_recorder.offscreenColor.format, {width, height}, g_recorder.offscreenColor.view);
  current_render_passes().emplace_back(std::move(newPass));
  ++g_recorder.currentRenderPass;
  g_recorder.inOffscreen = true;

  g_recorder.cachedViewport = {0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f};
  g_recorder.cachedScissor = {0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};
  push_command(CommandType::SetViewport, Command::Data{.setViewport = g_recorder.cachedViewport});
  push_command(CommandType::SetScissor, Command::Data{.setScissor = g_recorder.cachedScissor});
}

void restore_efb() {
  AURORA_ASSERT(g_recorder.active(), "restore_efb called outside of an active recording frame");
  AURORA_ASSERT(g_recorder.inOffscreen, "restore_efb called without a suspended EFB pass");

  g_recorder.inOffscreen = false;
  if (g_recorder.suspendedEfbPass) {
    current_render_passes().emplace_back(std::move(*g_recorder.suspendedEfbPass));
    g_recorder.suspendedEfbPass.reset();
  } else {
    auto& pass = current_render_passes().emplace_back();
    pass.label = pass_label("EFB");
    set_efb_targets(pass);
    for (uint32_t i = 0; i < pass.colorAttachmentCount; ++i) {
      pass.colorAttachments[i].clear = false;
      pass.colorAttachments[i].loadOp = wgpu::LoadOp::Undefined;
    }
    pass.clearDepth = false;
  }
  ++g_recorder.currentRenderPass;
  set_efb_targets(current_render_passes()[g_recorder.currentRenderPass]);

  g_recorder.cachedViewport = g_recorder.suspendedEfbViewport;
  g_recorder.cachedScissor = g_recorder.suspendedEfbScissor;
  push_command(CommandType::SetViewport, Command::Data{.setViewport = g_recorder.cachedViewport});
  push_command(CommandType::SetScissor, Command::Data{.setScissor = g_recorder.cachedScissor});
}

void enqueue_op(FramePacket& frame, uint32_t opIndex) {
  if (opIndex >= frame.ops.size() || g_recorder.suppressRenderWorker) {
    return;
  }
  // Appending to the deque preserves pointers. The sealed op lives through the final replay.
  const auto* op = &frame.ops[opIndex];
  // Every op is encoded, even one without work, so its texture uploads are copied before the next op's.
  render_worker::enqueue_encode_pass(frame.frameId, opIndex,
                                     [packet = &frame, op] { encode_op(packet->encoder, *packet, *op); });
}

// all draws of a rigid racer mesh share the first model's material and vertex data.
// keep command indices, since the pass can grow until it is handed to the encoder.
using RacerTransform = std::array<float, 12>;
const gx::PipelineConfig* sCurrentConfig = nullptr;
struct RacerPart {
  gx::DrawData draw;
  gx::PipelineConfig config;
  wgpu::BindGroup textures;
  std::vector<uint8_t> vertices, indices, uniforms;
  std::array<std::vector<uint8_t>, gx::MaxIndexAttr> arrays;
  // The bytes above are on the card and the draw points at them there: a frame that draws it copies its uniforms only.
  bool kept = false;
};
struct RacerMesh {
  RacerTransform inverse{};
  std::vector<RacerPart> parts;
  std::vector<RacerTransform> instances;
  std::vector<size_t> commands;
};
std::unordered_map<uint32_t, RacerMesh> sRacers;
RacerMesh* sCapturing = nullptr;

struct RacerSnapshot {
  uint64_t layout;
  RacerTransform inverse;
  std::vector<RacerPart> parts;
};
std::mutex sSnapshotLock;
uint32_t sRaceEpoch = 0;
std::unordered_map<uint32_t, std::shared_ptr<RacerSnapshot>> sSnapshots;

extern "C" bool aurora_racer_cached(uint32_t epoch, uint32_t key) {
  const std::lock_guard lock(sSnapshotLock);
  return epoch == sRaceEpoch && sSnapshots.contains(key);
}

// keep the source bytes while they are hot. the mapped gpu staging buffers are write-combined.
struct RacerBytes {
  size_t base = 0;
  std::vector<uint8_t> bytes;

  void append(Range range, const uint8_t* src) {
    if (!range.size) return;
    if (bytes.empty()) base = range.offset;
    const auto at = range.offset - base;
    bytes.resize(at + range.size);
    std::memcpy(bytes.data() + at, src, range.size);
  }

  bool copy(std::vector<uint8_t>& out, Range range) const {
    if (!range.size) return true;
    if (range.offset < base || size_t(range.offset) + range.size > base + bytes.size()) return false;
    const auto* begin = bytes.data() + (range.offset - base);
    out.assign(begin, begin + range.size);
    return true;
  }
};
RacerBytes sVertices, sIndices, sUniforms;

std::array<uint32_t, MeshBuffers> sMeshUsed{};
uint64_t sMeshFrame = UINT64_MAX; // the last frame that drew or changed a kept mesh
uint32_t sCopiedParts = 0;

// Puts a mesh's bytes where they stay for the race. Taken anew every 64 frames, a mesh is as a rule the same as before: then
// nothing is copied. Of another content but the same size it takes the place of the one before, which only frames that are
// submitted by then drew: a frame's first use of a key either takes the mesh anew or repeats it, never one after the other.
void keep_racer(FramePacket& frame, RacerSnapshot& now, const RacerSnapshot* before) {
  const auto& card = resources().meshes;
  if (card[MeshVertices].size == 0) return;
  const uint32_t arrayAlignment = std::max<uint32_t>(resources().limits.minStorageBufferOffsetAlignment, 4);
  const auto upload = [&](uint32_t buffer, uint32_t to, const std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return;
    const auto from = push(frame.meshes, bytes.data(), bytes.size(), 4);
    frame.meshCopies.push_back({.buffer = buffer, .from = from.offset, .to = to, .size = from.size});
  };
  for (size_t p = 0; p < now.parts.size(); ++p) {
    auto& part = now.parts[p];
    const auto* old = before && p < before->parts.size() && before->parts[p].kept ? &before->parts[p] : nullptr;
    if (old) {
      bool fits = old->vertices.size() == part.vertices.size() && old->indices.size() == part.indices.size();
      for (size_t i = 0; i < part.arrays.size(); ++i) fits = fits && old->arrays[i].size() == part.arrays[i].size();
      if (!fits) old = nullptr;
    }
    uint32_t vertices, indices;
    std::array<uint32_t, gx::MaxIndexAttr> arrays{};
    if (old) {
      vertices = old->draw.vertRange.offset;
      indices = old->draw.idxRange.offset;
      for (size_t i = 0; i < arrays.size(); ++i) arrays[i] = old->draw.immediateData.arrayStart[i];
    } else {
      auto used = sMeshUsed;
      const auto take = [&](uint32_t buffer, size_t size, uint32_t alignment) {
        const uint32_t at = AURORA_ALIGN(used[buffer], alignment);
        used[buffer] = at + static_cast<uint32_t>(AURORA_ALIGN(size, 4));
        return card[buffer].begin + at;
      };
      vertices = take(MeshVertices, part.vertices.size(), 4);
      indices = take(MeshIndices, part.indices.size(), 4);
      for (size_t i = 0; i < arrays.size(); ++i)
        if (!part.arrays[i].empty()) arrays[i] = take(MeshArrays, part.arrays[i].size(), arrayAlignment);
      bool full = false;
      for (size_t i = 0; i < MeshBuffers; ++i) full = full || used[i] > card[i].size;
      if (full) {
        static bool told = false;
        if (!std::exchange(told, true)) Log.warn("no more room for racer meshes on the card: the others are copied every frame");
        continue;
      }
      sMeshUsed = used;
    }
    if (!old || old->vertices != part.vertices) upload(MeshVertices, vertices, part.vertices);
    if (!old || old->indices != part.indices) upload(MeshIndices, indices, part.indices);
    for (size_t i = 0; i < arrays.size(); ++i)
      if (!old || old->arrays[i] != part.arrays[i]) upload(MeshArrays, arrays[i], part.arrays[i]);
    auto& draw = part.draw;
    draw.vertRange.offset = vertices;
    draw.immediateData.vtxStart = vertices;
    if (!part.indices.empty()) draw.idxRange.offset = indices;
    for (size_t i = 0; i < arrays.size(); ++i)
      if (!part.arrays[i].empty()) draw.immediateData.arrayStart[i] = arrays[i];
    part.kept = true;
  }
  sMeshFrame = frame.frameId;
}

// a rigid cpu mesh uses static vertex arrays and fixed materials. save the finished
// draw after any merged strips and keep the bind group alive until submission.
void save_racer(uint32_t key, RacerMesh& mesh) {
  if (mesh.commands.empty() || mesh.commands.size() != mesh.parts.size()) return;
  auto& frame = g_recorder.frame();
  const auto& pass = frame.renderPasses[g_recorder.currentRenderPass];
  auto snapshot = std::make_shared<RacerSnapshot>();
  snapshot->layout = get_render_target_layout().key;
  snapshot->inverse = mesh.inverse;
  snapshot->parts = std::move(mesh.parts);
  for (size_t i = 0; i < mesh.commands.size(); ++i) {
    auto& part = snapshot->parts[i];
    std::memcpy(&part.draw, pass.commands[mesh.commands[i]].data.draw.payload.data(), sizeof(part.draw));
    const auto& draw = part.draw;
    if (draw.uniformRange.size < 80 || draw.blendedDraw != UINT32_MAX) return;
    if (draw.textureBindGroup) {
      wgpuBindGroupAddRef(draw.textureBindGroup);
      part.textures = wgpu::BindGroup::Acquire(draw.textureBindGroup);
    }
    // static index patterns live above the frame region and keep their original offset.
    if (!sVertices.copy(part.vertices, draw.vertRange) ||
        (draw.idxRange.offset < IndexBufferSize && !sIndices.copy(part.indices, draw.idxRange)) ||
        !sUniforms.copy(part.uniforms, draw.uniformRange)) return;
  }
  const auto before = sSnapshots.find(key); // only this thread changes the map
  keep_racer(frame, *snapshot, before != sSnapshots.end() ? before->second.get() : nullptr);
  const std::lock_guard lock(sSnapshotLock);
  sSnapshots[key] = std::move(snapshot);
}

void replay_racer(uint32_t key, RacerMesh& mesh) {
  const auto it = sSnapshots.find(key);
  if (it == sSnapshots.end()) {
    static uint32_t missed = 0;
    if ((++missed & (missed - 1)) == 0) Log.warn("missing racer mesh {} ({} so far)", key, missed);
    return;
  }
  auto& snapshot = *it->second;
  mesh.inverse = snapshot.inverse;
  auto& frame = g_recorder.frame();
  frame.heldMeshes.push_back(it->second);
  auto projection = gx::g_gxState.proj;
  if constexpr (gx::UseReversedZ) projection.m2 = projection.m2 * Vec4{-1.f, -1.f, -1.f, -1.f};
  else projection.m2 = projection.m2 + projection.m3;
  const auto layout = get_render_target_layout();
  for (auto& part : snapshot.parts) {
    auto draw = part.draw;
    if (layout.key != snapshot.layout) draw.pipeline = find_pipeline(part.config, layout, true);
    size_t storage = 0;
    for (const auto& a : part.arrays) storage += a.size();
    if (part.kept ? !draw_space_available(0, 0, 0, 0, 2 * gx::MaxUniformSize)
                  : !draw_space_available(part.vertices.size(), part.indices.size(), storage, part.arrays.size(), 2 * gx::MaxUniformSize)) {
      Log.warn("insufficient staging for racer mesh {}", key);
      return;
    }
    // same layout as build_uniform for triangles
    std::memcpy(part.uniforms.data() + 16, &projection, sizeof(projection));
    draw.uniformRange = push_uniform(part.uniforms.data(), part.uniforms.size());
    if (part.kept) {
      sMeshFrame = frame.frameId;
    } else {
      ++sCopiedParts;
      draw.vertRange = push_verts(part.vertices.data(), part.vertices.size(), 4);
      draw.immediateData.vtxStart = draw.vertRange.offset;
      if (!part.indices.empty()) draw.idxRange = push_indices(part.indices.data(), part.indices.size(), 4);
      for (size_t i = 0; i < part.arrays.size(); ++i) {
        const auto& a = part.arrays[i];
        if (!a.empty()) draw.immediateData.arrayStart[i] = push_storage(a.data(), a.size()).offset;
      }
    }
    mesh.commands.push_back(frame.renderPasses[g_recorder.currentRenderPass].commands.size());
    push_draw_command(make_draw_command<gx::render>(draw));
  }
}

RacerTransform inverse_view(const float* m) {
  RacerTransform a{
      m[5]*m[10]-m[6]*m[9], m[2]*m[9]-m[1]*m[10], m[1]*m[6]-m[2]*m[5], 0,
      m[6]*m[8]-m[4]*m[10], m[0]*m[10]-m[2]*m[8], m[2]*m[4]-m[0]*m[6], 0,
      m[4]*m[9]-m[5]*m[8], m[1]*m[8]-m[0]*m[9], m[0]*m[5]-m[1]*m[4], 0};
  const float det = m[0]*a[0] + m[1]*a[4] + m[2]*a[8];
  for (auto& f : a) f /= det;
  for (size_t i = 0; i < 12; i += 4) a[i+3] = -(a[i]*m[3] + a[i+1]*m[7] + a[i+2]*m[11]);
  return a;
}

void finish_racers(RenderPass& pass) {
  static const bool audit = std::getenv("MKW100_TEST_BATCH_AUDIT") != nullptr;
  static const bool log = std::getenv("MKW100_TEST_BATCH_LOG") != nullptr;
  static uint32_t passes = 0;
  size_t submitted = 0, draws = 0, missing = 0;
  for (auto& [key, mesh] : sRacers) {
    if (mesh.commands.empty()) {
      missing += mesh.instances.size();
      mesh.instances.clear();
      continue;
    }
    if (!mesh.instances.empty()) {
      const auto bytes = mesh.instances.size() * sizeof(RacerTransform);
      if (!draw_space_available(0, 0, bytes, 1, 0)) {
        Log.warn("no storage for {} racer transforms", mesh.instances.size());
        missing += mesh.instances.size();
        mesh.instances.clear();
        mesh.commands.clear();
        continue;
      }
      const auto data = push_storage(reinterpret_cast<const uint8_t*>(mesh.instances.data()), bytes);
      for (const size_t index : mesh.commands) {
        auto& draw = inline_payload<gx::DrawData>(pass.commands[index].data.draw.payload.data());
        draw.immediateData.instanceBase = data.offset / sizeof(uint32_t) + 1;
        draw.instanceCount = static_cast<uint32_t>(mesh.instances.size());
      }
    }
    pass.requireReadyPipelines = true;
    submitted += mesh.instances.size();
    draws += mesh.commands.size();
    mesh.commands.clear();
    mesh.instances.clear();
  }
  static uint32_t incomplete = 0;
  const bool tell = missing != 0 && (++incomplete & (incomplete - 1)) == 0;
  if (tell || (missing != 0 && audit) || (submitted && (audit || (log && ++passes % 60 == 0))))
    Log.info("racer pass: {} model instances in {} gpu draws, {} without a mesh; {} KiB of meshes on the card, {} parts copied",
             submitted, draws, missing, (sMeshUsed[0] + sMeshUsed[1] + sMeshUsed[2]) >> 10, sCopiedParts);
  sCopiedParts = 0;
}

void enqueue_pass(FramePacket& frame, uint32_t passIndex) {
  finish_racers(frame.renderPasses[passIndex]);
  seal_pass(frame, passIndex);
  auto& pass = frame.renderPasses[passIndex];
  pass.captureDepthSnapshot = pass.captureDepthSnapshot && depth_peek::claim_snapshot();
  frame.needsNativePose |= pass.captureDepthSnapshot;
  const auto opIndex = static_cast<uint32_t>(frame.ops.size());
  frame.ops.emplace_back(capture_frame_op(frame, FrameOpType::RenderPass, passIndex));
  enqueue_op(frame, opIndex);
}
} // namespace

namespace detail {

bool capturing_racer() { return sCapturing && sRaceEpoch; }
void racer_config(const gx::PipelineConfig& config) { sCurrentConfig = &config; }

void racer_model(uint32_t action, uint32_t key, const float* view) {
  if (action == 0) {
    sCapturing = nullptr;
    sRacers.clear();
    if (sRaceEpoch != key) {
      const std::lock_guard lock(sSnapshotLock);
      sSnapshots.clear();
      sRaceEpoch = key;
      // The next race's meshes go where this one's were, unless the frame being recorded still draws those.
      if (g_recorder.active() && g_recorder.frame().frameId != sMeshFrame) sMeshUsed = {};
    }
  } else if (action == 1) {
    sVertices.bytes.clear();
    sIndices.bytes.clear();
    sUniforms.bytes.clear();
    sCapturing = &sRacers[key];
    sCapturing->inverse = inverse_view(view);
    sCapturing->instances.push_back({1,0,0,0, 0,1,0,0, 0,0,1,0});
  } else if (action == 2) {
    if (sCapturing && sRaceEpoch) save_racer(key, *sCapturing);
    sCapturing = nullptr;
  } else if (action == 3 || action == 4) {
    auto& mesh = sRacers[key];
    if (mesh.commands.empty()) replay_racer(key, mesh);
    const auto& inv = mesh.inverse;
    auto& transform = mesh.instances.emplace_back();
    for (size_t i = 0; i < 12; i += 4) {
      for (size_t j = 0; j < 4; ++j)
        transform[i+j] = view[i]*inv[j] + view[i+1]*inv[j+4] + view[i+2]*inv[j+8];
      transform[i+3] += view[i+3];
    }
  }
}

void begin_recording(FramePacket& packet, size_t frameSlot) {
  sCapturing = nullptr;
  sRacers.clear();
  CHECK(!g_recorder.active(), "A recording session is already active");
  if (g_recorder.normalRequested && webgpu::enable_normal_buffer()) {
    g_recorder.normalRequested = false;
  }
  g_recorder.packet = &packet;
  g_recorder.frameSlot = frameSlot;
  g_passSnapshotPools[frameSlot].used = 0;
  g_recorder.drawCallCount = 0;
  g_recorder.mergedDrawCallCount = 0;
  g_recorder.suspendedEfbPass.reset();

  current_render_passes().emplace_back();
  auto& pass = current_render_passes()[0];
  pass.label = pass_label("EFB");
  set_efb_targets(pass);
  pass.colorAttachments[SceneColorAttachmentIndex].clearValue = gx::g_gxState.clearColor;
  pass.clearDepthValue = gx::clear_depth_value();
  g_recorder.currentRenderPass = 0;
  g_recorder.cachedViewport = gx::mapped_render_viewport();
  g_recorder.cachedScissor = gx::mapped_render_scissor();
  push_command(CommandType::SetViewport, Command::Data{.setViewport = g_recorder.cachedViewport});
  push_command(CommandType::SetScissor, Command::Data{.setScissor = g_recorder.cachedScissor});
}

std::optional<uint32_t> StagedRegion::reserve(size_t size, size_t alignment, size_t spare) {
  const size_t begin = AURORA_ALIGN(m_region.size, alignment);
  const size_t end = begin + size;
  if (end + spare > m_region.capacity) {
    return std::nullopt;
  }
  // Threads that write must find all the chunks there.
  if (!ensure_region_chunks(m_region, end)) {
    return std::nullopt;
  }
  m_region.size = end;
  return static_cast<uint32_t>(begin);
}

void StagedRegion::write(size_t offset, const void* data, size_t size) noexcept {
  if (size == 0 || data == nullptr) {
    return;
  }
  copy_into(m_region, offset, static_cast<const uint8_t*>(data), size);
}

RecordedFrame end_recording() {
  CHECK(g_recorder.active(), "No active recording session");
  AURORA_ASSERT(!g_recorder.inOffscreen, "end_frame called while offscreen rendering is active");
  AURORA_ASSERT(g_recorder.currentRenderPass == UINT32_MAX,
                "end_frame called before finish finalized the current render pass");
  auto& frame = g_recorder.frame();
  frame.stats.drawCallCount = g_recorder.drawCallCount;
  frame.stats.mergedDrawCallCount = g_recorder.mergedDrawCallCount;
  frame.stats.lastVertSize = frame.verts.size;
  frame.stats.lastUniformSize = frame.uniforms.size;
  frame.stats.lastIndexSize = frame.indices.size;
  frame.stats.lastStorageSize = frame.storage.size;

  for (auto& array : gx::g_gxState.arrays) {
    array.cachedRange = {};
  }
#if defined(AURORA_GFX_DEBUG_GROUPS)
  if (!g_recorder.debugGroupStack.empty()) {
    for (auto& item : std::ranges::reverse_view(g_recorder.debugGroupStack)) {
      Log.warn("Debug group was not popped at end of frame: {}", item);
    }
    g_recorder.debugGroupStack.clear();
  }
#endif
  const RecordedFrame recorded{.packet = g_recorder.packet, .frameSlot = g_recorder.frameSlot};
  g_recorder.packet = nullptr;
  g_recorder.frameSlot = 0;
  g_offscreenCache.end_frame();
  TracyPlot("aurora: offscreenCacheBytes", static_cast<int64_t>(g_offscreenCache.cached_bytes()));
  TracyPlot("aurora: offscreenCacheEntries", static_cast<int64_t>(g_offscreenCache.cached_count()));
  return recorded;
}

void shutdown_recording() {
  {
    const std::lock_guard lock(sSnapshotLock);
    sSnapshots.clear();
    sRaceEpoch = 0;
    sMeshUsed = {};
    sMeshFrame = UINT64_MAX;
  }
  for (auto& pool : g_passSnapshotPools) {
    pool = {};
  }
  g_recorder.currentRenderPass = UINT32_MAX;
  g_offscreenCache.clear();
  g_recorder.offscreenColor = {};
  g_recorder.offscreenDepth = {};
  g_recorder.suspendedEfbPass.reset();
  g_recorder.inOffscreen = false;
  g_recorder.packet = nullptr;
  g_recorder.frameSlot = 0;
  g_recorder.suppressRenderWorker = false;
  g_recorder.normalRequested = false;
}

namespace testing {

void suppress_render_worker(bool suppress) noexcept { g_recorder.suppressRenderWorker = suppress; }

void seed_offscreen_cache(uint32_t width, uint32_t height, wgpu::TextureFormat colorFormat,
                          wgpu::TextureFormat depthFormat) {
  const wgpu::Extent3D size{width, height, 1};
  const OffscreenCacheEntry entry{
      .color = {.size = size, .format = colorFormat},
      .depth = {.size = size, .format = depthFormat},
  };
  g_offscreenCache.insert({width, height, colorFormat, depthFormat}, entry, entry.size_bytes());
}

OffscreenCacheStats offscreen_cache_stats() noexcept {
  return {.bytes = g_offscreenCache.cached_bytes(), .entries = g_offscreenCache.cached_count()};
}

bool is_offscreen_cached(uint32_t width, uint32_t height, wgpu::TextureFormat colorFormat,
                         wgpu::TextureFormat depthFormat) {
  return g_offscreenCache.contains({width, height, colorFormat, depthFormat});
}

} // namespace testing

void increment_merged_draw_count(uint32_t count) noexcept {
  if (g_recorder.active()) {
    g_recorder.mergedDrawCallCount += count;
  }
}

} // namespace detail

uint8_t* map_texture_upload(uint32_t bytesPerRow, uint32_t rowsPerImage, wgpu::TexelCopyTextureInfo tex,
                            wgpu::Extent3D size) {
  if (g_recorder.currentRenderPass != UINT32_MAX) {
    AURORA_ASSERT(!current_render_passes()[g_recorder.currentRenderPass].sealed,
                  "Attempted to append texture upload to sealed render pass {}", g_recorder.currentRenderPass);
  }
  auto& frame = current_frame_packet();
  // For CopyBufferToTexture, we need an alignment of 256 per row (see Dawn kTextureBytesPerRowAlignment)
  const uint32_t copyBytesPerRow = AURORA_ALIGN(bytesPerRow, 256);
  const size_t bytes = static_cast<size_t>(copyBytesPerRow) * rowsPerImage;
  if (frame.textureStaging.empty() || frame.textureStagingUsed + bytes > frame.textureStaging.back().size) {
    if (add_staging_buffer(frame.textureStaging, bytes) == nullptr) {
      auto& stats = resources().stats;
      ++stats.totalSpilledUploads;
      stats.totalSpilledBytes += bytes;
      return upload_scratch(bytes);
    }
    frame.textureStagingUsed = 0;
  }
  const auto& staging = frame.textureStaging.back();
  const size_t offset = frame.textureStagingUsed;
  frame.textureStagingUsed += bytes;
  frame.stats.lastTextureUploadSize += static_cast<uint32_t>(bytes);
  frame.textureUploads.push_back({
      .src =
          {
              .layout = {.offset = offset, .bytesPerRow = copyBytesPerRow, .rowsPerImage = rowsPerImage},
              .buffer = staging.buffer,
          },
      .dst = std::move(tex),
      .size = size,
  });
  return staging.data + offset;
}

void queue_texture_upload_data(const uint8_t* data, uint32_t bytesPerRow, uint32_t rowsPerImage,
                               wgpu::TexelCopyTextureInfo tex, wgpu::Extent3D size) {
  uint8_t* dst = map_texture_upload(bytesPerRow, rowsPerImage, std::move(tex), size);
  if (dst == nullptr) {
    return;
  }
  for (uint32_t row = 0; row < rowsPerImage; ++row) {
    std::memcpy(dst, data, bytesPerRow);
    data += bytesPerRow;
    dst += AURORA_ALIGN(bytesPerRow, 256);
  }
}

void queue_texture_copy(wgpu::TexelCopyTextureInfo src, wgpu::TexelCopyTextureInfo dst, wgpu::Extent3D size) {
  ZoneScoped;
  auto& frame = current_frame_packet();
  if (g_recorder.currentRenderPass != UINT32_MAX) {
    enqueue_pass(frame, g_recorder.currentRenderPass);
    g_recorder.currentRenderPass = UINT32_MAX;
  }

  const auto copyIndex = static_cast<uint32_t>(frame.textureCopies.size());
  frame.textureCopies.emplace_back(TextureCopy{
      .src = std::move(src),
      .dst = std::move(dst),
      .size = size,
  });
  const auto opIndex = static_cast<uint32_t>(frame.ops.size());
  frame.ops.emplace_back(capture_frame_op(frame, FrameOpType::TextureCopy, copyIndex));
  enqueue_op(frame, opIndex);
}

void begin_color_pass(const ColorPassDescriptor& desc) {
  ZoneScoped;
  auto& frame = current_frame_packet();
  if (g_recorder.currentRenderPass != UINT32_MAX) {
    enqueue_pass(frame, g_recorder.currentRenderPass);
  }

  RenderPass pass{
      .label = desc.label != nullptr ? desc.label : "",
      .depthStencilView = desc.depthStencilView,
      .depthStencilFormat = desc.depthStencilFormat,
      .msaaSamples = desc.sampleCount,
      .clearDepthValue = desc.depthClearValue,
      .depthLoadOp = desc.depthLoadOp,
      .depthStoreOp = desc.depthStoreOp,
      .stencilLoadOp = desc.stencilLoadOp,
      .stencilStoreOp = desc.stencilStoreOp,
      .stencilClearValue = desc.stencilClearValue,
      .clearDepth = desc.depthLoadOp == wgpu::LoadOp::Clear,
      .hasDepth = desc.hasDepth,
      .hasStencil = desc.hasStencil,
  };
  set_single_color_target(pass, desc.colorFormat, desc.targetSize, desc.colorView, desc.resolveView);
  auto& color = pass.colorAttachments[SceneColorAttachmentIndex];
  color.clearValue = {
      static_cast<float>(desc.clearColor.r),
      static_cast<float>(desc.clearColor.g),
      static_cast<float>(desc.clearColor.b),
      static_cast<float>(desc.clearColor.a),
  };
  color.loadOp = desc.colorLoadOp;
  color.storeOp = desc.colorStoreOp;
  color.clear = desc.colorLoadOp == wgpu::LoadOp::Clear;
  pass.commands.reserve(128);
  frame.renderPasses.emplace_back(std::move(pass));
  g_recorder.currentRenderPass = static_cast<uint32_t>(frame.renderPasses.size() - 1);

  g_recorder.cachedViewport = {
      0.f, 0.f, static_cast<float>(desc.targetSize.width), static_cast<float>(desc.targetSize.height), 0.f, 1.f};
  g_recorder.cachedScissor = {0, 0, static_cast<int32_t>(desc.targetSize.width),
                              static_cast<int32_t>(desc.targetSize.height)};
  push_command(CommandType::SetViewport, Command::Data{.setViewport = g_recorder.cachedViewport});
  push_command(CommandType::SetScissor, Command::Data{.setScissor = g_recorder.cachedScissor});
}

void end_color_pass() {
  ZoneScoped;
  if (g_recorder.currentRenderPass == UINT32_MAX) {
    return;
  }
  enqueue_pass(current_frame_packet(), g_recorder.currentRenderPass);
  g_recorder.currentRenderPass = UINT32_MAX;
}

template <>
gx::DrawData* get_last_draw_command() {
  if (g_recorder.currentRenderPass >= current_render_passes().size()) {
    return nullptr;
  }
  auto& last = current_render_passes()[g_recorder.currentRenderPass].commands.back();
  if (last.type != CommandType::Draw || last.data.draw.encoder != encode_draw<gx::render, gx::DrawData>) {
    return nullptr;
  }
  return &inline_payload<gx::DrawData>(last.data.draw.payload.data());
}

Vec2<uint32_t> get_render_target_size() noexcept {
  if (g_recorder.currentRenderPass < current_render_passes().size()) {
    const auto& size =
        current_render_passes()[g_recorder.currentRenderPass].colorAttachments[SceneColorAttachmentIndex].size;
    return {size.width, size.height};
  }
  const auto windowSize = window::get_window_size();
  return {windowSize.fb_width, windowSize.fb_height};
}

void set_viewport(const Viewport& cmd) noexcept {
  if (cmd != g_recorder.cachedViewport) {
    push_command(CommandType::SetViewport, Command::Data{.setViewport = cmd});
    g_recorder.cachedViewport = cmd;
  }
}

void set_scissor(const ClipRect& cmd) noexcept {
  if (cmd != g_recorder.cachedScissor) {
    push_command(CommandType::SetScissor, Command::Data{.setScissor = cmd});
    g_recorder.cachedScissor = cmd;
  }
}

template <>
void push_draw_command(clear::DrawData data) {
  push_draw_command(make_draw_command<clear::render>(data));
}

template <>
PipelineRef pipeline_ref(const clear::PipelineConfig& config) {
  return find_pipeline(config, get_render_target_layout(), gx::g_gxState.drawsBlocking);
}

void resolve_pass_into(TextureHandle texture, ClipRect rect, bool clearColor, bool clearAlpha, bool clearDepth,
                       Vec4<float> clearColorValue, float clearDepthValue, GXTexFmt resolveFormat,
                       GXPixelFmt sourceFormat, const ResolveOptions& options) {
  // Resolve current render pass
  auto& prevPass = current_render_passes()[g_recorder.currentRenderPass];
  prevPass.requireReadyPipelines |= options.persistent;
  prevPass.resolveTarget = std::move(texture);
  prevPass.resolveRect = rect;
  prevPass.resolveFormat = resolveFormat;
  prevPass.resolveSourceFormat = sourceFormat;
  const auto srcW = static_cast<float>(prevPass.colorAttachments[SceneColorAttachmentIndex].size.width);
  const auto srcH = static_cast<float>(prevPass.colorAttachments[SceneColorAttachmentIndex].size.height);
  const auto& filter = options.copyFilter;
  prevPass.resolveCopyFilterActive = filter[0] != 0 || filter[1] != 64 || filter[2] != 0;
  // The copy clamp pins every filter tap to the first or last source row; without it a filtered
  // copy at internal resolution samples an unrelated EFB row as a visible border.
  const float clampTopPixels = options.clampTop ? static_cast<float>(rect.y) : 0.f;
  const float clampBottomPixels = options.clampBottom ? static_cast<float>(rect.y + rect.height) : srcH;
  const tex_copy_conv::Uniforms uniforms{
      .offset = {static_cast<float>(rect.x) / srcW, static_cast<float>(rect.y) / srcH},
      .scale = {static_cast<float>(rect.width) / srcW, static_cast<float>(rect.height) / srcH},
      .copyFilter = {static_cast<float>(filter[0]), static_cast<float>(filter[1]), static_cast<float>(filter[2]),
                     prevPass.resolveCopyFilterActive ? 1.f : 0.f},
      .flags = {gx::efb_has_alpha(sourceFormat) ? 0.f : 1.f, std::max(options.copyFilterRowStride, 1.f),
                (clampTopPixels + 0.5f) / srcH, (clampBottomPixels - 0.5f) / srcH},
  };
  prevPass.resolveUniformRange = push_uniform(uniforms);
  enqueue_pass(current_frame_packet(), g_recorder.currentRenderPass);

  // Populate new render pass from previous
  const auto msaaSamples = prevPass.msaaSamples;
  const auto& targetSize = prevPass.colorAttachments[SceneColorAttachmentIndex].size;
  const auto left = std::clamp<int32_t>(rect.x, 0, static_cast<int32_t>(targetSize.width));
  const auto top = std::clamp<int32_t>(rect.y, 0, static_cast<int32_t>(targetSize.height));
  const auto right = std::clamp<int32_t>(rect.x + rect.width, left, static_cast<int32_t>(targetSize.width));
  const auto bottom = std::clamp<int32_t>(rect.y + rect.height, top, static_cast<int32_t>(targetSize.height));
  const ClipRect clearRect{.x = left, .y = top, .width = right - left, .height = bottom - top};
  const bool fullTarget = left == 0 && top == 0 && right == targetSize.width && bottom == targetSize.height;
  RenderPass newPass{
      .label = pass_label(g_recorder.inOffscreen ? "Offscreen" : "EFB"),
      .colorAttachments = prevPass.colorAttachments,
      .colorAttachmentCount = prevPass.colorAttachmentCount,
      .depthStencilView = prevPass.depthStencilView,
      .depthStencilFormat = prevPass.depthStencilFormat,
      .copySourceTexture = prevPass.copySourceTexture,
      .copySourceView = prevPass.copySourceView,
      .copySourceDepthView = prevPass.copySourceDepthView,
      .copySourceNormalTexture = prevPass.copySourceNormalTexture,
      .msaaSamples = msaaSamples,
      .clearDepthValue = clearDepthValue,
      .clearDepth = clearDepth && fullTarget,
      .hasDepth = prevPass.hasDepth,
      .hasStencil = prevPass.hasStencil,
      .requireReadyPipelines = g_recorder.inOffscreen,
  };
  const bool fullColorClear = clearColor && clearAlpha && fullTarget;
  for (uint32_t i = 0; i < newPass.colorAttachmentCount; ++i) {
    auto& color = newPass.colorAttachments[i];
    color.loadOp = wgpu::LoadOp::Undefined;
    if (color.semantic == ColorAttachmentSemantic::Normal && clearDepth && fullTarget) {
      color.clear = true;
    } else {
      color.clear = false;
    }
  }
  if (fullColorClear) {
    auto& sceneColor = newPass.colorAttachments[SceneColorAttachmentIndex];
    sceneColor.clear = true;
    sceneColor.clearValue = clearColorValue;
  }
  newPass.commands.reserve(2048);
  current_render_passes().emplace_back(std::move(newPass));
  ++g_recorder.currentRenderPass;

  const bool drawClearColor = clearColor && !fullColorClear;
  const bool drawClearAlpha = clearAlpha && !fullColorClear;
  const bool drawClearDepth = clearDepth && !fullTarget;
  if (clearRect.width > 0 && clearRect.height > 0 && (drawClearColor || drawClearAlpha || drawClearDepth)) {
    // If we're only clearing a portion of the render target (or only one of color/alpha), perform a clear draw
    push_draw_command(clear::DrawData{
        .pipeline = pipeline_ref(clear::PipelineConfig{
            .clearColor = drawClearColor,
            .clearAlpha = drawClearAlpha,
            .clearDepth = drawClearDepth,
        }),
        .color =
            wgpu::Color{
                .r = clearColorValue.x(),
                .g = clearColorValue.y(),
                .b = clearColorValue.z(),
                .a = clearColorValue.w(),
            },
        .depth = clearDepthValue,
        .rect = clearRect,
    });
  }
  push_command(CommandType::SetViewport, Command::Data{.setViewport = g_recorder.cachedViewport});
  push_command(CommandType::SetScissor, Command::Data{.setScissor = g_recorder.cachedScissor});
}

void queue_palette_conv(tex_palette_conv::ConvRequest req) {
  auto& renderPass = current_render_passes()[g_recorder.currentRenderPass];
  AURORA_ASSERT(!renderPass.sealed, "Attempted to append palette conversion to sealed render pass {}",
                g_recorder.currentRenderPass);
  renderPass.paletteConvs.push_back(std::move(req));
}

bool is_offscreen() noexcept { return g_recorder.inOffscreen; }

bool has_normal_attachment() noexcept {
  CHECK(g_recorder.currentRenderPass != UINT32_MAX, "has_normal_attachment called outside of a frame");
  const auto& pass = current_render_passes()[g_recorder.currentRenderPass];
  for (uint32_t i = 0; i < pass.colorAttachmentCount; ++i) {
    if (pass.colorAttachments[i].semantic == ColorAttachmentSemantic::Normal) {
      return true;
    }
  }
  return false;
}

RenderTargetLayout get_render_target_layout() noexcept {
  CHECK(g_recorder.currentRenderPass != UINT32_MAX, "get_render_target_layout called outside of a frame");
  // Draws query this per draw, so keep the hashed key while the targets stay the same.
  auto layout = current_render_passes()[g_recorder.currentRenderPass].unkeyed_target_layout();
  if (g_recorder.cachedLayout.key == 0 || !same_render_targets(layout, g_recorder.cachedLayout)) {
    finalize_render_target_layout(layout);
    g_recorder.cachedLayout = layout;
  }
  return g_recorder.cachedLayout;
}

bool push_custom_draw(DrawTypeId type, const void* payload, size_t payloadSize) {
  if (type == InvalidDrawType) {
    Log.warn("push_custom_draw: invalid draw type");
    return false;
  }
  if (payloadSize > InlineDrawPayloadSize) {
    Log.warn("push_custom_draw: payload size {} exceeds inline payload size {}", payloadSize, InlineDrawPayloadSize);
    return false;
  }
  if (payloadSize > 0 && payload == nullptr) {
    Log.warn("push_custom_draw: non-zero payload size with null payload");
    return false;
  }
  if (!find_runtime_draw_type(type)) {
    Log.warn("push_custom_draw: unregistered draw type {:#x}", type);
    return false;
  }

  gx::fifo::drain();

  if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX) {
    Log.warn("push_custom_draw: called outside an active render pass");
    return false;
  }

  CustomDrawCommand draw{};
  draw.type = type;
  draw.payloadSize = static_cast<uint32_t>(payloadSize);
  if (payloadSize > 0) {
    std::memcpy(draw.payload.data(), payload, payloadSize);
  }
  push_command(CommandType::CustomDraw, Command::Data{.customDraw = draw});
  ++g_recorder.drawCallCount;
  return true;
}

void begin_offscreen(uint32_t width, uint32_t height) {
  ZoneScoped;
  AURORA_ASSERT(width != 0 && height != 0, "begin_offscreen requires nonzero dimensions ({}x{})", width, height);
  AURORA_ASSERT(g_recorder.active() && g_recorder.currentRenderPass != UINT32_MAX,
                "begin_offscreen called outside of an active recording frame");

  if (g_recorder.inOffscreen) {
    finish_current_offscreen();
  } else {
    suspend_efb();
  }
  start_offscreen(width, height);
}

void end_offscreen() {
  ZoneScoped;
  finish_current_offscreen();
  restore_efb();
}

bool create_pass(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0) {
    Log.warn("create_pass: invalid size {}x{}", width, height);
    return false;
  }

  gx::fifo::drain();

  if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX) {
    Log.warn("create_pass: called outside an active render pass");
    return false;
  }
  if (g_recorder.inOffscreen) {
    Log.warn("create_pass: an offscreen pass is already active (nesting is unsupported)");
    return false;
  }

  begin_offscreen(width, height);
  return true;
}

bool resolve_pass(const ResolveDesc& desc, ResolvedTargets& out) {
  out = {};
  gx::fifo::drain();

  if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX) {
    Log.warn("resolve_pass: called outside an active render pass");
    return false;
  }

  bool wantDepth = desc.depth;
  if (wantDepth && !tex_copy_conv::snapshot_depth_supported()) {
    Log.warn("resolve_pass: depth snapshots are unsupported on this device");
    wantDepth = false;
  }

  auto& prevPass = current_render_passes()[g_recorder.currentRenderPass];
  const uint32_t width = prevPass.colorAttachments[SceneColorAttachmentIndex].size.width;
  const uint32_t height = prevPass.colorAttachments[SceneColorAttachmentIndex].size.height;
  const bool wantNormal = desc.normal && prevPass.copySourceNormalTexture;
  if (desc.normal && !g_recorder.inOffscreen && !webgpu::g_graphicsConfig.normalBuffer && webgpu::g_hasCoreFeatures &&
      webgpu::g_graphicsConfig.msaaSamples == 1) {
    g_recorder.normalRequested = true;
  }
  // Requesting no snapshots is a plain pass break (or offscreen close, discarding its output).
  if (desc.color || wantDepth || wantNormal) {
    auto& entry = acquire_pass_snapshot(width, height, desc.color, wantDepth, wantNormal);
    if (desc.color) {
      prevPass.snapshotColorDst = entry.color.texture;
      out.colorTexture = entry.color.texture;
      out.color = entry.color.view;
      out.colorFormat = entry.color.format;
    }
    if (wantDepth) {
      prevPass.snapshotDepthDst = entry.depth.view;
      out.depthTexture = entry.depth.texture;
      out.depth = entry.depth.view;
    }
    if (wantNormal) {
      prevPass.snapshotNormalDst = entry.normal.texture;
      out.normalTexture = entry.normal.texture;
      out.normal = entry.normal.view;
    }
  }
  out.width = width;
  out.height = height;

  if (g_recorder.inOffscreen) {
    // Seal the offscreen pass and resume the EFB.
    end_offscreen();
    return true;
  }

  // Seal the current EFB pass and continue on a new one that loads the existing contents.
  // EFB writes persist into the loading continuation, so content keeps the pass alive even
  // without a consumer.
  prevPass.discardable = !prevPass.has_consumer() && !prevPass.has_content();
  enqueue_pass(current_frame_packet(), g_recorder.currentRenderPass);
  resume_efb_pass_loading(prevPass);
  return true;
}

ReadbackCapture readback_capture() noexcept {
  if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX) {
    return {};
  }
  const auto& pass = current_render_passes()[g_recorder.currentRenderPass];
  const auto& size = pass.colorAttachments[SceneColorAttachmentIndex].size;
  return {
      .active = true,
      .offscreen = g_recorder.inOffscreen,
      .width = size.width,
      .height = size.height,
  };
}

bool push_readback_op(std::shared_ptr<readback::Job> job, bool efbSource) {
  if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX || !job) {
    return false;
  }
  auto& frame = current_frame_packet();
  if (efbSource) {
    if (g_recorder.inOffscreen) {
      return false;
    }
    auto& pass = current_render_passes()[g_recorder.currentRenderPass];
    job->depthView = pass.copySourceDepthView;
    job->colorView = pass.copySourceView;
    if (pass.has_content()) {
      pass.discardable = !pass.has_consumer() && !pass.has_content();
      enqueue_pass(frame, g_recorder.currentRenderPass);
      resume_efb_pass_loading(pass);
    }
  }
  const auto taskIndex = static_cast<uint32_t>(frame.readbackTasks.size());
  frame.readbackTasks.emplace_back(ReadbackTask{.job = std::move(job)});
  const auto opIndex = static_cast<uint32_t>(frame.ops.size());
  frame.ops.emplace_back(capture_frame_op(frame, FrameOpType::Readback, taskIndex));
  enqueue_op(frame, opIndex);
  return true;
}

bool push_encoder_task(EncoderTaskId type, const void* payload, size_t payloadSize) {
	gx::fifo::drain();
	return push_encoder_task_from_fifo(type, payload, payloadSize);
}

bool queue_draw_sync(uint16_t token, void (*callback)(uint16_t)) {
	if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX || g_recorder.inOffscreen) {
		return false;
	}

	const auto& pass = current_render_passes()[g_recorder.currentRenderPass];
	const bool queued = color_peek::queue(pass.copySourceTexture, pass.copySourceDepthView, pass.msaaSamples, token, callback);
	if (queued) current_frame_packet().needsNativePose = true;
	return queued;
}

bool push_encoder_task_from_fifo(EncoderTaskId type, const void* payload, size_t payloadSize) {
  if (type == InvalidEncoderTask) {
    Log.warn("push_encoder_task: invalid encoder task type");
    return false;
  }
  if (payloadSize > InlineDrawPayloadSize) {
    Log.warn("push_encoder_task: payload size {} exceeds inline payload size {}", payloadSize, InlineDrawPayloadSize);
    return false;
  }
  if (payloadSize > 0 && payload == nullptr) {
    Log.warn("push_encoder_task: non-zero payload size with null payload");
    return false;
  }
  if (!find_runtime_encoder_task_type(type)) {
    Log.warn("push_encoder_task: unregistered encoder task type {:#x}", type);
    return false;
  }

  if (!g_recorder.active() || g_recorder.currentRenderPass == UINT32_MAX) {
    Log.warn("push_encoder_task: called outside an active render pass");
    return false;
  }
  if (g_recorder.inOffscreen) {
    Log.warn("push_encoder_task: unsupported while an offscreen pass is active");
    return false;
  }

  // Seal the current EFB pass, record the task between it and a continuation
  // pass that loads the existing contents. EFB writes persist into the continuation, so
  // content keeps the sealed pass alive even without a consumer.
  auto& frame = current_frame_packet();
  auto& prevPass = current_render_passes()[g_recorder.currentRenderPass];
  prevPass.discardable = !prevPass.has_consumer() && !prevPass.has_content();
  enqueue_pass(frame, g_recorder.currentRenderPass);

  const auto taskIndex = static_cast<uint32_t>(frame.encoderTasks.size());
  auto& task = frame.encoderTasks.emplace_back(EncoderTask{.type = type});
  task.payloadSize = static_cast<uint32_t>(payloadSize);
  if (payloadSize > 0) {
    std::memcpy(task.payload.data(), payload, payloadSize);
  }
  const auto opIndex = static_cast<uint32_t>(frame.ops.size());
  frame.ops.emplace_back(capture_frame_op(frame, FrameOpType::EncoderTask, taskIndex));
  enqueue_op(frame, opIndex);

  resume_efb_pass_loading(prevPass);
  return true;
}

template <>
void push_draw_command(gx::DrawData data) {
  if (sCapturing && data.instanceCount == 1 && g_recorder.currentRenderPass < current_render_passes().size()) {
    sCapturing->commands.push_back(current_render_passes()[g_recorder.currentRenderPass].commands.size());
    if (sRaceEpoch && sCurrentConfig && !sCurrentConfig->shaderConfig.fogRangeEnabled) {
      auto& part = sCapturing->parts.emplace_back();
      part.config = *sCurrentConfig;
      const auto& state = gx::g_gxState;
      for (size_t i = GX_VA_POS; i <= GX_VA_TEX7; ++i) {
        if (state.vtxDesc[i] != GX_INDEX8 && state.vtxDesc[i] != GX_INDEX16) continue;
        const auto& array = state.arrays[i];
        const auto* src = static_cast<const uint8_t*>(array.data);
        if (src && array.size) part.arrays[i - GX_VA_POS].assign(src, src + array.size);
      }
    }
  }
  push_draw_command(make_draw_command<gx::render>(data));
}

#ifdef AURORA_ENABLE_RMLUI
template <>
void push_draw_command(rmlui::DrawData data) {
  push_draw_command(make_draw_command<rmlui::render>(data));
}
#endif

template <>
PipelineRef pipeline_ref(const gx::PipelineConfig& config) {
  return find_pipeline(config, get_render_target_layout(), gx::g_gxState.drawsBlocking);
}

#ifdef AURORA_ENABLE_RMLUI
template <>
PipelineRef pipeline_ref(const rmlui::PipelineConfig& config) {
  return find_pipeline(config);
}
#endif

void finish() {
  ZoneScoped;
  if (!g_recorder.active()) {
    return;
  }
  AURORA_ASSERT(!g_recorder.inOffscreen, "finish called while offscreen rendering is active");
  if (g_recorder.currentRenderPass != UINT32_MAX) {
    auto& frame = current_frame_packet();
    std::ranges::fill(map_uniform(gx::MaxUniformSize).first, uint8_t{0});
    frame.renderPasses[g_recorder.currentRenderPass].captureDepthSnapshot = true;
    enqueue_pass(frame, g_recorder.currentRenderPass);
    g_recorder.currentRenderPass = UINT32_MAX;
  }
}

Range push_verts(const uint8_t* data, size_t length, size_t alignment) {
  ZoneScoped;
  if (!check_recording("push_verts")) {
    return {};
  }
  const auto range = push(current_frame_packet().verts, data, length, alignment);
  if (capturing_racer()) sVertices.append(range, data);
  return range;
}

Range push_indices(const uint8_t* data, size_t length, size_t alignment) {
  ZoneScoped;
  if (!check_recording("push_indices")) {
    return {};
  }
  const auto range = push(current_frame_packet().indices, data, length, alignment);
  if (capturing_racer()) sIndices.append(range, data);
  return range;
}

Range push_uniform(const uint8_t* data, size_t length) {
  ZoneScoped;
  if (!check_recording("push_uniform")) {
    return {};
  }
  const auto range = push(current_frame_packet().uniforms, data, length, resources().limits.minUniformBufferOffsetAlignment);
  if (capturing_racer()) sUniforms.append(range, data);
  return range;
}

std::pair<std::span<uint8_t>, Range> map_uniform(size_t length) {
  if (!check_recording("map_uniform")) {
    return {};
  }
  static_assert(gx::MaxUniformSize <= StagingChunkSize);
  auto& uniforms = current_frame_packet().uniforms;
  const size_t begin = contiguous_begin(uniforms, length, resources().limits.minUniformBufferOffsetAlignment);
  const size_t end = begin + length;
  AURORA_ASSERT(length <= StagingChunkSize && end <= uniforms.capacity, "Uniform staging overflow: {} of {} bytes", end,
                uniforms.capacity);
  if (length == 0) {
    uniforms.size = end;
    return {std::span<uint8_t>{}, Range{static_cast<uint32_t>(begin), 0}};
  }
  if (!ensure_region_chunks(uniforms, end)) {
    return {};
  }
  uniforms.size = end;
  return {std::span{uniforms.chunks[begin / StagingChunkSize].data + begin % StagingChunkSize, length},
          Range{static_cast<uint32_t>(begin), static_cast<uint32_t>(length)}};
}

// Whether `length` bytes fit after padding the region to `alignment`. A region is as big as its device buffer and
// cannot grow, so filling it past capacity would abort the process.
static bool region_fits(const StagingRegion& region, size_t length, size_t alignment) noexcept {
  return AURORA_ALIGN(region.size, alignment) + length <= region.capacity;
}

bool draw_space_available(size_t vertBytes, size_t indexBytes, size_t storageBytes, size_t storageAllocations,
                          size_t uniformBytes) noexcept {
  if (!g_recorder.active()) {
    // The push helpers reject the draw themselves outside a recording.
    return true;
  }
  const auto& frame = current_frame_packet();
  const auto& limits = resources().limits;
  const size_t storageAlignment = limits.minStorageBufferOffsetAlignment;
  const size_t uniformBegin = contiguous_begin(frame.uniforms, uniformBytes, limits.minUniformBufferOffsetAlignment);
  return region_fits(frame.verts, vertBytes, 4) && region_fits(frame.indices, indexBytes, 4) &&
         region_fits(frame.storage, storageBytes + storageAllocations * storageAlignment, storageAlignment) &&
         uniformBegin + uniformBytes <= frame.uniforms.capacity;
}

Range push_storage(const uint8_t* data, size_t length) {
  ZoneScoped;
  if (!check_recording("push_storage")) {
    return {};
  }
  auto& frame = current_frame_packet();
  auto range = push(frame.storage, data, length, resources().limits.minStorageBufferOffsetAlignment);
  range.offset += frame.storageBase;
  return range;
}

uint32_t align_uniform(uint32_t value) {
  return AURORA_ALIGN(value, detail::resources().limits.minUniformBufferOffsetAlignment);
}

void insert_debug_marker(std::string label) {
#if defined(AURORA_GFX_DEBUG_GROUPS)
  auto& markers = current_frame_packet().debugMarkers;
  const auto idx = markers.size();
  markers.emplace_back(std::move(label));
  push_command(CommandType::DebugMarker, {.debugMarkerIndex = idx});
#endif
}

void push_debug_group(std::string label) {
#if defined(AURORA_GFX_DEBUG_GROUPS)
  g_recorder.debugGroupStack.push_back(std::move(label));
#endif
}
} // namespace aurora::gfx

void push_debug_group(const char* label) {
#ifdef AURORA_GFX_DEBUG_GROUPS
  aurora::gfx::g_recorder.debugGroupStack.emplace_back(label);
#endif
}
void pop_debug_group() {
#ifdef AURORA_GFX_DEBUG_GROUPS
  if (aurora::gfx::g_recorder.debugGroupStack.empty()) {
    aurora::gfx::Log.error("Debug group stack underflowed!");
    return;
  }

  aurora::gfx::g_recorder.debugGroupStack.pop_back();
#endif
}
