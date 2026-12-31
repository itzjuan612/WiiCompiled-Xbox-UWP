// mkw100: chaos options (chaos.h). The ideas are from the Mario Kart Wii modding community (docs/mkw100/race-studio.md names them);
// the code is our own.
//
//  - Speed: cc200.cpp's hooks with another factor. 50, 100 and 150cc are the game's own 0.8, 0.9 and 1.0, 200cc is Pulsar's 1.5,
//    and from there it grows with the square root: 9999cc is 10.6 times 150cc.
//  - Gravity: the game sets a kart's to -1.3 each frame, right before Kart::Status::UpdateFromInput, and gives the same to the
//    wheels; both are wrapped in cc200.cpp.
//  - Size: Kart::Movement::UpdateScale (0x8058160C) makes a kart's scale and the size it is hit with from +0x160 (1.0) and the
//    scale of its animation (lightning, mega). Here +0x160 has another value while it runs.
//  - Explosions of Bob-ombs and blue shells: the item object grows to its full size (and with it what it hits), its fireball is a model
//    with a scale of its own, and a third size tells the game which karts to look at. All three are changed.
//  - Blue shells: racers behind the leaders get one, and use it like any other.
//  - Mega swap: whose turn it is gets the Mega Mushroom's effect again whenever it is gone, its time (Kart::Movement +0x194) ends with
//    the turn, and the others have half the size, as after lightning but at full speed.
//  - Weight and the rest: the kart's stats after Kart::ComputeStats (cc200.cpp).

#include "hle/base_skins.h"
#include "hle/chaos.h"
#include "save_state.h"
#include "settings_menu.h"

#include "abi_bridge.h"
#include "boot_race.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/knockout.h"
#include "hle/landing_items.h"
#include "hle/netplay.h"
#include "hle/race_moments.h"
#include "hle/start_grid.h"
#include "hle/tv_camera.h"
#include "kart_workers.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"


#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <numeric>
#include <string>

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

const std::array<Chaos::Entry, Chaos::kOptions> Chaos::kEntries{{
    {"cc", 0, 9999, 0, "Engine class (cc)", "0: the game's own. 200 is 1.5 times 150cc, 1000 is 3.4 times, 9999 is 10.6 times. Karts can go through walls from about 400."},
    {"gravity", 5, 1000, 100, "Gravity %", "Low: long, high jumps."},
    {"size", 5, 1000, 100, "Size of the karts %", "50 is about as small as after lightning, at full speed: big fields jam much less."},
    {"my_size", 0, 1000, 0, "Size of your kart %", "0: like the others."},
    {"size_mix", 0, 1, 0, "Every kart another size", "From half to twice the size above."},
    {"size_wave", 0, 60, 0, "Karts grow and shrink, seconds", "0: they do not."},
    {"bullet_size", 0, 1000, 0, "Size of Bullet Bills %", "0: as big as the kart. What it hits goes by it too."},
    {"weight", 1, 1000, 100, "Weight %", "How hard karts push each other. Everybody gets it, so the light ones stay the light ones."},
    {"my_weight", 0, 1000, 0, "Weight of your kart %", "0: like the others. Low: everybody pushes you around."},
    {"handling", 10, 500, 100, "Handling %", ""},
    {"acceleration", 5, 1000, 100, "Acceleration %", ""},
    {"grip", 5, 200, 100, "Grip in turns %", "Low: like on ice."},
    {"off_road", 0, 1, 1, "Off-road slows karts down", ""},
    {"item", -2, 0x12, -1, "Items from item boxes", ""},
    {"bullets", 0, 5000, 0, "Bullet Bills at once", "Item boxes give Bullet Bills until so many racers are in one. 0: as in the game, none while anybody is in one."},
    {"everyone", 0, 3, 0, "Everybody starts with", ""},
    {"everyone_first", 0, 120, 0, "... the first time after, seconds", "0: at GO."},
    {"everyone_again", 0, 120, 0, "And again every, seconds", "0: only at the start."},
    {"everyone_who", 0, 3, 0, "... who gets it", "By the character: Toad and the babies are light, Mario and Peach are medium, Bowser and Wario are heavy."},
    {"random_hits", 0, 1, 0, "Every hit does something else", "A banana can squash you, a shell can send you flying."},
    {"go", 0, 1, 0, "You never stop accelerating", ""},
    {"items_every", 0, 600, 0, "An item for everybody, every, seconds", "As from an item box, for all with empty hands. 0: only from item boxes."},
    {"item_rain", 0, 60, 0, "Item rain, items a second", "They fall around you, or around the racer on camera."},
    {"all_land", -1, 1, -1, "Every item can lie on the road", "Racers who are hit drop lightning, POW, Blooper, mega, Bullet Bill and the like too, and whoever drives over one gets it. Item rain drops all of them. Not in modded games."},
    {"rain_cloud", 0, 1, 0, "Item rain with Thunder Clouds", "One comes down on a racer now and then. Only while every item can lie on the road."},
    {"rain_power", 0, 100, 20, "Stars, megas and Bullet Bills in item rain %", "How many of them fall. 100: a quarter of all items if every item can lie on the road. 20: a fifth of that, and more ordinary items instead. 0: none."},
    {"lightning", 0, 600, 0, "Lightning for everybody, every, seconds", "The racer in last place sends it, or the one before you if that is you. 0: only from item boxes."},
    {"lightning_length", 10, 2000, 100, "Lightning lasts %", "How long everybody stays small. From item boxes too; thunder clouds stay as they are."},
    {"explosions", 10, 2000, 100, "Size of explosions %", "Bob-ombs and blue shells: the fireball and what it hits."},
    {"blue_shells", 0, 300, 0, "Blue shells a minute", "Racers further back get them, on top of what the item boxes give."},
    {"bombs_every", 0, 600, 0, "Bob-ombs for other racers every, seconds", "For some of those with empty hands, others each time. 0: only from item boxes."},
    {"bombs_racers", 1, 100, 10, "... for how many of them %", ""},
    {"extra_boxes", 0, 20, 0, "Extra rows of item boxes a lap", "Five boxes across the road each."},
    {"box_rain", 0, 10, 0, "Item box rain, boxes a second", "They fall around you and stay on the road for 12 seconds."},
    {"knockout", 0, 600, 0, "Knockout every, seconds", "The racers at the back go out until one is left. Set enough laps: whoever finishes them ends the race. 0: no knockout."},
    {"knockout_racers", 0, 5000, 0, "Racers out at a time", "0: a tenth of the field, which makes ten rounds."},
    {"knockout_lap", 0, 1, 0, "Lap KO: knockout after every lap", "The last ones over the line go out until one is left. The race gets the laps that takes. Grand Prix and VS. Not in Retro Rewind, which has its own."},
    {"knockout_lap_racers", 0, 5000, 0, "Lap KO: racers out each lap", "0: fits the field, a tenth of it, or as many as it takes for the laps you set. With a number of your own the laps follow from it, 99 at most: a field too big for that loses a few more each lap."},
    {"knockout_me", 0, 1, 1, "You can be knocked out", "Off: you stay in until the last knockout, which ends the race."},
    {"knockout_fall", 0, 1, 0, "Whoever falls off is out", "The last one driving wins. With or without the knockout every so many seconds."},
    {"knockout_hit", 0, 3, 0, "Whoever is hit is out", "By an item, a star or a giant, or by something on the course. The last one driving wins. Lightning and POW hit nearly everybody at once, which can end the race with one item, so they only count if you say so."},
    {"knockout_no_blue", 0, 1, 0, "... but not by a blue shell", "Neither the leader nor those near the explosion go out by it; they still fly. Bob-ombs still count, and so does a fall if falls count."},
    {"knockout_still", 0, 120, 10, "... or who stands still, seconds", "Only counts while one of the two above is on: whoever stays in one place for so long is out too. Being pushed does not help you. Time after a hit or with Lakitu does not count. 0: standing still is fine."},
    {"knockout_players", 0, 1, 0, "Race ends when all players are out", "A few seconds after the last one of you was knocked out. The others get the places they have then. Off: it ends when the next racer has driven all laps."},
    {"mega_swap", 0, 120, 0, "You and the others take turns as giants, seconds", "First you get a Mega Mushroom and everybody else is small, then the other way round, until the end. 0: off."},
}};

