// mkw100: CPU racers with the game's low-detail kart and driver models.
//
// Every kart+driver archive exists in three detail levels: Race/Kart/<kart>-<char>.szs, _2.szs
// and _4.szs (about half the size). In a _4 archive the driver is one static model ("model_cpu",
// no animations) and the kart one merged model ("model_lod", no separate wheels or arms); the full
// archive has the animated driver ("model" plus "model_lod") and the kart in parts. The game uses
// the _4 set in split screen (two or more screens) for every racer that is not a local player:
//  - RaceScene::OnEnter (0x80553C50) passes detail level 2 to ArchiveMgr::LoadKartArchive
//    (0x80540E3C, r8: 0, 1, 2 for "", "_2", "_4");
//  - Kart::BRRESHandle's constructor (0x80576B3C) sets +0x11, which builds the merged kart;
//  - DriverController::Load (0x807C8758) sets +0xA8, which CreateModelDirectors (0x807D21F8) reads
//    to build "model_cpu" (falling back to "model").
// All three read the screen count, so in a one-screen race nobody gets them. Past 12 racers the CPU
// racers here get all three.
//
// Retro Rewind (alone, with a skin pack, or with Item Fever's items): its character skins
// (Race/Kart/<kart>-<char>-<n>.szs) have the full set only, so a CPU wearing one keeps the full
// models, and a CPU with the stock look, whose archives are the disc's, gets the low-detail set. At
// most 100 CPUs wear a skin (rr_skins.cpp, kSkinnedRacers), so at 160 racers 60 or more are low detail.
//
// Windowed at 128 racers this took the frame rate from 30-36 to 48-49 fps. Video settings, "Low-detail
// CPU racers" ([video] low_detail_cpus, default on), turns it off; MKW100_TEST_KART_LOD=0 / 1 forces
// it off / on, at any racer count (for measuring). 2 is 1 with Retro Rewind's skinned CPUs too: its
// loader finds no "<char>-<n>_4" archive and loads the stock one, so they lose their skin's model.
//
// A race with it differs from one without (same seed, different result): the CPU drivers' models
// are not animated, so the race takes another course from the start.

#include "hle/base_skins.h"
#include "abi_bridge.h"
#include "runtime_config.h"
#include "guest_abi/player_slots.h"
#include "guest_function_imports.h"
#include "hle/mod_build.h"
#include "guest_abi/wide_bytes.h"
#include "hle/netplay.h"
#include "hle/rr_skins.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <vector>

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

namespace {

constexpr uint32_t KartLod_Racedata = 0x809BD728;     // RaceConfig::spInstance
constexpr uint32_t KartLod_RacerCount = 0x24;         // u8
constexpr uint32_t KartLod_PlayerType = 0x38;         // per scenario player: 0 local human, 1 CPU, 4 online
constexpr uint32_t KartLod_LowDetail = 2;             // "_4"
constexpr uint32_t KartLod_HandleMergedKart = 0x11;   // Kart::BRRESHandle: u8, build the merged kart
constexpr uint32_t KartLod_HandleSplitLocal = 0x12;   // Kart::BRRESHandle: u8, a split-screen local player
constexpr uint32_t KartLod_HandleRacer = 0x13;        // Kart::BRRESHandle: u8 racer
constexpr uint32_t KartLod_DriverCpuModel = 0xA8;     // DriverController: u8, build "model_cpu"
constexpr uint32_t KartLod_Screens = 0x27;            // Racedata: u8, screens in this race
constexpr uint32_t KartLod_Kmp = 0x809BD6E8;          // KMP::Manager*
constexpr uint32_t KartLod_ObjectScreens = 0x3A;      // a raw GOBJ entry: u16, for how many screens it is
constexpr uint32_t KartLod_BrresExists = 0x8055BA00;  // ModelDirector::BRRESExists(archive, name)
constexpr uint32_t KartLod_CourseModelName = 0x808A4BF7;  // "course_d_model.brres"
constexpr uint16_t KartLod_FixedParts[] = {0x12F, 0x131, 0x153, 0x161};  // castletree1, castletree2, FlagA2, windmill
constexpr uint32_t KartLod_Racers = PlayerSlots::kMaxPlayers;

bool g_lowDetail[KartLod_Racers];  // racers whose archive was loaded at level 2 here
MKW_SAVE_STATE(g_lowDetail);

int KartLod_ForcedMode() {
    static const int mode = [] {
        const char* v = std::getenv("MKW100_TEST_KART_LOD");
        return v == nullptr ? -1 : (v[0] == '0' ? 0 : v[0] == '2' ? 2 : 1);
    }();
    return mode;
}

bool KartLod_UseLowDetail(uint32_t racer, uint32_t character) {
    const int forced = KartLod_ForcedMode();
    if (forced == 0) return false;
    const ModBuild::Kind kind = ModBuild::Current();
    const bool retroRewind = ModBuild::HasKnownRetroRewindCode();
    if (!retroRewind && kind != ModBuild::Kind::None && kind != ModBuild::Kind::ItemFever &&
        kind != ModBuild::Kind::SplitScreen8 && kind != ModBuild::Kind::GeckoCodes) return false;
    const uint32_t rd = Memory::Read32(KartLod_Racedata);
    if (!Memory::IsObjectRam(rd)) return false;
    // Netplay: every human but slot 0 is a CPU-type racer (netplay.md, "Racers"), and the
    // low-detail driver ("model_cpu", DriverController +0xA8) has no animations: the trick
    // (DriverController vtable +0x1C, 0x807D18EC, does nothing while +0xA8 is set), leaning and the
    // rest were gone for them on every screen, the joiner's own racer included (06.12.2026, slot 1 of 3).
    // Humans keep the full models. The models change the race, so every client must choose the same
    // racers: netplay ignores this PC's setting ([video] low_detail_cpus) and always uses the default.
    const bool netplay = Netplay::Active();
    // Retro Rewind's skins are dealt at random on each PC, so its clients would choose differently.
    if (netplay && retroRewind) return false;
    if (netplay && Netplay::IsRemoteHuman(racer)) {
        static uint32_t logged = 0;
        if (logged++ < 4) RT_LOGF("kart-lod", "racer %u is a netplay human: full kart and driver models\n", racer);
        return false;
    }
    const bool setting = netplay ? true : RuntimeConfigFile::LowDetailCpus(true);
    if (forced < 0 && (!setting || WideBytes::Read(rd + KartLod_RacerCount) <= 12)) {
        return false;
    }
    if (Memory::Read32(rd + MKW100_PlayerSlotOffset(racer) + KartLod_PlayerType) != 1) return false;  // CPUs only
    return !retroRewind || forced == 2 || RrSkins::CpuRaceSkin(racer, character) == 0;
}

} // namespace

