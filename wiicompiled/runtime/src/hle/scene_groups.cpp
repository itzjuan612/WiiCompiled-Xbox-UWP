// mkw100: scene group capacity for races of more than 12 players.
//
// ScnMgr::CreateScnGroup (0x80562444) builds each of the race scene's model groups with
// nw4r::g3d::ScnGroup::Construct (0x8006E390: allocator, u32* size, max children) and a fixed 768
// children. ScnGroup::Insert (0x8006EB60) returns false once a group holds that many, and the model
// is then never drawn. In a 100-CPU race (course 0x08) both of the race's groups reached 768 and
// at least 400 inserts failed, from ScnMgr::InsertModelDirectorInScn and 0x80563A14: racers were
// invisible. At 12 players none failed.
//
// For more than 12 players the capacity is scaled by players / 12, twice over (12,800 at 100,
// 4 bytes each). Players / 12 alone still filled up: with items out, a 160-racer Retro Rewind
// session turned away 13,000 models and a 255-racer one 3,000, and a bomb went off with no blast.
// Up to 12 players the group is built unchanged.

#include "abi_bridge.h"
#include <aurora/gfx.h>
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "guest_abi/player_slots.h"
#include "kart_batch.h"
#include "hle_stubs.h"
#include "kart_view.h"
#include "kart_workers.h"
#include "far_cpu.h"
#include "local_vs.h"
#include "memory.h"
#include "model_lists.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kScnStockPlayers = 12;
constexpr uint32_t kScnStockChildren = 768;      // the constant in 0x80562444
constexpr uint32_t kScnRacedata = 0x809BD728;    // Racedata*, u8 player count at +0x24

bool gInCreateScnGroup = false;  // game thread only
std::vector<uint32_t> gSceneGroups;  // the scene's ScnGroups, for ScnGroups_Check
MKW_SAVE_STATE(gSceneGroups);

uint32_t ScnPlayerCount() {
    const uint32_t racedata = Memory::Read32(kScnRacedata);
    return racedata == 0 ? 0 : WideBytes::Read(racedata + 0x24);
}

// ScnMgrMii (vtable 0x808B6920) is the scene MiiRenderMgr draws its Mii models in: in a race one
// ModelDirector and one MiiHeadsModel whose Mii is switched (MiiRenderMgr::InitRaceModels), so its
// size does not depend on the racer count. It is built in MiiRenderMgr's own heap, which the race
// heap fallback (race_heap.cpp) does not cover: scaled for 512 racers its root asked that heap for
// 404,964 bytes, got none, and the race crashed at its first Mii model (r1k-512y). It keeps the
// stock sizes; every other scene manager (race, menu) is scaled as before.
constexpr uint32_t kScnMgrMiiVtable = 0x808B6920;

bool ScaledScnMgr(uint32_t scnMgr) {
    return scnMgr != 0 && Memory::Read32(scnMgr) != kScnMgrMiiVtable;
}

} // namespace

extern "C" void ScnMgr_CreateScnGroup_80562444(CpuContext* ctx) {
    gInCreateScnGroup = ScaledScnMgr(ctx->gpr[3]);
    MKW_GUEST_NEXT(80562444)(ctx);
    gInCreateScnGroup = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x80562444, ScnMgr_CreateScnGroup_80562444, "ScnMgr_CreateScnGroup_80562444");

extern "C" void ScnGroup_Construct_8006e390(CpuContext* ctx) {
    const uint32_t players = ScnPlayerCount();
    if (gInCreateScnGroup && ctx->gpr[5] == kScnStockChildren && players > kScnStockPlayers) {
        ctx->gpr[5] = 2 * kScnStockChildren * players / kScnStockPlayers;
    }
    MKW_GUEST_NEXT(8006E390)(ctx);
    if (gInCreateScnGroup && ctx->gpr[3] != 0) gSceneGroups.push_back(ctx->gpr[3]);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006E390, ScnGroup_Construct_8006e390, "ScnGroup_Construct_8006e390");

