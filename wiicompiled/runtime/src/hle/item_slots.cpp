// mkw100: item probabilities for races of more than 12 players.
//
// ItemSlot.bin holds one row of item weights per race position, 12 rows (0x26 bytes: 19 items x
// u16). The item table object (global 0x809C3670) loads it into `new u16[rows][19]` tables
// (0x807BA9D8; {rows, table*} pairs at +0x10 and +0x18), then 0x807BAD20 remaps each table in
// place to one row per player: row i = file row map[playerCount][i] - 1, from a static map at
// 0x808A6338 that covers player counts 1..12 only. With more players it reads past the map and
// writes rows 12.. past the 12-row allocation (it broke the next heap block at 24 players).
//
// For more than 12 players the remap is done here instead: the table becomes a game-allocated
// `count`-row table, and position i (0-based) gets the file row LocalVs::ItemRowFor picks for the
// "item_distribution" setting (default "generous"), for the player table only; the CPU table
// always uses "even": i * rows / count, the 12 rows spread evenly over the field (positions 1-2 of
// 24 share row 1, 23-24 share row 12). A gameplay choice,
// not a reconstruction: the game has no data for 13+ players. Up to 12 players the game's own remap
// runs unchanged.

#include "kart_workers.h"
#include "abi_bridge.h"
#include "hle/knockout.h"
#include "hle/mod_build.h"
#include "hle/netplay.h"
#include "local_vs.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "settings_menu.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <locale>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr uint32_t kItemMapPlayers = 12;  // the static remap covers 1..12 players
constexpr uint32_t kPlayerCountOffset = 0x44;  // u32, the item table object's player count
constexpr uint32_t kRowBytes = 0x26;      // 19 items x u16
constexpr uint32_t kFeverRowBytes = 0x56; // Item Fever's 43 items x u16 (its patches: mulli 0x56 at 0x807BAD5C)
constexpr uint32_t kCloudColumn = 14 * 2;  // Thunder Cloud (ItemId 14), u16, same column with Item Fever
constexpr uint32_t kCpuTableOffset = 0x18;  // {rows, table*} of the CPU table; the player table is at +0x10
constexpr uint32_t kNewArray = 0x80229DF0;     // operator new[](size), the current heap
constexpr uint32_t kDeleteArray = 0x80229EE0;  // operator delete[](void*)

uint32_t CallGuest(CpuContext* ctx, uint32_t function, uint32_t argument) {
    ctx->gpr[3] = argument;
    InvokeIndirectCpu(function, ctx);
    return ctx->gpr[3];
}

// How much more or less often than usual each item comes, in the places that can get it: for the human racers (the player table) and
// the computer racers (the CPU table), each for the front, middle and back third of the field. F10 "Item odds" ([local_vs]
// item_odds_you, item_odds_cpu) and --item-odds=, --item-odds-you=, --item-odds-cpu= (this run only, they come first). Offline.
// The text is item:times,... or item:front:middle:back,...: "bullet:3,star:0.5:1:4".
// It multiplies what the game and item_distribution made of the table: the game's own item choice (Frantic: strong items x4, weak
// ones x0.25; Basic: weak ones x8, middle ones x0.25, strong ones never) is worked into every row of both tables as they load
// (Item::SlotData::ProcessTable 0x807BA9D8), before the rows are spread over the field. What blocks a pull (timers, limits, the
// redone roll, item_limits.cpp) comes after all this.
struct OddsItem { const char* key; const char* name; };
constexpr std::array<OddsItem, 19> kOddsItems{{{"green", "Green Shell"}, {"red", "Red Shell"}, {"banana", "Banana"},
    {"fakebox", "Fake Item Box"}, {"mushroom", "Mushroom"}, {"triplemushroom", "Triple Mushrooms"}, {"bomb", "Bob-omb"},
    {"blueshell", "Blue Shell"}, {"lightning", "Lightning"}, {"star", "Star"}, {"golden", "Golden Mushroom"}, {"mega", "Mega Mushroom"},
    {"blooper", "Blooper"}, {"pow", "POW Block"}, {"cloud", "Thunder Cloud"}, {"bullet", "Bullet Bill"},
    {"triplegreen", "Triple Green Shells"}, {"triplered", "Triple Red Shells"}, {"triplebanana", "Triple Bananas"}}};
