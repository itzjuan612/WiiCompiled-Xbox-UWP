// mkw100: debug item cycler for testing, a native port of "Item Cycler (Debug and Infinite)" by _Ro
// (https://mariokartwii.com/showthread.php?tid=2674, a Gecko code hooking Item::Player::Update at
// PAL 0x80797DD8; source https://github.com/RoGamer97/My-Cheat-Code-Collection_ASM-Hacks).
//
// Config.toml [local_vs] item_cycler = "off" (default), "debug" or "infinite"; also in F10. Offline
// races only. For each local racer, Y + D-pad left/right (Classic/GameCube; D-pad alone on a
// Nunchuk) steps through Empty, Green Shell, Red Shell, Banana, Fake Box, Mushroom, Triple
// Mushroom, Bob-omb, Blue Shell, Lightning, Star, Golden Mushroom, Mega, Blooper, POW, Thunder
// Cloud, Bullet Bill, Triple Green, Triple Red, Triple Banana and puts the item in the slot. Under
// Item Fever the cycle goes on through its own items, ids 0x15..0x29 (its code treats exactly that
// range as its items, e.g. 0x81857B30).
//   debug:    items are used up as normal; using an item with the slot empty refills it with the
//             last cycled item.
//   infinite: the slot keeps the cycled item (it is put back whenever it changes).
// Nothing happens while the roulette spins, with a Wii Wheel, or for CPU and online racers.
// The state (the cycled index) is kept in Item::Player's padding byte 0xB3, as in the code.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "hle/chaos.h"
#include "hle/knockout.h"
#include "local_vs.h"
#include "hle/mod_build.h"
#include "memory.h"
#include "places_ahead.h"
#include "hle/race_studio.h"
#include "recomp_mod_loader.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kGetControllerHolder = 0x805903F4;  // Kart::Link::GetControllerHolder(this)
constexpr uint32_t kSetItem = 0x807BC940;              // Item::PlayerInventory::SetItem(inv, item, 0)
constexpr uint32_t kCycleIndex = 0xB3;                 // u8 padding in Item::Player
constexpr uint32_t kRoulette = 0x58;                   // nonzero while the slot spins
constexpr uint32_t kUseFlags = 0xC;                    // u16
constexpr uint32_t kInventory = 0x88;
constexpr uint32_t kSlotItem = 0x8C;                   // the item in the slot (0x14 = none)
constexpr uint32_t kControllerType = 0xC8;             // ControllerHolder, 0 = Wii Wheel
constexpr uint32_t kButtons = 0x2C;                    // inputStates[0] actions << 16 | raw
constexpr uint32_t kPreviousButtons = 0x44;            // inputStates[1]
constexpr uint32_t kNetController = 0x809C20D8;        // RKNet::Controller*: roomType at +0xE8
constexpr uint32_t kItemPlayers = 0x809C3618;          // Item::Manager*: Item::Player array at +0x14
constexpr uint32_t kItemPlayerBytes = 0x248;

// Item ids in cycle order; index 0 (0x14) is the empty slot.
constexpr std::array<uint8_t, 41> kCycleIds{{0x14, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                                             0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12,
                                             0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E,
                                             0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29}};
constexpr uint32_t kStockCycle = 20;  // empty + the 19 stock items

// The ids in the cycle: Item Fever's 21 items too when that pack runs.
uint32_t CycleSize() {
    static const bool itemFever = RecompMod::RiivolutionXml().find("ItemFever") != std::string::npos;
    return itemFever || ModBuild::HasKnownItemFeverCode() ? uint32_t(kCycleIds.size()) : kStockCycle;
}

bool Offline() {
    const uint32_t net = Memory::Read32(kNetController);
    return net == 0 || Memory::Read32(net + 0xE8) == 0;
}

void SetSlot(CpuContext* ctx, const CpuContext& saved, uint32_t player, uint32_t item) {
    *ctx = saved;
    ctx->gpr[3] = player + kInventory;
    ctx->gpr[4] = item;
    ctx->gpr[5] = 0;
    InvokeIndirectCpu(kSetItem, ctx);
}

// The course's item points: for each point the places of all points up to two steps away, in both directions, read when the first
// racer of a race is near it. Read from the game's memory for every racer in every step this was 0.7 of 28.4 ms with 2,500 racers.
struct ItemPoints {
    struct Near {
        bool read = false;
        bool whole = false;  // false: something in it is not as expected, the game checks it itself
        std::vector<float> x, y, z;
    };
    uint32_t section = 0;  // 0: a new race, nothing read yet
    std::vector<Near> around;

