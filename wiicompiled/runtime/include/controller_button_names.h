#pragma once

// The single vocabulary shared by everything that has to turn a Config.toml
// controller name into a real button: the F10 menu, the macro engine,
// and the startup mapping pass. Keeping one table here means a name that the
// menu offers is always a name the config parser accepts, and vice
// versa; the two used to drift because each side carried its own copy.

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include <SDL3/SDL_gamepad.h>
#include <dolphin/pad.h>

#include "gamepad_remote.h"

namespace ControllerNames {

// A GameCube button as the game sees it, with the Config.toml key that selects
// it. Order matches ParseConfigDocument's buttonKeys.
struct GameCubeButtonItem {
    const char* configKey;
    const char* label;
    PADButton padButton;
};

inline constexpr std::array<GameCubeButtonItem, PAD_BUTTON_COUNT> kGameCubeButtons = {{
    {"a", "A", PAD_BUTTON_A},
    {"b", "B", PAD_BUTTON_B},
    {"x", "X", PAD_BUTTON_X},
    {"y", "Y", PAD_BUTTON_Y},
    {"start", "Start", PAD_BUTTON_START},
    {"z", "Z", PAD_TRIGGER_Z},
    {"l", "L", PAD_TRIGGER_L},
    {"r", "R", PAD_TRIGGER_R},
    {"up", "D-pad Up", PAD_BUTTON_UP},
    {"down", "D-pad Down", PAD_BUTTON_DOWN},
    {"left", "D-pad Left", PAD_BUTTON_LEFT},
    {"right", "D-pad Right", PAD_BUTTON_RIGHT},
}};

// A Classic Controller button as the game sees it from a gamepad on a Wii Remote row, with its
// [controller.wiiN] key and the input it takes by default: a/b/x/y by position, as on a real one.
struct ClassicButtonItem {
    const char* configKey;
    const char* label;
    uint16_t classicButton;
    uint32_t nativeButton;
};

inline constexpr std::array<ClassicButtonItem, 15> kClassicButtons = {{
    {"a", "A", Wiimote::ClassicButton::A, SDL_GAMEPAD_BUTTON_EAST},
    {"b", "B", Wiimote::ClassicButton::B, SDL_GAMEPAD_BUTTON_SOUTH},
    {"x", "X", Wiimote::ClassicButton::X, SDL_GAMEPAD_BUTTON_NORTH},
    {"y", "Y", Wiimote::ClassicButton::Y, SDL_GAMEPAD_BUTTON_WEST},
    {"plus", "+", Wiimote::ClassicButton::Plus, SDL_GAMEPAD_BUTTON_START},
    {"minus", "-", Wiimote::ClassicButton::Minus, SDL_GAMEPAD_BUTTON_BACK},
    {"home", "Home", Wiimote::ClassicButton::Home, SDL_GAMEPAD_BUTTON_GUIDE},
    {"l", "L", Wiimote::ClassicButton::L, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"r", "R", Wiimote::ClassicButton::R, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"zl", "ZL", Wiimote::ClassicButton::ZL, PADEncodeAxisButton(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, false)},
    {"zr", "ZR", Wiimote::ClassicButton::ZR, PADEncodeAxisButton(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false)},
    {"up", "D-pad Up", Wiimote::ClassicButton::Up, SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"down", "D-pad Down", Wiimote::ClassicButton::Down, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"left", "D-pad Left", Wiimote::ClassicButton::Left, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"right", "D-pad Right", Wiimote::ClassicButton::Right, SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
}};

// Each Classic button's primary and alternate native input, indexed like kClassicButtons.
using ClassicBindings = std::array<std::array<uint32_t, 2>, kClassicButtons.size()>;

// A named layout for both kinds of row, in Config.toml's binding syntax. In the first four one button does
// the same on both rows (GC Z and Classic ZR look back); the last two keep the Classic layout by position.
struct ControllerPreset {
    const char* name;
    std::array<const char*, kGameCubeButtons.size()> gamecube;
    std::array<const char*, kClassicButtons.size()> classic;
};

#define CONTROLLER_PRESET_DPAD "dpad_up", "dpad_down", "dpad_left", "dpad_right"
// Xbox and PlayStation pads take one layout: A and Cross are both SDL's south.
inline constexpr std::array<const char*, kGameCubeButtons.size()> kSouthAGameCube = {
    "south", "east", "west", "north", "start", "right_shoulder", "left_trigger@50", "right_trigger@50",
    CONTROLLER_PRESET_DPAD};
inline constexpr std::array<const char*, kClassicButtons.size()> kSouthAClassic = {
    "south", "east", "west", "north", "start", "back", "guide", "left_trigger@50", "right_trigger@50",
    "left_shoulder", "right_shoulder", CONTROLLER_PRESET_DPAD};
inline constexpr std::array<ControllerPreset, 6> kControllerPresets = {{
    {"Xbox", kSouthAGameCube, kSouthAClassic},
    {"PlayStation", kSouthAGameCube, kSouthAClassic},
    {"Nintendo",
     {"east", "south", "north", "west", "start", "right_shoulder", "left_trigger@50", "right_trigger@50",
      CONTROLLER_PRESET_DPAD},
     {"east", "south", "north", "west", "start", "back", "guide", "left_trigger@50", "right_trigger@50",
      "left_shoulder", "right_shoulder", CONTROLLER_PRESET_DPAD}},
    // A GameCube controller has no minus: Y, which does nothing in a race, gives it.
    {"GameCube",
     {"south", "west", "east", "north", "start", "right_shoulder", "left_trigger@50", "right_trigger@50",
      CONTROLLER_PRESET_DPAD},
     {"south", "west", "east", "disabled", "start", "north", "disabled", "left_trigger@50", "right_trigger@50",
      "disabled", "right_shoulder", CONTROLLER_PRESET_DPAD}},
    {"Classic Controller Pro",
     {"east", "south", "north", "west", "start", "back", "left_shoulder", "right_shoulder", CONTROLLER_PRESET_DPAD},
     {"east", "south", "north", "west", "start", "back", "guide", "left_shoulder", "right_shoulder", "left_trigger",
      "right_trigger", CONTROLLER_PRESET_DPAD}},
    {"PlayStation (L1/R1)",
     {"south", "east", "west", "north", "start", "back", "left_shoulder", "right_shoulder", CONTROLLER_PRESET_DPAD},
     {"south", "east", "west", "north", "start", "back", "guide", "left_shoulder", "right_shoulder", "left_trigger",
      "right_trigger", CONTROLLER_PRESET_DPAD}},
}};
#undef CONTROLLER_PRESET_DPAD

// The preset an untouched row takes from its controller's type; nullptr keeps that controller's own
// default. SDL types a Switch Online GameCube controller as GameCube and Linux's Wii U Pro as standard.
inline const ControllerPreset* AutoPreset(SDL_GamepadType type, uint16_t vendor, uint16_t product) {
    if (vendor == 0x057e && (product == 0x2073 || product == 0x0330)) {
        return nullptr;
    }
    switch (type) {
    case SDL_GAMEPAD_TYPE_STANDARD:
    case SDL_GAMEPAD_TYPE_XBOX360:
    case SDL_GAMEPAD_TYPE_XBOXONE:
        return &kControllerPresets[0];
    case SDL_GAMEPAD_TYPE_PS3:
    case SDL_GAMEPAD_TYPE_PS4:
    case SDL_GAMEPAD_TYPE_PS5:
        return &kControllerPresets[1];
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return &kControllerPresets[2];
    case SDL_GAMEPAD_TYPE_GAMECUBE:
        return &kControllerPresets[3];
    default:
        return nullptr;
    }
}

// A physical button on the host pad. Names are positional (south/east/...)
// rather than Xbox-labelled so one config reads the same on any hardware.
struct NativeButtonItem {
    const char* configName;
    const char* label;
    uint32_t nativeButton;
};

inline constexpr auto kNativeButtons = std::to_array<NativeButtonItem>({
    {"disabled", "Unmapped", PAD_NATIVE_BUTTON_DISABLED},
    {"left_trigger", "Left trigger (LT / L2)", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, false)},
    {"right_trigger", "Right trigger (RT / R2)", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, false)},
    {"left_stick_left", "Left stick left", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_LEFTX, true)},
    {"left_stick_right", "Left stick right", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_LEFTX, false)},
    {"left_stick_up", "Left stick up", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_LEFTY, true)},
    {"left_stick_down", "Left stick down", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_LEFTY, false)},
    {"right_stick_left", "Right stick left", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_RIGHTX, true)},
    {"right_stick_right", "Right stick right", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_RIGHTX, false)},
    {"right_stick_up", "Right stick up", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_RIGHTY, true)},
    {"right_stick_down", "Right stick down", PADEncodeAxisButton(SDL_GAMEPAD_AXIS_RIGHTY, false)},
    {"unmapped", "Default", PAD_NATIVE_BUTTON_INVALID},
    {"south", "South (A / Cross)", SDL_GAMEPAD_BUTTON_SOUTH},
    {"east", "East (B / Circle)", SDL_GAMEPAD_BUTTON_EAST},
    {"west", "West (X / Square)", SDL_GAMEPAD_BUTTON_WEST},
    {"north", "North (Y / Triangle)", SDL_GAMEPAD_BUTTON_NORTH},
    {"back", "Back / Select / Create", SDL_GAMEPAD_BUTTON_BACK},
    {"guide", "Guide / Home / PS", SDL_GAMEPAD_BUTTON_GUIDE},
    {"start", "Start / Options", SDL_GAMEPAD_BUTTON_START},
    {"left_stick", "Left stick click (L3)", SDL_GAMEPAD_BUTTON_LEFT_STICK},
    {"right_stick", "Right stick click (R3)", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
    {"left_shoulder", "Left bumper (LB / L1)", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"right_shoulder", "Right bumper (RB / R1)", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
    {"dpad_up", "D-pad Up", SDL_GAMEPAD_BUTTON_DPAD_UP},
    {"dpad_down", "D-pad Down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
    {"dpad_left", "D-pad Left", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
    {"dpad_right", "D-pad Right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    {"misc1", "Misc 1 / Share / Mic", SDL_GAMEPAD_BUTTON_MISC1},
    {"right_paddle1", "Right paddle 1", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1},
    {"left_paddle1", "Left paddle 1", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1},
    {"right_paddle2", "Right paddle 2", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2},
    {"left_paddle2", "Left paddle 2", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2},
    {"touchpad", "Touchpad click", SDL_GAMEPAD_BUTTON_TOUCHPAD},
    {"misc2", "Misc 2", SDL_GAMEPAD_BUTTON_MISC2},
    {"misc3", "Misc 3 / GC L click", SDL_GAMEPAD_BUTTON_MISC3},
    {"misc4", "Misc 4 / GC R click", SDL_GAMEPAD_BUTTON_MISC4},
    {"misc5", "Misc 5", SDL_GAMEPAD_BUTTON_MISC5},
    {"misc6", "Misc 6", SDL_GAMEPAD_BUTTON_MISC6},
});

inline std::string TrimToken(std::string_view token) {
    const size_t begin = token.find_first_not_of(" \t");
    if (begin == std::string_view::npos) {
        return {};
    }
    const size_t end = token.find_last_not_of(" \t");
    return std::string(token.substr(begin, end - begin + 1));
}

inline const NativeButtonItem* FindNativeButton(std::string_view configName) {
    const std::string name = TrimToken(configName.substr(0, configName.find('@')));
    const auto it = std::find_if(kNativeButtons.begin(), kNativeButtons.end(),
                                 [&](const NativeButtonItem& item) { return name == item.configName; });
    return it == kNativeButtons.end() ? nullptr : &*it;
}

// Falls back to the "unmapped" entry so callers always have a label to draw.
inline const NativeButtonItem& NativeButtonForValue(uint32_t nativeButton) {
    const auto it = std::find_if(kNativeButtons.begin(), kNativeButtons.end(),
                                 [&](const NativeButtonItem& item) { return PADAxisButtonIdentity(nativeButton) == PADAxisButtonIdentity(item.nativeButton); });
    return it == kNativeButtons.end() ? *FindNativeButton("unmapped") : *it;
}

inline const GameCubeButtonItem* FindGameCubeButton(std::string_view configKey) {
    const std::string key = TrimToken(configKey);
    const auto it = std::find_if(kGameCubeButtons.begin(), kGameCubeButtons.end(),
                                 [&](const GameCubeButtonItem& item) { return key == item.configKey; });
    return it == kGameCubeButtons.end() ? nullptr : &*it;
}

// "up" or "up,a" -> the OR of those GC button bits. Unknown names are skipped so
// a typo costs one button instead of the whole macro.
inline uint16_t GameCubeMaskFromKeys(std::string_view keys) {
    uint16_t mask = 0;
    size_t begin = 0;
    while (begin <= keys.size()) {
        const size_t comma = keys.find(',', begin);
        const std::string_view token =
            keys.substr(begin, comma == std::string_view::npos ? std::string_view::npos : comma - begin);
        if (const GameCubeButtonItem* item = FindGameCubeButton(token)) {
            mask |= static_cast<uint16_t>(item->padButton);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        begin = comma + 1;
    }
    return mask;
}

inline std::string GameCubeKeysFromMask(uint16_t mask) {
    std::string keys;
    for (const auto& item : kGameCubeButtons) {
        if ((mask & static_cast<uint16_t>(item.padButton)) == 0) {
            continue;
        }
        if (!keys.empty()) {
            keys += ',';
        }
        keys += item.configKey;
    }
    return keys;
}

inline std::string GameCubeLabelsFromMask(uint16_t mask) {
    std::string labels;
    for (const auto& item : kGameCubeButtons) {
        if ((mask & static_cast<uint16_t>(item.padButton)) == 0) {
            continue;
        }
        if (!labels.empty()) {
            labels += " + ";
        }
        labels += item.label;
    }
    return labels.empty() ? std::string("None") : labels;
}

} // namespace ControllerNames
