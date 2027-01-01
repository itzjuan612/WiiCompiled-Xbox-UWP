#include "guest_flat_memory.h"
#include "memory.h"
#include "ppc_runtime.h"
#include "recomp_mod_loader.h"
#include "runtime_log.h"
#include "system_bridge.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace GuestFlat {
namespace {

struct Store {
    Backing kind = Backing::Owned;
    uint32_t owned = 0;
    uint64_t size = 0;
    uint8_t* host = nullptr;
};

struct Mapping {
    uint32_t base = 0;
    uint64_t size = 0;
    uint8_t* host = nullptr;
};

std::mutex g_mutex;
std::vector<Store> g_stores;
std::vector<Mapping> g_mappings;
std::vector<RegionRequest> g_layout;
uint8_t* g_base = nullptr;
bool g_active = false;

// The guest view's protections. A host page has 16 KiB on Apple silicon and so up to four Wii pages, which can be of different kinds.
// A protected page is therefore only a question: HandleAccessViolation looks at what was touched.
enum class PageKind : uint8_t {
    Open,      // memory
    Unmapped,  // no region has it: opened by the first touch, which is reported
    Mmio,      // stays closed: a register needs HLE
    Null,      // the low pages, which only a NULL pointer reaches: like Unmapped
    Code,      // nothing but translated code: a write is reported or, if it is allowed, opens the page
};
struct Range {
    uint32_t start = 0;
    uint64_t end = 0;
};
constexpr uint64_t kUnmappedBlock = 0x10000;  // opened at once, as on the other systems
constexpr uint64_t kTail = 0x10000;            // behind 4 GiB, never opened: an access that runs over the end must not reach other memory
constexpr uint32_t kMmioStart = 0xCC000000u, kMmioEnd = 0xCE000000u;
std::vector<PageKind> g_pages;  // one per host page
std::vector<Range> g_code;      // executable ranges, also those registered before the mapping exists
std::vector<Range> g_deferred;  // pending deferred reads: closed whatever the page's kind
uint64_t g_pageSize = 0;
bool g_nullGuardArmed = false;
std::atomic<uint32_t> g_countEfb{0}, g_countCode{0}, g_countUnmapped{0}, g_countNull{0};
NullDereference g_firstNull;
std::atomic<bool> g_haveNull{false};

inline uint64_t RoundUp(uint64_t value, uint64_t align) {
    return (value + align - 1) & ~(align - 1);
}

uint64_t Offset(const RegionRequest& r) {
    if (r.backing == Backing::Mem1) return r.base & 0x1fffffffu;
    if (r.backing == Backing::Mem2) return (r.base & 0x1fffffffu) - 0x10000000u;
    if (r.backing == Backing::Extra) return (r.base & 0x0fffffffu) - Memory::kExtraRamPhysicalBase;
    if (r.backing == Backing::Extra2) return r.base & 0x1fffffffu;
    return 0;
}

bool Same(const std::vector<RegionRequest>& a, const std::vector<RegionRequest>& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](const auto& x, const auto& y) { return x.base == y.base && x.size == y.size && x.backing == y.backing; });
}

bool Deferred(uint64_t page) {
    const uint64_t first = page * g_pageSize, last = first + g_pageSize;
    return std::any_of(g_deferred.begin(), g_deferred.end(), [&](const Range& r) { return r.start < last && r.end > first; });
}

// Gives the pages that hold [start, end) the protection their kinds ask for. Under g_mutex, as everything here.
void Protect(uint64_t start, uint64_t end) {
    const auto wanted = [](uint64_t page) {
        if (!g_deferred.empty() && Deferred(page)) return PROT_NONE;
        if (g_pages[page] == PageKind::Open) return PROT_READ | PROT_WRITE;
        return g_pages[page] == PageKind::Code ? PROT_READ : PROT_NONE;
    };
    const uint64_t last = RoundUp(end, g_pageSize) / g_pageSize;
    for (uint64_t page = start / g_pageSize; page < last;) {
        const int protection = wanted(page);
        uint64_t next = page + 1;
        while (next < last && wanted(next) == protection) ++next;
        if (mprotect(g_base + page * g_pageSize, static_cast<size_t>((next - page) * g_pageSize), protection) != 0) {
            throw std::runtime_error("unable to protect guest memory");
        }
        page = next;
    }
}

