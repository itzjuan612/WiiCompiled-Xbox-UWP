// mkw100: values past 255 in the game's u8 racer fields (guest_abi/wide_bytes.h).
//
// The kept values live in a two-level table over the 4 GiB guest space: 65536 pages of 64 KiB,
// each made on the first value kept in it, one uint16_t per guest byte (0: nothing kept; values
// are 0x100.. so 0 never is one). Pages are never freed; a race touches a few dozen.

#include "guest_abi/wide_bytes.h"
#include "hle/write_watch.h"
#include "runtime_log.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <cstring>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kPageShift = 16;
constexpr uint32_t kPageBytes = 1u << kPageShift;
constexpr uint32_t kPages = 1u << (32 - kPageShift);

using Page = std::atomic<uint16_t>[kPageBytes];

std::atomic<bool> g_enabled{false};
std::array<std::atomic<Page*>, kPages> g_pages{};
std::mutex g_pageMutex;

Page* FindPage(uint32_t address) { return g_pages[address >> kPageShift].load(std::memory_order_acquire); }

Page* MakePage(uint32_t address) {
    auto& slot = g_pages[address >> kPageShift];
    if (Page* page = slot.load(std::memory_order_acquire)) return page;
    const std::lock_guard lock(g_pageMutex);
    if (Page* page = slot.load(std::memory_order_acquire)) return page;
    auto* page = static_cast<Page*>(std::calloc(1, sizeof(Page)));
    if (page == nullptr) std::abort();
    slot.store(page, std::memory_order_release);
    return page;
}

// Save states: the pages with a value in them. A page is never given back.
struct KeptPage {
    uint32_t index;
    std::vector<uint16_t> values;
    MKW_SAVE_STATE_FIELDS(index, values)
};
std::vector<KeptPage> g_keptPages;
void KeepPages() {
    static_assert(sizeof(std::atomic<uint16_t>) == sizeof(uint16_t));
    g_keptPages.clear();
    for (uint32_t i = 0; i < kPages; ++i) {
        const Page* const page = g_pages[i].load();
        if (page == nullptr) continue;
        std::vector<uint16_t> values(kPageBytes);
        std::memcpy(values.data(), page, sizeof(Page));
        if (std::any_of(values.begin(), values.end(), [](uint16_t v) { return v != 0; })) g_keptPages.push_back({i, std::move(values)});
    }
}
void PutPagesBack() {
    size_t next = 0;
    for (uint32_t i = 0; i < kPages; ++i) {
        const bool kept = next < g_keptPages.size() && g_keptPages[next].index == i;
        // After a restart one may not be there yet.
        Page* const page = kept ? MakePage(i << kPageShift) : g_pages[i].load();
        if (page == nullptr) continue;
        if (kept) std::memcpy(static_cast<void*>(page), g_keptPages[next++].values.data(), sizeof(Page));
        else std::memset(static_cast<void*>(page), 0, sizeof(Page));
    }
}
MKW_SAVE_STATE_KEPT(g_keptPages);
MKW_SAVE_STATE_PART("racer numbers past 255", nullptr, KeepPages, PutPagesBack);

bool Keeps(uint32_t value) { return value - 0x100u < WideBytes::kLimit - 0x100u; }

// Trapped words (WideBytes::Trap): one bit per guest word of MEM1 (24 MiB) and MEM2 (256 MiB).
constexpr uint32_t kTrapMem1Words = 0x01800000u / 4;
constexpr uint32_t kTrapMem2Words = 0x10000000u / 4;
std::atomic<bool> g_trapping{false};
std::atomic<uint8_t>* g_trapBits = nullptr;
std::atomic<uint32_t> g_trapHits{0};

// The bit index of the word at `address`, or ~0u outside RAM.
uint32_t TrapIndex(uint32_t address) {
    if (address >= 0x80000000u && address < 0x81800000u) return (address - 0x80000000u) >> 2;
    if (address >= 0x90000000u && address < 0xA0000000u) return kTrapMem1Words + ((address - 0x90000000u) >> 2);
    return ~0u;
}

