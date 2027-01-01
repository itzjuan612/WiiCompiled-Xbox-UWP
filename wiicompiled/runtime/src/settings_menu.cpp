// mkw100: draws the F10 menu (settings_menu.h): the groups at the left with how many settings were changed in each, the settings of one
// group or of a search at the right, and a bar at the bottom that explains the one pointed at.
//
// Every length is in heights of the text (Em), and the text follows the display scaling and the window, so it looks the same everywhere.
// In a narrow window the groups go above the settings and the controls below their names. Mouse, keyboard (arrows, Space, Escape) and
// gamepad (D-pad, A, B, L1 and R1 for the groups, Start to close) all work through ImGui's own navigation, which is only on while the
// menu is open. The colours are those of the design the user chose (29.12.2026).

#include "settings_menu.h"

#include "runtime_log.h"

#include <imgui.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace SettingsMenu {
namespace {

constexpr std::array<const char*, size_t(Group::Count)> kMenuGroups{{"Race", "Racers", "Items", "Elimination", "Chaos", "Screen and sound", "Controls", "Recording", "Online"}};

constexpr ImVec4 MenuColour(uint32_t rgb, float alpha = 1.0f) {
    return ImVec4(float(rgb >> 16 & 0xFF) / 255.0f, float(rgb >> 8 & 0xFF) / 255.0f, float(rgb & 0xFF) / 255.0f, alpha);
}
constexpr ImVec4 kMenuInk = MenuColour(0x10151D), kMenuPanel = MenuColour(0x171E29), kMenuSide = MenuColour(0x121822), kMenuLine = MenuColour(0x29323F),
                 kMenuField = MenuColour(0x222C3A), kMenuField2 = MenuColour(0x2D394A), kMenuText = MenuColour(0xEEF2F6), kMenuDim = MenuColour(0x98A5B5),
                 kMenuOn = MenuColour(0x36C5B4), kMenuOnInk = MenuColour(0x06211E), kMenuFps = MenuColour(0xFF7468), kMenuRestart = MenuColour(0xE9B44C),
                 kMenuPointed = MenuColour(0x1E2734), kMenuNone = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);

struct MenuEntry {
    const Row* row = nullptr;
    Value* value = nullptr;
    std::string search;   // lower case
    float height = 0.0f;  // the last time it was drawn, for its background
    int atFirst = 0;      // its value when the menu was opened first: what the game was started with
};

std::map<std::string, Value> g_menuValues;
std::vector<MenuEntry> g_menuEntries;
std::vector<Row> g_menuLost;            // of values without a row
Group g_menuGroup = Group::Race;
std::array<char, 64> g_menuSearch{};
std::set<std::string> g_menuUnfolded;   // the folds that are open
std::string g_menuUnfold;               // one to scroll to
const MenuEntry* g_menuPointed = nullptr;
bool g_menuFresh = true;                // the page starts at its top
bool g_menuOpening = true;              // the menu was closed before this frame
bool g_menuBusy = false;                // a list is open or a control held
bool g_menuHide = false;
bool g_menuStart = false;               // the gamepad's Start went down in the menu
bool g_menuNavigates = false;
ImFont* g_menuFont = nullptr;
ImFont* g_menuBigFont = nullptr;

float Em(float times) { return ImGui::GetFontSize() * times; }

std::string MenuLower(std::string_view text) {
    std::string lower(text);
    for (char& c : lower) c = char(std::tolower(uint8_t(c)));
    return lower;
}

void MenuPrepare() {
    if (!g_menuEntries.empty()) return;
    std::set<std::string> used;
    for (const Row& row : Table()) {
        const auto value = g_menuValues.find(row.key);
        if (value == g_menuValues.end()) {
            RT_LOGF("settings-menu", "nothing reads or changes the setting \"%s\"\n", row.key);
            continue;
        }
        used.insert(row.key);
        g_menuEntries.push_back({&row, &value->second});
    }
    g_menuLost.reserve(g_menuValues.size());  // the entries point into it
    for (auto& [key, value] : g_menuValues) {
        if (used.count(key) != 0) continue;
        RT_LOGF("settings-menu", "the setting \"%s\" has no row in settings_menu_table.cpp\n", key.c_str());
        Row row;
        row.group = Group::Screen;
        row.advanced = true;
        row.key = row.label = key.c_str();
        row.kind = value.draw ? Kind::Fold : value.high - value.low > 1 ? Kind::Slider : Kind::Switch;
        g_menuLost.push_back(row);
        g_menuEntries.push_back({&g_menuLost.back(), &value});
    }
    for (MenuEntry& e : g_menuEntries) {
        if (e.value->get) e.atFirst = e.value->get();
        e.search = MenuLower(std::string(kMenuGroups[size_t(e.row->group)]) + " " + e.row->section + " " + e.row->label + " " + e.row->help + " " + e.row->words + " " + e.row->key);
    }
}