// ScnMgr::InitImpl (0x80562180) builds the scene's root with nw4r::g3d::ScnRoot::Construct
// (0x8006F1A0: allocator, u32* size, max children, max gathered scene objects, lights...) and a
// fixed 768 / 768. The second is the size of the per-frame draw lists (opaque and translucent)
// that ScnRoot::GatherDrawScnObj fills with every visible object; past it, objects are silently
// not drawn. With 100 racers in front of the camera their karts, drivers, wheels and shadows took
// all 768 places and the course models after them were dropped (the track vanished looking
// forward and came back looking backward). Both are scaled by players / 12 like the groups.
namespace {
bool gInScnMgrInit = false;  // game thread only
constexpr uint32_t kScnRootStockObjects = 768;  // the constants in 0x80562180
} // namespace

extern "C" void ScnMgr_InitImpl_80562180(CpuContext* ctx) {
    if (ctx->lr == 0x805B3B20u) gSceneGroups.clear();  // from ScnMgrRace::Init; a scene's other managers come after it
    gInScnMgrInit = ScaledScnMgr(ctx->gpr[3]);
    MKW_GUEST_NEXT(80562180)(ctx);
    gInScnMgrInit = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x80562180, ScnMgr_InitImpl_80562180, "ScnMgr_InitImpl_80562180");

extern "C" void ScnRoot_Construct_8006f1a0(CpuContext* ctx) {
    const uint32_t players = ScnPlayerCount();
    if (gInScnMgrInit && players > kScnStockPlayers) {
        if (ctx->gpr[5] == kScnRootStockObjects) {
            ctx->gpr[5] = kScnRootStockObjects * players / kScnStockPlayers;
        }
        if (ctx->gpr[6] == kScnRootStockObjects) {
            ctx->gpr[6] = kScnRootStockObjects * players / kScnStockPlayers;
        }
    }
    MKW_GUEST_NEXT(8006F1A0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006F1A0, ScnRoot_Construct_8006f1a0, "ScnRoot_Construct_8006f1a0");

// A model a full group turned away is never drawn (an item on the ground can then be invisible
// yet still collide); counted in the log so a full group shows up.
// ScnGroup::Insert(group, index, obj) fails when index > the group's count (+0xE4), the count reached
// its size (+0xE0), obj is null or obj is in a group already (its parent, +4). The last is the stock
// menus' own doing and harmless: RendererMenu::DrawModels inserts its scene's group 0 again each frame
// (ScnMgr::InsertGroup 0x80564140, from 0x8059F4A8) while it is still in (it stays drawn). It used to
// fill the log as "group full" (test others-ww-d), so only the other failures are counted.
extern "C" void ScnGroup_Insert_8006eb60(CpuContext* ctx) {
    const uint32_t group = ctx->gpr[3], index = ctx->gpr[4], obj = ctx->gpr[5], caller = ctx->lr;
    const uint32_t size = Memory::Read32(group + 0xE0), count = Memory::Read32(group + 0xE4);
    const bool inAGroup = obj != 0 && Memory::Read32(obj + 4) != 0;
    MKW_GUEST_NEXT(8006EB60)(ctx);
    if (ctx->gpr[3] != 0 || inAGroup) return;
    static uint32_t failed = 0;
    if (failed < 12) {
        const char* why = obj == 0 ? "no model" : count >= size ? "group full" : "index past the group's count";
        RT_LOGF("scene", "a model could not join scene group %08X (%s: index %u, %u of %u, model %08X, from %08X)\n",
                group, why, index, count, size, obj, caller);
    }
    if ((failed++ % 1000) == 0) {
        RT_LOGF("scene", "a model could not join its scene group (it is not drawn); %u so far\n", failed);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8006EB60, ScnGroup_Insert_8006eb60, "ScnGroup_Insert_8006eb60");

// ScnGroup::Remove(group, index) (0x8006ECF0) moves every model behind the one taken out up by one place.
// Loading a race hides each racer's unused models, one by one near the front of a group with several per
// racer: half a minute at 10240 racers (23.12.2026). The same with one move of the whole rest.
extern "C" void ScnGroup_Remove_8006ecf0(CpuContext* ctx) {
    const uint32_t group = ctx->gpr[3], index = ctx->gpr[4];
    if (index >= Memory::Read32(group + 0xE4) || !WideBytes::Enabled()) {
        MKW_GUEST_NEXT(8006ECF0)(ctx);
        return;
    }
    const uint32_t model = Memory::Read32(Memory::Read32(group + 0xDC) + 4 * index);
    ctx->gpr[3] = model;  // its G3dProc: it leaves `group`
    ctx->gpr[4] = 0x10003;
    ctx->gpr[5] = 0;
    ctx->gpr[6] = group;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(model) + 0xC), ctx);
    const uint32_t left = Memory::Read32(group + 0xE4) - 1;
    if (left > index) {
        const uint32_t place = Memory::Read32(group + 0xDC) + 4 * index, bytes = 4 * (left - index);
        uint8_t* models = Memory::GetPointer(place, bytes + 4);
        std::memmove(models, models + 4, bytes);
    }
    Memory::Write32(group + 0xE4, left);
    ctx->gpr[3] = model;
}
REGISTER_NATIVE_WRAPPER_AS(0x8006ECF0, ScnGroup_Remove_8006ecf0, "ScnGroup_Remove_8006ecf0");

