#include "presentation.hpp"

#include "picture_budget.hpp"
#include "picture_clock.hpp"
#include "render_worker.hpp"
#include "resources.hpp"
#include "window_watch.hpp"
#include "../dawn/BackendBinding.hpp"
#include "../gx/frame_interpolation.hpp"
#include "../internal.hpp"
#include "../window.hpp"

#include <aurora/aurora.h>
#include <dolphin/gx/GXAurora.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <winapifamily.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#include <dwmapi.h>
#endif
#endif

namespace aurora::gfx::presentation {
namespace {
constexpr Module Log{"aurora::gfx::presentation"};

using PresentClock = std::chrono::steady_clock;

struct PresentTimingSample {
  PresentClock::time_point presentedAt{};
  std::chrono::nanoseconds interval{};
  std::chrono::nanoseconds wait{};
  int64_t lateNanos = 0;
  int64_t slackNanos = 0;
  int64_t wakeLateNanos = 0;
  bool duplicated = false;
  bool interpolated = false;
  uint64_t acquireNanos = 0;
  uint64_t presentCallNanos = 0;
  uint64_t acquireStartNanos = 0;
  uint64_t contentNanos = 0;
};

std::mutex g_timingMutex;
std::array<PresentTimingSample, 1024> g_timingSamples{};
size_t g_timingWriteIndex = 0;
size_t g_timingSampleCount = 0;
std::optional<PresentClock::time_point> g_lastPresent;
uint64_t g_totalPresentCount = 0;
std::atomic_uint64_t g_skippedSlotCount = 0;
std::atomic_uint64_t g_skippedAdmitCount = 0;
std::atomic_uint64_t g_skippedLateCount = 0;
// Bumped when the surface is (re)configured or released.
std::atomic_uint32_t g_vblankPacingEpoch = 0;

// display_vblank_grid(), filtered against single reports that are off.
struct VBlankTracker {
  VBlankGrid grid{};
  uint32_t outliers = 0;
  uint32_t epoch = 0;

  std::optional<VBlankGrid> update() noexcept;
};
// Frame producer only.
VBlankTracker g_vblanks;

std::atomic_uint64_t g_scheduleBaseNanos = 0;
std::atomic_uint64_t g_scheduleIntervalNanos = 0;
std::atomic_uint64_t g_nativeIntervalNanos = 0;

// Display present budget in refresh periods. The cap and the admit threshold absorb frame jitter.
constexpr double MaxDisplayCredit = 2.0;
constexpr double AdmitDisplayCredit = 0.75;
double g_displayCredit = MaxDisplayCredit;
uint64_t g_displayCreditAt = 0;
bool g_windowFull = false;
bool g_displayFull = false;

// Native present offset (see native_present_deadline). Render worker only.
// Three seconds at 60 Hz: the game does a few ms of extra scene work about once a second, so the
// window always holds a few of those frames.
constexpr size_t ReadyWindow = 180;
constexpr uint64_t ReadyMarginNanos = 500'000;
constexpr uint64_t OffsetDecayNanos = 100'000;
std::array<uint64_t, ReadyWindow> g_readyOffsets{};
size_t g_readyCount = 0;
size_t g_readyIndex = 0;
uint64_t g_nativeOffsetNanos = 0;

std::atomic<AuroraGuestWriteGenerationCallback> g_guestWriteGeneration = nullptr;
std::atomic<AuroraGuestWriteNotifyCallback> g_guestWriteNotify = nullptr;
} // namespace

void record_present(bool duplicated, bool interpolated, uint64_t waitNanos, uint64_t presentAtNanos,
                    uint64_t deadlineNanos, uint64_t readyNanos, uint64_t wakeNanos, uint64_t presentCallNanos,
                    uint64_t acquireNanos, uint64_t acquireStartNanos, uint64_t contentNanos) noexcept {
  const auto now = PresentClock::now();
  // Lateness is measured at the Present call: in FIFO modes Present itself blocks for vblank, and
  // counting that would flag nearly every present as late.
  const int64_t lateNanos = deadlineNanos != 0 && presentCallNanos != 0
                                ? static_cast<int64_t>(presentCallNanos) - static_cast<int64_t>(deadlineNanos)
                                : 0;
  const int64_t slackNanos =
      deadlineNanos != 0 && readyNanos != 0 ? static_cast<int64_t>(deadlineNanos) - static_cast<int64_t>(readyNanos) : 0;
  std::lock_guard lock(g_timingMutex);
  std::chrono::nanoseconds interval{};
  if (g_lastPresent) {
    interval = std::chrono::duration_cast<std::chrono::nanoseconds>(now - *g_lastPresent);
  }
  g_lastPresent = now;
  g_timingSamples[g_timingWriteIndex] = {
      .presentedAt = now,
      .interval = interval,
      .wait = std::chrono::nanoseconds{waitNanos},
      .lateNanos = lateNanos,
      .slackNanos = slackNanos,
      .wakeLateNanos = presentAtNanos != 0 && wakeNanos != 0
                           ? static_cast<int64_t>(wakeNanos) - static_cast<int64_t>(presentAtNanos)
                           : 0,
      .duplicated = duplicated,
      .interpolated = interpolated,
      .acquireNanos = acquireNanos,
      .presentCallNanos = presentCallNanos,
      .acquireStartNanos = acquireStartNanos,
      .contentNanos = contentNanos,
  };
  g_timingWriteIndex = (g_timingWriteIndex + 1) % g_timingSamples.size();
  g_timingSampleCount = std::min(g_timingSampleCount + 1, g_timingSamples.size());
  ++g_totalPresentCount;
}

void record_skipped_slot(bool admitRefused) noexcept {
  g_skippedSlotCount.fetch_add(1, std::memory_order_relaxed);
  (admitRefused ? g_skippedAdmitCount : g_skippedLateCount).fetch_add(1, std::memory_order_relaxed);
}

uint32_t copy_present_history(AuroraPresentSample* samples, uint32_t capacity) noexcept {
  if (samples == nullptr || capacity == 0) {
    return 0;
  }
  std::lock_guard lock(g_timingMutex);
  const size_t count = std::min<size_t>(capacity, g_timingSampleCount);
  // Oldest first: the newest sample sits just before the write index.
  const size_t size = g_timingSamples.size();
  const size_t first = (g_timingWriteIndex + size - count) % size;
  for (size_t i = 0; i < count; ++i) {
    const auto& sample = g_timingSamples[(first + i) % size];
    samples[i] = {
        .presentedAtNanos = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(sample.presentedAt.time_since_epoch()).count()),
        .intervalMs = std::chrono::duration<float, std::milli>(sample.interval).count(),
        .waitMs = std::chrono::duration<float, std::milli>(sample.wait).count(),
        .lateMs = static_cast<float>(sample.lateNanos) / 1e6f,
        .slackMs = static_cast<float>(sample.slackNanos) / 1e6f,
        .wakeLateMs = static_cast<float>(sample.wakeLateNanos) / 1e6f,
        .interpolated = static_cast<uint8_t>(sample.interpolated ? 1 : 0),
        .duplicated = static_cast<uint8_t>(sample.duplicated ? 1 : 0),
        .acquireMs = static_cast<float>(sample.acquireNanos) / 1e6f,
        .presentCallNanos = sample.presentCallNanos,
        .acquireStartNanos = sample.acquireStartNanos,
        .contentNanos = sample.contentNanos,
    };
  }
  return static_cast<uint32_t>(count);
}

