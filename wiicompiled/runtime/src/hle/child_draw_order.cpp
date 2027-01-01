// mkw100: the draw-order sort of a control with many children, without the n^2 comparisons.
//
// ControlGroup::Draw (0x805C2948) selection-sorts its children by z (UIControl +0x7C, lowest first)
// every time it draws, then calls each child's Draw. With a minimap head per racer that is the one
// part of the HUD that grows with the square of the racer count: 2.4 ms a frame at 1024 racers.
//
// From kDrawOrderFew up this does the same in O(n log n), or O(n) when they are in order already.
// The result is the game's own order, equal z included: a selection sort swaps, so children with
// the same z can change places, and those swaps are followed exactly.
//
// Tests: MKW100_TEST_OLD_LOOPS=1 keeps the game's loop; MKW100_TEST_VERIFY_LOOPS=1 compares each order
// with a plain selection sort.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "gx_worker.h"
#include "hle/base_skins.h"
#include "hle/knockout.h"
#include "hle/teams.h"
#include "local_vs.h"
#include "memory.h"
#include "places_ahead.h"
#include "runtime_log.h"

#include <dolphin/gx/GXStruct.h>
#include <dolphin/gx/GXGeometry.h>
#include <dolphin/gx/GXVert.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kDrawOrderChildren = 0x4;      // ControlGroup: UIControl**
constexpr uint32_t kDrawOrderCount = 0x10;   // s32
constexpr uint32_t kDrawOrderZ = 0x7C;       // UIControl: float
constexpr uint32_t kDrawOrderVtableDraw = 0x14;
constexpr uint32_t kDrawOrderFew = 16;    // below: the game's own loop
constexpr uint32_t kDrawOrderMax = 0x10000;

struct DrawOrderChild { uint32_t control; float z; };

std::vector<DrawOrderChild> g_drawOrderChildren;
std::vector<int> g_drawOrderLowest;  // tournament tree over the places: the first place with the lowest z

int DrawOrder_Lower(int left, int right) {  // `left` is the earlier place and keeps a tie
    if (left < 0) return right;
    if (right < 0) return left;
    return g_drawOrderChildren[right].z < g_drawOrderChildren[left].z ? right : left;
}

// The order the game's selection sort leaves: for each place in turn, the first child with the
// lowest z from there on changes places with it.
void DrawOrder_Select() {
    const int n = int(g_drawOrderChildren.size());
    const int leaves = int(std::bit_ceil(unsigned(n)));
    g_drawOrderLowest.assign(size_t(leaves) * 2, -1);
    for (int i = 0; i < n; ++i) g_drawOrderLowest[leaves + i] = i;
    for (int i = leaves - 1; i >= 1; --i) g_drawOrderLowest[i] = DrawOrder_Lower(g_drawOrderLowest[2 * i], g_drawOrderLowest[2 * i + 1]);
    const auto update = [&](int place) {
        for (int i = (leaves + place) / 2; i >= 1; i /= 2) g_drawOrderLowest[i] = DrawOrder_Lower(g_drawOrderLowest[2 * i], g_drawOrderLowest[2 * i + 1]);
    };
    for (int i = 0; i < n - 1; ++i) {
        const int lowest = g_drawOrderLowest[1];
        g_drawOrderLowest[leaves + i] = -1;  // place i is done
        if (lowest != i) {
            std::swap(g_drawOrderChildren[i], g_drawOrderChildren[lowest]);
            update(lowest);
        }
        update(i);
    }
}

void DrawOrder_Verify(std::vector<DrawOrderChild> before) {
    static uint64_t checked = 0, wrong = 0;
    const size_t n = before.size();
    for (size_t i = 0; i + 1 < n; ++i) {
        size_t lowest = i;
        for (size_t j = i + 1; j < n; ++j) {
            if (before[j].z < before[lowest].z) lowest = j;
        }
        std::swap(before[i], before[lowest]);
    }
    bool same = true;
    for (size_t i = 0; i < n; ++i) same = same && before[i].control == g_drawOrderChildren[i].control;
    ++checked;
    wrong += !same;
    if (!same || checked == 1 || checked % 1000 == 0) {
        RT_LOGF("draw-order", "%llu sorts checked (%zu children in this one), %llu wrong\n",
                (unsigned long long)checked, n, (unsigned long long)wrong);
    }
}

