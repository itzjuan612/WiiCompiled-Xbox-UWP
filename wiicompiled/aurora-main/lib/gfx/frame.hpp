#pragma once

#include "resources.hpp"
#include "frame_packet.hpp"

#include <optional>

namespace aurora::gfx::detail {

// Three slots: with frame interpolation the render worker keeps a frame's slot while it paces
// that frame's presents across the next retrace period, and with two the producer could not begin
// the frame after next until then, stalling the game thread for most of its frame budget.
inline constexpr size_t FrameSlotCount = 3;
// Frames whose staging may be in use at once, the ones the GPU has yet to finish included. The producer waits past
// this, which bounds the staging pool.
inline constexpr size_t StagingFrameCount = FrameSlotCount + 3;
// Frame staging is paged into pooled mapped buffers of this size (a power of two).
inline constexpr size_t StagingChunkSize = 512 * 1024;
// Chunks created up front. The pool never shrinks below their total size.
inline constexpr size_t StagingWarmChunks = 48;
// Surplus buffers are freed once this many frames went by without needing them.
inline constexpr uint64_t StagingIdleFrames = 300;

// Takes a mapped buffer of at least `size` bytes from the pool, creating one when none is free. `data` is null if it
// could not be mapped.
StagingBuffer acquire_staging_buffer(size_t size);

struct RegisteredDrawType {
  DrawCallback draw = nullptr;
  void* userdata = nullptr;
};

struct RegisteredEncoderTaskType {
  EncoderTaskCallback callback = nullptr;
  void* userdata = nullptr;
  EncoderTaskCompletionCallback afterSubmit = nullptr;
};

std::optional<RegisteredDrawType> find_runtime_draw_type(DrawTypeId id);
std::optional<RegisteredEncoderTaskType> find_runtime_encoder_task_type(EncoderTaskId id);

} // namespace aurora::gfx::detail

namespace aurora::gfx {
void initialize();
void shutdown();
bool begin_frame();
void end_frame(EndFrameCallback callback);
uint32_t current_frame() noexcept;
void gpu_synchronize();
void after_present() noexcept;
float calculate_fps() noexcept;
} // namespace aurora::gfx
