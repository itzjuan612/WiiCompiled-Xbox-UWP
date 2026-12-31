// mkw100: more rows of item boxes on the track (chaos.h: extra_boxes, rows a lap), five boxes across the road each, evenly round the
// lap and away from the track's own boxes.
//
// ObjectsMgr::CreateInstance makes the objects of a track from the entries of its course file (KMP, GOBJ): KMP::Manager +0x28 is
// the section, an array of holders (4 bytes: a pointer to the raw entry) and a u16 count. Here that array is replaced by a longer
// one with entries of our own at its end, copies of one of the track's own item boxes in another place. The course's collision is
// loaded by then, so the road can be looked for like the start grid does it (start_grid.cpp). A track without item boxes gets none:
// their model comes with the track.
//
// Item box rain (box_rain, boxes a second) works with the same entries: a stock of boxes far below the course. One at a time is moved
// over the road around the player, falls down to it, and goes back to the stock once somebody has taken it or after 12 seconds.

#include "hle/extra_boxes.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "boot_race.h"
#include "guest_function_imports.h"
#include "hle/chaos.h"
#include "memory.h"
#include "runtime_log.h"
#include "start_grid.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace {

constexpr uint32_t kBoxesKmp = 0x809BD6E8;       // KMP::Manager*
constexpr uint32_t kBoxesRacedata = 0x809BD728;  // Racedata*: the race's mode +0xB70 (0 Grand Prix, 1 VS)
constexpr uint32_t kBoxesNew = 0x80229DCC, kBoxesNewArray = 0x80229DF0;
constexpr uint32_t kBoxesEntry = 0x3C;           // a raw entry: id u16, position +4, rotation, scale, route s16 +0x28, 8 settings, players u16 +0x3A
constexpr uint32_t kBoxesId = 0x65;              // itembox
constexpr uint32_t kBoxesAcross = 5;

uint32_t g_boxesAdded = 0;
MKW_SAVE_STATE(g_boxesAdded);
constexpr uint32_t kBoxesRaceinfo = 0x809BD730;  // Raceinfo*: race frames +0x20, stage +0x28 (2: from GO on)
constexpr uint32_t kBoxesKarts = 0x809C18F8;     // Kart::Manager*: array of karts +0x20
constexpr uint32_t kRainStays = 12 * 60, kRainMost = 160;
constexpr float kRainFrom = 1800.0f, kRainSpeed = 40.0f, kRainStock = 30000.0f;  // units above the road, a frame, below the course

// A box of the rain. `floor`: where it stops. `frames` are those since it was sent, 0 in the stock. `lift`: how far above the place in its
// entry the game holds a box.
struct RainBox { float x = 0, y = 0, z = 0, floor = 0, lift = 0; uint32_t frames = 0; };
std::vector<RainBox> g_rain;
uint32_t g_rainEntries = 0;  // their raw entries, one after another
uint32_t g_rainFrame = 0, g_rainNext = 0, g_rainSent = 0, g_rainTaken = 0;
double g_rainDue = 0;
std::minstd_rand g_rainRandom;
MKW_SAVE_STATE(g_rain, g_rainEntries, g_rainFrame, g_rainNext, g_rainSent, g_rainTaken, g_rainDue, g_rainRandom);

void RainReset() {
    std::fill(g_rain.begin(), g_rain.end(), RainBox{});
    g_rainFrame = g_rainNext = g_rainSent = g_rainTaken = 0;
    g_rainDue = 0;
    g_rainRandom.seed(1 + BootRace::RaceNumber());
}

uint32_t g_boxesArray = 0;  // the array made last: the course file stays when a race is started again
MKW_SAVE_STATE(g_boxesArray);

uint32_t BoxesNew(CpuContext* ctx, uint32_t function, uint32_t bytes) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = bytes;
    InvokeIndirectCpu(function, ctx);
    const uint32_t made = ctx->gpr[3];
    *ctx = saved;
    return Memory::IsObjectRam(made) ? made : 0;
}

