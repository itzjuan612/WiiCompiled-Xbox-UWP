// mkw100 team colours in the race HUD (teams.h). As Retro Rewind's extended teams do
// (rr-pulsar ExtendedTeamSelectMisc.cpp, GPL-3), existing layout panes are tinted at runtime; no
// assets are added:
//   name balloons: every racer's character name (chara_name) in its team colour, after
//       CtrlRaceNameBalloon::UpdateInfo;
//   minimap: the local player's teammates get their marker's two shadow panes shown in the team
//       colour and are drawn on top, after CtrlRace2DMapCharacter::OnUpdate;
//   results rows: team_color_c (select_base on the local player's row) shown in the team colour,
//       whenever local_vs.cpp fills a row (TintResultRow).
// Name balloons: the tint is applied after the game's update, which overwrites what the balloon's
// animations set. Minimap markers: their colour animation repaints the outline every frame, so
// while CtrlRace2DMapCharacter::InitSelf / CalculatePosition run, AnimationGroup::
// PlayAnimationAtFrameAndDisable only deactivates the group, as RR does at those call sites.

#include "teams.h"
#include "hle/base_skins.h"
#include "hle/knockout.h"
#include "hle/race_display.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "custom_messages.h"
#include "local_vs.h"
#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "guest_function_imports.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

void HudSpeedometerUpdate(CpuContext* ctx, uint32_t control);  // hud_speedometer.cpp

namespace {

constexpr uint32_t kGetPaneByName = 0x805E8368;     // Layout::GetPaneByName(layout, name)
constexpr uint32_t kSetPaneVisibility = 0x8063E54C; // LayoutUIControl::SetPaneVisibility(control, name, bool)
constexpr uint32_t kLayout = 0xA8;                  // LayoutUIControl::layout
constexpr uint32_t kRootPane = 0x170;               // LayoutUIControl::rootPane
constexpr uint32_t kZIndex = 0x84;                  // UIControl::zIdx
constexpr uint32_t kPaneAlpha = 0xB8;               // nw4r::lyt::Pane::alpha
constexpr uint32_t kPaneTransZ = 0x34;              // Pane::trans.z
constexpr uint32_t kGetMaterial = 0x68;             // Pane vtable: GetMaterial()
constexpr uint32_t kTevColours = 0x10;              // Material: GX::ColorS10 tevColours[3]
constexpr uint32_t kTextColour = 0xDC;              // TextBox: ut::Color color1[2]

// Pane names, the game's own strings.
constexpr uint32_t kCharaName = 0x808A9F56;         // "chara_name"
constexpr uint32_t kShadow0 = 0x808A9504;           // "chara_shadow_0_0"
constexpr uint32_t kShadow1 = 0x808A9515;           // "chara_shadow_0_1"

// Pane names the game's own strings do not have, in the fixed runtime table span.
constexpr uint32_t kTeamColourPane = ArrayOverflow::kMenuText + 0x2000;  // "team_color_c"
constexpr uint32_t kSelectBasePane = kTeamColourPane + 0x20;             // "select_base"
constexpr uint32_t kPaneFlag = 0xBB;                                     // Pane::flag, bit 0 visible
constexpr uint32_t kRacedata = 0x809BD728;
constexpr uint32_t kRaceScenarioPlayers = 0x28;                          // Racedata + 0x20 + 8
constexpr uint32_t kPlayerType = 0x10;                                   // 0 = real local

constexpr uint32_t kMapPlayer = 0x1B4;              // CtrlRace2DMapCharacter: u8 player id
constexpr uint32_t kMarkerHidden = 0x80;            // u8: the marker is not drawn
constexpr uint32_t kMapChara = 0x1B8;               // charaPane, charaShadow0Pane, charaShadow1Pane

uint32_t TeamUiCall(CpuContext* ctx, const CpuContext& saved, uint32_t fn, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0) {
    *ctx = saved;
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5;
    InvokeIndirectCpu(fn, ctx);
    return ctx->gpr[3];
}

// Past 4096 racers many of the race's objects are above MEM2, in the second extra RAM (memory.h).
bool TeamUiInRam(uint32_t address) {
    return (address >= 0x80000000u && address < Memory::kMem2CachedEnd) || Memory::IsObjectRam(address);
}

void TeamUiTint(CpuContext* ctx, const CpuContext& saved, uint32_t pane, const Teams::Colour& c, uint32_t first,
                  uint32_t last, int alpha) {
    const uint32_t material = TeamUiCall(ctx, saved, Memory::Read32(Memory::Read32(pane) + kGetMaterial), pane);
    if (!TeamUiInRam(material)) return;
    for (uint32_t i = first; i <= last; ++i) {
        const uint32_t colour = material + kTevColours + i * 8;  // s16 r, g, b, a
        Memory::Write16(colour + 0, c.r);
        Memory::Write16(colour + 2, c.g);
        Memory::Write16(colour + 4, c.b);
        if (alpha >= 0) Memory::Write16(colour + 6, uint16_t(alpha));
    }
}

void WriteName(uint32_t address, const char* text) {
    for (uint32_t i = 0;; ++i) {
        Memory::Write8(address + i, uint8_t(text[i]));
        if (!text[i]) break;
    }
}

} // namespace

extern "C" uint32_t MKW100_PlayerSlotOffset(uint32_t index);

void Teams::TintResultRow(CpuContext* ctx, uint32_t control, uint32_t player) {
    if (!Teams::Active()) return;
    const uint32_t team = Teams::TeamOf(player);
    if (team >= Teams::kMaxTeams) return;
    static bool named = false;
    if (!named) {
        named = true;
        WriteName(kTeamColourPane, "team_color_c");
        WriteName(kSelectBasePane, "select_base");
    }
    const CpuContext saved = *ctx;
    const uint32_t rd = Memory::Read32(kRacedata);
    const bool local = Memory::Read32(rd + MKW100_PlayerSlotOffset(player) + kRaceScenarioPlayers + kPlayerType) == 0;
    const uint32_t pane = TeamUiCall(ctx, saved, kGetPaneByName, control + kLayout, local ? kSelectBasePane : kTeamColourPane);
    if (TeamUiInRam(pane)) {
        Memory::Write8(pane + kPaneAlpha, local ? 255 : 200);
        Memory::Write8(pane + kPaneFlag, Memory::Read8(pane + kPaneFlag) | 1);
        TeamUiTint(ctx, saved, pane, Teams::ColourOf(team), 0, 1, 255);
    }
    *ctx = saved;
}

