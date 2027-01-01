// mkw100: scene lights for races of more than 12 players.
//
// The race's LightMgrHolder (Pulsar 3D/Scn/Light.hpp) builds its pool of Light objects once,
// LoadBLIGHT (0x80561988): one per light object of the scene's EGG::LightMgr past the first 16,
// each with light set id index + 8 as a signed byte, so the pool cannot pass 120. Every kart takes
// two (Kart::Player::Init, 0x8058E22C, through ScnMgr::AcquireLight 0x80565630), and items take
// more: 48 karts fit, 64 got a null Light and called through it.
//
// A kart's light follows the light number (0 to 7) of the road tile under it (Kart::Link::SetLightObjIdx, 0x8059197C). When karts
// past 48 shared lights, the last kart's tile lit all who shared: at 10,000 racers the last ones start side by side, reached
// a yellow lit part of Daisy Circuit together, and the whole field turned yellow at once (25.12.2026).
//
// Past 48 racers the first 12, the local players among them, keep two real lights each. Every other kart gets a Light object of its
// own that is not in the pool: a copy of one real light that lights nothing, so what the game writes to it does no harm. Eight
// more real lights stay at one light number each, and the kart's models take the light set of the one for its tile. (The scene's own sets 0 to 7
// would not do: they have the light of each number, but all the ambient colour of number 0.) Two things are missing for these
// karts: the soft change from one light to the next, and getting darker by ink.
//
// The game writes a model's light set into the model file's materials (0x8055D920). Past 255 racers all with the same character and
// vehicle share that file (kart_archive_share.cpp), so the last write lit them all: with a light for each kart, every one that came to
// another tile made all of them flash. So the light set is chosen when a kart's model is drawn: LightPool::Drawing tells
// which model it is, and nw4r::g3d::G3DState::LoadLightSet (0x80063FE0) gets the light set of that kart's light.
//
// The rest of the pool is for items. With more than 12 players an AcquireLight that finds the pool empty hands out a light
// already in use, round robin over the acquired list, those of karts only if there is no other. Shared handouts are counted per light,
// and a ReleaseLight (0x80561404, item code only) of a shared light drops one share instead of
// putting a light that is still in use back on the free list. Up to 12 players nothing here
// changes the game's behaviour.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "kart_batch.h"
#include "kart_view.h"
#include "light_pool.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

constexpr uint32_t kLightRacedataGlobal = 0x809BD728;  // RaceConfig::spInstance
constexpr uint32_t kLightPlayerCount = 0x24;           // u8, race scenario player count
constexpr uint32_t kLightInlinePlayers = 12;
// LightMgrHolder: nw4r::ut::List acquiredLightsList at 0x0 (head, tail, u16 count, u16 link offset)
constexpr uint32_t kAcquiredHead = 0x0;
constexpr uint32_t kAcquiredCount = 0x8;
constexpr uint32_t kAcquiredLinkOffset = 0xA;
constexpr uint32_t kLinkNext = 0x4;  // nw4r::ut::Link {prev, next}

// Extra owners of each shared light, for the current holder; one holder per scene.
std::unordered_map<uint32_t, uint32_t> g_sharedLights;
uint32_t g_nextShared = 0;
MKW_SAVE_STATE(g_sharedLights, g_nextShared);

constexpr uint32_t kLightPoolKarts = 48;     // so many karts fit in the game's pool
constexpr uint32_t kLightKeepKarts = 12;     // past that, so many keep real ones
constexpr uint32_t kLightSize = 0x58;
constexpr uint32_t kLightNew = 0x80229DCC;   // operator new(size), the current heap
constexpr uint32_t kLightInit = 0x80560648;  // (Light*, number, also its scene light and ambient colour)
constexpr uint32_t kLightNumbers = 8;
constexpr uint32_t kLightModelSet = 0x8055D920;  // (ModelDirector*, s8 light set): for all its materials
constexpr uint32_t kLightModelLight = 0x40;  // ModelDirector: the Light it was given
// Light
constexpr uint32_t kLightSet = 0x10, kLightManager = 0x14, kLightNumberBefore = 0x20, kLightNumber = 0x21, kLightColour = 0x44, kLightAmbient = 0x48, kLightShown = 0x4C;

