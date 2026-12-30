#include "fifo.hpp"

#include "../thread.hpp"
#include "command_processor.hpp"
#include "../gfx/recording.hpp"
#include "dolphin/gd/GDGeometry.h"
#include "dolphin/gx/GXAurora.h"
#include "dolphin/gx/GXCommandList.h"
#include "../gfx/resources.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>

#include <tracy/Tracy.hpp>

extern "C" void __GXInvalidateVtxState();

namespace aurora::gx::fifo {
namespace detail {
uint8_t* sBufferData = nullptr;
uint32_t sBufferSize = 0;
uint32_t sBufferCapacity = 0;
bool sInDisplayList = false;
uint8_t* sDlBuffer = nullptr;
uint32_t sDlSize = 0;
uint32_t sDlWritePos = 0;
} // namespace detail

namespace {
constexpr Module Log{"aurora::gx::fifo"};
constexpr auto kProcessingMode = ProcessingMode::Thread;
// Completed draws and display lists are handed to the processor in batches of kDrawBatchSize.
// Sync points, frame buffer transitions and drain() still publish at once.
constexpr uint32_t kPublishBytes = 8 * 1024;

bool sFrameActive = false;
uint32_t sPendingDraws = 0;
std::atomic<uint64_t> sPublished{0};
std::atomic<uint64_t> sProcessed{0};
// Threads blocked in drain(); the processor only notifies sProcessed while this is non-zero.
std::atomic<uint32_t> sDrainWaiters{0};
uint64_t sStreamBase = 0;
std::mutex sBufferMutex;
std::atomic<uint32_t> sWorkerWake{0};
thread::Thread sWorkerThread;
std::atomic<DrawDoneCallback> sDrawDoneCallback{nullptr};
// The list the next finish_display_list is for, and whether it needs a prompt publish. Producer only.
const void* sPromptHintData = nullptr;
uint32_t sPromptHintSize = 0;
bool sPromptHint = false;
std::atomic<DrawSyncCallback> sDrawSyncCallback{nullptr};
std::atomic<uint16_t> sDrawSyncToken{0};

void dispatch_draw_sync(uint16_t token) {
	sDrawSyncToken.store(token, std::memory_order_release);
	const auto callback = sDrawSyncCallback.load(std::memory_order_acquire);
	if (callback != nullptr) {
		callback(token);
	}
}

void dispatch_draw_done() noexcept {
  if (const auto callback = sDrawDoneCallback.load(std::memory_order_acquire); callback != nullptr) {
    callback();
  }
}

void wake_worker() noexcept {
  sWorkerWake.fetch_add(1, std::memory_order_release);
  // The FIFO processor is the only waiter.
  sWorkerWake.notify_one();
}

void process_to(uint64_t target) noexcept {
  uint64_t processed = sProcessed.load(std::memory_order_relaxed);
  while (processed < target) {
    ProcessResult result{};
    {
      std::lock_guard lock{sBufferMutex};
      AURORA_ASSERT(processed >= sStreamBase && target <= sStreamBase + detail::sBufferSize,
                    "FIFO processing range [{}, {}) is outside buffered range [{}, {})", processed, target, sStreamBase,
                    sStreamBase + detail::sBufferSize);
      const auto start = static_cast<uint32_t>(processed - sStreamBase);
      const auto size = static_cast<uint32_t>(target - processed);
      result = process(detail::sBufferData + start, size);
    }
    AURORA_ASSERT(result.bytesProcessed > 0 && result.bytesProcessed <= target - processed,
                  "FIFO processor made invalid progress: processed {} of {} remaining bytes", result.bytesProcessed,
                  target - processed);
    if (result.drawSync) {
      if (sDrawSyncCallback.load(std::memory_order_acquire) == nullptr ||
          !gfx::queue_draw_sync(result.token, dispatch_draw_sync)) {
        dispatch_draw_sync(result.token);
      }
    }

    if (result.drawDone) {
      dispatch_draw_done();
    }
    processed += result.bytesProcessed;
    // Pairs with drain(): it registers as a waiter before reading sProcessed, so either it sees
    // this store or this load sees the waiter.
    sProcessed.store(processed, std::memory_order_seq_cst);
    if (sDrainWaiters.load(std::memory_order_seq_cst) != 0) {
      sProcessed.notify_all();
    }
  }
}

// Conservative byte scan for commands that must reach the processor without batching: draw sync
// tokens, draw done, EFB copies and offscreen transitions. Vertex bytes that look like one of these
// only cost an early publish.
bool needs_prompt_publish(const uint8_t* data, uint32_t size) noexcept {
  constexpr uint8_t kBpOpcode = GX_LOAD_BP_REG & GX_OPCODE_MASK;
  constexpr uint8_t kAuroraOpcode = GX_AURORA & GX_OPCODE_MASK;
  for (uint32_t i = 0; i + 1 < size; ++i) {
    const uint8_t opcode = data[i] & GX_OPCODE_MASK;
    if (opcode == kBpOpcode) {
      const uint8_t reg = data[i + 1];
      if (reg == GX_BP_REG_DRAWDONE || reg == 0x47 || reg == 0x48 || reg == 0x52) {
        return true;
      }
    } else if (opcode == kAuroraOpcode) {
      if (i + 2 < size && data[i + 1] == 0 &&
          (data[i + 2] == GX_AURORA_BEGIN_OFFSCREEN || data[i + 2] == GX_AURORA_END_OFFSCREEN)) {
        return true;
      }
    }
  }
  return false;
}

void finish_command() noexcept {
  if (++sPendingDraws >= kDrawBatchSize ||
      sStreamBase + detail::sBufferSize - sPublished.load(std::memory_order_relaxed) >= kPublishBytes) {
    publish();
  }
}

void worker_main(std::stop_token token) noexcept {
  std::stop_callback wakeOnStop{token, wake_worker};
  while (true) {
    const uint32_t event = sWorkerWake.load(std::memory_order_acquire);
    const uint64_t processed = sProcessed.load(std::memory_order_relaxed);
    const uint64_t published = sPublished.load(std::memory_order_acquire);
    if (published != processed) {
      process_to(published);
      continue;
    }

    if (token.stop_requested()) {
      break;
    }
    sWorkerWake.wait(event, std::memory_order_acquire);
  }
}

void start_worker() {
  if (kProcessingMode != ProcessingMode::Thread || sWorkerThread.joinable()) {
    return;
  }
  sWorkerThread = thread::Thread{{
                                     .name = "Aurora FIFO processor",
                                     .affinity = thread::Affinity::SharedCache,
                                 },
                                 worker_main};
}

void stop_worker() {
  if (!sWorkerThread.joinable()) {
    return;
  }
  sWorkerThread.request_stop();
  sWorkerThread.join();
}
} // namespace

ProcessingMode processing_mode() noexcept { return kProcessingMode; }

void init() {
  stop_worker();
  __GXInvalidateVtxState();

  constexpr uint32_t initialCapacity = 64 * 1024;
  free(detail::sBufferData);
  detail::sBufferData = static_cast<uint8_t*>(malloc(initialCapacity));
  AURORA_ASSERT(detail::sBufferData != nullptr, "fifo::init: failed to allocate {} bytes", initialCapacity);
  detail::sBufferSize = 0;
  detail::sBufferCapacity = initialCapacity;
  detail::sInDisplayList = false;
  detail::sDlBuffer = nullptr;
  detail::sDlSize = 0;
  detail::sDlWritePos = 0;

  sFrameActive = false;
  sPendingDraws = 0;
  sStreamBase = 0;
  sPublished.store(0, std::memory_order_relaxed);
  sProcessed.store(0, std::memory_order_relaxed);
  sWorkerWake.store(0, std::memory_order_relaxed);

  start_worker();
}

void shutdown() { stop_worker(); }

void begin_frame() noexcept { sFrameActive = true; }

void end_frame() noexcept {
  sFrameActive = false;
  clear_draw_cache(); // command_processor
}

void write_data_grow(const void* data, uint32_t length) {
  const uint64_t needed64 = static_cast<uint64_t>(detail::sBufferSize) + length;
  AURORA_ASSERT(needed64 <= std::numeric_limits<uint32_t>::max(), "fifo::write_data: buffer size overflow");
  const auto needed = static_cast<uint32_t>(needed64);
  const auto doubledCapacity = static_cast<uint64_t>(detail::sBufferCapacity) * 2;
  const auto newCapacity = static_cast<uint32_t>(
      std::min<uint64_t>(std::max(doubledCapacity, needed64), std::numeric_limits<uint32_t>::max()));
  const auto grow = [newCapacity] {
    auto* resized = static_cast<uint8_t*>(realloc(detail::sBufferData, newCapacity));
    AURORA_ASSERT(resized != nullptr, "fifo::write_data: failed to allocate {} bytes", newCapacity);
    detail::sBufferData = resized;
  };
  if (sWorkerThread.joinable()) {
    std::lock_guard lock{sBufferMutex};
    grow();
  } else {
    grow();
  }
  std::memcpy(detail::sBufferData + detail::sBufferSize, data, length);
  detail::sBufferSize = needed;
  detail::sBufferCapacity = newCapacity;
}

void publish() noexcept {
  if (!sFrameActive || kProcessingMode == ProcessingMode::Drain || detail::sInDisplayList) {
    return;
  }

  const uint64_t target = sStreamBase + detail::sBufferSize;
  if (target > sPublished.load(std::memory_order_relaxed)) {
    sPendingDraws = 0;
    sPublished.store(target, std::memory_order_release);
    if (kProcessingMode == ProcessingMode::Thread) {
      wake_worker();
    } else {
      process_to(target);
    }
  }
}

DrawSyncCallback set_draw_sync_callback(DrawSyncCallback callback) noexcept {
	return sDrawSyncCallback.exchange(callback, std::memory_order_acq_rel);
}

uint16_t draw_sync_token() noexcept {
	return sDrawSyncToken.load(std::memory_order_acquire);
}

DrawDoneCallback set_draw_done_callback(DrawDoneCallback callback) noexcept {
  return sDrawDoneCallback.exchange(callback, std::memory_order_acq_rel);
}

void finish_draw() noexcept {
  if (!sFrameActive || kProcessingMode == ProcessingMode::Drain || detail::sInDisplayList) {
    return;
  }
  finish_command();
}

void finish_display_list(const void* data, uint32_t size) noexcept {
  const bool hinted = sPromptHintData != nullptr && sPromptHintData == data && sPromptHintSize == size;
  sPromptHintData = nullptr;
  if (!sFrameActive || kProcessingMode == ProcessingMode::Drain || detail::sInDisplayList) {
    return;
  }
  if (hinted ? sPromptHint : needs_prompt_publish(static_cast<const uint8_t*>(data), size)) {
    publish();
  } else {
    finish_command();
  }
}

void patch_u32(uint32_t offset, uint32_t val) {
  AURORA_ASSERT(!detail::sInDisplayList && offset <= detail::sBufferSize &&
                    sizeof(uint32_t) <= detail::sBufferSize - offset,
                "fifo::patch_u32: invalid patch offset {} (buffer size {})", offset, detail::sBufferSize);
  AURORA_ASSERT(sStreamBase + offset >= sPublished.load(std::memory_order_relaxed),
                "fifo::patch_u32: offset {} is below the published watermark", offset);
  const auto out = bswap(val);
  std::memcpy(detail::sBufferData + offset, &out, sizeof(out));
}

void begin_display_list(uint8_t* buf, uint32_t size) {
  detail::sInDisplayList = true;
  detail::sDlBuffer = buf;
  detail::sDlSize = size;
  detail::sDlWritePos = 0;
}

uint32_t end_display_list() {
  detail::sInDisplayList = false;
  const uint32_t bytesWritten = detail::sDlWritePos;
  const uint32_t padded = (bytesWritten + 31) & ~31u;
  while (detail::sDlWritePos < padded && detail::sDlWritePos < detail::sDlSize) {
    detail::sDlBuffer[detail::sDlWritePos++] = 0;
  }
  detail::sDlBuffer = nullptr;
  detail::sDlSize = 0;
  detail::sDlWritePos = 0;
  return padded;
}

bool in_display_list() { return detail::sInDisplayList; }

void drain() {
  if (detail::sBufferSize == 0) {
    return;
  }

  const auto drainStart = std::chrono::steady_clock::now();
  ZoneScoped;
  const uint64_t target = sStreamBase + detail::sBufferSize;

  switch (kProcessingMode) {
  case ProcessingMode::Drain:
  case ProcessingMode::Inline:
    sPublished.store(target, std::memory_order_relaxed);
    process_to(target);
    break;
  case ProcessingMode::Thread: {
    sPublished.store(target, std::memory_order_release);
    wake_worker();

    uint64_t processed = sProcessed.load(std::memory_order_acquire);
    if (processed < target) {
      sDrainWaiters.fetch_add(1, std::memory_order_seq_cst);
      processed = sProcessed.load(std::memory_order_seq_cst);
      while (processed < target) {
        sProcessed.wait(processed, std::memory_order_acquire);
        processed = sProcessed.load(std::memory_order_acquire);
      }
      sDrainWaiters.fetch_sub(1, std::memory_order_relaxed);
    }
    break;
  }
  }

  {
    std::lock_guard lock{sBufferMutex};
    sStreamBase = target;
    detail::sBufferSize = 0;
  }
  sPendingDraws = 0;
  auto& stats = gfx::detail::resources().stats;
  stats.totalFifoDrainUs += static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - drainStart).count());
  ++stats.totalFifoDrains;
}

const uint8_t* get_buffer_data() { return detail::sBufferData; }
uint32_t get_buffer_size() { return detail::sBufferSize; }

void clear_buffer() {
  const uint64_t processed = sProcessed.load(std::memory_order_acquire);
  AURORA_ASSERT(sPublished.load(std::memory_order_acquire) == processed,
                "fifo::clear_buffer: published commands are still pending");
  __GXInvalidateVtxState();
  std::lock_guard lock{sBufferMutex};
  sStreamBase = processed;
  detail::sBufferSize = 0;
  sPendingDraws = 0;
}

} // namespace aurora::gx::fifo

bool AuroraDisplayListNeedsPromptPublish(const void* data, uint32_t size) {
  return aurora::gx::fifo::needs_prompt_publish(static_cast<const uint8_t*>(data), size);
}

void AuroraHintDisplayListPromptPublish(const void* data, uint32_t size, bool promptPublish) {
  aurora::gx::fifo::sPromptHintData = data;
  aurora::gx::fifo::sPromptHintSize = size;
  aurora::gx::fifo::sPromptHint = promptPublish;
}