// ModelDirector::ToggleVisible(this, on) takes a model out of its two scene groups (one per screen buffer, drawn in turn) or puts
// it back at the end. All karts share those lists. With karts on several threads (kart_loops.cpp) two at once left models in twice
// and others not at all: after a knockout hid 1000 of 10000 karts, others lost their kart or driver every second frame
// (25.12.2026). So a kart about to change the lists waits for the karts before it; the lists then are in the game's own order too.
extern "C" void ScnGroups_ToggleVisible_8055c9f0(CpuContext* ctx) {
    if (KartWorkers::CurrentThread() >= 0) {
        const uint32_t flags = Memory::Read32(ctx->gpr[3] + 4), on = ctx->gpr[4];
        const bool visible = (flags & 0x00200000) != 0, isOut = (flags & 0x01000000) != 0;
        if (on != uint32_t(visible) && (on != 0) == isOut) KartWorkers::WaitForEarlier();
    }
    MKW_GUEST_NEXT(8055C9F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8055C9F0, ScnGroups_ToggleVisible_8055c9f0, "ScnGroups_ToggleVisible_8055c9f0");

namespace {

bool FastRaceScene(uint32_t mgr) {
    static const bool enabled = [] {
        const char* value = std::getenv("MKW100_TEST_FAST_SCENE");
        return !value || std::strcmp(value, "0") != 0;
    }();
    return enabled && Memory::Read32(mgr) == 0x808B70B0 && LocalVs::LargeField();
}

template <typename F>
void ForEachDirector(uint32_t list, F visit) {
    const uint32_t next = Memory::Read16(list + 0xA) + 4;
    // prefetch from the previous order, but always follow the current links
    static thread_local std::vector<uint32_t> previous;
    size_t i = 0;
    for (uint32_t model = Memory::Read32(list); model; model = MemoryInline::FlatRead32(model + next)) {
#if defined(__clang__) || defined(__GNUC__)
        if (i + 24 < previous.size()) {
            const uint32_t ahead = previous[i + 24];
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + ahead);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + ahead + next);
        }
#endif
        if (i < previous.size()) previous[i] = model;
        else previous.push_back(model);
        ++i;
        visit(model);
    }
    previous.resize(i);
}

// match draw_distance.cpp: only the alternate low-poly copy is hidden
void UpdateDirectorDistance(uint32_t model, uint32_t flags) {
    const uint32_t lod = MemoryInline::FlatRead32(model + 0x48);
    const bool hidden = (flags & 0x200) != 0;
    const uint16_t mask = MemoryInline::FlatRead16(lod + 4);
    if ((mask & 1) != hidden) Memory::Write16(lod + 4, mask ^ 1);
}

// 0x8055d554 reapplies gather, opaque and translucent options to both buffers
bool CameraZeroUnchanged(uint32_t model) {
    const uint32_t flags = MemoryInline::FlatRead32(model + 4);
    const uint16_t state = MemoryInline::FlatRead16(model + 8);
    if ((flags & 0x04200000) != 0x04200000 || (state & 0x8000)) return false;
    const bool hidden = (Memory::Read8(MemoryInline::FlatRead32(model + 0x44) + 0x20) & 1) ||
        ((flags & 0x320) && (MemoryInline::FlatRead16(MemoryInline::FlatRead32(model + 0x48) + 4) & 1));
    if ((state & 0x4001) != (hidden ? 0x4001 : 0)) return false;
    for (uint32_t slot = 0x14; slot <= 0x18; slot += 4) {
        const uint32_t object = MemoryInline::FlatRead32(MemoryInline::FlatRead32(model + slot));
        if ((MemoryInline::FlatRead32(object + 0xCC) & 0x70) != (hidden ? 0x70 : 0)) return false;
    }
    return true;
}