// Only pages without anything but code: an edge page often has data too (MKW's THP buffers).
void CloseCode() {
    for (const auto& range : g_code) {
        const uint64_t first = RoundUp(range.start, g_pageSize) / g_pageSize, last = range.end / g_pageSize;
        if (first >= last) continue;
        for (uint64_t page = first; page < last; ++page) {
            if (g_pages[page] == PageKind::Open) g_pages[page] = PageKind::Code;
        }
        Protect(first * g_pageSize, last * g_pageSize);
    }
}

void CloseNull() {
    if (!g_nullGuardArmed) return;
    for (uint64_t page = 0; page < kNullGuardSize / g_pageSize; ++page) {
        if (g_pages[page] == PageKind::Open) g_pages[page] = PageKind::Null;
    }
    Protect(0, kNullGuardSize);
}

void DescribeGuest(uint32_t address, bool isWrite) {
    std::cerr << (isWrite ? "write" : "read") << " at 0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << address
              << std::setfill(' ') << " active=0x" << RecompMod::CurrentTranslatedExecutionAddress();
    if (const auto* cpu = TryGetCpuContext()) std::cerr << " pc=0x" << cpu->pc << " lr=0x" << cpu->lr << " r1=0x" << cpu->gpr[1];
    std::cerr << std::dec << std::nouppercase;
}

[[noreturn]] void Fatal(const char* category, uint32_t address, bool isWrite, const char* detail) {
    RT_LOG(RT_TAG_MEMORY) << "FATAL " << category << ": ";
    DescribeGuest(address, isWrite);
    std::cerr << ". " << detail << std::endl;
    if (auto* cpu = TryGetCpuContext()) SystemBridge::DumpCpuState(cpu);
    std::ostringstream message;
    message << "The game stopped because translated code performed a forbidden guest memory access at 0x" << std::hex << std::uppercase
            << address << ".\n\n" << detail;
    ShowRuntimeFatalPopup(category, message.str());
    std::abort();
}

} // namespace

bool IsActive() { return g_active; }

void Initialize(const std::vector<RegionRequest>& regions) {
    std::lock_guard lock(g_mutex);
    const uint64_t pageSize = static_cast<uint64_t>(getpagesize());
    if (g_active) {
        if (!Same(g_layout, regions))
            throw std::runtime_error("flat guest layout cannot be remapped");
        return;
    }

    for (size_t i = 0; i < regions.size(); ++i) {
        const auto& r = regions[i];
        if (r.size == 0) continue;
        if (r.size > kGuestSpaceSize - r.base ||
            r.base % pageSize != 0 || Offset(r) % pageSize != 0) {
            throw std::runtime_error("invalid flat guest memory region");
        }
        const uint64_t end = static_cast<uint64_t>(r.base) + RoundUp(r.size, pageSize);
        for (size_t j = 0; j < i; ++j) {
            const auto& prior = regions[j];
            if (prior.size == 0) continue;
            const uint64_t priorEnd = static_cast<uint64_t>(prior.base) + RoundUp(prior.size, pageSize);
            if (r.base < priorEnd && prior.base < end) {
                throw std::runtime_error("overlapping flat guest memory regions");
            }
        }
    }

    mach_vm_address_t address = kFixedFlatGuestBase;
    if (mach_vm_allocate(mach_task_self(), &address, kGuestSpaceSize + kTail, VM_FLAGS_FIXED) != KERN_SUCCESS || address != kFixedFlatGuestBase) {
        throw std::runtime_error("unable to reserve fixed 4 GiB macOS guest address space");
    }
    g_base = reinterpret_cast<uint8_t*>(address);

    std::vector<Store> stores;
    try {
        for (const auto& r : regions) {
            if (!r.size) continue;
            const uint32_t owned = r.backing == Backing::Owned ? r.base : 0;
            auto it = std::find_if(stores.begin(), stores.end(), [&](const Store& s) {
                return s.kind == r.backing && s.owned == owned;
            });
            const uint64_t need = RoundUp(Offset(r) + r.size, pageSize);
            if (it == stores.end()) {
                stores.push_back({r.backing, owned, need, nullptr});
            } else {
                it->size = std::max(it->size, need);
            }
        }

        for (auto& s : stores) {
            void* host = mmap(nullptr, static_cast<size_t>(s.size), PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANON, -1, 0);
            if (host == MAP_FAILED) {
                throw std::runtime_error("unable to allocate anonymous macOS guest backing store");
            }
            s.host = static_cast<uint8_t*>(host);
        }

        for (const auto& r : regions) {
            if (!r.size) continue;
            const uint32_t owned = r.backing == Backing::Owned ? r.base : 0;
            const auto& s = *std::find_if(stores.begin(), stores.end(), [&](const Store& x) {
                return x.kind == r.backing && x.owned == owned;
            });
            mach_vm_address_t target = reinterpret_cast<mach_vm_address_t>(g_base + r.base);
            vm_prot_t cur = VM_PROT_NONE, max = VM_PROT_NONE;
            const kern_return_t kr = mach_vm_remap(
                mach_task_self(),
                &target,
                static_cast<mach_vm_size_t>(RoundUp(r.size, pageSize)),
                0,
                VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                mach_task_self(),
                reinterpret_cast<mach_vm_address_t>(s.host + Offset(r)),
                FALSE,
                &cur,
                &max,
                VM_INHERIT_NONE
            );
            if (kr != KERN_SUCCESS) {
                throw std::runtime_error(std::string("mach_vm_remap guest alias failed: ") + mach_error_string(kr));
            }
            g_mappings.push_back({r.base, r.size, s.host + Offset(r)});
        }

        g_pageSize = pageSize;
        g_pages.assign(static_cast<size_t>(kGuestSpaceSize / pageSize), PageKind::Unmapped);
        for (uint64_t page = kMmioStart / pageSize; page < kMmioEnd / pageSize; ++page) g_pages[page] = PageKind::Mmio;
        for (const auto& r : regions) {
            for (uint64_t a = r.base; a < r.base + r.size; a += pageSize) g_pages[a / pageSize] = PageKind::Open;
        }
        Protect(0, kGuestSpaceSize);
        if (mprotect(g_base + kGuestSpaceSize, kTail, PROT_NONE) != 0) throw std::runtime_error("unable to protect the end of guest memory");
        CloseCode();
        CloseNull();

        g_layout = regions;
        g_stores = std::move(stores);
        g_active = true;
    } catch (...) {
        for (auto& s : stores) {
            if (s.host != nullptr) {
                munmap(s.host, static_cast<size_t>(s.size));
            }
        }
        mach_vm_deallocate(mach_task_self(), address, kGuestSpaceSize + kTail);
        g_mappings.clear();
        g_stores.clear();
        g_layout.clear();
        g_base = nullptr;
        throw;
    }
}