// The ceremony's results item (AwardDemoResultItem, layout common_w121_ending_team_blue_red_chara_point)
// as a team's row. Its bars are driven by four animation groups (1 the gold player frame, 2 and 3
// the player bar p_color_r under p_color_null, 4 the CPU bar team_color_c: red and blue are
// animations of 3 and 4), which would repaint the row at every draw: their animations are
// unbound, and what they set is set here. A local player's team keeps the player look (gold frame, player bar) in the
// team's colour; any other team gets the CPU bar in its colour. Colours as the game's red: TEV
// colour 0 with alpha 0, colour 1 with alpha 255.
namespace {
constexpr uint32_t kAwardNames = ArrayOverflow::kMenuText + 0x20A0;  // free after the team screen's names
constexpr uint32_t kPlayerBarPane = kAwardNames;                     // "p_color_r"
constexpr uint32_t kPlayerBarNull = kAwardNames + 0x10;              // "p_color_null"
constexpr uint32_t kGoldPane = kAwardNames + 0x20;                   // "gold_parts"
constexpr uint32_t kAwardTeamPane = kAwardNames + 0x30;              // "team_color_c"
constexpr uint32_t kGetAnimationGroup = 0x8063C820;                  // (animator, index)
constexpr uint32_t kAnimator = 0x98;                                 // LayoutUIControl: its animation groups
constexpr uint32_t kGroupActive = 0x35;
constexpr uint32_t kGroupCurrent = 0x38;    // AnimationGroup: s32 current animation, -1 none
constexpr uint32_t kGroupLayouts = 0x18;    // list of layout holders (+8 the layout)
constexpr uint32_t kGroupRecursive = 0x34;  // the bool passed on to bind / unbind
constexpr uint32_t kLayoutUnbind = 0x48;    // layout vtable: unbind an animation transform
} // namespace

namespace {
// The rows being shown: the page plays the items' animations again after filling them, so each
// row is repainted after its every update (TeamUi_ControlUpdate) while it is still that control.
struct AwardRowTint { uint32_t control, vtable, colour; bool local; };
std::vector<AwardRowTint> g_awardRowTints;  // game thread
MKW_SAVE_STATE(g_awardRowTints);
void TeamUiPaintAwardRow(CpuContext* ctx, uint32_t control, uint32_t colour, bool local);
} // namespace

void Teams::ForgetAwardRows() { g_awardRowTints.clear(); }

void Teams::TintAwardRow(CpuContext* ctx, uint32_t control, uint32_t colour, bool local) {
    g_awardRowTints.push_back({control, Memory::Read32(control), colour, local});
    TeamUiPaintAwardRow(ctx, control, colour, local);
}

namespace {
void TeamUiPaintAwardRow(CpuContext* ctx, uint32_t control, uint32_t colour, bool local) {
    static bool named = false;
    if (!named) {
        named = true;
        WriteName(kPlayerBarPane, "p_color_r");
        WriteName(kPlayerBarNull, "p_color_null");
        WriteName(kGoldPane, "gold_parts");
        WriteName(kAwardTeamPane, "team_color_c");
    }
    const CpuContext saved = *ctx;
    for (uint32_t group = 1; group <= 4; ++group) {
        const uint32_t g = TeamUiCall(ctx, saved, kGetAnimationGroup, control + kAnimator, group);
        if (!TeamUiInRam(g)) continue;
        // Unbind the group's current animation from its layouts, as AnimationGroup::
        // PlayAnimationAtFrame (0x8063C91C) does before it binds another: a bound animation is
        // applied at every draw, whether the group is active or not.
        const int32_t current = int32_t(Memory::Read32(g + kGroupCurrent));
        if (current >= 0) {
            const uint32_t transform = Memory::Read32(Memory::Read32(g) + uint32_t(current) * 16);
            for (uint32_t node = Memory::Read32(g + kGroupLayouts); TeamUiInRam(node) && node != g + kGroupLayouts;
                 node = Memory::Read32(node)) {
                const uint32_t layout = Memory::Read32(node + 8);
                if (!TeamUiInRam(layout)) continue;
                TeamUiCall(ctx, saved, Memory::Read32(Memory::Read32(layout) + kLayoutUnbind), layout, transform,
                           Memory::Read8(g + kGroupRecursive));
            }
            Memory::Write32(g + kGroupCurrent, 0xFFFFFFFFu);  // none: the next play binds anew
        }
        Memory::Write8(g + kGroupActive, 0);
    }
    const Teams::Colour& c = Teams::ColourByIndex(colour);
    const auto pane = [&](uint32_t name) { return TeamUiCall(ctx, saved, kGetPaneByName, control + kLayout, name); };
    const auto show = [&](uint32_t p, bool on, uint32_t alpha) {
        if (!TeamUiInRam(p)) return;
        Memory::Write8(p + kPaneFlag, uint8_t(on ? (Memory::Read8(p + kPaneFlag) | 1u) : (Memory::Read8(p + kPaneFlag) & 0xFEu)));
        Memory::Write8(p + kPaneAlpha, uint8_t(alpha));
    };
    const auto paint = [&](uint32_t p) {
        if (!TeamUiInRam(p)) return;
        TeamUiTint(ctx, saved, p, c, 0, 0, 0);
        TeamUiTint(ctx, saved, p, c, 1, 1, 255);
    };
    const uint32_t gold = pane(kGoldPane), barNull = pane(kPlayerBarNull), bar = pane(kPlayerBarPane), team = pane(kAwardTeamPane);
    show(gold, local, 255);
    show(barNull, true, local ? 255 : 0);
    show(team, !local, local ? 0 : 200);
    paint(local ? bar : team);
    *ctx = saved;
}
} // namespace

// CtrlRaceNameBalloon::UpdateInfo(this, playerId), after the game's: the name in its team's colour.
// Not a wrapper of its own: netplay.cpp's wrapper of UpdateInfo (online names) calls this after the
// game's function, with UpdateInfo's arguments (the runtime keeps one native an address; this one's
// was ignored, so team VS name tags lost their colours in online builds).
void TeamUiBalloonTint(CpuContext* ctx, uint32_t balloon, uint32_t player) {
    if (!Teams::Active()) return;
    const uint32_t team = Teams::TeamOf(player);
    if (team >= Teams::kMaxTeams) return;
    const Teams::Colour& c = Teams::ColourOf(team);
    const CpuContext saved = *ctx;
    const uint32_t name = TeamUiCall(ctx, saved, kGetPaneByName, balloon + kLayout, kCharaName);
    if (TeamUiInRam(name)) {
        Memory::Write8(name + kTextColour + 0, c.r);  // color1[0], top
        Memory::Write8(name + kTextColour + 1, c.g);
        Memory::Write8(name + kTextColour + 2, c.b);
        Memory::Write8(name + kTextColour + 3, 255);
        Memory::Write8(name + kTextColour + 4, c.r);  // color1[1], bottom
        Memory::Write8(name + kTextColour + 5, c.g);
        Memory::Write8(name + kTextColour + 6, c.b);
        Memory::Write8(name + kTextColour + 7, 255);
        // The text material's TEV colour 1 to white, as RR does, so the vertex colour shows.
        const uint32_t material = TeamUiCall(ctx, saved, Memory::Read32(Memory::Read32(name) + kGetMaterial), name);
        if (TeamUiInRam(material)) {
            for (uint32_t k = 0; k < 3; ++k) Memory::Write16(material + kTevColours + 8 + k * 2, 255);
        }
    }
    *ctx = saved;
}

