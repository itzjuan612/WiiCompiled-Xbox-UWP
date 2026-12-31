#include "hle/race_studio.h"
#include "save_state.h"
#include "settings_menu.h"

#include "abi_bridge.h"
#include "boot_race.h"
#include "guest_function_imports.h"
#include "hle/knockout.h"
#include "hle/netplay.h"
#include "hle/tv_camera.h"
#include "hle/race_display.h"
#include "memory.h"
#include "runtime_exit.h"
#include "runtime_log.h"
#include "start_grid.h"

#include <SDL3/SDL_scancode.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr uint32_t kStudioRaceinfo = 0x809BD730;     // Raceinfo*: frames at +0x20, stage at +0x28 (2: the race runs)
constexpr uint32_t kStudioItemManager = 0x809C3618;  // Item::Manager*: its Item::Player array at +0x14, racer 0 first
constexpr uint32_t kStudioNet = 0x809C20D8;          // RKNet::Controller*: room type at +0xE8, 0 offline
constexpr uint32_t kStudioGetHolder = 0x805903F4;    // Kart::Link::GetControllerHolder
constexpr uint32_t kStudioSetItem = 0x807BC940;      // Item::PlayerInventory::SetItem(inventory, item, 0)
constexpr uint32_t kStudioRoulette = 0x58;           // Item::Player: nonzero while the slot spins
constexpr uint32_t kStudioInventory = 0x88;
constexpr uint32_t kStudioSlot = 0x8C;
constexpr uint32_t kStudioActions = 0x2C;            // controller holder: this frame's buttons (u16), by what they do
constexpr uint16_t kStudioUse = 0x4;
constexpr uint16_t kStudioLookBack = 0x20;           // RaceCamera::Update reads it (0x805A224C)

enum StudioItem : uint32_t {
    kMushroom = 4, kBobomb = 6, kBlueShell = 7, kLightning = 8, kStar = 9, kGolden = 0xA, kMega = 0xB, kPow = 0xD,
    kBullet = 0xF, kTripleRed = 0x11, kNoItem = 0x14
};
struct StudioChoice { uint32_t id; const char* name; const char* word; uint32_t key; };
constexpr std::array<StudioChoice, 19> kChoices{{
    {kStar, "Star", "star", SDL_SCANCODE_1}, {kMega, "Mega Mushroom", "mega", SDL_SCANCODE_2},
    {kBullet, "Bullet Bill", "bullet", SDL_SCANCODE_3}, {kBobomb, "Bob-omb", "bomb", SDL_SCANCODE_4},
    {kGolden, "Golden Mushroom", "golden", SDL_SCANCODE_5}, {kBlueShell, "Spiny Shell", "blue", SDL_SCANCODE_6},
    {kLightning, "Lightning", "lightning", SDL_SCANCODE_7}, {kTripleRed, "Triple Red Shells", "reds", SDL_SCANCODE_8},
    {kPow, "POW Block", "pow", SDL_SCANCODE_9}, {kMushroom, "Mushroom", "mushroom", 0},
    {5, "Triple Mushrooms", "mushrooms", 0}, {0, "Green Shell", "green", 0}, {0x10, "Triple Green Shells", "greens", 0},
    {1, "Red Shell", "red", 0}, {2, "Banana", "banana", 0}, {0x12, "Triple Bananas", "bananas", 0},
    {3, "Fake Item Box", "fake", 0}, {0xC, "Blooper", "blooper", 0}, {0xE, "Thunder Cloud", "cloud", 0},
}};

enum StudioRepeat : int { kRepeatOff, kRepeatStar, kRepeatMega, kRepeatBullet, kRepeatStarMega, kRepeatTurns, kRepeatStarBombs, kRepeats };
constexpr std::array<const char*, kRepeats> kRepeatNames{{
    "Off", "Star", "Mega Mushroom", "Bullet Bill", "Star and mega in turn", "Star, mega and bullet in turn", "Star, throwing Bob-ombs"}};
constexpr std::array<const char*, kRepeats> kRepeatWords{{"off", "star", "mega", "bullet", "starmega", "turns", "starbombs"}};

