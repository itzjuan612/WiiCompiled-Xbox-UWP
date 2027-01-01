// mkw100: item limits for races of more than 12 players.
//
// Each item object kind has a limit, the most of it that may be in play at once
// (Item::ObjProperties[15] at 0x809C2F48, stride 0x74, u32 limit at +0x4). ComputeCapacities
// (0x80790FB8) turns the limits into pool capacities (+0xC, +0x10), and Item::Manager's
// ObjHolders allocate their pools from them when the manager is constructed (0x807992D8). An item
// pulled with no room left in its pool is replaced by a mushroom (Item::Manager::
// IsThereCapacityForItem 0x80799BE8). The stock limits are sized for 12 players, so with 100
// most pulls of stars, megas and shells came out as mushrooms.
//
// For more than 12 players each limit is scaled by players / 12, rounded up, before the
// capacities are computed from it. Items that hit the whole field (blue shell,
// lightning, blooper, POW) keep their stock limit and are pulled less often (kRarerFieldItems). A gameplay
// choice: the game has no data for 13+ players. Up to 12 players everything runs unchanged.
//
// What blocks these four in the game: Item::SlotData counts a timer down for each (+0x34 lightning, +0x38 blue
// shell, +0x3C blooper, +0x40 POW), and DecideItem (0x807BB42C) leaves the item out until it is 0. The race's
// start sets them to 1800, 1800, 900 and 1200 frames, and whoever uses a lightning, blooper or POW sets its
// timer again, for everybody (the blue shell's is only set at the start). It also leaves an item out once as
// many are held or out as its limit. CanItemNotBeObtained (0x807BB380: timer above 300, or above 0) is not part
// of a pull: only the item events of other consoles ask it (0x80796CA0, 0x8065E0A0), which no race of ours has,
// online ones neither. The seconds can be one's own (item_waits.cpp). Until 28.12.2026 a longer wait stood there, compared the wrong way round; it never ran.
//
// Offline the human racers pull these four at the game's own rate again (28.12.2026: past 12 racers the player
// almost never got one): no redone roll, timers of their own that only the start and human racers set, and a
// place more of each item per human racer that the computer racers leave free. Computer racers are as before.

#include "kart_workers.h"
#include "abi_bridge.h"
#include "boot_race.h"
#include "guest_function_imports.h"
#include "hle/mod_build.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "hle/base_skins.h"
#include "hle/chaos.h"
#include "hle/knockout.h"
#include "hle/item_waits.h"
#include "hle/landing_items.h"
#include "hle/netplay.h"
#include "local_vs.h"
#include "memory.h"
#include "recomp_mod_loader.h"
#include "runtime_log.h"
#include "save_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace {

// Toggle for the whole change; off runs the game's own limits at every player count.
constexpr bool kScaleItemLimits = true;
// Toggle: past 12 players a pulled field-hitting item (blue shell, lightning, blooper, POW) is kept
// with probability sqrt(12 / players), otherwise the roll is redone (up to 4 times). Every one of
// them hits most of a 100-kart field.
// 100-racer oracle race: 14 of 648 pulls (2.2%) -> 8 of 662 (1.2%).
constexpr bool kRarerFieldItems = true;
constexpr uint32_t kItemStockPlayers = 12;
constexpr uint32_t kItemRacedata = 0x809BD728;      // Racedata*, u8 player count at +0x24
constexpr uint32_t kItemObjProperties = 0x809C2F48; // Item::ObjProperties[15]
constexpr uint32_t kItemObjStride = 0x74;
constexpr uint32_t kItemObjLimit = 0x4;
constexpr uint32_t kItemObjKinds = 15;
constexpr uint32_t kItemTable = 0x809C36A0;         // by ItemId, stride 0x1C: ItemObjId +0x4, how many +0x8

// ItemObjId: 5 blue shell, 6 lightning, 10 blooper, 11 POW. Their timers: kFieldItemTimers.
constexpr bool IsFieldItem(uint32_t id) { return id == 5 || id == 6 || id == 10 || id == 11; }

// Item Fever reworks the Thunder Cloud (ItemObjId 14) with its own per-cloud data, made for the
// stock limit: a second cloud object read a garbage list in Item::ObjKumo::InitSelf and a later
// cloud spawned with no model (100 racers). Under that pack the cloud keeps its stock limit.
bool ItemFeverPack() {
    static const bool itemFever = RecompMod::RiivolutionXml().find("ItemFever") != std::string::npos;
    return itemFever || ModBuild::HasKnownItemFeverCode();  // or Retro Rewind with its items
}
bool KeepsStockLimit(uint32_t id) { return IsFieldItem(id) || (id == 14 && ItemFeverPack()); }

