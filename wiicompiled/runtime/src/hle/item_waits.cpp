// mkw100: the waiting times of the items that hit many or everybody.
//
// Item::ItemSlotData (0x809C3670) counts four waits down, one a frame, and a box gives the item only at 0 (DecideItem, 0x807BB6DC):
// lightning +0x34 and blue shell +0x38 30 seconds, Blooper +0x3C 15, POW Block +0x40 20. Update (0x807BB9EC, called by
// Item::Manager::Update) holds them at that until GO, and using the item sets its own again (0x807BB9BC and the three after it).
//
// The start: ItemSlotData is made with the waits at 0, and they are first set by the first Update. In the game nobody can have an item
// by then. Past 12 racers the grid reaches as far as the item boxes, and whoever stands in one has an item chosen: a race of thousands
// had a lightning right after GO, every time (the user, 30.12.2026). So past 12 racers the waits are set before any choice ahead of GO.
//
// Seconds of one's own: [local_vs] item_waits = "lightning:60,pow:0" (F10) and --item-waits= (this run only, it comes first). Offline,
// the base game. With the usual ones nothing here writes, but for the start past 12 racers.

#include "hle/item_waits.h"

#include "guest_abi/wide_bytes.h"
#include "hle/netplay.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"
#include "save_state.h"
#include "settings_menu.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {

struct WaitItem { const char* key; const char* name; uint32_t at; uint32_t usual; };  // seconds
constexpr std::array<WaitItem, 4> kWaitItems{{{"lightning", "Lightning", 0x34, 30}, {"blueshell", "Blue shell", 0x38, 30},
                                              {"blooper", "Blooper", 0x3C, 15}, {"pow", "POW Block", 0x40, 20}}};
using Waits = std::array<uint32_t, kWaitItems.size()>;
constexpr uint32_t kMostWait = 600, kWaitFrames = 60;
constexpr uint32_t kWaitSlotData = 0x809C3670, kWaitRacedata = 0x809BD728, kWaitRaceinfo = 0x809BD730;
constexpr uint32_t kWaitGo = 240;  // the race frame of GO, as the game's own Update asks for it (0x80533090)

std::mutex g_waitsLock;
std::optional<Waits> g_waitsThisRun;  // --item-waits
std::array<uint32_t, 4> g_waitsLeft{};  // after the last update
MKW_SAVE_STATE(g_waitsLeft);

Waits UsualWaits() {
    Waits waits{};
    for (size_t i = 0; i < waits.size(); ++i) waits[i] = kWaitItems[i].usual;
    return waits;
}

std::optional<Waits> ParseWaits(std::string_view rest) {
    Waits waits = UsualWaits();
    while (!rest.empty()) {
        const size_t comma = rest.find(',');
        const std::string_view one = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        const size_t colon = one.find(':');
        if (colon == std::string_view::npos) return std::nullopt;
        const auto item = std::find_if(kWaitItems.begin(), kWaitItems.end(), [&](const WaitItem& i) { return one.substr(0, colon) == i.key; });
        const std::string_view number = one.substr(colon + 1);
        uint32_t seconds = 0;
        const auto read = std::from_chars(number.data(), number.data() + number.size(), seconds);
        if (item == kWaitItems.end() || number.empty() || read.ec != std::errc{} || read.ptr != number.data() + number.size() || seconds > kMostWait) return std::nullopt;
        waits[size_t(item - kWaitItems.begin())] = seconds;
    }
    return waits;
}

std::string WaitsText(const Waits& waits) {
    std::string text;
    for (size_t i = 0; i < waits.size(); ++i)
        if (waits[i] != kWaitItems[i].usual) text += (text.empty() ? "" : ",") + std::string(kWaitItems[i].key) + ":" + std::to_string(waits[i]);
    return text;
}

// The F10 setting, read from Config.toml the first time. With g_waitsLock held.
Waits& WaitsSetting() {
    static Waits setting = [] {
        const std::string text = RuntimeConfigFile::Get().localVsItemWaits.value_or("");
        const auto waits = ParseWaits(text);
        if (!waits) RT_LOGF("item-waits", "Config.toml: item_waits = \"%s\" is not understood, the usual waits are used\n", text.c_str());
        return waits.value_or(UsualWaits());
    }();
    return setting;
}

Waits WaitsNow() {
    if (Netplay::Active() || RuntimeProduct::IsRetroRewind()) return UsualWaits();
    std::lock_guard lock(g_waitsLock);
    return g_waitsThisRun ? *g_waitsThisRun : WaitsSetting();
}

uint32_t WaitsRaceFrame() {
    const uint32_t info = Memory::Read32(kWaitRaceinfo);
    return Memory::IsObjectRam(info) ? Memory::Read32(info + 0x20) : 0;
}

void WaitsWrite(uint32_t slotData, const Waits& waits) {
    for (size_t i = 0; i < waits.size(); ++i) {
        Memory::Write32(slotData + kWaitItems[i].at, waits[i] * kWaitFrames);
        g_waitsLeft[i] = waits[i] * kWaitFrames;
    }
}

} // namespace