bool FarPairs_SameInEveryView();  // far_pairs.cpp: --race-same-in-every-view

namespace {

constexpr uint32_t kChaosSettings = 0x20 + 0xB48;   // Racedata: the race's settings
constexpr uint32_t kChaosRaceinfo = 0x809BD730;     // Raceinfo*: frames +0x20, stage +0x28
constexpr uint32_t kChaosItemManager = 0x809C3618;  // Item::Manager*: Item::Player array +0x14
constexpr uint32_t kChaosNet = 0x809C20D8;
constexpr uint32_t kChaosKartManager = 0x809C18F8;    // Kart::Manager*: array of karts +0x20
constexpr uint32_t kChaosCameraManager = 0x809C19B8;  // RaceCameraMgr*: array of cameras +0x14, one for each local player
constexpr uint32_t kChaosItemPlayerSize = 0x248;
constexpr uint32_t kChaosCreateItem = 0x80799FBC;   // Item::Manager::CreateItemDirect(object, position, direction, racer)
constexpr uint32_t kChaosRacedata = 0x809BD728;
constexpr uint32_t kChaosThunder = 0x807B7C20;      // Item::ObjThunder::ApplyToPlayers(racer who used it)
constexpr uint32_t kChaosSetItem = 0x807BC940;      // Item::PlayerInventory::SetItem(inventory, item, 0)
constexpr uint32_t kChaosDecideItem = 0x80798C38;   // Item::Player::DecideItem(player, box set of a human, of a computer, 0): what a box calls
constexpr uint32_t kChaosLeaveCourse = 0x80573B00, kChaosCollision = 0x30;  // Kart::Collision::ActivateOOB(collision, 0, 0, 0, 0): back with Lakitu
constexpr uint32_t kChaosBlueShell = 7, kChaosBobomb = 6, kChaosNoItem = 0x14;  // by item, not by object
constexpr uint32_t kChaosStar = 0x80798684, kChaosMega = 0x807986B4, kChaosBullet = 0x807986E4;

constexpr std::array<const char*, 19> kChaosItems{{"Green Shell", "Red Shell", "Banana", "Fake Item Box", "Mushroom", "Triple Mushrooms",
    "Bob-omb", "Spiny Shell", "Lightning", "Star", "Golden Mushroom", "Mega Mushroom", "Blooper", "POW Block", "Thunder Cloud",
    "Bullet Bill", "Triple Green Shells", "Triple Red Shells", "Triple Bananas"}};

// By F10 and Config.toml; and --chaos for this run, which wins.
std::array<std::atomic<int>, Chaos::kOptions>& Settings() {
    static std::array<std::atomic<int>, Chaos::kOptions> values;
    static const bool loaded = [] {
        const RuntimeUserConfig& config = RuntimeConfigFile::Get();
        for (uint32_t i = 0; i < Chaos::kOptions; ++i) {
            const Chaos::Entry& e = Chaos::kEntries[i];
            const auto it = config.chaos.find(e.key);
            values[i] = it == config.chaos.end() ? e.normal : std::clamp(it->second, e.low, e.high);
        }
        return true;
    }();
    (void)loaded;
    return values;
}
std::array<int, Chaos::kOptions> g_chaosRun{};
std::array<bool, Chaos::kOptions> g_chaosRunSet{};

std::array<int, Chaos::kOptions> g_chaos{};  // of the race that runs
bool g_chaosOn = false;                      // one of them is not normal
bool g_chaosOffline = false;                 // this race may have them
uint32_t g_chaosFrame = 0, g_chaosEffect = 0, g_chaosStrike = 0, g_chaosFirst = 0, g_chaosCount = 0;
uint32_t g_chaosRandom = 0x2545F491, g_chaosBombs = 0;  // Bob-ombs handed out in this wave
double g_chaosRainDue = 0, g_chaosShellsDue = 0;
uint32_t g_chaosRainTurn = 0;  // split screen: the player the next item falls near
MKW_SAVE_STATE(g_chaos, g_chaosOn, g_chaosOffline, g_chaosFrame, g_chaosEffect, g_chaosStrike, g_chaosFirst, g_chaosCount, g_chaosRandom, g_chaosBombs,
               g_chaosRainDue, g_chaosShellsDue, g_chaosRainTurn);

uint32_t ChaosRandom() {
    g_chaosRandom ^= g_chaosRandom << 13;
    g_chaosRandom ^= g_chaosRandom >> 17;
    g_chaosRandom ^= g_chaosRandom << 5;
    return g_chaosRandom;
}
float ChaosBetween(float low, float high) { return low + (high - low) * float(ChaosRandom() >> 8) / float(1u << 24); }

bool ChaosIs(Chaos::Option option) { return g_chaosOn && g_chaos[option] != Chaos::kEntries[option].normal; }

int ChaosSetting(uint32_t option) { return g_chaosRunSet[option] ? g_chaosRun[option] : Settings()[option].load(); }

// Mega swap. The turn: 0 before the first one, odd for the player, even for the others.
uint32_t ChaosSwapFrames() { return uint32_t(g_chaos[Chaos::kMegaSwap]) * 60; }
uint32_t ChaosSwapTurn() {
    const uint32_t frames = ChaosSwapFrames();
    return frames == 0 || g_chaosFirst == 0 || g_chaosFrame < g_chaosFirst ? 0 : (g_chaosFrame - g_chaosFirst) / frames;
}
float ChaosSwapSize(uint32_t racer) {
    constexpr uint32_t kOver = 30;  // frames from one size to the other
    const uint32_t turn = ChaosSwapTurn();
    if (turn == 0) return 1.0f;
    const auto small = [&](uint32_t t) { return t != 0 && (t % 2 == 1) != (racer == 0); };
    const uint32_t since = (g_chaosFrame - g_chaosFirst) % ChaosSwapFrames();
    const float now = small(turn) ? 0.5f : 1.0f, before = small(turn - 1) ? 0.5f : 1.0f;
    return since >= kOver ? now : before + (now - before) * float(since) / float(kOver);
}

float ChaosSize(uint32_t racer) {
    float size = float(g_chaos[Chaos::kSize]) / 100.0f;
    if (racer == 0 && g_chaos[Chaos::kMySize] != 0) size = float(g_chaos[Chaos::kMySize]) / 100.0f;
    if (g_chaos[Chaos::kSizeMix] != 0) size *= std::exp2(float((racer * 2654435761u) >> 16) / 32768.0f - 1.0f);
    if (const int wave = g_chaos[Chaos::kSizeWave]; wave != 0) {
        const float turn = float(g_chaosFrame % uint32_t(wave * 60)) / float(wave * 60);
        size *= std::exp2(std::sin(turn * 6.2831853f));
    }
    if (g_chaos[Chaos::kMegaSwap] != 0) size *= ChaosSwapSize(racer);
    return size;
}

bool ChaosSized() { return g_chaosOn && (ChaosIs(Chaos::kSize) || ChaosIs(Chaos::kMySize) || ChaosIs(Chaos::kSizeMix) || ChaosIs(Chaos::kSizeWave) || ChaosIs(Chaos::kBulletSize) || ChaosIs(Chaos::kMegaSwap)); }
// The size of a kart now, by its pointers (Kart::Link +0x0): a Bullet Bill can have one of its own.
float ChaosBulletSize(uint32_t racer) { return ChaosIs(Chaos::kBulletSize) ? float(g_chaos[Chaos::kBulletSize]) / 100.0f : ChaosSize(racer); }
float ChaosSizeNow(uint32_t parts) {
    const uint32_t racer = WideBytes::Read(Memory::Read32(parts) + 0x10);
    return (Memory::Read32(Memory::Read32(parts + 4) + 0xC) & 0x08000000u) != 0 ? ChaosBulletSize(racer) : ChaosSize(racer);
}

void ChaosCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0, uint32_t r6 = 0, uint32_t r7 = 0) {
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6; ctx->gpr[7] = r7;
    InvokeIndirectCpu(function, ctx);
}

