#include "guest_flat_memory.h"
#include "memory.h"
#include "recomp_mod_loader.h"
#include "system_bridge.h"

#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>

// What guest_flat_memory_macos.cpp asks of the rest of the runtime.
namespace {
std::vector<std::pair<uint32_t, uint32_t>> g_resolved;  // deferred reads: start, length
std::vector<uint32_t> g_codeWrites;
volatile sig_atomic_t g_faults = 0;

void OnFault(int, siginfo_t* info, void* context) {
    g_faults = g_faults + 1;
#if defined(__aarch64__)
    const bool isWrite = (static_cast<ucontext_t*>(context)->uc_mcontext->__es.__esr & 0x40) != 0;
#else
    const bool isWrite = (static_cast<ucontext_t*>(context)->uc_mcontext->__es.__err & 0x2) != 0;
#endif
    if (g_faults > 100 || !GuestFlat::HandleAccessViolation(info->si_addr, isWrite)) std::_Exit(3);
}
}  // namespace

uint32_t RecompMod::CurrentTranslatedExecutionAddress() noexcept { return 0; }
bool RecompMod::HandleExecutableWrite(uint32_t address, size_t, uint64_t) {
    g_codeWrites.push_back(address);
    return false;
}
void SystemBridge::DumpCpuState(const CpuContext*) {}
void ShowRuntimeFatalPopup(std::string_view, std::string_view) noexcept { std::_Exit(4); }
bool MemoryInline::ResolveDeferredReads(uint32_t address, size_t length) {
    g_resolved.push_back({address, static_cast<uint32_t>(length)});
    GuestFlat::UnprotectDeferredRange(0x90000100u, 0x20);
    GuestFlat::UnprotectDeferredRange(0x90000f00u, 0x200);
    return true;
}

// Every kind of protected page, by a real access: the signal handler opens it and the access goes on.
int TestFaults() {
    struct sigaction action {};
    action.sa_sigaction = OnFault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &action, nullptr);
    sigaction(SIGSEGV, &action, nullptr);
    auto* const guest = reinterpret_cast<volatile uint8_t*>(GuestFlat::kFixedFlatGuestBase);
    const auto fail = [](const char* what) {
        std::cerr << what << '\n';
        return 1;
    };

    // Plain memory never faults.
    guest[0x80000010u] = 1;
    if (g_faults != 0) return fail("a mapped page faulted");

    // Two pending reads that share a host page: one touch, even beside them, settles both.
    GuestFlat::HostPointer(0x90000100u)[0] = 0x77;
    GuestFlat::ProtectDeferredRange(0x90000100u, 0x20);
    GuestFlat::ProtectDeferredRange(0x90000f00u, 0x200);
    if (guest[0x90000100u] != 0x77 || g_faults != 1) return fail("a deferred read was not trapped once");
    if (g_resolved.size() != 1 || g_resolved[0].first > 0x90000100u || g_resolved[0].first + g_resolved[0].second < 0x90001100u)
        return fail("a deferred read beside the touched one stayed pending on an open page");
    // One of two is dropped: the other one still closes their page.
    GuestFlat::ProtectDeferredRange(0x90000100u, 0x20);
    GuestFlat::ProtectDeferredRange(0x90000f00u, 0x200);
    GuestFlat::UnprotectDeferredRange(0x90000f00u, 0x200);
    (void)guest[0x90000200u];
    if (g_faults != 2 || g_resolved.size() != 2) return fail("dropping one deferred read opened its neighbour");
    (void)guest[0x90000200u];
    if (g_faults != 2) return fail("a settled page faulted again");

    // Code: reads pass, the first write of a page is asked about. A page with other things beside the code stays open.
    GuestFlat::RegisterExecutableRange(0x80004000u, 0x8000c100u);
    (void)guest[0x80004000u];
    guest[0x8000c200u] = 1;
    if (g_faults != 2) return fail("reading code, or writing beside it, faulted");
    guest[0x80004010u] = 9;
    guest[0x80004020u] = 9;
    if (g_faults != 3 || g_codeWrites != std::vector<uint32_t>{0x80004010u} || guest[0x80004010u] != 9)
        return fail("a write to code was not asked about once");

    // NULL: the other address of the same memory stays open.
    GuestFlat::HostPointer(0)[0x38] = 0x42;
    GuestFlat::ArmNullGuard();
    GuestFlat::NullDereference first;
    if (guest[0x80000038u] != 0x42 || g_faults != 3 || GuestFlat::FirstNullDereference(first)) return fail("the NULL guard closed MEM1");
    if (guest[0x38u] != 0x42 || g_faults != 4 || !GuestFlat::FirstNullDereference(first) || first.address != 0x38u || first.isWrite)
        return fail("a NULL read was not recorded");

    // No region: zeroed memory after one report for its 64 KiB.
    guest[0xe0001234u] = 5;
    if (g_faults != 5 || guest[0xe0001234u] != 5 || guest[0xe000fff0u] != 0 || g_faults != 5 || GuestFlat::Counters().unmapped != 1)
        return fail("an unmapped touch was not absorbed once");

    // A fault that opening the page does not settle ends as a crash, not as an endless loop. Neither is there memory behind 4 GiB.
    int again = 0;
    while (again < 100000 && GuestFlat::HandleAccessViolation(const_cast<uint8_t*>(guest + 0x80000010u), true)) ++again;
    if (again < 10 || again == 100000) return fail("a repeated fault on open memory never ends");
    if (GuestFlat::HandleAccessViolation(const_cast<uint8_t*>(guest + GuestFlat::kGuestSpaceSize), true)) return fail("the end was opened");
    return 0;
}

