#pragma once

// Frame interpolation: what changes smoothly between two frames in a draw's uniform block besides its projection and
// its position and normal matrices. Moving textures, reflections, lights, colours and fog.

#include "gx.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace aurora::gx {
// Where these are in a block. Draws of one pipeline have them in the same places.
struct BlendedFields {
  // Numbers that blend one by one.
  struct Floats {
    uint16_t offset = 0;
    uint16_t count = 0;

    bool operator==(const Floats&) const = default;
  };
  struct TextureMatrix {
    uint16_t offset = 0;
    // After how many tiles the picture looks the same again, to the right and down: 1 if it repeats, 2 if every other
    // one is mirrored, 0 if it never does.
    std::array<uint8_t, 2> period{};
    // It moves coordinates in the picture. The other kind makes them from a direction or a place, as reflections do.
    bool coordinates = false;

    bool operator==(const TextureMatrix&) const = default;
  };
  static constexpr std::array<uint8_t, 2> common_period(std::array<uint8_t, 2> a, std::array<uint8_t, 2> b) {
    for (size_t i = 0; i < a.size(); ++i) {
      if (a[i] != 0 && (b[i] == 0 || b[i] > a[i])) a[i] = b[i];
    }
    return a;
  }
  static constexpr size_t MaxFloats = 3;
  static constexpr size_t MaxTextureMatrices = MaxTexMtx + MaxTexCoord;

  std::array<Floats, MaxFloats> floats{};
  std::array<TextureMatrix, MaxTextureMatrices> textureMatrices{};
  uint8_t floatsUsed = 0;
  uint8_t textureMatricesUsed = 0;
  // All lights, and then the lights that each colour channel uses. 0 if the draw is not lit.
  uint16_t lights = 0;

  bool operator==(const BlendedFields&) const = default;
  void add_floats(size_t offset, size_t count) noexcept;
  // Several coordinates may go through one matrix.
  void add_texture_matrix(const TextureMatrix& matrix) noexcept;
};

// Finds out how draws get from the last frame's block to the new one, once for all pictures between them.
class FieldBlender {
public:
  // What compare() found for one draw.
  struct Changes {
    uint32_t first = 0;
    uint32_t count = 0;
  };
  // Per texture matrix, how far the picture moved to the right and down within a frame, in tiles.
  static constexpr size_t StepsPerMatrix = 2;

  void clear() noexcept;
  // `steps` receives the texture steps of this frame; `lastSteps` are those of the frame before, or empty. Without
  // `directions` the reflections stay as they are. `sameTextures`: the draw shows the pictures of the last frame, and
  // not the next ones of an animation.
  Changes compare(const BlendedFields& fields, const uint8_t* previous, const uint8_t* current,
                  std::span<const float> lastSteps, std::span<float> steps, bool directions, bool sameTextures);
  // Writes the state at `weight` into `block`, a copy of `current`.
  void write(const Changes& changes, const uint8_t* current, float weight, uint8_t* block) const noexcept;

private:
  struct Change {
    uint16_t offset = 0;
    uint16_t count = 0;
    // Shows the last frame's state until the new frame has fully arrived.
    bool held = false;
    // Colors: they stay in the range from 0 to 1, unless they were outside already.
    bool colors = false;
    // Where the numbers it starts from are in m_before.
    uint32_t before = 0;
  };
  void add(size_t offset, std::span<const float> before, std::span<const float> after, bool held = false,
           bool colors = false);

  std::vector<Change> m_changes;
  std::vector<float> m_before;
};
} // namespace aurora::gx