// The field items' redo rolls (ItemSlot_DecideItem): a fixed seed, again at every race's start
// (ComputeCapacities), so the oracle race stays reproducible and every game of a room rolls the same:
// a newcomer between races (wfc26-late) started from the seed while the others carried the last
// race's state on, and their races parted at the first field item.
constexpr uint32_t kFieldRollSeed = 0x9E3779B9u;
uint32_t gFieldRollState = kFieldRollSeed;
MKW_SAVE_STATE(gFieldRollState);

// This race's, taken at its start. Online every game has to have the same.
LocalVs::ItemsOut gItemsOut = LocalVs::kItemsOutDefault;
MKW_SAVE_STATE(gItemsOut);
constexpr uint32_t kItemsOutStock = 255, kItemsOutWholeField = 1000;  // "some": the game's 30 up to the first, as many as the field from the second

uint32_t ItemPlayerCount() {
    const uint32_t racedata = Memory::Read32(kItemRacedata);
    return racedata == 0 ? 0 : WideBytes::Read(racedata + 0x24);
}

// The human racers' own odds for the four field items (see the top).
struct FieldItem {
    uint32_t object;  // ItemObjId
    uint32_t timer;   // in Item::SlotData
    int32_t start;    // frames at the race's start, and after a use (blue shell: only at the start)
};
constexpr std::array<FieldItem, 4> kFieldItemTimers{{{6, 0x34, 1800}, {5, 0x38, 1800}, {10, 0x3C, 900}, {11, 0x40, 1200}}};
constexpr uint32_t kItemOnlineRace = 0x809C38B9;  // u8, not 0 in an online race
constexpr uint32_t kItemManagerGlobal = 0x809C3618;
constexpr uint32_t kItemHolders = 0x48, kItemHolderStride = 0x24, kItemHolderLimit = 0x1C;  // Item::ObjHolder[15]
constexpr uint32_t kItemPlayerHuman = 0x19;       // u8 of an Item::Player

uint32_t gHumanRacers = 0;                  // that have these odds in this race; 0: nobody, all as before
std::array<int32_t, 4> gHumanItemTimers{};  // kFieldItemTimers' order
MKW_SAVE_STATE(gHumanRacers, gHumanItemTimers);

// After the start and after a use: the game's own (FieldItem::start), or the player's seconds (F10 "Item waiting times").
int32_t HumanWait(size_t i) { return ItemWaits::Frames(kFieldItemTimers[i].timer); }

// Counted when a race's item properties are set up. Online everybody is human: nobody gets them there.
uint32_t CountHumanRacers(uint32_t players) {
    // MKW100_TEST_PLAYER_ODDS=0 (tests): the player's odds as they were.
    static const bool off = [] { const char* v = std::getenv("MKW100_TEST_PLAYER_ODDS"); return v && v[0] == '0'; }();
    if (off || players <= kItemStockPlayers || Netplay::Active() || Memory::Read8(kItemOnlineRace) != 0) return 0;
    const uint32_t racedata = Memory::Read32(kItemRacedata);
    uint32_t humans = 0;
    for (uint32_t i = 0; i < players; ++i) {
        humans += Memory::Read32(PlayerSlots::PlayerAddress(racedata, racedata + 0x20, i) + 0x10) == 0;  // a real local player
    }
    return humans;
}

uint32_t ItemHolderLimit(uint32_t object) {
    return Memory::Read32(kItemManagerGlobal) + kItemHolders + object * kItemHolderStride + kItemHolderLimit;
}

// For the time of one racer's roll: a human racer's sees the human racers' timers, a computer racer's limits without the human
// racers' places.
class RollOdds {
public:
    RollOdds(uint32_t slots, bool human) : slots_(slots), human_(human), on_(gHumanRacers != 0) {
        if (!on_) return;
        for (size_t i = 0; i < kept_.size(); ++i) {
            const uint32_t address = Address(i);
            kept_[i] = Memory::Read32(address);
            const uint32_t limit = kept_[i] > gHumanRacers ? kept_[i] - gHumanRacers : 0;
            Memory::Write32(address, human_ ? uint32_t(gHumanItemTimers[i]) : limit);
        }
    }
    ~RollOdds() {
        if (!on_) return;
        for (size_t i = 0; i < kept_.size(); ++i) Memory::Write32(Address(i), kept_[i]);
    }
    RollOdds(const RollOdds&) = delete;
    RollOdds& operator=(const RollOdds&) = delete;

private:
    uint32_t Address(size_t i) const {
        return human_ ? slots_ + kFieldItemTimers[i].timer : ItemHolderLimit(kFieldItemTimers[i].object);
    }
    uint32_t slots_;
    bool human_, on_;
    std::array<uint32_t, 4> kept_{};
};

} // namespace

