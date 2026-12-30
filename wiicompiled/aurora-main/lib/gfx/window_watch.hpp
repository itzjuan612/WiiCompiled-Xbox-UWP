#pragma once

// What becomes of a window's pictures, where the system says when each of them was seen.

#include <algorithm>
#include <cstdint>
#include <utility>

namespace aurora::gfx {
// Two things can go wrong with pictures that are handed over in time, and both go on for good.
//
// A window has few images. After a hiccup all of them can be on their way: each picture then waits until the display is
// done with an older one, and is seen one or two times of the display later than it could be. Once a picture is left
// out there is a free image again.
//
// And pictures can be ready so close to the moment at which the system takes one for the display that two of them come
// between two of these moments, and none between the next two. Everything a little later, and that is over.
class WindowWatch {
public:
  enum class Advice : uint8_t { None, LeaveOneOut, MoveOn };

  // A picture that should be seen at `showNanos` was seen at `seenNanos`, or never (0). `periodNanos` is the display's.
  Advice note(uint64_t showNanos, uint64_t seenNanos, uint64_t periodNanos, uint64_t nowNanos) noexcept {
    if (nowNanos < m_from) {
      return Advice::None;
    }
    if (nowNanos > m_from + 2 * Window) {
      // After a pause what was before it counts no more.
      m_count = 0;
      m_uneven = 0;
    }
    if (m_count == 0) {
      m_from = nowNanos;
      m_missed = 0;
      m_least = Unknown;
      m_later = 0;
      m_fractional = false;
    } else if (periodNanos != 0 && showNanos > m_lastShow) {
      const auto phase = (showNanos - m_lastShow) % periodNanos;
      m_fractional |= std::min(phase, periodNanos - phase) > periodNanos / 20;
    }
    const auto half = static_cast<int64_t>(periodNanos / 2);
    m_lastShow = showNanos;
    ++m_count;
    if (seenNanos == 0) {
      ++m_missed;
    } else if (const auto after = static_cast<int64_t>(seenNanos - showNanos); m_least == Unknown) {
      m_least = after;
    } else if (after < m_least - half) {
      // All before this one were seen a time of the display later.
      m_later = m_count - m_missed - 1;
      m_least = after;
    } else {
      m_later += after > m_least + half ? 1 : 0;
      m_least = std::min(m_least, after);
    }
    if (nowNanos < m_from + Window) {
      return Advice::None;
    }
    const auto advice = judge(half, nowNanos);
    m_count = 0;
    if (advice != Advice::None) {
      m_from = nowNanos + Settling;
    }
    return advice;
  }

  // Nothing has helped, and nothing more is tried for a while.
  [[nodiscard]] bool gave_up(uint64_t nowNanos) const noexcept { return nowNanos < m_notBefore; }

private:
  static constexpr uint64_t Second = 1'000'000'000;
  static constexpr uint64_t Window = Second / 2;
  // Until pictures are seen that were made after an advice was followed.
  static constexpr uint64_t Settling = Second / 5;
  static constexpr int64_t Unknown = INT64_MAX;
  // More pictures than this that are never seen, or at another distance than the rest, are not single ones.
  static constexpr uint32_t MostOddPercent = 5;
  // A hiccup is not worth it. After as many tries as this there is another reason: three moves, by a quarter of the
  // display's time each, are all there is to try.
  static constexpr uint32_t UnevenWindows = 3;
  static constexpr uint32_t MostTries = 6;
  static constexpr uint64_t Pause = 20 * Second;
  // If all images are on their way again and again, with less than this in between, a move is worth a try as well.
  static constexpr uint32_t OftenFull = 3;
  static constexpr uint64_t Soon = 10 * Second;

  Advice judge(int64_t half, uint64_t nowNanos) noexcept {
    const uint32_t seen = m_count - m_missed;
    if (seen == 0) {
      // Behind another window, or nobody says when they are seen.
      m_leftOut = false;
      m_uneven = 0;
      return Advice::None;
    }
    // a fractional refresh cadence can wait anywhere up to one extra refresh.
    const uint32_t odd = m_missed + (m_fractional ? 0u : std::min(m_later, seen - m_later));
    if (odd * 100 > m_count * MostOddPercent) {
      m_leftOut = false;
      if (++m_uneven < UnevenWindows || nowNanos < m_notBefore) {
        return Advice::None;
      }
      if (m_tries == MostTries) {
        m_tries = 0;
        m_uneven = 0;
        m_notBefore = nowNanos + Pause;
        return Advice::None;
      }
      // While all images are on their way, to move changes nothing.
      return ++m_tries % 2 != 0 ? Advice::LeaveOneOut : Advice::MoveOn;
    }
    m_uneven = 0;
    m_tries = 0;
    m_notBefore = 0;
    const bool leftOut = std::exchange(m_leftOut, false);
    // At first nobody knows whether they could be seen earlier. After that it shows: all at once they are seen later.
    // And if it helped to leave one out, perhaps another one does as well.
    const bool full = m_after == Unknown || m_least > m_after + half || (leftOut && m_least < m_after - half);
    m_after = m_least;
    if (!full) {
      return Advice::None;
    }
    if (!leftOut) {
      m_timesFull = nowNanos < m_lastFull + Soon ? m_timesFull + 1 : 1;
    }
    m_lastFull = nowNanos;
    if (m_timesFull == OftenFull) {
      m_timesFull = 0;
      m_after = Unknown;
      return Advice::MoveOn;
    }
    m_leftOut = true;
    return Advice::LeaveOneOut;
  }

  // The current half second: since when, its pictures, those that were never seen, how soon after its moment one was
  // seen at best, and how many were seen a time of the display later than that.
  uint64_t m_lastShow = 0;
  bool m_fractional = false;
  uint64_t m_from = 0;
  uint32_t m_count = 0;
  uint32_t m_missed = 0;
  int64_t m_least = Unknown;
  uint32_t m_later = 0;
  // How soon they were seen in the last even half second, and whether one was left out after it.
  int64_t m_after = Unknown;
  bool m_leftOut = false;
  // How often all images were on their way lately, and when last.
  uint32_t m_timesFull = 0;
  uint64_t m_lastFull = 0;
  uint32_t m_uneven = 0;
  uint32_t m_tries = 0;
  uint64_t m_notBefore = 0;
};
} // namespace aurora::gfx