    // Of the point with this number, which has to be below the section's count.
    const Near& Of(uint32_t from, uint32_t count, uint32_t points, uint32_t id) {
        if (section != from || around.size() != count) {
            section = from;
            around.assign(count, {});
        }
        if (!around[id].read) around[id] = Read(points, count, id);
        return around[id];
    }

private:
    static Near Read(uint32_t points, uint32_t count, uint32_t id) {
        using namespace MemoryInline;
        Near around;
        around.read = true;
        std::vector<uint32_t> found;
        const uint32_t current = FlatRead32(points + 4 * id);
        if (!current || !Collect(points, count, id, current, found)) return around;
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        const uint32_t own = FlatRead32(current);
        for (const uint32_t pos : found) {
            // In the same place as the point itself: never farther away.
            if (own && FlatRead32(pos) == FlatRead32(own) && FlatRead32(pos + 4) == FlatRead32(own + 4) &&
                FlatRead32(pos + 8) == FlatRead32(own + 8)) return around;
            around.x.push_back(float(FlatReadFloat32(pos)));
            around.y.push_back(float(FlatReadFloat32(pos + 4)));
            around.z.push_back(float(FlatReadFloat32(pos + 8)));
        }
        around.whole = true;
        return around;
    }

    static bool Collect(uint32_t points, uint32_t count, uint32_t id, uint32_t current, std::vector<uint32_t>& found) {
        using namespace MemoryInline;
        const auto add = [&](uint32_t candidate) {
            const uint32_t pos = candidate ? FlatRead32(candidate) : 0;
            if (pos) found.push_back(pos);
            return pos != 0;
        };
        for (uint32_t side = 0; side < 2; ++side) {
            const uint32_t n = FlatRead8(current + 0x10 + side);
            if (n > 6) return false;
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t next = FlatRead8(current + 4 + 6 * side + i);
                if (next >= count) return false;
                const uint32_t neighbor = FlatRead32(points + 4 * next);
                if (!add(neighbor)) return false;
                for (uint32_t other = 0; other < 2; ++other) {
                    const uint32_t m = FlatRead8(neighbor + 0x10 + other);
                    if (m > 6) return false;
                    for (uint32_t j = 0; j < m; ++j) {
                        const uint32_t end = FlatRead8(neighbor + 4 + 6 * other + j);
                        if (end != id && (end >= count || !add(FlatRead32(points + 4 * end)))) return false;
                    }
                }
            }
        }
        return true;
    }
};
ItemPoints g_itemPoints;
MKW_SAVE_STATE_PART(.name = "item points", .load = [] { g_itemPoints.section = 0; });  // the loaded race may be on another course

// 807b8a9c checks both directions out to two hops. leave point changes and recovery to the game.
bool SameItemPoint(uint32_t point, float x, float y, float z) {
    using namespace MemoryInline;
    const uint32_t id = FlatRead8(point);
    if (id == 0xFF) return true;
    const uint32_t map = FlatRead32(0x809BD6E8);
    const uint32_t section = map ? FlatRead32(map + 0x18) : 0;
    if (!section) return false;
    const uint32_t count = FlatRead16(section + 4), points = FlatRead32(section);
    if (id >= count || !points) return false;
    const auto distance = [&](float px, float py, float pz) {
        const float dx = x - px, dy = y - py, dz = z - pz;
        return dx * dx + dy * dy + dz * dz;
    };
    const float here = distance(FlatReadFloat32(point + 4), FlatReadFloat32(point + 8), FlatReadFloat32(point + 12));
    if (!(here < 144000000.f)) return false;
    const ItemPoints::Near& around = g_itemPoints.Of(section, count, points, id);
    if (!around.whole) return false;
    const float *const nx = around.x.data(), *const ny = around.y.data(), *const nz = around.z.data();
    const uint32_t all = uint32_t(around.x.size());
    uint32_t farther = 0;
    for (uint32_t i = 0; i < all; ++i) farther += distance(nx[i], ny[i], nz[i]) > here;
    return farther == all;
}

// LocalVs::LargeField, asked once a step: Item::Manager::Update starts with the first racer.
bool LargeFieldThisStep(uint32_t player) {
    static bool large = false;
    if (player == MemoryInline::FlatRead32(MemoryInline::FlatRead32(kItemPlayers) + 0x14)) large = LocalVs::LargeField();
    return large;
}

