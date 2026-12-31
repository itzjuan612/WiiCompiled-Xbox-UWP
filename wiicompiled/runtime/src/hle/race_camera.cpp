// mkw100: the race-end camera past 12 racers.
//
// AutoCameraMoverRace is the auto camera that takes over once the camera's racer has finished. It is
// allocated with 0x200 bytes in RaceCamera::_ct 0x805A1D10, and its base constructor allocates its
// 56-byte action machine (AI::Base-like, at +0x28) right after it. On a course camera of type 4
// (action 4, OnAction4Update 0x805AC560) it keeps two arrays of 12 entries, one per kart: s16 timers at
// +0x1B8 and floats at +0x1D0, the last field of the object. OnAction4Update walks every kart of
// Kart::Manager (count at +0x24), not 12, and calls 0x805ACF5C for each kart whose timer is nonzero.
// 0x805ACF5C sets that kart's two entries, indexed by its player index. Past 12 racers, karts 12 and
// up read their timers from the float array and wrote their floats past the object.
//
// Online with 13 humans and 11 CPUs (wfc29-hub) the host jumped to 0x3CDD49E0 and then to 0 in
// AI::Base::UpdateActions. Its memory dump showed the camera on type 4 and the action machine at
// mover +0x210 (behind an intact 16-byte heap block header). The machine's current action held
// 0x3CDD49E0, a float (0.027) and kart 16's slot, and the fields after it held more weights between
// 0 and 1 (karts 19 to 22).
// Karts past 12 now leave the arrays alone, so the camera reacts to the first 12 karts only. This is
// presentation only: the race code never reads the camera. (The constructor never sets the arrays,
// so whether a kart's timer is nonzero depends on the heap's leftovers. That, and needing a type-4
// course camera, is why the crash came and went.)

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "runtime_log.h"

#include <cstdint>

namespace {

constexpr uint32_t kCameraKartEntries = 12;  // the arrays at +0x1B8 (s16) and +0x1D0 (f32)

bool GuestRam(uint32_t address) {
    return Memory::IsObjectRam(address);
}

// The kart's player index, as 0x80590A5C reads it (kart -> pointers -> settings, u8 at +0x10).
// 0xFF when a pointer on the way is not guest RAM.
uint32_t KartPlayerIndex(uint32_t kart) {
    if (!GuestRam(kart)) return 0xFF;
    const uint32_t pointers = Memory::Read32(kart);
    if (!GuestRam(pointers)) return 0xFF;
    const uint32_t settings = Memory::Read32(pointers);
    if (!GuestRam(settings)) return 0xFF;
    return Memory::Read8(settings + 0x10);
}

} // namespace

// AutoCameraMoverRace: set the entries of kart r4 (0x805ACF5C).
extern "C" void RaceCamera_SetKartEntries_805acf5c(CpuContext* ctx) {
    const uint32_t player = KartPlayerIndex(ctx->gpr[4]);
    if (player >= kCameraKartEntries) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            RT_LOGF("race-camera", "race-end camera: kart %u past its 12 entries, left alone\n", player);
        }
        return;
    }
    MKW_GUEST_NEXT(805ACF5C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805ACF5C, RaceCamera_SetKartEntries_805acf5c, "RaceCamera_SetKartEntries_805acf5c");
