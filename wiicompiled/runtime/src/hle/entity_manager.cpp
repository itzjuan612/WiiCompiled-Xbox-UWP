// mkw100: EntityManager (Kinoko's BoxColManager) past 256 entities.
//
// The game's spatial index for everything with dynamic collision (karts, items on the track,
// course objects) holds 256 units: its sweep-and-prune points store unit and point numbers in
// bytes, and InsertEntity returns null once 256 are in. A unit that did not fit has no collision
// at all, so with many racers (more so with Item Fever's item rain) karts drove through each other
// and through items on the ground. Every function that touches the points is run natively here
// with int indices and kMaxUnits units; the algorithm is the game's (ported from Kinoko,
// https://github.com/vabold/Kinoko, MIT, source/game/field/BoxColManager.cc), so the order of
// search results, and with it every race up to 256 units, is unchanged.
//
// The guest object keeps the fields other code reads: the unit pool and search results move to
// kPool / kResults (pointers +0x18 / +0x1C); the count, maxID, the search cache and the four
// iterators (+0x428..+0x434) stay where they were and keep their meaning, because Pulsar packs
// read and write them too (Retro Rewind replaces UpdateIndexes, 0x80785F2C, with its own that
// reorders the results and sets the iterators). An iterator is a result index, 256 at its end as
// the game's callers test; past 256 results, result 256 itself is skipped so it cannot read as
// the end.
//
// Guest layout (EntityManager, from its constructor 0x807856E0):
//   +0x10 high points*  +0x14 low points*  +0x18 unit pool*  +0x1C search results*
//   +0x20 unit id free list [256]  +0x420 count  +0x424 next unit id
//   +0x428 kart / +0x42C item / +0x430 object / +0x434 drivable iterator  +0x438 maxID
//   +0x43C cache unit  +0x440 cache point  +0x44C cache radius  +0x450 cache flag
// Entity (unit, 0x20): +0 pos*  +4 radius  +8 range  +0xC flag  +0x10 user data
//   +0x14 s16 high point  +0x16 s16 low point  +0x18 xMax  +0x1C xMin
// Flags: 1 kart, 2 item, 4/8 object, 0x10 drivable object, 0x100 recalc every frame,
// 0x200 intangible, 0x400 active, 0x800 recalc once.
//
// Karts on several threads (kart_loops.cpp): the points and the units' boxes only change in Update, which runs outside the kart
// loops, and when a kart adds or removes a unit. So helper threads search the same index and keep only their results to themselves
// (Found); adding and removing waits until nobody searches (IndexUse).

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"
#include "kart_workers.h"
#include "local_vs.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <numeric>
#include <utility>
#include <mutex>
#include <vector>

// far_pairs.cpp, from 1,000 racers on: 1 by unit number for the karts that pass through others, null if the kart `unit` is not one.
const uint8_t* FarPairs_Units(uint32_t unit);
uint32_t FarPairs_Version();
void FarPairs_LeftOut(uint32_t pairs);
void FarPairs_NewRace();