namespace {
bool gInMapMarker = false;  // game thread only
MKW_SAVE_STATE(gInMapMarker);
}
void RaceLaps_ClampLapCounterFrame(CpuContext* ctx);

// AnimationGroup::PlayAnimationAtFrameAndDisable(group, id, frame)
extern "C" void TeamUi_PlayAnimationAndDisable_8063cb20(CpuContext* ctx) {
    if (gInMapMarker) {
        Memory::Write8(ctx->gpr[3] + 0x35, 0);  // isActive = false
        return;
    }
    RaceLaps_ClampLapCounterFrame(ctx);  // race_laps.cpp: the HUD lap counter past 9 laps
    MKW_GUEST_NEXT(8063CB20)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8063CB20, TeamUi_PlayAnimationAndDisable_8063cb20, "TeamUi_PlayAnimationAndDisable_8063cb20");

// CtrlRace2DMapCharacter::InitSelf(this) and ::CalculatePosition(this, pos, dest, r6)
extern "C" void TeamUi_MapCharacterInit_807eaecc(CpuContext* ctx) {
    gInMapMarker = Teams::Active();
    MKW_GUEST_NEXT(807EAECC)(ctx);
    gInMapMarker = false;
}
REGISTER_NATIVE_WRAPPER_AS(0x807EAECC, TeamUi_MapCharacterInit_807eaecc, "TeamUi_MapCharacterInit_807eaecc");

// A marker's depth on the map is "racers - 0.1 x place" (plus a little for a human), so the leader
// lies over the others. The 2D screen cuts off what is closer than its near plane: at 1024 racers
// every head still fits, at 2048 (depths 1843 to 2048) none did and the map stayed empty. Past 12
// racers the places share the depths of a 12-racer race.
void TeamUiMapDepth(uint32_t marker) {
    const uint32_t scenario = Memory::Read32(0x809BD728), raceinfo = Memory::Read32(0x809BD730);
    const uint32_t pane = Memory::Read32(marker + 0x198);
    if (!TeamUiInRam(scenario) || !TeamUiInRam(raceinfo) || !TeamUiInRam(pane)) return;
    const uint32_t racers = WideBytes::Read(scenario + 0x24);
    if (racers <= 12) return;
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    if (!TeamUiInRam(players)) return;
    const uint32_t player = Memory::Read32(players + 4 * WideBytes::Read(marker + kMapPlayer));
    if (!TeamUiInRam(player)) return;
    const float place = float(WideBytes::Read(player + 0x20)), count = float(racers);
    const float shift = (12.0f - 1.2f * place / count) - (count - 0.1f * place);
    Memory::WriteFloat32(pane + kPaneTransZ, Memory::ReadFloat32(pane + kPaneTransZ) + shift);
    Memory::WriteFloat32(marker + 0x7C, Memory::ReadFloat32(marker + 0x7C) + shift);
}
extern "C" void TeamUi_MapCharacterPosition_807eb3cc(CpuContext* ctx) {
    const uint32_t marker = ctx->gpr[3];
    gInMapMarker = Teams::Active();
    {
        const RaceDisplay::MapMarker shown(ctx, marker, WideBytes::Read(marker + kMapPlayer));  // the racer filmed
        MKW_GUEST_NEXT(807EB3CC)(ctx);
    }
    gInMapMarker = false;
    TeamUiMapDepth(marker);
}
REGISTER_NATIVE_WRAPPER_AS(0x807EB3CC, TeamUi_MapCharacterPosition_807eb3cc, "TeamUi_MapCharacterPosition_807eb3cc");

// MKW100_MAP_TRACE (tests): a few minimap markers' state every 600 updates (hidden flag +0x80, the
// root and character panes' visibility and alpha), to see why markers do not show.
void TeamUiMapTrace(uint32_t marker) {
    static const bool on = std::getenv("MKW100_MAP_TRACE") != nullptr;
    if (!on) return;
    static uint32_t calls = 0, markers = 0;
    const uint32_t player = WideBytes::Read(marker + kMapPlayer);
    if (player == 0) ++calls;
    if (calls % 600 != 1 || (player != 0 && player != 1 && player != 11 && player != 12 && player != 300 && player != 1500))
        return;
    if (player == 0) markers = 0;
    ++markers;
    const uint32_t root = Memory::Read32(marker + kRootPane);
    const uint32_t chara = Memory::Read32(marker + kMapChara);
    RT_LOGF("map-trace", "update %u: marker 0x%08X player %u hidden %u root 0x%08X flag 0x%02X alpha %u chara 0x%08X flag 0x%02X alpha %u\n",
            calls, marker, player, Memory::Read8(marker + 0x80), root, TeamUiInRam(root) ? Memory::Read8(root + kPaneFlag) : 0,
            TeamUiInRam(root) ? Memory::Read8(root + kPaneAlpha) : 0, chara, TeamUiInRam(chara) ? Memory::Read8(chara + kPaneFlag) : 0,
            TeamUiInRam(chara) ? Memory::Read8(chara + kPaneAlpha) : 0);
}