std::vector<BackingStore> BackingStores() {
    std::vector<BackingStore> stores;
    for (const auto& s : g_stores) stores.push_back({s.host, s.size});
    return stores;
}

uint32_t GuestAddress(const uint8_t* host) {
    for (const auto& m : g_mappings) {
        if (host >= m.host && host < m.host + m.size) return m.base + static_cast<uint32_t>(host - m.host);
    }
    return 0;
}

uint8_t* HostPointer(uint32_t a) {
    for (const auto& m : g_mappings) {
        if (a >= m.base && uint64_t(a - m.base) < m.size) {
            return m.host + (a - m.base);
        }
    }
    return nullptr;
}

void ProtectDeferredRange(uint32_t address, size_t length) {
    std::lock_guard lock(g_mutex);
    if (!g_active || length == 0 || length > kGuestSpaceSize - address) return;
    g_deferred.push_back({address, static_cast<uint64_t>(address) + length});
    Protect(address, static_cast<uint64_t>(address) + length);
}

void UnprotectDeferredRange(uint32_t address, size_t length) {
    std::lock_guard lock(g_mutex);
    const uint64_t end = static_cast<uint64_t>(address) + length;
    const auto it = std::find_if(g_deferred.begin(), g_deferred.end(), [&](const Range& r) { return r.start == address && r.end == end; });
    if (it == g_deferred.end()) return;
    g_deferred.erase(it);
    Protect(address, end);
}

void RegisterExecutableRange(uint32_t start, uint32_t end) {
    if (end <= start) return;
    std::lock_guard lock(g_mutex);
    if (std::any_of(g_code.begin(), g_code.end(), [&](const Range& r) { return r.start == start && r.end == end; })) return;
    g_code.push_back({start, end});
    if (g_active) CloseCode();
}

FaultCounters Counters() {
    FaultCounters counters;
    counters.efb = g_countEfb.load(std::memory_order_relaxed);
    counters.xguard = g_countCode.load(std::memory_order_relaxed);
    counters.unmapped = counters.unmappedRegions = g_countUnmapped.load(std::memory_order_relaxed);
    counters.nullDereferences = g_countNull.load(std::memory_order_relaxed);
    return counters;
}

void ArmNullGuard() {
    std::lock_guard lock(g_mutex);
    g_nullGuardArmed = true;
    if (g_active) CloseNull();
}

bool FirstNullDereference(NullDereference& out) noexcept {
    if (!g_haveNull.load(std::memory_order_acquire)) return false;
    out = g_firstNull;
    return true;
}

