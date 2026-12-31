// mkw100: caps the audio sources one sort pass sees, so more than 12 players fit its stack buckets.
//
// 0x80712B58 (called from Audio::RaceMgr::Calc) walks the source list at this+0x78 and copies each
// source into a {source, distance} stack array by its type (+0xC), then sorts each array by
// distance. The arrays are sized for 12 players: type 7 holds 10, type 4 and types 5/6 hold 12,
// type 3 holds 60, types 0-2 hold 300. A 50-player balloon battle overfilled one and wrote over the
// saved registers of the callers (crash returning into Audio::RaceMgr::Calc). Sources past a
// bucket's capacity are unlinked for the call, in list order, and linked back afterwards; with 12
// or fewer players nothing is ever unlinked. Nearest-first selection over the dropped ones would
// need the distance pass natively; list order is the simplification.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "local_vs.h"
#include "runtime_log.h"
#include "sound_ahead.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

void FarCpu_UpdateSoundActors(CpuContext* ctx, uint32_t list, bool scenery, std::vector<uint32_t>& sources);

namespace {

constexpr uint32_t kSkipActors = 0x70;
constexpr uint8_t kNativeActors = 2;

// nw4r::ut::List: {head, tail, u16 count, u16 link offset}; ut::Link at object+offset: {prev, next}.
constexpr uint32_t kSourceList = 0x78;
constexpr uint32_t kSourceType = 0xC;

uint32_t BucketCapacity(uint32_t type) {
    switch (type) {
    case 7: return 10;
    case 4: return 12;
    case 5: case 6: return 12;
    case 3: return 60;
    default: return type <= 2 ? 300 : UINT32_MAX;
    }
}

uint32_t BucketOf(uint32_t type) { return type == 6 ? 5 : (type <= 2 ? 0 : type); }

struct Unlinked {
    uint32_t obj;
    uint32_t prev;  // object it followed (0 = was the head)
};

// the guest alternates scenery and race sources, but held sounds need updates on both ticks.
void SortLargeRaceSources(CpuContext* ctx, uint32_t list) {
    using namespace MemoryInline;
    const uint32_t mgr = ctx->gpr[3];
    const bool scenery = FlatRead8(mgr + 0x174) != 0;
    std::vector<uint32_t> sources;
    sources.reserve(scenery ? 300 : 128);
    FarCpu_UpdateSoundActors(ctx, list, scenery, sources);

    // 80704b7c tests shells before adding them to the item bucket. keep the closest
    // in the same manhattan metric as the guest when more than sixty are live.
    struct Shell { uint32_t obj; float distance; };
    std::vector<Shell> shells;
    uint32_t counts[8] = {};
    size_t kept = 0;
    for (uint32_t obj : sources) {
        const uint32_t type = FlatRead32(obj + kSourceType);
        if (type == 3) {
            const uint32_t id = FlatRead16(obj + 8);
            if (id > 1 && id != 9) continue;
            const uint32_t item = FlatRead32(obj + 4);
            if ((FlatRead32(item + 0x7C) & 0x40) || !(FlatRead32(item + 0x78) & 2)) continue;
            float distance = 0;
            for (uint32_t i = 0; i < 12; i += 4)
                distance += std::abs(FlatReadFloat32(mgr + 0x144 + i) - FlatReadFloat32(obj - 0x28 + i));
            shells.push_back({obj, distance});
        } else if (type < 8 && ++counts[BucketOf(type)] <= BucketCapacity(type)) {
            sources[kept++] = obj;
        }
    }
    const size_t limit = std::min<size_t>(shells.size(), BucketCapacity(3));
    if (limit < shells.size()) {
        std::nth_element(shells.begin(), shells.begin() + limit, shells.end(),
                         [](const Shell& a, const Shell& b) { return a.distance < b.distance; });
        for (size_t i = limit; i < shells.size(); ++i) FlatWrite8(shells[i].obj + 0x1D, 1);
    }
    for (size_t i = 0; i < limit; ++i) sources[kept++] = shells[i].obj;

    // list_getnext only reads head and next. let the guest sort the compact chain
    // and run its usual reset callbacks when a source becomes audible again.
    const uint32_t next = FlatRead16(list + 0xA) + 4;
    struct ForwardLinks {
        struct Link { uint32_t addr, old; };
        std::vector<Link> links;
        void Set(uint32_t addr, uint32_t value) {
            if (const uint32_t old = MemoryInline::FlatRead32(addr); old != value) {
                links.push_back({addr, old});
                MemoryInline::FlatWrite32(addr, value);
            }
        }
        ~ForwardLinks() {
            for (const Link& link : links) MemoryInline::FlatWrite32(link.addr, link.old);
        }
    } saved;
    saved.links.reserve(kept + 1);
    uint32_t link = list;
    for (size_t i = 0; i < kept; ++i) {
        saved.Set(link, sources[i]);
        link = sources[i] + next;
    }
    saved.Set(link, 0);
    MKW_GUEST_NEXT(80712B58)(ctx);
}

} // namespace

