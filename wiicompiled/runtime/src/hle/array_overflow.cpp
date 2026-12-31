// mkw100 shadow windows for per-player arrays in singletons: the helpers behind the translator's
// rewritten scale and step sites, and the creation hooks that set the windows up.
// Layout and rationale: runtime/include/guest_abi/array_overflow.h.

#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/rr_versions.h"
#include "guest_abi/wide_bytes.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"

#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>

namespace ArrayOverflow {

const ArrayClass& Class(uint32_t id) {
    if (id == 0 || id > std::size(kClasses)) {
        throw std::runtime_error("mkw100 array overflow: unknown class id " + std::to_string(id));
    }
    return kClasses[id - 1];
}

uint32_t Instance(const ArrayClass& c) {
    if (c.member == kStaticObject) {
        // A static object in Retro Rewind's module (rr_racer_state) moves with the build.
        return RrVersions::Map(c.instanceGlobal);
    }
    const uint32_t singleton = Memory::Read32(c.instanceGlobal);
    if (c.member < 0 || singleton == 0) {
        return singleton;
    }
    return Memory::Read32(singleton + static_cast<uint32_t>(c.member));
}

void InitWindows(const ArrayClass& c, CpuContext* ctx) {
    const uint32_t begin = ClassBase(c.id);
    const uint32_t end = begin + (PlayerSlots::Capacity() - kInlineSlots) * c.window();
    for (uint32_t address = begin; address < end; address += 4) {
        Memory::Write32(address, 0);
    }
    if (c.elementCtor == 0) {
        return;
    }
    for (const uint32_t array : c.ctorArrays) {
        if (array == kNoArray) {
            continue;
        }
        for (uint32_t index = kInlineSlots; index < PlayerSlots::Capacity(); ++index) {
            ctx->gpr[3] = Window(c, index) + array;
            InvokeIndirectCpu(c.elementCtor, ctx);
        }
    }
}

uint32_t ElementIndex(const ArrayClass& c, uint32_t pointer, uint32_t origin, uint32_t stride) {
    const uint32_t instance = Instance(c);
    if (instance == 0) {
        return kNoArray;
    }
    const uint32_t inlineOffset = pointer - instance - origin;
    if (inlineOffset < kInlineSlots * stride && inlineOffset % stride == 0) {
        return inlineOffset / stride;
    }
    // Element i >= 12 of the array at `origin` sits at Window(c, i) + origin (MKW100_IndexScaled).
    const uint32_t windowOffset = pointer - (Window(c, kInlineSlots) + origin);
    if (windowOffset < kWindows * c.window() && windowOffset % c.window() == 0) {
        return kInlineSlots + windowOffset / c.window();
    }
    return kNoArray;
}

} // namespace ArrayOverflow

using namespace ArrayOverflow;

namespace {

// Wraps a createInstance: when it creates the singleton, set up every class rooted at its global.
void CreateInstanceHook(CpuContext* ctx, uint32_t global, void (*next)(CpuContext*)) {
    const uint32_t before = Memory::Read32(global);
    next(ctx);
    if (before != 0 || Memory::Read32(global) == 0) {
        return;
    }
    CpuContext saved = *ctx;
    for (const ArrayClass& c : kClasses) {
        if (c.instanceGlobal == global) {
            InitWindows(c, ctx);
        }
    }
    *ctx = saved;
}

// Wraps the constructor of a class whose sites include it (array-classes.tsv ctor column): the
// game stores the instance in the global only after the constructor returns, so publish it first
// for the helpers to recognize, and set up the windows before the constructor writes them.
void ConstructorHook(CpuContext* ctx, uint32_t classId, void (*next)(CpuContext*)) {
    const ArrayClass& c = Class(classId);
    Memory::Write32(c.instanceGlobal, ctx->gpr[3]);
    CpuContext saved = *ctx;
    InitWindows(c, ctx);
    *ctx = saved;
    next(ctx);
}

} // namespace

extern "C" uint32_t MKW100_IndexScaled(uint32_t scaled, uint32_t classId, uint32_t stride) {
    const uint32_t index = scaled / stride;
    // Out-of-range indices keep the original arithmetic, whatever they meant.
    if (index < kInlineSlots || index >= kMaxPlayers) {
        return scaled;
    }
    const ArrayClass& c = Class(classId);
    const uint32_t instance = Instance(c);
    if (instance == 0) {
        return scaled;
    }
    return Window(c, index) - instance;
}