// Written by the window and the keys, read by the game.
std::atomic<uint32_t> g_wanted{0};      // an item to give, + 1; 0 none
std::atomic<bool> g_useAtOnce{true};
std::atomic<int> g_repeat{kRepeatOff};
std::atomic<bool> g_lookHeld{false};    // by the key
std::atomic<bool> g_lookOn{false};      // by the box, or a short press of the key
std::atomic<bool> g_lookOften{false};   // now and then
std::atomic<bool> g_lookSkip{false};    // ahead again until the next time of "now and then"
std::atomic<int> g_drives{-1};          // -1: as the race was started (--race-auto)
std::atomic<bool> g_noBumps{false};
std::atomic<bool> g_panel{false};
std::atomic<bool> g_racing{false};      // an offline race runs
std::atomic<bool> g_looksBack{false};   // now

// Now and then: every 12 seconds of the race for 2.5, while the kart drives.
constexpr uint32_t kLookEvery = 720, kLookLong = 150;
constexpr auto kLookPress = std::chrono::milliseconds(350);  // B down for less: on or off; for longer: only while it is down
constexpr uint32_t kBombEvery = 30;
constexpr uint32_t kPressFor = 180;     // frames until the game gives up on using an item

// Game thread.
uint32_t g_pressItem = kNoItem, g_pressLeft = 0;
uint32_t g_turn = 0, g_lastBomb = 0, g_drove = 0, g_lastFrame = 0;
MKW_SAVE_STATE(g_pressItem, g_pressLeft, g_turn, g_lastBomb, g_drove, g_lastFrame);

bool StudioRam(uint32_t address) { return Memory::IsObjectRam(address); }

bool StudioOffline() {
    if (Netplay::Active()) return false;
    const uint32_t net = Memory::Read32(kStudioNet);
    return net == 0 || Memory::Read32(net + 0xE8) == 0;
}

const char* StudioName(uint32_t item) {
    const auto it = std::find_if(kChoices.begin(), kChoices.end(), [&](const StudioChoice& c) { return c.id == item; });
    return it == kChoices.end() ? "?" : it->name;
}

struct StudioState { bool star, mega, bullet, back, ground, drives; };
// What racer `player` (its Item::Player, whose first word are the kart's pointers) is in at the moment.
StudioState StudioLook(uint32_t player) {
    StudioState s{};
    const uint32_t pointers = Memory::Read32(player);
    const uint32_t state = StudioRam(pointers) ? Memory::Read32(pointers + 4) : 0;
    const uint32_t movement = StudioRam(pointers) ? Memory::Read32(pointers + 0x28) : 0;
    if (!StudioRam(state) || !StudioRam(movement)) return s;
    s.star = (Memory::Read32(state + 0x8) & 0x80000000u) != 0;
    s.mega = (Memory::Read32(state + 0xC) & 0x8000u) != 0;
    s.bullet = (Memory::Read32(state + 0xC) & 0x08000000u) != 0;
    s.back = (Memory::Read32(state + 0x4) & 0x10u) != 0 || (Memory::Read32(state + 0x8) & 0x1Fu) != 0;  // fell, being put back
    s.ground = (Memory::Read32(state + 0x4) & 0x40000u) != 0;
    s.drives = s.ground && Memory::ReadFloat32(movement + 0x20) > 15.0f;
    return s;
}

// The road is under the kart, not far down.
bool StudioOverRoad(CpuContext* ctx, uint32_t player) {
    const uint32_t kart = Memory::Read32(player), body = StudioRam(kart) ? Memory::Read32(kart + 8) : 0;
    const uint32_t holder = StudioRam(body) ? Memory::Read32(body + 0x90) : 0, physics = StudioRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!StudioRam(physics)) return false;
    float floor = 0;
    return StartGrid::FloorBelow(ctx, Memory::ReadFloat32(physics + 0x68), Memory::ReadFloat32(physics + 0x6C), Memory::ReadFloat32(physics + 0x70), 900.0f, floor);
}

uint32_t StudioHolder(CpuContext* ctx, uint32_t player) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = player;
    InvokeIndirectCpu(kStudioGetHolder, ctx);
    const uint32_t holder = ctx->gpr[3];
    *ctx = saved;
    return StudioRam(holder) ? holder : 0;
}

void StudioGive(CpuContext* ctx, uint32_t player, uint32_t item, bool use, uint32_t frame, const char* why) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = player + kStudioInventory;
    ctx->gpr[4] = item;
    ctx->gpr[5] = 0;
    InvokeIndirectCpu(kStudioSetItem, ctx);
    *ctx = saved;
    g_pressItem = use ? item : uint32_t(kNoItem);
    g_pressLeft = use ? kPressFor : 0;
    RT_LOGF("race-studio", "race frame %u: %s (%s)\n", frame, StudioName(item), why);
}

