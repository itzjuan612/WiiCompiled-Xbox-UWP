// mkw100: Effects::Mgr::Update without waiting for memory at each kart, and partly on several threads.
//
// Every step it updates the effects of all karts one after the other (Effects::Player::Update): where the kart is and how it moves,
// then about a dozen effects such as the star, lightning and Bullet Bill, nearly all of them off. That reads some forty places in
// memory per kart, most of them through several pointers in a row, and with 1024 racers none of it is in the processor's cache any
// more. The karts come in the same order every step: the wrappers below remember where the data of each one is and ask for that of
// the one kEffectsAheadPlaces further on, then call the game's function as it is.
//
// That part reads guest memory and never writes it. What it remembers is only a hint: where it is out of date, that costs time.
//
// About half of the rest is Effects::Player::UpdateValues, the first thing that Player::Update does: it reads the kart and the race's
// cameras and writes only the Effects::Player itself. So when the first kart gets there it is done for all of them at once, on the threads that run karts
// (KartWorkers::ForEachObject), and each kart then finds its own done. The effects themselves stay in the game's order: they share
// memory, sounds and random numbers.
//
// Tests: MKW100_TEST_OLD_LOOPS=1 leaves all of it out. MKW100_TEST_VERIFY_LOOPS=1 lets the game's thread work out the values at their own
// place as well and compares. At 1024 racers on an M5 Pro the first part alone saved 10 to 13% of the karts' part.
// The second brings 2 to 3% more steps a second with 1,000 racers (Coconut Mall 37.7 -> 38.6, Luigi Circuit 39.4 -> 40.5).

#include "effects_ahead.h"
#include "abi_bridge.h"
#include "guest_flat_memory.h"
#include "guest_function_imports.h"
#include "kart_workers.h"
#include "memory.h"
#include "runtime_log.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr size_t kEffectsAheadPlaces = 4, kEffectsAheadLines = 96, kEffectsAheadMost = 0x10000;
constexpr uint32_t kEffectsAheadAgain = 16;  // steps after which a kart's data is looked up again
#if defined(__APPLE__) && defined(__aarch64__)
constexpr uint32_t kEffectsAheadLine = 128;
#else
constexpr uint32_t kEffectsAheadLine = 64;
#endif

// Effects::Player: pointers to the effects that it looks at in every step
constexpr uint32_t kEffectsAheadEffects[] = {516, 528, 532, 536, 560, 564, 568, 572, 576, 580, 584, 636};

struct EffectsAheadKart {
    uint32_t player = 0, count = 0;
    const uint8_t* lines[kEffectsAheadLines];

    void Add(uint32_t address, uint32_t size = 4) {
        if (address == 0) return;
        const uint64_t end = uint64_t(address) + size;  // 64 bits: a broken pointer may lie at the very end
        for (uint64_t at = address & ~(kEffectsAheadLine - 1); at < end; at += kEffectsAheadLine) {
            const uint8_t* host = GuestFlat::HostPointer(uint32_t(at));
            bool known = host == nullptr || count == kEffectsAheadLines;
            for (uint32_t i = 0; i < count && !known; ++i) known = lines[i] == host;
            if (!known) lines[count++] = host;
        }
    }
    // Remembers object +offset and returns the pointer there. Nothing in guest memory is trusted: 0 where there is none.
    uint32_t Follow(uint32_t object, uint32_t offset) {
        const uint32_t address = object + offset;
        const uint8_t* host = object != 0 && (address & 3) == 0 ? GuestFlat::HostPointer(address) : nullptr;
        if (host == nullptr) return 0;
        Add(address);
        return uint32_t(host[0]) << 24 | uint32_t(host[1]) << 16 | uint32_t(host[2]) << 8 | host[3];
    }
    void Part(uint32_t object, uint32_t offset, uint32_t size) {
        if (object != 0) Add(object + offset, size);
    }

