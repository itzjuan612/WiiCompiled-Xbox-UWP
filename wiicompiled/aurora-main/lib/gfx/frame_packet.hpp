#pragma once

#include "pipeline_cache.hpp"
#include "resources.hpp"
#include "types.hpp"
#include "tex_palette_conv.hpp"
#include "texture.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace aurora::gfx::readback {
struct Job;
}

namespace aurora::gfx::detail {

struct StagingBuffer {
  wgpu::Buffer buffer;
  uint8_t* data = nullptr;
  size_t size = 0;
};

// What a frame appends to one of the shared device buffers. Logical byte N lives in chunk N / StagingChunkSize.
struct StagingRegion {
  size_t capacity = 0;
  size_t size = 0;
  std::vector<StagingBuffer> chunks;
};

struct CustomDrawCommand {
  DrawTypeId type = 0;
  uint32_t payloadSize = 0;
  alignas(std::max_align_t) std::array<std::byte, InlineDrawPayloadSize> payload{};
};

struct RenderPass;
using DrawEncoder = void (*)(void* payload, const wgpu::RenderPassEncoder& pass, const RenderPass& passInfo);

struct DrawCommand {
  DrawEncoder encoder = nullptr;
  alignas(std::max_align_t) std::array<std::byte, InlineDrawPayloadSize> payload{};
};

enum class CommandType {
  SetViewport,
  SetScissor,
  Draw,
  CustomDraw,
  DebugMarker,
};

struct Command {
  CommandType type;
#ifdef AURORA_GFX_DEBUG_GROUPS
  std::vector<std::string> debugGroupStack;
#endif
  union Data {
    Viewport setViewport;
    ClipRect setScissor;
    DrawCommand draw;
    CustomDrawCommand customDraw;
    size_t debugMarkerIndex;
  } data;
};

using CommandList = std::vector<Command>;

struct RenderPass {
  struct ColorAttachment {
    ColorAttachmentSemantic semantic = ColorAttachmentSemantic::Auxiliary;
    wgpu::TextureFormat format = wgpu::TextureFormat::Undefined;
    wgpu::Extent3D size;
    wgpu::TextureView view;
    wgpu::TextureView resolveView;
    Vec4<float> clearValue{0.f, 0.f, 0.f, 0.f};
    wgpu::LoadOp loadOp = wgpu::LoadOp::Undefined;
    wgpu::StoreOp storeOp = wgpu::StoreOp::Store;
    bool clear = true;
  };

  std::string label;
  std::array<ColorAttachment, MaxColorAttachments> colorAttachments;
  uint32_t colorAttachmentCount = 0;
  wgpu::TextureView depthStencilView;
  wgpu::TextureFormat depthStencilFormat = wgpu::TextureFormat::Undefined;
  wgpu::Texture copySourceTexture;
  wgpu::TextureView copySourceView;
  wgpu::TextureView copySourceDepthView;
  bool captureDepthSnapshot = false;
  wgpu::Texture copySourceNormalTexture;
  uint32_t msaaSamples = 1;

  TextureHandle resolveTarget;
  GXTexFmt resolveFormat = GX_TF_RGBA8;
  GXPixelFmt resolveSourceFormat = GX_PF_RGBA6_Z24;
  ClipRect resolveRect;
  Range resolveUniformRange;
  bool resolveCopyFilterActive = false;
  wgpu::Texture snapshotColorDst;
  wgpu::TextureView snapshotDepthDst;
  wgpu::Texture snapshotNormalDst;
  float clearDepthValue = 1.f;
  wgpu::LoadOp depthLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp depthStoreOp = wgpu::StoreOp::Store;
  wgpu::LoadOp stencilLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp stencilStoreOp = wgpu::StoreOp::Undefined;
  uint32_t stencilClearValue = 0;
  CommandList commands;
  bool clearDepth = true;
  bool hasDepth = true;
  bool hasStencil = false;
  bool hasDraws = false;
  bool discardable = false;
  bool sealed = false;
  // The pass feeds a texture the guest keeps, so its draws wait for pipelines instead of skipping.
  bool requireReadyPipelines = false;
  std::vector<tex_palette_conv::ConvRequest> paletteConvs;