void AddBoxes(CpuContext* ctx, uint32_t rows, uint32_t rain) {
    const uint32_t kmp = Memory::Read32(kBoxesKmp);
    const uint32_t section = Memory::IsObjectRam(kmp) ? Memory::Read32(kmp + 0x28) : 0;
    if (!Memory::IsObjectRam(section)) return;
    const uint32_t holders = Memory::Read32(section), count = Memory::Read16(section + 4);
    RainReset();
    if (g_boxesArray != 0 && holders == g_boxesArray) return;  // they are there already
    g_boxesAdded = 0;
    g_rain.clear();
    g_rainEntries = 0;
    // The track's own boxes, and how far above the road they are.
    uint32_t pattern = 0;
    std::vector<StartGrid::Place> own;
    std::vector<float> heights;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t holder = Memory::Read32(holders + 4 * i), raw = Memory::IsObjectRam(holder) ? Memory::Read32(holder) : 0;
        if (!Memory::IsObjectRam(raw) || Memory::Read16(raw) != kBoxesId) continue;
        const StartGrid::Place at{Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + 8), Memory::ReadFloat32(raw + 0xC)};
        own.push_back(at);
        if (Memory::Read16(raw + 0x28) != 0xFFFF) continue;  // moves about
        if (pattern == 0) pattern = raw;
        float floor = 0;
        if (StartGrid::FloorBelow(ctx, at.x, at.y + 300.0f, at.z, 1000.0f, floor)) heights.push_back(at.y - floor);
    }
    if (pattern == 0) {
        RT_LOGF("chaos", "extra item boxes: this track has none of its own to copy\n");
        return;
    }
    // Those on the road itself count: many of Coconut Mall's are over a ramp or a second row above the first, out of reach from the road.
    std::sort(heights.begin(), heights.end());
    const float height = heights.empty() ? 0.0f : std::clamp(heights.front(), 0.0f, 60.0f);
    std::vector<StartGrid::Place> places = rows == 0 ? std::vector<StartGrid::Place>{} : StartGrid::AcrossRoad(ctx, rows, kBoxesAcross, own);
    const uint32_t fixed = uint32_t(places.size()), stock = rain == 0 ? 0 : std::min(kRainMost, rain * (kRainStays / 60 + 2));
    if (stock != 0) {
        float lowest = Memory::ReadFloat32(pattern + 8);
        for (const StartGrid::Place& at : own) lowest = std::min(lowest, at.y);
        for (uint32_t i = 0; i < stock; ++i) places.push_back({Memory::ReadFloat32(pattern + 4), lowest - kRainStock, Memory::ReadFloat32(pattern + 0xC)});
    }
    const uint32_t more = uint32_t(places.size());
    if (more == 0) {
        RT_LOGF("chaos", "extra item boxes: no room found on the road\n");
        return;
    }
    const uint32_t array = BoxesNew(ctx, kBoxesNewArray, 4 * (count + more)), entries = BoxesNew(ctx, kBoxesNewArray, kBoxesEntry * more);
    if (array == 0 || entries == 0) return;
    for (uint32_t i = 0; i < count; ++i) Memory::Write32(array + 4 * i, Memory::Read32(holders + 4 * i));
    for (uint32_t i = 0; i < more; ++i) {
        const uint32_t holder = BoxesNew(ctx, kBoxesNew, 4), raw = entries + kBoxesEntry * i;
        if (holder == 0) return;
        for (uint32_t k = 0; k < kBoxesEntry; k += 4) Memory::Write32(raw + k, Memory::Read32(pattern + k));
        Memory::WriteFloat32(raw + 4, places[i].x);
        Memory::WriteFloat32(raw + 8, places[i].y + height);
        Memory::WriteFloat32(raw + 0xC, places[i].z);
        Memory::Write16(raw + 0x3A, uint16_t(Memory::Read16(raw + 0x3A) | 7));  // for any number of players
        Memory::Write32(holder, raw);
        Memory::Write32(array + 4 * (count + i), holder);
    }
    Memory::Write32(section, array);
    Memory::Write16(section + 4, uint16_t(count + more));
    g_boxesArray = array;
    g_boxesAdded = more;
    if (stock != 0) {
        g_rain.assign(stock, RainBox{});
        g_rainEntries = entries + kBoxesEntry * fixed;
        RT_LOGF("chaos", "item box rain: %u boxes in stock\n", stock);
    }
    if (rows != 0) RT_LOGF("chaos", "extra item boxes: %u on top of the track's %zu, %.0f above the road\n", fixed, own.size(), height);
}

// Sends the next box of the stock to a place on the road around the player.
void RainSend(CpuContext* ctx) {
    const uint32_t manager = Memory::Read32(kBoxesKarts), karts = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    const uint32_t kart = Memory::IsObjectRam(karts) ? Memory::Read32(karts) : 0, pointers = Memory::IsObjectRam(kart) ? Memory::Read32(kart) : 0;
    const uint32_t body = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 8) : 0;
    const uint32_t holder = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Memory::IsObjectRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!Memory::IsObjectRam(physics)) return;
    uint32_t box = g_rainNext;
    for (uint32_t i = 0; i < g_rain.size() && g_rain[box].frames != 0; ++i) box = (box + 1) % uint32_t(g_rain.size());
    if (g_rain[box].frames != 0) return;  // all are out
    const float x = Memory::ReadFloat32(physics + 0x68), y = Memory::ReadFloat32(physics + 0x6C), z = Memory::ReadFloat32(physics + 0x70);
    const float fx = Memory::ReadFloat32(holder + 0x9C + 0x08), fz = Memory::ReadFloat32(holder + 0x9C + 0x28);  // forward
    const auto between = [](float low, float high) { return low + (high - low) * float(g_rainRandom() % 10000) / 10000.0f; };
    for (int tries = 0; tries < 6; ++tries) {
        const float ahead = between(1500, 9000), aside = between(-2500, 2500);
        const float px = x + fx * ahead + fz * aside, pz = z + fz * ahead - fx * aside;
        float floor = 0;
        if (!StartGrid::FloorBelow(ctx, px, y + 600.0f, pz, 2000.0f, floor)) continue;
        g_rain[box] = {px, floor + kRainFrom, pz, floor, g_rain[box].lift, 1};
        g_rainNext = (box + 1) % uint32_t(g_rain.size());
        ++g_rainSent;
        return;
    }
}

} // namespace

