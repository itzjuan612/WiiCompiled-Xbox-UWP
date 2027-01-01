// mkw100: less per-frame work for CPU racers far from the camera, in races of more than 12.
//
// Two parts, both from the camera distance the game already computes every frame for each kart
// (ClipInfoMgr::Update, 0x80787774: the kart's ClipInfo, Kart::Player +0x6C, holds the squared
// distance to each screen's camera at +0xC + 4 * screen):
//  - sound: Audio::KartActor::Update (0x807076D0), the per-kart engine, road, drift and collision
//    sound logic, runs only for the nearest kKeepSound CPU racers (and every human). The others'
//    held sounds (engine, road) stop by themselves once nobody holds them; one-shot sounds already
//    playing finish. At 128 racers the race sound logic plus the sound thread were about 11% of the
//    game thread.
//  - drawing: a CPU kart's ClipInfo far distance (+0x8, squared; ClipInfo::Init 0x80787C24) is
//    lowered to the configured distance, so the game's own clipping (the same flags that hide karts
//    behind the camera) stops drawing it beyond that. Each kart's own far distance is kept and put
//    back when the limit goes, so the setting can change during a race.
// Neither changes the simulation: a race takes the same course with it on or off.
//
// The same far distance also keeps the renderer's frame buffers from filling up, always on: they do not
// hold a view of every racer on every course (Ghost Valley 2 filled three quarters of them at 4096
// racers), and draws that no longer fit are left out, whatever they are. So once a
// frame nearly filled one, only the nearest CPU karts are drawn until there is room again.
//
// [video] far_cpu_distance (F10, Screen and sound, "Draw distance of computer racers"): drawing only; 0 no limit, the draw
// distance in course units otherwise. Default 0. MKW100_TEST_FAR_CPU=<distance> overrides it and turns
// the sound part on too, MKW100_TEST_FAR_PARTS=sound / draw limits a test to one part,
// MKW100_TEST_FAR_LOG prints the CPU camera distances every 10 s.

#include "abi_bridge.h"
#include "far_cpu.h"
#include "kart_workers.h"
#include "local_vs.h"
#include "hle/netplay.h"
#include "settings_menu.h"
#include "guest_function_imports.h"
#include "hle/knockout.h"
#include "hle/tv_sound.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "places_ahead.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "sound_ahead.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

#include "aurora_extras.h"

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

