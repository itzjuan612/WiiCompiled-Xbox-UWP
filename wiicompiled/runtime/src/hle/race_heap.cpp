// mkw100: room for the race scene's objects in races of more than 12 players.
//
// GameScene keeps its objects (karts, controls, pages, G3D scene groups) in structsMem1 (+0xC88),
// an ExpHeap of 7 MB that ends at the top of MEM1, and the rest in structsMem2 (+0xC8C). Each
// racer takes about 85 KB of structsMem1 (free at race start, M5 Pro: 3.4 MB with 24 racers,
// 1.4 MB with 48), and with 78 it ran out (0x488 bytes left) while ScnMgr::CreateScnGroupEx
// built its groups, which then called through a null group. MEM1 cannot grow (the player slot
// overflow and the shadow windows sit above it).
//
// With more than 12 players an allocation that fails in the current scene's structsMem1 is made
// in its structsMem2 instead, and one that fails there in its structsDebug (+0xC90). structsDebug
// is carved from the debug root heap that RKSystem builds from MEM2 above 64 MB (the runtime
// reports 128 MB), about 59 MB that the race never uses. At 100 racers (course 0x01, diverse
// roster) structsMem2's 15 MB was not enough on its own. This is done at MEMAllocFromExpHeapEx,
// the call under both EGG::ExpHeap::alloc and the MEMAllocator that G3D allocates through.
//
// Every block made elsewhere is recorded with the heap it was asked from. A free or resize that
// names that heap (MEMFreeToAllocator with the scene's allocator) is sent to the heap that holds
// the block. When the game empties or destroys a heap (EGG::ExpHeap::FreeAll and destroy,
// MEMDestroyExpHeap), its blocks made elsewhere are freed first: otherwise each race reinit left
// structsMem1's overflow behind in structsMem2 until a later race ran out there.
//
// Past about 200 racers the archives no longer fit either (docs/mkw100/255-racers.md).
// GameScene::enter first creates two archive heaps (+0xC80 from the scene's MEM1 heap, +0xC84
// from its MEM2 heap, 46 MB, each all of it), loads the scene's archives into them, shrinks them
// to fit and only then creates the three struct heaps from what is left. Every racer's kart
// archive is about 200 KB of the MEM2 one: 212 fit, and with 200 racers the course archive (4.9 MB)
// did not load. What an archive heap, or structsDebug itself, cannot hold goes to an arena
// instead, and so does what the chain above cannot place.
//
// The arena cannot live in a scene's debug heap: EGG::SceneManager::createScene gives every scene
// new heaps made of all the free space of its parent's (the root scene's, or for the root scene
// the system's), and destroys them with the scene, so nothing put there outlives the scene. It is
// one heap over the extra RAM (Memory::kExtraRam*, 192 MiB below MEM2), made before the root
// scene's heaps and never destroyed. (Until 2048 racers it was 40 MiB of the end of the system's
// debug heap: a 2048-racer race from the menus left 13 MiB of all that free, and each 1024 racers
// take about 80.) A game started for more than 4096 racers has a second arena over the extra RAM
// above MEM2 (512 MiB): objects go there first and archives to the first one first, each to the
// other when its own is full. The Pulsar packs (Retro Rewind, Item Fever) have it too since they go past 128
// racers: at 255 their archive loader (Pulsar's ArchiveFile::Decompress) ran out of archive heap
// without it.
//
// A new scene object is built where the last one was, and its heap fields (+0xC80..+0xC90) still
// hold the old scene's heaps until GameScene::enter stores the new ones, after the archives are
// loaded. Destroyed heaps are therefore remembered until a heap is created at their address
// again: 255 racers allocated from the old structsDebug while loading the second Grand Prix race,
// and the new scene's own heap then handed the same memory out again (freed kart models).
//
// While GameScene::enter runs, the scene being entered is not yet the scene manager's current
// scene, so a race entered from the menus would still look up the menu scene's heaps. The scene
// being entered is used then.
//
// Up to 12 players nothing here changes the game's behaviour, except in Retro Rewind with Item
// Fever's items (OverflowActive).

#include "abi_bridge.h"
#include "hle/cx_voices.h"
#include "hle/mii_racers.h"
#include "guest_function_imports.h"
#include "heap_free_index.h"
#include "hle/kart_batch.h"
#include "hle/kart_view.h"
#include "hle/light_pool.h"
#include "hle/mod_build.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"
#include "runtime_product.h"
#include "hle/write_watch.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

void KartShare_ForgetHeap(uint32_t start, uint32_t end);  // kart_archive_share.cpp

void TestProfiler_StartLoad();  // test_profiler.cpp
bool TestProfiler_LoadMode();
void TestProfiler_Dump();

