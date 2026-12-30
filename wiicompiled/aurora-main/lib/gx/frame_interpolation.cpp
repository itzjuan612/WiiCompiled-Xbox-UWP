#include "frame_interpolation.hpp"

#include "../internal.hpp"
#include "aurora/aurora.h"
#include "aurora/gfx.h"
#include "../gfx/recording.hpp"
#include "scene_motion.hpp"
#include "turning_drum.hpp"

// Guest matrices really do carry NaN/Inf, and the isfinite guards here keep them
// out of the MatchEdge sort. Needs -fno-finite-math-only (see runtime/CMakeLists.txt).
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
#error "frame_interpolation.cpp must be compiled with -fno-finite-math-only; its NaN filtering is load-bearing for memory safety (see comment above)."
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

namespace aurora::gx {
namespace detail {
std::atomic_uint32_t g_frameInterpolationFps{0};
std::atomic_bool g_frameInterpolationRecording{false};
} // namespace detail

thread_local std::span<const uint32_t> g_blendedBlocks;
thread_local std::span<const uint32_t> g_blendedVertices;
thread_local std::span<const WGPUBindGroup> g_blendedTextures;

namespace {
// Diagnostics for aurora_get_frame_interpolation_diagnostics. Individually atomic:
// one writer, and a torn read is harmless for an overlay.
std::atomic_uint32_t s_diagCandidates{0};
std::atomic_uint32_t s_diagMatchable{0};
std::atomic_uint32_t s_diagMatches{0};
// Matched draws whose pair the motion gate rejected, so every picture repeats their end pose.
std::atomic_uint32_t s_diagFrozen{0};
std::atomic_uint32_t s_diagFrozenMoved{0};
std::atomic_uint32_t s_diagFrozenTurned{0};
// Matched draws interpolated along the camera-rotation arc.
std::atomic_uint32_t s_diagArc{0};
// Parts blended along a turn of more than 90 degrees.
std::atomic_uint32_t s_diagSpinning{0};
// Draws whose textures, lights or colours change as well.
std::atomic_uint32_t s_diagChanged{0};
// 2D draws that move, draws found by the place of their matrix, and draws without a predecessor that move along with
// what is around them.
std::atomic_uint32_t s_diagFlat{0};
std::atomic_uint32_t s_diagPlaced{0};
std::atomic_uint32_t s_diagCarried{0};
// Particles that move, and those that are new.
std::atomic_uint32_t s_diagQuads{0};
std::atomic_uint32_t s_diagNewQuads{0};
std::atomic_uint64_t s_diagCuts{0};
std::atomic_uint32_t s_diagPictures{0};
std::atomic_uint64_t s_diagFramesSealed{0};
std::atomic_uint64_t s_diagFramesLowMatch{0};
std::atomic_uint64_t s_diagFramesLate{0};
// Persistent worker pool for the per-draw interpolation tasks. libc++ has no
// parallel execution policies, so without it the seal loop runs serially. Leaked.
class InterpolationWorkerPool {
public:
  static InterpolationWorkerPool& instance() {
    static InterpolationWorkerPool* pool = new InterpolationWorkerPool();
    return *pool;
  }

  // Runs fn(index) for every index in [0, count). Returns once every index has
  // been processed. Not reentrant; only the producer/seal thread dispatches.
  template <typename Fn>
  void run(size_t count, const Fn& fn) {
    if (count == 0) {
      return;
    }
    if (m_workers.empty()) {
      for (size_t i = 0; i < count; ++i) {
        fn(i);
      }
      return;
    }
    {
      // Job state and the generation bump publish under one lock, so a late worker
      // can never observe a half-written job.
      std::lock_guard lock(m_mutex);
      m_invoke = [&fn](size_t index) { fn(index); };
      m_count.store(count, std::memory_order_relaxed);
      m_next.store(0, std::memory_order_relaxed);
      m_remaining.store(count, std::memory_order_relaxed);
      ++m_generation;
    }
    m_wake.notify_all();
    consume();
    // Wait for stragglers to leave consume() entirely, not just finish their chunks,
    // so the next dispatch can safely reset the shared counters.
    while (m_remaining.load(std::memory_order_acquire) != 0 ||
           m_active.load(std::memory_order_acquire) != 0) {
      std::this_thread::yield();
    }
    m_invoke = nullptr;
  }

private:
  static constexpr size_t kChunk = 16;

  InterpolationWorkerPool() {
    const unsigned hardware = std::thread::hardware_concurrency();
    // The caller helps too. Cap the helpers: tasks are short memcpy+math, so dispatch
    // overhead and memory bandwidth dominate past a few threads.
    const unsigned helpers = hardware > 2 ? std::min(hardware - 1, 6u) : 0;
    m_workers.reserve(helpers);
    for (unsigned i = 0; i < helpers; ++i) {
      m_workers.emplace_back([this] { worker_loop(); });
    }
  }

  void consume() {
    const size_t count = m_count.load(std::memory_order_relaxed);
    while (true) {
      const size_t begin = m_next.fetch_add(kChunk, std::memory_order_relaxed);
      if (begin >= count) {
        return;
      }
      const size_t end = std::min(begin + kChunk, count);
      for (size_t index = begin; index < end; ++index) {
        m_invoke(index);
      }
      m_remaining.fetch_sub(end - begin, std::memory_order_release);
    }
  }

  void worker_loop() {
    uint64_t seenGeneration = 0;
    while (true) {
      {
        std::unique_lock lock(m_mutex);
        m_wake.wait(lock, [&] { return m_generation != seenGeneration; });
        seenGeneration = m_generation;
        // Counted under the mutex: when the dispatcher sees m_active == 0 every worker is
        // parked or has not read the current generation, so a counter reset is safe.
        m_active.fetch_add(1, std::memory_order_relaxed);
      }
      consume();
      m_active.fetch_sub(1, std::memory_order_release);
    }
  }

  std::vector<std::thread> m_workers;
  std::mutex m_mutex;
  std::condition_variable m_wake;
  uint64_t m_generation = 0;
  std::function<void(size_t)> m_invoke;
  std::atomic_size_t m_count{0};
  std::atomic_size_t m_next{0};
  std::atomic_size_t m_remaining{0};
  std::atomic_size_t m_active{0};
};
struct FrameTransformSnapshot {
  Mat4x4<float> projection{};
  HashType viewportIdentity = 0;
  Mat3x4<float> position{};
  Mat3x4<float> normal{};
  uint16_t usedMatrixMask = 1;
  struct IndexedMatrices {
    std::array<Mat3x4<float>, MaxPnMtx> position{};
    std::array<Mat3x4<float>, MaxPnMtx> normal{};
    // Content hash of each used slot's position/normal pair. A mesh split across draws
    // repeats bone matrices byte for byte, so the seal can pair slots across draws.
    std::array<HashType, MaxPnMtx> slotHash{};
  };
  std::unique_ptr<IndexedMatrices> indexedMatrices;
};

struct FrameTransformEntry {
  FrameInterpolationDrawIdentity identity;
  FrameTransformSnapshot transform;
  // Constant-velocity prediction of a non-indexed transform, so repeated meshes match
  // on where they will be. Not for indexed draws: PNMTXIDX slot identity pairs those.
  Mat3x4<float> predictedPosition{};
  bool hasPrediction = false;
  // Where its (first) matrix was loaded from, 0 if that is not known, and how many draws used it before.
  uint64_t source = 0;
  uint32_t sourceDraw = 0;
  bool flat = false;
  bool owned = false;
  // The guest keeps a picture of it.
  bool kept = false;
  // The draw's vertices with those merged into it, and whether it takes part in the vote on the camera's movement.
  uint32_t vertices = 0;
  bool solid = false;
  WGPUBindGroup textures = nullptr;
};

struct Quaternion {
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  float w = 1.0f;
};

// The uniform block of a recorded draw.
struct RecordedBlock {
  // In RecordedBlocks::bytes, and in the frame's staging.
  uint32_t offset = 0;
  uint32_t stagedOffset = 0;
  uint32_t size = 0;
  uint16_t projectionOffset = 0;
  uint16_t positionOffset = 0;
  uint16_t normalOffset = 0;
  uint16_t currentMatrix = 0;
  // In RecordedBlocks::fields, and the first of its steps in RecordedBlocks::textureSteps.
  uint32_t fields = 0;
  uint32_t textureSteps = 0;
  // Its quads, if they belong to objects, in RecordedBlocks::quads, and their vertices in RecordedBlocks::vertices and
  // in the frame's staging.
  uint32_t firstQuad = 0;
  uint32_t quads = 0;
  uint32_t vertices = 0;
  uint32_t stagedVertices = 0;
  uint32_t vertexStride = 0;
};

// The corners of a quad as the camera sees them.
using Corners = std::array<std::array<float, 3>, 4>;

struct RecordedQuad {
  // Of its object and the view.
  HashType key = 0;
  uint32_t draw = 0;
  Corners corners{};
};

// The blocks of a frame's draws, number for number like their transforms. In ordinary memory: the frame's staging is
// write-combined and very slow to read.
struct RecordedBlocks {
  std::vector<RecordedBlock> draws;
  ByteBuffer bytes;
  std::vector<BlendedFields> fields;
  // NaN where the draw has no known predecessor.
  std::vector<float> textureSteps;
  std::vector<RecordedQuad> quads;
  ByteBuffer vertices;

  void clear() noexcept {
    draws.clear();
    bytes.clear();
    fields.clear();
    textureSteps.clear();
    quads.clear();
    vertices.clear();
  }
  std::span<float> steps_of(const RecordedBlock& block) {
    return std::span{textureSteps}.subspan(block.textureSteps,
                                           fields[block.fields].textureMatricesUsed * FieldBlender::StepsPerMatrix);
  }
};

std::vector<FrameTransformEntry> s_previousFrameTransforms;
std::vector<FrameTransformEntry> s_currentFrameTransforms;
// first unprotected draw still in the framebuffer.
size_t s_firstSinceCopy = 0;
bool s_needsNativePose = false;
std::atomic_bool s_paneHandover{false};
std::unordered_map<HashType, std::vector<size_t>> s_previousTransformIndices;
std::unordered_map<HashType, std::vector<size_t>> s_currentTransformIndices;
std::unordered_map<HashType, std::vector<size_t>> s_previousStableTransformIndices;
std::unordered_map<HashType, std::vector<size_t>> s_currentStableTransformIndices;

// Free list for the indexed-matrix snapshots; per-draw heap allocation was the
// hottest cost in this path. Unused slots keep stale data, consumers mask first.
std::vector<std::unique_ptr<FrameTransformSnapshot::IndexedMatrices>> s_indexedMatricesPool;
constexpr size_t kMaximumPooledIndexedMatrices = 4096;

std::unique_ptr<FrameTransformSnapshot::IndexedMatrices> acquire_indexed_matrices() {
  if (s_indexedMatricesPool.empty()) {
    return std::make_unique<FrameTransformSnapshot::IndexedMatrices>();
  }
  auto block = std::move(s_indexedMatricesPool.back());
  s_indexedMatricesPool.pop_back();
  return block;
}

void recycle_transform_entries(std::vector<FrameTransformEntry>& entries) noexcept {
  for (auto& entry : entries) {
    if (entry.transform.indexedMatrices &&
        s_indexedMatricesPool.size() < kMaximumPooledIndexedMatrices) {
      s_indexedMatricesPool.push_back(std::move(entry.transform.indexedMatrices));
    }
  }
  entries.clear();
}

// The blocks of the frame being recorded, and those of the one before.
RecordedBlocks s_blocks;
RecordedBlocks s_previousBlocks;

// Hands the frame that just sealed to the next frame's matching and returns
// the retiring one's matrix blocks to the pool.
void retire_frame_transforms() noexcept {
  s_previousFrameTransforms.swap(s_currentFrameTransforms);
  recycle_transform_entries(s_currentFrameTransforms);
  std::swap(s_previousBlocks, s_blocks);
}

// clear() destroys every node, so empty the vectors in place and let a stable scene
// reuse them. Fall back to a real clear once the map outgrows the live set.
void clear_index_map_keep_nodes(std::unordered_map<HashType, std::vector<size_t>>& map,
                                size_t liveEntries) {
  if (map.size() > liveEntries + 256) {
    map.clear();
    return;
  }
  for (auto& entry : map) {
    entry.second.clear();
  }
}
uint32_t s_perspectiveCandidates = 0;
// Candidates that also existed last frame. Freshly spawned effects have no partner
// by definition, so counting them measured spawn churn instead of matcher health.
uint32_t s_perspectiveMatchable = 0;
uint32_t s_perspectiveMatches = 0;
uint32_t s_previousInterpolationFps = 0;

constexpr float kMinimumScale = 1.0e-5f;
// Within one retrace. See maximum_translation.
constexpr float kMaximumTranslationPerRetrace = 1500.0f;
uint32_t s_stepRetraces = 1;

// The same for the 2D layers, whose screen is 608 to 832 units wide.
constexpr float kMaximumFlatTranslationPerRetrace = 160.0f;

// How far something can have gone since the previous frame. What went further was put elsewhere.
float maximum_translation(bool flat = false) noexcept {
  return (flat ? kMaximumFlatTranslationPerRetrace : kMaximumTranslationPerRetrace) *
         static_cast<float>(s_stepRetraces);
}
// Cosines of half the angle between two rotations: 90 degrees, from where on a part counts as spinning, and 168, from
// where on there is no telling which way it went.
constexpr float kMinimumQuaternionDot = 0.70710678f;
constexpr float kMinimumSpinDot = 0.10452846f;
// Up to this one (52 degrees) the straight way between two quaternions is as good as the arc.
constexpr float kStraightQuaternionDot = 0.9f;
constexpr size_t kNoPreparedPair = std::numeric_limits<size_t>::max();

HashType combine_identity(HashType first, HashType second) noexcept {
  return xxh3_hash(second, first);
}

HashType stable_identity(const FrameInterpolationDrawIdentity& identity) noexcept {
  return combine_identity(combine_identity(identity.pipeline, identity.texture),
                          identity.matrixTopology);
}

float dot3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

std::array<float, 3> cross3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
  return {
      a[1] * b[2] - a[2] * b[1],
      a[2] * b[0] - a[0] * b[2],
      a[0] * b[1] - a[1] * b[0],
  };
}

Quaternion quaternion_from_rotation(const std::array<std::array<float, 3>, 3>& m) noexcept {
  Quaternion q;
  const float trace = m[0][0] + m[1][1] + m[2][2];
  if (trace > 0.0f) {
    const float s = std::sqrt(trace + 1.0f) * 2.0f;
    q.w = 0.25f * s;
    q.x = (m[2][1] - m[1][2]) / s;
    q.y = (m[0][2] - m[2][0]) / s;
    q.z = (m[1][0] - m[0][1]) / s;
  } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
    const float s = std::sqrt(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2.0f;
    q.w = (m[2][1] - m[1][2]) / s;
    q.x = 0.25f * s;
    q.y = (m[0][1] + m[1][0]) / s;
    q.z = (m[0][2] + m[2][0]) / s;
  } else if (m[1][1] > m[2][2]) {
    const float s = std::sqrt(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2.0f;
    q.w = (m[0][2] - m[2][0]) / s;
    q.x = (m[0][1] + m[1][0]) / s;
    q.y = 0.25f * s;
    q.z = (m[1][2] + m[2][1]) / s;
  } else {
    const float s = std::sqrt(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2.0f;
    q.w = (m[1][0] - m[0][1]) / s;
    q.x = (m[0][2] + m[2][0]) / s;
    q.y = (m[1][2] + m[2][1]) / s;
    q.z = 0.25f * s;
  }
  return q;
}

bool decompose_affine(const Mat3x4<float>& matrix, std::array<std::array<float, 3>, 3>& rotation,
                      std::array<float, 3>& scale, std::array<float, 3>& translation,
                      Quaternion& quaternion) noexcept {
  const std::array<Vec4<float>, 3> rows{matrix.m0, matrix.m1, matrix.m2};
  // V*T*R*S puts non-uniform model scale on the columns, so scale must be read off the
  // columns; row extraction misreads R*S as shear whenever the rotation tilts an axis.
  for (size_t row = 0; row < 3; ++row) {
    translation[row] = rows[row].w();
    if (!std::isfinite(translation[row])) {
      return false;
    }
  }
  for (size_t column = 0; column < 3; ++column) {
    const float x = rows[0][column];
    const float y = rows[1][column];
    const float z = rows[2][column];
    scale[column] = std::sqrt(x * x + y * y + z * z);
    if (!std::isfinite(scale[column]) || scale[column] < kMinimumScale) {
      return false;
    }
    rotation[0][column] = x / scale[column];
    rotation[1][column] = y / scale[column];
    rotation[2][column] = z / scale[column];
  }

  const auto rotationColumn = [&rotation](size_t column) noexcept {
    return std::array<float, 3>{rotation[0][column], rotation[1][column], rotation[2][column]};
  };
  if (std::abs(dot3(rotationColumn(0), rotationColumn(1))) > 0.05f ||
      std::abs(dot3(rotationColumn(0), rotationColumn(2))) > 0.05f ||
      std::abs(dot3(rotationColumn(1), rotationColumn(2))) > 0.05f) {
    return false;
  }

  const float determinant = dot3(rotation[0], cross3(rotation[1], rotation[2]));
  if (!std::isfinite(determinant) || std::abs(std::abs(determinant) - 1.0f) > 0.1f) {
    return false;
  }
  if (determinant < 0.0f) {
    scale[0] = -scale[0];
    for (size_t row = 0; row < 3; ++row) {
      rotation[row][0] = -rotation[row][0];
    }
  }

  quaternion = quaternion_from_rotation(rotation);
  return std::isfinite(quaternion.x) && std::isfinite(quaternion.y) && std::isfinite(quaternion.z) &&
         std::isfinite(quaternion.w);
}

std::array<std::array<float, 3>, 3> rotation_from_quaternion(const Quaternion& q) noexcept {
  const float xx = q.x * q.x;
  const float yy = q.y * q.y;
  const float zz = q.z * q.z;
  const float xy = q.x * q.y;
  const float xz = q.x * q.z;
  const float yz = q.y * q.z;
  const float wx = q.w * q.x;
  const float wy = q.w * q.y;
  const float wz = q.w * q.z;
  return {{
      {{1.0f - 2.0f * (yy + zz), 2.0f * (xy - wz), 2.0f * (xz + wy)}},
      {{2.0f * (xy + wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz - wx)}},
      {{2.0f * (xz - wy), 2.0f * (yz + wx), 1.0f - 2.0f * (xx + yy)}},
  }};
}

using Rotation3 = std::array<std::array<float, 3>, 3>;

// Translation change left over once the rotation change between two transforms is taken out:
// residual = t_cur - (R_cur * R_prev^T) * t_prev. Model-view matrices bake in the camera, so a
// static object far from a turning camera sweeps a long way in view space (distance times the turn
// angle) while its residual is only the camera's own movement. `delta` receives R_cur * R_prev^T.
float rotation_compensated_residual(const Rotation3& previousRotation, const Rotation3& currentRotation,
                                    const std::array<float, 3>& previousTranslation,
                                    const std::array<float, 3>& currentTranslation, Quaternion& delta,
                                    std::array<float, 3>& residual) noexcept {
  Rotation3 deltaRotation{};
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 3; ++column) {
      deltaRotation[row][column] = currentRotation[row][0] * previousRotation[column][0] +
                                   currentRotation[row][1] * previousRotation[column][1] +
                                   currentRotation[row][2] * previousRotation[column][2];
    }
  }
  // decompose_affine flips each side's first column independently for a mirrored matrix, so a
  // handedness change between frames leaves an improper delta with no meaningful rotation.
  const float determinant = dot3(deltaRotation[0], cross3(deltaRotation[1], deltaRotation[2]));
  if (!std::isfinite(determinant) || determinant <= 0.0f) {
    return std::numeric_limits<float>::infinity();
  }
  delta = quaternion_from_rotation(deltaRotation);
  const float length = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z + delta.w * delta.w);
  if (!std::isfinite(length) || length < kMinimumScale) {
    return std::numeric_limits<float>::infinity();
  }
  const float sign = delta.w < 0.0f ? -1.0f : 1.0f;
  delta = {delta.x * sign / length, delta.y * sign / length, delta.z * sign / length, delta.w * sign / length};
  // Measure the residual with the normalized rotation the arc evaluation uses, not the slightly
  // non-orthogonal matrix, so the arc lands exactly on the current translation at weight 1.
  const Rotation3 rotation = rotation_from_quaternion(delta);
  float squared = 0.0f;
  for (size_t row = 0; row < 3; ++row) {
    const float rotated = rotation[row][0] * previousTranslation[0] + rotation[row][1] * previousTranslation[1] +
                          rotation[row][2] * previousTranslation[2];
    residual[row] = currentTranslation[row] - rotated;
    squared += residual[row] * residual[row];
  }
  return squared;
}

