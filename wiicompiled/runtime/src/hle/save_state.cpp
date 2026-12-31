// mkw100: save states (save_state.h). One state, kept in memory, for the race that runs, and states in files (save_state_disk.h).
//
// It is taken and put back at one place: where the game's main loop begins a frame. The last picture is done there, no kart moves, and
// the game's other threads wait for something; if one does not, the state waits a frame. What it holds:
//
//   the guest's memory    every piece once, through the host's view of it, without the pages that are all zero (most of them)
//   the guest's threads   each has a stack of the host with the translated functions it is in, and registers (host_context.h)
//   our own variables     those named with MKW_SAVE_STATE next to them, and the parts that need more than a copy
//
// Left alone: the pictures and textures (the game sends all it draws anew each frame; a texture is read again where its memory changed),
// the sound that is already on its way to the speakers, files, settings, and the controllers.
//
// Both happen on a stack of their own (GuestFiberManager::SaveStateBeside), as the main thread's is one of those to put back. So the call
// that kept the state returns once more after each load, as setjmp does: nothing on the main thread's stack may own memory at that point.

#include "local_vs.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "boot_race.h"
#include "fiber_manager.h"
#include "fiber_state.h"
#include "guest_abi/wide_bytes.h"
#include "guest_flat_memory.h"
#include "guest_function_imports.h"
#include "gx_guest_write.h"
#include "gx_worker.h"
#include "hle/audio/ax_dsp.h"
#include "hle/netplay.h"
#include "hle/save_state_disk.h"
#include "hle_stubs.h"
#include "host_context.h"
#include "memory.h"
#include "race_recorder.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "system_bridge.h"

#include <SDL3/SDL_scancode.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#endif

namespace {

using Fiber::GuestFiberManager;

constexpr uint32_t kSaveStateRacedata = 0x809BD728;   // Racedata*: the race's mode +0xB70, from 7 on it is an online one
constexpr uint32_t kSaveStateRacers = 0x24;           // Racedata
constexpr uint32_t kSaveStateCourse = 0xB68;
constexpr uint32_t kSaveStateRaceFrames = 0x20;       // Raceinfo
constexpr uint32_t kSaveStateRaceStage = 0x28;
constexpr uint32_t kSaveStateFinished = 4;
constexpr uint32_t kSaveStateOnlineModes = 7;
constexpr size_t kSaveStatePage = 0x1000;
constexpr uint32_t kSaveStatePatience = 120;          // frames to wait for the game's other threads

std::vector<SaveState::Detail::Variable>& SaveStateVariables() {
    static std::vector<SaveState::Detail::Variable> variables;
    return variables;
}
std::vector<SaveState::Detail::Variable>& SaveStateKeptByParts() {
    static std::vector<SaveState::Detail::Variable> variables;
    return variables;
}
std::vector<SaveState::Part>& SaveStateParts() {
    static std::vector<SaveState::Part> parts;
    return parts;
}
std::mutex& SaveStateNaming() {  // a function's own variables are named when it first runs, on any thread
    static std::mutex mutex;
    return mutex;
}

// One piece of the guest's memory.
struct SaveStateMemory {
    GuestFlat::BackingStore store;
    std::vector<uint32_t> pages;       // those that are not all zero, in order
    std::unique_ptr<uint8_t[]> bytes;  // of these pages
};

struct SaveStateKept {
    bool there = false;
    uint32_t frame = 0;
    uint64_t threads = 0;  // GuestFiberManager::SaveStateThreads
    CpuContext* cpu = nullptr;
    uint32_t hostFp = 0;
    bool niActive = false;
    double niThreshold = 0;
    std::vector<SaveStateMemory> memory;
    std::vector<std::shared_ptr<void>> variables;  // as in SaveStateVariables, which only grows
};

enum class SaveStateWish { None, Save, Load, SaveFile, LoadFile };

// Game thread, but for the wish.
std::atomic<SaveStateWish> g_saveStateWish{SaveStateWish::None};
uint32_t g_saveStateWaited = 0;
SaveStateKept g_saveState;
const void* g_saveStateMainTop = nullptr;  // the end of the main thread's stack below the game's main loop
bool g_saveStateLoaded = false;            // what the call that kept the state returns from: a load
const char* g_saveStateFailed = nullptr;
std::string g_saveStateFailedText;         // what it points to, if not to a text of ours
struct SaveStateRounding {                 // of the main thread, as it was at the save that is back now
    uint32_t hostFp = 0;
    bool niActive = false;
    double niThreshold = 0;
} g_saveStateRounding;
std::string g_saveStateReport;             // of the last work, for the log
bool g_saveStateRacing = false;
uint32_t g_saveStateRaceinfo = 0, g_saveStateFrame = 0;
std::string g_saveStateMessage;
double g_saveStateMessageUntil = 0, g_saveStateMessageSeconds = 2.5;
bool g_saveStateMessageNew = false;

bool SaveStateEmpty(const uint8_t* page) {
    const auto* const words = reinterpret_cast<const uint64_t*>(page);
    for (size_t i = 0; i < kSaveStatePage / 8; i += 8) {
        if ((words[i] | words[i + 1] | words[i + 2] | words[i + 3] | words[i + 4] | words[i + 5] | words[i + 6] | words[i + 7]) != 0) return false;
    }
    return true;
}

double SaveStateSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::vector<SaveStateMemory> SaveStateTakeMemory() {
    std::vector<SaveStateMemory> all;
    for (const GuestFlat::BackingStore& store : GuestFlat::BackingStores()) {
        SaveStateMemory& kept = all.emplace_back();
        kept.store = store;
        const size_t pages = size_t(store.size / kSaveStatePage);
        for (size_t i = 0; i < pages; ++i) {
            if (!SaveStateEmpty(store.host + i * kSaveStatePage)) kept.pages.push_back(uint32_t(i));
        }
        kept.bytes.reset(new uint8_t[kept.pages.size() * kSaveStatePage]);  // not zeroed first
        uint8_t* to = kept.bytes.get();
        for (const uint32_t page : kept.pages) {
            std::memcpy(to, store.host + size_t(page) * kSaveStatePage, kSaveStatePage);
            to += kSaveStatePage;
        }
    }
    return all;
}

size_t SaveStatePagesIn(const std::vector<SaveStateMemory>& memory) {
    size_t pages = 0;
    for (const SaveStateMemory& kept : memory) pages += kept.pages.size();
    return pages;
}

// Every page of the memory with what the state has for it, null for zeros.
template <class See> void SaveStateEachPage(const std::vector<SaveStateMemory>& memory, See see) {
    for (const SaveStateMemory& kept : memory) {
        size_t next = 0;
        for (size_t i = 0; i < size_t(kept.store.size / kSaveStatePage); ++i) {
            const bool has = next < kept.pages.size() && kept.pages[next] == i;
            see(kept.store.host + i * kSaveStatePage, has ? kept.bytes.get() + next++ * kSaveStatePage : nullptr);
        }
    }
}

// Null: zeros. Whether anything changed.
bool SaveStatePutPage(uint8_t* page, const uint8_t* kept) {
    if (kept != nullptr) {
        if (std::memcmp(page, kept, kSaveStatePage) == 0) return false;
        std::memcpy(page, kept, kSaveStatePage);
    } else {
        if (SaveStateEmpty(page)) return false;
        std::memset(page, 0, kSaveStatePage);
    }
    // Textures and display lists in it are read again.
    if (const uint32_t address = GuestFlat::GuestAddress(page)) GxGuestWrite::NotifyWrite(address, uint32_t(kSaveStatePage));
    return true;
}

size_t SaveStatePutMemory(const std::vector<SaveStateMemory>& memory) {
    size_t changed = 0;
    SaveStateEachPage(memory, [&](uint8_t* page, const uint8_t* kept) { changed += SaveStatePutPage(page, kept); });
    return changed;
}

void SaveStateDrop() {
    g_saveState = SaveStateKept{};
    GuestFiberManager::SaveStateDrop();
}

// --- Tests

// MKW100_TEST_SAVE_STATE=<a>,<b>[,<times>]: a scripted race is kept after race frame a and put back after race frame b, so often (once).
// Frames a + 1 to b then have to give the same hashes again, and the race its usual result.
// MKW100_TEST_SAVE_STATE_CHECK=1: also lists the memory that differs some frames after the load from what it was the first time, and the
// variables of the program that a load did not bring back.
// MKW100_TEST_SAVE_STATE_HOLD=<frame>[,<frame>...]: stands still for four seconds at these race frames, for pictures to compare.
struct SaveStateTest {
    uint32_t save = 0, load = 0, times = 1;
    bool check = false;
};
const SaveStateTest& SaveStateTesting() {
    static const SaveStateTest test = [] {
        SaveStateTest t;
        if (const char* text = std::getenv("MKW100_TEST_SAVE_STATE")) {
            if (std::sscanf(text, "%u,%u,%u", &t.save, &t.load, &t.times) < 2 || t.save == 0 || t.load <= t.save) {
                std::printf("[save-state] FAIL: MKW100_TEST_SAVE_STATE is <frame>,<later frame>[,<times>]\n");
                t = SaveStateTest{};
            }
            t.check = std::getenv("MKW100_TEST_SAVE_STATE_CHECK") != nullptr;
        }
        return t;
    }();
    return test;
}

const std::vector<uint32_t>& SaveStateHolds() {
    static const std::vector<uint32_t> frames = [] {
        std::vector<uint32_t> list;
        const char* text = std::getenv("MKW100_TEST_SAVE_STATE_HOLD");
        while (text != nullptr && *text != 0) {
            char* end = nullptr;
            list.push_back(uint32_t(std::strtoul(text, &end, 10)));
            text = *end == ',' ? end + 1 : nullptr;
        }
        return list;
    }();
    return frames;
}

std::vector<uint64_t> g_saveStateHashes;  // by race frame, of the first time
bool g_saveStateTestSaved = false, g_saveStateTestDiffers = false;
uint32_t g_saveStateTestLoads = 0;

// The memory as the main loop began so many frames after the save.
constexpr std::array<uint32_t, 3> kSaveStateLooks{1, 30, 300};
std::array<std::vector<SaveStateMemory>, kSaveStateLooks.size()> g_saveStateLooked;
uint32_t g_saveStateFramesSince = 0;
std::vector<uint8_t> g_saveStateProgram;  // the program's own variables, as they were

#if defined(_WIN32)
// The program's variables: its section .data, with .bss at the end of it.
std::pair<uint8_t*, size_t> SaveStateProgramData() {
    auto* const base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    const auto* const headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(headers);
    for (uint32_t i = 0; i < headers->FileHeader.NumberOfSections; ++i, ++section) {
        if (std::strncmp(reinterpret_cast<const char*>(section->Name), ".data", sizeof section->Name) == 0) {
            return {base + section->VirtualAddress, section->Misc.VirtualSize & ~size_t(7)};
        }
    }
    return {nullptr, 0};
}
uint32_t SaveStateProgramOffset(const uint8_t* at) {
    return uint32_t(at - reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr)));
}
#elif defined(__APPLE__)
// Its segment __DATA, which has __bss and __common at the end. nm's addresses are these offsets + 0x100000000.
std::pair<uint8_t*, size_t> SaveStateProgramData() {
    unsigned long size = 0;
    uint8_t* const data = getsegmentdata(&_mh_execute_header, "__DATA", &size);
    return {data, data != nullptr ? size_t(size) & ~size_t(7) : 0};
}
uint32_t SaveStateProgramOffset(const uint8_t* at) {
    return uint32_t(at - reinterpret_cast<const uint8_t*>(&_mh_execute_header));
}
#else
std::pair<uint8_t*, size_t> SaveStateProgramData() { return {nullptr, 0}; }
uint32_t SaveStateProgramOffset(const uint8_t*) { return 0; }
#endif