bool MenuShown(const MenuEntry& e) { return !e.value->shown || e.value->shown(); }
bool MenuChanged(const MenuEntry& e) {
    if (e.value->changed) return e.value->changed();
    return e.value->get && e.row->kind != Kind::Button && e.value->get() != e.value->normal;
}
bool MenuWaiting(const MenuEntry& e) {
    if (e.value->waiting) return e.value->waiting();
    return e.row->restart && e.value->get && e.value->get() != e.atFirst;
}
bool MenuLive(const MenuEntry& e) {
    if (e.value->live && !e.value->live()) return false;
    if (e.row->under == nullptr) return true;
    std::string_view keys = e.row->under;
    while (!keys.empty()) {
        const size_t bar = std::min(keys.find('|'), keys.size());
        const auto parent = g_menuValues.find(std::string(keys.substr(0, bar)));
        if (parent != g_menuValues.end() && parent->second.get && parent->second.get() != 0) return true;
        keys.remove_prefix(std::min(bar + 1, keys.size()));
    }
    return false;
}
int MenuCount(Group group, bool advancedOnly = false) {
    return int(std::count_if(g_menuEntries.begin(), g_menuEntries.end(), [&](const MenuEntry& e) {
        return e.row->group == group && (!advancedOnly || e.row->advanced) && MenuChanged(e) && MenuShown(e);
    }));
}
void MenuReset(Group group) {
    for (MenuEntry& e : g_menuEntries) {
        if (e.row->group != group || !MenuShown(e) || !MenuChanged(e)) continue;
        if (e.value->reset) e.value->reset();
        else if (e.value->set) e.value->set(e.value->normal);
    }
}

void MenuSetGroup(Group group) {
    if (group != g_menuGroup) Leave();
    g_menuGroup = group;
    g_menuSearch.fill('\0');
    g_menuPointed = nullptr;
    g_menuFresh = true;
}

// ---- One setting

bool MenuSwitch(bool on) {
    const float height = std::floor(ImGui::GetFrameHeight() * 0.86f), width = std::floor(height * 1.85f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_Button, kMenuNone);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kMenuNone);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kMenuNone);
    const bool clicked = ImGui::Button("##switch", ImVec2(width, height));
    ImGui::PopStyleColor(3);
    ImDrawList* const list = ImGui::GetWindowDrawList();
    const bool hovered = ImGui::IsItemHovered();
    list->AddRectFilled(at, ImVec2(at.x + width, at.y + height), ImGui::GetColorU32(on ? kMenuOn : hovered ? kMenuLine : kMenuField2), height * 0.5f);
    list->AddCircleFilled(ImVec2(on ? at.x + width - height * 0.5f : at.x + height * 0.5f, at.y + height * 0.5f), height * 0.34f,
                          ImGui::GetColorU32(on ? kMenuOnInk : kMenuDim));
    return clicked;
}

