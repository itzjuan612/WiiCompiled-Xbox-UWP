// mkw100 racers-1024: racers with the same vehicle and character share one kart archive.
//
// Every racer loads its own kart archive (ArchiveMgr::LoadKartArchive, one ArchivesHolder per
// racer) into the race scene's MEM2 archive heap, even when it is the file another racer already
// loaded: about 140 KB each. At 1024 racers that was 1003 kart archives, 148 MB, of only 12
// different files, and the struct heaps and the arena ran out while the race built its Lakitus
// (r1k-1024a). Past 255 racers a kart archive whose path and heap match one that is loaded is
// mounted from that copy instead.
//
// ArchiveFile (0x24 bytes): +0x4 EGG::Archive*, +0x8 the archive (decompressed), +0xC its size,
// +0x10 the heap it came from, +0x14..+0x1C the file as read (freed once decompressed), +0x20 the
// state (4 mounted). ArchiveFile::Load (0x80518E10) reads, decompresses and mounts it;
// EGG::Archive::Mount gives one EGG::Archive per archive address and counts its mounts at +0x14,
// which EGG::Archive::Unmount counts down. A shared file gets the loaded file's EGG::Archive (one
// mount more), archive, size and heap. Four functions free the archive at +0x8 when it is set:
// the destructor (0x80518CF4), ClearAll (0x80519240), Unmount (0x805192CC) and ClearArchive
// (0x80519370). Before them a file that still shares its archive with another lets go of it
// (+0x8..+0x10 set to 0), so only the last one frees it, whichever that is.
//
// What is recorded lives in a scene's heaps: before one is emptied or destroyed (race_heap.cpp:
// EGG::ExpHeap::FreeAll and destroy, MEMDestroyExpHeap) the files and archives in it are forgotten
// (KartShare_ForgetHeap). Kept, the next race (whose heaps the game builds at the same addresses)
// mounted race 1's archives, by then freed and reused: G3D's writes into them (resource flags of
// 1) broke heap headers and vtables of other objects, and race 2 of a 1024-racer Grand Prix crashed
// (r1k-gp1024h, r1k-gp1024n).
//
// Since 1.2.1 already from LocalVs::DrawTogetherFrom() racers on: karts can only be drawn together from a shared archive.
// In smaller races nothing changes. ArchiveFile::Load has one native wrapper, in
// hud_speedometer.cpp, which calls KartShare_ArchiveFileLoad first.
//
// A loaded archive is not only read. G3D binds a model's textures in place, the same way for every
// racer, but the game also keeps a kart's paint in it: Kart::StarAnmMgr::SetModelColorsImpl
// (0x8056BE20) writes a star's rainbow, or the frost of N64 Sherbet Land's icy water, as TEV colour
// register 1 of every material of the racer's kart and driver models. From a shared archive one racer
// in a star painted everyone with the same vehicle and character (the user, 5120 racers, 23.12.2026:
// all Peaches in a star 0.7 s after the start; it was one). A model can have TEV colours of its own:
// where ScnMdl +0x168 is set, G3D reads and writes them there, 0x80 bytes per material, as for a model
// with colour animations. So a painted racer's models get a copy of the file's colours (GivePaint),
// and lose it when the paint comes off (black, which StarAnmMgr::Reset writes). The rest a racer
// changes on its models, size, pose and visibility, is in its own objects, as are the face
// animations of the full driver models; the low-detail ones have none.

#include "abi_bridge.h"
#include "aurora_extras.h"
#include "guest_function_imports.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "gx_worker.h"
#include "kart_batch.h"
#include "kart_workers.h"
#include "light_pool.h"
#include "local_vs.h"
#include "memory.h"
#include "places_ahead.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kFileArchive = 0x4;   // EGG::Archive*
constexpr uint32_t kFileBuffer = 0x8;    // the decompressed archive
constexpr uint32_t kFileSize = 0xC;
constexpr uint32_t kFileHeap = 0x10;     // EGG::Heap* it came from
constexpr uint32_t kFileRaw = 0x14;      // the file as read, its size and heap
constexpr uint32_t kFileRawSize = 0x18;
constexpr uint32_t kFileRawHeap = 0x1C;
constexpr uint32_t kFileState = 0x20;
constexpr uint32_t kStateCleared = 0;
constexpr uint32_t kStateMounted = 4;
constexpr uint32_t kArchiveMounts = 0x14;  // EGG::Archive
constexpr uint32_t kPathMax = 0x100;       // ArchivesHolder::LoadArchives builds it in 0x100 bytes
constexpr uint32_t kLogStep = 256;

std::mutex g_lock;
uint32_t g_archiveEpoch = 1;
std::map<std::pair<std::string, uint32_t>, uint32_t> g_loaded;  // (path, heap) -> a file holding it
std::unordered_map<uint32_t, std::vector<uint32_t>> g_users;    // archive -> the files mounting it
uint32_t g_shared = 0;
uint64_t g_savedBytes = 0;
MKW_SAVE_STATE(g_loaded, g_users, g_shared, g_savedBytes);
// The state may be of another race: what KartBatch recorded of the models in memory now is not of those that come back.
MKW_SAVE_STATE_PART("karts drawn together", nullptr, nullptr, [] { ++g_archiveEpoch; });

