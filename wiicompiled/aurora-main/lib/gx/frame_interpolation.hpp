#pragma once

#include "blended_fields.hpp"
#include "gx.hpp"
#include "../gfx/staged_bytes.hpp"

#include "aurora/gfx.h"

#include <atomic>
#include <span>
#include <vector>

// the picture clock supplies each replay weight at frame completion.
namespace aurora::gx {
// Settings below this are no rate.
constexpr uint32_t LowestInterpolationFps = 61;
constexpr uint32_t HighestInterpolationFps = 1000;
// As many pictures as the display shows.
constexpr uint32_t DisplayRate = 1;

// Identifies a draw across frames. `combined` includes the geometry signature and is exact but
// leaves the texture out, so a texture animation keeps it; `pipeline`/`texture` is the
// material-only fallback for meshes whose vertex data changes.
struct FrameInterpolationDrawIdentity {
  HashType combined = 0;
  HashType pipeline = 0;
  HashType texture = 0;
  // Hash of the per-vertex PNMTXIDX stream. Matrix values animate, but this topology decides which
  // absolute palette slot each vertex reads, so it must match across a pair.
  HashType matrixTopology = 0;
  // The geometry alone, for a draw whose material changes.
  HashType shape = 0;
};

FrameInterpolationDrawIdentity make_interpolation_draw_identity(HashType geometry, HashType pipeline,
                                                                HashType texture,
                                                                HashType matrixTopology) noexcept;

// Where the transforms live inside a draw's staged uniform block. Offsets are
// relative to the start of the mapped range.
struct InterpolatedUniformLayout {
  // The block as staged, read only during record_interpolation_draw; it must not point into the
  // write-combined frame staging.
  const uint8_t* sourceUniformData = nullptr;
  size_t uniformSize = 0;
  // Where the block is in the frame's uniform staging.
  uint32_t stagedOffset = 0;
  size_t projectionOffset = 0;
  size_t positionOffset = 0;
  size_t normalOffset = 0;
  // What else blends, if anything. Read only during record_interpolation_draw.
  const BlendedFields* fields = nullptr;
  // Slot the live matrix occupies; a compacted position region holds it at 0.
  size_t currentMatrix = 0;
  bool indexedMatrices = false;
};

// What is remembered of a draw besides its uniform block.
struct InterpolatedDraw {
  FrameInterpolationDrawIdentity identity;
  Mat4x4<float> projection{};
  // The position matrices that its vertices use.
  uint16_t usedPnMtxMask = 1;
  uint32_t vertices = 0;
  // It hides what is behind it. Such draws tell how the camera moved.
  bool solid = false;
  // Drawn without perspective, as the 2D layers are.
  bool flat = false;
  // Its quads belong to objects, and follow with record_interpolation_quad.
  bool owned = false;
  // What it is textured with.
  WGPUBindGroup textures = nullptr;
};

namespace detail {
// Defined in frame_interpolation.cpp, exposed so the early-outs below stay inline: the shipped
// build compiles shards without LTO, so a cross-TU call would land on every draw in the frame.
extern std::atomic_uint32_t g_frameInterpolationFps;
// Latched per frame by begin_frame_interpolation.
extern std::atomic_bool g_frameInterpolationRecording;
} // namespace detail

// 0 when interpolation is disabled, DisplayRate, or the wanted pictures per second.
inline uint32_t frame_interpolation_fps() noexcept {
  return detail::g_frameInterpolationFps.load(std::memory_order_acquire);
}
// Whether pictures in between may be wanted of the frame being recorded, so that it keeps its transforms.
inline bool frame_interpolation_active() noexcept {
  return detail::g_frameInterpolationRecording.load(std::memory_order_acquire);
}

void set_frame_interpolation_fps(uint32_t targetFps) noexcept;

// A draw without a copy of its own in a picture: it uses the frame's block.
constexpr uint32_t NoBlendedCopy = UINT32_MAX;
// While a picture in between is encoded on this thread: for each draw recorded for interpolation the place of its block
// in that picture, or NoBlendedCopy. Empty for the frame itself.
extern thread_local std::span<const uint32_t> g_blendedBlocks;
// The same for its vertices.
extern thread_local std::span<const uint32_t> g_blendedVertices;
// The same for its textures, null for those that it has in the frame.
extern thread_local std::span<const WGPUBindGroup> g_blendedTextures;

// Counts guest frames that missed their retrace, for the diagnostics.
void report_producer_paced(bool paced) noexcept;

// How long the game takes for a step, in retraces: 2 at 30 FPS, where everything goes twice as far within one. For the
// frames that are finalized from now on.
void set_step_retraces(uint32_t retraces) noexcept;

// `recording`: pictures in between may be wanted of the frame that starts.
void begin_frame_interpolation(bool recording) noexcept;
// Once the frame is recorded. `weights` are the moments its pictures show, 0 the previous frame and 1 this one, in
// order; beyond 1 everything goes on as it did. Appends the blocks of all but the last to `uniforms`, the frame's
// staging, and puts their places into `blockCopies`: those of the first picture, then those of the next. The last
// picture is the frame itself: its own blocks are changed, unless it shows the frame's end. The same goes for the
// vertices of quads that belong to objects. In `textures` are those of the previous frame that a draw still has in a
// picture, or null, in the same order; it is empty if there are none. Returns false if all these pictures are the same.
bool finalize_frame_interpolation(std::span<const float> weights, gfx::StagedBytes& uniforms, size_t alignment,
                                  std::vector<uint32_t>& blockCopies, gfx::StagedBytes& vertices,
                                  std::vector<uint32_t>& vertexCopies, std::vector<WGPUBindGroup>& textures);
// Fills the observability snapshot behind aurora_get_frame_interpolation_diagnostics.
void get_frame_interpolation_diagnostics(AuroraFrameInterpolationDiagnostics& diagnostics) noexcept;

// Records one draw, with the matrices as they are loaded. Returns its number, which finds its blocks in
// g_blendedBlocks.
uint32_t record_interpolation_draw(const InterpolatedDraw& draw,
                                   const InterpolatedUniformLayout& uniformLayout) noexcept;

// Adds a quad to the draw recorded last: four vertices, each starting with its place as three big-endian numbers, which
// are at `stagedOffset` in the frame's staging. `owner` is the object that they were calculated for.
void record_interpolation_quad(uint64_t owner, std::span<const uint8_t> vertices, uint32_t stagedOffset) noexcept;

// retained copies need the original pose of every draw still in the framebuffer.
void note_interpolation_copy(bool kept, bool depth = false, bool cleared = false) noexcept;
void enable_pane_handover(bool enabled) noexcept;
void require_native_pose() noexcept;

// Folds a merged draw back into the snapshot of the draw it joined. aurora renders merged
// primitives through the first one's uniform block, so without this the merged-in bones tear.
void extend_interpolation_draw(uint16_t usedPnMtxMask, uint32_t vertices) noexcept;

bool interpolate_transform(const Mat3x4<float>& previous, const Mat3x4<float>& current,
                           float weight, Mat3x4<float>& output) noexcept;
bool interpolate_transform_midpoint(const Mat3x4<float>& previous, const Mat3x4<float>& current,
                                    Mat3x4<float>& output) noexcept;
// Matrix palettes are already-composed skinning transforms, so interpolating their coefficients
// keeps shared boundaries intact. A matrix turned past 90 degrees keeps its current basis and
// only blends its translation. Ordinary one-matrix draws keep the rigid TRS path above.
bool interpolate_indexed_transform(const Mat3x4<float>& previous,
                                   const Mat3x4<float>& current, float weight,
                                   Mat3x4<float>& output) noexcept;
float transform_match_distance_squared(const Mat3x4<float>& previous,
                                       const Mat3x4<float>& current) noexcept;
} // namespace aurora::gx