void MenuChoice(const Row& row, Value& value, float width) {
    const int now = value.get();
    const int at = now - value.low;
    ImGui::SetNextItemWidth(width);
    if (!ImGui::BeginCombo("##choice", at >= 0 && at < int(row.choices.size()) ? row.choices[size_t(at)] : "Custom", ImGuiComboFlags_HeightLarge)) return;
    for (int i = 0; i < int(row.choices.size()); ++i) {
        const int choice = value.low + i;
        const bool allowed = !value.allowed || value.allowed(choice);
        ImGui::PushID(i);
        if (ImGui::Selectable(row.choices[size_t(i)], choice == now, allowed ? 0 : ImGuiSelectableFlags_Disabled) && choice != now) value.set(choice);
        if (choice == now) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

// Says whether one of its three parts has the keyboard's or gamepad's focus.
bool MenuSlider(const Row& row, Value& value, float width) {
    const float side = ImGui::GetFrameHeight(), gap = Em(0.3f);
    int now = value.get();
    const int before = now;
    bool focused = false;
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (ImGui::Button("-", ImVec2(side, side))) now -= row.step;
    focused |= ImGui::IsItemFocused();
    ImGui::PopItemFlag();
    ImGui::SameLine(0.0f, gap);
    ImGui::SetNextItemWidth(std::max(width - 2.0f * (side + gap), Em(4.0f)));
    const char* const format = now <= value.low && row.least != nullptr ? row.least : now >= value.high && row.most != nullptr ? row.most : row.format;
    int slid = std::clamp(now, value.low, value.high);
    if (ImGui::SliderInt("##slider", &slid, value.low, value.high, format, row.logarithmic ? ImGuiSliderFlags_Logarithmic : 0)) {
        if (row.most != nullptr) {  // no limit at the right end: 0 typed means that too, and dragging goes in steps
            if (slid <= 0) slid = value.high;
            else if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) slid = (slid + row.step / 2) / row.step * row.step;
        }
        now = slid;
    }
    focused |= ImGui::IsItemFocused();
    ImGui::SameLine(0.0f, gap);
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (ImGui::Button("+", ImVec2(side, side))) now += row.step;
    focused |= ImGui::IsItemFocused();
    ImGui::PopItemFlag();
    now = std::clamp(now, value.low, value.high);
    if (now != std::clamp(before, value.low, value.high)) value.set(now);
    return focused;
}

void MenuDrawRow(MenuEntry& e, bool line) {
    const Row& row = *e.row;
    Value& value = *e.value;
    ImDrawList* const list = ImGui::GetWindowDrawList();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x, pad = Em(0.4f), gutter = Em(0.9f);
    const float left = gutter + (row.under != nullptr ? Em(1.3f) : 0.0f);
    const bool narrow = width < Em(34.0f), block = row.kind == Kind::Block, plain = block && row.label[0] == '\0';
    const bool compact = row.kind == Kind::Switch || row.kind == Kind::Button || row.kind == Kind::Fold;
    const bool below = narrow && !compact && !block;  // the control goes under the name
    const float wide = compact ? Em(9.0f) : std::clamp(width * 0.45f, Em(14.0f), Em(21.0f));
    const float labelRight = block || below ? width : width - wide - Em(0.8f);
    ImGui::PushID(row.key);
    if (g_menuPointed == &e && e.height > 0.0f && !plain) {
        list->AddRectFilled(start, ImVec2(start.x + width, start.y + e.height), ImGui::GetColorU32(kMenuPointed), Em(0.3f));
    }
    if (line) list->AddLine(start, ImVec2(start.x + width, start.y), ImGui::GetColorU32(kMenuLine));
    ImGui::BeginDisabled(!MenuLive(e));
    float bottom = start.y + pad;
    if (!plain) {
        const float top = start.y + pad;
        if (MenuChanged(e)) list->AddCircleFilled(ImVec2(start.x + left - gutter * 0.5f, top + ImGui::GetFrameHeight() * 0.5f), Em(0.22f), ImGui::GetColorU32(kMenuOn));
        ImGui::SetCursorScreenPos(ImVec2(start.x + left, top));
        ImGui::Indent(left);
        const float edge = ImGui::GetCursorPosX() - left + labelRight;
        ImGui::PushTextWrapPos(edge);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(row.label);
        const auto tag = [&](const char* text, const ImVec4& colour) {
            ImGui::SameLine(0.0f, Em(0.6f));
            if (ImGui::GetCursorPosX() + ImGui::CalcTextSize(text).x > edge) ImGui::NewLine();
            ImGui::TextColored(colour, "%s", text);
        };
        if (row.fps != nullptr) tag("FPS", kMenuFps);
        if (row.restart) tag("Restart", kMenuRestart);
        ImGui::PopTextWrapPos();
        ImGui::Unindent(left);
        bottom = ImGui::GetCursorScreenPos().y;
        if (!block) {
            const float button = row.kind == Kind::Switch ? std::floor(std::floor(ImGui::GetFrameHeight() * 0.86f) * 1.85f) : wide;
            const float room = below ? width - left : wide;
            ImGui::SetCursorScreenPos(below ? ImVec2(start.x + left, bottom) : ImVec2(start.x + width - (compact ? button : room), top));
            bool focused = false;
            switch (row.kind) {
            case Kind::Switch: {
                const bool on = value.get() != 0;
                if (MenuSwitch(on)) value.set(on ? 0 : 1);
                break;
            }
            case Kind::Choice: MenuChoice(row, value, room); break;
            case Kind::Slider: focused = MenuSlider(row, value, room); break;
            case Kind::Button:
                if (ImGui::Button(row.choices.empty() ? "Open" : row.choices.front(), ImVec2(button, 0.0f)) && value.set) value.set(1);
                break;
            case Kind::Fold:
                if (const bool open = g_menuUnfolded.count(row.key) != 0; ImGui::Button(open ? "Close###fold" : "Open###fold", ImVec2(button, 0.0f))) {
                    if (open) g_menuUnfolded.erase(row.key); else g_menuUnfolded.insert(row.key);
                    if (open && value.leave) value.leave();
                }
                break;
            default:
                if (value.draw) value.draw(room);
                break;
            }
            focused |= ImGui::IsItemFocused();
            if (focused && ImGui::GetIO().NavVisible) g_menuPointed = &e;
            bottom = std::max(bottom, ImGui::GetCursorScreenPos().y);
        }
    }
    if ((block || (row.kind == Kind::Fold && g_menuUnfolded.count(row.key) != 0)) && value.draw) {
        if (g_menuUnfold == row.key) {
            ImGui::SetScrollFromPosY(start.y - ImGui::GetWindowPos().y, 0.0f);
            g_menuUnfold.clear();
        }
        const float inset = row.label[0] == '\0' && row.under == nullptr ? 0.0f : left;
        ImGui::SetCursorScreenPos(ImVec2(start.x + inset, bottom));
        ImGui::Indent(std::max(inset, 0.01f));  // 0 would be ImGui's own indent
        ImGui::PushTextWrapPos(0.0f);
        value.draw(width - inset);
        ImGui::PopTextWrapPos();
        ImGui::Unindent(std::max(inset, 0.01f));
        bottom = ImGui::GetCursorScreenPos().y;
    }
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(start.x, bottom + pad - ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    e.height = ImGui::GetCursorScreenPos().y - start.y;
    if (!ImGui::GetIO().NavVisible && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(start, ImVec2(start.x + width, start.y + e.height))) {
        g_menuPointed = &e;
    }
    ImGui::PopID();
}

// ---- The parts of the window

void MenuHeading(const char* text) {
    ImGui::Dummy(ImVec2(0.0f, Em(0.5f)));
    ImGui::PushStyleColor(ImGuiCol_Text, kMenuOn);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void MenuAskReset(int changed) {
    if (!ImGui::BeginPopup("reset")) return;
    ImGui::Text("Put %d setting%s back to normal?", changed, changed == 1 ? "" : "s");
    if (ImGui::Button("Yes, reset", ImVec2(Em(8.0f), 0.0f))) {
        MenuReset(g_menuGroup);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("No", ImVec2(Em(6.0f), 0.0f))) ImGui::CloseCurrentPopup();
    ImGui::SetItemDefaultFocus();
    ImGui::EndPopup();
}

void MenuDrawPage() {
    const char* const name = kMenuGroups[size_t(g_menuGroup)];
    const int changed = MenuCount(g_menuGroup);
    PushBig();
    ImGui::TextUnformatted(name);
    const float high = ImGui::GetTextLineHeight();
    PopBig();
    const std::string reset = std::string("Reset ") + name;
    const float wide = ImGui::CalcTextSize(reset.c_str()).x + 2.0f * ImGui::GetStyle().FramePadding.x;
    ImGui::SameLine();
    ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - wide),
                               ImGui::GetCursorPosY() + std::max(0.0f, (high - ImGui::GetFrameHeight()) * 0.5f)));
    ImGui::BeginDisabled(changed == 0);
    if (ImGui::Button(reset.c_str())) ImGui::OpenPopup("reset");
    ImGui::EndDisabled();
    MenuAskReset(changed);

    ImGui::PushID(name);
    std::string_view section;
    bool line = false;
    int advanced = 0;
    for (MenuEntry& e : g_menuEntries) {
        if (e.row->group != g_menuGroup || !MenuShown(e)) continue;
        if (e.row->advanced) { ++advanced; continue; }
        if (section != e.row->section) {
            section = e.row->section;
            MenuHeading(e.row->section);
            line = false;
        }
        MenuDrawRow(e, line);
        line = true;
    }
    if (advanced != 0) {
        ImGui::Dummy(ImVec2(0.0f, Em(0.6f)));
        const int own = MenuCount(g_menuGroup, true);
        const std::string title = "Advanced: " + std::to_string(advanced) + (advanced == 1 ? " setting" : " settings") +
                                  (own != 0 ? ", " + std::to_string(own) + " changed" : std::string()) + "###advanced";
        if (g_menuUnfold == kAdvanced) {
            ImGui::SetNextItemOpen(true);
            ImGui::SetScrollHereY(0.0f);
            g_menuUnfold.clear();
        }
        if (ImGui::CollapsingHeader(title.c_str())) {
            line = false;
            for (MenuEntry& e : g_menuEntries) {
                if (e.row->group != g_menuGroup || !e.row->advanced || !MenuShown(e)) continue;
                MenuDrawRow(e, line);
                line = true;
            }
        }
    }
    ImGui::PopID();
}