// Paint.
constexpr uint32_t kPaintColour = 0x14;                // StarAnmMgr: RGBA
constexpr uint32_t kNoPaint = 0x000000FF;
constexpr uint32_t kDirectorModels[] = {0x14, 0x18};  // ModelDirector: {object, type}* of its ScnMdls
constexpr uint32_t kTypeScnMdl = 1;
constexpr uint32_t kModelRes = 0xE8;                   // ScnMdl: its ResMdl
constexpr uint32_t kModelTevColours = 0x168;           // ScnMdl: its own TEV colours, or 0
constexpr uint32_t kResMaterials = 0x30;               // ResMdl: offset of the ResDic of its materials
constexpr uint32_t kMaterialId = 0xC;                  // ResMat
constexpr uint32_t kMaterialLists = 0x3C;              // ResMat: offset of its display lists
constexpr uint32_t kListTevColours = 0x20;
constexpr uint32_t kTevColoursSize = 0x80;
constexpr uint32_t kMaxMaterials = 64;

// The copies have a region of their own (memory.cpp, MKW100_KART_PAINT), about 1 KB for a racer with low-detail models. The 2 MiB it was
// before held 6,562 models: with 5,000 racers in a star at once most stayed unpainted (26.12.2026).
constexpr uint32_t kPaintPool = 0xEA000000;
constexpr uint32_t kPaintPoolSize = 0x1000000;

struct Paint {
    uint32_t colours;  // in the pool
    uint32_t size;
    uint32_t model;    // the ResMdl it was copied from
};
std::unordered_map<uint32_t, Paint> g_paint;                    // ScnMdl -> its copy
std::unordered_map<uint32_t, std::deque<uint32_t>> g_paintFree;  // size -> copies given back, oldest first
uint32_t g_paintUsed = 0;    // of the pool, handed out at least once
uint32_t g_paintLogAt = 1;   // models with a copy at once worth a log line, doubled each time
uint32_t g_paintMissed = 0;
MKW_SAVE_STATE(g_paint, g_paintFree, g_paintUsed, g_paintLogAt, g_paintMissed);

std::string GuestPath(uint32_t address) {
    std::string path;
    for (uint32_t i = 0; i < kPathMax; ++i) {
        const char c = char(Memory::Read8(address + i));
        if (c == 0) break;
        path.push_back(c);
    }
    return path;
}

// Kart archives: Race/Kart/<vehicle>-<character>..., and the CPU skins (base_skins.cpp) under
// mkw100/skins/.
bool KartPath(const std::string& path) {
    const size_t start = !path.empty() && path[0] == '/' ? 1 : 0;
    return path.compare(start, 10, "Race/Kart/") == 0 || path.compare(start, 13, "mkw100/skins/") == 0;
}

// g_lock held. Whether `owner` holds a mounted archive that another file can mount too.
bool Shareable(uint32_t owner) {
    const uint32_t archive = Memory::Read32(owner + kFileArchive);
    const uint32_t buffer = Memory::Read32(owner + kFileBuffer);
    if (Memory::Read32(owner + kFileState) != kStateMounted || archive == 0 || buffer == 0) return false;
    const auto users = g_users.find(buffer);
    if (users == g_users.end() || std::find(users->second.begin(), users->second.end(), owner) == users->second.end()) {
        return false;
    }
    return Memory::Read32(archive + kArchiveMounts) != 0;
}

// g_lock held. Mounts the archive `owner` holds in `file` too.
bool Share(uint32_t file, uint32_t owner) {
    if (!Shareable(owner)) return false;
    const uint32_t archive = Memory::Read32(owner + kFileArchive);
    const uint32_t buffer = Memory::Read32(owner + kFileBuffer);
    const uint32_t mounts = Memory::Read32(archive + kArchiveMounts);
    const auto users = g_users.find(buffer);
    const uint32_t size = Memory::Read32(owner + kFileSize);
    Memory::Write32(archive + kArchiveMounts, mounts + 1);
    Memory::Write32(file + kFileArchive, archive);
    Memory::Write32(file + kFileBuffer, buffer);
    Memory::Write32(file + kFileSize, size);
    Memory::Write32(file + kFileHeap, Memory::Read32(owner + kFileHeap));
    Memory::Write32(file + kFileRaw, 0);
    Memory::Write32(file + kFileRawSize, 0);
    Memory::Write32(file + kFileRawHeap, 0);
    Memory::Write32(file + kFileState, kStateMounted);
    users->second.push_back(file);
    g_savedBytes += size;
    if (g_shared++ % kLogStep == 0) {
        RT_LOGF("kart-share", "%u kart archive loads shared so far, %u MiB not loaded again\n", g_shared,
                uint32_t(g_savedBytes >> 20));
    }
    return true;
}

// Before a function that frees the file's archive: a file that shares it with others lets go of
// it, and a path that named this file names one of the others.
void Release(uint32_t file) {
    if (file == 0) return;
    const uint32_t buffer = Memory::Read32(file + kFileBuffer);
    if (buffer == 0) return;
    std::lock_guard<std::mutex> lock(g_lock);
    const auto users = g_users.find(buffer);
    if (users == g_users.end()) return;
    std::vector<uint32_t>& list = users->second;
    const auto self = std::find(list.begin(), list.end(), file);
    if (self == list.end()) return;
    list.erase(self);
    for (auto it = g_loaded.begin(); it != g_loaded.end();) {
        if (it->second != file) {
            ++it;
        } else if (list.empty()) {
            it = g_loaded.erase(it);
        } else {
            it->second = list.front();
            ++it;
        }
    }
    if (list.empty()) {
        g_users.erase(users);  // the last one: the game frees the archive
        return;
    }
    Memory::Write32(file + kFileBuffer, 0);
    Memory::Write32(file + kFileSize, 0);
    Memory::Write32(file + kFileHeap, 0);
}