extern "C" uint32_t MKW100_IndexedBase(uint32_t base, uint32_t offset, uint32_t table, uint32_t size,
                                       uint32_t shadow) {
    if (base != table || offset < kInlineSlots * size || offset >= kMaxPlayers * size) {
        return base;
    }
    return shadow - kInlineSlots * size;
}

extern "C" uint32_t MKW100_ObjectArrayAdd(uint32_t object, uint32_t scaled, uint32_t stride, uint32_t offset,
                                          uint32_t shadow) {
    if (stride == 0 || scaled < kInlineSlots * stride || scaled >= kMaxPlayers * stride) {
        return object + scaled;
    }
    if (shadow == kFlagSink) return shadow + scaled - offset;  // also from several threads at once
    // One shadow table per object, up to 8 per shadow base (0x1000 apart, 0x4000 in kObjectShadowBase), given out in turn per
    // base; objects are rebuilt each race, often at the same address, which then keeps its table.
    // A base used by one static table (Item Fever) always gives slot 0, the layout its `index`
    // sites use.
    struct Base { uint32_t shadow = 0, next = 0; uint32_t objects[8] = {}; };
    static Base bases[48];
    Base* base = nullptr;
    for (Base& b : bases) {
        if (b.shadow == shadow || b.shadow == 0) { base = &b; break; }
    }
    if (base == nullptr) return object + scaled;  // more bases than slots: leave the address alone
    base->shadow = shadow;
    uint32_t slot = 8;
    for (uint32_t k = 0; k < 8; ++k) {
        if (base->objects[k] == object) slot = k;
    }
    if (slot == 8) {
        slot = base->next++ % 8;
        base->objects[slot] = object;
    }
    const uint32_t spacing = shadow - kObjectShadowBase < kObjectShadowSize ? kObjectTableSpacing : 0x1000;
    return shadow + slot * spacing + (scaled - kInlineSlots * stride) - offset;
}

extern "C" uint32_t MKW100_RacerByte(uint32_t value) {
    // Past 255 racers a wbyte load hands over the whole value (guest_abi/wide_bytes.h).
    if (WideBytes::Enabled() && value - 0x100u < WideBytes::kLimit - 0x100u) return value;
    const uint32_t byte = value & 0xFF;
    return byte == 0xFF ? 0xFFFFFFFF : byte;
}

extern "C" uint32_t MKW100_TraceSignedByte(uint32_t value, uint32_t address) {
    const int32_t signedValue = static_cast<int32_t>(value);
    if (signedValue >= -1) {
        return value;
    }
    struct Seen { uint32_t count = 0; int32_t low = 0, high = -128; };
    static std::mutex mutex;
    static std::map<uint32_t, Seen> sites;
    static const char* const path = std::getenv("MKW100_TRACE_SBYTE");
    if (path == nullptr) {
        return value;
    }
    const std::lock_guard lock(mutex);
    Seen& seen = sites[address];
    const bool changed = seen.count == 0 || signedValue < seen.low || signedValue > seen.high;
    ++seen.count;
    seen.low = std::min(seen.low, signedValue);
    seen.high = std::max(seen.high, signedValue);
    // Rewritten whenever a site or its range is new (rare), so a crash keeps the list so far.
    if (changed) {
        if (std::FILE* file = std::fopen(path, "w")) {
            for (const auto& [site, s] : sites) {
                std::fprintf(file, "0x%08X %d %d %u\n", site, s.low, s.high, s.count);
            }
            std::fclose(file);
        }
    }
    return value;
}

namespace {
struct ByteSite { uint8_t max = 0; uint8_t flags = 0; uint16_t pad = 0; uint32_t buckets = 0, ff = 0, count = 0; };
constexpr uint32_t kByteTraceBase = 0x80000000u, kByteTraceSize = 0x00900000u;
ByteSite* g_byteSites = nullptr;
const char* g_byteTracePath = nullptr;

void WriteByteTrace() {
    if (g_byteSites == nullptr || g_byteTracePath == nullptr) return;
    std::FILE* file = std::fopen(g_byteTracePath, "w");
    if (file == nullptr) return;
    for (uint32_t i = 0; i < kByteTraceSize / 4; ++i) {
        const ByteSite& s = g_byteSites[i];
        if (s.count == 0) continue;
        std::fprintf(file, "0x%08X %c %u %08X %u %u\n", kByteTraceBase + i * 4, (s.flags & 1) ? 'S' : 'L', s.max,
                     s.buckets, s.ff, s.count);
    }
    std::fclose(file);
}
}  // namespace

