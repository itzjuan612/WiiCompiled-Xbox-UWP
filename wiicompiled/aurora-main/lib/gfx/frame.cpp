#include <condition_variable>
#include "../gx/command_processor.hpp"
#include "../gx/frame_interpolation.hpp"
#include "encoding.hpp"
#include "frame.hpp"

#include "pipeline_cache.hpp"
#include "readback/readback.hpp"
#include "capture.hpp"
#include "depth_peek.hpp"
#include "color_peek.hpp"
#include "presentation.hpp"
#include "recording.hpp"
#include "render_worker.hpp"
#include "resource_cache.hpp"
#include "tex_copy_conv.hpp"
#include "tex_palette_conv.hpp"
#include "texture_replacement.hpp"
#include "../gx/gx.hpp"
#ifdef AURORA_ENABLE_RMLUI
#include "../rmlui/pipeline.hpp"
#endif
#include "../webgpu/gpu.hpp"
#include "../webgpu/gpu_prof.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <tracy/Tracy.hpp>

namespace aurora::gfx {
using namespace detail;
using webgpu::g_device;
using webgpu::g_instance;
using webgpu::g_queue;

namespace {
constexpr Module Log{"aurora::gfx"};
std::atomic<float> sFrameBufferUse{0.f};

Resources g_resources;
std::mutex g_progressMutex;
std::condition_variable g_progressChanged;
uint64_t g_progressGeneration = 0;

void notify_gpu_progress() {
  {
    std::lock_guard lock{g_progressMutex};
    ++g_progressGeneration;
  }

  g_progressChanged.notify_all();
}

struct FreeStagingBuffer {
  wgpu::Buffer buffer;
  size_t size = 0;
  uint64_t freedFrame = 0;
};

// Pending maps share ownership, so one that completes after a shutdown never reaches the next session's pool.
struct StagingPool {
  // Never held while calling into Dawn, which may run map callbacks on any thread and inside any call.
  std::mutex mutex;
  // Mapped buffers, the most recently used last.
  std::deque<FreeStagingBuffer> free;
  // Size of every buffer, the ones in use included.
  size_t totalBytes = 0;
  uint64_t frame = 0;
  render_worker::FrameSlotPool frameSlots{StagingBuffersUsed};
};

std::shared_ptr<StagingPool> g_stagingPool;
uint32_t g_frameIndex = UINT32_MAX;
uint32_t g_nextStorageBase = 0;

std::array<FramePacket, FrameSlotCount> g_framePackets;
uint64_t g_nextFrameId = 1;
render_worker::FrameSlotPool g_frameSlots{FrameSlotCount};

struct RuntimeDrawType {
  std::string label;
  DrawCallback draw = nullptr;
  void* userdata = nullptr;
  uint32_t generation = 1;
};

struct RuntimeEncoderTaskType {
  std::string label;
  EncoderTaskCallback callback = nullptr;
  void* userdata = nullptr;
  EncoderTaskCompletionCallback afterSubmit = nullptr;
  uint32_t generation = 1;
};

constexpr uint32_t draw_type_index(DrawTypeId id) { return static_cast<uint32_t>(id & 0xFFFFFFFFu); }

constexpr uint32_t draw_type_generation(DrawTypeId id) { return static_cast<uint32_t>(id >> 32); }

constexpr DrawTypeId make_draw_type_id(uint32_t index, uint32_t generation) {
  return static_cast<DrawTypeId>(generation) << 32 | index;
}

std::vector<RuntimeDrawType> g_runtimeDrawTypes;
std::vector<uint32_t> g_freeDrawTypeSlots;
std::vector<RuntimeEncoderTaskType> g_runtimeEncoderTaskTypes;
std::vector<uint32_t> g_freeEncoderTaskTypeSlots;
std::mutex g_runtimeTypeMutex;

// Requires g_runtimeTypeMutex held.
const RuntimeDrawType* find_runtime_draw_type_locked(DrawTypeId id) {
  const auto idx = draw_type_index(id);

  if (id == InvalidDrawType || idx >= g_runtimeDrawTypes.size()) {
    return nullptr;
  }

  const auto& slot = g_runtimeDrawTypes[idx];

  if (slot.generation != draw_type_generation(id) || slot.draw == nullptr) {
    return nullptr;
  }

  return &slot;
}

// Requires g_runtimeTypeMutex held.
const RuntimeEncoderTaskType* find_runtime_encoder_task_type_locked(EncoderTaskId id) {
  const auto idx = draw_type_index(id);

  if (id == InvalidEncoderTask || idx >= g_runtimeEncoderTaskTypes.size()) {
    return nullptr;
  }

  const auto& slot = g_runtimeEncoderTaskTypes[idx];

  if (slot.generation != draw_type_generation(id) || slot.callback == nullptr) {
    return nullptr;
  }

  return &slot;
}

using PresentClock = std::chrono::steady_clock;
constexpr auto PresentFpsWindow = std::chrono::seconds{1};
std::mutex g_presentStatsMutex;
std::deque<PresentClock::time_point> g_presentTimes;
std::atomic_bool g_processEventsQueued = false;
std::atomic_int64_t g_lastPresentNs = 0;
std::atomic_int64_t g_presentPeriodNs = 0;
std::atomic_int64_t g_cpuFrameTimeNs = 0;
PresentClock::time_point g_cpuFrameStart;
constexpr auto FrameStartSafetyMargin = std::chrono::milliseconds{2};
constexpr auto MaxPacingSample = std::chrono::milliseconds{250};
constexpr uint32_t PacingEmaWeight = 8;

int64_t timestamp_ns(PresentClock::time_point time) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
}

int64_t duration_ns(PresentClock::duration duration) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

void update_ema(std::atomic_int64_t& value, int64_t sample) {
  if (sample <= 0 || sample > duration_ns(MaxPacingSample)) {
    return;
  }

  int64_t current = value.load(std::memory_order_acquire);

  while (true) {
    const int64_t next = current == 0 ? sample : current + (sample - current) / static_cast<int64_t>(PacingEmaWeight);

    if (value.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
      return;
    }
  }
}

void prune_present_times(PresentClock::time_point now) {
  while (!g_presentTimes.empty() && g_presentTimes.front() + PresentFpsWindow < now) {
    g_presentTimes.pop_front();
  }
}

void process_events() {
  ZoneScopedN("ProcessEvents");

  if (g_instance) {
    g_instance.ProcessEvents();
  }
}

void enqueue_process_events() {
  if (render_worker::is_worker_thread()) {
    process_events();
    return;
  }

  bool expected = false;

  if (!g_processEventsQueued.compare_exchange_strong(expected, true, std::memory_order_acq_rel,
                                                     std::memory_order_acquire)) {
    return;
  }

  render_worker::enqueue_work([] {
    process_events();
    g_processEventsQueued.store(false, std::memory_order_release);
  });
}

void wait_for_gpu_progress(std::chrono::nanoseconds sleepDuration) {
  uint64_t generation;
  {
    std::lock_guard lock{g_progressMutex};
    generation = g_progressGeneration;
  }

  if (render_worker::is_idle()) {
    enqueue_process_events();
  }

  {
    std::unique_lock lock{g_progressMutex};
    thread::wait_for(g_progressChanged, lock, sleepDuration, [&] { return generation != g_progressGeneration; });
  }
  render_worker::service_producer_wait();
}

void pace_frame_start() {
  ZoneScopedN("Frame start pacing");

  if (g_frameSlots.free_count() == FrameSlotCount) {
    return;
  }

  const int64_t lastPresentNs = g_lastPresentNs.load(std::memory_order_acquire);
  const int64_t presentPeriodNs = g_presentPeriodNs.load(std::memory_order_acquire);
  const int64_t cpuFrameTimeNs = g_cpuFrameTimeNs.load(std::memory_order_acquire);

  if (lastPresentNs == 0 || presentPeriodNs == 0 || cpuFrameTimeNs == 0) {
    return;
  }

  const int64_t safetyMarginNs = duration_ns(FrameStartSafetyMargin);
  const int64_t targetStartNs = lastPresentNs + presentPeriodNs - cpuFrameTimeNs - safetyMarginNs;
  int64_t nowNs = timestamp_ns(PresentClock::now());

  if (targetStartNs <= nowNs) {
    return;
  }

  const double initialWaitMs = static_cast<double>(targetStartNs - nowNs) / 1'000'000.0;
  TracyPlot("aurora: frameStartPaceWaitMs", initialWaitMs);

  while (nowNs < targetStartNs) {
    const int64_t remainingNs = targetStartNs - nowNs;
    const auto sleepDuration =
        remainingNs > 1'000'000 ? std::chrono::milliseconds{1} : std::chrono::nanoseconds{remainingNs};
    wait_for_gpu_progress(sleepDuration);
    nowNs = timestamp_ns(PresentClock::now());
  }
}

wgpu::Buffer create_staging_buffer(size_t size) {
  const wgpu::BufferDescriptor descriptor{
      .label = "Staging Buffer",
      .usage = wgpu::BufferUsage::MapWrite | wgpu::BufferUsage::CopySrc,
      .size = size,
      .mappedAtCreation = true,
  };
  return g_device.CreateBuffer(&descriptor);
}

void unmap_staging(const std::vector<StagingBuffer>& buffers) {
  for (const auto& staging : buffers) {
    staging.buffer.Unmap();
  }
}

// Maps submitted buffers again. Each map completes once the GPU is done with the buffer, which returns it to the pool.
void recycle_staging(const std::vector<StagingBuffer>& buffers, const std::shared_ptr<void>& frameToken) {
  for (const auto& staging : buffers) {
    try {
      staging.buffer.MapAsync(
          wgpu::MapMode::Write, 0, staging.size, wgpu::CallbackMode::AllowSpontaneous,
          [pool = g_stagingPool, buffer = staging.buffer, size = staging.size,
           frameToken](wgpu::MapAsyncStatus status, wgpu::StringView message) {
            if (status != wgpu::MapAsyncStatus::Success) {
              // The device is going away and the buffer with it. Drop it and keep its accounting straight so the
              // staging slot (released when frameToken dies) cannot deadlock the producer.
              Log.warn("Staging buffer mapping failed: status={}", static_cast<int>(status));
            }
            std::lock_guard lock{pool->mutex};
            if (status == wgpu::MapAsyncStatus::Success) {
              pool->free.push_back({buffer, size, pool->frame});
            } else {
              pool->totalBytes -= size;
            }
          });
    } catch (...) {
      // Scheduling the map failed; the buffer cannot return to the pool.
      auto& pool = *g_stagingPool;
      std::lock_guard lock{pool.mutex};
      pool.totalBytes -= staging.size;
    }
  }
}

// Releases chunks of a frame that is being dropped before its normal recycle path ran.
void discard_staging_buffers(const std::vector<StagingBuffer>& buffers) noexcept {
  if (!g_stagingPool) {
    return;
  }
  try {
    for (const auto& staging : buffers) {
      if (staging.buffer) {
        staging.buffer.Unmap();
      }
    }
    auto& pool = *g_stagingPool;
    std::lock_guard lock{pool.mutex};
    for (const auto& staging : buffers) {
      if (staging.buffer) {
        pool.totalBytes -= staging.size;
      }
    }
  } catch (...) {
  }
}

void discard_staging(const FramePacket& packet) noexcept {
  discard_staging_buffers(packet.verts.chunks);
  discard_staging_buffers(packet.uniforms.chunks);
  discard_staging_buffers(packet.indices.chunks);
  discard_staging_buffers(packet.storage.chunks);
}

// Copies everything the frame recorded into the device buffers in one submit, which has to precede every submit that
// draws the frame. The chunks are done after it, however long the frame's presents are paced.
void submit_staging(const FramePacket& frame) {
  struct Upload {
    const StagingRegion& region;
    const wgpu::Buffer& dst;
    uint64_t dstBase;
  };
  const std::array uploads{
      Upload{frame.verts, g_resources.vertexBuffer, 0},
      Upload{frame.uniforms, g_resources.uniformBuffer, 0},
      Upload{frame.indices, g_resources.indexBuffer, 0},
      Upload{frame.storage, g_resources.storageBuffer, frame.storageBase},
  };
  constexpr wgpu::CommandEncoderDescriptor EncoderDescriptor{.label = "Staging upload encoder"};
  const auto encoder = g_device.CreateCommandEncoder(&EncoderDescriptor);
  for (const auto& [region, dst, dstBase] : uploads) {
    unmap_staging(region.chunks);
    for (size_t at = 0; at < region.size; at += StagingChunkSize) {
      encoder.CopyBufferToBuffer(region.chunks[at / StagingChunkSize].buffer, 0, dst, dstBase + at,
                                 std::min(AURORA_ALIGN(region.size - at, 4), StagingChunkSize));
    }
  }
  // Earlier frames are submitted by now, so a mesh may be written where they drew its former self from.
  unmap_staging(frame.meshes.chunks);
  const std::array meshBuffers{g_resources.vertexBuffer, g_resources.indexBuffer, g_resources.storageBuffer};
  static_assert(MeshVertices == 0 && MeshIndices == 1 && MeshArrays == 2);
  for (const auto& copy : frame.meshCopies) {
    const size_t size = AURORA_ALIGN(copy.size, 4);
    for (size_t done = 0; done < size;) {
      const size_t at = copy.from + done;
      const size_t bytes = std::min(size - done, StagingChunkSize - at % StagingChunkSize);
      encoder.CopyBufferToBuffer(frame.meshes.chunks[at / StagingChunkSize].buffer, at % StagingChunkSize,
                                 meshBuffers[copy.buffer], copy.to + done, bytes);
      done += bytes;
    }
  }
  const auto commands = encoder.Finish();
  g_queue.Submit(1, &commands);
  for (const auto& upload : uploads) {
    recycle_staging(upload.region.chunks, frame.stagingToken);
  }
  recycle_staging(frame.meshes.chunks, frame.stagingToken);
}

// Frees what a load burst left behind, one buffer per frame. The list is ordered by last use, so a steady load never
// reaches the front.
void trim_staging_pool() {
  FreeStagingBuffer expired; // declared first, so it is released after the unlock
  auto& pool = *g_stagingPool;
  std::lock_guard lock{pool.mutex};
  ++pool.frame;
  if (!pool.free.empty() && pool.totalBytes > StagingWarmChunks * StagingChunkSize &&
      pool.frame - pool.free.front().freedFrame > StagingIdleFrames) {
    pool.totalBytes -= pool.free.front().size;
    expired = std::move(pool.free.front());
    pool.free.pop_front();
  }
}
} // namespace