// The plain gate on the translation change. Draw matching keeps using it: candidates are ranked by
// raw distance, so letting a camera sweep through there could pair the wrong identical instance.
bool within_raw_motion_gate(const Mat3x4<float>& previous, const Mat3x4<float>& current) noexcept {
  const float dx = current.m0.w() - previous.m0.w();
  const float dy = current.m1.w() - previous.m1.w();
  const float dz = current.m2.w() - previous.m2.w();
  return dx * dx + dy * dy + dz * dz <= maximum_translation() * maximum_translation();
}

// At least two axes keep a usable scale: a flattened matrix (a shadow projected onto the ground)
// still blends sensibly, while one collapsed to a point (an object hidden by zero scale) must snap.
bool blendable_degenerate(const Mat3x4<float>& matrix) noexcept {
  const std::array<Vec4<float>, 3> rows{matrix.m0, matrix.m1, matrix.m2};
  int usable = 0;
  for (size_t column = 0; column < 3; ++column) {
    const float x = rows[0][column];
    const float y = rows[1][column];
    const float z = rows[2][column];
    const float scale = std::sqrt(x * x + y * y + z * z);
    usable += std::isfinite(scale) && scale >= kMinimumScale ? 1 : 0;
  }
  return usable >= 2;
}

// The teleport gate: a pair is interpolable when either its raw translation change or its
// rotation-compensated one stays under maximum_translation(). Without the compensation, every
// distant object froze into duplicate frames whenever the camera turned quickly.
bool within_motion_gate(const Mat3x4<float>& previous, const Mat3x4<float>& current) noexcept {
  const float gate = maximum_translation() * maximum_translation();
  const float dx = current.m0.w() - previous.m0.w();
  const float dy = current.m1.w() - previous.m1.w();
  const float dz = current.m2.w() - previous.m2.w();
  const float raw = dx * dx + dy * dy + dz * dz;
  if (raw <= gate) {
    return true;
  }
  if (!std::isfinite(raw)) {
    return false;
  }
  Rotation3 previousRotation{};
  Rotation3 currentRotation{};
  std::array<float, 3> previousScale{};
  std::array<float, 3> currentScale{};
  std::array<float, 3> previousTranslation{};
  std::array<float, 3> currentTranslation{};
  Quaternion previousQuaternion{};
  Quaternion currentQuaternion{};
  if (!decompose_affine(previous, previousRotation, previousScale, previousTranslation, previousQuaternion) ||
      !decompose_affine(current, currentRotation, currentScale, currentTranslation, currentQuaternion)) {
    return false;
  }
  Quaternion delta{};
  std::array<float, 3> residual{};
  const float compensated = rotation_compensated_residual(previousRotation, currentRotation, previousTranslation,
                                                          currentTranslation, delta, residual);
  return compensated <= gate;
}

struct PreparedAffinePair {
  Mat3x4<float> previous{};
  Mat3x4<float> current{};
  std::array<float, 3> previousScale{};
  std::array<float, 3> currentScale{};
  std::array<float, 3> previousTranslation{};
  std::array<float, 3> currentTranslation{};
  Quaternion previousQuaternion{};
  Quaternion currentQuaternion{};
  // Translation follows the rotation change (an arc around the camera) plus a linear residual,
  // used when that explains the motion better than a straight line (see rotation_compensated_residual).
  Quaternion deltaQuaternion{};
  std::array<float, 3> residual{};
  bool arc = false;
  bool linear = false;
  // A linear pair whose basis turned past 90 degrees, or whose mesh has such a bone: blending
  // would fold the mesh, so only the translation is blended and the basis is the current one.
  // A rigid pair that turned as far spins, as a wheel does at speed. It is blended along the turn.
  bool turned = false;
  float quaternionDot = 1.0f;
  bool identical = false;
  bool valid = false;
  // Why an invalid pair was rejected (diagnostics only).
  enum class Reject : uint8_t { None, Moved, Malformed } reject = Reject::None;
};

PreparedAffinePair prepare_indexed_pair(const Mat3x4<float>& previous, const Mat3x4<float>& current) noexcept;

struct PreparedTransformInterpolation {
  size_t nonIndexedPairOffset = kNoPreparedPair;
  std::array<size_t, MaxPnMtx> indexedPairOffsets{};
  // Previous-frame entry the projection interpolates from. For a draw that borrowed
  // its matrices from a sibling, that is the sibling's partner.
  size_t previousProjectionEntry = kNoPreparedPair;
  bool indexedValid = false;

  PreparedTransformInterpolation() {
    indexedPairOffsets.fill(kNoPreparedPair);
  }
};

PreparedAffinePair prepare_affine_pair(const Mat3x4<float>& previous,
                                       const Mat3x4<float>& current) noexcept {
  PreparedAffinePair pair{.previous = previous, .current = current};
  if (std::memcmp(&previous, &current, sizeof(current)) == 0) {
    pair.identical = true;
    pair.valid = true;
    return pair;
  }

  std::array<std::array<float, 3>, 3> previousRotation{};
  std::array<std::array<float, 3>, 3> currentRotation{};
  if (!decompose_affine(previous, previousRotation, pair.previousScale,
                        pair.previousTranslation, pair.previousQuaternion) ||
      !decompose_affine(current, currentRotation, pair.currentScale,
                        pair.currentTranslation, pair.currentQuaternion)) {
    // Sheared or flattened matrices (projected shadows, squashed effects) have no rigid
    // decomposition. Blend their coefficients like palette matrices instead of freezing them, but
    // let a matrix collapsed to a point (hidden) snap rather than shrink and drift from picture to picture.
    if (blendable_degenerate(previous) && blendable_degenerate(current)) {
      auto linearPair = prepare_indexed_pair(previous, current);
      // Only skinned bones keep their current basis when turned.
      linearPair.turned = false;
      return linearPair;
    }
    pair.reject = PreparedAffinePair::Reject::Malformed;
    return pair;
  }

  float translationDeltaSquared = 0.0f;
  for (size_t i = 0; i < 3; ++i) {
    const float delta = pair.currentTranslation[i] - pair.previousTranslation[i];
    translationDeltaSquared += delta * delta;
  }
  if (!std::isfinite(translationDeltaSquared)) {
    pair.reject = PreparedAffinePair::Reject::Malformed;
    return pair;
  }
  // Pick whichever motion model explains the change better: a straight line, or the rotation
  // change carrying the translation around the camera plus a small residual. A turning camera makes
  // the second one fit static scenery almost exactly; an object spinning in place keeps the first.
  const float residualSquared =
      rotation_compensated_residual(previousRotation, currentRotation, pair.previousTranslation,
                                    pair.currentTranslation, pair.deltaQuaternion, pair.residual);
  float quaternionDot = pair.previousQuaternion.x * pair.currentQuaternion.x +
                        pair.previousQuaternion.y * pair.currentQuaternion.y +
                        pair.previousQuaternion.z * pair.currentQuaternion.z +
                        pair.previousQuaternion.w * pair.currentQuaternion.w;
  if (!std::isfinite(quaternionDot)) {
    pair.reject = PreparedAffinePair::Reject::Malformed;
    return pair;
  }
  if (quaternionDot < 0.0f) {
    pair.currentQuaternion.x = -pair.currentQuaternion.x;
    pair.currentQuaternion.y = -pair.currentQuaternion.y;
    pair.currentQuaternion.z = -pair.currentQuaternion.z;
    pair.currentQuaternion.w = -pair.currentQuaternion.w;
    quaternionDot = -quaternionDot;
  }
  pair.quaternionDot = quaternionDot;
  // Unless the whole view does (see finalize_frame_interpolation), what turns that far does it in place.
  pair.turned = quaternionDot < kMinimumQuaternionDot;
  const float gate = maximum_translation() * maximum_translation();
  if (!pair.turned && std::isfinite(residualSquared) && residualSquared < translationDeltaSquared) {
    if (residualSquared > gate) {
      pair.reject = PreparedAffinePair::Reject::Moved;
      return pair;
    }
    pair.arc = true;
  } else if (translationDeltaSquared > gate) {
    pair.reject = PreparedAffinePair::Reject::Moved;
    return pair;
  }
  pair.valid = true;
  return pair;
}

// Indexed matrices are final palette transforms, so interpolate coefficients instead
// of decomposing: ((1-t)M0 + tM1)v keeps a shared mesh boundary shared.
PreparedAffinePair prepare_indexed_pair(const Mat3x4<float>& previous,
                                        const Mat3x4<float>& current) noexcept {
  PreparedAffinePair pair{
      .previous = previous,
      .current = current,
      .linear = true,
  };
  if (std::memcmp(&previous, &current, sizeof(current)) == 0) {
    pair.identical = true;
    pair.valid = true;
    return pair;
  }

  const std::array<Vec4<float>, 3> previousRows{previous.m0, previous.m1, previous.m2};
  const std::array<Vec4<float>, 3> currentRows{current.m0, current.m1, current.m2};
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 4; ++column) {
      if (!std::isfinite(previousRows[row][column]) ||
          !std::isfinite(currentRows[row][column])) {
        pair.reject = PreparedAffinePair::Reject::Malformed;
        return pair;
      }
    }
  }

  if (!within_motion_gate(previous, current)) {
    pair.reject = PreparedAffinePair::Reject::Moved;
    return pair;
  }
  // Same 90 degree bound as the rigid quaternion gate. For an orthogonal basis the cosines
  // between matching unit columns sum to 1 + 2cos(angle); a sheared or flattened basis only
  // counts as turned when a column reverses.
  std::array<std::array<float, 3>, 3> before{};
  std::array<std::array<float, 3>, 3> after{};
  std::array<float, 3> beforeLength{};
  std::array<float, 3> afterLength{};
  float beforeLongest = 0.0f;
  float afterLongest = 0.0f;
  for (size_t column = 0; column < 3; ++column) {
    before[column] = {previous.m0[column], previous.m1[column], previous.m2[column]};
    after[column] = {current.m0[column], current.m1[column], current.m2[column]};
    beforeLength[column] = std::sqrt(dot3(before[column], before[column]));
    afterLength[column] = std::sqrt(dot3(after[column], after[column]));
    beforeLongest = std::max(beforeLongest, beforeLength[column]);
    afterLongest = std::max(afterLongest, afterLength[column]);
  }
  // A column much shorter than the rest of its basis can swing through zero without the basis
  // turning.
  const float beforeUsable = std::max(kMinimumScale, beforeLongest * 0.1f);
  const float afterUsable = std::max(kMinimumScale, afterLongest * 0.1f);
  float cosineSum = 0.0f;
  size_t usableColumns = 0;
  bool columnReversed = false;
  for (size_t column = 0; column < 3; ++column) {
    if (beforeLength[column] < kMinimumScale || afterLength[column] < kMinimumScale) {
      continue;
    }
    const float cosine = dot3(before[column], after[column]) / (beforeLength[column] * afterLength[column]);
    cosineSum += cosine;
    ++usableColumns;
    columnReversed = columnReversed || (cosine < 0.0f && beforeLength[column] >= beforeUsable &&
                                        afterLength[column] >= afterUsable);
  }
  const auto orthogonal = [](const std::array<std::array<float, 3>, 3>& basis,
                             const std::array<float, 3>& lengths) noexcept {
    constexpr float kMaximumCosine = 0.05f;
    for (size_t first = 0; first < 3; ++first) {
      const size_t second = (first + 1) % 3;
      if (std::abs(dot3(basis[first], basis[second])) > kMaximumCosine * lengths[first] * lengths[second]) {
        return false;
      }
    }
    return true;
  };
  pair.turned = columnReversed || (usableColumns == 3 && cosineSum < 1.0f &&
                                   orthogonal(before, beforeLength) && orthogonal(after, afterLength));
  pair.valid = true;
  return pair;
}

bool evaluate_affine_pair(const PreparedAffinePair& pair, float weight,
                          Mat3x4<float>& output) noexcept {
  if (!pair.valid || pair.identical) {
    output = pair.current;
    return pair.valid;
  }

  if (pair.linear) {
    const std::array<const Vec4<float>*, 3> previousRows{
        &pair.previous.m0, &pair.previous.m1, &pair.previous.m2};
    const std::array<const Vec4<float>*, 3> currentRows{
        &pair.current.m0, &pair.current.m1, &pair.current.m2};
    const std::array<Vec4<float>*, 3> outputRows{&output.m0, &output.m1, &output.m2};
    for (size_t row = 0; row < 3; ++row) {
      for (size_t column = 0; column < 4; ++column) {
        const float before = (*previousRows[row])[column];
        const float after = (*currentRows[row])[column];
        (*outputRows[row])[column] =
            pair.turned && column < 3 ? after : before + (after - before) * weight;
      }
    }
    return true;
  }

  if (pair.turned && pair.quaternionDot < kMinimumSpinDot) {
    output = pair.current;
    for (const auto& [row, axis] : {std::pair{&output.m0, 0}, std::pair{&output.m1, 1}, std::pair{&output.m2, 2}}) {
      row->w() =
          pair.previousTranslation[axis] + (pair.currentTranslation[axis] - pair.previousTranslation[axis]) * weight;
    }
    return true;
  }

  // Most transforms turn little between two frames, so the normalized straight way is stable and
  // skips the transcendentals. The spinning parts need the arc to turn evenly.
  float previousWeight = 1.0f - weight;
  float currentWeight = weight;
  if (pair.quaternionDot < kStraightQuaternionDot) {
    const float angle = std::acos(pair.quaternionDot);
    const float sine = std::sin(angle);
    previousWeight = std::sin(angle * (1.0f - weight)) / sine;
    currentWeight = std::sin(angle * weight) / sine;
  }
  Quaternion interpolated{
      pair.previousQuaternion.x * previousWeight + pair.currentQuaternion.x * currentWeight,
      pair.previousQuaternion.y * previousWeight + pair.currentQuaternion.y * currentWeight,
      pair.previousQuaternion.z * previousWeight + pair.currentQuaternion.z * currentWeight,
      pair.previousQuaternion.w * previousWeight + pair.currentQuaternion.w * currentWeight,
  };
  const float quaternionLength = std::sqrt(interpolated.x * interpolated.x +
                                           interpolated.y * interpolated.y +
                                           interpolated.z * interpolated.z +
                                           interpolated.w * interpolated.w);
  if (!std::isfinite(quaternionLength) || quaternionLength < kMinimumScale) {
    output = pair.current;
    return false;
  }
  interpolated.x /= quaternionLength;
  interpolated.y /= quaternionLength;
  interpolated.z /= quaternionLength;
  interpolated.w /= quaternionLength;

  const auto interpolatedRotation = rotation_from_quaternion(interpolated);
  std::array<float, 3> interpolatedScale{};
  std::array<float, 3> interpolatedTranslation{};
  for (size_t i = 0; i < 3; ++i) {
    interpolatedScale[i] = pair.previousScale[i] +
                           (pair.currentScale[i] - pair.previousScale[i]) * weight;
    // What shrinks is gone at some point, and does not come out of the other side.
    if (weight > 1.0f && interpolatedScale[i] * pair.currentScale[i] < 0.0f) {
      interpolatedScale[i] = 0.0f;
    }
    interpolatedTranslation[i] =
        pair.previousTranslation[i] +
        (pair.currentTranslation[i] - pair.previousTranslation[i]) * weight;
  }
  if (pair.arc) {
    // Carry the previous translation through the same fraction of the rotation change, then add
    // the matching fraction of the residual; at weight 1 this lands exactly on the current one.
    Quaternion partial{
        pair.deltaQuaternion.x * weight,
        pair.deltaQuaternion.y * weight,
        pair.deltaQuaternion.z * weight,
        (1.0f - weight) + pair.deltaQuaternion.w * weight,
    };
    const float partialLength =
        std::sqrt(partial.x * partial.x + partial.y * partial.y + partial.z * partial.z + partial.w * partial.w);
    if (std::isfinite(partialLength) && partialLength >= kMinimumScale) {
      partial.x /= partialLength;
      partial.y /= partialLength;
      partial.z /= partialLength;
      partial.w /= partialLength;
      const auto partialRotation = rotation_from_quaternion(partial);
      for (size_t i = 0; i < 3; ++i) {
        interpolatedTranslation[i] = partialRotation[i][0] * pair.previousTranslation[0] +
                                     partialRotation[i][1] * pair.previousTranslation[1] +
                                     partialRotation[i][2] * pair.previousTranslation[2] +
                                     pair.residual[i] * weight;
      }
    }
  }
  // Column scale mirrors decompose_affine: the reconstruction is R*S, with
  // each scale component applied down its column.
  output = {
      {interpolatedRotation[0][0] * interpolatedScale[0],
       interpolatedRotation[0][1] * interpolatedScale[1],
       interpolatedRotation[0][2] * interpolatedScale[2], interpolatedTranslation[0]},
      {interpolatedRotation[1][0] * interpolatedScale[0],
       interpolatedRotation[1][1] * interpolatedScale[1],
       interpolatedRotation[1][2] * interpolatedScale[2], interpolatedTranslation[1]},
      {interpolatedRotation[2][0] * interpolatedScale[0],
       interpolatedRotation[2][1] * interpolatedScale[1],
       interpolatedRotation[2][2] * interpolatedScale[2], interpolatedTranslation[2]},
  };
  return true;
}

