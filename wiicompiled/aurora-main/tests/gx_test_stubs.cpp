// Stub implementations for renderer symbols that the GX/FIFO/command_processor code
// references but that live in the full renderer (gfx, gx.cpp, model/shader.cpp, etc.).
// These allow the test binary to link without pulling in WebGPU runtime.

#include "gx/gx.hpp"
#include "gfx/clear.hpp"
#include "gfx/depth_peek.hpp"
#include "gfx/frame_packet.hpp"
#include "gfx/presentation.hpp"
#include "gfx/resources.hpp"
#include "gfx/readback/gpu.hpp"
#include "gfx/recording.hpp"
#include "gfx/tex_copy_conv.hpp"
#include "gfx/tex_palette_conv.hpp"
#include "gfx/texture.hpp"
#include "gfx/texture_replacement.hpp"
#include "gx/pipeline.hpp"
#include "gx/frame_interpolation.hpp"
#include "gx/shader_info.hpp"
#include "gx/texture.hpp"
#include "internal.hpp"
#include "webgpu/gpu.hpp"

#include <absl/container/flat_hash_map.h>
#include <atomic>
#include <cstdio>
#include <fmt/format.h>
#if defined(MKW_GX_COPY_TESTING)
#include "gx_sync_support/copy_observation.h"
#endif

// --- aurora::g_config ---
namespace aurora {
AuroraConfig g_config{};
} // namespace aurora

// --- aurora::log_internal ---
namespace aurora {
void log_internal(AuroraLogLevel level, const char* module, const char* message, unsigned int len) noexcept {
  fprintf(stderr, "[%d] %s: %.*s\n", static_cast<int>(level), module, len, message);
}
} // namespace aurora

// --- fmt::formatter<AuroraLogLevel> ---
auto fmt::formatter<AuroraLogLevel>::format(AuroraLogLevel level, format_context& ctx) const
    -> format_context::iterator {
  return fmt::format_to(ctx.out(), "{}", static_cast<int>(level));
}

// --- GPU resources (default-constructed, not used in tests) ---
namespace aurora::gfx::detail {
void racer_config(const gx::PipelineConfig&) {}
bool capturing_racer() { return false; }
void racer_model(uint32_t, uint32_t, const float*) {}
Resources& resources() noexcept {
  static Resources resources;
  return resources;
}

void increment_merged_draw_count(uint32_t) noexcept {}
} // namespace aurora::gfx::detail

namespace aurora::webgpu {
GraphicsConfig g_graphicsConfig{};
bool g_dualSourceBlendingSupported = false;
} // namespace aurora::webgpu

// --- GXState ---
namespace aurora::gx {
GXState g_gxState{};
void set_viewport_policy(AuroraViewportPolicy policy) noexcept {}
} // namespace aurora::gx

namespace aurora::vi {
Vec2<uint32_t> configured_fb_size() noexcept { return {640, 480}; }
void configure(const GXRenderModeObj*) noexcept {}
} // namespace aurora::vi

