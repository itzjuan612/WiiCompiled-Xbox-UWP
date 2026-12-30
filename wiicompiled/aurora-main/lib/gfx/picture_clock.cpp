#include "picture_clock.hpp"

#include <algorithm>
#include <cmath>

namespace aurora::gfx {
namespace {
// After a pause like this (loading, a menu that stood still) nothing is worth continuing.
constexpr uint64_t LongestPause = 250'000'000;
// How long before its first picture is shown a step should be ready.
constexpr uint64_t Margin = 300'000;
// How far the playback stays away from needing a step for a picture that would come too early.
constexpr double Guard = 150'000.0;
// The playback may run this much faster or slower to get where it should be. Nobody sees that.
constexpr double MostSpeedUp = 0.015;
constexpr double MostSlowDown = 0.01;
// A difference is made up for in about this time.
constexpr double Settling = 60'000'000.0;
// With a free grid pictures may come this much earlier or later than they should, to be closer to the steps.
constexpr double MostPull = 0.002;
// A picture this close to the end of a step shows the end.
constexpr double EndTolerance = 0.004;

double difference(uint64_t a, uint64_t b) noexcept { return static_cast<double>(static_cast<int64_t>(a - b)); }
} // namespace

double StepPace::note(uint64_t completeNanos, uint64_t usualNanos) noexcept {
  const auto usual = static_cast<double>(usualNanos);
  if (m_last != 0 && completeNanos > m_last) {
    m_intervals[m_next] = completeNanos - m_last;
    m_next = (m_next + 1) % Window;
    m_count = std::min(m_count + 1, Window);
  }
  m_last = completeNanos;
  if (m_count < Window || usualNanos == 0) {
    return usual;
  }
  // A single late step is no new pace: most of them have to agree.
  constexpr uint32_t SlowestPace = 4;
  constexpr size_t Most = Window * 3 / 4;
  double total = 0.0;
  size_t counted = 0;
  for (uint32_t retraces = 1; retraces <= SlowestPace; ++retraces) {
    const double pace = retraces * usual;
    double sum = 0.0;
    size_t count = 0;
    for (const uint64_t interval : m_intervals) {
      if (std::abs(static_cast<double>(interval) - pace) < 0.2 * usual) {
        sum += static_cast<double>(interval);
        ++count;
      }
    }
    if (count >= Most) {
      // A whole number of retraces is known better than it can be measured.
      const double average = sum / static_cast<double>(count);
      return std::abs(average - pace) < 0.02 * pace ? pace : average;
    }
  }
  for (const uint64_t interval : m_intervals) {
    // Longer ones are loading and hitches.
    if (static_cast<double>(interval) < (SlowestPace + 0.5) * usual) {
      total += static_cast<double>(interval);
      ++counted;
    }
  }
  return counted != 0 ? std::max(total / static_cast<double>(counted), usual) : usual;
}

void PictureClock::reset() noexcept {
  m_running = false;
  m_pace.reset();
  m_room.reset();
  m_slack.reset();
  m_pull = 0;
  m_delay = 0.0;
}

void PictureClock::move(uint64_t byNanos) noexcept {
  if (!m_running) {
    return;
  }
  // As if the last one had been later already.
  m_show += byNanos;
  m_wanted += byNanos;
  m_room.move(static_cast<double>(byNanos));
  m_slack.move(static_cast<double>(byNanos));
}

uint64_t PictureClock::next_show(const DisplayGrid& grid) const noexcept {
  const uint64_t spacing = std::max(grid.spacingNanos, grid.periodNanos);
  if (grid.phaseNanos == 0) {
    return m_show + static_cast<uint64_t>(static_cast<int64_t>(spacing) - m_pull);
  }
  // The display's own time closest to the wanted one, but after the last picture.
  const auto period = static_cast<int64_t>(grid.periodNanos);
  const uint64_t wanted = std::max(m_wanted + spacing, m_show + grid.periodNanos);
  int64_t offset = static_cast<int64_t>(wanted - grid.phaseNanos) % period;
  offset += offset < 0 ? period : 0;
  uint64_t show = wanted - static_cast<uint64_t>(offset);
  if (offset * 2 >= period || show < m_show + grid.periodNanos / 2) {
    show += grid.periodNanos;
  }
  return show;
}

double PictureClock::speed() const noexcept {
  if (m_room.empty()) {
    return 1.0;
  }
  // Forward only once it is known what to expect.
  return 1.0 + std::clamp((m_room.least() - Guard) / Settling, -MostSlowDown, m_room.settled() ? MostSpeedUp : 0.0);
}

// The first picture as soon as possible, from the end of the step before. There the playback can only be moved forward,
// and nothing has to wait.
void PictureClock::start(uint64_t readyNanos, double stepNanos, const DisplayGrid& grid) noexcept {
  const uint64_t spacing = std::max(grid.spacingNanos, grid.periodNanos);
  m_running = true;
  uint64_t first = readyNanos + Margin;
  if (grid.phaseNanos != 0) {
    m_show = readyNanos - grid.periodNanos;
    m_wanted = m_show;
    first = next_show(grid);
    while (first < readyNanos) {
      first += grid.periodNanos;
    }
  }
  m_show = first - spacing;
  m_wanted = m_show;
  m_left = stepNanos + static_cast<double>(spacing) - difference(first, readyNanos);
}

// `next` is when the first picture of this step is to be shown, with m_left still up to the end of the step before.
void PictureClock::note_step(uint64_t next, uint64_t readyNanos, double stepNanos, const DisplayGrid& grid) noexcept {
  // So late is a hitch, and no reason to expect it of the following steps.
  if (difference(readyNanos, next) > 0.5 * stepNanos) {
    return;
  }
  // The playback may reach the end of the step before as soon as the last time of the display has passed that would be
  // too early for this step: no picture can need it before.
  const auto period = static_cast<double>(grid.periodNanos);
  const double early = difference(readyNanos + Margin, next);
  const double tooEarly = (std::ceil(early / period) - 1.0) * period;
  m_room.note(difference(m_show, next) + m_left - tooEarly);
  if (grid.free) {
    m_slack.note(-early);
  }
}

// Not in time. The last picture stays, and the playback goes on from there: later, but without a leap.
void PictureClock::wait_for(uint64_t readyNanos, uint64_t& next, const DisplayGrid& grid) noexcept {
  const uint64_t before = next - m_show;
  uint64_t show = readyNanos + (grid.free ? Margin : 0);
  if (!grid.free) {
    show = next + (readyNanos - next + grid.periodNanos - 1) / grid.periodNanos * grid.periodNanos;
  }
  m_room.move(difference(show, next));
  if (grid.free) {
    m_slack.move(difference(show, next));
  }
  m_show = show - before;
  m_wanted = m_show;
  next = show;
  ++m_stalls;
}

std::span<const PlannedPicture> PictureClock::advance(uint64_t completeNanos, uint64_t readyNanos, uint64_t usualNanos,
                                                      const DisplayGrid& display, uint64_t waitedNanos) {
  m_pictures.clear();
  if (usualNanos == 0 || display.periodNanos == 0) {
    reset();
    return {};
  }
  if (m_running && (readyNanos > m_show + LongestPause || m_show > readyNanos + LongestPause)) {
    reset();
  }
  const double step = m_pace.note(completeNanos - waitedNanos, usualNanos);
  // So far apart that no more than MostPictures come together in a step.
  DisplayGrid grid = display;
  grid.spacingNanos = std::max(
      {display.spacingNanos, display.periodNanos, static_cast<uint64_t>(step / static_cast<double>(MostPictures - 1))});
  if (grid.free) {
    grid.periodNanos = grid.spacingNanos;
  }
  const uint64_t spacing = grid.spacingNanos;

  m_pull = 0;
  if (grid.free && m_slack.settled()) {
    // So little that nobody sees it, and a display with a variable rate follows.
    const auto most = static_cast<double>(spacing) * MostPull;
    m_pull = std::llround(std::clamp(m_slack.least() * MostPull, -most, most));
  }
  uint64_t next = 0;
  if (m_running) {
    next = next_show(grid);
    note_step(next, readyNanos, step, grid);
    m_left += step;
  } else {
    start(readyNanos, step, grid);
    next = m_show + spacing;
  }
  if (next < readyNanos) {
    wait_for(readyNanos, next, grid);
  }

  const double pace = speed();
  while (m_pictures.size() < MostPictures) {
    const double passed = difference(next, m_show);
    const double left = m_left - passed * pace;
    if (left < -EndTolerance * step) {
      break;
    }
    m_pictures.push_back({
        .showNanos = next,
        .weight = static_cast<float>(std::clamp(1.0 - left / step, 0.0, 1.0)),
    });
    m_room.move(-passed * (pace - 1.0));
    m_slack.move(static_cast<double>(-m_pull));
    m_left = left;
    m_show = next;
    // With fewer pictures than the display can show, the wanted rhythm goes on beside its own.
    const bool ownRhythm = spacing > grid.periodNanos + grid.periodNanos / 100;
    m_wanted = ownRhythm && std::abs(difference(m_wanted + spacing, next)) <= static_cast<double>(grid.periodNanos)
                   ? m_wanted + spacing
                   : next;
    next = next_show(grid);
  }

  const double delay = difference(m_show, completeNanos) + m_left;
  m_delay = m_delay == 0.0 ? delay : m_delay + (delay - m_delay) / 32.0;
  return m_pictures;
}
} // namespace aurora::gfx