bool StudioItemWord(std::string_view word) {
    return std::any_of(kChoices.begin(), kChoices.end(), [&](const StudioChoice& c) { return word == c.word; });
}
bool StudioRepeatWord(std::string_view word) { return std::find(kRepeatWords.begin(), kRepeatWords.end(), word) != kRepeatWords.end(); }

// One command: an item (star, mega, bullet, bomb, ...), repeat=<star|mega|bullet|starmega|turns|starbombs|off>, look=<0|1|often>,
// use=<0|1> (the items given after it are used at once), drive=<0|1>, bumps=<0|1>, camera=<you|leader|crowd|tv>, end.
void StudioDo(const std::string& text) {
    const size_t is = text.find('=');
    const std::string name = text.substr(0, is), value = is == std::string::npos ? "" : text.substr(is + 1);
    if (name == "repeat") {
        for (int i = 0; i < kRepeats; ++i) if (value == kRepeatWords[size_t(i)]) g_repeat = i;
    } else if (name == "look") {
        g_lookOn = value == "1";
        g_lookOften = value == "often";
    } else if (name == "use") {
        g_useAtOnce = value == "1";
    } else if (name == "drive") {
        g_drives = value == "1";
    } else if (name == "bumps") {
        g_noBumps = value == "0";
    } else if (name == "camera") {
        if (const int view = TvCamera::ByWord(value); view >= 0) TvCamera::Set(view);
    } else if (name == "end") {
        RuntimeFlushAndExit(EXIT_SUCCESS);
    } else {
        for (const StudioChoice& c : kChoices) if (name == c.word) g_wanted = c.id + 1;
    }
}

// --race-help, by the lap (the counter in the race: 0 until the racer first comes over the line). Written before the game starts.
struct StudioHelp { int lap; std::string text; };
std::vector<StudioHelp> g_help;
size_t g_helpNext = 0;  // the first one still to come in this race
MKW_SAVE_STATE(g_helpNext);
void StudioHelpByLap(uint32_t raceinfo, uint32_t frame) {
    if (g_helpNext >= g_help.size()) return;
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    const uint32_t racer = StudioRam(players) ? Memory::Read32(players) : 0;
    if (!StudioRam(racer)) return;
    const int lap = int16_t(Memory::Read16(racer + 0x24));
    while (g_helpNext < g_help.size() && lap >= g_help[g_helpNext].lap) {
        const std::string& text = g_help[g_helpNext++].text;
        RT_LOGF("race-studio", "race frame %u: lap %d, %s\n", frame, lap, text.c_str());
        StudioDo(text);
    }
}

// MKW100_TEST_STUDIO=<race frame>:<command>,...: the panel for tests without a window.
struct StudioCommand { uint32_t frame; std::string text; };
void StudioTest(uint32_t frame) {
    static std::vector<StudioCommand> commands = [] {
        std::vector<StudioCommand> list;
        const char* const value = std::getenv("MKW100_TEST_STUDIO");
        std::string_view rest = value ? value : "";
        while (!rest.empty()) {
            const std::string_view one = rest.substr(0, rest.find(','));
            rest.remove_prefix(std::min(rest.size(), one.size() + 1));
            const size_t colon = one.find(':');
            if (colon == std::string_view::npos) continue;
            list.push_back({uint32_t(std::strtoul(std::string(one.substr(0, colon)).c_str(), nullptr, 10)), std::string(one.substr(colon + 1))});
        }
        return list;
    }();
    while (!commands.empty() && frame >= commands.front().frame) {
        const std::string text = commands.front().text;
        commands.erase(commands.begin());
        RT_LOGF("race-studio", "race frame %u: test command %s\n", frame, text.c_str());
        StudioDo(text);
    }
}

void StudioSet(uint32_t item) { g_wanted = item + 1; }

} // namespace