namespace detail {

Resources& resources() noexcept { return g_resources; }

StagingBuffer acquire_staging_buffer(size_t size) {
  const size_t bucket = std::bit_ceil(std::max(size, StagingChunkSize));
  auto& pool = *g_stagingPool;
  wgpu::Buffer buffer;
  {
    std::lock_guard lock{pool.mutex};
    const auto it = std::find_if(pool.free.rbegin(), pool.free.rend(),
                                 [bucket](const auto& entry) { return entry.size == bucket; });
    if (it != pool.free.rend()) {
      buffer = std::move(it->buffer);
      pool.free.erase(std::next(it).base());
    } else {
      pool.totalBytes += bucket;
    }
  }
  if (!buffer) {
    buffer = create_staging_buffer(bucket);
  }
  auto* data = buffer ? static_cast<uint8_t*>(buffer.GetMappedRange(0, bucket)) : nullptr;
  if (data == nullptr) {
    // The map failed (shared-memory pressure): drop the buffer and keep the pool accounting straight. The caller
    // sees a null data pointer and drops or retries the upload/frame.
    {
      std::lock_guard lock{pool.mutex};
      pool.totalBytes -= bucket;
    }
    return {.buffer = {}, .data = nullptr, .size = 0};
  }
  return {.buffer = std::move(buffer), .data = data, .size = bucket};
}

std::optional<RegisteredDrawType> find_runtime_draw_type(DrawTypeId id) {
  std::lock_guard lock{g_runtimeTypeMutex};
  const auto* slot = find_runtime_draw_type_locked(id);

  if (slot == nullptr) {
    return std::nullopt;
  }

  return RegisteredDrawType{.draw = slot->draw, .userdata = slot->userdata};
}

std::optional<RegisteredEncoderTaskType> find_runtime_encoder_task_type(EncoderTaskId id) {
  std::lock_guard lock{g_runtimeTypeMutex};
  const auto* slot = find_runtime_encoder_task_type_locked(id);

  if (slot == nullptr) {
    return std::nullopt;
  }

  return RegisteredEncoderTaskType{
      .callback = slot->callback,
      .userdata = slot->userdata,
      .afterSubmit = slot->afterSubmit,
  };
}

} // namespace detail

