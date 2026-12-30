#pragma once

// sample completed game steps at the display's presentation times.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace aurora::gfx {
// The times a picture can be shown at.
struct DisplayGrid {
  uint64_t periodNanos = 0;
  // One of these times, or 0 if it is not known, or if every time is as good.
  uint64_t phaseNanos = 0;
  // Wanted time between two pictures; the period, or more if fewer pictures are wanted than the display can show.
  uint64_t spacingNanos = 0;
  // Every time is as good: nothing but the last picture says when the next one may come.
  bool free = false;
};

struct PlannedPicture {
  uint64_t showNanos = 0;
  // 0 is the end of the previous step, 1 the end of the newest one.
  float weight = 1.f;

  bool operator==(const PlannedPicture&) const = default;
};

// How long the game takes for a step: the usual time, or a multiple of it (30 FPS), as long as it keeps that pace. If
// it does not, what it took on average.
class StepPace {
public:
  double note(uint64_t completeNanos, uint64_t usualNanos) noexcept;
  void reset() noexcept {
    m_count = 0;
    m_last = 0;
  }

private:
  static constexpr size_t Window = 12;
  std::array<uint64_t, Window> m_intervals{};
  size_t m_count = 0;
  size_t m_next = 0;
  uint64_t m_last = 0;
};

// The least of the last values, all of which move when the clock does.
class MovingLeast {
public:
  void note(double value) noexcept {
    m_values[m_next] = value - m_moved;
    m_next = (m_next + 1) % m_values.size();
    m_count = std::min(m_count + 1, m_values.size());
  }
  void move(double by) noexcept { m_moved += by; }
  // Whether it has seen enough to say what can be expected.
  [[nodiscard]] bool settled() const noexcept { return m_count >= Enough; }
  [[nodiscard]] bool empty() const noexcept { return m_count == 0; }
  [[nodiscard]] double least() const noexcept {
    return *std::min_element(m_values.begin(), m_values.begin() + static_cast<std::ptrdiff_t>(m_count)) + m_moved;
  }
  void reset() noexcept {
    m_count = 0;
    m_next = 0;
    m_moved = 0.0;
  }

private:
  // Three seconds: the game does more work now and then, and the window has to hold some of those steps.
  static constexpr size_t Window = 180;
  static constexpr size_t Enough = 60;
  std::array<double, Window> m_values{};
  size_t m_count = 0;
  size_t m_next = 0;
  double m_moved = 0.0;
};

class PictureClock {
public:
  // In a step. More are only wanted while the game nearly stands still, or by somebody who asks for 1000 in a second.
  static constexpr size_t MostPictures = 24;

  // The game has completed a step at `completeNanos`. Pictures of it can be shown from `readyNanos` on. `usualNanos` is
  // the time from one step to the next if the game keeps up. Returns the pictures that lie in this step, in order: none
  // if the display is slower than the game. Valid until the next call. `waitedNanos` is how long the game has waited
  // for this playback so far, all in all: that is no part of its own pace. Taken for it, a short slowdown would never
  // end, as the game would keep the pace of the playback, and the playback that of the game.
  std::span<const PlannedPicture> advance(uint64_t completeNanos, uint64_t readyNanos, uint64_t usualNanos,
                                          const DisplayGrid& display, uint64_t waitedNanos = 0);
  void reset() noexcept;
  // From now on every picture is shown this much later. For a grid whose phase isn't known.
  void move(uint64_t byNanos) noexcept;

  // From the completion of a step until its end is shown, on average.
  [[nodiscard]] double delay_nanos() const noexcept { return m_delay; }
  // Times the playback had to wait for the game.
  [[nodiscard]] uint64_t stalls() const noexcept { return m_stalls; }

private:
  void start(uint64_t readyNanos, double stepNanos, const DisplayGrid& grid) noexcept;
  void wait_for(uint64_t readyNanos, uint64_t& next, const DisplayGrid& grid) noexcept;
  void note_step(uint64_t next, uint64_t readyNanos, double stepNanos, const DisplayGrid& grid) noexcept;
  [[nodiscard]] uint64_t next_show(const DisplayGrid& grid) const noexcept;
  [[nodiscard]] double speed() const noexcept;

  StepPace m_pace;
  std::vector<PlannedPicture> m_pictures;
  bool m_running = false;
  // The last picture: when it is shown, when it was wanted, and how much of the game's time lies between it and the end
  // of the newest step.
  uint64_t m_show = 0;
  uint64_t m_wanted = 0;
  double m_left = 0.0;
  // How far the playback could be moved forward for each of the last steps without needing it too early.
  MovingLeast m_room;
  // With a free grid: how much earlier the first picture of each of the last steps could have been shown.
  MovingLeast m_slack;
  // Taken off the time to the next picture until there is no slack left.
  int64_t m_pull = 0;
  double m_delay = 0.0;
  uint64_t m_stalls = 0;
};
} // namespace aurora::gfx
