// mkw100: keeps the place-change jingle's pitch in its 12-player range, and can leave the jingle out.
//
// Audio::RaceRSARPlayer::PlaySound (0x80716608) handles the HUD's place-change sounds
// (229 = place gained, 230 = place lost; CtrlRaceRankNum::OnUpdate plays them). Right after
// starting one it reads the local racer's place from RaceinfoPlayer+0x20 and calls 0x80717C48
// (sound handle, value, variable index 0), which writes `12 - place` into the sequence's local
// variable 0 through nw4r::snd::SeqSound::WriteVariable. The sequence turns that variable into
// the jingle's pitch: 1st place = 11 (highest) ... 12th place = 0 (lowest). Past 12 the value goes
// negative (200th = -188), a range the sequence was never written for, and the jingle comes out
// as a very high, piercing tone. Places past 12 are given 12th place's value instead, so they
// sound like 12th did. Places 1-12 are untouched, so a 12-player race plays exactly as before.
// Place 255 is the game's "none" in a byte, so it comes as -1 and gives 13, higher than 1st place: one
// high jingle on the way past it (heard by the user in a video, 30.12.2026). It is held as well.
//
// While the camera is with another racer the counter shows that one's place, but the pitch would still come from the player's: a player
// knocked out in 900th place heard every change of the leader as the lowest, slowest jingle. No place sounds then.
//
// In a big race the place changes all the time, so the jingle hardly ever stops. With [local_vs] place_sound = false (F10) PlaySound
// starts neither sound and returns no handle, as it does itself with these two once the race is over (0x807166A0).

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "hle/netplay.h"
#include "hle_stubs.h"
#include "memory.h"
#include "hle/tv_camera.h"
#include "local_vs.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

// Return address of the 0x80717C48 call in Audio::RaceRSARPlayer::PlaySound (place sounds only).
constexpr uint32_t kPlaceSoundPitchReturn = 0x8071675C;
constexpr uint32_t kPlaceGainedSound = 229, kPlaceLostSound = 230;

// Tests: MKW100_TEST_SOUND_BEATS=1 also prints how long each place jingle sounds, in blocks of 3 ms. A place changes several times a
// second in a big race and each jingle cuts the one before off, so only one every 4 seconds is started then.
namespace RankSoundLength {
uint32_t s_handle = 0, s_sound = 0, s_id = 0, s_from = 0, s_next = 0;

bool On() {
    static const bool on = std::getenv("MKW100_TEST_SOUND_BEATS") != nullptr;
    return on;
}

void End(const char* how) {
    std::printf("[rank-length] sound %u: %u blocks, %s\n", s_id, Audio_HLE_BlocksDelivered() - s_from, how);
    s_handle = 0;
}

void Started(uint32_t id, uint32_t handle) {
    if (!On()) return;
    if (handle == 0 || Memory::Read32(handle) == 0) return;
    s_handle = handle;
    s_sound = Memory::Read32(handle);
    s_id = id;
    s_from = Audio_HLE_BlocksDelivered();
}

bool Skip() {
    static uint32_t last = 0;
    if (!On()) return false;
    if (s_handle != 0 && Audio_HLE_BlocksDelivered() - s_from > 1300) End("still there after 4 s");
    if (s_handle != 0 || (last != 0 && Audio_HLE_BlocksDelivered() - last < 1333)) return true;
    last = Audio_HLE_BlocksDelivered();
    return false;
}
} // namespace RankSoundLength

} // namespace

void RankSound_TestBeat() {
    using namespace RankSoundLength;
    if (s_handle != 0 && Memory::Read32(s_handle) != s_sound) End("to its end");
}

extern "C" void RankSoundPitch_80717c48(CpuContext* ctx) {
    if (ctx->lr == kPlaceSoundPitchReturn && ctx->gpr[5] == 0 &&
        (static_cast<int32_t>(ctx->gpr[4]) < 0 || ctx->gpr[4] == 13)) {
        const bool none = ctx->gpr[4] == 13;  // place 255
        static bool logged[2] = {};
        if (!logged[none]) {
            logged[none] = true;
            std::fprintf(stderr, "[rank-sound] place %d: jingle pitch held at 12th place's\n",
                         none ? 255 : 12 - static_cast<int32_t>(ctx->gpr[4]));
        }
        ctx->gpr[4] = 0;  // 12 - 12: 12th place's pitch
    }
    if (ctx->lr == kPlaceSoundPitchReturn) RankSoundLength::Started(RankSoundLength::s_next, ctx->gpr[3]);
    MKW_GUEST_NEXT(80717C48)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80717C48, RankSoundPitch_80717c48, "RankSoundPitch_80717c48");

// SoundHandle* Audio::RaceRSARPlayer::PlaySound(this, u32 sound, u8 screen).
extern "C" void RankSound_Play_80716608(CpuContext* ctx) {
    const uint32_t sound = ctx->gpr[4];
    if ((sound == kPlaceGainedSound || sound == kPlaceLostSound) && !Netplay::Active() && TvCamera::Shown() > 0) {
        ctx->gpr[3] = 0;
        return;
    }
    if ((sound == kPlaceGainedSound || sound == kPlaceLostSound) && !LocalVs::PlaceSound()) {
        static bool logged = false;
        if (!logged) {
            logged = true;
            std::fprintf(stderr, "[rank-sound] off: no sound when the place changes\n");
        }
        ctx->gpr[3] = 0;
        return;
    }
    if (sound == kPlaceGainedSound || sound == kPlaceLostSound) {
        if (RankSoundLength::Skip()) {
            ctx->gpr[3] = 0;
            return;
        }
        RankSoundLength::s_next = sound;
    }
    MKW_GUEST_NEXT(80716608)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80716608, RankSound_Play_80716608, "RankSound_Play_80716608");
