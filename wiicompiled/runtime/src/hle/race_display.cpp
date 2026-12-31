// mkw100: see race_display.h.
//
// The parts of the race display ask CtrlRaceBase::GetPlayerId (0x807EC7F8) whose they are, every frame: the position counter, the item
// window, the lap counter. The clock has its own, CtrlRaceTime::GetPlayerId (0x807F7E80). In a race of one's own both give the local
// player of the control's screen; here they give the racer the camera films. The game's own way to follow another racer
// (Pages::RaceHUD::ChangeFocusedPlayer 0x80856B74, for watchers online) also moves the camera, the sound and the driver models, goes
// to the first 12 racers only and needs a camera a racer (docs/mkw100/netplay.md): not used.
//
// Ids past 255: the `wtrunc` lines "display" of array-sites.txt (base game; a pack has fewer racers).

#include "hle/race_display.h"

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/tv_camera.h"
#include "memory.h"
#include "runtime_log.h"
#include "save_state.h"
#include "settings_menu.h"
#include "race_recorder.h"
#include "runtime_config.h"
#include "video_caption.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>

namespace {

constexpr uint32_t kDisplayRacedata = 0x809BD728, kDisplayRaceinfo = 0x809BD730;
constexpr uint32_t kDisplaySections = 0x809C1E38;      // SectionMgr*: the section +0
constexpr uint32_t kDisplayPaused = 0x38B;             // Section: u8 paused
constexpr uint32_t kDisplayHudSlot = 0x190;            // CtrlRaceBase: u8 screen
constexpr uint32_t kDisplayClockSlot = 0x1A8;          // CtrlRaceTime: u8 screen
constexpr uint32_t kDisplayHidden = 0x80;              // LayoutUIControl: u8
constexpr uint32_t kDisplayPlayerType = 0x10;          // a racer in Racedata: 0 the local player, 1 the computer
constexpr uint32_t kDisplayAnimator = 0x98;            // UIAnimator: AnimationGroup* (the first is the counter's place)
constexpr uint32_t kDisplayPlayAtFrame = 0x8063CB20;   // AnimationGroup::PlayAnimationAtFrameAndDisable(group, id, frame)
constexpr uint32_t kDisplayWarningUpdate = 0x807F22BC; // CtrlRaceItemBalloon::OnUpdate, in its vtable at +0x1C

// CtrlRaceItemWindow: the item in the window (0x14: none). OnUpdate asks for its racer once, returning to:
constexpr uint32_t kDisplayWindowItem = 0x198, kDisplayNoItem = 0x14, kDisplayWindowAsks = 0x807EEFA4;
// CtrlRaceTime: 3 while a lap's time flashes (its frames at +0x1BC, over at 180), and the lap it last showed. Its first question returns to:
constexpr uint32_t kDisplayClockState = 0x1B8, kDisplayClockFrames = 0x1BC, kDisplayClockLap = 0x1C0, kDisplayClockAsks = 0x807F7EDC;
constexpr uint32_t kDisplayLapFlashes = 3, kDisplayFlashOver = 180;

// CtrlRace2DMapCharacter: the arrow's pane; its material (vtable +0x68) has two s16 RGBA colours at +0x10.
constexpr uint32_t kDisplayMapArrow = 0x1C4, kDisplayGetMaterial = 0x68, kDisplayColours = 0x10;

// Whose a control was at its last update.
struct DisplayOwner { uint32_t control = 0, raceinfo = 0, racer = 0; };
DisplayOwner g_displayWindow, g_displayClock;
int g_displayPlace = -1;               // the racer filmed at the position counter's last update
struct DisplayMap { uint32_t raceinfo = 0, own = 0, coloured = 0; } g_displayMap;  // the player's marker; the one with its arrow's colour

uint32_t g_displayHiddenCounter = 0;    // the position counter hidden for the label

// The label.
constexpr std::array<std::string_view, RaceDisplay::kLabels> kDisplayLabelWords{{"with", "instead", "off"}};
constexpr std::array<const char*, RaceDisplay::kLabels> kDisplayLabelNames{{"Next to the place", "In place of the place", "Not at all"}};
std::atomic<int> g_displayLabel{RaceDisplay::kLabelWith};
bool g_displayLabelGiven = false;       // on the command line
VideoCaption::View g_displayView;       // game thread: what the label says now, empty for none
MKW_SAVE_STATE(g_displayWindow, g_displayClock, g_displayPlace, g_displayHiddenCounter, g_displayView, g_displayMap);
std::mutex g_displayTextMutex;
VideoCaption::View g_displayText;       // the same, for the thread that draws
std::atomic<bool> g_displayLeft{false};   // RaceLeft; the race goes on for a few steps while the screen fades
std::atomic<uint32_t> g_displaySteps{0};  // counts up while the race runs

int DisplayLabelByWord(std::string_view word) {
    const auto it = std::find(kDisplayLabelWords.begin(), kDisplayLabelWords.end(), word);
    return it == kDisplayLabelWords.end() ? -1 : int(it - kDisplayLabelWords.begin());
}

std::string DisplayOrdinal(uint32_t place) {  // 1st, 2nd, 3rd, 4th, 11th, 21st
    const uint32_t last = place % 10;
    const bool teen = place / 10 % 10 == 1;
    return std::to_string(place) + (teen ? "th" : last == 1 ? "st" : last == 2 ? "nd" : last == 3 ? "rd" : "th");
}

bool DisplayRam(uint32_t a) { return (a >= 0x80000000u && a < Memory::kMem2CachedEnd) || Memory::IsObjectRam(a); }

// The same control in the same race has another racer than last time.
bool DisplayChanged(DisplayOwner& last, uint32_t control, uint32_t racer) {
    const DisplayOwner now{control, Memory::Read32(kDisplayRaceinfo), racer};
    const bool changed = last.control == now.control && last.raceinfo == now.raceinfo && last.racer != racer;
    last = now;
    return changed;
}

uint32_t DisplayRacer(uint32_t racer) {  // RaceinfoPlayer*, or 0
    const uint32_t raceinfo = Memory::Read32(kDisplayRaceinfo);
    const uint32_t players = DisplayRam(raceinfo) ? Memory::Read32(raceinfo + 0xC) : 0;
    const uint32_t player = DisplayRam(players) ? Memory::Read32(players + 4 * racer) : 0;
    return DisplayRam(player) ? player : 0;
}

uint32_t DisplayMaterial(CpuContext* ctx, uint32_t marker) {  // of the marker's arrow
    const uint32_t pane = Memory::Read32(marker + kDisplayMapArrow);
    if (!DisplayRam(pane)) return 0;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = pane;
    InvokeIndirectCpu(Memory::Read32(Memory::Read32(pane) + kDisplayGetMaterial), ctx);
    const uint32_t material = ctx->gpr[3];
    *ctx = saved;
    return DisplayRam(material) ? material : 0;
}

} // namespace

