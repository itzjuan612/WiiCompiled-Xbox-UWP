#pragma once

#include <cstdint>

struct CpuContext;

namespace KartBatch {
void BeginFrame();
void EndFrame();
bool CpuResource(uint32_t res);
bool Draw(CpuContext* ctx, bool simple, void (*draw)(CpuContext*));
}