void MenuDrawFound() {
    std::vector<std::string> words;
    const std::string typed = MenuLower(g_menuSearch.data());
    for (size_t at = 0; at < typed.size();) {
        const size_t end = std::min(typed.find(' ', at), typed.size());
        if (end > at) words.push_back(typed.substr(at, end - at));
        at = end + 1;
    }
    PushBig();
    ImGui::TextUnformatted("Found");
    PopBig();
    ImGui::PushID("found");
    int last = -1;
    bool line = false;
    for (MenuEntry& e : g_menuEntries) {
        if (!MenuShown(e) || !std::all_of(words.begin(), words.end(), [&](const std::string& w) { return e.search.find(w) != std::string::npos; })) continue;
        if (last != int(e.row->group)) {
            last = int(e.row->group);
            MenuHeading(kMenuGroups[size_t(last)]);
            line = false;
        }
        MenuDrawRow(e, line);
        line = true;
    }
    if (last < 0) ImGui::TextUnformatted("No setting is called that. Try another word.");
    ImGui::PopID();
}

void MenuDrawGroups(bool narrow) {
    const bool searching = g_menuSearch[0] != '\0';
    const float edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    // All of them in view, also in a low window: closer together there.
    const float gap = ImGui::GetStyle().ItemSpacing.y;
    const float each = std::floor((ImGui::GetContentRegionAvail().y + gap) / float(Group::Count) - gap);
    for (int i = 0; i < int(Group::Count); ++i) {
        const bool chosen = !searching && g_menuGroup == Group(i);
        const int changed = MenuCount(Group(i));
        const std::string number = changed != 0 ? std::to_string(changed) : std::string();
        const float textWide = ImGui::CalcTextSize(kMenuGroups[size_t(i)]).x, numberWide = ImGui::CalcTextSize(number.c_str()).x;
        const ImVec2 padding = ImGui::GetStyle().FramePadding;
        const float wide = narrow ? textWide + 2.0f * padding.x + (changed != 0 ? numberWide + Em(0.5f) : 0.0f) : ImGui::GetContentRegionAvail().x;
        if (narrow && i != 0) {
            ImGui::SameLine();
            if (ImGui::GetCursorPosX() + wide > edge) ImGui::NewLine();
        }
        ImGui::PushStyleColor(ImGuiCol_Button, chosen ? kMenuOn : kMenuNone);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chosen ? kMenuOn : kMenuField);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, chosen ? kMenuOn : kMenuField2);
        ImGui::PushStyleColor(ImGuiCol_Text, chosen ? kMenuOnInk : kMenuText);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        const float high = narrow ? ImGui::GetFrameHeight() : std::clamp(each, ImGui::GetFrameHeight(), Em(2.3f));
        if (ImGui::Button(kMenuGroups[size_t(i)], ImVec2(wide, high))) MenuSetGroup(Group(i));
        if (chosen && g_menuOpening) ImGui::SetItemDefaultFocus();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        if (changed != 0) {
            const ImVec2 most = ImGui::GetItemRectMax(), least = ImGui::GetItemRectMin();
            ImGui::GetWindowDrawList()->AddText(ImVec2(most.x - padding.x - numberWide, (least.y + most.y - ImGui::GetTextLineHeight()) * 0.5f),
                                                ImGui::GetColorU32(chosen ? kMenuOnInk : kMenuOn), number.c_str());
        }
    }
}