uint32_t ExtraBoxes::Added() { return g_boxesAdded; }

// ObjectsMgr::CreateInstance()
extern "C" void ExtraBoxes_CreateObjects_8082a784(CpuContext* ctx) {
    const uint32_t racedata = Memory::Read32(kBoxesRacedata), rows = uint32_t(Chaos::Value(Chaos::kExtraBoxes));
    const uint32_t rain = uint32_t(Chaos::Value(Chaos::kBoxRain));
    if ((rows != 0 || rain != 0) && Memory::IsObjectRam(racedata) && Memory::Read32(racedata + 0xB70) <= 1) {
        AddBoxes(ctx, rows, rain);
    } else {
        g_boxesAdded = g_boxesArray = g_rainEntries = 0;
        g_rain.clear();
    }
    MKW_GUEST_NEXT(8082A784)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8082A784, ExtraBoxes_CreateObjects_8082a784, "ExtraBoxes_CreateObjects_8082a784");

// Objects::Itembox::Update(this), once a frame for each box: +0xA0 its holder, +0x30 its place (flags +0x2C bit 0: it has moved), +0xB0 its
// state (0 taken, for 2.5 seconds; 1 there).
extern "C" void ExtraBoxes_Update_80828860(CpuContext* ctx) {
    const uint32_t box = ctx->gpr[3];
    uint32_t raw = 0;
    if (g_rainEntries != 0) {
        const uint32_t holder = Memory::Read32(box + 0xA0);
        raw = Memory::IsObjectRam(holder) ? Memory::Read32(holder) : 0;
    }
    const uint32_t index = raw >= g_rainEntries && g_rainEntries != 0 ? (raw - g_rainEntries) / kBoxesEntry : uint32_t(g_rain.size());
    if (index >= g_rain.size()) {
        MKW_GUEST_NEXT(80828860)(ctx);
        return;
    }
    const uint32_t raceinfo = Memory::Read32(kBoxesRaceinfo), frame = Memory::IsObjectRam(raceinfo) ? Memory::Read32(raceinfo + 0x20) : 0;
    if (frame != g_rainFrame && Memory::IsObjectRam(raceinfo) && Memory::Read32(raceinfo + 0x28) == 2) {
        g_rainFrame = frame;
        g_rainDue += double(Chaos::Value(Chaos::kBoxRain)) / 60.0;
        for (; g_rainDue >= 1; g_rainDue -= 1) RainSend(ctx);
        if (frame % 900 == 0) RT_LOGF("chaos", "race frame %u: %u item boxes have fallen, %u items out of them\n", frame, g_rainSent, g_rainTaken);
    }
    RainBox& at = g_rain[index];
    const auto place = [&](float x, float y, float z) {
        Memory::WriteFloat32(box + 0x30, x);
        Memory::WriteFloat32(box + 0x34, y + at.lift);
        Memory::WriteFloat32(box + 0x38, z);
        Memory::Write16(box + 0x2C, uint16_t(Memory::Read16(box + 0x2C) | 1));
    };
    if (at.frames == 0) {
        at.lift = Memory::ReadFloat32(box + 0x34) - Memory::ReadFloat32(raw + 8);
    } else {
        // Taken: its time (+0xB4) starts again, and it is gone, or stays for the next kart with item boxes that come back at once
        // (LocalVs_ItemBox_80828cb8).
        if (at.frames > 1 && Memory::Read32(box + 0xB4) == 0) ++g_rainTaken;
        if (at.frames > 1 && (Memory::Read32(box + 0xB0) == 0 || at.frames > kRainStays)) {  // gone, or long enough there
            at.frames = 0;
            place(Memory::ReadFloat32(raw + 4), Memory::ReadFloat32(raw + 8), Memory::ReadFloat32(raw + 0xC));
        } else if (at.frames == 1 && Memory::Read32(box + 0xB0) == 0) {
            // still away from the last time: it starts to fall once it is there again
        } else {
            if (at.frames > 1) at.y = std::max(at.floor, at.y - kRainSpeed);
            place(at.x, at.y, at.z);
            ++at.frames;
        }
    }
    MKW_GUEST_NEXT(80828860)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80828860, ExtraBoxes_Update_80828860, "ExtraBoxes_Update_80828860");
