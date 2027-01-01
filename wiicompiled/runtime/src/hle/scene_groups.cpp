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
#include "places_ahead.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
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
    return enabled && Memory::Read32(mgr) == 0x808B70B0 && LocalVs::DrawsTogether();
}

// The game makes one more scene group (ScnGroupEx, two with the second screen buffer) for every model file that two or more
// racers share (ScnMgr::CreateScnGroupEx 0x805638FC), to draw such models in one go. Only specially marked models move in
// (0x80563A78), and none of the racers' were seen in one, so the groups are empty. Yet every step they went through each part of the update, and for each
// picture ScnObjGatherExScnMdl::DrawLoop (0x80075BE0) read the model file's whole draw list to draw none of its models: 0.04 ms
// a step with 12 kinds of racers, 1 ms with 307 (31.12.2026). An empty group's update only touches the group itself (its own
// matrices, its own place on the draw list), so nothing misses it. MKW100_TEST_SKIP_EMPTY_GROUPS=0 is the game's own way.
constexpr uint32_t kSharedGroupProc = 0x80076250;  // ScnGroupEx::G3dProc
uint32_t gSharedGroups = 0, gSharedGroupsEmpty = 0;  // game thread only, for the log

// group: a ScnGroupEx. Whether `task` does nothing for it that anybody sees.
bool NothingInSharedGroup(uint32_t group, uint32_t task) {
    using namespace MemoryInline;
    static const bool enabled = [] {
        const char* value = std::getenv("MKW100_TEST_SKIP_EMPTY_GROUPS");
        return !value || std::strcmp(value, "0") != 0;
    }();
    if (!enabled || FlatRead32(group + 0xD4)) return false;  // +0xD4: a callback
    switch (task) {
    case 1: case 2: case 3: case 4: case 5: case 8: {  // the update, and joining the draw list
        const bool empty = FlatRead32(group + 0xE4) == 0;
        if (task == 1) {
            ++gSharedGroups;
            gSharedGroupsEmpty += empty;
        }
        return empty;
    }
    case 6: case 7:  // drawing, opaque and translucent: the models it collected for itself
        return FlatRead32(FlatRead32(group + 0xE8) + 0x10 + 4 * (task - 6)) == 0;
    default:  // joining or leaving another group
        return false;
    }
}

// Asks the memory early for a word that will be read soon (places_ahead.h).
void FetchGuest(uint32_t address) {
#if defined(__clang__) || defined(__GNUC__)
    __builtin_prefetch(MKW_FLAT_GUEST_BASE + address);
#endif
}
// The same for a ModelDirector up to +0x4C, the last field that the loops here read. They start anywhere in a cache line.
void AskForDirector(uint32_t model) {
    for (const uint32_t at : {0u, 0x30u, 0x48u}) FetchGuest(model + at);
}

// One of the scene's linked lists of models as an array. 10,000 racers have 60,000 models, and each address stands in the model before:
// one core waited for memory at nearly every one. Usually the list is the one of the step before. Then the karts' threads look
// whether every model still names the next one, which makes the array the list.
struct Directors {
    std::vector<uint32_t> models;
    std::vector<uint8_t> kinds;  // Sort's answer for each

    void Read(CpuContext* ctx, uint32_t list);
    // Asks `kind` about every model, on the karts' threads where the race has them. It may change nothing but its own model.
    // `fetch` asks the memory early for what `kind` will read of the models after models[i].
    template <uint8_t (*kind)(uint32_t model), void (*fetch)(const std::vector<uint32_t>& models, size_t i)>
    void Sort(CpuContext* ctx);
};
constexpr uint32_t kDirectorsAtOnce = 32;  // the threads take 16 times as many at once
Directors* g_directors = nullptr;          // the one the threads work on
uint32_t g_directorsNext = 0;
std::atomic<bool> g_directorsSame{false};