// CtrlRace2DMap::OnUpdate(this): F10 "Show the minimap" off hides the whole map with its markers (UIControl +0x80, any value but 0, also
// stops the drawing of what is in it). The game itself only writes 0 or 1 there, so a 2 is ours to take back.
extern "C" void TeamUi_MapUpdate_807eab3c(CpuContext* ctx) {
    const uint32_t hidden = ctx->gpr[3] + kMarkerHidden;
    if (!LocalVs::ShowMinimap()) Memory::Write8(hidden, 2);
    else if (Memory::Read8(hidden) == 2) Memory::Write8(hidden, 0);
    MKW_GUEST_NEXT(807EAB3C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807EAB3C, TeamUi_MapUpdate_807eab3c, "TeamUi_MapUpdate_807eab3c");

// CtrlRace2DMapCharacter::OnUpdate(this)
extern "C" void TeamUi_MapCharacterUpdate_807eb250(CpuContext* ctx) {
    const uint32_t marker = ctx->gpr[3];
    if (Knockout::Gone(WideBytes::Read(marker + kMapPlayer))) {  // knocked out: off the map too
        Memory::Write8(marker + kMarkerHidden, 1);
        return;
    }
    MKW_GUEST_NEXT(807EB250)(ctx);
    TeamUiMapTrace(marker);
    if (!Teams::Active()) return;
    const uint32_t player = WideBytes::Read(marker + kMapPlayer);
    const uint32_t team = Teams::TeamOf(player);
    if (team >= Teams::kMaxTeams) return;
    // The local players' teams only (every one of them in split screen), so they stand out.
    bool local = false;
    for (uint32_t p = 0, humans = std::min<uint32_t>(std::max<uint32_t>(LocalVs::LocalPlayers(), 1), 4); p < humans; ++p)
        local = local || team == Teams::TeamOf(p);
    // With skins of their own (rivals.h) the heads no longer say who is on which side: every team shows its colour then.
    const bool all = BaseSkins::SkinsChosen();
    if (!local && !all) return;
    const Teams::Colour& c = Teams::ColourOf(team);
    const CpuContext saved = *ctx;
    TeamUiCall(ctx, saved, kSetPaneVisibility, marker, kShadow0, 1);
    TeamUiCall(ctx, saved, kSetPaneVisibility, marker, kShadow1, 1);
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t pane = Memory::Read32(marker + kMapChara + 4 * i);
        if (!TeamUiInRam(pane)) continue;
        Memory::Write8(pane + kPaneAlpha, 255);
        if (i > 0) TeamUiTint(ctx, saved, pane, c, 0, 1, 255);
    }
    if (!all || player < std::max<uint32_t>(LocalVs::LocalPlayers(), 1)) {
        Memory::Write32(marker + kZIndex, 20);  // over the other markers
        const uint32_t root = Memory::Read32(marker + kRootPane);
        if (TeamUiInRam(root)) Memory::WriteFloat32(root + kPaneTransZ, 20.0f);
    }
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x807EB250, TeamUi_MapCharacterUpdate_807eb250, "TeamUi_MapCharacterUpdate_807eb250");

