// mkw100: finding room in the game's heaps without walking their free lists.
//
// MEMAllocFromExpHeapEx takes the first free block with room, looked for from the lowest address up
// (AllocFromHead_, 0x8019899C). A block aligned to 32 bytes leaves a gap in front that is too small for
// nearly everything, so a scene's free lists grow with the racer count, and each allocation walked all of
// them, in up to four heaps (race_heap.cpp): 9 of the 12 minutes a 10240-racer race took to load
// (23.12.2026). Giving a block back walks the list too (RecycleRegion_, 0x80198B40).
//
// Here every heap's free blocks are kept in address order in runs of a few hundred, with each run's largest
// block, so a run without room is passed at once. The game's lists stay as they are and the blocks given
// out are the same ones. Past 255 racers only; up to 255 the game's own search runs.

#include "heap_free_index.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace heap_free_index {

// MEMiExpHeapHead at heap +0x3C: free list head and tail, used list head and tail, u16 group, u16 mode.
constexpr uint32_t kLists = 0x3C;
constexpr uint32_t kMode = 0x12;  // bit 0: the smallest block with room instead of the first
// Block head, 0x10 bytes before the data: u16 signature, u16 attributes (bits 8-14: bytes in front that
// belong to it, too few for a block), +4 size, +8 previous, +0xC next.
constexpr uint32_t kHead = 0x10;
constexpr uint32_t kFreeSignature = 0x4652;  // "FR"
constexpr uint32_t kTakeBlock = 0x80198798;  // AllocUsedBlockFromFreeBlock_(lists, free block, data, size, from the end)
constexpr size_t kRun = 256;                 // blocks read into a run; it is split at twice that

struct Block { uint32_t head, size; };

class Index {
public:
    struct Place { size_t run, at; };

    // The heap's free list as it is.
    void Read(uint32_t lists) {
        runs_.clear();
        largest_.clear();
        most_ = 0;
        for (uint32_t b = Memory::Read32(lists); b != 0; b = Memory::Read32(b + 0xC)) {
            if (runs_.empty() || runs_.back().size() == kRun) {
                runs_.emplace_back();
                largest_.push_back(0);
            }
            const uint32_t size = Memory::Read32(b + 4);
            runs_.back().push_back({b, size});
            largest_.back() = std::max(largest_.back(), size);
            most_ = std::max(most_, size);
        }
    }

    bool InStep(uint32_t lists) const {
        return Memory::Read32(lists) == (runs_.empty() ? 0 : runs_.front().front().head) &&
               Memory::Read32(lists + 4) == (runs_.empty() ? 0 : runs_.back().back().head);
    }

    // The first block with room for `size` bytes at a multiple of `alignment`, and where in it.
    bool Find(uint32_t size, uint32_t alignment, Place& place, uint32_t& data) {
        if (size > most_) return false;
        uint32_t most = 0;
        for (size_t r = 0; r < runs_.size(); ++r) {
            most = std::max(most, largest_[r]);
            if (largest_[r] < size) continue;
            const std::vector<Block>& run = runs_[r];
            for (size_t i = 0; i < run.size(); ++i) {
                if (run[i].size < size) continue;
                const uint32_t start = run[i].head + kHead;
                const uint32_t at = (start + alignment - 1) & ~(alignment - 1);
                if (run[i].size < size + (at - start)) continue;
                place = {r, i};
                data = at;
                return true;
            }
        }
        most_ = most;
        return false;
    }

    // Whether the game's list has the block, between the same two.
    bool Matches(Place p) const {
        const Block& block = runs_[p.run][p.at];
        return Memory::Read16(block.head) == kFreeSignature && Memory::Read32(block.head + 4) == block.size &&
               Memory::Read32(block.head + 8) == Below(p) && Memory::Read32(block.head + 0xC) == Above(p);
    }

    // The block around `address`.
    bool Around(uint32_t address, Place& place) const {
        place = From(address + 1);
        if (!Back(place)) return false;
        const Block& block = runs_[place.run][place.at];
        return address - block.head < kHead + block.size;
    }

    // The game made the used block at `data` out of the block at `p`: what it left in front and behind.
    void Taken(Place p, uint32_t data) {
        const Block old = runs_[p.run][p.at];
        const uint32_t head = data - kHead, end = old.head + kHead + old.size;
        const uint32_t usedStart = head - ((Memory::Read16(head + 2) >> 8) & 0x7F);
        const uint32_t usedEnd = data + Memory::Read32(head + 4);
        const bool front = usedStart > old.head, behind = usedEnd < end;
        const Block rest{usedEnd, end - usedEnd - kHead};
        if (front) {
            Set(p, {old.head, usedStart - old.head - kHead});
            if (behind) Insert({p.run, p.at + 1}, rest);
        } else if (behind) {
            Set(p, rest);
        } else {
            Erase(p);
        }
    }