namespace {

constexpr uint32_t FarCpu_Racedata = 0x809BD728;      // RaceConfig::spInstance
constexpr uint32_t FarCpu_RacerCount = 0x24;          // u8
constexpr uint32_t FarCpu_PlayerType = 0x38;          // per scenario player: 1 CPU
constexpr uint32_t FarCpu_KartManager = 0x809C18F8;   // Kart::Manager*: Kart::Player** at +0x20, u8 count at +0x24
constexpr uint32_t FarCpu_PlayerClip = 0x6C;          // Kart::Player: ClipInfo*
constexpr uint32_t FarCpu_ClipFar = 0x8;              // ClipInfo: squared far distance
constexpr uint32_t FarCpu_ClipDistance = 0xC;         // ClipInfo: squared camera distance, screen 0
constexpr uint32_t FarCpu_ActorLink = 0xDC;           // kart actor -> Kart::Link*
constexpr uint32_t FarCpu_Racers = PlayerSlots::kMaxPlayers;
constexpr uint32_t FarCpu_KeepSound = 12;
constexpr uint32_t FarCpu_KeepOpponents = FarCpu_KeepSound - 1;

bool FarCpu_InRam(uint32_t a) { return Memory::IsObjectRam(a); }

struct FarCpuConfig {
    bool sound = false, draw = true, log = false;
};

const FarCpuConfig& FarCpu_Settings() {
    static const FarCpuConfig c = [] {
        FarCpuConfig c;
        const char* forced = std::getenv("MKW100_TEST_FAR_CPU");
        const char* parts = std::getenv("MKW100_TEST_FAR_PARTS");
        c.sound = forced && std::atoi(forced) > 0 && (parts == nullptr || std::strstr(parts, "sound") != nullptr);
        c.draw = parts == nullptr || std::strstr(parts, "draw") != nullptr;
        c.log = std::getenv("MKW100_TEST_FAR_LOG") != nullptr;
        return c;
    }();
    return c;
}

// The setting; F10 changes it while the game thread reads it.
std::atomic<uint32_t>& FarCpu_Units() {
    static std::atomic<uint32_t> units{[] {
        const char* forced = std::getenv("MKW100_TEST_FAR_CPU");
        return forced ? uint32_t(std::max(std::atoi(forced), 0)) : RuntimeConfigFile::FarCpuDistance(0);
    }()};
    return units;
}

// Shadows of far racers, and whose karts are heard (F10; the drawing and game threads read them).
struct FarCpuLooks {
    std::atomic<uint32_t> shadows{RuntimeConfigFile::Get().farShadowsDistance.value_or(FarCpu::kShadowsDistance)};
    std::atomic<uint32_t> from{RuntimeConfigFile::Get().farLooksFrom.value_or(FarCpu::kLooksFrom)};
    std::atomic<bool> nearSounds{RuntimeConfigFile::Get().nearSoundsOnly.value_or(true)};
};
FarCpuLooks& FarCpu_Looks() {
    static FarCpuLooks looks;
    return looks;
}

// Offline GP and VS races with enough racers.
float FarCpu_LookLimit(uint32_t units) {
    if (units == 0 || Netplay::Active()) return 0.0f;
    const uint32_t rd = Memory::Read32(FarCpu_Racedata);
    if (!FarCpu_InRam(rd) || Memory::Read32(rd + 0xB70) > 1) return 0.0f;
    const uint32_t racers = WideBytes::Read(rd + FarCpu_RacerCount);
    return racers > 12 && racers >= FarCpu_Looks().from.load() ? float(units) * float(units) : 0.0f;
}

bool g_farCpuLimitSound = false;
bool g_farCpuSoundOn[FarCpu_Racers];   // this frame: whether the racer's KartActor runs
uint32_t g_farCpuFrame = 0;

constexpr uint32_t FarCpu_Raceinfo = 0x809BD730;      // Raceinfo*: race frames at +0x20
constexpr float FarCpu_BuffersHigh = 0.85f;           // a frame buffer this full: a tenth fewer karts each frame
constexpr float FarCpu_BuffersLow = 0.7f;             // below: a fiftieth more each frame, up to all
constexpr uint32_t FarCpu_DrawnLeast = 100;

uint32_t g_farCpuDrawn = FarCpu_Racers;   // how many of the nearest CPU karts are drawn
std::vector<float> g_farCpuOwnFar;        // each racer's own far distance, while a limit is on
MKW_SAVE_STATE(g_farCpuLimitSound, g_farCpuSoundOn, g_farCpuFrame, g_farCpuDrawn, g_farCpuOwnFar);

// Once a frame: whether fewer karts than the race's are drawn.
bool FarCpu_DrawLimit(uint32_t count) {
    static uint32_t lastFrame = 0, logged = 0;
    MKW_SAVE_STATE_OWN(lastFrame);
    const uint32_t info = Memory::Read32(FarCpu_Raceinfo);
    const uint32_t frame = FarCpu_InRam(info) ? Memory::Read32(info + 0x20) : 0;
    if (count == 0 || frame < lastFrame) {  // a new race: its karts have the game's far distances
        g_farCpuDrawn = FarCpu_Racers;
        g_farCpuOwnFar.clear();
        logged = 0;
    }
    lastFrame = frame;
    const uint32_t drawn = std::min(g_farCpuDrawn, count);
    const float use = aurora_get_frame_buffer_use();
    if (use > FarCpu_BuffersHigh && drawn > FarCpu_DrawnLeast) {
        g_farCpuDrawn = std::max(drawn - drawn / 10, FarCpu_DrawnLeast);
        if (logged == 0 || g_farCpuDrawn < logged - logged / 5) {
            logged = g_farCpuDrawn;
            RT_LOGF("far-cpu", "frame buffers %.0f%% full at race frame %u: the %u nearest of %u karts are drawn\n", use * 100,
                    frame, g_farCpuDrawn, count);
        }
    } else if (use < FarCpu_BuffersLow && drawn < count) {
        g_farCpuDrawn = drawn + drawn / 50 + 1;
        if (g_farCpuDrawn >= count) {
            logged = 0;
            RT_LOGF("far-cpu", "frame buffers %.0f%% full at race frame %u: all karts are drawn again\n", use * 100, frame);
        }
    }
    return std::min(g_farCpuDrawn, count) < count;
}

// Every CPU kart's far distance: the setting's (units, 0 for none), that of the g_farCpuDrawn nearest
// (limited), or its own back. d2: squared camera distances, negative for no CPU kart; sorted: the CPU
// karts' ones, in any order.
void FarCpu_ApplyDrawLimit(uint32_t players, uint32_t count, const float* d2, float* sorted, uint32_t cpus, uint32_t units, uint32_t drawn) {
    constexpr float kNoLimit = std::numeric_limits<float>::max();
    float limit = units ? float(units) * float(units) : kNoLimit;
    if (cpus > drawn) {
        std::nth_element(sorted, sorted + drawn - 1, sorted + cpus);
        limit = std::min(limit, sorted[drawn - 1]);
    }
    g_farCpuOwnFar.resize(count, -1.0f);
    for (uint32_t i = 0; i < count; ++i) {
        if (d2[i] < 0) continue;
        const uint32_t clipFar = Memory::Read32(Memory::Read32(players + 4 * i) + FarCpu_PlayerClip) + FarCpu_ClipFar;
        float& own = g_farCpuOwnFar[i];
        if (own < 0) own = Memory::ReadFloat32(clipFar);
        Memory::WriteFloat32(clipFar, std::min(own, limit));
    }
    if (limit == kNoLimit) g_farCpuOwnFar.clear();
}

}  // namespace