namespace {

// The racers (about 3 units each), their items and the course objects. A unit's point numbers are
// s16 in the game; everything that reads them runs here, as u16.
constexpr uint32_t kMaxUnits = std::min<uint32_t>(8 * PlayerSlots::kMaxPlayers, 65000);
constexpr uint32_t kGameMaxUnits = 256;
constexpr uint32_t kUnitSize = 0x20;
constexpr uint32_t kPool = ArrayOverflow::kEntityUnits;      // kMaxUnits units
constexpr uint32_t kResults = kPool + kMaxUnits * kUnitSize;  // kMaxUnits unit pointers
static_assert(kResults + kMaxUnits * 4 <= kPool + ArrayOverflow::kNativeTablesPart);

constexpr uint32_t kHighPoints = 0x10, kLowPoints = 0x14, kUnitPool = 0x18, kUnitList = 0x1C;
constexpr uint32_t kCount = 0x420, kNextUnit = 0x424, kIterators = 0x428, kMaxId = 0x438;
constexpr uint32_t kCacheUnit = 0x43C, kCachePoint = 0x440, kCacheRadius = 0x44C, kCacheFlag = 0x450;

constexpr uint32_t kUPos = 0x0, kURadius = 0x4, kURange = 0x8, kUFlag = 0xC, kUData = 0x10;
constexpr uint32_t kUHigh = 0x14, kULow = 0x16, kUXMax = 0x18, kUXMin = 0x1C;

constexpr uint32_t kItemOwner = 0x6C;  // Item::Obj: u8 racer, kept wide past 255

constexpr uint32_t kFlagIntangible = 0x200, kFlagActive = 0x400;
constexpr uint32_t kFlagRecalc = 0x100, kFlagRecalcOnce = 0x800;
constexpr uint32_t kIteratorFlags[4] = {0x1, 0x2, 0xC, 0x10};  // kart, item, object, drivable

bool g_parallelFloors = false;

struct HighPoint { float z; int lowPoint; int minLowPoint; };
struct LowPoint { float z; int highPoint; int unitId; };

struct Manager {
    uint32_t guest = 0;
    uint32_t origPool = 0, origList = 0;  // the game's own allocations, given back before its dtor
    std::vector<HighPoint> high;
    std::vector<LowPoint> low;
    std::vector<int> unitIds;
    int count = 0, nextUnitId = 0, maxId = 0;
    bool overLogged = false;
    bool noPlace = false;  // a point's place is not a number: the points are not in order then
    MKW_SAVE_STATE_FIELDS(guest, origPool, origList, high, low, unitIds, count, nextUnitId, maxId, overLogged, noPlace)
};
Manager g_mgr;
MKW_SAVE_STATE(g_mgr);

// The low points, in their order, of all units but the karts that pass through others (FarPairs_Units). A search from such a kart looks
// only at these: it went past all the other karts of its stretch one by one before, which took most of a step from some thousand
// racers on, as both the karts and those next to each of them grow with the field.
std::atomic<uint32_t> g_indexVersion{1};  // counts the changes of the order
struct SolidPoints {
    std::vector<int> low;
    std::atomic<uint64_t> made{0};  // for which index and which karts
    std::mutex making;
};
SolidPoints g_solid, g_others;
MKW_SAVE_STATE_PART(.name = "entity order", .load = [] { ++g_indexVersion; });  // another order than the list was made for

// What a helper thread's last search found. Null: this thread is the game's, whose results live in the guest object.
struct Found {
    std::vector<uint32_t> units;
    int iterators[4] = {};
    float point[3] = {}, radius = -1.0f;  // the last sphere asked about, -1: none (the guest object's kCachePoint and so on)
    uint32_t flag = 0;
};
std::array<Found, 32> g_found;
thread_local Found* t_found = nullptr;

// Searches of a parallel kart loop against changes of the index: a search costs one store to a flag of its own thread.
struct alignas(64) Searching { std::atomic<bool> on{false}; };
std::array<Searching, 32> g_searching;
std::atomic<bool> g_changing{false};
struct IndexUse {
    explicit IndexUse(bool change) : thread(KartWorkers::CurrentThread()), change(change) {
        if (thread < 0) return;
        if (change) {
            while (g_changing.exchange(true)) KartWorkers::Relax();
            for (Searching& other : g_searching) while (other.on.load()) KartWorkers::Relax();
            return;
        }
        for (;;) {
            g_searching[size_t(thread)].on.store(true);  // seq_cst: either this thread sees the change or the change sees it
            if (!g_changing.load()) return;
            g_searching[size_t(thread)].on.store(false);
            while (g_changing.load()) KartWorkers::Relax();
        }
    }
    ~IndexUse() {
        if (thread < 0) return;
        if (change) g_changing.store(false);
        else g_searching[size_t(thread)].on.store(false, std::memory_order_release);
    }
    IndexUse(const IndexUse&) = delete;
    IndexUse& operator=(const IndexUse&) = delete;
    int thread;
    bool change;
};

// For a search (IndexUse), so that the index stays as it is meanwhile. The karts that pass through others change between the loops only.
const std::vector<int>& SolidLowPoints(const uint8_t* through) {
    const uint64_t now = uint64_t(FarPairs_Version()) << 32 | g_indexVersion.load(std::memory_order_relaxed);
    if (g_solid.made.load(std::memory_order_acquire) != now) {
        std::lock_guard lock(g_solid.making);
        if (g_solid.made.load(std::memory_order_relaxed) != now) {
            g_solid.low.clear();
            for (int i = 0; i < g_mgr.count; ++i) if (!through[g_mgr.low[size_t(i)].unitId]) g_solid.low.push_back(i);
            g_solid.made.store(now, std::memory_order_release);
        }
    }
    return g_solid.low;
}

// The same for all that are not karts, a few dozen among thousands of racers. What kind a unit is stays as it was added.
const std::vector<int>& OtherLowPoints() {
    const uint64_t now = g_indexVersion.load(std::memory_order_relaxed);
    if (g_others.made.load(std::memory_order_acquire) != now) {
        std::lock_guard lock(g_others.making);
        if (g_others.made.load(std::memory_order_relaxed) != now) {
            g_others.low.clear();
            for (int i = 0; i < g_mgr.count; ++i) {
                const uint32_t kind = Memory::Read32(kPool + uint32_t(g_mgr.low[size_t(i)].unitId) * kUnitSize + kUFlag) & 0xFF;
                if (kind != kIteratorFlags[0]) g_others.low.push_back(i);
            }
            g_others.made.store(now, std::memory_order_release);
        }
    }
    return g_others.low;
}

// By its bits: this file is built with -ffast-math, where std::isnan may always be false.
bool NotANumber(float value) { return (std::bit_cast<uint32_t>(value) & 0x7FFFFFFFu) > 0x7F800000u; }

uint32_t Unit(int id) { return kPool + uint32_t(id) * kUnitSize; }
int UnitId(uint32_t unit) { return int((unit - kPool) / kUnitSize); }
float RF(uint32_t a) { return Memory::ReadFloat32(a); }
void WF(uint32_t a, float v) { Memory::WriteFloat32(a, v); }
uint32_t R32(uint32_t a) { return Memory::Read32(a); }
void W32(uint32_t a, uint32_t v) { Memory::Write32(a, v); }
int RPoint(uint32_t a) { return int(Memory::Read16(a)); }
void WPoint(uint32_t a, int v) { Memory::Write16(a, uint16_t(v)); }
void AddPoint(uint32_t a, int d) { WPoint(a, RPoint(a) + d); }

void SetCount(int count) {
    g_mgr.count = count;
    W32(g_mgr.guest + kCount, uint32_t(count));
}

void SetMaxId(int maxId) {
    g_mgr.maxId = maxId;
    W32(g_mgr.guest + kMaxId, uint32_t(maxId));
}

int ResultCount() { return t_found ? int(t_found->units.size()) : g_mgr.maxId; }
uint32_t Result(int at) { return t_found ? t_found->units[size_t(at)] : R32(kResults + 4 * uint32_t(at)); }
void ClearResults() {
    if (t_found) t_found->units.clear();
    else SetMaxId(0);
}

// Called on the first insert after the game's constructor (it inserts two bound units itself).
void Adopt(uint32_t mgr) {
    FarPairs_NewRace();
    g_mgr = Manager{};
    g_mgr.guest = mgr;
    g_mgr.origPool = R32(mgr + kUnitPool);
    g_mgr.origList = R32(mgr + kUnitList);
    g_mgr.high.assign(kMaxUnits, HighPoint{});
    g_mgr.low.assign(kMaxUnits, LowPoint{});
    g_mgr.unitIds.resize(kMaxUnits);
    std::iota(g_mgr.unitIds.begin(), g_mgr.unitIds.end(), 1);
    for (uint32_t i = 0; i < kMaxUnits * kUnitSize; i += 4) Memory::Write32(kPool + i, 0);
    for (uint32_t i = 0; i < kMaxUnits; ++i) Memory::Write32(kResults + 4 * i, 0);
    W32(mgr + kUnitPool, kPool);
    W32(mgr + kUnitList, kResults);
    SetCount(int(R32(mgr + kCount)));  // 0: the constructor inserts before anything else
    g_mgr.nextUnitId = int(R32(mgr + kNextUnit));
}

bool Ours(uint32_t mgr) { return mgr != 0 && mgr == g_mgr.guest && R32(mgr + kUnitPool) == kPool; }

uint32_t IteratorField(int which) { return g_mgr.guest + kIterators + 4 * uint32_t(which); }
void SetIterator(int which, int at) {
    if (t_found) t_found->iterators[which] = at;
    else W32(IteratorField(which), uint32_t(at));
}
int Iterator(int which) { return t_found ? t_found->iterators[which] : int(R32(IteratorField(which))); }

// The next result after `from` with the iterator's flags, or 256.
void Iterate(int which, int from) {
    for (int it = from + 1; it < ResultCount(); ++it) {
        if (it == int(kGameMaxUnits)) continue;  // 256 is the end marker
        if ((R32(Result(it) + kUFlag) & kIteratorFlags[which]) != 0) {
            SetIterator(which, it);
            return;
        }
    }
    SetIterator(which, int(kGameMaxUnits));
}

void ResetIterators() {
    for (int i = 0; i < 4; ++i) Iterate(i, -1);
}

uint32_t GetNext(int which) {
    const int it = Iterator(which);
    if (it == int(kGameMaxUnits) || it < 0 || it >= ResultCount()) return 0;
    const uint32_t unit = Result(it);
    Iterate(which, it);
    return R32(unit + kUData);
}

void Clear() {
    for (int i = 0; i < 4; ++i) W32(IteratorField(i), kGameMaxUnits);
    SetMaxId(0);
    W32(g_mgr.guest + kCacheUnit, 0);
    WF(g_mgr.guest + kCacheRadius, -1.0f);
    W32(g_mgr.guest + kCacheFlag, 0);
}

void InitUnit(uint32_t unit, float radius, float maxSpeed, uint32_t pos, uint32_t flag, uint32_t userData) {
    const float range = radius + maxSpeed;
    W32(unit + kUPos, pos);
    WF(unit + kURadius, radius);
    WF(unit + kURange, range);
    W32(unit + kUFlag, flag | kFlagActive);
    W32(unit + kUData, userData);
    const float x = RF(pos);
    WF(unit + kUXMax, x + range);
    WF(unit + kUXMin, x - range);
}

uint32_t Insert(float radius, float maxSpeed, uint32_t pos, uint32_t flag, uint32_t userData) {
    Manager& m = g_mgr;
    if (m.count >= int(kMaxUnits)) return 0;
    ++g_indexVersion;
    if (m.count >= int(kGameMaxUnits) && !m.overLogged) {
        m.overLogged = true;
        RT_LOGF("entities", "more than %u entities with collision (the game's limit); all of them collide\n", kGameMaxUnits);
    }
    const int unitId = m.nextUnitId;
    const uint32_t unit = Unit(unitId);
    InitUnit(unit, radius, maxSpeed, pos, flag, userData);
    m.nextUnitId = m.unitIds[unitId];
    W32(m.guest + kNextUnit, uint32_t(m.nextUnitId));
    const float range = radius + maxSpeed;
    const float z = RF(pos + 8);
    const float zHigh = z + range, zLow = z - range;
    m.noPlace |= NotANumber(zHigh) || NotANumber(zLow);

    if (m.count == 0) {
        m.high[0] = {zHigh, 0, 0};
        m.low[0] = {zLow, 0, unitId};
        WPoint(Unit(0) + kUHigh, 0);  // as the game: unit 0, which is this one when the index is empty
        WPoint(Unit(0) + kULow, 0);
        SetCount(1);
        return unit;
    }

    int highIdx = 0, lowIdx = 0;
    for (int i = m.count;;) {
        const int hs = highIdx + i, ls = lowIdx + i;
        if (hs <= m.count && zHigh > m.high[hs - 1].z) highIdx = hs;
        if (ls <= m.count && zLow > m.low[ls - 1].z) lowIdx = ls;
        if (i == 1) break;
        i = (i + 1) / 2;
    }
    WPoint(unit + kUHigh, highIdx);
    WPoint(unit + kULow, lowIdx);

    for (int i = m.count; i > highIdx; --i) {
        m.high[i] = m.high[i - 1];
        HighPoint& h = m.high[i];
        LowPoint& l = m.low[h.lowPoint];
        ++l.highPoint;
        AddPoint(Unit(l.unitId) + kUHigh, 1);
        if (h.minLowPoint >= lowIdx) ++h.minLowPoint;
    }
    m.high[highIdx].lowPoint = lowIdx;
    m.high[highIdx].z = zHigh;
    if (highIdx == m.count || m.high[highIdx + 1].minLowPoint > lowIdx) {
        m.high[highIdx].minLowPoint = lowIdx;
        for (int i = highIdx - 1; i >= 0 && m.high[i].minLowPoint > lowIdx; --i) m.high[i].minLowPoint = lowIdx;
    } else {
        m.high[highIdx].minLowPoint = m.high[highIdx + 1].minLowPoint;
    }

    for (int i = m.count; i > lowIdx; --i) {
        m.low[i] = m.low[i - 1];
        LowPoint& l = m.low[i];
        ++m.high[l.highPoint].lowPoint;
        AddPoint(Unit(l.unitId) + kULow, 1);
    }
    m.low[lowIdx] = {zLow, highIdx, unitId};
    SetCount(m.count + 1);
    return unit;
}

void Remove(uint32_t unit) {
    Manager& m = g_mgr;
    if (unit == 0 || (R32(unit + kUFlag) & kFlagActive) == 0) return;
    ++g_indexVersion;
    const int highIdx = RPoint(unit + kUHigh), lowIdx = RPoint(unit + kULow);

    for (int i = highIdx; i < m.count - 1; ++i) {
        m.high[i] = m.high[i + 1];
        HighPoint& h = m.high[i];
        LowPoint& l = m.low[h.lowPoint];
        --l.highPoint;
        AddPoint(Unit(l.unitId) + kUHigh, -1);
        if (h.minLowPoint > lowIdx) --h.minLowPoint;
    }
    for (int i = lowIdx; i < m.count - 1; ++i) {
        m.low[i] = m.low[i + 1];
        LowPoint& l = m.low[i];
        --m.high[l.highPoint].lowPoint;
        AddPoint(Unit(l.unitId) + kULow, -1);
        if (l.highPoint >= highIdx) continue;
        int minLow = m.high[l.highPoint].minLowPoint;
        if (minLow != lowIdx) continue;
        while (m.low[minLow].highPoint < l.highPoint) ++minLow;
        m.high[l.highPoint].minLowPoint = minLow;
    }

    W32(unit + kUFlag, R32(unit + kUFlag) & ~kFlagActive);
    const int id = UnitId(unit);
    m.unitIds[id] = m.nextUnitId;
    m.nextUnitId = id;
    W32(m.guest + kNextUnit, uint32_t(id));
    SetCount(m.count - 1);
}

constexpr int kSortFrom = 2000;  // units
// A float as a number that compares as it does; both zeros are the same.
uint32_t InOrder(float value) {
    const uint32_t bits = std::bit_cast<uint32_t>(value);
    return bits == 0x80000000u ? bits : bits ^ (uint32_t(int32_t(bits) >> 31) | 0x80000000u);
}

// What the exchanges of neighbours in Calc come to: both lists in order, equal places as they were, and all that points from one to the
// other. The first of the low points that belong to a high point or a later one (minLowPoint) is the smallest from there on.
void SortPoints() {
    Manager& m = g_mgr;
    const size_t count = size_t(m.count);
    static std::vector<uint64_t> order;
    static std::vector<HighPoint> high;
    static std::vector<LowPoint> low;
    static std::vector<int> toHigh, toLow;
    order.resize(count); toHigh.resize(count); toLow.resize(count);
    high.assign(m.high.begin(), m.high.begin() + m.count);
    low.assign(m.low.begin(), m.low.begin() + m.count);
    for (size_t i = 0; i < count; ++i) order[i] = uint64_t(InOrder(high[i].z)) << 32 | uint32_t(i);
    std::sort(order.begin(), order.end());
    for (size_t i = 0; i < count; ++i) m.high[i] = high[uint32_t(order[i])], toHigh[uint32_t(order[i])] = int(i);
    for (size_t i = 0; i < count; ++i) order[i] = uint64_t(InOrder(low[i].z)) << 32 | uint32_t(i);
    std::sort(order.begin(), order.end());
    for (size_t i = 0; i < count; ++i) m.low[i] = low[uint32_t(order[i])], toLow[uint32_t(order[i])] = int(i);
    for (size_t i = 0; i < count; ++i) {
        LowPoint& l = m.low[i];
        l.highPoint = toHigh[size_t(l.highPoint)];
        WPoint(Unit(l.unitId) + kULow, int(i));
        WPoint(Unit(l.unitId) + kUHigh, l.highPoint);
    }
    int first = m.count;
    for (size_t i = count; i-- > 0;) {
        HighPoint& h = m.high[i];
        h.lowPoint = toLow[size_t(h.lowPoint)];
        h.minLowPoint = first = std::min(first, h.lowPoint);
    }
}

void Calc() {
    Manager& m = g_mgr;
    Clear();
    ++g_indexVersion;
    m.noPlace = false;
    int active = 0;
    for (uint32_t id = 0; id < kMaxUnits && m.count > 0; ++id) {
        const uint32_t unit = Unit(int(id));
        const uint32_t flag = R32(unit + kUFlag);
        if ((flag & kFlagActive) == 0) continue;
        if ((flag & (kFlagRecalc | kFlagRecalcOnce)) != 0) {
            const uint32_t pos = R32(unit + kUPos);
            const float range = RF(unit + kURange);
            const float x = RF(pos), z = RF(pos + 8);
            WF(unit + kUXMax, x + range);
            WF(unit + kUXMin, x - range);
            m.high[RPoint(unit + kUHigh)].z = z + range;
            m.low[RPoint(unit + kULow)].z = z - range;
            W32(unit + kUFlag, flag & ~kFlagRecalcOnce);
        }
        if (++active >= m.count) break;
    }
    for (int i = 0; i < m.count; ++i) m.noPlace |= NotANumber(m.high[i].z) || NotANumber(m.low[i].z);

    // With thousands of karts on one course each passes dozens of others in a step.
    if (m.count >= kSortFrom && !m.noPlace) return SortPoints();

    for (int i = 1; i < m.count; ++i) {
        for (int j = i; j >= 1 && m.high[j - 1].z > m.high[j].z; --j) {
            std::swap(m.high[j], m.high[j - 1]);
            HighPoint& upper = m.high[j];
            HighPoint& lower = m.high[j - 1];
            LowPoint& upperLow = m.low[upper.lowPoint];
            LowPoint& lowerLow = m.low[lower.lowPoint];
            ++upperLow.highPoint;
            --lowerLow.highPoint;
            AddPoint(Unit(upperLow.unitId) + kUHigh, 1);
            AddPoint(Unit(lowerLow.unitId) + kUHigh, -1);
            int& nextMin = upper.minLowPoint;
            if (nextMin == lower.lowPoint) {
                do { ++nextMin; } while (m.low[nextMin].highPoint < j);
            }
            lower.minLowPoint = std::min(lower.minLowPoint, upper.lowPoint);
        }
    }

    for (int i = 1; i < m.count; ++i) {
        for (int j = i; j >= 1 && m.low[j - 1].z > m.low[j].z; --j) {
            std::swap(m.low[j], m.low[j - 1]);
            LowPoint& upper = m.low[j];
            LowPoint& lower = m.low[j - 1];
            ++m.high[upper.highPoint].lowPoint;
            --m.high[lower.highPoint].lowPoint;
            AddPoint(Unit(upper.unitId) + kULow, 1);
            AddPoint(Unit(lower.unitId) + kULow, -1);
            if (upper.highPoint > lower.highPoint) {
                int k = upper.highPoint;
                while (k > lower.highPoint && m.high[k].minLowPoint == j - 1) ++m.high[k--].minLowPoint;
            } else {
                int k = lower.highPoint;
                while (k > upper.highPoint && m.high[k].minLowPoint == j) --m.high[k--].minLowPoint;
            }
        }
    }
}

void AddResult(uint32_t unit) {
    if (t_found) {
        t_found->units.push_back(unit);
        return;
    }
    W32(kResults + 4 * uint32_t(g_mgr.maxId), unit);
    SetMaxId(g_mgr.maxId + 1);
}

void SearchUnit(uint32_t unit, uint32_t flag) {
    const IndexUse use(false);
    Manager& m = g_mgr;
    if ((R32(unit + kUFlag) & kFlagActive) == 0) return;
    int highIdx = RPoint(unit + kUHigh), lowIdx = RPoint(unit + kULow);
    const int origLow = lowIdx;
    const float highZ = m.high[highIdx].z, lowZ = m.low[origLow].z;
    const float xMax = RF(unit + kUXMax), xMin = RF(unit + kUXMin);
    const uint32_t pos = R32(unit + kUPos);
    const float radius = RF(unit + kURadius);
    const float px = RF(pos), pz = RF(pos + 8);
    const float zHigh = pz + radius, zLow = pz - radius, xHigh = px + radius, xLow = px - radius;
    const int maxIdx = m.count - 1;

    ClearResults();
    if (t_found) {
        t_found->radius = -1.0f;
        t_found->flag = flag;
    } else {
        W32(m.guest + kCacheUnit, unit);
        WF(m.guest + kCacheRadius, -1.0f);
        W32(m.guest + kCacheFlag, flag);
    }

    if (m.noPlace) {
        while (highIdx > 0 && m.high[highIdx - 1].z >= lowZ) --highIdx;
        while (lowIdx < maxIdx && m.low[lowIdx + 1].z <= highZ) ++lowIdx;
    } else {
        const auto high = m.high.begin();
        highIdx = int(std::lower_bound(high, high + highIdx, lowZ, [](const HighPoint& p, float z) { return p.z < z; }) - high);
        const auto low = m.low.begin();
        lowIdx = int(std::upper_bound(low + lowIdx, low + maxIdx + 1, highZ, [](float z, const LowPoint& p) { return z < p.z; }) - low) - 1;
    }
    const int minLow = m.high[highIdx].minLowPoint;
    // False: enough.
    const auto look = [&](const LowPoint& l) {
        if (l.highPoint < highIdx) return true;
        const uint32_t other = Unit(l.unitId);
        if (RF(other + kUXMax) < xMin || RF(other + kUXMin) > xMax) return true;
        const uint32_t oflag = R32(other + kUFlag);
        if ((oflag & flag) == 0 || (oflag & kFlagIntangible) != 0) return true;
        const float r = RF(other + kURadius);
        const uint32_t opos = R32(other + kUPos);
        const float ox = RF(opos), oz = RF(opos + 8);
        if (oz + r < zLow || oz - r > zHigh) return true;
        if (ox + r < xLow || ox - r > xHigh) return true;
        AddResult(other);
        return ResultCount() != int(kMaxUnits);
    };
    if (const uint8_t* const farKarts = FarPairs_Units(uint32_t(UnitId(unit)))) {  // such karts are not looked at from this one
        const std::vector<int>& solid = SolidLowPoints(farKarts);
        size_t at = size_t(std::upper_bound(solid.begin(), solid.end(), lowIdx) - solid.begin());
        const size_t last = at;
        while (at > 0 && solid[at - 1] >= minLow && look(m.low[size_t(solid[at - 1])])) --at;
        FarPairs_LeftOut(uint32_t(std::max(0, lowIdx - minLow + 1 - int(last - at))));
        return;
    }
    for (; lowIdx >= minLow; --lowIdx) {
        if (lowIdx != origLow && !look(m.low[lowIdx])) break;
        if (lowIdx == 0) break;
    }
}

void SearchSphere(float radius, uint32_t posAddr, uint32_t flag) {
    const IndexUse use(false);
    Manager& m = g_mgr;
    const float px = RF(posAddr), py = RF(posAddr + 4), pz = RF(posAddr + 8);
    const float zHigh = pz + radius, zLow = pz - radius, xHigh = px + radius, xLow = px - radius;
    ClearResults();
    if (t_found) {
        t_found->point[0] = px;
        t_found->point[1] = py;
        t_found->point[2] = pz;
        t_found->radius = radius;
        t_found->flag = flag;
    } else {
        W32(m.guest + kCacheUnit, 0);
        WF(m.guest + kCachePoint, px);
        WF(m.guest + kCachePoint + 4, py);
        WF(m.guest + kCachePoint + 8, pz);
        WF(m.guest + kCacheRadius, radius);
        W32(m.guest + kCacheFlag, flag);
    }

    int highIdx = 0, lowIdx = 0;
    for (int i = m.count - 1;;) {
        const int hs = highIdx + i, ls = lowIdx + i;
        if (hs <= m.count && zLow > m.high[hs - 1].z) highIdx = hs;
        if (ls <= m.count && zHigh >= m.low[ls].z) lowIdx = ls;
        if (i == 1) break;
        i = (i + 1) / 2;
    }
    const int minLow = m.high[highIdx].minLowPoint;
    // False: enough.
    const auto look = [&](const LowPoint& l) {
        if (l.highPoint < highIdx) return true;
        const uint32_t unit = Unit(l.unitId);
        if (RF(unit + kUXMax) < xLow || RF(unit + kUXMin) > xHigh) return true;
        const uint32_t uflag = R32(unit + kUFlag);
        if ((uflag & flag) == 0 || (uflag & kFlagIntangible) != 0) return true;
        AddResult(unit);
        return ResultCount() != int(kMaxUnits);
    };
    // The computer drivers look for items and course objects round them, each several times a step: past all the karts.
    // A flag of more than the kinds may still mean a kart, and past the last point lies one that was left there: as the game has it.
    if ((flag & (0xFFFFFF00u | kIteratorFlags[0])) == 0 && m.count > 64) {
        const std::vector<int>& others = OtherLowPoints();
        if (lowIdx == m.count && lowIdx >= minLow && !look(m.low[size_t(lowIdx)])) return;
        for (size_t at = size_t(std::upper_bound(others.begin(), others.end(), lowIdx) - others.begin()); at > 0 && others[at - 1] >= minLow; --at)
            if (!look(m.low[size_t(others[at - 1])])) break;
        return;
    }
    for (; lowIdx >= minLow && look(m.low[lowIdx]); --lowIdx) {}
}

} // namespace

