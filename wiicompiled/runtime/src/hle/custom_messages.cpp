// mkw100: runtime messages for text the game's BMG files do not have. See custom_messages.h.
//
// Places: Race.bmg has "1st".."12th" (1301..1312) and nothing past it; results rows of 13th and
// beyond show message PlaceBmg(place) instead, "13th", "21st", ..., with the INF entry (font) of
// 1312. Ids 0x00FF0000 + place reach no BMG file; msg indices 0x5000 + place stay below the team
// messages (0x7D00..) and clear of vs_racers_option.cpp's 0x7FFE/0x7FFF.

#include "custom_messages.h"

#include "guest_abi/array_overflow.h"
#include "guest_abi/player_slots.h"
#include "memory.h"

#include <array>
#include <algorithm>
#include <string>

namespace {

constexpr uint32_t kPlaceBmgBase = 0x00FF0000;
constexpr uint32_t kTeamBmgBase = 0x00FE0000;   // + colour index
constexpr uint32_t kTeamIndexBase = 0x7D00;     // msg indices 0x7D00..0x7D17
constexpr uint32_t kTeamFontBmg = 9501;         // Common.bmg: the player name
constexpr uint32_t kTeams = 12;
// Per colour, the plain name (total scoring) then the "avg" one (average scoring); at most 15
// characters (kTeamTextBytes).
constexpr uint32_t kTeamMessages = 2 * kTeams;
constexpr const char* kTeamNames[kTeamMessages] = {
    "Red Team", "Orange Team", "Yellow Team", "Green Team", "Blue Team", "Purple Team", "Pink Team", "Cyan Team",
    "Lime Team", "Brown Team", "White Team", "Magenta Team",
    "Red Team avg", "Orange Team avg", "Yellow Team avg", "Green Team avg",
    "Blue Team avg", "Purple Team avg", "Pink Team avg", "Cyan Team avg",
    "Lime Team avg", "Brown Team avg", "White Team avg", "Magenta Tm avg"};
// Runtime labels per colour (the pre-race team screen): text rewritten before each use.
constexpr uint32_t kTeamLabelBmgBase = kTeamBmgBase + 0x100;
constexpr uint32_t kTeamLabelIndexBase = 0x7D40;  // ..0x7D67, above the places and the names
constexpr uint32_t kTeamLabelBytes = 96;            // 47 characters
constexpr uint32_t kPlaceIndexBase = 0x5000;
constexpr uint32_t kFirstPlace = 13;
constexpr uint32_t kLastPlace = PlayerSlots::kMaxPlayers;
constexpr uint32_t kPlaceFontBmg = 1312;      // Race.bmg "12th"
constexpr uint32_t kTextBytes = 16;           // per place, UTF-16BE with terminator
// After vs_racers_option.cpp's label and help strings at kMenuText.
constexpr uint32_t kPlaceText = ArrayOverflow::kMenuText + 0x10000;  // 10228 x 16 bytes, past every other user of the span
constexpr uint32_t kTeamText = ArrayOverflow::kMenuText + 0x1740;  // 24 x 32 bytes
constexpr uint32_t kTeamTextBytes = 32;
static_assert(kPlaceText + (PlayerSlots::kMaxPlayers - 13 + 1) * 16 <= ArrayOverflow::kMenuText + 0x40000);  // 13th..10240th
static_assert(kPlaceIndexBase + kLastPlace < kTeamIndexBase);
static_assert(kTeamText + kTeamMessages * kTeamTextBytes <= ArrayOverflow::kMenuText + 0x1A40);
// 0-11 teams; 12-19 team screen; 20 racers value; 21-22 Mirror (200cc); 23-24 Impossible; 25-26 Very Hard;
// 27-30 the 200cc GP texts (vs_racers_option.cpp); 31 the online racers row (netplay_wfc.cpp); 32 "OUT!" (knockout.cpp).
constexpr uint32_t kTeamLabelText = ArrayOverflow::kMenuText + 0x3000;  // free up to the speedometer (+0x4000)
constexpr uint32_t kTeamLabelSlots = 40;
static_assert(kTeamLabelText + kTeamLabelSlots * kTeamLabelBytes <= ArrayOverflow::kMenuText + 0x4000);
static_assert(kTeamIndexBase + kTeamMessages <= kTeamLabelIndexBase && kTeamLabelIndexBase + kTeamLabelSlots < 0x7FFE);

// Racer names (RacerNameBmg, online results): ids 0x00FD0000 + racer, msg indices 0x7900 + racer
// (above the places' 0x5000..0x7800, below the teams' 0x7D00), the first 1024 racers, text past the
// places' span (1024 x 32 bytes).
constexpr uint32_t kRacerNameBmgBase = 0x00FD0000;
constexpr uint32_t kRacerNameIndexBase = 0x7900;
constexpr uint32_t kRacerNames = PlayerSlots::kMaxPlayers < 1024 ? PlayerSlots::kMaxPlayers : 1024;
constexpr uint32_t kRacerNameBytes = 32;  // 15 characters and the terminator, UTF-16BE
constexpr uint32_t kRacerNameText = ArrayOverflow::kMenuText + 0x40000;
static_assert(kRacerNameText + kRacerNames * kRacerNameBytes <= ArrayOverflow::kPowView);
static_assert(kRacerNameIndexBase > kPlaceIndexBase + kLastPlace);
static_assert(kRacerNameIndexBase + kRacerNames <= kTeamIndexBase);
std::array<uint32_t, kRacerNames> g_racerNameFontIndex{};

std::array<uint32_t, kLastPlace + 1> g_fontIndex{};  // msg index of 1312 in the holder that asked
std::array<uint32_t, kTeamMessages> g_teamFontIndex{};
std::array<uint32_t, kTeamLabelSlots> g_teamLabelFontIndex{};
std::array<uint32_t, kTeamLabelSlots> g_teamLabelFont{};  // font BMG per slot (0: kTeamFontBmg)
bool g_written = false;

void WriteTexts() {
    if (g_written) return;
    g_written = true;
    for (uint32_t place = kFirstPlace; place <= kLastPlace; ++place) {
        const uint32_t tens = place % 100, ones = place % 10;
        const char* suffix = (tens >= 11 && tens <= 13) ? "th" : ones == 1 ? "st" : ones == 2 ? "nd" : ones == 3 ? "rd" : "th";
        const std::string text = std::to_string(place) + suffix;
        const uint32_t base = kPlaceText + (place - kFirstPlace) * kTextBytes;
        for (uint32_t i = 0; i <= text.size(); ++i) Memory::Write16(base + 2 * i, i < text.size() ? uint8_t(text[i]) : 0);
    }
    for (uint32_t team = 0; team < kTeamMessages; ++team) {
        const std::string text = kTeamNames[team];
        const uint32_t base = kTeamText + team * kTeamTextBytes;
        for (uint32_t i = 0; i <= text.size(); ++i) Memory::Write16(base + 2 * i, i < text.size() ? uint8_t(text[i]) : 0);
    }
}

} // namespace

