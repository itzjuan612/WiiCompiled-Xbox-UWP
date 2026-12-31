#pragma once

// mkw100: scene lights past 48 racers (light_pool.cpp).

#include <cstdint>

struct CpuContext;

namespace LightPool {

// The kart whose first light is `light` drives on a tile with this light number (0 to 7). Only for a kart with a light of our own;
// anything else is left to the game. On the game thread.
void Show(CpuContext* ctx, uint32_t light, uint32_t number);

// While the ScnObj `object` runs G3dProc task `task`: if it draws a kart's model, with that kart's light.
struct Drawing {
    Drawing(uint32_t object, uint32_t task);
    ~Drawing();
    uint32_t before;
};

} // namespace LightPool
