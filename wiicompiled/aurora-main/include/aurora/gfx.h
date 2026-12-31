#ifndef AURORA_GFX_H
#define AURORA_GFX_H

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>

extern "C" {
#else
#include "stddef.h"
#include "stdint.h"
#endif

#if !defined(NDEBUG) && !defined(AURORA_GFX_DEBUG_GROUPS)
#define AURORA_GFX_DEBUG_GROUPS
#endif

void push_debug_group(const char* label);
void pop_debug_group();

typedef struct {
  uint32_t queuedPipelines;
  uint32_t createdPipelines;
  uint32_t drawCallCount;
  uint32_t mergedDrawCallCount;
  uint32_t lastVertSize;
  uint32_t lastUniformSize;
  uint32_t lastIndexSize;
  uint32_t lastStorageSize;
  uint32_t lastTextureUploadSize;
  uint32_t presentedFrameCount;
  uint32_t interpolatedFrameCount;
  // Texture uploads that did not fit the staging region and had to be streamed through a
  // transient buffer of their own. Cumulative since init, so a screen that bursts them once is
  // still visible to a low-frequency sampler: read the delta between samples, not the value.
  uint64_t totalSpilledUploads;
  uint64_t totalSpilledBytes;
  // How much the emulated CPU spends stalled inside the renderer, and the EFB texture copies that
  // usually cause it (each one can force a mid-frame submit and a wait for the frame worker).
  // Cumulative since init, so the delta between two coarse samples is what matters.
  uint64_t totalWorkerWaitUs;
  uint64_t totalWorkerWaits;
  uint64_t totalTexCopies;
  uint64_t totalPersistentTexCopies;
  // Wall time the EFB->texture copy resolves spent on the thread that issued them (the emulated CPU
  // thread), so it looks like emulated work from the outside.
  uint64_t totalCopyResolveUs;
  // FIFO drains: each one decodes a batch of GX commands on the calling thread and lets the current
  // frame be sealed/encoded, so a screen that forces many per frame pays for all of them serially.
  uint64_t totalFifoDrains;
  uint64_t totalFifoDrainUs;
  // Raw bridge draws (menu/HUD g3d). Each grabs renderer_gpu_mutex to push vertices and record the
  // draw, so when the async frame worker holds that lock to seal/encode, the producing thread blocks
  // here. A screen with hundreds of draws/frame can serialise entirely behind the worker.
  uint64_t totalRawDrawLockUs;
  uint64_t totalRawDraws;
  // Full guarded region of a raw draw (lock held through push_verts + record). Subtracting the
  // lock-wait above isolates the recording work from lock contention.
  uint64_t totalRawDrawUs;
  // EFB->RAM read-backs the guest demanded. Each one finishes the frame still being recorded on the
  // producer thread (mid-frame submit, wait for the frame worker, resume), so a few per frame is a
  // large stall even though it looks like emulated-CPU time from the outside.
  uint64_t totalEfbReadbacks;
  uint64_t totalEfbReadbackUs;
  // Writes that hit a null staging base (an abort whose re-map failed, or memory pressure on
  // the shared Xbox CPU/GPU heap): texture uploads spill to CPU memory and vertex/uniform/
  // index/storage pushes spill to an owned buffer, so that data may not reach the GPU copy.
  // Non-zero means writes were kept out of a null pointer - the old failure mode was a hard
  // access violation here.
  uint64_t totalNullMapWrites;
} AuroraStats;

typedef struct {
  uint64_t totalPresentCount;
  uint32_t sampleCount;
  double framesPerSecond;
  double averageFrameTimeMs;
  double p95FrameTimeMs;
  double jitterMs;
  // framesPerSecond with duplicated presentation slots scaled out: the rate of frames that
  // carried new motion.
  double effectiveFramesPerSecond;
} AuroraPresentTiming;

// Free bytes left in the app's memory budget (GlobalMemoryStatusEx ullAvailPhys). On Xbox UWP this
// is the remaining app target, so it reads as the margin before the OS/allocator starts failing.
uint64_t aurora_available_physical_memory();

typedef struct {
  // steady_clock time of the present, in nanoseconds.
  uint64_t presentedAtNanos;
  // Time since the previous present.
  float intervalMs;
  // How long acquiring and presenting the surface blocked (display queue full or GPU behind).
  float waitMs;
  // Present time minus the latest time it was meant for (0 when it had none); positive means late.
  float lateMs;
  // That latest time minus the time all its GPU work was submitted; negative means it was ready too late.
  float slackMs;
  // How far past the time it was held back until the pacing wait woke up.
  float wakeLateMs;
  // One of a frame's pictures before its last, which is the frame itself.
  uint8_t interpolated;
  uint8_t duplicated;
  // Of waitMs, how long acquiring the surface texture blocked.
  float acquireMs;
  // When the Present call was made (steady clock, 0 if unknown).
  uint64_t presentCallNanos;
  // When acquiring the surface texture started (steady clock, 0 if unknown).
  uint64_t acquireStartNanos;
  // When the image should be seen (0 if unpaced).
  uint64_t contentNanos;
} AuroraPresentSample;

const AuroraStats* aurora_get_stats();
// mkw100: how full the fullest geometry buffer was in the last encoded frame, 0 to 1.
float aurora_get_frame_buffer_use();
float aurora_get_fps();
void aurora_get_present_timing(AuroraPresentTiming* timing);
// Copies up to `capacity` of the most recent presents, oldest first; returns how many were copied.
uint32_t aurora_get_present_history(AuroraPresentSample* samples, uint32_t capacity);
// Pictures of the interpolation that were left out since startup.
uint64_t aurora_get_skipped_interpolation_slots();
// Of those, the ones left out because the display's queue was full, and those that were too late.
uint64_t aurora_get_admit_refused_interpolation_slots();
uint64_t aurora_get_late_interpolation_slots();
// A vblank time (may lie ahead) and the refresh period of the window's display, steady clock ns, as
// reported right now. False where there is no report.
bool aurora_get_display_vblank(uint64_t* vblankNanos, uint64_t* periodNanos);

// mkw100: the functions that our patches add are there (runtime/include/aurora_extras.h).
#define AURORA_MKW100 1
// mkw100: race recording (lib/gfx/capture.cpp). The finished picture of a frame, without the overlay, in memory:
// NV12, BT.709 with the video range (16 to 235).
typedef struct {
  const uint8_t* data; // height rows of luma, then height / 2 rows of chroma pairs; NULL if it could not be copied
  uint32_t stride;     // bytes from one row to the next, in both
  uint32_t width;      // even, and the same for a whole series
  uint32_t height;
  uint64_t stamp;      // as given to aurora_capture_frame
} AuroraCapturedFrame;
// Called once for every captured frame, in order, on the render thread. Taking long in it holds the game back.
typedef void (*AuroraCaptureCallback)(const AuroraCapturedFrame* frame, void* user);
// Starts a series: pictures as large as the game's picture is drawn or shown at the first one, whichever is more,
// at most maxWidth x maxHeight.
void aurora_begin_capture(AuroraCaptureCallback callback, void* user, uint32_t maxWidth, uint32_t maxHeight);
// The next frame that ends is captured.
void aurora_capture_frame(uint64_t stamp);
// Any thread: keeps the callbacks coming while no more frames are drawn.
void aurora_poll_captures();

// Interpolation health: the per-frame fields describe the last frame, the counters accumulate
// since it was configured.
typedef struct {
  // As set.
  uint32_t targetFps;
  // Pictures planned for the last frame.
  uint32_t pictures;
  uint32_t candidates;
  uint32_t matchable;
  uint32_t matches;
  // Matched transforms the motion gate rejected; their draws repeat the end pose in every picture.
  uint32_t frozen;
  // Of those: moved past the teleport distance even after removing camera rotation, or turned with
  // the whole view. The rest had malformed matrices (non-finite, or collapsed to a point).
  uint32_t frozenMoved;
  uint32_t frozenTurned;
  // Matched transforms interpolated along the camera-rotation arc.
  uint32_t rotationCompensated;
  // Parts that turned more than 90 degrees, like wheels at speed, and are shown turning.
  uint32_t spinning;
  // Draws whose textures, lights or colours change between the frames.
  uint32_t changed;
  // 2D draws that move.
  uint32_t flat;
  // Draws found again by where their matrix is in memory.
  uint32_t placed;
  // Draws without a predecessor, moved along with what is next to them or with the camera.
  uint32_t carried;
  // Quads of objects, that is particles, that move from where they were, and those that are new.
  uint32_t particles;
  uint32_t newParticles;
  uint64_t framesSealed;
  uint64_t framesLowMatch;
  // Frames the guest completed late.
  uint64_t framesLate;
  // Views whose camera was put elsewhere.
  uint64_t cuts;
} AuroraFrameInterpolationDiagnostics;

void aurora_get_frame_interpolation_diagnostics(AuroraFrameInterpolationDiagnostics* diagnostics);

// Shows pictures between consecutive 60 Hz logical frames, with their transforms blended for the moment each one is
// seen. `targetFps` is 0 (off), AURORA_INTERPOLATION_DISPLAY_RATE or the wanted rate from 61 to 1000. Guest simulation
// and VI timing are unchanged.
#define AURORA_INTERPOLATION_DISPLAY_RATE 1
void aurora_set_frame_interpolation_fps(uint32_t targetFps);
uint32_t aurora_get_frame_interpolation_fps();
// Shows everything where it is about to be, by this part of a step from one frame to the next, up to a whole one. The
// pictures come that much closer to what the game is doing, but things that suddenly change their direction overshoot.
void aurora_set_frame_interpolation_ahead(float steps);
// opt in for rotating panes that exchange textures as they turn.
void aurora_set_pane_handover(bool enabled);
// Pictures per second this gives at the moment, 0 while the frames are shown as they are.
uint32_t aurora_get_interpolated_picture_rate();
typedef struct {
  // From the completion of a frame until it is shown, on average.
  float delayMs;
  // What that has to allow for: preparing a frame's first picture, and the graphics card's work for a picture.
  float preparationMs;
  float pictureWorkMs;
  // How often the playback had to wait for the game, since the start.
  uint64_t stalls;
  // At every how many refreshes there is a picture: usually 1, more while the computer can't keep up, 0 while none are
  // made.
  uint32_t stride;
} AuroraPictureTiming;
void aurora_get_picture_timing(AuroraPictureTiming* timing);

// When enabled, draws whose pipeline is still compiling are skipped instead of stalling.
void aurora_set_skip_unready_pipelines(bool enabled);
bool aurora_get_skip_unready_pipelines();
uint32_t aurora_get_queued_pipeline_count();
// True when prewarm compilation is parked for lack of memory (the queued pipelines will compile on
// demand); false while compiles are actively running. See aurora_get_queued_pipeline_count.
bool aurora_get_prewarm_parked();

// Controls whether display copies bypass the vertical copy filter.
void aurora_set_disable_copy_filter(bool disabled);
bool aurora_get_disable_copy_filter();

// Guest-RAM write tracking. `generation` changes whenever guest RAM covering a host range was
// written (or returns AURORA_GUEST_WRITE_UNTRACKED); `notify` reports writes aurora made itself.
#define AURORA_GUEST_WRITE_UNTRACKED UINT64_MAX
typedef uint64_t (*AuroraGuestWriteGenerationCallback)(const void* hostPtr, size_t size);
typedef void (*AuroraGuestWriteNotifyCallback)(const void* hostPtr, size_t size);
void aurora_set_guest_write_hooks(AuroraGuestWriteGenerationCallback generation,
                                  AuroraGuestWriteNotifyCallback notify);

void aurora_enable_vsync(bool enabled);

#ifdef __cplusplus
}
#endif

#endif