bool InPaintPool(uint32_t a) { return a >= kPaintPool && a < kPaintPool + kPaintPoolSize; }

// g_lock held. Copies whose model went away without giving them back (its scene ended).
void DropDeadPaint() {
    for (auto it = g_paint.begin(); it != g_paint.end();) {
        if (Memory::Read32(it->first + kModelTevColours) == it->second.colours) {
            ++it;
            continue;
        }
        g_paintFree[it->second.size].push_back(it->second.colours);
        it = g_paint.erase(it);
    }
}

// g_lock held. Room for `size` bytes of colours, 0 without any. A copy given back is used again as
// late as possible: the graphics thread may still have the last frame's draws ahead of it.
uint32_t TakePaint(uint32_t size) {
    if (size <= kPaintPoolSize - g_paintUsed) {
        g_paintUsed += size;
        return kPaintPool + g_paintUsed - size;
    }
    std::deque<uint32_t>& free = g_paintFree[size];
    if (free.empty() && g_paintMissed % 1024 == 0) DropDeadPaint();
    if (free.empty()) {
        if (g_paintMissed++ == 0) {
            RT_LOGF("kart-share", "no room for more racers' own paint (%zu models have some): the next ones stay unpainted\n",
                    g_paint.size());
        }
        return 0;
    }
    const uint32_t colours = free.front();
    free.pop_front();
    return colours;
}

// g_lock held. The model goes back to the colours in its file.
void ReturnPaint(uint32_t model) {
    const auto it = g_paint.find(model);
    if (it == g_paint.end()) return;
    if (Memory::Read32(model + kModelTevColours) == it->second.colours) Memory::Write32(model + kModelTevColours, 0);
    g_paintFree[it->second.size].push_back(it->second.colours);
    g_paint.erase(it);
    static uint32_t logged = 0;
    if (g_paint.empty() && logged++ < 4) RT_LOGF("kart-share", "no model has its own paint any more\n");
}

// g_lock held. Gives the ScnMdl a copy of its file's TEV colours; false without room for one.
bool GivePaint(uint32_t model) {
    if (Memory::Read32(model + kModelTevColours) != 0) return true;  // has its own, from here or the game
    ReturnPaint(model);  // an old model's at this address
    const uint32_t res = Memory::Read32(model + kModelRes);
    const uint32_t offset = res != 0 ? Memory::Read32(res + kResMaterials) : 0;
    if (offset == 0) return true;  // no materials, nothing to paint
    const uint32_t dic = res + offset;
    const uint32_t count = Memory::Read32(dic + 4);
    if (count == 0) return true;
    if (count > kMaxMaterials) return false;
    const uint32_t size = count * kTevColoursSize;
    const uint32_t colours = TakePaint(size);
    if (colours == 0) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t material = dic + Memory::Read32(dic + 8 + (i + 1) * 0x10 + 0xC);
        const uint32_t id = Memory::Read32(material + kMaterialId);
        if (id >= count) continue;
        std::memcpy(Memory::GetPointer(colours + id * kTevColoursSize, kTevColoursSize),
                    Memory::GetPointer(material + Memory::Read32(material + kMaterialLists) + kListTevColours, kTevColoursSize),
                    kTevColoursSize);
    }
    Memory::Write32(model + kModelTevColours, colours);
    g_paint[model] = {colours, size, res};
    if (g_paint.size() >= g_paintLogAt) {
        RT_LOGF("kart-share", "%zu kart or driver models with their own paint at once (%u of %u KiB handed out so far)\n",
                g_paint.size(), g_paintUsed >> 10, kPaintPoolSize >> 10);
        g_paintLogAt *= 2;
    }
    return true;
}

} // namespace


