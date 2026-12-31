#pragma once

#include <cstdint>

// mkw100: hle/sound_ahead.cpp
struct CpuContext;

namespace SoundAhead {
// Calls `update`, the game's Audio::KartActor::Update, and asks early for the data of karts further on.
void KartActorUpdate(CpuContext* ctx, void (*update)(CpuContext*));
void DriverActorUpdate(CpuContext* ctx, void (*update)(CpuContext*));  // the same for the drivers
// A walk over RaceMgr's list of sound sources (audio_source_cap.cpp) is at `source`, the place-th one, whose link is at +link.
void Source(uint32_t place, uint32_t source, uint32_t link);
}