AuroraPresentTiming snapshot_timing() noexcept {
  constexpr auto Window = std::chrono::seconds(1);
  const auto cutoff = PresentClock::now() - Window;
  std::vector<double> milliseconds;
  uint64_t totalPresentCount = 0;
  size_t newMotionSamples = 0;
  {
    std::lock_guard lock(g_timingMutex);
    totalPresentCount = g_totalPresentCount;
    milliseconds.reserve(g_timingSampleCount);
    for (size_t i = 0; i < g_timingSampleCount; ++i) {
      const auto& sample = g_timingSamples[i];
      if (sample.presentedAt >= cutoff && sample.interval.count() > 0) {
        milliseconds.push_back(std::chrono::duration<double, std::milli>(sample.interval).count());
        if (!sample.duplicated) {
          ++newMotionSamples;
        }
      }
    }
  }

  AuroraPresentTiming result{
      .totalPresentCount = totalPresentCount,
      .sampleCount = static_cast<uint32_t>(milliseconds.size()),
  };
  if (milliseconds.empty()) {
    return result;
  }

  double totalMilliseconds = 0.0;
  for (const double value : milliseconds) {
    totalMilliseconds += value;
  }
  const auto count = static_cast<double>(milliseconds.size());
  result.averageFrameTimeMs = totalMilliseconds / count;
  result.framesPerSecond = result.averageFrameTimeMs > 0.0 ? 1000.0 / result.averageFrameTimeMs : 0.0;
  result.effectiveFramesPerSecond = result.framesPerSecond * (static_cast<double>(newMotionSamples) / count);
  for (const double value : milliseconds) {
    const double difference = value - result.averageFrameTimeMs;
    result.jitterMs += difference * difference;
  }
  result.jitterMs = std::sqrt(result.jitterMs / count);
  std::sort(milliseconds.begin(), milliseconds.end());
  result.p95FrameTimeMs = milliseconds[static_cast<size_t>(std::floor((count - 1.0) * 0.95))];
  return result;
}

Schedule present_schedule() noexcept {
  return {
      .baseNanos = g_scheduleBaseNanos.load(std::memory_order_acquire),
      .intervalNanos = g_scheduleIntervalNanos.load(std::memory_order_acquire),
  };
}

static uint64_t native_offset_ceiling(uint64_t intervalNanos) noexcept {
  return intervalNanos - std::min(intervalNanos, ReadyMarginNanos);
}

uint64_t native_present_deadline(const Schedule& schedule) noexcept {
  // The producer anchors the schedule one retrace past the one that started the frame.
  if (schedule.baseNanos <= schedule.intervalNanos || schedule.intervalNanos == 0 || g_nativeOffsetNanos == 0) {
    return 0;
  }
  const uint64_t frameStart = schedule.baseNanos - schedule.intervalNanos;
  // A frame ready before its own frame start means the producer stepped the anchor past a collision
  // (two frames sealed inside one retrace); holding it to the stepped grid would add a whole interval.
  if (now_nanos() < frameStart) {
    return 0;
  }
  // The offset may have been learned at a longer interval (a 50 Hz to 60 Hz switch).
  return frameStart + std::min(g_nativeOffsetNanos, native_offset_ceiling(schedule.intervalNanos));
}

void report_native_ready(const Schedule& schedule, uint64_t readyNanos) noexcept {
  if (schedule.baseNanos <= schedule.intervalNanos || schedule.intervalNanos == 0) {
    return;
  }
  const uint64_t frameStart = schedule.baseNanos - schedule.intervalNanos;
  // A frame later than a whole period is a hitch (loading, shader stall), not production variance;
  // letting it raise the offset would only add latency to the frames after it.
  if (readyNanos <= frameStart || readyNanos - frameStart >= schedule.intervalNanos) {
    return;
  }
  g_readyOffsets[g_readyIndex] = readyNanos - frameStart;
  g_readyIndex = (g_readyIndex + 1) % g_readyOffsets.size();
  g_readyCount = std::min(g_readyCount + 1, g_readyOffsets.size());
  // The slowest recent frame, not a percentile: the periodic heavy frames are exactly the ones a
  // percentile leaves out, and each of them would present late. Even this offset stays below the
  // full retrace of latency real hardware adds by scanning the frame out at the next retrace.
  const uint64_t slowest =
      *std::max_element(g_readyOffsets.begin(), g_readyOffsets.begin() + static_cast<ptrdiff_t>(g_readyCount));
  const uint64_t ceiling = native_offset_ceiling(schedule.intervalNanos);
  const uint64_t target = std::min(slowest + ReadyMarginNanos, ceiling);
  // Rise at once so the next heavy frame is covered; fall slowly so a lighter stretch does not turn
  // the offset change itself into a visible step. Never above the current ceiling.
  g_nativeOffsetNanos = std::min(
      ceiling, target >= g_nativeOffsetNanos
                   ? target
                   : std::max(target, g_nativeOffsetNanos - std::min(g_nativeOffsetNanos, OffsetDecayNanos)));
}

