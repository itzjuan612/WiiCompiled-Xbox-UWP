#pragma once

struct CpuContext;

// mkw100: while the race is watched from behind another racer (tv_camera.h), that kart makes the sounds of the player's own.
namespace TvSound {

void BeforeKart(CpuContext* ctx);  // far_cpu.cpp's wrapper of Audio::KartActor::Update(this)

void RaceFrame();  // once a race step, after TvCamera::RaceFrame: the item sounds

} // namespace TvSound
