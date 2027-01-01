// mkw100: Retro Rewind's tracks of one long lap with sections, past 12 racers.
//
// Retro Rewind 6.14.3 has tracks that are one lap long and count sections instead (SW2 Rainbow Road, and Through the Fire and Flames
// in its custom track pack). Their KMP says "RR" in the header of the checkpoints and gives each checkpoint a byte of flags after the
// list: 1 a section begins, 4 with its number, 2 the last section. Retro Rewind notes who passed which checkpoint in
//   0x818B0F24  u32 [12][8]  a bit for each checkpoint
//   0x818B10A4  u16 [12]     what Lakitu's sign shows
// and writes both by racer number, without asking for the 12. Past 12 racers the bits landed in the module's next variables: with 100
// racers, racer 70's first checkpoint went into the pointer of a function that Retro Rewind calls every race frame, and the game
// stopped at GO ("Missing indirect jump target 0x81863032", issue 71).
//
// Racers from 12 on have their list here. Of the rest they need only the last section, whose checkpoint makes their lap the race's last.
// Signs, sounds and music belong to the players at this screen, who are among the first 12, except in an online room of more than 12
// people: there one's own racer can be a later one, and for that one the last section is passed on to Retro Rewind's sound code. Racers
// 0 to 11 stay with Retro Rewind.

#include "abi_bridge.h"
#include "guest_abi/dispatch.h"
#include "guest_abi/rr_versions.h"
#include "guest_function_imports.h"
#include "hle/mod_build.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <array>
#include <cstdint>

namespace {

constexpr uint32_t kSectRacedata = 0x809BD728, kSectRaceinfo = 0x809BD730;
constexpr uint32_t kSectCourseMap = 0x809BD6E8;             // +0x20: the checkpoints: objects**, u16 count +4, the file's section +8
constexpr uint32_t kSectUpdateCheckPoint = 0x80534DF8;      // RaceinfoPlayer::UpdateCheckPoint, the game's or another hook's
constexpr uint32_t kSectLaps = 0xB8D;                       // the race's laps in Racedata
constexpr uint32_t kSectSounds = 0x809C27F8;                // Audio::RaceMgr, +0x3F: the racer whose race is heard
constexpr uint32_t kSectOwnRacers = 12, kSectRacers = 256;  // a pack's races end at 255 racers

// Bits for 256 checkpoints a racer, as Retro Rewind has them.
std::array<std::array<uint32_t, 8>, kSectRacers> g_sectPassed{};
bool g_sectTold = false;
MKW_SAVE_STATE(g_sectPassed, g_sectTold);

// Retro Rewind builds that have these tracks.
bool SectHere() { return ModBuild::HasKnownRetroRewindCode() && RrVersions::Current() >= RrVersions::Build::V6143; }

} // namespace

// At each race's load Retro Rewind empties its two lists.
extern "C" void RrSections_NewRace_818afa90(CpuContext* ctx) {
    MKW_GUEST_NEXT(818AFA90)(ctx);
    if (!SectHere()) return;
    for (auto& racer : g_sectPassed) racer.fill(0);
    g_sectTold = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x818AFA90, RrSections_NewRace_818afa90, "RrSections_NewRace_818afa90");

// In place of the game's RaceinfoPlayer::UpdateCheckPoint(this, s16 checkpoint, online), whose result (the checkpoint's object) it gives back.
extern "C" void RrSections_CheckPoint_818afa94(CpuContext* ctx) {
    const uint32_t player = ctx->gpr[3];
    const uint32_t racer = SectHere() ? Memory::Read8(player + 0x8) : 0;
    if (racer < kSectOwnRacers) {
        MKW_GUEST_NEXT(818AFA94)(ctx);
        return;
    }
    const uint32_t checkpoint = ctx->gpr[4] & 0xFFFF, before = Memory::Read16(player + 0xA);
    const bool online = ctx->gpr[5] != 0;
    InvokeIndirectCpu(kSectUpdateCheckPoint, ctx);
    const uint32_t reached = ctx->gpr[3];

    const uint32_t points = Memory::Read32(Memory::Read32(kSectCourseMap) + 0x20);
    const uint32_t section = Memory::Read32(points + 0x8), count = Memory::Read16(points + 0x4);
    if (Memory::Read16(section + 0x6) != 0x5252 || checkpoint >= count || checkpoint >= 256) return;
    if (Memory::Read8(Memory::Read32(Memory::Read32(kSectRaceinfo) + 0x14) + 0x41) == 0) return;  // the race's clock stands
    if ((Memory::Read32(player + 0x38) & 0x30) != 0) return;                                      // out of the race
    // Only a step to one of the checkpoints that follow the last one: not backwards, and not over a shortcut.
    const uint32_t from = Memory::Read32(Memory::Read32(points) + 4 * before);
    bool follows = false;
    for (uint32_t i = 0, n = Memory::Read16(from + 0x4); i < n && !follows; ++i) follows = Memory::Read32(from + 24 * i + 0x38) == reached;
    if (!follows) return;
    uint32_t& passed = g_sectPassed[racer][checkpoint / 32];
    const uint32_t bit = 1u << (checkpoint % 32);
    if ((passed & bit) != 0) return;
    passed |= bit;
    if (!g_sectTold) {
        g_sectTold = true;
        RT_LOGF("rr-sections", "a track of one lap with sections: racers from 12 on have their own list of checkpoints (first: racer %u)\n", racer);
    }
    if ((Memory::Read8(section + 0x8 + 20 * count + checkpoint) & 2) == 0) return;
    // u8 0x818B0F1C, which Retro Rewind's sound code (0x81855BE4) looks at and clears: the jingle and the music of the last section. Its
    // other flags would have it write the sign's list, which ends at racer 11.
    if (const uint32_t sounds = Memory::Read32(kSectSounds); sounds != 0 && Memory::Read8(sounds + 0x3F) == racer)
        Memory::Write8(RrVersions::Map(0x818AFA98), 2);
    if (!online) {
        const uint8_t laps = Memory::Read8(Memory::Read32(kSectRacedata) + kSectLaps);
        Memory::Write16(player + 0x24, laps);
        Memory::Write8(player + 0x26, laps);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x818AFA94, RrSections_CheckPoint_818afa94, "RrSections_CheckPoint_818afa94");
