// mkw100: the warnings of what is coming from behind, in big races and online.
//
// Two things warn. (1) The icon at the bottom of the screen, CtrlRaceItemBalloon, with a beep of its own (PlayUntargetedWarning
// 0x806F7AA8, sound 0x119). RaceBalloons holds what it may show: +0xBC a shell that follows this player, +0xB0 the nearest racer
// behind with a star, mega and so on (within 7500 units), +0xB8 a blue shell that is close; the icon takes the first of these. With
// many racers there is nearly always a racer for +0xB0, so a blue shell on its way never got the icon, and a red shell took +0xBC
// from a blue one. (Racers 12+ in +0xB0 also mostly stayed hidden: array site 0x807F3A40, race_balloons.cpp.) Here, past 12 racers,
// a blue shell goes first, and the setting says which of the others are left (F10, LocalVs::ItemWarnings).
// (2) The shell's own beep, below. All of this is the screen and the sound: nothing the race reads is written.
//
// A shell on its way to a racer beeps (Audio::ItemWarningMgr::PlayTargetedWarning 0x806F7828, sound 0x118, from 6000 units on, louder
// and faster as it comes closer) if that racer has a screen: ObjKouraTogezo::Update (0x807AD118) and ObjKouraRed::Update (0x807AA87C)
// ask Racedata for the racer's local player number, -1 for a computer. Online every client has racer 0 as the real local racer
// (netplay.h), so a joiner heard the shells after the host's racer and none after their own.
//
// Here a joiner's game leaves out the beep for racer 0, and plays it after the shell's update when the shell is after the joiner's own
// racer, by the game's own conditions. Only sound: nothing the race reads is written, so all clients stay the same. Offline and on the
// host both functions run as they are.

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/netplay.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_log.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

constexpr uint32_t kWarnMgr = 0x809C2320;          // Audio::ItemWarningMgr*: warnings from +0x14, one a screen
constexpr uint32_t kWarnKartManager = 0x809C18F8;  // Kart::Manager*: karts +0x20
constexpr uint32_t kWarnPosition = 0x44;           // Item::Obj
constexpr uint32_t kWarnTargetItems = 0x280;       // the Item::Player it follows, or 0; its racer +0x18
constexpr uint32_t kWarnTargetFound = 0x2A8;       // u8
constexpr uint32_t kWarnBlueTargetAt = 0x29C;      // where the followed racer is
constexpr uint32_t kWarnRedDistance = 0x284;       // float
constexpr uint32_t kWarnBlueState = 0x2C0;         // u16: 6 is the explosion
constexpr uint32_t kWarnBlueTarget = 0x2EC;        // the racer it flies to along the course

constexpr uint32_t kWarnRacedata = 0x809BD728;     // Racedata*: racer count +0x24, a screen's racer +0xB84
constexpr uint32_t kWarnObjectType = 0x4;          // Item::Obj: 1 red shell, 5 blue shell
constexpr uint32_t kWarnRacer = 0xB0;              // RaceBalloons: s32, -1 none
constexpr uint32_t kWarnBlueNear2 = 0xB4;          // float: how far the nearest blue shell is, squared
constexpr uint32_t kWarnBlueNear = 0xB8;           // Item::Obj*
constexpr uint32_t kWarnShell = 0xBC;              // Item::Obj*
constexpr float kWarnBlueNearLimit = 10000000.0f;  // the icon's own limit for +0xB8
constexpr float kWarnClose = 3000.0f;              // "Only what is close": about two seconds of a star's lead

bool g_warnOwn = false;  // the beep comes from here; game thread only
bool g_warnRed = false;  // inside ObjKouraRed::Update

uint32_t WarnRacers() {
    const uint32_t racedata = Memory::Read32(kWarnRacedata);
    return Memory::IsObjectRam(racedata) ? WideBytes::Read(racedata + 0x24) : 0;
}
bool WarnOnlyBlue() { return LocalVs::ItemWarnings() == LocalVs::Warnings::OnlyBlue; }
bool WarnTraceOn() {
    static const bool on = [] { const char* v = std::getenv("MKW100_TRACE_SOUND"); return v && *v && *v != '0'; }();
    return on;
}

// Whether this game shows a racer who is not the race's real local one.
bool WarnJoiner() {
    return Netplay::Active() && Netplay::OwnView() && Netplay::LocalSlot() != Netplay::LocalRacer();
}