// How many items may be out or held in the whole race, all kinds together: 30 in the game, for 12 racers. With more, no box gives triple
// shells or bananas (Item::SlotData::DecideItem leaves out items 16 to 18), and the oldest item of each kind that has lain for 5 seconds goes
// (Item::Obj::TryDisappearDueToExcess). A big field is over 30 a second after the first boxes: 3 triples in 3,756 boxes with 1,024 racers.
// So it may grow with the field (F10 "Items out at once", LocalVs::ItemsOut). What that costs on Luigi Circuit (29.12.2026), against 30:
//   255 racers: 60 items 12% of the speed, 90 18%, 160 20%, 320 and more 16%
//   504 racers: 120 items nothing that can be measured, 320 and more 6%
//   1,024 and 10,240 racers, as many as the field (30 for every 12): 3%
// (100 racers run at the full 60 with any number, so nothing shows there.) "Some" keeps 30 up to 255 racers and then grows, 140 at 504 and the
// whole field's from 1,000. Item::Manager +0x42C is the count minus this number (item_fever.cpp).
// MKW100_TEST_ITEMS_OUT=30 is the game's own, to compare.
int32_t ItemLimits_ItemsOut(int32_t stock) {
    static const int32_t test = [] {
        const char* text = std::getenv("MKW100_TEST_ITEMS_OUT");
        return text == nullptr ? 0 : int32_t(std::strtol(text, nullptr, 0));
    }();
    if (test > 0) return test;
    const uint32_t players = ItemPlayerCount();
    if (!kScaleItemLimits || players <= kItemStockPlayers || stock <= 0 || gItemsOut == LocalVs::ItemsOut::Original) return stock;
    const uint32_t field = uint32_t(stock) * players / kItemStockPlayers;
    if (gItemsOut == LocalVs::ItemsOut::Field || players >= kItemsOutWholeField) return int32_t(field);
    if (players <= kItemsOutStock) return stock;
    const float share = float(players - kItemsOutStock) / float(kItemsOutWholeField - kItemsOutStock);
    return std::max(stock, int32_t(float(field) * share * share));
}
extern bool g_itemsOutUnscaled;

// Item::ObjProperties::ComputeCapacities. The Item::Manager constructor (0x807992D8) copies every
// race's properties fresh from StaticR (0x80790AFC) and then calls this, so the limits read here
// are always the stock ones.
void ItemCycler_NewRace();  // item_cycler.cpp