bool RaceStudio::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--race-help=";
    if (!arg.starts_with(kStart)) return false;
    std::string_view rest = arg.substr(kStart.size());
    while (!rest.empty()) {
        const std::string_view one = rest.substr(0, rest.find(','));
        rest.remove_prefix(std::min(rest.size(), one.size() + 1));
        const size_t colon = one.find(':');
        const std::string_view number = one.substr(0, colon), text = colon == std::string_view::npos ? std::string_view{} : one.substr(colon + 1);
        constexpr std::string_view kAgain = "repeat=";
        int lap = 0;
        const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), lap);
        const bool known = text.starts_with(kAgain) ? StudioRepeatWord(text.substr(kAgain.size())) : text == "use=0" || text == "use=1" || StudioItemWord(text);
        if (number.empty() || ec != std::errc{} || end != number.data() + number.size() || lap < 0 || lap > 99 || !known) {
            std::string words;
            for (const StudioChoice& c : kChoices) words += std::string(c.word) + ", ";
            for (const char* word : kRepeatWords) words += std::string(" repeat=") + word;
            words += " use=0 (the items after it wait in your slot) use=1";
            throw std::invalid_argument("--race-help expects <lap 0 to 99>:<what>,... with one of " + words);
        }
        g_help.push_back({lap, std::string(text)});
    }
    std::stable_sort(g_help.begin(), g_help.end(), [](const StudioHelp& a, const StudioHelp& b) { return a.lap < b.lap; });
    return true;
}

bool RaceStudio::ComputerDrives() {
    if (Netplay::Active() || BootRace::CpuDriven()) return false;  // started with the game's own computer driver
    const int drives = g_drives;
    return drives < 0 ? BootRace::Studio() && BootRace::AutoDriven() : drives != 0;
}

bool RaceStudio::NoBumps() { return g_noBumps; }

// Before the racer's items update: the buttons it reads are set by now, so this adds the item button for an item to be used
// at once, and the look-back button.
void RaceStudio::BeforeItems(CpuContext* ctx, uint32_t player) {
    const uint32_t manager = Memory::Read32(kStudioItemManager);
    if (!StudioRam(manager) || player != Memory::Read32(manager + 0x14)) return;
    const uint32_t raceinfo = Memory::Read32(kStudioRaceinfo);
    const bool racing = StudioRam(raceinfo) && Memory::Read32(raceinfo + 0x28) == 2 && StudioOffline() && !Knockout::Out(0);
    g_racing = racing;
    if (!racing) {
        g_looksBack = false;
        g_wanted = 0;
        g_pressLeft = 0;
        g_turn = g_lastBomb = g_drove = 0;
        if (g_helpNext != 0) { g_helpNext = 0; g_repeat = kRepeatOff; }  // the next race starts without it again
        return;
    }
    const uint32_t frame = Memory::Read32(raceinfo + 0x20);
    if (frame == g_lastFrame) return;
    g_lastFrame = frame;
    StudioTest(frame);
    StudioHelpByLap(raceinfo, frame);

    const StudioState now = StudioLook(player);
    if (now.drives) ++g_drove;
    const bool often = g_lookOften && g_drove % kLookEvery >= kLookEvery - kLookLong;
    if (!often) g_lookSkip = false;
    const bool look = g_lookHeld || g_lookOn || (often && !g_lookSkip && !now.back);
    g_looksBack = look;
    uint16_t press = look ? kStudioLookBack : 0;
    if (g_pressLeft > 0) {
        --g_pressLeft;
        if (Memory::Read32(player + kStudioSlot) != g_pressItem) {
            g_pressLeft = 0;  // used, or lost
            g_pressItem = kNoItem;
        } else if ((frame & 1) != 0 && !now.back && (g_pressItem != kBullet || now.ground || StudioOverRoad(ctx, player))) {
            // Every other frame: a new press each time. A Bullet Bill started in a fall goes nowhere; over the road it need not wait
            // until the kart lands (at Lakitu's drop in a crowd it was pushed off before that, the user's race, 25.12.2026).
            press |= kStudioUse;
        }
    }
    if (press == 0) return;
    if (const uint32_t holder = StudioHolder(ctx, player)) {
        Memory::Write16(holder + kStudioActions, uint16_t(Memory::Read16(holder + kStudioActions) | press));
    }
}