void KartGates_FoundFloor(uint32_t address);  // kart_gates.cpp

// Karts on several threads (kart_loops.cpp): a helper thread's searches keep their results to themselves.
void EntityManager_OwnResults(int thread, bool on) {
    t_found = on ? &g_found[size_t(thread)] : nullptr;
    if (!on) return;
    t_found->units.clear();
    std::fill(std::begin(t_found->iterators), std::end(t_found->iterators), int(kGameMaxUnits));
    t_found->radius = -1.0f;
}

// Which karts a parallel loop has to keep in order. units: each kart's own unit, 0 without one. The searches only look at a kart or
// object whose box, as Update left it, overlaps the searching kart's, so these are all the pairs that can touch:
//  - two karts with overlapping boxes, unless both pass through others (FarPairs_Units);
//  - karts whose boxes overlap the same item or course object: each waits for its predecessor there, which is enough, as that one
//    waits for its own. Not at drivable course parts: one kart at a time asks those (GetNextObjectKCL below);
//  - a kart whose box overlaps an item's and the kart that item belongs to.
// A pair (a, b) means b waits for a, a < b.
void EntityManager_KartPairs(const std::vector<uint32_t>& units, std::vector<std::pair<uint32_t, uint32_t>>& pairs) {
    struct Box { float x0, x1, z0, z1; int32_t kart; bool through; uint32_t item; };  // kart: -1 for anything else; item: Item::Obj
    static std::vector<Box> boxes;
    static std::vector<int32_t> kartOf;
    static std::vector<std::pair<uint32_t, uint32_t>> touch;  // object box, kart
    pairs.clear(); boxes.clear(); touch.clear();
    Manager& m = g_mgr;
    g_parallelFloors = false;
    if (m.guest == 0) return;
    static const bool parallelFloors = [] {
        const char* v = std::getenv("MKW100_TEST_PARALLEL_FLOORS");
        return !v || std::atoi(v) != 0;
    }();
    g_parallelFloors = parallelFloors && units.size() >= LocalVs::LargeFieldFrom() && LocalVs::LargeField();
    kartOf.assign(kMaxUnits, -1);
    for (size_t k = 0; k < units.size(); ++k) if (units[k] != 0) kartOf[size_t(UnitId(units[k]))] = int32_t(k);
    for (int i = 0; i < m.count; ++i) {
        const LowPoint& l = m.low[i];
        const uint32_t unit = Unit(l.unitId);
        const int32_t kart = kartOf[size_t(l.unitId)];
        const uint32_t flag = R32(unit + kUFlag);
        if (kart < 0 && (flag & 0xF) == 0) continue;  // the two bounds, drivable course parts
        boxes.push_back({RF(unit + kUXMin), RF(unit + kUXMax), l.z, m.high[l.highPoint].z, kart, FarPairs_Units(uint32_t(l.unitId)) != nullptr,
                         kart < 0 && (flag & kIteratorFlags[1]) != 0 ? R32(unit + kUData) : 0});
    }
    // Both searches below stop looking at a box where it ends, so none may begin nowhere: such a box is everywhere.
    for (Box& b : boxes) {
        const auto number = [](float f) { return (std::bit_cast<uint32_t>(f) & 0x7F800000) != 0x7F800000; };  // -ffast-math has no isnan
        if (!number(b.x0) || !number(b.x1)) b.x0 = -1e30f, b.x1 = 1e30f;
        if (!number(b.z0) || !number(b.z1)) b.z0 = -1e30f, b.z1 = 1e30f;
    }
    // In the order they begin, by a number of 8 bytes each: for 10,000 racers a third of the time of sorting the boxes themselves.
    static std::vector<uint64_t> order;
    static std::vector<Box> sorted;
    order.resize(boxes.size());
    for (size_t i = 0; i < boxes.size(); ++i) order[i] = uint64_t(InOrder(boxes[i].x0)) << 32 | uint32_t(i);
    std::sort(order.begin(), order.end());
    sorted.resize(boxes.size());
    for (size_t i = 0; i < order.size(); ++i) sorted[i] = boxes[uint32_t(order[i])];
    boxes.swap(sorted);
    // Boxes that may still overlap the next ones; karts that pass through each other apart, as there can be thousands in one heap.
    static std::vector<uint32_t> open[2];
    open[0].clear();
    open[1].clear();
    for (uint32_t i = 0; i < boxes.size(); ++i) {
        const Box& b = boxes[i];
        for (int through = 0; through < (b.through ? 1 : 2); ++through) {
            size_t keep = 0;
            for (const uint32_t o : open[through]) {
                const Box& a = boxes[o];
                if (a.x1 < b.x0) continue;
                open[through][keep++] = o;
                if (a.z1 < b.z0 || a.z0 > b.z1) continue;
                if (a.kart >= 0 && b.kart >= 0) pairs.emplace_back(std::min(a.kart, b.kart), std::max(a.kart, b.kart));
                else if (a.kart >= 0) touch.emplace_back(i, uint32_t(a.kart));
                else if (b.kart >= 0) touch.emplace_back(o, uint32_t(b.kart));
            }
            open[through].resize(keep);
        }
        open[b.through ? 1 : 0].push_back(i);
    }
    std::sort(touch.begin(), touch.end());
    for (size_t i = 0; i < touch.size(); ++i) {
        const auto [box, kart] = touch[i];
        if (i > 0 && touch[i - 1].first == box && touch[i - 1].second != kart) pairs.emplace_back(touch[i - 1].second, kart);
        if (boxes[box].item == 0) continue;
        const uint32_t owner = WideBytes::Read(boxes[box].item + kItemOwner);
        if (owner < units.size() && owner != kart) pairs.emplace_back(std::min(owner, kart), std::max(owner, kart));
    }
}