// Called from the one wrapper on 0x80540E3C (local_vs.cpp, LocalVs_BattleKartArchive_80540e3c) before
// the game's code: r3 ArchiveMgr, r4 racer, r5 kart, r6 character, r7 colour, r8 detail level.
void KartLod_OnLoadKartArchive(CpuContext* ctx) {
    const uint32_t racer = ctx->gpr[4];
    if (racer >= KartLod_Racers) return;
    g_lowDetail[racer] = false;
    if (ctx->gpr[8] == 0 && KartLod_UseLowDetail(racer, ctx->gpr[6])) {
        ctx->gpr[8] = KartLod_LowDetail;
        g_lowDetail[racer] = true;
    }
    // Once per process, when the first race's last racer has loaded.
    static bool logged = false;
    const uint32_t rd = Memory::Read32(KartLod_Racedata);
    const uint32_t count = Memory::IsObjectRam(rd) ? WideBytes::Read(rd + KartLod_RacerCount) : 0;
    if (!logged && racer + 1 == count) {
        uint32_t low = 0;
        for (uint32_t i = 0; i < count && i < KartLod_Racers; ++i) low += g_lowDetail[i];
        if (low != 0) {
            logged = true;
            RT_LOGF("kart-lod", "%u of %u racers use the low-detail kart and driver models\n", low, count);
        }
    }
}

// A racer who wears a skin (base_skins.cpp): the function above does not run for that one.
void KartLod_KeepFullDetail(uint32_t racer) {
    if (racer < KartLod_Racers) g_lowDetail[racer] = false;
}