constexpr double kMostOdds = 100.0;
constexpr uint32_t kSlotsOnline = 0x809C38B9, kSlotsVersus = 0x809C38BA, kSlotsBattle = 0x809C38BB;  // u8 flags Init chooses by

using ItemOdds = std::array<std::array<double, 3>, kOddsItems.size()>;  // [item][front, middle, back]
constexpr ItemOdds UsualOdds() {
    ItemOdds odds{};
    for (auto& item : odds) item = {1.0, 1.0, 1.0};
    return odds;
}
enum OddsFor : size_t { kOddsYou, kOddsCpu };

std::mutex g_oddsLock;  // F10 draws on another thread than the race
std::array<std::optional<ItemOdds>, 2> g_oddsThisRun;  // from the command line

// All of the text as a number, with a point in every language. Not std::from_chars: Apple's library has it for decimals from macOS 26 on only.
std::optional<double> ParseDecimal(std::string_view text) {
    std::istringstream in{std::string(text)};
    in.imbue(std::locale::classic());
    double value = 0;
    if (!(in >> std::noskipws >> value) || in.peek() != std::istringstream::traits_type::eof()) return std::nullopt;
    return value;
}

// An empty text is the usual odds. nullopt: not such a text.
std::optional<ItemOdds> ParseOdds(std::string_view rest) {
    ItemOdds odds = UsualOdds();
    while (!rest.empty()) {
        const size_t comma = rest.find(',');
        std::string_view one = rest.substr(0, comma);
        rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
        size_t colon = one.find(':');
        const auto item = std::find_if(kOddsItems.begin(), kOddsItems.end(), [&](const OddsItem& i) { return one.substr(0, colon) == i.key; });
        if (item == kOddsItems.end() || colon == std::string_view::npos) return std::nullopt;
        std::array<double, 3> times{};
        size_t count = 0;
        while (colon != std::string_view::npos) {
            one.remove_prefix(colon + 1);
            colon = one.find(':');
            const std::optional<double> value = ParseDecimal(one.substr(0, colon));
            if (count == times.size() || !value || !(*value >= 0 && *value <= kMostOdds)) return std::nullopt;
            times[count++] = *value;
        }
        if (count == 1) times[1] = times[2] = times[0];
        else if (count != 3) return std::nullopt;
        odds[size_t(item - kOddsItems.begin())] = times;
    }
    return odds;
}

std::string OddsText(const ItemOdds& odds) {
    std::string text;
    for (size_t i = 0; i < odds.size(); ++i) {
        const auto& t = odds[i];
        if (t[0] == 1.0 && t[1] == 1.0 && t[2] == 1.0) continue;
        char one[96];
        if (t[0] == t[1] && t[1] == t[2]) std::snprintf(one, sizeof(one), "%s:%g", kOddsItems[i].key, t[0]);
        else std::snprintf(one, sizeof(one), "%s:%g:%g:%g", kOddsItems[i].key, t[0], t[1], t[2]);
        text += (text.empty() ? "" : ",") + std::string(one);
    }
    return text;
}

// The F10 settings, read from Config.toml the first time. With g_oddsLock held.
std::array<ItemOdds, 2>& OddsSettings() {
    static std::array<ItemOdds, 2> settings = [] {
        const auto& c = RuntimeConfigFile::Get();
        const auto read = [](const char* key, const std::optional<std::string>& text) {
            const auto odds = ParseOdds(text.value_or(""));
            if (!odds) RT_LOGF("item-slots", "Config.toml: %s = \"%s\" is not understood, the usual odds are used\n", key, text->c_str());
            return odds.value_or(UsualOdds());
        };
        return std::array<ItemOdds, 2>{read("item_odds_you", c.localVsItemOddsYou), read("item_odds_cpu", c.localVsItemOddsCpu)};
    }();
    return settings;
}