std::unordered_set<uint32_t> g_realKartLights;                       // real ones that belong to a kart
struct OwnLight {
    std::vector<uint32_t> plain;
    uint32_t number = kLightNumbers;
    MKW_SAVE_STATE_FIELDS(plain, number)
};  // its one-material models; the number shown, none yet
std::unordered_map<uint32_t, OwnLight> g_ownLights;
std::unordered_map<uint32_t, uint32_t> g_drawLights;              // ScnObj of a kart's model -> the kart's light
thread_local uint32_t t_drawLight = 0;
uint32_t g_numberLights[kLightNumbers] = {};                     // the real light for each number
bool g_numberLightSet[kLightNumbers] = {};                       // has its colours: the course's are there by the first use
std::mutex g_ownLightsLock;
std::atomic<uint32_t> g_lightChanges{0};                         // LightPool::Changes
MKW_SAVE_STATE_PART(.name = "kart lights shown", .load = [] { ++g_lightChanges; });
uint32_t g_lightTemplate = 0, g_lightKarts = 0;                  // the real light ours are copies of; karts so far
bool g_kartInit = false;                                         // inside Kart::Player::Init,
uint32_t g_kartInitLights = 0, g_kartInitOwn = 0;                // so many lights so far, and the one of ours
MKW_SAVE_STATE(g_realKartLights, g_ownLights, g_drawLights, g_numberLights, g_numberLightSet, g_lightTemplate, g_lightKarts, g_kartInit,
               g_kartInitLights, g_kartInitOwn);

uint32_t LightPlayers() {
    const uint32_t racedata = Memory::Read32(kLightRacedataGlobal);
    return racedata != 0 ? WideBytes::Read(racedata + kLightPlayerCount) : 0;
}
// ModelDirector: {ScnObj*, type}* of its two models. With type 4 at +0x10 an object there keeps the light set itself (0x8055D920);
// the others read it from the file.
constexpr uint32_t kLightHolders[] = {0x14, 0x18};
constexpr uint32_t kLightPlainHolder = 0x10, kLightPlainType = 4;
uint32_t LightRead(uint32_t address) { return Memory::IsObjectRam(address) ? Memory::Read32(address) : 0; }

// ModelDirector `model` was given `light`.
void LightNoteModel(uint32_t model, uint32_t light) {
    const std::lock_guard lock(g_ownLightsLock);
    const auto own = g_ownLights.find(light);
    const bool karts = own != g_ownLights.end() || g_realKartLights.contains(light);
    for (const uint32_t at : kLightHolders) {
        const uint32_t object = LightRead(LightRead(model + at));
        if (object == 0) continue;
        if (karts) g_drawLights[object] = light;
        else g_drawLights.erase(object);  // an item with a light of its own now
    }
    if (own == g_ownLights.end()) return;
    const uint32_t plain = LightRead(model + kLightPlainHolder);
    if (plain == 0 || LightRead(plain + 4) != kLightPlainType || LightRead(plain) == 0) return;
    std::vector<uint32_t>& models = own->second.plain;
    if (std::find(models.begin(), models.end(), model) == models.end()) models.push_back(model);
}
void LightForgetAll() {
    const std::lock_guard lock(g_ownLightsLock);
    ++g_lightChanges;
    g_ownLights.clear();
    g_drawLights.clear();
}
bool ManyPlayers() { return LightPlayers() > kLightInlinePlayers; }

void LightCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4, uint32_t r5 = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    ctx->gpr[5] = r5;
    InvokeIndirectCpu(function, ctx);
    const uint32_t result = ctx->gpr[3];
    *ctx = saved;
    ctx->gpr[3] = result;
}

// A new Light like g_lightTemplate; 0 without memory.
uint32_t LightOfOurOwn(CpuContext* ctx) {
    const uint32_t before = ctx->gpr[3];
    LightCall(ctx, kLightNew, kLightSize, 0);
    const uint32_t light = ctx->gpr[3];
    ctx->gpr[3] = before;
    if (light == 0) return 0;
    for (uint32_t i = 0; i < kLightSize; i += 4) Memory::Write32(light + i, Memory::Read32(g_lightTemplate + i));
    Memory::Write8(light + kLightSet, Memory::Read8(g_numberLights[0] + kLightSet));
    const std::lock_guard lock(g_ownLightsLock);
    ++g_lightChanges;
    g_ownLights[light] = {};
    return light;
}

} // namespace

