// mkw100: Retro Rewind kart archives and character skins past 12 racers, skins on CPU racers, and
// Mii Outfit C open with the other unlocks.
//
// Retro Rewind ships up to 100 alternative skins per character (Character/AllKart
// "<kart>-<char>-<n>-allkart*.szs", Character/Driver "<char>-<n>.brres"). Its Code.pul scans which
// exist into a [24][101] flag table (0x81877CF8, built at 0x81802628) and lets each of the 4 local
// players pick one in the character menu, a [4][24] byte table (0x81878670).
//
// Its kart archive code gets the racer from an ArchiveMgr element address: (element - ArchiveMgr -
// 8) / 0x1C in the kart path builder 0x818026FC, and the same for the arrays at 0x8 and 0x158 in
// the stubs 0x81832DFC and 0x81832E24 in front of 0x81832CC4. mkw100 moves elements 12+ of those
// arrays out of line (array_overflow.h, class archive_manager), so with 13+ racers that division
// gave a garbage index and 0x81832CC4 read far out of bounds (24 racers crashed loading the karts).
// Here the index comes from ArrayOverflow::ElementIndex instead.
//
// The path builder reads row <racer> of the [4][24] table. A CPU racer never picked a skin, and
// past row 3 that read was outside the table. For every CPU racer, and every racer past 3, row 3
// is filled with a skin per character for the call and restored after it: in a menu series the
// skin dealt to the racer for the series (DealSeriesSkins), in a direct-boot race (tests) one
// picked from the skins that exist, or the stock look as one more choice, by a hash of the racer
// index, so a test replays the same field. Retro Rewind product only: the base game never calls
// these addresses.
//
// In a race the path builder is not what picks the skin: 0x81832B74 decides one skin per racer into
// a 12-byte table (0x8189F3EC; CPUs get a random existing skin) and the getter 0x818329A0 reads it
// back for 0x81832CC4. The decider walks the 12-slot scenario player array and wrote past the
// table, and the getter sends racers 12+ to a local player's row, so only about 12 racers got
// skins. More than 12 racers: both run natively over a per-racer table here (racers 0-11 also
// written to Retro Rewind's own table); a CPU's pick is CpuSkin's, the same as the path builder's.
//
// The addresses here are Retro Rewind 6.13.5's (Code.pul SHA-256 d68778e9...). An exe built from
// another build listed in guest_abi/rr_versions.inc (6.14.0 880e5286..., 6.14.3 3a0549dd...) uses that
// build's: RrVersions::Map moves them. The loader writes the Kamek code SHA-1 to 0x800017B0; a
// Code.pul that is not the build this exe was made from runs Retro Rewind's own code at every hook
// here, and a warning is logged once (mod_build.cpp).

#include "abi_bridge.h"
#include "guest_abi/rr_versions.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "hle/mod_build.h"
#include "hle/rr_skins.h"
#include "guest_function_imports.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>