// --- get_texture ---
namespace aurora::gx {
const gfx::TextureBind& get_texture(GXTexMapID id) noexcept { return g_gxState.textures[id]; }
namespace texture {
namespace {
absl::flat_hash_map<GXState::CopyTextureKey, GXState::CopyTextureRef> s_copyTextures;
uint64_t s_copyFrame = 0;
} // namespace

void invalidate_bindings() noexcept {}
void invalidate_sources() noexcept {}
uint64_t current_bind_generation() noexcept { return 1; }
GXState::CopyTextureRef resolve_copy_texture(const GXState::CopyTextureKey& key) noexcept {
  auto& ref = s_copyTextures[key];
  if (!ref.handle) {
    ref.handle = std::make_shared<gfx::TextureRef>(wgpu::Texture{}, wgpu::TextureView{}, wgpu::TextureView{},
                                                   wgpu::Extent3D{key.width, key.height, 1},
                                                   wgpu::TextureFormat::RGBA8Unorm, 1, key.format);
    ref.key = key;
  }
  if (ref.revision == 0 || s_copyFrame - ref.producedFrame > 3) {
    ref.consecutiveFrames = 0;
  } else if (s_copyFrame != ref.producedFrame) {
    ++ref.consecutiveFrames;
  }
  ref.producedFrame = s_copyFrame;
  ++ref.revision;
  g_gxState.copyTextures[key.dest] = ref;
  return ref;
}
void end_frame() noexcept { ++s_copyFrame; }
void shutdown() noexcept {
  s_copyTextures.clear();
  g_gxState.copyTextures.clear();
  s_copyFrame = 0;
}
} // namespace texture
void evict_texture_object(u32 texObjId) noexcept {
  for (auto& obj : g_gxState.loadedTextures) {
    if (obj.texObjId == texObjId) {
      obj.set_no_cache(true);
    }
  }
}
void evict_tlut_object(u32 tlutObjId) noexcept {
  for (auto& obj : g_gxState.loadedTluts) {
    if (obj.tlutObjId == tlutObjId) {
      obj.set_no_cache(true);
    }
  }
}
void evict_copy_texture(const void* dest) noexcept {
  g_gxState.copyTextures.erase(dest);
  absl::erase_if(texture::s_copyTextures, [dest](const auto& entry) { return entry.first.dest == dest; });
}
void shutdown() noexcept {}
Vec2<uint32_t> logical_fb_size() noexcept { return {640, 480}; }
gfx::Viewport map_logical_viewport(const gfx::Viewport& logicalViewport) noexcept { return logicalViewport; }
gfx::Viewport mapped_render_viewport() noexcept { return map_logical_viewport(g_gxState.logicalViewport); }
gfx::ClipRect map_logical_scissor(const gfx::ClipRect& logicalScissor) noexcept { return logicalScissor; }
void set_logical_viewport(const gfx::Viewport& viewport) noexcept {
  g_gxState.logicalViewport = viewport;
  set_render_viewport(map_logical_viewport(viewport));
}
void set_render_viewport(const gfx::Viewport& viewport) noexcept { g_gxState.renderViewport = viewport; }
void set_logical_scissor(const gfx::ClipRect& scissor) noexcept {
  g_gxState.logicalScissor = scissor;
  set_render_scissor(map_logical_scissor(scissor));
}
void set_render_scissor(const gfx::ClipRect& scissor) noexcept { g_gxState.renderScissor = scissor; }
namespace detail {
std::atomic_uint32_t g_frameInterpolationFps{0};
std::atomic_bool g_frameInterpolationRecording{false};
}
} // namespace aurora::gx
namespace aurora::gfx::testing {
std::vector<std::pair<uint64_t, size_t>> ownedQuads;
} // namespace aurora::gfx::testing
namespace aurora::gx {
FrameInterpolationDrawIdentity make_interpolation_draw_identity(HashType, HashType, HashType,
                                                                HashType) noexcept {
  return {};
}
uint32_t record_interpolation_draw(const InterpolatedDraw&, const InterpolatedUniformLayout&) noexcept { return 0; }
void extend_interpolation_draw(uint16_t, uint32_t) noexcept {}
std::vector<bool> g_testKeptCopies;
void note_interpolation_copy(bool kept, bool, bool) noexcept { g_testKeptCopies.push_back(kept); }
void record_interpolation_quad(uint64_t owner, std::span<const uint8_t> vertices, uint32_t) noexcept {
  gfx::testing::ownedQuads.emplace_back(owner, vertices.size());
}
} // namespace aurora::gx

// --- Shader/pipeline stubs ---
namespace aurora::gx {
uint32_t g_testPipelineBuildCount = 0;
void populate_pipeline_config(PipelineConfig& config, GXPrimitive primitive, GXVtxFmt fmt) noexcept {
  ++g_testPipelineBuildCount;
}
GXBindGroups build_bind_groups(const ShaderInfo& info) noexcept { return {}; }
ShaderInfo build_shader_info(const ShaderConfig& config) noexcept { return {}; }
gfx::Range build_uniform(const ShaderInfo& info) noexcept { return {.size = 1}; }
gfx::Range build_uniform(const ShaderInfo& info, const ShaderConfig&, ByteBuffer& scratch,
                         BlendedFields& fields) noexcept {
  fields = {};
  scratch.clear();
  scratch.append_zeroes(4096);
  return {.size = 1};
}
void resolve_sampled_textures(const ShaderInfo& info) noexcept {}
} // namespace aurora::gx

