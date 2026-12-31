#pragma once

#include "fiber_manager.h"
#include "host_context.h"

#include <cstdint>
#include <vector>

namespace Fiber {

// All guest threads as they are at one moment, for a state on disk (hle/save_state_disk.h).
struct GuestThreadsKept {
    struct Thread {
        uint32_t address = 0;
        GuestFiber fiber;             // its handle is of no use after a restart
        uint64_t generation = 0;      // 0: never asked for
        bool hasStack = false;
        HostContext::Copied stack;
    };
    std::vector<Thread> threads;
    uint32_t current = 0;
    uint32_t pendingRetraces = 0;
    uint64_t nextGeneration = 1;
};

} // namespace Fiber