wgpu::Device device() noexcept { return g_device; }

wgpu::Queue queue() noexcept { return g_queue; }

wgpu::TextureFormat color_format() noexcept { return webgpu::g_graphicsConfig.surfaceConfiguration.format; }

wgpu::TextureFormat depth_format() noexcept { return webgpu::g_graphicsConfig.depthFormat; }

uint32_t sample_count() noexcept { return webgpu::g_graphicsConfig.msaaSamples; }

RenderTargetLayout scene_render_target_layout() noexcept {
  RenderTargetLayout layout{
      .colorAttachmentCount = 1,
      .colorAttachments = {{{
          .semantic = ColorAttachmentSemantic::SceneColor,
          .format = webgpu::g_frameBuffer.format,
          .width = webgpu::g_frameBuffer.size.width,
          .height = webgpu::g_frameBuffer.size.height,
      }}},
      .depthStencilFormat = webgpu::g_graphicsConfig.depthFormat,
      .sampleCount = webgpu::g_graphicsConfig.msaaSamples,
  };
  if (webgpu::g_graphicsConfig.normalBuffer) {
    layout.colorAttachments[layout.colorAttachmentCount++] = {
        .semantic = ColorAttachmentSemantic::Normal,
        .format = webgpu::g_normalBuffer.format,
        .width = webgpu::g_normalBuffer.size.width,
        .height = webgpu::g_normalBuffer.size.height,
    };
  }
  finalize_render_target_layout(layout);
  return layout;
}

