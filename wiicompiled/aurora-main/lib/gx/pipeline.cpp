#include "pipeline.hpp"
#include "frame_interpolation.hpp"

#include "../gfx/encoding.hpp"
#include "../gfx/recording.hpp"
#include "../gfx/resources.hpp"
#include "../gfx/pipeline_cache.hpp"
#include "../gfx/resource_cache.hpp"

#include "gx_fmt.hpp"
#include "shader_info.hpp"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception>

#include <tracy/Tracy.hpp>

namespace aurora::gx {
namespace {
constexpr Module Log{"aurora::gx"};
}

gfx::CompiledPipeline create_pipeline(const PipelineConfig& config, const gfx::RenderTargetLayout& layout) {
  ZoneScoped;
  try {
    const auto hash = xxh3_hash(layout.key, xxh3_hash(config, static_cast<HashType>(gfx::ShaderType::GX)));
    const auto create = [&](const PipelineOptions& options, const char* passName) -> wgpu::RenderPipeline {
      const auto shader = build_shader(config.shaderConfig, layout, options.dstAlphaMode);
      if (!shader.Get()) {
        return {};
      }
      const auto label = fmt::format("GX Pipeline {:x} {}", hash, passName);
      return build_pipeline(config, layout, options, {}, shader, label.c_str());
    };

    PipelineOptions options{
        .colorUpdate = config.colorUpdate,
        .alphaUpdate = config.alphaUpdate,
        .depthUpdate = config.depthUpdate,
    };
    gfx::CompiledPipeline pipeline;
    if (config.alphaUpdate && config.dstAlpha != UINT32_MAX && config.dstAlpha != 0) {
      const auto usesSourceAlpha = [](GXBlendFactor factor) {
        return factor == GX_BL_SRCALPHA || factor == GX_BL_INVSRCALPHA;
      };
      const bool needsSourceAlpha = config.colorUpdate && config.blendMode == GX_BM_BLEND &&
                                    (usesSourceAlpha(config.blendFacSrc) || usesSourceAlpha(config.blendFacDst));
      if (!needsSourceAlpha) {
        options.dstAlphaMode = DstAlphaMode::Replace;
      } else if (webgpu::g_dualSourceBlendingSupported && layout.colorAttachmentCount == 1) {
        options.dstAlphaMode = DstAlphaMode::DualSource;
      } else {
        // Write alpha before RGB, no depth write
        auto alpha = options;
        alpha.dstAlphaMode = DstAlphaMode::Replace;
        alpha.colorUpdate = false;
        alpha.depthUpdate = false;
        pipeline.prepass = create(alpha, "alpha");
        if (!pipeline.prepass) {
          return {};
        }
        options.alphaUpdate = false;
      }
    }
    pipeline.main = create(options, "main");
    if (!pipeline.main) {
      return {};
    }
    return pipeline;
  } catch (const std::exception& e) {
    Log.warn("GX pipeline compilation threw (skipping): {}", e.what());
    return {};
  } catch (...) {
    Log.warn("GX pipeline compilation threw an unknown exception (skipping)");
    return {};
  }
}

namespace {
// Pass state set by the previous GX draw, so consecutive draws skip redundant encoder calls and the
// pipeline cache lookup. Only touched by the thread encoding render passes.
struct EncodeState {
  gfx::PipelineRef pipelineRef = 0;
  gfx::CompiledPipeline pipeline;
  bool hasImmediates = false;
  DrawImmediateData immediates;
  uint32_t uniformOffset = UINT32_MAX;
  WGPUBindGroup textureBindGroup = nullptr;
  bool indexBufferBound = false;
  uint32_t dstAlpha = UINT32_MAX;
};
EncodeState sEncodeState;
constexpr Module RacerLog{"aurora::racer"};
uint32_t sRacerDraws = 0, sRacerSkipped = 0;
} // namespace

void reset_encode_state() noexcept {
  static const bool audit = std::getenv("MKW100_TEST_BATCH_AUDIT") != nullptr;
  if (sRacerSkipped || (audit && sRacerDraws))
    RacerLog.info("racer draws encoded {}, pipeline misses {}", sRacerDraws, sRacerSkipped);
  sRacerDraws = sRacerSkipped = 0;
  sEncodeState = {};
}

void render(const DrawData& data, const wgpu::RenderPassEncoder& pass) {
  auto& state = sEncodeState;
  if (!state.pipeline.main || state.pipelineRef != data.pipeline) {
    state.pipeline = {};
    if (!gfx::get_pipeline(data.pipeline, state.pipeline)) {
      if (data.immediateData.instanceBase) ++sRacerSkipped;
      return;
    }
    state.pipelineRef = data.pipeline;
  }
  const auto& pipeline = state.pipeline;
  const auto& resources = gfx::detail::resources();
  static_assert(offsetof(DrawImmediateData, vtxStart) == 0 && sizeof(DrawImmediateData::vtxStart) == 4);
  constexpr size_t vtxStartBytes = sizeof(DrawImmediateData::vtxStart);
  DrawImmediateData immediateData = data.immediateData;
  const uint32_t blendedBlock =
      data.blendedDraw < g_blendedBlocks.size() ? g_blendedBlocks[data.blendedDraw] : NoBlendedCopy;
  const uint32_t blendedVertices =
      data.blendedDraw < g_blendedVertices.size() ? g_blendedVertices[data.blendedDraw] : NoBlendedCopy;
  if (blendedVertices != NoBlendedCopy) {
    immediateData.vtxStart = blendedVertices;
  }
  if (!state.hasImmediates) {
    pass.SetImmediates(0, &immediateData, sizeof(immediateData));
    state.immediates = immediateData;
    state.hasImmediates = true;
  } else if (std::memcmp(&state.immediates, &immediateData, sizeof(immediateData)) != 0) {
    // Immediates persist through the pass, so a draw that only moves its vertex range rewrites just that word.
    const auto* previous = reinterpret_cast<const uint8_t*>(&state.immediates);
    const auto* next = reinterpret_cast<const uint8_t*>(&immediateData);
    if (std::memcmp(previous + vtxStartBytes, next + vtxStartBytes, sizeof(immediateData) - vtxStartBytes) == 0) {
      pass.SetImmediates(0, &immediateData.vtxStart, vtxStartBytes);
    } else {
      pass.SetImmediates(0, &immediateData, sizeof(immediateData));
    }
    state.immediates = immediateData;
  }
  const uint32_t uniformOffset = blendedBlock != NoBlendedCopy ? blendedBlock : data.uniformRange.offset;
  if (uniformOffset != state.uniformOffset) {
    pass.SetBindGroup(1, resources.uniformBindGroup, 1, &uniformOffset);
    state.uniformOffset = uniformOffset;
  }
  const WGPUBindGroup blendedTextures =
      data.blendedDraw < g_blendedTextures.size() ? g_blendedTextures[data.blendedDraw] : nullptr;
  const WGPUBindGroup textures = blendedTextures != nullptr ? blendedTextures : data.textureBindGroup;
  if (textures != nullptr && textures != state.textureBindGroup) {
    wgpuRenderPassEncoderSetBindGroup(pass.Get(), 2, textures, 0, nullptr);
    state.textureBindGroup = textures;
  }
  if (data.indexCount != 0 && !state.indexBufferBound) {
    // Bound whole once per pass; each draw selects its range with firstIndex.
    pass.SetIndexBuffer(resources.indexBuffer, wgpu::IndexFormat::Uint16);
    state.indexBufferBound = true;
  }
  if (data.dstAlpha != UINT32_MAX && data.dstAlpha != state.dstAlpha) {
    const wgpu::Color color{0.f, 0.f, 0.f, data.dstAlpha / 255.f};
    pass.SetBlendConstant(&color);
    state.dstAlpha = data.dstAlpha;
  }
  const auto draw = [&] {
    if (data.indexCount == 0) {
      pass.Draw(data.vtxCount, data.instanceCount);
    } else {
      pass.DrawIndexed(data.indexCount, data.instanceCount, data.idxRange.offset / 2); // Uint16 indices
    }
  };
  if (pipeline.prepass) {
    gfx::bind_pipeline(pipeline.prepass, pass);
    draw();
  }
  gfx::bind_pipeline(pipeline.main, pass);
  draw();
  if (data.immediateData.instanceBase) ++sRacerDraws;
}

} // namespace aurora::gx
