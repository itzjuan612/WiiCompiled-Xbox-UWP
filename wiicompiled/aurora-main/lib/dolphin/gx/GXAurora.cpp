#include "dolphin/gx/GXAurora.h"

#include <limits>

#include "__gx.h"
#include "gx.hpp"
#include "../../window.hpp"

#include "../../gfx/readback/readback.hpp"
#include "../../gx/fifo.hpp"
#include "../../gx/frame_interpolation.hpp"
#include "../../gx/readback.hpp"

static void GXWriteString(const char* label) {
  auto length = strlen(label);

  if (length > std::numeric_limits<u16>::max()) {
    Log.warn("Debug marker size over u16 max, truncating");
    length = std::numeric_limits<u16>::max();
  }

  GX_WRITE_U16(length);
  GX_WRITE_DATA(label, length);
}

void GXPushDebugGroup(const char* label) {
  GX_WRITE_AURORA(GX_AURORA_DEBUG_GROUP_PUSH);
  GXWriteString(label);
}

void GXPopDebugGroup() { GX_WRITE_AURORA(GX_AURORA_DEBUG_GROUP_POP); }

void GXApplyBPReg(u8 reg, u32 value) {
  switch (reg) {
  case 0x45: // draw done
  case 0x47: // token
  case 0x48: // token interrupt
  case 0x52: // EFB copy trigger: copies go through GXCopyTex/GXCopyDisp
    return;
  default:
    GX_WRITE_RAS_REG((static_cast<u32>(reg) << 24) | (value & 0xFFFFFF));
  }
}

void GXInsertDebugMarker(const char* label) {
  GX_WRITE_AURORA(GX_AURORA_DEBUG_MARKER_INSERT);
  GXWriteString(label);
}

void AuroraSetViewportPolicy(AuroraViewportPolicy policy) { aurora::gx::set_viewport_policy(policy); }

void AuroraGetSurfaceSize(u32* width, u32* height) {
  const auto windowSize = aurora::window::get_window_size();
  if (width != nullptr) {
    *width = windowSize.native_fb_width;
  }
  if (height != nullptr) {
    *height = windowSize.native_fb_height;
  }
}

void AuroraGetRenderSize(u32* width, u32* height) {
  const auto windowSize = aurora::window::get_window_size();
  if (width != nullptr) {
    *width = windowSize.fb_width;
  }
  if (height != nullptr) {
    *height = windowSize.fb_height;
  }
}

void AuroraGXSync() {
  GXFlush();
  aurora::gx::fifo::drain();
}

void AuroraSetDrawsBlocking(bool blocking) {
  GX_WRITE_AURORA(GX_AURORA_SET_DRAWS_BLOCKING);
  GX_WRITE_U8(blocking);
}

void GXSetViewportRender(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
  GX_WRITE_AURORA(GX_AURORA_LOAD_VIEWPORT_RENDER);
  GX_WRITE_F32(left);
  GX_WRITE_F32(top);
  GX_WRITE_F32(wd);
  GX_WRITE_F32(ht);
  GX_WRITE_F32(nearz);
  GX_WRITE_F32(farz);
}

void GXSetScissorRender(u32 left, u32 top, u32 wd, u32 ht) {
  GX_WRITE_AURORA(GX_AURORA_LOAD_SCISSOR_RENDER);
  GX_WRITE_U32(left);
  GX_WRITE_U32(top);
  GX_WRITE_U32(wd);
  GX_WRITE_U32(ht);
}

void GXSetProjectionFull(const void* mtx) {
  const f32* values = reinterpret_cast<const f32*>(mtx);
  GX_WRITE_AURORA(GX_AURORA_LOAD_PROJECTION_FULL);
  for (int i = 0; i < 16; ++i) {
    GX_WRITE_F32(values[i]);
  }
}

static void set_matrix_source(u32 id, u64 source) {
  CHECK(id >= GX_PNMTX0 && id <= GX_PNMTX9, "invalid pn mtx {}", static_cast<int>(id));
  if (aurora::gx::frame_interpolation_fps() == 0) {
    return;
  }
  GX_WRITE_AURORA(GX_AURORA_MTX_SOURCE);
  GX_WRITE_U8(static_cast<u8>(id / 3));
  GX_WRITE_U64(source);
}

void GXSetPosMtxSource(u32 id, const void* source) {
  set_matrix_source(id, static_cast<u64>(reinterpret_cast<uintptr_t>(source)));
}

void GXSetPosMtxObject(u32 id, u64 object, u32 index) {
  set_matrix_source(id, aurora::gx::object_matrix(object, index));
}

void GXSetPosMtxArrayObject(u64 object) {
  if (aurora::gx::frame_interpolation_fps() == 0) {
    return;
  }
  GX_WRITE_AURORA(GX_AURORA_MTX_ARRAY_OBJECT);
  GX_WRITE_U64(object);
}

void GXSetVertexOwner(u64 key) {
  if (aurora::gx::frame_interpolation_fps() == 0) {
    return;
  }
  GX_WRITE_AURORA(GX_AURORA_VERTEX_OWNER);
  GX_WRITE_U64(key);
}

void GX2SetPolygonOffset(f32 mFrontOffset, f32 mFrontScale, f32 mBackOffset, f32 mBackScale, f32 mClamp) {
  GX_WRITE_AURORA(GX2_SET_POLYGON_OFFSET);
  GX_WRITE_F32(mFrontOffset);
  GX_WRITE_F32(mFrontScale);
  GX_WRITE_F32(mBackOffset);
  GX_WRITE_F32(mBackScale);
  GX_WRITE_F32(mClamp);
}

void GXCreateFrameBuffer(u32 width, u32 height) {
  GX_WRITE_AURORA(GX_AURORA_BEGIN_OFFSCREEN);
  GX_WRITE_U32(width);
  GX_WRITE_U32(height);
  aurora::gx::fifo::publish();
}

void GXRestoreFrameBuffer() {
  GX_WRITE_AURORA(GX_AURORA_END_OFFSCREEN);
  aurora::gx::fifo::publish();
}

AuroraReadbackStream AuroraReadbackCreateStream() { return aurora::gfx::readback::create_stream(); }

void AuroraReadbackDestroyStream(AuroraReadbackStream stream) { aurora::gfx::readback::destroy_stream(stream); }

GXBool AuroraReadbackCapturePeeks(AuroraReadbackStream stream, const AuroraReadbackPeekRequest* requests, u32 count) {
  return aurora::gx::readback::capture_peeks(stream, requests, count, __gx->alphaRead);
}

GXBool AuroraReadbackCaptureCopies(AuroraReadbackStream stream, const AuroraReadbackCopySrc* srcs, u32 count) {
  return aurora::gx::readback::capture_copies(stream, srcs, count);
}

GXBool AuroraReadbackGet(AuroraReadbackStream stream, AuroraReadbackDest* dests, u32 count) {
  return aurora::gx::readback::get(stream, dests, count);
}