// In a race past LocalVs::LargeFieldFrom() racers.
bool UpdateIdleItemPlayer(uint32_t player) {
    using namespace MemoryInline;
    static const bool enabled = std::getenv("MKW100_TEST_PLAIN_ITEM_PLAYER") == nullptr;
    if (!enabled || FlatRead32(player + kSlotItem) != 0x14 ||
        FlatRead32(player + 0xC8) != 0x10 || FlatRead32(player + kRoulette) ||
        FlatRead8(player + 0x1A) || FlatRead32(0x809C38C0) == 60) return false;
    const uint32_t parts = FlatRead32(player), state = FlatRead32(parts + 4);
    uint16_t flags = FlatRead16(player + kUseFlags);
    const uint32_t state0 = FlatRead32(state + 4), state1 = FlatRead32(state + 8);
    if ((flags & 0x1500) || (state0 & 0x10) || (state1 & 0x1B) ||
        (FlatRead32(state + 0xC) & 0x020C0100) || (FlatRead32(state + 0x14) & 0x74E80)) return false;
    const uint32_t id = MKW100_WideLoad(FlatRead32(parts), 0x10);
    if (!id) return false;
    const uint32_t racers = FlatRead32(FlatRead32(0x809BD730) + 0xC);
    const uint32_t input = FlatRead32(FlatRead32(racers + 4 * id) + 0x48);
    if (FlatRead16(input + kButtons) & 4) return false;

    const uint32_t body = FlatRead32(FlatRead32(parts + 8) + 0x90);
    const uint32_t pos = FlatRead32(body + 4) + 0x68;
    const float x = FlatReadFloat32(pos), y = FlatReadFloat32(pos + 4), z = FlatReadFloat32(pos + 8);
    const float dx = x - float(FlatReadFloat32(player + 0x24));
    const float dy = y - float(FlatReadFloat32(player + 0x28));
    const float dz = z - float(FlatReadFloat32(player + 0x2C));
    const float squared = dx * dx + dy * dy + dz * dz;
    if (!(squared > 0) || !SameItemPoint(player + 0x44, x, y, z)) return false;

    // update throw direction and smoothing even while the slot is empty.
    const float stick = FlatReadFloat32(input + 0x30), previous = FlatReadFloat32(player + 0x23C);
    FlatWriteFloat32Native(player + 0x23C, std::clamp(stick, previous - 1.f / 15, previous + 1.f / 15));
    FlatWrite32(player + 0x240, FlatRead32(player + 0x240) - 1);
    FlatWriteFloat32Native(player + 0x24, x);
    FlatWriteFloat32Native(player + 0x28, y);
    FlatWriteFloat32Native(player + 0x2C, z);
    FlatWriteFloat32Native(player + 0x34, dx);
    FlatWriteFloat32Native(player + 0x38, dy);
    FlatWriteFloat32Native(player + 0x3C, dz);
    float slope = dy / std::sqrt(squared);
    if (state0 & 0x8000) slope = std::clamp(slope, -0.85f, 0.85f);
    const float axis = (state1 & 0x408001) ? 0.f : float(FlatReadFloat32(body + 0xE8));
    const float speed = FlatReadFloat32(FlatRead32(parts + 0x28) + 0xB0);
    const float pitch = FlatReadFloat32(player + 0x40);
    FlatWriteFloat32Native(player + 0x40, pitch + (0.9f * (axis + speed * (slope - axis)) - pitch) * 0.05f);
    flags = (flags & 0x0D30) | 0x200;
    const float aim = FlatReadFloat32(input + 0x34);
    if (aim > 0.6f) flags |= 0x10;
    else if (aim < 0.1f) flags &= ~0x10;
    if (aim < -0.6f) flags |= 0x20;
    else if (aim > -0.1f) flags &= ~0x20;
    FlatWrite16(player + kUseFlags, flags);
    FlatWrite16(player + 0x238, 0);
    return true;
}

// All that UpdateIdleItemPlayer reads.
template <typename Reads>
void IdleItemPlayerReads(Reads& reads, uint32_t player) {
    reads.Add(player, 0, 0x5C);
    reads.Add(player, kSlotItem);
    reads.Add(player, 0xC8);
    reads.Add(player, 0x238, 12);
    const uint32_t parts = reads.Follow(player, 0), link = reads.Follow(parts, 0);
    reads.AddNumber(link, 0x10);
    reads.Add(reads.Follow(parts, 4), 4, 0x14);
    const uint32_t body = reads.Follow(reads.Follow(parts, 8), 0x90);
    reads.Add(reads.Follow(body, 4), 0x68, 12);
    reads.Add(body, 0xE8);
    reads.Add(reads.Follow(parts, 0x28), 0xB0);
    if (link == 0) return;
    const uint32_t racers = Memory::Read32(Memory::Read32(0x809BD730) + 0xC);
    reads.Add(reads.Follow(Memory::Read32(racers + 4 * WideBytes::Read(link + 0x10)), 0x48), kButtons, 12);
}

} // namespace

// The items of a new race are set up (item_limits.cpp): perhaps another course at the same address.
void ItemCycler_NewRace() { g_itemPoints.section = 0; }