uint32_t LightPool::Changes() { return g_lightChanges.load(std::memory_order_relaxed); }

void LightPool::Show(CpuContext* ctx, uint32_t light, uint32_t number) {
    static std::vector<uint32_t> models;
    {
        const std::lock_guard lock(g_ownLightsLock);
        const auto own = g_ownLights.find(light);
        if (own == g_ownLights.end() || number >= kLightNumbers || own->second.number == number) return;
        own->second.number = number;
        ++g_lightChanges;
        models = own->second.plain;
    }
    const uint32_t r3 = ctx->gpr[3];
    if (!g_numberLightSet[number]) {
        g_numberLightSet[number] = true;
        LightCall(ctx, kLightInit, g_numberLights[number], number, 1);
        Memory::Write8(g_numberLights[number] + kLightNumberBefore, uint8_t(number));  // nothing to change softly to
    }
    const uint32_t set = Memory::Read8(g_numberLights[number] + kLightSet);
    Memory::Write8(light + kLightSet, uint8_t(set));
    // The colours the game's Light::Update would end at: effects of the kart take them from here (0x805B06B0).
    const uint32_t manager = Memory::Read32(light + kLightManager);
    const uint32_t scene = Memory::Read32(Memory::Read32(manager + 0xC) + 4 * number);
    const uint32_t ambient = Memory::Read32(Memory::Read32(manager + 0x10) + 8 * number);
    Memory::Write32(light + kLightColour, Memory::Read32(scene + 0x2C));
    Memory::Write32(light + kLightAmbient, ambient);
    Memory::Write32(light + kLightShown, ambient);
    // An item it held may have a light of its own by now.
    for (const uint32_t model : models) if (Memory::Read32(model + kLightModelLight) == light) LightCall(ctx, kLightModelSet, model, uint32_t(int32_t(int8_t(set))));
    ctx->gpr[3] = r3;
}

LightPool::Drawing::Drawing(uint32_t object, uint32_t task) : before(t_drawLight) {
    if (task != 6 && task != 7) return;  // G3DPROC_DRAW_OPA, G3DPROC_DRAW_XLU
    const std::lock_guard lock(g_ownLightsLock);
    const auto at = g_drawLights.find(object);
    t_drawLight = at != g_drawLights.end() ? at->second : 0;
}
LightPool::Drawing::~Drawing() { t_drawLight = before; }