void TrapCheck(uint32_t address, uint32_t value) {
    const uint32_t index = TrapIndex(address);
    if (index == ~0u || (g_trapBits[index >> 3].load(std::memory_order_relaxed) & (1u << (index & 7))) == 0) return;
    const uint32_t hit = ++g_trapHits;
    if (hit > 40) return;
    const uint32_t word = address & ~3u;
    RT_LOGF("heap-guard", "racer byte store %u: 0x%08X = %u (0x%02X) into a sealed shadow header, word 0x%08X was %08X\n",
            hit, address, value, value & 0xFF, word, Memory::Read32(word));
    WriteWatch::LogHostStack(10);
}

// The kept value at `address` if it still matches the byte there, else 0.
uint32_t Kept(uint32_t address, uint32_t byte) {
    const Page* page = FindPage(address);
    if (page == nullptr) return 0;
    const uint32_t kept = (*page)[address & (kPageBytes - 1)].load(std::memory_order_relaxed);
    return kept != 0 && (kept & 0xFF) == byte ? kept : 0;
}

} // namespace

namespace WideBytes {

bool Enabled() { return g_enabled.load(std::memory_order_relaxed); }
void Enable(bool on) { g_enabled.store(on, std::memory_order_relaxed); }

uint32_t Read(uint32_t address) {
    const uint32_t byte = Memory::Read8(address);
    const uint32_t kept = Kept(address, byte);
    return kept != 0 ? kept : byte;
}

void Trap(uint32_t address, uint32_t words, bool on) {
    if (g_trapBits == nullptr) {
        if (!on) return;
        static std::mutex made;
        const std::lock_guard lock(made);
        if (g_trapBits == nullptr) {
            const size_t bytes = (kTrapMem1Words + kTrapMem2Words) / 8;
            auto* bits = static_cast<std::atomic<uint8_t>*>(std::calloc(bytes, 1));
            if (bits == nullptr) return;
            g_trapBits = bits;
        }
    }
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t index = TrapIndex(address + 4 * i);
        if (index == ~0u) continue;
        if (on) g_trapBits[index >> 3].fetch_or(uint8_t(1u << (index & 7)), std::memory_order_relaxed);
        else g_trapBits[index >> 3].fetch_and(uint8_t(~(1u << (index & 7))), std::memory_order_relaxed);
    }
    if (on) g_trapping.store(true, std::memory_order_relaxed);
}

bool Trapped(uint32_t address, uint32_t size) {
    if (!g_trapping.load(std::memory_order_relaxed) || g_trapBits == nullptr) return false;
    for (uint32_t at = address & ~3u; at < address + size; at += 4) {
        const uint32_t index = TrapIndex(at);
        if (index != ~0u && (g_trapBits[index >> 3].load(std::memory_order_relaxed) & (1u << (index & 7))) != 0) return true;
    }
    return false;
}

void Write(uint32_t address, uint32_t value) {
    if (g_trapping.load(std::memory_order_relaxed)) TrapCheck(address, value);
    Memory::Write8(address, static_cast<uint8_t>(value));
    const bool keep = Enabled() && Keeps(value);
    Page* page = keep ? MakePage(address) : FindPage(address);
    if (page != nullptr) (*page)[address & (kPageBytes - 1)].store(keep ? uint16_t(value) : 0, std::memory_order_relaxed);
}

void Ask(uint32_t address) {
    if (const Page* page = FindPage(address)) __builtin_prefetch(&(*page)[address & (kPageBytes - 1)]);
}

void Forget(uint32_t address, uint32_t size) {
    while (size != 0) {
        const uint32_t offset = address & (kPageBytes - 1);
        const uint32_t run = static_cast<uint32_t>(std::min<uint64_t>(size, kPageBytes - offset));
        if (Page* page = FindPage(address)) {
            for (uint32_t i = 0; i < run; ++i) (*page)[offset + i].store(0, std::memory_order_relaxed);
        }
        address += run;
        size -= run;
        if (address == 0) break;  // wrapped past the top of the guest space
    }
}