bool admit_display_present(uint64_t atNanos) noexcept {
  const uint64_t period = window::refresh_period_nanos();
  if (period == 0) {
    return true;
  }
  if (g_displayCreditAt != 0 && atNanos > g_displayCreditAt) {
    g_displayCredit += static_cast<double>(atNanos - g_displayCreditAt) / static_cast<double>(period);
  }
  g_displayCreditAt = std::max(g_displayCreditAt, atNanos);
  g_displayCredit = std::min(g_displayCredit, MaxDisplayCredit);
  if (g_displayCredit < AdmitDisplayCredit) {
    return false;
  }
  g_displayCredit -= 1.0;
  return true;
}

void report_display_present_wait(uint64_t waitNanos) noexcept {
  // A present that waited for a vblank means the display queue is full.
  const uint64_t period = window::refresh_period_nanos();
  if (period != 0 && waitNanos > period / 2) {
    // Hold off for a full period before the next admit.
    g_displayCredit = std::min(g_displayCredit, AdmitDisplayCredit - 1.0);
  }
}

void report_picture_wait(uint64_t waitNanos, uint64_t latestNanos) noexcept {
  const uint64_t period = window::refresh_period_nanos();
  g_displayFull = period != 0 && waitNanos > period / 2 && now_nanos() > latestNanos;
}

bool take_display_full() noexcept {
  const bool windowFull = std::exchange(g_windowFull, false);
  return std::exchange(g_displayFull, false) || windowFull;
}

std::optional<VBlankGrid> display_vblank_grid() noexcept {
#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
  // DWM reports the primary display's timing; elsewhere the phase is unknown even at the same rate.
  const uint64_t windowPeriod = window::refresh_period_nanos();
  if (windowPeriod == 0 || !window::on_primary_display()) {
    return std::nullopt;
  }
  using QueryFn = HRESULT(WINAPI*)(HWND, DWM_TIMING_INFO*);
  static const QueryFn query = [] {
    const HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll");
    return dwm != nullptr ? reinterpret_cast<QueryFn>(::GetProcAddress(dwm, "DwmGetCompositionTimingInfo")) : nullptr;
  }();
  static const int64_t frequency = [] {
    LARGE_INTEGER value{};
    ::QueryPerformanceFrequency(&value);
    return static_cast<int64_t>(value.QuadPart);
  }();
  DWM_TIMING_INFO info{};
  info.cbSize = sizeof(info);
  if (query == nullptr || frequency <= 0 || FAILED(query(nullptr, &info)) || info.qpcVBlank == 0) {
    return std::nullopt;
  }
  // The same conversion as steady_clock on Windows (QueryPerformanceCounter based).
  const auto toNanos = [](uint64_t qpc) {
    const auto f = static_cast<uint64_t>(frequency);
    return qpc / f * 1'000'000'000ull + qpc % f * 1'000'000'000ull / f;
  };
  const uint64_t period = toNanos(info.qpcRefreshPeriod);
  const uint64_t difference = period > windowPeriod ? period - windowPeriod : windowPeriod - period;
  if (period == 0 || difference * 100 > windowPeriod) {
    return std::nullopt;
  }
  return VBlankGrid{.vblankNanos = toNanos(info.qpcVBlank), .periodNanos = period};
#else
  return std::nullopt;
#endif
}

namespace {
std::optional<VBlankGrid> VBlankTracker::update() noexcept {
  // Start over after a swapchain change or a missing report.
  if (const uint32_t current = g_vblankPacingEpoch.load(std::memory_order_acquire); current != epoch) {
    *this = {.epoch = current};
  }
  const auto report = display_vblank_grid();
  if (!report) {
    *this = {.epoch = epoch};
    return std::nullopt;
  }
  const auto period = static_cast<int64_t>(report->periodNanos);
  const auto tracked = static_cast<int64_t>(grid.periodNanos);
  if (tracked == 0 || std::abs(period - tracked) * 100 > tracked) {
    grid = *report;
    outliers = 0;
    return grid;
  }
  // Phase error of the report against the tracked grid, in (-period/2, period/2].
  int64_t error = (static_cast<int64_t>(report->vblankNanos) - static_cast<int64_t>(grid.vblankNanos)) % period;
  if (error > period / 2) {
    error -= period;
  } else if (error <= -period / 2) {
    error += period;
  }
  if (std::abs(error) <= period / 16) {
    // Agrees: re-anchor on the report's vblank, keeping 7/8 of the tracked phase.
    grid = {.vblankNanos = static_cast<uint64_t>(static_cast<int64_t>(report->vblankNanos) - error + error / 8),
            .periodNanos = report->periodNanos};
    outliers = 0;
  } else if (++outliers >= 60) {
    // A second of disagreement: the phase really moved (or the first report was the odd one).
    grid = *report;
    outliers = 0;
  }
  return grid;
}
} // namespace

void reset_vblank_pacing() noexcept { g_vblankPacingEpoch.fetch_add(1, std::memory_order_acq_rel); }