// AnimationGroup::PlayAnimationAtFrame(group, id, frame) from the results rows (CtrlRaceResult):
// their colour animation repaints the row every frame over the team tint, so with teams it is
// switched off where the row is loaded and skipped where the row is filled, as Retro Rewind's
// extended teams do (ExtendedTeamSelectMisc.cpp, CtrlRaceResult_InitPatchAnimation /
// CalcSkipAnimation, same call sites).
extern "C" void TeamUi_PlayAnimation_8063c91c(CpuContext* ctx) {
    const uint32_t lr = ctx->lr;
    const bool load = lr == 0x807F4F78 || lr == 0x807F4F90;               // CtrlRaceResult::Load
    const bool fill = lr == 0x807F631C || lr == 0x807F63A8 || lr == 0x807F6414;  // CtrlRaceResult::Fill
    if ((load || fill) && Teams::Active()) {
        Memory::Write8(ctx->gpr[3] + 0x35, 0);  // isActive = false (Load may run before teams are dealt)
        return;
    }
    MKW_GUEST_NEXT(8063C91C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8063C91C, TeamUi_PlayAnimation_8063c91c, "TeamUi_PlayAnimation_8063c91c");

// The pre-race team screen (Pages::VSTeamsView): two CtrlMenuTeamConfirmTeam columns of six rows
// (TeamConfirmBlueRed: a red or blue background, character icon, name), built for six a team.
// In a Team VS series of more than 12 racers it becomes the team settings screen:
//   left column, the settings (Teams::), up/down picks one and left/right changes it;
//   right column, the teams as dealt now, re-dealt on every change ("Red Team (13)" in its colour,
//   "You" on the player's; with more than six teams two share a row).
// Backgrounds and icons are hidden. The teams dealt here are the series' (Teams::DealForMenu).
// Custom per-colour sizes: "Size of" picks a colour and the row below sets its racers.
namespace {

constexpr uint32_t kConfirmTeam = 0x174;     // CtrlMenuTeamConfirmTeam: the column's team (0, 1)
constexpr uint32_t kConfirmRows = 0x178;     // six row controls
constexpr uint32_t kConfirmRowStride = 0x174;
constexpr uint32_t kConfirmRowCount = 6;
constexpr uint32_t kConfirmRowHidden = 0x80; // row: isHidden (InitSelf: 1, then 0 per filled row)
constexpr uint32_t kConfirmVtable = 0x808D37D8;
constexpr uint32_t kSetMessage = 0x8063DCBC; // LayoutUIControl::SetMessage(control, pane, bmg, args)
constexpr uint32_t kGetControllerHolder = 0x805EEE0C;  // ManipulatorManager::GetControllerHolder(0)
constexpr uint32_t kMenuFlags = 0xC10 + 0xB70;    // menu scenario settings modeFlags (bit 2 teams)
constexpr uint32_t kMenuGameMode = 0xC10 + 0xB50; // menu scenario settings gameMode (1 VS)
constexpr uint32_t kScreenNames = ArrayOverflow::kMenuText + 0x2040;  // pane name strings
constexpr uint32_t kMiiNamePane = kScreenNames;           // "mii_name"
constexpr uint32_t kIconPane = kScreenNames + 0x10;       // "chara_icon"
constexpr uint32_t kIconShadowPane = kScreenNames + 0x20; // "chara_icon_sha"
constexpr uint32_t kRedPane = kScreenNames + 0x30;        // "red_null"
constexpr uint32_t kBluePane = kScreenNames + 0x40;       // "blue_null"
constexpr uint32_t kSettingSlot = 12;                     // CustomMessages::LabelBmg slots 12..17
constexpr uint32_t kPairSlot = 18;                        // 18, 19: rows holding two teams
constexpr Teams::Colour kWhite{255, 255, 255, "White"};
constexpr Teams::Colour kPicked{255, 225, 60, "Picked"};

enum TeamSetting : uint32_t { kSettingBy, kSettingAmount, kSettingScore, kSettingHits, kSettingColour, kSettingCustomSize,
                              kSettingRows };

uint32_t gScreenColumn[2] = {0, 0};  // left, right; game thread only
uint32_t gScreenPick = 0;
uint32_t gScreenRacers = 0;
uint32_t gScreenCustomColour = 0;  // the colour "Size of" edits
uint32_t gScreenHeld = 0;          // frames left/right has been held (repeat)

// Which settings the screen shows: Team VS (2-12 teams) or battle (red/blue sizes).
enum class TeamScreen { kNone, kVs, kBattle };
TeamScreen gScreenKind = TeamScreen::kNone;

// Rows in use: the custom size row only with custom sizes.
// Battle rows: split (even / custom), red's size (custom only), your team.
enum BattleSetting : uint32_t { kBattleSplit, kBattleRed, kBattleTeam };
uint32_t TeamUiSettingCount() {
    if (gScreenKind == TeamScreen::kBattle) return 3;
    return Teams::CustomSizes() ? kSettingRows : kSettingCustomSize;
}

std::string TeamUiBattleText(uint32_t setting) {
    const uint32_t racers = LocalVs::MenuRacers();
    switch (setting) {
    case kBattleSplit: return std::string("Teams: ") + (Teams::BattleRedSize() ? "Custom sizes" : "Even");
    case kBattleRed:
        return Teams::BattleRedSize() ? "Red racers: " + std::to_string(Teams::BattleRedFor(racers)) : "Red racers: half";
    default: {
        static const char* const kChoice[3] = {"Random", "Red", "Blue"};
        return std::string("Your team: ") + kChoice[Teams::BattleTeamChoice() % 3];
    }
    }
}

void TeamUiBattleChange(uint32_t setting, int step) {
    const uint32_t racers = LocalVs::MenuRacers();
    switch (setting) {
    case kBattleSplit:
        Teams::SetBattleRedSize(Teams::BattleRedSize() ? 0 : (racers + 1) / 2);
        break;
    case kBattleRed:
        if (Teams::BattleRedSize() == 0) Teams::SetBattleRedSize((racers + 1) / 2);
        Teams::SetBattleRedSize(uint32_t(std::clamp(int(Teams::BattleRedFor(racers)) + step, 1, int(racers) - 1)));
        break;
    default:
        Teams::SetBattleTeamChoice((Teams::BattleTeamChoice() + 3 + uint32_t(step)) % 3);
        break;
    }
}

TeamScreen TeamUiScreenKind() {
    const uint32_t rd = Memory::Read32(kRacedata);
    const uint32_t racers = LocalVs::MenuRacers();  // Coin Runners has 12: the game's own screen
    if (rd == 0 || racers <= 12 || (Memory::Read32(rd + kMenuFlags) & 2) == 0) return TeamScreen::kNone;
    const uint32_t mode = Memory::Read32(rd + kMenuGameMode);
    return mode == 1 ? TeamScreen::kVs : mode == 3 ? TeamScreen::kBattle : TeamScreen::kNone;
}
bool TeamUiScreenActive() { return TeamUiScreenKind() != TeamScreen::kNone; }

void TeamUiTextColour(CpuContext* ctx, const CpuContext& saved, uint32_t text, const Teams::Colour& c) {
    for (uint32_t k = 0; k < 2; ++k) {
        Memory::Write8(text + kTextColour + 4 * k + 0, c.r);
        Memory::Write8(text + kTextColour + 4 * k + 1, c.g);
        Memory::Write8(text + kTextColour + 4 * k + 2, c.b);
        Memory::Write8(text + kTextColour + 4 * k + 3, 255);
    }
    const uint32_t material = TeamUiCall(ctx, saved, Memory::Read32(Memory::Read32(text) + kGetMaterial), text);
    if (TeamUiInRam(material)) {
        for (uint32_t k = 0; k < 3; ++k) Memory::Write16(material + kTevColours + 8 + k * 2, 255);
    }
}

uint32_t TeamUiRow(uint32_t column, uint32_t k) { return column + kConfirmRows + k * kConfirmRowStride; }

void TeamUiSetRow(CpuContext* ctx, const CpuContext& saved, uint32_t row, uint32_t bmg, const Teams::Colour& colour) {
    Memory::Write8(row + kConfirmRowHidden, 0);
    for (uint32_t pane : {kIconPane, kIconShadowPane, kRedPane, kBluePane}) TeamUiCall(ctx, saved, kSetPaneVisibility, row, pane, 0);
    *ctx = saved;
    ctx->gpr[3] = row;
    ctx->gpr[4] = kMiiNamePane;
    ctx->gpr[5] = bmg;
    ctx->gpr[6] = 0;  // no message arguments
    InvokeIndirectCpu(kSetMessage, ctx);
    const uint32_t text = TeamUiCall(ctx, saved, kGetPaneByName, row + kLayout, kMiiNamePane);
    if (TeamUiInRam(text)) TeamUiTextColour(ctx, saved, text, colour);
}

std::string TeamUiSettingText(uint32_t setting) {
    switch (setting) {
    case kSettingBy:
        return std::string("Teams by: ") + (Teams::CustomSizes() ? "Custom" : Teams::TeamSize() ? "Size" : "Count");
    case kSettingAmount:
        if (Teams::CustomSizes()) return std::string("Size of: ") + Teams::ColourByIndex(gScreenCustomColour).name;
        if (Teams::TeamSize()) return "Per team: " + std::to_string(Teams::TeamSize());
        return "Teams: " + std::to_string(Teams::Count());
    case kSettingScore:
        return std::string("Score: ") + (Teams::ScoreByAverage() ? "Average" : "Total");
    case kSettingHits:
        return std::string("Team hits: ") + (Teams::TeamHits() ? "On" : "Off");
    case kSettingCustomSize:
        return std::string(Teams::ColourByIndex(gScreenCustomColour).name) + " racers: " +
               std::to_string(Teams::ColourSize(gScreenCustomColour));
    default: {
        if (const uint32_t humans = std::min<uint32_t>(LocalVs::LocalPlayers(), 4); humans > 1) {
            // Each player's colour as a short code, P1 first ("Red Blu Rnd Pnk"); each player
            // changes theirs with their own pad on this row.
            std::string codes;
            for (uint32_t q = 0; q < humans; ++q) {
                const uint32_t c = Teams::PlayerColour(q);
                const std::string name = c < Teams::kMaxTeams ? Teams::ColourByIndex(c).name : "Random";
                codes += (q ? " " : "") + (name == "Random" ? std::string("Rnd") : name == "Purple" ? std::string("Pur")
                          : name == "Pink" ? std::string("Pnk") : name == "Cyan" ? std::string("Cyn") : name == "Green" ? std::string("Grn")
                          : name == "Yellow" ? std::string("Yel") : name == "Orange" ? std::string("Org") : name == "Blue" ? std::string("Blu")
                          : name.substr(0, 3));
            }
            return codes;
        }
        const uint32_t mine = Teams::PlayerColour();
        return std::string("Your colour: ") + (mine < Teams::kMaxTeams ? Teams::ColourByIndex(mine).name : "Random");
    }
    }
}

void TeamUiChange(uint32_t setting, int step) {
    switch (setting) {
    case kSettingBy: {
        const int by = Teams::CustomSizes() ? 2 : Teams::TeamSize() ? 1 : 0;
        const int next = (by + step + 3) % 3;
        Teams::SetCustomSizes(next == 2);
        if (next == 0) Teams::SetTeamSize(0);
        if (next == 1) Teams::SetTeamSize(std::max<uint32_t>(Teams::TeamSize(), 4));
        break;
    }
    case kSettingAmount:
        if (Teams::CustomSizes()) {
            gScreenCustomColour = (gScreenCustomColour + Teams::kMaxTeams + uint32_t(step)) % Teams::kMaxTeams;
            break;
        }
        if (Teams::TeamSize()) Teams::SetTeamSize(uint32_t(std::clamp(int(Teams::TeamSize()) + step, 2, 64)));
        else Teams::SetCount(uint32_t(std::clamp(int(Teams::Count()) + step, 2, int(Teams::kMaxTeams))));
        break;
    case kSettingScore: Teams::SetScoreByAverage(!Teams::ScoreByAverage()); break;
    case kSettingHits: Teams::SetTeamHits(!Teams::TeamHits()); break;
    case kSettingCustomSize:
        Teams::SetColourSize(gScreenCustomColour,
                             uint32_t(std::clamp(int(Teams::ColourSize(gScreenCustomColour)) + step, 0, int(PlayerSlots::kMaxPlayers))));
        break;
    default: {
        // Random, then the 8 colours.
        const int at = Teams::PlayerColour() < Teams::kMaxTeams ? int(Teams::PlayerColour()) + 1 : 0;
        const int next = (at + step + int(Teams::kMaxTeams) + 1) % int(Teams::kMaxTeams + 1);
        Teams::SetPlayerColour(next == 0 ? Teams::kNoTeam : uint32_t(next - 1));
        break;
    }
    }
}

void TeamUiRenderLeft(CpuContext* ctx, const CpuContext& saved, uint32_t column) {
    for (uint32_t k = 0; k < kConfirmRowCount; ++k) {
        const uint32_t row = TeamUiRow(column, k);
        if (k >= TeamUiSettingCount()) { Memory::Write8(row + kConfirmRowHidden, 1); continue; }
        std::string text = gScreenKind == TeamScreen::kBattle ? TeamUiBattleText(k) : TeamUiSettingText(k);
        if (k == gScreenPick) text = "< " + text + " >";
        // The custom size row in its colour, the rest white; the picked one yellow.
        const Teams::Colour& plain = gScreenKind == TeamScreen::kVs && k == kSettingCustomSize
                                         ? Teams::ColourByIndex(gScreenCustomColour) : kWhite;
        TeamUiSetRow(ctx, saved, row, CustomMessages::LabelBmg(kSettingSlot + k, text), k == gScreenPick ? kPicked : plain);
    }
}

void TeamUiRenderBattleRight(CpuContext* ctx, const CpuContext& saved, uint32_t column) {
    const uint32_t racers = LocalVs::MenuRacers();
    const uint32_t red = Teams::BattleRedFor(racers);
    const uint32_t choice = Teams::BattleTeamChoice();
    for (uint32_t k = 0; k < kConfirmRowCount; ++k) {
        const uint32_t row = TeamUiRow(column, k);
        if (k >= 2) { Memory::Write8(row + kConfirmRowHidden, 1); continue; }
        const uint32_t colour = k == 0 ? 0 : 4;  // Red, Blue in the colour table
        std::string label = std::string(k == 0 ? "Red" : "Blue") + " Team (" + std::to_string(k == 0 ? red : racers - red) + ")";
        if (choice == k + 1) label += " You";
        TeamUiSetRow(ctx, saved, row, CustomMessages::TeamLabelBmg(colour, label), Teams::ColourByIndex(colour));
    }
}

void TeamUiRenderRight(CpuContext* ctx, const CpuContext& saved, uint32_t column) {
    if (gScreenKind == TeamScreen::kBattle) {
        TeamUiRenderBattleRight(ctx, saved, column);
        return;
    }
    const uint32_t teams = Teams::InPlay();
    const uint32_t mine = Teams::TeamOf(0);
    const uint32_t humans = std::min<uint32_t>(LocalVs::LocalPlayers(), 4);
    // " You" (1P) or the local players on a team (" P1 P3").
    const auto markers = [&](uint32_t team) {
        if (humans <= 1) return std::string(team == mine ? " You" : "");
        std::string s;
        for (uint32_t p = 0; p < humans; ++p) if (Teams::TeamOf(p) == team) s += " P" + std::to_string(p + 1);
        return s;
    };
    const bool paired = teams > kConfirmRowCount;
    // Listed in the fixed colour order (Red, Orange, ... Magenta), not deal order: a re-deal
    // shuffles which colour each team has, and the list jumped about with every change.
    std::vector<uint32_t> listed(teams);
    for (uint32_t i = 0; i < teams; ++i) listed[i] = i;
    std::sort(listed.begin(), listed.end(), [](uint32_t x, uint32_t y) { return Teams::ColourIndexOf(x) < Teams::ColourIndexOf(y); });
    for (uint32_t k = 0; k < kConfirmRowCount; ++k) {
        const uint32_t row = TeamUiRow(column, k);
        const uint32_t at = paired ? 2 * k : k;
        if (at >= teams) { Memory::Write8(row + kConfirmRowHidden, 1); continue; }
        const uint32_t a = listed[at];
        if (!paired) {
            const Teams::Colour& colour = Teams::ColourOf(a);
            std::string label = std::string(colour.name) + " Team (" + std::to_string(Teams::Members(a)) + ")";
            label += markers(a);
            TeamUiSetRow(ctx, saved, row, CustomMessages::TeamLabelBmg(Teams::ColourIndexOf(a), label), colour);
            continue;
        }
        // Two teams a row, white; the player's team marked with "*".
        std::string label;
        for (uint32_t n = at; n < at + 2 && n < teams; ++n) {
            const uint32_t b = listed[n];
            if (n > at) label += "  ";
            label += std::string(Teams::ColourOf(b).name) + " " + std::to_string(Teams::Members(b)) + markers(b);
        }
        const uint32_t slot = k < 2 ? kPairSlot + k : Teams::ColourIndexOf(a);  // 4 rows at most: 2 free slots + colour slots
        const uint32_t bmg = k < 2 ? CustomMessages::LabelBmg(slot, label) : CustomMessages::TeamLabelBmg(slot, label);
        TeamUiSetRow(ctx, saved, row, bmg, kWhite);
    }
}

void TeamUiRenderColumn(CpuContext* ctx, const CpuContext& saved, uint32_t column) {
    if (column == 0) return;
    if (Memory::Read32(column + kConfirmTeam) == 0) TeamUiRenderLeft(ctx, saved, column);
    else TeamUiRenderRight(ctx, saved, column);
}

} // namespace

// CtrlMenuTeamConfirmTeam::InitSelf(this)
extern "C" void TeamUi_ConfirmTeamInit_807e9f5c(CpuContext* ctx) {
    const uint32_t column = ctx->gpr[3];
    MKW_GUEST_NEXT(807E9F5C)(ctx);
    if (!TeamUiScreenActive()) return;
    static bool named = false;
    if (!named) {
        named = true;
        WriteName(kMiiNamePane, "mii_name");
        WriteName(kIconPane, "chara_icon");
        WriteName(kIconShadowPane, "chara_icon_sha");
        WriteName(kRedPane, "red_null");
        WriteName(kBluePane, "blue_null");
    }
    gScreenKind = TeamUiScreenKind();
    gScreenRacers = LocalVs::MenuRacers();
    if (gScreenKind == TeamScreen::kVs) Teams::DealForMenu(gScreenRacers);
    const uint32_t side = Memory::Read32(column + kConfirmTeam) == 0 ? 0 : 1;
    gScreenColumn[side] = column;
    if (side == 0) gScreenPick = 0;
    const CpuContext saved = *ctx;
    TeamUiRenderColumn(ctx, saved, column);
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x807E9F5C, TeamUi_ConfirmTeamInit_807e9f5c, "TeamUi_ConfirmTeamInit_807e9f5c");

// LayoutUIControl::Update (0x8063DB00, every control every frame): on the left settings column,
// up/down picks a setting and left/right changes it; both columns are redrawn after a change.
extern "C" void TeamUi_ControlUpdate_8063db00(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3];
    {
        const RaceDisplay::ItemWarning warning(control);  // none for another racer
        MKW_GUEST_NEXT(8063DB00)(ctx);
    }
    HudSpeedometerUpdate(ctx, control);  // hud_speedometer.cpp: our HUD speedometers
    for (const auto& row : g_awardRowTints) {  // the ceremony's team rows
        if (row.control != control || Memory::Read32(control) != row.vtable) continue;
        const CpuContext before = *ctx;
        TeamUiPaintAwardRow(ctx, control, row.colour, row.local);
        *ctx = before;
        break;
    }
    if (control == 0 || control != gScreenColumn[0] || Memory::Read32(control) != kConfirmVtable) return;
    if (!TeamUiScreenActive()) return;
    const CpuContext saved = *ctx;
    const uint32_t holder = TeamUiCall(ctx, saved, kGetControllerHolder, 0);
    *ctx = saved;
    if (!TeamUiInRam(holder)) return;
    const uint32_t now = Memory::Read16(holder + 0x5C), before = Memory::Read16(holder + 0x90);  // UIState actions
    const auto pressed = [&](uint32_t bit) { return (now & bit) != 0 && (before & bit) == 0; };
    bool redraw = false, redeal = false;
    const uint32_t rows = TeamUiSettingCount();
    if (gScreenPick >= rows) gScreenPick = 0;
    // Left/right: once per press; held, the custom size repeats (after ~0.3 s, every 3 frames).
    const bool held = (now & 0x60) != 0;
    gScreenHeld = held ? gScreenHeld + 1 : 0;
    const bool sizeRow = gScreenKind == TeamScreen::kBattle ? gScreenPick == kBattleRed : gScreenPick == kSettingCustomSize;
    const bool repeat = sizeRow && gScreenHeld > 18 && gScreenHeld % 3 == 0;
    // Split screen, colour row: every local player changes their own colour with their own pad.
    const uint32_t humans = gScreenKind == TeamScreen::kVs ? LocalVs::LocalPlayers() : 1;
    const bool padColours = humans > 1 && gScreenPick == kSettingColour;
    if (padColours) {
        for (uint32_t p = 0; p < humans && p < 4; ++p) {
            const uint32_t pad = TeamUiCall(ctx, saved, kGetControllerHolder, p);
            *ctx = saved;
            if (!TeamUiInRam(pad)) continue;
            const uint32_t pn = Memory::Read16(pad + 0x5C), pb = Memory::Read16(pad + 0x90);
            const bool left = (pn & 0x20) && !(pb & 0x20), right = (pn & 0x40) && !(pb & 0x40);
            if (!left && !right) continue;
            const int at = Teams::PlayerColour(p) < Teams::kMaxTeams ? int(Teams::PlayerColour(p)) + 1 : 0;
            const int next = (at + (right ? 1 : -1) + int(Teams::kMaxTeams) + 1) % int(Teams::kMaxTeams + 1);
            Teams::SetPlayerColour(next == 0 ? Teams::kNoTeam : uint32_t(next - 1), p);
            redraw = redeal = true;
        }
    }
    if (pressed(0x8)) { gScreenPick = (gScreenPick + rows - 1) % rows; redraw = true; }
    else if (pressed(0x10)) { gScreenPick = (gScreenPick + 1) % rows; redraw = true; }
    else if (!padColours && (pressed(0x20) || pressed(0x40) || repeat)) {
        const int step = (now & 0x40) != 0 ? 1 : -1;
        redraw = true;
        if (gScreenKind == TeamScreen::kBattle) {
            TeamUiBattleChange(gScreenPick, step);  // counts only: battle teams are dealt at race start
        } else {
            TeamUiChange(gScreenPick, step);
            redeal = gScreenPick != kSettingScore && gScreenPick != kSettingHits &&
                     !(gScreenPick == kSettingAmount && Teams::CustomSizes());
        }
        if (gScreenPick >= TeamUiSettingCount()) gScreenPick = 0;
    }
    if (!redraw) return;
    if (redeal) Teams::DealForMenu(gScreenRacers, true);
    TeamUiRenderColumn(ctx, saved, gScreenColumn[0]);
    TeamUiRenderColumn(ctx, saved, gScreenColumn[1]);
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x8063DB00, TeamUi_ControlUpdate_8063db00, "TeamUi_ControlUpdate_8063db00");