namespace KartBatch {
namespace {
struct Frame {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::unordered_set<uint32_t> submitted, materials;
    struct Recorded { uint32_t sequence, object; };
    std::unordered_map<uint32_t, Recorded> recorded;
    // The last look into it by key: some hundred models, asked for by every kart and driver. An entry's place in the map stays.
    struct RecordedNear { uint32_t key = 0; Recorded* last = nullptr; };
    std::array<RecordedNear, 1024> recordedNear;
    std::array<uint32_t, 4096> known{};
    uint32_t templates = 0, lastArchive = 0;
    std::vector<uint32_t> deferred;
    bool trace = false;
    uint32_t models = 0, jointed = 0, repeated = 0, epoch = 0, sequence = 0, cached = 0;
    bool capturing = false;
};
// The game's thread writes it. The karts' threads read it in CpuResource while the scene waits for them: as a thread_local it was
// empty there, so with four threads they left three of four models to the game's. Nothing else here may run on them.
Frame frame;

void LogRacers() {
    const uint32_t manager = Memory::Read32(0x809C18F8);
    if (!Memory::IsObjectRam(manager)) return;
    const uint32_t players = Memory::Read32(manager + 0x20), count = WideBytes::Read(manager + 0x24);
    if (!Memory::IsObjectRam(players) || count > PlayerSlots::kMaxPlayers) return;
    const auto read = [](uint32_t p, uint32_t offset) { return Memory::IsObjectRam(p) ? Memory::Read32(p + offset) : 0; };
    const auto drawn = [&](uint32_t director) {
        return frame.submitted.contains(read(read(director, 0x10), 0));
    };
    uint32_t inView = 0, any = 0, both = 0, bodies = 0, drivers = 0, bullets = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t player = Memory::Read32(players + i * 4);
        const uint32_t link = read(player, 0), clip = read(player, 0x6C);
        if (clip && !(Memory::Read8(clip + 0x20) & 1)) ++inView;
        const uint32_t body = read(link, 8), driver = read(link, 0x14);
        const bool kart = drawn(read(body, 0x7C));
        const bool rider = drawn(read(driver, 0x6C)) || drawn(read(driver, 0x70));
        bodies += kart;
        drivers += rider;
        const bool bullet = drawn(read(read(link, 0x60), 0x34));
        bullets += bullet;
        any += (kart && rider) || bullet;
        if (!(kart && rider) && !bullet)
            RT_LOGF("kart-batch", "missing %u, clip %08x, state %08x, body %08x, driver %08x\n",
                    i, read(clip, 0x20), read(read(link, 4), 0xC), read(read(body, 0x7C), 4), read(read(driver, 0x6C), 4));
        both += kart && rider;
    }
    RT_LOGF("kart-batch", "racers %u, in view %u, unique racers submitted %u, bodies %u, drivers %u, both %u, bullets %u\n",
            count, inView, any, bodies, drivers, both, bullets);
}
} // namespace

void BeginFrame() {
    static const bool enabled = [] {
        const char* v = std::getenv("MKW100_TEST_BATCH");
        return !v || *v != '0';
    }();
    static const bool log = std::getenv("MKW100_TEST_BATCH_LOG") != nullptr;
    static uint32_t frames = 0;
    static const bool audit = std::getenv("MKW100_TEST_BATCH_AUDIT") != nullptr;
    frame.trace = audit || (log && ++frames % 60 == 0);
    if (frame.trace) frame.submitted.clear();
    if (!enabled || !kRacerInstancing) return;
    frame.ranges.clear();
    frame.known.fill(0);
    frame.templates = 0;
    frame.materials.clear();
    frame.deferred.clear();
    frame.models = frame.jointed = frame.repeated = frame.cached = 0;
    ++frame.sequence;
    // only the split-screen cpu archives have rigid kart and driver models
    const std::lock_guard lock(g_lock);
    static const bool cache = std::getenv("MKW100_TEST_NO_CACHE") == nullptr;
    const uint32_t race = Memory::Read32(0x809BD730);
    if (frame.lastArchive != g_archiveEpoch || !frame.sequence) {
        frame.recorded.clear();
        frame.recordedNear.fill({});
        frame.lastArchive = g_archiveEpoch;
    }
    const uint32_t stage = race ? Memory::Read32(race + 0x28) : 0;
    frame.epoch = cache && (stage == 1 || stage == 2) ? g_archiveEpoch : 0;
    for (const auto& [key, file] : g_loaded) {
        if (!key.first.ends_with("_4.szs") || !Shareable(file)) continue;
        const uint32_t start = Memory::Read32(file + kFileBuffer);
        frame.ranges.emplace_back(start, start + Memory::Read32(file + kFileSize));
    }
    std::sort(frame.ranges.begin(), frame.ranges.end());
}

void EndFrame() {
    if (frame.trace) {
        frame.trace = false;
        LogRacers();
        RT_LOGF("kart-batch", "archives %zu, draws %u, templates %u, repeats %u, original %zu, materials skipped %zu, cached %u, more than one part %u\n",
                frame.ranges.size(), frame.models, frame.templates, frame.repeated,
                frame.models - frame.repeated - frame.templates, frame.deferred.size(), frame.cached, frame.jointed);
    }
    frame.ranges.clear();
    frame.deferred.clear();
}

bool HasArchives() { return !frame.ranges.empty(); }

uint32_t LoadKnownWord(const uint32_t& cell) {
#if defined(__cpp_lib_atomic_ref)
    return std::atomic_ref<uint32_t>(const_cast<uint32_t&>(cell)).load(std::memory_order_relaxed);
#else
    return __atomic_load_n(&cell, __ATOMIC_RELAXED);
#endif
}

void StoreKnownWord(uint32_t& cell, uint32_t value) {
#if defined(__cpp_lib_atomic_ref)
    std::atomic_ref<uint32_t>(cell).store(value, std::memory_order_relaxed);
#else
    __atomic_store_n(&cell, value, __ATOMIC_RELAXED);
#endif
}

bool CpuResource(uint32_t res) {
    if (!res || frame.ranges.empty()) return false;
    // Several threads ask at once (scene_groups.cpp); each entry is one word and either answer is right. The
    // atomic_ref path covers MSVC/UWP; libc++ 16.2 (macOS 14) has no atomic_ref, so GCC's __atomic builtins remain there.
    uint32_t* const cached = &frame.known[((res >> 5) ^ (res >> 17)) & (frame.known.size() - 1)];
    if (LoadKnownWord(*cached) == res) return true;
    const auto after = std::upper_bound(frame.ranges.begin(), frame.ranges.end(), res,
        [](uint32_t a, const auto& range) { return a < range.first; });
    if (after == frame.ranges.begin() || res >= std::prev(after)->second) return false;
    StoreKnownWord(*cached, res);
    return true;
}

