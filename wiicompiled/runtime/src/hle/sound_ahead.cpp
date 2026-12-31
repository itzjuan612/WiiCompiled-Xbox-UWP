// mkw100: Audio::RaceMgr::Calc without waiting for memory at each kart.
//
// Every step it updates the sound actors of all karts, their drivers and their items one after the other. Each reads its kart's
// position, state and wheels through up to five pointers in a row, and with 1024 racers none of that is in the processor's cache any
// more, so most of the time is spent waiting. The actors come in the same order every step: the wrappers (those of the karts and drivers are in
// far_cpu.cpp) remember where the data of each one is and ask for that of the one kSoundAheadPlaces further on, then call the
// game's function as it is.
//
// They read guest memory and never write it. What they remember is only a hint: where it is out of date, that costs time.
//
// Tests: MKW100_TEST_OLD_LOOPS=1 leaves it out.

#include "abi_bridge.h"
#include "guest_flat_memory.h"
#include "guest_function_imports.h"
#include "sound_ahead.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr size_t kSoundAheadPlaces = 6, kSoundAheadLines = 32, kSoundAheadMost = 0x10000;
constexpr uint32_t kSoundAheadAgain = 16;  // steps after which an actor's data is looked up again

struct SoundAheadActor {
    uint32_t actor = 0, count = 0;
    const uint8_t* lines[kSoundAheadLines];

    void Add(const uint8_t* host) {
        for (uint32_t i = 0; i < count; ++i) {
            if (uintptr_t(lines[i]) / 64 == uintptr_t(host) / 64) return;
        }
        if (count < kSoundAheadLines) lines[count++] = host;
    }
    void Add(uint32_t address) {
        const uint8_t* host = address != 0 ? GuestFlat::HostPointer(address) : nullptr;
        if (host != nullptr) Add(host);
    }
    // Remembers the place and returns the pointer there. Nothing in guest memory is trusted: 0 where there is none.
    uint32_t Follow(uint32_t address) {
        const uint8_t* host = address != 0 && (address & 3) == 0 ? GuestFlat::HostPointer(address) : nullptr;
        if (host == nullptr) return 0;
        Add(host);
        return uint32_t(host[0]) << 24 | uint32_t(host[1]) << 16 | uint32_t(host[2]) << 8 | host[3];
    }
};

struct SoundAheadList {
    std::vector<SoundAheadActor> actors;
    size_t place = 0;
};
SoundAheadList g_soundAheadKarts, g_soundAheadDrivers, g_soundAheadItems;
bool g_soundAheadOn = false;  // inside RaceMgr::Calc
uint32_t g_soundAheadStep = 0;

uint32_t SoundAhead_At(uint32_t object, uint32_t offset) { return object != 0 ? object + offset : 0; }

// 0x807029CC: where the kart's position is. `link` is the actor's Kart::Link.
void SoundAhead_Position(SoundAheadActor& a, uint32_t link, uint32_t& kart) {
    kart = a.Follow(a.Follow(link + 4));
    const uint32_t body = a.Follow(SoundAhead_At(a.Follow(SoundAhead_At(kart, 8)), 144));
    a.Add(SoundAhead_At(a.Follow(SoundAhead_At(body, 4)), 104));
}

void SoundAhead_Kart(SoundAheadActor& a) {
    for (uint32_t i = 0; i < 0x100; i += 0x40) a.Add(a.actor + i);
    uint32_t kart = 0;
    SoundAhead_Position(a, a.actor + 148, kart);
    a.Add(SoundAhead_At(a.Follow(kart), 16));
    a.Add(SoundAhead_At(a.Follow(SoundAhead_At(kart, 4)), 4));
    // 0x80591138: the ground under each wheel
    const uint32_t wheels = a.Follow(SoundAhead_At(kart, 16));
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t wheel = a.Follow(SoundAhead_At(wheels, 4 * i));
        const uint32_t physics = a.Follow(SoundAhead_At(wheel, 152));
        a.Add(SoundAhead_At(a.Follow(SoundAhead_At(physics, 28)), 116));
    }
}