struct WarnPoint { float x, y, z; };
WarnPoint WarnRead(uint32_t a) { return {Memory::ReadFloat32(a), Memory::ReadFloat32(a + 4), Memory::ReadFloat32(a + 8)}; }

bool WarnKartPosition(uint32_t racer, WarnPoint& out) {
    const uint32_t manager = Memory::Read32(kWarnKartManager);
    const uint32_t karts = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    uint32_t p = Memory::IsObjectRam(karts) ? Memory::Read32(karts + 4 * racer) : 0;
    for (const uint32_t next : {0x0u, 0x8u, 0x90u, 0x4u}) {  // kart, its parts, body, physics holder, physics
        if (!Memory::IsObjectRam(p)) return false;
        p = Memory::Read32(p + next);
    }
    if (!Memory::IsObjectRam(p)) return false;
    out = WarnRead(p + 0x68);
    return true;
}

// The racer whose items the shell follows, or -1.
int64_t WarnFollowed(uint32_t shell) {
    const uint32_t items = Memory::Read32(shell + kWarnTargetItems);
    return Memory::IsObjectRam(items) ? int64_t(WideBytes::Read(items + 0x18)) : -1;
}

void WarnPlay(CpuContext* ctx, float distance, const char* what) {
    const uint32_t manager = Memory::Read32(kWarnMgr);
    if (!Memory::IsObjectRam(manager)) return;
    CpuContext call = *ctx;
    call.gpr[3] = manager + 0x14;  // screen 0: the only one
    call.fpr[1].d = distance;
    g_warnOwn = true;
    InvokeIndirectCpu(0x806F7828, &call);  // PlayTargetedWarning(this, distance): checks the distance and whether the racer has finished
    g_warnOwn = false;
    static uint32_t frames = 0;
    if (distance < 6000.0f && (frames++ & 255) == 0) RT_LOGF("shell-warning", "a %s shell comes for racer %u\n", what, Netplay::LocalSlot());
}

// The sounds that share the beep's places: number and rank (0 to 127), the first to be pushed out first.
// SoundPlayer: +0xC count and +0x10 first of the list by rank, +0x24 places. Sound: +0x10 player, +0x48 and +0x8C rank, +0x90 number, +0xF0 link.
void WarnTracePlaces(uint32_t sound) {
    static uint32_t player = 0;
    if (sound != 0 && Memory::Contains(sound, 0x100)) player = Memory::Read32(sound + 0x10);
    if (!Memory::Contains(player, 0x28)) return;
    std::string text;
    uint32_t link = Memory::Read32(player + 0x10);
    for (uint32_t i = 0; i < 16 && link != player + 0x10 && Memory::Contains(link - 0xF0, 0x100); ++i) {
        const uint32_t at = link - 0xF0;
        char one[40];
        std::snprintf(one, sizeof(one), " %X:%d+%d", Memory::Read32(at + 0x90), int(Memory::Read8(at + 0x8C)), int32_t(Memory::Read32(at + 0x48)));
        text += one;
        link = Memory::Read32(link);
    }
    RT_LOGF("shell-warning", "  %u of %u places:%s\n", Memory::Read32(player + 0xC), Memory::Read32(player + 0x24), text.c_str());
    // The mixer's voices, lowest rank first: VoiceManager 0x802F12CC, list +8; voice: +0x8C and +0x90 channels, +0xA4 rank, +0x114 link.
    text.clear();
    uint32_t last = ~0u, same = 0, all = 0;
    const auto flush = [&] {
        if (same != 0) text += " " + std::to_string(int32_t(last)) + "x" + std::to_string(same);
    };
    link = Memory::Read32(0x802F12D4);
    for (uint32_t i = 0; i < 256 && link != 0x802F12D4 && Memory::Contains(link - 0x114, 0x11C); ++i) {
        const uint32_t at = link - 0x114, rank = Memory::Read32(at + 0xA4), channels = Memory::Read32(at + 0x8C) * Memory::Read32(at + 0x90);
        if (rank != last) {
            flush();
            last = rank;
            same = 0;
        }
        same += channels;
        all += channels;
        link = Memory::Read32(link);
    }
    flush();
    RT_LOGF("shell-warning", "  %u voices, rank x number:%s\n", all, text.c_str());
}