struct ScnCallFrame {
    CpuContext* ctx;
    uint32_t sp, lr;
    bool previousTasks = gFastRaceSceneTasks;

    ScnCallFrame(CpuContext* cpu, uint32_t bytes) : ctx(cpu), sp(cpu->gpr[1]), lr(cpu->lr) {
        Memory::Write32(sp + 4, lr);
        Memory::Write32(sp - bytes, sp);
        ctx->gpr[1] = sp - bytes;
    }

    ~ScnCallFrame() {
        gFastRaceSceneTasks = previousTasks;
        ctx->gpr[1] = sp;
        ctx->lr = lr;
    }

    void Call(uint32_t target, uint32_t ret, uint32_t self, uint32_t arg = 0) {
        ctx->lr = ret;
        ctx->gpr[3] = self;
        ctx->gpr[4] = arg;
        InvokeIndirectCpu(target, ctx);
    }
};

// leave clipping to the gpu for the race models. restore the game flags before
// effects, audio and the next tick read camera visibility.
struct RacerVisibility {
    std::vector<std::pair<uint32_t, uint8_t>> saved;

    RacerVisibility() {
        static const bool stock = std::getenv("MKW100_TEST_FRUSTUM") != nullptr;
        const uint32_t manager = Memory::Read32(0x809C18F8);
        if (stock || !Memory::IsObjectRam(manager)) return;
        const uint32_t players = Memory::Read32(manager + 0x20), count = WideBytes::Read(manager + 0x24);
        if (!Memory::IsObjectRam(players) || count > PlayerSlots::kMaxPlayers) return;
        saved.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t player = Memory::Read32(players + i * 4);
            if (!Memory::IsObjectRam(player)) continue;
            const uint32_t clip = Memory::Read32(player + 0x6C);
            if (!Memory::IsObjectRam(clip)) continue;
            const uint8_t flags = Memory::Read8(clip + 0x20);
            if ((flags & 0xA1) != 1) continue;
            saved.emplace_back(clip + 0x20, flags);
            Memory::Write8(clip + 0x20, flags & ~1u);
        }
    }

    ~RacerVisibility() {
        for (const auto& [address, flags] : saved) Memory::Write8(address, flags);
    }
};

// moving an already attached animation between the two copies only changes
// its parent and the matching slot. let the game resolve new bindings.
bool SwitchAnimations(ScnCallFrame& frame, uint32_t model, uint32_t idx) {
    using namespace MemoryInline;
    static const bool stock = std::getenv("MKW100_TEST_KEEP_SWITCH") != nullptr;
    if (stock) return false;
    const uint32_t manager = FlatRead32(model + 0x28);
    const uint32_t copy = FlatRead32(model + 0x14 + 4 * idx);
    const uint32_t previous = FlatRead32(model + 0x14 + 4 * (idx ^ 1));
    if (!copy || !previous || FlatRead32(copy + 4) > 1 || FlatRead32(previous + 4) > 1) return false;
    const uint32_t target = FlatRead32(copy), source = FlatRead32(previous);
    if (!source || !target || source == target || FlatRead32(manager + 0x20) != source) return false;
    const uint32_t active = FlatRead32(manager + 0x24), blends = FlatRead16(manager + 0x38);
    const uint32_t detach = FlatRead32(FlatRead32(manager) + 0xC);
    if (detach != 0x805573AC && detach != 0x80557EF4) return false;
    if (detach == 0x80557EF4 && !(blends & 1) && FlatRead32(active)) {
        const uint32_t extra = FlatRead32(manager + 0x3C);
        for (uint32_t i = 0; i < FlatRead8(manager + 0x40); ++i)
            if (FlatRead32(extra + 4 * i)) return false;
    }
    uint32_t slots[5] = {};
    for (uint32_t i = 0; i < 5; ++i) {
        uint32_t node = FlatRead32(active + 4 * i);
        if (!node) continue;
        if (blends & (1u << i)) node = FlatRead32(FlatRead32(manager + 0x2C) + 4 * i);
        const uint32_t anim = FlatRead32(node + 0xC);
        if (!anim || FlatRead32(anim + 4) != source || !(FlatRead32(anim + 0xC) & 4)) return false;
        uint32_t slot = 0;
        while (slot < 5 && FlatRead32(source + 0x124 + 4 * slot) != anim) ++slot;
        if (slot == 5 || slots[slot] || FlatRead32(target + 0x124 + 4 * slot)) return false;
        slots[slot] = anim;
    }
    FlatWrite32(model + 0x10, copy);
    FlatWrite32(manager + 0x20, target);
    for (uint32_t i = 0; i < 5; ++i) {
        if (!slots[i]) continue;
        FlatWrite32(source + 0x124 + 4 * i, 0);
        FlatWrite32(target + 0x124 + 4 * i, slots[i]);
        FlatWrite32(slots[i] + 4, target);
    }
    // only blends, pending transitions and sound actors require anm mgr::calc
    if (FlatRead32(manager + 0x10) ||
        (FlatRead32(active) && (FlatRead32(manager + 0x30) || int32_t(FlatRead32(manager + 0x34)) >= 0))) {
        for (uint32_t tick = 0; tick < FlatRead8(0x808B4C00); ++tick)
            frame.Call(0x805578D8, 0x8055D2C4, manager);
    }
    return true;
}