bool interpolate_affine_impl(const Mat3x4<float>& previous, const Mat3x4<float>& current,
                             float weight, Mat3x4<float>& output) noexcept {
  return evaluate_affine_pair(prepare_affine_pair(previous, current), weight, output);
}

Mat4x4<float> interpolate_projection(const Mat4x4<float>& previous, const Mat4x4<float>& current,
                                     float weight) noexcept {
  Mat4x4<float> result = current;
  for (size_t row = 0; row < 4; ++row) {
    for (size_t column = 0; column < 4; ++column) {
      const float before = previous[row][column];
      const float after = current[row][column];
      if (std::isfinite(before) && std::isfinite(after)) {
        result[row][column] = before + (after - before) * weight;
      }
    }
  }
  return result;
}
} // namespace

bool interpolate_transform(const Mat3x4<float>& previous, const Mat3x4<float>& current,
                           float weight, Mat3x4<float>& output) noexcept {
  return interpolate_affine_impl(previous, current, std::clamp(weight, 0.0f, 1.0f), output);
}

bool interpolate_transform_midpoint(const Mat3x4<float>& previous, const Mat3x4<float>& current,
                                    Mat3x4<float>& output) noexcept {
  return interpolate_transform(previous, current, 0.5f, output);
}

bool interpolate_indexed_transform(const Mat3x4<float>& previous,
                                   const Mat3x4<float>& current, float weight,
                                   Mat3x4<float>& output) noexcept {
  return evaluate_affine_pair(prepare_indexed_pair(previous, current),
                              std::clamp(weight, 0.0f, 1.0f), output);
}

float transform_match_distance_squared(const Mat3x4<float>& previous,
                                       const Mat3x4<float>& current) noexcept {
  // Translation dominates in game units; the 3x3 part only breaks ties between
  // repeated meshes at the same origin.
  double distance = 0.0;
  const std::array<Vec4<float>, 3> previousRows{previous.m0, previous.m1, previous.m2};
  const std::array<Vec4<float>, 3> currentRows{current.m0, current.m1, current.m2};
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 4; ++column) {
      const double before = previousRows[row][column];
      const double after = currentRows[row][column];
      if (!std::isfinite(before) || !std::isfinite(after)) {
        return std::numeric_limits<float>::infinity();
      }
      const double delta = after - before;
      distance += delta * delta;
    }
  }
  if (!std::isfinite(distance) || distance > std::numeric_limits<float>::max()) {
    return std::numeric_limits<float>::infinity();
  }
  return static_cast<float>(distance);
}

namespace {
// 2*current - previous. Not a valid rigid transform, but it is only a matching
// reference and its one-frame error stays far below instance spacing.
Mat3x4<float> extrapolate_transform(const Mat3x4<float>& previous,
                                    const Mat3x4<float>& current) noexcept {
  Mat3x4<float> predicted{};
  const std::array<const Vec4<float>*, 3> previousRows{&previous.m0, &previous.m1, &previous.m2};
  const std::array<const Vec4<float>*, 3> currentRows{&current.m0, &current.m1, &current.m2};
  const std::array<Vec4<float>*, 3> predictedRows{&predicted.m0, &predicted.m1, &predicted.m2};
  for (size_t row = 0; row < 3; ++row) {
    for (size_t column = 0; column < 4; ++column) {
      (*predictedRows[row])[column] =
          2.0f * (*currentRows[row])[column] - (*previousRows[row])[column];
    }
  }
  return predicted;
}
} // namespace

float snapshot_match_distance_squared(const FrameTransformEntry& previousEntry,
                                      const FrameTransformSnapshot& current) noexcept {
  const FrameTransformSnapshot& previous = previousEntry.transform;
  if (static_cast<bool>(previous.indexedMatrices) != static_cast<bool>(current.indexedMatrices)) {
    return std::numeric_limits<float>::infinity();
  }
  if (!current.indexedMatrices) {
    // Match against the predicted position, falling back to the last known one for
    // entries with no motion history.
    const Mat3x4<float>& reference =
        previousEntry.hasPrediction ? previousEntry.predictedPosition : previous.position;
    return transform_match_distance_squared(reference, current.position);
  }

  if (previous.usedMatrixMask == 0 || current.usedMatrixMask == 0) {
    return std::numeric_limits<float>::infinity();
  }

  // PNMTXIDX is an absolute palette slot baked into the vertices, so nearest matching
  // swaps joint histories. A changed mask has no safe correspondence: leave the draw.
  if (previous.usedMatrixMask != current.usedMatrixMask) {
    return std::numeric_limits<float>::infinity();
  }

  double distance = 0.0;
  size_t matchedMatrices = 0;
  for (size_t currentIndex = 0; currentIndex < MaxPnMtx; ++currentIndex) {
    if ((current.usedMatrixMask & (1u << currentIndex)) == 0) {
      continue;
    }
    const float matrixDistance = transform_match_distance_squared(
        previous.indexedMatrices->position[currentIndex],
        current.indexedMatrices->position[currentIndex]);
    if (!std::isfinite(matrixDistance)) {
      return std::numeric_limits<float>::infinity();
    }
    distance += matrixDistance;
    ++matchedMatrices;
  }
  if (matchedMatrices == 0 || !std::isfinite(distance) ||
      distance > std::numeric_limits<float>::max()) {
    return std::numeric_limits<float>::infinity();
  }
  return static_cast<float>(distance / static_cast<double>(matchedMatrices));
}

FrameInterpolationDrawIdentity make_interpolation_draw_identity(HashType geometry, HashType pipeline,
                                                                HashType texture,
                                                                HashType matrixTopology) noexcept {
  // A texture animation must not move a draw's history onto a look-alike that showed that
  // frame last time, so the texture only breaks ties (see finalize_frame_interpolation).
  return {
      .combined = xxh3_hash(geometry, xxh3_hash(matrixTopology, pipeline)),
      .pipeline = pipeline,
      .texture = texture,
      .matrixTopology = matrixTopology,
      .shape = xxh3_hash(geometry, matrixTopology),
  };
}

void set_frame_interpolation_fps(uint32_t targetFps) noexcept {
  if (targetFps != DisplayRate && targetFps < LowestInterpolationFps) {
    targetFps = 0;
  }
  detail::g_frameInterpolationFps.store(std::min(targetFps, HighestInterpolationFps), std::memory_order_release);
  // A reconfiguration starts a fresh diagnostic window.
  s_diagFramesSealed.store(0, std::memory_order_relaxed);
  s_diagFramesLowMatch.store(0, std::memory_order_relaxed);
  s_diagFramesLate.store(0, std::memory_order_relaxed);
  s_diagCuts.store(0, std::memory_order_relaxed);
}

void report_producer_paced(bool paced) noexcept {
  if (!paced) {
    s_diagFramesLate.fetch_add(1, std::memory_order_relaxed);
  }
}

void set_step_retraces(uint32_t retraces) noexcept { s_stepRetraces = std::max(retraces, 1u); }

void begin_frame_interpolation(bool recording) noexcept {
  const uint32_t targetFps = frame_interpolation_fps();
  if (targetFps != s_previousInterpolationFps) {
    recycle_transform_entries(s_previousFrameTransforms);
    s_previousInterpolationFps = targetFps;
  }
  detail::g_frameInterpolationRecording.store(recording && targetFps != 0, std::memory_order_release);
  // Normally empty (finalize swapped and recycled); an aborted frame can leave
  // entries behind, whose matrix blocks go back to the pool here.
  recycle_transform_entries(s_currentFrameTransforms);
  // Keep buckets, nodes and capacities across frames so a stable race scene does not
  // pay thousands of small allocations every frame.
  clear_index_map_keep_nodes(s_previousTransformIndices, s_previousFrameTransforms.size());
  clear_index_map_keep_nodes(s_previousStableTransformIndices, s_previousFrameTransforms.size());
  for (size_t i = 0; i < s_previousFrameTransforms.size(); ++i) {
    const auto& identity = s_previousFrameTransforms[i].identity;
    if (s_previousFrameTransforms[i].owned || s_previousFrameTransforms[i].kept) {
      continue;
    }
    s_previousTransformIndices[identity.combined].push_back(i);
    if (!s_previousFrameTransforms[i].flat) {
      s_previousStableTransformIndices[stable_identity(identity)].push_back(i);
    }
  }
  clear_index_map_keep_nodes(s_currentTransformIndices, s_previousFrameTransforms.size());
  clear_index_map_keep_nodes(s_currentStableTransformIndices, s_previousFrameTransforms.size());
  s_blocks.clear();
  s_firstSinceCopy = 0;
  s_needsNativePose = false;
  // A matrix that stays loaded gives its draws the same numbers in every frame.
  for (auto& source : g_gxState.pnMtxSources) {
    source.draws = 0;
  }
  s_perspectiveCandidates = 0;
  s_perspectiveMatchable = 0;
  s_perspectiveMatches = 0;
}

namespace {
// Where a palette slot's matrix was in the previous frame, as far as another draw with the same matrix tells.
struct ResolvedSlot {
  const Mat3x4<float>* position = nullptr;
  const Mat3x4<float>* normal = nullptr;
};

size_t first_slot(uint16_t mask) noexcept { return static_cast<size_t>(std::countr_zero(mask)); }

// Whether two poses can belong to one object that moved, and was not put elsewhere.
bool moved_on(const FrameTransformSnapshot& previous, const FrameTransformSnapshot& current) noexcept {
  if (static_cast<bool>(previous.indexedMatrices) != static_cast<bool>(current.indexedMatrices)) {
    return false;
  }
  if (!current.indexedMatrices) {
    return within_motion_gate(previous.position, current.position);
  }
  if (previous.usedMatrixMask != current.usedMatrixMask || current.usedMatrixMask == 0) {
    return false;
  }
  const size_t slot = first_slot(current.usedMatrixMask);
  return within_motion_gate(previous.indexedMatrices->position[slot], current.indexedMatrices->position[slot]);
}

// Whether a draw's vertices are given as the camera sees them, as those of most effects are. Its matrix does nothing
// then, and says nothing about where it is.
bool in_view_space(const Mat3x4<float>& pose) noexcept {
  const std::array<const Vec4<float>*, 3> rows{&pose.m0, &pose.m1, &pose.m2};
  for (size_t r = 0; r < rows.size(); ++r) {
    for (size_t c = 0; c < 4; ++c) {
      if ((*rows[r])[c] != (r == c ? 1.0f : 0.0f)) {
        return false;
      }
    }
  }
  return true;
}

// Whether one of two draws of the scene is an effect of that kind, and the other has a place of its own. They are not
// the same, however alike they look.
bool different_spaces(const FrameTransformEntry& previous, const FrameTransformEntry& current) noexcept {
  return !current.flat && !previous.transform.indexedMatrices && !current.transform.indexedMatrices &&
         in_view_space(previous.transform.position) != in_view_space(current.transform.position);
}

// Whether a draw can be what another one was in the previous frame.
bool continues(const FrameTransformEntry& previous, const FrameTransformEntry& current) noexcept {
  if (!current.flat) {
    return !different_spaces(previous, current) && moved_on(previous.transform, current.transform);
  }
  if (previous.transform.indexedMatrices || current.transform.indexedMatrices) {
    return false;
  }
  const auto& from = previous.transform.position;
  const auto& to = current.transform.position;
  const float dx = to.m0.w() - from.m0.w();
  const float dy = to.m1.w() - from.m1.w();
  const float dz = to.m2.w() - from.m2.w();
  return dx * dx + dy * dy + dz * dz <= maximum_translation(true) * maximum_translation(true);
}

// Whether a matrix has a name (object_matrix), and not just a place in memory.
bool has_name(uint64_t source) noexcept { return (source & ObjectMatrix) != 0; }

// Whether two draws are known not to belong to the same object.
bool different_objects(const FrameTransformEntry& previous, const FrameTransformEntry& current) noexcept {
  return (has_name(previous.source) && has_name(current.source) && previous.source != current.source) ||
         different_spaces(previous, current);
}

// A draw whose matrix has a name or a known place in memory.
struct PlacedDraw {
  HashType group = 0;
  uint64_t source = 0;
  size_t draw = 0;

  auto operator<=>(const PlacedDraw&) const = default;
};
enum class Sources : uint8_t { Names, Places, Any };

// Lists such draws without a partner, in the order of their group and that name or place.
template <typename GroupOf>
void list_placed_draws(const std::vector<FrameTransformEntry>& entries, const std::vector<uint8_t>& matched, bool flat,
                       Sources sources, const GroupOf& groupOf, std::vector<PlacedDraw>& placed) {
  placed.clear();
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    if (entry.source != 0 && entry.flat == flat && !entry.kept && matched[i] == 0 &&
        (sources == Sources::Any || has_name(entry.source) == (sources == Sources::Names))) {
      placed.push_back({.group = groupOf(entry), .source = entry.source, .draw = i});
    }
  }
  std::ranges::sort(placed);
}

// Pairs the draws of the scene whose matrices have the same name, and that look alike as far as `groupOf` tells. An
// object that is drawn several times is so in the same order. One that was put elsewhere has no past.
template <typename GroupOf, typename Accept, typename Reject>
void pair_objects(const std::vector<uint8_t>& currentMatched, const std::vector<uint8_t>& previousMatched,
                  const GroupOf& groupOf, const Accept& accept, const Reject& reject) {
  static std::vector<PlacedDraw> current;
  static std::vector<PlacedDraw> previous;
  list_placed_draws(s_currentFrameTransforms, currentMatched, false, Sources::Names, groupOf, current);
  list_placed_draws(s_previousFrameTransforms, previousMatched, false, Sources::Names, groupOf, previous);
  const auto key = [](const PlacedDraw& draw) { return std::pair{draw.group, draw.source}; };
  for (size_t c = 0, p = 0; c < current.size() && p < previous.size();) {
    if (key(current[c]) < key(previous[p])) {
      ++c;
    } else if (key(previous[p]) < key(current[c])) {
      ++p;
    } else {
      if (continues(s_previousFrameTransforms[previous[p].draw], s_currentFrameTransforms[current[c].draw])) {
        accept(previous[p].draw, current[c].draw);
      } else {
        reject(previous[p].draw, current[c].draw);
      }
      ++c;
      ++p;
    }
  }
}

// Pairs the 2D draws. A pane of a layout has its matrix in the same place for as long as it exists, whatever it shows.
template <typename Accept>
void pair_panes(const std::vector<uint8_t>& currentMatched, const std::vector<uint8_t>& previousMatched,
                const Accept& accept) {
  static std::vector<PlacedDraw> current;
  static std::vector<PlacedDraw> previous;
  const auto number = [](const FrameTransformEntry& entry) {
    return combine_identity(xxh3_hash(entry.sourceDraw), entry.transform.viewportIdentity);
  };
  list_placed_draws(s_currentFrameTransforms, currentMatched, true, Sources::Any, number, current);
  list_placed_draws(s_previousFrameTransforms, previousMatched, true, Sources::Any, number, previous);
  const auto same = [](const PlacedDraw& a, const PlacedDraw& b) { return a.group == b.group && a.source == b.source; };
  const auto before = [](const PlacedDraw& a, const PlacedDraw& b) {
    return a.group != b.group ? a.group < b.group : a.source < b.source;
  };
  // Several draws from one place, as from the stack, say nothing.
  const auto alone = [&same](const std::vector<PlacedDraw>& draws, size_t i) {
    return (i == 0 || !same(draws[i - 1], draws[i])) && (i + 1 == draws.size() || !same(draws[i], draws[i + 1]));
  };
  for (size_t c = 0, p = 0; c < current.size() && p < previous.size();) {
    if (before(current[c], previous[p])) {
      ++c;
    } else if (before(previous[p], current[c])) {
      ++p;
    } else {
      if (alone(current, c) && alone(previous, p) &&
          continues(s_previousFrameTransforms[previous[p].draw], s_currentFrameTransforms[current[c].draw])) {
        accept(previous[p].draw, current[c].draw);
      }
      ++c;
      ++p;
    }
  }
}