bool FarCpu::DrawLimited() { return !g_farCpuOwnFar.empty(); }
float FarCpu::ShadowsLimit() { return FarCpu_LookLimit(FarCpu_Looks().shadows.load()); }

void FarCpu::BindSettings() {
    // The right end, a step past the most, is no limit (0).
    static constexpr int kStep = 500, kLeast = 1000, kMost = 30000, kNoLimit = kMost + kStep;
    const auto distance = [](std::atomic<uint32_t>& value, const char* key, uint32_t normal) {
        SettingsMenu::Bind(std::string("video.") + key,
                           {.get = [at = &value] { const uint32_t units = at->load(); return units == 0 ? kNoLimit : int(std::min<uint32_t>(units, kMost)); },
                            .set = [at = &value, key](int to) {
                                *at = to > kMost ? 0 : uint32_t(to);
                                RuntimeConfigFile::WriteSetting("video", key, std::to_string(at->load()));
                            },
                            .normal = normal == 0 ? kNoLimit : int(normal), .low = kLeast, .high = kNoLimit});
    };
    distance(FarCpu_Looks().shadows, "far_shadows_distance", kShadowsDistance);
    SettingsMenu::Bind("video.far_looks_from", {.get = [] { return int(FarCpu_Looks().from.load()); },
                                                .set = [](int to) {
                                                    FarCpu_Looks().from = uint32_t(to);
                                                    RuntimeConfigFile::WriteSetting("video", "far_looks_from", std::to_string(to));
                                                },
                                                .normal = int(kLooksFrom), .low = 13, .high = int(PlayerSlots::kMaxPlayers)});
    SettingsMenu::Bind("audio.near_sounds_only", {.get = [] { return FarCpu_Looks().nearSounds.load() ? 1 : 0; },
                                                  .set = [](int to) {
                                                      FarCpu_Looks().nearSounds = to != 0;
                                                      RuntimeConfigFile::WriteSetting("audio", "near_sounds_only", to != 0 ? "true" : "false");
                                                  },
                                                  .normal = 1});
}

uint32_t FarCpu::DrawDistance() { return FarCpu_Units().load(); }

void FarCpu::SetDrawDistance(uint32_t units) {
    if (FarCpu_Units().exchange(units) != units) RuntimeConfigFile::SetFarCpuDistance(units);
}