// --- Buffer push stubs ---
namespace aurora::gfx {
Range push_verts(const uint8_t* data, size_t length, size_t alignment) { return {}; }
bool draw_space_available(size_t vertBytes, size_t indexBytes, size_t storageBytes, size_t storageAllocations,
                          size_t uniformBytes) noexcept {
  return true;
}
namespace testing {
std::vector<uint8_t> uniformData;
std::vector<uint8_t> storageData;
std::vector<uint8_t> mergedIndices;
bool mergeDraws = false;
uint64_t guestGeneration = AURORA_GUEST_WRITE_UNTRACKED;
size_t generationSpan = 0;
} // namespace testing
static Range push_test_data(std::vector<uint8_t>& target, const uint8_t* data, size_t length) {
  const auto offset = static_cast<uint32_t>(target.size());
  if (data != nullptr && length != 0) {
    target.insert(target.end(), data, data + length);
  }
  return {offset, static_cast<uint32_t>(length)};
}
Range push_uniform(const uint8_t* data, size_t length) { return push_test_data(testing::uniformData, data, length); }
Range push_storage(const uint8_t* data, size_t length) { return push_test_data(testing::storageData, data, length); }
Range push_indices(const uint8_t* data, size_t length, size_t alignment) {
  return testing::mergeDraws ? push_test_data(testing::mergedIndices, data, length) : Range{};
}

Vec2<uint32_t> get_render_target_size() noexcept { return {640, 480}; }
void set_viewport(const Viewport& viewport) noexcept {}
void set_scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) noexcept {}
bool g_testNormalAttachment = false;
bool has_normal_attachment() noexcept { return g_testNormalAttachment; }
RenderTargetLayout get_render_target_layout() noexcept {
  RenderTargetLayout layout{
      .colorAttachmentCount = 1,
      .colorAttachments = {{{ColorAttachmentSemantic::SceneColor, wgpu::TextureFormat::RGBA8Unorm}}},
      .depthStencilFormat = wgpu::TextureFormat::Depth24Plus,
      .sampleCount = 1,
  };
  if (g_testNormalAttachment) {
    layout.colorAttachmentCount = 2;
    layout.colorAttachments[1] = {ColorAttachmentSemantic::Normal, wgpu::TextureFormat::RGB10A2Unorm};
  }
  detail::finalize_render_target_layout(layout);
  return layout;
}
} // namespace aurora::gfx

// --- Pipeline/draw command stubs ---
namespace aurora::gfx {
template <>
PipelineRef pipeline_ref<clear::PipelineConfig>(const clear::PipelineConfig& config) {
  return 0;
}
template <>
void push_draw_command<clear::DrawData>(clear::DrawData data) {
  // No-op
}
template <>
PipelineRef pipeline_ref<gx::PipelineConfig>(const gx::PipelineConfig& config) {
  return 0;
}
gx::DrawData g_testLastDraw{};
uint32_t g_testDrawCount = 0;
std::atomic<uint32_t> g_testProcessedDrawCount{0};

template <>
void push_draw_command<gx::DrawData>(gx::DrawData data) {
  g_testLastDraw = data;
  ++g_testDrawCount;
  g_testProcessedDrawCount.fetch_add(1, std::memory_order_release);
}
template <>
gx::DrawData* get_last_draw_command() {
  return testing::mergeDraws ? &g_testLastDraw : nullptr;
}
} // namespace aurora::gfx

// --- Guest write tracking ---
namespace aurora::gfx::presentation {
uint64_t guest_write_generation(const void*, size_t size) noexcept {
  testing::generationSpan = size;
  return testing::guestGeneration;
}
} // namespace aurora::gfx::presentation

// --- TextureBind::get_descriptor ---
namespace aurora::gfx {
wgpu::SamplerDescriptor TextureBind::get_descriptor() const noexcept { return wgpu::SamplerDescriptor{}; }
} // namespace aurora::gfx