bool uses_reversed_z() noexcept { return gx::UseReversedZ; }

DrawTypeId register_draw_type(const DrawTypeDescriptor& desc) {
  if (desc.draw == nullptr) {
    Log.warn("register_draw_type: draw callback is null");
    return InvalidDrawType;
  }

  std::lock_guard lock{g_runtimeTypeMutex};
  uint32_t idx;

  if (!g_freeDrawTypeSlots.empty()) {
    idx = g_freeDrawTypeSlots.back();
    g_freeDrawTypeSlots.pop_back();
  } else {
    idx = static_cast<uint32_t>(g_runtimeDrawTypes.size());
    g_runtimeDrawTypes.emplace_back();
  }

  auto& slot = g_runtimeDrawTypes[idx];
  slot.label = desc.label != nullptr ? desc.label : "";
  slot.draw = desc.draw;
  slot.userdata = desc.userdata;
  return make_draw_type_id(idx, slot.generation);
}

void unregister_draw_type(DrawTypeId type) noexcept {
  std::lock_guard lock{g_runtimeTypeMutex};

  if (find_runtime_draw_type_locked(type) == nullptr) {
    return;
  }

  const auto idx = draw_type_index(type);
  auto& slot = g_runtimeDrawTypes[idx];
  slot.label.clear();
  slot.draw = nullptr;
  slot.userdata = nullptr;
  ++slot.generation;
  g_freeDrawTypeSlots.push_back(idx);
}

EncoderTaskId register_encoder_task_type(const EncoderTaskDescriptor& desc) {
  if (desc.callback == nullptr) {
    Log.warn("register_encoder_task_type: callback is null");
    return InvalidEncoderTask;
  }

  std::lock_guard lock{g_runtimeTypeMutex};
  uint32_t idx;

  if (!g_freeEncoderTaskTypeSlots.empty()) {
    idx = g_freeEncoderTaskTypeSlots.back();
    g_freeEncoderTaskTypeSlots.pop_back();
  } else {
    idx = static_cast<uint32_t>(g_runtimeEncoderTaskTypes.size());
    g_runtimeEncoderTaskTypes.emplace_back();
  }

  auto& slot = g_runtimeEncoderTaskTypes[idx];
  slot.label = desc.label != nullptr ? desc.label : "";
  slot.callback = desc.callback;
  slot.userdata = desc.userdata;
  slot.afterSubmit = desc.afterSubmit;
  return make_draw_type_id(idx, slot.generation);
}