// Item::Player::Update(this)
extern "C" void ItemCycler_PlayerUpdate_80797928(CpuContext* ctx) {
    const uint32_t player = ctx->gpr[3];
    static PlacesAhead<28> ahead;
    const bool large = LargeFieldThisStep(player);
    const uint32_t place = large ? (player - Memory::Read32(Memory::Read32(kItemPlayers) + 0x14)) / kItemPlayerBytes : 0;
    if (large) ahead.Ask(place);
    RaceStudio::BeforeItems(ctx, player);
    if (!Knockout::GoneKart(player) && !(large && UpdateIdleItemPlayer(player))) MKW_GUEST_NEXT(80797928)(ctx);
    if (large) ahead.Keep(place, [&](auto& reads) { IdleItemPlayerReads(reads, player); });
    RaceStudio::AfterItems(ctx, player);
    Chaos::RacerFrame(ctx, player);
    const LocalVs::ItemCycler mode = LocalVs::CurrentItemCycler();
    if (mode == LocalVs::ItemCycler::Off || !Offline()) return;
    // Only local racers: Kart::Link -> pointers -> flags at +0x14, bit 1.
    const uint32_t link = Memory::Read32(player);
    if (link < 0x80000000u) return;
    const uint32_t pointers = Memory::Read32(link + 4);
    if (pointers < 0x80000000u || (Memory::Read32(pointers + 0x14) & 2) == 0) return;

    const CpuContext saved = *ctx;
    ctx->gpr[3] = player;
    InvokeIndirectCpu(kGetControllerHolder, ctx);
    const uint32_t holder = ctx->gpr[3];
    *ctx = saved;
    if (holder < 0x80000000u) return;
    const uint32_t type = Memory::Read32(holder + kControllerType);
    if (type == 0 || Memory::Read32(player + kRoulette) != 0) return;

    uint32_t index = Memory::Read8(player + kCycleIndex);
    const uint32_t size = CycleSize();
    if (index >= size) index = 0;
    const uint32_t buttons = Memory::Read32(holder + kButtons);
    const uint32_t previous = Memory::Read32(holder + kPreviousButtons);
    const uint32_t hold = type < 2 ? type : type == 2 ? 0x20 : 0x800;  // Nunchuk, Classic Y, GameCube Y
    const uint32_t pressed = buttons & ~previous & 3;                  // D-pad left (1) / right (2)
    if ((buttons & hold) != 0 && pressed != 0) {
        index = (pressed & 1) ? (index == 0 ? size - 1 : index - 1) : (index + 1 == size ? 0 : index + 1);
        Memory::Write8(player + kCycleIndex, uint8_t(index));
        SetSlot(ctx, saved, player, kCycleIds[index]);
    } else if (mode == LocalVs::ItemCycler::Infinite) {
        if (index != 0 && Memory::Read32(player + kSlotItem) != kCycleIds[index]) {
            SetSlot(ctx, saved, player, kCycleIds[index]);
        }
    } else if ((Memory::Read16(player + kUseFlags) & 0x46) == 0x40) {
        SetSlot(ctx, saved, player, kCycleIds[index]);  // debug: use with an empty slot refills it
    }
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x80797928, ItemCycler_PlayerUpdate_80797928, "ItemCycler_PlayerUpdate_80797928");

// Item::Manager::GetHeldCount(object kind): how many of it all racers hold or carry. Asked for 15 kinds in every step, with two calls a
// racer; here in one loop.
extern "C" void ItemCycler_GetHeldCount_8079a65c(CpuContext* ctx) {
    using namespace MemoryInline;
    static const bool enabled = std::getenv("MKW100_TEST_PLAIN_ITEM_PLAYER") == nullptr;
    if (!enabled || !LocalVs::LargeField()) return MKW_GUEST_NEXT(8079A65C)(ctx);
    constexpr uint32_t kItems = 0x809C36A0, kItemBytes = 28;  // of each item: the object kind at +4, how many of them at +8
    const uint32_t kind = ctx->gpr[3], count = WideBytes::Read(0x809C38B8);
    uint32_t player = FlatRead32(FlatRead32(0x809C3618) + 0x14), held = 0;
    for (uint32_t i = 0; i < count; ++i, player += 0x248) {
        const uint32_t slot = FlatRead32(player + kSlotItem);
        if (slot != 0x14 && FlatRead32(kItems + slot * kItemBytes + 4) == kind) held += FlatRead32(player + 0x90);
        if (FlatRead32(player + kRoulette) == 0 || FlatRead8(player + 0x82) != 0) continue;
        const uint32_t item = kItems + FlatRead32(player + 0x74) * kItemBytes;
        if (FlatRead32(item + 4) == kind) held += FlatRead32(item + 8);
    }
    ctx->gpr[3] = held;
}
MKW_NATIVE_KEEPS_FPRS(ItemCycler_GetHeldCount_8079a65c);
REGISTER_NATIVE_WRAPPER_AS(0x8079A65C, ItemCycler_GetHeldCount_8079a65c, "ItemCycler_GetHeldCount_8079a65c");