namespace {
// The longest of the last times something took. Written by the render worker.
class LongestLately {
public:
  explicit LongestLately(uint64_t first) noexcept : m_longest{first} {}
  void note(uint64_t nanos) noexcept {
    // Longer ones are loading and shaders being compiled.
    constexpr uint64_t Hitch = 14'000'000;
    if (nanos > Hitch) {
      return;
    }
    m_times[m_next] = nanos;
    m_next = (m_next + 1) % m_times.size();
    m_count = std::min(m_count + 1, m_times.size());
    constexpr size_t Enough = 30;
    if (m_count >= Enough) {
      m_longest.store(*std::max_element(m_times.begin(), m_times.begin() + static_cast<ptrdiff_t>(m_count)),
                      std::memory_order_relaxed);
    }
  }
  [[nodiscard]] uint64_t nanos() const noexcept { return m_longest.load(std::memory_order_relaxed); }

private:
  std::array<uint64_t, 256> m_times{};
  size_t m_count = 0;
  size_t m_next = 0;
  std::atomic_uint64_t m_longest;
};
// For the first picture of a frame: what the processor takes from the complete frame to the submitted commands, and
// what the graphics card takes from there on.
LongestLately g_preparation{2'000'000};
LongestLately g_pictureWork{2'000'000};

PictureBudget g_pictureBudget;

// How long the game really takes for a step, which is longer than from one retrace to the next at 30 FPS.
StepPace g_stepPace;
std::atomic_uint64_t g_stepNanos = 0;

uint64_t step_nanos() noexcept {
  const uint64_t step = g_stepNanos.load(std::memory_order_relaxed);
  return step != 0 ? step : g_nativeIntervalNanos.load(std::memory_order_relaxed);
}

// The most times of the display from one picture to the next with which there are still more pictures than steps, or 0.
std::atomic_uint32_t g_longestStride = 0;

// A new setting is asked for on another thread than the one that reports.
std::atomic_bool g_resetPictureBudget = false;

// How large a picture is, and on what display. Frame producer only.
struct PictureLoad {
  uint64_t refreshNanos = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t samples = 0;