namespace {

constexpr uint32_t kRaceHeapRacedataGlobal = 0x809BD728;  // RaceConfig::spInstance
constexpr uint32_t kRaceHeapPlayerCount = 0x24;           // u8, race scenario player count
constexpr uint32_t kRaceHeapInlinePlayers = 12;
constexpr uint32_t kRkSystem = 0x802A4080;                // EGG::System object
constexpr uint32_t kSceneManager = 0x54;
constexpr uint32_t kCurrentScene = 0xC;
constexpr uint32_t kSceneId = 0x28;
constexpr uint32_t kArchivesMem1 = 0xC80;  // GameScene, EGG::ExpHeap*: the scene's archives
constexpr uint32_t kArchivesMem2 = 0xC84;
constexpr uint32_t kStructsMem1 = 0xC88;   // GameScene, EGG::ExpHeap*
constexpr uint32_t kStructsMem2 = 0xC8C;
constexpr uint32_t kStructsDebug = 0xC90;
constexpr uint32_t kRvlHeap = 0x10;        // EGG::Heap: MEMiHeapHead*
constexpr uint32_t kHeapStart = 0x18;      // MEMiHeapHead
constexpr uint32_t kHeapEnd = 0x1C;

// EGG::SceneManager::createScene(this, id, parent): a scene's heaps come from its parent's
// (+0x14 MEM1, +0x18 MEM2, +0x1C debug), or without a parent from the heaps the system keeps for
// that (the object at r13 - 0x5CA0: +0x18, +0x1C, +0x20).
constexpr uint32_t kSceneParent = 0x20;
constexpr uint32_t kSceneHeapDebug = 0x1C;
constexpr uint32_t kRootHeapsSda = 0x5CA0;
constexpr uint32_t kRootHeapDebug = 0x20;
constexpr uint32_t kCreateExpHeapEx = 0x80198CA8;  // MEMCreateExpHeapEx(start, size, flags)
// Zeroed blocks, as the struct heaps give (GameScene creates those with flag 1 and its objects
// count on it: unzeroed arena blocks left a G3D heap's objects with stale fields), and thread
// safe, as archives are loaded on another thread.
constexpr uint32_t kArenaFlags = 1 | 4;
constexpr uint32_t kPeakStep = 16u << 20;

struct Overflow {
    uint32_t asked;  // MEMiHeapHead* the game allocated from
    uint32_t held;   // MEMiHeapHead* that holds the block
    uint32_t size;
};

std::mutex g_lock;
std::unordered_map<uint32_t, Overflow> g_blocks;  // block -> heaps
std::unordered_set<uint32_t> g_destroyed;         // MEMiHeapHead* destroyed and not created again
uint32_t g_enteringScene = 0;                     // game thread only
struct Arena {
    uint32_t start, size;
    uint32_t heap = 0;  // MEMiHeapHead*, 0 if there is none
};
std::array<Arena, 2> g_arenas{{{Memory::kExtraRamCachedBase, uint32_t(Memory::kExtraRamSize)},
                               {Memory::kExtraRam2CachedBase, uint32_t(Memory::kExtraRam2Size)}}};
uint32_t g_arenaParent = 0;                       // MEMiHeapHead* of the system's debug heap
std::map<uint32_t, uint32_t> g_arenaSpans;        // arena block -> its end
uint32_t g_arenaBytes = 0;                        // in use, and the next use worth a log line
uint32_t g_arenaLogAt = kPeakStep;
MKW_SAVE_STATE(g_blocks, g_destroyed, g_enteringScene, g_arenas, g_arenaParent, g_arenaSpans, g_arenaBytes, g_arenaLogAt);

// Past 12 players, and in every race of Retro Rewind with Item Fever's items: with both packs the
// race scene's struct heaps are nearly full even at 12 (850 KB left, where Item Fever wants 900 KB
// for its dropped items' models).
bool OverflowActive() {
    const uint32_t racedata = Memory::Read32(kRaceHeapRacedataGlobal);
    if (racedata == 0) {
        return false;
    }
    return WideBytes::Read(racedata + kRaceHeapPlayerCount) > kRaceHeapInlinePlayers ||
           ModBuild::Current() == ModBuild::Kind::RetroRewindItemFever;
}

// GameScene::GetCurrent (0x8051BED0): the current scene unless its id is 0 (root) or 5.
uint32_t CurrentGameScene() {
    if (g_enteringScene != 0) {
        return g_enteringScene;
    }
    const uint32_t manager = Memory::Read32(kRkSystem + kSceneManager);
    const uint32_t scene = manager == 0 ? 0 : Memory::Read32(manager + kCurrentScene);
    if (scene == 0) {
        return 0;
    }
    const uint32_t id = Memory::Read32(scene + kSceneId);
    return id == 0 || id == 5 ? 0 : scene;
}

// The heap behind a scene's EGG::ExpHeap* field, or 0 when there is none or it was destroyed
// (the previous scene's, see the header).
uint32_t SceneRvlHeap(uint32_t scene, uint32_t field) {
    const uint32_t egg = Memory::Read32(scene + field);
    const uint32_t heap = egg == 0 ? 0 : Memory::Read32(egg + kRvlHeap);
    std::lock_guard<std::mutex> guard(g_lock);
    return g_destroyed.count(heap) != 0 ? 0 : heap;
}

bool Inside(uint32_t heap, uint32_t address) {
    return address >= Memory::Read32(heap + kHeapStart) && address < Memory::Read32(heap + kHeapEnd);
}

bool IsArena(uint32_t heap) { return heap != 0 && (heap == g_arenas[0].heap || heap == g_arenas[1].heap); }

// The arena around `address`, or 0.
uint32_t ArenaAt(uint32_t address) {
    for (const Arena& arena : g_arenas) {
        if (arena.heap != 0 && Inside(arena.heap, address)) return arena.heap;
    }
    return 0;
}

uint32_t ArenaSize() {
    uint32_t size = 0;
    for (const Arena& arena : g_arenas) size += arena.heap != 0 ? arena.size : 0;
    return size;
}

// g_lock held. Keeps the arenas' blocks and use, and logs each new 4 MiB of it.
void Count(uint32_t address, const Overflow& block, bool added) {
    if (!IsArena(block.held)) {
        return;
    }
    if (added) {
        g_arenaSpans[address] = address + block.size;
        g_arenaBytes += block.size;
    } else {
        g_arenaSpans.erase(address);
        g_arenaBytes -= std::min(g_arenaBytes, block.size);
    }
    if (g_arenaBytes >= g_arenaLogAt) {
        g_arenaLogAt = (g_arenaBytes / kPeakStep + 1) * kPeakStep;
        RT_LOGF("race-heap", "arena: %u of %u MiB in use\n", g_arenaBytes >> 20, ArenaSize() >> 20);
    }
}

// The heap that really holds `block`, for a call that named `heap`.
uint32_t OwnerHeap(uint32_t heap, uint32_t block) {
    // Whatever heap the call names: EGG::Heap::free without a heap finds one by the block's
    // address, and gets the one below (ArenaAskedHeap).
    if (const uint32_t arena = ArenaAt(block)) {
        return arena;
    }
    std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_blocks.find(block);
    if (it == g_blocks.end() || it->second.asked != heap || Inside(heap, block)) {
        return heap;
    }
    return it->second.held;
}

void Forget(uint32_t block) {
    std::lock_guard<std::mutex> guard(g_lock);
    const auto it = g_blocks.find(block);
    if (it != g_blocks.end()) {
        Count(it->first, it->second, false);
        g_blocks.erase(it);
    }
}

// The heap the game allocated the arena block around `address` from, else the system's debug heap.
uint32_t ArenaAskedHeap(uint32_t address) {
    std::lock_guard<std::mutex> guard(g_lock);
    auto span = g_arenaSpans.upper_bound(address);
    if (span != g_arenaSpans.begin() && address < (--span)->second) {
        const auto block = g_blocks.find(span->first);
        if (block != g_blocks.end()) {
            return block->second.asked;
        }
    }
    return g_arenaParent;
}

void Allocate(CpuContext* ctx, uint32_t heap, uint32_t size, uint32_t alignment) {
    ctx->gpr[3] = heap;
    ctx->gpr[4] = size;
    ctx->gpr[5] = alignment;
    MKW_GUEST_NEXT(80198D88)(ctx);
}

// MEMFreeToExpHeap (0x80199038, RecycleRegion_ 0x80198B40) for many blocks of one ExpHeap, given from
// the highest address down. The free list is sorted by address and the game walks it from its lowest
// block for every free: 146 s for the 1.6 million blocks a 4096-racer race leaves, in one go now.
// The walk goes down the list once instead: each block's place is at or below the last one's.
// MEMiExpHeapHead at heap +0x3C: free list head and tail, used list head and tail. Block head
// (0x10 bytes before the block): u16 signature, u16 attributes (bits 8-14: bytes skipped for the
// alignment before it), +4 size, +8 previous, +0xC next.
class DescendingFree {
public:
    DescendingFree(CpuContext* ctx, uint32_t heap) : ctx_(ctx), heap_(heap), lists_(heap + 0x3C), below_(Memory::Read32(heap + 0x40)) {
        locked_ = (Memory::Read32(heap + 0x38) & 4) != 0;
        if (locked_) Mutex(0x801A7EE4);  // OSLockMutex
    }
    ~DescendingFree() {
        if (locked_) Mutex(0x801A7FC0);  // OSUnlockMutex
    }
    DescendingFree(const DescendingFree&) = delete;
    DescendingFree& operator=(const DescendingFree&) = delete;