void Copy(uint32_t dst, uint32_t src, uint32_t size) {
    if (dst == src || size == 0) return;
    if (dst > src && dst - src < size) {
        // Overlapping, the copy moves up: from the end, like memmove.
        for (uint32_t i = size; i-- > 0;) {
            const Page* from = FindPage(src + i);
            Page* to = FindPage(dst + i);
            const uint32_t kept = from ? (*from)[(src + i) & (kPageBytes - 1)].load(std::memory_order_relaxed) : 0;
            if (kept != 0 && to == nullptr) to = MakePage(dst + i);
            if (to != nullptr) (*to)[(dst + i) & (kPageBytes - 1)].store(uint16_t(kept), std::memory_order_relaxed);
        }
        return;
    }
    for (uint32_t i = 0; i < size; ++i) {
        const Page* from = FindPage(src + i);
        Page* to = FindPage(dst + i);
        if (from == nullptr && to == nullptr) {
            // Skip to the next page boundary of either side.
            const uint32_t skip = std::min(kPageBytes - ((src + i) & (kPageBytes - 1)),
                                           kPageBytes - ((dst + i) & (kPageBytes - 1)));
            i += skip - 1;
            continue;
        }
        const uint32_t kept = from ? (*from)[(src + i) & (kPageBytes - 1)].load(std::memory_order_relaxed) : 0;
        if (kept != 0 && to == nullptr) to = MakePage(dst + i);
        if (to != nullptr) (*to)[(dst + i) & (kPageBytes - 1)].store(uint16_t(kept), std::memory_order_relaxed);
    }
}

void Swap(uint32_t a, uint32_t b, uint32_t size) {
    for (uint32_t i = 0; i < size; ++i) {
        Page* pa = FindPage(a + i);
        Page* pb = FindPage(b + i);
        if (pa == nullptr && pb == nullptr) continue;
        const uint16_t ka = pa ? (*pa)[(a + i) & (kPageBytes - 1)].load(std::memory_order_relaxed) : 0;
        const uint16_t kb = pb ? (*pb)[(b + i) & (kPageBytes - 1)].load(std::memory_order_relaxed) : 0;
        if (ka == kb) continue;
        if (pa == nullptr) pa = MakePage(a + i);
        if (pb == nullptr) pb = MakePage(b + i);
        (*pa)[(a + i) & (kPageBytes - 1)].store(kb, std::memory_order_relaxed);
        (*pb)[(b + i) & (kPageBytes - 1)].store(ka, std::memory_order_relaxed);
    }
}

} // namespace WideBytes

// memcpy, memmove (dst, src, n) and memset (dst, c, n): kept values follow a block copy and are
// forgotten under a fill (a fill with 0 would otherwise leave 256, 512 ... readable: their low byte is 0).
extern "C" void WideBytes_Memcpy_80005f34(CpuContext* ctx) {
    const uint32_t dst = ctx->gpr[3], src = ctx->gpr[4], size = ctx->gpr[5];
    MKW_GUEST_NEXT(80005F34)(ctx);
    if (WideBytes::Enabled()) WideBytes::Copy(dst, src, size);
}
REGISTER_NATIVE_WRAPPER_AS(0x80005F34, WideBytes_Memcpy_80005f34, "WideBytes_Memcpy_80005f34");

extern "C" void WideBytes_Memmove_8000f1f0(CpuContext* ctx) {
    const uint32_t dst = ctx->gpr[3], src = ctx->gpr[4], size = ctx->gpr[5];
    MKW_GUEST_NEXT(8000F1F0)(ctx);
    if (WideBytes::Enabled()) WideBytes::Copy(dst, src, size);
}
REGISTER_NATIVE_WRAPPER_AS(0x8000F1F0, WideBytes_Memmove_8000f1f0, "WideBytes_Memmove_8000f1f0");

extern "C" void WideBytes_Memset_80006038(CpuContext* ctx) {
    const uint32_t dst = ctx->gpr[3], size = ctx->gpr[5];
    MKW_GUEST_NEXT(80006038)(ctx);
    if (WideBytes::Enabled()) WideBytes::Forget(dst, size);
}
REGISTER_NATIVE_WRAPPER_AS(0x80006038, WideBytes_Memset_80006038, "WideBytes_Memset_80006038");

// Reads the byte where the game's own instruction would (guest_abi/flat_memory.h): the fields next to it are read there as well, and with
// a second address for the same memory the processor had to look up most racers' pages twice.
extern "C" uint32_t MKW100_WideLoad(uint32_t base, int32_t disp) {
    const uint32_t address = base + static_cast<uint32_t>(disp), byte = MemoryInline::FlatRead8(address);
    const uint32_t kept = Kept(address, byte);
    return kept != 0 ? kept : byte;
}

extern "C" void MKW100_WideStore(uint32_t value, uint32_t base, int32_t disp) {
    WideBytes::Write(base + static_cast<uint32_t>(disp), value);
}