// Lightning, as from the item: everybody but the racer who sends it, with the flash and the sound. The game keeps stars and the
// like out of it, and those in front stay small for longer.
void ChaosStrike(CpuContext* ctx, uint32_t raceinfo) {
    const uint32_t racedata = Memory::Read32(kChaosRacedata), players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(racedata) || !Memory::IsObjectRam(players)) return;
    const uint32_t count = WideBytes::Read(racedata + 0x24);
    uint32_t sender = 0, last = 0;
    for (uint32_t i = 1; i < count; ++i) {
        const uint32_t player = Memory::Read32(players + 4 * i);
        const uint32_t place = Memory::IsObjectRam(player) ? WideBytes::Read(player + 0x20) : 0;
        if (place > last && !Knockout::Out(i)) { last = place; sender = i; }
    }
    if (sender == 0) return;
    RT_LOGF("chaos", "race frame %u: lightning from racer %u in place %u\n", g_chaosFrame, sender, last);
    const CpuContext saved = *ctx;
    ChaosCall(ctx, kChaosThunder, sender);
    *ctx = saved;
    RaceMoments::Lightning();
}

// A blue shell for a computer racer with empty hands who is not among the first quarter. False: found nobody this time.
bool ChaosBlueShell(CpuContext* ctx, uint32_t manager, uint32_t raceinfo) {
    const uint32_t racedata = Memory::Read32(kChaosRacedata), players = Memory::Read32(raceinfo + 0xC), items = Memory::Read32(manager + 0x14);
    if (!Memory::IsObjectRam(racedata) || !Memory::IsObjectRam(players) || !Memory::IsObjectRam(items)) return false;
    const uint32_t count = WideBytes::Read(racedata + 0x24);
    for (uint32_t tries = 0; count > 1 && tries < 24; ++tries) {
        const uint32_t racer = 1 + ChaosRandom() % (count - 1), player = Memory::Read32(players + 4 * racer), item = items + racer * kChaosItemPlayerSize;
        if (!Memory::IsObjectRam(player) || Knockout::Out(racer) || (Memory::Read32(player + 0x38) & 2) != 0) continue;  // out, or over the line
        if (WideBytes::Read(player + 0x20) <= std::max<uint32_t>(count / 4, 1)) continue;
        if (Memory::Read32(item + 0x58) != 0 || Memory::Read32(item + 0x8C) != kChaosNoItem) continue;  // the slot spins, or holds something
        const CpuContext saved = *ctx;
        ChaosCall(ctx, kChaosSetItem, item + 0x88, kChaosBlueShell);
        *ctx = saved;
        return true;
    }
    return false;
}