// The button is set again right before the camera reads it, in case something has written the buttons since BeforeItems.
int RaceStudio::LookBack(CpuContext* ctx) {
    if (!g_racing || !g_looksBack) return -1;
    const uint32_t manager = Memory::Read32(kStudioItemManager), player = StudioRam(manager) ? Memory::Read32(manager + 0x14) : 0;
    const uint32_t holder = StudioRam(player) ? StudioHolder(ctx, player) : 0;
    if (holder == 0) return -1;
    const uint16_t before = Memory::Read16(holder + kStudioActions);
    Memory::Write16(holder + kStudioActions, uint16_t(before | kStudioLookBack));
    return before;
}
void RaceStudio::LookedBack(CpuContext* ctx, int before, bool looks) {
    if (before < 0) return;
    static uint32_t gone = 0, refused = 0;  // in the log at 1, 2, 4, 8, ... frames
    const uint32_t frame = g_lastFrame;
    if ((before & kStudioLookBack) == 0 && (gone++ & (gone - 1)) == 0) RT_LOGF("race-studio", "race frame %u: the look-back button was gone again before the camera (%u frames)\n", frame, gone);
    if (!looks && (refused++ & (refused - 1)) == 0) {
        const uint32_t state = Memory::Read32(Memory::Read32(Memory::Read32(Memory::Read32(kStudioItemManager) + 0x14)) + 4);
        RT_LOGF("race-studio", "race frame %u: the camera does not look back, kart state %08X %08X (%u frames)\n", frame, Memory::Read32(state + 4), Memory::Read32(state + 0xC), refused);
    }
    if (const uint32_t holder = StudioHolder(ctx, Memory::Read32(Memory::Read32(kStudioItemManager) + 0x14)))
        Memory::Write16(holder + kStudioActions, uint16_t(before));
}

void RaceStudio::AfterItems(CpuContext* ctx, uint32_t player) {
    if (!g_racing) return;
    const uint32_t manager = Memory::Read32(kStudioItemManager);
    if (!StudioRam(manager) || player != Memory::Read32(manager + 0x14)) return;
    if (Memory::Read32(player + kStudioRoulette) != 0) return;  // the slot spins
    const uint32_t frame = g_lastFrame;
    if (const uint32_t wanted = g_wanted.exchange(0)) {
        StudioGive(ctx, player, wanted - 1, g_useAtOnce, frame, "asked for");
        return;
    }
    const int repeat = g_repeat;
    if (repeat == kRepeatOff) return;
    if (const uint32_t slot = Memory::Read32(player + kStudioSlot); slot != kNoItem) {
        if (slot == g_pressItem && g_pressLeft == 0) g_pressLeft = kPressFor;  // a long fall or spin: it would keep the slot for good
        return;
    }
    const StudioState now = StudioLook(player);
    if (now.back) return;
    uint32_t item = kNoItem;
    switch (repeat) {
    case kRepeatStar: if (!now.star && !now.bullet) item = kStar; break;
    case kRepeatMega: if (!now.mega && !now.bullet) item = kMega; break;
    case kRepeatBullet: if (!now.bullet && now.ground) item = kBullet; break;
    case kRepeatStarMega: if (!now.star && !now.mega && !now.bullet) item = g_turn++ % 2 == 0 ? kStar : kMega; break;
    case kRepeatTurns:
        if (!now.star && !now.mega && !now.bullet) {
            constexpr std::array<uint32_t, 3> kTurns{{kStar, kMega, kBullet}};
            item = kTurns[g_turn % 3];
            if (item == kBullet && !now.ground) item = kNoItem; else ++g_turn;
        }
        break;
    case kRepeatStarBombs:
        if (!now.star && !now.bullet) item = kStar;
        else if (now.star && frame - g_lastBomb >= kBombEvery) { item = kBobomb; g_lastBomb = frame; }
        break;
    default: break;
    }
    if (item != kNoItem) StudioGive(ctx, player, item, true, frame, "again");
}

void RaceStudio::HandleKey(uint32_t scancode, bool down) {
    if (scancode == SDL_SCANCODE_F9 && down) { g_panel = !g_panel; return; }
    static std::chrono::steady_clock::time_point pressed;  // B; keys come from one thread
    static bool didLook = false;
    if (scancode == SDL_SCANCODE_B && !down) {
        if (!g_lookHeld) return;
        if (std::chrono::steady_clock::now() - pressed < kLookPress) {
            g_lookOn = !didLook;
            g_lookSkip = didLook;
        }
        g_lookHeld = false;
        return;
    }
    if (scancode == SDL_SCANCODE_V && down && (g_panel || BootRace::Studio())) {  // also when a knockout has sent you out
        TvCamera::Set((TvCamera::Current() + 1) % TvCamera::kViews);
        return;
    }
    if ((!g_panel && !BootRace::Studio()) || !g_racing || !down) return;
    if (scancode == SDL_SCANCODE_B) {
        if (g_lookHeld) return;  // the key repeats
        pressed = std::chrono::steady_clock::now();
        didLook = g_looksBack;
        g_lookHeld = true;
        return;
    }
    if (scancode == SDL_SCANCODE_N) { g_lookOften = !g_lookOften; return; }
    if (scancode == SDL_SCANCODE_C) { g_drives = !ComputerDrives(); return; }
    if (scancode == SDL_SCANCODE_0) { g_repeat = (g_repeat + 1) % kRepeats; return; }
    for (const StudioChoice& c : kChoices) if (c.key != 0 && c.key == scancode) StudioSet(c.id);
}