void LogFaultSummary() noexcept {
    static std::atomic<bool> reported{false};
    if (reported.exchange(true, std::memory_order_relaxed)) return;
    const FaultCounters c = Counters();
    RT_LOG(RT_TAG_MEMORY) << "shutdown summary: guest touches of " << c.unmappedRegions << " unmapped 64 KiB blocks and of "
              << c.nullDereferences << " pages through a NULL pointer (efb=" << c.efb << " xguard=" << c.xguard << ")" << std::endl;
}

bool HandleAccessViolation(void* faultAddress, bool isWrite) noexcept {
    const uintptr_t offset = reinterpret_cast<uintptr_t>(faultAddress) - kFixedFlatGuestBase;
    if (!g_active || offset >= kGuestSpaceSize) return false;
    const uint32_t address = static_cast<uint32_t>(offset);

    std::unique_lock lock(g_mutex);
    const uint64_t page = address / g_pageSize;
    try {
        // Every pending read of this page, not only one at this address: once the page is open, nothing would ask for the others.
        uint64_t first = kGuestSpaceSize, last = 0;
        for (const auto& r : g_deferred) {
            if (r.start < (page + 1) * g_pageSize && r.end > page * g_pageSize) {
                first = std::min<uint64_t>(first, r.start);
                last = std::max(last, r.end);
            }
        }
        if (first < last) {
            lock.unlock();
            g_countEfb.fetch_add(1, std::memory_order_relaxed);
            MemoryInline::ResolveDeferredReads(static_cast<uint32_t>(first), static_cast<size_t>(last - first));  // opens it
            return true;
        }

        switch (g_pages[page]) {
        case PageKind::Open:
        {
            // Another thread was faster. But the same address again and again is another kind of fault, such as an unaligned atomic
            // access, which would hang here: that is a crash to report.
            static thread_local uint32_t t_address = 0, t_times = 0;
            t_times = t_address == address ? t_times + 1 : 1;
            t_address = address;
            return t_times < 1000;
        }
        case PageKind::Mmio:
            lock.unlock();
            Fatal(isWrite ? "MMIO write blocked" : "MMIO read blocked", address, isWrite,
                  "Hardware registers have no memory behind them. This device needs HLE.");
        case PageKind::Code:
            lock.unlock();
            g_countCode.fetch_add(1, std::memory_order_relaxed);
            RecompMod::HandleExecutableWrite(address, 1, 0);  // does not come back from a forbidden one
            lock.lock();
            // An allowed one: the REL loader relocates its text, thousands of writes.
            g_pages[page] = PageKind::Open;
            Protect(address, static_cast<uint64_t>(address) + 1);
            return true;
        case PageKind::Null: {
            g_pages[page] = PageKind::Open;
            Protect(address, static_cast<uint64_t>(address) + 1);
            g_countNull.fetch_add(1, std::memory_order_relaxed);
            const bool isFirst = !g_haveNull.load(std::memory_order_relaxed);
            if (isFirst) {
                const auto* cpu = TryGetCpuContext();
                g_firstNull = {address, isWrite, RecompMod::CurrentTranslatedExecutionAddress(), cpu ? cpu->lr : 0};
                g_haveNull.store(true, std::memory_order_release);
            }
            lock.unlock();
            RT_LOG(RT_TAG_MEMORY) << "WARNING guest NULL pointer dereference: ";
            DescribeGuest(address, isWrite);
            std::cerr << ". Real hardware stops here; the access was allowed." << std::endl;
            return true;
        }
        case PageKind::Unmapped: {
            const uint64_t block = address & ~(kUnmappedBlock - 1);
            for (uint64_t a = block; a < block + kUnmappedBlock; a += g_pageSize) {
                if (g_pages[a / g_pageSize] == PageKind::Unmapped) g_pages[a / g_pageSize] = PageKind::Open;
            }
            Protect(block, block + kUnmappedBlock);
            const uint32_t count = g_countUnmapped.fetch_add(1, std::memory_order_relaxed) + 1;
            lock.unlock();
            RT_LOG(RT_TAG_MEMORY) << "WARNING unmapped guest touch: ";
            DescribeGuest(address, isWrite);
            std::cerr << ". Its 64 KiB block is zeroed memory from now on (block " << count << ")" << std::endl;
            return true;
        }
        }
    } catch (const std::exception& error) {
        if (lock.owns_lock()) lock.unlock();
        Fatal("guest memory fault", address, isWrite, error.what());
    }
    return false;
}

} // namespace GuestFlat