void MenuDrawHelp() {
    ImGui::PushTextWrapPos(0.0f);
    if (g_menuPointed == nullptr) {
        ImGui::PushStyleColor(ImGuiCol_Text, kMenuDim);
        ImGui::TextUnformatted("Point at a setting to read what it does. A green dot marks what you changed. The game's controls are off until you close this "
                               "(F10, or Start on a gamepad).");
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        return;
    }
    const Row& row = *g_menuPointed->row;
    const Value& value = *g_menuPointed->value;
    if (row.restart && MenuWaiting(*g_menuPointed)) Warning("Restart the game to use this change.");
    if (row.fps != nullptr) ImGui::TextColored(kMenuFps, "FPS: %s", row.fps);
    if (row.help[0] != '\0') ImGui::TextUnformatted(row.help);
    else if (row.label[0] != '\0') ImGui::TextUnformatted(row.label);
    ImGui::PushStyleColor(ImGuiCol_Text, kMenuDim);
    if (row.restart && !MenuWaiting(*g_menuPointed)) ImGui::TextUnformatted("Needs a restart of the game.");
    if (value.note) {
        if (const std::string note = value.note(); !note.empty()) ImGui::TextUnformatted(note.c_str());
    }
    if (value.get && MenuChanged(*g_menuPointed)) {
        const size_t at = size_t(std::max(value.normal - value.low, 0));
        if (row.kind == Kind::Switch) ImGui::Text("Normally: %s.", value.normal != 0 ? "on" : "off");
        else if (row.kind == Kind::Choice && at < row.choices.size()) ImGui::Text("Normally: %s.", row.choices[at]);
        else if (row.kind == Kind::Slider && value.normal == value.low && row.least != nullptr) ImGui::Text("Normally: %s.", row.least);
        else if (row.kind == Kind::Slider && value.normal == value.high && row.most != nullptr) ImGui::Text("Normally: %s.", row.most);
        else if (row.kind == Kind::Slider) {
            std::array<char, 64> number{};
            std::snprintf(number.data(), number.size(), row.format, value.normal);
            ImGui::Text("Normally: %s.", number.data());
        }
    }
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
}