    void Look() {
        count = 0;
        const uint32_t kart = Follow(Follow(player, 280), 0);
        Part(player, 0, 384);
        Part(player, 496, 172);
        Part(player, 1740, 432);
        Part(player, 2732, 28);
        Part(Follow(kart, 4), 4, 12);
        const uint32_t body = Follow(Follow(kart, 8), 144);
        Part(body, 156, 48);
        const uint32_t physics = Follow(body, 4);
        Part(physics, 104, 12);
        Part(physics, 212, 12);
        const uint32_t item = Follow(kart, 20);
        Part(item, 213, 1);
        Part(item, 328, 1);
        Follow(Follow(item, 740), 0);
        const uint32_t movement = Follow(kart, 40);
        Part(movement, 24, 12);
        Part(movement, 356, 12);
        Follow(Follow(kart, 44), 28);
        Part(Follow(kart, 80), 32, 4);
        for (const uint32_t offset : kEffectsAheadEffects) {
            const uint32_t effect = Follow(player, offset);
            Follow(effect, 0);
            Part(Follow(effect, 120), 8, 8);  // its emitter
        }
    }
};

std::vector<EffectsAheadKart> g_effectsAheadKarts;  // by kart
std::vector<uint32_t> g_effectsAheadRun;  // the karts whose turn comes in this step; effects_order.cpp leaves some out in the largest races
size_t g_effectsAheadPlace = 0;           // in that list
bool g_effectsAheadBegun = false;
bool g_effectsAheadOn = false;  // inside Mgr::Update
uint32_t g_effectsAheadMgr = 0;
uint32_t g_effectsAheadStep = 0;

// Effects::Player
constexpr uint32_t kEffectsPlayerSize = 0x848;  // all that UpdateValues writes
constexpr uint32_t kEffectsPlayerSteps = 304, kEffectsPlayerNone = 245;  // written by Player::Update just before: a counter, a flag
constexpr size_t kEffectsValuesFewest = 64;  // fewer karts: not worth waking the other threads
struct EffectsValues {
    std::vector<uint32_t> players;  // whose values are there, in the game's order
    size_t next = 0;                // the one whose turn it is
    std::vector<uint8_t> verify;    // MKW100_TEST_VERIFY_LOOPS: how each looked afterwards
};
EffectsValues g_effectsValues;

bool EffectsAhead_Verify() {
    static const bool verify = std::getenv("MKW100_TEST_VERIFY_LOOPS") != nullptr;
    return verify;
}

void EffectsAhead_Values(CpuContext* ctx) {
    EffectsValues& v = g_effectsValues;
    v.players.clear();
    v.next = 0;
    g_effectsAheadRun.clear();
    const uint32_t count = Memory::Read32(g_effectsAheadMgr), players = Memory::Read32(g_effectsAheadMgr + 104);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t player = Memory::Read32(players + 4 * i);
        if (i + 12 < count) {  // all that is read of a racer left out, here and in its own turn
            const uint8_t* const next = MKW_FLAT_GUEST_BASE + Memory::Read32(players + 4 * (i + 12));
            __builtin_prefetch(next);
            __builtin_prefetch(next + 0x4C);
            __builtin_prefetch(next + kEffectsPlayerSteps);
        }
        if (EffectsOrder_Skips(player)) continue;  // its values stay as they are, too
        g_effectsAheadRun.push_back(i);
        const uint32_t status = Memory::Read32(Memory::Read32(Memory::Read32(player + 280)) + 4);
        // As Player::Update asks: such a kart only gets its effects ended.
        if ((Memory::Read32(status + 12) & 0x80000) == 0) v.players.push_back(player);
    }
    const size_t n = v.players.size();
    if (n < kEffectsValuesFewest) { v.players.clear(); return; }
    std::vector<uint8_t> before;
    const auto each = [&](std::vector<uint8_t>& bytes, bool out) {
        bytes.resize(n * kEffectsPlayerSize);
        for (size_t i = 0; i < n; ++i) {
            uint8_t* const at = Memory::GetPointer(v.players[i], kEffectsPlayerSize);
            std::memcpy(out ? bytes.data() + i * kEffectsPlayerSize : at, out ? at : bytes.data() + i * kEffectsPlayerSize, kEffectsPlayerSize);
        }
    };
    if (EffectsAhead_Verify()) each(before, true);
    if (!KartWorkers::ForEachObject(ctx, v.players.data(), uint32_t(n), [](CpuContext* c) { MKW_GUEST_NEXT(80693E94)(c); })) v.players.clear();
    else if (EffectsAhead_Verify()) each(v.verify, true), each(before, false);
}

}  // namespace