// u8 CtrlRaceBase::GetPlayerId(this)
extern "C" void RaceDisplay_PlayerId_807ec7f8(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3], asks = ctx->lr;
    const int shown = Memory::Read8(control + kDisplayHudSlot) == 0 ? TvCamera::Shown() : -1;
    if (shown >= 0) ctx->gpr[3] = uint32_t(shown); else MKW_GUEST_NEXT(807EC7F8)(ctx);
    // Another racer's item: drawn afresh, also when it is the same one (the last racer's roulette may have been in the window).
    if (asks == kDisplayWindowAsks && DisplayChanged(g_displayWindow, control, ctx->gpr[3])) Memory::Write32(control + kDisplayWindowItem, kDisplayNoItem);
}
REGISTER_NATIVE_WRAPPER_AS(0x807EC7F8, RaceDisplay_PlayerId_807ec7f8, "RaceDisplay_PlayerId_807ec7f8");

// u8 CtrlRaceTime::GetPlayerId(this)
extern "C" void RaceDisplay_ClockPlayerId_807f7e80(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3], asks = ctx->lr;
    const int shown = Memory::Read8(control + kDisplayClockSlot) == 0 ? TvCamera::Shown() : -1;
    if (shown >= 0) ctx->gpr[3] = uint32_t(shown); else MKW_GUEST_NEXT(807F7E80)(ctx);
    if (asks != kDisplayClockAsks || !DisplayChanged(g_displayClock, control, ctx->gpr[3])) return;
    // Another racer: being in another lap is no lap just done, and the last racer's lap time is over.
    if (const uint32_t player = DisplayRacer(ctx->gpr[3])) Memory::Write32(control + kDisplayClockLap, Memory::Read8(player + 0x26));
    if (Memory::Read32(control + kDisplayClockState) == kDisplayLapFlashes) Memory::Write32(control + kDisplayClockFrames, kDisplayFlashOver);
}
REGISTER_NATIVE_WRAPPER_AS(0x807F7E80, RaceDisplay_ClockPlayerId_807f7e80, "RaceDisplay_ClockPlayerId_807f7e80");

