// mkw100: ScnMgr::UpdateScnRoot's walks over all models, with fewer trips through memory.
//
// Every step the game goes through a scene's list of ModelDirectors once per screen to note in each model's ClipInfo whether it is
// too far away, then again to switch off models hidden on every screen, then once more for the screen drawn. With 1024 racers most of
// that is waiting for memory: it is a linked list, so the next model's address is only known once this one is there.
//
// Here the walks remember the order from the step before and ask for the models ahead early (ModelList_Fetch): 9.7% to 6.0% of the
// game thread's time at 1024 racers on an M5 Pro, all of UpdateScnRoot. The first walk does all screens of a model at once, and the
// other two ask the game's functions only about the models that need something, which alone gave 0.4 points. Every note, call and its
// order are the game's. Two models can share a ClipInfo: for each screen the later one still wins.
//
// If a mod changes one of these functions, the game's walks run. From LocalVs::kLargeField racers on scene_groups.cpp has its own way
// through the lists; it has the wrapper and calls this for all other scenes.
//
// Tests: MKW100_TEST_OLD_LOOPS=1 keeps the game's walks; MKW100_TEST_VERIFY_LOOPS=1 lets the game do each one again and compares.

#include "abi_bridge.h"
#include "guest_flat_memory.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "model_lists.h"
#include "runtime_log.h"

#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {

// ModelDirector
constexpr uint32_t kModelListFlags = 0x4;
constexpr uint32_t kModelListState = 0x8;      // u16: per screen hidden, 0x4000 hidden on the screen drawn, 0x8000 on all
constexpr uint32_t kModelListTransform = 0x10;
constexpr uint32_t kModelListScreens = 0x44;   // the model's own per-screen data: +0xC float each, distance squared; +0x20 u8 each, hidden
constexpr uint32_t kModelListClip = 0x48;      // ClipInfo: +0x0 float, farthest distance squared; +0x4 u16, too far on each screen
constexpr uint32_t kModelListClipped = 0x320;  // flags: any of these: asks its ClipInfo
constexpr uint32_t kModelListSwitched = 0x04200000;  // flags: both: may be switched off

struct ModelList {
    uint32_t list, link;
    explicit ModelList(uint32_t at) : list(at), link(Memory::Read16(at + 0xA)) {}  // nw4r::ut::List: +0x0 first, +0xA u16 where the links are
    uint32_t First() const { return Memory::Read32(list); }
    uint32_t After(uint32_t model) const { return Memory::Read32(model + link + 4); }
};

// The list as the last first walk found it. The next model's address is only known once this one is there, so the walks tell the
// processor early what comes next. Only ever a hint: a wrong one costs time.
struct ModelListAhead { uint32_t model, own, clip; const uint8_t *atModel, *atLink, *atOwn, *atClip; };
std::vector<ModelListAhead> g_modelListAhead;
constexpr size_t kModelListAhead = 12;

void ModelList_Fetch(size_t place) {
    if (place + kModelListAhead >= g_modelListAhead.size()) return;
    const ModelListAhead& a = g_modelListAhead[place + kModelListAhead];
    __builtin_prefetch(a.atModel);
    __builtin_prefetch(a.atModel + 0x40);
    __builtin_prefetch(a.atLink);
    __builtin_prefetch(a.atOwn);
    __builtin_prefetch(a.atClip);
}

void ModelList_Remember(size_t place, uint32_t model, uint32_t link) {
    if (place >= g_modelListAhead.size()) g_modelListAhead.resize(place + 1);
    ModelListAhead& a = g_modelListAhead[place];
    const uint32_t own = Memory::Read32(model + kModelListScreens), clip = Memory::Read32(model + kModelListClip);
    if (a.model == model && a.own == own && a.clip == clip) return;
    a = {model, own, clip, GuestFlat::HostPointer(model), GuestFlat::HostPointer(model + link), GuestFlat::HostPointer(own + 0xC),
         GuestFlat::HostPointer(clip)};
}

bool ModelList_Asked(uint32_t model) {
    return Memory::Read32(model + kModelListTransform) != 0 && Memory::Read32(model + kModelListScreens) != 0;
}

void ModelList_Call(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4 = 0) {
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    InvokeIndirectCpu(function, ctx);
}

// 0x8055D2F4 for one model and all screens, as draw_distance.cpp has it: low poly models hidden, all others shown at any distance.
void ModelList_NoteFar(uint32_t model, uint32_t screens) {
    const uint32_t flags = Memory::Read32(model + kModelListFlags);
    if ((flags & kModelListClipped) == 0 || screens == 0) return;
    const uint32_t clip = Memory::Read32(model + kModelListClip);
    const uint32_t before = Memory::Read16(clip + 4), all = (1u << screens) - 1;
    const uint32_t bits = (flags & 0x200) != 0 ? before | all : before & ~all;
    if (bits != before) Memory::Write16(clip + 4, uint16_t(bits));
}

