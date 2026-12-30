#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "../thread.hpp"

namespace aurora::gfx::render_worker {

enum class ItemType : uint8_t {
  BeginFrame,
  EncodePass,
  EndFrame,
  Sync,
  Shutdown,
};

using WorkCallback = std::function<void()>;

struct SyncState {
  std::mutex mutex;
  std::condition_variable cv;
  bool complete = false;
};

struct QueueItem {
  ItemType type = ItemType::Sync;
  uint64_t frameId = 0;
  uint32_t passIndex = 0;
  WorkCallback work;
  std::shared_ptr<SyncState> sync;
};

class BoundedQueue {
public:
  explicit BoundedQueue(size_t capacity);

  bool push(QueueItem item);
  std::optional<QueueItem> pop_for(std::chrono::milliseconds timeout, bool& closed);
  // The first item, if it may be done before the previous frame has ended. Waits for one, but not beyond `deadline`.
  std::optional<QueueItem> pop_ahead(std::chrono::steady_clock::time_point deadline);
  void close();
  void reset();
  [[nodiscard]] size_t size() const;

private:
  mutable std::mutex m_mutex;
  std::condition_variable m_notEmpty;
  std::condition_variable m_notFull;
  std::vector<QueueItem> m_items;
  size_t m_head = 0;
  size_t m_size = 0;
  bool m_closed = false;
};

class FrameSlotPool {
public:
  explicit FrameSlotPool(size_t slotCount);

  size_t acquire();
  std::optional<size_t> try_acquire();
  void release(size_t slot);
  void reset();
  [[nodiscard]] size_t free_count() const;

private:
  mutable std::mutex m_mutex;
  std::condition_variable m_cv;
  std::vector<bool> m_freeSlots;
};

void initialize();
void shutdown();
// Called on the worker after each piece of work, and about every millisecond without any.
using BetweenWorkCallback = void (*)() noexcept;
void set_between_work_callback(BetweenWorkCallback callback) noexcept;

void enqueue_begin_frame(uint64_t frameId, WorkCallback work);
void enqueue_encode_pass(uint64_t frameId, uint32_t passIndex, WorkCallback work);
void enqueue_end_frame(uint64_t frameId, WorkCallback work);
// Render worker only, at the end of a frame that has nothing left to do but wait: does what comes in of the next one,
// up to its end. Starts nothing after `deadline`.
void run_ahead(std::chrono::steady_clock::time_point deadline);
void enqueue_work(WorkCallback work);
void synchronize();
// Like synchronize(), but gives up after `timeout`. Returns whether the worker caught up.
bool synchronize_for(std::chrono::microseconds timeout);

bool is_worker_thread() noexcept;
bool is_idle() noexcept;

using ProducerWaitCallback = void (*)();
void set_producer_wait_callback(ProducerWaitCallback callback) noexcept;
ProducerWaitCallback producer_wait_callback() noexcept;

// Runs the producer wait callback while the calling thread blocks on the renderer.
void service_producer_wait() noexcept;

// cv.wait(lock, pred), but the producer wait callback keeps running every millisecond.
template <typename Pred>
void wait_servicing(std::condition_variable& cv, std::unique_lock<std::mutex>& lock, Pred pred) {
  if (producer_wait_callback() == nullptr || is_worker_thread()) {
    cv.wait(lock, pred);
    return;
  }
  while (!thread::wait_for(cv, lock, std::chrono::milliseconds{1}, pred)) {
    lock.unlock();
    service_producer_wait();
    lock.lock();
  }
}

} // namespace aurora::gfx::render_worker