// After a load: what is not as it was when the state was kept. tools: llvm-nm has the names (save-state-names.py).
void SaveStateCheckProgram() {
    const auto [start, size] = SaveStateProgramData();
    if (g_saveStateProgram.size() != size || size == 0) return;
    const auto named = [](const uint8_t* at) {
        for (const SaveState::Detail::Variable& v : SaveStateVariables()) {
            const auto* const from = static_cast<const uint8_t*>(v.address);
            if (at + 8 > from && at < from + v.size) return true;
        }
        return false;
    };
    size_t found = 0;
    for (size_t i = 0; i < size; i += 8) {
        if (std::memcmp(start + i, g_saveStateProgram.data() + i, 8) == 0 || named(start + i)) continue;
        size_t end = i + 8;
        while (end < size && std::memcmp(start + end, g_saveStateProgram.data() + end, 8) != 0 && !named(start + end)) end += 8;
        if (++found <= 2000) std::printf("[save-state] not brought back: +0x%X %zu\n", SaveStateProgramOffset(start + i), end - i);
        i = end - 8;
    }
    std::printf("[save-state] %zu places in the program's variables not brought back\n", found);
}

void SaveStateCheckMemory(const std::vector<SaveStateMemory>& before, uint32_t frames) {
    size_t pages = 0, shown = 0;
    SaveStateEachPage(before, [&](const uint8_t* page, const uint8_t* kept) {
        static const uint8_t zeros[kSaveStatePage] = {};
        if (kept == nullptr) kept = zeros;
        if (std::memcmp(page, kept, kSaveStatePage) == 0) return;
        ++pages;
        if (pages <= 400) std::printf("[save-state] %u frames on: page 0x%08X\n", frames, GuestFlat::GuestAddress(page));
        for (size_t i = 0; i < kSaveStatePage && shown < 200; i += 4) {
            if (std::memcmp(page + i, kept + i, 4) == 0) continue;
            ++shown;
            std::printf("[save-state] %u frames on: 0x%08X was %02X%02X%02X%02X, now %02X%02X%02X%02X\n", frames, GuestFlat::GuestAddress(page + i),
                        kept[i], kept[i + 1], kept[i + 2], kept[i + 3], page[i], page[i + 1], page[i + 2], page[i + 3]);
        }
    });
    std::printf("[save-state] %u frames on: %zu pages of memory differ from the first time\n", frames, pages);
    std::fflush(stdout);
}