namespace CustomMessages {

uint32_t PlaceBmg(uint32_t place) {
    return place >= kFirstPlace && place <= kLastPlace ? kPlaceBmgBase + place : 0;
}

uint32_t LabelBmg(uint32_t slot, const std::string& text, uint32_t fontBmg) {
    if (slot >= kTeamLabelSlots) return 0;
    g_teamLabelFont[slot] = fontBmg;
    const uint32_t base = kTeamLabelText + slot * kTeamLabelBytes;
    const uint32_t length = std::min<uint32_t>(uint32_t(text.size()), kTeamLabelBytes / 2 - 1);
    for (uint32_t i = 0; i <= length; ++i) Memory::Write16(base + 2 * i, i < length ? uint8_t(text[i]) : 0);
    return kTeamLabelBmgBase + slot;
}

uint32_t RacerNameBmg(uint32_t racer, const std::string& utf8) {
    if (racer >= kRacerNames) return 0;
    // UTF-8 to UTF-16 (a Mii's name can be any of its characters; a bad byte shows as '?').
    std::u16string text;
    for (size_t i = 0; i < utf8.size() && text.size() < kRacerNameBytes / 2 - 1;) {
        const uint8_t c = uint8_t(utf8[i]);
        uint32_t code = '?', length = 1;
        if (c < 0x80) code = c;
        else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) code = (c & 0x1Fu) << 6 | (uint8_t(utf8[i + 1]) & 0x3Fu), length = 2;
        else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size())
            code = (c & 0x0Fu) << 12 | (uint8_t(utf8[i + 1]) & 0x3Fu) << 6 | (uint8_t(utf8[i + 2]) & 0x3Fu), length = 3;
        else if ((c & 0xF8) == 0xF0) length = 4;
        text.push_back(char16_t(code));
        i += length;
    }
    const uint32_t base = kRacerNameText + racer * kRacerNameBytes;
    for (uint32_t i = 0; i <= text.size(); ++i) Memory::Write16(base + 2 * i, i < text.size() ? uint16_t(text[i]) : 0);
    return kRacerNameBmgBase + racer;
}