// Whether 0x8055D448 does anything for this model.
bool ModelList_SwitchesAll(uint32_t model) {
    const uint32_t flags = Memory::Read32(model + kModelListFlags);
    if ((flags & kModelListSwitched) != kModelListSwitched) return false;
    bool hidden = (~Memory::Read32(Memory::Read32(model + kModelListScreens) + 0x20) & 0x01010101u) == 0;
    if (!hidden && (flags & kModelListClipped) != 0) hidden = (~Memory::Read16(Memory::Read32(model + kModelListClip) + 4) & 0xFu) == 0;
    return hidden != ((Memory::Read16(model + kModelListState) & 0x8000) != 0);
}

// 0x8055D554 for a model that is not switched for this screen: true if it was one.
bool ModelList_NoteScreen(uint32_t model) {
    const uint32_t flags = Memory::Read32(model + kModelListFlags), state = Memory::Read16(model + kModelListState);
    if ((flags & kModelListSwitched) == kModelListSwitched && (state & 0x8000) == 0) return false;
    if ((state & 0x4000) == 0) Memory::Write16(model + kModelListState, uint16_t(state | 0x4000));
    return true;
}

// How many screens the first walk is for. guest_versions.inc has no other region's address for it, so it comes from the walk's own
// two instructions: lis r29, high; lwz r0, low(r29). 0: they are not there.
uint32_t ModelList_ScreensAddress() {
    const uint32_t lis = Memory::Read32(MKW_GADDR(80562904)), lwz = Memory::Read32(MKW_GADDR(80562954));
    if (lis >> 16 != 0x3FA0 || lwz >> 16 != 0x801D) return 0;
    return (lis << 16) + uint32_t(int32_t(int16_t(lwz)));
}

bool ModelList_Changed(uint32_t function) {
    return GuestFunctions::NextTranslation(function) != GuestFunctions::BaseTranslation(function);
}

struct ModelListNote { uint32_t clip; uint16_t bits; };
void ModelList_Verify(CpuContext* ctx, const ModelList& models, uint32_t screens, const std::vector<ModelListNote>& before) {
    static uint64_t walks = 0, wrong = 0;
    std::vector<uint16_t> ours;
    ours.reserve(before.size());
    for (const ModelListNote& n : before) ours.push_back(Memory::Read16(n.clip + 4));
    for (const ModelListNote& n : before) Memory::Write16(n.clip + 4, n.bits);
    for (uint32_t i = 0; i < screens; ++i) {
        for (uint32_t m = models.First(); m != 0; m = models.After(m)) if (ModelList_Asked(m)) ModelList_Call(ctx, MKW_GADDR(8055D2F4), m, i);
    }
    uint64_t now = 0;
    for (size_t i = 0; i < before.size(); ++i) now += Memory::Read16(before[i].clip + 4) != ours[i];
    wrong += now;
    if (++walks == 1 || now != 0 || walks % 500 == 0) {
        RT_LOGF("model-lists", "%llu walks checked (%u screens, %zu clipped models in this one), %llu notes wrong\n",
                (unsigned long long)walks, screens, before.size(), (unsigned long long)wrong);
    }
}

// The game's function for a model we would have left alone: it must not change the model's state.
void ModelList_VerifyLeft(CpuContext* ctx, uint32_t function, uint32_t model, uint32_t screen) {
    static uint64_t asked = 0, wrong = 0;
    const uint32_t state = Memory::Read16(model + kModelListState);
    ModelList_Call(ctx, function, model, screen);
    const bool same = Memory::Read16(model + kModelListState) == state;
    wrong += !same;
    if (++asked == 1 || !same || asked % 1000000 == 0) {
        RT_LOGF("model-lists", "%llu models left alone checked, %llu wrong\n", (unsigned long long)asked, (unsigned long long)wrong);
    }
}

}  // namespace