static bool DeferMaterial(uint32_t object) {
    static const bool keep = std::getenv("MKW100_TEST_KEEP_MATERIAL") != nullptr;
    if (keep || frame.ranges.empty()) return false;
    const uint32_t res = MemoryInline::FlatRead32(object + kModelRes);
    if (!CpuResource(res) || MemoryInline::FlatRead32(object + kModelTevColours) ||
        (MemoryInline::FlatRead32(object + 0xD4) && (MemoryInline::FlatRead16(object + 0xDA) & 0x32))) return false;
    if (!frame.epoch && frame.materials.insert(res).second) return false;
    frame.deferred.push_back(object);
    return true;
}

// sorting can put another instance first in the draw pass. run its material task before recording.
static void EnsureMaterial(CpuContext* ctx, void (*draw)(CpuContext*)) {
    const auto at = std::find(frame.deferred.begin(), frame.deferred.end(), ctx->gpr[3]);
    if (at == frame.deferred.end()) return;
    *at = frame.deferred.back();
    frame.deferred.pop_back();
    const CpuContext saved = *ctx;
    ctx->gpr[4] = 2;
    ctx->gpr[5] = ctx->gpr[6] = 0;
    draw(ctx);
    *ctx = saved;
}

// Of the view matrices of a model, the ones made for this picture: one for each of `count` bones.
static uint32_t ViewMatrices(uint32_t object, uint32_t count) {
    using namespace MemoryInline;
    return FlatRead32(object + 0xF4) + FlatRead8(object + 0x101) * ((count * 48 + 31) & ~31u);
}

// What drawing one more model of a kind needs: which model it is and where it stands. Looking changes nothing, so the karts' threads do
// it for a whole list before it is drawn.
struct Placed {
    enum : uint8_t { kNotOurs, kOriginal, kReady } state = kNotOurs;  // kOriginal: a kart, but the game has to draw it
    bool jointed = false;
    uint32_t object = 0, res = 0;
    std::array<float, 12> view;
};
static std::vector<Placed> g_placed;       // of the list that is drawn now
static const Placed* g_placedNow = nullptr;  // the model whose turn it is

static void Look(uint32_t object, uint32_t task, bool simple, Placed& at) {
    using namespace MemoryInline;
    at.object = object;
    at.state = Placed::kNotOurs;
    if ((FlatRead32(object + 0xCC) & (1u << (task - 1))) || !FlatRead32(object + 0x110 + (task - 6) * 4)) return;
    at.res = FlatRead32(object + kModelRes);
    if (!CpuResource(at.res)) return;
    at.state = Placed::kOriginal;
    at.jointed = false;
    // leave per-model callbacks and custom paint to the guest
    if ((FlatRead32(object + 0xD4) && (FlatRead16(object + 0xDA) & (1u << (task - 2)))) || (!simple && FlatRead32(object + kModelTevColours))) return;

    // scnmdlsimple::getviewposmtxarray, 0x80072970
    const uint32_t base = FlatRead32(object + 0xF4);
    const uint32_t count = FlatRead16(object + 0x102), slot = FlatRead8(object + 0x101);
    // A _4 kart and its driver are one solid part each (kart_lod.cpp): the one matrix below is all that differs between two of a kind.
    at.jointed = count > 1;
    if (!Memory::IsObjectRam(base) || !count || slot >= FlatRead8(object + 0x100)) return;
    const uint32_t pos = ViewMatrices(object, count);
    std::array<float, 12>& view = at.view;
    for (uint32_t i = 0; i < view.size(); ++i) {
        view[i] = FlatReadFloat32(pos + i * 4);
        if (!std::isfinite(view[i])) return;
    }
    const float det = view[0] * (view[5] * view[10] - view[6] * view[9]) -
                      view[1] * (view[4] * view[10] - view[6] * view[8]) +
                      view[2] * (view[4] * view[9] - view[5] * view[8]);
    if (std::abs(det) < 1e-10f) return;
    at.state = Placed::kReady;
}