constexpr uint32_t kHudRaceInfo = 0x809BD730;
constexpr uint32_t kHudMap = 0x809C3FF8;

bool HudFast() {
    static const bool enabled = [] {
        const char* setting = std::getenv("MKW100_TEST_FAST_HUD");
        return !setting || *setting != '0';
    }();
    return enabled && LocalVs::DrawsTogether();
}

bool HudMapGroup(uint32_t group, uint32_t count) {
    return count > LocalVs::DrawTogetherFrom() && group == Memory::Read32(kHudMap) + 0x68 && HudFast() &&
           count == WideBytes::Read(Memory::Read32(0x809BD728) + 0x24) + 1;
}

float MapFloat(uint32_t address) { return std::bit_cast<float>(MemoryInline::FlatRead32(address)); }

struct MapPoint { float x, y; };
struct MapCopy { float x, y, z, sin = 0.0f, cos = 1.0f; };  // place on the map, and turned against the first one
struct MapHead {
    uint32_t control;
    bool placed;  // the rest is there: its place on the map, its depth, and how far its hit animation has turned it
    float x, y, depth, angle;
};
constexpr uint32_t kMapCharacters = 24;

// Racers whose markers show the same picture have the same number: the character's, or with a custom character for everyone
// (base_skins.cpp) its own. MapHeadCount() and up: a picture nobody shares.
// With teams the markers of the player's side, or with chosen skins (rivals.h) of every side, have a rim in their colour and another depth
// (team_ui.cpp), so there the same head in another team is another one.
bool MapTeams() { return Teams::Active(); }
uint32_t MapHeadCount() { return (kMapCharacters + BaseSkins::HeadGroups()) * (MapTeams() ? Teams::kMaxTeams : 1u); }
uint32_t MapHeadOf(uint32_t racedata, uint32_t racer, bool teams) {
    uint32_t team = 0;
    if (teams) {
        team = Teams::TeamOf(racer);
        if (team >= Teams::kMaxTeams) return ~0u;
    }
    const uint32_t before = team * (kMapCharacters + BaseSkins::HeadGroups());
    if (const uint32_t group = BaseSkins::HeadGroup(racer)) return before + kMapCharacters + group - 1;
    const uint32_t character = MemoryInline::FlatRead32(racedata + MKW100_PlayerSlotOffset(racer) + 0x34);
    return character < kMapCharacters ? before + character : ~0u;
}

bool BatchMapHeads() {
    static const bool plain = std::getenv("MKW100_TEST_PLAIN_MAP") != nullptr;
    return !plain && !LocalVs::PlainMap() && !(Memory::Read32(Memory::Read32(0x809BD728) + 0xB90) & 2);
}

// project the copies every tick, even between animation updates (807e08e4 and 807eb3cc)
struct MapProjection {
    uint32_t karts = 0;
    float x0, z0, width, height;
    bool mirror;

    void Prepare() {
        const uint32_t map = Memory::Read32(0x809C3F58), manager = Memory::Read32(0x809C18F8);
        if (!map || !manager) return;
        x0 = Memory::ReadFloat32(map + 0x90);
        z0 = Memory::ReadFloat32(map + 0x98);
        width = Memory::ReadFloat32(map + 0x9C) - x0;
        height = Memory::ReadFloat32(map + 0xA4) - z0;
        mirror = Memory::Read8(map + 0x14) != 0;
        if (width != 0 && height != 0) karts = Memory::Read32(manager + 0x20);
    }

    bool Position(uint32_t control, uint32_t id) const {
        using namespace MemoryInline;
        const uint32_t pos = FlatRead32(control + 0x198);
        const uint32_t kart = FlatRead32(karts + 4 * id);
        if (!pos || !kart) return false;
        const uint32_t body = FlatRead32(FlatRead32(kart) + 8);
        const uint32_t physics = FlatRead32(FlatRead32(body + 0x90) + 4);
        const float u = (MapFloat(physics + 0x68) - x0) / width;
        const float v = (MapFloat(physics + 0x70) - z0) / height;
        FlatWriteFloat32Native(pos + 0x2C, ((mirror ? 1.0f - u : u) - 0.5f) * 220.0f);
        FlatWriteFloat32Native(pos + 0x30, (v - 0.5f) * 220.0f);
        return true;
    }
};