void SaveStateLook() {
    if (!SaveStateTesting().check || !g_saveState.there) return;
    ++g_saveStateFramesSince;
    for (size_t i = 0; i < kSaveStateLooks.size(); ++i) {
        if (g_saveStateFramesSince != kSaveStateLooks[i]) continue;
        if (g_saveStateTestLoads == 0) g_saveStateLooked[i] = SaveStateTakeMemory();
        else if (!g_saveStateLooked[i].empty()) SaveStateCheckMemory(g_saveStateLooked[i], kSaveStateLooks[i]);
    }
}

// --- The work, on a stack of its own

void SaveStateTakeAll() {
    const auto start = std::chrono::steady_clock::now();
    g_saveStateLoaded = false;
    g_saveStateFailed = nullptr;
    SaveStateDrop();  // before the new one, for the room
    try {
        SaveStateKept kept;
        for (const SaveState::Part& part : SaveStateParts()) {
            if (part.save != nullptr) part.save();
        }
        {
            const std::lock_guard<std::mutex> lock(SaveStateNaming());
            for (const SaveState::Detail::Variable& v : SaveStateVariables()) kept.variables.push_back(v.take(v.address));
        }
        kept.memory = SaveStateTakeMemory();
        if (!GuestFiberManager::SaveStateTake(g_saveStateMainTop)) {
            g_saveStateFailed = "the threads look different on this system";
            return;
        }
        kept.frame = g_saveStateFrame;
        kept.threads = GuestFiberManager::SaveStateThreads();
        kept.cpu = g_currentCpuContext;
        kept.hostFp = MkwGetHostFpControl();
        kept.niActive = g_mkwHostNiActive;
        kept.niThreshold = g_mkwNiFlushThreshold;
        kept.there = true;
        g_saveStateFramesSince = 0;
        g_saveState = std::move(kept);
        g_saveStateReport = "kept " + std::to_string(SaveStatePagesIn(g_saveState.memory) * kSaveStatePage >> 20) + " MB of memory and " +
                            std::to_string(g_saveState.variables.size()) + " variables in " + std::to_string(int(SaveStateSince(start))) + " ms";
        if (SaveStateTesting().check) {
            const auto [data, size] = SaveStateProgramData();
            g_saveStateProgram.assign(data, data + size);
        }
    } catch (const std::bad_alloc&) {
        SaveStateDrop();
        g_saveStateFailed = "not enough memory";
    }
}

void SaveStatePutAll() {
    const auto start = std::chrono::steady_clock::now();
    const size_t changed = SaveStatePutMemory(g_saveState.memory);
    {
        const std::lock_guard<std::mutex> lock(SaveStateNaming());
        const std::vector<SaveState::Detail::Variable>& variables = SaveStateVariables();
        for (size_t i = 0; i < variables.size(); ++i) {
            const SaveState::Detail::Variable& v = variables[i];
            // Named after the state was kept: a function that had not run yet.
            const void* const kept = i < g_saveState.variables.size() ? g_saveState.variables[i].get() : v.first.get();
            if (kept != nullptr) v.put(v.address, kept);
        }
    }
    for (const SaveState::Part& part : SaveStateParts()) {
        if (part.load != nullptr) part.load();
    }
    GuestFiberManager::SaveStatePut();  // the main thread now is where it was then
    GxWorker::g_vtxDescUnknown = true;
    g_saveStateRounding = {g_saveState.hostFp, g_saveState.niActive, g_saveState.niThreshold};
    g_saveStateFrame = g_saveState.frame;
    g_saveStateFramesSince = 0;
    g_saveStateLoaded = true;
    g_saveStateReport = "back, " + std::to_string(changed) + " pages of memory had changed, " + std::to_string(int(SaveStateSince(start))) + " ms";
}

// --- States in files, on that stack too

// MKW100_TEST_SAVE_DISK=<frame>[,<later frame>]: writes a file after that race frame, and ends the game after the later one as a crash does.
// The next run, with --continue-race, then has to come to the usual result.
struct SaveStateFileTest {
    uint32_t save = 0, end = 0;
};
const SaveStateFileTest& SaveStateFileTesting() {
    static const SaveStateFileTest test = [] {
        SaveStateFileTest t;
        if (const char* const text = std::getenv("MKW100_TEST_SAVE_DISK")) std::sscanf(text, "%u,%u", &t.save, &t.end);
        return t;
    }();
    return test;
}

// The options that start this race, and a file it is to go on from.
std::vector<std::string> g_saveStateArguments;
std::unique_ptr<SaveStateDisk::Reader> g_saveStateReader;
std::string g_saveStateRace;            // the files' name
uint32_t g_saveStateCourse = 0, g_saveStateRacers = 0;  // of the race the game was started with
bool g_saveStateStarted = false;        // it has begun
bool g_saveStateOver = false;           // its last racer is in, or the player
bool g_saveStateAutomatic = false;      // the save that is wished for
bool g_saveStateFileWork = false;       // the last work was with a file
bool g_saveStateGoesOn = false;         // a load from a file has begun
std::chrono::steady_clock::time_point g_saveStateLastFile{};
// The main thread's stack above g_saveStateMainTop: up to the gap it is SaveStateRun's, above `here` the host's main() and all before it.
const char* g_saveStateGap = nullptr;
const char* g_saveStateHost = nullptr;
// Variables from a file whose function has not run in this run of the game yet.
std::map<std::string, std::vector<uint8_t>> g_saveStateLater;

bool SaveStateTalks() { return SaveStateTesting().save != 0 || SaveStateFileTesting().save != 0 || std::getenv("MKW100_TEST_SAVE_DISK_TALK") != nullptr; }

void SaveStateEnd() {
#if defined(_WIN32)
    TerminateProcess(GetCurrentProcess(), 0);
#endif
    std::_Exit(0);
}

// What a file has besides memory and variables.
struct SaveStateMoment {
    uint32_t frame = 0, raceinfo = 0;
    uint64_t cpu = 0;              // where the main thread's registers of the game are, and what is in them
    CpuContext registers{};
    SaveStateRounding rounding;
    std::vector<HostContext::Place> places;
    std::vector<std::pair<uint32_t, uint64_t>> stores;  // the pieces of the guest's memory: first address and size
    std::vector<std::pair<uint32_t, uint32_t>> pictures;  // GxCopies::List
    Fiber::GuestThreadsKept threads;
};