  bool operator==(const PictureLoad&) const = default;
};
PictureLoad g_pictureLoad;

// For somebody who wonders where the pictures went.
void log_picture_budget(uint32_t before) noexcept {
  const uint32_t stride = g_pictureBudget.stride();
  if (stride != before) {
    Log.info(
        "Frame interpolation: a picture at every {}. time of the display from now on, not at every {}. (0: only the "
        "game's own). The first one of a frame takes {:.2f} ms to prepare and {:.2f} ms on the graphics card",
        stride, before, static_cast<double>(g_preparation.nanos()) / 1e6,
        static_cast<double>(g_pictureWork.nanos()) / 1e6);
  }
}

void note_picture(bool tooMuch) noexcept {
  if (g_resetPictureBudget.exchange(false, std::memory_order_relaxed)) {
    g_pictureBudget.reset();
  }
  const uint32_t before = g_pictureBudget.stride();
  g_pictureBudget.note(tooMuch, g_longestStride.load(std::memory_order_relaxed), now_nanos());
  log_picture_budget(before);
}

// The last pictures given to the graphics card. Render worker, except for when it was done with them.
struct SubmittedPicture {
  uint32_t number = 0;
  PictureSubmission submission;
  // The last time somebody asked and it was not done.
  uint64_t waitingNanos = 0;
  std::atomic_uint64_t doneNanos = 0;
  // Its scene, if that was submitted before the rest, and whether that time is exact: told at once, and not only when
  // this thread asked.
  std::atomic_uint64_t sceneDoneNanos = 0;
  std::atomic_bool sceneExact = false;
};
// callbacks can outlive a slot. check its number under the same lock as reuse.
std::mutex g_completionMutex;
constexpr uint32_t SubmittedPictures = 16;
std::array<SubmittedPicture, SubmittedPictures> g_submitted{};
uint32_t g_submittedCount = 0;
uint32_t g_finishedCount = 0;
uint64_t g_lastDoneNanos = 0;
uint64_t g_lastLookNanos = 0;
// What comes after the scene, which only puts it into the window. It may wait for the window as well, so that the
// shortest of the last ones says how long it takes.
constexpr uint64_t LongestRest = 2'000'000;
std::array<uint64_t, 256> g_rests{};
size_t g_restCount = 0;

// The graphics card's progress only shows when somebody asks.
void look_at_pictures() noexcept {
  g_lastLookNanos = now_nanos();
  webgpu::g_instance.ProcessEvents();
  for (uint32_t number = g_finishedCount; number != g_submittedCount; ++number) {
    auto& picture = g_submitted[number % SubmittedPictures];
    if (picture.doneNanos.load(std::memory_order_acquire) == 0) {
      picture.waitingNanos = g_lastLookNanos;
    }
  }
}

// What the graphics card took for a picture whose scene came first, without what it waited for the window. 0 if that
// can't be told.
uint64_t look_at_two_parts(const SubmittedPicture& picture, uint64_t startNanos, uint64_t doneNanos) noexcept {
  const auto& submission = picture.submission;
  const uint64_t scene = std::min(picture.sceneDoneNanos.load(std::memory_order_acquire), doneNanos);
  if (scene == 0) {
    return 0;
  }
  g_rests[g_restCount++ % g_rests.size()] = doneNanos - std::min(std::max(scene, submission.restNanos), doneNanos);
  const auto end = g_rests.begin() + static_cast<ptrdiff_t>(std::min(g_restCount, g_rests.size()));
  if (submission.awaitedImage && !picture.sceneExact.load(std::memory_order_relaxed)) {
    return 0;
  }
  return scene - std::min(startNanos, scene) + std::min(*std::min_element(g_rests.begin(), end), LongestRest);
}

// Looks at the pictures that are done, in order.
void collect_finished_pictures() noexcept {
  while (g_finishedCount != g_submittedCount) {
    auto& picture = g_submitted[g_finishedCount % SubmittedPictures];
    const uint64_t done = picture.doneNanos.load(std::memory_order_acquire);
    if (done == 0) {
      return;
    }
    const auto& submission = picture.submission;
    const uint64_t start = std::min(std::max(submission.submitNanos, g_lastDoneNanos), done);
    const uint64_t work = submission.restNanos != 0 ? look_at_two_parts(picture, start, done) : done - start;
    if (submission.first && work != 0) {
      g_pictureWork.note(work);
    }
    const PictureOutcome outcome{.doneNanos = done,
                                 .unfinishedNanos = picture.waitingNanos,
                                 .overdueNanos = submission.overdueNanos,
                                 .lostNanos = submission.lostNanos,
                                 .threadBusy = submission.threadBusy,
                                 .cardBusy = submission.cardBusy};
    note_picture(outcome.shows_too_much_work());
    g_lastDoneNanos = done;
    ++g_finishedCount;
  }
}

// The last images of the window, where the system says when each was seen. Render worker, except for when that was.
struct WindowImage {
  static constexpr uint64_t NotYet = UINT64_MAX;
  std::atomic_uint32_t number = 0;
  uint64_t showNanos = 0;
  std::atomic_uint64_t seenNanos = NotYet;
};
constexpr uint32_t WindowImages = 16;
std::array<WindowImage, WindowImages> g_images{};
uint32_t g_nextImage = 1;
uint32_t g_newestImage = 0;
WindowWatch g_windowWatch;
// How much later all pictures should be, for the frame producer.
std::atomic_uint64_t g_moveNanos = 0;

// Looks at the images that were seen, in order.
void collect_seen_images() noexcept {
  for (; g_nextImage != g_newestImage + 1; ++g_nextImage) {
    const auto& image = g_images[g_nextImage % WindowImages];
    if (image.number.load(std::memory_order_relaxed) != g_nextImage) {
      // Not one of these pictures.
      continue;
    }
    const uint64_t seen = image.seenNanos.load(std::memory_order_acquire);
    if (seen == WindowImage::NotYet) {
      if (g_newestImage - g_nextImage < WindowImages / 2) {
        return;
      }
      // Never heard of again.
      continue;
    }
    const uint64_t now = now_nanos();
    if (seen == 0 && g_windowWatch.gave_up(now)) {
      // Whatever is done, the display doesn't show them: then they are too many.
      note_picture(true);
    }
    const uint64_t period = window::refresh_period_nanos();
    const auto advice =
        period != 0 ? g_windowWatch.note(image.showNanos, seen, period, now) : WindowWatch::Advice::None;
    if (advice == WindowWatch::Advice::LeaveOneOut) {
      g_windowFull = true;
    } else if (advice == WindowWatch::Advice::MoveOn) {
      g_moveNanos.store(period / 4, std::memory_order_relaxed);
    }
  }
}

PictureClock g_pictureClock;
std::atomic_uint64_t g_slotWaitNanos = 0;
// How far ahead of the clock the pictures are, in steps.
std::atomic<float> g_picturesAhead = 0.f;
std::atomic<double> g_pictureDelay = 0.0;
std::atomic_uint64_t g_pictureStalls = 0;

struct PictureTimes {
  DisplayGrid grid;
  // How long before it is shown a picture has to be handed over at the latest, and at the earliest.
  uint64_t latestLead = 0;
  uint64_t earliestLead = 0;
  // How much later than that still counts as in time.
  uint64_t tolerance = 0;
  // And how much later still before it can be a sign of too much work.
  uint64_t patience = 0;
};

// The wanted time between two pictures, 0 without frame interpolation. `stepNanos` is the time between two frames.
uint64_t wanted_spacing(uint64_t stepNanos) noexcept {
  const uint32_t target = gx::frame_interpolation_fps();
  const uint64_t refresh = window::refresh_period_nanos();
  if (target == 0 || stepNanos == 0) {
    return 0;
  }
  if (target != gx::DisplayRate) {
    return 1'000'000'000ull / target;
  }
  return refresh;
}

// At the game's own rate the frames can be shown as they are.
bool is_frame_rate(uint64_t spacingNanos, uint64_t stepNanos) noexcept {
  const uint64_t difference = spacingNanos > stepNanos ? spacingNanos - stepNanos : stepNanos - spacingNanos;
  return difference * 100 < stepNanos;
}

// How long before a vblank the compositor takes the image it shows at that vblank.
uint64_t vblank_latch_lead(uint64_t periodNanos) noexcept {
  // DWM takes the next image about 0.15 of a period before the vblank it reports (Windows 11, 180 Hz).
  return periodNanos * 3 / 20;
}

// Whether a picture is shown at once, in the middle of another if need be. On a Mac a window's pictures are taken at
// the display's times without V-Sync as well, and it waits for a free image then. Planned as with V-Sync they come
// evenly.
bool shows_at_once() noexcept {
  return webgpu::g_graphicsConfig.surfaceConfiguration.presentMode == wgpu::PresentMode::Immediate &&
         webgpu::g_backendType != wgpu::BackendType::Metal;
}

PictureTimes picture_times(uint64_t spacingNanos) noexcept {
  const auto presentMode = webgpu::g_graphicsConfig.surfaceConfiguration.presentMode;
  const bool immediate = shows_at_once();
  const bool blocking = presentMode == wgpu::PresentMode::Fifo || presentMode == wgpu::PresentMode::FifoRelaxed ||
                        (presentMode == wgpu::PresentMode::Immediate && !immediate);
  const uint64_t refresh = window::refresh_period_nanos();
  // More pictures than the display shows would only be thrown away. Close to its rate its own is meant.
  uint64_t spacing = spacingNanos;
  if (refresh != 0 && spacing < refresh + refresh / 50 && !immediate) {
    spacing = refresh;
  }
  const auto longest = static_cast<uint32_t>(step_nanos() * 98 / 100 / spacing);
  g_longestStride.store(longest, std::memory_order_relaxed);
  spacing *= std::clamp(g_pictureBudget.stride(), 1u, std::max(longest, 1u));
  if (!immediate) {
    if (const auto vblanks = g_vblanks.update()) {
      const uint64_t period = vblanks->periodNanos;
      const uint64_t latch = vblank_latch_lead(period);
      return {
          .grid = {.periodNanos = period,
                   .phaseNanos = vblanks->vblankNanos,
                   .spacingNanos = std::max(spacing, period)},
          .latestLead = latch + period / 10,
          // Just after the display took the picture before, so that even a long delay does no harm.
          .earliestLead = latch + period * 9 / 10,
      };
    }
  }
  if (blocking && refresh != 0) {
    // Its rate is known, but not its phase. That moves, as the rate is never quite what it is said to be, and with it
    // how long a picture waits. Beyond half a period one is left out (report_picture_wait).
    return {.grid = {.periodNanos = refresh, .spacingNanos = std::max(spacing, refresh)}, .tolerance = refresh / 2};
  }
  // Here a picture is started when the one before was handed over, and handed over when it should be seen: with a lot
  // to do, but not too much, each comes a little late.
  return {.grid = {.periodNanos = spacing, .spacingNanos = spacing, .free = true}, .patience = spacing / 2};
}
} // namespace