void SoundAhead_Driver(SoundAheadActor& a) {
    for (uint32_t i : {0u, 0x40u, 0x80u, 0x100u, 0x130u, 0x6C0u}) a.Add(a.actor + i);
    uint32_t kart = 0;
    SoundAhead_Position(a, a.actor + 148, kart);
    a.Add(SoundAhead_At(a.Follow(SoundAhead_At(kart, 4)), 4));
}

void SoundAhead_Item(SoundAheadActor& a) {
    a.Add(a.actor);
    a.Add(a.actor + 0x60);
    a.Add(SoundAhead_At(a.Follow(a.actor + 144), 68));
}

template <void (*Look)(SoundAheadActor&)>
void SoundAhead_Run(CpuContext* ctx, SoundAheadList& list, void (*update)(CpuContext*)) {
    if (!g_soundAheadOn || list.place >= kSoundAheadMost) { update(ctx); return; }
    const uint32_t actor = ctx->gpr[3];
    const size_t place = list.place++;
    // Half of an actor's data at a time: a processor drops requests past what it can keep open.
    for (uint32_t half = 0; half < 2; ++half) {
        const size_t ahead = place + (half == 0 ? kSoundAheadPlaces : kSoundAheadPlaces / 2);
        if (ahead >= list.actors.size()) continue;
        const SoundAheadActor& next = list.actors[ahead];
        for (uint32_t i = half; i < next.count; i += 2) __builtin_prefetch(next.lines[i]);
    }
    update(ctx);  // first: now everything looked at below is at hand
    if (place >= list.actors.size()) list.actors.resize(place + 1);
    SoundAheadActor& a = list.actors[place];
    if (a.actor == actor && (uint32_t(place) + g_soundAheadStep) % kSoundAheadAgain != 0) return;
    a.actor = actor;
    a.count = 0;
    Look(a);
}

}  // namespace

// Audio::RaceMgr::Calc(this), once per step
extern "C" void SoundAhead_Calc_80710ca0(CpuContext* ctx) {
    static const bool old = std::getenv("MKW100_TEST_OLD_LOOPS") != nullptr;
    ++g_soundAheadStep;
    g_soundAheadKarts.place = g_soundAheadDrivers.place = g_soundAheadItems.place = 0;
    g_soundAheadOn = !old;
    MKW_GUEST_NEXT(80710CA0)(ctx);
    g_soundAheadOn = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x80710CA0, SoundAhead_Calc_80710ca0, "SoundAhead_Calc_80710ca0");

void SoundAhead::Source(uint32_t place, uint32_t source, uint32_t link) {
    constexpr uint32_t kAhead = 12;
    struct Place { uint32_t source; const uint8_t *type, *link; };
    static std::vector<Place> places;
    if (!g_soundAheadOn || place >= kSoundAheadMost) return;
    if (place + kAhead < places.size()) {
        __builtin_prefetch(places[place + kAhead].type);
        __builtin_prefetch(places[place + kAhead].link);
    }
    if (place >= places.size()) places.resize(place + 1);
    if (places[place].source != source) {
        places[place] = {source, GuestFlat::HostPointer(source), GuestFlat::HostPointer(source + link)};
    }
}

// Audio::KartActor::Update: far_cpu.cpp has the wrapper
void SoundAhead::KartActorUpdate(CpuContext* ctx, void (*update)(CpuContext*)) {
    SoundAhead_Run<SoundAhead_Kart>(ctx, g_soundAheadKarts, update);
}

// The same for the drivers' voices, 0x80864000: far_cpu.cpp has that wrapper too
void SoundAhead::DriverActorUpdate(CpuContext* ctx, void (*update)(CpuContext*)) {
    SoundAhead_Run<SoundAhead_Driver>(ctx, g_soundAheadDrivers, update);
}

extern "C" void SoundAhead_ItemActor_807042d0(CpuContext* ctx) {
    SoundAhead_Run<SoundAhead_Item>(ctx, g_soundAheadItems, MKW_GUEST_NEXT(807042D0));
}
REGISTER_NATIVE_WRAPPER_AS(0x807042D0, SoundAhead_ItemActor_807042d0, "SoundAhead_ItemActor_807042d0");