// For both ways: `see` writes or reads.
template <class See> void SaveStateSeeMoment(SaveStateMoment& moment, See&& see) {
    see(moment.frame, moment.raceinfo, moment.cpu, moment.registers, moment.rounding, moment.stores, moment.pictures);
    uint64_t places = moment.places.size(), threads = moment.threads.threads.size();
    see(places, threads, moment.threads.current, moment.threads.pendingRetraces, moment.threads.nextGeneration);
    moment.places.resize(size_t(std::min<uint64_t>(places, 4096)));
    moment.threads.threads.resize(size_t(std::min<uint64_t>(threads, 1024)));
    for (HostContext::Place& place : moment.places) see(place.name, place.from, place.size, place.stamp);
    for (Fiber::GuestThreadsKept::Thread& thread : moment.threads.threads) {
        see(thread.address, thread.fiber.entryPoint, thread.fiber.entryArg, thread.fiber.cpuContext, thread.fiber.state, thread.fiber.isSchedulerFiber,
            thread.fiber.terminated, thread.fiber.interrupted, thread.generation, thread.hasStack, thread.stack.from, thread.stack.stack,
            thread.stack.registers);
    }
}

std::vector<GuestFlat::BackingStore> SaveStateStores() {
    std::vector<GuestFlat::BackingStore> stores = GuestFlat::BackingStores();
    std::sort(stores.begin(), stores.end(), [](const GuestFlat::BackingStore& a, const GuestFlat::BackingStore& b) {
        return std::make_pair(GuestFlat::GuestAddress(a.host), a.size) < std::make_pair(GuestFlat::GuestAddress(b.host), b.size);
    });
    return stores;
}

// All blocks of memory a stack of the game may point into, but for the stacks themselves.
std::vector<HostContext::Place> SaveStatePlaces() {
    std::vector<HostContext::Place> places = HostContext::Places();
    for (const GuestFlat::BackingStore& store : SaveStateStores()) {
        places.push_back({"memory " + std::to_string(GuestFlat::GuestAddress(store.host)), reinterpret_cast<uintptr_t>(store.host), store.size, 0});
    }
    // Counted from their ends, as every "stack". The host's main() has the registers of the game's main thread.
    const auto top = reinterpret_cast<uintptr_t>(g_saveStateMainTop), gap = reinterpret_cast<uintptr_t>(g_saveStateGap);
    const auto host = reinterpret_cast<uintptr_t>(g_saveStateHost);
    places.push_back({"stack run", top, gap - top, 0});
    places.push_back({"stack host", gap, host + 0x8000 - gap, 0});
    return places;
}

// Windows' own files that the stacks have addresses of, as a number. After an update they are others, and the code at those addresses too.
uint64_t SaveStateSystem() {
    uint64_t sum = 1;
    for (const HostContext::Place& place : HostContext::Places()) {
        if (place.stamp != 0 && place.name != "program") sum = (sum ^ place.stamp ^ place.size) * 0x100000001B3ull;
    }
    return sum;
}

// The same variable has the same one in every run of a build.
std::vector<std::string> SaveStateKeys(const std::vector<SaveState::Detail::Variable>& variables) {
    std::map<std::string, uint32_t> seen;
    std::vector<std::string> keys;
    for (const SaveState::Detail::Variable& v : variables) {
        const std::string line = std::string(v.file) + '\n' + v.names;
        keys.push_back(line + '\n' + std::to_string(seen[line]++));
    }
    return keys;
}

// Both lists, a "part " in front of the second one's names.
void SaveStateWriteVariables(SaveState::Detail::Out& out) {
    const auto write = [&](const std::vector<SaveState::Detail::Variable>& variables, const char* kind) {
        const std::vector<std::string> keys = SaveStateKeys(variables);
        for (size_t i = 0; i < variables.size(); ++i) {
            SaveState::Detail::Out one;
            variables[i].write(one, variables[i].address);
            SaveState::Detail::Write(out, kind + keys[i]);
            SaveState::Detail::Write(out, one.bytes);
        }
    };
    const std::lock_guard<std::mutex> lock(SaveStateNaming());
    write(SaveStateVariables(), "");
    write(SaveStateKeptByParts(), "part ");
}

void SaveStateReadOne(const SaveState::Detail::Variable& v, const std::string& key, const std::vector<uint8_t>& bytes) {
    SaveState::Detail::In in{bytes.data(), bytes.size()};
    v.read(in, v.address);
    if (!in.good || in.left != 0) RT_LOGF("save-state", "FAIL: a variable of the file does not fit: %s\n", key.c_str());
}

void SaveStateReadVariables(std::map<std::string, std::vector<uint8_t>> values) {
    const auto read = [&](const std::vector<SaveState::Detail::Variable>& variables, const char* kind) {
        const std::vector<std::string> keys = SaveStateKeys(variables);
        for (size_t i = 0; i < variables.size(); ++i) {
            const SaveState::Detail::Variable& v = variables[i];
            if (const auto value = values.find(kind + keys[i]); value != values.end()) {
                SaveStateReadOne(v, keys[i], value->second);
                values.erase(value);
            } else if (v.first != nullptr) {
                v.put(v.address, v.first.get());  // its function had not run then
            }
        }
    };
    const std::lock_guard<std::mutex> lock(SaveStateNaming());
    read(SaveStateVariables(), "");
    read(SaveStateKeptByParts(), "part ");
    g_saveStateLater = std::move(values);
}

// A variable was just named, with the lock held: a function's own.
void SaveStateReadLate() {
    if (g_saveStateLater.empty()) return;
    const std::string key = SaveStateKeys(SaveStateVariables()).back();
    const auto value = g_saveStateLater.find(key);
    if (value == g_saveStateLater.end()) return;
    SaveStateReadOne(SaveStateVariables().back(), key, value->second);
    g_saveStateLater.erase(value);
}

void SaveStateFail(std::string why) {
    g_saveStateFailedText = std::move(why);
    g_saveStateFailed = g_saveStateFailedText.c_str();
}