extern "C" void ItemObjProperties_ComputeCapacities_80790fb8(CpuContext* ctx) {
    ItemCycler_NewRace();
    const uint32_t players = ItemPlayerCount();
    gItemsOut = Netplay::Active() ? LocalVs::kItemsOutDefault : LocalVs::CurrentItemsOut();
    gFieldRollState = kFieldRollSeed ^ BootRace::RaceNumberMix();
    if (gFieldRollState == 0) gFieldRollState = 1;  // it would stay 0
    if (kScaleItemLimits && players > kItemStockPlayers) {
        // Everybody a custom character, or kinds with a skin of their own, past 4096 racers: their models need the room (an item takes about 3 KB), and 60% of the items
        // is still far more than are ever out at once. With only one item in the boxes the others get less anyway, below.
        const uint32_t share = players > 4096 && (BaseSkins::Everybody() || BaseSkins::SkinsChosen()) && Chaos::OnlyItem() < 0 ? 60 : 100;
        for (uint32_t i = 0; i < kItemObjKinds; ++i) {
            const uint32_t address = kItemObjProperties + i * kItemObjStride + kItemObjLimit;
            const uint32_t stock = Memory::Read32(address);
            if (!KeepsStockLimit(i)) {
                Memory::Write32(address, (stock * players * share / 100 + kItemStockPlayers - 1) / kItemStockPlayers);
            }
            RT_LOGF("item-limits", "%u players: item object %u limit %u -> %u\n", players, i, stock, Memory::Read32(address));
        }
    }
    // Only one item in every box (chaos option): enough of it for everybody, or most pulls would come out as mushrooms.
    if (const int only = Chaos::OnlyItem(); only >= 0) {
        const uint32_t entry = kItemTable + uint32_t(only) * 0x1C;
        const uint32_t object = Memory::Read32(entry + 0x4), wanted = std::min<uint32_t>(players, 255) * Memory::Read32(entry + 0x8);
        const uint32_t address = kItemObjProperties + object * kItemObjStride + kItemObjLimit;
        if (object < kItemObjKinds && !(object == 14 && ItemFeverPack()) && Memory::Read32(address) < wanted) {
            Memory::Write32(address, wanted);
            RT_LOGF("item-limits", "only item %d: item object %u limit %u\n", only, object, wanted);
        }
    }
    // ... and past 4096 racers not more than 1000 of the others, which only come from the item rain then: an item takes about 3 KB, and
    // the 54,000 of 10,000 racers 170 MB. The mushroom (3) stays: it is what a box gives when the item has run out.
    if (const int only = Chaos::OnlyItem(); only >= 0 && players > 4096) {
        const uint32_t object = Memory::Read32(kItemTable + uint32_t(only) * 0x1C + 0x4);
        for (uint32_t i = 0; i < kItemObjKinds; ++i) {
            const uint32_t address = kItemObjProperties + i * kItemObjStride + kItemObjLimit;
            if (i != object && i != 3 && Memory::Read32(address) > 1000) Memory::Write32(address, 1000);
        }
        RT_LOGF("item-limits", "only item %d: at most 1000 of the others\n", only);
    }
    // Many blue shells (chaos option): room for those on their way.
    if (const uint32_t shells = Chaos::BlueShellsAtOnce(); shells != 0) {
        const uint32_t address = kItemObjProperties + 5 * kItemObjStride + kItemObjLimit;
        if (Memory::Read32(address) < shells) Memory::Write32(address, shells);
    }
    if (const uint32_t bombs = Chaos::BombsAtOnce(players); bombs != 0) {  // the same for Bob-ombs, object 9
        const uint32_t address = kItemObjProperties + 9 * kItemObjStride + kItemObjLimit;
        if (Memory::Read32(address) < bombs) Memory::Write32(address, bombs);
    }
    // A place of each field item for every human racer, on top of all that: RollOdds keeps the computer racers out of it.
    gHumanRacers = CountHumanRacers(players);
    // Not 0: past 12 racers whoever stands in an item box has an item chosen before the first update sets them (item_waits.cpp).
    for (size_t i = 0; i < gHumanItemTimers.size(); ++i) gHumanItemTimers[i] = HumanWait(i);
    if (gHumanRacers != 0) {
        for (const FieldItem& item : kFieldItemTimers) {
            const uint32_t address = kItemObjProperties + item.object * kItemObjStride + kItemObjLimit;
            Memory::Write32(address, Memory::Read32(address) + gHumanRacers);
        }
        RT_LOGF("item-limits", "%u human racers: the game's own odds for blue shell, lightning, blooper and POW\n", gHumanRacers);
    }
    LandingItems::OnItemProperties(kItemObjProperties, ItemPlayerCount());
    MKW_GUEST_NEXT(80790FB8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80790FB8, ItemObjProperties_ComputeCapacities_80790fb8, "ItemObjProperties_ComputeCapacities_80790fb8");

// Item::Manager gives a racer a thunder cloud. The karts' loops keep a note of who has one.
void KartGates_NewCloud();  // kart_gates.cpp
extern "C" void ItemLimits_ThunderCloud_8079a298(CpuContext* ctx) {
    KartGates_NewCloud();
    MKW_GUEST_NEXT(8079A298)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079A298, ItemLimits_ThunderCloud_8079a298, "ItemLimits_ThunderCloud_8079a298");

namespace {
// ItemId (not ItemObjId): 7 blue shell, 8 lightning, 12 blooper, 13 POW.
constexpr bool IsFieldItemId(uint32_t id) { return id == 7 || id == 8 || id == 12 || id == 13; }
uint32_t NextFieldRoll() {
    gFieldRollState ^= gFieldRollState << 13;
    gFieldRollState ^= gFieldRollState >> 17;
    gFieldRollState ^= gFieldRollState << 5;
    return gFieldRollState;
}
} // namespace

void KartLoops_Decides(bool on);  // kart_loops.cpp: the roulette looks at all karts
static void ItemSlot_Decide(CpuContext* ctx) {
    KartLoops_Decides(true);
    // Items for everybody (chaos options) come while Item::Manager::Update runs, between its writing the number with 30 and the wrapper's correction.
    const uint32_t manager = g_itemsOutUnscaled ? Memory::Read32(0x809C3618) : 0, out = manager != 0 ? Memory::Read32(manager + 0x42C) : 0;
    if (manager != 0) Memory::Write32(manager + 0x42C, out + uint32_t(30 - ItemLimits_ItemsOut(30)));
    MKW_GUEST_NEXT(807BB42C)(ctx);
    if (manager != 0) Memory::Write32(manager + 0x42C, out);
    KartLoops_Decides(false);
}

namespace {
// MKW100_TRACE_PULLS=1 (tests): every pull past the redone rolls, with what comes out of it: a full item turns into a mushroom.
void TracePull(CpuContext* ctx, uint32_t position, bool human) {
    static const bool on = std::getenv("MKW100_TRACE_PULLS") != nullptr;
    if (!on) return;
    const CpuContext kept = *ctx;
    const uint32_t item = ctx->gpr[3];
    InvokeIndirectCpu(0x80799BE8, ctx);  // Item::Manager::IsThereCapacityForItem(item)
    const bool room = (ctx->gpr[3] & 0xFF) != 0;
    *ctx = kept;
    static uint32_t pulls = 0;
    RT_LOGF("item-pull", "%u: %s, place %u, item %u%s\n", ++pulls, human ? "human" : "computer", position, item,
            room ? "" : " (no room)");
}
// MKW100_TEST_ODDS=<n> (tests): rolls each of a person's pulls, and every 50th of the others, n times and counts the items; changes the race.
template <typename Decide>
void TraceOdds(CpuContext* ctx, uint32_t position, bool person, const Decide& decide) {
    static const int rolls = [] { const char* v = std::getenv("MKW100_TEST_ODDS"); return v ? std::atoi(v) : 0; }();
    static uint32_t others = 0;
    if (rolls <= 0 || (!person && ++others % 50 != 0)) return;
    const CpuContext kept = *ctx;
    std::array<int, 32> count{};
    for (int i = 0; i < rolls; ++i) {
        decide();
        ++count[ctx->gpr[3] & 31];
        *ctx = kept;
    }
    std::string text;
    for (size_t i = 0; i < count.size(); ++i) {
        if (count[i] != 0) text += " " + std::to_string(i) + ":" + std::to_string(count[i]);
    }
    RT_LOGF("item-odds", "%s, place %u, %d rolls:%s\n", person ? "human" : "computer", position, rolls, text.c_str());
}
} // namespace

// ItemSlotData::DecideItem(this, boxType, position, isHuman, hasTriple, Item::Player*) -> ItemId. The course objects that drop
// items (Objects::ItemDropper::DropItem) ask as a human without a player: theirs are no human racer's.
static void ItemSlot_DecideForRace(CpuContext* ctx) {
    // The table has a row for every place of the field that started (item_slots.cpp). With most of it knocked out the places left were
    // all in its front rows: no lightning, star or Bullet Bill for anybody. The box goes by the place among those still in.
    const uint32_t started = ItemPlayerCount(), players = Knockout::StillIn(started);
    ctx->gpr[5] = Knockout::PlaceInField(ctx->gpr[5], started);
    const CpuContext entry = *ctx;
    const uint32_t position = WideBytes::Racer(entry.gpr[5]);
    const bool human = gHumanRacers != 0 && (entry.gpr[6] & 0xFF) != 0 && entry.gpr[8] != 0;
    const auto decide = [&] {
        const RollOdds odds(entry.gpr[3], human);
        ItemSlot_Decide(ctx);
        const uint32_t item = Chaos::ItemFor(ctx->gpr[3]);
        if (item != ctx->gpr[3] || Chaos::OnlyItem() >= 0) {
            ctx->gpr[3] = item;
        } else if (kRarerFieldItems && players > kItemStockPlayers && !human) {
            const double keep = std::sqrt(double(kItemStockPlayers) / double(players));
            for (int retry = 0; retry < 4 && IsFieldItemId(ctx->gpr[3]); ++retry) {
                if (double(NextFieldRoll()) / 4294967296.0 < keep) break;
                *ctx = entry;
                ItemSlot_Decide(ctx);
            }
        }
    };
    TraceOdds(ctx, position, entry.gpr[8] != 0 && (entry.gpr[6] & 0xFF) != 0, decide);
    decide();
    TracePull(ctx, position, entry.gpr[8] != 0 && (entry.gpr[6] & 0xFF) != 0);
}
extern "C" void ItemSlot_DecideItem_807bb42c(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): in the game's order
    static const bool logged = std::getenv("MKW100_TEST_ITEM_PULLS") != nullptr;  // tests: which place gets what
    const uint32_t place = ctx->gpr[5];
    ItemWaits::BeforeChoice(ctx->gpr[3]);
    ItemSlot_DecideForRace(ctx);
    if (logged) RT_LOGF("item-pulls", "race frame %u: place %u of %u: item %u (%d items over the limit)\n", Memory::Read32(Memory::Read32(0x809BD730) + 0x20), place, Knockout::StillIn(ItemPlayerCount()), ctx->gpr[3],
                        int32_t(Memory::Read32(Memory::Read32(0x809C3618) + 0x42C)));
}
REGISTER_NATIVE_WRAPPER_AS(0x807BB42C, ItemSlot_DecideItem_807bb42c, "ItemSlot_DecideItem_807bb42c");