// ---- Size and look

// The display scaling in ImGui's units: on Windows and Linux a window is measured in pixels, on a Mac in points already.
float MenuDisplayScale() {
    SDL_Window* window = nullptr;
    if (const ImGuiViewport* viewport = ImGui::GetMainViewport(); viewport != nullptr) window = SDL_GetWindowFromID(SDL_WindowID(uintptr_t(viewport->PlatformHandle)));
    if (window == nullptr) return 1.0f;
    const float scale = SDL_GetWindowDisplayScale(window), density = SDL_GetWindowPixelDensity(window);
    return scale > 0.0f && density > 0.0f ? std::clamp(scale / density, 1.0f, 4.0f) : 1.0f;
}

float MenuTextSize() {
    constexpr float kUsual = 16.0f;
    const float scale = MenuDisplayScale();
    const ImVec2 room = ImGui::GetMainViewport()->Size;
    const float grow = std::clamp(room.y / (1080.0f * scale), 1.0f, 1.6f);                                          // a big screen
    const float shrink = std::clamp(std::min(room.x / (560.0f * scale), room.y / (420.0f * scale)), 0.6f, 1.0f);  // a small window
    return std::max(kUsual * scale * grow * shrink, 11.0f);
}

std::vector<char> MenuFontFile() {
    static constexpr const char* kFiles[] = {
#if defined(_WIN32)
        "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
#elif defined(__APPLE__)
        "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf",
#else
        "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
#endif
    };
    for (const char* const name : kFiles) {
        std::ifstream file(name, std::ios::binary);
        if (!file) continue;
        std::vector<char> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const bool trueType = bytes.size() > 1024 && (std::memcmp(bytes.data(), "\0\1\0\0", 4) == 0 || std::memcmp(bytes.data(), "true", 4) == 0);
        if (trueType) return bytes;
    }
    return {};
}

ImFont* MenuAddFont(ImFontAtlas& atlas, const std::vector<char>& file, float size) {
    if (!file.empty()) {
        void* const copy = ImGui::MemAlloc(file.size());  // the atlas frees it
        std::memcpy(copy, file.data(), file.size());
        if (ImFont* const font = atlas.AddFontFromMemoryTTF(copy, int(file.size()), size)) return font;
    }
    ImFontConfig config;
    config.SizePixels = std::max(1.0f, std::round(size / 13.0f)) * 13.0f;  // ImGui's own is a pixel font of 13
    return atlas.AddFontDefault(&config);
}

constexpr float kMenuBig = 1.55f;
constexpr int kMenuColours = 32, kMenuVars = 9;

} // namespace

void Bind(const std::string& key, Value value) { g_menuValues[key] = std::move(value); }

void Show(Group group, const char* unfold) {
    MenuSetGroup(group);
    if (unfold == nullptr) return;
    g_menuUnfolded.insert(unfold);
    g_menuUnfold = unfold;
}

void Hide() { g_menuHide = true; }

void Leave() {
    for (auto& [key, value] : g_menuValues) if (value.leave) value.leave();
    g_menuOpening = true;
    g_menuBusy = false;
    g_menuStart = false;
    g_menuHide = false;
}

bool Back() {
    if (g_menuBusy) return true;  // ImGui closes the list or leaves the field
    if (g_menuSearch[0] == '\0') return false;
    g_menuSearch.fill('\0');
    g_menuFresh = true;
    return true;
}

void Navigate(bool on) {
    if (on == g_menuNavigates) return;
    g_menuNavigates = on;
    ImGuiIO& io = ImGui::GetIO();
    constexpr ImGuiConfigFlags kFlags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    if (on) io.ConfigFlags |= kFlags; else io.ConfigFlags &= ~kFlags;
}