// One item over the kart of the player, or of the racer filmed, to fall down in front of it or beside it: from under the ceiling where
// there is one.
void ChaosRain(CpuContext* ctx, uint32_t manager, uint32_t player) {
    struct Drop { uint32_t object, share; };  // Item::ItemObjId, share of 100, with all_land of 1000
    constexpr std::array<Drop, 11> kDrops{{{3, 20}, {2, 17}, {0, 12}, {8, 10}, {4, 10}, {1, 9}, {7, 9}, {9, 5}, {12, 4}, {13, 2}, {5, 2}}};
    // Of these, blue shells, megas, Golden Mushrooms and Bullet Bills are gone once they touch the road, and only a blue shell does anything to
    // a kart before that. With all_land they stay (landing_items.cpp), and the missing kinds come too: lightning, Blooper, POW, and with
    // rain_cloud, the Thunder Cloud, the last one here. Lightning hits the whole field, so it is rare: at 10 a second about one in 20 seconds.
    constexpr std::array<Drop, 15> kAllDrops{{{3, 168}, {2, 137}, {0, 90}, {8, 100}, {4, 100}, {1, 70}, {7, 70}, {9, 50}, {12, 50}, {13, 50}, {5, 30}, {6, 5}, {10, 30}, {11, 20}, {14, 30}}};
    static_assert(kAllDrops.back().object == 14);
    const bool all = LandingItems::On();
    uint32_t pick = ChaosRandom() % (!all ? 100 : g_chaos[Chaos::kRainCloud] == 0 ? 1000 - kAllDrops.back().share : 1000), object = 3;
    const auto choose = [&](const auto& drops) {
        for (const Drop& drop : drops) {
            if (pick < drop.share) { object = drop.object; return; }
            pick -= drop.share;
        }
    };
    if (all) choose(kAllDrops);
    else choose(kDrops);
    // rain_power: only so many percent of the stars, megas and Bullet Bills. For each of the others an ordinary item falls: mushroom,
    // banana, shell, fake box or Bob-omb, as often as they are to each other anyway. At 100 nothing is drawn, so such a race is as before.
    if ((object == 4 || object == 8 || object == 13) && g_chaos[Chaos::kRainPower] < 100 && ChaosRandom() % 100 >= uint32_t(g_chaos[Chaos::kRainPower])) {
        const auto ordinary = [&](const auto& drops) {
            const auto counts = [](const Drop& drop) { return drop.object <= 3 || drop.object == 7 || drop.object == 9; };
            uint32_t sum = 0;
            for (const Drop& drop : drops) sum += counts(drop) ? drop.share : 0;
            pick = ChaosRandom() % sum;
            for (const Drop& drop : drops) {
                if (!counts(drop)) continue;
                if (pick < drop.share) { object = drop.object; return; }
                pick -= drop.share;
            }
        };
        if (all) ordinary(kAllDrops);
        else ordinary(kDrops);
    }
    static std::array<uint32_t, 16> dropped{};  // only for the log
    ++dropped[object];
    if (const uint32_t sum = std::accumulate(dropped.begin(), dropped.end(), 0u); sum % 500 == 0) {
        std::string counts;
        for (const uint32_t n : dropped) counts += ' ' + std::to_string(n);
        RT_LOGF("chaos", "item rain: %u items so far, by kind (0 to 15):%s\n", sum, counts.c_str());
    }
    if (object == 13 && BaseSkins::HasOwnSkin()) object = 3;  // no Bullet Bill
    if (const int shown = TvCamera::Shown(); shown > 0 && !FarPairs_SameInEveryView()) player = Memory::Read32(manager + 0x14) + uint32_t(shown) * kChaosItemPlayerSize;
    if (const uint32_t locals = std::min<uint32_t>(LocalVs::LocalPlayers(), 4); locals > 1 && !Netplay::Active()) {  // in turns, near those still in
        for (uint32_t tries = 0; tries < locals; ++tries) {
            const uint32_t racer = g_chaosRainTurn++ % locals;
            if (Knockout::Out(racer) && tries + 1 < locals) continue;
            player = Memory::Read32(manager + 0x14) + racer * kChaosItemPlayerSize;
            break;
        }
    }
    const uint32_t pointers = Memory::Read32(player);
    const uint32_t body = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 8) : 0;
    const uint32_t holder = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Memory::IsObjectRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!Memory::IsObjectRam(physics)) return;
    const float fx = Memory::ReadFloat32(holder + 0x9C + 0x08), fz = Memory::ReadFloat32(holder + 0x9C + 0x28);  // forward
    const float ahead = ChaosBetween(1000, 9000), aside = ChaosBetween(-3500, 3500);
    const float x = Memory::ReadFloat32(physics + 0x68) + fx * ahead + fz * aside, z = Memory::ReadFloat32(physics + 0x70) + fz * ahead - fx * aside;
    if (object == 14) {  // no item that can lie anywhere: it comes down on whoever is there
        LandingItems::CloudFrom(ctx, manager, g_chaosCount, x, z);
        return;
    }
    const float y = Memory::ReadFloat32(physics + 0x6C);
    float height = 250.0f;
    while (height < 1800.0f && !StartGrid::Meets(ctx, x, y + height + 150.0f, z, 60.0f)) height += 100.0f;
    const CpuContext saved = *ctx;
    ctx->gpr[1] -= 0x40;
    const uint32_t position = ctx->gpr[1] + 0x10, direction = ctx->gpr[1] + 0x20;
    Memory::WriteFloat32(position, x);
    Memory::WriteFloat32(position + 4, y + std::min(height, 1800.0f));
    Memory::WriteFloat32(position + 8, z);
    Memory::WriteFloat32(direction, fx);
    Memory::WriteFloat32(direction + 4, 0.0f);
    Memory::WriteFloat32(direction + 8, fz);
    ChaosCall(ctx, kChaosCreateItem, manager, object, position, direction, 0);
    *ctx = saved;
}

// A Bullet Bill against a wall ends after a few seconds and the kart gets free. With one after the other for everybody it never ends (30.12.2026,
// GCN DK Mountain at 1000cc: a racer stood for 80 seconds). So whoever moved no further than this in that time goes back with Lakitu.
constexpr float kChaosJammed = 2500.0f;
constexpr uint32_t kChaosJammedFrames = 240, kChaosJammedEvery = 10;
struct ChaosSpot { float x, y, z; uint32_t since; };
std::array<ChaosSpot, PlayerSlots::kMaxPlayers> g_chaosSpot{};
uint32_t g_chaosBacks = 0;
MKW_SAVE_STATE(g_chaosSpot, g_chaosBacks);

void ChaosJammedBullet(CpuContext* ctx, uint32_t player, uint32_t racer, uint32_t raceinfo) {
    if (racer >= g_chaosSpot.size() || g_chaosFrame % kChaosJammedEvery != racer % kChaosJammedEvery) return;
    const uint32_t pointers = Memory::Read32(player), players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(pointers) || !Memory::IsObjectRam(players)) return;
    const uint32_t state = Memory::Read32(pointers + 4), collision = Memory::Read32(pointers + kChaosCollision), info = Memory::Read32(players + 4 * racer);
    const uint32_t body = Memory::Read32(pointers + 8), holder = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Memory::IsObjectRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!Memory::IsObjectRam(state) || !Memory::IsObjectRam(collision) || !Memory::IsObjectRam(info) || !Memory::IsObjectRam(physics)) return;
    ChaosSpot& spot = g_chaosSpot[racer];
    const ChaosSpot now{Memory::ReadFloat32(physics + 0x68), Memory::ReadFloat32(physics + 0x6C), Memory::ReadFloat32(physics + 0x70), g_chaosFrame};
    const float x = now.x - spot.x, y = now.y - spot.y, z = now.z - spot.z;
    if (spot.since == 0 || spot.since > g_chaosFrame || x * x + y * y + z * z > kChaosJammed * kChaosJammed || (Memory::Read32(state + 4) & 0x10u) != 0 || (Memory::Read32(info + 0x38) & 2) != 0) {
        spot = now;  // it moves, or Lakitu has it, or it is over the line
        return;
    }
    if (g_chaosFrame - spot.since < kChaosJammedFrames) return;
    spot = {};
    if (++g_chaosBacks <= 10 || g_chaosBacks % 500 == 0) RT_LOGF("chaos", "race frame %u: racer %u is jammed as a Bullet Bill and goes back (%u so far)\n", g_chaosFrame, racer, g_chaosBacks);
    const CpuContext saved = *ctx;
    ChaosCall(ctx, kChaosLeaveCourse, collision, 0, 0, 0, 0);
    *ctx = saved;
}

