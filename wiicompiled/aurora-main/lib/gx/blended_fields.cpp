#include "blended_fields.hpp"

#include "../internal.hpp"

// The guest's numbers can be NaN or infinite, and the checks for that must not be compiled away. Needs
// -fno-finite-math-only.
#if defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__
#error "blended_fields.cpp must be compiled with -fno-finite-math-only."
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace aurora::gx {
namespace {
constexpr Module Log{"aurora::gx::fields"};
constexpr size_t MatrixFloats = sizeof(Mat3x4<float>) / sizeof(float);
constexpr size_t LightFloats = sizeof(Light) / sizeof(float);
constexpr size_t LightMasks = 4;
// The most numbers of one change: all colours of a draw.
constexpr size_t MaxChange = 64;

// A texture that rests and then jumps this far, in tiles, is an animation of single pictures.
constexpr float PictureStep = 1.f / 32.f;
constexpr float RestingShare = 1.f / 8.f;

// The hardware's lights are handed from one lamp to the next. One that turned this much (20 degrees) and is not close
// to where it was, or has another colour, is a different lamp.
constexpr float SameLightCosine = 0.94f;
constexpr float SameLightDistance = 500.f;
constexpr float SameLightColor = 0.25f;

std::array<float, MatrixFloats> read_matrix(const uint8_t* memory) noexcept {
  std::array<float, MatrixFloats> matrix;
  std::memcpy(matrix.data(), memory, sizeof(matrix));
  return matrix;
}

Light read_light(const uint8_t* memory) noexcept {
  Light light;
  std::memcpy(static_cast<void*>(&light), memory, sizeof(light));
  return light;
}

bool points_the_same_way(const Vec4<float>& a, const Vec4<float>& b) noexcept {
  float dot = 0.f;
  float lengthA = 0.f;
  float lengthB = 0.f;
  for (size_t i = 0; i < 3; ++i) {
    dot += a[i] * b[i];
    lengthA += a[i] * a[i];
    lengthB += b[i] * b[i];
  }
  if (lengthA == 0.f || lengthB == 0.f) {
    return lengthA == lengthB;
  }
  return dot >= SameLightCosine * std::sqrt(lengthA * lengthB);
}

bool same_light(const Light& before, const Light& after) noexcept {
  float movedSquared = 0.f;
  for (size_t i = 0; i < 3; ++i) {
    movedSquared += (after.pos[i] - before.pos[i]) * (after.pos[i] - before.pos[i]);
    if (!(std::abs(after.color[i] - before.color[i]) <= SameLightColor)) {
      return false;
    }
  }
  return (movedSquared <= SameLightDistance * SameLightDistance || points_the_same_way(before.pos, after.pos)) &&
         points_the_same_way(before.dir, after.dir);
}
} // namespace

void BlendedFields::add_floats(size_t offset, size_t count) noexcept {
  if (count == 0) {
    return;
  }
  AURORA_ASSERT(floatsUsed < MaxFloats && count <= MaxChange, "Too many blended numbers: {} in range {}", count,
                floatsUsed);
  floats[floatsUsed++] = {.offset = static_cast<uint16_t>(offset), .count = static_cast<uint16_t>(count)};
}

void BlendedFields::add_texture_matrix(const TextureMatrix& matrix) noexcept {
  const std::span used{textureMatrices.data(), textureMatricesUsed};
  const auto known = std::ranges::find(used, matrix.offset, &TextureMatrix::offset);
  if (known != used.end()) {
    known->coordinates |= matrix.coordinates;
    known->period = common_period(known->period, matrix.period);
    return;
  }
  AURORA_ASSERT(textureMatricesUsed < MaxTextureMatrices, "Too many texture matrices: {}", textureMatricesUsed);
  textureMatrices[textureMatricesUsed++] = matrix;
}

void FieldBlender::clear() noexcept {
  m_changes.clear();
  m_before.clear();
}

void FieldBlender::add(size_t offset, std::span<const float> before, std::span<const float> after, bool held,
                       bool colors) {
  if (std::memcmp(before.data(), after.data(), after.size_bytes()) == 0) {
    return;
  }
  m_changes.push_back({
      .offset = static_cast<uint16_t>(offset),
      .count = static_cast<uint16_t>(before.size()),
      .held = held,
      .colors = colors,
      .before = static_cast<uint32_t>(m_before.size()),
  });
  m_before.insert(m_before.end(), before.begin(), before.end());
}

FieldBlender::Changes FieldBlender::compare(const BlendedFields& fields, const uint8_t* previous,
                                            const uint8_t* current, std::span<const float> lastSteps,
                                            std::span<float> steps, bool directions, bool sameTextures) {
  const auto first = static_cast<uint32_t>(m_changes.size());
  for (size_t i = 0; i < fields.floatsUsed; ++i) {
    const auto [offset, count] = fields.floats[i];
    std::array<float, MaxChange> before;
    std::array<float, MaxChange> after;
    std::memcpy(before.data(), previous + offset, count * sizeof(float));
    std::memcpy(after.data(), current + offset, count * sizeof(float));
    add(offset, {before.data(), count}, {after.data(), count}, false, true);
  }

  for (size_t i = 0; i < fields.textureMatricesUsed; ++i) {
    const auto& matrix = fields.textureMatrices[i];
    if (!matrix.coordinates && !directions) {
      continue;
    }
    auto before = read_matrix(previous + matrix.offset);
    const auto after = read_matrix(current + matrix.offset);
    constexpr size_t RowFloats = 4;
    constexpr size_t Rows = MatrixFloats / RowFloats;
    std::array<bool, Rows> heldRows{};
    // Another picture has its own size and place on the surface: a whole flash after a quarter of one that is mirrored
    // on all sides. Only what looks like the same movement goes on.
    bool ownPlace = false;
    for (size_t row = 0; row < Rows; ++row) {
      float* const from = before.data() + row * RowFloats;
      const float* const to = after.data() + row * RowFloats;
      bool& held = heldRows[row];
      if (row < StepsPerMatrix) {
        // The third component of coordinates is 1, so both of the last columns shift the picture.
        const float place = from[3] + (matrix.coordinates ? from[2] : 0.f);
        float step = to[3] + (matrix.coordinates ? to[2] : 0.f) - place;
        if (matrix.period[row] != 0 && std::isfinite(step)) {
          // The game keeps the numbers small by taking off whole tiles, which nobody sees.
          const auto period = static_cast<float>(matrix.period[row]);
          const float tiles = period * std::round(step / period);
          from[3] += tiles;
          step -= tiles;
        }
        const size_t number = i * StepsPerMatrix + row;
        steps[number] = step;
        held = number < lastSteps.size() && std::abs(step) > PictureStep &&
               std::abs(lastSteps[number]) < std::abs(step) * RestingShare;
        if (matrix.coordinates && !sameTextures) {
          ownPlace = ownPlace || std::abs(step) > PictureStep || std::abs(to[0] - from[0]) > PictureStep ||
                     std::abs(to[1] - from[1]) > PictureStep;
        }
      }
    }
    for (size_t row = 0; row < Rows && !ownPlace; ++row) {
      add(matrix.offset + row * RowFloats * sizeof(float), {before.data() + row * RowFloats, RowFloats},
          {after.data() + row * RowFloats, RowFloats}, heldRows[row]);
    }
  }

  if (fields.lights != 0) {
    const size_t masks = fields.lights + GX::MaxLights * sizeof(Light);
    std::array<uint32_t, LightMasks> used;
    std::memcpy(used.data(), current + masks, sizeof(used));
    if (std::memcmp(used.data(), previous + masks, sizeof(used)) == 0) {
      const uint32_t anywhere = used[0] | used[1] | used[2] | used[3];
      for (size_t light = 0; light < GX::MaxLights; ++light) {
        const size_t offset = fields.lights + light * sizeof(Light);
        if ((anywhere & (1u << light)) == 0 || std::memcmp(previous + offset, current + offset, sizeof(Light)) == 0 ||
            !same_light(read_light(previous + offset), read_light(current + offset))) {
          continue;
        }
        std::array<float, LightFloats> before;
        std::array<float, LightFloats> after;
        std::memcpy(before.data(), previous + offset, sizeof(before));
        std::memcpy(after.data(), current + offset, sizeof(after));
        constexpr size_t Color = offsetof(Light, color) / sizeof(float);
        constexpr size_t Attenuation = offsetof(Light, cosAtt) / sizeof(float);
        const std::span from{before};
        const std::span to{after};
        add(offset, from.first(Color), to.first(Color));
        add(offset + offsetof(Light, color), from.subspan(Color, Attenuation - Color),
            to.subspan(Color, Attenuation - Color), false, true);
        add(offset + offsetof(Light, cosAtt), from.subspan(Attenuation), to.subspan(Attenuation));
      }
    }
  }
  return {.first = first, .count = static_cast<uint32_t>(m_changes.size()) - first};
}

void FieldBlender::write(const Changes& changes, const uint8_t* current, float weight, uint8_t* block) const noexcept {
  for (const auto& change : std::span{m_changes}.subspan(changes.first, changes.count)) {
    std::array<float, MaxChange> after;
    std::array<float, MaxChange> shown;
    const float* const before = m_before.data() + change.before;
    std::memcpy(after.data(), current + change.offset, change.count * sizeof(float));
    const float shownWeight = !change.held ? weight : weight < 1.f ? 0.f : 1.f;
    for (size_t i = 0; i < change.count; ++i) {
      float value = before[i] + (after[i] - before[i]) * shownWeight;
      if (change.colors) {
        value = std::clamp(value, std::min({before[i], after[i], 0.f}), std::max({before[i], after[i], 1.f}));
      }
      shown[i] = std::isfinite(value) ? value : after[i];
    }
    std::memcpy(block + change.offset, shown.data(), change.count * sizeof(float));
  }
}
} // namespace aurora::gx