// --- Texture creation/write/replacement stubs ---
namespace aurora::gfx {
TextureHandle new_static_texture_2d(uint32_t width, uint32_t height, uint32_t mips, u32 gxFormat,
                                    ArrayRef<uint8_t> data, bool tlut, const char* label) noexcept {
  return {};
}
TextureHandle new_dynamic_texture_2d(uint32_t width, uint32_t height, uint32_t mips, u32 gxFormat,
                                     const char* label) noexcept {
  return {};
}
TextureHandle new_render_texture(uint32_t width, uint32_t height, u32 gxFormat, const char* label) noexcept {
  return {};
}
TextureHandle new_conv_texture(uint32_t width, uint32_t height, u32 gxFormat, const char* label) noexcept { return {}; }
void write_texture(TextureRef& ref, ArrayRef<uint8_t> data) noexcept {}
void queue_texture_upload_data(const uint8_t* data, size_t length, uint32_t bytesPerRow, uint32_t rowsPerImage,
                               wgpu::TexelCopyTextureInfo tex, wgpu::Extent3D size) {}
void queue_palette_conv(tex_palette_conv::ConvRequest req) {}
namespace testing {
std::atomic<uint32_t> beginOffscreenCount{0};
std::atomic<uint32_t> endOffscreenCount{0};
std::atomic<uint32_t> resolvePassCount{0};
std::atomic<uint32_t> offscreenWidth{0};
std::atomic<uint32_t> offscreenHeight{0};
} // namespace testing

void resolve_pass_into(TextureHandle texture, ClipRect rect, bool clearColor, bool clearAlpha, bool clearDepth,
                       Vec4<float> clearColorValue, float clearDepthValue, GXTexFmt resolveFormat,
                       GXPixelFmt sourceFormat, const ResolveOptions& options) {
#if defined(MKW_GX_COPY_TESTING)
  testing::observe_copy(texture, rect, clearColor, clearAlpha, clearDepth, resolveFormat, options);
#endif
  testing::resolvePassCount.fetch_add(1, std::memory_order_release);
}
void begin_offscreen(uint32_t width, uint32_t height) {
  testing::offscreenWidth.store(width, std::memory_order_relaxed);
  testing::offscreenHeight.store(height, std::memory_order_relaxed);
  testing::beginOffscreenCount.fetch_add(1, std::memory_order_release);
}
void end_offscreen() { testing::endOffscreenCount.fetch_add(1, std::memory_order_release); }
bool is_offscreen() noexcept { return false; }
} // namespace aurora::gfx

namespace aurora::gfx::presentation {
void notify_guest_write(const void*, size_t) noexcept {}
}

// --- Readback recording hooks ---
namespace aurora::gfx {
namespace testing {
ReadbackCapture readbackCapture{.active = true, .width = 640, .height = 480};
std::vector<std::shared_ptr<readback::Job>> readbackJobs;
std::vector<bool> readbackJobEfb;
std::vector<uint32_t> readbackJobCopies;
std::vector<uint32_t> readbackJobDraws;
} // namespace testing

ReadbackCapture readback_capture() noexcept { return testing::readbackCapture; }
bool push_readback_op(std::shared_ptr<readback::Job> job, bool efbSource) {
  if (!testing::readbackCapture.active || (efbSource && testing::readbackCapture.offscreen)) {
    return false;
  }
  testing::readbackJobs.push_back(std::move(job));
  testing::readbackJobEfb.push_back(efbSource);
  testing::readbackJobCopies.push_back(testing::resolvePassCount.load(std::memory_order_acquire));
  testing::readbackJobDraws.push_back(g_testDrawCount);
  return true;
}
} // namespace aurora::gfx

namespace aurora::gfx::readback::gpu {
void initialize() {}
void shutdown() {}
void release_buffer(wgpu::Buffer, uint64_t) noexcept {}
} // namespace aurora::gfx::readback::gpu

namespace aurora::gfx::tex_copy_conv {
bool needs_conversion(GXTexFmt fmt) { return false; }
} // namespace aurora::gfx::tex_copy_conv

namespace aurora::gfx::tex_palette_conv {
void queue(ConvRequest req) {}
} // namespace aurora::gfx::tex_palette_conv