    void Free(uint32_t block) {
        const uint32_t head = block - 0x10;
        uint32_t start = head - ((Memory::Read16(head + 2) >> 8) & 0x7F);
        uint32_t end = head + Memory::Read32(head + 4) + 0x10;
        Unlink(lists_ + 8, head);
        while (below_ != 0 && below_ >= start) below_ = Memory::Read32(below_ + 8);
        const uint32_t above = below_ != 0 ? Memory::Read32(below_ + 0xC) : Memory::Read32(lists_);
        if (above != 0 && above == end) {
            end = above + Memory::Read32(above + 4) + 0x10;
            Unlink(lists_, above);
        }
        if (below_ != 0 && below_ + Memory::Read32(below_ + 4) + 0x10 == start) {
            start = below_;
            below_ = Memory::Read32(start + 8);
            Unlink(lists_, start);
        }
        if (end - start < 0x10) return;
        const uint32_t next = below_ != 0 ? Memory::Read32(below_ + 0xC) : Memory::Read32(lists_);
        Memory::Write16(start, 0x4652);  // "FR"
        Memory::Write16(start + 2, 0);
        Memory::Write32(start + 4, end - start - 0x10);
        Memory::Write32(start + 8, below_);
        Memory::Write32(start + 0xC, next);
        Memory::Write32(below_ != 0 ? below_ + 0xC : lists_, start);
        Memory::Write32(next != 0 ? next + 8 : lists_ + 4, start);
    }

private:
    static void Unlink(uint32_t list, uint32_t head) {
        const uint32_t previous = Memory::Read32(head + 8), next = Memory::Read32(head + 0xC);
        Memory::Write32(previous != 0 ? previous + 0xC : list, next);
        Memory::Write32(next != 0 ? next + 8 : list + 4, previous);
    }
    void Mutex(uint32_t function) {
        ctx_->gpr[3] = heap_ + 0x20;
        InvokeIndirectCpu(function, ctx_);
    }