void ApplyItemOdds(uint32_t table, bool cpuTable, uint32_t places, uint32_t rowBytes) {
    if (Netplay::Active()) return;
    const size_t whose = cpuTable ? kOddsCpu : kOddsYou;
    ItemOdds odds;
    {
        std::lock_guard lock(g_oddsLock);
        odds = g_oddsThisRun[whose] ? *g_oddsThisRun[whose] : OddsSettings()[whose];
    }
    if (odds == UsualOdds()) return;  // nothing set: the table stays as it is
    const uint32_t weights = Memory::Read32(table + 4);
    if (weights == 0) return;
    RT_LOGF("item-slots", "%s odds for %u places: %s\n", cpuTable ? "computer racers'" : "human racers'", places, OddsText(odds).c_str());
    for (uint32_t place = 0; place < places; ++place) {
        const uint32_t part = place * 3 / places;
        uint32_t sum = 0;  // the game counts it in 16 bits: at most 19 x 3000 here, 24 more items as they are with Item Fever
        for (uint32_t i = 0; i < rowBytes / 2; ++i) {
            const uint32_t at = weights + place * rowBytes + 2 * i, usual = Memory::Read16(at);
            uint32_t weight = usual;
            if (i < odds.size() && usual != 0 && odds[i][part] != 1.0) {
                weight = odds[i][part] == 0.0 ? 0 : uint32_t(std::clamp(usual * odds[i][part] + 0.5, 1.0, 3000.0));
                Memory::Write16(at, uint16_t(weight));
            }
            sum += weight;
        }
        if (sum == 0) Memory::Write16(weights + place * rowBytes + 2 * 4, 1);  // nothing left: a mushroom
    }
}

} // namespace

bool ItemSlots_ParseArgument(std::string_view arg) {
    const auto take = [&](std::string_view option, bool you, bool cpu) {
        if (!arg.starts_with(option)) return false;
        const std::string_view text = arg.substr(option.size());
        const auto odds = text.empty() ? std::nullopt : ParseOdds(text);
        if (!odds) {
            std::string names;
            for (const OddsItem& i : kOddsItems) names += std::string(names.empty() ? "" : ", ") + i.key;
            throw std::invalid_argument(std::string(option) + " expects item:times,... with times from 0 to 100, for example bullet:3,star:0.5, or "
                                        "three numbers for the front, middle and back of the field, star:0.5:1:4. Items: " + names);
        }
        std::lock_guard lock(g_oddsLock);
        if (you) g_oddsThisRun[kOddsYou] = odds;
        if (cpu) g_oddsThisRun[kOddsCpu] = odds;
        return true;
    };
    return take("--item-odds=", true, true) || take("--item-odds-you=", true, false) || take("--item-odds-cpu=", false, true);
}

