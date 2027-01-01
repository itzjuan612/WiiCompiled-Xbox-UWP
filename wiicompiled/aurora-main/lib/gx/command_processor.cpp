#include "command_processor.hpp"

#include "../gfx/presentation.hpp"
#include "../gfx/recording.hpp"
#include "../gfx/resources.hpp"
#include "../internal.hpp"
#include "dolphin/gd/GDGeometry.h"
#include "dolphin/gx/GXAurora.h"
#include "frame_interpolation.hpp"
#include "fifo.hpp"
#include "gx.hpp"
#include "pipeline.hpp"
#include "readback.hpp"
#include "regs.hpp"
#include "shader_info.hpp"
#include "texture.hpp"

#include <absl/container/flat_hash_map.h>
#include <aurora/dl.hpp>
#include <tracy/Tracy.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <span>
#include <vector>

namespace aurora::gx::fifo {
namespace {
constexpr Module Log{"aurora::gx::fifo"};

// Each primitive uses a prefix of one immutable index sequence. Keep the CPU copy
// for merged draws, whose later vertices need rebased indices.
struct IndexPatterns {
  std::vector<u16> indices;
  u32 quads, fan, strip, lines;

  IndexPatterns() {
    indices.reserve(8 * (size_t{1} << 16));
    const auto append = [this](u16 a, u16 b, u16 c) { indices.insert(indices.end(), {a, b, c}); };
    const auto begin = [this] {
      if (indices.size() % 2 != 0) {
        indices.push_back(0);
      }
      return static_cast<u32>(indices.size());
    };
    quads = begin();
    dl::expand_triangles(GX_QUADS, 65532, append);
    append(65532, 65533, 65534);
    fan = begin();
    dl::expand_triangles(GX_TRIANGLEFAN, UINT16_MAX, append);
    strip = begin();
    dl::expand_triangles(GX_TRIANGLESTRIP, UINT16_MAX, append);
    lines = begin();
    indices.insert(indices.end(), {0, 1, 3, 3, 2, 0});
  }

  std::span<const u16> pattern(GXPrimitive prim, u16 vertices) const {
    switch (prim) {
    case GX_QUADS:
      return {indices.data() + quads, size_t(vertices / 4) * 6 + (vertices % 4 == 3 ? 3 : 0)};
    case GX_TRIANGLEFAN:
    case GX_TRIANGLESTRIP:
      return {indices.data() + (prim == GX_TRIANGLEFAN ? fan : strip), (size_t(vertices) - 2) * 3};
    case GX_LINES:
    case GX_LINESTRIP:
    case GX_POINTS:
      return {indices.data() + lines, 6};
    default:
      FATAL("unsupported primitive type {}", static_cast<u32>(prim));
    }
  }
};

const IndexPatterns& index_patterns() {
  static const IndexPatterns patterns;
  return patterns;
}

u32 prepare_idx_buffer(ByteBuffer& buf, GXPrimitive prim, u16 vtxStart, u16 vtxCount) noexcept {
  const size_t offset = buf.size();
  if (prim == GX_TRIANGLES) {
    buf.append_uninitialized(vtxCount * sizeof(u16));
    auto* out = reinterpret_cast<u16*>(buf.data() + offset);
    std::iota(out, out + vtxCount, vtxStart);
    return vtxCount;
  }
  const auto pattern = index_patterns().pattern(prim, vtxCount);
  buf.append_uninitialized(pattern.size_bytes());
  auto* out = reinterpret_cast<u16*>(buf.data() + offset);
  std::transform(pattern.begin(), pattern.end(), out, [vtxStart](u16 i) { return u16(i + vtxStart); });
  return static_cast<u32>(pattern.size());
}

// GX FIFO opcodes - use CP_ prefix to avoid clashing with GXCommandList.h macros
constexpr u8 CP_CMD_NOP = GX_NOP;
constexpr u8 CP_CMD_LOAD_CP_REG = GX_LOAD_CP_REG;
constexpr u8 CP_CMD_LOAD_XF_REG = GX_LOAD_XF_REG;
constexpr u8 CP_CMD_LOAD_INDX_A = GX_LOAD_INDX_A;
constexpr u8 CP_CMD_LOAD_INDX_B = GX_LOAD_INDX_B;
constexpr u8 CP_CMD_LOAD_INDX_C = GX_LOAD_INDX_C;
constexpr u8 CP_CMD_LOAD_INDX_D = GX_LOAD_INDX_D;
constexpr u8 CP_CMD_CALL_DL = GX_CMD_CALL_DL;
constexpr u8 CP_CMD_INVAL_VTX = GX_CMD_INVL_VC;
constexpr u8 CP_CMD_LOAD_BP_REG = GX_LOAD_BP_REG & GX_OPCODE_MASK;

// Primitive type mask
constexpr u8 CP_OPCODE_MASK = GX_OPCODE_MASK;
constexpr u8 CP_VAT_MASK = GX_VAT_MASK;

struct FogRangeLutKey {
  std::array<u16, 10> rangeK;
  f32 rangeCenter;
  f32 renderWidth;
  u32 targetWidth;

  bool operator==(const FogRangeLutKey&) const = default;
};

struct FogRangeLutEntry {
  FogRangeLutKey key;
  std::vector<f32> factors;
};

constexpr size_t MaxFogRangeLuts = 32;
std::vector<FogRangeLutEntry> sFogRangeLuts;

struct DrawCache {
  uint64_t targetLayoutKey = 0;
  PipelineConfig config{};
  ShaderInfo shaderInfo{};
  gfx::PipelineRef pipelineRef{};
  GXBindGroups bindGroups{};
  uint64_t bindGeneration = 0;
  GXVtxFmt fmt = GX_MAX_VTXFMT;
  u8 lineMode = 0;
  bool hasPipeline = false;
  gfx::Range uniformRange{};
  gfx::Range fogRange{};
  FogRangeLutKey fogRangeKey{};
  bool hasFogRange = false;
  GXVtxFmt lastDrawFmt = GX_MAX_VTXFMT;
  // Frame interpolation state of the cached uniform block.
  uint32_t blendedDraw = UINT32_MAX;
  u32 interpCurrentMatrix = 0;
  bool interpRecorded = false;
  std::array<uint64_t, MaxPnMtx> matrixSources{};