// A pane of a drum (turning_drum.hpp) that turned so far since the previous frame that its panes handed on their
// pictures.
struct HandedPane {
  static constexpr uint32_t None = UINT32_MAX;

  uint32_t draw = 0;
  // The same pane in the previous frame, whose picture it shows until then.
  uint32_t before = 0;
  // The picture that goes from the upper pane to the lower one: who had it in the previous frame, and who has it now.
  uint32_t giver = None;
  uint32_t taker = None;
  bool upper = false;
  // How tall a fully open side is, and how far this pane is off the middle of its side at most.
  float height = 0.f;
  float beside = 0.f;
  DrumTurn turn;
};
std::vector<HandedPane> s_handedPanes;

// Whether a 2D draw is not turned.
bool upright(const Mat3x4<float>& pose) noexcept {
  const float limit = 1e-4f * pose.m0.x();
  return pose.m0.x() > 0.f && std::abs(pose.m0.y()) <= limit && std::abs(pose.m1.x()) <= limit;
}

// pair changing textures by the pane that hands them over.
void find_turning_drums(std::vector<size_t>& partners) {
  struct Pane {
    uint32_t draw = 0;
    uint32_t before = 0;
  };
  static std::vector<Pane> panes;
  static std::vector<Pane> changed;
  s_handedPanes.clear();
  panes.clear();
  changed.clear();
  for (size_t draw = 0; draw < s_currentFrameTransforms.size(); ++draw) {
    const auto& entry = s_currentFrameTransforms[draw];
    if (!entry.flat || entry.owned || entry.source == 0 || partners[draw] >= s_previousFrameTransforms.size()) {
      continue;
    }
    const auto& before = s_previousFrameTransforms[partners[draw]];
    if (before.source != entry.source || before.sourceDraw != entry.sourceDraw ||
        before.identity.combined != entry.identity.combined || entry.transform.indexedMatrices ||
        before.transform.indexedMatrices || !upright(entry.transform.position) || !upright(before.transform.position)) {
      continue;
    }
    const Pane pane{.draw = static_cast<uint32_t>(draw), .before = static_cast<uint32_t>(partners[draw])};
    panes.push_back(pane);
    if (before.identity.texture != entry.identity.texture) {
      changed.push_back(pane);
    }
  }
  const auto now = [](const Pane& pane) -> const Mat3x4<float>& {
    return s_currentFrameTransforms[pane.draw].transform.position;
  };
  const auto then = [](const Pane& pane) -> const Mat3x4<float>& {
    return s_previousFrameTransforms[pane.before].transform.position;
  };
  // One above the other.
  const auto same_column = [](const Mat3x4<float>& a, const Mat3x4<float>& b) {
    return std::abs(a.m0.w() - b.m0.w()) <= 0.5f && std::abs(a.m0.x() - b.m0.x()) <= 0.01f * a.m0.x();
  };
  const auto sides_of = [](const Mat3x4<float>& upper, const Mat3x4<float>& lower, float height) {
    return DrumSides{.upper = {.open = upper.m1.y() / height, .middle = upper.m1.w()},
                     .lower = {.open = lower.m1.y() / height, .middle = lower.m1.w()}};
  };
  for (const auto& one : changed) {
    for (const auto& other : panes) {
      const bool isAbove = now(one).m1.w() > now(other).m1.w();
      const auto& upper = isAbove ? one : other;
      const auto& lower = isAbove ? other : one;
      const auto& upperNow = s_currentFrameTransforms[upper.draw];
      const auto& lowerNow = s_currentFrameTransforms[lower.draw];
      if (upper.draw == lower.draw || partners[upper.draw] == SIZE_MAX || partners[lower.draw] == SIZE_MAX ||
          upperNow.identity.combined != lowerNow.identity.combined || !same_column(now(upper), now(lower)) ||
          !same_column(then(upper), then(lower)) || !(now(upper).m1.w() > now(lower).m1.w()) ||
          !(then(upper).m1.w() > then(lower).m1.w())) {
        continue;
      }
      // How tall a fully open side is. A picture is square then: other panes above each other are not.
      const float height = std::hypot(now(upper).m1.y(), now(lower).m1.y());
      if (!(std::abs(height - now(upper).m0.x()) <= 0.04f * height)) {
        continue;
      }
      const auto before = sides_of(then(upper), then(lower), height);
      const auto after = sides_of(now(upper), now(lower), height);
      if (!DrumTurn::fit(before) || !DrumTurn::fit(after)) {
        continue;
      }
      // One of the two may show the same as before, if two pictures in a row are alike. It may also have turned farther
      // than that, past pictures that nobody knows.
      const auto& upperBefore = s_previousFrameTransforms[upper.before];
      const auto& lowerBefore = s_previousFrameTransforms[lower.before];
      const bool handsOn = upperBefore.identity.texture == lowerNow.identity.texture;
      if (!handsOn && (upperBefore.identity.texture == upperNow.identity.texture ||
                       lowerBefore.identity.texture == lowerNow.identity.texture)) {
        continue;
      }
      const auto turn = handsOn ? DrumTurn::between(before, after) : std::nullopt;
      // What lies on a side goes with it, such as the background of its picture.
      const auto lies_on = [&](const Pane& pane, const Pane& side) {
        const auto close = [height](const Mat3x4<float>& a, const Mat3x4<float>& b, float distance) {
          return std::abs(a.m1.y() - b.m1.y()) <= 0.01f * height && std::abs(a.m1.w() - b.m1.w()) <= distance / 4.f;
        };
        return s_currentFrameTransforms[pane.draw].transform.viewportIdentity ==
                   s_currentFrameTransforms[side.draw].transform.viewportIdentity &&
               same_column(now(pane), now(side)) && same_column(then(pane), then(side)) &&
               close(now(pane), now(side), now(upper).m1.w() - now(lower).m1.w()) &&
               close(then(pane), then(side), then(upper).m1.w() - then(lower).m1.w());
      };
      const size_t first = s_handedPanes.size();
      for (const auto& pane : panes) {
        const bool onUpper = lies_on(pane, upper);
        if (!onUpper && !lies_on(pane, lower)) {
          continue;
        }
        partners[pane.draw] = SIZE_MAX;
        if (!turn) {
          continue;
        }
        const auto& side = onUpper ? upper : lower;
        // It is off the middle by most where the other side is fully open.
        const float otherBefore = onUpper ? before.lower.open : before.upper.open;
        const float otherAfter = onUpper ? after.lower.open : after.upper.open;
        const float other = std::max(otherBefore, otherAfter);
        const float off =
            otherAfter >= otherBefore ? now(pane).m1.w() - now(side).m1.w() : then(pane).m1.w() - then(side).m1.w();
        constexpr float Closed = 0.05f;
        s_handedPanes.push_back({
            .draw = pane.draw,
            .before = pane.before,
            .upper = onUpper,
            .height = height,
            .beside = other > Closed ? off / other : 0.f,
            .turn = *turn,
        });
      }
      const auto handed = std::span{s_handedPanes}.subspan(first);
      for (auto& giver : handed) {
        const auto& given = s_previousFrameTransforms[giver.before].identity;
        const auto taker = std::ranges::find_if(handed, [&](const HandedPane& pane) {
          const auto& taken = s_currentFrameTransforms[pane.draw].identity;
          return !pane.upper && pane.taker == HandedPane::None && taken.combined == given.combined &&
                 taken.texture == given.texture;
        });
        if (giver.upper && taker != handed.end()) {
          giver.giver = taker->giver = giver.before;
          giver.taker = taker->taker = taker->draw;
        }
      }
    }
  }
}

// Pairs draws that look alike, each in the order of its matrix's place, with the one whose matrix was closest by: what
// has several places for its matrices and changes between them has these next to each other. If two are as close, that
// does not tell which one it was.
template <typename Accept>
void pair_nearest_places(std::span<const PlacedDraw> current, std::span<const PlacedDraw> previous,
                         const Accept& accept) {
  const auto ambiguous = [](std::span<const PlacedDraw> draws) {
    return std::ranges::adjacent_find(draws, {}, &PlacedDraw::source) != draws.end();
  };
  if (current.empty() || previous.empty() || ambiguous(current) || ambiguous(previous)) {
    return;
  }
  const auto nearest = [](std::span<const PlacedDraw> draws, uint64_t source) -> const PlacedDraw* {
    const auto after = std::ranges::lower_bound(draws, source, {}, &PlacedDraw::source);
    if (after == draws.begin()) {
      return &*after;
    }
    const auto before = after - 1;
    if (after == draws.end()) {
      return &*before;
    }
    const uint64_t up = after->source - source;
    const uint64_t down = source - before->source;
    return up == down ? nullptr : up < down ? &*after : &*before;
  };
  for (const auto& draw : current) {
    const auto* partner = nearest(previous, draw.source);
    if (partner != nullptr && nearest(current, partner->source) == &draw &&
        continues(s_previousFrameTransforms[partner->draw], s_currentFrameTransforms[draw.draw])) {
      accept(partner->draw, draw.draw);
    }
  }
}

// How the camera of a view moved since the previous frame, as the scenery tells.
struct ViewCamera {
  // Two cameras may share a viewport, as in the award ceremony. Their projections are not the same.
  HashType viewport = 0;
  Mat4x4<float> projection{};
  // Among the cameras of its viewport.
  uint32_t number = 0;
  CameraMotionVote vote;
  // From the new view to the one before. Empty without scenery.
  std::optional<Affine> toPrevious;
  // A draw of the previous frame that this camera saw.
  size_t previousEntry = kNoPreparedPair;
  // How far the camera went.
  double step = 0.0;
  // The camera was put elsewhere, and nothing between here and there was ever to be seen.
  bool cut = false;
};
std::vector<ViewCamera> s_cameras;
std::vector<ViewCamera> s_previousCameras;

bool same_projection(const Mat4x4<float>& a, const Mat4x4<float>& b) noexcept {
  return std::memcmp(&a, &b, sizeof(a)) == 0;
}

// The camera that a draw was seen by. Its own if the scenery tells how that one moved, or else another one of the view.
const ViewCamera* camera_of(const FrameTransformSnapshot& transform) noexcept {
  const ViewCamera* found = nullptr;
  for (const auto& camera : s_cameras) {
    if (camera.viewport != transform.viewportIdentity) {
      continue;
    }
    if (camera.toPrevious && same_projection(camera.projection, transform.projection)) {
      return &camera;
    }
    if (found == nullptr || (camera.toPrevious && !found->toPrevious)) {
      found = &camera;
    }
  }
  return found;
}