// F10, Items, "Item odds" (settings_menu.h).
namespace {
bool g_oddsUnsaved = false;
void SaveItemOdds() {
    if (!g_oddsUnsaved) return;
    std::array<std::string, 2> text;
    {
        std::lock_guard lock(g_oddsLock);
        for (size_t w = 0; w < 2; ++w) text[w] = OddsText(OddsSettings()[w]);
    }
    RuntimeConfigFile::WriteSetting("local_vs", "item_odds_you", RuntimeConfigFile::FormatString(text[kOddsYou]));
    RuntimeConfigFile::WriteSetting("local_vs", "item_odds_cpu", RuntimeConfigFile::FormatString(text[kOddsCpu]));
    g_oddsUnsaved = false;
}
int g_oddsParts = -1;  // different ones for the front, middle and back: 1; -1: go by what is set

void DrawItemOdds(float) {
    static int whose = 0;
    int& parts = g_oddsParts;
    if (!ImGui::IsAnyItemActive()) SaveItemOdds();  // not at every key while a number is typed
    std::array<ItemOdds, 2> odds;
    bool thisRun = false;
    {
        std::lock_guard lock(g_oddsLock);
        odds = OddsSettings();
        thisRun = g_oddsThisRun[kOddsYou] || g_oddsThisRun[kOddsCpu];
    }
    const bool usual = odds[kOddsYou] == UsualOdds() && odds[kOddsCpu] == UsualOdds();
    static constexpr ImVec4 kFieldItemColour(1.0f, 0.75f, 0.45f, 1.0f);
    ImGui::TextUnformatted("1 = its usual rate, 2 = about twice that, 0 = never. Offline, from the next race.");
    ImGui::TextUnformatted("The usual rate is not the same for you and computer racers, so 1 and 1 does not mean equal:");
    ImGui::PushStyleColor(ImGuiCol_Text, kFieldItemColour);
    ImGui::TextUnformatted("* hits many or everybody: past 12 racers computer racers get it far less often, or it would never stop.");
    ImGui::PopStyleColor();
    ImGui::TextUnformatted("The other items: yours follow \"Item distribution\" above, computer racers always use Even.");
    ImGui::TextUnformatted("They multiply what the game's item choice (Recommended, Frantic, Basic) and Item distribution give.");
    ImGui::TextUnformatted("An item stays out of the places that never get it.");
    if (thisRun) ImGui::TextUnformatted("This run was started with odds of its own (--item-odds): those count until you close the game.");
    bool changed = false;
    if (parts < 0) {
        parts = 0;
        for (const ItemOdds& o : odds) for (const auto& t : o) if (t[0] != t[1] || t[1] != t[2]) parts = 1;
    }
    bool byPart = parts == 1;
    if (ImGui::Checkbox("Different for the front, middle and back of the field", &byPart)) {
        parts = byPart ? 1 : 0;
        if (!byPart) {  // one number again: the middle's
            for (ItemOdds& o : odds) for (auto& t : o) t[0] = t[2] = t[1];
            changed = true;
        }
    }
    if (byPart) {
        ImGui::RadioButton("You", &whose, int(kOddsYou));
        ImGui::SameLine();
        ImGui::RadioButton("Computer racers", &whose, int(kOddsCpu));
    }
    ImGui::BeginDisabled(usual);
    if (ImGui::Button("Reset all to 1")) {
        odds = {UsualOdds(), UsualOdds()};
        changed = true;
    }
    ImGui::EndDisabled();
    const auto field = [&](int id, double& times) {  // whether it was changed
        ImGui::TableNextColumn();
        ImGui::PushID(id);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7.5f);
        const bool own = times != 1.0;
        if (own) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.3f, 1.0f));
        const bool edited = ImGui::InputDouble("##times", &times, 0.5, 0.0, "%.4g");
        if (own) ImGui::PopStyleColor();
        ImGui::PopID();
        if (edited) times = times >= 0.0 ? std::min(times, kMostOdds) : 0.0;
        return edited;
    };
    ImGui::PushTextWrapPos(-1.0f);  // text in a table's columns does not wrap
    if (ImGui::BeginTable("odds", byPart ? 4 : 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("Item");
        for (const char* name : {byPart ? "Front third" : "You", byPart ? "Middle third" : "Computer racers"}) ImGui::TableSetupColumn(name);
        if (byPart) ImGui::TableSetupColumn("Back third");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < kOddsItems.size(); ++i) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (const std::string_view key = kOddsItems[i].key; key == "blueshell" || key == "lightning" || key == "blooper" || key == "pow") {
                ImGui::TextColored(kFieldItemColour, "%s *", kOddsItems[i].name);  // item_limits.cpp, kRarerFieldItems
            } else {
                ImGui::TextUnformatted(kOddsItems[i].name);
            }
            ImGui::PushID(int(i));
            if (byPart) {
                for (int part = 0; part < 3; ++part) changed |= field(10 * whose + part, odds[size_t(whose)][i][size_t(part)]);
            } else {
                for (int w = 0; w < 2; ++w) {
                    auto& times = odds[size_t(w)][i];
                    if (field(10 * w, times[0])) {
                        times[1] = times[2] = times[0];
                        changed = true;
                    }
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopTextWrapPos();
    if (changed) {
        std::lock_guard lock(g_oddsLock);
        OddsSettings() = odds;
        g_oddsUnsaved = true;
    }
}
} // namespace

void ItemSlots_BindSettings() {
    SettingsMenu::Bind("local_vs.item_odds", {.changed = [] {
                                                  std::lock_guard lock(g_oddsLock);
                                                  return OddsSettings()[kOddsYou] != UsualOdds() || OddsSettings()[kOddsCpu] != UsualOdds();
                                              },
                                              .reset = [] {
                                                  {
                                                      std::lock_guard lock(g_oddsLock);
                                                      OddsSettings() = {UsualOdds(), UsualOdds()};
                                                  }
                                                  g_oddsParts = 0;
                                                  g_oddsUnsaved = true;
                                                  SaveItemOdds();
                                              },
                                              .draw = DrawItemOdds,
                                              .leave = SaveItemOdds});
}

// void ItemSlotTable::remap(ItemSlotTable* this, {u32 rows; u16* table;}* table)
extern "C" void ItemSlotTable_Remap_807bad20(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3];
    const uint32_t table = ctx->gpr[4];
    const uint32_t count = Memory::Read32(self + kPlayerCountOffset);
    if (count <= kItemMapPlayers) {
        MKW_GUEST_NEXT(807BAD20)(ctx);
        ApplyItemOdds(table, table == self + kCpuTableOffset, count, ModBuild::HasKnownItemFeverCode() ? kFeverRowBytes : kRowBytes);
        return;
    }
    // Item Fever (alone or in Retro Rewind) widens every row to its 43 items. A 0x26-byte remap
    // there took each position's weights from the wrong bytes (Mega Mushrooms up front) and made a
    // table Item Fever then read and wrote past, into the next heap block (garbage item objects:
    // crashes in Item::PlayerObj::UseItem at 24 racers with some items).
    const uint32_t rowBytes = ModBuild::HasKnownItemFeverCode() ? kFeverRowBytes : kRowBytes;
    const uint32_t rows = Memory::Read32(table);
    const uint32_t source = Memory::Read32(table + 4);
    if (rows == 0 || source == 0) {
        throw std::runtime_error("mkw100 item slots: empty item table");
    }
    std::vector<uint8_t> file(rows * rowBytes);
    for (uint32_t i = 0; i < file.size(); ++i) {
        file[i] = Memory::Read8(source + i);
    }

    const CpuContext saved = *ctx;
    const uint32_t remapped = CallGuest(ctx, kNewArray, count * rowBytes);
    if (remapped == 0) {
        throw std::runtime_error("mkw100 item slots: out of memory for the item table");
    }
    // The setting is for human racers (the player table, +0x10). The CPU table (+0x18) stays Even:
    // Generous for 250 CPUs meant more strong items in play, 12% fewer FPS at 255 racers.
    const bool cpuTable = table == self + kCpuTableOffset;
    const auto distribution = cpuTable ? LocalVs::ItemDistribution::Even : LocalVs::CurrentItemDistribution();
    // Generous moves the back rows forward so more racers get the strong items, but it moved the
    // Thunder Cloud, the one item that hurts its holder, forward too (2nd of 24 got the 12-player
    // 3rd-place odds). There a position's cloud weight is the lower of its Generous and its Even
    // row's: never more than Even gives, never more than before, and the first four of 24 get none.
    const bool stingyCloud = distribution == LocalVs::ItemDistribution::Generous && !LocalVs::MegaCloud();  // a good item then
    for (uint32_t position = 0; position < count; ++position) {
        const uint32_t row = LocalVs::ItemRowFor(position, count, rows, distribution);
        for (uint32_t i = 0; i < rowBytes; ++i) {
            Memory::Write8(remapped + position * rowBytes + i, file[row * rowBytes + i]);
        }
        if (stingyCloud) {
            const uint32_t even = LocalVs::ItemRowFor(position, count, rows, LocalVs::ItemDistribution::Even);
            const auto weight = [&](uint32_t r) {
                return uint16_t(file[r * rowBytes + kCloudColumn] << 8 | file[r * rowBytes + kCloudColumn + 1]);
            };
            Memory::Write16(remapped + position * rowBytes + kCloudColumn, std::min(weight(row), weight(even)));
        }
    }
    static bool logged[2] = {};
    if (!logged[cpuTable]) {
        logged[cpuTable] = true;
        std::string clouds;  // "place:weight" for the places that can roll a Thunder Cloud
        for (uint32_t position = 0; position < count; ++position) {
            if (const uint32_t w = Memory::Read16(remapped + position * rowBytes + kCloudColumn)) {
                clouds += " " + std::to_string(position + 1) + ":" + std::to_string(w);
            }
        }
        RT_LOGF("item-slots", "%s item table: %u rows for %u racers, distribution %u; cloud /200 by place:%s\n",
                cpuTable ? "CPU" : "player", rows, count, uint32_t(distribution), clouds.c_str());
    }
    Memory::Write32(table + 4, remapped);
    ApplyItemOdds(table, cpuTable, count, rowBytes);
    CallGuest(ctx, kDeleteArray, source);
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x807BAD20, ItemSlotTable_Remap_807bad20, "ItemSlotTable_Remap_807bad20");