void SaveStateWriteFile() {
    const auto start = std::chrono::steady_clock::now();
    g_saveStateLoaded = false;
    g_saveStateFailed = nullptr;
    const bool automatic = std::exchange(g_saveStateAutomatic, false);
    try {
        // The parts keep what they save where F5's state has it.
        std::vector<std::shared_ptr<void>> others;
        for (const SaveState::Detail::Variable& v : SaveStateKeptByParts()) others.push_back(v.take(v.address));
        for (const SaveState::Part& part : SaveStateParts()) {
            if (part.save != nullptr) part.save();
        }
        SaveState::Detail::Out variables, about;
        SaveStateWriteVariables(variables);
        for (size_t i = 0; i < others.size(); ++i) SaveStateKeptByParts()[i].put(SaveStateKeptByParts()[i].address, others[i].get());

        SaveStateMoment moment;
        moment.frame = g_saveStateFrame;
        moment.raceinfo = g_saveStateRaceinfo;
        moment.cpu = reinterpret_cast<uintptr_t>(g_currentCpuContext);
        moment.registers = *g_currentCpuContext;
        moment.rounding = {MkwGetHostFpControl(), g_mkwHostNiActive, g_mkwNiFlushThreshold};
        moment.pictures = GxCopies::List();
        moment.places = SaveStatePlaces();
        if (!GuestFiberManager::SaveStateTakeOut(g_saveStateMainTop, moment.threads, moment.places)) {
            g_saveStateFailed = "the threads look different on this system";
            return;
        }
        if (SaveStateTesting().check || SaveStateFileTesting().save != 0) {
            for (const auto& thread : moment.threads.threads) {
                for (const uintptr_t word : HostContext::Strays(thread.stack, moment.places)) {
                    std::printf("[save-state] thread 0x%08X has the address of something else: 0x%llX\n", thread.address, static_cast<unsigned long long>(word));
                }
            }
        }

        const std::vector<GuestFlat::BackingStore> stores = SaveStateStores();
        std::vector<std::vector<uint32_t>> pages(stores.size());
        uint64_t count = 0;
        for (size_t s = 0; s < stores.size(); ++s) {
            moment.stores.emplace_back(GuestFlat::GuestAddress(stores[s].host), stores[s].size);
            for (size_t i = 0; i < size_t(stores[s].size / kSaveStatePage); ++i) {
                if (!SaveStateEmpty(stores[s].host + i * kSaveStatePage)) pages[s].push_back(uint32_t(i));
            }
            count += pages[s].size();
        }
        SaveStateSeeMoment(moment, [&](auto&... field) { (SaveState::Detail::Write(about, field), ...); });

        const uint32_t racedata = Memory::Read32(kSaveStateRacedata);
        SaveStateDisk::About of;
        of.build = SaveStateDisk::ThisBuild();
        if (of.build == 0) return SaveStateFail("the game cannot read its own program file");
        of.system = SaveStateSystem();
        of.time = int64_t(std::time(nullptr));
        of.race = g_saveStateRace;
        of.automatic = automatic;
        of.frame = g_saveStateFrame;
        of.course = Memory::Read32(racedata + kSaveStateCourse);
        of.racers = WideBytes::Read(racedata + kSaveStateRacers);
        of.arguments = g_saveStateArguments;
        of.video = RaceRecorder::Keep();
        SaveStateDisk::Writer writer;
        if (!writer.Open(SaveState::Folder(), of, count * kSaveStatePage + variables.bytes.size() + about.bytes.size())) return SaveStateFail(writer.Error());
        writer.Block(about.bytes);
        writer.Block(variables.bytes);
        for (size_t s = 0; s < stores.size(); ++s) {
            const uint64_t here = pages[s].size();
            writer.Bytes(&here, sizeof here);
            writer.Bytes(pages[s].data(), pages[s].size() * sizeof(uint32_t));
            for (const uint32_t page : pages[s]) writer.Bytes(stores[s].host + size_t(page) * kSaveStatePage, kSaveStatePage);
        }
        if (!writer.Finish()) return SaveStateFail(writer.Error());
        g_saveStateReport = "in " + RuntimeConfigFile::PathToUtf8(writer.Path()) + ", " + std::to_string(writer.Size() >> 20) + " MB in " +
                            std::to_string(int(SaveStateSince(start))) + " ms";
    } catch (const std::bad_alloc&) {
        SaveStateDrop();  // the parts may have the wrong one
        g_saveStateFailed = "not enough memory";
    } catch (const std::exception& e) {  // such as a folder's name Windows does not take; the race goes on
        SaveStateDrop();
        SaveStateFail(e.what());
    }
}

// Read before the work, on the main thread.
SaveStateMoment g_saveStateReady;
std::map<std::string, std::vector<uint8_t>> g_saveStateReadyVariables;
std::vector<HostContext::Move> g_saveStateMoves;
size_t g_saveStateReadyStack = 0;  // of the main thread

// Whether the file fits the race as it was set up now. Nothing changes for the game yet.
const char* SaveStateMakeReady() {
    SaveStateDisk::Reader& reader = *g_saveStateReader;
    const uint32_t racedata = Memory::Read32(kSaveStateRacedata);
    if (Memory::Read32(racedata + kSaveStateCourse) != reader.Of().course || WideBytes::Read(racedata + kSaveStateRacers) != reader.Of().racers) {
        return "another race has started";
    }
    std::vector<uint8_t> bytes;
    if (!reader.Block(bytes)) return "the file cannot be read";
    SaveState::Detail::In in{bytes.data(), bytes.size()};
    g_saveStateReady = {};
    SaveStateSeeMoment(g_saveStateReady, [&](auto&... field) { (SaveState::Detail::Read(in, field), ...); });
    if (!in.good || in.left != 0 || !reader.Block(bytes)) return "the file cannot be read";
    in = {bytes.data(), bytes.size()};
    g_saveStateReadyVariables.clear();
    while (in.good && in.left != 0) {
        std::string key;
        SaveState::Detail::Read(in, key);
        SaveState::Detail::Read(in, g_saveStateReadyVariables[key]);
    }
    if (!in.good) return "the file cannot be read";

    std::vector<std::pair<uint32_t, uint64_t>> stores;
    for (const GuestFlat::BackingStore& store : SaveStateStores()) stores.emplace_back(GuestFlat::GuestAddress(store.host), store.size);
    if (stores != g_saveStateReady.stores) return "the game has another amount of memory";
    std::vector<HostContext::Place> places = SaveStatePlaces();
    if (const char* const why = GuestFiberManager::SaveStateMakeRoom(g_saveStateReady.threads, g_saveStateMainTop, places)) return why;
    g_saveStateMoves = HostContext::MovesBetween(g_saveStateReady.places, places);
    for (const HostContext::Place& place : g_saveStateReady.places) {
        // An address in it would lead somewhere else, and the game would crash.
        if (std::none_of(places.begin(), places.end(), [&](const HostContext::Place& p) {
                return p.name == place.name && p.stamp == place.stamp && (p.size == place.size || place.name.starts_with("stack "));
            })) {
            RT_LOGF("save-state", "not there any more, or another one: %s\n", place.name.c_str());
            return "the game's memory is laid out in another way";
        }
    }
    if (HostContext::Moved(uintptr_t(g_saveStateReady.cpu), g_saveStateMoves) != reinterpret_cast<uintptr_t>(g_currentCpuContext)) {
        return "the game is somewhere else";
    }
    g_saveStateReadyStack = 0;
    for (const auto& thread : g_saveStateReady.threads.threads) {
        if (thread.fiber.isSchedulerFiber) g_saveStateReadyStack = thread.stack.stack.size();
    }
    return nullptr;
}

// Uses so much of the stack once, so that the system has it ready when it is written from elsewhere.
[[gnu::noinline]] void SaveStateReach(size_t bytes) {
    volatile char page[kSaveStatePage];
    page[0] = 0;
    if (bytes >= kSaveStatePage) SaveStateReach(bytes - kSaveStatePage);
    page[kSaveStatePage - 1] = 0;
}

// The graphics card has the pictures of this run's start. Those of the race are drawn again all the time; one that was made once and is
// not there would be a wrong texture, and one that the race had given up would hide the texture that is in its place.
void SaveStatePictures() {
    const std::vector<std::pair<uint32_t, uint32_t>> now = GxCopies::List();
    const std::vector<std::pair<uint32_t, uint32_t>>& then = g_saveStateReady.pictures;
    for (const auto& [address, size] : now) {
        if (std::find(then.begin(), then.end(), std::make_pair(address, size)) == then.end()) GxCopies::Retire(address, size);
    }
    for (const auto& [address, size] : then) {
        if (std::find(now.begin(), now.end(), std::make_pair(address, size)) != now.end()) continue;
        RT_LOGF("save-state", "a picture is not there yet: 0x%08X, %u bytes\n", address, size);
        if (SaveStateTalks()) std::printf("[save-state] a picture is not there yet: 0x%08X, %u bytes\n", address, size);
    }
}