// Item::SlotData::UpdateTimers(this), once a frame: the human racers' timers run along. At the race's start the game sets all four.
extern "C" void ItemSlot_UpdateTimers_807bb9ec(CpuContext* ctx) {
    const uint32_t slots = ctx->gpr[3];
    MKW_GUEST_NEXT(807BB9EC)(ctx);
    if (gHumanRacers == 0) return;
    bool start = true;
    for (const FieldItem& item : kFieldItemTimers) start = start && int32_t(Memory::Read32(slots + item.timer)) == item.start - 1;
    for (size_t i = 0; i < gHumanItemTimers.size(); ++i) {
        if (start) gHumanItemTimers[i] = std::max(HumanWait(i) - 1, 0);
        else if (gHumanItemTimers[i] > 0) --gHumanItemTimers[i];
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x807BB9EC, ItemSlot_UpdateTimers_807bb9ec, "ItemSlot_UpdateTimers_807bb9ec");

namespace {
bool UsedByHuman(const CpuContext* ctx) { return gHumanRacers != 0 && Memory::Read8(ctx->gpr[3] + kItemPlayerHuman) != 0; }
// The game takes a blooper or POW away without any effect while another one runs. Its shared timers all but rule that out; with
// timers of their own the human racers could lose theirs to a computer racer's, so theirs stays in the slot until the other ends.
bool AnotherRuns(uint32_t managerGlobal, uint32_t offset) {
    return int32_t(Memory::Read32(Memory::Read32(managerGlobal) + offset)) > 0;
}
} // namespace

// Item::Player::UseThunder / UseBlooper / UsePow(this): a human racer's use sets the human racers' timer, as the game sets everybody's.
extern "C" void ItemPlayer_UseThunder_807b7b7c(CpuContext* ctx) {
    if (UsedByHuman(ctx)) gHumanItemTimers[0] = HumanWait(0);
    MKW_GUEST_NEXT(807B7B7C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807B7B7C, ItemPlayer_UseThunder_807b7b7c, "ItemPlayer_UseThunder_807b7b7c");

extern "C" void ItemPlayer_UseBlooper_807a81b4(CpuContext* ctx) {
    if (UsedByHuman(ctx)) {
        if (AnotherRuns(0x809C3648, 8)) return;  // Item::GessoMgr
        gHumanItemTimers[2] = HumanWait(2);
    }
    MKW_GUEST_NEXT(807A81B4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807A81B4, ItemPlayer_UseBlooper_807a81b4, "ItemPlayer_UseBlooper_807a81b4");

extern "C" void ItemPlayer_UsePow_807b1b2c(CpuContext* ctx) {
    if (UsedByHuman(ctx)) {
        if (AnotherRuns(0x809C3660, 0)) return;  // Item::PowMgr
        gHumanItemTimers[3] = HumanWait(3);
    }
    MKW_GUEST_NEXT(807B1B2C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807B1B2C, ItemPlayer_UsePow_807b1b2c, "ItemPlayer_UsePow_807b1b2c");

// A field item that a racer picked up from the road works at once, without the functions above (landing_items.cpp): the same timer.
void ItemLimits_PickedUp(uint32_t itemPlayer, uint32_t object) {
    if (gHumanRacers == 0 || Memory::Read8(itemPlayer + kItemPlayerHuman) == 0) return;
    for (size_t i = 0; i < kFieldItemTimers.size(); ++i) {
        if (kFieldItemTimers[i].object == object) gHumanItemTimers[i] = HumanWait(i);
    }
}