void unregister_encoder_task_type(EncoderTaskId type) noexcept {
  std::lock_guard lock{g_runtimeTypeMutex};

  if (find_runtime_encoder_task_type_locked(type) == nullptr) {
    return;
  }

  const auto idx = draw_type_index(type);
  auto& slot = g_runtimeEncoderTaskTypes[idx];
  slot.label.clear();
  slot.callback = nullptr;
  slot.userdata = nullptr;
  slot.afterSubmit = nullptr;
  ++slot.generation;
  g_freeEncoderTaskTypeSlots.push_back(idx);
}

void initialize() {
  g_frameIndex = 0;
  g_nextStorageBase = 0;
  gx::fifo::clear_staged_arrays();
  g_processEventsQueued.store(false, std::memory_order_release);
  g_lastPresentNs.store(0, std::memory_order_release);
  g_presentPeriodNs.store(0, std::memory_order_release);
  g_cpuFrameTimeNs.store(0, std::memory_order_release);
  g_cpuFrameStart = {};
  {
    std::lock_guard lock{g_presentStatsMutex};
    g_presentTimes.clear();
  }

  render_worker::initialize();
  render_worker::set_between_work_callback(presentation::look_after_pictures);
  // This appears to take a while and blocks the render thread for periods of time
  // render_worker::set_event_pump([] {
  //   if (g_instance) {
  //     g_instance.ProcessEvents();
  //   }
  // });
  readback::initialize();
  depth_peek::initialize();
  color_peek::initialize();
  tex_copy_conv::initialize();
  tex_palette_conv::initialize();

  // For uniform & storage buffer offset alignments
  g_device.GetLimits(&g_resources.limits);

  const auto createBuffer = [](wgpu::Buffer& out, wgpu::BufferUsage usage, uint64_t size, const char* label) {
    if (size <= 0) {
      return;
    }

    const wgpu::BufferDescriptor descriptor{
        .label = label,
        .usage = usage,
        .size = size,
    };

    out = g_device.CreateBuffer(&descriptor);
  };

  const auto patterns = gx::fifo::static_indices();
  // Bound whole, so the meshes have to fit in one binding with the frame's part.
  const std::array<uint64_t, MeshBuffers> meshBegins{VertexBufferSize, AURORA_ALIGN(IndexBufferSize + patterns.size_bytes(), 256),
                                                     DeviceStorageSize};
  const uint64_t largest = std::min({g_resources.limits.maxStorageBufferBindingSize, g_resources.limits.maxBufferSize,
                                     uint64_t{UINT32_MAX}});
  bool keepMeshes = keeps_racer_meshes();
  if (const char* v = std::getenv("MKW100_TEST_KEEP_MESHES")) keepMeshes = keepMeshes && *v != '0';
  for (size_t i = 0; i < MeshBuffers; ++i) keepMeshes = keepMeshes && meshBegins[i] + MeshRegionSizes[i] <= largest;
  for (size_t i = 0; i < MeshBuffers; ++i)
    g_resources.meshes[i] = {static_cast<uint32_t>(meshBegins[i]), keepMeshes ? MeshRegionSizes[i] : 0};

  createBuffer(g_resources.uniformBuffer, wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst, UniformBufferSize,
               "Shared Uniform Buffer");
  createBuffer(g_resources.vertexBuffer,
               wgpu::BufferUsage::Storage | wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst,
               VertexBufferSize + g_resources.meshes[MeshVertices].size,
               "Shared Vertex Buffer");
  createBuffer(g_resources.indexBuffer, wgpu::BufferUsage::Index | wgpu::BufferUsage::CopyDst,
               meshBegins[MeshIndices] + g_resources.meshes[MeshIndices].size, "Shared Index Buffer");
  g_queue.WriteBuffer(g_resources.indexBuffer, IndexBufferSize, patterns.data(), patterns.size_bytes());
  createBuffer(g_resources.storageBuffer, wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst,
               DeviceStorageSize + g_resources.meshes[MeshArrays].size,
               "Shared Storage Buffer");

  for (auto& frame : g_framePackets) frame = {};
  g_stagingPool = std::make_shared<StagingPool>();
  for (size_t i = 0; i < StagingWarmChunks; ++i) {
    auto buffer = create_staging_buffer(StagingChunkSize);
    if (!buffer) {
      ++g_resources.stats.totalNullMapWrites;
      continue;
    }
    g_stagingPool->free.push_back({std::move(buffer), StagingChunkSize});
    g_stagingPool->totalBytes += StagingChunkSize;
  }

  {
    constexpr std::array layoutEntries{
        // Vertex data buffer
        wgpu::BindGroupLayoutEntry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Vertex,
            .buffer =
                wgpu::BufferBindingLayout{
                    .type = wgpu::BufferBindingType::ReadOnlyStorage,
                },
        },
        // Storage data buffer
        wgpu::BindGroupLayoutEntry{
            .binding = 1,
            .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
            .buffer =
                wgpu::BufferBindingLayout{
                    .type = wgpu::BufferBindingType::ReadOnlyStorage,
                },
        },
    };

    const wgpu::BindGroupLayoutDescriptor layoutDesc{
        .label = "Static bind group layout",
        .entryCount = layoutEntries.size(),
        .entries = layoutEntries.data(),
    };

    g_resources.staticBindGroupLayout = g_device.CreateBindGroupLayout(&layoutDesc);
    const std::array entries{
        wgpu::BindGroupEntry{
            .binding = 0,
            .buffer = g_resources.vertexBuffer,
        },
        wgpu::BindGroupEntry{
            .binding = 1,
            .buffer = g_resources.storageBuffer,
        },
    };

    const wgpu::BindGroupDescriptor bindGroupDescriptor{
        .label = "Static bind group",
        .layout = g_resources.staticBindGroupLayout,
        .entryCount = entries.size(),
        .entries = entries.data(),
    };

    g_resources.staticBindGroup = g_device.CreateBindGroup(&bindGroupDescriptor);
  }

  {
    constexpr std::array layoutEntries{
        // Uniform buffer (dynamic offset)
        wgpu::BindGroupLayoutEntry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
            .buffer =
                wgpu::BufferBindingLayout{
                    .type = wgpu::BufferBindingType::Uniform,
                    .hasDynamicOffset = true,
                },
        },
    };

    const wgpu::BindGroupLayoutDescriptor layoutDesc{
        .label = "Uniform bind group layout",
        .entryCount = layoutEntries.size(),
        .entries = layoutEntries.data(),
    };

    g_resources.uniformBindGroupLayout = g_device.CreateBindGroupLayout(&layoutDesc);
    const std::array entries{
        wgpu::BindGroupEntry{
            .binding = 0,
            .buffer = g_resources.uniformBuffer,
            .size = gx::MaxUniformSize,
        },
    };

    const wgpu::BindGroupDescriptor bindGroupDescriptor{
        .label = "Uniform bind group",
        .layout = g_resources.uniformBindGroupLayout,
        .entryCount = entries.size(),
        .entries = entries.data(),
    };

    g_resources.uniformBindGroup = g_device.CreateBindGroup(&bindGroupDescriptor);
  }

  gx::initialize();