// What of it is worth having before a race, in F10's Recording. Like the panel's, these are not saved.
void RaceStudio::BindSettings() {
    SettingsMenu::Bind("studio.drives", {.get = [] { return ComputerDrives() ? 1 : 0; }, .set = [](int to) { g_drives = to; }, .live = [] { return !BootRace::CpuDriven(); },
                                         .note = [] { return std::string(BootRace::CpuDriven() ? "This race was started with the game's own computer driver." : ""); }});
    SettingsMenu::Bind("studio.look_often", {.get = [] { return g_lookOften ? 1 : 0; }, .set = [](int to) { g_lookOften = to != 0; }});
    SettingsMenu::Bind("studio.camera", {.get = [] { return TvCamera::Current(); }, .set = [](int to) { TvCamera::Set(to); }, .high = TvCamera::kViews - 1});
    SettingsMenu::Bind("studio.camera.leader", {.shown = [] { return TvCamera::Current() == TvCamera::kLeader; }, .draw = [](float) { TvCamera::DrawSettings(); }});
    SettingsMenu::Bind("studio.panel", {.set = [](int) {
        g_panel = true;
        SettingsMenu::Hide();
    }});
    RaceDisplay::BindSettings();
}

void RaceStudio::DrawPanel() {
    // MKW100_TEST_SHOW=panel: open from the start, for a picture of it (=chaos: settings_overlay.cpp).
    [[maybe_unused]] static const bool shown = [] {
        const char* const v = std::getenv("MKW100_TEST_SHOW");
        if (v != nullptr && std::string_view(v) == "panel") g_panel = true;
        return true;
    }();
    if (!g_panel) return;
    bool open = true;
    ImGui::SetNextWindowPos(ImVec2(20, 60), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Race controls (F9)", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav)) {
        const bool racing = g_racing;
        if (!racing) ImGui::TextUnformatted("Works while an offline race runs.");
        ImGui::BeginDisabled(!racing);
        ImGui::TextUnformatted("Give me an item (keys 1 to 9)");
        for (size_t i = 0; i < kChoices.size(); ++i) {
            const StudioChoice& c = kChoices[i];
            if (i % 3 != 0) ImGui::SameLine();
            const std::string label = c.key != 0 ? std::to_string(i + 1) + "  " + c.name : c.name;
            if (ImGui::Button(label.c_str(), ImVec2(170, 0))) StudioSet(c.id);
        }
        bool atOnce = g_useAtOnce;
        if (ImGui::Checkbox("Use it at once", &atOnce)) g_useAtOnce = atOnce;
        ImGui::Separator();
        int repeat = g_repeat;
        ImGui::SetNextItemWidth(260);
        if (ImGui::Combo("Keep going (0)", &repeat, kRepeatNames.data(), int(kRepeatNames.size()))) g_repeat = repeat;
        bool often = g_lookOften, on = g_lookOn, drives = ComputerDrives(), bumps = !g_noBumps;
        if (ImGui::Checkbox("Look back (B: on or off, or hold it)", &on)) g_lookOn = on;
        ImGui::SameLine();
        if (ImGui::Checkbox("Look back now and then (N)", &often)) g_lookOften = often;
        if (BootRace::CpuDriven()) ImGui::TextUnformatted("The computer drives.");
        else if (ImGui::Checkbox("The computer drives for me (C)", &drives)) g_drives = drives;
        if (ImGui::Checkbox("Karts bump into each other", &bumps)) g_noBumps = !bumps;
        ImGui::EndDisabled();
        ImGui::SetNextItemWidth(260);
        if (ImGui::BeginCombo("Camera (V)", TvCamera::Name(TvCamera::Current()))) {
            for (int view = 0; view < TvCamera::kViews; ++view) {
                if (ImGui::Selectable(TvCamera::Name(view), view == TvCamera::Current())) TvCamera::Set(view);
            }
            ImGui::EndCombo();
        }
        TvCamera::DrawSettings();
        RaceDisplay::DrawSetting();
        ImGui::TextUnformatted("Offline only. A race with this help is not a clean result.");
    }
    ImGui::End();
    if (!open) g_panel = false;
}