void DrawMapControl(CpuContext* ctx, uint32_t control, uint32_t pass) {
    ctx->gpr[3] = control;
    ctx->gpr[4] = pass;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(control) + kDrawOrderVtableDraw), ctx);
}

// CtrlRace2DMapCharacter::OnUpdate (0x807EB250) starts a marker's hit animation (group 0, animation 1) when its kart's state has the
// bit "hit by an item or an object", and goes back to animation 0 when it is over. Nothing else changes a marker's look. The animation
// (common_w039_map_chara_icon_rotate.brlan) only turns the head around its middle, 720 degrees in 59 frames, so a turning head is drawn
// with the others of its character, each with its own angle, and only its animation has to go on every step (TurnMarker).
constexpr uint32_t kMarkerAnimations = 0x98;  // UIAnimator: AnimationGroup*, 0x44 bytes each
constexpr uint32_t kMarkerKart = 0x1C8;
constexpr float kMarkerTurn = 720.0f / 59.0f * 3.14159265f / 180.0f;  // a frame
bool MarkerTurns(uint32_t control) {
    const uint32_t group = MemoryInline::FlatRead32(control + kMarkerAnimations);
    return group && MemoryInline::FlatRead32(group + 0x38) != 0;
}
float MarkerAngle(uint32_t control) {
    return MarkerTurns(control) ? MapFloat(MemoryInline::FlatRead32(control + kMarkerAnimations) + 0x3C) * kMarkerTurn : 0.0f;
}
bool MarkerHit(uint32_t control) {
    using namespace MemoryInline;
    if (MarkerTurns(control)) return true;
    const uint32_t kart = FlatRead32(control + kMarkerKart);
    const uint32_t link = kart ? FlatRead32(kart) : 0, state = link ? FlatRead32(link + 4) : 0;
    return state && (FlatRead32(state + 8) & 1);
}

// The next frame of a marker's hit animation without the rest of the marker's update: what AnimationGroup::Update (0x8063CBE4) does while
// it runs. False, and nothing changed, if there is more to do: it starts or ends. With 1,024 racers about a hundred heads turn at a time,
// and their whole updates took about 0.2 ms a step (estimates from profiles, 31.12.2026).
bool TurnMarker(uint32_t control) {
    using namespace MemoryInline;
    const uint32_t groups = FlatRead32(control + kMarkerAnimations), count = FlatRead32(control + kMarkerAnimations + 4);
    if (!groups || FlatRead32(groups + 0x38) != 1 || !FlatRead8(groups + 0x35)) return false;  // which animation; whether it runs
    for (uint32_t i = 1; i < count; ++i) if (FlatRead8(groups + 0x44 * i + 0x35)) return false;
    const uint32_t animation = FlatRead32(groups) + 0x10;  // {AnimTransform*, the one after it, speed, backwards}
    const uint32_t transform = FlatRead32(animation);
    const float step = MapFloat(groups + 0x40) * MapFloat(animation + 8);
    const float frame = MapFloat(groups + 0x3C) + step;
    if (FlatRead8(animation + 0xC) || !(frame < float(FlatRead16(FlatRead32(transform + 0xC) + 8)))) return false;
    FlatWriteFloat32Native(groups + 0x3C, frame);
    FlatWriteFloat32Native(transform + 0x10, frame);
    return true;
}

// The game holds the hit animations while the race is paused (0x807EB324). MKW100_TEST_TURN_MARKERS=0: a hit marker always gets its whole
// update, for tests.
bool TurnsMarkers() {
    static const bool on = [] {
        const char* value = std::getenv("MKW100_TEST_TURN_MARKERS");
        return !value || *value != '0';
    }();
    return on && Memory::Read8(Memory::Read32(Memory::Read32(0x809C1E38)) + 0x38B) == 0;
}