// MKW100_TRACE_SOUND=1: what becomes of the beep. The handle (+0x8) holds the sound while it plays; a sound that is pushed out of its
// place leaves it empty, and the next call starts it again.
void WarnTrace(uint32_t warning, uint32_t before, float distance) {
    if (!WarnTraceOn() || !(distance < 6000.0f)) return;
    static uint32_t calls = 0, silent = 0, starts = 0;
    ++calls;
    const uint32_t after = Memory::Read32(warning + 0x8);
    if (after == 0) ++silent;
    else if (before == 0) ++starts;
    if (before == 0 || after == 0 || calls % 30 == 0) {
        RT_LOGF("shell-warning", "call %u, distance %.0f: %s (so far %u starts, %u calls without a sound)\n", calls, double(distance),
                after == 0 ? "NO SOUND" : before == 0 ? "starts" : "plays on", starts, silent);
        WarnTracePlaces(after != 0 ? Memory::Read32(warning + 0x8) : 0);
    }
}

// The beeps share 8 places with items and with the star and mega music of every racer near by. That music starts at rank 100 and only
// then goes down to 80 (a computer racer's), so in a big field, where more racers want it than there are places, it starts anew every
// frame and pushed the beeps (90) out as often. Past 12 racers the beeps start, and stay, above everything.
constexpr uint32_t kWarnSoundRank = 0x8C;
constexpr uint8_t kWarnTopRank = 127;
bool g_warnStarts = false;

template <typename Next>
void WarnKeepPlace(CpuContext* ctx, uint32_t warning, Next next) {
    const bool many = WarnRacers() > 12;
    g_warnStarts = many;
    next(ctx);
    g_warnStarts = false;
    const uint32_t sound = many ? Memory::Read32(warning + 0x8) : 0;
    if (sound != 0) Memory::Write8(sound + kWarnSoundRank, kWarnTopRank);
}

} // namespace

extern "C" void ShellWarning_PlayTargeted_806f7828(CpuContext* ctx) {
    if (!g_warnOwn && WarnJoiner()) return;  // racer 0's
    if (g_warnRed && WarnOnlyBlue()) return;
    const uint32_t warning = ctx->gpr[3], before = Memory::Read32(warning + 0x8);
    const float distance = float(ctx->fpr[1].d);
    WarnKeepPlace(ctx, warning, MKW_GUEST_NEXT(806F7828));
    WarnTrace(warning, before, distance);
}
REGISTER_NATIVE_WRAPPER_AS(0x806F7828, ShellWarning_PlayTargeted_806f7828, "ShellWarning_PlayTargeted_806f7828");

// The icon's own beep, 0x119.
extern "C" void ShellWarning_PlayIcon_806f7aa8(CpuContext* ctx) {
    WarnKeepPlace(ctx, ctx->gpr[3], MKW_GUEST_NEXT(806F7AA8));
}
REGISTER_NATIVE_WRAPPER_AS(0x806F7AA8, ShellWarning_PlayIcon_806f7aa8, "ShellWarning_PlayIcon_806f7aa8");