// EntityManager::__ct: the game allocates and inserts its two bound units; the first insert
// adopts the new instance (Insert below).
extern "C" void EntityManager_Ct_807856e0(CpuContext* ctx) {
    g_mgr.guest = 0;
    MKW_GUEST_NEXT(807856E0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807856E0, EntityManager_Ct_807856e0, "EntityManager_Ct_807856e0");

// EntityManager::__dt: give the game back its own arrays to free.
extern "C" void EntityManager_Dt_807854e4(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    if (Ours(mgr)) {
        W32(mgr + kUnitPool, g_mgr.origPool);
        W32(mgr + kUnitList, g_mgr.origList);
        g_mgr.guest = 0;
    }
    MKW_GUEST_NEXT(807854E4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807854E4, EntityManager_Dt_807854e4, "EntityManager_Dt_807854e4");

// InsertEntity(this, f1 radius, f2 maxSpeed, r4 pos, r5 flag, r6 userData) -> unit or null
extern "C" void EntityManager_InsertEntity_80786134(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3];
    // MKW100_TEST_GAME_ENTITIES (tests only): keep the game's own 256-unit manager.
    static const bool gameEntities = std::getenv("MKW100_TEST_GAME_ENTITIES") != nullptr;
    if (gameEntities) { MKW_GUEST_NEXT(80786134)(ctx); return; }
    KartWorkers::WaitForEarlier();  // units are numbered in the order they come
    const IndexUse use(true);
    if (!Ours(mgr)) Adopt(mgr);
    ctx->gpr[3] = Insert(float(ctx->fpr[1].d), float(ctx->fpr[2].d), ctx->gpr[4], ctx->gpr[5], ctx->gpr[6]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80786134, EntityManager_InsertEntity_80786134, "EntityManager_InsertEntity_80786134");

// RemoveEntity(this, Entity** unit)
extern "C" void EntityManager_RemoveEntity_80786578(CpuContext* ctx) {
    const uint32_t mgr = ctx->gpr[3], slot = ctx->gpr[4];
    if (!Ours(mgr)) { MKW_GUEST_NEXT(80786578)(ctx); return; }
    const uint32_t unit = R32(slot);
    if (unit == 0 || (R32(unit + kUFlag) & kFlagActive) == 0) return;
    KartWorkers::WaitForEarlier();
    const IndexUse use(true);
    Remove(unit);
    W32(slot, 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x80786578, EntityManager_RemoveEntity_80786578, "EntityManager_RemoveEntity_80786578");

extern "C" void EntityManager_Clear_8078597c(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(8078597C)(ctx); return; }
    Clear();
}
REGISTER_NATIVE_WRAPPER_AS(0x8078597C, EntityManager_Clear_8078597c, "EntityManager_Clear_8078597c");

extern "C" void EntityManager_Update_807859b0(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(807859B0)(ctx); return; }
    Calc();
}
REGISTER_NATIVE_WRAPPER_AS(0x807859B0, EntityManager_Update_807859b0, "EntityManager_Update_807859b0");

// The iterators (written out: the build finds wrappers by their REGISTER_NATIVE_WRAPPER_AS text).
// GetNextKartPlayer
extern "C" void EntityManager_GetNext_80785d8c(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80785D8C)(ctx); return; }
    ctx->gpr[3] = GetNext(0);
}
MKW_NATIVE_KEEPS_FPRS(EntityManager_GetNext_80785d8c);
REGISTER_NATIVE_WRAPPER_AS(0x80785D8C, EntityManager_GetNext_80785d8c, "EntityManager_GetNext_80785d8c");