extern "C" void MKW100_WideForget(uint32_t base, int32_t disp, uint32_t size) {
    if (WideBytes::Enabled()) WideBytes::Forget(base + static_cast<uint32_t>(disp), size);
}

extern "C" uint32_t MKW100_WideTrunc(uint32_t value, uint32_t shift) {
    const uint32_t kept = WideBytes::Enabled() && Keeps(value) ? value : value & 0xFF;
    return kept << shift;
}

namespace {

struct TruncSite { uint32_t count = 0; uint32_t flags = 0; uint32_t low = 0xFFFFFFFF; uint32_t high = 0; };
std::mutex g_truncMutex;
std::map<uint32_t, TruncSite>* g_truncSites = nullptr;
const char* g_truncPath = nullptr;

void WriteTruncTrace() {
    if (g_truncSites == nullptr || g_truncPath == nullptr) return;
    std::FILE* file = std::fopen(g_truncPath, "w");
    if (file == nullptr) return;
    for (const auto& [site, s] : *g_truncSites) {
        std::fprintf(file, "0x%08X %c %u 0x%X 0x%X\n", site, (s.flags & 1) ? 'S' : 'T', s.count, s.low, s.high);
    }
    std::fclose(file);
}

} // namespace

extern "C" void MKW100_TraceTrunc(uint32_t value, uint32_t site) {
    static const bool enabled = [] {
        g_truncPath = std::getenv("MKW100_TRACE_TRUNC");
        if (g_truncPath == nullptr) return false;
        g_truncSites = new std::map<uint32_t, TruncSite>();
        std::atexit(WriteTruncTrace);
        return true;
    }();
    if (!enabled || !Keeps(value)) return;
    const std::lock_guard lock(g_truncMutex);
    TruncSite& s = (*g_truncSites)[site & ~3u];
    const bool fresh = s.count == 0;
    ++s.count;
    s.flags |= site & 3;
    s.low = std::min(s.low, value);
    s.high = std::max(s.high, value);
    // Rewritten when a site is new (rare), so a crash or a hang keeps the list so far.
    if (fresh) WriteTruncTrace();
}

namespace {

struct WideSite { uint32_t count = 0; uint32_t flags = 0; uint32_t lastAddress = 0; uint32_t lastValue = 0; };
std::mutex g_traceMutex;
std::map<uint32_t, WideSite>* g_traceSites = nullptr;
const char* g_tracePath = nullptr;

void WriteWideTrace() {
    if (g_traceSites == nullptr || g_tracePath == nullptr) return;
    std::FILE* file = std::fopen(g_tracePath, "w");
    if (file == nullptr) return;
    for (const auto& [site, s] : *g_traceSites) {
        std::fprintf(file, "0x%08X %c%c %u 0x%08X %u\n", site, (s.flags & 1) ? 'S' : 'L', (s.flags & 2) ? 'W' : 'B',
                     s.count, s.lastAddress, s.lastValue);
    }
    std::fclose(file);
}

} // namespace

extern "C" void MKW100_TraceWide(uint32_t base, int32_t disp, uint32_t size, uint32_t site) {
    static const bool enabled = [] {
        g_tracePath = std::getenv("MKW100_TRACE_WIDE");
        if (g_tracePath == nullptr) return false;
        g_traceSites = new std::map<uint32_t, WideSite>();
        std::atexit(WriteWideTrace);
        return true;
    }();
    if (!enabled) return;
    const uint32_t address = base + static_cast<uint32_t>(disp);
    for (uint32_t i = 0; i < size && i < 4; ++i) {
        if (FindPage(address + i) == nullptr) continue;
        const uint32_t kept = Kept(address + i, Memory::Read8(address + i));
        if (kept == 0) continue;
        bool fresh = false;
        {
            const std::lock_guard lock(g_traceMutex);
            WideSite& s = (*g_traceSites)[site & ~3u];
            fresh = s.count == 0;
            ++s.count;
            s.flags |= site & 3;
            s.lastAddress = address + i;
            s.lastValue = kept;
        }
        // Rewritten when a site is new (rare), so a crash keeps the list so far.
        if (fresh) {
            const std::lock_guard lock(g_traceMutex);
            WriteWideTrace();
        }
        return;
    }
}