// `first` was drawn through its layout in this picture. use that picture's size and material
// for `markers`, cpu racers with the same character (picture::drawself, 0x8007b220).
// The copies are placed in the map's own pane, not in the first head's: that one turns when its racer is hit, and the pictures in
// between (video.frame_interpolation_fps) blend its matrix, which swung every copy around the map.
// `part`: 0 the head, 1 and 2 the same picture behind it, which is its rim in the team's colour.
bool DrawMapCopies(CpuContext* ctx, uint32_t first, const std::vector<MapHead>& markers, uint32_t part = 0) {
    const uint32_t pane = Memory::Read32(first + 0x1B8 + 4 * part);
    const uint32_t pos = Memory::Read32(first + 0x198);
    if (!pane || !pos || !(Memory::Read8(pane + 0xBB) & 1)) return false;
    const uint32_t parent = Memory::Read32(pos + 0xC), material = Memory::Read32(pane + 0x28);
    const uint32_t sets = Memory::Read8(pane + 0xE9), coords = Memory::Read32(pane + 0xEC);
    if (!parent || !material || !coords || !sets || sets > 8) return false;
    const float p00 = Memory::ReadFloat32(parent + 0x84), p01 = Memory::ReadFloat32(parent + 0x88);
    const float p10 = Memory::ReadFloat32(parent + 0x94), p11 = Memory::ReadFloat32(parent + 0x98);
    const float det = p00 * p11 - p01 * p10;
    if (!std::isfinite(det) || std::abs(det) < 1e-6f) return false;
    const auto onMap = [&](float u, float v) { return MapPoint{(p11 * u - p01 * v) / det, (p00 * v - p10 * u) / det}; };
    std::vector<MapCopy> offsets;
    offsets.reserve(markers.size());
    const float turned = MarkerAngle(first);
    for (const MapHead& marker : markers) {
        if (!marker.placed) return false;
        MapCopy copy{marker.x, marker.y, marker.depth};
        if (const float turn = marker.angle - turned; turn != 0.0f) {
            copy.sin = std::sin(turn);
            copy.cos = std::cos(turn);
        }
        offsets.push_back(copy);
    }
    const float w = Memory::ReadFloat32(pane + 0x4C), h = Memory::ReadFloat32(pane + 0x50);
    const uint32_t anchor = Memory::Read8(pane + 0xBA), alpha = Memory::Read8(pane + 0xB9);
    const float left = -0.5f * float(anchor % 3) * w, top = 0.5f * float(anchor / 3) * h;
    // the first head's corners on the map, seen from its place there
    std::array<MapPoint, 4> corners;
    for (uint32_t i = 0; i < 4; ++i) {
        const float cx = left + ((i & 1) ? w : 0), cy = top - ((i & 2) ? h : 0);
        const auto row = [&](uint32_t at) {
            return Memory::ReadFloat32(pane + at) * cx + Memory::ReadFloat32(pane + at + 4) * cy +
                   Memory::ReadFloat32(pane + at + 12) - Memory::ReadFloat32(parent + at + 12);
        };
        const MapPoint at = onMap(row(0x84), row(0x94));
        corners[i] = {at.x - Memory::ReadFloat32(pos + 0x2C), at.y - Memory::ReadFloat32(pos + 0x30)};
    }
    std::array<MapPoint, 32> uv{};
    std::array<uint32_t, 4> colors;
    for (uint32_t i = 0; i < 4 * sets; ++i)
        uv[i] = {Memory::ReadFloat32(coords + 8 * i), Memory::ReadFloat32(coords + 8 * i + 4)};
    for (uint32_t i = 0; i < 4; ++i) colors[i] = Memory::Read32(pane + 0xD8 + 4 * i);

    const uint32_t section = Memory::Read32(Memory::Read32(0x809C1E38));
    const auto call = [&](uint32_t target, uint32_t self, uint32_t arg, uint32_t arg2 = 0) {
        ctx->gpr[3] = self;
        ctx->gpr[4] = arg;
        ctx->gpr[5] = arg2;
        InvokeIndirectCpu(target, ctx);
        return ctx->gpr[3];
    };
    // Pane::LoadMtx reads the matrix at once. Each copy brings its own depth, in the map's pane like the first head's.
    const float mapDepth = Memory::ReadFloat32(parent + 0xB0);
    Memory::WriteFloat32(parent + 0xB0, Memory::ReadFloat32(pane + 0xB0) - Memory::ReadFloat32(parent + 0xAC) * Memory::ReadFloat32(pos + 0x34));
    call(Memory::Read32(Memory::Read32(parent) + 0x70), parent, section + 0x390);
    Memory::WriteFloat32(parent + 0xB0, mapDepth);
    const uint32_t modulate = call(0x80084610, pane + 0xD8, alpha);
    const uint32_t colored = call(Memory::Read32(Memory::Read32(material) + 0xC), material, modulate, alpha);
    call(0x800846D0, colored, sets);
    const auto positions = [&](uint32_t components) {  // GX::SetVtxAttrFmt(format 0, position, ..., F32, 0)
        ctx->gpr[6] = GX_F32;
        ctx->gpr[7] = 0;
        call(0x8016DC68, GX_VTXFMT0, GX_VA_POS, components);
    };
    positions(GX_POS_XYZ);
    GxWorker::Run([=, offsets = std::move(offsets)] {
        GXBegin(GX_QUADS, GX_VTXFMT0, uint16_t(offsets.size() * 4));
        for (const MapCopy& p : offsets) {
            for (const unsigned i : {0u, 1u, 3u, 2u}) {
                const MapPoint& c = corners[i];
                GXPosition3f32(p.x + c.x * p.cos - c.y * p.sin, p.y + c.x * p.sin + c.y * p.cos, p.z);
                if (colored) {
                    const uint32_t rgb = colors[i];
                    GXColor4u8(uint8_t(rgb >> 24), uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t((rgb & 255) * alpha / 255));
                }
                for (uint32_t j = 0; j < sets; ++j) {
                    const MapPoint& t = uv[4 * j + i];
                    GXTexCoord2f32(t.x, t.y);
                }
            }
        }
        GXEnd();
    });
    positions(GX_POS_XY);  // as every layout has it
    return true;
}

