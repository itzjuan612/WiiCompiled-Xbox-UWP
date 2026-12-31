// mkw100: room for every kart's, item's and course object's ClipInfo in races of more than 12.
//
// ClipInfoMgr keeps the ClipInfo (0x24 bytes: what each screen's camera sees of an object, its
// distances and clip flags) of every kart (Kart::Player +0x6C, Kart::Player::Init), item object
// (Item::Obj +0xA4: every pooled item's InitSelf -> LoadGraphics) and course object in one array
// of 512: +0x10 the array, +0x14 its capacity, +0x18 the count. ClipInfoMgr::CreateInstance
// (0x8078746C, the constructor inlined; the standalone one at 0x807875EC has no caller) builds it,
// and ClipInfoMgr::Insert (0x80787AB8) returns null once it is full. Its callers do not check.
// The item pools grow with the racer count (about 5.5 objects per racer), so past about 80
// racers the manager is full before every item has one (karts come first, then items, then course
// objects), and a null ClipInfo is read and written at guest address 0: the
// physical MEM1 mirror, the OS globals at 0x80000000. At 1024 racers a Bob-omb's camera shake
// (RaceCameraMgr::ApplyShaking) read its position pointer from there and touched unmapped memory
// (r1k-1024b).
//
// Worse, an item without one (0x807A00D8) sets "clipped" for all four screens in address 0x20, which every
// other object without one then reads as its own flags. At 255 racers no course object has one: a bomb
// car on Moonview Highway was drawn (a model without a ClipInfo always is) and blew its victim up, but
// 0x806D9D9C took it for out of view on every screen and left the explosion out (reported 28.12.2026).
//
// Past 12 racers the array CreateInstance built is replaced, before anything is inserted, by one
// of 512 + 12 per racer, built the way CreateInstance builds it: operator new[] (0x80229DF0) and
// __construct_new_array (0x80020E34) with ClipInfo's constructor (0x80787BD8) and destructor
// (0x80787BE4). The stock array stays unused in the race heap (18 KB), which the scene frees as a
// whole. ClipInfoMgr::Update only walks the ClipInfos in use, and every per-object value lives in
// the ClipInfo itself. Up to 12 racers nothing changes; Insert counts the requests it refuses
// ([clip-info] in the log) at any racer count. MKW100_TEST_CLIP_STOCK=1 keeps the stock 512 (comparisons).

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>

// Named: the runtime builds as unity files, which merge every file's anonymous namespace.
namespace clip_info_limit {

constexpr uint32_t kMgrArray = 0x10;        // ClipInfo[capacity]
constexpr uint32_t kMgrCapacity = 0x14;     // s32, 512 stock
constexpr uint32_t kMgrCount = 0x18;        // s32, ClipInfos handed out
constexpr uint32_t kStockCapacity = 0x200;
constexpr uint32_t kClipInfoSize = 0x24;
constexpr uint32_t kArrayHeader = 0x10;     // __construct_new_array's header before the elements
constexpr uint32_t kPerRacer = 12;          // kart (1), pooled items (about 5.5) and room to spare
constexpr uint32_t kOperatorNewArray = 0x80229DF0;
constexpr uint32_t kConstructNewArray = 0x80020E34;
constexpr uint32_t kClipInfoCtor = 0x80787BD8;
constexpr uint32_t kClipInfoDtor = 0x80787BE4;
constexpr uint32_t kRacerCount = 0x20 + 0x4;  // Racedata: race scenario's racer count (u8, wbyte)

std::atomic<uint32_t> g_refused{0};

uint32_t Call(CpuContext* ctx, uint32_t fn, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0,
              uint32_t r6 = 0, uint32_t r7 = 0) {
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    ctx->gpr[5] = r5;
    ctx->gpr[6] = r6;
    ctx->gpr[7] = r7;
    InvokeIndirectCpu(fn, ctx);
    return ctx->gpr[3];
}

uint32_t Racers() {
    const uint32_t racedata = Memory::Read32(PlayerSlots::kRacedataGlobal);
    return racedata ? WideBytes::Read(racedata + kRacerCount) : 0;
}

} // namespace clip_info_limit

// ClipInfoMgr::CreateInstance(): returns the manager, built on the first call.
extern "C" void ClipInfo_CreateInstance_8078746c(CpuContext* ctx) {
    namespace cil = clip_info_limit;  // qualified: other files' anonymous names share the unity file
    MKW_GUEST_NEXT(8078746C)(ctx);
    const uint32_t mgr = ctx->gpr[3];
    const uint32_t racers = cil::Racers();
    static const bool stock = std::getenv("MKW100_TEST_CLIP_STOCK") != nullptr;
    if (mgr == 0 || racers <= 12 || stock) return;
    if (Memory::Read32(mgr + cil::kMgrCapacity) != cil::kStockCapacity ||
        Memory::Read32(mgr + cil::kMgrCount) != 0) {
        return;
    }
    const uint32_t capacity = cil::kStockCapacity + cil::kPerRacer * racers;
    const uint32_t block = cil::Call(ctx, cil::kOperatorNewArray, capacity * cil::kClipInfoSize + cil::kArrayHeader);
    if (block == 0) {
        RT_LOGF("clip-info", "%u racers: no memory for %u clip infos, the stock 512 stay\n",
                racers, capacity);
        ctx->gpr[3] = mgr;
        return;
    }
    const uint32_t array = cil::Call(ctx, cil::kConstructNewArray, block, cil::kClipInfoCtor, cil::kClipInfoDtor,
                                     cil::kClipInfoSize, capacity);
    Memory::Write32(mgr + cil::kMgrArray, array);
    Memory::Write32(mgr + cil::kMgrCapacity, capacity);
    RT_LOGF("clip-info", "%u racers: ClipInfoMgr holds %u clip infos (stock 512)\n", racers, capacity);
    ctx->gpr[3] = mgr;
}
REGISTER_NATIVE_WRAPPER_AS(0x8078746C, ClipInfo_CreateInstance_8078746c, "ClipInfo_CreateInstance_8078746c");

// ClipInfoMgr::Insert(this, ...): the next ClipInfo, or null when the manager is full.
extern "C" void ClipInfo_Insert_80787ab8(CpuContext* ctx) {
    namespace cil = clip_info_limit;
    const uint32_t mgr = ctx->gpr[3];
    MKW_GUEST_NEXT(80787AB8)(ctx);
    if (ctx->gpr[3] != 0) return;
    const uint32_t refused = ++cil::g_refused;
    if (refused == 1 || refused % 1000 == 0) {
        RT_LOGF("clip-info", "ClipInfoMgr full (%u): %u objects got no clip info so far\n",
                Memory::Read32(mgr + cil::kMgrCapacity), refused);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80787AB8, ClipInfo_Insert_80787ab8, "ClipInfo_Insert_80787ab8");