int main() {
    GuestFlat::Initialize({
        {0x00000000u, 0x10000u, GuestFlat::Backing::Mem1},
        {0x80000000u, 0x10000u, GuestFlat::Backing::Mem1},
        {0x10000000u, 0x10000u, GuestFlat::Backing::Mem2},
        {0x90000000u, 0x10000u, GuestFlat::Backing::Mem2},
    });
    if (!GuestFlat::IsActive()) {
        std::cerr << "guest address space did not become active\n";
        return 1;
    }
    auto* mem1Physical = GuestFlat::HostPointer(0x00000000u);
    auto* mem1Cached = GuestFlat::HostPointer(0x80000000u);
    auto* mem2Physical = GuestFlat::HostPointer(0x10000000u);
    auto* mem2Cached = GuestFlat::HostPointer(0x90000000u);
    if (!mem1Physical || !mem1Cached || !mem2Physical || !mem2Cached) {
        std::cerr << "missing host alias\n";
        return 1;
    }
    if (GuestFlat::HostPointer(0x10000u) != nullptr ||
        GuestFlat::HostPointer(0xa0000000u) != nullptr) {
        std::cerr << "unmapped guest address resolved to host memory\n";
        return 1;
    }
    mem1Physical[7] = 0x5a;
    mem2Cached[9] = 0xa5;
    const auto* guest = reinterpret_cast<const uint8_t*>(GuestFlat::kFixedFlatGuestBase);
    if (mem1Cached[7] != 0x5a || guest[0x80000007u] != 0x5a ||
        mem2Physical[9] != 0xa5 || guest[0x10000009u] != 0xa5) {
        std::cerr << "guest aliases are not coherent\n";
        return 1;
    }
    auto* guestWritable = reinterpret_cast<uint8_t*>(GuestFlat::kFixedFlatGuestBase);
    guestWritable[0x80000008u] = 0x3c;
    guestWritable[0x1000000au] = 0xc3;
    if (mem1Physical[8] != 0x3c || mem2Cached[10] != 0xc3) {
        std::cerr << "guest writes were not visible through host aliases\n";
        return 1;
    }
    // Save states: each memory once, though it has two addresses, and an address for every place in it.
    const auto stores = GuestFlat::BackingStores();
    if (stores.size() != 2 || stores[0].host[7] != 0x5a || stores[1].host[9] != 0xa5) {
        std::cerr << "backing stores are not the two memories\n";
        return 1;
    }
    for (const auto& store : stores) {
        const uint32_t address = GuestFlat::GuestAddress(store.host + 0xffff);
        if (store.size < 0x10000 || address == 0 || GuestFlat::HostPointer(address) != store.host + 0xffff) {
            std::cerr << "a place in guest memory has no address\n";
            return 1;
        }
    }
    if (GuestFlat::GuestAddress(reinterpret_cast<const uint8_t*>(&stores)) != 0) {
        std::cerr << "host memory has a guest address\n";
        return 1;
    }

    GuestFlat::Initialize({
        {0x00000000u, 0x10000u, GuestFlat::Backing::Mem1},
        {0x80000000u, 0x10000u, GuestFlat::Backing::Mem1},
        {0x10000000u, 0x10000u, GuestFlat::Backing::Mem2},
        {0x90000000u, 0x10000u, GuestFlat::Backing::Mem2},
    });
    try {
        GuestFlat::Initialize({{0x00000000u, 0x20000u, GuestFlat::Backing::Mem1}});
        std::cerr << "guest address space accepted a different layout\n";
        return 1;
    } catch (const std::runtime_error&) {
    }
    return TestFaults();
}