// GetNextObj (items)
extern "C" void EntityManager_GetNext_80785df4(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80785DF4)(ctx); return; }
    ctx->gpr[3] = GetNext(1);
}
MKW_NATIVE_KEEPS_FPRS(EntityManager_GetNext_80785df4);
REGISTER_NATIVE_WRAPPER_AS(0x80785DF4, EntityManager_GetNext_80785df4, "EntityManager_GetNext_80785df4");

// GetNextObjectCollidable
extern "C" void EntityManager_GetNext_80785e5c(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80785E5C)(ctx); return; }
    ctx->gpr[3] = GetNext(2);
}
REGISTER_NATIVE_WRAPPER_AS(0x80785E5C, EntityManager_GetNext_80785e5c, "EntityManager_GetNext_80785e5c");

// GetNextObjectKCL
extern "C" void EntityManager_GetNext_80785ec4(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80785EC4)(ctx); return; }
    ctx->gpr[3] = GetNext(3);
    if (!ctx->gpr[3] || KartWorkers::CurrentThread() < 0) return;
    if (g_parallelFloors) {
        const uint32_t obj = ctx->gpr[3], vt = R32(obj);
        // twisting roads and wave floors read their mesh and write only the kart's collision scratch.
        // Not flame poles (0x808C1098): a kart can ask one with the lists of the last kart before it. With a copy of each pole per thread
        // that was the last kart on the thread, and races on Bowser's Castle ended differently each time.
        if (vt == 0x808D62F8 || vt == 0x808C1A20 || vt == 0x808C1B48 || vt == 0x808C1C70 || vt == 0x808C1D98) return;
    }
    KartGates_FoundFloor(ctx->gpr[3]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80785EC4, EntityManager_GetNext_80785ec4, "EntityManager_GetNext_80785ec4");