void SaveStatePutFile() {
    const auto start = std::chrono::steady_clock::now();
    g_saveStateFailed = nullptr;
    g_saveStateLoaded = false;
    if (!GuestFiberManager::SaveStateFitsMain(g_saveStateReady.threads, g_saveStateMainTop)) {
        g_saveStateFailed = "the main thread looks different";
        return;
    }
    SaveStateDrop();
    size_t changed = 0;
    bool good = true;
    std::vector<uint32_t> pages;
    std::vector<uint8_t> kept(kSaveStatePage);
    for (const GuestFlat::BackingStore& store : SaveStateStores()) {
        uint64_t count = 0;
        good = good && g_saveStateReader->Bytes(&count, sizeof count) && count <= store.size / kSaveStatePage;
        if (!good) break;
        pages.resize(size_t(count));
        good = g_saveStateReader->Bytes(pages.data(), pages.size() * sizeof(uint32_t));
        size_t next = 0;
        for (size_t i = 0; good && i < size_t(store.size / kSaveStatePage); ++i) {
            const bool has = next < pages.size() && pages[next] == i;
            if (has) {
                ++next;
                good = g_saveStateReader->Bytes(kept.data(), kSaveStatePage);
            }
            if (good) changed += SaveStatePutPage(store.host + i * kSaveStatePage, has ? kept.data() : nullptr);
        }
    }
    if (!good) {  // the drive is gone, half of the race's memory is another one's
        ShowRuntimeFatalPopup("the saved race could not be read", "The drive with the saved race stopped answering. The file is as it was: try again.");
        std::_Exit(1);
    }
    SaveStateReadVariables(std::move(g_saveStateReadyVariables));
    for (const SaveState::Part& part : SaveStateParts()) {
        if (part.load != nullptr) part.load();
    }
    SaveStatePictures();
    CpuContext* const cpu = g_currentCpuContext;
    GuestFiberManager::SaveStatePutIn(g_saveStateReady.threads, g_saveStateMainTop, g_saveStateMoves);
    *cpu = g_saveStateReady.registers;  // in the host's main(), above what was put back
    GxWorker::g_vtxDescUnknown = true;
    g_saveStateRounding = g_saveStateReady.rounding;
    g_saveStateFrame = g_saveStateReady.frame;
    g_saveStateRaceinfo = g_saveStateReady.raceinfo;
    g_saveStateRace = g_saveStateReader->Of().race;
    g_saveStateFramesSince = 0;
    g_saveStateFileWork = true;
    g_saveStateGoesOn = false;
    g_saveStateLoaded = true;
    RaceRecorder::GoOn(g_saveStateReader->Of().video, g_saveStateRaceinfo);
    g_saveStateReport = "goes on, " + std::to_string(changed) + " pages of memory were different, " + std::to_string(int(SaveStateSince(start))) + " ms";
    g_saveStateReader.reset();
    g_saveStateReady = {};
}

void SaveStateReadFile() {
    try {
        SaveStatePutFile();
    } catch (const std::exception& e) {  // as above: part of the race is another one's by now
        ShowRuntimeFatalPopup("the saved race could not be loaded", std::string(e.what()) + ". The file is as it was: close other programs and try again.");
        std::_Exit(1);
    }
}

// The race just begins as it would without the file.
void SaveStateStartOver() {
    g_saveStateReader.reset();
    g_saveStateReady = {};
    g_saveStateReadyVariables.clear();
    GuestFiberManager::SaveStateDropRoom();
    RaceRecorder::Hold(false);
}

// Whether the options the game was started with lead to this race again.
bool SaveStateStartsAgain() {
    if (!BootRace::Requested() || g_saveStateArguments.empty()) return false;
    const uint32_t racedata = Memory::Read32(kSaveStateRacedata);
    return Memory::Read32(racedata + kSaveStateCourse) == g_saveStateCourse && WideBytes::Read(racedata + kSaveStateRacers) == g_saveStateRacers;
}

void SaveStateBegin(uint32_t raceinfo) {
    const uint32_t racedata = Memory::Read32(kSaveStateRacedata);
    g_saveStateRacing = true;
    g_saveStateRaceinfo = raceinfo;
    g_saveStateOver = false;
    g_saveStateLater.clear();
    g_saveStateRace = RaceRecorder::RaceName(racedata);
    g_saveStateLastFile = std::chrono::steady_clock::now();
    if (g_saveStateStarted) return;
    g_saveStateStarted = true;
    g_saveStateCourse = Memory::Read32(racedata + kSaveStateCourse);
    g_saveStateRacers = WideBytes::Read(racedata + kSaveStateRacers);
    if (g_saveStateReader != nullptr) g_saveStateWish = SaveStateWish::LoadFile;
}

// --- On the main thread

void SaveStateSay(const char* text, const char* why = nullptr, double seconds = 2.5) {
    g_saveStateMessageSeconds = seconds;
    g_saveStateMessage = why != nullptr ? std::string(text) + ": " + why : std::string(text);
    g_saveStateMessageNew = true;
}

void SaveStateSayStartsOver(const char* why) { SaveStateSay("The race starts from the beginning. The saved one cannot go on", why, 15.0); }

// Why there will be none, or null.
const char* SaveStateRefusal(SaveStateWish wish) {
    const bool file = wish == SaveStateWish::SaveFile || wish == SaveStateWish::LoadFile, load = wish == SaveStateWish::Load;
    if (!g_saveStateRacing) return "only in a race";
    if (Netplay::Active() || Netplay::Watching() || Memory::Read32(Memory::Read32(kSaveStateRacedata) + 0xB70) >= kSaveStateOnlineModes) return "not online";
    if (!file && RaceRecorder::Recording()) return "not while the race is recorded";
    if (g_saveStateMainTop == nullptr || !GuestFlat::IsActive() || !HostContext::CanCopy()) return "not on this system";
    if (wish == SaveStateWish::SaveFile && !SaveStateStartsAgain()) return "to disk only the race that Start-Race.cmd started the game with";
    if (!load) return nullptr;
    if (!g_saveState.there) return "none in this race yet";
    if (g_saveState.threads != GuestFiberManager::SaveStateThreads()) return "the game has started or ended a thread since";
    if (g_saveState.cpu != g_currentCpuContext) return "the game is somewhere else";
    return nullptr;
}