// Retro Rewind overlays ItemSlotTable::DecideRouletteItem (0x807BB8D0): it reads the roulette list
// of the racer's position from a 12-row table (+0x2C, 0x50 per row) that its own build code makes,
// so position 13+ read past it (24 racers: a garbage list, then a garbage item count crashed).
// Under a mod overlay, past 12 players the position is mapped to the row the item tables use for
// it. The base game's own function is left alone.
extern "C" void ItemSlotTable_DecideRouletteItem_807bb8d0(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): in the game's order
    static const bool overlaid = GuestFunctions::NextTranslation(MKW_GADDR(807BB8D0)) !=
                                 GuestFunctions::BaseTranslation(MKW_GADDR(807BB8D0));
    const uint32_t count = Memory::Read32(ctx->gpr[3] + kPlayerCountOffset);
    const uint32_t position = Knockout::PlaceInField(ctx->gpr[5], count);  // as ItemSlot_DecideItem (item_limits.cpp)
    if (overlaid && count > kItemMapPlayers && position > kItemMapPlayers && position <= count) {
        ctx->gpr[5] = LocalVs::ItemRowFor(position - 1, count, kItemMapPlayers) + 1;
    }
    MKW_GUEST_NEXT(807BB8D0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807BB8D0, ItemSlotTable_DecideRouletteItem_807bb8d0,
                           "ItemSlotTable_DecideRouletteItem_807bb8d0");