// UpdateIndexes: the iterators from the start again.
extern "C" void EntityManager_UpdateIndexes_80785f2c(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80785F2C)(ctx); return; }
    ResetIterators();
}
REGISTER_NATIVE_WRAPPER_AS(0x80785F2C, EntityManager_UpdateIndexes_80785f2c, "EntityManager_UpdateIndexes_80785f2c");

// IsPrepared(this, f1 radius, r4 pos, r5 flag): whether the last sphere search covers this one. Only a helper thread of a kart loop
// has it here, everything else keeps the game's.
#pragma float_control(push)  // the runtime is built with -ffast-math; this must round as the game does
#pragma float_control(precise, on)
extern "C" void EntityManager_IsPrepared_80786e60(CpuContext* ctx) {
    if (!t_found || !Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80786E60)(ctx); return; }
    const Found& f = *t_found;
    const float room = f.radius - float(ctx->fpr[1].d);
    const uint32_t pos = ctx->gpr[4];
    ctx->gpr[3] = f.radius != -1.0f && (f.flag | ctx->gpr[5]) == f.flag && std::fabs(RF(pos) - f.point[0]) <= room &&
                  std::fabs(RF(pos + 8) - f.point[2]) <= room;
}
#pragma float_control(pop)
REGISTER_NATIVE_WRAPPER_AS(0x80786E60, EntityManager_IsPrepared_80786e60, "EntityManager_IsPrepared_80786e60");