uint32_t RaceDisplay::ClockControl() {
    return g_displayClock.raceinfo != 0 && g_displayClock.raceinfo == Memory::Read32(kDisplayRaceinfo) ? g_displayClock.control : 0;
}

void RaceDisplay::PlaceCounter(CpuContext* ctx, uint32_t control, uint32_t ownRacer) {
    if (Memory::Read8(control + kDisplayHudSlot) != 0) return;
    if (g_displayHiddenCounter == control) Memory::Write8(control + kDisplayHidden, 0);  // HidePlaceCounter hides it again
    g_displayHiddenCounter = 0;
    const int shown = TvCamera::Shown();
    if (shown == g_displayPlace) return;
    g_displayPlace = shown;
    const uint32_t racer = shown >= 0 ? uint32_t(shown) : ownRacer;
    if (Memory::Read32(control + 0x19C) == racer) return;  // CtrlRaceRankNum: u32 racer, place at +0x198
    const uint32_t player = DisplayRacer(racer), group = Memory::Read32(control + kDisplayAnimator);
    const uint32_t place = player != 0 ? WideBytes::Read(player + 0x20) : 0;
    if (place == 0 || !DisplayRam(group)) return;
    WideBytes::Write(control + 0x198, place);
    const CpuContext saved = *ctx;
    ctx->gpr[3] = group;
    ctx->gpr[4] = 0;
    ctx->fpr[1].d = double(std::min<uint32_t>(place, 12) - 1);  // past 12th the counter stays on its last picture (rank_icons.cpp)
    InvokeIndirectCpu(kDisplayPlayAtFrame, ctx);
    *ctx = saved;
}

bool RaceDisplay::HidePlaceCounter(uint32_t control) {
    if (Memory::Read8(control + kDisplayHudSlot) != 0 || g_displayView.line.empty() || !g_displayView.large) return false;
    Memory::Write8(control + kDisplayHidden, 1);
    g_displayHiddenCounter = control;
    return true;
}

bool RaceDisplay::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--race-view-label=";
    if (!arg.starts_with(kStart)) return false;
    const int label = DisplayLabelByWord(arg.substr(kStart.size()));
    if (label < 0) throw std::invalid_argument("--race-view-label expects with, instead or off");
    g_displayLabel = label;
    g_displayLabelGiven = true;
    return true;
}

void RaceDisplay::SetLabelFromConfig(std::string_view word) {
    if (!g_displayLabelGiven) g_displayLabel = std::max(DisplayLabelByWord(word), int(kLabelWith));
}

// Where the camera is, by the racer it films: for the leader the place that racer really has. Another one is 1st up to a second before
// the camera changes over, and once the winner is in it goes on to the best one still driving. Not once the race is over: it would cover the results.
void RaceDisplay::RaceLeft() { g_displayLeft = true; }
bool RaceDisplay::Left() { return g_displayLeft; }

void RaceDisplay::RaceFrame(uint32_t raceinfo) {
    if (Memory::Read32(raceinfo + 0x28) < 2) g_displayLeft = false;
    VideoCaption::View view;
    const int shown = TvCamera::Shown(), label = g_displayLabel;
    const uint32_t player = shown > 0 && label != kLabelOff && Memory::Read32(raceinfo + 0x28) != 4 ? DisplayRacer(uint32_t(shown)) : 0;
    if (player != 0) {
        const TvCamera::Filming films = TvCamera::Films();
        const std::string place = DisplayOrdinal(WideBytes::Read(player + 0x20)) + " place";
        view.large = label == kLabelInstead;
        if (films.who == TvCamera::kCrowd) {
            view.line = films.tv ? "TV: crowd view" : "Crowd view";
            if (view.large) view.below = place;  // the counter would say it
        } else {
            view.line = (films.tv ? "TV: " : "") + place + " view";
            const uint32_t ranking = Memory::Read32(raceinfo + 0x18);
            const uint32_t winner = DisplayRam(ranking) ? DisplayRacer(WideBytes::Read(ranking)) : 0;
            if (winner != 0 && (Memory::Read32(winner + 0x38) & 2) != 0) view.below = "The winner has finished";
        }
    }
    ++g_displaySteps;
    RaceRecorder::CaptionView(view);
    g_displayView = view;
    std::lock_guard lock(g_displayTextMutex);
    if (!(g_displayText == view)) g_displayText = view;
}

