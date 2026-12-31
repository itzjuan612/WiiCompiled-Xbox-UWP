// mkw100: Moonview Highway's cars in the air.
//
// Objects::HighwayCar::Update calls 0x806D827C each frame for a car that was hit. How far it has turned over is
// worked out from: +0x1C0 frames since the hit, +0x204 turn a frame, +0x208 frames until it lands (measured at the
// landing, and divided by from then on), +0x220 whether it landed once. nw4r::math::SinFIdx and CosFIdx bring an angle
// down in steps of a whole turn, so an endless one never comes back: a 10,240-racer race stopped for good that way
// after its results (25.12.2026, last calls 0x806D84C4 -> 0x806B3AC4 -> 0x802303BC). The
// car keeps a flag per racer who touched it, 12 of them, right before these values (+0x1B1): racer 12 marked it as hit without any
// of them being set, racer 111 as landed. Those writes now go elsewhere (array-sites.txt); should the values be wrong
// all the same, they are logged and the car goes on with those of a fresh hit.
// The same writes hid a bomb car's explosion while its hit still counted: marked as hit by racer 12 it never goes off (0x806D7F58
// returns at once), and racers 15 to 17 wrote into +0x1C0, so 0x806D8B5C took the orange ball (a model, +0xDC) away the next frame.
// From about 80 racers up another fault did the same until 28.12.2026: clip_info_limit.cpp.
//
// Whoever touches a car is spared by all cars for the next 200 frames (OnCollision takes the car's soft reaction then), a rule of the
// original game: HighwayManager keeps a timer per racer (+0x120, up to 600) and 0x806D50AC, once a frame, starts it again for
// everybody with a flag on some car. For racers 12+ it read the cars' other values instead of the flags, so these racers were spared
// nearly always once one car had been hit, or never after a hit of their own. Their flags are in kFlagSink; they are read here.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/guest_abi.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {

constexpr uint32_t kCarHit = 0x1BD, kCarFrames = 0x1C0, kCarTurn = 0x204, kCarFlight = 0x208, kCarLanded = 0x220;
constexpr float kCarFlightFresh = 200.0f / 3.0f, kCarTurnFresh = 390.0f / kCarFlightFresh;  // as 0x806D7EA4 works them out
constexpr uint32_t kCarFramesMost = 216000;  // an hour; a tumble takes a few seconds

// Tests: the class and kind of the cars that went off, and the first racer's place.
uint32_t g_bombClass = 0, g_bombKind = 0;
bool CarFirstRacer(float& x, float& z) {
    uint32_t p = Memory::Read32(0x809C18F8);  // Kart::Manager*, first kart, its parts, body, physics holder, physics
    for (const uint32_t next : {0x20u, 0x0u, 0x0u, 0x8u, 0x90u, 0x4u}) p = Memory::IsObjectRam(p) ? Memory::Read32(p + next) : 0;
    if (!Memory::IsObjectRam(p)) return false;
    x = Memory::ReadFloat32(p + 0x68);
    z = Memory::ReadFloat32(p + 0x70);
    return true;
}
uint32_t CarRaceFrame() {
    const uint32_t raceinfo = Memory::Read32(0x809BD730);
    return raceinfo ? Memory::Read32(raceinfo + 0x20) : 0;
}

bool CarValueOk(float value, float least, float most) { return std::isfinite(value) && value >= least && value <= most; }

} // namespace