// The heads are drawn with a depth test: a leader's head is nearer (TeamUiMapDepth, team_ui.cpp), so it lies on top whatever is drawn
// first. With its own depth for each copy, one batch per character gives the game's picture. Most markers are only updated every 16th step,
// so the depth is worked out here from the place. In a batch the last racer comes first, as in the game: a head's soft edge blends with
// what is there already.
bool DrawMapHeads(CpuContext* ctx, uint32_t group, uint32_t count, uint32_t pass) {
    if (!HudMapGroup(group, count) || count > PlayerSlots::kMaxPlayers + 1 || !BatchMapHeads()) return false;
    const uint32_t rd = Memory::Read32(0x809BD728), children = Memory::Read32(group);
    const auto child = [&](uint32_t i) { return MemoryInline::FlatRead32(children + 4 * i); };
    static const bool trace = std::getenv("MKW100_MAP_TRACE") != nullptr;
    const uint32_t racers = count - 1, players = Memory::Read32(Memory::Read32(kHudRaceInfo) + 0xC);
    struct Marker { uint32_t look, head, place; };
    std::vector<Marker> markers;
    markers.reserve(racers);
    const bool teams = MapTeams();
    std::vector<MapHead> looks;  // of each marker, read in the racers' order: the loops further down go by place, all over the memory
    looks.reserve(racers);
    static PlacesAhead<12> ahead;
    std::vector<uint32_t> sources(MapHeadCount());  // of each head the first marker: the update keeps its layout live
    uint32_t drawn = 1, turning = 0, batched = 0, batches = 0, kinds = 0;
    DrawMapControl(ctx, child(count - 1), pass);
    for (uint32_t i = 1; i + 1 < count; ++i) {
        const uint32_t control = child(i), player = MemoryInline::FlatRead32(players + 4 * i);
        ahead.Ask(i - 1);
        ahead.Keep(i - 1, [&](auto& reads) {
            reads.Add(control, 0x80, 0x1C);
            reads.Add(reads.Follow(control, kMarkerAnimations), 0x38, 8);
            reads.Add(reads.Follow(control, 0x198), 0x2C, 12);
            reads.AddNumber(player, 0x20);
            reads.Add(rd, MKW100_PlayerSlotOffset(i) + 0x34);
        });
        if (MemoryInline::FlatRead8(control + 0x80)) continue;
        ++drawn;
        const uint32_t head = MapHeadOf(rd, i, teams);
        if (head < sources.size() && sources[head] == 0) {
            sources[head] = control;
            ++kinds;
        }
        MapHead look{control, false, 0.0f, 0.0f, 0.0f, MarkerAngle(control)};
        if (const uint32_t pos = MemoryInline::FlatRead32(control + 0x198)) {
            look = {control, true, MapFloat(pos + 0x2C), MapFloat(pos + 0x30), MapFloat(pos + 0x34), look.angle};
        }
        markers.push_back({uint32_t(looks.size()), head, std::clamp(MKW100_WideLoad(player, 0x20), 1u, racers)});
        looks.push_back(look);
        if (trace && MarkerTurns(control)) ++turning;
    }
    // The heads the copies are made from.
    for (const uint32_t source : sources) if (source != 0) DrawMapControl(ctx, source, pass);
    std::sort(markers.begin(), markers.end(), [](const Marker& a, const Marker& b) { return a.place > b.place; });
    std::vector<std::vector<MapHead>> heads(sources.size());
    for (const Marker& marker : markers) {
        MapHead& look = looks[marker.look];
        if (marker.head >= heads.size()) {
            DrawMapControl(ctx, look.control, pass);
            continue;
        }
        // a player's lies above all others, past 12
        if (racers > 12 && look.depth <= 12.0f) look.depth = 12.0f - 1.2f * float(marker.place) / float(racers);
        heads[marker.head].push_back(look);
    }
    for (size_t head = 0; teams && head < heads.size(); ++head) {  // all rims, then the heads: each at its racer's depth
        for (const uint32_t part : {1u, 2u}) if (!heads[head].empty()) DrawMapCopies(ctx, sources[head], heads[head], part);
    }
    for (size_t head = 0; head < heads.size(); ++head) {
        if (heads[head].empty()) continue;
        if (DrawMapCopies(ctx, sources[head], heads[head])) {
            batched += uint32_t(heads[head].size());
            ++batches;
        } else {
            for (const MapHead& marker : heads[head]) DrawMapControl(ctx, marker.control, pass);
        }
    }
    if (turning != 0) RT_LOGF("map-trace", "%u markers in a hit animation, %u of %u drawn in %u batches\n", turning, batched, drawn, batches);
    DrawMapControl(ctx, child(0), pass);
    static bool logged = false;
    if (!logged && drawn == count - 1) {
        RT_LOGF("draw-order", "%u map markers drawn, %u of them in %u batches, %u characters\n", drawn, batched, batches, kinds);
        logged = true;
    }
    return true;
}

}  // namespace