    // RecycleRegion_: [start, end) is free again, one block with the free blocks it touches.
    bool Recycle(uint32_t lists, uint32_t start, uint32_t end, bool writeList) {
        Place next = From(start);
        if (next.run < runs_.size()) {
            const Block block = runs_[next.run][next.at];
            if (block.head == end) {
                end = block.head + kHead + block.size;
                Erase(next);
                next = From(start);
            }
        }
        Place previous = next;
        if (Back(previous)) {
            const Block block = runs_[previous.run][previous.at];
            if (block.head + kHead + block.size == start) {
                start = block.head;
                Erase(previous);
                next = From(start);
            }
        }
        if (end - start < kHead) return false;
        const Block block{start, end - start - kHead};
        Insert(next, block);
        if (!writeList) return true;
        const Place at = From(start);
        const uint32_t below = Below(at), above = Above(at);
        Memory::Write16(start, uint16_t(kFreeSignature));
        Memory::Write16(start + 2, 0);
        Memory::Write32(start + 4, block.size);
        Memory::Write32(start + 8, below);
        Memory::Write32(start + 0xC, above);
        Memory::Write32(below != 0 ? below + 0xC : lists, start);
        Memory::Write32(above != 0 ? above + 8 : lists + 4, start);
        return true;
    }

    // MKW100_TEST_HEAP_VERIFY: the game's whole list against this.
    size_t Differences(uint32_t lists) const {
        size_t wrong = 0;
        uint32_t b = Memory::Read32(lists), previous = 0;
        for (const std::vector<Block>& run : runs_) {
            uint32_t largest = 0;
            for (const Block& block : run) {
                if (b != block.head) return wrong + 1;
                wrong += Memory::Read16(b) != kFreeSignature || Memory::Read32(b + 4) != block.size || Memory::Read32(b + 8) != previous;
                largest = std::max(largest, block.size);
                previous = b;
                b = Memory::Read32(b + 0xC);
            }
            wrong += run.empty() || largest != largest_[size_t(&run - runs_.data())] || largest > most_;
        }
        return wrong + (b != 0) + (Memory::Read32(lists + 4) != previous);
    }

    uint32_t HeadOf(Place p) const { return runs_[p.run][p.at].head; }

    size_t Count() const {
        size_t blocks = 0;
        for (const std::vector<Block>& run : runs_) blocks += run.size();
        return blocks;
    }

private:
    // The first block at or above `address`; run == runs_.size() without one.
    Place From(uint32_t address) const {
        const auto run = std::partition_point(runs_.begin(), runs_.end(), [&](const std::vector<Block>& r) { return r.back().head < address; });
        if (run == runs_.end()) return {runs_.size(), 0};
        const auto at = std::partition_point(run->begin(), run->end(), [&](const Block& b) { return b.head < address; });
        return {size_t(run - runs_.begin()), size_t(at - run->begin())};
    }
    bool Back(Place& p) const {
        if (p.at > 0) { --p.at; return true; }
        if (p.run == 0) return false;
        --p.run;
        p.at = runs_[p.run].size() - 1;
        return true;
    }
    uint32_t Below(Place p) const { return Back(p) ? runs_[p.run][p.at].head : 0; }
    uint32_t Above(Place p) const {
        if (p.at + 1 < runs_[p.run].size()) return runs_[p.run][p.at + 1].head;
        return p.run + 1 < runs_.size() ? runs_[p.run + 1].front().head : 0;
    }
    void Measure(size_t run) {
        uint32_t largest = 0;
        for (const Block& block : runs_[run]) largest = std::max(largest, block.size);
        largest_[run] = largest;
    }
    void Set(Place p, Block block) {
        const uint32_t before = runs_[p.run][p.at].size;
        runs_[p.run][p.at] = block;
        if (block.size >= largest_[p.run]) largest_[p.run] = block.size;
        else if (before == largest_[p.run]) Measure(p.run);
        most_ = std::max(most_, block.size);
    }
    void Erase(Place p) {
        std::vector<Block>& run = runs_[p.run];
        const uint32_t before = run[p.at].size;
        run.erase(run.begin() + ptrdiff_t(p.at));
        if (run.empty()) {
            runs_.erase(runs_.begin() + ptrdiff_t(p.run));
            largest_.erase(largest_.begin() + ptrdiff_t(p.run));
        } else if (before == largest_[p.run]) {
            Measure(p.run);
        }
    }
    // In front of the block at `p` (one past a run's last, or past the last run: at that end).
    void Insert(Place p, Block block) {
        most_ = std::max(most_, block.size);
        if (runs_.empty()) {
            runs_.push_back({block});
            largest_.push_back(block.size);
            return;
        }
        if (p.run == runs_.size()) p = {runs_.size() - 1, runs_.back().size()};
        std::vector<Block>& run = runs_[p.run];
        run.insert(run.begin() + ptrdiff_t(p.at), block);
        largest_[p.run] = std::max(largest_[p.run], block.size);
        if (run.size() < 2 * kRun) return;
        std::vector<Block> second(run.begin() + ptrdiff_t(kRun), run.end());
        run.resize(kRun);
        runs_.insert(runs_.begin() + ptrdiff_t(p.run) + 1, std::move(second));
        largest_.insert(largest_.begin() + ptrdiff_t(p.run) + 1, 0);
        Measure(p.run);
        Measure(p.run + 1);
    }