void RaceDisplay::DrawHud() {
    static uint32_t last = 0;
    static double since = 0;
    const uint32_t steps = g_displaySteps;
    const double now = ImGui::GetTime();
    if (steps != last) { last = steps; since = now; }
    VideoCaption::View view;
    {
        std::lock_guard lock(g_displayTextMutex);
        view = g_displayText;
    }
    if (view.line.empty() || g_displayLeft || now - since > 3.0) return;  // no race, or it stands still
    const VideoCaption::ViewPlace place = VideoCaption::PlaceOf(view);
    const ImGuiViewport* const screen = ImGui::GetMainViewport();
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    const auto draw = [&](const std::string& line, float share, float top, ImU32 colour) {
        if (line.empty()) return;
        const float size = screen->Size.y * share, edge = std::max(size / 14.0f, 1.0f);
        const ImVec2 at(screen->Pos.x + screen->Size.x * place.left, screen->Pos.y + screen->Size.y * top);
        for (int dx = -1; dx <= 1; ++dx) for (int dy = -1; dy <= 1; ++dy) {
            if (dx != 0 || dy != 0) list->AddText(ImGui::GetFont(), size, ImVec2(at.x + edge * float(dx), at.y + edge * float(dy)), IM_COL32(15, 15, 30, 235), line.c_str());
        }
        list->AddText(ImGui::GetFont(), size, at, colour, line.c_str());
    };
    draw(view.line, place.size, place.top, IM_COL32(255, 225, 60, 255));
    draw(view.below, place.belowSize, place.belowTop, IM_COL32(235, 235, 235, 255));
}

namespace {
void DisplaySetLabel(int label) {
    g_displayLabel = label;
    RuntimeConfigFile::WriteSetting("local_vs", "view_label", RuntimeConfigFile::FormatString(kDisplayLabelWords[size_t(label)]));
}
} // namespace

void RaceDisplay::DrawSetting() {
    int label = g_displayLabel;
    ImGui::SetNextItemWidth(260);
    if (ImGui::Combo("Say whose view it is", &label, kDisplayLabelNames.data(), int(kDisplayLabelNames.size()))) DisplaySetLabel(label);
}

void RaceDisplay::BindSettings() {
    SettingsMenu::Bind("local_vs.view_label", {.get = [] { return int(g_displayLabel); }, .set = DisplaySetLabel, .high = kLabels - 1});
}

RaceDisplay::MapMarker::MapMarker(CpuContext* ctx, uint32_t marker, uint32_t racer) {
    const uint32_t raceinfo = Memory::Read32(kDisplayRaceinfo);
    if (g_displayMap.raceinfo != raceinfo) g_displayMap = {raceinfo, 0, 0};
    if (racer == 0) g_displayMap.own = marker;
    const int shown = TvCamera::Shown();
    if (shown <= 0 || (racer != 0 && racer != uint32_t(shown))) return;
    const uint32_t racedata = Memory::Read32(kDisplayRacedata);
    if (!DisplayRam(racedata)) return;
    // The marker's look goes by its racer's type in Racedata: the local player's has the arrow and lies over the others.
    m_type = PlayerSlots::PlayerAddress(racedata, racedata + PlayerSlots::kScenarioOffsets[0], racer) + kDisplayPlayerType;
    m_was = Memory::Read32(m_type);
    Memory::Write32(m_type, racer == 0 ? 1 : 0);
    // Only the local player's arrow got a colour when the map was made.
    if (racer == 0 || g_displayMap.own == 0 || g_displayMap.coloured == marker) return;
    g_displayMap.coloured = marker;
    const uint32_t from = DisplayMaterial(ctx, g_displayMap.own), to = DisplayMaterial(ctx, marker);
    if (from == 0 || to == 0) return;
    for (uint32_t i = 0; i < 16; i += 4) Memory::Write32(to + kDisplayColours + i, Memory::Read32(from + kDisplayColours + i));
}

RaceDisplay::MapMarker::~MapMarker() {
    if (m_type != 0) Memory::Write32(m_type, m_was);
}