    CpuContext* ctx_;
    uint32_t heap_, lists_;
    uint32_t below_;  // the highest free block below the last one freed
    bool locked_ = false;
};

// MKW100_HEAP_CHECK (tests): what a heap's lists must be once `blocks` of it are free, worked out from
// what they were (free ranges joined where they touch; the used list without the blocks, in its order).
// Two runs cannot be compared for this: the heaps' addresses and contents vary a little from run to run.
class ExpectedLists {
public:
    ExpectedLists(uint32_t heap, const std::vector<uint32_t>& blocks) : heap_(heap) {
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        for (uint32_t b = Memory::Read32(heap + 0x3C); b != 0; b = Memory::Read32(b + 0xC)) {
            ranges.emplace_back(b, b + 0x10 + Memory::Read32(b + 4));
        }
        std::unordered_set<uint32_t> gone;
        for (const uint32_t block : blocks) {
            const uint32_t head = block - 0x10;
            gone.insert(head);
            ranges.emplace_back(head - ((Memory::Read16(head + 2) >> 8) & 0x7F), block + Memory::Read32(head + 4));
        }
        std::sort(ranges.begin(), ranges.end());
        for (const auto& r : ranges) {
            if (!free_.empty() && free_.back().second == r.first) free_.back().second = r.second;
            else free_.push_back(r);
        }
        for (uint32_t b = Memory::Read32(heap + 0x44); b != 0; b = Memory::Read32(b + 0xC)) {
            if (!gone.count(b)) used_.push_back(b);
        }
    }
    void Compare() const {
        size_t wrong = 0, i = 0;
        uint32_t previous = 0;
        for (uint32_t b = Memory::Read32(heap_ + 0x3C); b != 0 && i < 4000000; previous = b, b = Memory::Read32(b + 0xC), ++i) {
            wrong += i >= free_.size() || b != free_[i].first || b + 0x10 + Memory::Read32(b + 4) != free_[i].second ||
                     Memory::Read32(b + 8) != previous || Memory::Read16(b) != 0x4652;
        }
        wrong += i != free_.size() || Memory::Read32(heap_ + 0x40) != previous;
        const size_t freeBlocks = i;
        previous = 0;
        i = 0;
        for (uint32_t b = Memory::Read32(heap_ + 0x44); b != 0 && i < 4000000; previous = b, b = Memory::Read32(b + 0xC), ++i) {
            wrong += i >= used_.size() || b != used_[i] || Memory::Read32(b + 8) != previous || Memory::Read16(b) != 0x5544;
        }
        wrong += i != used_.size() || Memory::Read32(heap_ + 0x48) != previous;
        RT_LOGF("race-heap", "lists of 0x%08X after emptying: %zu free, %zu used, %zu wrong%s\n", heap_, freeBlocks, i, wrong,
                wrong ? " LISTS DIFFER" : "");
    }

private:
    uint32_t heap_;
    std::vector<std::pair<uint32_t, uint32_t>> free_;
    std::vector<uint32_t> used_;
};

// Before `heap` is emptied or destroyed: free its blocks that live in other heaps, and forget the
// blocks that live in it (they go with it), and the shared kart archives in it.
void ReleaseOverflow(CpuContext* ctx, uint32_t heap, bool destroyed) {
    if (heap != 0) KartShare_ForgetHeap(Memory::Read32(heap + kHeapStart), Memory::Read32(heap + kHeapEnd));
    std::vector<std::pair<uint32_t, uint32_t>> release;  // block, holding heap
    {
        std::lock_guard<std::mutex> guard(g_lock);
        if (destroyed) {
            g_destroyed.insert(heap);
        }
        if (g_blocks.empty()) {
            return;
        }
        for (auto it = g_blocks.begin(); it != g_blocks.end();) {
            if (it->second.asked == heap) {
                release.emplace_back(it->first, it->second.held);
                Count(it->first, it->second, false);
                it = g_blocks.erase(it);
            } else if (it->second.held == heap) {
                it = g_blocks.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (release.empty()) {
        return;
    }
    // Heap by heap, from the highest address down (DescendingFree). In the map's order, one game call
    // each, emptying the course intro's heaps took most of the 25 minutes a 2048-racer race took to
    // load. The free lists end up the same either way.
    std::sort(release.begin(), release.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first > b.first;
    });
    const auto start = std::chrono::steady_clock::now();
    const CpuContext saved = *ctx;
    // MKW100_TEST_GAME_FREE (tests): the game's own free, block by block.
    static const bool gameFree = std::getenv("MKW100_TEST_GAME_FREE") != nullptr;
    static const bool check = std::getenv("MKW100_HEAP_CHECK") != nullptr;
    std::vector<ExpectedLists> expected;
    for (size_t i = 0; check && i < release.size();) {
        const uint32_t held = release[i].second;
        std::vector<uint32_t> blocks;
        for (; i < release.size() && release[i].second == held; ++i) blocks.push_back(release[i].first);
        expected.emplace_back(held, blocks);
    }
    for (size_t i = 0; i < release.size();) {
        const uint32_t held = release[i].second;
        if (gameFree) {
            ctx->gpr[3] = held;
            ctx->gpr[4] = release[i++].first;
            MKW_GUEST_NEXT(80199038)(ctx);
            continue;
        }
        DescendingFree free(ctx, held);
        for (; i < release.size() && release[i].second == held; ++i) free.Free(release[i].first);
        HeapFreeIndex::Forget(held);
    }
    *ctx = saved;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    for (const ExpectedLists& lists : expected) lists.Compare();
    if (ms >= 100) {
        RT_LOGF("race-heap", "heap 0x%08X emptied: %zu blocks made elsewhere freed in %lld ms\n", heap, release.size(),
                static_cast<long long>(ms));
    }
}

// The debug heap that outlives every scene, as seen from a createScene call for a scene under
// `parent`: the system's when the root scene itself is being created, else the root scene's.
uint32_t PermanentDebugHeap(const CpuContext* ctx, uint32_t parent) {
    uint32_t egg = 0;
    if (parent == 0) {
        const uint32_t heaps = Memory::Read32(ctx->gpr[13] - kRootHeapsSda);
        egg = heaps == 0 ? 0 : Memory::Read32(heaps + kRootHeapDebug);
    } else {
        uint32_t top = parent;
        for (uint32_t depth = 0; depth < 8 && Memory::Read32(top + kSceneParent) != 0; ++depth) {
            top = Memory::Read32(top + kSceneParent);
        }
        egg = Memory::Read32(top + kSceneHeapDebug);
    }
    return egg == 0 ? 0 : Memory::Read32(egg + kRvlHeap);
}

// Makes the arenas (see the header).
void CreateArena(CpuContext* ctx, uint32_t parent) {
    const uint32_t debug = PermanentDebugHeap(ctx, parent);
    if (debug == 0) {
        return;
    }
    const CpuContext saved = *ctx;
    static bool logged = false;
    if (static bool pooled = false; !pooled) {  // the custom voices' clips are in front of the first one
        pooled = true;
        g_arenas[0].start += CxVoices::PoolSize();
        g_arenas[0].size -= CxVoices::PoolSize();
    }
    for (Arena& arena : g_arenas) {
        if (arena.start == Memory::kExtraRam2CachedBase && !Memory::HasExtraRam2()) continue;
        ctx->gpr[3] = arena.start;
        ctx->gpr[4] = arena.size;
        ctx->gpr[5] = kArenaFlags;
        InvokeIndirectCpu(kCreateExpHeapEx, ctx);
        arena.heap = ctx->gpr[3];
        if (arena.heap != 0 || !logged) {
            RT_LOGF("race-heap", "arena: %u MiB at 0x%08X%s\n", arena.size >> 20, arena.start,
                    arena.heap != 0 ? "" : " (not made; big races will not load)");
        }
        *ctx = saved;
    }
    logged = true;
    g_arenaParent = debug;
}

// MKW100_HEAP_TIMING (tests): host time spent in MEMFreeToExpHeap and MEMAllocFromExpHeapEx, logged
// and reset at every race start, to see what makes scene changes past 1024 racers take minutes.
namespace race_heap_timing {
std::atomic<uint64_t> g_freeNs{0}, g_allocNs{0}, g_frees{0}, g_allocs{0};
bool On() {
    static const bool on = std::getenv("MKW100_HEAP_TIMING") != nullptr;
    return on;
}
uint64_t Now() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
void Report() {
    RT_LOGF("race-heap", "timing: %llu frees %llu ms, %llu allocations %llu ms since the last race start\n",
            (unsigned long long)g_frees.exchange(0), (unsigned long long)(g_freeNs.exchange(0) / 1000000),
            (unsigned long long)g_allocs.exchange(0), (unsigned long long)(g_allocNs.exchange(0) / 1000000));
}
} // namespace race_heap_timing

// MKW100_HEAP_CENSUS (tests): the bytes each call chain allocates from GameScene::enter to the first
// race's start, the top chains logged then ([race-heap] census), to see what grows per racer.
namespace race_heap_census {
using Chain = std::array<uint32_t, 6>;
struct Use { uint64_t bytes = 0; uint32_t count = 0; };
std::mutex g_mutex;
std::map<Chain, Use> g_uses;
int g_state = -1;  // -1 unread, 0 off or done, 1 counting

bool Counting() {
    if (g_state < 0) g_state = std::getenv("MKW100_HEAP_CENSUS") ? 1 : 0;
    return g_state == 1;
}

// The caller's return address, then the saved LRs up the guest stack's back chain.
Chain Walk(const CpuContext* ctx) {
    Chain c{};
    c[0] = ctx->lr;
    uint32_t sp = ctx->gpr[1];
    for (size_t i = 1; i < c.size(); ++i) {
        if (sp < 0x80000000u || sp >= 0x81800000u) break;
        sp = Memory::Read32(sp);
        if (sp < 0x80000000u || sp >= 0x81800000u) break;
        c[i] = Memory::Read32(sp + 4);
    }
    return c;
}

void Record(const Chain& chain, uint32_t size) {
    std::lock_guard lock(g_mutex);
    Use& u = g_uses[chain];
    u.bytes += size;
    ++u.count;
}

void Report() {
    std::vector<std::pair<Chain, Use>> top;
    uint64_t total = 0;
    {
        std::lock_guard lock(g_mutex);
        for (const auto& [chain, use] : g_uses) { top.push_back({chain, use}); total += use.bytes; }
        g_uses.clear();
    }
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
    RT_LOGF("race-heap", "census: %llu KB in %zu call chains from scene enter to race start\n",
            (unsigned long long)(total >> 10), top.size());
    for (size_t i = 0; i < top.size() && i < 60; ++i) {
        const Chain& c = top[i].first;
        RT_LOGF("race-heap", "census %2zu: %7llu KB %6u blocks  %08X %08X %08X %08X %08X %08X\n", i,
                (unsigned long long)(top[i].second.bytes >> 10), top[i].second.count, c[0], c[1], c[2], c[3], c[4], c[5]);
    }
}
} // namespace race_heap_census

// MKW100_HEAP_CHECK (tests): the race scene's struct heaps' block lists are checked every 30 race
// frames and before a heap is emptied; the first broken block header is logged with the block in
// front of it and the call chain that allocated that one (a stray write past an object's end).
namespace race_heap_check {
using Chain = race_heap_census::Chain;
std::mutex g_mutex;
std::map<uint32_t, std::pair<Chain, uint32_t>> g_made;  // block -> its allocation chain and size
int g_state = -1;
std::unordered_set<uint32_t> g_reported;  // heaps already reported broken

bool On() {
    if (g_state < 0) g_state = std::getenv("MKW100_HEAP_CHECK") ? 1 : 0;
    return g_state == 1;
}

void Made(uint32_t block, const Chain& chain, uint32_t size) {
    std::lock_guard lock(g_mutex);
    g_made[block] = {chain, size};
}

// MEMiExpHeapHead: heap start +0x18, end +0x1C; free list head +0x3C, used list head +0x44.
// Block header (0x10 before the block): u16 'UD' used / 'FR' free, u16 attribute, u32 size,
// prev, next.
void Check(uint32_t heap, const char* name, const char* when) {
    if (heap < 0x80000000u) return;
    {
        std::lock_guard lock(g_mutex);
        if (g_reported.count(heap)) return;
    }
    const uint32_t start = Memory::Read32(heap + 0x18), end = Memory::Read32(heap + 0x1C);
    struct Bad { uint32_t header = 0; const char* what = nullptr; };
    std::vector<uint32_t> headers;
    Bad bad;
    for (int list = 0; list < 2 && !bad.header; ++list) {
        const uint32_t signature = list == 0 ? 0x5544 : 0x4652;  // UD, FR
        uint32_t previous = 0;
        uint32_t h = Memory::Read32(heap + (list == 0 ? 0x44 : 0x3C));
        for (uint32_t n = 0; h != 0 && n < 4000000; ++n) {
            if (h < start || h + 0x10 > end || (h & 3)) { bad = {previous, "next link leaves the heap"}; break; }
            if ((Memory::Read32(h) >> 16) != signature) { bad = {h, "wrong signature"}; break; }
            if (Memory::Read32(h + 8) != previous) { bad = {h, "prev link does not match"}; break; }
            const uint32_t size = Memory::Read32(h + 4);
            if (h + 0x10 + size > end) { bad = {h, "size runs past the heap"}; break; }
            if (list == 0) headers.push_back(h);
            previous = h;
            h = Memory::Read32(h + 0xC);
        }
    }
    if (!bad.header) return;
    {
        std::lock_guard lock(g_mutex);
        g_reported.insert(heap);
    }
    RT_LOGF("race-heap", "check (%s): %s heap 0x%08X broken at block header 0x%08X (%s): %08X %08X %08X %08X\n",
            when, name, heap, bad.header, bad.what, Memory::Read32(bad.header), Memory::Read32(bad.header + 4),
            Memory::Read32(bad.header + 8), Memory::Read32(bad.header + 12));
    std::sort(headers.begin(), headers.end());
    auto it = std::lower_bound(headers.begin(), headers.end(), bad.header);
    for (int k = 0; k < 3 && it != headers.begin(); ++k) {
        --it;
        const uint32_t block = *it + 0x10;
        Chain chain{};
        uint32_t asked = 0;
        {
            std::lock_guard lock(g_mutex);
            if (auto m = g_made.find(block); m != g_made.end()) { chain = m->second.first; asked = m->second.second; }
        }
        RT_LOGF("race-heap", "check:   block 0x%08X size 0x%X (asked 0x%X) ends 0x%08X, made by %08X %08X %08X %08X %08X %08X\n",
                block, Memory::Read32(*it + 4), asked, block + Memory::Read32(*it + 4), chain[0], chain[1], chain[2],
                chain[3], chain[4], chain[5]);
    }
}
} // namespace race_heap_check

// MKW100_HEAP_GUARD (tests): every kart's ShadowModelDirector allocates an 8-byte block in
// ModelDirector's constructor (0x8055B344, from ShadowModelDirector::__ct 0x805B89C0); the block
// allocated after it (0xF0 bytes, a G3D scene model) is where race 2 of a 1024-racer Grand Prix
// found single bytes set to 1 or to a racer number's low byte (header or vtable). Those "victims"
// are numbered per kart load and checked on every 16th allocation and every race frame check;
// the first changed one is logged with the allocation chains around it. MKW100_WATCH_VICTIM=n with
// MKW100_WATCH_LOAD=l arms the hardware write watch (write_watch.cpp) on victim n of load l.
namespace race_heap_guard {
using Chain = race_heap_census::Chain;
struct Victim { uint32_t header = 0; uint32_t ordinal = 0; uint32_t words[5] = {}; bool sealed = false; bool trapped = false; };
std::mutex g_mutex;
int g_state = -1;
std::vector<Victim> g_victims;
bool g_pending = false;
uint32_t g_load = 0, g_ordinal = 0, g_allocs = 0;
std::chrono::steady_clock::time_point g_lastShadow{};
Chain g_lastChain{};
bool g_reported = false;
uint32_t g_reports = 0;
uint32_t g_watchVictim = 0, g_watchLoad = 0, g_watchAttr = 0;
uint32_t g_trapLow = 0, g_trapHigh = 0, g_trapLoad = 0;  // MKW100_HEAP_TRAP_LOAD: only in that load  // MKW100_HEAP_TRAP=low-high: odd victims in range get page traps
bool g_watchArmed = false;

bool On() {
    if (g_state < 0) {
        g_state = std::getenv("MKW100_HEAP_GUARD") ? 1 : 0;
        if (const char* v = std::getenv("MKW100_WATCH_VICTIM")) g_watchVictim = uint32_t(std::strtoul(v, nullptr, 0));
        if (const char* l = std::getenv("MKW100_WATCH_LOAD")) g_watchLoad = uint32_t(std::strtoul(l, nullptr, 0));
        // MKW100_WATCH_ATTR: instead the first victim from MKW100_WATCH_VICTIM on whose header has
        // this attribute (the damaged ones had 0x0803).
        if (const char* a = std::getenv("MKW100_WATCH_ATTR")) g_watchAttr = uint32_t(std::strtoul(a, nullptr, 0));
        if (const char* t = std::getenv("MKW100_HEAP_TRAP")) {
            char* end = nullptr;
            g_trapLow = uint32_t(std::strtoul(t, &end, 0));
            g_trapHigh = end && *end == '-' ? uint32_t(std::strtoul(end + 1, nullptr, 0)) : g_trapLow;
        }
        if (const char* l = std::getenv("MKW100_HEAP_TRAP_LOAD")) g_trapLoad = uint32_t(std::strtoul(l, nullptr, 0));
    }
    return g_state == 1;
}

void Seal(Victim& v) {
    for (int i = 0; i < 4; ++i) v.words[i] = Memory::Read32(v.header + 4u * i);
    v.words[4] = Memory::Read32(v.header + 0x10);  // vtable
    v.sealed = true;
    WideBytes::Trap(v.header, 5, true);  // a racer byte store into these words logs its writer
}

void Unseal(Victim& v) {
    if (v.sealed && v.header) WideBytes::Trap(v.header, 5, false);
    if (v.trapped && v.header) WriteWatch::TrapWords(v.header, 5, false);
    v.trapped = false;
    v.sealed = false;
}

// g_mutex held.
void CheckAll(const char* when, const Chain& now) {
    if (g_reported) return;
    for (Victim& v : g_victims) {
        if (!v.sealed) continue;
        uint32_t w[5];
        for (int i = 0; i < 4; ++i) w[i] = Memory::Read32(v.header + 4u * i);
        w[4] = Memory::Read32(v.header + 0x10);
        // Links change as neighbours come and go: 0, or another block's header ('UD' or 'FR'). A
        // byte of 1 or of a racer number makes them point elsewhere.
        const auto linkOk = [](uint32_t old, uint32_t a) {
            if (a == old || a == 0) return true;
            if ((a & 3) != 0 || !Memory::IsObjectRam(a)) return false;
            const uint32_t sig = Memory::Read32(a) >> 16;
            return sig == 0x5544 || sig == 0x4652;
        };
        if (w[0] == v.words[0] && w[1] == v.words[1] && linkOk(v.words[2], w[2]) && linkOk(v.words[3], w[3]) &&
            w[4] == v.words[4]) {
            continue;
        }
        if ((w[0] >> 16) != 0x5544 && w[0] != v.words[0] && ((w[0] >> 16) == 0x4652 || w[0] == 0)) {
            Unseal(v);  // freed, or its heap emptied: no longer watched
            continue;
        }
        if (++g_reports >= 6) g_reported = true;
        RT_LOGF("heap-guard", "load %u victim %u (header 0x%08X) changed (%s): %08X %08X %08X %08X vt %08X, was %08X %08X %08X %08X vt %08X\n",
                g_load, v.ordinal, v.header, when, w[0], w[1], w[2], w[3], w[4], v.words[0], v.words[1], v.words[2],
                v.words[3], v.words[4]);
        Unseal(v);  // reported once
        RT_LOGF("heap-guard", "  last clean allocation by %08X %08X %08X %08X %08X %08X\n", g_lastChain[0], g_lastChain[1],
                g_lastChain[2], g_lastChain[3], g_lastChain[4], g_lastChain[5]);
        RT_LOGF("heap-guard", "  found at allocation by %08X %08X %08X %08X %08X %08X\n", now[0], now[1], now[2], now[3],
                now[4], now[5]);
        return;
    }
}

// After every allocation (game thread or not).
void Allocated(uint32_t block, const Chain& chain) {
    bool arm = false;
    uint32_t armAt = 0;
    {
        std::lock_guard lock(g_mutex);
        if (g_pending) {
            g_pending = false;
            Victim v;
            v.header = block - 0x10;
            v.ordinal = g_ordinal;
            g_victims.push_back(v);
            if (!g_watchArmed && g_watchVictim != 0 && g_load == g_watchLoad &&
                (g_watchAttr != 0 ? g_ordinal >= g_watchVictim && (Memory::Read32(v.header) & 0xFFFF) == g_watchAttr &&
                                      v.header >= 0x90000000u  // the damaged ones were all in MEM2
                                  : g_ordinal == g_watchVictim)) {
                arm = true;
                armAt = v.header;
                g_watchArmed = true;
                RT_LOGF("heap-guard", "watching victim %u (header 0x%08X)\n", g_ordinal, v.header);
            }
        }
        if (chain[2] == 0x8055B344u && chain[3] == 0x805B89C0u) {
            const auto now = std::chrono::steady_clock::now();
            if (g_victims.empty() || now - g_lastShadow > std::chrono::seconds(3)) {
                if (!g_victims.empty()) RT_LOGF("heap-guard", "load %u: %u kart shadows\n", g_load, g_ordinal);
                ++g_load;
                g_ordinal = 0;
                for (Victim& old : g_victims) Unseal(old);
                g_victims.clear();
                g_reported = false;
                g_reports = 0;
            }
            g_lastShadow = now;
            for (Victim& v : g_victims) if (!v.sealed && v.header) Seal(v);
            ++g_ordinal;
            g_pending = true;
        }
        if (++g_allocs % 16 == 0) CheckAll("allocation", chain);
        if (!g_reported) g_lastChain = chain;
    }
    if (arm) WriteWatch::ArmRange(armAt);
}

// A victim freed (its header then merges into a neighbour's free block, which leaves no 'FR'
// signature to tell) or its heap emptied or destroyed: no longer watched.
void Freed(uint32_t block) {
    if (!On()) return;
    std::lock_guard lock(g_mutex);
    for (Victim& v : g_victims) if (v.header + 0x10 == block) Unseal(v), v.header = 0;
}
void FreedRange(uint32_t heap) {
    if (!On() || heap < 0x80000000u) return;
    const uint32_t start = Memory::Read32(heap + kHeapStart), end = Memory::Read32(heap + kHeapEnd);
    std::lock_guard lock(g_mutex);
    for (Victim& v : g_victims) if (v.header >= start && v.header < end) Unseal(v), v.header = 0;
}

void Frame() {
    std::lock_guard lock(g_mutex);
    for (Victim& v : g_victims) if (!v.sealed && v.header) Seal(v);
    if (g_trapHigh != 0 && (g_trapLoad == 0 || g_load == g_trapLoad)) {
        uint32_t trapped = 0;
        for (Victim& v : g_victims) {
            if (!v.sealed || v.trapped || !v.header || (v.ordinal & 1) == 0 || v.ordinal < g_trapLow || v.ordinal > g_trapHigh) continue;
            WriteWatch::TrapWords(v.header, 5, true);
            v.trapped = true;
            ++trapped;
        }
        if (trapped) RT_LOGF("heap-guard", "load %u: page traps on %u victims (%u-%u, odd)\n", g_load, trapped, g_trapLow, g_trapHigh);
    }
    CheckAll("race frame", Chain{});
}
} // namespace race_heap_guard

} // namespace

// EGG::SceneManager::createScene(this, id, parent): before the first scene's heaps exist.
extern "C" void RaceHeap_CreateScene_8023b0e4(CpuContext* ctx) {
    if (g_arenas[0].heap == 0) {
        CreateArena(ctx, ctx->gpr[5]);
    }
    HeapFreeIndex::ForgetAll();  // the old scene's heaps are gone
    MKW_GUEST_NEXT(8023B0E4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8023B0E4, RaceHeap_CreateScene_8023b0e4, "RaceHeap_CreateScene_8023b0e4");

// GameScene::enter(scene): the scene being entered owns the heaps until it becomes current.
extern "C" void RaceHeap_GameSceneEnter_8051ab58(CpuContext* ctx) {
    TestProfiler_StartLoad();  // MKW100_TEST_PROFILE_LOAD only
    const uint32_t previous = g_enteringScene;
    MiiRacers::OnNewScene();
    g_enteringScene = ctx->gpr[3];
    if (race_heap_census::Counting()) {
        std::lock_guard lock(race_heap_census::g_mutex);
        race_heap_census::g_uses.clear();  // the last scene entered before the race is the race's
    }
    try {
        MKW_GUEST_NEXT(8051AB58)(ctx);
    } catch (...) {
        g_enteringScene = previous;
        throw;
    }
    g_enteringScene = previous;
}
REGISTER_NATIVE_WRAPPER_AS(0x8051AB58, RaceHeap_GameSceneEnter_8051ab58, "RaceHeap_GameSceneEnter_8051ab58");

// The current scene's EGG::ExpHeap* at `field` (kStructsMem1/2, kStructsDebug), 0 without a scene.
uint32_t RaceHeap_CurrentSceneHeap(uint32_t field) {
    const uint32_t scene = CurrentGameScene();
    return scene == 0 ? 0 : Memory::Read32(scene + field);
}

// For pack code that checks a scene heap's free space before it allocates (Item Fever's model
// loads, item_fever.cpp): what the fallback below still has behind the EGG::ExpHeap `egg` in races of more than
// 12 players (structsMem2 and structsDebug behind structsMem1, structsDebug behind structsMem2),
// else 0. EGG::ExpHeap::getTotalFreeSize (0x80226C88) per heap; `ctx` is restored.
uint32_t RaceHeap_FallbackFree(CpuContext* ctx, uint32_t egg) {
    if (egg == 0 || !OverflowActive()) {
        return 0;
    }
    const uint32_t scene = CurrentGameScene();
    if (scene == 0) {
        return 0;
    }
    const uint32_t heap = Memory::Read32(egg + kRvlHeap);
    const uint32_t mem1 = SceneRvlHeap(scene, kStructsMem1);
    const uint32_t mem2 = SceneRvlHeap(scene, kStructsMem2);
    std::vector<uint32_t> behind;
    if (heap != 0 && heap == mem1) {
        behind = {kStructsMem2, kStructsDebug};
    } else if (heap != 0 && heap == mem2) {
        behind = {kStructsDebug};
    }
    uint64_t free = 0;
    const CpuContext saved = *ctx;
    for (const uint32_t field : behind) {
        if (SceneRvlHeap(scene, field) == 0) continue;
        ctx->gpr[3] = Memory::Read32(scene + field);
        InvokeIndirectCpu(0x80226C88, ctx);
        free += ctx->gpr[3];
        *ctx = saved;
    }
    return uint32_t(std::min<uint64_t>(free, 0x7FFFFFFFu));
}

void RaceHeap_LogUse(CpuContext* ctx, const char* when) {
    const uint32_t scene = CurrentGameScene();
    if (scene == 0) return;
    const uint32_t fields[5] = {kArchivesMem1, kArchivesMem2, kStructsMem1, kStructsMem2, kStructsDebug};
    // The free list's block sizes added up here, read only: EGG::ExpHeap::getTotalFreeSize takes the
    // heap's lock, and calling it changed a 255-racer test race (a loading thread held it).
    (void)ctx;
    uint32_t free[5] = {};
    for (int i = 0; i < 5; ++i) {
        const uint32_t heap = SceneRvlHeap(scene, fields[i]);
        if (heap == 0) continue;
        uint32_t block = Memory::Read32(heap + 0x3C);  // MEMiExpHeapHead free list head
        for (uint32_t n = 0; block != 0 && n < 1000000; ++n) {
            free[i] += Memory::Read32(block + 4);
            block = Memory::Read32(block + 0xC);
        }
    }
    uint32_t arena = 0;
    {
        std::lock_guard<std::mutex> guard(g_lock);
        arena = g_arenaBytes;
    }
    RT_LOGF("race-heap", "%s: free KB archives mem1 %u mem2 %u, structs mem1 %u mem2 %u debug %u; arena %u of %u KB in use\n",
            when, free[0] >> 10, free[1] >> 10, free[2] >> 10, free[3] >> 10, free[4] >> 10, arena >> 10, ArenaSize() >> 10);
    if (race_heap_timing::On() && std::string_view(when) == "race start") {
        race_heap_timing::Report();
        HeapFreeIndex::Report();
    }
    if (std::string_view(when) == "race start" && TestProfiler_LoadMode()) TestProfiler_Dump();
    if (race_heap_census::Counting() && std::string_view(when) == "race start") {
        race_heap_census::g_state = 0;
        race_heap_census::Report();
    }
}

void RaceHeap_Check(const char* when) {
    if (race_heap_guard::On()) race_heap_guard::Frame();
    if (!race_heap_check::On()) return;
    const uint32_t scene = CurrentGameScene();
    if (scene == 0) return;
    race_heap_check::Check(SceneRvlHeap(scene, kStructsMem1), "structs mem1", when);
    race_heap_check::Check(SceneRvlHeap(scene, kStructsMem2), "structs mem2", when);
    race_heap_check::Check(SceneRvlHeap(scene, kStructsDebug), "structs debug", when);
    for (const Arena& arena : g_arenas) race_heap_check::Check(arena.heap, "arena", when);
}

// MEMAllocFromExpHeapEx(heap, size, alignment)
extern "C" void MEM_AllocFromExpHeapEx_80198d88(CpuContext* ctx) {
    const uint32_t heap = ctx->gpr[3];
    const uint32_t size = ctx->gpr[4];
    const uint32_t alignment = ctx->gpr[5];
    const bool counting = race_heap_census::Counting();
    const bool checking = race_heap_check::On();
    const bool guarding = race_heap_guard::On();
    const race_heap_census::Chain chain = counting || checking || guarding ? race_heap_census::Walk(ctx) : race_heap_census::Chain{};
    const uint64_t allocStart = race_heap_timing::On() ? race_heap_timing::Now() : 0;
    MKW_GUEST_NEXT(80198D88)(ctx);
    if (allocStart != 0) {
        race_heap_timing::g_allocNs += race_heap_timing::Now() - allocStart;
        ++race_heap_timing::g_allocs;
    }
    if (counting && ctx->gpr[3] != 0) race_heap_census::Record(chain, size);
    if (checking && ctx->gpr[3] != 0) race_heap_check::Made(ctx->gpr[3], chain, size);
    if (guarding && ctx->gpr[3] != 0) race_heap_guard::Allocated(ctx->gpr[3], chain);
    if (ctx->gpr[3] != 0) {
        // A block given out again keeps no racer value past 255 from its last owner.
        if (WideBytes::Enabled()) WideBytes::Forget(ctx->gpr[3], size);
        return;
    }
    if (!OverflowActive()) {
        return;
    }
    const uint32_t scene = CurrentGameScene();
    if (scene == 0) {
        return;
    }
    const uint32_t mem1 = SceneRvlHeap(scene, kStructsMem1);
    const uint32_t mem2 = SceneRvlHeap(scene, kStructsMem2);
    const uint32_t debug = SceneRvlHeap(scene, kStructsDebug);
    uint32_t held = 0;
    const auto place = [&](uint32_t target) {
        if (held == 0 && target != 0 && target != heap) {
            Allocate(ctx, target, size, alignment);
            held = ctx->gpr[3] != 0 ? target : 0;
        }
    };
    const auto placeObject = [&] {
        place(g_arenas[1].heap);
        place(g_arenas[0].heap);
    };
    if (heap != 0 && heap == mem1) {
        place(mem2);
        place(debug);
        placeObject();
    } else if (heap != 0 && heap == mem2) {
        place(debug);
        placeObject();
    } else if (heap != 0 && heap == debug) {
        placeObject();
    } else if (heap != 0 && (heap == SceneRvlHeap(scene, kArchivesMem1) ||
                             heap == SceneRvlHeap(scene, kArchivesMem2))) {
        place(g_arenas[0].heap);
        place(g_arenas[1].heap);
    } else {
        // Another heap: the game gets null. Logged (first 20), since it usually crashes later.
        static uint32_t logged = 0;
        if (logged < 20) {
            ++logged;
            RT_LOGF("race-heap", "allocation failed outside the scene heaps: size=%u heap=0x%08X lr=0x%08X\n", size,
                    heap, ctx->lr);
        }
        return;
    }
    if (held == 0) {
        ctx->gpr[3] = 0;
        RT_LOGF("race-heap", "out of memory: size=%u asked=0x%08X (mem1=0x%08X mem2=0x%08X debug=0x%08X), arenas %u of %u MiB in use\n",
                size, heap, mem1, mem2, debug, g_arenaBytes >> 20, ArenaSize() >> 20);
        return;
    }
    const uint32_t block = ctx->gpr[3];
    if (counting) race_heap_census::Record(chain, size);
    if (checking) race_heap_check::Made(block, chain, size);
    if (guarding) race_heap_guard::Allocated(block, chain);
    if (WideBytes::Enabled()) WideBytes::Forget(block, size);
    std::lock_guard<std::mutex> guard(g_lock);
    const Overflow made{heap, held, size};
    g_blocks[block] = made;
    Count(block, made, true);
}
REGISTER_NATIVE_WRAPPER_AS(0x80198D88, MEM_AllocFromExpHeapEx_80198d88, "MEM_AllocFromExpHeapEx_80198d88");

// MEMFindContainHeap(address): the innermost heap around an address. EGG::Heap::free without a heap
// and EGG::Heap::findContainHeap look the result up among the game's heaps, where the arena is
// not: a block there would never be freed, and "the heap of this object" would be none. The game
// gets the heap it allocated the block from instead (whose free comes back here by address).
extern "C" void MEM_FindContainHeap_80198658(CpuContext* ctx) {
    const uint32_t address = ctx->gpr[3];
    MKW_GUEST_NEXT(80198658)(ctx);
    if (IsArena(ctx->gpr[3])) {
        ctx->gpr[3] = ArenaAskedHeap(address);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80198658, MEM_FindContainHeap_80198658, "MEM_FindContainHeap_80198658");

// MEMFreeToExpHeap(heap, block)
extern "C" void MEM_FreeToExpHeap_80199038(CpuContext* ctx) {
    const uint32_t block = ctx->gpr[4];
    ctx->gpr[3] = OwnerHeap(ctx->gpr[3], block);
    Forget(block);
    race_heap_guard::Freed(block);
    const uint64_t freeStart = race_heap_timing::On() ? race_heap_timing::Now() : 0;
    MKW_GUEST_NEXT(80199038)(ctx);
    if (freeStart != 0) {
        race_heap_timing::g_freeNs += race_heap_timing::Now() - freeStart;
        ++race_heap_timing::g_frees;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80199038, MEM_FreeToExpHeap_80199038, "MEM_FreeToExpHeap_80199038");

// nw4r::g3d::ResMatTevColor::CopyTo(this, dst) (0x80050570): copies 128 bytes of TEV colour
// registers into a model's material buffer (ScnMdl::CleanMatBuffer). At 1024 racers in the second
// race a copy landed on a kart's shadow block and the heap header after it (MKW100_HEAP_TRAP). With
// the heap guard on, a copy over a sealed header word is logged with its guest call chain and the
// callee-saved registers (one of them is the ScnMdl), each with its first word and the word 0x10
// before it (a heap block header when it starts a block).
extern "C" void RaceHeap_TevColorCopyTo_80050570(CpuContext* ctx) {
    const uint32_t dst = ctx->gpr[4];
    if (race_heap_guard::On() && WideBytes::Trapped(dst, 128)) {
        static uint32_t logged = 0;
        if (logged < 12) {
            ++logged;
            uint32_t chain[6] = {ctx->lr, 0, 0, 0, 0, 0};
            uint32_t sp = ctx->gpr[1];
            for (int i = 1; i < 6; ++i) {
                if (sp < 0x80000000u || sp >= 0x81800000u) break;
                sp = Memory::Read32(sp);
                if (sp < 0x80000000u || sp >= 0x81800000u) break;
                chain[i] = Memory::Read32(sp + 4);
            }
            RT_LOGF("heap-guard", "TEV colour copy over a sealed header: dst 0x%08X src res 0x%08X from %08X %08X %08X %08X %08X %08X\n",
                    dst, ctx->gpr[3], chain[0], chain[1], chain[2], chain[3], chain[4], chain[5]);
            const auto ram = [](uint32_t a) { return Memory::IsObjectRam(a) && Memory::IsObjectRam(a + 0xF); };
            for (int r = 24; r < 32; ++r) {
                const uint32_t v = ctx->gpr[r];
                RT_LOGF("heap-guard", "  r%d 0x%08X: +0 %08X, -0x10 %08X %08X %08X %08X\n", r, v, ram(v) ? Memory::Read32(v) : 0,
                        ram(v) ? Memory::Read32(v - 0x10) : 0, ram(v) ? Memory::Read32(v - 0xC) : 0,
                        ram(v) ? Memory::Read32(v - 8) : 0, ram(v) ? Memory::Read32(v - 4) : 0);
            }
        }
    }
    MKW_GUEST_NEXT(80050570)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80050570, RaceHeap_TevColorCopyTo_80050570, "RaceHeap_TevColorCopyTo_80050570");

// nw4r::g3d::ScnMdl::G3dProc(this, task, param, info) (0x80074770): with page traps on
// (MKW100_HEAP_TRAP), the model being processed is named in a trap report.
extern "C" void RaceHeap_ScnMdlG3dProc_80074770(CpuContext* ctx) {
    // skip the translated prologue when this model has the requested task disabled
    const uint32_t task = ctx->gpr[4];
    if (gFastRaceSceneTasks && task - 1 < 8 && (Memory::Read32(ctx->gpr[3] + 0xCC) & (1u << (task - 1)))) return;
    static const bool trapping = std::getenv("MKW100_HEAP_TRAP") != nullptr;
    const auto next = MKW_GUEST_NEXT(80074770);
    if (!trapping && KartBatch::Draw(ctx, false, next)) return;
    const LightPool::Drawing drawing(ctx->gpr[3], task);
    if (!trapping) return next(ctx);
    WriteWatch::SetContext(ctx->gpr[3]);
    MKW_GUEST_NEXT(80074770)(ctx);
    WriteWatch::SetContext(0);
}
REGISTER_NATIVE_WRAPPER_AS(0x80074770, RaceHeap_ScnMdlG3dProc_80074770, "RaceHeap_ScnMdlG3dProc_80074770");

// MEMResizeForMBlockExpHeap(heap, block, size)
extern "C" void MEM_ResizeForMBlockExpHeap_80198e38(CpuContext* ctx) {
    const uint32_t heap = OwnerHeap(ctx->gpr[3], ctx->gpr[4]);
    ctx->gpr[3] = heap;
    MKW_GUEST_NEXT(80198E38)(ctx);
    HeapFreeIndex::Forget(heap);
}
REGISTER_NATIVE_WRAPPER_AS(0x80198E38, MEM_ResizeForMBlockExpHeap_80198e38, "MEM_ResizeForMBlockExpHeap_80198e38");

// MEMCreateExpHeapEx(start, size, flags): a heap at a destroyed heap's address is a heap again.
extern "C" void MEM_CreateExpHeapEx_80198ca8(CpuContext* ctx) {
    MKW_GUEST_NEXT(80198CA8)(ctx);
    if (ctx->gpr[3] != 0) {
        std::lock_guard<std::mutex> guard(g_lock);
        g_destroyed.erase(ctx->gpr[3]);
    }
    HeapFreeIndex::Forget(ctx->gpr[3]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80198CA8, MEM_CreateExpHeapEx_80198ca8, "MEM_CreateExpHeapEx_80198ca8");

// MEMDestroyExpHeap(heap)
extern "C" void MEM_DestroyExpHeap_80198d58(CpuContext* ctx) {
    ReleaseOverflow(ctx, ctx->gpr[3], true);
    race_heap_guard::FreedRange(ctx->gpr[3]);
    HeapFreeIndex::Forget(ctx->gpr[3]);
    MKW_GUEST_NEXT(80198D58)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80198D58, MEM_DestroyExpHeap_80198d58, "MEM_DestroyExpHeap_80198d58");

// EGG::ExpHeap::FreeAll(this)
extern "C" void EGG_ExpHeap_FreeAll_80226ebc(CpuContext* ctx) {
    if (race_heap_check::On()) race_heap_check::Check(Memory::Read32(ctx->gpr[3] + kRvlHeap), "emptied", "before FreeAll");
    ReleaseOverflow(ctx, Memory::Read32(ctx->gpr[3] + kRvlHeap), false);
    race_heap_guard::FreedRange(Memory::Read32(ctx->gpr[3] + kRvlHeap));
    MKW_GUEST_NEXT(80226EBC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80226EBC, EGG_ExpHeap_FreeAll_80226ebc, "EGG_ExpHeap_FreeAll_80226ebc");

// EGG::ExpHeap::destroy(this)
extern "C" void EGG_ExpHeap_Destroy_80226b94(CpuContext* ctx) {
    ReleaseOverflow(ctx, Memory::Read32(ctx->gpr[3] + kRvlHeap), true);
    race_heap_guard::FreedRange(Memory::Read32(ctx->gpr[3] + kRvlHeap));
    MKW_GUEST_NEXT(80226B94)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80226B94, EGG_ExpHeap_Destroy_80226b94, "EGG_ExpHeap_Destroy_80226b94");