    std::vector<std::vector<Block>> runs_;  // none empty
    std::vector<uint32_t> largest_;         // of each run
    uint32_t most_ = 0;                     // no block is larger
};

std::mutex g_mutex;
std::unordered_map<uint32_t, Index> g_indexes;  // by heap
MKW_SAVE_STATE_PART("the heaps' index", nullptr, nullptr, [] { g_indexes.clear(); });  // read again from the heaps
struct Counts { uint64_t searches = 0, freed = 0, read = 0, outOfStep = 0, checks = 0, wrong = 0; } g_counts;

// MKW100_TEST_HEAP_VERIFY=1 (tests): every search against the game's walk, every change against its list.
bool Verifying() {
    static const bool on = std::getenv("MKW100_TEST_HEAP_VERIFY") != nullptr;
    return on;
}

void Wrong(const char* what, uint32_t heap, size_t differences) {
    ++g_counts.checks;
    if (differences == 0) return;
    if (g_counts.wrong++ < 20) RT_LOGF("race-heap", "free index: %s of heap 0x%08X differs (%zu) FREE INDEX WRONG\n", what, heap, differences);
}

// Something else changed the heap's free list: worth knowing, though the list is read again.
void OutOfStep(uint32_t heap, const Index& index) {
    static uint32_t logged = 0;
    ++g_counts.outOfStep;
    if (logged++ >= 10) return;
    RT_LOGF("race-heap", "free index: heap 0x%08X changed from outside, %zu free blocks known; its list now starts at 0x%08X and ends at 0x%08X\n",
            heap, index.Count(), Memory::Read32(heap + kLists), Memory::Read32(heap + kLists + 4));
}

// g_mutex held. The heap's index, up to date, or null when the game's own search is to run.
Index* Of(uint32_t heap) {
    if (!WideBytes::Enabled()) {
        g_indexes.clear();  // the game's own code changes the lists from here on
        return nullptr;
    }
    const auto [at, added] = g_indexes.try_emplace(heap);
    if (added || !at->second.InStep(heap + kLists)) {
        if (!added) OutOfStep(heap, at->second);
        at->second.Read(heap + kLists);
        ++g_counts.read;
    }
    return &at->second;
}

// AllocFromHead_'s own walk.
uint32_t Walk(uint32_t heap, uint32_t size, uint32_t alignment, uint32_t& data) {
    for (uint32_t b = Memory::Read32(heap + kLists); b != 0; b = Memory::Read32(b + 0xC)) {
        const uint32_t start = b + kHead, at = (start + alignment - 1) & ~(alignment - 1);
        if (Memory::Read32(b + 4) < size + (at - start)) continue;
        data = at;
        return b;
    }
    return 0;
}

} // namespace heap_free_index

namespace HeapFreeIndex {
void Forget(uint32_t heap) {
    std::lock_guard lock(heap_free_index::g_mutex);
    heap_free_index::g_indexes.erase(heap);
}

void ForgetAll() {
    std::lock_guard lock(heap_free_index::g_mutex);
    heap_free_index::g_indexes.clear();
}

void Report() {
    using namespace heap_free_index;
    std::lock_guard lock(g_mutex);
    size_t blocks = 0, most = 0;
    for (const auto& [heap, index] : g_indexes) {
        blocks += index.Count();
        most = std::max(most, index.Count());
    }
    RT_LOGF("race-heap", "free index: %llu searches, %llu ranges given back, %zu heaps with %zu free blocks (most %zu), lists read %llu times (%llu out of step), %llu checks, %llu wrong\n",
            (unsigned long long)g_counts.searches, (unsigned long long)g_counts.freed, g_indexes.size(), blocks, most,
            (unsigned long long)g_counts.read, (unsigned long long)g_counts.outOfStep, (unsigned long long)g_counts.checks,
            (unsigned long long)g_counts.wrong);
    g_counts = {};
}
} // namespace HeapFreeIndex