// race mgr sets +0x70 to 0 or 1. between the matrix and sort calls it only
// checks this byte to decide whether to run its inlined actor loop.
extern "C" void AudioPlayerMatrix_80711198(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    MKW_GUEST_NEXT(80711198)(ctx);
    static const bool fast = [] {
        const char* value = std::getenv("MKW100_TEST_FAST_AUDIO");
        return !value || std::atoi(value) != 0;
    }();
    if (fast && !Memory::Read8(mgr + kSkipActors) && LocalVs::LargeField())
        Memory::Write8(mgr + kSkipActors, kNativeActors);
}
REGISTER_NATIVE_WRAPPER_AS(0x80711198, AudioPlayerMatrix_80711198, "AudioPlayerMatrix_80711198");

extern "C" void AudioSourceSort_80712b58(CpuContext* ctx) {
    const uint32_t list = ctx->gpr[3] + kSourceList;
    if (Memory::Read8(ctx->gpr[3] + kSkipActors) == kNativeActors) {
        Memory::Write8(ctx->gpr[3] + kSkipActors, 0);
        SortLargeRaceSources(ctx, list);
        return;
    }
    const uint32_t off = Memory::Read16(list + 0xA);
    uint32_t counts[8] = {};
    std::vector<Unlinked> removed;
    uint32_t prevKept = 0;
    uint32_t place = 0;
    for (uint32_t obj = Memory::Read32(list); obj != 0;) {
        SoundAhead::Source(place++, obj, off);
        const uint32_t next = Memory::Read32(obj + off + 4);
        const uint32_t type = Memory::Read32(obj + kSourceType);
        const uint32_t b = BucketOf(type);
        if (b < 8 && ++counts[b] > BucketCapacity(type)) {
            const uint32_t prev = Memory::Read32(obj + off);
            if (prev != 0) Memory::Write32(prev + off + 4, next); else Memory::Write32(list, next);
            if (next != 0) Memory::Write32(next + off, prev); else Memory::Write32(list + 4, prev);
            Memory::Write16(list + 8, Memory::Read16(list + 8) - 1);
            removed.push_back({obj, prevKept});
        } else {
            prevKept = obj;
        }
        obj = next;
    }
    MKW_GUEST_NEXT(80712B58)(ctx);
    // Back in reverse so each prev is in the list again (removed ones never precede each other's
    // anchors: an anchor is always a kept object or the head).
    for (auto it = removed.rbegin(); it != removed.rend(); ++it) {
        const uint32_t obj = it->obj;
        const uint32_t next = it->prev != 0 ? Memory::Read32(it->prev + off + 4) : Memory::Read32(list);
        Memory::Write32(obj + off, it->prev);
        Memory::Write32(obj + off + 4, next);
        if (it->prev != 0) Memory::Write32(it->prev + off + 4, obj); else Memory::Write32(list, obj);
        if (next != 0) Memory::Write32(next + off, obj); else Memory::Write32(list + 4, obj);
        Memory::Write16(list + 8, Memory::Read16(list + 8) + 1);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80712B58, AudioSourceSort_80712b58, "AudioSourceSort_80712b58");

// __AXDepopFadeMain(int32 left over, uint32* start, uint16* delta), once per 3 ms and output: a sound that is cut off leaves its last
// level behind (__AXDepopVoice adds it up), which fades by at most 20 a sample so that nothing clicks. With thousands of karts the
// leftovers can come faster than that, and the output then sticks to its end: Baby Park with 10,240 racers was silent for 2 seconds
// (25.12.2026). Past what a few sounds leave, it fades by an eighth each time instead, and never starts above the loudest level.
extern "C" void AudioDepopFade_80126e3c(CpuContext* ctx) {
    constexpr int32_t kUsual = 0x4000, kLoudest = 0x7FFF, kPiled = 200000;
    const int32_t left = int32_t(Memory::Read32(ctx->gpr[3]));
    const int32_t size = left < 0 ? (left == INT32_MIN ? INT32_MAX : -left) : left;
    static uint32_t piled = 0;
    if (size >= kPiled && (piled++ & (piled - 1)) == 0) RT_LOGF("ax", "cut-off sounds left %d behind (%u times so far)\n", left, piled);
    if (size <= kUsual) { MKW_GUEST_NEXT(80126E3C)(ctx); return; }
    const int32_t start = std::clamp(left, -kLoudest, kLoudest), step = start / (96 * 8);
    Memory::Write32(ctx->gpr[4], uint32_t(start));
    Memory::Write16(ctx->gpr[5], uint16_t(int16_t(-step)));
    Memory::Write32(ctx->gpr[3], uint32_t(start - step * 96));
}
REGISTER_NATIVE_WRAPPER_AS(0x80126E3C, AudioDepopFade_80126e3c, "AudioDepopFade_80126e3c");