// FindEntitiesCloseToEntity(this, r4 unit, r5 flag)
extern "C" void EntityManager_FindCloseToEntity_807868c0(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(807868C0)(ctx); return; }
    SearchUnit(ctx->gpr[4], ctx->gpr[5]);
}
REGISTER_NATIVE_WRAPPER_AS(0x807868C0, EntityManager_FindCloseToEntity_807868c0, "EntityManager_FindCloseToEntity_807868c0");

// FindEntitiesCloseToSphere(this, f1 radius, r4 pos, r5 flag)
extern "C" void EntityManager_FindCloseToSphere_80786c60(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80786C60)(ctx); return; }
    SearchSphere(float(ctx->fpr[1].d), ctx->gpr[4], ctx->gpr[5]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80786C60, EntityManager_FindCloseToSphere_80786c60, "EntityManager_FindCloseToSphere_80786c60");

// PrepareFromEntity / PrepareFromSphere: the search plus the iterator reset (inlined in the game).
extern "C" void EntityManager_PrepareFromEntity_80786774(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80786774)(ctx); return; }
    SearchUnit(ctx->gpr[4], ctx->gpr[5]);
    ResetIterators();
}
MKW_NATIVE_KEEPS_FPRS(EntityManager_PrepareFromEntity_80786774);
REGISTER_NATIVE_WRAPPER_AS(0x80786774, EntityManager_PrepareFromEntity_80786774, "EntityManager_PrepareFromEntity_80786774");

extern "C" void EntityManager_PrepareFromSphere_80786b14(CpuContext* ctx) {
    if (!Ours(ctx->gpr[3])) { MKW_GUEST_NEXT(80786B14)(ctx); return; }
    SearchSphere(float(ctx->fpr[1].d), ctx->gpr[4], ctx->gpr[5]);
    ResetIterators();
}
MKW_NATIVE_KEEPS_FPRS(EntityManager_PrepareFromSphere_80786b14);
REGISTER_NATIVE_WRAPPER_AS(0x80786B14, EntityManager_PrepareFromSphere_80786b14, "EntityManager_PrepareFromSphere_80786b14");