// A shadow list as the last picture found it. The next model's address is only known once this one is there, so DrawShadows tells
// the processor early what comes next: only a hint, a wrong one costs time. Each of the two lists has its own: with one for both,
// each list found the other's order in it.
struct ShadowAhead { uint32_t model, clip; };
std::array<std::vector<ShadowAhead>, 2> g_shadowsAhead;
constexpr size_t kShadowsAhead = 24;

// limit: squared distance beyond which a racer has no shadow, 0 none ([video] far_shadows_distance).
void DrawShadows(CpuContext* ctx, uint32_t listOffset, uint32_t base, float limit) {
    using namespace MemoryInline;
    ScnCallFrame frame(ctx, 0x20);
    const uint32_t mgr = ctx->gpr[3];
    const uint32_t camera = FlatRead32(FlatRead32(0x809C1848) + 0x10);
    const uint32_t screen = FlatRead32(camera + 0x68);
    const uint32_t list = mgr + listOffset, next = Memory::Read16(list + 0xA) + 4;
    std::vector<ShadowAhead>& order = g_shadowsAhead[listOffset == 0x14 ? 0 : 1];
    size_t place = 0;
    for (uint32_t model = Memory::Read32(list); model; model = FlatRead32(model + next), ++place) {
#if defined(__clang__) || defined(__GNUC__)
        if (place + kShadowsAhead < order.size()) {
            const ShadowAhead& ahead = order[place + kShadowsAhead];
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + ahead.model);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + ahead.model + 0x44);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + ahead.model + next);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + ahead.clip + 0xC);
        }
#endif
        const uint32_t clip = FlatRead32(model + 0x44);
        if (place < order.size()) order[place] = {model, clip};
        else order.push_back({model, clip});
        const uint32_t flags = FlatRead32(model + 4);
        if ((flags & 0x04200000) != 0x04200000 || (FlatRead16(model + 8) & (1u << screen))) continue;
        // only the shadow pass uses a distance limit
        if (clip && ((Memory::Read8(clip + 0x20 + screen) & 1) || (limit > 0.0f && Memory::ReadFloat32(clip + 0xC + 4 * screen) > limit))) continue;
        if (flags & 8) {
            frame.Call(0x8055CD10, base + 0x48, model, screen);
            if (!ctx->gpr[3]) continue;
        }
        frame.Call(0x8055F2AC, base + 0xA4, model, FlatRead32(mgr + 0x44));
    }
    order.resize(place);
}

} // namespace

extern "C" void RaceHeap_ScnMdlG3dProc_80074770(CpuContext*);
extern "C" void LightPool_SimpleG3dProc_800714b0(CpuContext*);

