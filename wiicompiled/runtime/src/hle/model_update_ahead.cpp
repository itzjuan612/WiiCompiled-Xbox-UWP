// mkw100: ModelDirector::Update for all models without waiting for memory at each one.
//
// ScnMgr::SwitchScnRoot (0x805635E4) goes through the scene's list of all ModelDirectors in every step and has each one's animations put
// on its model again. With 1024 racers most of that is waiting for memory: it is a linked list, and what one model needs is behind
// several pointers in a row. The list keeps its order from step to step, so the wrappers below remember where the data of each model is
// and ask for that of the one kModelUpdatePlaces further on, then call the game's function as it is.
//
// They read guest memory and never write it. What they remember is only a hint: where it is out of date, that costs time.
//
// Tests: MKW100_TEST_OLD_LOOPS=1 leaves it out.
// With 1,000 racers on an M5 Pro it brings 1 to 2% more steps a second.

#include "abi_bridge.h"
#include "guest_flat_memory.h"
#include "guest_function_imports.h"
#include "model_lists.h"

#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {

constexpr size_t kModelUpdatePlaces = 8, kModelUpdateLines = 16, kModelUpdateMost = 0x100000;
constexpr uint32_t kModelUpdateAgain = 16;  // steps after which a model's data is looked up again
#if defined(__APPLE__) && defined(__aarch64__)
constexpr uint32_t kModelUpdateLine = 128;
#else
constexpr uint32_t kModelUpdateLine = 64;
#endif

struct ModelUpdateAhead {
    uint32_t model = 0, count = 0;
    const uint8_t* lines[kModelUpdateLines];

    void Add(uint32_t address) {
        const uint8_t* const host = address != 0 ? GuestFlat::HostPointer(address & ~(kModelUpdateLine - 1)) : nullptr;
        bool known = host == nullptr || count == kModelUpdateLines;
        for (uint32_t i = 0; i < count && !known; ++i) known = lines[i] == host;
        if (!known) lines[count++] = host;
    }
    // Remembers object +offset and returns the pointer there. Nothing in guest memory is trusted: 0 where there is none.
    uint32_t Follow(uint32_t object, uint32_t offset) {
        const uint32_t address = object + offset;
        const uint8_t* const host = object != 0 && (address & 3) == 0 ? GuestFlat::HostPointer(address) : nullptr;
        if (host == nullptr) return 0;
        Add(address);
        return uint32_t(host[0]) << 24 | uint32_t(host[1]) << 16 | uint32_t(host[2]) << 8 | host[3];
    }

    void Look() {
        count = 0;
        Add(model + 0x10);
        const uint32_t transform = Follow(model, 0x28);
        if (transform == 0) return;
        Add(transform + 0x20);
        Add(transform + 0x38);
        const uint32_t animations = Follow(transform, 0x24);
        for (uint32_t i = 0; i < 5; ++i) {
            const uint32_t holder = Follow(animations, 4 * i);
            Follow(Follow(holder, 0xC), 0);
        }
        Follow(Follow(transform, 0x20), 0);
    }
};

std::vector<ModelUpdateAhead> g_modelUpdateAhead;
size_t g_modelUpdatePlace = 0;
bool g_modelUpdateOn = false;  // inside SwitchScnRoot
uint32_t g_modelUpdateStep = 0;

}  // namespace

// ScnMgr::SwitchScnRoot(this), once per step: from scene_groups.cpp, which switches the largest races' models itself
void ModelUpdate_SwitchScnRoot(CpuContext* ctx, void (*next)(CpuContext*)) {
    static const bool old = std::getenv("MKW100_TEST_OLD_LOOPS") != nullptr;
    ++g_modelUpdateStep;
    g_modelUpdatePlace = 0;
    g_modelUpdateOn = !old;
    next(ctx);
    g_modelUpdateOn = false;
}

// ModelDirector::Update(this, which of its two scenes), from gx/gx_models.cpp
void ModelUpdate_Update(CpuContext* ctx, void (*original)(CpuContext*)) {
    if (!g_modelUpdateOn || g_modelUpdatePlace >= kModelUpdateMost) { original(ctx); return; }
    const uint32_t model = ctx->gpr[3];
    const size_t place = g_modelUpdatePlace++;
    if (place + kModelUpdatePlaces < g_modelUpdateAhead.size()) {
        const ModelUpdateAhead& next = g_modelUpdateAhead[place + kModelUpdatePlaces];
        for (uint32_t i = 0; i < next.count; ++i) __builtin_prefetch(next.lines[i]);
    }
    original(ctx);  // first: now everything looked at below is at hand
    if (place >= g_modelUpdateAhead.size()) g_modelUpdateAhead.resize(place + 1);
    ModelUpdateAhead& own = g_modelUpdateAhead[place];
    if (own.model == model && (uint32_t(place) + g_modelUpdateStep) % kModelUpdateAgain != 0) return;
    own.model = model;
    own.Look();
}
