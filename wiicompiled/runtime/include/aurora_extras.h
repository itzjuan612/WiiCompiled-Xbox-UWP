// mkw100: what patches/aurora adds to the drawing library. Our builds always have the patches. GitHub's checks build the runtime
// against the library as it is (aurora-main), and there these do nothing.
#pragma once

#include <aurora/aurora.h>
#include <aurora/gfx.h>

#include <cstdint>

#ifdef AURORA_MKW100
inline constexpr bool kRacerInstancing = true;
extern "C" bool aurora_racer_cached(uint32_t epoch, uint32_t key);
extern "C" void aurora_racer_model(uint32_t action, uint32_t key, const float* view);
#else
inline constexpr bool kRacerInstancing = false;
inline bool aurora_racer_cached(uint32_t, uint32_t) { return false; }
inline void aurora_racer_model(uint32_t, uint32_t, const float*) {}

inline void aurora_set_frame_buffers(uint64_t, uint64_t, uint64_t, uint64_t, uint32_t) {}
inline float aurora_get_frame_buffer_use() { return 0.0f; }

struct AuroraCapturedFrame {
    const uint8_t* data;
    uint32_t stride, width, height;
    uint64_t stamp;
};
using AuroraCaptureCallback = void (*)(const AuroraCapturedFrame* frame, void* user);
inline void aurora_begin_capture(AuroraCaptureCallback, void*, uint32_t, uint32_t) {}
inline void aurora_capture_frame(uint64_t) {}
inline void aurora_poll_captures() {}
#endif
