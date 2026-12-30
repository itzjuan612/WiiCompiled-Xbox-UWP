#include "../lib/gfx/render_worker.hpp"
#include "../lib/thread.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {
using namespace std::chrono_literals;
using aurora::gfx::render_worker::BoundedQueue;
using aurora::gfx::render_worker::FrameSlotPool;
using aurora::gfx::render_worker::ItemType;
using aurora::gfx::render_worker::QueueItem;

class RenderWorkerTest : public testing::Test {
protected:
  void TearDown() override { aurora::gfx::render_worker::shutdown(); }
};

TEST(RenderWorkerQueue, ExpiredDeadlineLeavesWorkQueued) {
  BoundedQueue queue{1};
  ASSERT_TRUE(queue.push(QueueItem{.type = ItemType::BeginFrame}));
  EXPECT_FALSE(queue.pop_ahead(std::chrono::steady_clock::now() - 1ms));
  bool closed = false;
  EXPECT_TRUE(queue.pop_for(0ms, closed));
}

TEST(RenderWorkerQueue, PreservesOrdering) {
  BoundedQueue queue{4};
  ASSERT_TRUE(queue.push(QueueItem{.type = ItemType::BeginFrame, .frameId = 1}));
  ASSERT_TRUE(queue.push(QueueItem{.type = ItemType::EncodePass, .frameId = 1, .passIndex = 7}));
  ASSERT_TRUE(queue.push(QueueItem{.type = ItemType::EndFrame, .frameId = 1}));

  bool closed = false;
  auto first = queue.pop_for(0ms, closed);
  auto second = queue.pop_for(0ms, closed);
  auto third = queue.pop_for(0ms, closed);

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  ASSERT_TRUE(third.has_value());
  EXPECT_EQ(first->type, ItemType::BeginFrame);
  EXPECT_EQ(second->type, ItemType::EncodePass);
  EXPECT_EQ(second->passIndex, 7u);
  EXPECT_EQ(third->type, ItemType::EndFrame);
  EXPECT_FALSE(closed);
}

TEST(RenderWorkerQueue, WrapsDrainsAndResets) {
  BoundedQueue queue{3};
  bool closed = false;
  for (uint64_t id = 0; id < 12; ++id) {
    ASSERT_TRUE(queue.push({.frameId = id}));
    if (id >= 2) {
      auto item = queue.pop_for(0ms, closed);
      ASSERT_TRUE(item);
      EXPECT_EQ(item->frameId, id - 2);
    }
  }
  queue.close();
  EXPECT_FALSE(queue.push({}));
  EXPECT_EQ(queue.size(), 2u);
  ASSERT_TRUE(queue.pop_for(0ms, closed));
  EXPECT_FALSE(closed);
  queue.reset();
  EXPECT_EQ(queue.size(), 0u);
  ASSERT_TRUE(queue.push({.frameId = 99}));
  const auto item = queue.pop_for(0ms, closed);
  ASSERT_TRUE(item);
  EXPECT_EQ(item->frameId, 99u);
}

TEST(RenderWorkerQueue, PushBlocksWhenFull) {
  BoundedQueue queue{1};
  ASSERT_TRUE(queue.push(QueueItem{.type = ItemType::BeginFrame}));

  std::atomic_bool pushed = false;
  auto future = std::async(std::launch::async, [&] {
    const bool result = queue.push(QueueItem{.type = ItemType::EncodePass});
    pushed.store(result, std::memory_order_release);
  });

  std::this_thread::sleep_for(20ms);
  EXPECT_FALSE(pushed.load(std::memory_order_acquire));

  bool closed = false;
  ASSERT_TRUE(queue.pop_for(0ms, closed).has_value());
  future.wait();
  EXPECT_TRUE(pushed.load(std::memory_order_acquire));
}

TEST_F(RenderWorkerTest, SyncWaitsForPriorWork) {
  std::vector<int> order;
  aurora::gfx::render_worker::initialize();
  aurora::gfx::render_worker::enqueue_begin_frame(1, [&] { order.push_back(1); });
  aurora::gfx::render_worker::enqueue_encode_pass(1, 0, [&] { order.push_back(2); });
  aurora::gfx::render_worker::synchronize();

  ASSERT_EQ(order.size(), 2u);
  EXPECT_EQ(order[0], 1);
  EXPECT_EQ(order[1], 2);
  EXPECT_TRUE(aurora::gfx::render_worker::is_idle());
}

TEST_F(RenderWorkerTest, ShutdownCompletesQueuedWork) {
  std::atomic_int count = 0;
  aurora::gfx::render_worker::initialize();
  aurora::gfx::render_worker::enqueue_begin_frame(1, [&] { count.fetch_add(1, std::memory_order_acq_rel); });
  aurora::gfx::render_worker::shutdown();

  EXPECT_EQ(count.load(std::memory_order_acquire), 1);
  EXPECT_TRUE(aurora::gfx::render_worker::is_idle());
}