bool blends_pictures() noexcept {
  const uint64_t step = step_nanos();
  const uint64_t spacing = wanted_spacing(step);
  if (spacing == 0 || g_pictureBudget.stride() == 0) {
    return false;
  }
  const uint64_t refresh = window::refresh_period_nanos();
  // A display no faster than the game shows no more, but at another rate than the game's it needs its own moments.
  return !is_frame_rate(shows_at_once() ? spacing : std::max(spacing, refresh), step);
}

uint32_t step_retraces() noexcept {
  // Between one and two of them, at 60 Hz as at 50. More than two would be a game that
  // nearly stands still.
  constexpr uint64_t LongestSingle = 29'000'000;
  return step_nanos() > LongestSingle ? 2 : 1;
}

bool plan_pictures(uint64_t completeNanos, std::vector<BlendedPicture>& pictures) {
  pictures.clear();
  const auto schedule = present_schedule();
  const bool rhythm = schedule.baseNanos != 0 && schedule.intervalNanos != 0;
  const uint64_t waited = g_slotWaitNanos.load(std::memory_order_relaxed);
  if (rhythm) {
    g_stepNanos.store(static_cast<uint64_t>(g_stepPace.note(completeNanos - waited, schedule.intervalNanos)),
                      std::memory_order_relaxed);
  } else {
    // Black screens and the start have none.
    g_stepPace.reset();
    g_stepNanos.store(0, std::memory_order_relaxed);
  }
  const PictureLoad load{.refreshNanos = window::refresh_period_nanos(),
                         .width = webgpu::g_frameBuffer.size.width,
                         .height = webgpu::g_frameBuffer.size.height,
                         .samples = webgpu::g_graphicsConfig.msaaSamples};
  if (load != g_pictureLoad) {
    // What was too much before may not be now.
    g_pictureLoad = load;
    reset_picture_budget();
  }
  const uint64_t spacing = rhythm ? wanted_spacing(schedule.intervalNanos) : 0;
  if (spacing == 0 || !blends_pictures()) {
    g_pictureClock.reset();
    g_pictureDelay.store(0.0, std::memory_order_relaxed);
    webgpu::set_window_image_callback(nullptr);
    return false;
  }
  webgpu::set_window_image_callback(note_image_seen);
  const float ahead = g_picturesAhead.load(std::memory_order_relaxed);
  const auto times = picture_times(spacing);
  // With all of a window's images on their way, one can keep a picture waiting for longer than a time of the display,
  // but not for two.
  const uint64_t longestWait = 2 * std::max(times.grid.spacingNanos, times.grid.periodNanos);
  if (const uint64_t by = g_moveNanos.exchange(0, std::memory_order_relaxed); by != 0) {
    g_pictureClock.move(by);
  }
  const uint64_t ready = completeNanos + g_preparation.nanos() + g_pictureWork.nanos() + times.latestLead;
  for (const auto& planned : g_pictureClock.advance(completeNanos, ready, schedule.intervalNanos, times.grid, waited)) {
    pictures.push_back({
        .showNanos = planned.showNanos,
        .presentNanos = planned.showNanos - times.earliestLead,
        .latestNanos = planned.showNanos - times.latestLead + times.tolerance,
        .overdueNanos = planned.showNanos - times.latestLead + times.tolerance + times.patience,
        .lostNanos = planned.showNanos - times.latestLead + times.tolerance + longestWait,
        .weight = planned.weight + ahead,
    });
  }
  g_pictureDelay.store(g_pictureClock.delay_nanos(), std::memory_order_relaxed);
  g_pictureStalls.store(g_pictureClock.stalls(), std::memory_order_relaxed);
  return true;
}

void report_preparation(uint64_t nanos) noexcept { g_preparation.note(nanos); }

void report_frame_slot_wait(uint64_t nanos) noexcept { g_slotWaitNanos.fetch_add(nanos, std::memory_order_relaxed); }

void report_skipped_picture() noexcept { note_picture(true); }

void report_plain_frame() noexcept {
  if (g_resetPictureBudget.exchange(false, std::memory_order_relaxed)) {
    g_pictureBudget.reset();
  }
  const uint32_t before = g_pictureBudget.stride();
  g_pictureBudget.note_plain_frame(now_nanos());
  log_picture_budget(before);
}

void reset_picture_budget() noexcept { g_resetPictureBudget.store(true, std::memory_order_relaxed); }

bool is_graphics_card_busy() noexcept {
  look_at_pictures();
  collect_finished_pictures();
  return g_finishedCount != g_submittedCount;
}

uint32_t note_scene_submitted() noexcept {
  if (g_submittedCount - g_finishedCount >= SubmittedPictures) ++g_finishedCount;
  std::lock_guard lock{g_completionMutex};
  auto& picture = g_submitted[g_submittedCount % SubmittedPictures];
  picture.number = g_submittedCount;
  picture.sceneDoneNanos.store(0, std::memory_order_release);
  return g_submittedCount;
}