extern "C" uint32_t MKW100_TraceByte(uint32_t value, uint32_t address) {
    static const bool enabled = [] {
        g_byteTracePath = std::getenv("MKW100_TRACE_UBYTE");
        if (g_byteTracePath == nullptr) return false;
        g_byteSites = static_cast<ByteSite*>(std::calloc(kByteTraceSize / 4, sizeof(ByteSite)));
        std::atexit(WriteByteTrace);
        return g_byteSites != nullptr;
    }();
    if (!enabled) return value;
    const uint32_t site = address & ~3u;
    if (site - kByteTraceBase >= kByteTraceSize) return value;
    ByteSite& s = g_byteSites[(site - kByteTraceBase) / 4];
    const uint32_t byte = value & 0xFF;
    s.flags |= (address & 1) ? 1 : 0;
    ++s.count;
    if (byte == 0xFF) ++s.ff;
    else if (byte > s.max) s.max = static_cast<uint8_t>(byte);
    s.buckets |= 1u << (byte >> 3);
    // Racy by design (diagnostics); written every 2^24 calls so a crash or kill keeps the data.
    static uint32_t calls = 0;
    if ((++calls & 0xFFFFFF) == 0) WriteByteTrace();
    return value;
}

extern "C" uint32_t MKW100_IndexedAdd(uint32_t a, uint32_t b, uint32_t table, uint32_t size, uint32_t shadow) {
    if (a == table && b >= kInlineSlots * size && b < kMaxPlayers * size) {
        return shadow + (b - kInlineSlots * size);
    }
    if (b == table && a >= kInlineSlots * size && a < kMaxPlayers * size) {
        return shadow + (a - kInlineSlots * size);
    }
    return a + b;
}

extern "C" uint32_t MKW100_IndexedRestore(uint32_t base, uint32_t table, uint32_t size, uint32_t shadow) {
    return base == shadow - kInlineSlots * size ? table : base;
}

extern "C" uint32_t MKW100_ArrayStep(uint32_t pointer, uint32_t classId, uint32_t stride, uint32_t origin) {
    const ArrayClass& c = Class(classId);
    const uint32_t instance = Instance(c);
    if (instance != 0 && pointer == instance + origin + (kInlineSlots - 1) * stride) {
        return Window(c, kInlineSlots) + origin;
    }
    // Inside window k (pointer == Window(12 + k) + origin): move to window k + 1. One past the
    // last window stays inside the class span; the loop bound stops there.
    const uint32_t relative = pointer - origin - Window(c, kInlineSlots);
    if (relative % c.window() == 0 && relative / c.window() < kWindows) {
        return pointer + c.window();
    }
    return pointer + stride;
}

// AI::Manager::createInstance allocates 0x9C bytes and constructs, allocating the member objects.
extern "C" void AIManager_CreateInstance_80738e50(CpuContext* ctx) {
    CreateInstanceHook(ctx, Class(1).instanceGlobal, MKW_GUEST_NEXT(80738E50));
}
REGISTER_NATIVE_WRAPPER_AS(0x80738E50, AIManager_CreateInstance_80738e50, "AIManager_CreateInstance_80738e50");

// Input::Manager::CreateInstance allocates 0x415C bytes and constructs.
extern "C" void InputManager_CreateInstance_8052313c(CpuContext* ctx) {
    CreateInstanceHook(ctx, Class(5).instanceGlobal, MKW_GUEST_NEXT(8052313C));
}
REGISTER_NATIVE_WRAPPER_AS(0x8052313C, InputManager_CreateInstance_8052313c, "InputManager_CreateInstance_8052313c");

// Item::Manager::__ct; Item::Manager::CreateInstance (0x80799138) stores the same pointer after it.
extern "C" void ItemManager_Ctor_807992d8(CpuContext* ctx) {
    ConstructorHook(ctx, 6, MKW_GUEST_NEXT(807992D8));
}
REGISTER_NATIVE_WRAPPER_AS(0x807992D8, ItemManager_Ctor_807992d8, "ItemManager_Ctor_807992d8");