// What happens in which order when the end of frame 1 waits while frame 2 is there already.
std::string order_with(bool ahead, bool otherWork, std::chrono::milliseconds time) {
  namespace render_worker = aurora::gfx::render_worker;
  std::string order;
  std::promise<void> secondFrame;
  const std::shared_future<void> recorded = secondFrame.get_future().share();
  render_worker::initialize();
  render_worker::enqueue_end_frame(1, [&] {
    recorded.wait();
    order += "[1 ";
    if (ahead) {
      render_worker::run_ahead(std::chrono::steady_clock::now() + time);
    }
    order += "1] ";
  });
  render_worker::enqueue_begin_frame(2, [&] { order += "begin "; });
  render_worker::enqueue_encode_pass(2, 0, [&] { order += "pass "; });
  if (otherWork) {
    render_worker::enqueue_work([&] { order += "other "; });
  }
  render_worker::enqueue_encode_pass(2, 1, [&] { order += "last "; });
  render_worker::enqueue_end_frame(2, [&] { order += "2"; });
  secondFrame.set_value();
  render_worker::synchronize();
  // The worker counts an item as done just after whoever waits for it goes on.
  for (int i = 0; i < 1000 && !render_worker::is_idle(); ++i) {
    std::this_thread::sleep_for(1ms);
  }
  EXPECT_TRUE(render_worker::is_idle());
  render_worker::shutdown();
  return order;
}

TEST_F(RenderWorkerTest, WaitingFrameLetsTheNextOneStart) {
  EXPECT_EQ(order_with(false, false, 1s), "[1 1] begin pass last 2");
  EXPECT_EQ(order_with(true, false, 1s), "[1 begin pass last 1] 2");
  // Resizing and settings rely on the order of such work.
  EXPECT_EQ(order_with(true, true, 1s), "[1 begin pass 1] other last 2");
  EXPECT_EQ(order_with(true, false, -1ms), "[1 1] begin pass last 2");
}

// The next frame may still be recorded when the last picture starts to wait.
TEST_F(RenderWorkerTest, WaitingFrameTakesWhatIsRecordedMeanwhile) {
  namespace render_worker = aurora::gfx::render_worker;
  const auto order_when_recorded_after = [](std::chrono::milliseconds recorded, std::chrono::milliseconds time) {
    std::string order;
    std::promise<void> waits;
    render_worker::initialize();
    render_worker::enqueue_end_frame(1, [&] {
      order += "[1 ";
      waits.set_value();
      render_worker::run_ahead(std::chrono::steady_clock::now() + time);
      order += "1] ";
    });
    waits.get_future().wait();
    render_worker::enqueue_begin_frame(2, [&] { order += "begin "; });
    std::this_thread::sleep_for(recorded);
    render_worker::enqueue_encode_pass(2, 0, [&] { order += "pass "; });
    std::this_thread::sleep_for(recorded);
    render_worker::enqueue_encode_pass(2, 1, [&] { order += "last "; });
    render_worker::enqueue_end_frame(2, [&] { order += "2"; });
    render_worker::synchronize();
    render_worker::shutdown();
    return order;
  };
  EXPECT_EQ(order_when_recorded_after(5ms, 10s), "[1 begin pass last 1] 2");
  // Too late: it must not hold up the waiting picture.
  EXPECT_EQ(order_when_recorded_after(200ms, 50ms), "[1 begin 1] pass last 2");
}

// How much later than asked for a wait ends here.
std::chrono::nanoseconds oversleep(std::chrono::nanoseconds time) {
  std::mutex mutex;
  std::condition_variable never;
  std::unique_lock lock{mutex};
  const auto end = std::chrono::steady_clock::now() + time;
  aurora::thread::wait_for(never, lock, time, [] { return false; });
  return std::chrono::steady_clock::now() - end;
}

TEST_F(RenderWorkerTest, WaitingFrameIsBackInTime) {
  namespace render_worker = aurora::gfx::render_worker;
  const auto middle = [](std::vector<std::chrono::nanoseconds>& values) {
    std::ranges::sort(values);
    return values[values.size() / 2];
  };
  std::vector<std::chrono::nanoseconds> usual;
  std::vector<std::chrono::nanoseconds> late;
  render_worker::initialize();
  for (uint64_t frame = 0; frame < 20; ++frame) {
    std::promise<void> done;
    render_worker::enqueue_end_frame(frame, [&] {
      usual.push_back(oversleep(5ms));
      const auto deadline = std::chrono::steady_clock::now() + 6ms;
      render_worker::run_ahead(deadline);
      late.push_back(std::chrono::steady_clock::now() - deadline);
      done.set_value();
    });
    // synchronize() would end the wait.
    done.get_future().wait();
  }
  if (middle(usual) > 1ms) {
    GTEST_SKIP() << "Timed waits end too late here to tell";
  }
  // Nothing came. The caller keeps at least another millisecond in reserve.
  EXPECT_LT(middle(late), 1ms);
}

TEST(RenderWorkerFrameSlots, RecyclesReleasedSlots) {
  FrameSlotPool slots{2};
  const size_t first = slots.acquire();
  const size_t second = slots.acquire();
  EXPECT_NE(first, second);
  EXPECT_EQ(slots.free_count(), 0u);

  std::atomic_bool acquired = false;
  auto future = std::async(std::launch::async, [&] {
    const size_t recycled = slots.acquire();
    EXPECT_EQ(recycled, first);
    acquired.store(true, std::memory_order_release);
  });

  std::this_thread::sleep_for(20ms);
  EXPECT_FALSE(acquired.load(std::memory_order_acquire));
  slots.release(first);
  future.wait();
  slots.release(second);
  EXPECT_EQ(slots.free_count(), 1u);
}
} // namespace