extern "C" void ScnGroup_DefG3dProc_8006e6f0(CpuContext* ctx) {
    using namespace MemoryInline;
    const uint32_t group = ctx->gpr[3], task = ctx->gpr[4];
    if (!gFastRaceSceneTasks || (task - 1 >= 5 && task != 8) || FlatRead32(group + 0xD4) ||
        FlatRead32(group + 0xE4) < 16) {
        MKW_GUEST_NEXT(8006E6F0)(ctx);
        return;
    }
    ScnCallFrame frame(ctx, 0x30);
    uint32_t param = ctx->gpr[5], info = ctx->gpr[6], ret = 0x8006EB28;
    const auto gather = [&](uint32_t object, uint32_t flags, uint32_t lr) {
        ctx->gpr[5] = !(flags & 0x20000000);
        ctx->gpr[6] = !(flags & 0x40000000);
        frame.Call(FlatRead32(FlatRead32(info) + 0xC), lr, info, object);
    };
    uint32_t frustum = 0;
    if (task == 1) {
        const uint32_t arg = ctx->gpr[1] + 8;
        FlatWrite32(arg, param);
        ctx->gpr[5] = arg;
        frame.Call(FlatRead32(FlatRead32(group) + 0x30), 0x8006E7F8, group, info);
        param = FlatRead32(arg);
        info = group + 0x3C;
        ret = 0x8006E870;
    } else if (task == 2) {
        ret = 0x8006E944;
    } else if (task == 4) {
        ctx->gpr[5] = group + 0x6C;
        frame.Call(0x80199D64, 0x8006E9F8, info, group + 0x3C);
        ret = 0x8006EA6C;
    } else if (task == 5) {
        gather(group, FlatRead32(group + 0xCC), 0x8006E5E4);
        if (ctx->gpr[3] > 1) return;
        ret = 0x8006E61C;
        if (ctx->gpr[3] == 1) {
            // a fully contained group does not need per-child frustum tests
            ret = 0x8006E678;
            frustum = FlatRead32(ctx->gpr[13] - 0x6AA0);
            FlatWrite32(ctx->gpr[13] - 0x6AA0, 0);
        }
    }

    for (uint32_t i = 0; i < FlatRead32(group + 0xE4); ++i) {
        const uint32_t children = FlatRead32(group + 0xDC);
#if defined(__clang__) || defined(__GNUC__)
        if (i + 12 < FlatRead32(group + 0xE4)) {
            const uint32_t next = FlatRead32(children + 4 * (i + 12));
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + next);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + next + 0xCC);
            __builtin_prefetch(MKW_FLAT_GUEST_BASE + next + 0x110);
        }
#endif
        const uint32_t object = FlatRead32(children + 4 * i);
        const uint32_t proc = FlatRead32(FlatRead32(object) + 0xC);
        const bool simple = proc == 0x800714B0;
        if (simple || proc == 0x80074770) {
            const uint32_t flags = FlatRead32(object + 0xCC);
            if (flags & (1u << (task - 1))) continue;
            if (task == 1 && !(param & 1) && KartView::World(object, info, simple)) continue;
            if (task == 4 && KartView::Calculate(object, info)) continue;
            if (task == 5) {
                gather(object, flags, simple ? 0x80071594 : 0x8007482C);
                continue;
            }
            if (task == 3 && (simple || !FlatRead32(object + 0x138))) continue;
            if (task == 2 && simple && !FlatRead32(object + 0xD4) &&
                !(FlatRead32(object + 0x12C) | FlatRead32(object + 0x130) | FlatRead32(object + 0x134))) continue;
            if (task == 8 && !(FlatRead32(object + 0x124) | FlatRead32(object + 0x128) |
                FlatRead32(object + 0x12C) | FlatRead32(object + 0x130) | FlatRead32(object + 0x134)) &&
                (simple || !FlatRead32(object + 0x138))) continue;
        }
        ctx->lr = ret;
        ctx->gpr[3] = object;
        ctx->gpr[4] = task;
        ctx->gpr[5] = param;
        ctx->gpr[6] = info;
        if (simple) LightPool_SimpleG3dProc_800714b0(ctx);
        else if (proc == 0x80074770) RaceHeap_ScnMdlG3dProc_80074770(ctx);
        else InvokeIndirectCpu(proc, ctx);
    }
    if (frustum) FlatWrite32(ctx->gpr[13] - 0x6AA0, frustum);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006E6F0, ScnGroup_DefG3dProc_8006e6f0, "ScnGroup_DefG3dProc_8006e6f0");

extern "C" void ShadowModels_Draw_805b8e70(CpuContext* ctx) {
    if (const float limit = FarCpu::ShadowsLimit(); limit > 0.0f || LocalVs::LargeField()) DrawShadows(ctx, 0x14, 0x805B8E70, limit);
    else MKW_GUEST_NEXT(805B8E70)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805B8E70, ShadowModels_Draw_805b8e70, "ShadowModels_Draw_805b8e70");