// ScnMgr::UpdateScnRoot(this), from scene_groups.cpp
void ModelLists_UpdateScnRoot(CpuContext* ctx, void (*next)(CpuContext*)) {
    static const bool old = std::getenv("MKW100_TEST_OLD_LOOPS") != nullptr;
    static const bool verify = std::getenv("MKW100_TEST_VERIFY_LOOPS") != nullptr;
    const uint32_t mgr = ctx->gpr[3];
    static const bool changed = ModelList_Changed(MKW_GADDR(80562888)) || ModelList_Changed(MKW_GADDR(8055D2F4)) ||
                                ModelList_Changed(MKW_GADDR(8055D448)) || ModelList_Changed(MKW_GADDR(8055D554));
    static const uint32_t screensAt = ModelList_ScreensAddress();
    const uint32_t screens = screensAt != 0 ? Memory::Read32(screensAt) : ~0u;
    if (old || changed || screens > 16) { next(ctx); return; }

    const uint32_t system = MKW_GADDR(802A4080), director = MKW_GADDR(809C1868);
    // 30 FPS rendering, the step that is not drawn (RKSystem +0x68, +0x69)
    const auto undrawn = [&] { return Memory::Read8(system + 0x69) != 0 && Memory::Read8(system + 0x68) != 0; };
    const bool all = (Memory::Read16(mgr + 0x40) & 2) != 0 || !undrawn();
    const auto root = [&](uint32_t function) { ModelList_Call(ctx, function, Memory::Read32(mgr + 0x30)); };
    const ModelList models(mgr + 0x58);
    if (verify) {
        static const bool told = (RT_LOGF("model-lists", "%u screens, at 0x%08X\n", screens, screensAt), true);
        (void)told;
    }

    if (!undrawn()) {
        std::vector<ModelListNote> before;
        if (verify) {
            for (uint32_t m = models.First(); m != 0; m = models.After(m)) {
                if (!ModelList_Asked(m) || (Memory::Read32(m + kModelListFlags) & kModelListClipped) == 0) continue;
                const uint32_t clip = Memory::Read32(m + kModelListClip);
                before.push_back({clip, Memory::Read16(clip + 4)});
            }
        }
        size_t place = 0;
        for (uint32_t m = models.First(); m != 0; m = models.After(m), ++place) {
            ModelList_Fetch(place);
            ModelList_Remember(place, m, models.link);
            if (ModelList_Asked(m)) ModelList_NoteFar(m, screens);
        }
        g_modelListAhead.resize(place);
        if (verify) ModelList_Verify(ctx, models, screens, before);
    }
    if (all) {
        size_t place = 0;
        for (uint32_t m = models.First(); m != 0; m = models.After(m), ++place) {
            ModelList_Fetch(place);
            if (!ModelList_Asked(m)) continue;
            if (ModelList_SwitchesAll(m)) ModelList_Call(ctx, MKW_GADDR(8055D448), m);
            else if (verify) ModelList_VerifyLeft(ctx, MKW_GADDR(8055D448), m, 0);
        }
    }

    // From here on as in the game, but for the walk in the middle.
    const auto stopped = [&] { return (Memory::Read32(director + 0xC) & 1) != 0; };
    if (!stopped()) root(MKW_GADDR(8023C89C));  // UpdateFrame
    if (all) {
        root(MKW_GADDR(8023C920));  // CalcWorld
        if (!stopped()) {
            root(MKW_GADDR(8023C8F0));
            root(MKW_GADDR(8023C908));
        }
    }
    if ((Memory::Read16(mgr + 0x40) & 6) != 0 || !all) { root(MKW_GADDR(8023CA88)); return; }

    if (int32_t(Memory::Read32(director + 0x4)) <= 0) {
        ModelList_Call(ctx, Memory::Read32(Memory::Read32(director) + 0x18), director);
    }
    const uint32_t screen = Memory::Read32(Memory::Read32(director + 0x8));  // the one drawn; +0x68: its number
    ModelList_Call(ctx, Memory::Read32(Memory::Read32(mgr) + 0x3C), mgr, screen);
    size_t place = 0;
    for (uint32_t m = models.First(); m != 0; m = models.After(m), ++place) {
        ModelList_Fetch(place);
        if (!ModelList_Asked(m)) continue;
        if (!ModelList_NoteScreen(m)) ModelList_Call(ctx, MKW_GADDR(8055D554), m, Memory::Read32(screen + 0x68));
        else if (verify) ModelList_VerifyLeft(ctx, MKW_GADDR(8055D554), m, Memory::Read32(screen + 0x68));
    }
    const ModelList others(mgr + 0x64);
    for (uint32_t m = others.First(); m != 0; m = others.After(m)) {
        ModelList_Call(ctx, MKW_GADDR(8055CC0C), m, Memory::Read32(screen + 0x68));
    }
    root(MKW_GADDR(8023CE28));
    if (Memory::Read8(mgr + 0x88) != 0) {
        const uint32_t to = Memory::Read32(mgr + 0x24);
        const uint32_t entry = Memory::Read32(Memory::Read32(mgr + 0x80)) + 4 * Memory::Read32(mgr + 0x7C);
        ModelList_Call(ctx, Memory::Read32(Memory::Read32(to) + 0x3C), to, Memory::Read32(entry + 4));
    }
    root(MKW_GADDR(8023CA88));
    root(MKW_GADDR(8023CAA0));
}