void Directors::Read(CpuContext* ctx, uint32_t list) {
    using namespace MemoryInline;
    const uint32_t next = Memory::Read16(list + 0xA) + 4, first = Memory::Read32(list), parts = (uint32_t(models.size()) + kDirectorsAtOnce - 1) / kDirectorsAtOnce;
    g_directors = this, g_directorsNext = next;
    g_directorsSame.store(KartWorkers::SharesWalks() && !models.empty() && models[0] == first, std::memory_order_relaxed);
    if (g_directorsSame.load(std::memory_order_relaxed) && KartWorkers::ForEachIndex(ctx, parts, [](CpuContext*, uint32_t part) {
            const std::vector<uint32_t>& all = g_directors->models;
            const size_t end = std::min<size_t>(all.size(), size_t(part + 1) * kDirectorsAtOnce);
            bool same = true;
            for (size_t i = size_t(part) * kDirectorsAtOnce; i < end; ++i) same &= FlatRead32(all[i] + g_directorsNext) == (i + 1 < all.size() ? all[i + 1] : 0);
            if (!same) g_directorsSame.store(false, std::memory_order_relaxed);
        }) && g_directorsSame.load(std::memory_order_relaxed)) return;
    // Changed, or the race has one thread: along the links, with the old order as a hint of what comes next.
    size_t i = 0;
    for (uint32_t model = first; model; model = FlatRead32(model + next), ++i) {
        if (i + 24 < models.size()) AskForDirector(models[i + 24]);
        if (i < models.size()) models[i] = model;
        else models.push_back(model);
    }
    models.resize(i);
}

void FetchDirector(const std::vector<uint32_t>& models, size_t i) {
    if (i + 12 < models.size()) AskForDirector(models[i + 12]);
}

template <uint8_t (*kind)(uint32_t), void (*fetch)(const std::vector<uint32_t>&, size_t)>
void Directors::Sort(CpuContext* ctx) {
    kinds.resize(models.size());
    g_directors = this;
    if (KartWorkers::SharesWalks() && KartWorkers::ForEachIndex(ctx, (uint32_t(models.size()) + kDirectorsAtOnce - 1) / kDirectorsAtOnce, [](CpuContext*, uint32_t part) {
            Directors& all = *g_directors;
            const size_t end = std::min<size_t>(all.models.size(), size_t(part + 1) * kDirectorsAtOnce);
            for (size_t i = size_t(part) * kDirectorsAtOnce; i < end; ++i) {
                fetch(all.models, i);
                all.kinds[i] = kind(all.models[i]);
            }
        })) return;
    for (size_t i = 0; i < models.size(); ++i) {
        fetch(models, i);
        kinds[i] = kind(models[i]);
    }
}

template <typename F>
void ForEachDirector(uint32_t list, F visit) {
    const uint32_t next = Memory::Read16(list + 0xA) + 4;
    // prefetch from the previous order, but always follow the current links
    static thread_local std::vector<uint32_t> previous;
    size_t i = 0;
    for (uint32_t model = Memory::Read32(list); model; model = MemoryInline::FlatRead32(model + next)) {
        if (i + 24 < previous.size()) AskForDirector(previous[i + 24]);
        if (i < previous.size()) previous[i] = model;
        else previous.push_back(model);
        ++i;
        visit(model);
    }
    previous.resize(i);
}

// match draw_distance.cpp: only the alternate low-poly copy is hidden
bool DirectorDistanceChanges(uint32_t model, uint32_t flags) {
    return (MemoryInline::FlatRead16(MemoryInline::FlatRead32(model + 0x48) + 4) & 1) != ((flags & 0x200) != 0);
}
void UpdateDirectorDistance(uint32_t model, uint32_t flags) {
    const uint32_t lod = MemoryInline::FlatRead32(model + 0x48);
    const bool hidden = (flags & 0x200) != 0;
    const uint16_t mask = MemoryInline::FlatRead16(lod + 4);
    if ((mask & 1) != hidden) Memory::Write16(lod + 4, mask ^ 1);
}