extern "C" void ShadowModels_Draw2_805b8f40(CpuContext* ctx) {
    if (const float limit = FarCpu::ShadowsLimit(); limit > 0.0f || LocalVs::LargeField()) DrawShadows(ctx, 0x2C, 0x805B8F40, limit);
    else MKW_GUEST_NEXT(805B8F40)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805B8F40, ShadowModels_Draw2_805b8f40, "ShadowModels_Draw2_805b8f40");

extern "C" void ScnMgr_SwitchScnRoot_805635e4(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    if (!FastRaceScene(mgr)) {
        // A race's last step may have left its list of shared models. During a race other scenes come here too: leave it to them.
        if (!LocalVs::LargeField()) KartBatch::EndFrame();
        ModelUpdate_SwitchScnRoot(ctx, MKW_GUEST_NEXT(805635E4));
        return;
    }
    Audio_HLE_PollDeferred();
    KartBatch::EndFrame();
    ScnCallFrame frame(ctx, 0x10);
    const uint32_t idx = ~MemoryInline::FlatRead32(mgr + 0x7C) & 1;
    const uint32_t root = MemoryInline::FlatRead32(mgr + 0x28 + idx * 4);
    Memory::Write32(mgr + 0x7C, idx);
    Memory::Write32(mgr + 0x24, root);
    const uint32_t renderer = MemoryInline::FlatRead32(mgr + 0x30);
    frame.Call(MemoryInline::FlatRead32(MemoryInline::FlatRead32(renderer + 0xB4) + 0x18), 0x80563630, renderer, root);
    const bool interpolate = aurora_get_frame_interpolation_fps() != 0;
    ForEachDirector(mgr + 0x58, [&](uint32_t model) {
        // keep both buffers in step even when a hidden model's animation is paused
        if ((!interpolate && !MemoryInline::FlatRead32(model + 0x28)) || (MemoryInline::FlatRead32(model + 4) & 0x01000000) ||
            (MemoryInline::FlatRead16(model + 8) & 0x8000)) {
            MemoryInline::FlatWrite32(model + 0x10, MemoryInline::FlatRead32(model + 0x14 + idx * 4));
        } else if (interpolate || !SwitchAnimations(frame, model, idx)) {
            frame.Call(0x8055D23C, 0x80563644, model, idx);
        }
    });
}
REGISTER_NATIVE_WRAPPER_AS(0x805635E4, ScnMgr_SwitchScnRoot_805635e4, "ScnMgr_SwitchScnRoot_805635e4");