namespace {

// True for the Retro Rewind build these addresses were measured on (mod_build.h).
bool KnownRrBuild() { return ModBuild::HasKnownRetroRewindCode(); }

// Toggle: off gives CPUs the stock look, as Retro Rewind itself does. The index fixes stay on.
constexpr bool kCpuSkins = true;
constexpr uint32_t kArchiveClass = 9;              // archive_manager in array_overflow.h
constexpr uint32_t kArchiveStride = 0x1C;          // ArchivesHolder
constexpr uint32_t kArchiveModels = 0x8;           // kartModelsHolders[12]
constexpr uint32_t kArchiveModels2 = 0x158;        // kartModelsHolders2[12]
constexpr uint32_t kSkinRacedata = 0x809BD728;     // RaceConfig::spInstance
constexpr uint32_t kSkinPlayerType = 0x38;         // slot type, 1: CPU (see driver_manager.cpp)
constexpr uint32_t kSkinCpuType = 1;
const uint32_t kSkinAvailable = RrVersions::Map(0x81877CF8);    // u8 [24][101]: skin n of character c exists
constexpr uint32_t kSkinAvailableStride = 101;
const uint32_t kSkinChosen = RrVersions::Map(0x81878670);       // u8 [4][24]: local player's skin per character
constexpr uint32_t kSkinCharacters = 24;
constexpr uint32_t kSkinMax = 100;
constexpr uint32_t kSkinRows = 4;
constexpr uint32_t kSkinBorrowRow = 3;

uint32_t ArchiveRacer(uint32_t element, uint32_t origin) {
    return ArrayOverflow::ElementIndex(ArrayOverflow::Class(kArchiveClass), element, origin, kArchiveStride);
}

uint32_t SkinHash(uint32_t racer, uint32_t character) {
    uint32_t x = racer * 0x9E3779B1u ^ (character + 1) * 0x85EBCA77u;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 12;
    return x;
}

// Skin budget: a skin loads one of Retro Rewind's large kart archives (about 4.9 MB to decompress),
// and at 128 racers they no longer fit (ArchiveFile::Decompress failed, then ARCInitHandle panicked).
// 100 fully skinned racers fit, so CPU racers from index 100 on keep the stock look and its small
// archive (64 until 2026-11-16; 100 skinned at 128 racers measured fine). Local players' own picks
// are not budgeted.
constexpr uint32_t kSkinnedRacers = 100;

// Once per process: how many skins Retro Rewind found per character (its Code.pul scans
// Character/Driver at boot), so a skin pack such as a character expansion shows in the log.
void LogSkinCounts() {
    static bool logged = false;
    if (logged) return;
    logged = true;
    uint32_t total = 0, most = 0;
    char line[24 * 6 + 1] = {};
    size_t used = 0;
    for (uint32_t c = 0; c < kSkinCharacters; ++c) {
        uint32_t count = 0;
        for (uint32_t n = 1; n <= kSkinMax; ++n) count += Memory::Read8(kSkinAvailable + c * kSkinAvailableStride + n) != 0;
        total += count;
        most = std::max(most, count);
        used += std::snprintf(line + used, sizeof(line) - used, " %u", count);
    }
    RT_LOGF("rr-skins", "%u skins found (most for one character: %u; per character:%s)\n", total, most, line);
}

uint8_t PickSkin(uint32_t racer, uint32_t character) {
    LogSkinCounts();
    if (racer >= kSkinnedRacers) return 0;
    const uint32_t row = kSkinAvailable + character * kSkinAvailableStride;
    uint32_t count = 0;
    for (uint32_t n = 1; n <= kSkinMax; ++n) count += Memory::Read8(row + n) != 0;
    uint32_t pick = SkinHash(racer, character) % (count + 1);  // 0 keeps the stock look
    if (pick == 0) return 0;
    for (uint32_t n = 1; n <= kSkinMax; ++n) {
        if (Memory::Read8(row + n) != 0 && --pick == 0) return static_cast<uint8_t>(n);
    }
    return 0;
}

const uint32_t kSkinDecided = RrVersions::Map(0x8189F3EC);     // u8 [12]: Retro Rewind's per-racer race skin
constexpr uint32_t kSkinInline = 12;
constexpr uint32_t kSkinRacersMax = 256;
constexpr uint32_t kSlotCharacter = 0x34;          // Racedata + slot: character id
constexpr uint32_t kSlotLocal = 0x2D;              // Racedata + slot: local player index (s8)
constexpr uint32_t kSkinHumanType = 0;
uint8_t g_raceSkin[kSkinRacersMax];

uint32_t RacerCount() {
    const uint32_t racedata = Memory::Read32(kSkinRacedata);
    return racedata == 0 ? 0 : Memory::Read8(racedata + 0x24);
}

bool SkinExists(uint32_t character, uint32_t skin) {
    return skin <= kSkinMax && Memory::Read8(kSkinAvailable + character * kSkinAvailableStride + skin) != 0;
}

bool IsCpu(uint32_t racer) {
    const uint32_t racedata = Memory::Read32(kSkinRacedata);
    return racedata != 0 && racer < Memory::Read8(racedata + 0x24) &&
           Memory::Read32(racedata + MKW100_PlayerSlotOffset(racer) + kSkinPlayerType) == kSkinCpuType;
}

// Menu series (LocalVs::SeriesId() > 0): the CPUs' skins are dealt at random once per series and
// kept for its races, so every series brings new looks. Each character has a shuffled bag of its
// looks (every existing skin and the stock look); a CPU of that character takes the next one, so
// all of a character's looks are on track before any repeats. The skin budget stays: at most
// kSkinnedRacers CPUs get a skin, the racers asked in random order so the skins are spread over
// the grid; a CPU over the budget takes the stock look and its skin goes back in the bag.
// Direct-boot races (tests) keep PickSkin's fixed picks.
uint32_t g_dealtSeries = 0;
uint8_t g_dealtSkin[kSkinRacersMax];
uint8_t g_dealtCharacter[kSkinRacersMax];

void DealSeriesSkins() {
    const uint32_t series = LocalVs::SeriesId();
    if (series == 0 || series == g_dealtSeries) return;
    LogSkinCounts();
    const uint32_t racedata = Memory::Read32(kSkinRacedata);
    const uint32_t count = std::min<uint32_t>(RacerCount(), kSkinRacersMax);
    if (racedata == 0 || count == 0) return;
    g_dealtSeries = series;
    std::mt19937 random(uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) ^ series);
    std::vector<uint32_t> order(count);
    std::iota(order.begin(), order.end(), 0u);
    std::shuffle(order.begin(), order.end(), random);
    std::vector<uint8_t> bags[kSkinCharacters];
    uint32_t skinned = 0;
    for (const uint32_t racer : order) {
        const uint32_t character = Memory::Read32(racedata + MKW100_PlayerSlotOffset(racer) + kSlotCharacter);
        g_dealtCharacter[racer] = uint8_t(character);
        g_dealtSkin[racer] = 0;
        if (character >= kSkinCharacters || !IsCpu(racer)) continue;
        std::vector<uint8_t>& bag = bags[character];
        if (bag.empty()) {
            bag.push_back(0);
            for (uint32_t n = 1; n <= kSkinMax; ++n) {
                if (SkinExists(character, n)) bag.push_back(uint8_t(n));
            }
            std::shuffle(bag.begin(), bag.end(), random);
        }
        uint8_t skin = bag.back();
        bag.pop_back();
        if (skin != 0 && skinned >= kSkinnedRacers) {
            bag.insert(bag.begin(), skin);
            skin = 0;
        }
        skinned += skin != 0;
        g_dealtSkin[racer] = skin;
    }
    RT_LOGF("rr-skins", "series %u: skins dealt to %u of %u racers\n", series, skinned, count);
}