void LoadFonts() {
    if (ImGui::GetCurrentContext() == nullptr) return;
    ImFontAtlas& atlas = *ImGui::GetIO().Fonts;
    if (atlas.Locked || g_menuFont != nullptr) return;
    if (atlas.Fonts.empty()) atlas.AddFontDefault();  // the first one is every other window's
    const std::vector<char> file = MenuFontFile();
    // Sharp at the display's scaling now; Look only shrinks or grows it from there.
    const float size = std::round(18.0f * MenuDisplayScale());
    g_menuFont = MenuAddFont(atlas, file, size);
    g_menuBigFont = MenuAddFont(atlas, file, std::round(size * kMenuBig));
}

Look::Look() {
    const float size = MenuTextSize();
    if (g_menuFont != nullptr && g_menuFont->FontSize > 0.0f) g_menuFont->Scale = size / g_menuFont->FontSize;
    if (g_menuBigFont != nullptr && g_menuBigFont->FontSize > 0.0f) g_menuBigFont->Scale = size * kMenuBig / g_menuBigFont->FontSize;
    ImGui::PushFont(g_menuFont);  // null: the first font
    int vars = 0, colours = 0;
    const auto var = [&](ImGuiStyleVar which, auto value) { ImGui::PushStyleVar(which, value); ++vars; };
    const auto colour = [&](ImGuiCol which, const ImVec4& value) { ImGui::PushStyleColor(which, value); ++colours; };
    var(ImGuiStyleVar_FramePadding, ImVec2(Em(0.55f), Em(0.3f)));
    var(ImGuiStyleVar_ItemSpacing, ImVec2(Em(0.5f), Em(0.35f)));
    var(ImGuiStyleVar_WindowPadding, ImVec2(Em(0.7f), Em(0.6f)));
    var(ImGuiStyleVar_FrameRounding, Em(0.3f));
    var(ImGuiStyleVar_PopupRounding, Em(0.3f));
    var(ImGuiStyleVar_ScrollbarSize, Em(0.85f));
    var(ImGuiStyleVar_GrabMinSize, Em(0.8f));
    var(ImGuiStyleVar_FrameBorderSize, 0.0f);
    var(ImGuiStyleVar_DisabledAlpha, 0.45f);
    colour(ImGuiCol_Text, kMenuText);
    colour(ImGuiCol_TextDisabled, kMenuDim);
    colour(ImGuiCol_WindowBg, kMenuPanel);
    colour(ImGuiCol_ChildBg, kMenuNone);
    colour(ImGuiCol_PopupBg, kMenuInk);
    colour(ImGuiCol_Border, kMenuLine);
    colour(ImGuiCol_FrameBg, kMenuField);
    colour(ImGuiCol_FrameBgHovered, kMenuField2);
    colour(ImGuiCol_FrameBgActive, kMenuField2);
    colour(ImGuiCol_TitleBg, kMenuInk);
    colour(ImGuiCol_TitleBgActive, kMenuInk);
    colour(ImGuiCol_ScrollbarBg, kMenuNone);
    colour(ImGuiCol_ScrollbarGrab, kMenuField2);
    colour(ImGuiCol_ScrollbarGrabHovered, kMenuDim);
    colour(ImGuiCol_ScrollbarGrabActive, kMenuDim);
    colour(ImGuiCol_CheckMark, kMenuOn);
    colour(ImGuiCol_SliderGrab, kMenuOn);
    colour(ImGuiCol_SliderGrabActive, kMenuText);
    colour(ImGuiCol_Button, kMenuField);
    colour(ImGuiCol_ButtonHovered, kMenuField2);
    colour(ImGuiCol_ButtonActive, kMenuLine);
    colour(ImGuiCol_Header, kMenuField);
    colour(ImGuiCol_HeaderHovered, kMenuField2);
    colour(ImGuiCol_HeaderActive, kMenuField2);
    colour(ImGuiCol_Separator, kMenuLine);
    colour(ImGuiCol_Tab, kMenuField);
    colour(ImGuiCol_TabHovered, kMenuField2);
    colour(ImGuiCol_TableHeaderBg, kMenuField);
    colour(ImGuiCol_TableBorderStrong, kMenuLine);
    colour(ImGuiCol_TableBorderLight, kMenuLine);
    colour(ImGuiCol_TextSelectedBg, MenuColour(0x36C5B4, 0.45f));
    colour(ImGuiCol_NavCursor, kMenuOn);
    IM_ASSERT(vars == kMenuVars && colours == kMenuColours);
}
Look::~Look() {
    ImGui::PopStyleColor(kMenuColours);
    ImGui::PopStyleVar(kMenuVars);
    ImGui::PopFont();
}

void PushBig() { ImGui::PushFont(g_menuBigFont); }
void PopBig() { ImGui::PopFont(); }