// Not in a Bullet Bill or while Lakitu has the kart, and not past the finish line: they get it as soon as that is over, until the turn ends.
void ChaosMegaTurn(CpuContext* ctx, uint32_t player, uint32_t racer, uint32_t raceinfo) {
    const uint32_t turn = ChaosSwapTurn();
    if (turn == 0 || (turn % 2 == 1) != (racer == 0) || Knockout::Out(racer)) return;
    const uint32_t pointers = Memory::Read32(player), players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(pointers) || !Memory::IsObjectRam(players)) return;
    const uint32_t state = Memory::Read32(pointers + 4), movement = Memory::Read32(pointers + 0x28), info = Memory::Read32(players + 4 * racer);
    if (!Memory::IsObjectRam(state) || !Memory::IsObjectRam(movement) || !Memory::IsObjectRam(info)) return;
    const uint32_t frames = ChaosSwapFrames(), left = frames - (g_chaosFrame - g_chaosFirst) % frames;
    if ((Memory::Read32(state + 0xC) & 0x8000u) == 0) {
        if (left < 90 || (Memory::Read32(info + 0x38) & 2) != 0 || (Memory::Read32(state + 0xC) & 0x08000000u) != 0 || (Memory::Read32(state + 4) & 0x10u) != 0 || (Memory::Read32(state + 8) & 0x1Fu) != 0) return;
        const CpuContext saved = *ctx;
        ChaosCall(ctx, kChaosMega, player);
        *ctx = saved;
        if ((Memory::Read32(state + 0xC) & 0x8000u) == 0) return;
        if (racer <= 1) RT_LOGF("chaos", "race frame %u: racer %u is a giant for %u frames\n", g_chaosFrame, racer, left);
    }
    Memory::Write16(movement + 0x194, uint16_t(left));
}

// Whether `everyone` is for this racer: by its character's weight class.
bool ChaosGets(uint32_t racer) {
    constexpr std::array<uint8_t, 24> kClass{{1, 0, 2, 2, 0, 0, 0, 1, 0, 2, 1, 2, 0, 0, 0, 1, 1, 1, 1, 2, 1, 2, 2, 2}};  // 0 light, 1 medium, 2 heavy
    const int who = g_chaos[Chaos::kEveryoneWho];
    const uint32_t racedata = Memory::Read32(kChaosRacedata);
    if (who == 0 || !Memory::IsObjectRam(racedata)) return who == 0;
    const uint32_t character = Memory::Read32(racedata + MKW100_PlayerSlotOffset(racer) + 0x34);
    return character < kClass.size() && kClass[character] == who - 1;
}

} // namespace

void Chaos::OnInitRace(uint32_t racedata) {
    Knockout::NewRace();
    g_chaosOn = g_chaosOffline = false;
    g_chaosFrame = g_chaosEffect = g_chaosStrike = g_chaosFirst = g_chaosCount = 0;
    g_chaosRainDue = g_chaosShellsDue = 0;
    g_chaosRainTurn = 0;
    g_chaosSpot.fill({});
    g_chaosBacks = 0;
    g_chaosRandom = 0x2545F491 ^ BootRace::RaceNumberMix();
    if (g_chaosRandom == 0) g_chaosRandom = 1;  // it would stay 0
    g_chaosBombs = 0;
    if (racedata == 0 || Netplay::Active()) return;
    const uint32_t net = Memory::Read32(kChaosNet);
    if (net != 0 && Memory::Read32(net + 0xE8) != 0) return;
    const uint32_t mode = Memory::Read32(racedata + kChaosSettings + 0x8);
    if (mode > 1 && mode != 3) return;  // Grand Prix, VS and battle; not time trials
    g_chaosOffline = true;
    std::string text;
    for (uint32_t i = 0; i < kOptions; ++i) {
        g_chaos[i] = std::clamp(ChaosSetting(i), kEntries[i].low, kEntries[i].high);
        if (g_chaos[i] == kEntries[i].normal) continue;
        g_chaosOn = true;
        text += std::string(text.empty() ? "" : ", ") + kEntries[i].key + " " + std::to_string(g_chaos[i]);
    }
    if (g_chaosOn) RT_LOGF("chaos", "this race: %s\n", text.c_str());
    Knockout::PlanLaps(racedata);
}

bool Chaos::OfflineRace() { return g_chaosOffline; }

int Chaos::Value(Option option) { return g_chaosOn ? g_chaos[option] : kEntries[option].normal; }

int Chaos::Cc() { return ChaosIs(kCc) ? g_chaos[kCc] : 0; }

float Chaos::SpeedFactor(int cc) {
    if (cc >= 200) return 1.5f * std::sqrt(float(cc) / 200.0f);
    if (cc >= 150) return 1.0f + 0.5f * float(cc - 150) / 50.0f;
    return std::max(0.7f + 0.1f * float(cc) / 50.0f, 0.05f);  // 50: 0.8, 100: 0.9
}

float Chaos::FieldSize() { return g_chaosOn ? float(g_chaos[kSize]) / 100.0f * (g_chaos[kSizeMix] != 0 ? 2.0f : 1.0f) : 1.0f; }

float Chaos::RacerSize(uint32_t racer) { return g_chaosOn ? ChaosSize(racer) : 1.0f; }
float Chaos::OwnSize() { return g_chaosOn ? ChaosSize(0) : 1.0f; }  // the size wave is at its middle until GO

float Chaos::Gravity() { return ChaosIs(kGravity) ? float(g_chaos[kGravity]) / 100.0f : 1.0f; }

void Chaos::Stats(uint32_t stats, uint32_t racer) {
    if (!g_chaosOn) return;
    const auto scale = [&](uint32_t offset, Option option) {
        if (ChaosIs(option)) Memory::WriteFloat32(stats + offset, Memory::ReadFloat32(stats + offset) * float(g_chaos[option]) / 100.0f);
    };
    if (racer != 0 || !ChaosIs(kMyWeight)) scale(0x10, kWeight);
    else Memory::WriteFloat32(stats + 0x10, Memory::ReadFloat32(stats + 0x10) * float(g_chaos[kMyWeight]) / 100.0f);
    scale(0x1C, kHandling);
    for (uint32_t i = 0; i < 4; ++i) scale(0x24 + 4 * i, kAcceleration);
    for (uint32_t i = 0; i < 32; ++i) {  // by the kind of road: speed at +0x70, turning at +0xF0
        scale(0xF0 + 4 * i, kGrip);
        const uint32_t speed = stats + 0x70 + 4 * i;
        if (ChaosIs(kOffRoad) && Memory::ReadFloat32(speed) < 1.0f) Memory::WriteFloat32(speed, 1.0f);
    }
}

uint32_t Chaos::ItemFor(uint32_t item) {
    if (!ChaosIs(kItem)) return item;
    const int choice = g_chaos[kItem];
    return choice == -2 ? ChaosRandom() % uint32_t(kChaosItems.size()) : choice < int(kChaosItems.size()) ? uint32_t(choice) : item;
}

// The game keeps it in 16 bits with a sign (Kart::Movement +0x18C) and takes the longer one if a kart is small already.
uint32_t Chaos::LightningFrames(uint32_t usual) {
    return ChaosIs(kLightningLength) ? std::clamp<uint32_t>(usual * uint32_t(g_chaos[kLightningLength]) / 100, 1, 0x7FFF) : usual;
}

uint32_t Chaos::BulletsAtOnce() { return ChaosIs(kBullets) ? uint32_t(g_chaos[kBullets]) : 0; }

int Chaos::OnlyItem() {
    return ChaosIs(kItem) && g_chaos[kItem] >= 0 && g_chaos[kItem] < int(kChaosItems.size()) ? g_chaos[kItem] : -1;
}