// AllocFromHead_(heap, size, alignment)
extern "C" void HeapIndex_AllocFromHead_8019899c(CpuContext* ctx) {
    using namespace heap_free_index;
    const uint32_t heap = ctx->gpr[3], size = ctx->gpr[4], alignment = ctx->gpr[5], lists = heap + kLists;
    std::lock_guard lock(g_mutex);
    Index* index = Of(heap);
    if (index == nullptr) {
        MKW_GUEST_NEXT(8019899C)(ctx);
        return;
    }
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 || (Memory::Read16(lists + kMode) & 1) != 0) {
        MKW_GUEST_NEXT(8019899C)(ctx);
        g_indexes.erase(heap);
        return;
    }
    ++g_counts.searches;
    Index::Place place{};
    uint32_t data = 0;
    bool found = index->Find(size, alignment, place, data);
    if (found && !index->Matches(place)) {
        OutOfStep(heap, *index);
        index->Read(lists);
        ++g_counts.read;
        found = index->Find(size, alignment, place, data);
    }
    const uint32_t block = found ? index->HeadOf(place) : 0;
    if (Verifying()) {
        uint32_t walkedData = 0;
        const uint32_t walked = Walk(heap, size, alignment, walkedData);
        Wrong("the block found", heap, walked != block || (block != 0 && walkedData != data));
    }
    if (!found) {
        ctx->gpr[3] = 0;
        return;
    }
    ctx->gpr[3] = lists;
    ctx->gpr[4] = block;
    ctx->gpr[5] = data;
    ctx->gpr[6] = size;
    ctx->gpr[7] = 0;
    InvokeIndirectCpu(kTakeBlock, ctx);
    index->Taken(place, data);
    if (Verifying()) Wrong("the list after an allocation", heap, index->Differences(lists));
}
REGISTER_NATIVE_WRAPPER_AS(0x8019899C, HeapIndex_AllocFromHead_8019899c, "HeapIndex_AllocFromHead_8019899c");

// AllocFromTail_(heap, size, alignment): the last block with room, a short walk from the end.
extern "C" void HeapIndex_AllocFromTail_80198a78(CpuContext* ctx) {
    using namespace heap_free_index;
    const uint32_t heap = ctx->gpr[3];
    std::lock_guard lock(g_mutex);
    Index* index = Of(heap);
    MKW_GUEST_NEXT(80198A78)(ctx);
    const uint32_t data = ctx->gpr[3];
    if (index == nullptr || data == 0) return;
    Index::Place place{};
    if (!index->Around(data - kHead, place)) {
        g_indexes.erase(heap);
        return;
    }
    index->Taken(place, data);
    if (Verifying()) Wrong("the list after an allocation from the end", heap, index->Differences(heap + kLists));
}
REGISTER_NATIVE_WRAPPER_AS(0x80198A78, HeapIndex_AllocFromTail_80198a78, "HeapIndex_AllocFromTail_80198a78");

// RecycleRegion_(lists, {start, end}): true unless the range is too small for a block.
extern "C" void HeapIndex_RecycleRegion_80198b40(CpuContext* ctx) {
    using namespace heap_free_index;
    const uint32_t lists = ctx->gpr[3], heap = lists - kLists;
    const uint32_t start = Memory::Read32(ctx->gpr[4]), end = Memory::Read32(ctx->gpr[4] + 4);
    std::lock_guard lock(g_mutex);
    Index* index = Of(heap);
    if (index == nullptr) {
        MKW_GUEST_NEXT(80198B40)(ctx);
        return;
    }
    // While verifying, every other one is the game's own.
    const bool own = !Verifying() || (g_counts.freed & 1) == 0;
    ++g_counts.freed;
    const bool made = index->Recycle(lists, start, end, own);
    if (own) ctx->gpr[3] = made ? 1 : 0;
    else MKW_GUEST_NEXT(80198B40)(ctx);
    if (Verifying()) Wrong("the list after a block given back", heap, index->Differences(lists) + ((ctx->gpr[3] != 0) != made));
}
REGISTER_NATIVE_WRAPPER_AS(0x80198B40, HeapIndex_RecycleRegion_80198b40, "HeapIndex_RecycleRegion_80198b40");