bool Draw(CpuContext* ctx, bool simple, void (*draw)(CpuContext*)) {
    const uint32_t object = ctx->gpr[3], task = ctx->gpr[4];
    if (task == 2 && !simple) return DeferMaterial(object);
    if (task - 6 > 1 || frame.capturing || (!frame.trace && frame.ranges.empty())) return false;
    Placed here;
    const bool looked = g_placedNow != nullptr && g_placedNow->object == object;
    if (!looked) Look(object, task, simple, here);
    const Placed& at = looked ? *g_placedNow : here;
    if (frame.trace && !(MemoryInline::FlatRead32(object + 0xCC) & (1u << (task - 1))) && MemoryInline::FlatRead32(object + 0x110 + (task - 6) * 4)) frame.submitted.insert(object);
    if (at.state == Placed::kNotOurs) return false;
    ++frame.models;
    frame.jointed += at.jointed;
    if (at.state == Placed::kOriginal) {
        if (!simple) EnsureMaterial(ctx, draw);
        return false;
    }
    const uint32_t res = at.res;
    const std::array<float, 12>& view = at.view;

    const uint32_t key = res | (task - 6);
    if (!frame.templates) GxWorker::Run([epoch = frame.epoch] { aurora_racer_model(0, epoch, nullptr); });
    auto& around = frame.recordedNear[((key >> 5) ^ (key >> 15) ^ (key << 9)) & (frame.recordedNear.size() - 1)];
    if (around.key != key) around = {key, &frame.recorded.try_emplace(key, Frame::Recorded{frame.sequence - 1, 0}).first->second};
    Frame::Recorded& last = *around.last;
    // The model the others were drawn from comes a second time: another pass over the scene, where nothing is recorded yet.
    if (last.sequence == frame.sequence && last.object != object) {
        GxWorker::Run([key, view] { aurora_racer_model(3, key, view.data()); });
        ++frame.repeated;
        return true;
    }
    last = {frame.sequence, object};
    ++frame.templates;
    // stagger pose refreshes. every draw still uses the racer's current transform.
    if (frame.epoch && ((frame.sequence + (key >> 5)) % 64) &&
        aurora_racer_cached(frame.epoch, key)) {
        GxWorker::Run([key, view] { aurora_racer_model(4, key, view.data()); });
        ++frame.cached;
        return true;
    }
    if (!simple) EnsureMaterial(ctx, draw);
    GxWorker::Run([key, view] { aurora_racer_model(1, key, view.data()); });
    const LightPool::Drawing drawing(object, task);
    frame.capturing = true;
    draw(ctx);
    frame.capturing = false;
    GxWorker::Run([key] { aurora_racer_model(2, key, nullptr); });
    return true;
}
// Calls work(from, to) for all of 0 .. count - 1, on the karts' threads where the race has them.
template <void (*work)(uint32_t from, uint32_t to)>
static void InParts(CpuContext* ctx, uint32_t count) {
    constexpr uint32_t kAtOnce = 8;
    static uint32_t all = 0;
    all = count;
    if (!KartWorkers::SharesWalks() || !KartWorkers::ForEachIndex(ctx, (count + kAtOnce - 1) / kAtOnce, [](CpuContext*, uint32_t part) { work(part * kAtOnce, std::min(all, (part + 1) * kAtOnce)); })) work(0, count);
}

// make the two guest comparators' priority and depth reads once per object.
// One number for each: priority, depth as a number that grows with it, place in the list. Models at the same depth keep their order.
static struct { uint32_t objects, pass; std::vector<uint32_t> before; std::vector<uint64_t> keys; } g_sort;
static void SortKeys(uint32_t from, uint32_t to) {
    using namespace MemoryInline;
    const bool ask = AsksAhead();
    for (uint32_t i = from; i < to; ++i) {
        if (ask && i + 8 < g_sort.before.size()) {
            const uint32_t next = FlatRead32(g_sort.objects + (i + 8) * 4);
            for (const uint32_t at : {0x98u, 0xD0u}) __builtin_prefetch(MKW_FLAT_GUEST_BASE + next + at);
        }
        const uint32_t object = FlatRead32(g_sort.objects + i * 4);
        const float z = FlatReadFloat32(object + 0x98);
        const uint32_t bits = std::isfinite(z) && z != 0.0f ? std::bit_cast<uint32_t>(g_sort.pass ? z : -z) : 0;
        g_sort.before[i] = object;
        g_sort.keys[i] = uint64_t(FlatRead8(object + 0xD0 + g_sort.pass)) << 56 | uint64_t(bits & 0x80000000u ? ~bits : bits | 0x80000000u) << 24 | i;
    }
}
static void Sort(CpuContext* ctx, uint32_t gather, uint32_t pass) {
    const uint32_t count = MemoryInline::FlatRead32(gather + 0x10 + pass * 4);
    if (count < 2) return;
    g_sort.objects = MemoryInline::FlatRead32(gather + 4 + pass * 4), g_sort.pass = pass;
    g_sort.before.resize(count), g_sort.keys.resize(count);
    InParts<SortKeys>(ctx, count);
    std::sort(g_sort.keys.begin(), g_sort.keys.end());
    for (uint32_t i = 0; i < count; ++i) MemoryInline::FlatWrite32(g_sort.objects + i * 4, g_sort.before[g_sort.keys[i] & 0xFFFFFF]);
}

extern "C" void KartBatch_ZSort_8006fff0(CpuContext* ctx) {
    if (frame.ranges.empty()) return MKW_GUEST_NEXT(8006FFF0)(ctx);
    const uint32_t gather = ctx->gpr[3];
    Sort(ctx, gather, 0);
    Sort(ctx, gather, 1);
}
REGISTER_NATIVE_WRAPPER_AS(0x8006FFF0, KartBatch_ZSort_8006fff0, "KartBatch_ZSort_8006fff0");

extern "C" void RaceHeap_ScnMdlG3dProc_80074770(CpuContext*);
extern "C" void LightPool_SimpleG3dProc_800714b0(CpuContext*);