// Why not at this moment, or null. The threads that draw, mix the sound and run karts are at rest then.
const char* SaveStateBusy() {
    GxWorker::Sync();
    MemoryInline::ResolveDeferredReads(0, GuestFlat::kGuestSpaceSize);  // pictures the game may still want to read
    GxWorker::Sync();
    AxDspHle::JoinMixWorker();
    for (const SaveState::Part& part : SaveStateParts()) {
        if (part.busy == nullptr) continue;
        if (const char* why = part.busy()) return why;
    }
    return GuestFiberManager::SaveStateBusy();
}

// Where the main thread goes on after a save, and once more after every load of it. Nothing it had on its stack is of use but what was
// there at the save.
void SaveStateAfter() {
    if (g_saveStateLoaded) {
        MkwSetHostFpControl(g_saveStateRounding.hostFp);
        g_mkwHostNiActive = g_saveStateRounding.niActive;
        g_mkwNiFlushThreshold = g_saveStateRounding.niThreshold;
    }
    if (g_saveStateFailed != nullptr) {
        RT_LOGF("save-state", "not done: %s\n", g_saveStateFailed);
        if (SaveStateTalks()) std::printf("[save-state] FAIL: not done: %s\n", g_saveStateFailed);
        std::fflush(stdout);
        if (g_saveStateGoesOn) SaveStateSayStartsOver(g_saveStateFailed);
        else SaveStateSay("Cannot save the race", g_saveStateFailed);
        g_saveStateGoesOn = false;
        return;
    }
    RT_LOGF("save-state", "race frame %u: %s\n", g_saveStateFrame, g_saveStateReport.c_str());
    if (SaveStateTalks()) {
        std::printf("[save-state] race frame %u: %s\n", g_saveStateFrame, g_saveStateReport.c_str());
        if (g_saveStateLoaded && SaveStateTesting().check) SaveStateCheckProgram();
        std::fflush(stdout);
    }
    if (g_saveStateFileWork) SaveStateSay(g_saveStateLoaded ? "The race goes on from where it was saved" : "Race saved to disk");
    else SaveStateSay(g_saveStateLoaded ? "Race loaded" : "Race saved");
}

void SaveStateGrant() {
    const SaveStateWish wish = g_saveStateWish.load();
    const bool load = wish == SaveStateWish::Load || wish == SaveStateWish::LoadFile;
    const char* why = SaveStateRefusal(wish);
    if (why == nullptr) {
        why = SaveStateBusy();
        if (why != nullptr && ++g_saveStateWaited <= kSaveStatePatience) return;  // once more in the next frame
    }
    g_saveStateWish = SaveStateWish::None;
    g_saveStateWaited = 0;
    g_saveStateFileWork = wish == SaveStateWish::SaveFile || wish == SaveStateWish::LoadFile;
    if (g_saveStateFileWork) g_saveStateLastFile = std::chrono::steady_clock::now();  // the next automatic one: also after a failure
    if (why == nullptr && wish == SaveStateWish::LoadFile) {
        try {
            why = SaveStateMakeReady();
        } catch (const std::exception&) {
            why = "not enough memory";
        }
    }
    if (why != nullptr) {
        if (wish == SaveStateWish::LoadFile) SaveStateStartOver();
        g_saveStateAutomatic = false;
        RT_LOGF("save-state", "cannot %s: %s\n", load ? "load" : "save", why);
        if (SaveStateTalks()) std::printf("[save-state] FAIL: cannot %s: %s\n", load ? "load" : "save", why);
        if (wish == SaveStateWish::LoadFile) SaveStateSayStartsOver(why);
        else SaveStateSay(load ? "Cannot load the race" : "Cannot save the race", why);
        return;
    }
    if (wish == SaveStateWish::LoadFile) {
        g_saveStateGoesOn = true;
        SaveStateReach(g_saveStateReadyStack);
        g_saveStateFailed = "not enough memory";  // if there is not even a stack for it
        GuestFiberManager::SaveStateBeside(SaveStateReadFile);  // returns below, from the save of the other run, or here if nothing was done
        SaveStateStartOver();
        SaveStateAfter();
        return;
    }
    if (load) {
        GuestFiberManager::SaveStateBeside(SaveStatePutAll);  // returns below, from the save
        return;
    }
    if (GuestFiberManager::SaveStateBeside(wish == SaveStateWish::SaveFile ? SaveStateWriteFile : SaveStateTakeAll)) SaveStateAfter();
    else SaveStateSay("Cannot save the race", "not enough memory");
}

// The automatic saves: every so many minutes of real time while the race runs.
void SaveStateByItself() {
    const uint32_t minutes = RuntimeConfigFile::SaveStateMinutes();
    if (minutes == 0 || !g_saveStateRacing || g_saveStateOver || g_saveStateWish.load(std::memory_order_relaxed) != SaveStateWish::None) return;
    if (std::chrono::steady_clock::now() - g_saveStateLastFile < std::chrono::minutes(minutes) || SaveStateRefusal(SaveStateWish::SaveFile) != nullptr) return;
    g_saveStateAutomatic = true;
    g_saveStateWish = SaveStateWish::SaveFile;
}

} // namespace

void SaveState::Detail::Add(Variable variable) {
    const std::lock_guard<std::mutex> lock(SaveStateNaming());
    SaveStateVariables().push_back(std::move(variable));
    SaveStateReadLate();
}

void SaveState::Detail::AddKept(Variable variable) { SaveStateKeptByParts().push_back(std::move(variable)); }

SaveState::KeepPart::KeepPart(const Part& part) { SaveStateParts().push_back(part); }

void SaveState::RaceFrame(uint32_t raceinfo) {
    const uint32_t frame = Memory::Read32(raceinfo + kSaveStateRaceFrames);
    if (!g_saveStateRacing || raceinfo != g_saveStateRaceinfo || frame < g_saveStateFrame) {  // another race
        SaveStateDrop();
        SaveStateBegin(raceinfo);
    }
    g_saveStateFrame = frame;
    if (Memory::Read32(raceinfo + kSaveStateRaceStage) >= kSaveStateFinished) g_saveStateOver = true;
}

void SaveState::RaceLeft() {
    if (g_saveStateRacing && g_saveStateOver && !g_saveStateRace.empty()) SaveStateDisk::RemoveAutomatic(Folder(), g_saveStateRace);
    g_saveStateRacing = false;
    g_saveStateLater.clear();
    g_saveStateWish = SaveStateWish::None;
    SaveStateDrop();
}