// The warning's update has a branch of its own for a paused game: the warning goes away, and stays away until the next shell.
RaceDisplay::ItemWarning::ItemWarning(uint32_t control) {
    if (TvCamera::Shown() <= 0 || !DisplayRam(control)) return;
    const uint32_t vtable = Memory::Read32(control), sections = Memory::Read32(kDisplaySections);
    if (!DisplayRam(vtable) || Memory::Read32(vtable + 0x1C) != kDisplayWarningUpdate) return;
    const uint32_t section = DisplayRam(sections) ? Memory::Read32(sections) : 0;
    if (!DisplayRam(section)) return;
    m_control = control;
    m_paused = section + kDisplayPaused;
    m_was = Memory::Read8(m_paused);
    Memory::Write8(m_paused, 1);
}

RaceDisplay::ItemWarning::~ItemWarning() {
    if (m_control == 0) return;
    Memory::Write8(m_paused, m_was);
    Memory::Write8(m_control + kDisplayHidden, 1);
}

// Effects::Player::UpdateInkEffect(this): the Blooper's ink on the screen (+0x2AC, only the local player has it) starts when the kart of
// its Kart::Link (+0x118) is inked, thicker the better its racer (+0x12E) is placed. While another racer is filmed: that one's.
extern "C" void RaceDisplay_Ink_8069fcf0(CpuContext* ctx) {
    const uint32_t effects = ctx->gpr[3];
    const int shown = TvCamera::Shown();
    if (shown <= 0 || Memory::Read32(effects + 0x2AC) == 0 || WideBytes::Read(effects + 0x12E) != 0) {
        MKW_GUEST_NEXT(8069FCF0)(ctx);
        return;
    }
    const uint32_t manager = Memory::Read32(0x809C18F8), karts = DisplayRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    const uint32_t kart = DisplayRam(karts) ? Memory::Read32(karts + 4 * uint32_t(shown)) : 0, was = Memory::Read32(effects + 0x118);
    if (!DisplayRam(kart)) {
        MKW_GUEST_NEXT(8069FCF0)(ctx);
        return;
    }
    const uint8_t before = Memory::Read8(effects + 0x95);
    Memory::Write32(effects + 0x118, kart);
    WideBytes::Write(effects + 0x12E, uint32_t(shown));
    MKW_GUEST_NEXT(8069FCF0)(ctx);
    Memory::Write32(effects + 0x118, was);
    WideBytes::Write(effects + 0x12E, 0);
    if (before == 0 && Memory::Read8(effects + 0x95) != 0) RT_LOGF("race-display", "ink on the screen: racer %d is filmed\n", shown);
}
REGISTER_NATIVE_WRAPPER_AS(0x8069FCF0, RaceDisplay_Ink_8069fcf0, "RaceDisplay_Ink_8069fcf0");

// WipeControl::OnUpdate(this): the screen goes black when the local player's kart falls off the course and is put back
// (Kart state +0x90, -1: no). Not while another racer is filmed. Each part of a split screen has its own control (+0x174 is the part):
// without this the bars of a player knocked out by a fall stay in the picture.
extern "C" void RaceDisplay_RespawnWipe_80651d8c(CpuContext* ctx) {
    uint32_t state = 0;
    const uint32_t screen = Memory::Read32(ctx->gpr[3] + 0x174) & 0xFF;
    if (const int shown = TvCamera::ShownOn(screen); shown >= 0 && uint32_t(shown) != screen) {
        const uint32_t manager = Memory::Read32(0x809C18F8), karts = manager != 0 ? Memory::Read32(manager + 0x20) : 0;
        const uint32_t kart = karts != 0 ? Memory::Read32(karts + 4 * screen) : 0, pointers = kart != 0 ? Memory::Read32(kart) : 0;
        state = pointers != 0 ? Memory::Read32(pointers + 4) : 0;
    }
    if (state == 0) {
        MKW_GUEST_NEXT(80651D8C)(ctx);
        return;
    }
    const uint32_t was = Memory::Read32(state + 0x90);
    static std::array<uint32_t, 4> lasts{0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    uint32_t& last = lasts[screen & 3];
    if (was != last && was != 0xFFFFFFFFu && last == 0xFFFFFFFFu) {
        RT_LOGF("race-display", "race frame %u: the respawn fade of player %u is not shown, another racer is filmed\n",
                Memory::Read32(Memory::Read32(kDisplayRaceinfo) + 0x20), screen + 1);
    }
    last = was;
    Memory::Write32(state + 0x90, 0xFFFFFFFFu);
    MKW_GUEST_NEXT(80651D8C)(ctx);
    Memory::Write32(state + 0x90, was);
}
REGISTER_NATIVE_WRAPPER_AS(0x80651D8C, RaceDisplay_RespawnWipe_80651d8c, "RaceDisplay_RespawnWipe_80651d8c");
