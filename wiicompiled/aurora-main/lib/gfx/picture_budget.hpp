#pragma once

// How many of the wanted pictures are made while the graphics card or the processor cannot keep up.

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <utility>

namespace aurora::gfx {
// How it went with one picture that was shown.
struct PictureOutcome {
  uint64_t doneNanos = 0;
  // The last time somebody asked and the graphics card was not done with it.
  uint64_t unfinishedNanos = 0;
  // Not done by then, it is late, and very late.
  uint64_t overdueNanos = 0;
  uint64_t lostNanos = 0;
  // The thread that makes the pictures had no rest before this one, or the graphics card.
  bool threadBusy = false;
  bool cardBusy = false;

  // Late alone doesn't mean that: the window may have kept its next image for a while, and a graphics card with little
  // to do saves power and takes its time.
  [[nodiscard]] constexpr bool shows_too_much_work() const noexcept {
    return ((threadBusy || cardBusy) && later_than(overdueNanos)) || later_than(lostNanos);
  }

private:
  // Seen done after a time, but never unfinished after it, it may have been done by then.
  [[nodiscard]] constexpr bool later_than(uint64_t nanos) const noexcept {
    return doneNanos > nanos && unfinishedNanos > nanos;
  }
};

// When there is too much work for too many pictures there are fewer: only at every second time of the display, then at
// every third, as long as that is still more often than the game takes a step. After that the frames are shown as they
// are: those are drawn in any case. After a while more are tried again, less often each time that was in vain. One
// thread reports, and any may ask.
class PictureBudget {
public:
  // Another picture, and whether it was too much: left out, or as PictureOutcome says. `longestStride` is the most
  // times of the display from one picture to the next with which there are still more pictures than steps, or 0 if the
  // display is too slow for that anyway.
  void note(bool tooMuch, uint32_t longestStride, uint64_t nowNanos) noexcept {
    if (longestStride == 0) {
      reset();
      return;
    }
    m_longest = longestStride;
    if (stride() == 0) {
      // On its way since before there were none.
      return;
    }
    if (stride() > longestStride) {
      change(longestStride, nowNanos);
    }
    if (nowNanos < m_from) {
      return;
    }
    if (nowNanos > m_from + 2 * Window) {
      // After a pause what was before it counts no more.
      m_history = 0;
      m_noted = 0;
    }
    if (m_noted == 0) {
      m_from = nowNanos;
      m_tooMuch = 0;
    }
    ++m_noted;
    m_tooMuch += tooMuch ? 1 : 0;
    if (nowNanos < m_from + Window) {
      return;
    }
    const bool bad = m_tooMuch * 100 > m_noted * MostTooMuchPercent;
    m_noted = 0;
    m_history = static_cast<uint8_t>(m_history << 1 | (bad ? 1 : 0));
    // A hiccup is no reason. Right after a change it is: that was wrong, or not enough.
    const bool changed = std::exchange(m_changed, false);
    if (std::popcount(m_history) >= TooManyBadWindows || (bad && changed)) {
      m_patience = m_trying ? std::min(m_patience * 2, LongestPatience) : FirstPatience;
      m_trying = false;
      change(stride() < longestStride ? stride() + 1 : 0, nowNanos);
    } else if (!bad && nowNanos >= m_since + m_patience) {
      // It holds. With fewer pictures than wanted, one step back.
      m_trying = stride() > 1;
      if (m_trying) {
        change(stride() - 1, nowNanos);
      } else {
        m_patience = FirstPatience;
      }
    }
  }

  // A frame was shown as it is. While that is because of the budget, the time until the next try passes with them.
  void note_plain_frame(uint64_t nowNanos) noexcept {
    if (stride() == 0 && nowNanos >= m_since + 2 * m_patience) {
      m_trying = true;
      change(m_longest, nowNanos);
    }
  }

  // At every how many times of the display a picture is shown. 0: the frames as they are, and nothing between them.
  [[nodiscard]] uint32_t stride() const noexcept { return m_stride.load(std::memory_order_relaxed); }

  // Another rate, or another display: what was learned counts no more.
  void reset() noexcept {
    m_patience = FirstPatience;
    m_trying = false;
    change(1, 0);
    m_changed = false;
    m_from = 0;
  }

private:
  static constexpr uint64_t Second = 1'000'000'000;
  // Half seconds, and how many bad ones among the last eight are too many.
  static constexpr uint64_t Window = Second / 2;
  static constexpr int TooManyBadWindows = 4;
  static constexpr uint32_t MostTooMuchPercent = 10;
  // The graphics card needs a moment to get used to another number of pictures.
  static constexpr uint64_t Settling = Second / 2;
  static constexpr uint64_t FirstPatience = 5 * Second;
  static constexpr uint64_t LongestPatience = 80 * Second;

  void change(uint32_t stride, uint64_t nowNanos) noexcept {
    m_since = nowNanos;
    m_from = nowNanos + Settling;
    m_noted = 0;
    m_history = 0;
    m_changed = true;
    m_stride.store(stride, std::memory_order_relaxed);
  }

  // When the current half second began, or begins.
  uint64_t m_from = 0;
  uint32_t m_noted = 0;
  uint32_t m_tooMuch = 0;
  // The last half seconds, the newest in the lowest bit: whether they were bad.
  uint8_t m_history = 0;
  uint64_t m_since = 0;
  uint64_t m_patience = FirstPatience;
  uint32_t m_longest = 1;
  bool m_trying = false;
  bool m_changed = false;
  std::atomic_uint32_t m_stride = 1;
};
} // namespace aurora::gfx