void find_cameras(const std::vector<size_t>& partners) {
  // A camera that is followed changes its speed gradually. A cannon starts within a frame, with 500 units per retrace.
  constexpr double LargestGrowth = 3.0;
  const double largestStart = 450.0 * s_stepRetraces;
  s_previousCameras.swap(s_cameras);
  s_cameras.clear();
  for (size_t i = 0; i < s_currentFrameTransforms.size(); ++i) {
    const auto& entry = s_currentFrameTransforms[i];
    if (entry.flat || partners[i] >= s_previousFrameTransforms.size()) {
      continue;
    }
    const auto& current = entry.transform;
    const auto& previous = s_previousFrameTransforms[partners[i]].transform;
    auto camera = std::ranges::find_if(s_cameras, [&current](const ViewCamera& known) {
      return known.viewport == current.viewportIdentity && same_projection(known.projection, current.projection);
    });
    if (camera == s_cameras.end()) {
      const auto number = std::ranges::count(s_cameras, current.viewportIdentity, &ViewCamera::viewport);
      s_cameras.push_back({.viewport = current.viewportIdentity,
                           .projection = current.projection,
                           .number = static_cast<uint32_t>(number),
                           .previousEntry = partners[i]});
      camera = s_cameras.end() - 1;
    }
    if (entry.solid && !current.indexedMatrices && !previous.indexedMatrices) {
      camera->vote.add(previous.position, current.position, entry.vertices);
    }
  }
  for (auto& camera : s_cameras) {
    camera.toPrevious = camera.vote.decide();
    if (!camera.toPrevious) {
      continue;
    }
    const auto& rows = camera.toPrevious->rows;
    camera.step = std::hypot(rows[0][3], rows[1][3], rows[2][3]);
    const auto before = std::ranges::find_if(s_previousCameras, [&camera](const ViewCamera& known) {
      return known.viewport == camera.viewport && known.number == camera.number;
    });
    const double largest = before != s_previousCameras.end() && before->toPrevious
                               ? before->step * LargestGrowth + largestStart
                               : maximum_translation();
    camera.cut = camera.step > largest || looks_elsewhere(camera.projection, *camera.toPrevious);
    if (camera.cut) {
      s_diagCuts.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

constexpr uint32_t NoQuad = UINT32_MAX;
// For each quad of the frame the same object's in the previous one, or NoQuad.
std::vector<uint32_t> s_previousQuads;

// Finds the objects of the quads again. A draw's partner is the one that had its first known object.
void pair_quads(std::vector<size_t>& partners) {
  struct Key {
    HashType key = 0;
    uint32_t quad = 0;

    auto operator<=>(const Key&) const = default;
  };
  static std::vector<Key> current;
  static std::vector<Key> previous;
  s_previousQuads.assign(s_blocks.quads.size(), NoQuad);
  if (s_blocks.quads.empty() || s_previousBlocks.quads.empty() ||
      s_previousBlocks.draws.size() != s_previousFrameTransforms.size()) {
    return;
  }
  const auto list = [](const std::vector<RecordedQuad>& quads, const std::vector<FrameTransformEntry>& entries,
                       std::vector<Key>& keys) {
    keys.clear();
    for (uint32_t i = 0; i < quads.size(); ++i) {
      if (!entries[quads[i].draw].kept) {
        keys.push_back({.key = quads[i].key, .quad = i});
      }
    }
    std::ranges::sort(keys);
  };
  list(s_blocks.quads, s_currentFrameTransforms, current);
  list(s_previousBlocks.quads, s_previousFrameTransforms, previous);
  // An object that is drawn several times is so in the same order.
  for (size_t c = 0, p = 0; c < current.size() && p < previous.size();) {
    if (current[c].key == previous[p].key) {
      s_previousQuads[current[c++].quad] = previous[p++].quad;
    } else if (current[c].key < previous[p].key) {
      ++c;
    } else {
      ++p;
    }
  }
  for (uint32_t i = 0; i < s_blocks.quads.size(); ++i) {
    auto& partner = partners[s_blocks.quads[i].draw];
    if (s_previousQuads[i] != NoQuad && partner == SIZE_MAX) {
      partner = s_previousBlocks.quads[s_previousQuads[i]].draw;
    }
  }
}

std::array<float, 3> middle_of(const Corners& corners) noexcept {
  std::array<float, 3> middle{};
  for (const auto& corner : corners) {
    for (size_t axis = 0; axis < 3; ++axis) {
      middle[axis] += corner[axis] * 0.25f;
    }
  }
  return middle;
}

// A quad on its way: its middle goes straight on, and the corners turn and grow around it.
Corners blend_corners(const Corners& from, const Corners& to, float weight) noexcept {
  const auto start = middle_of(from);
  const auto end = middle_of(to);
  std::array<std::array<float, 3>, 4> before{};
  std::array<std::array<float, 3>, 4> after{};
  bool turnedAround = false;
  for (size_t corner = 0; corner < before.size(); ++corner) {
    for (size_t axis = 0; axis < 3; ++axis) {
      before[corner][axis] = from[corner][axis] - start[axis];
      after[corner][axis] = to[corner][axis] - end[axis];
    }
    turnedAround = turnedAround || dot3(before[corner], after[corner]) < 0.0f;
  }
  Corners blended{};
  for (size_t corner = 0; corner < before.size(); ++corner) {
    std::array<float, 3> way = after[corner];
    for (size_t axis = 0; axis < 3 && !turnedAround; ++axis) {
      way[axis] = before[corner][axis] + (after[corner][axis] - before[corner][axis]) * weight;
    }
    const float wayLength = std::sqrt(dot3(way, way));
    const float startLength = std::sqrt(dot3(before[corner], before[corner]));
    const float endLength = std::sqrt(dot3(after[corner], after[corner]));
    const float length = std::max(startLength + (endLength - startLength) * weight, 0.0f);
    const float scale = wayLength > kMinimumScale ? length / wayLength : 0.0f;
    for (size_t axis = 0; axis < 3; ++axis) {
      blended[corner][axis] = start[axis] + (end[axis] - start[axis]) * weight + way[axis] * scale;
    }
  }
  return blended;
}

// Whether a draw's transforms differ between the two frames.
bool moves(const FrameTransformSnapshot& current, const PreparedTransformInterpolation& prepared,
           const std::vector<PreparedAffinePair>& pairs) noexcept {
  if (prepared.previousProjectionEntry < s_previousFrameTransforms.size() &&
      std::memcmp(&s_previousFrameTransforms[prepared.previousProjectionEntry].transform.projection,
                  &current.projection, sizeof(current.projection)) != 0) {
    return true;
  }
  const auto differs = [&](size_t pair) {
    return pair != kNoPreparedPair &&
           ((pairs[pair].valid && !pairs[pair].identical) || (pairs[pair + 1].valid && !pairs[pair + 1].identical));
  };
  return current.indexedMatrices ? std::ranges::any_of(prepared.indexedPairOffsets, differs)
                                 : differs(prepared.nonIndexedPairOffset);
}

// A draw that looks different between the two frames.
struct BlendedDraw {
  uint32_t draw = 0;
  // Something in its block changes: its transforms, or the rest.
  bool block = false;
  FieldBlender::Changes fields;
  // Its reflections in the list of those that spin along with it.
  uint32_t firstReflection = 0;
  uint32_t reflections = 0;
  // Its quads move.
  bool vertices = false;
  // Leads back from what the camera sees to the numbers in them.
  Mat3x4<float> toVertices{};
};
// The texture matrix of a reflection on a part that spins: it turns as the part itself does.
struct SpinningReflection {
  uint16_t offset = 0;
  PreparedAffinePair pair;
};

// Whether the bases of a draw's valid transforms turned past 90 degrees.
bool turned(const FrameTransformSnapshot& current, const PreparedTransformInterpolation& prepared,
            const std::vector<PreparedAffinePair>& pairs) noexcept {
  return current.indexedMatrices
             ? std::ranges::any_of(prepared.indexedPairOffsets,
                                   [&](size_t pair) { return pair != kNoPreparedPair && pairs[pair].turned; })
             : pairs[prepared.nonIndexedPairOffset].turned;
}

// `origins` has where each quad was in the previous frame, or where it is if it does not move. Returns whether anything
// differs from the previous frame.
bool write_blended_blocks(std::span<const float> weights, size_t extraPictures, bool changesFrame,
                          const std::vector<size_t>& partners,
                          const std::vector<PreparedTransformInterpolation>& preparedTransforms,
                          const std::vector<PreparedAffinePair>& preparedPairs, const std::vector<Corners>& origins,
                          gfx::StagedBytes& uniforms, size_t alignment, std::vector<uint32_t>& copies,
                          gfx::StagedBytes& vertices, std::vector<uint32_t>& vertexCopies) {
  static std::vector<BlendedDraw> movingDraws;
  static std::vector<SpinningReflection> reflections;
  static FieldBlender fields;
  movingDraws.clear();
  reflections.clear();
  fields.clear();
  uint32_t changedDraws = 0;
  const size_t draws = s_blocks.draws.size();
  const bool knowsPrevious = s_previousBlocks.draws.size() == s_previousFrameTransforms.size();
  copies.assign(draws * extraPictures, NoBlendedCopy);
  vertexCopies.assign(s_blocks.quads.empty() ? 0 : draws * extraPictures, NoBlendedCopy);
  for (size_t draw = 0; draw < draws; ++draw) {
    const auto& entry = s_currentFrameTransforms[draw];
    const auto& current = entry.transform;
    const auto& prepared = preparedTransforms[draw];
    const auto& block = s_blocks.draws[draw];
    BlendedDraw moving{.draw = static_cast<uint32_t>(draw)};
    const bool valid = current.indexedMatrices ? prepared.indexedValid
                       : entry.owned           ? prepared.previousProjectionEntry != kNoPreparedPair
                                               : prepared.nonIndexedPairOffset != kNoPreparedPair &&
                                           preparedPairs[prepared.nonIndexedPairOffset].valid;
    const size_t partner = partners[draw];
    if (valid && knowsPrevious && partner < s_previousFrameTransforms.size() &&
        s_previousFrameTransforms[partner].identity.pipeline == entry.identity.pipeline &&
        s_previousBlocks.draws[partner].size == block.size) {
      const auto& description = s_blocks.fields[block.fields];
      const auto& before = s_previousBlocks.draws[partner];
      const uint8_t* const previousBytes = s_previousBlocks.bytes.data() + before.offset;
      const uint8_t* const currentBytes = s_blocks.bytes.data() + block.offset;
      const bool spins = !entry.owned && turned(current, prepared, preparedPairs);
      const bool sameTextures = s_previousFrameTransforms[partner].identity.texture == entry.identity.texture;
      moving.fields = fields.compare(description, previousBytes, currentBytes, s_previousBlocks.steps_of(before),
                                     s_blocks.steps_of(block), !spins, sameTextures);
      moving.firstReflection = static_cast<uint32_t>(reflections.size());
      for (size_t i = 0; spins && !current.indexedMatrices && i < description.textureMatricesUsed; ++i) {
        const auto& matrix = description.textureMatrices[i];
        if (matrix.coordinates) {
          continue;
        }
        Mat3x4<float> from{};
        Mat3x4<float> to{};
        std::memcpy(static_cast<void*>(&from), previousBytes + matrix.offset, sizeof(from));
        std::memcpy(static_cast<void*>(&to), currentBytes + matrix.offset, sizeof(to));
        const auto pair = prepare_affine_pair(from, to);
        if (pair.valid && !pair.identical) {
          reflections.push_back({.offset = matrix.offset, .pair = pair});
        }
      }
      moving.reflections = static_cast<uint32_t>(reflections.size()) - moving.firstReflection;
      changedDraws += moving.fields.count + moving.reflections != 0 ? 1u : 0u;
    }
    if (entry.owned) {
      const std::span recordedQuads{s_blocks.quads.data() + block.firstQuad, block.quads};
      const bool moved = !std::ranges::equal(recordedQuads, std::span{origins}.subspan(block.firstQuad, block.quads),
                                             {}, &RecordedQuad::corners);
      const auto back = moved ? Affine::from(current.position).inverse() : std::nullopt;
      const size_t each = size_t{block.quads} * 4 * block.vertexStride;
      if (const auto begin = back ? vertices.reserve(each * extraPictures, 4, 0) : std::nullopt) {
        moving.vertices = true;
        moving.toVertices = back->to_float();
        for (size_t picture = 0; picture < extraPictures; ++picture) {
          vertexCopies[picture * draws + draw] = static_cast<uint32_t>(*begin + picture * each);
        }
      }
    }
    moving.block = moving.fields.count + moving.reflections != 0 ||
                   (!(current.indexedMatrices && !prepared.indexedValid) && moves(current, prepared, preparedPairs));
    if (!moving.block) {
      if (moving.vertices) {
        movingDraws.push_back(moving);
      }
      continue;
    }
    if (extraPictures != 0) {
      const size_t each = AURORA_ALIGN(size_t{block.size}, alignment);
      // The largest block is bound for all of them, so the last one needs that much room behind it. Without room the
      // draw does not move in between.
      const auto begin = uniforms.reserve(each * extraPictures, alignment, MaxUniformSize);
      if (!begin) {
        moving.block = false;
        if (moving.vertices) {
          movingDraws.push_back(moving);
        }
        continue;
      }
      for (size_t picture = 0; picture < extraPictures; ++picture) {
        copies[picture * draws + draw] = static_cast<uint32_t>(*begin + picture * each);
      }
    }
    movingDraws.push_back(moving);
  }
  s_diagChanged.store(changedDraws, std::memory_order_relaxed);

  const auto blend = [&](size_t index) {
    const auto& moving = movingDraws[index];
    const uint32_t draw = moving.draw;
    const auto& block = s_blocks.draws[draw];
    const auto& current = s_currentFrameTransforms[draw].transform;
    const auto& prepared = preparedTransforms[draw];
    const auto* const projectionBefore =
        prepared.previousProjectionEntry < s_previousFrameTransforms.size()
            ? &s_previousFrameTransforms[prepared.previousProjectionEntry].transform.projection
            : nullptr;
    // Stages the quads as they are at `weight`.
    const auto write_quads = [&](float weight, size_t offset) {
      const size_t quadSize = size_t{4} * block.vertexStride;
      std::array<uint8_t, 4 * std::numeric_limits<uint8_t>::max()> quad;
      for (uint32_t i = 0; i < block.quads; ++i) {
        std::memcpy(quad.data(), s_blocks.vertices.data() + block.vertices + i * quadSize, quadSize);
        const auto corners =
            blend_corners(origins[block.firstQuad + i], s_blocks.quads[block.firstQuad + i].corners, weight);
        for (size_t corner = 0; corner < corners.size(); ++corner) {
          const auto& [x, y, z] = corners[corner];
          size_t axis = 0;
          for (const auto* row : {&moving.toVertices.m0, &moving.toVertices.m1, &moving.toVertices.m2}) {
            const float value = row->x() * x + row->y() * y + row->z() * z + row->w();
            const uint32_t bits = bswap(std::bit_cast<uint32_t>(value));
            std::memcpy(quad.data() + corner * block.vertexStride + axis++ * sizeof(bits), &bits, sizeof(bits));
          }
        }
        vertices.write(offset + i * quadSize, quad.data(), quadSize);
      }
    };
    if (moving.vertices) {
      for (size_t picture = 0; picture < extraPictures; ++picture) {
        write_quads(weights[picture], vertexCopies[picture * draws + draw]);
      }
      if (changesFrame) {
        write_quads(weights.back(), block.stagedVertices);
      }
    }
    if (!moving.block) {
      return;
    }
    const uint8_t* const recorded = s_blocks.bytes.data() + block.offset;
    // Complete in ordinary memory first: the staging is written once and in order.
    alignas(16) std::array<uint8_t, MaxUniformSize> scratch;
    std::memcpy(scratch.data(), recorded, block.size);
    // Stages the draw's block as it is at `weight`.
    const auto write_block = [&](float weight, size_t offset) {
      const auto put = [&](size_t field, const auto& value) {
        std::memcpy(scratch.data() + field, &value, sizeof(value));
      };
      if (projectionBefore != nullptr) {
        put(block.projectionOffset, interpolate_projection(*projectionBefore, current.projection, weight));
      }
      const auto write_slot = [&](size_t slot, size_t pair) {
        if (pair == kNoPreparedPair) {
          return;
        }
        Mat3x4<float> position{};
        Mat3x4<float> normal{};
        evaluate_affine_pair(preparedPairs[pair], weight, position);
        evaluate_affine_pair(preparedPairs[pair + 1], weight, normal);
        put(block.positionOffset + slot * sizeof(position), position);
        put(block.normalOffset + slot * sizeof(normal), normal);
      };
      if (!current.indexedMatrices) {
        write_slot(block.currentMatrix, prepared.nonIndexedPairOffset);
      }
      for (size_t slot = 0; current.indexedMatrices && slot < MaxPnMtx; ++slot) {
        if ((current.usedMatrixMask & (1u << slot)) != 0) {
          write_slot(slot, prepared.indexedPairOffsets[slot]);
        }
      }
      for (const auto& reflection : std::span{reflections}.subspan(moving.firstReflection, moving.reflections)) {
        Mat3x4<float> matrix{};
        evaluate_affine_pair(reflection.pair, weight, matrix);
        put(reflection.offset, matrix);
      }
      fields.write(moving.fields, recorded, weight, scratch.data());
      uniforms.write(offset, scratch.data(), block.size);
    };
    for (size_t picture = 0; picture < extraPictures; ++picture) {
      write_block(weights[picture], copies[picture * draws + draw]);
    }
    if (changesFrame) {
      write_block(weights.back(), block.stagedOffset);
    }
  };
  // A handful of draws costs more to schedule than to blend. The pool stands in for std::execution::par, which libc++
  // does not provide at all.
  constexpr size_t FewDraws = 64;
  if (movingDraws.size() < FewDraws) {
    for (size_t i = 0; i < movingDraws.size(); ++i) {
      blend(i);
    }
  } else {
    InterpolationWorkerPool::instance().run(movingDraws.size(), blend);
  }
  return !movingDraws.empty();
}

// Adds the panes in s_handedPanes to what write_blended_blocks made. Returns whether there are any.
bool write_handed_panes(std::span<const float> weights, size_t extraPictures, bool changesFrame,
                        gfx::StagedBytes& uniforms, size_t alignment, std::vector<uint32_t>& copies,
                        std::vector<WGPUBindGroup>& textures) {
  if (s_handedPanes.empty() || s_previousBlocks.draws.size() != s_previousFrameTransforms.size()) {
    return false;
  }
  static FieldBlender fields;
  fields.clear();
  const size_t draws = s_blocks.draws.size();
  for (const auto& pane : s_handedPanes) {
    const auto& entry = s_currentFrameTransforms[pane.draw];
    const auto& last = s_previousFrameTransforms[pane.before];
    const auto& block = s_blocks.draws[pane.draw];
    const auto& lastBlock = s_previousBlocks.draws[pane.before];
    const auto alike = [&](const FrameTransformEntry& other, const RecordedBlock& otherBlock) {
      return other.identity.pipeline == entry.identity.pipeline && otherBlock.size == block.size;
    };
    // Its picture changes its colors on the way from the upper pane to the lower one.
    const bool given = pane.giver != HandedPane::None &&
                       alike(s_previousFrameTransforms[pane.giver], s_previousBlocks.draws[pane.giver]) &&
                       alike(s_currentFrameTransforms[pane.taker], s_blocks.draws[pane.taker]);
    FieldBlender::Changes changes;
    if (given) {
      const auto& from = s_previousBlocks.draws[pane.giver];
      const auto& to = s_blocks.draws[pane.taker];
      changes = fields.compare(s_blocks.fields[to.fields], s_previousBlocks.bytes.data() + from.offset,
                               s_blocks.bytes.data() + to.offset, s_previousBlocks.steps_of(from),
                               s_blocks.steps_of(to), true, true);
    }
    const bool knowsLast = alike(last, lastBlock) && last.textures != nullptr;
    alignas(16) std::array<uint8_t, MaxUniformSize> scratch;
    // Puts the pane as it is at `moment` into the scratch block. Returns the textures of the previous frame if it still
    // has those.
    const auto write_state = [&](float moment) -> WGPUBindGroup {
      const bool handedOn = moment >= pane.turn.handover();
      const RecordedBlock* base = &block;
      const uint8_t* bytes = s_blocks.bytes.data();
      if (!handedOn && pane.upper && given) {
        // The picture that is on its way, as the lower pane has it.
        base = &s_blocks.draws[pane.taker];
      } else if (!handedOn) {
        base = &lastBlock;
        bytes = s_previousBlocks.bytes.data();
      }
      std::memcpy(scratch.data(), bytes + base->offset, block.size);
      if (given && handedOn != pane.upper) {
        fields.write(changes, bytes + base->offset, moment, scratch.data());
      }
      const auto sides = pane.turn.at(moment);
      const auto& side = pane.upper ? sides.upper : sides.lower;
      const auto& other = pane.upper ? sides.lower : sides.upper;
      const auto between = [moment](float from, float to) { return from + (to - from) * moment; };
      Mat3x4<float> position = entry.transform.position;
      position.m0.w() = between(last.transform.position.m0.w(), position.m0.w());
      position.m1.y() = side.open * pane.height;
      position.m1.w() = side.middle + pane.beside * other.open;
      position.m2.w() = between(last.transform.position.m2.w(), position.m2.w());
      std::memcpy(scratch.data() + base->positionOffset + base->currentMatrix * sizeof(position), &position,
                  sizeof(position));
      return !handedOn && last.identity.texture != entry.identity.texture ? last.textures : nullptr;
    };
    // The frame itself has its own textures and no others.
    if (changesFrame) {
      write_state(std::max(weights.back(), pane.turn.handover()));
      uniforms.write(block.stagedOffset, scratch.data(), block.size);
    }
    const size_t each = AURORA_ALIGN(size_t{block.size}, alignment);
    const auto begin =
        extraPictures != 0 ? uniforms.reserve(each * extraPictures, alignment, MaxUniformSize) : std::nullopt;
    if (!begin) {
      continue;
    }
    for (size_t picture = 0; picture < extraPictures; ++picture) {
      const float moment = knowsLast ? weights[picture] : std::max(weights[picture], pane.turn.handover());
      const WGPUBindGroup lastTextures = write_state(moment);
      const size_t offset = *begin + picture * each;
      uniforms.write(offset, scratch.data(), block.size);
      copies[picture * draws + pane.draw] = static_cast<uint32_t>(offset);
      if (lastTextures != nullptr) {
        textures.resize(draws * extraPictures, nullptr);
        textures[picture * draws + pane.draw] = lastTextures;
      }
    }
  }
  return true;
}
} // namespace

bool finalize_frame_interpolation(std::span<const float> weights, gfx::StagedBytes& uniforms, size_t alignment,
                                  std::vector<uint32_t>& blockCopies, gfx::StagedBytes& vertices,
                                  std::vector<uint32_t>& vertexCopies, std::vector<WGPUBindGroup>& textures) {
  s_handedPanes.clear();
  blockCopies.clear();
  vertexCopies.clear();
  textures.clear();
  // A picture this close to the end of the frame is the frame.
  constexpr float EndWeight = 0.998f;
  const size_t extraPictures = weights.empty() ? 0 : weights.size() - 1;
  std::vector<float> limited;
  if (s_needsNativePose && !weights.empty()) {
    // guest reads must see the real pose, and no earlier picture may run past it.
    limited.assign(weights.begin(), weights.end());
    for (auto& weight : limited) weight = std::min(weight, 1.f);
    limited.back() = 1.f;
    weights = limited;
  }
  const bool changesFrame = !weights.empty() && std::abs(weights.back() - 1.0f) > 1.0f - EndWeight;
  const bool blending = extraPictures != 0 || changesFrame;
  bool moves = false;
  // Below this bound a direct all-pairs build is cheaper than setting up the
  // spatial grid; the produced edge set is identical either way.
  constexpr size_t kAllPairsEdgeLimit = 1024;
  // Bounds the all-pairs cost for indexed groups, which have no single translation to
  // bucket on. Non-indexed groups of any size use the grid instead.
  constexpr size_t kMaximumAssignmentEdges = 16384;
  // Hard bound for the grid path; only a swarm co-located within one cell reaches it,
  // which is the CPU-deformed shape the ordered fallback exists for.
  constexpr size_t kMaximumGridEdges = 65536;

  struct MatchEdge {
    float distance = std::numeric_limits<float>::infinity();
    bool sameTexture = false;
    size_t previous = SIZE_MAX;
    size_t current = SIZE_MAX;
  };

  // Frame-persistent matching scratch: sized to the frame's draw count, so a
  // stable scene performs no matching allocations at all after warm-up.
  static std::vector<size_t> currentToPrevious;
  static std::vector<uint8_t> previousMatched;
  static std::vector<uint8_t> currentMatched;
  static std::vector<size_t> groupCurrentIndices;
  static std::vector<size_t> groupPreviousIndices;
  static std::vector<MatchEdge> edges;
  static std::unordered_map<uint64_t, std::vector<uint32_t>> gridCells;
  currentToPrevious.assign(s_currentFrameTransforms.size(), SIZE_MAX);
  previousMatched.assign(s_previousFrameTransforms.size(), 0);
  // A draw that the guest keeps a picture of has no past.
  currentMatched.clear();
  for (const auto& entry : s_currentFrameTransforms) {
    currentMatched.push_back(entry.kept ? 1 : 0);
  }

  // Quantizes a translation onto the matching grid. Cell size equals the gate distance,
  // so every acceptable pair lies within one cell along every axis.
  constexpr uint64_t kInvalidCell = std::numeric_limits<uint64_t>::max();
  const float inverseCell = 1.0f / maximum_translation();
  const auto translation_cell = [inverseCell](const Mat3x4<float>& m) noexcept -> uint64_t {
    const float x = m.m0.w();
    const float y = m.m1.w();
    const float z = m.m2.w();
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
      return kInvalidCell;
    }
    constexpr int64_t kBias = int64_t{1} << 20;
    const int64_t cx = static_cast<int64_t>(std::floor(x * inverseCell)) + kBias;
    const int64_t cy = static_cast<int64_t>(std::floor(y * inverseCell)) + kBias;
    const int64_t cz = static_cast<int64_t>(std::floor(z * inverseCell)) + kBias;
    // One cell of margin at each field edge so the +-1 neighbor arithmetic cannot borrow
    // into the next packed coordinate.
    if (cx < 1 || cy < 1 || cz < 1 || cx >= (kBias << 1) - 1 || cy >= (kBias << 1) - 1 ||
        cz >= (kBias << 1) - 1) {
      return kInvalidCell;
    }
    return (static_cast<uint64_t>(cx) << 42) | (static_cast<uint64_t>(cy) << 21) |
           static_cast<uint64_t>(cz);
  };

  const auto matchGroups =
      [&](const auto& currentGroups, const auto& previousGroups,
          bool allowOrderedFallback) {
    for (const auto& [signature, allCurrentIndices] : currentGroups) {
      if (allCurrentIndices.empty()) {
        continue;
      }
      const auto previousIt = previousGroups.find(signature);
      if (previousIt == previousGroups.end() || previousIt->second.empty()) {
        continue;
      }
      groupCurrentIndices.clear();
      groupPreviousIndices.clear();
      for (const size_t index : allCurrentIndices) {
        if (!currentMatched[index]) {
          groupCurrentIndices.push_back(index);
        }
      }
      for (const size_t index : previousIt->second) {
        if (!previousMatched[index]) {
          groupPreviousIndices.push_back(index);
        }
      }
      if (groupCurrentIndices.empty() || groupPreviousIndices.empty()) {
        continue;
      }

      // A unique draw has no identity ambiguity. Keep the conservative
      // interpolation fallback for malformed/non-finite matrices.
      if (groupPreviousIndices.size() == 1 && groupCurrentIndices.size() == 1) {
        if (different_objects(s_previousFrameTransforms[groupPreviousIndices.front()],
                              s_currentFrameTransforms[groupCurrentIndices.front()])) {
          continue;
        }
        currentToPrevious[groupCurrentIndices.front()] = groupPreviousIndices.front();
        previousMatched[groupPreviousIndices.front()] = 1;
        currentMatched[groupCurrentIndices.front()] = 1;
        continue;
      }

      // Drop pairs past the translation gate (`<=` also drops a NaN delta): they can only
      // render as a snap, and matching them steals a neighbor's true partner.
      const auto appendEdge = [&](size_t previousIndex, size_t currentIndex) {
        const auto& previousEntry = s_previousFrameTransforms[previousIndex];
        const auto& currentSnapshot = s_currentFrameTransforms[currentIndex].transform;
        if (!previousEntry.transform.indexedMatrices && !currentSnapshot.indexedMatrices &&
            !within_raw_motion_gate(previousEntry.transform.position, currentSnapshot.position)) {
          return;
        }
        if (different_objects(previousEntry, s_currentFrameTransforms[currentIndex]) ||
            (s_currentFrameTransforms[currentIndex].flat &&
             !continues(previousEntry, s_currentFrameTransforms[currentIndex]))) {
          return;
        }
        const float distance = snapshot_match_distance_squared(previousEntry, currentSnapshot);
        if (std::isfinite(distance)) {
          edges.push_back({
              .distance = distance,
              .sameTexture = previousEntry.identity.texture ==
                             s_currentFrameTransforms[currentIndex].identity.texture,
              .previous = previousIndex,
              .current = currentIndex,
          });
        }
      };

      const auto orderedFallback = [&] {
        // GX preserves submission order for these draws, so pair the leftovers in order
        // once exact identities have claimed their instances.
        if (!allowOrderedFallback) {
          return;
        }
        const size_t pairCount = std::min(groupPreviousIndices.size(), groupCurrentIndices.size());
        for (size_t i = 0; i < pairCount; ++i) {
          // Submission order shifts when the transparent sort reorders or culling drops an
          // instance; leave over-gate pairs unmatched so they snap instead of sweeping.
          const auto& previousEntry = s_previousFrameTransforms[groupPreviousIndices[i]];
          const auto& currentEntry = s_currentFrameTransforms[groupCurrentIndices[i]];
          if (different_objects(previousEntry, currentEntry)) {
            continue;
          }
          if (!previousEntry.transform.indexedMatrices &&
              !currentEntry.transform.indexedMatrices &&
              !within_raw_motion_gate(previousEntry.transform.position, currentEntry.transform.position)) {
            continue;
          }
          currentToPrevious[groupCurrentIndices[i]] = groupPreviousIndices[i];
          previousMatched[groupPreviousIndices[i]] = 1;
          currentMatched[groupCurrentIndices[i]] = 1;
        }
      };

      edges.clear();
      const size_t allPairsEdges = groupPreviousIndices.size() * groupCurrentIndices.size();
      if (allPairsEdges <= kAllPairsEdgeLimit) {
        for (const size_t currentIndex : groupCurrentIndices) {
          for (const size_t previousIndex : groupPreviousIndices) {
            appendEdge(previousIndex, currentIndex);
          }
        }
      } else {
        // Grid buckets need one translation per entry, which mixed or skinned groups lack,
        // so those stay on the bounded all-pairs path.
        bool gridable = true;
        for (const size_t index : groupCurrentIndices) {
          if (s_currentFrameTransforms[index].transform.indexedMatrices) {
            gridable = false;
            break;
          }
        }
        if (gridable) {
          for (const size_t index : groupPreviousIndices) {
            if (s_previousFrameTransforms[index].transform.indexedMatrices) {
              gridable = false;
              break;
            }
          }
        }
        if (!gridable) {
          if (groupPreviousIndices.size() > kMaximumAssignmentEdges / groupCurrentIndices.size()) {
            orderedFallback();
            continue;
          }
          for (const size_t currentIndex : groupCurrentIndices) {
            for (const size_t previousIndex : groupPreviousIndices) {
              appendEdge(previousIndex, currentIndex);
            }
          }
        } else {
          // Previous entries are matched against their predicted position, so bucket them by
          // that same reference (see snapshot_match_distance_squared).
          gridCells.clear();
          for (const size_t previousIndex : groupPreviousIndices) {
            const auto& previousEntry = s_previousFrameTransforms[previousIndex];
            const Mat3x4<float>& reference = previousEntry.hasPrediction
                                                 ? previousEntry.predictedPosition
                                                 : previousEntry.transform.position;
            const uint64_t cell = translation_cell(reference);
            if (cell == kInvalidCell) {
              continue;
            }
            gridCells[cell].push_back(static_cast<uint32_t>(previousIndex));
          }
          bool overflowed = false;
          for (const size_t currentIndex : groupCurrentIndices) {
            const auto& position = s_currentFrameTransforms[currentIndex].transform.position;
            const uint64_t cell = translation_cell(position);
            if (cell == kInvalidCell) {
              continue;
            }
            for (int64_t dx = -1; dx <= 1 && !overflowed; ++dx) {
              for (int64_t dy = -1; dy <= 1 && !overflowed; ++dy) {
                for (int64_t dz = -1; dz <= 1 && !overflowed; ++dz) {
                  const uint64_t neighbor = cell + (static_cast<uint64_t>(dx) << 42) +
                                            (static_cast<uint64_t>(dy) << 21) +
                                            static_cast<uint64_t>(dz);
                  const auto cellIt = gridCells.find(neighbor);
                  if (cellIt == gridCells.end()) {
                    continue;
                  }
                  for (const uint32_t previousIndex : cellIt->second) {
                    appendEdge(previousIndex, currentIndex);
                    if (edges.size() > kMaximumGridEdges) {
                      overflowed = true;
                      break;
                    }
                  }
                }
              }
            }
            if (overflowed) {
              break;
            }
          }
          if (overflowed) {
            orderedFallback();
            continue;
          }
        }
      }

      // Co-located layers tie on distance; keep each on the texture it had.
      std::sort(edges.begin(), edges.end(), [](const MatchEdge& lhs, const MatchEdge& rhs) {
        if (lhs.distance != rhs.distance) {
          return lhs.distance < rhs.distance;
        }
        return lhs.sameTexture && !rhs.sameTexture;
      });
      const auto assign = [&](bool sameTextureFirst, double& cost) {
        size_t pairs = 0;
        cost = 0.0;
        for (int pass = sameTextureFirst ? 0 : 1; pass < 2; ++pass) {
          const bool sameTextureOnly = pass == 0;
          for (const auto& edge : edges) {
            if ((sameTextureOnly && !edge.sameTexture) || previousMatched[edge.previous] ||
                currentMatched[edge.current]) {
              continue;
            }
            currentToPrevious[edge.current] = edge.previous;
            previousMatched[edge.previous] = 1;
            currentMatched[edge.current] = 1;
            cost += edge.distance;
            ++pairs;
          }
        }
        return pairs;
      };
      const auto unassign = [&] {
        for (const size_t currentIndex : groupCurrentIndices) {
          if (currentMatched[currentIndex]) {
            previousMatched[currentToPrevious[currentIndex]] = 0;
            currentMatched[currentIndex] = 0;
            currentToPrevious[currentIndex] = SIZE_MAX;
          }
        }
      };
      double nearestCost = 0.0;
      const size_t nearestPairs = assign(false, nearestCost);
      // Nearest-first lets a flashing look-alike keep its own history, but look-alikes that keep
      // their textures are told apart better by texture when that explains the motion with less.
      // Draws left over after the texture pass must pair as nearest-first paired them.
      if (std::any_of(edges.begin(), edges.end(), [](const MatchEdge& edge) { return !edge.sameTexture; })) {
        static std::vector<size_t> nearestPrevious;
        nearestPrevious.clear();
        for (const size_t currentIndex : groupCurrentIndices) {
          nearestPrevious.push_back(currentToPrevious[currentIndex]);
        }
        unassign();
        double sameTextureCost = 0.0;
        const size_t sameTexturePairs = assign(true, sameTextureCost);
        bool leftoversAgree = true;
        for (size_t i = 0; i < groupCurrentIndices.size() && leftoversAgree; ++i) {
          const size_t currentIndex = groupCurrentIndices[i];
          const size_t previousIndex = currentToPrevious[currentIndex];
          leftoversAgree = !currentMatched[currentIndex] || previousIndex == nearestPrevious[i] ||
                           s_previousFrameTransforms[previousIndex].identity.texture ==
                               s_currentFrameTransforms[currentIndex].identity.texture;
        }
        if (!leftoversAgree || sameTexturePairs < nearestPairs || sameTextureCost >= nearestCost) {
          unassign();
          assign(false, nearestCost);
        }
      }
    }
  };
  uint32_t placedDraws = 0;
  const auto accept = [&](size_t previousIndex, size_t currentIndex) {
    currentToPrevious[currentIndex] = previousIndex;
    previousMatched[previousIndex] = 1;
    currentMatched[currentIndex] = 1;
    ++placedDraws;
  };
  const auto reject = [&](size_t previousIndex, size_t currentIndex) {
    previousMatched[previousIndex] = 1;
    currentMatched[currentIndex] = 1;
  };
  static std::vector<PlacedDraw> currentPlaced;
  static std::vector<PlacedDraw> previousPlaced;
  // First what the names of the matrices tell, or their places in memory. A draw that has no look-alike needs no
  // telling by its place.
  const auto look = [](const FrameTransformEntry& entry) { return entry.identity.combined; };
  const auto shape = [](const FrameTransformEntry& entry) { return entry.identity.shape; };
  pair_panes(currentMatched, previousMatched, accept);
  pair_objects(currentMatched, previousMatched, look, accept, reject);
  for (const auto& [signature, currentIndices] : s_currentTransformIndices) {
    if (currentIndices.empty()) {
      continue;
    }
    const auto previousIndices = s_previousTransformIndices.find(signature);
    if (previousIndices == s_previousTransformIndices.end() || previousIndices->second.empty() ||
        currentIndices.size() + previousIndices->second.size() == 2) {
      continue;
    }
    const auto list = [](const std::vector<size_t>& indices, const std::vector<FrameTransformEntry>& entries,
                         const std::vector<uint8_t>& matched, std::vector<PlacedDraw>& placed) {
      placed.clear();
      for (const size_t index : indices) {
        if (entries[index].source != 0 && !has_name(entries[index].source) && matched[index] == 0) {
          placed.push_back({.source = entries[index].source, .draw = index});
        }
      }
      std::ranges::sort(placed, {}, &PlacedDraw::source);
    };
    list(currentIndices, s_currentFrameTransforms, currentMatched, currentPlaced);
    list(previousIndices->second, s_previousFrameTransforms, previousMatched, previousPlaced);
    pair_nearest_places(currentPlaced, previousPlaced, accept);
  }
  matchGroups(s_currentTransformIndices, s_previousTransformIndices, false);
  // An object that changes its material (a star, a fade) is still the same.
  pair_objects(currentMatched, previousMatched, shape, accept, reject);
  list_placed_draws(s_currentFrameTransforms, currentMatched, false, Sources::Places, shape, currentPlaced);
  list_placed_draws(s_previousFrameTransforms, previousMatched, false, Sources::Places, shape, previousPlaced);
  for (size_t c = 0, p = 0; c < currentPlaced.size() && p < previousPlaced.size();) {
    const HashType group = std::max(currentPlaced[c].group, previousPlaced[p].group);
    const auto run = [group](const std::vector<PlacedDraw>& placed, size_t& at) {
      while (at < placed.size() && placed[at].group < group) {
        ++at;
      }
      const size_t begin = at;
      while (at < placed.size() && placed[at].group == group) {
        ++at;
      }
      return std::span{placed}.subspan(begin, at - begin);
    };
    const auto currentRun = run(currentPlaced, c);
    const auto previousRun = run(previousPlaced, p);
    pair_nearest_places(currentRun, previousRun, accept);
  }
  // And so is one that changes its geometry, for another level of detail or an animation of its vertices. Any draw with
  // its matrix knows where it was.
  const auto view = [](const FrameTransformEntry& entry) { return entry.transform.viewportIdentity; };
  static std::vector<uint8_t> none;
  none.assign(s_previousFrameTransforms.size(), 0);
  list_placed_draws(s_currentFrameTransforms, currentMatched, false, Sources::Names, view, currentPlaced);
  list_placed_draws(s_previousFrameTransforms, none, false, Sources::Names, view, previousPlaced);
  for (const auto& draw : currentPlaced) {
    const auto place = [](const PlacedDraw& placed) { return std::pair{placed.group, placed.source}; };
    for (const auto& known : std::ranges::equal_range(previousPlaced, place(draw), {}, place)) {
      const auto& before = s_previousFrameTransforms[known.draw];
      if (before.transform.indexedMatrices || !continues(before, s_currentFrameTransforms[draw.draw])) {
        continue;
      }
      currentToPrevious[draw.draw] = known.draw;
      currentMatched[draw.draw] = 1;
      ++placedDraws;
      break;
    }
  }
  matchGroups(s_currentStableTransformIndices, s_previousStableTransformIndices, true);
  if (blending && s_paneHandover.load(std::memory_order_relaxed)) {
    find_turning_drums(currentToPrevious);
  }
  s_diagPlaced.store(placedDraws, std::memory_order_relaxed);

  s_perspectiveMatches = 0;
  for (size_t i = 0; i < currentToPrevious.size(); ++i) {
    s_perspectiveMatches += currentToPrevious[i] != SIZE_MAX && !s_currentFrameTransforms[i].flat ? 1u : 0u;
  }
  pair_quads(currentToPrevious);
  // Interpolation never pauses on match quality: an unmatched draw just renders its
  // end-frame state, while a ratio gate flapped the whole output cadence instead.
  const bool eligible = frame_interpolation_active();

  // Overlay observability: the live match ratio, and how often the scene sits in
  // low-match territory where most draws look the same in all pictures.
  {
    constexpr uint32_t kLowMatchPercent = 55;
    s_diagCandidates.store(s_perspectiveCandidates, std::memory_order_relaxed);
    s_diagMatchable.store(s_perspectiveMatchable, std::memory_order_relaxed);
    s_diagMatches.store(s_perspectiveMatches, std::memory_order_relaxed);
    s_diagPictures.store(static_cast<uint32_t>(weights.size()), std::memory_order_relaxed);
    if (eligible) {
      s_diagFramesSealed.fetch_add(1, std::memory_order_relaxed);
      if (s_perspectiveMatchable != 0 &&
          s_perspectiveMatches * 100 < s_perspectiveMatchable * kLowMatchPercent) {
        s_diagFramesLowMatch.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }

  // Only ordinary one-matrix draws use motion prediction. Indexed draws keep the slot
  // identity encoded by PNMTXIDX and are prepared as one coherent draw below.
  for (size_t currentIndex = 0; currentIndex < currentToPrevious.size(); ++currentIndex) {
    const size_t previousIndex = currentToPrevious[currentIndex];
    if (previousIndex == SIZE_MAX) {
      continue;
    }
    auto& currentEntry = s_currentFrameTransforms[currentIndex];
    const auto& previousEntry = s_previousFrameTransforms[previousIndex];
    if (currentEntry.transform.indexedMatrices || previousEntry.transform.indexedMatrices) {
      continue;
    }
    // Seed the next frame's matching with a constant-velocity reference, but never from
    // a pair past the raw gate: extrapolating a camera-turn sweep misplaces the reference as soon as
    // the turn eases (NaN fails the gate too).
    if (within_raw_motion_gate(previousEntry.transform.position, currentEntry.transform.position)) {
      currentEntry.predictedPosition = extrapolate_transform(previousEntry.transform.position,
                                                             currentEntry.transform.position);
      currentEntry.hasPrediction = true;
    }
  }

  if (!eligible) {
    s_diagFrozen.store(0, std::memory_order_relaxed);
    s_diagFrozenMoved.store(0, std::memory_order_relaxed);
    s_diagFrozenTurned.store(0, std::memory_order_relaxed);
    s_diagArc.store(0, std::memory_order_relaxed);
  }
  s_diagSpinning.store(0, std::memory_order_relaxed);
  s_diagChanged.store(0, std::memory_order_relaxed);
  s_diagFlat.store(0, std::memory_order_relaxed);
  s_diagCarried.store(0, std::memory_order_relaxed);
  s_diagQuads.store(0, std::memory_order_relaxed);
  s_diagNewQuads.store(0, std::memory_order_relaxed);
  if (eligible) {
    // Prepare each matched pair once: every sample of a draw shares the same
    // previous/current matrices. A flat vector keeps the sample tasks parallel.
    std::vector<PreparedTransformInterpolation> preparedTransforms(s_currentFrameTransforms.size());
    std::vector<PreparedAffinePair> preparedPairs;
    preparedPairs.reserve(blending ? s_currentFrameTransforms.size() * 2 : 0);

    uint32_t frozenPairs = 0;
    uint32_t frozenMoved = 0;
    uint32_t frozenTurned = 0;
    uint32_t arcPairs = 0;
    const auto appendPreparedPair = [&](const Mat3x4<float>& previousPosition,
                                        const Mat3x4<float>& currentPosition,
                                        const Mat3x4<float>& previousNormal,
                                        const Mat3x4<float>& currentNormal,
                                        bool indexed) {
      const size_t pairOffset = preparedPairs.size();
      preparedPairs.push_back(indexed ? prepare_indexed_pair(previousPosition, currentPosition)
                                      : prepare_affine_pair(previousPosition, currentPosition));
      const auto& positionPair = preparedPairs.back();
      frozenPairs += positionPair.valid ? 0u : 1u;
      frozenMoved += positionPair.reject == PreparedAffinePair::Reject::Moved ? 1u : 0u;
      arcPairs += positionPair.valid && positionPair.arc ? 1u : 0u;
      preparedPairs.push_back(indexed ? prepare_indexed_pair(previousNormal, currentNormal)
                                      : prepare_affine_pair(previousNormal, currentNormal));
      if (indexed) {
        // Lighting follows whichever way the mesh itself is drawn.
        preparedPairs.back().turned = preparedPairs[pairOffset].turned;
      }
      return pairOffset;
    };

    // Content-keyed palette pairing: a mesh split across draws repeats bone matrices byte
    // for byte, so a chunk with no partner of its own can borrow a sibling's.
    static std::vector<int32_t> paletteDrawIndex; // draw -> compact palette index
    static std::vector<uint32_t> paletteDraws;    // compact palette index -> draw
    paletteDrawIndex.assign(s_currentFrameTransforms.size(), -1);
    paletteDraws.clear();
    for (size_t drawIndex = 0; drawIndex < s_currentFrameTransforms.size(); ++drawIndex) {
      const auto& transform = s_currentFrameTransforms[drawIndex].transform;
      if (!transform.indexedMatrices || transform.usedMatrixMask == 0) {
        continue;
      }
      paletteDrawIndex[drawIndex] = static_cast<int32_t>(paletteDraws.size());
      paletteDraws.push_back(static_cast<uint32_t>(drawIndex));
    }

    struct PaletteSlotKey {
      HashType hash = 0;
      uint32_t palette = 0;
      uint32_t slot = 0;
    };
    static std::vector<PaletteSlotKey> paletteSlotKeys;
    static std::vector<ResolvedSlot> resolvedSlots;
    static std::vector<size_t> resolvedProjectionEntry;
    paletteSlotKeys.clear();
    resolvedSlots.assign(paletteDraws.size() * MaxPnMtx, ResolvedSlot{});
    resolvedProjectionEntry.assign(paletteDraws.size(), kNoPreparedPair);

    for (uint32_t palette = 0; palette < paletteDraws.size(); ++palette) {
      const auto& transform = s_currentFrameTransforms[paletteDraws[palette]].transform;
      for (uint32_t slot = 0; slot < MaxPnMtx; ++slot) {
        if ((transform.usedMatrixMask & (1u << slot)) == 0) {
          continue;
        }
        paletteSlotKeys.push_back({combine_identity(transform.indexedMatrices->slotHash[slot],
                                                   transform.viewportIdentity), palette, slot});
      }
    }
    std::sort(paletteSlotKeys.begin(), paletteSlotKeys.end(),
              [](const PaletteSlotKey& lhs, const PaletteSlotKey& rhs) {
                if (lhs.hash != rhs.hash) {
                  return lhs.hash < rhs.hash;
                }
                if (lhs.palette != rhs.palette) {
                  return lhs.palette < rhs.palette;
                }
                return lhs.slot < rhs.slot;
              });

    for (size_t runStart = 0; runStart < paletteSlotKeys.size();) {
      size_t runEnd = runStart + 1;
      while (runEnd < paletteSlotKeys.size() &&
             paletteSlotKeys[runEnd].hash == paletteSlotKeys[runStart].hash) {
        ++runEnd;
      }
      // Where this matrix was last frame, per the draws that did match. Partners that
      // disagree mean no single previous pose, so the coupled unit duplicates.
      const Mat3x4<float>* sourcePosition = nullptr;
      const Mat3x4<float>* sourceNormal = nullptr;
      size_t sourceEntry = kNoPreparedPair;
      HashType sourceHash = 0;
      bool ambiguous = false;
      for (size_t keyIndex = runStart; keyIndex < runEnd && !ambiguous; ++keyIndex) {
        const uint32_t drawIndex = paletteDraws[paletteSlotKeys[keyIndex].palette];
        const size_t previousIndex = currentToPrevious[drawIndex];
        if (previousIndex >= s_previousFrameTransforms.size()) {
          continue;
        }
        const auto& current = s_currentFrameTransforms[drawIndex].transform;
        const auto& previous = s_previousFrameTransforms[previousIndex].transform;
        // A slot index is an absolute palette address, which is why it pairs matched draws
        // and why a changed layout invalidates every slot as a source.
        if (!previous.indexedMatrices || previous.usedMatrixMask != current.usedMatrixMask) {
          continue;
        }
        const uint32_t slot = paletteSlotKeys[keyIndex].slot;
        const HashType candidateHash = previous.indexedMatrices->slotHash[slot];
        if (sourcePosition == nullptr) {
          sourcePosition = &previous.indexedMatrices->position[slot];
          sourceNormal = &previous.indexedMatrices->normal[slot];
          sourceHash = candidateHash;
          sourceEntry = previousIndex;
        } else if (candidateHash != sourceHash) {
          ambiguous = true;
        }
      }
      if (ambiguous || sourcePosition == nullptr) {
        runStart = runEnd;
        continue;
      }
      for (size_t keyIndex = runStart; keyIndex < runEnd; ++keyIndex) {
        const auto& key = paletteSlotKeys[keyIndex];
        resolvedSlots[static_cast<size_t>(key.palette) * MaxPnMtx + key.slot] = {sourcePosition,
                                                                                sourceNormal};
        if (resolvedProjectionEntry[key.palette] == kNoPreparedPair) {
          resolvedProjectionEntry[key.palette] = sourceEntry;
        }
      }
      runStart = runEnd;
    }

    find_cameras(currentToPrevious);

    // Draws that nothing is known about, or that were put elsewhere.
    static std::vector<size_t> strangers;
    strangers.clear();
    uint32_t flatDraws = 0;
    for (size_t draw = 0; blending && draw < s_currentFrameTransforms.size(); ++draw) {
      const auto& entry = s_currentFrameTransforms[draw];
      const auto& current = entry.transform;
      auto& prepared = preparedTransforms[draw];
      if (entry.kept) {
        continue;
      }
      if (entry.flat && !entry.owned) {
        const size_t partner = currentToPrevious[draw];
        if (partner < s_previousFrameTransforms.size() && continues(s_previousFrameTransforms[partner], entry)) {
          const auto& previous = s_previousFrameTransforms[partner].transform;
          prepared.previousProjectionEntry = partner;
          prepared.nonIndexedPairOffset = preparedPairs.size();
          preparedPairs.push_back(prepare_affine_pair(previous.position, current.position));
          preparedPairs.push_back(prepare_affine_pair(previous.normal, current.normal));
          flatDraws += preparedPairs[prepared.nonIndexedPairOffset].identical ? 0u : 1u;
        }
        continue;
      }
      if (const auto* camera = entry.flat ? nullptr : camera_of(current); camera != nullptr && camera->cut) {
        continue;
      }
      if (entry.owned) {
        // Its quads move, and not its matrix.
        prepared.previousProjectionEntry =
            currentToPrevious[draw] < s_previousFrameTransforms.size() ? currentToPrevious[draw] : kNoPreparedPair;
        continue;
      }
      if (current.indexedMatrices) {
        const int32_t palette = paletteDrawIndex[draw];
        if (palette < 0) {
          continue;
        }
        prepared.previousProjectionEntry = resolvedProjectionEntry[palette];
        // A palette is one deformation unit: interpolating only the resolved slots cracks
        // the mesh, so any unresolved slot duplicates the whole current draw.
        bool allSlotsValid = true;
        for (size_t slot = 0; slot < MaxPnMtx; ++slot) {
          if ((current.usedMatrixMask & (1u << slot)) == 0) {
            continue;
          }
          const auto& resolved = resolvedSlots[static_cast<size_t>(palette) * MaxPnMtx + slot];
          if (resolved.position == nullptr) {
            allSlotsValid = false;
            strangers.push_back(draw);
            break;
          }
          const size_t pairOffset =
              appendPreparedPair(*resolved.position, current.indexedMatrices->position[slot],
                                 *resolved.normal, current.indexedMatrices->normal[slot], true);
          prepared.indexedPairOffsets[slot] = pairOffset;
          if (!preparedPairs[pairOffset].valid || !preparedPairs[pairOffset + 1].valid) {
            allSlotsValid = false;
            if (preparedPairs[pairOffset].reject == PreparedAffinePair::Reject::Moved) {
              strangers.push_back(draw);
            }
            break;
          }
        }
        prepared.indexedValid = allSlotsValid;
      } else {
        const size_t previousTransformIndex = currentToPrevious[draw];
        if (previousTransformIndex >= s_previousFrameTransforms.size()) {
          strangers.push_back(draw);
          continue;
        }
        const auto& previous = s_previousFrameTransforms[previousTransformIndex].transform;
        prepared.previousProjectionEntry = previousTransformIndex;
        prepared.nonIndexedPairOffset = appendPreparedPair(
            previous.position, current.position, previous.normal, current.normal, false);
        if (preparedPairs[prepared.nonIndexedPairOffset].reject == PreparedAffinePair::Reject::Moved) {
          strangers.push_back(draw);
        }
      }
    }
    s_diagFlat.store(flatDraws, std::memory_order_relaxed);
    // Rigid draws and bones turned past 90 degrees, tallied per viewport, each bone once: a few are
    // spinning parts, but most of them turning at once is the view flipping (the rear-view camera).
    struct ViewTurn {
      HashType viewport = 0;
      uint32_t judged = 0;
      uint32_t turned = 0;

      [[nodiscard]] bool flipped() const noexcept { return turned * 4 > judged * 3; }
    };
    static std::vector<ViewTurn> viewTurns;
    static std::vector<uint8_t> resetPalettes;
    viewTurns.clear();
    resetPalettes.assign(paletteDraws.size(), 0);
    const auto preparedPalette = [&](uint32_t palette) -> PreparedTransformInterpolation& {
      return preparedTransforms[paletteDraws[palette]];
    };
    const auto viewTurnOfDraw = [&](size_t draw) {
      const HashType viewport = s_currentFrameTransforms[draw].transform.viewportIdentity;
      auto viewTurn = std::find_if(viewTurns.begin(), viewTurns.end(),
                                   [&](const ViewTurn& turn) { return turn.viewport == viewport; });
      if (viewTurn == viewTurns.end()) {
        viewTurn = viewTurns.insert(viewTurns.end(), ViewTurn{.viewport = viewport});
      }
      return viewTurn;
    };
    const auto viewTurnOf = [&](uint32_t palette) { return viewTurnOfDraw(paletteDraws[palette]); };
    for (size_t draw = 0; draw < preparedTransforms.size(); ++draw) {
      const size_t offset = preparedTransforms[draw].nonIndexedPairOffset;
      if (offset != kNoPreparedPair && preparedPairs[offset].valid && !s_currentFrameTransforms[draw].flat) {
        const auto viewTurn = viewTurnOfDraw(draw);
        ++viewTurn->judged;
        viewTurn->turned += preparedPairs[offset].turned ? 1u : 0u;
      }
    }
    // A bone is one run of equal slot hashes, shared by every chunk that uses it.
    const auto forEachBone = [&](const auto& visit) {
      for (size_t runStart = 0; runStart < paletteSlotKeys.size();) {
        size_t runEnd = runStart + 1;
        while (runEnd < paletteSlotKeys.size() && paletteSlotKeys[runEnd].hash == paletteSlotKeys[runStart].hash) {
          ++runEnd;
        }
        visit(std::span{paletteSlotKeys.data() + runStart, runEnd - runStart});
        runStart = runEnd;
      }
    };
    forEachBone([&](std::span<const PaletteSlotKey> bone) {
      const auto judged = std::find_if(bone.begin(), bone.end(), [&](const PaletteSlotKey& key) {
        return preparedPalette(key.palette).indexedValid;
      });
      if (judged == bone.end()) {
        return;
      }
      const auto& resolved = resolvedSlots[static_cast<size_t>(judged->palette) * MaxPnMtx + judged->slot];
      const auto& current = s_currentFrameTransforms[paletteDraws[judged->palette]].transform;
      // Bones hidden by zero scale have no orientation to judge.
      if (!blendable_degenerate(*resolved.position) ||
          !blendable_degenerate(current.indexedMatrices->position[judged->slot])) {
        return;
      }
      const auto viewTurn = viewTurnOf(judged->palette);
      ++viewTurn->judged;
      if (!preparedPairs[preparedPalette(judged->palette).indexedPairOffsets[judged->slot]].turned) {
        return;
      }
      ++viewTurn->turned;
      for (const auto& key : bone) {
        if (preparedPalette(key.palette).indexedValid) {
          resetPalettes[key.palette] = 1;
        }
      }
    });
    // Spreads a flag to every chunk joined to a flagged one through a visible bone.
    const auto spreadThroughBones = [&](std::vector<uint8_t>& flags) {
      for (bool spread = true; spread;) {
        spread = false;
        forEachBone([&](std::span<const PaletteSlotKey> bone) {
          // Hidden bones are all alike, so they do not join meshes.
          const auto& front = bone.front();
          if (!blendable_degenerate(
                  s_currentFrameTransforms[paletteDraws[front.palette]].transform.indexedMatrices->position[front.slot]) ||
              std::none_of(bone.begin(), bone.end(), [&](const PaletteSlotKey& key) { return flags[key.palette] != 0; })) {
            return;
          }
          for (const auto& key : bone) {
            if (flags[key.palette] == 0 && preparedPalette(key.palette).indexedValid) {
              flags[key.palette] = 1;
              spread = true;
            }
          }
        });
      }
    };
    // A flipped view repeats the end pose of every turned mesh and rigid draw. Otherwise a bone jumping past 90 degrees
    // is an animation reset, which moves the rest of its mesh too, so every bone of every chunk joined to it keeps its
    // current basis.
    static std::vector<uint8_t> frozenPalettes;
    frozenPalettes.assign(paletteDraws.size(), 0);
    for (uint32_t palette = 0; palette < paletteDraws.size(); ++palette) {
      const auto viewTurn = resetPalettes[palette] != 0 ? viewTurnOf(palette) : viewTurns.end();
      if (viewTurn != viewTurns.end() && viewTurn->flipped()) {
        frozenPalettes[palette] = 1;
        resetPalettes[palette] = 0;
      }
    }
    uint32_t spinning = 0;
    for (size_t draw = 0; draw < preparedTransforms.size(); ++draw) {
      const size_t offset = preparedTransforms[draw].nonIndexedPairOffset;
      if (offset == kNoPreparedPair || !preparedPairs[offset].valid || !preparedPairs[offset].turned ||
          s_currentFrameTransforms[draw].flat) {
        continue;
      }
      if (viewTurnOfDraw(draw)->flipped()) {
        preparedPairs[offset].valid = false;
        preparedPairs[offset + 1].valid = false;
        ++frozenPairs;
        ++frozenTurned;
      } else {
        ++spinning;
      }
    }
    s_diagSpinning.store(spinning, std::memory_order_relaxed);
    spreadThroughBones(frozenPalettes);
    for (uint32_t palette = 0; palette < paletteDraws.size(); ++palette) {
      if (frozenPalettes[palette] != 0) {
        preparedPalette(palette).indexedValid = false;
        resetPalettes[palette] = 0;
        ++frozenPairs;
        ++frozenTurned;
      }
    }
    spreadThroughBones(resetPalettes);
    for (uint32_t palette = 0; palette < paletteDraws.size(); ++palette) {
      if (resetPalettes[palette] == 0) {
        continue;
      }
      for (const size_t pairOffset : preparedPalette(palette).indexedPairOffsets) {
        if (pairOffset != kNoPreparedPair) {
          preparedPairs[pairOffset].turned = true;
          preparedPairs[pairOffset + 1].turned = true;
        }
      }
    }
    // What has no past moves with what is around it, as a part of a kart that comes into view does, or else stands
    // still in the world while the camera moves.
    static PartsAround parts;
    static PartsAround lastParts;
    std::swap(parts, lastParts);
    parts.clear();
    if (!blending || s_previousFrameTransforms.empty()) {
      lastParts.clear();
    }
    const auto place_of = [](const Mat3x4<float>& pose) {
      return std::array<float, 3>{pose.m0.w(), pose.m1.w(), pose.m2.w()};
    };
    for (size_t draw = 0; blending && draw < preparedTransforms.size(); ++draw) {
      const auto& prepared = preparedTransforms[draw];
      const auto& entry = s_currentFrameTransforms[draw];
      const size_t offset = entry.transform.indexedMatrices
                                ? (prepared.indexedValid && entry.transform.usedMatrixMask != 0
                                       ? prepared.indexedPairOffsets[first_slot(entry.transform.usedMatrixMask)]
                                       : kNoPreparedPair)
                                : prepared.nonIndexedPairOffset;
      if (!entry.flat && offset != kNoPreparedPair && preparedPairs[offset].valid &&
          !in_view_space(preparedPairs[offset].current)) {
        parts.add(entry.transform.viewportIdentity, preparedPairs[offset].previous, preparedPairs[offset].current);
      }
    }
    struct Carried {
      size_t draw = 0;
      Affine toPrevious;
      size_t projectionEntry = kNoPreparedPair;
    };
    // What led something new at `place` there, from this view to the previous one.
    const auto carried_from = [&](const FrameTransformSnapshot& transform,
                                  const std::array<float, 3>& place) -> std::optional<Affine> {
      const auto* camera = camera_of(transform);
      const auto* view = camera != nullptr && camera->toPrevious ? &*camera->toPrevious : nullptr;
      auto motion = parts.motion_at(transform.viewportIdentity, place, view);
      if (!motion) {
        // It may have taken the place of something that is gone: a kart farther away is another model, and one that
        // uses a Bullet Bill is none at all. Then it goes on as that did.
        motion = lastParts.motion_at(transform.viewportIdentity, place, view);
      }
      return motion || view == nullptr ? motion : std::optional{*view};
    };
    static std::vector<Carried> carried;
    carried.clear();
    for (const size_t draw : strangers) {
      const auto& transform = s_currentFrameTransforms[draw].transform;
      const auto* camera = camera_of(transform);
      if (camera == nullptr || (transform.indexedMatrices && transform.usedMatrixMask == 0)) {
        continue;
      }
      const auto place =
          place_of(transform.indexedMatrices ? transform.indexedMatrices->position[first_slot(transform.usedMatrixMask)]
                                             : transform.position);
      if (const auto toPrevious = carried_from(transform, place)) {
        carried.push_back({.draw = draw,
                           .toPrevious = *toPrevious,
                           .projectionEntry = same_projection(camera->projection, transform.projection)
                                                  ? camera->previousEntry
                                                  : kNoPreparedPair});
      }
    }
    // New particles appear with the frame that has them, all at once, so that a flame whose particles only last for a
    // frame does not flicker. Until its end they move with what they came out of.
    static std::vector<Corners> origins;
    origins.clear();
    uint32_t movedQuads = 0;
    uint32_t bornQuads = 0;
    for (size_t i = 0; blending && i < s_blocks.quads.size(); ++i) {
      const auto& quad = s_blocks.quads[i];
      const auto& transform = s_currentFrameTransforms[quad.draw].transform;
      // No camera sees the 2D layers.
      const bool flat = s_currentFrameTransforms[quad.draw].flat;
      const auto* camera = flat ? nullptr : camera_of(transform);
      auto& origin = origins.emplace_back(quad.corners);
      if (s_currentFrameTransforms[quad.draw].kept || (camera != nullptr && camera->cut)) {
        continue;
      }
      if (s_previousQuads[i] != NoQuad) {
        const auto& before = s_previousBlocks.quads[s_previousQuads[i]].corners;
        const auto from = middle_of(before);
        const auto to = middle_of(quad.corners);
        const std::array<float, 3> way{to[0] - from[0], to[1] - from[1], to[2] - from[2]};
        if (dot3(way, way) <= maximum_translation(flat) * maximum_translation(flat)) {
          origin = before;
          ++movedQuads;
          continue;
        }
      }
      ++bornQuads;
      if (const auto toPrevious = flat ? std::nullopt : carried_from(transform, middle_of(quad.corners))) {
        for (size_t corner = 0; corner < origin.size(); ++corner) {
          for (size_t axis = 0; axis < 3; ++axis) {
            const auto& row = toPrevious->rows[axis];
            const auto& at = quad.corners[corner];
            origin[corner][axis] = static_cast<float>(row[0] * at[0] + row[1] * at[1] + row[2] * at[2] + row[3]);
          }
        }
      }
    }
    s_diagQuads.store(movedQuads, std::memory_order_relaxed);
    s_diagNewQuads.store(bornQuads, std::memory_order_relaxed);
    for (const auto& [draw, toPrevious, projectionEntry] : carried) {
      const auto& current = s_currentFrameTransforms[draw].transform;
      auto& prepared = preparedTransforms[draw];
      const auto before = [&toPrevious](const Mat3x4<float>& pose) {
        return toPrevious.after(Affine::from(pose)).to_float();
      };
      const auto normal_before = [&before](const Mat3x4<float>& normal) {
        auto turned = before(normal);
        turned.m0.w() = normal.m0.w();
        turned.m1.w() = normal.m1.w();
        turned.m2.w() = normal.m2.w();
        return turned;
      };
      prepared.previousProjectionEntry = projectionEntry;
      if (!current.indexedMatrices) {
        const bool wasFrozen = prepared.nonIndexedPairOffset != kNoPreparedPair;
        prepared.nonIndexedPairOffset = appendPreparedPair(before(current.position), current.position,
                                                           normal_before(current.normal), current.normal, false);
        frozenPairs -= wasFrozen ? 1u : 0u;
        frozenMoved -= wasFrozen ? 1u : 0u;
        continue;
      }
      bool allSlotsValid = true;
      for (size_t slot = 0; slot < MaxPnMtx; ++slot) {
        if ((current.usedMatrixMask & (1u << slot)) == 0) {
          continue;
        }
        // Bones that other parts of the mesh know keep their own way.
        const size_t known = prepared.indexedPairOffsets[slot];
        if (known != kNoPreparedPair && preparedPairs[known].valid && preparedPairs[known + 1].valid) {
          continue;
        }
        if (known != kNoPreparedPair && preparedPairs[known].reject == PreparedAffinePair::Reject::Moved) {
          --frozenPairs;
          --frozenMoved;
        }
        const auto& position = current.indexedMatrices->position[slot];
        const auto& normal = current.indexedMatrices->normal[slot];
        const size_t offset = appendPreparedPair(before(position), position, normal_before(normal), normal, true);
        prepared.indexedPairOffsets[slot] = offset;
        allSlotsValid = allSlotsValid && preparedPairs[offset].valid && preparedPairs[offset + 1].valid;
      }
      prepared.indexedValid = allSlotsValid;
    }
    s_diagCarried.store(static_cast<uint32_t>(carried.size()), std::memory_order_relaxed);
    s_diagFrozen.store(frozenPairs, std::memory_order_relaxed);
    s_diagFrozenMoved.store(frozenMoved, std::memory_order_relaxed);
    s_diagFrozenTurned.store(frozenTurned, std::memory_order_relaxed);
    s_diagArc.store(arcPairs, std::memory_order_relaxed);

    if (blending) {
      moves = write_blended_blocks(weights, extraPictures, changesFrame, currentToPrevious, preparedTransforms,
                                   preparedPairs, origins, uniforms, alignment, blockCopies, vertices, vertexCopies);
      moves =
          write_handed_panes(weights, extraPictures, changesFrame, uniforms, alignment, blockCopies, textures) || moves;
    }
  }
  // The index maps are emptied node-preservingly by the next
  // begin_frame_interpolation.
  retire_frame_transforms();
  return moves;
}

void get_frame_interpolation_diagnostics(AuroraFrameInterpolationDiagnostics& diagnostics) noexcept {
  diagnostics.targetFps = frame_interpolation_fps();
  diagnostics.pictures = s_diagPictures.load(std::memory_order_relaxed);
  diagnostics.candidates = s_diagCandidates.load(std::memory_order_relaxed);
  diagnostics.matchable = s_diagMatchable.load(std::memory_order_relaxed);
  diagnostics.matches = s_diagMatches.load(std::memory_order_relaxed);
  diagnostics.frozen = s_diagFrozen.load(std::memory_order_relaxed);
  diagnostics.frozenMoved = s_diagFrozenMoved.load(std::memory_order_relaxed);
  diagnostics.frozenTurned = s_diagFrozenTurned.load(std::memory_order_relaxed);
  diagnostics.rotationCompensated = s_diagArc.load(std::memory_order_relaxed);
  diagnostics.spinning = s_diagSpinning.load(std::memory_order_relaxed);
  diagnostics.changed = s_diagChanged.load(std::memory_order_relaxed);
  diagnostics.flat = s_diagFlat.load(std::memory_order_relaxed);
  diagnostics.placed = s_diagPlaced.load(std::memory_order_relaxed);
  diagnostics.carried = s_diagCarried.load(std::memory_order_relaxed);
  diagnostics.particles = s_diagQuads.load(std::memory_order_relaxed);
  diagnostics.newParticles = s_diagNewQuads.load(std::memory_order_relaxed);
  diagnostics.cuts = s_diagCuts.load(std::memory_order_relaxed);
  diagnostics.framesSealed = s_diagFramesSealed.load(std::memory_order_relaxed);
  diagnostics.framesLowMatch = s_diagFramesLowMatch.load(std::memory_order_relaxed);
  diagnostics.framesLate = s_diagFramesLate.load(std::memory_order_relaxed);
}

void extend_interpolation_draw(uint16_t usedPnMtxMask, uint32_t vertices) noexcept {
  if (s_currentFrameTransforms.empty()) {
    return;
  }
  s_currentFrameTransforms.back().vertices += vertices;
  auto& snapshot = s_currentFrameTransforms.back().transform;
  if (!snapshot.indexedMatrices) {
    // One-matrix draws all read the current matrix index, which a merge cannot
    // have changed either.
    return;
  }
  const uint16_t addedSlots = static_cast<uint16_t>(usedPnMtxMask & ~snapshot.usedMatrixMask);
  if (addedSlots == 0) {
    return;
  }
  for (size_t slot = 0; slot < MaxPnMtx; ++slot) {
    if ((addedSlots & (1u << slot)) == 0) {
      continue;
    }
    snapshot.indexedMatrices->position[slot] = g_gxState.pnMtx[slot].pos;
    snapshot.indexedMatrices->normal[slot] = g_gxState.pnMtx[slot].nrm;
    snapshot.indexedMatrices->slotHash[slot] =
        xxh3_hash_s(&g_gxState.pnMtx[slot].pos, sizeof(Mat3x4<float>),
                    xxh3_hash_s(&g_gxState.pnMtx[slot].nrm, sizeof(Mat3x4<float>)));
  }
  snapshot.usedMatrixMask |= addedSlots;
}

uint32_t record_interpolation_draw(const InterpolatedDraw& draw,
                                   const InterpolatedUniformLayout& uniformLayout) noexcept {
  // Split-screen cameras can draw identical meshes in unrelated view spaces.
  // Scope exact, material-only and sibling-palette history to the guest viewport.
  // Logical coordinates keep render-scale changes out of the camera identity.
  const auto& viewport = g_gxState.logicalViewport;
  const std::array viewportValues{viewport.left, viewport.top, viewport.width,
                                  viewport.height, viewport.znear, viewport.zfar};
  const HashType viewportIdentity = xxh3_hash_s(viewportValues.data(), sizeof(viewportValues));
  auto identity = draw.identity;
  identity.combined = combine_identity(identity.combined, combine_identity(draw.flat ? 1 : 0, viewportIdentity));
  identity.pipeline = combine_identity(identity.pipeline, viewportIdentity);
  identity.shape = combine_identity(identity.shape, viewportIdentity);
  const uint16_t usedPnMtxMask = draw.usedPnMtxMask;
  size_t firstMatrix = std::min<size_t>(g_gxState.currentPnMtx, MaxPnMtx - 1);
  FrameTransformSnapshot snapshot{
      .projection = draw.projection,
      .viewportIdentity = viewportIdentity,
      .usedMatrixMask = usedPnMtxMask,
  };
  if (uniformLayout.indexedMatrices) {
    snapshot.indexedMatrices = acquire_indexed_matrices();
    // Only the used slots are copied; consumers mask with usedMatrixMask, so the stale
    // pool contents of unused slots are never read.
    for (size_t i = 0; i < MaxPnMtx; ++i) {
      if ((usedPnMtxMask & (1u << i)) == 0) {
        continue;
      }
      snapshot.indexedMatrices->position[i] = g_gxState.pnMtx[i].pos;
      snapshot.indexedMatrices->normal[i] = g_gxState.pnMtx[i].nrm;
      snapshot.indexedMatrices->slotHash[i] =
          xxh3_hash_s(&g_gxState.pnMtx[i].pos, sizeof(Mat3x4<float>),
                      xxh3_hash_s(&g_gxState.pnMtx[i].nrm, sizeof(Mat3x4<float>)));
    }
    firstMatrix = std::min<size_t>(first_slot(usedPnMtxMask), MaxPnMtx - 1);
  } else {
    snapshot.position = g_gxState.pnMtx[firstMatrix].pos;
    snapshot.normal = g_gxState.pnMtx[firstMatrix].nrm;
  }

  auto& source = g_gxState.pnMtxSources[firstMatrix];
  const size_t currentTransformIndex = s_currentFrameTransforms.size();
  s_currentFrameTransforms.emplace_back(FrameTransformEntry{
      .identity = identity,
      .transform = std::move(snapshot),
      .source = draw.owned ? 0 : source.address,
      .sourceDraw = source.draws++,
      .flat = draw.flat,
      .owned = draw.owned,
      .vertices = draw.vertices,
      .solid = draw.solid,
      .textures = draw.textures,
  });
  if (!draw.owned) {
    s_currentTransformIndices[identity.combined].push_back(currentTransformIndex);
  }
  if (!draw.flat && !draw.owned) {
    const HashType stableIdentity = stable_identity(identity);
    s_currentStableTransformIndices[stableIdentity].push_back(currentTransformIndex);

    ++s_perspectiveCandidates;
    const auto exactPrevious = s_previousTransformIndices.find(identity.combined);
    const auto stablePrevious = s_previousStableTransformIndices.find(stableIdentity);
    if ((exactPrevious != s_previousTransformIndices.end() && !exactPrevious->second.empty()) ||
        (stablePrevious != s_previousStableTransformIndices.end() && !stablePrevious->second.empty())) {
      ++s_perspectiveMatchable;
    }
  }
  const auto& fields = uniformLayout.fields != nullptr ? *uniformLayout.fields : BlendedFields{};
  if (s_blocks.fields.empty() || s_blocks.fields.back() != fields) {
    s_blocks.fields.push_back(fields);
  }
  s_blocks.draws.push_back({
      .offset = static_cast<uint32_t>(s_blocks.bytes.size()),
      .stagedOffset = uniformLayout.stagedOffset,
      .size = static_cast<uint32_t>(uniformLayout.uniformSize),
      .projectionOffset = static_cast<uint16_t>(uniformLayout.projectionOffset),
      .positionOffset = static_cast<uint16_t>(uniformLayout.positionOffset),
      .normalOffset = static_cast<uint16_t>(uniformLayout.normalOffset),
      .currentMatrix = static_cast<uint16_t>(uniformLayout.currentMatrix),
      .fields = static_cast<uint32_t>(s_blocks.fields.size() - 1),
      .textureSteps = static_cast<uint32_t>(s_blocks.textureSteps.size()),
  });
  s_blocks.bytes.append(uniformLayout.sourceUniformData, uniformLayout.uniformSize);
  s_blocks.textureSteps.resize(s_blocks.textureSteps.size() + fields.textureMatricesUsed * FieldBlender::StepsPerMatrix,
                               std::numeric_limits<float>::quiet_NaN());
  return static_cast<uint32_t>(currentTransformIndex);
}

void record_interpolation_quad(uint64_t owner, std::span<const uint8_t> vertices, uint32_t stagedOffset) noexcept {
  if (s_blocks.draws.empty()) {
    return;
  }
  const auto& transform = s_currentFrameTransforms.back().transform;
  auto& block = s_blocks.draws.back();
  if (block.quads == 0) {
    block.firstQuad = static_cast<uint32_t>(s_blocks.quads.size());
    block.vertices = static_cast<uint32_t>(s_blocks.vertices.size());
    block.stagedVertices = stagedOffset;
    block.vertexStride = static_cast<uint32_t>(vertices.size() / 4);
  }
  RecordedQuad quad{
      .key = combine_identity(xxh3_hash(owner), transform.viewportIdentity),
      .draw = static_cast<uint32_t>(s_blocks.draws.size() - 1),
  };
  for (size_t corner = 0; corner < quad.corners.size(); ++corner) {
    std::array<uint32_t, 3> bits{};
    std::memcpy(bits.data(), vertices.data() + corner * block.vertexStride, sizeof(bits));
    const float x = std::bit_cast<float>(bswap(bits[0]));
    const float y = std::bit_cast<float>(bswap(bits[1]));
    const float z = std::bit_cast<float>(bswap(bits[2]));
    size_t axis = 0;
    for (const auto* row : {&transform.position.m0, &transform.position.m1, &transform.position.m2}) {
      quad.corners[corner][axis++] = row->x() * x + row->y() * y + row->z() * z + row->w();
    }
  }
  s_blocks.quads.push_back(quad);
  s_blocks.vertices.append(vertices.data(), vertices.size());
  ++block.quads;
}

void require_native_pose() noexcept { s_needsNativePose = true; }

void enable_pane_handover(bool enabled) noexcept {
  s_paneHandover.store(enabled, std::memory_order_relaxed);
}

void note_interpolation_copy(bool kept, bool depth, bool cleared) noexcept {
  s_needsNativePose |= depth;
  for (size_t i = s_firstSinceCopy; kept && i < s_currentFrameTransforms.size(); ++i) {
    s_currentFrameTransforms[i].kept = true;
  }
  if (kept || cleared) s_firstSinceCopy = s_currentFrameTransforms.size();
}
} // namespace aurora::gx