void note_scene_done(uint32_t number) noexcept {
  std::lock_guard lock{g_completionMutex};
  auto& picture = g_submitted[number % SubmittedPictures];
  if (picture.number != number) return;
  picture.sceneExact.store(!render_worker::is_worker_thread(), std::memory_order_relaxed);
  picture.sceneDoneNanos.store(now_nanos(), std::memory_order_release);
}

bool is_scene_done(uint32_t number) noexcept {
  look_at_pictures();
  return g_submitted[number % SubmittedPictures].sceneDoneNanos.load(std::memory_order_acquire) != 0;
}

uint32_t note_picture_submitted(const PictureSubmission& submission) noexcept {
  collect_finished_pictures();
  if (g_submittedCount - g_finishedCount >= SubmittedPictures) {
    // Never heard of again, as after a lost device.
    ++g_finishedCount;
  }
  auto& picture = g_submitted[g_submittedCount % SubmittedPictures];
  std::lock_guard lock{g_completionMutex};
  picture.number = g_submittedCount;
  picture.submission = submission;
  picture.waitingNanos = 0;
  picture.doneNanos.store(0, std::memory_order_release);
  return g_submittedCount++;
}

void note_picture_done(uint32_t number) noexcept {
  std::lock_guard lock{g_completionMutex};
  auto& picture = g_submitted[number % SubmittedPictures];
  if (picture.number == number) picture.doneNanos.store(now_nanos(), std::memory_order_release);
}

void note_image(uint32_t number, uint64_t showNanos) noexcept {
  collect_seen_images();
  std::lock_guard lock{g_completionMutex};
  auto& image = g_images[number % WindowImages];
  image.showNanos = showNanos;
  image.seenNanos.store(WindowImage::NotYet, std::memory_order_relaxed);
  image.number.store(number, std::memory_order_release);
  g_newestImage = number;
}

void note_image_seen(uint32_t number, uint64_t seenNanos) noexcept {
  std::lock_guard lock{g_completionMutex};
  auto& image = g_images[number % WindowImages];
  if (image.number.load(std::memory_order_acquire) == number) {
    image.seenNanos.store(seenNanos, std::memory_order_release);
  }
}

bool is_picture_done(uint32_t number) noexcept {
  look_at_pictures();
  return g_submitted[number % SubmittedPictures].doneNanos.load(std::memory_order_acquire) != 0;
}

void wait_for_picture(uint32_t number, uint64_t deadlineNanos) noexcept {
  constexpr uint64_t Look = 250'000;
  constexpr uint64_t LastLook = 900'000;
  while (now_nanos() + LastLook < deadlineNanos && !is_picture_done(number)) {
    wait_until(now_nanos() + Look);
  }
  wait_until(deadlineNanos);
}

void look_after_pictures() noexcept {
  constexpr uint64_t Look = 500'000;
  if (g_finishedCount != g_submittedCount && now_nanos() >= g_lastLookNanos + Look) {
    look_at_pictures();
    collect_finished_pictures();
  }
}

uint64_t now_nanos() noexcept {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(PresentClock::now().time_since_epoch()).count());
}

void wait_until(uint64_t deadlineNanos) noexcept {
  if (deadlineNanos == 0) {
    return;
  }
  const PresentClock::time_point deadline{std::chrono::nanoseconds{deadlineNanos}};
  // Spin tail covering the waitable timer's wakeup jitter.
  constexpr auto SpinWindow = std::chrono::microseconds(400);
  auto now = PresentClock::now();
  if (now >= deadline) {
    return;
  }
  const auto timerDeadline = deadline - now > SpinWindow ? deadline - SpinWindow : deadline;
#if defined(_WIN32)
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
  struct HighResolutionTimer {
    HANDLE handle = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                             TIMER_MODIFY_STATE | SYNCHRONIZE);
    ~HighResolutionTimer() {
      if (handle != nullptr) {
        ::CloseHandle(handle);
      }
    }
  };
  static thread_local HighResolutionTimer timer;
  if (timer.handle != nullptr && timerDeadline > now) {
    const auto remaining = std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10000000>>>(
        timerDeadline - now);
    LARGE_INTEGER due{};
    due.QuadPart = -std::max<int64_t>(remaining.count(), 1);
    if (::SetWaitableTimerEx(timer.handle, &due, 0, nullptr, nullptr, nullptr, 0) != FALSE) {
      ::WaitForSingleObject(timer.handle, INFINITE);
    }
  } else
#endif
  {
    std::this_thread::sleep_until(timerDeadline);
  }
  while (PresentClock::now() < deadline) {
#if defined(_WIN32)
    // Spin the last fraction of the wait: yielding the thread here lets the scheduler quantum
    // overshoot the next picture deadline, which reads as a stutter.
    YieldProcessor();
#else
    std::this_thread::yield();
#endif
  }
}

uint64_t guest_write_generation(const void* hostPtr, size_t size) noexcept {
  const auto callback = g_guestWriteGeneration.load(std::memory_order_acquire);
  return callback != nullptr ? callback(hostPtr, size) : AURORA_GUEST_WRITE_UNTRACKED;
}

void notify_guest_write(const void* hostPtr, size_t size) noexcept {
  if (const auto callback = g_guestWriteNotify.load(std::memory_order_acquire)) {
    callback(hostPtr, size);
  }
}
} // namespace aurora::gfx::presentation

namespace {
std::atomic_bool g_skipUnreadyPipelines = true;
} // namespace

void aurora_set_frame_worker_wait_callback(AuroraFrameWorkerWaitCallback callback) {
  aurora::gfx::render_worker::set_producer_wait_callback(callback);
}

void aurora_wait_for_frame_worker() {
  const auto waitStart = std::chrono::steady_clock::now();
  aurora::gfx::render_worker::synchronize();
  const auto waitedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - waitStart)
                            .count();
  if (waitedUs > 0) {
    auto& stats = aurora::gfx::detail::resources().stats;
    stats.totalWorkerWaitUs += static_cast<uint64_t>(waitedUs);
    ++stats.totalWorkerWaits;
  }
}