extern "C" void ChildDrawOrder_ControlGroupUpdate_805c28d8(CpuContext* ctx) {
    const uint32_t group = ctx->gpr[3], count = Memory::Read32(group + kDrawOrderCount);
    if (!HudMapGroup(group, count)) {
        MKW_GUEST_NEXT(805C28D8)(ctx);
        return;
    }
    const uint32_t info = Memory::Read32(kHudRaceInfo);
    const uint32_t frame = info ? Memory::Read32(info + 0x20) : 0;
    // No minimap (F10): nothing of it is drawn (team_ui.cpp), so its icons need no update. Switched on again, they get theirs in the same step.
    if (frame > 1 && !LocalVs::ShowMinimap()) return;
    MapProjection projection{};
    static uint32_t layoutFrame = 0;
    const bool turns = TurnsMarkers();
    if (frame > 1 && BatchMapHeads() && !Knockout::Any()) {
        if (LocalVs::SimulationOnlyTick()) {  // no picture: only the hit animations go on, at their own speed
            const uint32_t icons = Memory::Read32(group);
            for (uint32_t i = 1; i + 1 < count; ++i) {
                const uint32_t control = Memory::Read32(icons + 4 * i);
                if (Memory::Read8(control + 0x80) || !MarkerHit(control) || (turns && TurnMarker(control))) continue;
                ctx->gpr[3] = control;
                InvokeIndirectCpu(Memory::Read32(Memory::Read32(control) + 0x10), ctx);
            }
            return;
        }
        ++layoutFrame;
        projection.Prepare();
    }
    const uint32_t rd = Memory::Read32(0x809BD728), children = Memory::Read32(group);
    const bool teams = MapTeams();
    std::vector<uint8_t> drawn(MapHeadCount());
    static PlacesAhead<20> ahead;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t control = MemoryInline::FlatRead32(children + 4 * i);
        if (projection.karts && i && i + 1 < count) {
            ahead.Ask(i - 1);
            ahead.Keep(i - 1, [&](auto& reads) {
                reads.Add(control, 0x80, 0x1C);
                reads.Add(reads.Follow(control, kMarkerAnimations), 0x38);
                reads.Add(reads.Follow(control, 0x198), 0x2C, 8);
                reads.Add(rd, MKW100_PlayerSlotOffset(i) + 0x34);
                reads.Add(reads.Follow(reads.Follow(reads.Follow(control, kMarkerKart), 0), 4), 8);
                const uint32_t body = reads.Follow(reads.Follow(Memory::Read32(projection.karts + 4 * i), 0), 8);
                reads.Add(reads.Follow(reads.Follow(body, 0x90), 4), 0x68, 12);
            });
        }
        // keep the local player, start line and each batch's source layout live
        if (projection.karts && i && i + 1 < count && !MemoryInline::FlatRead8(control + 0x80)) {
            const uint32_t head = MapHeadOf(rd, i, teams);
            const bool hit = MarkerHit(control);
            if (head < drawn.size() && (!hit || turns)) {
                if (drawn[head] && ((layoutFrame + i) & 15) && projection.Position(control, i) && (!hit || TurnMarker(control))) continue;
                drawn[head] = 1;
            }
        }
        ctx->gpr[3] = control;
        InvokeIndirectCpu(Memory::Read32(Memory::Read32(control) + 0x10), ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805C28D8, ChildDrawOrder_ControlGroupUpdate_805c28d8, "ChildDrawOrder_ControlGroupUpdate_805c28d8");

// skip the controls as well as the projection of every kart for name selection.
extern "C" void Hud_VsNameCount_80633a88(CpuContext* ctx) {
    if (LocalVs::HideNames()) ctx->gpr[3] = 0;
    else MKW_GUEST_NEXT(80633A88)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80633A88, Hud_VsNameCount_80633a88, "Hud_VsNameCount_80633a88");

extern "C" void Hud_GpNameCount_80633b18(CpuContext* ctx) {
    if (LocalVs::HideNames()) ctx->gpr[3] = 0;
    else MKW_GUEST_NEXT(80633B18)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80633B18, Hud_GpNameCount_80633b18, "Hud_GpNameCount_80633b18");

extern "C" void Hud_RaceBalloonsUpdate_807f132c(CpuContext* ctx) {
    if (!LocalVs::HideNames()) MKW_GUEST_NEXT(807F132C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807F132C, Hud_RaceBalloonsUpdate_807f132c, "Hud_RaceBalloonsUpdate_807f132c");

extern "C" void ChildDrawOrder_ControlGroupDraw_805c2948(CpuContext* ctx) {
    static const bool old = std::getenv("MKW100_TEST_OLD_LOOPS") != nullptr;
    static const bool verify = std::getenv("MKW100_TEST_VERIFY_LOOPS") != nullptr;
    const uint32_t group = ctx->gpr[3], pass = ctx->gpr[4];
    const uint32_t count = Memory::Read32(group + kDrawOrderCount);
    if (!old && !verify && DrawMapHeads(ctx, group, count, pass)) return;
    if (old || count < kDrawOrderFew || count > kDrawOrderMax) { MKW_GUEST_NEXT(805C2948)(ctx); return; }

    const uint32_t array = Memory::Read32(group + kDrawOrderChildren);
    g_drawOrderChildren.resize(count);
    bool ordered = true;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t control = Memory::Read32(array + 4 * i);
        const float z = Memory::ReadFloat32(control + kDrawOrderZ);
        if (std::isnan(z)) { MKW_GUEST_NEXT(805C2948)(ctx); return; }  // compares false either way: leave it to the game
        g_drawOrderChildren[i] = {control, z};
        ordered = ordered && (i == 0 || !(z < g_drawOrderChildren[i - 1].z));
    }
    if (!ordered || verify) {
        std::vector<DrawOrderChild> before;
        if (verify) before = g_drawOrderChildren;
        if (!ordered) {
            DrawOrder_Select();
            for (uint32_t i = 0; i < count; ++i) Memory::Write32(array + 4 * i, g_drawOrderChildren[i].control);
        }
        if (verify) DrawOrder_Verify(std::move(before));
    }

    // A child's Draw can draw a group of its own: nothing of ours is used from here on.
    for (uint32_t i = 0; int32_t(i) < int32_t(Memory::Read32(group + kDrawOrderCount)); ++i) {
        const uint32_t control = Memory::Read32(Memory::Read32(group + kDrawOrderChildren) + 4 * i);
        ctx->gpr[3] = control;
        ctx->gpr[4] = pass;
        InvokeIndirectCpu(Memory::Read32(Memory::Read32(control) + kDrawOrderVtableDraw), ctx);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805C2948, ChildDrawOrder_ControlGroupDraw_805c2948, "ChildDrawOrder_ControlGroupDraw_805c2948");