// Asks early for what Look reads of the models after the one at place i (places_ahead.h). They are sorted by depth, so they come from
// all over the memory: first the model itself, then its view matrix.
static void AskForModels(uint32_t objects, uint32_t count, uint32_t i) {
    if (i + 12 < count) {
        const uint32_t object = MemoryInline::FlatRead32(objects + (i + 12) * 4);
        for (const uint32_t at : {0u, 0xCCu, 0x110u, kModelTevColours}) __builtin_prefetch(MKW_FLAT_GUEST_BASE + object + at);
    }
    if (i + 6 < count) {
        const uint32_t object = MemoryInline::FlatRead32(objects + (i + 6) * 4);
        const uint32_t pos = ViewMatrices(object, MemoryInline::FlatRead16(object + 0x102));
        __builtin_prefetch(MKW_FLAT_GUEST_BASE + pos);
        __builtin_prefetch(MKW_FLAT_GUEST_BASE + pos + 47);
    }
}

static uint32_t g_drawObjects = 0, g_drawCount = 0, g_drawPass = 0;
static void LookAt(uint32_t from, uint32_t to) {
    using namespace MemoryInline;
    const bool ask = AsksAhead();
    for (uint32_t i = from; i < to; ++i) {
        if (ask) AskForModels(g_drawObjects, g_drawCount, i);
        const uint32_t object = FlatRead32(g_drawObjects + i * 4), proc = FlatRead32(FlatRead32(object) + 0xC);
        g_placed[i].object = 0;
        if (proc == 0x80074770 || proc == 0x800714B0) Look(object, 6 + g_drawPass, proc == 0x800714B0, g_placed[i]);
    }
}

static void DrawList(CpuContext* ctx, uint32_t pass) {
    const uint32_t gather = ctx->gpr[3], mode = ctx->gpr[4], sp = ctx->gpr[1], lr = ctx->lr;
    const uint32_t objects = MemoryInline::FlatRead32(gather + 4 + pass * 4);
    const uint32_t count = MemoryInline::FlatRead32(gather + 0x10 + pass * 4);
    Memory::Write32(sp + 4, lr);
    Memory::Write32(sp - 0x20, sp);
    ctx->gpr[1] = sp - 0x20;
    const bool ask = AsksAhead();
    g_drawObjects = objects, g_drawCount = count, g_drawPass = pass;
    g_placed.resize(count);
    InParts<LookAt>(ctx, count);
    for (uint32_t i = 0; i < count; ++i) {
        // Look has read the rest of it, on another thread if there is one.
        if (ask && i + 12 < count) __builtin_prefetch(MKW_FLAT_GUEST_BASE + MemoryInline::FlatRead32(objects + (i + 12) * 4));
        const uint32_t object = MemoryInline::FlatRead32(objects + i * 4);
        g_placedNow = &g_placed[i];
        const uint32_t proc = MemoryInline::FlatRead32(MemoryInline::FlatRead32(object) + 0xC);
        ctx->lr = pass ? 0x80070BAC : 0x80070B1C;
        ctx->gpr[3] = object;
        ctx->gpr[4] = 6 + pass;
        ctx->gpr[5] = 0;
        ctx->gpr[6] = mode;
        if (proc == 0x80074770) RaceHeap_ScnMdlG3dProc_80074770(ctx);
        else if (proc == 0x800714B0) LightPool_SimpleG3dProc_800714b0(ctx);
        else InvokeIndirectCpu(proc, ctx);
    }
    g_placedNow = nullptr;
    ctx->gpr[1] = sp;
    ctx->lr = lr;
}

extern "C" void KartBatch_DrawOpa_80070ac0(CpuContext* ctx) {
    if (frame.ranges.empty()) return MKW_GUEST_NEXT(80070AC0)(ctx);
    DrawList(ctx, 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x80070AC0, KartBatch_DrawOpa_80070ac0, "KartBatch_DrawOpa_80070ac0");

extern "C" void KartBatch_DrawXlu_80070b50(CpuContext* ctx) {
    if (frame.ranges.empty()) return MKW_GUEST_NEXT(80070B50)(ctx);
    DrawList(ctx, 1);
}
REGISTER_NATIVE_WRAPPER_AS(0x80070B50, KartBatch_DrawXlu_80070b50, "KartBatch_DrawXlu_80070b50");
} // namespace KartBatch

// Kart::StarAnmMgr::SetModelColorsImpl(this, ModelDirector*): the racer's paint on one model.
extern "C" void KartShare_SetModelColours_8056be20(CpuContext* ctx) {
    // Karts may run on several threads (kart_loops.cpp). In the game's order, and before g_lock: this stores colours, which sends the GX
    // worker a command, and its ring takes commands from one thread at a time.
    KartWorkers::WaitForEarlier();
    // Archives are listed here only in races that share them.
    const bool shares = WideBytes::Enabled() || [] { std::lock_guard<std::mutex> lock(g_lock); return !g_users.empty(); }();
    if (shares) {
        const bool paint = Memory::Read32(ctx->gpr[3] + kPaintColour) != kNoPaint;
        uint32_t models[std::size(kDirectorModels)] = {};
        std::lock_guard<std::mutex> lock(g_lock);
        bool room = true;
        for (size_t i = 0; i < std::size(kDirectorModels); ++i) {
            const uint32_t holder = Memory::Read32(ctx->gpr[4] + kDirectorModels[i]);
            if (!Memory::IsObjectRam(holder) || Memory::Read32(holder + 4) != kTypeScnMdl) continue;
            const uint32_t model = Memory::Read32(holder);
            if (!Memory::IsObjectRam(model)) continue;
            models[i] = model;
            if (!paint) {
                if (!InPaintPool(Memory::Read32(model + kModelTevColours))) continue;
                ReturnPaint(model);
                Memory::Write32(model + kModelTevColours, 0);
            } else if (!GivePaint(model)) {
                room = false;
            }
        }
        if (!room) {  // would paint everyone with this archive
            for (const uint32_t model : models) if (model != 0) ReturnPaint(model);
            return;
        }
    }
    MKW_GUEST_NEXT(8056BE20)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8056BE20, KartShare_SetModelColours_8056be20, "KartShare_SetModelColours_8056be20");