// Each is on its way for up to about 20 seconds. With more than there is room for, the oldest one goes.
uint32_t Chaos::BlueShellsAtOnce() { return ChaosIs(kBlueShells) ? 4 + uint32_t(g_chaos[kBlueShells]) / 3 : 0; }

uint32_t Chaos::BombsAtOnce(uint32_t racers) { return ChaosIs(kBombsEvery) ? std::min<uint32_t>((racers * uint32_t(g_chaos[kBombsRacers]) + 99) / 100, 255) : 0; }

bool Chaos::AlwaysAccelerate() { return ChaosIs(kGo); }

void Chaos::RacerFrame(CpuContext* ctx, uint32_t player) {
    if (!g_chaosOn && !LandingItems::On()) return;  // that one is on by default in a big race
    const uint32_t raceinfo = Memory::Read32(kChaosRaceinfo);
    const uint32_t manager = Memory::Read32(kChaosItemManager);
    if (!Memory::IsObjectRam(raceinfo) || !Memory::IsObjectRam(manager)) return;
    if (Memory::Read32(raceinfo + 0x28) != 2) return;
    const uint32_t racer = (player - Memory::Read32(manager + 0x14)) / kChaosItemPlayerSize;
    if (racer != 0 && !g_chaosOn) return;
    const uint32_t frame = Memory::Read32(raceinfo + 0x20);
    if (racer == 0 && frame != g_chaosFrame) {
        const bool first = g_chaosFrame == 0;
        g_chaosFrame = frame;
        const uint32_t again = uint32_t(g_chaos[kEveryoneAgain]) * 60;
        if (first) {
            g_chaosStrike = g_chaosFirst = frame;
            g_chaosEffect = frame + uint32_t(g_chaos[kEveryoneFirst]) * 60;
            const uint32_t racedata = Memory::Read32(kChaosRacedata);
            g_chaosCount = Memory::IsObjectRam(racedata) ? WideBytes::Read(racedata + 0x24) : 0;
        }
        else if (again != 0 && frame >= g_chaosEffect + again) g_chaosEffect = frame;
        LandingItems::Frame(ctx, manager);
        if (ChaosIs(kLightning) && frame >= g_chaosStrike + uint32_t(g_chaos[kLightning]) * 60) {
            g_chaosStrike = frame;
            ChaosStrike(ctx, raceinfo);
        }
        if (g_chaosBombs != 0 && (frame - g_chaosFirst) % (uint32_t(g_chaos[kBombsEvery]) * 60) == 0) {  // those of the wave before
            RT_LOGF("chaos", "race frame %u: %u Bob-ombs handed out\n", frame, g_chaosBombs);
            g_chaosBombs = 0;
        }
        if (ChaosIs(kBlueShells)) {
            g_chaosShellsDue += double(g_chaos[kBlueShells]) / 3600.0;
            while (g_chaosShellsDue >= 1) {
                g_chaosShellsDue -= 1;
                if (!ChaosBlueShell(ctx, manager, raceinfo)) break;
            }
        }
        if (ChaosIs(kRain)) {
            g_chaosRainDue += double(g_chaos[kRain]) / 60.0;
            for (; g_chaosRainDue >= 1; g_chaosRainDue -= 1) ChaosRain(ctx, manager, player);
        }
    }
    // The box's own function: the roulette with the odds of the place, and nothing for those who hold an item, spin for one or are over
    // the line. Each roulette looks at every kart, so a big field gets them within a second and not all in one frame.
    if (ChaosIs(kItemsEvery)) {
        const uint32_t period = uint32_t(g_chaos[kItemsEvery]) * 60, turn = racer % std::clamp<uint32_t>(g_chaosCount / 64, 1, 60);
        const uint32_t since = g_chaosFrame - g_chaosFirst;
        if (since >= period + turn && (since - turn) % period == 0 && !Knockout::Out(racer)) {
            if (racer == 0) RT_LOGF("chaos", "race frame %u: an item for everybody\n", g_chaosFrame);
            const CpuContext saved = *ctx;
            ChaosCall(ctx, kChaosDecideItem, player);
            *ctx = saved;
        }
    }
    // Bob-ombs straight into the hands of some of the others, over one second. Nothing for those who hold an item or spin for one.
    if (ChaosIs(kBombsEvery) && racer != 0) {
        const uint32_t period = uint32_t(g_chaos[kBombsEvery]) * 60, turn = racer % 60, since = g_chaosFrame - g_chaosFirst;
        if (since >= period + turn && (since - turn) % period == 0) {
            uint32_t pick = (racer + 1) * 2654435761u ^ ((since - turn) / period) * 0x9E3779B1u;
            pick = (pick ^ (pick >> 15)) * 0x85EBCA6Bu;
            const uint32_t players = Memory::Read32(raceinfo + 0xC), state = Memory::IsObjectRam(players) ? Memory::Read32(players + 4 * racer) : 0;
            if ((pick >> 16) % 100 < uint32_t(g_chaos[kBombsRacers]) && Memory::IsObjectRam(state) && (Memory::Read32(state + 0x38) & 2) == 0 && !Knockout::Out(racer) &&
                Memory::Read32(player + 0x58) == 0 && Memory::Read32(player + 0x8C) == kChaosNoItem) {
                const CpuContext saved = *ctx;
                ChaosCall(ctx, kChaosSetItem, player + 0x88, kChaosBobomb);
                *ctx = saved;
                ++g_chaosBombs;
            }
        }
    }
    if (ChaosIs(kMegaSwap)) ChaosMegaTurn(ctx, player, racer, raceinfo);
    if (g_chaos[kEveryone] == 3 && g_chaos[kEveryoneAgain] != 0 && !Knockout::Out(racer) && ChaosGets(racer)) ChaosJammedBullet(ctx, player, racer, raceinfo);
    if (!ChaosIs(kEveryone) || g_chaosEffect != g_chaosFrame || Knockout::Out(racer) || !ChaosGets(racer)) return;
    const CpuContext saved = *ctx;
    ChaosCall(ctx, g_chaos[kEveryone] == 1 ? kChaosStar : g_chaos[kEveryone] == 2 ? kChaosMega : kChaosBullet, player);
    *ctx = saved;
}

// Kart::Movement::UpdateScale(this)
extern "C" void Chaos_UpdateScale_8058160c(CpuContext* ctx) {
    const uint32_t movement = ctx->gpr[3];
    if (!ChaosSized()) {
        MKW_GUEST_NEXT(8058160C)(ctx);
        return;
    }
    const float own = Memory::ReadFloat32(movement + 0x160);
    Memory::WriteFloat32(movement + 0x160, own * ChaosSizeNow(Memory::Read32(movement)));
    MKW_GUEST_NEXT(8058160C)(ctx);
    Memory::WriteFloat32(movement + 0x160, own);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058160C, Chaos_UpdateScale_8058160c, "Chaos_UpdateScale_8058160c");