namespace KartView {
namespace {

using Matrix = std::array<float, 12>;

Matrix ReadMatrix(uint32_t address) {
    Matrix matrix;
    for (uint32_t i = 0; i < 12; ++i)
        matrix[i] = std::bit_cast<float>(MemoryInline::FlatRead32(address + i * 4));
    return matrix;
}

void WriteMatrix(uint32_t address, const Matrix& matrix) {
    for (uint32_t i = 0; i < 12; ++i)
        MemoryInline::FlatWrite32(address + i * 4, std::bit_cast<uint32_t>(matrix[i]));
}

Matrix Compose(const Matrix& camera, const Matrix& world) {
    Matrix view;
    for (uint32_t row = 0; row < 12; row += 4) {
        for (uint32_t c = 0; c < 4; ++c)
            view[row + c] = camera[row] * world[c] + camera[row + 1] * world[c + 4] +
                            camera[row + 2] * world[c + 8];
        view[row + 3] += camera[row + 3];
    }
    return view;
}

Matrix InverseTranspose(const Matrix& m) {
    Matrix result{};
    for (uint32_t r = 0; r < 12; r += 4) {
        const uint32_t a = (r + 4) % 12, b = (r + 8) % 12;
        result[r] = m[a + 1] * m[b + 2] - m[a + 2] * m[b + 1];
        result[r + 1] = m[a + 2] * m[b] - m[a] * m[b + 2];
        result[r + 2] = m[a] * m[b + 1] - m[a + 1] * m[b];
    }
    const float det = m[0] * result[0] + m[1] * result[1] + m[2] * result[2];
    if (det == 0.f) return m;
    const float scale = 1.f / det;
    for (auto& f : result) f *= scale;
    return result;
}

} // namespace

// scnmdlsimple calc_posture for a single static root with no skinning
bool World(uint32_t object, uint32_t parent, bool simple) {
    using namespace MemoryInline;
    static const bool stock = std::getenv("MKW100_TEST_KEEP_WORLD") != nullptr;
    if (stock || FlatRead16(object + 0x102) != 1 || FlatRead32(object + 0x124) ||
        FlatRead32(object + 0x128) || FlatRead32(object + 0x11C) || FlatRead32(object + 0x10C) ||
        (!simple && (FlatRead32(object + 0x13C) & 3) == 1) ||
        (FlatRead32(object + 0xD4) && (FlatRead16(object + 0xDA) & 1))) return false;

    const uint32_t flags = FlatRead32(object + 0xCC), res = FlatRead32(object + 0xE8);
    if ((flags & 0x10000000) || !KartBatch::CpuResource(res) ||
        FlatRead32(FlatRead32(object) + 0x30) != 0x8006DF70) return false;
    const uint32_t tree = FlatRead32(object + 0x108);
    const uint32_t world = FlatRead32(object + 0xEC), attributes = FlatRead32(object + 0xF0);
    if (!tree || !world || !attributes || FlatRead32(res + 0x4C + FlatRead32(res + 0x70)) != 1) return false;
    const bool root = FlatRead8(tree) == 2;
    if (root) {
        // node zero, parent matrix zero, end. require identity scale, rotation and translation.
        if (FlatRead32(tree) != 0x02000000 || FlatRead16(tree + 4) != 1 || FlatRead32(res + 0x54) == 1) return false;
        const uint32_t nodes = res + FlatRead32(res + 0x14);
        if (nodes == res || !FlatRead32(nodes + 0x24)) return false;
        const uint32_t node = nodes + FlatRead32(nodes + 0x24);
        if (FlatRead32(node + 0x10) || (FlatRead32(node + 0x14) & 0x2E) != 0xE || FlatRead32(node + 0x18)) return false;
    } else if (FlatRead8(tree) != 1) {
        return false;
    }
    Matrix matrix = ReadMatrix(parent);
    if (!(flags & 0x80000000)) matrix = Compose(matrix, ReadMatrix(object + 0xC));
    const float x = std::bit_cast<float>(FlatRead32(object + 0xDC));
    const float y = std::bit_cast<float>(FlatRead32(object + 0xE0));
    const float z = std::bit_cast<float>(FlatRead32(object + 0xE4));
    for (uint32_t row = 0; row < 12; row += 4) {
        matrix[row] *= x;
        matrix[row + 1] *= y;
        matrix[row + 2] *= z;
    }
    uint32_t attr = x != y || y != z ? 0u : (x == 1.f ? 0xF0000000u : 0x30000000u);
    if (root) attr |= 0x50000000;
    if (flags & 0x100) attr |= 0x08000000;
    WriteMatrix(object + 0x3C, matrix);
    WriteMatrix(world, matrix);
    FlatWrite32(attributes, attr);
    FlatWrite32(object + 0x104, FlatRead32(object + 0x104) & ~1u);
    return true;
}

// scnmdlsimple calc_view (0x80071160, also inlined in 0x800714b0)
bool Calculate(uint32_t object, uint32_t camera) {
    using namespace MemoryInline;
    static const bool stock = std::getenv("MKW100_TEST_KEEP_VIEW") != nullptr;
    if (stock || !camera || !KartBatch::CpuResource(FlatRead32(object + 0xE8)) ||
        (FlatRead32(object + 0xD4) && (FlatRead16(object + 0xDA) & 4))) return false;

    const uint32_t slots = FlatRead8(object + 0x100), count = FlatRead16(object + 0x102);
    const uint32_t world = FlatRead32(object + 0xEC), attributes = FlatRead32(object + 0xF0);
    const uint32_t position = FlatRead32(object + 0xF4), normal = FlatRead32(object + 0xF8);
    const uint32_t texture = FlatRead32(object + 0xFC);
    if (!slots || !count || !world || !attributes || !position) return false;
    // a billboard changes its children's transforms too. leave the whole palette to the guest.
    for (uint32_t i = 0; i < count; ++i)
        if (FlatRead32(attributes + i * 4) & 0xFF) return false;

    const uint32_t slot = (FlatRead8(object + 0x101) + 1u) % slots;
    FlatWrite8(object + 0x101, static_cast<uint8_t>(slot));
    const Matrix view = ReadMatrix(camera);
    WriteMatrix(object + 0x6C, Compose(view, ReadMatrix(object + 0x3C)));
    const uint32_t offset34 = slot * ((count * 48 + 31) & ~31u);
    const uint32_t offset33 = slot * ((count * 36 + 31) & ~31u);
    for (uint32_t i = 0; i < count; ++i) {
        Matrix matrix = Compose(view, ReadMatrix(world + i * 48));
        WriteMatrix(position + offset34 + i * 48, matrix);
        if (!normal) continue;
        if (!(FlatRead32(attributes + i * 4) & 0x20000000)) matrix = InverseTranspose(matrix);
        const uint32_t dst = normal + offset33 + i * 36;
        for (uint32_t row = 0; row < 3; ++row)
            for (uint32_t c = 0; c < 3; ++c)
                FlatWrite32(dst + row * 12 + c * 4, std::bit_cast<uint32_t>(matrix[row * 4 + c]));
        if (texture) {
            matrix[3] = matrix[7] = matrix[11] = 0.f;
            WriteMatrix(texture + offset34 + i * 48, matrix);
        }
    }
    return true;
}
} // namespace KartView