// Kart::Manager::Update (0x8058FFE8), once a frame before the karts: which CPU racers keep their
// sound logic, and the far distance of their clipping.
void FarPairs_Frame(CpuContext* ctx, uint32_t mgr);  // far_pairs.cpp
bool KartLoops_Update(CpuContext* ctx);  // kart_loops.cpp: the karts on several threads

extern "C" void FarCpu_KartManagerUpdate_8058ffe8(CpuContext* ctx) {
    const FarCpuConfig& c = FarCpu_Settings();
    const uint32_t mgr = ctx->gpr[3];
    const uint32_t rd = Memory::Read32(FarCpu_Racedata);
    FarPairs_Frame(ctx, mgr);
    const bool race = FarCpu_InRam(mgr) && FarCpu_InRam(rd) && WideBytes::Read(rd + FarCpu_RacerCount) > 12;
    const uint32_t count = race ? std::min<uint32_t>(WideBytes::Read(mgr + 0x24), FarCpu_Racers) : 0;
    const bool large = count >= LocalVs::LargeFieldFrom() && LocalVs::LargeField();
    g_farCpuLimitSound = (large && FarCpu_Looks().nearSounds.load()) || c.sound;
    if (static bool logged = false; large && !logged) {
        logged = true;
        RT_LOGF("far-cpu", "large field: every kart is drawn, %s\n", g_farCpuLimitSound ? "the nearest 11 computer karts are heard" : "all are heard");
    }
    const bool fewer = FarCpu_DrawLimit(count);
    const uint32_t drawn = g_farCpuDrawn;
    const uint32_t units = c.draw ? FarCpu_Units().load() : 0;
    const bool limits = units > 0 || fewer || !g_farCpuOwnFar.empty();
    if (race && (limits || g_farCpuLimitSound || c.log)) {
        const uint32_t players = Memory::Read32(mgr + 0x20);
        float d2[FarCpu_Racers];
        uint32_t cpus = 0;
        float sorted[FarCpu_Racers];
        for (uint32_t i = 0; i < count; ++i) {
            g_farCpuSoundOn[i] = true;
            d2[i] = -1;
            const uint32_t player = Memory::Read32(players + 4 * i);
            const uint32_t clip = FarCpu_InRam(player) ? Memory::Read32(player + FarCpu_PlayerClip) : 0;
            if (!FarCpu_InRam(clip) || Memory::Read32(rd + MKW100_PlayerSlotOffset(i) + FarCpu_PlayerType) != 1) continue;
            d2[i] = Memory::ReadFloat32(clip + FarCpu_ClipDistance);
            sorted[cpus++] = d2[i];
        }
        if (limits) FarCpu_ApplyDrawLimit(players, count, d2, sorted, cpus, units, drawn);
        // reserve a slot for the local kart and bound ties before the camera starts moving.
        const uint32_t keep = large ? FarCpu_KeepOpponents : FarCpu_KeepSound;
        if (g_farCpuLimitSound && cpus > keep) {
            std::nth_element(sorted, sorted + keep - 1, sorted + cpus);
            const float limit = sorted[keep - 1];
            uint32_t ties = 0;
            for (uint32_t i = 0; i < keep; ++i) ties += sorted[i] == limit;
            for (uint32_t i = 0; i < count; ++i) {
                const bool tied = d2[i] == limit && ties;
                if (tied) --ties;
                g_farCpuSoundOn[i] = d2[i] < 0 || d2[i] < limit || tied;
            }
        }
        if (c.log && cpus > 0 && ++g_farCpuFrame % 600 == 0) {
            std::sort(sorted, sorted + cpus);
            RT_LOGF("far-cpu", "CPU camera distances: min %.0f p25 %.0f median %.0f p75 %.0f max %.0f (%u CPUs)\n",
                    std::sqrt(sorted[0]), std::sqrt(sorted[cpus / 4]), std::sqrt(sorted[cpus / 2]),
                    std::sqrt(sorted[cpus * 3 / 4]), std::sqrt(sorted[cpus - 1]), cpus);
        }
    } else {
        std::fill(std::begin(g_farCpuSoundOn), std::end(g_farCpuSoundOn), true);
    }
    if (!KartLoops_Update(ctx)) MKW_GUEST_NEXT(8058FFE8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058FFE8, FarCpu_KartManagerUpdate_8058ffe8, "FarCpu_KartManagerUpdate_8058ffe8");

namespace {

bool FarCpu_MutedCharacter(uint32_t actor) {
    const uint32_t racer = MKW100_WideLoad(actor, 0x6EC);
    return racer < FarCpu_Racers && !g_farCpuSoundOn[racer];
}

// the actor stores a link pointer, then 80590a5c follows two more pointers.
bool FarCpu_MutedLink(uint32_t link) {
    const uint32_t accessor = FarCpu_InRam(link) ? MemoryInline::FlatRead32(link) : 0;
    const uint32_t player = FarCpu_InRam(accessor) ? MemoryInline::FlatRead32(accessor) : 0;
    if (!FarCpu_InRam(player)) return false;
    const uint32_t racer = MKW100_WideLoad(player, 0x10);
    return racer < FarCpu_Racers && !g_farCpuSoundOn[racer];
}

// item update (807042d0) only forwards the item's position to the 3d actor.
bool FarCpu_UpdateItemSound(uint32_t actor) {
    using namespace MemoryInline;
    static const uint32_t setPosition = MKW_GADDR(807042E8);
    if (FlatRead32(FlatRead32(actor) + 0x30) != setPosition) return false;
    const uint32_t pos = FlatRead32(actor + 0x90) + 0x44;
    const bool reset = FlatRead8(actor + 0x7C) != 0;
    for (uint32_t i = 0; i < 12; i += 4) {
        const uint32_t value = FlatRead32(pos + i);
        if (!reset) {
            const float delta = std::bit_cast<float>(value) - std::bit_cast<float>(FlatRead32(actor + 0x64 + i));
            FlatWriteFloat32Native(actor + 0x70 + i, delta);
        }
        FlatWrite32(actor + 0x64 + i, value);
    }
    if (reset) FlatWrite8(actor + 0x7C, 0);
    return true;
}

} // namespace

bool FarCpu_MutedKart(uint32_t actor) {
    return g_farCpuLimitSound && LocalVs::LargeField() && FarCpu_MutedLink(Memory::Read32(actor + FarCpu_ActorLink));
}

namespace {
// What the walk below read at each place of the list in the last step. With thousands of karts it spent its time waiting for these,
// one after the other. Only a hint, to ask memory for them early: the walk itself follows the live list.
// number: where the racer's number is (past 255 its value is kept elsewhere, guest_abi/wide_bytes.h), 0 for none.
struct SoundPlace { uint32_t obj, own, first, second, third, number; };
std::vector<SoundPlace> g_soundsAhead;
constexpr size_t kSoundsAhead = 16;

void FarCpu_AskSoundAhead(size_t place) {
#if defined(__clang__) || defined(__GNUC__)
    if (place + kSoundsAhead >= g_soundsAhead.size() || !AsksAhead()) return;
    const SoundPlace& ahead = g_soundsAhead[place + kSoundsAhead];
    // A source is read up to +0x1D, with the link to the next one before that.
    for (const uint32_t address : {ahead.obj, ahead.obj + 0x1D, ahead.own, ahead.first, ahead.second, ahead.third})
        __builtin_prefetch(MKW_FLAT_GUEST_BASE + address);
    if (ahead.number != 0) WideBytes::Ask(ahead.number);
#endif
}
} // namespace

// walk the live list in guest order. the update thunks adjust this by -0x94
// for kart and character actors, -0x8c for items.
//
// In a large field nearly all of them belong to racers that are too far away to be heard (20,000 at 10,000 racers), and the walk only
// finds that out. So the karts' threads look first, in the order of the last step: whether the list still is that one, and who is
// muted. If it is, they also move the sounds of the items (5,600 of them, whatever the field), each of which only copies its item's
// place. Then only the others are left for this thread.
namespace {
constexpr uint8_t kSoundOther = 1, kSoundMuted = 2, kSoundTell = 4, kSoundItem = 8, kSoundListed = 16;  // Other: not in the list as before
constexpr size_t kSoundsFewest = 1024;  // sources: below that the walk is as fast
struct SoundLook {
    uint32_t next = 0, kart = 0, character = 0, item = 0;
    bool scenery = false;
    std::vector<uint8_t> marks;
};
SoundLook g_soundLook;

bool FarCpu_MutedSound(uint32_t obj, uint32_t update, uint32_t kart, uint32_t character) {
    return (update == kart && FarCpu_MutedLink(MemoryInline::FlatRead32(obj - 0x94 + FarCpu_ActorLink))) ||
           (update == character && FarCpu_MutedCharacter(obj - 0x94));
}

// False: the walk has to find out itself.
bool FarCpu_LookAtSounds(CpuContext* ctx, uint32_t list, uint32_t next, uint32_t kart, uint32_t character, uint32_t item, bool scenery) {
    using MemoryInline::FlatRead32;
    const uint32_t count = uint32_t(g_soundsAhead.size());
    if (!g_farCpuLimitSound || count < kSoundsFewest || !KartWorkers::SharesWalks() || FlatRead32(list) != g_soundsAhead[0].obj) return false;
    g_soundLook.next = next, g_soundLook.kart = kart, g_soundLook.character = character, g_soundLook.item = item, g_soundLook.scenery = scenery;
    g_soundLook.marks.assign(count, 0);
    // First only the links, from one source to the next. The list begins with the first of the last step, so if every link leads to the
    // next of the last step, all of them are in the list now. Until then each could be a source that is gone, of another race even.
    if (!KartWorkers::ForEachIndex(ctx, count, [](CpuContext*, uint32_t i) {
            FarCpu_AskSoundAhead(i);
            const uint32_t obj = g_soundsAhead[i].obj, then = i + 1 < g_soundsAhead.size() ? g_soundsAhead[i + 1].obj : 0;
            if (!Memory::IsObjectRam(obj) || FlatRead32(obj + g_soundLook.next) != then) g_soundLook.marks[i] = kSoundOther;
        }, 64)) return false;
    if (std::find(g_soundLook.marks.begin(), g_soundLook.marks.end(), kSoundOther) != g_soundLook.marks.end()) return false;
    return KartWorkers::ForEachIndex(ctx, count, [](CpuContext*, uint32_t i) {
        FarCpu_AskSoundAhead(i);
        const uint32_t obj = g_soundsAhead[i].obj, update = FlatRead32(FlatRead32(obj) + 0x10);
        uint8_t mark = 0;
        if (FarCpu_MutedSound(obj, update, g_soundLook.kart, g_soundLook.character))
            mark = MemoryInline::FlatRead8(obj + 0x1D) ? kSoundMuted : kSoundMuted | kSoundTell;
        else if (update == g_soundLook.item && FarCpu_UpdateItemSound(obj - 0x8C))
            mark = (FlatRead32(obj + 0xC) <= 2) == g_soundLook.scenery ? kSoundItem | kSoundListed : kSoundItem;
        g_soundLook.marks[i] = mark;
    }, 64);
}
} // namespace

void FarCpu_UpdateSoundActors(CpuContext* ctx, uint32_t list, bool scenery, std::vector<uint32_t>& sources) {
    using MemoryInline::FlatRead32;
    const CpuContext saved = *ctx;
    const uint32_t next = Memory::Read16(list + 0xA) + 4;
    const uint32_t kart = MKW_GADDR(8070CA74), character = MKW_GADDR(80866D2C), item = MKW_GADDR(8070711C);
    const auto sound = [&](uint32_t obj, uint32_t update) {
        if ((FlatRead32(obj + 0xC) <= 2) == scenery) sources.push_back(obj);
        if (update == item && FarCpu_UpdateItemSound(obj - 0x8C)) return;
        ctx->gpr[3] = obj;
        InvokeIndirectCpu(update, ctx);
    };
    size_t place = 0;
    uint32_t obj = FlatRead32(list);
    std::vector<uint32_t> moved;  // items the threads have done, if the list changes on the way: a second time, they would seem to stand
    if (FarCpu_LookAtSounds(ctx, list, next, kart, character, item, scenery)) {
        // {head, tail, u16 count, u16 link offset}: a source that came or went during an update is found by the walk below.
        const std::array<uint32_t, 3> before{FlatRead32(list), FlatRead32(list + 4), FlatRead32(list + 8)};
        obj = 0;
        while (place < g_soundLook.marks.size()) {
            const uint8_t mark = g_soundLook.marks[place];
            const uint32_t at = g_soundsAhead[place++].obj;
            if (mark & kSoundTell) MemoryInline::FlatWrite8(at + 0x1D, 1);
            if (mark & kSoundListed) sources.push_back(at);
            if (mark & (kSoundMuted | kSoundItem)) continue;
            sound(at, FlatRead32(FlatRead32(at) + 0x10));
            if (before != std::array<uint32_t, 3>{FlatRead32(list), FlatRead32(list + 4), FlatRead32(list + 8)}) {
                obj = FlatRead32(at + next);
                for (size_t i = place; i < g_soundLook.marks.size(); ++i) if (g_soundLook.marks[i] & kSoundItem) moved.push_back(g_soundsAhead[i].obj);
                std::sort(moved.begin(), moved.end());
                break;
            }
        }
    }
    for (; obj; obj = FlatRead32(obj + next), ++place) {
        FarCpu_AskSoundAhead(place);
        const uint32_t update = FlatRead32(FlatRead32(obj) + 0x10);
        if (place >= g_soundsAhead.size()) g_soundsAhead.resize(place + 1);
        if (g_soundsAhead[place].obj != obj) {
            SoundPlace now{obj, obj, obj, obj, obj, 0};
            if (update == kart) {
                now.own = obj - 0x94 + FarCpu_ActorLink;
                now.first = FlatRead32(now.own);
                now.second = FarCpu_InRam(now.first) ? FlatRead32(now.first) : obj;
                if (FarCpu_InRam(now.second)) now.third = now.number = FlatRead32(now.second) + 0x10;
            } else if (update == character) {
                now.own = now.number = obj - 0x94 + 0x6EC;
            } else if (update == item) {
                now.own = obj - 0x8C + 0x64;
                now.first = FlatRead32(obj - 0x8C + 0x90) + 0x44;
                now.second = obj - 0x8C;
            }
            g_soundsAhead[place] = now;
        }
        if (g_farCpuLimitSound && FarCpu_MutedSound(obj, update, kart, character)) {
            // linkedraceactor::toggle(true) also blocks sounds started outside update.
            if (!MemoryInline::FlatRead8(obj + 0x1D)) MemoryInline::FlatWrite8(obj + 0x1D, 1);
            continue;
        }
        if (update == item && std::binary_search(moved.begin(), moved.end(), obj)) {
            if ((FlatRead32(obj + 0xC) <= 2) == scenery) sources.push_back(obj);
            continue;
        }
        sound(obj, update);
    }
    g_soundsAhead.resize(place);
    *ctx = saved;
}

extern "C" void FarCpu_CharacterActorUpdate_80864000(CpuContext* ctx) {
    if (g_farCpuLimitSound && LocalVs::LargeField() && FarCpu_MutedCharacter(ctx->gpr[3])) return;
    SoundAhead::DriverActorUpdate(ctx, MKW_GUEST_NEXT(80864000));
}
REGISTER_NATIVE_WRAPPER_AS(0x80864000, FarCpu_CharacterActorUpdate_80864000, "FarCpu_CharacterActorUpdate_80864000");

extern "C" void FarCpu_KartActorUpdate_807076d0(CpuContext* ctx) {
    const uint32_t link = Memory::Read32(ctx->gpr[3] + FarCpu_ActorLink);
    if (Knockout::GoneKart(link) || (g_farCpuLimitSound && FarCpu_MutedLink(link))) return;
    TvSound::BeforeKart(ctx);
    SoundAhead::KartActorUpdate(ctx, MKW_GUEST_NEXT(807076D0));
}
REGISTER_NATIVE_WRAPPER_AS(0x807076D0, FarCpu_KartActorUpdate_807076d0, "FarCpu_KartActorUpdate_807076d0");