// Kart::Killer::Init(this), each frame: puts the Bullet Bill (+0x34) and its shadow (+0x38) where the kart is, a little above its
// middle. The game shows them in the usual size whatever the kart has. A ModelDirector has the matrix of its two models at
// ScnObj +0xC and their size at +0xDC.
extern "C" void Chaos_BulletModel_8059be8c(CpuContext* ctx) {
    const uint32_t killer = ctx->gpr[3];
    MKW_GUEST_NEXT(8059BE8C)(ctx);
    if (!ChaosSized()) return;
    const uint32_t shown = Memory::Read32(Memory::Read32(killer + 0x34) + 4);
    if ((shown & 0x00200000u) == 0 || (shown & 0x04000000u) == 0) return;  // as the game: not on screen, the matrix is an old one
    const uint32_t parts = Memory::Read32(killer), body = Memory::Read32(parts + 8);
    const uint32_t middle = Memory::Read32(Memory::Read32(body + 0x90) + 4) + 0x68;
    const float size = ChaosBulletSize(WideBytes::Read(Memory::Read32(parts) + 0x10));
    for (const uint32_t director : {Memory::Read32(killer + 0x34), Memory::Read32(killer + 0x38)}) {
        for (const uint32_t holder : {0x14u, 0x18u}) {
            const uint32_t object = Memory::Read32(Memory::Read32(director + holder));
            if (object == 0) continue;
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t at = object + 0xC + 16 * i + 12;
                const float kart = Memory::ReadFloat32(middle + 4 * i);
                Memory::WriteFloat32(at, kart + (Memory::ReadFloat32(at) - kart) * size);
                Memory::WriteFloat32(object + 0xDC + 4 * i, size);
            }
        }
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8059BE8C, Chaos_BulletModel_8059be8c, "Chaos_BulletModel_8059be8c");

// A kart that Lakitu puts back: Kart::Movement::Reset sets its size (+0x164) to the usual one, and Movement::Update leaves out
// UpdateScale for as long as he holds it (status +0xC, bit 0x2000). knockout.cpp calls this after each kart's update.
void ChaosHeldSize(uint32_t kart) {
    if (!g_chaosOn || !(ChaosIs(Chaos::kSize) || ChaosIs(Chaos::kMySize) || ChaosIs(Chaos::kSizeMix) || ChaosIs(Chaos::kSizeWave))) return;
    const uint32_t parts = Memory::Read32(kart), movement = Memory::Read32(parts + 0x28);
    if ((Memory::Read32(Memory::Read32(parts + 4) + 0xC) & 0x2000) == 0) return;
    const float size = ChaosSize(WideBytes::Read(Memory::Read32(parts) + 0x10));
    for (uint32_t i = 0; i < 3; ++i) Memory::WriteFloat32(movement + 0x164 + 4 * i, size);
}

// EGG::LookAtCamera::DoUpdateMatrix(this): the view from position (+0x64) and target (+0x70). The race camera of the player keeps
// the distance of a kart of the usual size, which a giant fills the screen with. Position and target move away from the kart in
// proportion, or closer to a small one (by the square root: it should look small). Put back afterwards, as the camera works from
// them in the next frame.
extern "C" void Chaos_CameraMatrix_80214770(CpuContext* ctx) {
    const uint32_t camera = ctx->gpr[3];
    if (TvCamera::Place(ctx, camera)) {  // behind another kart: tv_camera.cpp knows the size of that one
        MKW_GUEST_NEXT(80214770)(ctx);
        return;
    }
    const bool sized = ChaosSized();
    const uint32_t manager = sized ? Memory::Read32(kChaosCameraManager) : 0;
    const uint32_t raceinfo = manager != 0 ? Memory::Read32(kChaosRaceinfo) : 0;
    const uint32_t cameras = manager != 0 && raceinfo != 0 ? Memory::Read32(manager + 0x14) : 0;
    const uint32_t stage = cameras != 0 ? Memory::Read32(raceinfo + 0x28) : 0;
    const uint32_t karts = Memory::Read32(kChaosKartManager);
    if (cameras == 0 || Memory::Read32(cameras) != camera || !Memory::IsObjectRam(karts)) {
        MKW_GUEST_NEXT(80214770)(ctx);
        return;
    }
    const uint32_t kart = Memory::Read32(Memory::Read32(karts + 0x20));
    const uint32_t body = Memory::Read32(Memory::Read32(kart) + 8);
    const uint32_t physics = Memory::Read32(Memory::Read32(body + 0x90) + 4) + 0x68;
    static float size = 1.0f;  // to a Bullet Bill of another size and back over some frames, not at once
    MKW_SAVE_STATE_OWN(size);
    const float now = ChaosSizeNow(Memory::Read32(kart));
    size = stage < 2 || now == ChaosSize(0) && std::abs(size - now) < 0.02f * now ? now : size + (now - size) * 0.15f;
    const float factor = size > 1.0f ? size : std::sqrt(size);
    std::array<float, 6> usual{};
    float away = 0;
    for (uint32_t i = 0; i < 6; ++i) usual[i] = Memory::ReadFloat32(camera + 0x64 + 4 * i);
    for (uint32_t i = 0; i < 3; ++i) away += (usual[i] - Memory::ReadFloat32(physics + 4 * i)) * (usual[i] - Memory::ReadFloat32(physics + 4 * i));
    if (away < 3000.0f * 3000.0f) {  // behind the kart, not on a flight over the course
        for (uint32_t i = 0; i < 6; ++i) {
            const float at = Memory::ReadFloat32(physics + 4 * (i % 3));
            Memory::WriteFloat32(camera + 0x64 + 4 * i, at + (usual[i] - at) * factor);
        }
    }
    MKW_GUEST_NEXT(80214770)(ctx);
    for (uint32_t i = 0; i < 6; ++i) Memory::WriteFloat32(camera + 0x64 + 4 * i, usual[i]);
}
REGISTER_NATIVE_WRAPPER_AS(0x80214770, Chaos_CameraMatrix_80214770, "Chaos_CameraMatrix_80214770");