uint32_t TeamLabelBmg(uint32_t colour, const std::string& text) { return colour < kTeams ? LabelBmg(colour, text) : 0; }

uint32_t TeamNameBmg(uint32_t colour, bool average) {
    return colour < kTeams ? kTeamBmgBase + colour + (average ? kTeams : 0) : 0;
}

bool IsCustom(uint32_t bmgId, uint32_t& fontBmg) {
    if (bmgId >= kRacerNameBmgBase && bmgId < kRacerNameBmgBase + kRacerNames) {
        fontBmg = kTeamFontBmg;
        return true;
    }
    if (bmgId >= kTeamLabelBmgBase && bmgId < kTeamLabelBmgBase + kTeamLabelSlots) {
        const uint32_t font = g_teamLabelFont[bmgId - kTeamLabelBmgBase];
        fontBmg = font ? font : kTeamFontBmg;
        return true;
    }
    if (bmgId >= kTeamBmgBase && bmgId < kTeamBmgBase + kTeamMessages) {
        fontBmg = kTeamFontBmg;
        return true;
    }
    if (bmgId < kPlaceBmgBase + kFirstPlace || bmgId > kPlaceBmgBase + kLastPlace) return false;
    fontBmg = kPlaceFontBmg;
    return true;
}

uint32_t Index(uint32_t bmgId, uint32_t fontMsgIndex) {
    WriteTexts();
    if (bmgId >= kRacerNameBmgBase && bmgId < kRacerNameBmgBase + kRacerNames) {
        g_racerNameFontIndex[bmgId - kRacerNameBmgBase] = fontMsgIndex;
        return kRacerNameIndexBase + (bmgId - kRacerNameBmgBase);
    }
    if (bmgId >= kTeamLabelBmgBase && bmgId < kTeamLabelBmgBase + kTeamLabelSlots) {
        g_teamLabelFontIndex[bmgId - kTeamLabelBmgBase] = fontMsgIndex;
        return kTeamLabelIndexBase + (bmgId - kTeamLabelBmgBase);
    }
    if (bmgId >= kTeamBmgBase && bmgId < kTeamBmgBase + kTeamMessages) {
        g_teamFontIndex[bmgId - kTeamBmgBase] = fontMsgIndex;
        return kTeamIndexBase + (bmgId - kTeamBmgBase);
    }
    const uint32_t place = bmgId - kPlaceBmgBase;
    g_fontIndex[place] = fontMsgIndex;
    return kPlaceIndexBase + place;
}

bool Text(uint32_t msgIndex, uint32_t& text) {
    if (msgIndex >= kRacerNameIndexBase && msgIndex < kRacerNameIndexBase + kRacerNames) {
        text = kRacerNameText + (msgIndex - kRacerNameIndexBase) * kRacerNameBytes;
        return true;
    }
    if (msgIndex >= kTeamLabelIndexBase && msgIndex < kTeamLabelIndexBase + kTeamLabelSlots) {
        text = kTeamLabelText + (msgIndex - kTeamLabelIndexBase) * kTeamLabelBytes;
        return true;
    }
    if (msgIndex >= kTeamIndexBase && msgIndex < kTeamIndexBase + kTeamMessages) {
        text = kTeamText + (msgIndex - kTeamIndexBase) * kTeamTextBytes;
        return true;
    }
    if (msgIndex < kPlaceIndexBase + kFirstPlace || msgIndex > kPlaceIndexBase + kLastPlace) return false;
    text = kPlaceText + (msgIndex - kPlaceIndexBase - kFirstPlace) * kTextBytes;
    return true;
}

bool FontIndex(uint32_t msgIndex, uint32_t& realMsgIndex) {
    if (msgIndex >= kRacerNameIndexBase && msgIndex < kRacerNameIndexBase + kRacerNames) {
        realMsgIndex = g_racerNameFontIndex[msgIndex - kRacerNameIndexBase];
        return true;
    }
    if (msgIndex >= kTeamLabelIndexBase && msgIndex < kTeamLabelIndexBase + kTeamLabelSlots) {
        realMsgIndex = g_teamLabelFontIndex[msgIndex - kTeamLabelIndexBase];
        return true;
    }
    if (msgIndex >= kTeamIndexBase && msgIndex < kTeamIndexBase + kTeamMessages) {
        realMsgIndex = g_teamFontIndex[msgIndex - kTeamIndexBase];
        return true;
    }
    if (msgIndex < kPlaceIndexBase + kFirstPlace || msgIndex > kPlaceIndexBase + kLastPlace) return false;
    realMsgIndex = g_fontIndex[msgIndex - kPlaceIndexBase];
    return true;
}

} // namespace CustomMessages