extern "C" void ScnMgr_UpdateScnRoot_80562888(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    if (!FastRaceScene(mgr) || (MemoryInline::FlatRead16(mgr + 0x40) & 6) ||
        (Memory::Read8(0x802A40E9) && Memory::Read8(0x802A40E8)) ||
        MemoryInline::FlatRead32(0x808B4BF0) != 1 || int32_t(MemoryInline::FlatRead32(0x809C186C)) <= 0) {
        if (!LocalVs::LargeField()) KartBatch::EndFrame();
        ModelLists_UpdateScnRoot(ctx, MKW_GUEST_NEXT(80562888));
        return;
    }
    Audio_HLE_PollDeferred();
    ScnCallFrame frame(ctx, 0x20);
    RacerVisibility racers;
    // collect the directors that still need the camera pass after the world update
    std::vector<uint32_t> visible;
    ForEachDirector(mgr + 0x58, [&](uint32_t model) {
        if (!MemoryInline::FlatRead32(model + 0x10)) return;
        const uint32_t clip = MemoryInline::FlatRead32(model + 0x44);
        if (!clip) return;
        const uint32_t flags = MemoryInline::FlatRead32(model + 4);
        if (flags & 0x320) UpdateDirectorDistance(model, flags);
        const bool active = (flags & 0x04200000) == 0x04200000;
        if (active) {
            const bool hidden = (MemoryInline::FlatRead32(clip + 0x20) & 0x01010101) == 0x01010101 ||
                ((flags & 0x320) && (MemoryInline::FlatRead16(MemoryInline::FlatRead32(model + 0x48) + 4) & 15) == 15);
            if (hidden != bool(MemoryInline::FlatRead16(model + 8) & 0x8000))
                frame.Call(0x8055D448, 0x80562994, model);
            if (!hidden) {
                visible.push_back(model);
                return;
            }
        }
        const uint16_t state = MemoryInline::FlatRead16(model + 8);
        if (!(state & 0x4000)) Memory::Write16(model + 8, state | 0x4000);
    });
    static bool logged = false;
    if (!logged && !visible.empty()) {
        RT_LOGF("scene", "large race scene active, %u directors need camera updates\n", unsigned(visible.size()));
        logged = true;
    }
    const uint32_t renderer = MemoryInline::FlatRead32(mgr + 0x30);
    if (!aurora_get_frame_interpolation_fps()) KartBatch::BeginFrame();
    gFastRaceSceneTasks = true;
    if (!(MemoryInline::FlatRead32(0x809C1874) & 1)) frame.Call(0x8023C89C, 0x805629C4, renderer);
    frame.Call(0x8023C920, 0x805629D4, renderer);
    if (!(MemoryInline::FlatRead32(0x809C1874) & 1)) {
        frame.Call(0x8023C8F0, 0x805629EC, renderer);
        frame.Call(0x8023C908, 0x805629F4, renderer);
    }
    const uint32_t camera = MemoryInline::FlatRead32(MemoryInline::FlatRead32(0x809C1870));
    frame.Call(MemoryInline::FlatRead32(MemoryInline::FlatRead32(mgr) + 0x3C), 0x80562A54, mgr, camera);
    const uint32_t screen = MemoryInline::FlatRead32(camera + 0x68);
    for (const uint32_t model : visible) {
        if (screen == 0 && CameraZeroUnchanged(model)) continue;
        frame.Call(0x8055D554, 0x80562A80, model, screen);
    }
    ForEachDirector(mgr + 0x64, [&](uint32_t model) { frame.Call(0x8055CC0C, 0x80562AAC, model, screen); });
    frame.Call(0x8023CE28, 0x80562ACC, renderer);
    if (Memory::Read8(mgr + 0x88)) {
        const uint32_t root = MemoryInline::FlatRead32(mgr + 0x24);
        const uint32_t groups = MemoryInline::FlatRead32(MemoryInline::FlatRead32(mgr + 0x80));
        const uint32_t group = MemoryInline::FlatRead32(groups + 4 + 4 * MemoryInline::FlatRead32(mgr + 0x7C));
        frame.Call(MemoryInline::FlatRead32(MemoryInline::FlatRead32(root) + 0x3C), 0x80562B04, root, group);
    }
    frame.Call(0x8023CA88, 0x80562B0C, renderer);
    frame.Call(0x8023CAA0, 0x80562B14, renderer);
}
REGISTER_NATIVE_WRAPPER_AS(0x80562888, ScnMgr_UpdateScnRoot_80562888, "ScnMgr_UpdateScnRoot_80562888");

// MKW100_TEST_SCENE_LISTS=1 (tests, from kart_loops.cpp): every 60 frames, whether a model is in a group twice or is listed in a group
// that is no longer its parent. Race results do not show that; the models only go missing on screen.
void ScnGroups_Check() {
    static const bool on = std::getenv("MKW100_TEST_SCENE_LISTS") != nullptr;
    static uint32_t frames = 0, checks = 0, wrong = 0;
    if (!on || ++frames % 60 != 0) return;
    static std::vector<uint32_t> models;
    uint32_t listed = 0;
    for (const uint32_t group : gSceneGroups) {
        const uint32_t list = Memory::Read32(group + 0xDC), count = Memory::Read32(group + 0xE4);
        models.clear();
        uint32_t strangers = 0;
        for (uint32_t i = 0; i < count; ++i) {
            models.push_back(Memory::Read32(list + 4 * i));
            strangers += Memory::Read32(models.back() + 4) != group;
        }
        std::sort(models.begin(), models.end());
        const uint32_t twice = count - uint32_t(std::unique(models.begin(), models.end()) - models.begin());
        listed += count;
        if ((twice != 0 || strangers != 0) && wrong++ < 20) {
            RT_LOGF("scene", "WRONG model list %08X: %u models, %u in it twice, %u of another group\n", group, count, twice, strangers);
        }
    }
    if (++checks % 10 == 0) RT_LOGF("scene", "model lists checked %u times, %u wrong; now %u groups, %u models\n", checks, wrong, uint32_t(gSceneGroups.size()), listed);
}