extern "C" void HighwayCar_Tumble_806d827c(CpuContext* ctx) {
    const uint32_t car = ctx->gpr[3], frames = Memory::Read32(car + kCarFrames);
    const float turn = Memory::ReadFloat32(car + kCarTurn), flight = Memory::ReadFloat32(car + kCarFlight);
    if (frames > kCarFramesMost || !CarValueOk(turn, -1000.0f, 1000.0f) || !CarValueOk(flight, 1.0f, float(kCarFramesMost))) {
        static uint32_t logged = 0;
        if (logged++ < 20) {
            RT_LOGF("highway-car", "car 0x%08X: tumble put right, frames %u, turn %g (0x%08X), flight %g (0x%08X), hit %u, landed %u %u, kind %u, at (%.0f, %.0f, %.0f)\n",
                   car, frames, turn, Memory::Read32(car + kCarTurn), flight, Memory::Read32(car + kCarFlight), Memory::Read8(car + kCarHit),
                   Memory::Read8(car + kCarLanded), Memory::Read8(car + kCarLanded + 1), Memory::Read32(car + 0x154),
                   Memory::ReadFloat32(car + 0x30), Memory::ReadFloat32(car + 0x34), Memory::ReadFloat32(car + 0x38));
        }
        Memory::WriteFloat32(car + kCarTurn, kCarTurnFresh);
        Memory::WriteFloat32(car + kCarFlight, kCarFlightFresh);
        if (frames > kCarFramesMost) Memory::Write32(car + kCarFrames, 0);
    }
    MKW_GUEST_NEXT(806D827C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806D827C, HighwayCar_Tumble_806d827c, "HighwayCar_Tumble_806d827c");

// 0x806D7F58(car): a bomb car goes off. MKW100_TRACE_EFFECTS=1 (tests): when, and how far from the first racer.
extern "C" void HighwayCar_Explode_806d7f58(CpuContext* ctx) {
    static const bool trace = std::getenv("MKW100_TRACE_EFFECTS") != nullptr;
    const uint32_t car = ctx->gpr[3];
    const bool starts = trace && Memory::Read8(car + kCarHit) == 0;
    MKW_GUEST_NEXT(806D7F58)(ctx);
    if (!starts) return;
    g_bombClass = Memory::Read32(car);
    g_bombKind = Memory::Read32(car + 0x154);
    float x = 0, z = 0;
    if (!CarFirstRacer(x, z)) return;
    RT_LOGF("highway-car", "bomb car (class 0x%08X, kind %u) goes off at race frame %u, %.0f from the first racer\n", g_bombClass, g_bombKind, CarRaceFrame(),
            std::hypot(Memory::ReadFloat32(car + 0x30) - x, Memory::ReadFloat32(car + 0x38) - z));
}
REGISTER_NATIVE_WRAPPER_AS(0x806D7F58, HighwayCar_Explode_806d7f58, "HighwayCar_Explode_806d7f58");

// MKW100_TEST_BOMB_CAR=1 (tests): from race frame 600 on, a bomb car 2,500 to 6,000 units ahead of the first racer goes off, once in 5 s.
static void HighwayCar_TestBomb(CpuContext* ctx, uint32_t manager) {
    static const bool on = std::getenv("MKW100_TEST_BOMB_CAR") != nullptr;
    static float lastX = 0, lastZ = 0;
    static uint32_t lastFrame = 0;
    if (!on) return;
    float x = 0, z = 0;
    const uint32_t frame = CarRaceFrame(), cars = Memory::Read32(manager + 0xD8), count = Memory::Read32(manager + 0xEC);
    if (g_bombClass == 0 || !CarFirstRacer(x, z)) return;
    const float dx = x - lastX, dz = z - lastZ, speed = std::hypot(dx, dz);
    lastX = x;
    lastZ = z;
    if (frame < 600 || frame < lastFrame + 300 || speed < 20.0f) return;
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        const uint32_t car = Memory::Read32(cars + 4 * i);
        if (Memory::Read32(car) != g_bombClass || Memory::Read32(car + 0x154) != g_bombKind || Memory::Read8(car + kCarHit) != 0) continue;
        const float cx = Memory::ReadFloat32(car + 0x30) - x, cz = Memory::ReadFloat32(car + 0x38) - z, away = std::hypot(cx, cz);
        if (away < 2500.0f || away > 6000.0f || cx * dx + cz * dz < 0.9f * away * speed) continue;
        lastFrame = frame;
        const CpuContext kept = *ctx;
        ctx->gpr[3] = car;
        InvokeIndirectCpu(0x806D7F58, ctx);
        *ctx = kept;
        return;
    }
}

// HighwayManager 0x806D50AC(this): +0x100 racers, +0x120 s32 timers[racers].
extern "C" void HighwayManager_Touched_806d50ac(CpuContext* ctx) {
    const uint32_t manager = ctx->gpr[3], timers = Memory::Read32(manager + 0x120);
    const uint32_t racers = std::min<uint32_t>(Memory::Read32(manager + 0x100), ArrayOverflow::kMaxPlayers);
    static std::vector<int32_t> before;
    before.clear();
    HighwayCar_TestBomb(ctx, manager);
    for (uint32_t i = 12; i < racers; ++i) before.push_back(int32_t(Memory::Read32(timers + 4 * i)));
    MKW_GUEST_NEXT(806D50AC)(ctx);
    for (uint32_t i = 12; i < racers; ++i) {
        const uint32_t flag = ArrayOverflow::kFlagSink + i;
        int32_t timer = before[i - 12];
        if (Memory::Read8(flag) != 0) {
            Memory::Write8(flag, 0);
            if (timer >= 200) timer = 0;
        }
        Memory::Write32(timers + 4 * i, uint32_t(std::min(timer + 1, 600)));
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x806D50AC, HighwayManager_Touched_806d50ac, "HighwayManager_Touched_806d50ac");