bool aurora_wait_for_frame_worker_for(uint32_t timeoutMicros) {
  const auto waitStart = std::chrono::steady_clock::now();
  const bool reached = aurora::gfx::render_worker::synchronize_for(std::chrono::microseconds{timeoutMicros});
  const auto waitedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - waitStart)
                            .count();
  if (waitedUs > 0) {
    auto& stats = aurora::gfx::detail::resources().stats;
    stats.totalWorkerWaitUs += static_cast<uint64_t>(waitedUs);
    ++stats.totalWorkerWaits;
  }
  return reached;
}

void aurora_set_present_schedule(uint64_t baseNanos, uint64_t intervalNanos) {
  using namespace aurora::gfx::presentation;
  g_scheduleBaseNanos.store(baseNanos, std::memory_order_release);
  g_scheduleIntervalNanos.store(intervalNanos, std::memory_order_release);
  if (intervalNanos != 0) {
    g_nativeIntervalNanos.store(intervalNanos, std::memory_order_relaxed);
  }
}

bool aurora_display_shows_interpolation() {
  using namespace aurora::gfx::presentation;
  const uint64_t refresh = aurora::window::refresh_period_nanos();
  const uint64_t step = step_nanos();
  return shows_at_once() || refresh == 0 || step == 0 || !is_frame_rate(refresh, step);
}

void aurora_report_producer_paced(bool paced) { aurora::gx::report_producer_paced(paced); }

void aurora_get_present_timing(AuroraPresentTiming* timing) {
  if (timing != nullptr) {
    *timing = aurora::gfx::presentation::snapshot_timing();
  }
}

uint32_t aurora_get_present_history(AuroraPresentSample* samples, uint32_t capacity) {
  return aurora::gfx::presentation::copy_present_history(samples, capacity);
}

uint64_t aurora_get_skipped_interpolation_slots() {
  return aurora::gfx::presentation::g_skippedSlotCount.load(std::memory_order_relaxed);
}

uint64_t aurora_get_admit_refused_interpolation_slots() {
  return aurora::gfx::presentation::g_skippedAdmitCount.load(std::memory_order_relaxed);
}

uint64_t aurora_get_late_interpolation_slots() {
  return aurora::gfx::presentation::g_skippedLateCount.load(std::memory_order_relaxed);
}

bool aurora_get_display_vblank(uint64_t* vblankNanos, uint64_t* periodNanos) {
  const auto grid = aurora::gfx::presentation::display_vblank_grid();
  if (!grid || vblankNanos == nullptr || periodNanos == nullptr) {
    return false;
  }
  *vblankNanos = grid->vblankNanos;
  *periodNanos = grid->periodNanos;
  return true;
}

void aurora_set_skip_unready_pipelines(bool enabled) {
  g_skipUnreadyPipelines.store(enabled, std::memory_order_release);
  AuroraSetDrawsBlocking(!enabled);
}

bool aurora_get_skip_unready_pipelines() { return g_skipUnreadyPipelines.load(std::memory_order_acquire); }

uint32_t aurora_get_queued_pipeline_count() { return aurora_get_stats()->queuedPipelines; }

void aurora_set_disable_copy_filter(bool disabled) { aurora::g_config.disableCopyFilter = disabled; }

bool aurora_get_disable_copy_filter() { return aurora::g_config.disableCopyFilter; }

void aurora_set_guest_write_hooks(AuroraGuestWriteGenerationCallback generation,
                                  AuroraGuestWriteNotifyCallback notify) {
  aurora::gfx::presentation::g_guestWriteGeneration.store(generation, std::memory_order_release);
  aurora::gfx::presentation::g_guestWriteNotify.store(notify, std::memory_order_release);
}

void aurora_set_frame_interpolation_fps(uint32_t targetFps) {
  aurora::gx::set_frame_interpolation_fps(targetFps);
  aurora::gfx::presentation::reset_picture_budget();
}

void aurora_set_pane_handover(bool enabled) { aurora::gx::enable_pane_handover(enabled); }

void aurora_set_frame_interpolation_ahead(float steps) {
  aurora::gfx::presentation::g_picturesAhead.store(std::clamp(steps, 0.f, 1.f), std::memory_order_relaxed);
}

uint32_t aurora_get_interpolated_picture_rate() {
  using namespace aurora::gfx::presentation;
  constexpr uint64_t Second = 1'000'000'000;
  // Once: the render worker may change it at any time.
  const uint32_t stride = g_pictureBudget.stride();
  if (stride == 0 || !blends_pictures()) {
    return 0;
  }
  const uint64_t refresh = shows_at_once() ? 0 : aurora::window::refresh_period_nanos();
  const uint64_t step = step_nanos();
  const uint64_t shown = std::max(std::max(wanted_spacing(step), refresh) * stride,
                                  step / (aurora::gfx::PictureClock::MostPictures - 1));
  if (shown == 0) return 0;
  return static_cast<uint32_t>((Second + shown / 2) / shown);
}

void aurora_get_picture_timing(AuroraPictureTiming* timing) {
  using namespace aurora::gfx::presentation;
  if (timing == nullptr) {
    return;
  }
  *timing = {
      .delayMs = static_cast<float>(g_pictureDelay.load(std::memory_order_relaxed) / 1e6),
      .preparationMs = static_cast<float>(g_preparation.nanos()) / 1e6f,
      .pictureWorkMs = static_cast<float>(g_pictureWork.nanos()) / 1e6f,
      .stalls = g_pictureStalls.load(std::memory_order_relaxed),
      .stride = g_pictureBudget.stride(),
  };
}

uint32_t aurora_get_frame_interpolation_fps() { return aurora::gx::frame_interpolation_fps(); }

void aurora_get_frame_interpolation_diagnostics(AuroraFrameInterpolationDiagnostics* diagnostics) {
  if (diagnostics != nullptr) {
    aurora::gx::get_frame_interpolation_diagnostics(*diagnostics);
  }
}
