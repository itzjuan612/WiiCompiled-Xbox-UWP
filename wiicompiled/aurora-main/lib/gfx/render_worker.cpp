#include "render_worker.hpp"

#include "../thread.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>

#include <tracy/Tracy.hpp>

namespace aurora::gfx::render_worker {
namespace {
constexpr size_t QueueCapacity = 256;
constexpr auto IdlePumpInterval = std::chrono::milliseconds{1};

BoundedQueue g_queue{QueueCapacity};
thread::Thread g_thread;
std::atomic_bool g_running = false;
std::atomic_size_t g_pendingItems = 0;
thread_local bool g_isWorkerThread = false;
std::atomic<ProducerWaitCallback> g_producerWaitCallback = nullptr;
std::atomic<BetweenWorkCallback> g_betweenWorkCallback = nullptr;

void complete_sync(const std::shared_ptr<SyncState>& sync) {
  if (!sync) {
    return;
  }
  ZoneScoped;
  {
    std::lock_guard lock{sync->mutex};
    sync->complete = true;
  }
  sync->cv.notify_all();
}

void run(QueueItem& item) {
  if (item.work) {
    ZoneScopedN("QueueItem work");
    try {
      item.work();
    } catch (const std::exception& e) {
      std::fprintf(stderr, "aurora: render worker item %d threw: %s\n", static_cast<int>(item.type), e.what());
    } catch (...) {
      std::fprintf(stderr, "aurora: render worker item %d threw an unknown exception\n", static_cast<int>(item.type));
    }
  }
  complete_sync(item.sync);
  g_pendingItems.fetch_sub(1, std::memory_order_acq_rel);
}

void worker_main(std::stop_token token) {
  g_isWorkerThread = true;

  while (true) {
    bool closed = false;
    auto item = g_queue.pop_for(IdlePumpInterval, closed);
    if (!item) {
      if (closed || token.stop_requested()) {
        break;
      }
    } else {
      run(*item);
      if (item->type == ItemType::Shutdown) {
        break;
      }
    }
    if (const auto callback = g_betweenWorkCallback.load(std::memory_order_acquire)) {
      callback();
    }
  }

  g_isWorkerThread = false;
}

void enqueue(QueueItem item) {
  ZoneScoped;
  if (is_worker_thread()) {
    if (item.work) {
      item.work();
    }
    complete_sync(item.sync);
    return;
  }

  if (!g_running.load(std::memory_order_acquire)) {
    if (item.work) {
      item.work();
    }
    complete_sync(item.sync);
    return;
  }

  g_pendingItems.fetch_add(1, std::memory_order_acq_rel);
  if (!g_queue.push(std::move(item))) {
    g_pendingItems.fetch_sub(1, std::memory_order_acq_rel);
  }
}
} // namespace

BoundedQueue::BoundedQueue(size_t capacity) : m_items(capacity) {}

bool BoundedQueue::push(QueueItem item) {
  ZoneScoped;
  std::unique_lock lock{m_mutex};
  wait_servicing(m_notFull, lock, [&] { return m_closed || m_size < m_items.size(); });
  if (m_closed) {
    return false;
  }
  m_items[(m_head + m_size) % m_items.size()] = std::move(item);
  ++m_size;
  lock.unlock();
  m_notEmpty.notify_one();
  return true;
}

std::optional<QueueItem> BoundedQueue::pop_for(std::chrono::milliseconds timeout, bool& closed) {
  std::unique_lock lock{m_mutex};
  thread::wait_for(m_notEmpty, lock, timeout, [&] { return m_closed || m_size != 0; });
  closed = m_closed && m_size == 0;
  if (m_size == 0) {
    return std::nullopt;
  }
  auto item = std::move(m_items[m_head]);
  m_head = (m_head + 1) % m_items.size();
  --m_size;
  lock.unlock();
  m_notFull.notify_one();
  return item;
}

std::optional<QueueItem> BoundedQueue::pop_ahead(std::chrono::steady_clock::time_point deadline) {
  // A timed wait can end this much too late.
  constexpr auto Oversleep = std::chrono::milliseconds{1};
  std::unique_lock lock{m_mutex};
  thread::wait_for(m_notEmpty, lock, deadline - Oversleep - std::chrono::steady_clock::now(),
                   [&] { return m_closed || m_size != 0; });
  if (m_size == 0 || std::chrono::steady_clock::now() >= deadline) {
    return std::nullopt;
  }
  const auto type = m_items[m_head].type;
  if (type != ItemType::BeginFrame && type != ItemType::EncodePass) {
    return std::nullopt;
  }
  auto item = std::move(m_items[m_head]);
  m_head = (m_head + 1) % m_items.size();
  --m_size;
  lock.unlock();
  m_notFull.notify_one();
  return item;
}

void BoundedQueue::close() {
  {
    std::lock_guard lock{m_mutex};
    m_closed = true;
  }
  m_notEmpty.notify_all();
  m_notFull.notify_all();
}

void BoundedQueue::reset() {
  {
    std::lock_guard lock{m_mutex};
    for (auto& item : m_items) {
      item = {};
    }
    m_head = 0;
    m_size = 0;
    m_closed = false;
  }
  m_notFull.notify_all();
}

size_t BoundedQueue::size() const {
  std::lock_guard lock{m_mutex};
  return m_size;
}

FrameSlotPool::FrameSlotPool(size_t slotCount) : m_freeSlots(slotCount, true) {}

size_t FrameSlotPool::acquire() {
  std::unique_lock lock{m_mutex};
  wait_servicing(m_cv, lock, [&] {
    for (const bool free : m_freeSlots) {
      if (free) {
        return true;
      }
    }
    return false;
  });
  for (size_t i = 0; i < m_freeSlots.size(); ++i) {
    if (m_freeSlots[i]) {
      m_freeSlots[i] = false;
      return i;
    }
  }
  return 0;
}

std::optional<size_t> FrameSlotPool::try_acquire() {
  std::lock_guard lock{m_mutex};
  for (size_t i = 0; i < m_freeSlots.size(); ++i) {
    if (m_freeSlots[i]) {
      m_freeSlots[i] = false;
      return i;
    }
  }
  return std::nullopt;
}

void FrameSlotPool::release(size_t slot) {
  {
    std::lock_guard lock{m_mutex};
    if (slot < m_freeSlots.size()) {
      m_freeSlots[slot] = true;
    }
  }
  m_cv.notify_one();
}

void FrameSlotPool::reset() {
  {
    std::lock_guard lock{m_mutex};
    std::fill(m_freeSlots.begin(), m_freeSlots.end(), true);
  }
  m_cv.notify_all();
}

size_t FrameSlotPool::free_count() const {
  std::lock_guard lock{m_mutex};
  return static_cast<size_t>(std::ranges::count(m_freeSlots, true));
}

void initialize() {
  if (g_running.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  g_queue.reset();
  g_pendingItems.store(0, std::memory_order_release);
  g_thread = thread::Thread{{
                                .name = "Aurora render worker",
                                .affinity = thread::Affinity::SharedCache,
                            },
                            worker_main};
}

void shutdown() {
  if (!g_running.load(std::memory_order_acquire)) {
    return;
  }
  enqueue({
      .type = ItemType::Shutdown,
  });
  if (g_thread.joinable()) {
    g_thread.join();
  }
  g_running.store(false, std::memory_order_release);
  g_queue.close();
  g_queue.reset();
  g_pendingItems.store(0, std::memory_order_release);
}

void enqueue_begin_frame(uint64_t frameId, WorkCallback work) {
  enqueue({
      .type = ItemType::BeginFrame,
      .frameId = frameId,
      .work = std::move(work),
  });
}

void enqueue_encode_pass(uint64_t frameId, uint32_t passIndex, WorkCallback work) {
  enqueue({
      .type = ItemType::EncodePass,
      .frameId = frameId,
      .passIndex = passIndex,
      .work = std::move(work),
  });
}

void run_ahead(std::chrono::steady_clock::time_point deadline) {
  while (is_worker_thread() && std::chrono::steady_clock::now() < deadline) {
    auto item = g_queue.pop_ahead(deadline);
    if (!item) {
      return;
    }
    run(*item);
  }
}

void enqueue_end_frame(uint64_t frameId, WorkCallback work) {
  enqueue({
      .type = ItemType::EndFrame,
      .frameId = frameId,
      .work = std::move(work),
  });
}

void enqueue_work(WorkCallback work) {
  enqueue({
      .type = ItemType::Sync,
      .work = std::move(work),
  });
}

void synchronize() {
  if (is_worker_thread()) {
    return;
  }

  ZoneScoped;
  auto sync = std::make_shared<SyncState>();
  enqueue({
      .type = ItemType::Sync,
      .sync = sync,
  });
  std::unique_lock lock{sync->mutex};
  wait_servicing(sync->cv, lock, [&] { return sync->complete; });
}

bool synchronize_for(std::chrono::microseconds timeout) {
  if (is_worker_thread()) {
    return true;
  }

  ZoneScoped;
  auto sync = std::make_shared<SyncState>();
  enqueue({
      .type = ItemType::Sync,
      .sync = sync,
  });
  std::unique_lock lock{sync->mutex};
  return thread::wait_for(sync->cv, lock, timeout, [&] { return sync->complete; });
}

bool is_worker_thread() noexcept { return g_isWorkerThread; }

void set_between_work_callback(BetweenWorkCallback callback) noexcept {
  g_betweenWorkCallback.store(callback, std::memory_order_release);
}

bool is_idle() noexcept { return g_pendingItems.load(std::memory_order_acquire) == 0; }

void set_producer_wait_callback(ProducerWaitCallback callback) noexcept {
  g_producerWaitCallback.store(callback, std::memory_order_release);
}

ProducerWaitCallback producer_wait_callback() noexcept {
  return g_producerWaitCallback.load(std::memory_order_acquire);
}

void service_producer_wait() noexcept {
  if (is_worker_thread()) {
    return;
  }
  if (const auto callback = producer_wait_callback()) {
    callback();
  }
}

} // namespace aurora::gfx::render_worker