namespace aurora::gfx::texture_replacement {
u32 compute_texture_upload_size(const GXTexObj_& obj) noexcept { return 0; }
bool has_replacement(const GXTexObj_&) noexcept { return false; }
bool has_replacement(const GXTexObj_&, const GXTlutObj_&) noexcept { return false; }
} // namespace aurora::gfx::texture_replacement

// --- Window stub ---
#include "../lib/window.hpp"
namespace aurora::window {
AuroraWindowSize get_window_size() { return {640, 480, 640, 480, 640, 480, 1.0f}; }
void set_frame_buffer_aspect_fit(bool) {}
} // namespace aurora::window

// --- WebGPU C API stubs (prevent linker errors from wgpu:: destructors) ---
extern "C" {
void wgpuDeviceRelease(WGPUDevice) {}
void wgpuQueueRelease(WGPUQueue) {}
void wgpuSurfaceRelease(WGPUSurface) {}
void wgpuBufferRelease(WGPUBuffer) {}
void wgpuTextureRelease(WGPUTexture) {}
void wgpuTextureViewRelease(WGPUTextureView) {}
void wgpuSamplerRelease(WGPUSampler) {}
void wgpuShaderModuleRelease(WGPUShaderModule) {}
void wgpuRenderPipelineRelease(WGPURenderPipeline) {}
void wgpuBindGroupRelease(WGPUBindGroup) {}
void wgpuBindGroupLayoutRelease(WGPUBindGroupLayout) {}
void wgpuPipelineLayoutRelease(WGPUPipelineLayout) {}
void wgpuInstanceRelease(WGPUInstance) {}
void wgpuDeviceAddRef(WGPUDevice) {}
void wgpuQueueAddRef(WGPUQueue) {}
void wgpuSurfaceAddRef(WGPUSurface) {}
void wgpuBufferAddRef(WGPUBuffer) {}
void wgpuTextureAddRef(WGPUTexture) {}
void wgpuTextureViewAddRef(WGPUTextureView) {}
void wgpuInstanceAddRef(WGPUInstance) {}
}

void aurora::gfx::push_debug_group(std::string) {}
void push_debug_group(const char*) {}
void pop_debug_group() {}
void aurora::gfx::insert_debug_marker(std::string) {}

namespace aurora::gfx::depth_peek {
namespace {
bool s_snapshotRequested = false;
uint32_t s_width = 0;
uint32_t s_height = 0;
std::vector<uint32_t> s_data;
} // namespace

void initialize() {}
void shutdown() {}
void request_snapshot() noexcept { s_snapshotRequested = true; }
bool testing::snapshot_requested() noexcept { return s_snapshotRequested; }
void poll() noexcept {}
void encode_frame_snapshot(const wgpu::CommandEncoder& cmd, const wgpu::TextureView& depthView,
                           wgpu::Extent3D sourceSize, uint32_t msaaSamples) noexcept {}
void after_submit() noexcept {}

bool read_latest(uint16_t x, uint16_t y, uint32_t& z) noexcept {
  if (x >= s_width || y >= s_height || s_data.empty()) {
    return false;
  }
  z = s_data[static_cast<size_t>(y) * s_width + x] & 0x00ffffffu;
  return true;
}

namespace testing {
void reset() noexcept {
  s_snapshotRequested = false;
  s_width = 0;
  s_height = 0;
  s_data.clear();
}

void set_latest(uint32_t width, uint32_t height, const std::vector<uint32_t>& data) {
  s_width = width;
  s_height = height;
  s_data = data;
}
} // namespace testing
} // namespace aurora::gfx::depth_peek

namespace aurora::gfx::color_peek {
bool read(uint16_t, uint16_t, uint8_t* rgba) {
  std::fill_n(rgba, 4, uint8_t{0});
  return false;
}

bool read_depth(uint16_t, uint16_t, uint32_t&) {
  return false;
}
}

namespace aurora::gfx {
bool queue_draw_sync(uint16_t token, void (*callback)(uint16_t)) {
  if (callback != nullptr) {
    callback(token);
  }
  return true;
}
}