// Explosions. Item::ObjBomb (object 9) explodes in its state 2, Item::ObjKouraTogezo (5, the blue shell) in its state 6. Each frame of it
// calls 0x8079ED1C(object, full size f1, a frame's growth f2), and the radius the object hits with follows from its size (0x8079ED4C).
extern "C" void Chaos_ItemGrow_8079ed1c(CpuContext* ctx) {
    if (ChaosIs(Chaos::kExplosions)) {
        const uint32_t object = ctx->gpr[3], kind = Memory::Read32(object + 0x4);
        if ((kind == 9 && Memory::Read16(object + 0x1A8) == 2) || (kind == 5 && Memory::Read16(object + 0x2C0) == 6)) {
            const double factor = double(g_chaos[Chaos::kExplosions]) / 100.0;
            ctx->fpr[1].d *= factor;
            ctx->fpr[2].d *= factor;
        }
    }
    MKW_GUEST_NEXT(8079ED1C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8079ED1C, Chaos_ItemGrow_8079ed1c, "Chaos_ItemGrow_8079ed1c");

namespace {
// The start of that state has set the size of the fireball's model (EGG vector of three times `usual`) and how far to look for karts
// (Entity::Resize: +4 the radius, +8 with a margin).
void ChaosExplosion(CpuContext* ctx, uint32_t object, uint32_t fireball, uint32_t usual) {
    if (!ChaosIs(Chaos::kExplosions) || !Memory::IsObjectRam(object)) return;
    const float factor = float(g_chaos[Chaos::kExplosions]) / 100.0f;
    if (const uint32_t entity = Memory::Read32(object + 0xB0); Memory::IsObjectRam(entity)) {
        const float radius = Memory::ReadFloat32(entity + 0x4), margin = Memory::ReadFloat32(entity + 0x8) - radius;
        Memory::WriteFloat32(entity + 0x4, radius * factor);
        Memory::WriteFloat32(entity + 0x8, radius * factor + margin);
    }
    const uint32_t model = Memory::Read32(object + fireball);
    if (!Memory::IsObjectRam(model)) return;
    const CpuContext saved = *ctx;
    ctx->gpr[1] -= 0x30;
    const uint32_t scale = ctx->gpr[1] + 0x10;
    for (uint32_t i = 0; i < 3; ++i) Memory::WriteFloat32(scale + 4 * i, Memory::ReadFloat32(usual) * factor);
    ChaosCall(ctx, Memory::Read32(Memory::Read32(model) + 0x14), model, scale);  // ModelDirector::SetScale
    *ctx = saved;
}
} // namespace

extern "C" void Chaos_BombExplodes_807a45e0(CpuContext* ctx) {
    const uint32_t object = ctx->gpr[3];
    MKW_GUEST_NEXT(807A45E0)(ctx);
    ChaosExplosion(ctx, object, 0x1D4, 0x808A5500);
}
REGISTER_NATIVE_WRAPPER_AS(0x807A45E0, Chaos_BombExplodes_807a45e0, "Chaos_BombExplodes_807a45e0");

extern "C" void Chaos_BlueShellExplodes_807ae180(CpuContext* ctx) {
    const uint32_t object = ctx->gpr[3];
    MKW_GUEST_NEXT(807AE180)(ctx);
    ChaosExplosion(ctx, object, 0x330, 0x808A5C90);
}
REGISTER_NATIVE_WRAPPER_AS(0x807AE180, Chaos_BlueShellExplodes_807ae180, "Chaos_BlueShellExplodes_807ae180");

// Kart::Movement::ApplyShockEffect(this, frames, a cloud's, a cloud's): both 0 for lightning. Past 12 racers LocalVs_Lightning_80580438 calls the
// game's function itself, with the frames of LightningFrames.
extern "C" void Chaos_Shock_80580778(CpuContext* ctx) {
    if (ChaosIs(Chaos::kLightningLength) && ctx->gpr[5] == 0 && ctx->gpr[6] == 0) {
        const uint32_t usual = ctx->gpr[4];
        ctx->gpr[4] = Chaos::LightningFrames(usual);
        RT_LOGF("chaos", "race frame %u: small for %u frames instead of %u\n", g_chaosFrame, ctx->gpr[4], usual);
    }
    MKW_GUEST_NEXT(80580778)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80580778, Chaos_Shock_80580778, "Chaos_Shock_80580778");

// Kart::Damage::SetDamage(this, kind, ...)
extern "C" void Chaos_SetDamage_805675dc(CpuContext* ctx) {
    if (ChaosIs(Chaos::kRandomHits)) {
        KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): in the game's order
        ctx->gpr[4] = ChaosRandom() % 18;
    }
    if (ChaosIs(Chaos::kKnockoutHit)) {
        const uint32_t damage = ctx->gpr[3], kind = ctx->gpr[4], was = Memory::Read32(damage + 0x1C);  // the hit it has, -1: none
        const bool spared = Knockout::ByBlueShell(ctx->gpr[5] != 0);
        MKW_GUEST_NEXT(805675DC)(ctx);
        if (was != kind && Memory::Read32(damage + 0x1C) == kind) {  // it was not refused
            const uint32_t pointers = Memory::Read32(damage), settings = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers) : 0;
            if (!spared && Memory::IsObjectRam(settings)) Knockout::Hit(WideBytes::Read(settings + 0x10), kind);
        }
        return;
    }
    MKW_GUEST_NEXT(805675DC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805675DC, Chaos_SetDamage_805675dc, "Chaos_SetDamage_805675dc");

bool Chaos::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--chaos=";
    if (!arg.starts_with(kStart)) return false;
    std::string_view rest = arg.substr(kStart.size());
    while (!rest.empty()) {
        const std::string_view one = rest.substr(0, rest.find(','));
        rest.remove_prefix(std::min(rest.size(), one.size() + 1));
        const size_t colon = one.find(':');
        const std::string_view name = one.substr(0, colon), number = colon == std::string_view::npos ? std::string_view{} : one.substr(colon + 1);
        const auto it = std::find_if(kEntries.begin(), kEntries.end(), [&](const Entry& e) { return name == e.key; });
        int value = 0;
        const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
        if (it == kEntries.end() || number.empty() || ec != std::errc{} || end != number.data() + number.size()) {
            std::string names;
            for (const Entry& e : kEntries) names += std::string(names.empty() ? "" : ", ") + e.key;
            throw std::invalid_argument("--chaos expects <name>:<number>,... with the names " + names);
        }
        if (value < it->low || value > it->high) {
            throw std::invalid_argument("--chaos: " + std::string(name) + " goes from " + std::to_string(it->low) + " to " + std::to_string(it->high));
        }
        g_chaosRun[size_t(it - kEntries.begin())] = value;
        g_chaosRunSet[size_t(it - kEntries.begin())] = true;
    }
    return true;
}

// Their names in the F10 menu are in settings_menu_table.cpp, as "chaos.<key>".
void Chaos::BindSettings() {
    for (uint32_t i = 0; i < kOptions; ++i) {
        const Entry& e = kEntries[i];
        SettingsMenu::Value value{.get = [i] { return ChaosSetting(i); },
                                  .set = [i](int to) {
                                      g_chaosRunSet[i] = false;
                                      Settings()[i] = to;
                                      RuntimeConfigFile::WriteSetting("chaos", kEntries[i].key, std::to_string(to));
                                  },
                                  .normal = e.normal, .low = e.low, .high = e.high};
        if (i == kKnockoutLap || i == kKnockoutLapRacers) value.shown = [] { return !RuntimeProduct::IsRetroRewind(); };  // it has a Lap KO of its own
        if (i == kCc) {
            value.note = [] {
                std::array<char, 48> text{};
                if (const int cc = ChaosSetting(kCc); cc != 0) std::snprintf(text.data(), text.size(), "%.1f times as fast as 150cc.", SpeedFactor(cc));
                return std::string(text.data());
            };
        }
        if (i == kRainCloud || i == kRainPower) {
            value.note = [] { return std::string(ChaosSetting(kAllLand) == 0 ? "\"Every item can lie on the road\" (Items) is off." : ""); };
        }
        SettingsMenu::Bind(std::string("chaos.") + e.key, std::move(value));
    }
}
