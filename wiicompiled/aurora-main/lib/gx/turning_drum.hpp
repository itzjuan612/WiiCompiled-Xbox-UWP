#pragma once

// The item roulette of the race display is a drum with four sides. Two of them are seen: the upper one opens while the
// lower one closes. Once the upper one is fully open it goes on as the lower one, and the next side comes in above it.
// The game has a pane for each of the two, so at that moment they hand on their pictures: from then on the lower pane
// shows what the upper one did.

#include <algorithm>
#include <cmath>
#include <optional>

namespace aurora::gx {
// A side as it is seen: how tall it looks, with 1 for one that faces the player, and where its middle is.
struct DrumSide {
  float open = 0.f;
  float middle = 0.f;
};
struct DrumSides {
  DrumSide upper;
  DrumSide lower;
};

// How a drum turned from one frame to the next, with one such moment on the way.
class DrumTurn {
public:
  // Whether two sides can be next to each other on a drum: one looks as tall as the sine of its angle, the other one as
  // the cosine.
  static bool fit(const DrumSides& sides) noexcept {
    const float square = sides.upper.open * sides.upper.open + sides.lower.open * sides.lower.open;
    return sides.upper.open > -Tolerance && sides.lower.open > -Tolerance && std::abs(square - 1.f) < Tolerance;
  }

  // Nothing if the sides are not those of such a drum.
  static std::optional<DrumTurn> between(const DrumSides& before, const DrumSides& after) noexcept {
    if (!fit(before) || !fit(after)) {
      return std::nullopt;
    }
    DrumTurn turn;
    turn.m_angle = angle_of(before);
    turn.m_turned = angle_of(after) + Quarter - turn.m_angle;
    const float radiusBefore = radius_of(before);
    const float radiusAfter = radius_of(after);
    turn.m_radius = (radiusBefore + radiusAfter) / 2.f;
    if (!(turn.m_turned > Standing) || !(std::abs(radiusAfter - radiusBefore) <= Tolerance * std::abs(turn.m_radius))) {
      return std::nullopt;
    }
    turn.m_axis = axis_of(before, turn.m_radius);
    turn.m_moved = axis_of(after, turn.m_radius) - turn.m_axis;
    turn.m_handover = (Quarter - turn.m_angle) / turn.m_turned;
    return turn;
  }

  // When the panes hand on their pictures, with 0 for the first frame and 1 for the second one.
  [[nodiscard]] float handover() const noexcept { return m_handover; }
  // The drum at a moment. Until the handover the panes show what they did in the first frame.
  [[nodiscard]] DrumSides at(float moment) const noexcept {
    const float angle = m_angle + m_turned * moment;
    const float seen = std::clamp(moment < m_handover ? angle : angle - Quarter, 0.f, Quarter);
    const float axis = m_axis + m_moved * moment;
    const float sine = std::sin(seen);
    const float cosine = std::cos(seen);
    return {.upper = {.open = sine, .middle = axis + m_radius * cosine},
            .lower = {.open = cosine, .middle = axis - m_radius * sine}};
  }

private:
  static constexpr float Quarter = 1.57079633f;
  static constexpr float Tolerance = 0.04f;
  static constexpr float Standing = 0.001f;

  static float angle_of(const DrumSides& sides) noexcept {
    return std::atan2(std::max(sides.upper.open, 0.f), std::max(sides.lower.open, 0.f));
  }
  static float radius_of(const DrumSides& sides) noexcept {
    return (sides.upper.middle - sides.lower.middle) / (sides.upper.open + sides.lower.open);
  }
  static float axis_of(const DrumSides& sides, float radius) noexcept {
    // From both: their middles are off by as much in opposite directions if the radius is not quite right.
    return (sides.upper.middle - radius * sides.lower.open + sides.lower.middle + radius * sides.upper.open) / 2.f;
  }

  // Of the upper side: 0 when it comes into view, a quarter turn when it is fully open.
  float m_angle = 0.f;
  float m_turned = 0.f;
  float m_radius = 0.f;
  float m_axis = 0.f;
  float m_moved = 0.f;
  float m_handover = 0.f;
};
} // namespace aurora::gx