  bool same_sources() const noexcept {
    if (!interpRecorded || !frame_interpolation_active()) return true;
    for (size_t i = 0; i < MaxPnMtx; ++i) {
      if (matrixSources[i] != g_gxState.pnMtxSources[i].address) return false;
    }
    return true;
  }
  // The block's draw consists of quads that belong to objects (see GXSetVertexOwner).
  bool owned = false;
};
DrawCache sDrawCache;

// Device offsets remain valid until the storage buffer wraps or the vertex cache is invalidated.
struct StagedArray {
  u32 size = 0;
  uint64_t generation = AURORA_GUEST_WRITE_UNTRACKED;
  gfx::Range range{};
};
absl::flat_hash_map<const void*, StagedArray> sStagedArrays;

// Reuses the staged copy of `array` when the guest has not written to it since. The
// generation sums granule counters, so it is compared over the exact staged span.
void resolve_staged_array(AttrArray& array) noexcept {
  if (array.cachedRange.size != 0 || sStagedArrays.empty()) {
    return;
  }
  const auto it = sStagedArrays.find(array.data);
  if (it == sStagedArrays.end() || array.size > it->second.size) {
    return;
  }
  const uint64_t generation = gfx::presentation::guest_write_generation(array.data, it->second.size);
  if (generation == AURORA_GUEST_WRITE_UNTRACKED || generation != it->second.generation) {
    sStagedArrays.erase(it);
    return;
  }
  array.cachedRange = it->second.range;
}

void stage_array(AttrArray& array) noexcept {
  // Read the generation before copying, so a write racing the copy restages next time.
  const uint64_t generation = gfx::presentation::guest_write_generation(array.data, array.size);
  array.cachedRange = gfx::push_storage(static_cast<const uint8_t*>(array.data), array.size);
  if (generation != AURORA_GUEST_WRITE_UNTRACKED && array.cachedRange.size != 0) {
    sStagedArrays.insert_or_assign(array.data, StagedArray{array.size, generation, array.cachedRange});
  }
}
// Uniform block of the draw being recorded for interpolation, in memory it can read back, and what of it blends.
ByteBuffer sInterpolationUniform;
BlendedFields sBlendedFields;

struct PnMtxUsage {
  uint16_t mask = 0;
  HashType topologySignature = 0;
};

// Position matrix slots a draw reads, and a hash of its per-vertex matrix-index stream.
PnMtxUsage pn_mtx_usage(const uint8_t* vertices, uint16_t vtxCount, uint32_t vtxStride) noexcept {
  if (g_gxState.vtxDesc[GX_VA_PNMTXIDX] != GX_DIRECT) {
    return {.mask = static_cast<uint16_t>(1u << std::min<uint32_t>(g_gxState.currentPnMtx, MaxPnMtx - 1))};
  }
  Hasher topology;
  topology.update(vtxCount);
  uint16_t mask = 0;
  for (uint16_t vertex = 0; vertex < vtxCount; ++vertex) {
    // Matrix-index attributes come first in a vertex and are one byte each.
    const uint8_t row = vertices[static_cast<size_t>(vertex) * vtxStride] & 0x3fu;
    topology.update(row);
    if (const uint32_t index = row / 3u; index < MaxPnMtx) {
      mask |= static_cast<uint16_t>(1u << index);
    }
  }
  return {.mask = mask, .topologySignature = static_cast<HashType>(topology.digest())};
}

// Mesh identity: vertex data without the matrix-index bytes, which only select palette slots,
// plus the arrays indexed attributes read from.
HashType draw_geometry_signature(const uint8_t* vertices, uint16_t vtxCount, uint32_t vtxStride) noexcept {
  Hasher hasher;
  hasher.update(vtxCount);
  hasher.update(vtxStride);
  uint32_t matrixPrefix = 0;
  for (int i = GX_VA_PNMTXIDX; i < GX_VA_POS; ++i) {
    matrixPrefix += g_gxState.vtxDesc[i] != GX_NONE ? 1 : 0;
  }
  matrixPrefix = std::min(matrixPrefix, vtxStride);
  if (matrixPrefix == 0) {
    hasher.update(vertices, static_cast<size_t>(vtxCount) * vtxStride);
  } else {
    for (uint16_t vertex = 0; vertex < vtxCount; ++vertex) {
      hasher.update(vertices + static_cast<size_t>(vertex) * vtxStride + matrixPrefix, vtxStride - matrixPrefix);
    }
  }
  for (int i = GX_VA_POS; i <= GX_VA_TEX7; ++i) {
    if (g_gxState.vtxDesc[i] != GX_INDEX8 && g_gxState.vtxDesc[i] != GX_INDEX16) {
      continue;
    }
    const auto& array = g_gxState.arrays[i];
    hasher.update(static_cast<uint32_t>(i));
    hasher.update(reinterpret_cast<uintptr_t>(array.data));
    hasher.update(array.stride);
  }
  return static_cast<HashType>(hasher.digest());
}

FogRangeLutKey fog_range_lut_key() noexcept {
  const auto& state = g_gxState.fog;
  const f32 logicalWidth = std::max(g_gxState.logicalViewport.width, 1.f);
  const f32 renderWidth = std::max(g_gxState.renderViewport.width, 1.f);
  return {
      .rangeK = state.rangeK,
      .rangeCenter = ((static_cast<f32>(state.rangeCenter) - g_gxState.logicalViewport.left) / logicalWidth) * 2.f -
                     1.f + (g_gxState.renderViewport.left / renderWidth) * 2.f,
      .renderWidth = renderWidth,
      .targetWidth = gfx::get_render_target_size().x,
  };
}

std::vector<f32> build_fog_range_lut(const FogRangeLutKey& key) {
  std::array<f32, 10> rangeK;
  for (u32 i = 0; i < rangeK.size(); ++i) {
    const u32 source = (i & ~1u) | (1u - (i & 1u));
    rangeK[i] = static_cast<f32>(key.rangeK[source]) / 64.f;
  }

  std::vector<f32> lut(key.targetWidth);
  for (u32 x = 0; x < key.targetWidth; ++x) {
    const f32 screenX = ((static_cast<f32>(x) + 0.5f) / key.renderWidth) * 2.f - 1.f;
    const f32 offset = screenX - key.rangeCenter;
    const f32 rangeIndex = std::clamp(9.f - std::abs(offset) * 9.f, 0.f, 9.f);
    const u32 lower = static_cast<u32>(rangeIndex);
    const u32 upper = std::min(lower + 1, 9u);
    const f32 fraction = rangeIndex - static_cast<f32>(lower);
    const f32 k = std::max(rangeK[lower] * (1.f - fraction) + rangeK[upper] * fraction, 0.000001f);
    lut[x] = std::sqrt(offset * offset + k * k) / k;
  }
  return lut;
}

const std::vector<f32>& resolve_fog_range_lut(const FogRangeLutKey& key) {
  for (const auto& entry : sFogRangeLuts) {
    if (entry.key == key) {
      return entry.factors;
    }
  }
  if (sFogRangeLuts.size() == MaxFogRangeLuts) {
    sFogRangeLuts.erase(sFogRangeLuts.begin());
  }
  sFogRangeLuts.emplace_back(FogRangeLutEntry{key, build_fog_range_lut(key)});
  return sFogRangeLuts.back().factors;
}

gfx::Range push_fog_range_lut(const FogRangeLutKey& key) {
  const auto& lut = resolve_fog_range_lut(key);
  return gfx::push_storage(reinterpret_cast<const u8*>(lut.data()), lut.size() * sizeof(f32));
}

// Room for a fog range LUT (one float per pixel column) pushed alongside a draw.
constexpr size_t FogRangeLutReserve = 16384 * sizeof(f32);

// The staging buffers have a fixed size per frame. A frame that would overflow them skips its remaining
// large draws and renders incomplete, instead of aborting the process.
bool staging_has_room(size_t vertBytes, size_t indexBytes) noexcept {
  size_t storageBytes = FogRangeLutReserve;
  size_t storageAllocations = 1;
  auto& state = g_gxState;
  for (int i = GX_VA_POS; i <= GX_VA_TEX7; ++i) {
    if (state.vtxDesc[i] != GX_INDEX8 && state.vtxDesc[i] != GX_INDEX16) {
      continue;
    }
    // Arrays already staged this frame need no new storage.
    auto& array = state.arrays[i];
    resolve_staged_array(array);
    if (array.cachedRange.size == 0) {
      storageBytes += array.size;
      ++storageAllocations;
    }
  }
  // gfx::finish() appends one more uniform block of zeroes after the frame's last draw.
  return gfx::draw_space_available(vertBytes, indexBytes, storageBytes, storageAllocations, 2 * MaxUniformSize);
}

bool draw_fits_staging(size_t vertBytes, size_t indexBytes) noexcept {
  if (staging_has_room(vertBytes, indexBytes)) {
    return true;
  }
  static u64 sSkippedDraws = 0;
  if (sSkippedDraws++ % 1000 == 0) {
    Log.warn("The frame's staging buffers are full; skipping draws ({} skipped so far)", sSkippedDraws);
  }
  return false;
}

// Whether the draw about to be recorded hides what is behind it.
bool is_solid() noexcept {
  const auto& state = g_gxState;
  if (!state.depthCompare || !state.depthUpdate) {
    return false;
  }
  switch (state.blendMode) {
  case GX_BM_BLEND:
    return state.blendFacSrc == GX_BL_ONE && state.blendFacDst == GX_BL_ZERO;
  case GX_BM_LOGIC:
    return state.blendOp == GX_LO_COPY;
  case GX_BM_SUBTRACT:
    return false;
  default:
    return true;
  }
}

u8 line_mode_for_prim(GXPrimitive prim) noexcept {
  switch (prim) {
  case GX_LINES:
    return 1;
  case GX_LINESTRIP:
    return 2;
  case GX_POINTS:
    return 3;
  default:
    return 0;
  }
}
} // namespace

static void handle_draw(u8 cmd, ByteReader& reader) noexcept;
static void handle_aurora(ByteReader& reader) noexcept;

ProcessResult process(const u8* data, u32 size) noexcept {
  ZoneScoped;
  ByteReader reader{{data, size}};

  while (!reader.empty()) {
    const u8 cmd = reader.read<u8>();
    u8 opcode = cmd & CP_OPCODE_MASK;

    switch (opcode) {
    case CP_CMD_NOP:
      continue;

    case CP_CMD_LOAD_BP_REG: {
      const u32 value = reader.read<u32>();
      handle_bp(value);
      if (reg_get(value, 8, 24) == 0x48) {
        return {static_cast<u32>(reader.offset()), false, true, static_cast<u16>(value)};
      }
      if (reg_get(value, 8, 24) == GX_BP_REG_DRAWDONE) {
        return {static_cast<u32>(reader.offset()), true};
      }
      break;
    }

    case CP_CMD_LOAD_CP_REG: {
      const u8 addr = reader.read<u8>();
      handle_cp(addr, reader.read<u32>());
      break;
    }

    case CP_CMD_LOAD_XF_REG: {
      const u32 header = reader.read<u32>();
      const u32 count = ((header >> 16) & 0xFFFF) + 1;
      const u16 addr = header & 0xFFFF;
      handle_xf(addr, reader.take(count * sizeof(u32)));
      break;
    }

    case CP_CMD_LOAD_INDX_A:
    case CP_CMD_LOAD_INDX_B:
    case CP_CMD_LOAD_INDX_C:
    case CP_CMD_LOAD_INDX_D: {
      ZoneScopedN("LOAD_INDX");
      const u32 arrayType = GX_POS_MTX_ARRAY + (opcode - CP_CMD_LOAD_INDX_A) / 0x08;
      const u16 srcArrayIdx = reader.read<u16>();
      const u16 addrLen = reader.read<u16>();

      const u16 len = (addrLen >> 12) + 1;
      const u16 dstAddr = addrLen & 0x0FFF;
      auto const& array = g_gxState.arrays[arrayType];
      const u32 srcOffset = static_cast<u32>(srcArrayIdx) * array.stride;
      const u32 srcSize = static_cast<u32>(len) * sizeof(u32);
      if (array.data == nullptr || srcOffset > array.size || srcSize > array.size - srcOffset) {
        static int sLogged = 0;
        if (sLogged < 16) {
          ++sLogged;
          Log.warn("Skipping indexed XF load outside array {}: offset={}, size={}, array size={}", arrayType,
                   srcOffset, srcSize, array.data != nullptr ? array.size : 0);
        }
        break;
      }
      auto const* srcData = static_cast<const u8*>(array.data) + srcOffset;
      if (!copy_xf_data(dstAddr, srcData, len, array.le ? std::endian::little : std::endian::big)) {
#ifndef NDEBUG
        Log.debug("Unimplemented indexed XF load (opcode 0x{:02X}, dstAddr=%04x)", opcode, dstAddr);
#endif
      } else if (opcode == CP_CMD_LOAD_INDX_A && len == 12 && dstAddr % 12 == 0 && dstAddr / 12 < MaxPnMtx) {
        g_gxState.pnMtxSources[dstAddr / 12] = {.address = g_gxState.pnMtxArrayObject != 0
                                                               ? object_matrix(g_gxState.pnMtxArrayObject, srcArrayIdx)
                                                               : reinterpret_cast<uintptr_t>(srcData)};
      }
      break;
    }

    case CP_CMD_CALL_DL: {
      // Call display list: 8 bytes (address + size)
      Log.warn("Ignoring nested GX_CMD_CALL_DL");
      reader.skip(8);
      break;
    }

    case CP_CMD_INVAL_VTX: {
      clear_staged_arrays();
      g_gxState.dirty |= DirtyImmediates;
      break;
    }

    case GX_AURORA: {
      handle_aurora(reader);
      break;
    }

    // Draw commands: 0x80-0xBF
    case GX_DRAW_QUADS:
    case GX_DRAW_TRIANGLES:
    case GX_DRAW_TRIANGLE_STRIP:
    case GX_DRAW_TRIANGLE_FAN:
    case GX_DRAW_LINES:
    case GX_DRAW_LINE_STRIP:
    case GX_DRAW_POINTS: {
      handle_draw(cmd, reader);
      break;
    }

    default:
      // Check if it's a draw command (0x80-0xBF range)
      if (cmd >= 0x80) {
        handle_draw(cmd, reader);
      } else {
        // Hex dump surrounding bytes for debugging
        {
          const size_t pos = reader.offset();
          size_t dumpStart = (pos > 17) ? pos - 17 : 0;
          size_t dumpEnd = (pos + 16 < size) ? pos + 16 : size;
          std::string hex;
          for (size_t i = dumpStart; i < dumpEnd; i++) {
            if (i == pos - 1)
              hex += fmt::format("[{:02x}]", data[i]);
            else
              hex += fmt::format(" {:02x}", data[i]);
          }
          static int sLogged = 0;
          if (sLogged < 16) {
            ++sLogged;
            Log.warn("command_processor: unknown opcode 0x{:02X} at pos {}, skipping the rest of the buffer",
                     cmd, reader.offset() - 1);
            Log.warn("  hex dump (pos {}-{}):{}", dumpStart, dumpEnd - 1, hex);
          }
        }
        reader.skip(reader.remaining());
      }
      break;
    }
  }
  return {size, false};
}

static void handle_draw_overrun(size_t totalVtxBytes, ByteReader& reader) noexcept {
  static int sLogged = 0;
  if (sLogged >= 64) {
    reader.skip(reader.remaining());
    return;
  }
  ++sLogged;
  // Hex dump around the draw command for debugging
  const size_t pos = reader.offset();
  const size_t size = reader.size();
  const u8* data = reader.data();
  size_t cmdPos = pos - 2 - 1; // opcode byte position (before vtxCount and pos++)
  size_t dumpStart = (cmdPos > 16) ? cmdPos - 16 : 0;
  size_t dumpEnd = (cmdPos + 32 < size) ? cmdPos + 32 : size;
  std::string hex;
  for (size_t i = dumpStart; i < dumpEnd; i++) {
    if (i == cmdPos)
      hex += fmt::format("[{:02x}]", data[i]);
    else
      hex += fmt::format(" {:02x}", data[i]);
  }
  Log.warn("draw vertex data overrun: need {} bytes at pos {}, have {}; skipping the rest of the buffer",
           totalVtxBytes, pos, reader.remaining());
  Log.warn("  hex dump around draw cmd (pos {}-{}):{}", dumpStart, dumpEnd - 1, hex);
  reader.skip(reader.remaining());
}

// Vertices a primitive actually uses: incomplete trailing primitives are never drawn, so they
// cannot join a later merged draw either.
static u16 usable_vertex_count(GXPrimitive prim, u16 vtxCount) noexcept {
  switch (prim) {
  case GX_QUADS:
    return vtxCount % 4 == 3 ? vtxCount : vtxCount - vtxCount % 4;
  case GX_TRIANGLES:
    return vtxCount - vtxCount % 3;
  case GX_TRIANGLESTRIP:
  case GX_TRIANGLEFAN:
    return vtxCount >= 3 ? vtxCount : 0;
  case GX_LINES:
    return vtxCount - vtxCount % 2;
  case GX_LINESTRIP:
    return vtxCount >= 2 ? vtxCount : 0;
  default:
    return vtxCount;
  }
}

static u32 calc_vtx_size(GXVtxFmt fmt) noexcept {
  u32 vtxSize = 0;
  const auto& vtxFmt = g_gxState.vtxFmts[fmt];
  for (int i = GX_VA_PNMTXIDX; i <= GX_VA_TEX7; ++i) {
    const auto& attrFmt = vtxFmt.attrs[i];
    switch (g_gxState.vtxDesc[i]) {
    case GX_NONE:
      break;
    case GX_DIRECT: {
      const auto attr = static_cast<GXAttr>(i);
      vtxSize += comp_type_size(attr, attrFmt.type) * comp_cnt_count(attr, attrFmt.cnt);
      break;
    }
    case GX_INDEX8:
      vtxSize += i == GX_VA_NRM && attrFmt.cnt == GX_NRM_NBT3 ? 3 : 1;
      break;
    case GX_INDEX16:
      vtxSize += i == GX_VA_NRM && attrFmt.cnt == GX_NRM_NBT3 ? 6 : 2;
      break;
    }
  }
  g_gxState.lastVtxFmt = fmt;
  g_gxState.lastVtxSize = vtxSize;
  return vtxSize;
}

// `vertexData` is the command-stream copy of the vertices staged at `vertRange`; interpolation reads
// it instead of the write-combined staging.
static void push_gx_draw(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, const u8* vertexData, gfx::Range vertRange,
                         gfx::Range idxRange, u32 numIndices, u64 owner = 0) noexcept {
  auto& state = g_gxState;
  auto& cache = sDrawCache;

  DrawImmediateData immediates{.vtxStart = vertRange.offset, .currentPnMtx = state.currentPnMtx};
  for (int i = GX_VA_POS; i <= GX_VA_TEX7; ++i) {
    if (state.vtxDesc[i] != GX_INDEX8 && state.vtxDesc[i] != GX_INDEX16) {
      continue;
    }
    auto& array = state.arrays[i];
    resolve_staged_array(array);
    if (array.cachedRange.size == 0) {
      stage_array(array);
    }
    immediates.arrayStart[i - GX_VA_POS] = array.cachedRange.offset;
  }

  const u8 lineMode = line_mode_for_prim(prim);
  const auto targetLayoutKey = gfx::get_render_target_layout().key;
  const bool pipelineValid = cache.hasPipeline && (state.dirty & DirtyPipeline) == 0 && cache.fmt == fmt &&
                             cache.lineMode == lineMode && cache.targetLayoutKey == targetLayoutKey;
  if (!pipelineValid) {
    const bool hadPipeline = cache.hasPipeline;
    const auto prevSampledTextures = cache.shaderInfo.sampledTextures;
    const auto prevSampledIndTextures = cache.shaderInfo.sampledIndTextures;
    populate_pipeline_config(cache.config, prim, fmt);
    cache.shaderInfo = build_shader_info(cache.config.shaderConfig);
    cache.pipelineRef = gfx::pipeline_ref(cache.config);
    cache.targetLayoutKey = targetLayoutKey;
    cache.fmt = fmt;
    cache.lineMode = lineMode;
    cache.hasPipeline = true;
    state.dirty = (state.dirty & ~DirtyPipeline) | DirtyUniform;
    if (!hadPipeline || prevSampledTextures != cache.shaderInfo.sampledTextures ||
        prevSampledIndTextures != cache.shaderInfo.sampledIndTextures) {
      cache.bindGeneration = 0;
    }
  }

  const bool bindGroupsValid =
      (state.dirty & DirtyTextures) == 0 && cache.bindGeneration == texture::current_bind_generation();
  if (!bindGroupsValid) {
    const auto prevBindGroup = cache.bindGroups.textureBindGroup;
    resolve_sampled_textures(cache.shaderInfo);
    cache.bindGroups = build_bind_groups(cache.shaderInfo);
    cache.bindGeneration = texture::current_bind_generation();
    state.dirty &= ~DirtyTextures;
    // For texture_size_bias uniform
    if (cache.bindGroups.textureBindGroup != prevBindGroup) {
      state.dirty |= DirtyUniform;
    }
  }

  const bool interpolate = frame_interpolation_active();
  const bool indexedMatrices = state.vtxDesc[GX_VA_PNMTXIDX] != GX_NONE;
  bool uniformValid = (state.dirty & DirtyUniform) == 0 && cache.uniformRange.size != 0 && cache.same_sources();
  // A block holds one interpolated live matrix, so each live matrix gets its own block.
  if (interpolate && uniformValid && cache.interpRecorded && !indexedMatrices &&
      cache.interpCurrentMatrix != state.currentPnMtx) {
    uniformValid = false;
  }
  // The number that finds a draw's block in a picture in between finds its vertices as well.
  if (owner != 0 || cache.owned) {
    uniformValid = false;
  }
  PnMtxUsage usage{};
  const uint8_t* vertices = nullptr;
  uint32_t vtxStride = 0;
  if (interpolate && vtxCount != 0) {
    vertices = vertexData;
    vtxStride = vertRange.size / vtxCount;
    usage = pn_mtx_usage(vertices, vtxCount, vtxStride);
  }
  if (!uniformValid) {
    const bool recordInterpolation = interpolate && vertices != nullptr;
    const bool copyUniform = recordInterpolation || gfx::detail::capturing_racer();
    cache.uniformRange = copyUniform ? build_uniform(cache.shaderInfo, cache.config.shaderConfig,
                                                             sInterpolationUniform, sBlendedFields)
                                             : build_uniform(cache.shaderInfo);
    state.dirty &= ~DirtyUniform;
    cache.blendedDraw = UINT32_MAX;
    cache.interpRecorded = false;
    cache.owned = false;
    if (recordInterpolation) {
      const size_t projectionOffset = 16 + (cache.shaderInfo.lineMode != 0 ? 16 : 0);
      const size_t positionOffset = projectionOffset + sizeof(Mat4x4<float>);
      const size_t normalOffset = positionOffset + sizeof(Mat3x4<float>) * (MaxPnMtx + MaxTexMtx);
      const uint8_t* uniformData = sInterpolationUniform.data();
      Mat4x4<float> projection;
      std::memcpy(&projection, uniformData + projectionOffset, sizeof(projection));

      const HashType drawShape = static_cast<HashType>(vtxCount) | (static_cast<HashType>(prim) << 16) |
                                 (static_cast<HashType>(fmt) << 24);
      cache.blendedDraw = record_interpolation_draw(
          InterpolatedDraw{
              .identity = make_interpolation_draw_identity(
                  draw_geometry_signature(vertices, vtxCount, vtxStride), xxh3_hash(cache.pipelineRef, drawShape),
                  xxh3_hash(cache.bindGroups.textureBindGroup), usage.topologySignature),
              .projection = projection,
              .usedPnMtxMask = usage.mask,
              .vertices = vtxCount,
              .solid = is_solid(),
              .flat = state.projType != GX_PERSPECTIVE,
              .owned = owner != 0,
              .textures = cache.bindGroups.textureBindGroupHandle,
          },
          InterpolatedUniformLayout{
              .sourceUniformData = uniformData,
              .uniformSize = cache.uniformRange.size,
              .stagedOffset = cache.uniformRange.offset,
              .projectionOffset = projectionOffset,
              .positionOffset = positionOffset,
              .normalOffset = normalOffset,
              .fields = &sBlendedFields,
              .currentMatrix = std::min<size_t>(state.currentPnMtx, MaxPnMtx - 1),
              .indexedMatrices = indexedMatrices,
          });
      cache.interpRecorded = true;
      for (size_t i = 0; i < MaxPnMtx; ++i) cache.matrixSources[i] = state.pnMtxSources[i].address;
      cache.interpCurrentMatrix = state.currentPnMtx;
      if (owner != 0) {
        cache.owned = true;
        record_interpolation_quad(owner, {vertices, size_t{vtxCount} * vtxStride}, vertRange.offset);
      }
    }
  } else if (interpolate && cache.interpRecorded && vertices != nullptr) {
    extend_interpolation_draw(usage.mask, vtxCount);
  }
  if (cache.config.shaderConfig.fogRangeEnabled) {
    const auto key = fog_range_lut_key();
    if (!cache.hasFogRange || cache.fogRangeKey != key) {
      cache.fogRange = push_fog_range_lut(key);
      cache.fogRangeKey = key;
      cache.hasFogRange = true;
    }
  }
  immediates.fogRangeBase = cache.fogRange.offset / sizeof(u32);

  state.dirty &= ~DirtyImmediates;

  uint32_t instanceCount = 1;
  if (prim == GX_LINES) {
    instanceCount = vtxCount / 2;
  } else if (prim == GX_LINESTRIP) {
    instanceCount = vtxCount - 1;
  } else if (prim == GX_POINTS) {
    instanceCount = vtxCount;
  }
  cache.lastDrawFmt = fmt;
  if (gfx::detail::capturing_racer()) gfx::detail::racer_config(cache.config);
  gfx::push_draw_command(DrawData{
      .pipeline = cache.pipelineRef,
      .textureBindGroup = cache.bindGroups.textureBindGroupHandle,
      .vertRange = vertRange,
      .idxRange = idxRange,
      .uniformRange = cache.uniformRange,
      .blendedDraw = cache.blendedDraw,
      .immediateData = immediates,
      .vtxCount = vtxCount,
      .indexCount = numIndices,
      .instanceCount = instanceCount,
      .dstAlpha = state.dstAlpha,
  });
}

static void handle_draw_unmerged(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, const u8* vertexData,
                                 gfx::Range vertRange, u64 owner) noexcept {
  ZoneScoped;
  u32 numIndices = 0;
  gfx::Range idxRange;

  if (prim != GX_TRIANGLES) {
    const auto& patterns = index_patterns();
    const auto indices = patterns.pattern(prim, vtxCount);
    numIndices = static_cast<u32>(indices.size());
    idxRange.offset = static_cast<u32>(gfx::IndexBufferSize + (indices.data() - patterns.indices.data()) * sizeof(u16));
    idxRange.size = static_cast<u32>(indices.size_bytes());
  }

  push_gx_draw(prim, fmt, vtxCount, vertexData, vertRange, idxRange, numIndices, owner);
}

// Whether interpolation can move the corners of a quad: they are complete in the vertices.
static bool has_own_corners(GXVtxFmt fmt) noexcept {
  const auto& position = g_gxState.vtxFmts[fmt].attrs[GX_VA_POS];
  for (int i = GX_VA_PNMTXIDX; i < GX_VA_POS; ++i) {
    if (g_gxState.vtxDesc[i] != GX_NONE) {
      return false;
    }
  }
  return g_gxState.vtxDesc[GX_VA_POS] == GX_DIRECT && position.type == GX_F32 && position.cnt == GX_POS_XYZ;
}

// The vertices of the primitive `at` bytes ahead, or 0 where a run ends: it has to be whole, made of triangles, in the
// same vertex format, and fit in the draw behind its `vertices`.
static u16 next_of_run(const ByteReader& reader, size_t at, GXVtxFmt fmt, u32 vtxSize, u32 vertices,
                       GXPrimitive& prim) noexcept {
  constexpr size_t kHead = 3;
  if (reader.remaining() - at < kHead) {
    return 0;
  }
  const u8* const head = reader.data() + reader.offset() + at;
  prim = static_cast<GXPrimitive>(head[0] & CP_OPCODE_MASK);
  switch (head[0] & CP_OPCODE_MASK) {
  case 0x88: // the hardware alias of the quad opcode
    prim = GX_QUADS;
    break;
  case GX_DRAW_QUADS:
  case GX_DRAW_TRIANGLES:
  case GX_DRAW_TRIANGLE_STRIP:
  case GX_DRAW_TRIANGLE_FAN:
    break;
  default:
    return 0;
  }
  const u16 count = read_bits<u16>(head + 1);
  const bool fits = (head[0] & CP_VAT_MASK) == fmt && usable_vertex_count(prim, count) == count &&
                    vertices + count <= 0xffff && size_t{count} * vtxSize <= reader.remaining() - at - kHead;
  return fits ? count : 0;
}

// mkw100: a mesh is many short strips with no command in between (a kart's shadow has about 70, drawn twice a picture).
// What has to be looked up before one can join the last draw is the same for all of them, so they join it together; the
// vertices, the indices and the draw come out as they do one by one. The reader stands at the vertices of the first.
// False, with nothing done: it is alone, or there is no room for all of them.
static bool merge_run(DrawData& draw, GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, u32 vtxSize,
                      ByteReader& reader) noexcept {
  size_t bytes = size_t{vtxCount} * vtxSize;
  u32 vertices = vtxCount, primitives = 1;
  GXPrimitive next = GX_TRIANGLES;
  while (const u16 count = next_of_run(reader, bytes, fmt, vtxSize, draw.vtxCount + vertices, next)) {
    bytes += 3 + size_t{count} * vtxSize;
    vertices += count;
    ++primitives;
  }
  if (primitives == 1) {
    return false;
  }
  const bool staticIndices = draw.idxRange.offset >= gfx::IndexBufferSize;
  const size_t earlier = staticIndices ? draw.idxRange.size : draw.indexCount == 0 ? draw.vtxCount * sizeof(u16) : 0;
  if (!staging_has_room(size_t{vertices} * vtxSize, size_t{3} * vertices * sizeof(u16) + earlier)) {
    return false;
  }

  static ByteBuffer vertexData, indexData;
  vertexData.clear();
  indexData.clear();
  if (staticIndices) {
    const auto first = (draw.idxRange.offset - gfx::IndexBufferSize) / sizeof(u16);
    indexData.append(index_patterns().indices.data() + first, draw.idxRange.size);
    draw.idxRange = {};
  }
  const bool hadIndexRange = draw.idxRange.size != 0;
  const u8* const data = reader.data() + reader.offset();
  const auto add = [&](GXPrimitive type, u16 count, const u8* from) {
    vertexData.append(from, size_t{count} * vtxSize);
    if (draw.indexCount == 0 && type != GX_TRIANGLES) {
      draw.indexCount = prepare_idx_buffer(indexData, GX_TRIANGLES, 0, static_cast<u16>(draw.vtxCount));
    }
    if (draw.indexCount != 0) {
      draw.indexCount += prepare_idx_buffer(indexData, type, static_cast<u16>(draw.vtxCount), count);
    }
    draw.vtxCount += count;
  };
  add(prim, vtxCount, data);
  for (size_t at = size_t{vtxCount} * vtxSize; at < bytes;) {
    const u16 count = next_of_run(reader, at, fmt, vtxSize, draw.vtxCount, next);
    add(next, count, data + at + 3);
    at += 3 + size_t{count} * vtxSize;
  }

  const gfx::Range vertRange = gfx::push_verts(vertexData.data(), vertexData.size(), 0);
  CHECK(draw.vertRange.offset + draw.vertRange.size == vertRange.offset, "Non-consecutive vertex ranges ({} < {})",
        draw.vertRange.offset + draw.vertRange.size, vertRange.offset);
  draw.vertRange.size += vertRange.size;
  if (draw.indexCount != 0) {
    const gfx::Range idxRange = gfx::push_indices(indexData.data(), indexData.size(), hadIndexRange ? 0 : 4);
    if (hadIndexRange) {
      CHECK(draw.idxRange.offset + draw.idxRange.size == idxRange.offset, "Non-consecutive index ranges ({} < {})",
            draw.idxRange.offset + draw.idxRange.size, idxRange.offset);
      draw.idxRange.size += idxRange.size;
    } else {
      draw.idxRange = idxRange;
    }
  }
  if (sDrawCache.interpRecorded && frame_interpolation_active()) {
    extend_interpolation_draw(pn_mtx_usage(vertexData.data(), static_cast<u16>(vertices), vtxSize).mask, vertices);
  }
  gfx::detail::increment_merged_draw_count(primitives);
  reader.skip(bytes);
  return true;
}

static void draw_prim(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, ByteReader& reader) noexcept {
  ZoneScoped;
  u32 vtxSize;
  if (g_gxState.lastVtxFmt == fmt)
    LIKELY { vtxSize = g_gxState.lastVtxSize; }
  else
    UNLIKELY { vtxSize = calc_vtx_size(fmt); }

  u32 totalVtxBytes = vtxCount * vtxSize;
  if (totalVtxBytes > reader.remaining())
    UNLIKELY {
      handle_draw_overrun(totalVtxBytes, reader);
      return;
    }

  const u64 owner = std::exchange(g_gxState.vertexOwner, 0);
  const u16 usableCount = usable_vertex_count(prim, vtxCount);
  const bool culledAll =
      g_gxState.cullMode == GX_CULL_ALL && prim != GX_LINES && prim != GX_LINESTRIP && prim != GX_POINTS;
  if (usableCount == 0 || culledAll) {
    reader.skip(totalVtxBytes);
    return;
  }
  if (usableCount != vtxCount) {
    const u32 usableBytes = usableCount * vtxSize;
    const auto usableData = reader.take(usableBytes);
    reader.skip(totalVtxBytes - usableBytes);
    ByteReader usableReader{usableData.data(), usableData.size()};
    draw_prim(prim, fmt, usableCount, usableReader);
    return;
  }

  const bool owned =
      owner != 0 && prim == GX_QUADS && vtxCount == 4 && frame_interpolation_active() && has_own_corners(fmt);
  const bool cleanState = g_gxState.dirty == 0 && sDrawCache.same_sources() &&
                          fmt == sDrawCache.lastDrawFmt && sDrawCache.lineMode == 0 &&
                          owned == sDrawCache.owned && prim != GX_LINES && prim != GX_LINESTRIP && prim != GX_POINTS;
  auto* lastDraw = cleanState ? gfx::get_last_draw_command<DrawData>() : nullptr;
  const bool canMerge = lastDraw != nullptr && lastDraw->instanceCount == 1 &&
                        u32(lastDraw->vtxCount) + vtxCount <= 0xffff;
  // MKW100_TEST_PRIMITIVE_RUNS=0 (tests): one by one.
  static const bool runs = [] {
    const char* v = std::getenv("MKW100_TEST_PRIMITIVE_RUNS");
    return v == nullptr || *v != '0';
  }();
  if (canMerge && runs && !owned && merge_run(*lastDraw, prim, fmt, vtxCount, vtxSize, reader)) {
    return;
  }

  const bool staticIndices = canMerge && lastDraw->idxRange.offset >= gfx::IndexBufferSize;
  size_t indexBytes = 0;
  if (canMerge && (lastDraw->indexCount != 0 || prim != GX_TRIANGLES)) {
    indexBytes = size_t{3} * vtxCount * sizeof(u16);
    if (staticIndices) {
      indexBytes += lastDraw->idxRange.size;
    } else if (lastDraw->indexCount == 0) {
      indexBytes += lastDraw->vtxCount * sizeof(u16);
    }
  }
  if (!draw_fits_staging(totalVtxBytes, indexBytes)) {
    reader.skip(totalVtxBytes);
    return;
  }

  // Push raw vertex data to buffer. Merged draws must remain contiguous with the previous range.
  const auto vertexData = reader.take(totalVtxBytes);
  gfx::Range vertRange = gfx::push_verts(vertexData.data(), vertexData.size(), canMerge ? 0 : 4);

  // Try to merge with previous draw call
  if (canMerge) {
    u32 numIndices = 0;
    gfx::Range idxRange;
    static ByteBuffer idxBuf;
    if (staticIndices) {
      const auto first = (lastDraw->idxRange.offset - gfx::IndexBufferSize) / sizeof(u16);
      idxBuf.append(index_patterns().indices.data() + first, lastDraw->idxRange.size);
      lastDraw->idxRange = {};
    }
    const bool hadIndexRange = lastDraw->idxRange.size != 0;
    if (lastDraw->indexCount == 0 && prim != GX_TRIANGLES) {
      // Generate triangle index buffer for previous draw
      lastDraw->indexCount = prepare_idx_buffer(idxBuf, GX_TRIANGLES, 0, lastDraw->vtxCount);
    }
    if (lastDraw->indexCount != 0) {
      numIndices += prepare_idx_buffer(idxBuf, prim, lastDraw->vtxCount, vtxCount);
      idxRange = gfx::push_indices(idxBuf.data(), idxBuf.size(), hadIndexRange ? 0 : 4);
      idxBuf.clear();
    }
    CHECK(lastDraw->vertRange.offset + lastDraw->vertRange.size == vertRange.offset,
          "Non-consecutive vertex ranges ({} < {})", lastDraw->vertRange.offset + lastDraw->vertRange.size,
          vertRange.offset);
    if (hadIndexRange) {
      CHECK(lastDraw->idxRange.offset + lastDraw->idxRange.size == idxRange.offset,
            "Non-consecutive index ranges ({} < {})", lastDraw->idxRange.offset + lastDraw->idxRange.size,
            idxRange.offset);
    }
    lastDraw->vertRange.size += vertRange.size;
    if (lastDraw->idxRange.size == 0) {
      lastDraw->idxRange = idxRange;
    } else {
      lastDraw->idxRange.size += idxRange.size;
    }
    lastDraw->vtxCount += vtxCount;
    lastDraw->indexCount += numIndices;
    if (owned) {
      record_interpolation_quad(owner, vertexData, vertRange.offset);
    } else if (sDrawCache.interpRecorded && frame_interpolation_active() && vtxCount != 0) {
      extend_interpolation_draw(pn_mtx_usage(vertexData.data(), vtxCount, vtxSize).mask, vtxCount);
    }
    gfx::detail::increment_merged_draw_count();
    return;
  }

  handle_draw_unmerged(prim, fmt, vtxCount, vertexData.data(), vertRange, owned ? owner : 0);
}

static void handle_draw(u8 cmd, ByteReader& reader) noexcept {
  const auto fmt = static_cast<GXVtxFmt>(cmd & CP_VAT_MASK);
  auto prim = static_cast<GXPrimitive>(cmd & CP_OPCODE_MASK);
  // 0x88 is the hardware alias of the quad opcode.
  if (prim == static_cast<GXPrimitive>(0x88)) {
    prim = GX_QUADS;
  }
  draw_prim(prim, fmt, reader.read<u16>(), reader);
}

void handle_aurora(ByteReader& reader) noexcept {
  ZoneScoped;
  const u16 subCmd = reader.read<u16>();

  if (subCmd == 0x52) {
    const u8 action = reader.read<u8>();
    const u32 key = reader.read<u32>();
    float view[12]{};
    if (action == 1 || action == 3 || action == 4) {
      for (float& value : view) value = reader.read<f32>();
    }
    gfx::detail::racer_model(action, key, view);
    if (action == 1) g_gxState.dirty |= DirtyUniform;
    g_gxState.dirty |= DirtyImmediates;
  } else if (subCmd == GX_AURORA_LOAD_VIEWPORT_RENDER) {
    const f32 left = reader.read<f32>();
    const f32 top = reader.read<f32>();
    const f32 width = reader.read<f32>();
    const f32 height = reader.read<f32>();
    const f32 nearZ = reader.read<f32>();
    const f32 farZ = reader.read<f32>();
    set_render_viewport({
        .left = left,
        .top = top,
        .width = width,
        .height = height,
        .znear = nearZ,
        .zfar = farZ,
    });
  } else if (subCmd == GX_AURORA_LOAD_SCISSOR_RENDER) {
    const s32 left = reader.read<s32>();
    const s32 top = reader.read<s32>();
    const s32 width = reader.read<s32>();
    const s32 height = reader.read<s32>();
    set_render_scissor({left, top, width, height});
  } else if (subCmd == GX_AURORA_LOAD_PROJECTION_FULL) {
    auto& proj = g_gxState.proj;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        proj[r][c] = reader.read<f32>();
      }
    }
    // Invalidate projection XF regs
    for (u32 reg = 0x20; reg <= 0x26; ++reg) {
      g_gxState.xfRegValid.reset(reg);
    }
    g_gxState.dirty |= DirtyUniform;
  } else if (subCmd == GX_AURORA_MTX_SOURCE) {
    const u8 slot = reader.read<u8>();
    const u64 address = reader.read<u64>();
    CHECK(slot < MaxPnMtx, "invalid position matrix slot {}", slot);
    g_gxState.pnMtxSources[slot] = {.address = address};
  } else if (subCmd == GX_AURORA_MTX_ARRAY_OBJECT) {
    g_gxState.pnMtxArrayObject = reader.read<u64>();
  } else if (subCmd == GX_AURORA_VERTEX_OWNER) {
    g_gxState.vertexOwner = reader.read<u64>();
  } else if (subCmd >= GX_AURORA_LOAD_ARRAYBASE && subCmd <= (GX_AURORA_LOAD_ARRAYBASE | 0x0f)) {
    const u32 attrIdx = subCmd - GX_AURORA_LOAD_ARRAYBASE + GX_VA_POS;
    const u64 arrayAddr = reader.read<u64>();
    const u32 arraySize = reader.read<u32>();
    const bool le = reader.read<u8>() == 1;

    auto& array = g_gxState.arrays[attrIdx];
    const auto newData = reinterpret_cast<void*>(arrayAddr);
    if (array.data != newData || array.size != arraySize || array.le != le) {
      if (array.le != le) {
        // Endianness is baked into the shader
        g_gxState.dirty |= DirtyPipeline;
      }
      array.data = newData;
      array.size = arraySize;
      array.le = le;
      array.cachedRange = {};
      g_gxState.dirty |= DirtyImmediates;
    }
  } else if (subCmd == GX_AURORA_LOAD_TEX_POINTER) {
	const auto id = reader.read<u8>();
	CHECK(id < MaxTextures, "invalid texture map id {}", id);
	auto& slot = g_gxState.loadedTextures[id];
	slot.data = reinterpret_cast<const void*>(reader.read<u64>());
	slot.mWidth = 0;
	slot.mHeight = 0;
	slot.mFormat = gfx::InvalidTextureFormat;
	slot.texObjId = 0;
	slot.texDataVersion = 0;
	slot.flags = 0;
	if (((slot.mode1 >> 8) & 0xff) != 0) {
		slot.flags |= 1;
	}
	g_gxState.dirty |= DirtyTextures;
  } else if (subCmd == GX_AURORA_LOAD_TLUT_POINTER) {
	const auto id = reader.read<u8>();
	CHECK(id < MaxTluts, "invalid tlut slot {}", id);
	auto& slot = g_gxState.loadedTluts[id];
	slot.data = reinterpret_cast<const void*>(reader.read<u64>());
	slot.format = static_cast<GXTlutFmt>(reader.read<u32>());
	slot.numEntries = reader.read<u16>();
	slot.tlutObjId = 0;
	slot.tlutDataVersion = 0;
	slot.flags = 0;
	g_gxState.dirty |= DirtyTextures;
  } else if (subCmd == GX_AURORA_LOAD_TEXOBJ) {
    const auto texMapId = reader.read<u8>();
    CHECK(texMapId < MaxTextures, "invalid texture map id {}", texMapId);
    auto& slot = g_gxState.loadedTextures[texMapId];
    const auto newData = reinterpret_cast<const void*>(reader.read<u64>());
    const u32 newWidth = reader.read<u32>();
    const u32 newHeight = reader.read<u32>();
    const auto newFormat = static_cast<GXTexFmt>(reader.read<u32>());
    const auto newTlut = static_cast<GXTlut>(reader.read<u32>());
    u8 newFlags = slot.flags & ~0x80u; // Reset no-cache flag
    if (reader.read<u8>() != 0) {
      newFlags |= 1u;
    } else {
      newFlags &= ~1u;
    }
    const u32 newTexObjId = reader.read<u32>();
    const u32 newTexDataVersion = reader.read<u32>();
    if (slot.data != newData || slot.mWidth != newWidth || slot.mHeight != newHeight ||
        slot.mFormat != static_cast<u32>(newFormat) || slot.tlut != newTlut || slot.flags != newFlags ||
        slot.texObjId != newTexObjId || slot.texDataVersion != newTexDataVersion) {
      slot.data = newData;
      slot.mWidth = newWidth;
      slot.mHeight = newHeight;
      slot.mFormat = newFormat;
      slot.tlut = newTlut;
      slot.flags = newFlags;
      slot.texObjId = newTexObjId;
      slot.texDataVersion = newTexDataVersion;
      g_gxState.dirty |= DirtyTextures;
    }
  } else if (subCmd == GX_AURORA_LOAD_TLUT) {
    const auto idx = reader.read<u8>();
    CHECK(idx < MaxTluts, "invalid tlut slot {}", idx);
    auto& slot = g_gxState.loadedTluts[idx];
    const auto newData = reinterpret_cast<const void*>(reader.read<u64>());
    const auto newFormat = static_cast<GXTlutFmt>(reader.read<u32>());
    const u16 newNumEntries = reader.read<u16>();
    const u32 newTlutObjId = reader.read<u32>();
    const u32 newTlutDataVersion = reader.read<u32>();
    const u8 newFlags = slot.flags & ~0x80u; // Reset no-cache flag
    if (slot.data != newData || slot.format != newFormat || slot.numEntries != newNumEntries ||
        slot.tlutObjId != newTlutObjId || slot.tlutDataVersion != newTlutDataVersion || slot.flags != newFlags) {
      if (slot.tlutObjId != newTlutObjId || slot.tlutDataVersion != newTlutDataVersion) {
        texture::invalidate_bindings();
      }
      slot.data = newData;
      slot.format = newFormat;
      slot.numEntries = newNumEntries;
      slot.tlutObjId = newTlutObjId;
      slot.tlutDataVersion = newTlutDataVersion;
      slot.flags = newFlags;
      g_gxState.dirty |= DirtyTextures;
    }
  } else if (subCmd == GX2_SET_POLYGON_OFFSET) {
    const f32 frontOffset = reader.read<f32>();
    const f32 frontScale = reader.read<f32>();
    const f32 backOffset = reader.read<f32>();
    const f32 backScale = reader.read<f32>();
    const f32 clamp = reader.read<f32>();
    if (g_gxState.frontOffset != frontOffset || g_gxState.frontScale != frontScale ||
        g_gxState.backOffset != backOffset || g_gxState.backScale != backScale || g_gxState.clamp != clamp) {
      g_gxState.frontOffset = frontOffset;
      g_gxState.frontScale = frontScale;
      g_gxState.backOffset = backOffset;
      g_gxState.backScale = backScale;
      g_gxState.clamp = clamp;
      g_gxState.dirty |= DirtyPipeline;
    }
  } else if (subCmd == GX_AURORA_SET_DRAWS_BLOCKING) {
    const bool blocking = reader.read<u8>() != 0;
    if (g_gxState.drawsBlocking != blocking) {
      g_gxState.drawsBlocking = blocking;
      g_gxState.dirty |= DirtyPipeline;
    }
  } else if (subCmd == GX_AURORA_INVALIDATE_TEX_ALL) {
    texture::invalidate_sources();
  } else if (subCmd == GX_AURORA_LOAD_COPY_SRC) {
    const s32 left = reader.read<s32>();
    const s32 top = reader.read<s32>();
    const s32 width = reader.read<s32>();
    const s32 height = reader.read<s32>();
    g_gxState.texCopySrc = {left, top, width, height};
  } else if (subCmd == GX_AURORA_LOAD_COPY_DST) {
    g_gxState.texCopyDstWidth = reader.read<u32>();
    g_gxState.texCopyDstHeight = reader.read<u32>();
    g_gxState.texCopyFmt = static_cast<GXTexFmt>(reader.read<u32>());
    reader.skip(1); // mipmap is not implemented, but remains part of the command payload
    g_gxState.texCopyDstWide = true;
  } else if (subCmd == GX_AURORA_LOAD_COPY_DEST) {
    g_gxState.texCopyDest = reinterpret_cast<const void*>(reader.read<u64>());
  } else if (subCmd == GX_AURORA_READBACK_CAPTURE_PEEKS) {
    readback::handle_capture_peeks(reader);
  } else if (subCmd == GX_AURORA_READBACK_CAPTURE_COPIES) {
    readback::handle_capture_copies(reader);
  } else if (subCmd == GX_AURORA_BEGIN_OFFSCREEN) {
    const u32 width = reader.read<u32>();
    const u32 height = reader.read<u32>();
    gfx::begin_offscreen(width, height);
  } else if (subCmd == GX_AURORA_END_OFFSCREEN) {
    gfx::end_offscreen();
  } else if (subCmd == GX_AURORA_DESTROY_TEXOBJ) {
    evict_texture_object(reader.read<u32>());
  } else if (subCmd == GX_AURORA_DESTROY_TLUT) {
    evict_tlut_object(reader.read<u32>());
  } else if (subCmd == GX_AURORA_DESTROY_COPY_TEX) {
    evict_copy_texture(reinterpret_cast<const void*>(reader.read<u64>()));
  } else if (subCmd == GX_AURORA_DRAW_SIZED) {
    const u8 cmd = reader.read<u8>();
    const u32 byteLen = reader.read<u32>();
    const GXVtxFmt fmt = static_cast<GXVtxFmt>(cmd & CP_VAT_MASK);
    const GXPrimitive prim = static_cast<GXPrimitive>(cmd & CP_OPCODE_MASK);
    if (byteLen != 0) {
      u32 vtxSize;
      if (g_gxState.lastVtxFmt == fmt) {
        vtxSize = g_gxState.lastVtxSize;
      } else {
        vtxSize = calc_vtx_size(fmt);
      }
      AURORA_ASSERT(vtxSize != 0 && byteLen % vtxSize == 0,
                    "GX_AURORA_DRAW_SIZED: {} bytes is not a whole number of size-{} vertices", byteLen, vtxSize);
      u32 vtxCount = byteLen / vtxSize;
      AURORA_ASSERT(vtxCount <= 0xFFFF, "GX_AURORA_DRAW_SIZED: too many vertices ({})", vtxCount);
      draw_prim(prim, fmt, static_cast<u16>(vtxCount), reader);
    }
  } else if (subCmd == GX_AURORA_DRAW_INDEXED) {
    ZoneScopedN("DRAW_INDEXED");
    const u8 cmd = reader.read<u8>();
    const u16 vtxCount = reader.read<u16>();
    const u32 indexCount = reader.read<u32>();
    const GXVtxFmt fmt = static_cast<GXVtxFmt>(cmd & CP_VAT_MASK);
    const GXPrimitive prim = static_cast<GXPrimitive>(cmd & CP_OPCODE_MASK);
    AURORA_ASSERT(prim == GX_TRIANGLES, "GX_AURORA_DRAW_INDEXED: primitive must be GX_TRIANGLES, got {}",
                  static_cast<u32>(prim));
    const size_t idxBytes = static_cast<size_t>(indexCount) * sizeof(u16);
    u32 vtxSize;
    if (g_gxState.lastVtxFmt == fmt) {
      vtxSize = g_gxState.lastVtxSize;
    } else {
      vtxSize = calc_vtx_size(fmt);
    }
    const u32 totalVtxBytes = vtxCount * vtxSize;
    if (!draw_fits_staging(totalVtxBytes, idxBytes)) {
      reader.skip(idxBytes);
      reader.skip(totalVtxBytes);
      return;
    }
    // Index data is always host-endian; push it to the GPU buffer as-is
    const auto indexData = reader.take(idxBytes);
    const gfx::Range idxRange = gfx::push_indices(indexData.data(), indexData.size(), 4);
    const auto vertexData = reader.take(totalVtxBytes);
    const gfx::Range vertRange = gfx::push_verts(vertexData.data(), vertexData.size(), 4);
    if (indexCount != 0) {
      push_gx_draw(prim, fmt, vtxCount, vertexData.data(), vertRange, idxRange, indexCount);
    }
  } else if (subCmd == GX_AURORA_DEBUG_GROUP_PUSH) {
    auto label = reader.read_string();
    gfx::push_debug_group(std::move(label));
  } else if (subCmd == GX_AURORA_DEBUG_GROUP_POP) {
    pop_debug_group();
  } else if (subCmd == GX_AURORA_DEBUG_MARKER_INSERT) {
    auto label = reader.read_string();
    gfx::insert_debug_marker(std::move(label));
  }

  else {
    Log.error("Unknown Aurora subcommand: {:04X}", subCmd);
  }
}

std::span<const u16> static_indices() noexcept { return index_patterns().indices; }

void clear_draw_cache() noexcept {
  sDrawCache.bindGeneration = 0;
  sDrawCache.uniformRange = {};
  sDrawCache.owned = false;
  sDrawCache.fogRange = {};
  sDrawCache.hasFogRange = false;
}

void clear_staged_arrays() noexcept {
  for (auto& array : g_gxState.arrays) {
    array.cachedRange = {};
  }
  sStagedArrays.clear();
}

} // namespace aurora::gx::fifo

extern "C" void aurora_racer_model(uint32_t action, uint32_t key, const float* view) {
  using namespace aurora::gx::fifo;
  write_u8(GX_AURORA);
  write_u16(0x52);
  write_u8(static_cast<uint8_t>(action));
  write_u32(key);
  if (view) {
    for (int i = 0; i < 12; ++i) write_f32(view[i]);
  }
  finish_draw();
}