// Item::SlotData::Init (0x807BAF48) loads the player and CPU item tables (+0x10, +0x18) three ways:
// online (0x809C38B9 set) and offline with 0x809C38BA set (VS, battle) remap them to one row per
// player (0x807BAD20 above); offline with 0x809C38BA clear (Grand Prix) leaves them as the file's
// 12 rows, so past 12 players a position read past the table (100 racers, last place: green
// shells). There the remap is run after Init, as the other paths do.
extern "C" void ItemSlotData_Init_807baf48(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3];
    MKW_GUEST_NEXT(807BAF48)(ctx);
    if (Memory::Read8(kSlotsOnline) != 0 || Memory::Read8(kSlotsVersus) != 0) return;  // already remapped
    if (Memory::Read32(self + kPlayerCountOffset) <= kItemMapPlayers) {
        if (Memory::Read8(kSlotsBattle) != 0) return;  // tables of its own
        for (const uint32_t table : {0x10u, kCpuTableOffset}) {  // the file's rows, one for each place
            ApplyItemOdds(self + table, table == kCpuTableOffset, Memory::Read32(self + table), ModBuild::HasKnownItemFeverCode() ? kFeverRowBytes : kRowBytes);
        }
        return;
    }
    const CpuContext saved = *ctx;
    for (const uint32_t table : {0x10u, 0x18u}) {
        *ctx = saved;
        ctx->gpr[3] = self;
        ctx->gpr[4] = self + table;
        InvokeIndirectCpu(MKW_GADDR(807BAD20), ctx);
    }
    *ctx = saved;
}
REGISTER_NATIVE_WRAPPER_AS(0x807BAF48, ItemSlotData_Init_807baf48, "ItemSlotData_Init_807baf48");