// 2-4 players: the game's own team page (PAGE_MULTIPLAYER_TEAM_SELECT 0x83, red or blue for each
// player) comes before the team screen (0x74). Past 12 racers in Team VS our teams decide, so the
// menus go straight to 0x74 (Pages::Menu::LoadNextPageWithDelayById 0x8083761C, LoadNextPageById
// 0x80837720: page, id). Battle keeps it: its players' red/blue picks still count.
namespace {
constexpr uint32_t kPageMultiTeamSelect = 0x83;
constexpr uint32_t kPageVsTeamsView = 0x74;
} // namespace

// Battle's vehicle page (PAGE_BATTLE_KART_SELECT 0x76) only offers the standard kart and bike. Every
// battle menu section also builds the VS vehicle page (1P: PAGE_KART_SELECT 0x6C; 2-4P:
// PAGE_MULTIPLAYER_KART_SELECT 0x81), and both go on to the drift page, which continues by game mode
// (battle: cup, then stage). Battle is sent there, so players pick any vehicle too; a vehicle without
// team-coloured archives drives in its own colours (local_vs.cpp LocalVs_BattleKartArchive).
namespace {
uint32_t AnyVehiclePage(uint32_t page) {
    if (page != 0x76) return page;
    const uint32_t mgr = Memory::Read32(0x809C1E38);
    const uint32_t section = TeamUiInRam(mgr) ? Memory::Read32(mgr) : 0;
    if (!TeamUiInRam(section)) return page;
    const auto built = [&](uint32_t id) { return Memory::Read32(section + 8 + id * 4) != 0; };
    return built(0x6C) ? 0x6C : built(0x81) ? 0x81 : page;
}
} // namespace