// A CPU racer's skin for `character`: the series' deal, or PickSkin's in direct-boot races.
uint8_t CpuSkin(uint32_t racer, uint32_t character) {
    DealSeriesSkins();
    if (g_dealtSeries != 0 && g_dealtSeries == LocalVs::SeriesId() && racer < kSkinRacersMax &&
        g_dealtCharacter[racer] == character) {
        return g_dealtSkin[racer];
    }
    return PickSkin(racer, character);
}

// The stubs: r30 ArchiveMgr, r31 the element; r10 the racer for 0x81832CC4.
void ArchiveStub(CpuContext* ctx, uint32_t origin) {
    const uint32_t element = ctx->gpr[31];
    ctx->gpr[11] = element - ctx->gpr[30];
    ctx->gpr[0] = ctx->gpr[11] - origin;
    const uint32_t racer = ArchiveRacer(element, origin);
    ctx->gpr[10] = racer != ArrayOverflow::kNoArray ? racer : ctx->gpr[0] / kArchiveStride;
    InvokeIndirectCpu(RrVersions::Map(0x81832CC4), ctx);  // module code, not in the base map
}

} // namespace

uint8_t RrSkins::CpuRaceSkin(uint32_t racer, uint32_t character) {
    return kCpuSkins && character < kSkinCharacters ? CpuSkin(racer, character) : 0;
}

extern "C" void RR_ArchiveModels_81832dfc(CpuContext* ctx) {
    if (!KnownRrBuild()) { MKW_GUEST_NEXT(81832DFC)(ctx); return; }
    ArchiveStub(ctx, kArchiveModels);
}
REGISTER_NATIVE_WRAPPER_AS(0x81832DFC, RR_ArchiveModels_81832dfc, "RR_ArchiveModels_81832dfc");