void SaveState::TestFrame(uint32_t frame, uint64_t trajectory) {
    const SaveStateTest& test = SaveStateTesting();
    if (std::find(SaveStateHolds().begin(), SaveStateHolds().end(), frame) != SaveStateHolds().end()) {
        std::printf("[save-state] hold %u, loads so far %u\n", frame, g_saveStateTestLoads);
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::seconds(4));
    }
    if (const SaveStateFileTest& file = SaveStateFileTesting(); file.save != 0) {
        if (frame == file.save) g_saveStateWish = SaveStateWish::SaveFile;
        if (frame == file.end) {
            std::printf("[save-state] the game ends here, as in a crash\n");
            std::fflush(stdout);
            SaveStateEnd();
        }
    }
    if (test.save == 0) return;
    if (frame >= g_saveStateHashes.size()) g_saveStateHashes.resize(size_t(frame) + 3600);
    uint64_t& first = g_saveStateHashes[frame];
    if (first == 0) {
        first = trajectory;
    } else if (first != trajectory && !g_saveStateTestDiffers) {
        g_saveStateTestDiffers = true;
        std::printf("[save-state] race frame %u is not as it was the first time\n", frame);
    }
    if (frame == test.save && !g_saveStateTestSaved) {
        g_saveStateTestSaved = true;
        g_saveStateWish = SaveStateWish::Save;
    }
    if (frame != test.load) return;
    if (g_saveStateTestLoads > 0) {
        std::printf("[save-state] load %u, race frames up to %u once more: %s\n", g_saveStateTestLoads, frame, g_saveStateTestDiffers ? "DIFFERENT" : "the same");
    }
    std::fflush(stdout);
    if (g_saveStateTestLoads < test.times) {
        ++g_saveStateTestLoads;
        g_saveStateTestDiffers = false;
        g_saveStateWish = SaveStateWish::Load;
    }
}

void SaveState::HandleKey(uint32_t scancode, bool down) {
    if (!down || !g_saveStateRacing) return;
    if (scancode == SDL_SCANCODE_F5) g_saveStateWish = SaveStateWish::Save;
    if (scancode == SDL_SCANCODE_F8) g_saveStateWish = SaveStateWish::Load;
    if (scancode == SDL_SCANCODE_F6) SaveToDisk();
}

void SaveState::SaveToDisk() {
    if (g_saveStateRacing && g_saveStateWish == SaveStateWish::None) g_saveStateWish = SaveStateWish::SaveFile;
}

std::filesystem::path SaveState::Folder() {
    const std::string folder = RuntimeConfigFile::SaveStateFolder();
    return folder.empty() ? RuntimeConfigFile::ApplicationDataDirectory() / "SaveStates" : RuntimeConfigFile::PathFromUtf8(folder);
}

void SaveState::RememberArgument(std::string_view argument) { g_saveStateArguments.emplace_back(argument); }

std::vector<std::string> SaveState::Continue(std::string_view file) {
    std::string why;
    std::vector<std::filesystem::path> files;
    if (file.empty()) files = SaveStateDisk::Files(Folder(), why);
    else files.push_back(RuntimeConfigFile::PathFromUtf8(file));
    for (const std::filesystem::path& path : files) {
        auto reader = std::make_unique<SaveStateDisk::Reader>();
        const std::string name = RuntimeConfigFile::PathToUtf8(path.filename());
        if (!reader->Open(path)) {
            why = reader->OtherBuild() ? "This race cannot go on here: " + reader->Error() + ". Only the version that saved a race can go on with it (" + name + ")."
                                       : "The saved race cannot be used: " + reader->Error() + " (" + name + ").";
        } else if (reader->Of().system != SaveStateSystem()) {
            why = "The system was updated after this race was saved, so the game cannot go on with it (" + name + ").";
        } else if (!reader->Check()) {  // the next one is the one before it
            why = "The saved race cannot be used: " + reader->Error() + " (" + name + ").";
        } else {
            RT_LOGF("save-state", "goes on with %s, race frame %u\n", name.c_str(), reader->Of().frame);
            g_saveStateReader = std::move(reader);
            RaceRecorder::Hold(true);  // not the start of the race once more
            return g_saveStateReader->Of().arguments;
        }
        RT_LOGF("save-state", "%s\n", why.c_str());
    }
    throw std::runtime_error(why);
}

void SaveState::DrawHud() {
    const double now = ImGui::GetTime();
    if (g_saveStateMessageNew) {
        g_saveStateMessageNew = false;
        g_saveStateMessageUntil = now + g_saveStateMessageSeconds;
    }
    if (now >= g_saveStateMessageUntil || g_saveStateMessage.empty()) return;
    const ImGuiViewport* const view = ImGui::GetMainViewport();
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    const char* const text = g_saveStateMessage.c_str();
    const float size = view->Size.y * 0.035f;
    const ImVec2 wide = ImGui::GetFont()->CalcTextSizeA(size, 10000.0f, 0.0f, text);
    const ImVec2 at(view->Pos.x + (view->Size.x - wide.x) / 2, view->Pos.y + view->Size.y * 0.9f);
    list->AddRectFilled(ImVec2(at.x - size / 2, at.y - size / 6), ImVec2(at.x + wide.x + size / 2, at.y + wide.y + size / 6), IM_COL32(15, 15, 30, 170), size / 4);
    list->AddText(ImGui::GetFont(), size, at, IM_COL32(235, 235, 235, 255), text);
}

// RKSystem::Run(this): the main loop, which never ends. What the main thread's stack holds below this point is the game's; above it is the
// host's main(), with things that other threads of the host use.
[[gnu::noinline]] static void SaveStateRun(CpuContext* ctx) {
    volatile char top = 0;
    g_saveStateMainTop = const_cast<const char*>(&top);
    MKW_GUEST_NEXT(8000951C)(ctx);
    g_saveStateMainTop = nullptr;
}
extern "C" void SaveState_Run_8000951c(CpuContext* ctx) {
    // For the files: in every run of the game that point is at the same place within a page, though the stack begins somewhere else. Then
    // what lies below it can be put there again, and is aligned as the code expects.
    volatile char here = 0;
    g_saveStateHost = const_cast<const char*>(&here);
    const size_t over = (reinterpret_cast<uintptr_t>(&here) & (kSaveStatePage - 1)) + 16;
    auto* const gap = static_cast<volatile char*>(__builtin_alloca(over));
    gap[0] = 0;
    g_saveStateGap = const_cast<const char*>(gap);
    SaveStateRun(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8000951C, SaveState_Run_8000951c, "SaveState_Run_8000951c");

// EGG::AsyncDisplay::beginFrame(this): the main loop's first step.
extern "C" void SaveState_BeginFrame_8020fe24(CpuContext* ctx) {
    SaveStateLook();
    SaveStateByItself();
    if (g_saveStateWish.load(std::memory_order_relaxed) != SaveStateWish::None) SaveStateGrant();
    const uint32_t display = ctx->gpr[3];
    const uint32_t info = Memory::Read32(MKW_GADDR(809BD730));
    if (Memory::Read8(display + 8) == 2 && LocalVs::LargeField() &&
        info && (Memory::Read32(info + 0x28) == 2 || Memory::Read32(info + 0x28) == 1) &&
        !VI_HLE_LockstepEnabled() && !VI_HLE_TurboEnabled()) {
        VI_HLE_PaceLargeRace();
        // beginframe always sleeps at least once even if both retraces already passed.
        struct ResetQueue { ~ResetQueue() { g_pacedDisplayQueue = 0; } } reset;
        g_pacedDisplayQueue = display + 0x58;
        MKW_GUEST_NEXT(8020FE24)(ctx);
        return;
    }
    LocalVs::LateFrame(ctx);
    MKW_GUEST_NEXT(8020FE24)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8020FE24, SaveState_BeginFrame_8020fe24, "SaveState_BeginFrame_8020fe24");