  RenderTargetLayout target_layout() const noexcept;
  // target_layout() without the key, which is the costly part to compute.
  RenderTargetLayout unkeyed_target_layout() const noexcept;
  bool has_consumer() const { return resolveTarget || snapshotColorDst || snapshotDepthDst || snapshotNormalDst; }
  bool has_content() const {
    if (hasDraws || clearDepth) {
      return true;
    }
    for (uint32_t i = 0; i < colorAttachmentCount; ++i) {
      if (colorAttachments[i].clear) {
        return true;
      }
    }
    return false;
  }
};

inline void finalize_render_target_layout(RenderTargetLayout& layout) noexcept {
  Hasher hasher{};
  hasher.update(layout.colorAttachmentCount);
  for (uint32_t i = 0; i < layout.colorAttachmentCount; ++i) {
    hasher.update(layout.colorAttachments[i].semantic);
    hasher.update(layout.colorAttachments[i].format);
  }
  hasher.update(static_cast<uint32_t>(layout.depthStencilFormat));
  hasher.update(layout.sampleCount);
  layout.key = hasher.digest();
}

inline bool same_render_targets(const RenderTargetLayout& a, const RenderTargetLayout& b) noexcept {
  if (a.colorAttachmentCount != b.colorAttachmentCount || a.depthStencilFormat != b.depthStencilFormat ||
      a.sampleCount != b.sampleCount) {
    return false;
  }
  for (uint32_t i = 0; i < a.colorAttachmentCount; ++i) {
    const auto& x = a.colorAttachments[i];
    const auto& y = b.colorAttachments[i];
    if (x.semantic != y.semantic || x.format != y.format || x.width != y.width || x.height != y.height) {
      return false;
    }
  }
  return true;
}

inline RenderTargetLayout RenderPass::unkeyed_target_layout() const noexcept {
  RenderTargetLayout layout{
      .colorAttachmentCount = colorAttachmentCount,
      .depthStencilFormat = hasDepth || hasStencil ? depthStencilFormat : wgpu::TextureFormat::Undefined,
      .sampleCount = msaaSamples,
  };
  for (uint32_t i = 0; i < colorAttachmentCount; ++i) {
    layout.colorAttachments[i] = {
        .semantic = colorAttachments[i].semantic,
        .format = colorAttachments[i].format,
        .width = colorAttachments[i].size.width,
        .height = colorAttachments[i].size.height,
    };
  }
  return layout;
}

inline RenderTargetLayout RenderPass::target_layout() const noexcept {
  auto layout = unkeyed_target_layout();
  finalize_render_target_layout(layout);
  return layout;
}

struct TextureCopy {
  wgpu::TexelCopyTextureInfo src;
  wgpu::TexelCopyTextureInfo dst;
  wgpu::Extent3D size;
};

struct TextureUpload {
  wgpu::TexelCopyBufferInfo src;
  wgpu::TexelCopyTextureInfo dst;
  wgpu::Extent3D size;
};

struct EncoderTask {
  EncoderTaskId type = InvalidEncoderTask;
  std::array<uint8_t, InlineDrawPayloadSize> payload{};
  uint32_t payloadSize = 0;
};

struct ReadbackTask {
  std::shared_ptr<readback::Job> job;
};

enum class FrameOpType : uint8_t {
  RenderPass,
  TextureCopy,
  EncoderTask,
  Readback,
};

struct FrameOp {
  FrameOpType type = FrameOpType::RenderPass;
  uint32_t index = 0;
  RenderPass* renderPass = nullptr;
  TextureCopy* textureCopy = nullptr;
  EncoderTask* encoderTask = nullptr;
  ReadbackTask* readbackTask = nullptr;
  // Uploads queued since the previous op.
  std::vector<TextureUpload> textureUploads;
};

using RenderPassList = std::deque<RenderPass>;

// Bytes in the frame's mesh staging that go to where a racer mesh stays (see MeshRegion).
struct MeshCopy {
  uint32_t buffer = 0; // MeshBuffer
  uint32_t from = 0;
  uint32_t to = 0;
  uint32_t size = 0;
};

struct FramePacket {
  RenderPassList renderPasses;
  std::deque<TextureCopy> textureCopies;
  std::deque<EncoderTask> encoderTasks;
  std::deque<ReadbackTask> readbackTasks;
  std::deque<FrameOp> ops;
  // Moved into the next op.
  std::vector<TextureUpload> textureUploads;
#ifdef AURORA_GFX_DEBUG_GROUPS
  std::vector<std::string> debugMarkers;
#endif
  StagingRegion verts{.capacity = VertexBufferSize};
  StagingRegion uniforms{.capacity = UniformBufferSize};
  StagingRegion indices{.capacity = IndexBufferSize};
  StagingRegion storage{.capacity = StorageBufferSize};
  uint32_t storageBase = 0;
  // Racer meshes that are new or changed.
  StagingRegion meshes{.capacity = SIZE_MAX};
  std::vector<MeshCopy> meshCopies;
  // Texture uploads are cut from the last buffer.
  std::vector<StagingBuffer> textureStaging;
  size_t textureStagingUsed = 0;
  // Shared with the pending maps of this frame's staging buffers; frees its staging slot when the last one is done.
  std::shared_ptr<void> stagingToken;
  wgpu::CommandEncoder encoder;
  std::vector<AfterSubmitCallback> afterSubmitCallbacks;
  // Racer meshes this frame draws, kept until it is submitted. Only the recording thread adds to this list: the one above belongs
  // to the render worker, which adds to it while the frame is still being recorded.
  std::vector<std::shared_ptr<void>> heldMeshes;
  uint64_t frameId = 0;
  uint32_t frameIndex = 0;
  AuroraStats stats{};

  // Frame interpolation: when the guest completed the frame, what is shown of it, and for each picture but the last and
  // each recorded draw where its block is (see gx::finalize_frame_interpolation).
  uint64_t completeNanos = 0;
  bool planned = false;
  bool needsNativePose = false;
  std::vector<BlendedPicture> pictures;
  std::vector<uint32_t> blendedBlocks;
  std::vector<uint32_t> blendedVertices;
  std::vector<WGPUBindGroup> blendedTextures;
};

} // namespace aurora::gfx::detail