// Item::GessoMgr::CreateInstance allocates 0x54 bytes and constructs.
extern "C" void GessoMgr_CreateInstance_807a8f04(CpuContext* ctx) {
    CreateInstanceHook(ctx, Class(7).instanceGlobal, MKW_GUEST_NEXT(807A8F04));
}
REGISTER_NATIVE_WRAPPER_AS(0x807A8F04, GessoMgr_CreateInstance_807a8f04, "GessoMgr_CreateInstance_807a8f04");

// ArchiveMgr::CreateInstance allocates 0x61C bytes and constructs; the game creates it once, at
// boot, and never destroys it.
extern "C" void ArchiveMgr_CreateInstance_8053fc4c(CpuContext* ctx) {
    CreateInstanceHook(ctx, Class(9).instanceGlobal, MKW_GUEST_NEXT(8053FC4C));
}
REGISTER_NATIVE_WRAPPER_AS(0x8053FC4C, ArchiveMgr_CreateInstance_8053fc4c, "ArchiveMgr_CreateInstance_8053fc4c");

// Item::GessoMgr::ApplyBlooper starts by clearing ink[0..11] with 12 unrolled stores; clear the
// windows of elements 12+ as well (a previous Blooper's ink would stay otherwise). Afterwards
// places 13-16, which its strength formula leaves at 0, are inked (blooper_places.cpp).
void BlooperInkMidPlaces(CpuContext* ctx, uint32_t mgr);
extern "C" void GessoMgr_ApplyBlooper_807a972c(CpuContext* ctx) {
    const ArrayClass& c = Class(7);
    for (uint32_t index = kInlineSlots; index < PlayerSlots::Capacity(); ++index) {
        Memory::Write32(Window(c, index) + c.arraysBegin, 0);
    }
    const uint32_t mgr = ctx->gpr[3];
    MKW_GUEST_NEXT(807A972C)(ctx);
    BlooperInkMidPlaces(ctx, mgr);
}
REGISTER_NATIVE_WRAPPER_AS(0x807A972C, GessoMgr_ApplyBlooper_807a972c, "GessoMgr_ApplyBlooper_807a972c");

namespace {

// character_actors (class 12): table[racer][3] at 0x3F58 and actors[racer] at 0x3FEC.
constexpr uint32_t kActorTable = 0x3F58;
constexpr uint32_t kActorTableWords = 3;
constexpr uint32_t kActors = 0x3FEC;

void ClearCharacterActors() {
    const ArrayClass& c = Class(12);
    for (uint32_t index = kInlineSlots; index < PlayerSlots::Capacity(); ++index) {
        Memory::Write32(Window(c, index) + kActors, 0);
    }
}

} // namespace

// The race audio manager's init (0x8086817C) runs inside its createInstance (0x80867CB8), before
// the game stores the manager in 0x809C4740, and again from 0x80867F0C. It fills table[0..11] with
// -1 and clears actors[0..11] (through 0x808683E0); do the same for racers 12+.
extern "C" void CharacterActors_Init_8086817c(CpuContext* ctx) {
    const ArrayClass& c = Class(12);
    for (uint32_t index = kInlineSlots; index < PlayerSlots::Capacity(); ++index) {
        for (uint32_t word = 0; word < kActorTableWords; ++word) {
            Memory::Write32(Window(c, index) + kActorTable + word * 4, 0xFFFFFFFF);
        }
    }
    ClearCharacterActors();
    MKW_GUEST_NEXT(8086817C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8086817C, CharacterActors_Init_8086817c, "CharacterActors_Init_8086817c");

// 0x808683E0 (the init's reset, also called from 0x80710A00) and 0x80868554 (from 0x80710BAC)
// clear actors[0..11] with 12 unrolled stores; clear racers 12+ as well.
extern "C" void CharacterActors_Reset_808683e0(CpuContext* ctx) {
    ClearCharacterActors();
    MKW_GUEST_NEXT(808683E0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x808683E0, CharacterActors_Reset_808683e0, "CharacterActors_Reset_808683e0");

extern "C" void CharacterActors_Clear_80868554(CpuContext* ctx) {
    ClearCharacterActors();
    MKW_GUEST_NEXT(80868554)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80868554, CharacterActors_Clear_80868554, "CharacterActors_Clear_80868554");
