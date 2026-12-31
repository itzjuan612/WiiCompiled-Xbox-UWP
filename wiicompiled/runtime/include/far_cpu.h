// mkw100: how far away CPU racers are still drawn (hle/far_cpu.cpp).
#pragma once

#include <cstdint>

namespace FarCpu {

// [video] far_cpu_distance: course units from the camera, 0 for no limit (the default). Setting it saves
// it and also changes a race that is running.
uint32_t DrawDistance();
void SetDrawDistance(uint32_t units);
bool DrawLimited();  // a CPU kart's far distance is lowered right now, by the setting or because the frame buffers are nearly full

// Shadows of far racers, offline: not drawn beyond this distance in races of kLooksFrom racers and more. In F10 (Screen and sound,
// Advanced) and [video] far_shadows_distance, far_looks_from. The defaults are here only; patchzyy's version had 1,800 units, which one
// drives in under half a second. A limit for effects (dust, sparks, boost flames) gained nothing: 51.2 against 50.9 steps a second
// with 1,024 racers (30.12.2026).
inline constexpr uint32_t kShadowsDistance = 6000, kLooksFrom = 512;
float ShadowsLimit();  // squared; 0: none in this race

void BindSettings();  // the F10 rows of the above and of [audio] near_sounds_only

} // namespace FarCpu