// nw4r::snd::SoundPlayer::detail_Append(this, sound)
extern "C" void ShellWarning_Append_800a38d0(CpuContext* ctx) {
    if (g_warnStarts && ctx->gpr[4] != 0) Memory::Write8(ctx->gpr[4] + kWarnSoundRank, kWarnTopRank);
    MKW_GUEST_NEXT(800A38D0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800A38D0, ShellWarning_Append_800a38d0, "ShellWarning_Append_800a38d0");

// Item::ObjKouraTogezo::Update(this)
extern "C" void ShellWarning_Blue_807ad118(CpuContext* ctx) {
    const uint32_t shell = ctx->gpr[3];
    MKW_GUEST_NEXT(807AD118)(ctx);
    if (!WarnJoiner() || Memory::Read16(shell + kWarnBlueState) == 6) return;
    const uint32_t own = Netplay::LocalSlot();
    const WarnPoint at = WarnRead(shell + kWarnPosition);
    WarnPoint to{};
    const int64_t followed = Memory::Read8(shell + kWarnTargetFound) != 0 ? WarnFollowed(shell) : -1;
    if (followed >= 0) {
        if (followed != int64_t(own)) return;
        to = WarnRead(shell + kWarnBlueTargetAt);
    } else {  // still along the course: within 8000 units on the map and 1000 in height
        if (WideBytes::Read(shell + kWarnBlueTarget) != own || !WarnKartPosition(own, to)) return;
        if (std::hypot(at.x - to.x, at.z - to.z) >= 8000.0f || std::fabs(at.y - to.y) >= 1000.0f) return;
    }
    WarnPlay(ctx, std::hypot(at.x - to.x, at.y - to.y, at.z - to.z), "blue");
}
REGISTER_NATIVE_WRAPPER_AS(0x807AD118, ShellWarning_Blue_807ad118, "ShellWarning_Blue_807ad118");

// Item::ObjKouraRed::Update(this)
extern "C" void ShellWarning_Red_807aa87c(CpuContext* ctx) {
    const uint32_t shell = ctx->gpr[3];
    g_warnRed = true;
    MKW_GUEST_NEXT(807AA87C)(ctx);
    if (WarnJoiner() && WarnFollowed(shell) == int64_t(Netplay::LocalSlot())) {
        WarnPlay(ctx, Memory::ReadFloat32(shell + kWarnRedDistance), "red");
    }
    g_warnRed = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x807AA87C, ShellWarning_Red_807aa87c, "ShellWarning_Red_807aa87c");

// RaceBalloons::OnItemObjTargeting(this, Item::Obj&): a shell's update offers itself for the icon.
extern "C" void ShellWarning_Offer_807f1db4(CpuContext* ctx) {
    const uint32_t balloons = ctx->gpr[3], object = ctx->gpr[4];
    if (Memory::Read32(object + kWarnObjectType) != 5) {
        if (WarnOnlyBlue()) return;
        const uint32_t shell = Memory::Read32(balloons + kWarnShell);
        if (WarnRacers() > 12 && Memory::IsObjectRam(shell) && Memory::Read32(shell + kWarnObjectType) == 5) return;
    }
    MKW_GUEST_NEXT(807F1DB4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807F1DB4, ShellWarning_Offer_807f1db4, "ShellWarning_Offer_807f1db4");

// CtrlRaceItemBalloon::OnUpdate(this): +0x175 its screen, +0x188 its RaceBalloons. +0xB0 is worked out anew every frame.
extern "C" void ShellWarning_Icon_807f22bc(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3];
    const uint32_t balloons = Memory::Read32(control + 0x188);
    if (!Memory::IsObjectRam(balloons)) {
        MKW_GUEST_NEXT(807F22BC)(ctx);
        return;
    }
    const uint32_t racer = Memory::Read32(balloons + kWarnRacer);
    const LocalVs::Warnings which = LocalVs::ItemWarnings();
    const bool many = WarnRacers() > 12;
    float distance = -1.0f;
    bool leave = racer == 0xFFFFFFFF || which == LocalVs::Warnings::OnlyBlue;
    if (!leave && many) {
        WarnPoint own{}, other{};
        const uint32_t self = WideBytes::Read(Memory::Read32(kWarnRacedata) + 0xB84 + Memory::Read8(control + 0x175));
        if (WarnKartPosition(self, own) && WarnKartPosition(racer, other)) {
            distance = std::hypot(own.x - other.x, own.y - other.y, own.z - other.z);
        }
        leave = (which == LocalVs::Warnings::Nearest && distance > kWarnClose) ||
                (Memory::Read32(balloons + kWarnBlueNear) != 0 && Memory::ReadFloat32(balloons + kWarnBlueNear2) < kWarnBlueNearLimit);
    }
    if (leave) Memory::Write32(balloons + kWarnRacer, 0xFFFFFFFF);
    const uint32_t shell = Memory::Read32(balloons + kWarnShell), blue = Memory::Read32(balloons + kWarnBlueNear);
    MKW_GUEST_NEXT(807F22BC)(ctx);
    if (WarnTraceOn() && (racer != 0xFFFFFFFF || shell != 0 || blue != 0)) {
        static uint32_t frames = 0;
        if (frames++ % 30 == 0) {
            RT_LOGF("shell-warning", "icon: racer %d (%.0f away)%s, shell %u, blue shell near %u: %s\n", int(racer), double(distance),
                    leave ? " left out" : "", shell ? Memory::Read32(shell + kWarnObjectType) : 0, blue ? 1u : 0u,
                    Memory::Read8(control + 0x80) != 0 ? "hidden" : "shown");
        }
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x807F22BC, ShellWarning_Icon_807f22bc, "ShellWarning_Icon_807f22bc");