// Effects::Mgr::Update(this), once per step
extern "C" void EffectsAhead_MgrUpdate_8067cb88(CpuContext* ctx) {
    static const bool old = std::getenv("MKW100_TEST_OLD_LOOPS") != nullptr;
    ++g_effectsAheadStep;
    g_effectsAheadPlace = 0;
    g_effectsAheadOn = !old;
    g_effectsAheadBegun = false;
    g_effectsAheadMgr = ctx->gpr[3];
    EffectsOrder_Step(true);
    MKW_GUEST_NEXT(8067CB88)(ctx);
    EffectsOrder_Step(false);
    g_effectsAheadOn = false;
    g_effectsValues.players.clear();
}
REGISTER_NATIVE_WRAPPER_AS(0x8067CB88, EffectsAhead_MgrUpdate_8067cb88, "EffectsAhead_MgrUpdate_8067cb88");

// Effects::Player::Update(this): effects_order.cpp has the wrapper. Before the first kart of a step, left out or not.
void EffectsAhead_Begin(CpuContext* ctx) {
    if (!g_effectsAheadOn || g_effectsAheadBegun) return;
    g_effectsAheadBegun = true;
    EffectsAhead_Values(ctx);
}

// For a kart that is not left out.
void EffectsAhead_PlayerUpdate(CpuContext* ctx, void (*original)(CpuContext*)) {
    if (!g_effectsAheadOn || g_effectsAheadPlace >= g_effectsAheadRun.size() || g_effectsAheadRun.back() >= kEffectsAheadMost) {
        original(ctx);
        return;
    }
    const uint32_t player = ctx->gpr[3];
    const size_t at = g_effectsAheadPlace++;
    const uint32_t place = g_effectsAheadRun[at];
    // Half of a kart's data at a time: a processor drops requests past what it can keep open.
    for (uint32_t half = 0; half < 2; ++half) {
        const size_t ahead = at + (half == 0 ? kEffectsAheadPlaces : kEffectsAheadPlaces / 2);
        if (ahead >= g_effectsAheadRun.size() || g_effectsAheadRun[ahead] >= g_effectsAheadKarts.size()) continue;
        const EffectsAheadKart& next = g_effectsAheadKarts[g_effectsAheadRun[ahead]];
        for (uint32_t i = half; i < next.count; i += 2) __builtin_prefetch(next.lines[i]);
    }
    original(ctx);  // first: now everything looked at below is at hand
    if (place >= g_effectsAheadKarts.size()) g_effectsAheadKarts.resize(place + 1);
    EffectsAheadKart& kart = g_effectsAheadKarts[place];
    if (kart.player == player && (place + g_effectsAheadStep) % kEffectsAheadAgain != 0) return;
    kart.player = player;
    kart.Look();
}

// Effects::Player::UpdateValues(this)
extern "C" void EffectsAhead_UpdateValues_80693e94(CpuContext* ctx) {
    EffectsValues& v = g_effectsValues;
    const uint32_t player = ctx->gpr[3];
    // Nearly always the next one. Never a second time for a kart whose values are there: some of them count steps.
    size_t place = v.next;
    while (place < v.players.size() && v.players[place] != player) ++place;
    if (place >= v.players.size()) { MKW_GUEST_NEXT(80693E94)(ctx); return; }
    v.next = place + 1;
    if (!EffectsAhead_Verify()) return;
    static uint64_t asked = 0, wrong = 0;
    MKW_GUEST_NEXT(80693E94)(ctx);
    const uint8_t* const ours = v.verify.data() + place * kEffectsPlayerSize;
    const uint8_t* const game = Memory::GetPointer(player, kEffectsPlayerSize);
    uint32_t first = kEffectsPlayerSize;
    for (uint32_t i = 0; i < kEffectsPlayerSize && first == kEffectsPlayerSize; ++i) {
        if (ours[i] != game[i] && i != kEffectsPlayerNone && i - kEffectsPlayerSteps >= 4) first = i;
    }
    const bool same = first == kEffectsPlayerSize;
    wrong += !same;
    if (++asked == 1 || (!same && wrong < 20) || asked % 100000 == 0) {
        RT_LOGF("effects-values", "%llu karts checked, %llu wrong (this one from +0x%X)\n", (unsigned long long)asked, (unsigned long long)wrong, first);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80693E94, EffectsAhead_UpdateValues_80693e94, "EffectsAhead_UpdateValues_80693e94");