void ItemWaits::BeforeUpdate() {
    const Waits waits = WaitsNow();
    const uint32_t data = Memory::Read32(kWaitSlotData);
    if (waits == UsualWaits() || !Memory::IsObjectRam(data)) return;
    // Not what the last update left: the item was used, by a racer or from the road, and the game's own wait set.
    for (size_t i = 0; i < waits.size(); ++i) {
        if (Memory::Read32(data + kWaitItems[i].at) == g_waitsLeft[i]) continue;
        g_waitsLeft[i] = waits[i] * kWaitFrames;
        Memory::Write32(data + kWaitItems[i].at, g_waitsLeft[i]);
    }
}

void ItemWaits::AfterUpdate() {
    const Waits waits = WaitsNow();
    const uint32_t data = Memory::Read32(kWaitSlotData);
    if (waits == UsualWaits() || !Memory::IsObjectRam(data)) return;
    if (WaitsRaceFrame() < kWaitGo) return WaitsWrite(data, waits);
    for (size_t i = 0; i < waits.size(); ++i) {
        const uint32_t at = data + kWaitItems[i].at;
        // Not one less: used in this very update (the racers' items run in it, after the count), or the update at GO, which
        // still sets the game's own waits. Those can be more or less than ours.
        const uint32_t counted = g_waitsLeft[i] > 0 ? g_waitsLeft[i] - 1 : 0;
        g_waitsLeft[i] = Memory::Read32(at) == counted ? counted : waits[i] * kWaitFrames;
        Memory::Write32(at, g_waitsLeft[i]);
    }
}

void ItemWaits::BeforeChoice(uint32_t slotData) {
    const uint32_t racedata = Memory::Read32(kWaitRacedata);
    if (!Memory::IsObjectRam(racedata) || WideBytes::Read(racedata + 0x24) <= 12 || WaitsRaceFrame() >= kWaitGo) return;
    WaitsWrite(slotData, WaitsNow());
}

int32_t ItemWaits::Frames(uint32_t at) {
    const Waits waits = WaitsNow();
    for (size_t i = 0; i < waits.size(); ++i)
        if (kWaitItems[i].at == at) return int32_t(waits[i] * kWaitFrames);
    return 0;
}

bool ItemWaits::ParseArgument(std::string_view arg) {
    constexpr std::string_view kStart = "--item-waits=";
    if (!arg.starts_with(kStart)) return false;
    const std::string_view text = arg.substr(kStart.size());
    const auto waits = text.empty() ? std::nullopt : ParseWaits(text);
    if (!waits) throw std::invalid_argument("--item-waits expects item:seconds,... with 0 to 600 seconds, for example lightning:60,pow:0. Items: lightning, blueshell, blooper, pow");
    std::lock_guard lock(g_waitsLock);
    g_waitsThisRun = waits;
    return true;
}

// F10, Items, "Item waiting times" (settings_menu.h).
namespace {
bool g_waitsUnsaved = false;
void SaveWaits() {
    if (!g_waitsUnsaved) return;
    std::string text;
    {
        std::lock_guard lock(g_waitsLock);
        text = WaitsText(WaitsSetting());
    }
    RuntimeConfigFile::WriteSetting("local_vs", "item_waits", RuntimeConfigFile::FormatString(text));
    g_waitsUnsaved = false;
}
void DrawWaits(float) {
    if (!ImGui::IsAnyItemActive()) SaveWaits();  // not at every key while a number is typed
    Waits waits;
    bool thisRun = false;
    {
        std::lock_guard lock(g_waitsLock);
        waits = WaitsSetting();
        thisRun = g_waitsThisRun.has_value();
    }
    ImGui::TextUnformatted("Seconds without the item from the boxes: from GO on, and again each time one was used. 0 = no wait. Offline.");
    if (thisRun) ImGui::TextUnformatted("This run was started with waits of its own (--item-waits): those count until you close the game.");
    bool changed = false;
    for (size_t i = 0; i < waits.size(); ++i) {
        int seconds = int(waits[i]);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
        if (ImGui::InputInt(kWaitItems[i].name, &seconds, 5, 30)) {
            waits[i] = uint32_t(std::clamp(seconds, 0, int(kMostWait)));
            changed = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(usually %u)", kWaitItems[i].usual);
    }
    ImGui::BeginDisabled(waits == UsualWaits());
    if (ImGui::Button("Back to the usual ones")) {
        waits = UsualWaits();
        changed = true;
    }
    ImGui::EndDisabled();
    if (changed) {
        std::lock_guard lock(g_waitsLock);
        WaitsSetting() = waits;
        g_waitsUnsaved = true;
    }
}
} // namespace

void ItemWaits::BindSettings() {
    SettingsMenu::Bind("local_vs.item_waits", {.shown = [] { return !RuntimeProduct::IsRetroRewind(); },
                                               .changed = [] {
                                                   std::lock_guard lock(g_waitsLock);
                                                   return WaitsSetting() != UsualWaits();
                                               },
                                               .reset = [] {
                                                   {
                                                       std::lock_guard lock(g_waitsLock);
                                                       WaitsSetting() = UsualWaits();
                                                   }
                                                   g_waitsUnsaved = true;
                                                   SaveWaits();
                                               },
                                               .draw = DrawWaits,
                                               .leave = SaveWaits});
}