// ArchiveFile::Load(this, path, heap, compressed, align, fileHeap, ...), from its one wrapper
// (hud_speedometer.cpp). A kart archive past 255 racers is mounted from a loaded copy, or loaded
// and recorded, and the call returns true; any other load is left to the caller (false).
bool KartShare_ArchiveFileLoad(CpuContext* ctx) {
    const uint32_t file = ctx->gpr[3];
    const uint32_t heap = ctx->gpr[5];
    if (Memory::Read32(file + kFileState) != kStateCleared || !LocalVs::SharesKarts()) return false;
    std::pair<std::string, uint32_t> key{GuestPath(ctx->gpr[4]), heap};
    if (!KartPath(key.first)) return false;
    {
        std::lock_guard<std::mutex> lock(g_lock);
        const auto loaded = g_loaded.find(key);
        if (loaded != g_loaded.end()) {
            if (Share(file, loaded->second)) {
                ctx->gpr[3] = Memory::Read32(file + kFileArchive);  // as Load returns from the mount
                return true;
            }
            g_loaded.erase(loaded);
        }
    }
    MKW_GUEST_NEXT(80518E10)(ctx);
    const uint32_t buffer = Memory::Read32(file + kFileBuffer);
    if (Memory::Read32(file + kFileState) != kStateMounted || buffer == 0) return true;
    std::lock_guard<std::mutex> lock(g_lock);
    ++g_archiveEpoch;
    g_loaded[key] = file;
    g_users[buffer] = {file};  // a new archive, whatever an old one at this address left behind
    return true;
}

// Before the heap spanning [start, end) is emptied or destroyed (race_heap.cpp): forget the files
// and archives in it.
void KartShare_ForgetHeap(uint32_t start, uint32_t end) {
    if (start >= end) return;
    const auto in = [&](uint32_t a) { return a >= start && a < end; };
    std::lock_guard<std::mutex> lock(g_lock);
    for (auto it = g_paint.begin(); it != g_paint.end();) {
        if (!in(it->first) && !in(it->second.model)) {
            ++it;
            continue;
        }
        g_paintFree[it->second.size].push_back(it->second.colours);
        it = g_paint.erase(it);
    }
    if (g_paint.empty()) {
        g_paintFree.clear();
        g_paintUsed = 0;
    }
    if (g_users.empty() && g_loaded.empty()) return;
    size_t forgot = 0;
    std::unordered_set<uint32_t> kept;
    for (auto it = g_users.begin(); it != g_users.end();) {
        if (in(it->first)) {
            forgot++;
            it = g_users.erase(it);
            continue;
        }
        auto& list = it->second;
        list.erase(std::remove_if(list.begin(), list.end(), in), list.end());
        if (list.empty()) {
            forgot++;
            it = g_users.erase(it);
            continue;
        }
        kept.insert(list.begin(), list.end());
        ++it;
    }
    for (auto it = g_loaded.begin(); it != g_loaded.end();) {
        if (in(it->second) || in(it->first.second) || kept.count(it->second) == 0) {
            it = g_loaded.erase(it);
        } else {
            ++it;
        }
    }
    static uint32_t logged = 0;
    if (forgot != 0 && logged++ < 8) {
        RT_LOGF("kart-share", "heap 0x%08X-0x%08X emptied: %zu shared kart archives forgotten\n", start, end, forgot);
    }
}

extern "C" void KartShare_ArchiveFileDtor_80518cf4(CpuContext* ctx) {
    Release(ctx->gpr[3]);
    MKW_GUEST_NEXT(80518CF4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80518CF4, KartShare_ArchiveFileDtor_80518cf4, "KartShare_ArchiveFileDtor_80518cf4");

extern "C" void KartShare_ArchiveFileClearAll_80519240(CpuContext* ctx) {
    Release(ctx->gpr[3]);
    MKW_GUEST_NEXT(80519240)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80519240, KartShare_ArchiveFileClearAll_80519240, "KartShare_ArchiveFileClearAll_80519240");

extern "C" void KartShare_ArchiveFileUnmount_805192cc(CpuContext* ctx) {
    Release(ctx->gpr[3]);
    MKW_GUEST_NEXT(805192CC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805192CC, KartShare_ArchiveFileUnmount_805192cc, "KartShare_ArchiveFileUnmount_805192cc");

extern "C" void KartShare_ArchiveFileClearArchive_80519370(CpuContext* ctx) {
    Release(ctx->gpr[3]);
    MKW_GUEST_NEXT(80519370)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80519370, KartShare_ArchiveFileClearArchive_80519370, "KartShare_ArchiveFileClearArchive_80519370");