// Kart::BRRESHandle::__ct(this, ?, ghost, racer): the merged kart for a low-detail racer.
extern "C" void KartBRRESHandle_ct_80576b3c(CpuContext* ctx) {
    const uint32_t handle = ctx->gpr[3];
    // u8 racer; past 255 racers the whole value a wbyte load gives (guest_abi/wide_bytes.h).
    const uint32_t racer = WideBytes::Enabled() && ctx->gpr[6] < WideBytes::kLimit ? ctx->gpr[6] : ctx->gpr[6] & 0xFF;
    MKW_GUEST_NEXT(80576B3C)(ctx);
    if (racer < KartLod_Racers && g_lowDetail[racer]) {
        Memory::Write8(handle + KartLod_HandleMergedKart, 1);
        Memory::Write8(handle + KartLod_HandleSplitLocal, 0);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80576B3C, KartBRRESHandle_ct_80576b3c, "KartBRRESHandle_ct_80576b3c");

// The course: ArchiveMgr::LoadCourseArchive(this, course, heap, splitScreen) (0x80540760) loads
// Race/Course/<name>_d.szs when its last argument is set and that file exists (else <name>.szs).
// The _d archive holds the same collision and objects with a lighter model (course_d_model.brres,
// which CourseMgr::CreateInstance takes whenever the archive has it). RaceScene::OnEnter sets the
// argument for split screen only; with Video settings, "Low-detail course" ([video] low_detail_course,
// default off: about 1 fps at 128 racers on course 0x08) it is set past 12 racers too.
// MKW100_TEST_COURSE_LOD=0 / 1 forces it off / on.
extern "C" void ArchiveMgr_LoadCourseArchive_80540760(CpuContext* ctx) {
    static const int forced = [] {
        const char* v = std::getenv("MKW100_TEST_COURSE_LOD");
        return v == nullptr ? -1 : (v[0] == '0' ? 0 : 1);
    }();
    if (ctx->gpr[6] == 0 && forced != 0) {
        bool use = forced == 1;
        if (forced < 0 && RuntimeConfigFile::LowDetailCourse(false)) {
            const uint32_t rd = Memory::Read32(KartLod_Racedata);
            use = Memory::IsObjectRam(rd) && WideBytes::Read(rd + KartLod_RacerCount) > 12;
        }
        if (use) {
            static uint32_t logged = 0;
            if (logged++ == 0) RT_LOGF("kart-lod", "the course loads its split-screen model when it has one\n");
            ctx->gpr[6] = 1;
        }
    }
    MKW_GUEST_NEXT(80540760)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80540760, ArchiveMgr_LoadCourseArchive_80540760, "ArchiveMgr_LoadCourseArchive_80540760");

// ObjectsMgr::CreateAllObjects(this, ...) places those objects of the course file (KMP, GOBJ) that are meant for the number of
// screens (Racedata +0x27): raw entry +0x3A, bit 0 one screen, bit 1 two, bit 2 three or four. The split-screen model of Moo Moo
// Meadows has the start banner, the trees and the windmill as fixed parts, and that of Mario Circuit its trees; their objects are
// for one screen only. With that model on one screen all of them stood there twice, and the sails of the windmill's object, which
// take the texture kazari_01 of the course (kazari_01_d in that model), wore whatever was drawn before them. The objects are left
// out here, as in split screen. None of them is solid, so the race stays the same.
bool KartLod_SplitScreenCourse(CpuContext* ctx) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = 1;  // the course's archive
    ctx->gpr[4] = KartLod_CourseModelName;
    InvokeIndirectCpu(KartLod_BrresExists, ctx);  // what CourseMgr::CreateInstance asks to choose the model
    const bool there = ctx->gpr[3] != 0;
    *ctx = saved;
    return there;
}

extern "C" void ObjectsMgr_CreateAllObjects_80826e8c(CpuContext* ctx) {
    std::vector<uint32_t> fixed;  // raw entries of the objects that the course model has already
    const uint32_t racedata = Memory::Read32(KartLod_Racedata), kmp = Memory::Read32(KartLod_Kmp);
    const uint32_t section = Memory::IsObjectRam(kmp) ? Memory::Read32(kmp + 0x28) : 0;
    if (Memory::IsObjectRam(racedata) && Memory::Read8(racedata + KartLod_Screens) == 1 && Memory::IsObjectRam(section) &&
        KartLod_SplitScreenCourse(ctx)) {
        const uint32_t holders = Memory::Read32(section), count = Memory::Read16(section + 4);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t holder = Memory::Read32(holders + 4 * i), raw = Memory::IsObjectRam(holder) ? Memory::Read32(holder) : 0;
            if (raw == 0) continue;
            const uint16_t id = Memory::Read16(raw), screens = Memory::Read16(raw + KartLod_ObjectScreens);
            if ((screens & 7) != 1 || std::find(std::begin(KartLod_FixedParts), std::end(KartLod_FixedParts), id) == std::end(KartLod_FixedParts)) continue;
            Memory::Write16(raw + KartLod_ObjectScreens, uint16_t(screens & ~1));
            fixed.push_back(raw);
        }
        if (!fixed.empty()) RT_LOGF("kart-lod", "%zu objects are left out: the split-screen course model has them already\n", fixed.size());
    }
    MKW_GUEST_NEXT(80826E8C)(ctx);
    // The course file stays in memory when a race is started again.
    for (const uint32_t raw : fixed) Memory::Write16(raw + KartLod_ObjectScreens, uint16_t(Memory::Read16(raw + KartLod_ObjectScreens) | 1));
}
REGISTER_NATIVE_WRAPPER_AS(0x80826E8C, ObjectsMgr_CreateAllObjects_80826e8c, "ObjectsMgr_CreateAllObjects_80826e8c");

// DriverController::CreateModelDirectors(this, ..., handle r6, ghost r7): "model_cpu" for a
// low-detail racer.
extern "C" void DriverController_CreateModelDirectors_807d21f8(CpuContext* ctx) {
    const uint32_t handle = ctx->gpr[6];
    if (Memory::IsObjectRam(handle)) {
        const uint32_t racer = WideBytes::Read(handle + KartLod_HandleRacer);
        BaseSkins::OnCreateDriver(ctx->gpr[3], racer);
        if ((racer < KartLod_Racers && g_lowDetail[racer] && !BaseSkins::FullDriver(racer)) || BaseSkins::LightDriver(racer)) Memory::Write8(ctx->gpr[3] + KartLod_DriverCpuModel, 1);
    }
    MKW_GUEST_NEXT(807D21F8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807D21F8, DriverController_CreateModelDirectors_807d21f8,
                           "DriverController_CreateModelDirectors_807d21f8");