extern "C" void RR_ArchiveModels2_81832e24(CpuContext* ctx) {
    if (!KnownRrBuild()) { MKW_GUEST_NEXT(81832E24)(ctx); return; }
    ArchiveStub(ctx, kArchiveModels2);
}
REGISTER_NATIVE_WRAPPER_AS(0x81832E24, RR_ArchiveModels2_81832e24, "RR_ArchiveModels2_81832e24");

// The kart path builder; r7 is the racer's kartModelsHolders element.
extern "C" void RR_KartSkinPath_818026fc(CpuContext* ctx) {
    const uint32_t racer = ArchiveRacer(ctx->gpr[7], kArchiveModels);
    // The menus' vehicle files (Scene/Model/Kart/<char>-<n>-allkart.szs) come through here too, and only they use slots 0 to 3 of a menu:
    // those are the local players' own. Who drives slot 0 to 3 of the last race says nothing about them: after a Grand Prix a computer
    // racer can stand there, and the menu then put the player's skin on the normal vehicles, lying next to them (issue 72).
    if (!KnownRrBuild() || racer == ArrayOverflow::kNoArray || racer < kSkinRows) {
        MKW_GUEST_NEXT(818026FC)(ctx);
        return;
    }
    const bool cpu = IsCpu(racer);
    const uint32_t borrow = kSkinChosen + kSkinBorrowRow * kSkinCharacters;
    uint8_t saved[kSkinCharacters];
    for (uint32_t c = 0; c < kSkinCharacters; ++c) {
        saved[c] = Memory::Read8(borrow + c);
        Memory::Write8(borrow + c, kCpuSkins && cpu ? CpuSkin(racer, c) : 0);
    }
    const uint32_t archive = Memory::Read32(ArrayOverflow::Class(kArchiveClass).instanceGlobal);
    ctx->gpr[7] = archive + kArchiveModels + kSkinBorrowRow * kArchiveStride;
    MKW_GUEST_NEXT(818026FC)(ctx);
    for (uint32_t c = 0; c < kSkinCharacters; ++c) Memory::Write8(borrow + c, saved[c]);
}
REGISTER_NATIVE_WRAPPER_AS(0x818026FC, RR_KartSkinPath_818026fc, "RR_KartSkinPath_818026fc");