extern "C" void TeamUi_LoadNextPageDelay_8083761c(CpuContext* ctx) {
    ctx->gpr[4] = AnyVehiclePage(ctx->gpr[4]);
    if (ctx->gpr[4] == kPageMultiTeamSelect && TeamUiScreenKind() == TeamScreen::kVs) ctx->gpr[4] = kPageVsTeamsView;
    MKW_GUEST_NEXT(8083761C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8083761C, TeamUi_LoadNextPageDelay_8083761c, "TeamUi_LoadNextPageDelay_8083761c");

extern "C" void TeamUi_LoadNextPage_80837720(CpuContext* ctx) {
    ctx->gpr[4] = AnyVehiclePage(ctx->gpr[4]);
    if (ctx->gpr[4] == kPageMultiTeamSelect && TeamUiScreenKind() == TeamScreen::kVs) ctx->gpr[4] = kPageVsTeamsView;
    MKW_GUEST_NEXT(80837720)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80837720, TeamUi_LoadNextPage_80837720, "TeamUi_LoadNextPage_80837720");

// The battle results (page 0x33; CtrlRaceResultTeam::InitSelf 0x807F69E4) list each team's racers
// in six entries of 0x14 bytes at +0x174: every racer whose Racedata team (+0xCC) is the control's
// (+0x1EC) is added, with no limit, so past 12 racers a team of 60 wrote over the control (its team
// at +0x1EC, then other objects; 120 racers: a jump through a Mii-name pointer). Past 12 racers
// only the team's six shown ones keep their team while InitSelf runs: the local players, then the
// highest battle scores (Raceinfo player +0x22, the value the rows sort by). On the results page
// (0x33) the team total it adds up (+0xB74) is put back to the whole team's.
namespace {
constexpr uint32_t kResultTeamOf = 0x1EC;      // CtrlRaceResultTeam: u32 team
constexpr uint32_t kResultTeamTotal = 0xB74;   // u32, the team's score sum
constexpr uint32_t kResultTeamRows = 6;
constexpr uint32_t kRaceinfo = 0x809BD730;     // Raceinfo*: players at +0xC
constexpr uint32_t kRacedataTeam = 0xCC;       // race scenario player: u32 team
constexpr uint32_t kBattleScore = 0x22;        // RaceinfoPlayer: u16 battle score
constexpr uint32_t kHiddenTeam = 0x7F;
} // namespace

extern "C" void TeamUi_ResultTeamInit_807f69e4(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3];
    const uint32_t rd = Memory::Read32(kRacedata);
    const uint32_t racers = rd == 0 ? 0 : WideBytes::Read(rd + 0x24);
    const uint32_t info = Memory::Read32(kRaceinfo);
    if (racers <= 12 || info == 0) {
        MKW_GUEST_NEXT(807F69E4)(ctx);
        return;
    }
    const uint32_t team = Memory::Read32(control + kResultTeamOf);
    const uint32_t players = Memory::Read32(info + 0xC);
    struct Member { uint32_t racer, score; bool local; };
    std::vector<Member> members;
    uint32_t total = 0;
    for (uint32_t i = 0; i < racers; ++i) {
        const uint32_t slot = rd + MKW100_PlayerSlotOffset(i) + kRaceScenarioPlayers;
        if (Memory::Read32(slot + kRacedataTeam) != team) continue;
        const uint32_t player = Memory::Read32(players + 4 * i);
        const uint32_t score = TeamUiInRam(player) ? Memory::Read16(player + kBattleScore) : 0;
        total += score;
        members.push_back({i, score, Memory::Read32(slot + kPlayerType) == 0});
    }
    std::stable_sort(members.begin(), members.end(), [](const Member& a, const Member& b) {
        return a.local != b.local ? a.local : a.score > b.score;
    });
    std::vector<uint32_t> hidden;
    for (size_t k = kResultTeamRows; k < members.size(); ++k) {
        hidden.push_back(members[k].racer);
        Memory::Write32(rd + MKW100_PlayerSlotOffset(members[k].racer) + kRaceScenarioPlayers + kRacedataTeam, kHiddenTeam);
    }
    MKW_GUEST_NEXT(807F69E4)(ctx);
    for (const uint32_t racer : hidden)
        Memory::Write32(rd + MKW100_PlayerSlotOffset(racer) + kRaceScenarioPlayers + kRacedataTeam, team);
    // Only the battle results page (0x33) sums a team total; on the totals page (0x34) the field stays
    // 0, and a total written there kept that page waiting forever once racers had scored.
    const uint32_t pageId = Memory::Read32(Memory::Read32(Memory::Read32(control + 0x64) + 0xC) + 0x4);
    if (pageId == 0x33) Memory::Write32(control + kResultTeamTotal, total);
}
REGISTER_NATIVE_WRAPPER_AS(0x807F69E4, TeamUi_ResultTeamInit_807f69e4, "TeamUi_ResultTeamInit_807f69e4");