// nw4r::g3d::ScnMdlSimple::G3dProc(this, task, param, info). ScnMdl's (0x80074770) has its wrapper in race_heap.cpp.
extern "C" void LightPool_SimpleG3dProc_800714b0(CpuContext* ctx) {
    const auto next = MKW_GUEST_NEXT(800714B0);
    if (KartBatch::Draw(ctx, true, next)) return;
    const LightPool::Drawing drawing(ctx->gpr[3], ctx->gpr[4]);
    next(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x800714B0, LightPool_SimpleG3dProc_800714b0, "LightPool_SimpleG3dProc_800714b0");

// nw4r::g3d::G3DState::LoadLightSet(light set, ...), called for each material as it is loaded (0x80064B30); -1: none.
extern "C" void LightPool_LoadLightSet_80063fe0(CpuContext* ctx) {
    if (t_drawLight != 0 && int32_t(ctx->gpr[3]) >= 0) ctx->gpr[3] = Memory::Read8(t_drawLight + kLightSet);
    MKW_GUEST_NEXT(80063FE0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80063FE0, LightPool_LoadLightSet_80063fe0, "LightPool_LoadLightSet_80063fe0");

// LightMgrHolderRace::__dt: menus follow, with other models at the same addresses.
extern "C" void LightPool_Destroy_80561ec0(CpuContext* ctx) {
    LightForgetAll();
    MKW_GUEST_NEXT(80561EC0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561EC0, LightPool_Destroy_80561ec0, "LightPool_Destroy_80561ec0");
extern "C" void LightPool_MenuCtor_80561b18(CpuContext* ctx) {
    LightForgetAll();
    MKW_GUEST_NEXT(80561B18)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561B18, LightPool_MenuCtor_80561b18, "LightPool_MenuCtor_80561b18");

// Kart::Player::Init: takes two lights, then loads the kart's models with the first.
extern "C" void LightPool_KartInit_8058e22c(CpuContext* ctx) {
    g_kartInit = LightPlayers() > kLightPoolKarts;
    g_kartInitLights = g_kartInitOwn = 0;
    if (g_kartInit) ++g_lightKarts;
    MKW_GUEST_NEXT(8058E22C)(ctx);
    g_kartInit = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x8058E22C, LightPool_KartInit_8058e22c, "LightPool_KartInit_8058e22c");

// ModelDirector::SetLight(this, light): notes the models of a light of ours.
extern "C" void LightPool_SetLight_8055f2b4(CpuContext* ctx) {
    if (LightPlayers() > kLightPoolKarts) LightNoteModel(ctx->gpr[3], ctx->gpr[4]);
    MKW_GUEST_NEXT(8055F2B4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8055F2B4, LightPool_SetLight_8055f2b4, "LightPool_SetLight_8055f2b4");

// LightMgrHolder::__ct (race and menu): a new pool, so no light is shared yet.
extern "C" void LightMgrHolder_Ctor_80561688(CpuContext* ctx) {
    g_sharedLights.clear();
    g_nextShared = 0;
    g_realKartLights.clear();
    LightForgetAll();
    g_lightTemplate = g_lightKarts = 0;
    std::fill(std::begin(g_numberLightSet), std::end(g_numberLightSet), false);
    MKW_GUEST_NEXT(80561688)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561688, LightMgrHolder_Ctor_80561688, "LightMgrHolder_Ctor_80561688");

// LightMgrHolder::AcquireLight(this): the first free Light, or null.
extern "C" void LightMgrHolder_AcquireLight_80561398(CpuContext* ctx) {
    const uint32_t holder = ctx->gpr[3];
    const bool forKart = g_kartInit && g_kartInitLights < 2;
    if (forKart) ++g_kartInitLights;
    const bool ours = forKart && g_lightKarts > kLightKeepKarts;
    if (ours && g_lightTemplate != 0) {
        if (g_kartInitOwn == 0) g_kartInitOwn = LightOfOurOwn(ctx);  // both of the kart's
        if (g_kartInitOwn != 0) {
            ctx->gpr[3] = g_kartInitOwn;
            return;
        }
    }
    MKW_GUEST_NEXT(80561398)(ctx);
    if (forKart && ctx->gpr[3] != 0) g_realKartLights.insert(ctx->gpr[3]);
    if (ours && g_lightTemplate == 0 && ctx->gpr[3] != 0) {
        const uint32_t first = ctx->gpr[3];
        bool enough = true;
        for (uint32_t& light : g_numberLights) {
            ctx->gpr[3] = holder;
            MKW_GUEST_NEXT(80561398)(ctx);
            light = ctx->gpr[3];
            if (light == 0) enough = false;
            else g_realKartLights.insert(light);
        }
        ctx->gpr[3] = first;
        if (enough) {
            g_lightTemplate = first;
            if (const uint32_t light = LightOfOurOwn(ctx); light != 0) ctx->gpr[3] = g_kartInitOwn = light;
        }
        RT_LOGF("light-pool", "%u racers: past the first %u %s\n", LightPlayers(), kLightKeepKarts,
                enough ? "every kart has a light of its own" : "karts share lights, the pool is too small");
    }
    if (ctx->gpr[3] != 0 || !ManyPlayers()) {
        return;
    }
    const uint32_t count = Memory::Read16(holder + kAcquiredCount);
    if (count == 0) {
        return;
    }
    const uint32_t offset = Memory::Read16(holder + kAcquiredLinkOffset);
    uint32_t light = Memory::Read32(holder + kAcquiredHead);
    std::vector<uint32_t> all, free;  // free: not a kart's
    for (; light != 0 && all.size() < count; light = Memory::Read32(light + offset + kLinkNext)) {
        all.push_back(light);
        if (!g_realKartLights.contains(light)) free.push_back(light);
    }
    const std::vector<uint32_t>& from = free.empty() ? all : free;
    light = from.empty() ? 0 : from[g_nextShared++ % from.size()];
    if (light != 0) {
        ++g_sharedLights[light];
    }
    ctx->gpr[3] = light;
}
REGISTER_NATIVE_WRAPPER_AS(0x80561398, LightMgrHolder_AcquireLight_80561398, "LightMgrHolder_AcquireLight_80561398");

// LightMgrHolder::ReleaseLight(this, light)
extern "C" void LightMgrHolder_ReleaseLight_80561404(CpuContext* ctx) {
    {
        const std::lock_guard lock(g_ownLightsLock);
        if (g_ownLights.contains(ctx->gpr[4])) return;
    }
    const auto shared = g_sharedLights.find(ctx->gpr[4]);
    if (shared != g_sharedLights.end()) {
        if (--shared->second == 0) {
            g_sharedLights.erase(shared);
        }
        return;
    }
    MKW_GUEST_NEXT(80561404)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80561404, LightMgrHolder_ReleaseLight_80561404, "LightMgrHolder_ReleaseLight_80561404");