// 0x81832B74(r3 = race scenario): decides every racer's skin for the race.
extern "C" void RR_DecideRaceSkins_81832b74(CpuContext* ctx) {
    const uint32_t count = RacerCount();
    if (count <= kSkinInline || !KnownRrBuild()) {
        MKW_GUEST_NEXT(81832B74)(ctx);
        return;
    }
    const uint32_t racedata = Memory::Read32(kSkinRacedata);
    for (uint32_t racer = 0; racer < count && racer < kSkinRacersMax; ++racer) {
        const uint32_t slot = racedata + MKW100_PlayerSlotOffset(racer);
        const uint32_t character = Memory::Read32(slot + kSlotCharacter);
        const uint32_t type = Memory::Read32(slot + kSkinPlayerType);
        uint8_t skin = 0;
        if (character < kSkinCharacters && type == kSkinHumanType) {
            const int32_t local = int8_t(Memory::Read8(slot + kSlotLocal));
            if (local >= 0 && uint32_t(local) < kSkinRows) skin = Memory::Read8(kSkinChosen + local * kSkinCharacters + character);
        } else if (character < kSkinCharacters && type == kSkinCpuType) {
            // Every race of a GP alike (the pick is per racer). Racedata +0xB8C, once read here as a
            // "CPUs stock" flag, is the race scenario's race number: CPUs lost their skins from race 2.
            skin = kCpuSkins ? CpuSkin(racer, character) : 0;
        }
        g_raceSkin[racer] = skin;
        if (racer < kSkinInline) Memory::Write8(kSkinDecided + racer, skin);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x81832B74, RR_DecideRaceSkins_81832b74, "RR_DecideRaceSkins_81832b74");

// 0x818329A0(racer, character, menu): a racer's skin for character, 0 for the stock look.
extern "C" void RR_RacerSkin_818329a0(CpuContext* ctx) {
    const uint32_t racer = ctx->gpr[3];
    const uint32_t character = ctx->gpr[4];
    if (racer < kSkinInline || RacerCount() <= kSkinInline || ctx->gpr[5] != 0 || !KnownRrBuild()) {
        MKW_GUEST_NEXT(818329A0)(ctx);
        return;
    }
    const uint32_t skin = racer < kSkinRacersMax ? g_raceSkin[racer] : 0;
    ctx->gpr[3] = character < kSkinCharacters && SkinExists(character, skin) ? skin : 0;
}
REGISTER_NATIVE_WRAPPER_AS(0x818329A0, RR_RacerSkin_818329a0, "RR_RacerSkin_818329a0");

// Mii Outfit C. Retro Rewind adds an Outfit C button to character selection and opens it only at
// 30000 VR: its OnActivate (0x8184FED8) calls PointRating::GetUserVR (0x8182AD58) from 0x8184FF60
// and compares the result with 30000.0f. While "All characters, vehicles and cups available"
// (local_vs unlock_all, on by default) is on, that one call reports 30000, so the button is open
// like the game's own unlocks. The VR shown anywhere else is untouched.
constexpr uint32_t kOutfitCVrCheckReturn = 0x8184FF64;  // 6.13.5 only
constexpr double kOutfitCVr = 30000.0;

extern "C" void RR_UserVr_8182ad58(CpuContext* ctx) {
    const bool outfitC = ctx->lr == kOutfitCVrCheckReturn && KnownRrBuild() && LocalVs::UnlocksEnabled();
    MKW_GUEST_NEXT(8182AD58)(ctx);
    if (outfitC && ctx->fpr[1].d < kOutfitCVr) {
        static bool logged = false;
        if (!logged) { logged = true; RT_LOGF("rr-skins", "Mii Outfit C unlocked (all characters available)\n"); }
        ctx->fpr[1].d = kOutfitCVr;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8182AD58, RR_UserVr_8182ad58, "RR_UserVr_8182ad58");

// Retro Rewind 6.14.0 has no GetUserVR: OnActivate reads the license's VR points (u32) from the
// save manager and compares them with 30000 (RKSYS::Mgr at 0x809BD748, current license u16 at
// +0x36, licenses 0x93F0 apart, VR points at +0x9050). With the unlock on, the current license
// holds 30000 for that call; its own VR is back right after. (In 6.13.5 the wrapper above opens
// the button and this one only calls through.)
constexpr uint32_t kRksysMgr = 0x809BD748;
constexpr uint32_t kRksysCurrentLicense = 0x36;
constexpr uint32_t kRksysLicenseStride = 0x93F0;
constexpr uint32_t kRksysLicenseVr = 0x9050;
constexpr uint32_t kOutfitCVrPoints = 30000;

extern "C" void RR_CharacterSelectActivate_8184fed8(CpuContext* ctx) {
    uint32_t vrAddress = 0;
    uint32_t savedVr = 0;
    if (RrVersions::Is614Layout() && KnownRrBuild() && LocalVs::UnlocksEnabled()) {
        const uint32_t rksys = Memory::Read32(kRksysMgr);
        if (rksys != 0) {
            const uint32_t license = Memory::Read16(rksys + kRksysCurrentLicense);
            const uint32_t at = rksys + kRksysLicenseVr + license * kRksysLicenseStride;
            if (license < 4 && Memory::Contains(at, 4) && Memory::Read32(at) < kOutfitCVrPoints) {
                vrAddress = at;
                savedVr = Memory::Read32(at);
                Memory::Write32(at, kOutfitCVrPoints);
                static bool logged = false;
                if (!logged) { logged = true; RT_LOGF("rr-skins", "Mii Outfit C unlocked (all characters available)\n"); }
            }
        }
    }
    MKW_GUEST_NEXT(8184FED8)(ctx);
    if (vrAddress != 0) Memory::Write32(vrAddress, savedVr);
}
REGISTER_NATIVE_WRAPPER_AS(0x8184FED8, RR_CharacterSelectActivate_8184fed8, "RR_CharacterSelectActivate_8184fed8");
