#pragma once

#include <cstdint>

struct CpuContext;

// mkw100: hle/effects_ahead.cpp, called from the wrapper of Effects::Player::Update in hle/effects_order.cpp.
void EffectsAhead_Begin(CpuContext* ctx);
void EffectsAhead_PlayerUpdate(CpuContext* ctx, void (*next)(CpuContext*));

// hle/effects_order.cpp: whether this kart's effects are left out in this step.
bool EffectsOrder_Skips(uint32_t holder);
void EffectsOrder_Step(bool begins);  // around Effects::Mgr::Update