// 0x8055d554 reapplies the view, opaque and translucent options to both buffers
uint8_t CameraZeroUnchanged(uint32_t model) {
    const uint32_t flags = MemoryInline::FlatRead32(model + 4);
    const uint16_t state = MemoryInline::FlatRead16(model + 8);
    if ((flags & 0x04200000) != 0x04200000 || (state & 0x8000)) return false;
    const bool hidden = (Memory::Read8(MemoryInline::FlatRead32(model + 0x44) + 0x20) & 1) ||
        ((flags & 0x320) && (MemoryInline::FlatRead16(MemoryInline::FlatRead32(model + 0x48) + 4) & 1));
    if ((state & 0x4001) != (hidden ? 0x4001 : 0)) return false;
    constexpr uint32_t options = 0x68;  // the bits of the options 5 to 7, for models (0x8055CD68) and shadows (0x805B8AA0)
    for (uint32_t slot = 0x14; slot <= 0x18; slot += 4) {
        const uint32_t object = MemoryInline::FlatRead32(MemoryInline::FlatRead32(model + slot));
        if ((MemoryInline::FlatRead32(object + 0xCC) & options) != (hidden ? options : 0)) return false;
    }
    return true;
}

// One pointer further the nearer a model's turn is (places_ahead.h). The whole scene was updated since they were last looked at, so
// hardly any of it is in the cache. With 10,000 racers 30,000 models are asked: 4.2 -> 1.0 ms a step on one thread.
void FetchCameraZero(const std::vector<uint32_t>& models, size_t i) {
    using namespace MemoryInline;
    if (!AsksAhead()) return;
    if (i + 24 < models.size()) AskForDirector(models[i + 24]);
    if (i + 16 < models.size()) {
        const uint32_t next = models[i + 16];
        for (const uint32_t at : {0x14u, 0x18u}) FetchGuest(FlatRead32(next + at));
        FetchGuest(FlatRead32(next + 0x44) + 0x20);
        FetchGuest(FlatRead32(next + 0x48) + 4);
    }
    if (i + 8 < models.size()) {
        for (const uint32_t at : {0x14u, 0x18u}) {
            const uint32_t copy = FlatRead32(models[i + 8] + at);
            if (copy != 0) FetchGuest(FlatRead32(copy) + 0xCC);
        }
    }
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
            // ClipInfoMgr::Update sets 1 for a kart out of view and 3 for one past its far distance: that one stays hidden, for the draw
            // distance of computer racers and for full frame buffers (far_cpu.cpp).
            if ((flags & 0xA3) != 1) continue;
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
// Without a frame it leaves a model whose animations have to be worked out as it is.
bool SwitchAnimations(ScnCallFrame* frame, uint32_t model, uint32_t idx) {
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
    // only blends, pending transitions and sound actors require anm mgr::calc
    const bool calculate = FlatRead32(manager + 0x10) ||
        (FlatRead32(active) && (FlatRead32(manager + 0x30) || int32_t(FlatRead32(manager + 0x34)) >= 0));
    if (calculate && !frame) return false;
    FlatWrite32(model + 0x10, copy);
    FlatWrite32(manager + 0x20, target);
    for (uint32_t i = 0; i < 5; ++i) {
        if (!slots[i]) continue;
        FlatWrite32(source + 0x124 + 4 * i, 0);
        FlatWrite32(target + 0x124 + 4 * i, slots[i]);
        FlatWrite32(slots[i] + 4, target);
    }
    if (calculate)
        for (uint32_t tick = 0; tick < FlatRead8(0x808B4C00); ++tick) frame->Call(0x805578D8, 0x8055D2C4, manager);
    return true;
}

uint32_t g_shadowScreen = 0;
float g_shadowLimit = 0.0f;
uint8_t ShadowShows(uint32_t model) {
    using namespace MemoryInline;
    if ((FlatRead32(model + 4) & 0x04200000) != 0x04200000 || (FlatRead16(model + 8) & (1u << g_shadowScreen))) return false;
    const uint32_t clip = FlatRead32(model + 0x44);
    // only the shadow pass uses a distance limit
    return !clip || !((Memory::Read8(clip + 0x20 + g_shadowScreen) & 1) || (g_shadowLimit > 0.0f && Memory::ReadFloat32(clip + 0xC + 4 * g_shadowScreen) > g_shadowLimit));
}

void FetchShadow(const std::vector<uint32_t>& models, size_t i) {
    FetchDirector(models, i);
    if (i + 6 < models.size()) FetchGuest(MemoryInline::FlatRead32(models[i + 6] + 0x44) + 0xC);
}

// limit: squared distance beyond which a racer has no shadow, 0 none ([video] far_shadows_distance).
void DrawShadows(CpuContext* ctx, uint32_t listOffset, uint32_t base, float limit) {
    using namespace MemoryInline;
    ScnCallFrame frame(ctx, 0x20);
    const uint32_t mgr = ctx->gpr[3];
    const uint32_t camera = FlatRead32(FlatRead32(0x809C1848) + 0x10);
    const uint32_t screen = FlatRead32(camera + 0x68);
    static std::array<Directors, 2> lists;
    Directors& all = lists[listOffset == 0x14 ? 0 : 1];
    g_shadowScreen = screen, g_shadowLimit = limit;
    all.Read(ctx, mgr + listOffset);
    all.Sort<ShadowShows, FetchShadow>(ctx);
    for (size_t i = 0; i < all.models.size(); ++i) {
        if (!all.kinds[i]) continue;
        const uint32_t model = all.models[i];
        if (FlatRead32(model + 4) & 8) {
            frame.Call(0x8055CD10, base + 0x48, model, screen);
            if (!ctx->gpr[3]) continue;
        }
        frame.Call(0x8055F2AC, base + 0xA4, model, FlatRead32(mgr + 0x44));
    }
}

// What a stage of the scene does for one model of a group (nw4r::g3d::ScnMdlSimple, ScnMdl or ScnMdl1Mat1Shp: a shadow) only
// touches that model, so the karts' threads can do it. With 10,000 racers a group has 20,000 models and more, and with 4 threads or
// more the scene was the largest part of a step that ran on one core only.
constexpr uint32_t kModelSimple = 0x800714B0, kModelFull = 0x80074770, kModelShadow = 0x800768E0;  // their G3dProc
constexpr uint32_t kTaskWorld = 1, kTaskView = 4, kTaskUpdate = 8, kTaskSort = 0x10004;
constexpr uint32_t kModelCallback = 0xD4, kModelAnimations = 0x124, kModelShapeAnimation = 0x138, kAnimationOwner = 4;
constexpr uint32_t kSharedFewest = 512;  // models: below that, waking the threads costs as much as it saves
struct SharedStage {
    uint32_t task = 0, param = 0, info = 0;
    std::vector<uint32_t> models;
    std::vector<uint8_t> done;

    // `model`, now at place i of the group. A model's stage could take another one out of the group: then the rest has moved.
    bool Did(uint32_t i, uint32_t model) const {
        if (i >= models.size() || models[i] != model) i = uint32_t(std::find(models.begin(), models.end(), model) - models.begin());
        return i < models.size() && done[i];
    }
};
std::vector<SharedStage*> g_sceneStages;  // a model of a group can be a group
SharedStage* g_sceneStage = nullptr;         // the one the threads work on

// What a stage reads of a model a few places further on in the group (places_ahead.h): the model, with its own matrices for the two
// stages that work on matrices, and nearer its turn those of its bones, with what is known of them.
bool StageReadsMatrices(uint32_t task) { return (task == kTaskWorld || task == kTaskView) && AsksAhead(); }
void AskForModel(uint32_t model, bool matrices) {
    for (const uint32_t at : {0u, 0xCCu, 0x110u}) FetchGuest(model + at);
    if (matrices) for (const uint32_t at : {0x40u, 0x80u}) FetchGuest(model + at);
}
void AskForBones(uint32_t model, uint32_t task) {
    using namespace MemoryInline;
    if (FlatRead32(model + 0xCC) & (1u << (task - 1))) return;  // skips this stage
    FetchGuest(FlatRead32(model + 0xEC));
    FetchGuest(FlatRead32(model + 0xF0));
}

bool SharedModel(CpuContext* ctx, uint32_t object, const SharedStage& stage) {
    using namespace MemoryInline;
    const uint32_t proc = FlatRead32(FlatRead32(object) + 0xC);
    if (proc != kModelSimple && proc != kModelFull && proc != kModelShadow) return false;
    if (FlatRead32(object + 0xCC) & (1u << (stage.task - 1))) return true;  // switched off for this stage
    if (stage.task == kTaskWorld && proc != kModelShadow) return !(stage.param & 1) && KartView::World(object, stage.info, proc == kModelSimple);
    if (stage.task == kTaskView && proc != kModelShadow) return KartView::Calculate(object, stage.info);
    if (FlatRead32(object + kModelCallback)) return false;
    if (stage.task == kTaskUpdate) {
        if (proc == kModelShadow) return true;  // nothing to do
        bool any = false;
        for (uint32_t at = kModelAnimations; at <= (proc == kModelFull ? kModelShapeAnimation : kModelShapeAnimation - 4); at += 4) {
            const uint32_t animation = FlatRead32(object + at);
            if (animation && FlatRead32(animation + kAnimationOwner) != object) return false;
            any |= animation != 0;
        }
        if (!any) return true;
    } else if (FlatRead32(FlatRead32(object) + 0x30) != 0x8006DF70) {  // CalcWorldMtx, the usual one
        return false;
    }
    ctx->gpr[3] = object;
    ctx->gpr[4] = stage.task;
    ctx->gpr[5] = stage.param;
    ctx->gpr[6] = stage.info;
    ctx->lr = 0x8006EB28;
    InvokeIndirectCpu(proc, ctx);
    return true;
}

// The stage for as many of the group's models as the threads can do; null: none. The caller does the others, in the game's order.
SharedStage* ShareStage(CpuContext* ctx, uint32_t group, uint32_t task, uint32_t param, uint32_t info) {
    using namespace MemoryInline;
    const uint32_t count = FlatRead32(group + 0xE4);
    static const bool keep = std::getenv("MKW100_TEST_KEEP_SCENE") != nullptr;  // tests: all on one core
    if (keep || count < kSharedFewest || (task != kTaskWorld && task != kTaskView && task != kTaskUpdate)) return nullptr;
    // With the smoother picture on, KartView leaves every kart and driver to the game: nothing to share out.
    if (task != kTaskUpdate && !KartBatch::HasArchives()) return nullptr;
    if (g_sceneStages.empty()) g_sceneStages.push_back(new SharedStage);
    SharedStage* const stage = g_sceneStages.back();
    stage->task = task, stage->param = param, stage->info = info;
    stage->models.resize(count);
    stage->done.assign(count, 0);
    const uint32_t children = FlatRead32(group + 0xDC);
    for (uint32_t i = 0; i < count; ++i) stage->models[i] = FlatRead32(children + 4 * i);
    g_sceneStage = stage;
    const bool shared = KartWorkers::ForEachIndex(ctx, count, [](CpuContext* c, uint32_t i) {
        const std::vector<uint32_t>& all = g_sceneStage->models;
        const bool matrices = StageReadsMatrices(g_sceneStage->task);
        if (i + 6 < all.size()) AskForModel(all[i + 6], matrices);
        if (matrices && i + 3 < all.size()) AskForBones(all[i + 3], g_sceneStage->task);
        g_sceneStage->done[i] = SharedModel(c, all[i], *g_sceneStage);
    }, 64);
    if (!shared) return nullptr;
    g_sceneStages.pop_back();
    return stage;
}

} // namespace