#ifdef AURORA_ENABLE_RMLUI
  rmlui::initialize_pipeline();
#endif
  initialize_pipeline_cache();
}

void shutdown() {
  render_worker::synchronize();
  render_worker::shutdown();
  g_processEventsQueued.store(false, std::memory_order_release);
  g_lastPresentNs.store(0, std::memory_order_release);
  g_presentPeriodNs.store(0, std::memory_order_release);
  g_cpuFrameTimeNs.store(0, std::memory_order_release);
  g_cpuFrameStart = {};
  {
    std::lock_guard lock{g_presentStatsMutex};
    g_presentTimes.clear();
  }

  shutdown_pipeline_cache();
  color_peek::shutdown();
  capture::shutdown();
  depth_peek::shutdown();
  readback::shutdown();
  tex_copy_conv::shutdown();
  tex_palette_conv::shutdown();
  texture_replacement::shutdown();
  gx::shutdown();
#ifdef AURORA_ENABLE_RMLUI
  rmlui::shutdown_pipeline();
#endif

  shutdown_resource_cache();
  {
    std::lock_guard lock{g_runtimeTypeMutex};
    g_runtimeDrawTypes.clear();
    g_freeDrawTypeSlots.clear();
    g_runtimeEncoderTaskTypes.clear();
    g_freeEncoderTaskTypeSlots.clear();
  }

  g_resources.vertexBuffer = {};
  g_resources.uniformBuffer = {};
  g_resources.indexBuffer = {};
  gx::fifo::clear_staged_arrays();
  g_resources.storageBuffer = {};

  for (auto& packet : g_framePackets) {
    packet = {};
  }
  g_stagingPool.reset();

  shutdown_recording();
  g_resources.staticBindGroup = {};
  g_resources.staticBindGroupLayout = {};
  g_resources.uniformBindGroup = {};
  g_resources.uniformBindGroupLayout = {};
  g_frameIndex = UINT32_MAX;
  g_frameSlots.reset();
}

size_t acquire_frame_slot() {
  ZoneScopedN("Acquire frame slot");
  const auto waitStart = PresentClock::now();

  while (true) {
    if (const auto slot = g_frameSlots.try_acquire()) {
      const auto waitDuration = PresentClock::now() - waitStart;
      const double waitMs = std::chrono::duration<double, std::milli>{waitDuration}.count();
      TracyPlot("aurora: frameSlotWaitMs", waitMs);
      presentation::report_frame_slot_wait(duration_ns(waitDuration));
      return *slot;
    }

    wait_for_gpu_progress(std::chrono::microseconds{100});
  }
}

std::shared_ptr<void> acquire_staging_token() {
  ZoneScopedN("Acquire staging slot");

  while (true) {
    if (const auto slot = g_stagingPool->frameSlots.try_acquire()) {
      return std::shared_ptr<void>{nullptr, [pool = g_stagingPool, slot = *slot](void*) {
                                     pool->frameSlots.release(slot);
                                     notify_gpu_progress();
                                   }};
    }

    wait_for_gpu_progress(std::chrono::microseconds{100});
  }
}

