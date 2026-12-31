#pragma once

#include <cstdint>

struct CpuContext;

namespace ThunderCloud {

// Called once per race frame (Raceinfo::Update): keeps the race frame for the cloud logs and runs
// the MKW100_TEST_KUMO pass test (thunder_cloud.cpp).
void RaceFrame(CpuContext* ctx, uint32_t raceinfo);

} // namespace ThunderCloud