extern "C" void RaceHeap_ScnMdlG3dProc_80074770(CpuContext*);
extern "C" void LightPool_SimpleG3dProc_800714b0(CpuContext*);

// Once the draw list is sorted, ScnRoot::ZSort (0x8006FBC0) sends this task to every model too. It is for the groups that have a list of
// their own to sort: each of the three kinds of models hands it on to ScnObj::DefG3dProc (0x8006E0B0), which does nothing with it. Going
// to all of them for that was 0.27 ms a step at 1,024 racers (31.12.2026). MKW100_TEST_SKIP_SORTED_TASK=0 is the game's own way.
static bool SkipSortedTask() {
    static const bool enabled = [] {
        const char* value = std::getenv("MKW100_TEST_SKIP_SORTED_TASK");
        return !value || std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

extern "C" void ScnGroup_DefG3dProc_8006e6f0(CpuContext* ctx) {
    using namespace MemoryInline;
    const uint32_t group = ctx->gpr[3], task = ctx->gpr[4];
    const bool sorted = task == kTaskSort && SkipSortedTask();
    if (!gFastRaceSceneTasks || (task - 1 >= 5 && task != kTaskUpdate && !sorted) || FlatRead32(group + 0xD4) ||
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

    const bool matrices = StageReadsMatrices(task);
    SharedStage* const shared = ShareStage(ctx, group, task, param, info);
    for (uint32_t i = 0; i < FlatRead32(group + 0xE4); ++i) {
        const uint32_t children = FlatRead32(group + 0xDC);
        if (shared != nullptr && shared->Did(i, FlatRead32(children + 4 * i))) continue;
        if (i + 12 < FlatRead32(group + 0xE4)) {
            const uint32_t next = FlatRead32(children + 4 * (i + 12));
            if (sorted) FetchGuest(next);
            else AskForModel(next, matrices);
        }
        if (matrices && i + 6 < FlatRead32(group + 0xE4)) AskForBones(FlatRead32(children + 4 * (i + 6)), task);
        const uint32_t object = FlatRead32(children + 4 * i);
        const uint32_t proc = FlatRead32(FlatRead32(object) + 0xC);
        const bool simple = proc == kModelSimple;
        if (sorted && (simple || proc == kModelFull || proc == kModelShadow)) continue;
        if (simple || proc == kModelFull) {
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
        } else if (proc == kSharedGroupProc && NothingInSharedGroup(object, task)) {
            continue;
        }
        ctx->lr = ret;
        ctx->gpr[3] = object;
        ctx->gpr[4] = task;
        ctx->gpr[5] = param;
        ctx->gpr[6] = info;
        if (simple) LightPool_SimpleG3dProc_800714b0(ctx);
        else if (proc == kModelFull) RaceHeap_ScnMdlG3dProc_80074770(ctx);
        else InvokeIndirectCpu(proc, ctx);
    }
    if (shared != nullptr) g_sceneStages.push_back(shared);
    if (frustum) FlatWrite32(ctx->gpr[13] - 0x6AA0, frustum);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006E6F0, ScnGroup_DefG3dProc_8006e6f0, "ScnGroup_DefG3dProc_8006e6f0");

// The same groups from the draw list, and from a group with few children (which the game's own loop goes through).
extern "C" void ScnGroupEx_G3dProc_80076250(CpuContext* ctx) {
    if (LocalVs::DrawsTogether() && NothingInSharedGroup(ctx->gpr[3], ctx->gpr[4])) return;
    MKW_GUEST_NEXT(80076250)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80076250, ScnGroupEx_G3dProc_80076250, "ScnGroupEx_G3dProc_80076250");

extern "C" void ShadowModels_Draw_805b8e70(CpuContext* ctx) {
    if (const float limit = FarCpu::ShadowsLimit(); limit > 0.0f || LocalVs::DrawsTogether()) DrawShadows(ctx, 0x14, 0x805B8E70, limit);
    else MKW_GUEST_NEXT(805B8E70)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805B8E70, ShadowModels_Draw_805b8e70, "ShadowModels_Draw_805b8e70");

extern "C" void ShadowModels_Draw2_805b8f40(CpuContext* ctx) {
    if (const float limit = FarCpu::ShadowsLimit(); limit > 0.0f || LocalVs::DrawsTogether()) DrawShadows(ctx, 0x2C, 0x805B8F40, limit);
    else MKW_GUEST_NEXT(805B8F40)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805B8F40, ShadowModels_Draw2_805b8f40, "ShadowModels_Draw2_805b8f40");

namespace {
Directors g_raceDirectors;  // of the race's scene

uint32_t g_switchTo = 0;
bool g_switchInterpolate = false;
// 1: left to the game's thread.
uint8_t SwitchDirector(uint32_t model) {
    using namespace MemoryInline;
    // keep both buffers in step even when a hidden model's animation is paused
    if ((!g_switchInterpolate && !FlatRead32(model + 0x28)) || (FlatRead32(model + 4) & 0x01000000) || (FlatRead16(model + 8) & 0x8000)) {
        FlatWrite32(model + 0x10, FlatRead32(model + 0x14 + g_switchTo * 4));
        return 0;
    }
    return g_switchInterpolate || !SwitchAnimations(nullptr, model, g_switchTo);
}

enum : uint8_t { kDirectorDone, kDirectorVisible, kDirectorChanges };
bool DirectorHidden(uint32_t model, uint32_t clip, uint32_t flags) {
    using namespace MemoryInline;
    return (FlatRead32(clip + 0x20) & 0x01010101) == 0x01010101 || ((flags & 0x320) && (FlatRead16(FlatRead32(model + 0x48) + 4) & 15) == 15);
}
// What the update has to do for a model; most are as they were a step ago. Asked for all of them before the first is changed: each has
// its distance object (+0x48) for itself, allocated in ModelDirector's constructor (0x8055B298). Several can share the one at +0x44, which
// is only read here.
uint8_t DirectorKind(uint32_t model) {
    using namespace MemoryInline;
    const uint32_t clip = FlatRead32(model + 0x10) ? FlatRead32(model + 0x44) : 0;
    if (!clip) return kDirectorDone;
    const uint32_t flags = FlatRead32(model + 4);
    const uint16_t state = FlatRead16(model + 8);
    if ((flags & 0x320) && DirectorDistanceChanges(model, flags)) return kDirectorChanges;
    if ((flags & 0x04200000) == 0x04200000) {
        const bool hidden = DirectorHidden(model, clip, flags);
        if (hidden != bool(state & 0x8000)) return kDirectorChanges;
        if (!hidden) return kDirectorVisible;
    }
    return state & 0x4000 ? kDirectorDone : kDirectorChanges;
}
}  // namespace

extern "C" void ScnMgr_SwitchScnRoot_805635e4(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    if (!FastRaceScene(mgr)) {
        // A race's last step may have left its list of shared models. During a race other scenes come here too: leave it to them.
        if (!LocalVs::DrawsTogether()) KartBatch::EndFrame();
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
    g_switchTo = idx;
    g_switchInterpolate = aurora_get_frame_interpolation_fps() != 0;
    Directors& all = g_raceDirectors;
    all.Read(ctx, mgr + 0x58);
    all.Sort<SwitchDirector, FetchDirector>(ctx);
    for (size_t i = 0; i < all.models.size(); ++i) {
        if (!all.kinds[i]) continue;
        const uint32_t model = all.models[i];
        if (g_switchInterpolate || !SwitchAnimations(&frame, model, idx)) frame.Call(0x8055D23C, 0x80563644, model, idx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805635E4, ScnMgr_SwitchScnRoot_805635e4, "ScnMgr_SwitchScnRoot_805635e4");

extern "C" void ScnMgr_UpdateScnRoot_80562888(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    const bool undrawn = Memory::Read8(0x802A40E9) && Memory::Read8(0x802A40E8);
    if (!FastRaceScene(mgr) || (MemoryInline::FlatRead16(mgr + 0x40) & 6) || undrawn ||
        MemoryInline::FlatRead32(0x808B4BF0) != 1 || int32_t(MemoryInline::FlatRead32(0x809C186C)) <= 0) {
        if (!LocalVs::DrawsTogether()) KartBatch::EndFrame();
        // With pictures at 30 a second every other step has none and comes here, for the animations.
        const bool before = gFastRaceSceneTasks;
        gFastRaceSceneTasks = undrawn && FastRaceScene(mgr);
        ModelLists_UpdateScnRoot(ctx, MKW_GUEST_NEXT(80562888));
        gFastRaceSceneTasks = before;
        return;
    }
    Audio_HLE_PollDeferred();
    ScnCallFrame frame(ctx, 0x20);
    RacerVisibility racers;
    // collect the directors that still need the camera pass after the world update
    static Directors seen;
    std::vector<uint32_t>& visible = seen.models;
    visible.clear();
    Directors& all = g_raceDirectors;
    all.Read(ctx, mgr + 0x58);
    all.Sort<DirectorKind, FetchDirector>(ctx);
    for (size_t i = 0; i < all.models.size(); ++i) {
        const uint32_t model = all.models[i];
        if (all.kinds[i] == kDirectorVisible) visible.push_back(model);
        if (all.kinds[i] != kDirectorChanges) continue;
        const uint32_t clip = MemoryInline::FlatRead32(model + 0x44), flags = MemoryInline::FlatRead32(model + 4);
        if (flags & 0x320) UpdateDirectorDistance(model, flags);
        if ((flags & 0x04200000) == 0x04200000) {
            const bool hidden = DirectorHidden(model, clip, flags);
            if (hidden != bool(MemoryInline::FlatRead16(model + 8) & 0x8000)) frame.Call(0x8055D448, 0x80562994, model);
            if (!hidden) {
                visible.push_back(model);
                continue;
            }
        }
        const uint16_t state = MemoryInline::FlatRead16(model + 8);
        if (!(state & 0x4000)) Memory::Write16(model + 8, state | 0x4000);
    }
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
    if (screen == 0) seen.Sort<CameraZeroUnchanged, FetchCameraZero>(ctx);  // nearly all are
    for (size_t i = 0; i < visible.size(); ++i)
        if (screen != 0 || !seen.kinds[i]) frame.Call(0x8055D554, 0x80562A80, visible[i], screen);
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
    static bool loggedShared = false;
    if (!loggedShared && gSharedGroups != 0) {
        RT_LOGF("scene", "groups for shared models: updated %u, of them empty and skipped %u\n", gSharedGroups, gSharedGroupsEmpty);
        loggedShared = true;
    }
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
    // The models themselves: matrices and flags. The same whatever number of threads worked on them.
    std::array<uint64_t, 3> hashes;  // own matrices, joints in the world, joints as the camera sees them
    hashes.fill(0xCBF29CE484222325ull);
    const auto add = [&hashes](int which, uint32_t address, uint32_t bytes) {
        for (uint32_t i = 0; i < bytes; i += 4) hashes[which] = (hashes[which] ^ Memory::Read32(address + i)) * 0x100000001B3ull;
    };
    for (const uint32_t group : gSceneGroups) {
        const uint32_t list = Memory::Read32(group + 0xDC), count = Memory::Read32(group + 0xE4);
        models.clear();
        uint32_t strangers = 0;
        for (uint32_t i = 0; i < count; ++i) {
            models.push_back(Memory::Read32(list + 4 * i));
            strangers += Memory::Read32(models.back() + 4) != group;
            const uint32_t model = models.back(), proc = Memory::Read32(Memory::Read32(model) + 0xC);
            if (proc != kModelSimple && proc != kModelFull && proc != kModelShadow) continue;
            add(0, model + 0x3C, 0x60);
            if (proc == kModelShadow) continue;
            add(0, model + 0x100, 8);
            const uint32_t matrices = Memory::Read16(model + 0x102), slot = Memory::Read8(model + 0x101);
            add(1, Memory::Read32(model + 0xEC), 48 * matrices);
            add(2, Memory::Read32(model + 0xF4) + slot * ((matrices * 48 + 31) & ~31u), 48 * matrices);
        }
        std::sort(models.begin(), models.end());
        const uint32_t twice = count - uint32_t(std::unique(models.begin(), models.end()) - models.begin());
        listed += count;
        if ((twice != 0 || strangers != 0) && wrong++ < 20) {
            RT_LOGF("scene", "WRONG model list %08X: %u models, %u in it twice, %u of another group\n", group, count, twice, strangers);
        }
    }
    if (checks == 0) {
        for (const uint32_t group : gSceneGroups) RT_LOGF("scene", "group %08X: %u of %u models\n", group, Memory::Read32(group + 0xE4), Memory::Read32(group + 0xE0));
    }
    RT_LOGF("scene", "models after %u frames: %016llx %016llx %016llx\n", frames, static_cast<unsigned long long>(hashes[0]),
            static_cast<unsigned long long>(hashes[1]), static_cast<unsigned long long>(hashes[2]));
    if (++checks % 10 == 0) RT_LOGF("scene", "model lists checked %u times, %u wrong; now %u groups, %u models\n", checks, wrong, uint32_t(gSceneGroups.size()), listed);
}