bool begin_frame() {
  ZoneScoped;
  // pace_frame_start();
  const size_t frameSlot = acquire_frame_slot();
  auto& frame = g_framePackets[frameSlot];
  frame.stagingToken = acquire_staging_token();
  // Every frame writes uniforms, so taking their first chunk here tells whether staging can be mapped at all.
  auto firstUniformChunk = acquire_staging_buffer(StagingChunkSize);
  if (firstUniformChunk.data == nullptr) {
    ++g_resources.stats.totalNullMapWrites;
    frame = {};
    g_frameSlots.release(frameSlot);
    notify_gpu_progress();
    return false;
  }
  frame.uniforms.chunks.emplace_back(std::move(firstUniformChunk));
  frame.storageBase = g_nextStorageBase;
  frame.frameId = g_nextFrameId++;
  frame.frameIndex = g_frameIndex;

  begin_recording(frame, frameSlot);
  begin_pipeline_frame();
  gx::begin_frame_interpolation(presentation::blends_pictures());
  render_worker::enqueue_begin_frame(frame.frameId, [frameSlot] {
    constexpr wgpu::CommandEncoderDescriptor EncoderDescriptor{.label = "Redraw encoder"};
    g_framePackets[frameSlot].encoder = g_device.CreateCommandEncoder(&EncoderDescriptor);
    webgpu::gpu_prof::frame_begin(g_framePackets[frameSlot].encoder);
  });
  g_cpuFrameStart = PresentClock::now();
  return true;
}

void end_frame(EndFrameCallback callback) {
  ZoneScoped;

  if (g_cpuFrameStart.time_since_epoch().count() != 0) {
    const auto cpuFrameTime = PresentClock::now() - g_cpuFrameStart;
    update_ema(g_cpuFrameTimeNs, duration_ns(cpuFrameTime));
    const double cpuFrameTimeMs = std::chrono::duration<double, std::milli>{cpuFrameTime}.count();
    TracyPlot("aurora: cpuFrameTimeMs", cpuFrameTimeMs);
  }

  const auto recorded = end_recording();
  auto& frame = *recorded.packet;
  const size_t frameSlot = recorded.frameSlot;
  const uint64_t frameId = frame.frameId;
  // Frames submit in order, including their replays. Only wrap between frames, leaving
  // room for the entire next staging region before accepting any cached array offsets.
  g_nextStorageBase = callback ? next_storage_base(frame.storageBase, static_cast<uint32_t>(frame.storage.size),
                                                   g_resources.limits.minStorageBufferOffsetAlignment)
                               : 0;
  if (g_nextStorageBase == 0) {
    gx::fifo::clear_staged_arrays();
  }
  end_pipeline_frame();
  ++g_frameIndex;
  frame.completeNanos = presentation::now_nanos();
  frame.planned = callback && presentation::plan_pictures(frame.completeNanos, frame.pictures);
  if (!frame.readbackTasks.empty() || frame.needsNativePose) {
    gx::require_native_pose();
  }
  try {
    std::vector<float> weights;
    weights.reserve(frame.pictures.size());
    for (const auto& picture : frame.pictures) {
      weights.push_back(picture.weight);
    }
    gx::set_step_retraces(presentation::step_retraces());
    // Blended blocks are written into the mapped staging buffers, so this precedes the unmap.
    StagedRegion uniforms{frame.uniforms};
    StagedRegion vertices{frame.verts};
    const bool moves =
        gx::finalize_frame_interpolation(weights, uniforms, g_resources.limits.minUniformBufferOffsetAlignment,
                                         frame.blendedBlocks, vertices, frame.blendedVertices, frame.blendedTextures);
    if (!moves && frame.pictures.size() > 1) {
      // They would all be the same, as in a menu: the frame is shown once, when the first of them would be.
      frame.pictures.resize(1);
      frame.pictures.front().weight = 1.f;
    }
    // With what the other pictures need of their own.
    frame.stats.lastUniformSize = frame.uniforms.size;
    frame.stats.lastVertSize = frame.verts.size;
  } catch (const std::exception& e) {
    Log.warn("Dropping frame {} after exception finalizing: {}", frameId, e.what());
    discard_staging(frame);
    discard_staging_buffers(frame.textureStaging);
    frame = {};
    g_frameSlots.release(frameSlot);
    notify_gpu_progress();
    return;
  } catch (...) {
    Log.warn("Dropping frame {} after unknown exception finalizing", frameId);
    discard_staging(frame);
    discard_staging_buffers(frame.textureStaging);
    frame = {};
    g_frameSlots.release(frameSlot);
    notify_gpu_progress();
    return;
  }

  try {
    render_worker::enqueue_end_frame(frameId, [frameSlot, frameId, callback = std::move(callback)]() mutable {
    auto& packet = g_framePackets[frameSlot];
    bool regionsRecycled = false;
    bool textureRecycled = false;
    try {
      submit_staging(packet);
      regionsRecycled = true;
      unmap_staging(packet.textureStaging);
      auto encoder = std::move(packet.encoder);
      const auto stats = packet.stats;
      auto afterSubmitCallbacks = std::move(packet.afterSubmitCallbacks);
      // Pictures may be skipped, so the first one actually encoded uploads the textures.
      bool texturesUploaded = false;
      const size_t extraPictures = packet.pictures.empty() ? 0 : packet.pictures.size() - 1;
      const size_t blendedDraws = extraPictures != 0 ? packet.blendedBlocks.size() / extraPictures : 0;
      const InterpolationReplay replay{
          .planned = packet.planned,
          .pictures = packet.pictures,
          .encode =
              [&packet, &texturesUploaded, blendedDraws](wgpu::CommandEncoder& cmd, uint32_t index) {
                if (!texturesUploaded) {
                  for (const auto& op : packet.ops) {
                    detail::encode_texture_uploads(cmd, op);
                  }
                  texturesUploaded = true;
                }
                gx::g_blendedBlocks = std::span{packet.blendedBlocks}.subspan(index * blendedDraws, blendedDraws);
                gx::g_blendedVertices =
                    packet.blendedVertices.empty()
                        ? std::span<const uint32_t>{}
                        : std::span{packet.blendedVertices}.subspan(index * blendedDraws, blendedDraws);
                gx::g_blendedTextures =
                    packet.blendedTextures.empty()
                        ? std::span<const WGPUBindGroup>{}
                        : std::span{packet.blendedTextures}.subspan(index * blendedDraws, blendedDraws);
                for (const auto& op : packet.ops) {
                  detail::encode_replay_op(cmd, packet, op);
                }
                gx::g_blendedBlocks = {};
                gx::g_blendedVertices = {};
                gx::g_blendedTextures = {};
              },
          .completeNanos = packet.completeNanos,
      };
      g_resources.stats.drawCallCount = stats.drawCallCount;
      g_resources.stats.mergedDrawCallCount = stats.mergedDrawCallCount;
      g_resources.stats.lastVertSize = stats.lastVertSize;
      g_resources.stats.lastUniformSize = stats.lastUniformSize;
      g_resources.stats.lastIndexSize = stats.lastIndexSize;
      g_resources.stats.lastStorageSize = stats.lastStorageSize;
      g_resources.stats.lastTextureUploadSize = stats.lastTextureUploadSize;
      const auto use = [](uint32_t used, uint64_t size) { return static_cast<float>(used) / static_cast<float>(size); };
      sFrameBufferUse.store(std::max({use(stats.lastVertSize, VertexBufferSize), use(stats.lastUniformSize, UniformBufferSize),
                                      use(stats.lastIndexSize, IndexBufferSize), use(stats.lastStorageSize, StorageBufferSize)}),
                            std::memory_order_relaxed);

      if (callback) {
        callback(encoder, std::move(afterSubmitCallbacks), replay);
      }
      recycle_staging(packet.textureStaging, packet.stagingToken);
      textureRecycled = true;
    } catch (const std::exception& e) {
      Log.warn("Dropping frame {} after exception: {}", frameId, e.what());
    } catch (...) {
      Log.warn("Dropping frame {} after unknown exception", frameId);
    }
    try {
      if (!regionsRecycled) {
        discard_staging(packet);
      }
      if (!textureRecycled) {
        discard_staging_buffers(packet.textureStaging);
      }
    } catch (...) {
    }
    packet = {};

    g_frameSlots.release(frameSlot);
    notify_gpu_progress();
    expire_cached_bind_groups();
    trim_staging_pool();
    process_events();
  });
  } catch (const std::exception& e) {
    Log.warn("Dropping frame {} after exception queuing end-frame: {}", frameId, e.what());
    discard_staging(frame);
    discard_staging_buffers(frame.textureStaging);
    frame = {};
    g_frameSlots.release(frameSlot);
    notify_gpu_progress();
  } catch (...) {
    Log.warn("Dropping frame {} after unknown exception queuing end-frame", frameId);
    discard_staging(frame);
    discard_staging_buffers(frame.textureStaging);
    frame = {};
    g_frameSlots.release(frameSlot);
    notify_gpu_progress();
  }
}