void Warning(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, kMenuRestart);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

Wishes Draw(const std::string& version, const std::string& build) {
    MenuPrepare();
    Wishes wishes;
    const Look look;
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiViewport* const viewport = ImGui::GetMainViewport();
    const float margin = std::min(Em(1.2f), viewport->Size.y * 0.02f);
    const ImVec2 size(std::min(viewport->Size.x - 2.0f * margin, Em(68.0f)), std::min(viewport->Size.y - 2.0f * margin, Em(46.0f)));
    const bool narrow = size.x < Em(46.0f);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    if (ImGui::Begin("MKW100 settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse)) {
        // What it is, the search, and the way out.
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("MKW100");
        ImGui::SameLine();
        ImGui::TextDisabled("%s", version.c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s%sCHANGELOG.md in the mkw100 folder says what is new.", build.empty() ? "" : ("Built from " + build).c_str(), build.empty() ? "" : "\n");
        }
        const float padding = 2.0f * ImGui::GetStyle().FramePadding.x, gap = ImGui::GetStyle().ItemSpacing.x;
        const float out = ImGui::CalcTextSize("Hide (F10)").x + ImGui::CalcTextSize("Exit game").x + 2.0f * padding + gap;
        const float find = narrow ? 0.0f : Em(15.0f) + gap;
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - out - find));
        const auto search = [&](float width) {
            if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(width);
            if (ImGui::InputTextWithHint("##find", "Find a setting", g_menuSearch.data(), g_menuSearch.size())) {
                g_menuFresh = true;
                g_menuPointed = nullptr;
            }
        };
        if (!narrow) {
            search(Em(15.0f));
            ImGui::SameLine();
        }
        if (ImGui::Button("Hide (F10)")) wishes.hide = true;
        ImGui::SameLine();
        if (ImGui::Button("Exit game")) wishes.quit = true;
        if (narrow) {
            search(-FLT_MIN);
            MenuDrawGroups(true);
        }
        ImGui::Separator();

        const float help = ImGui::GetTextLineHeightWithSpacing() * (size.y < Em(30.0f) ? 2.6f : 4.2f);
        // The last line, as long as something changed needs a restart.
        const bool waiting = std::any_of(g_menuEntries.begin(), g_menuEntries.end(), [](const MenuEntry& e) { return MenuShown(e) && MenuWaiting(e); });
        const float last = waiting ? ImGui::GetTextLineHeightWithSpacing() : 0.0f;
        const float middle = std::max(ImGui::GetContentRegionAvail().y - help - last - 2.0f * ImGui::GetStyle().ItemSpacing.y, Em(6.0f));
        if (!narrow) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, kMenuSide);
            if (ImGui::BeginChild("groups", ImVec2(Em(13.0f), middle), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding)) MenuDrawGroups(false);
            ImGui::EndChild();
            ImGui::PopStyleColor();
            ImGui::SameLine();
        }
        if (ImGui::BeginChild("page", ImVec2(0.0f, middle), ImGuiChildFlags_NavFlattened | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            if (g_menuFresh) ImGui::SetScrollY(0.0f);
            g_menuFresh = false;
            if (g_menuSearch[0] != '\0') MenuDrawFound(); else MenuDrawPage();
        }
        ImGui::EndChild();
        ImGui::Separator();
        if (ImGui::BeginChild("help", ImVec2(0.0f, -last), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav)) MenuDrawHelp();
        ImGui::EndChild();
        if (waiting) Warning("Restart the game to use your changes.");
    }
    ImGui::End();
    g_menuOpening = false;

    // L1 and R1 go through the groups, Start closes the menu once it is up again (down, the game would pause).
    const bool list = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    g_menuBusy = list || ImGui::IsAnyItemActive();
    if (!g_menuBusy && g_menuNavigates) {
        constexpr int kGroups = int(Group::Count);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) MenuSetGroup(Group((int(g_menuGroup) + 1) % kGroups));
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) MenuSetGroup(Group((int(g_menuGroup) + kGroups - 1) % kGroups));
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) g_menuStart = true;
        if (g_menuStart && ImGui::IsKeyReleased(ImGuiKey_GamepadStart)) wishes.hide = true;
    }
    // Closed by a key or gamepad button: only once that is up again, or the game would take it for its own (A picks something in its menus).
    g_menuHide |= wishes.hide;
    const bool held = ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown) || ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter) || ImGui::IsKeyDown(ImGuiKey_Space);
    wishes.hide = g_menuHide && !held;
    if (wishes.hide) g_menuHide = false;
    return wishes;
}

} // namespace SettingsMenu