uint32_t current_frame() noexcept { return g_frameIndex; }

void gpu_synchronize() { render_worker::synchronize(); }

void synchronize() { render_worker::synchronize(); }

void wait_draw_sync() {
  render_worker::synchronize();

  while (!color_peek::is_idle()) {
    wait_for_gpu_progress(std::chrono::milliseconds{1});
  }
}

void after_present() noexcept {
  const auto now = PresentClock::now();
  const int64_t nowNs = timestamp_ns(now);
  const int64_t previousPresentNs = g_lastPresentNs.exchange(nowNs, std::memory_order_acq_rel);

  if (previousPresentNs != 0) {
    update_ema(g_presentPeriodNs, nowNs - previousPresentNs);
    const double presentPeriodMs = static_cast<double>(g_presentPeriodNs.load(std::memory_order_acquire)) / 1'000'000.0;
    TracyPlot("aurora: presentPeriodMs", presentPeriodMs);
  }

  std::lock_guard lock{g_presentStatsMutex};
  g_presentTimes.push_back(now);
  prune_present_times(now);
}

float calculate_fps() noexcept {
  const auto now = PresentClock::now();
  std::lock_guard lock{g_presentStatsMutex};
  prune_present_times(now);

  if (g_presentTimes.size() < 2) {
    return 0.f;
  }

  const auto elapsed = std::chrono::duration<float>(g_presentTimes.back() - g_presentTimes.front()).count();

  if (elapsed <= 0.f) {
    return 0.f;
  }

  return static_cast<float>(g_presentTimes.size() - 1) / elapsed;
}
} // namespace aurora::gfx

const AuroraStats* aurora_get_stats() { return &aurora::gfx::detail::resources().stats; }

float aurora_get_frame_buffer_use() { return aurora::gfx::sFrameBufferUse.load(std::memory_order_relaxed); }

float aurora_get_fps() { return aurora::gfx::calculate_fps(); }
