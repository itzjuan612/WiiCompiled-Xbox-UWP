#include "settings_overlay.h"
#include "local_vs.h"
#include "netplay_panel.h"
#include "hle/mod_build.h"
#include "settings_scale.h"
#include "gx_worker.h"
#include "audio_backend.h"
#include "aurora_events.h"
#include "controller_button_names.h"
#include "controller_mapping_wizard.h"
#include "far_cpu.h"
#include "input_bindings.h"
#include "motion_trick.h"
#include "game_graphics_options.h"
#include "hle_stubs.h"
#include "music_attenuation.h"
#include "race_recorder.h"
#include "hle/chaos.h"
#include "hle/knockout.h"
#include "hle/race_display.h"
#include "hle/race_studio.h"
#include "perf_stats.h"
#include "pacing_warning.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "save_state.h"
#include "settings_menu.h"
#include "wiimote_host.h"

#include <imgui.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_timer.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <mutex>
#include <limits>
#include <iostream>
#include <string>
#include <cstdlib>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <shellapi.h>
#endif

#include <dolphin/pad.h>
// patches/aurora/0002-splitscreen8-ports.patch adds 8 assignable ports for the 8P Splitscreen
// build. Against stock aurora (CI's aurora-main) only the 4 controller ports exist.
#ifndef PAD_MAX_ASSIGNABLE_PORTS
#define PAD_MAX_ASSIGNABLE_PORTS PAD_MAX_CONTROLLERS
#endif

extern "C" void PAD_HLE_SetRumbleEnabled(bool enabled);
#include <dolphin/vi.h>
#include <aurora/aurora.h>
#include <aurora/gfx.h>

extern "C" int g_gxFrameCount;

// Defined in runtime/src/hle/audio/ax_mix.cpp. That header is private to the HLE
// directory and is not on this target's include path.
namespace AxDspHle {
void SetMixWorkerEnabled(bool enabled);
}

extern const char* const kMkw100Version;  // game/setup_version.cpp

namespace settings_overlay {
namespace {

const char* GraphicsApiDisplayName() {
    switch (aurora_get_backend()) {
    case BACKEND_D3D11: return "Direct3D 11";
    case BACKEND_D3D12: return "Direct3D 12";
    case BACKEND_METAL: return "Metal";
    case BACKEND_VULKAN: return "Vulkan";
    case BACKEND_OPENGL: return "OpenGL";
    case BACKEND_OPENGLES: return "OpenGL ES";
    case BACKEND_WEBGPU: return "WebGPU";
    case BACKEND_NULL: return "Null";
    case BACKEND_AUTO: return "Automatic";
    }
    return "Unknown";
}

bool g_topBarVisible = false;
bool g_exitPromptOpen = false;
bool g_restartPromptOpen = false;
bool g_rumbleEnabled = RuntimeConfigFile::RumbleEnabled(true);
int g_controllerPort = 0;
float g_resolutionScale = RuntimeConfigFile::ResolutionMultiplier(1.0f);
int g_audioVolumePercent = static_cast<int>(std::lround(RuntimeConfigFile::AudioVolume(1.0f) * 100.0f));
int g_musicVolumePercent = static_cast<int>(std::lround(RuntimeConfigFile::MusicVolume(1.0f) * 100.0f));
int g_soundEffectsVolumePercent =
    static_cast<int>(std::lround(RuntimeConfigFile::SoundEffectsVolume(1.0f) * 100.0f));
int g_uiVolumePercent = static_cast<int>(std::lround(RuntimeConfigFile::UiVolume(1.0f) * 100.0f));
int g_voicesVolumePercent = static_cast<int>(std::lround(RuntimeConfigFile::VoicesVolume(1.0f) * 100.0f));
bool g_audioMuted = RuntimeConfigFile::AudioMuted(false);
int32_t g_muteHotkey = RuntimeConfigFile::MuteHotkey(SDL_SCANCODE_BACKSLASH);
bool g_audioMixWorker = RuntimeConfigFile::AudioMixWorkerEnabled(true);
bool g_attenuateMusicWhenMediaPlays = RuntimeConfigFile::AttenuateMusicWhenMediaPlays(false);
// Pictures per second: 0 for the game's own 60, 1 for as many as the display shows, or a number of one's own.
uint32_t g_frameRate = RuntimeConfigFile::FrameInterpolationFps(0);
uint32_t g_picturesAhead = RuntimeConfigFile::FrameInterpolationAhead(0);
int g_displayMode = [] {
    const std::string mode = RuntimeConfigFile::DisplayMode("windowed");
    if (mode == "borderless") {
        return static_cast<int>(AURORA_DISPLAY_MODE_BORDERLESS);
    }
    if (mode == "exclusive") {
        return static_cast<int>(AURORA_DISPLAY_MODE_EXCLUSIVE);
    }
    return static_cast<int>(AURORA_DISPLAY_MODE_WINDOWED);
}();
bool g_skipUnreadyPipelines = RuntimeConfigFile::SkipUnreadyPipelines(true);
bool g_vsync = RuntimeConfigFile::Vsync();
bool g_disableCopyFilter = RuntimeConfigFile::DisableCopyFilter(true);
bool g_showFps = RuntimeConfigFile::ShowFps(true);
bool g_lowDetailCpus = RuntimeConfigFile::LowDetailCpus(true);
bool g_lowDetailCourse = RuntimeConfigFile::LowDetailCourse(false);
// The debug overlay is a hidden option: only `[video] debug_options = true` shows it, and without
// that it stays off even if debug_overlay was saved as true earlier.
const bool g_debugOptions = RuntimeConfigFile::DebugOptions(false);
bool g_debugOverlay = g_debugOptions && RuntimeConfigFile::DebugOverlay(false);
bool g_lateTickStart = RuntimeConfigFile::LateTickStart(false);
bool g_forceAspect = RuntimeConfigFile::ForceAspectEnabled();
bool g_widescreen = RuntimeConfigFile::WidescreenEnabled(true);
#if defined(__APPLE__)
bool g_metalFxSpatialUpscaling = RuntimeConfigFile::MetalFxSpatialUpscaling(false);
#endif
uint32_t g_disabledPostProcessingPaths = RuntimeConfigFile::DisabledPostProcessingPaths(0);
std::array<int32_t, PAD_MAX_ASSIGNABLE_PORTS> g_configuredControllerIndices = [] {
    std::array<int32_t, PAD_MAX_ASSIGNABLE_PORTS> indices{};
    indices.fill(std::numeric_limits<int32_t>::min());
    return indices;
}();

using ControllerNames::kNativeButtons;
using ControllerNames::NativeButtonItem;
constexpr const auto& kControllerButtons = ControllerNames::kGameCubeButtons;
using ControllerNames::kClassicButtons;
using ControllerNames::kControllerPresets;

struct ResolutionItem {
    const char* label;
    float scale;
};

using Clock = std::chrono::steady_clock;

constexpr auto kCursorAutoHideDelay = std::chrono::seconds(5);
Clock::time_point g_lastMouseActivity{Clock::now()};
bool g_cursorHidden = false;

constexpr std::array<std::string_view, 3> kDisplayModeConfigNames = {
    "windowed", "borderless", "exclusive",
};

uint64_t g_presentedFrame = 0;
std::atomic_bool g_strapInputAccepted = false;
std::atomic_uint64_t g_startupDismissFrame = UINT64_MAX;
constexpr uint64_t kStrapTransitionCoverFrames = 60;
std::atomic_bool g_bootShadersReady = false;
std::atomic_bool g_bootShaderNotice = false;
Clock::time_point g_bootShaderWaitStart{};
constexpr uint32_t kBootShaderNoticeThreshold = 100;
constexpr auto kBootShaderWaitLimit = std::chrono::minutes(3);

constexpr std::array<ResolutionItem, 8> kResolutions = {{
    {"Auto (window size)", 0.0f}, {"Native (1x)", 1.0f}, {"1.5x", 1.5f}, {"2x", 2.0f},
    {"3x", 3.0f}, {"4x", 4.0f}, {"6x", 6.0f}, {"8x", 8.0f},
}};

constexpr std::array<uint32_t, 13> kFrameRates{0, AURORA_INTERPOLATION_DISPLAY_RATE, 75, 90, 100, 120, 144, 165, 180, 200,
                                               240, 300, 360};

constexpr ImVec4 kWarnColor{1.0f, 0.75f, 0.25f, 1.0f};

void SetResolutionScale(float scale) {
    GX_SYNC_INLINE();
    g_resolutionScale = scale;
    VISetFrameBufferScale(scale);
    RuntimeConfigFile::SetResolutionMultiplier(scale);
}

using ControllerNames::FindNativeButton;

uint32_t ConfiguredNativeButton(const NativeButtonItem& item, const std::string& token) {
    if (!PADIsAxisButton(item.nativeButton)) return item.nativeButton;
    const size_t separator = token.find('@');
    if (separator == std::string::npos) return item.nativeButton;
    uint32_t threshold = 0;
    const char* end = token.data() + token.size();
    const auto parsed = std::from_chars(token.data() + separator + 1, end, threshold);
    if (parsed.ec != std::errc{} || parsed.ptr != end || threshold < 1 || threshold > 100)
        return item.nativeButton;
    return PADAxisButtonIdentity(item.nativeButton) | (threshold << 8);
}

struct ControllerBindingPair {
    std::string primary;
    std::string secondary;
};


// Config values hold up to two comma-separated button names ("dpad_up" or
// "dpad_up,left_shoulder"); pressing either one counts as the GC button.
ControllerBindingPair SplitControllerBinding(const std::string& value) {
    const size_t comma = value.find(',');
    if (comma == std::string::npos) {
        return {ControllerNames::TrimToken(value), {}};
    }
    return {ControllerNames::TrimToken(value.substr(0, comma)), ControllerNames::TrimToken(value.substr(comma + 1))};
}

using ControllerNames::NativeButtonForValue;

std::string NativeBindingConfig(uint32_t binding) {
    std::string value = NativeButtonForValue(binding).configName;
    if (PADIsAxisButton(binding)) value += '@' + std::to_string(PADAxisButtonThreshold(binding));
    return value;
}

std::string NativeBindingConfig(uint32_t primary, uint32_t alternate) {
    std::string value = NativeBindingConfig(primary);
    if (alternate != PAD_NATIVE_BUTTON_INVALID) value += ',' + NativeBindingConfig(alternate);
    return value;
}

struct ConfiguredBinding {
    std::optional<uint32_t> primary;
    uint32_t alternate = PAD_NATIVE_BUTTON_INVALID;
};

// A Config.toml binding's inputs; an unknown name is left out, and logged when loading
// (the Classic page parses every frame).
ConfiguredBinding ParseBinding(const std::string& value, std::string_view key, bool log) {
    const ControllerBindingPair binding = SplitControllerBinding(value);
    ConfiguredBinding parsed;
    if (const NativeButtonItem* native = FindNativeButton(binding.primary)) {
        parsed.primary = ConfiguredNativeButton(*native, binding.primary);
    } else if (log) {
        RT_LOG(RT_TAG_CONFIG) << "Unknown controller." << key << " button '" << binding.primary << "'" << std::endl;
    }
    if (!binding.secondary.empty()) {
        if (const NativeButtonItem* native = FindNativeButton(binding.secondary)) {
            parsed.alternate = ConfiguredNativeButton(*native, binding.secondary);
        } else if (log) {
            RT_LOG(RT_TAG_CONFIG) << "Unknown controller." << key << " secondary button '" << binding.secondary
                                  << "'" << std::endl;
        }
    }
    return parsed;
}

bool IsWiiUPro(int32_t controllerIndex) {
    const char* name = PADGetNameForControllerIndex(static_cast<uint32_t>(controllerIndex));
    return name != nullptr && std::string_view(name).find("Wii U Pro") != std::string_view::npos;
}


void SetTopBarVisible(bool visible) {
    if (g_topBarVisible == visible) {
        return;
    }
    g_topBarVisible = visible;
    if (!visible) SettingsMenu::Leave();  // keeps what was typed last
}

// The preset for the type of the controller on a row, if it has one (a Wii U Pro keeps its own).
const ControllerNames::ControllerPreset* TypePreset(uint32_t port) {
    const int32_t index = PADGetIndexForPort(port);
    SDL_Gamepad* pad = index < 0 || IsWiiUPro(index) ? nullptr : PADGetSDLGamepadForIndex(static_cast<uint32_t>(index));
    return pad == nullptr ? nullptr
                          : ControllerNames::AutoPreset(SDL_GetGamepadType(pad), SDL_GetGamepadVendor(pad),
                                                        SDL_GetGamepadProduct(pad));
}

// GameCube rows with the shared [controller] button keys play those instead of a preset.
bool SharedLayout(uint32_t port) {
    for (size_t i = 0; port < PAD_MAX_CONTROLLERS && i < kControllerButtons.size(); ++i) {
        if (RuntimeConfigFile::ControllerButton(i)) {
            return true;
        }
    }
    return false;
}

// The preset a row plays with while it has no table of its own.
const ControllerNames::ControllerPreset* RowAutoPreset(uint32_t port) {
    return RuntimeConfigFile::Get().controllerRowButtons[port].empty() && !SharedLayout(port) ? TypePreset(port)
                                                                                              : nullptr;
}

// Writes a preset as the row's own table; the row applies it on the next frame.
void WriteRowPreset(uint32_t port, const ControllerNames::ControllerPreset& preset) {
    if (port >= PAD_MAX_CONTROLLERS) {
        for (size_t i = 0; i < kClassicButtons.size(); ++i) {
            RuntimeConfigFile::SetControllerRowButton(port, kClassicButtons[i].configKey, preset.classic[i]);
        }
    } else {
        for (size_t i = 0; i < kControllerButtons.size(); ++i) {
            RuntimeConfigFile::SetControllerRowButton(port, kControllerButtons[i].configKey, preset.gamecube[i]);
        }
    }
    g_configuredControllerIndices[port] = std::numeric_limits<int32_t>::min();
}

// A row customized for the first time keeps its preset's other buttons.
void KeepRowPreset(uint32_t port) {
    if (const ControllerNames::ControllerPreset* preset = RowAutoPreset(port)) {
        WriteRowPreset(port, *preset);
    }
}

// A Wii Remote row's Classic Controller layout: its [controller.wiiN] keys, else its controller's
// preset, else by position.
ControllerNames::ClassicBindings ConfiguredClassicBindings(uint32_t port, bool log) {
    const ControllerNames::ControllerPreset* preset = RowAutoPreset(port);
    ControllerNames::ClassicBindings bindings{};
    for (size_t i = 0; i < kClassicButtons.size(); ++i) {
        bindings[i] = {kClassicButtons[i].nativeButton, PAD_NATIVE_BUTTON_INVALID};
        const auto configured = preset != nullptr
                                    ? std::optional<std::string>(preset->classic[i])
                                    : RuntimeConfigFile::ControllerRowButton(port, kClassicButtons[i].configKey);
        if (configured) {
            const ConfiguredBinding binding = ParseBinding(*configured, kClassicButtons[i].configKey, log);
            bindings[i] = {binding.primary.value_or(bindings[i][0]), binding.alternate};
        }
    }
    return bindings;
}

void ApplyConfiguredMappings() {
    const auto& rows = RuntimeConfigFile::Get().controllerRowButtons;
    const bool perRow = std::any_of(rows.begin(), rows.begin() + PAD_MAX_CONTROLLERS,
                                       [](const auto& row) { return !row.empty(); });
    for (uint32_t port = 0; port < PAD_MAX_ASSIGNABLE_PORTS; ++port) {
        const int32_t controllerIndex = PADGetIndexForPort(port);
        if (controllerIndex == g_configuredControllerIndices[port]) {
            continue;
        }
        g_configuredControllerIndices[port] = controllerIndex;
        // A Wii Remote row's preset follows the pad on it.
        if (port >= PAD_MAX_CONTROLLERS) {
            Wiimote::SetClassicBindings(port - PAD_MAX_CONTROLLERS, ConfiguredClassicBindings(port, true));
            continue;
        }
        if (controllerIndex < 0) {
            continue;
        }
        // Row bindings, else the shared [controller] ones, are positional; a Wii U Pro is already
        // mapped by name, and they would swap its A/B and X/Y.
        if (IsWiiUPro(controllerIndex)) {
            continue;
        }

        uint32_t count = 0;
        if (PADGetButtonMappings(port, &count) == nullptr || count != PAD_BUTTON_COUNT) {
            continue;
        }
        // The layout aurora saved for this pad's model may be another row's (two pads of one model
        // share it), so with per-row tables or a preset a pad starts from its defaults.
        const ControllerNames::ControllerPreset* preset = RowAutoPreset(port);
        if (perRow || preset != nullptr) {
            PADRestoreDefaultMapping(port);
        }
        for (size_t i = 0; i < kControllerButtons.size(); ++i) {
            auto configured = preset != nullptr
                                  ? std::optional<std::string>(preset->gamecube[i])
                                  : RuntimeConfigFile::ControllerRowButton(port, kControllerButtons[i].configKey);
            if (!configured) {
                // Upstream 0.9.5's per-port [controller] "<key>_<port + 1>", else the shared binding.
                configured = RuntimeConfigFile::PortControllerButton(port, i);
            }
            if (!configured) {
                continue;
            }
            const ConfiguredBinding binding = ParseBinding(*configured, kControllerButtons[i].configKey, true);
            if (binding.primary) {
                PADSetButtonMapping(port, PADButtonMapping{*binding.primary, kControllerButtons[i].padButton});
            }
            PADSetAltButtonMapping(port, PADButtonMapping{binding.alternate, kControllerButtons[i].padButton});
        }
    }
}

void WriteClassicBinding(uint32_t port, size_t index, const std::array<uint32_t, 2>& binding) {
    RuntimeConfigFile::SetControllerRowButton(port, kClassicButtons[index].configKey,
                                              NativeBindingConfig(binding[0], binding[1]));
    Wiimote::SetClassicBindings(port - PAD_MAX_CONTROLLERS, ConfiguredClassicBindings(port, false));
}

bool g_wiiRemotesEnabled = RuntimeConfigFile::WiiRemotesEnabled();
const bool g_wiiRemotesAtLaunch = g_wiiRemotesEnabled;
bool g_wiiRemotesSaveFailed = false;
bool g_wiiAutoPair = RuntimeConfigFile::WiiAutoPairEnabled();
bool g_wiiSensorBarAbove = RuntimeConfigFile::WiiSensorBarAbove(false);
int g_wiiIrSensitivity = RuntimeConfigFile::WiiIrSensitivity(3);

void CenterPrompt() {
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
}

void PushMenuTextWrap() {
    ImGui::PushTextWrapPos(0.0f);
}

std::string WiiRemoteLabel(const Wiimote::SlotInfo& info) {
    std::string label = info.model;
    if (!info.extension.empty()) {
        label += " + " + info.extension;
    }
    return label;
}

// Pairing, the console's Wii Remote settings and the driver switch; applies to every remote.
void DrawWiiRemoteSetup() {
    PushMenuTextWrap();
    const std::string notice = Wiimote::PlatformNotice();
    if (!notice.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "%s", notice.c_str());
    }
    const Wiimote::PairingInfo pairing = Wiimote::Pairing();
    if (pairing.supported) {
        ImGui::TextUnformatted("Press the red SYNC button (or 1 and 2) on the Wii Remote, like on a Wii.");
        ImGui::TextDisabled("Paired before? Just press any button on it.");
    } else if (g_wiiRemotesEnabled) {
        ImGui::TextUnformatted("Pair the Wii Remote in your system's Bluetooth settings, then press any button on it.");
    }
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(!pairing.supported);
    if (ImGui::Button("Pair a Wii Remote")) {
        Wiimote::StartPairing();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Searches for a minute, like pressing SYNC on the console.");
    }
    ImGui::SameLine();
    if (pairing.searching) {
        ImGui::TextDisabled("Searching...");
    } else if (!pairing.status.empty()) {
        ImGui::TextDisabled("%s", pairing.status.c_str());
    }
    if (const size_t waiting = Wiimote::WaitingRemotes(); waiting != 0) {
        ImGui::TextDisabled("%zu more Wii Remote%s connected; joins when a player leaves.", waiting,
                            waiting == 1 ? "" : "s");
    }
    if (ImGui::Checkbox("Look for Wii Remotes automatically", &g_wiiAutoPair)) {
        RuntimeConfigFile::SetWiiAutoPairEnabled(g_wiiAutoPair);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("While no Wii Remote is connected, keep searching for one in pairing mode.\n"
                          "Searching can briefly disturb Bluetooth headphones.");
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    int sensorBar = g_wiiSensorBarAbove ? 1 : 0;
    if (ImGui::Combo("Sensor bar", &sensorBar, "Below TV\0Above TV\0")) {
        g_wiiSensorBarAbove = sensorBar == 1;
        RuntimeConfigFile::SetWiiSensorBarAbove(g_wiiSensorBarAbove);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Takes effect the next time the game starts.");
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    if (ImGui::SliderInt("Pointer sensitivity", &g_wiiIrSensitivity, 1, 5, "%d", ImGuiSliderFlags_AlwaysClamp)) {
        RuntimeConfigFile::SetWiiIrSensitivity(g_wiiIrSensitivity);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("The sensor bar sensitivity from the Wii settings.\nTakes effect the next time the game starts.");
    }
    if (ImGui::Checkbox("Use Wii Remotes", &g_wiiRemotesEnabled)) {
        g_wiiRemotesSaveFailed = !RuntimeConfigFile::SetWiiRemotesEnabled(g_wiiRemotesEnabled);
        if (g_wiiRemotesSaveFailed) g_wiiRemotesEnabled = !g_wiiRemotesEnabled;
        g_restartPromptOpen = g_wiiRemotesEnabled != g_wiiRemotesAtLaunch && !g_wiiRemotesSaveFailed;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Needs a restart of the game. Turn this off to use a Wii U Pro Controller as a gamepad.");
    }
    if (g_wiiRemotesSaveFailed) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Could not save this setting to Config.toml.");
    }
    if (g_wiiRemotesEnabled != g_wiiRemotesAtLaunch) {
        SettingsMenu::Warning("Restart the game to use this change.");
    }
}

// The Wii Remote the game has on this player's channel.
void DrawWiiRemoteDetails(uint32_t port, const Wiimote::SlotInfo& info) {
    ImGui::Text("%s", WiiRemoteLabel(info).c_str());
    if (info.battery >= 0) {
        ImGui::SameLine();
        ImGui::TextDisabled("Battery %d/4", info.battery);
    }
    PushMenuTextWrap();
    if (info.asleep) {
        ImGui::TextUnformatted("Disconnected by the game. Press any button on it to reconnect.");
    } else if (info.link == Bluetooth::LinkState::Ready) {
        ImGui::TextUnformatted("The game reads it like a real Wii Remote. Nothing to set up.");
    } else {
        ImGui::TextUnformatted("Connecting to the game...");
    }
    ImGui::PopTextWrapPos();
    if (!info.asleep && ImGui::Button("Disconnect")) {
        Wiimote::Disconnect(port);
    }
}

const char* KeyBindingName(int scancode) {
    switch (scancode) {
    case PAD_KEY_MOUSE_LEFT: return "Mouse left";
    case PAD_KEY_MOUSE_RIGHT: return "Mouse right";
    case PAD_KEY_MOUSE_MIDDLE: return "Mouse middle";
    case PAD_KEY_MOUSE_X1: return "Mouse side 1";
    case PAD_KEY_MOUSE_X2: return "Mouse side 2";
    case PAD_KEY_INVALID: return "Unmapped";
    default:
        return scancode >= 0 && scancode < SDL_SCANCODE_COUNT
            ? SDL_GetScancodeName(static_cast<SDL_Scancode>(scancode)) : "Unknown";
    }
}

enum class RebindKind { KeyboardButton, KeyboardAxis, Controller, MuteHotkey };
struct RebindState {
    bool active = false;
    bool openPopup = false;
    RebindKind kind{};
    uint32_t port = 0;
    uint16_t target = 0;
    bool secondary = false;
    SDL_JoystickID instance = 0;
    Clock::time_point deadline{};
    std::string label;
    std::array<bool, SDL_SCANCODE_COUNT> keys{};
    uint32_t mouse = 0;
    std::array<bool, SDL_GAMEPAD_BUTTON_COUNT> buttons{};
    std::array<bool, SDL_GAMEPAD_AXIS_COUNT> axesReady{};
} g_rebind;

void BeginRebind(RebindKind kind, uint16_t target, const char* label, bool secondary = false) {
    g_rebind = {};
    g_rebind.active = true;
    g_rebind.openPopup = true;
    g_rebind.kind = kind;
    g_rebind.port = static_cast<uint32_t>(g_controllerPort);
    g_rebind.target = target;
    g_rebind.secondary = secondary;
    g_rebind.label = label;
    g_rebind.deadline = Clock::now() + std::chrono::seconds(10);
    int count = 0;
    const bool* keys = SDL_GetKeyboardState(&count);
    std::copy_n(keys, std::min(count, static_cast<int>(g_rebind.keys.size())), g_rebind.keys.begin());
    g_rebind.mouse = SDL_GetMouseState(nullptr, nullptr);
    const int index = PADGetIndexForPort(g_rebind.port);
    if (kind == RebindKind::Controller && index >= 0) {
        if (auto* pad = PADGetSDLGamepadForIndex(index)) {
            g_rebind.instance = SDL_GetGamepadID(pad);
            for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i)
                g_rebind.buttons[i] = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(i));
            for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT; ++i)
                g_rebind.axesReady[i] = std::abs(static_cast<int>(SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(i)))) < 8000;
        }
    }
}

void CompleteRebind(uint32_t value) {
    const auto& capture = g_rebind;
    if (capture.kind == RebindKind::Controller) {
        const int index = PADGetIndexForPort(capture.port);
        auto* pad = index >= 0 ? PADGetSDLGamepadForIndex(index) : nullptr;
        if (pad == nullptr || SDL_GetGamepadID(pad) != capture.instance) {
            g_rebind.active = false;
            return;
        }
        // On a Wii Remote row the target is a kClassicButtons index.
        if (capture.port >= PAD_MAX_CONTROLLERS) {
            auto binding = ConfiguredClassicBindings(capture.port, false)[capture.target];
            binding[capture.secondary ? 1 : 0] = value;
            KeepRowPreset(capture.port);
            WriteClassicBinding(capture.port, capture.target, binding);
            g_rebind.active = false;
            return;
        }
        KeepRowPreset(capture.port);
        if (capture.secondary) PADSetAltButtonMapping(capture.port, {value, capture.target});
        else PADSetButtonMapping(capture.port, {value, capture.target});
        uint32_t count = 0, altCount = 0;
        auto* primary = PADGetButtonMappings(capture.port, &count);
        auto* alternate = PADGetAltButtonMappings(capture.port, &altCount);
        uint32_t primaryValue = PAD_NATIVE_BUTTON_INVALID, alternateValue = PAD_NATIVE_BUTTON_INVALID;
        for (uint32_t i = 0; i < count; ++i)
            if (primary[i].padButton == capture.target) primaryValue = primary[i].nativeButton;
        for (uint32_t i = 0; i < altCount; ++i)
            if (alternate[i].padButton == capture.target) alternateValue = alternate[i].nativeButton;
        const std::string config = NativeBindingConfig(primaryValue, alternateValue);
        for (size_t i = 0; i < kControllerButtons.size(); ++i)
            if (kControllerButtons[i].padButton == capture.target)
                RuntimeConfigFile::SetControllerRowButton(capture.port, kControllerButtons[i].configKey, config);
    } else if (capture.kind == RebindKind::MuteHotkey) {
        g_muteHotkey = static_cast<int32_t>(value);
        RuntimeConfigFile::SetMuteHotkey(g_muteHotkey);
        g_rebind.active = false;
        return;
    } else if (capture.kind == RebindKind::KeyboardButton) {
        PADSetKeyButtonBinding(capture.port, {static_cast<int32_t>(value), capture.target});
    } else {
        PADSetKeyAxisBinding(capture.port, {static_cast<int32_t>(value), capture.target, 1});
    }
    PADSerializeMappings();
    g_rebind.active = false;
}

void DrawRebindPrompt() {
    if (!g_rebind.active && !ImGui::IsPopupOpen("Rebind input")) return;
    const SettingsMenu::Look look;
    if (g_rebind.openPopup) {
        ImGui::OpenPopup("Rebind input");
        g_rebind.openPopup = false;
    }
    CenterPrompt();
    if (!ImGui::BeginPopupModal("Rebind input", &g_rebind.active, ImGuiWindowFlags_AlwaysAutoResize)) {
        g_rebind.active = false;
        return;
    }
    if (g_rebind.active) {
        ImGui::Text("Rebind: %s", g_rebind.label.c_str());
        ImGui::TextUnformatted(g_rebind.kind == RebindKind::Controller
            ? "Press a controller button, pull a trigger, or move a stick."
            : g_rebind.kind == RebindKind::MuteHotkey
                ? "Press a keyboard key."
                : "Press a keyboard key or click a mouse button.");
        ImGui::TextUnformatted("Release any held input first. Backspace or Delete clears the mapping.");
        ImGui::TextUnformatted("Escape can be bound. F10 is reserved for settings.");
        const float remaining = std::chrono::duration<float>(g_rebind.deadline - Clock::now()).count();
        ImGui::Text("Unmapped in %d seconds", std::max(0, static_cast<int>(std::ceil(remaining))));
        const bool clear = ImGui::Button("Clear mapping");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) g_rebind.active = false;
        // UI clicks must not become mouse bindings (buttons activate on release).
        const bool overControl = ImGui::IsAnyItemHovered();
        if (g_rebind.active && (clear || remaining <= 0.0f)) {
            CompleteRebind(g_rebind.kind == RebindKind::Controller ? PAD_NATIVE_BUTTON_DISABLED
                                                                  : static_cast<uint32_t>(PAD_KEY_INVALID));
        } else if (g_rebind.active && SDL_GetKeyboardFocus() != nullptr && g_rebind.kind != RebindKind::Controller) {
            int count = 0;
            const bool* keys = SDL_GetKeyboardState(&count);
            for (int i = 1; i < std::min(count, static_cast<int>(SDL_SCANCODE_COUNT)) && g_rebind.active; ++i) {
                if (keys[i] && !g_rebind.keys[i] && i != SDL_SCANCODE_F10) CompleteRebind(i);
                g_rebind.keys[i] = keys[i];
            }
            const uint32_t mouse = SDL_GetMouseState(nullptr, nullptr);
            for (int i = 1; i <= 5 && g_rebind.active; ++i)
                if (!overControl && g_rebind.kind != RebindKind::MuteHotkey &&
                    (mouse & ~g_rebind.mouse & (1u << (i - 1))) != 0) CompleteRebind(static_cast<uint32_t>(-i - 1));
            g_rebind.mouse = mouse;
        } else if (g_rebind.active && SDL_GetKeyboardFocus() != nullptr && g_rebind.kind == RebindKind::Controller) {
            auto* pad = SDL_GetGamepadFromID(g_rebind.instance);
            if (pad != nullptr) {
                for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT && g_rebind.active; ++i) {
                    const bool pressed = SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(i));
                    if (pressed && !g_rebind.buttons[i]) CompleteRebind(i);
                    g_rebind.buttons[i] = pressed;
                }
                for (int i = 0; i < SDL_GAMEPAD_AXIS_COUNT && g_rebind.active; ++i) {
                    const int value = SDL_GetGamepadAxis(pad, static_cast<SDL_GamepadAxis>(i));
                    if (std::abs(value) < 8000) g_rebind.axesReady[i] = true;
                    if (g_rebind.axesReady[i] && std::abs(value) >= 16384)
                        CompleteRebind(PADEncodeAxisButton(i, value < 0));
                }
            }
        }
    }
    if (!g_rebind.active) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void DrawKeyButton(const char* label, int scancode, RebindKind kind, uint16_t target, float width) {
    const std::string caption = std::string(KeyBindingName(scancode)) + "##binding";
    if (ImGui::Button(caption.c_str(), ImVec2(width, 0.0f))) BeginRebind(kind, target, label);
}
void DrawKeyBinding(const char* label, int scancode, RebindKind kind, uint16_t target) {
    DrawKeyButton(label, scancode, kind, target, ImGui::GetFontSize() * 14.0f);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(label);
}

void ApplyKeyboardPreset(uint32_t port) {
    const std::array<int, PAD_BUTTON_COUNT> keys = {
        PAD_KEY_MOUSE_LEFT, SDL_SCANCODE_SPACE, SDL_SCANCODE_E, SDL_SCANCODE_Q,
        SDL_SCANCODE_RETURN, PAD_KEY_MOUSE_MIDDLE, SDL_SCANCODE_LSHIFT, PAD_KEY_MOUSE_RIGHT,
        SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
    };
    for (size_t i = 0; i < keys.size(); ++i)
        PADSetKeyButtonBinding(port, {keys[i], kControllerButtons[i].padButton});
    const std::array<int, PAD_AXIS_COUNT> axes = {
        SDL_SCANCODE_D, SDL_SCANCODE_A, SDL_SCANCODE_W, SDL_SCANCODE_S,
        SDL_SCANCODE_L, SDL_SCANCODE_J, SDL_SCANCODE_I, SDL_SCANCODE_K,
        SDL_SCANCODE_LSHIFT, PAD_KEY_MOUSE_RIGHT,
    };
    uint32_t axisCount = 0;
    auto* mappings = PADGetKeyAxisBindings(port, &axisCount);
    for (uint32_t i = 0; i < axisCount; ++i)
        PADSetKeyAxisBinding(port, {axes[i], mappings[i].padAxis, 1});
    PADSerializeMappings();
}

bool KeyboardActive(uint32_t port) {
    uint32_t count = 0;
    return PADGetKeyButtonBindings(port, &count) != nullptr;
}

void SetKeyboardActive(uint32_t port, bool active) {
    if (KeyboardActive(port) == active) return;
    PADSetKeyboardActive(port, active);
    PADSerializeMappings();
    uint32_t count = 0;
    auto* buttons = PADGetKeyButtonBindings(port, &count);
    if (active && buttons != nullptr && std::all_of(buttons, buttons + count, [](const auto& binding) {
            return binding.scancode == PAD_KEY_INVALID;
        })) {
        ApplyKeyboardPreset(port);
    }
}

void DrawKeyboardSettings(uint32_t port) {
    PushMenuTextWrap();
    ImGui::TextUnformatted("Default: WASD to steer, mouse left to accelerate, Space to brake.");
    ImGui::PopTextWrapPos();
    if (!ImGui::CollapsingHeader("Customize keys")) return;
    ImGui::Indent();
    if (ImGui::Button("Reset to WASD + mouse")) ApplyKeyboardPreset(port);
    uint32_t count = 0;
    auto* buttons = PADGetKeyButtonBindings(port, &count);
    ImGui::SeparatorText("Buttons");
    for (uint32_t i = 0; buttons != nullptr && i < count; ++i) {
        ImGui::PushID(static_cast<int>(i));
        DrawKeyBinding(PADGetButtonName(buttons[i].padButton), buttons[i].scancode, RebindKind::KeyboardButton,
                       buttons[i].padButton);
        ImGui::PopID();
    }
    ImGui::SeparatorText("Sticks and triggers");
    uint32_t axisCount = 0;
    auto* axes = PADGetKeyAxisBindings(port, &axisCount);
    for (uint32_t i = 0; axes != nullptr && i < axisCount; ++i) {
        ImGui::PushID(static_cast<int>(count + i));
        const char* direction = PADGetAxisDirectionLabel(axes[i].padAxis);
        const std::string label = std::string(PADGetAxisName(axes[i].padAxis)) + " " +
                                  (direction != nullptr ? direction : "");
        DrawKeyBinding(label.c_str(), axes[i].scancode, RebindKind::KeyboardAxis, axes[i].padAxis);
        ImGui::PopID();
    }
    ImGui::Unindent();
}

int ExpressionResizeCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* text = static_cast<std::string*>(data->UserData);
        text->resize(static_cast<size_t>(data->BufTextLen));
        data->Buf = text->data();
    }
    return 0;
}

void DrawExpressionSettings() {
    PushMenuTextWrap();
    ImGui::TextDisabled(
        "Optional. An expression overrides nothing: its result is combined with the "
        "button mapping above. Operators ! & | ^ and functions if, min, max, clamp, "
        "timer, toggle, hold, tap, pulse, smooth, deadzone behave as they do in Dolphin.");
    ImGui::PopTextWrapPos();

    static std::array<std::string, InputBindings::kControls.size()> errors;
    static std::array<std::string, InputBindings::kControls.size()> buffers;
    static std::string importStatus;
    static int loadedPort = -1;
    static bool reloadBuffers = true;
    const auto port = static_cast<uint32_t>(g_controllerPort);

    if (loadedPort != g_controllerPort || reloadBuffers) {
        for (size_t i = 0; i < buffers.size(); ++i) {
            buffers[i] = InputBindings::GetExpression(port, i);
        }
        errors.fill(std::string());
        loadedPort = g_controllerPort;
        reloadBuffers = false;
    }

    if (ImGui::Button("Import from Dolphin")) {
        const std::string path = InputBindings::DefaultDolphinConfigPath();
        std::string summary;
        std::string error;
        if (InputBindings::ImportDolphinConfig(path, g_controllerPort + 1, port, summary, error) < 0) {
            importStatus = error;
        } else {
            importStatus = summary;
            errors.fill(std::string());
            reloadBuffers = true;
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Reads [GCPad%d] from %%APPDATA%%\\Dolphin Emulator\\Config\\GCPadNew.ini,\n"
                          "or GCPadNew.ini next to the executable.", g_controllerPort + 1);
    }
    if (!importStatus.empty()) {
        ImGui::TextDisabled("%s", importStatus.c_str());
    }

    for (size_t i = 0; i < InputBindings::kControls.size(); ++i) {
        ImGui::PushID(static_cast<int>(i) + 2000);
        std::string& text = buffers[i];
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
        if (ImGui::InputText(InputBindings::kControls[i].label, text.data(), text.capacity() + 1,
                             ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackResize,
                             ExpressionResizeCallback, &text)) {
            std::string error;
            errors[i] = InputBindings::SetExpression(port, i, text, error) ? std::string() : error;
        }
        if (InputBindings::IsActive(port, i)) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "active");
        }
        if (!errors[i].empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.3f, 1.0f), "%s", errors[i].c_str());
        }
        ImGui::PopID();
    }
}

// The help line, then the binding buttons' width and the column they start at.
std::pair<float, float> DrawBindingHeader() {
    ImGui::TextDisabled("Click a binding, then press the input to use. Triggers: LT/L2, RT/R2.");
    const float width = ImGui::CalcTextSize("Right shoulder (RB / R1)").x + ImGui::GetFrameHeight() +
                        ImGui::GetStyle().FramePadding.x * 2.0f;
    const float x = ImGui::GetCursorPosX() + ImGui::CalcTextSize("D-pad Right").x + ImGui::GetStyle().ItemSpacing.x * 2.0f;
    return {width, x};
}

// The second binding goes beside the first, or under it where there is no room.
void BesideBinding(float x, float width) {
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x >= width) return;
    ImGui::NewLine();
    ImGui::SetCursorPosX(x);
}

const char* TrickDirectionLabel(MotionTrick::Direction direction) {
    switch (direction) {
    case MotionTrick::Direction::Up: return "up";
    case MotionTrick::Direction::Down: return "down";
    case MotionTrick::Direction::Left: return "left";
    case MotionTrick::Direction::Right: return "right";
    default: return "";
    }
}

void DrawMotionTrickSettings(uint32_t port) {
    const MotionTrick::PortStatus status = MotionTrick::Status(port);
    const bool hasMotion = MotionTrick::PortHasMotion(port) && !status.sensorsUnavailable;
    bool enabled = MotionTrick::Enabled();
    ImGui::BeginDisabled(!hasMotion && !enabled);
    if (ImGui::Checkbox("Shake to trick", &enabled)) {
        MotionTrick::SetEnabled(enabled);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(hasMotion
            ? "Flick the controller to trick off ramps, or to wheelie on a bike, like shaking a Wii Remote.\n"
              "The flick direction picks the trick. The D-pad keeps working. Applies to every player."
            : "Steam Input can hide a controller's motion sensor; turn it off for this game to use it here.");
    }
    if (!hasMotion) {
        ImGui::SameLine();
        ImGui::TextDisabled("(no motion sensor)");
        return;
    }
    if (!enabled) {
        return;
    }

    ImGui::Indent();
    int sensitivity = MotionTrick::Sensitivity();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    if (ImGui::SliderInt("Sensitivity##motion", &sensitivity, MotionTrick::kMinSensitivity,
                         MotionTrick::kMaxSensitivity, "%d", ImGuiSliderFlags_AlwaysClamp)) {
        MotionTrick::SetSensitivity(sensitivity);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Higher reacts to smaller flicks. Lower it if you trick or wheelie by accident while steering.");
    }

    constexpr float kMeterScale = 1.5f;
    const ImVec2 meterPos = ImGui::GetCursorScreenPos();
    const ImVec2 meterSize(ImGui::GetFontSize() * 10.0f, ImGui::GetFrameHeight() * 0.6f);
    ImGui::ProgressBar(std::min(status.intensity / kMeterScale, 1.0f), meterSize, "");
    const float thresholdX = meterPos.x + meterSize.x / kMeterScale;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(thresholdX, meterPos.y), ImVec2(thresholdX, meterPos.y + meterSize.y),
                                        ImGui::GetColorU32(ImGuiCol_Text), 2.0f);
    ImGui::SameLine();
    const bool recent = status.lastTrick != MotionTrick::Direction::None &&
                        MotionTrick::NowUs() - status.lastTrickUs < 700'000;
    if (recent) {
        ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "Trick! (%s)", TrickDirectionLabel(status.lastTrick));
    } else {
        ImGui::TextDisabled("Flick to test");
    }
    ImGui::Unindent();
}

void DrawGamepadMapping(uint32_t port) {
    uint32_t mappingCount = 0;
    PADButtonMapping* mappings = PADGetButtonMappings(port, &mappingCount);
    if (mappings == nullptr || mappingCount != PAD_BUTTON_COUNT) {
        return;
    }

    uint32_t altMappingCount = 0;
    PADButtonMapping* altMappings = PADGetAltButtonMappings(port, &altMappingCount);

    const auto writeBinding = [port](size_t index, uint32_t primaryNative, uint32_t altNative) {
        KeepRowPreset(port);
        RuntimeConfigFile::SetControllerRowButton(port, kControllerButtons[index].configKey,
                                                  NativeBindingConfig(primaryNative, altNative));
    };

    // Which rows show the second-binding button without one being bound yet;
    // reset when the user switches ports so a stale "+" click doesn't linger.
    static std::array<bool, PAD_BUTTON_COUNT> altRowExpanded{};
    static int altRowExpandedPort = -1;
    if (altRowExpandedPort != static_cast<int>(port)) {
        altRowExpandedPort = static_cast<int>(port);
        altRowExpanded.fill(false);
    }

    const std::pair<float, float> columns = DrawBindingHeader();
    const float bindingWidth = columns.first;
    const float bindingX = columns.second;
    for (size_t i = 0; i < kControllerButtons.size(); ++i) {
        auto mappingIt = std::find_if(mappings, mappings + mappingCount, [&](const PADButtonMapping& mapping) {
            return mapping.padButton == kControllerButtons[i].padButton;
        });
        if (mappingIt == mappings + mappingCount) {
            continue;
        }
        PADButtonMapping* altIt = nullptr;
        if (altMappings != nullptr && altMappingCount == PAD_BUTTON_COUNT) {
            const auto it = std::find_if(altMappings, altMappings + altMappingCount, [&](const PADButtonMapping& mapping) {
                return mapping.padButton == kControllerButtons[i].padButton;
            });
            if (it != altMappings + altMappingCount) {
                altIt = it;
            }
        }

        const NativeButtonItem& current = NativeButtonForValue(mappingIt->nativeButton);
        ImGui::PushID(static_cast<int>(i));
        const auto drawThreshold = [&](PADButtonMapping* mapping, bool secondary) {
            if (!PADIsAxisButton(mapping->nativeButton)) return;
            int threshold = static_cast<int>(PADAxisButtonThreshold(mapping->nativeButton));
            ImGui::SetNextItemWidth(bindingWidth);
            if (ImGui::SliderInt(secondary ? "##altThreshold" : "##primaryThreshold", &threshold,
                                 1, 100, "Threshold: %d%%", ImGuiSliderFlags_AlwaysClamp)) {
                const PADButtonMapping updated = {
                    PADAxisButtonIdentity(mapping->nativeButton) | (static_cast<uint32_t>(threshold) << 8),
                    mapping->padButton,
                };
                if (secondary) PADSetAltButtonMapping(port, updated);
                else PADSetButtonMapping(port, updated);
            }
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                writeBinding(i, mappingIt->nativeButton,
                             altIt != nullptr ? altIt->nativeButton : PAD_NATIVE_BUTTON_INVALID);
                PADSerializeMappings();
            }
        };
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(kControllerButtons[i].label);
        ImGui::SameLine(bindingX);
        ImGui::BeginGroup();
        const std::string primaryCaption = std::string(current.label) + "##primary";
        if (ImGui::Button(primaryCaption.c_str(), ImVec2(bindingWidth, 0.0f))) {
            BeginRebind(RebindKind::Controller, kControllerButtons[i].padButton, kControllerButtons[i].label);
        }
        drawThreshold(mappingIt, false);
        ImGui::EndGroup();
        if (altIt != nullptr) {
            const bool altBound = altIt->nativeButton != PAD_NATIVE_BUTTON_INVALID;
            if (!altBound && !altRowExpanded[i]) {
                ImGui::SameLine();
                if (ImGui::SmallButton("+")) {
                    altRowExpanded[i] = true;
                    BeginRebind(RebindKind::Controller, kControllerButtons[i].padButton, kControllerButtons[i].label, true);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Add a second binding; pressing either one works");
                }
            } else {
                BesideBinding(bindingX, bindingWidth + ImGui::CalcTextSize("or").x + ImGui::GetStyle().ItemSpacing.x);
                ImGui::TextUnformatted("or");
                ImGui::SameLine();
                ImGui::BeginGroup();
                const char* altLabel = altBound ? NativeButtonForValue(altIt->nativeButton).label : "None";
                const std::string altCaption = std::string(altLabel) + "##alt";
                if (ImGui::Button(altCaption.c_str(), ImVec2(bindingWidth, 0.0f))) {
                    BeginRebind(RebindKind::Controller, kControllerButtons[i].padButton, kControllerButtons[i].label, true);
                }
                drawThreshold(altIt, true);
                ImGui::EndGroup();
            }
        }
        ImGui::PopID();
    }
}

void DrawClassicMapping(uint32_t port) {
    const ControllerNames::ClassicBindings bindings = ConfiguredClassicBindings(port, false);
    const std::pair<float, float> columns = DrawBindingHeader();
    for (size_t i = 0; i < kClassicButtons.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const auto drawBinding = [&](size_t which) {
            const uint32_t native = bindings[i][which];
            const char* label = native == PAD_NATIVE_BUTTON_INVALID ? "None" : NativeButtonForValue(native).label;
            const std::string caption = std::string(label) + (which == 0 ? "##primary" : "##alt");
            if (ImGui::Button(caption.c_str(), ImVec2(columns.first, 0.0f))) {
                BeginRebind(RebindKind::Controller, static_cast<uint16_t>(i), kClassicButtons[i].label, which == 1);
            }
        };
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(kClassicButtons[i].label);
        ImGui::SameLine(columns.second);
        drawBinding(0);
        BesideBinding(columns.second, columns.first + ImGui::CalcTextSize("or").x + ImGui::GetStyle().ItemSpacing.x);
        ImGui::TextUnformatted("or");
        ImGui::SameLine();
        drawBinding(1);
        ImGui::PopID();
    }
}

std::string ControllerLabel(uint32_t index) {
    const char* name = PADGetNameForControllerIndex(index);
    return name != nullptr ? name : "Unknown controller";
}

// A row is the game's GameCube port or Wii Remote channel; which player it plays is join order.
std::string RowLabel(uint32_t port) {
    return port < PAD_MAX_CONTROLLERS ? "GameCube " + std::to_string(port + 1)
                                      : "Wii Remote " + std::to_string(port - PAD_MAX_CONTROLLERS + 1);
}

// One row per port: the device combo replaces separate assign/unassign/keyboard controls.
void DrawPlayerRow(uint32_t port) {
    // Ports after the GameCube ones are the Wii Remote slots, where a gamepad plays as a Classic Controller.
    const bool wii = port >= PAD_MAX_CONTROLLERS;
    const bool keyboard = KeyboardActive(port);
    const int32_t assigned = PADGetIndexForPort(port);
    const Wiimote::SlotInfo remote = Wiimote::Slot(wii ? port - PAD_MAX_CONTROLLERS : port);
    std::string preview = "None";
    if (wii && remote.attached) {
        preview = WiiRemoteLabel(remote);
    } else if (keyboard) {
        preview = "Keyboard and mouse";
    } else if (assigned >= 0) {
        preview = ControllerLabel(static_cast<uint32_t>(assigned));
    } else if (remote.attached) {
        preview = WiiRemoteLabel(remote);
    }

    ImGui::PushID(static_cast<int>(port));
    ImGui::AlignTextToFramePadding();
    const float deviceX = ImGui::GetCursorPosX() + ImGui::CalcTextSize("Wii Remote 0").x + ImGui::GetFrameHeight() + ImGui::GetFontSize() * 1.2f;
    if (ImGui::RadioButton(RowLabel(port).c_str(), g_controllerPort == static_cast<int>(port))) {
        g_controllerPort = static_cast<int>(port);
    }
    ImGui::SameLine(deviceX);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##device", preview.c_str())) {
        g_controllerPort = static_cast<int>(port);
        if (ImGui::Selectable("None", !keyboard && assigned < 0)) {
            SetKeyboardActive(port, false);
            PADClearPort(port);
            g_configuredControllerIndices.fill(std::numeric_limits<int32_t>::min());
        }
        const uint32_t controllerCount = PADCount();
        for (uint32_t index = 0; index < controllerCount; ++index) {
            std::string item = ControllerLabel(index);
            for (uint32_t other = 0; other < PAD_MAX_ASSIGNABLE_PORTS; ++other) {
                if (other != port && PADGetIndexForPort(other) == static_cast<s32>(index)) {
                    item += " (" + RowLabel(other) + ")";
                    break;
                }
            }
            // Same-named pads (an adapter's four ports) are told apart by holding a button on one.
            SDL_Gamepad* pad = PADGetSDLGamepadForIndex(index);
            for (int button = 0; pad != nullptr && button < SDL_GAMEPAD_BUTTON_COUNT; ++button) {
                if (SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(button))) {
                    item += "  < pressing";
                    break;
                }
            }
            ImGui::PushID(static_cast<int>(index));
            if (ImGui::Selectable((item + "###pad").c_str(), !keyboard && assigned == static_cast<int32_t>(index))) {
                SetKeyboardActive(port, false);
                PADSetPortForIndex(index, port);
                g_configuredControllerIndices.fill(std::numeric_limits<int32_t>::min());
                ApplyConfiguredMappings();
            }
            ImGui::PopID();
        }
        if (!wii && ImGui::Selectable("Keyboard and mouse", keyboard)) {
            SetKeyboardActive(port, true);
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

// The row's preset: Auto follows the controller's type until a preset is picked or a button customized.
void DrawRowPreset(uint32_t port) {
    const bool wii = port >= PAD_MAX_CONTROLLERS;
    const auto& row = RuntimeConfigFile::Get().controllerRowButtons[port];
    const ControllerNames::ControllerPreset* typePreset = TypePreset(port);
    const auto matches = [&](const ControllerNames::ControllerPreset& preset) {
        const size_t count = wii ? kClassicButtons.size() : kControllerButtons.size();
        for (size_t i = 0; i < count; ++i) {
            const auto it = row.find(wii ? kClassicButtons[i].configKey : kControllerButtons[i].configKey);
            if (it == row.end() || it->second != (wii ? preset.classic[i] : preset.gamecube[i])) {
                return false;
            }
        }
        return row.size() == count;
    };
    // Xbox and PlayStation are one layout, so a row's own controller type names it first.
    const bool shared = SharedLayout(port);
    const char* current = "Custom";
    if (row.empty()) {
        const ControllerNames::ControllerPreset* autoPreset = RowAutoPreset(port);
        current = autoPreset != nullptr ? autoPreset->name : shared ? "Shared layout" : "Controller default";
    } else if (typePreset != nullptr && matches(*typePreset)) {
        current = typePreset->name;
    } else {
        const auto it = std::find_if(kControllerPresets.begin(), kControllerPresets.end(), matches);
        current = it != kControllerPresets.end() ? it->name : "Custom";
    }
    const std::string preview = row.empty() ? std::string("Auto: ") + current : current;
    const std::string autoLabel =
        typePreset != nullptr && !shared ? std::string("Auto (") + typePreset->name + ")" : "Auto";

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Preset");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("Auto: Classic Controller Pro").x + ImGui::GetFrameHeight() * 2.0f);
    if (ImGui::BeginCombo("##preset", preview.c_str())) {
        if (ImGui::Selectable(autoLabel.c_str(), row.empty())) {
            // With no preset to apply, the re-apply would leave the old table's buttons on the pad.
            if (!wii) {
                PADRestoreDefaultMapping(port);
            }
            RuntimeConfigFile::ClearControllerRow(port);
            g_configuredControllerIndices[port] = std::numeric_limits<int32_t>::min();
        }
        for (const auto& preset : kControllerPresets) {
            if (ImGui::Selectable(preset.name, !row.empty() && preset.name == current)) {
                WriteRowPreset(port, preset);
            }
        }
        ImGui::EndCombo();
    }
}

void DrawControllerSettings() {
    // mkw100: the Wii Remote rows (a gamepad played as a Wii Remote with a Classic Controller) are
    // for the 8 Player Splitscreen build's players 5-8; the other builds keep the four GameCube rows.
    const uint32_t rows = ModBuild::IsKnownSplitScreen8() ? PAD_MAX_ASSIGNABLE_PORTS : PAD_MAX_CONTROLLERS;
    if (static_cast<uint32_t>(g_controllerPort) >= rows) g_controllerPort = 0;
    for (uint32_t port = 0; port < rows; ++port) {
        DrawPlayerRow(port);
    }
    bool anyRemote = false;
    for (uint32_t player = 0; player < PAD_MAX_CONTROLLERS; ++player) {
        anyRemote |= Wiimote::Slot(player).attached;
    }
    if (PADCount() == 0 && !anyRemote) {
        ImGui::TextDisabled("No controller detected. Plug one in, or pair a Wii Remote under Advanced.");
    }

    const uint32_t port = static_cast<uint32_t>(g_controllerPort);
    ImGui::SeparatorText(RowLabel(port).c_str());
    const bool wii = port >= PAD_MAX_CONTROLLERS;
    const uint32_t slot = wii ? port - PAD_MAX_CONTROLLERS : port;
    const Wiimote::SlotInfo remote = Wiimote::Slot(slot);
    if (remote.attached) {
        DrawWiiRemoteDetails(slot, remote);
        if (!wii && (KeyboardActive(port) || PADGetIndexForPort(port) >= 0)) {
            ImGui::Spacing();
        }
    }
    if (wii) {
        if (!remote.attached && PADGetIndexForPort(port) < 0) {
            ImGui::TextDisabled("No device. Pick one in the list above.");
        } else if (!remote.attached) {
            ImGui::TextUnformatted("The game reads it as a Wii Remote with a Classic Controller.");
            ImGui::TextDisabled("A Wii Remote on this slot takes over.");
            if (!IsWiiUPro(PADGetIndexForPort(port))) {
                DrawRowPreset(port);
                if (ImGui::CollapsingHeader("Customize buttons")) {
                    ImGui::Indent();
                    DrawClassicMapping(port);
                    ImGui::Unindent();
                }
            }
        }
    } else if (KeyboardActive(port)) {
        DrawKeyboardSettings(port);
    } else if (PADGetIndexForPort(port) < 0) {
        if (!remote.attached) {
            ImGui::TextDisabled("No device. Pick one in the list above.");
        }
    } else {
        ImGui::TextUnformatted("Ready to play.");
        DrawMotionTrickSettings(port);
        if (!IsWiiUPro(PADGetIndexForPort(port))) {
            DrawRowPreset(port);
        }
        if (ImGui::CollapsingHeader("Customize buttons")) {
            ImGui::Indent();
            DrawGamepadMapping(port);
            ImGui::Unindent();
        }
    }
}

// ---- The settings that belong to this file, for the F10 menu (settings_menu.h; names and order: settings_menu_table.cpp)

using MenuValue = SettingsMenu::Value;

MenuValue SwitchValue(bool& value, bool normal, std::function<void(bool)> apply) {
    return {.get = [at = &value] { return *at ? 1 : 0; },
            .set = [at = &value, apply = std::move(apply)](int to) { *at = to != 0; apply(*at); },
            .normal = normal ? 1 : 0};
}
MenuValue VolumeValue(int& percent, void (*play)(float), std::function<void(float)> save) {
    return {.get = [at = &percent] { return *at; },
            .set = [at = &percent, play, save = std::move(save)](int to) {
                *at = to;
                play(static_cast<float>(to) / 100.0f);
                save(static_cast<float>(to) / 100.0f);
            },
            .normal = 100, .high = 100};
}

void SetRumble(bool on) {
    PAD_HLE_SetRumbleEnabled(on);
    RuntimeConfigFile::SetRumbleEnabled(on);
    if (!on) {
        // Stop whatever is already running: the game will not send another
        // motor command until its own state machine decides to.
        constexpr std::array<uint32_t, PAD_MAX_CONTROLLERS> stopAll{
            PAD_MOTOR_STOP_HARD, PAD_MOTOR_STOP_HARD, PAD_MOTOR_STOP_HARD, PAD_MOTOR_STOP_HARD,
        };
        PADControlAllMotors(stopAll.data());
    }
}

std::string ExternalMediaNote() {
#if defined(__APPLE__)
    const std::string apps = "Detects other apps with active audio output on macOS 14.2 or later. An app that keeps a silent output running may keep the music muted.\n";
    constexpr const char* kUnavailable = "Not available: it needs macOS 14.2 or later.";
#else
    const std::string apps;
    constexpr const char* kUnavailable = "Media controls are unavailable.";
#endif
    if (!g_attenuateMusicWhenMediaPlays) return apps;
    if (MusicAttenuation::IsExternalMediaPlaying()) return apps + "Something is playing now; the game's music is muted.";
    if (!MusicAttenuation::IsMediaControlInitializationComplete()) return apps + "Checking external audio...";
    if (!MusicAttenuation::IsMediaControlAvailable()) return apps + kUnavailable;
    return apps + "Nothing else is playing now.";
}

void BindSound() {
    using SettingsMenu::Bind;
    Bind("audio.volume", VolumeValue(g_audioVolumePercent, [](float v) { AudioBackend::Instance().SetMasterVolume(v); }, [](float v) { RuntimeConfigFile::SetAudioVolume(v); }));
    Bind("audio.music_volume", VolumeValue(g_musicVolumePercent, [](float v) { MusicAttenuation::SetMusicVolume(v); }, [](float v) { RuntimeConfigFile::SetMusicVolume(v); }));
    Bind("audio.sound_effects_volume", VolumeValue(g_soundEffectsVolumePercent, [](float v) { MusicAttenuation::SetSoundEffectsVolume(v); },
                                                   [](float v) { RuntimeConfigFile::SetSoundEffectsVolume(v); }));
    Bind("audio.ui_volume", VolumeValue(g_uiVolumePercent, [](float v) { MusicAttenuation::SetUiVolume(v); }, [](float v) { RuntimeConfigFile::SetUiVolume(v); }));
    Bind("audio.voices_volume", VolumeValue(g_voicesVolumePercent, [](float v) { MusicAttenuation::SetVoicesVolume(v); }, [](float v) { RuntimeConfigFile::SetVoicesVolume(v); }));
    Bind("audio.muted", SwitchValue(g_audioMuted, false, [](bool on) {
        AudioBackend::Instance().SetMuted(on);
        RuntimeConfigFile::SetAudioMuted(on);
    }));
    Bind("audio.mute_key", {.get = [] { return int(g_muteHotkey); },
                            .set = [](int to) {
                                g_muteHotkey = to;
                                RuntimeConfigFile::SetMuteHotkey(to);
                            },
                            .normal = SDL_SCANCODE_BACKSLASH,
                            .draw = [](float width) { DrawKeyButton("Mute shortcut", g_muteHotkey, RebindKind::MuteHotkey, 0, width); }});
    // Applies at once: SetMixWorkerEnabled joins any mix in flight before switching, so the change never lands mid-frame.
    Bind("audio.mix_worker", SwitchValue(g_audioMixWorker, true, [](bool on) {
        AxDspHle::SetMixWorkerEnabled(on);
        RuntimeConfigFile::SetAudioMixWorker(on);
    }));
    MenuValue media = SwitchValue(g_attenuateMusicWhenMediaPlays, false, [](bool on) {
        MusicAttenuation::SetEnabled(on);
        RuntimeConfigFile::SetAttenuateMusicWhenMediaPlays(on);
    });
    media.note = ExternalMediaNote;
    Bind("audio.attenuate_music_when_media_plays", media);
}

// On a thread of its own: the shell can take long, and more stack than a game thread has.
void OpenFolder(std::filesystem::path which) {
#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
    std::thread([folder = std::move(which)] {
        std::error_code ignored;
        std::filesystem::create_directories(folder, ignored);
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }).detach();
#else
    (void)which;
#endif
}

std::string RecordingNote() {
    const RaceRecorder::Status status = RaceRecorder::CurrentStatus();
    if (!status.notice.empty()) return status.notice;
    if (status.recording) {
        std::array<char, 64> text{};
        std::snprintf(text.data(), text.size(), "Recording: %u:%02u, %.0f MB", unsigned(status.seconds / 60), unsigned(status.seconds % 60), double(status.bytes) / 1e6);
        return text.data();
    }
    return status.finishing != 0 ? "Completing the last video..." : "";
}

void BindRecording() {
    using SettingsMenu::Bind;
    static const auto available = [] { return RaceRecorder::Available(); };
    Bind("video.record_races", {.get = [] { return RaceRecorder::Enabled() ? 1 : 0; }, .set = [](int to) { RaceRecorder::SetEnabled(to != 0); }, .shown = available,
                                .note = [] {
                                    const std::string now = RecordingNote();
                                    return std::string("A minute takes up to about ") + (RuntimeConfigFile::RecordHighQuality() ? "400" : "100") + " MB." + (now.empty() ? "" : "\n") + now;
                                }});
    Bind("video.record_high_quality", {.get = [] { return RuntimeConfigFile::RecordHighQuality() ? 1 : 0; },
                                       .set = [](int to) { RuntimeConfigFile::SetRecordHighQuality(to != 0); }, .shown = available,
                                       .note = [] { return std::string("A minute takes up to about 400 MB with it, 100 MB without."); }});
    Bind("recording.folder", {.set = [](int) { OpenFolder(RaceRecorder::Folder()); }, .shown = available, .note = RecordingNote});
    Bind("recording.none", {.shown = [] { return !RaceRecorder::Available(); },
                            .draw = [](float) { ImGui::TextUnformatted("The game cannot record videos on this system."); }});
}

#if defined(_WIN32)
// The folder the player picked in Windows' own window, which answers on any thread.
std::mutex g_pickedFolderMutex;
std::string g_pickedFolder;

void SDLCALL OnFolderPicked(void*, const char* const* files, int) {
    if (files == nullptr || files[0] == nullptr) return;  // an error, or cancelled
    std::lock_guard lock(g_pickedFolderMutex);
    g_pickedFolder = files[0];
}
#endif

// States in files: only on Windows, and only for races that Start-Race.cmd started.
void BindSaveStates() {
    using SettingsMenu::Bind;
#if defined(_WIN32)
    static const auto available = [] { return true; };
    static const auto pick = [] { SDL_ShowOpenFolderDialog(&OnFolderPicked, nullptr, nullptr, nullptr, false); };
    static const auto folder = [] {
        std::lock_guard lock(g_pickedFolderMutex);
        if (!g_pickedFolder.empty()) RuntimeConfigFile::SetSaveStateFolder(std::exchange(g_pickedFolder, {}));
        return RuntimeConfigFile::PathToUtf8(SaveState::Folder());
    };
#else
    static const auto available = [] { return false; };
    static const auto pick = [] {};
    static const auto folder = [] { return std::string(); };
#endif
    static constexpr std::array<uint32_t, 6> kMinutes = {0, 5, 10, 15, 30, 60};
    Bind("save_states.minutes", {.get = [] {
                                     const auto it = std::find(kMinutes.begin(), kMinutes.end(), RuntimeConfigFile::SaveStateMinutes());
                                     return it != kMinutes.end() ? int(it - kMinutes.begin()) : -1;  // -1: another one, from Config.toml
                                 },
                                 .set = [](int to) { RuntimeConfigFile::SetSaveStateMinutes(kMinutes[size_t(to)]); }, .high = int(kMinutes.size()) - 1, .shown = available});
    Bind("save_states.now", {.set = [](int) { SaveState::SaveToDisk(); }, .shown = available});
    Bind("save_states.folder", {.set = [](int) { OpenFolder(SaveState::Folder()); }, .shown = available, .note = folder});
    Bind("save_states.pick", {.set = [](int) { pick(); }, .shown = available, .note = folder});
}

int ResolutionChoice() {
    const auto it = std::find_if(kResolutions.begin(), kResolutions.end(), [](const ResolutionItem& item) { return std::fabs(item.scale - g_resolutionScale) < 0.001f; });
    return it != kResolutions.end() ? static_cast<int>(it - kResolutions.begin()) : -1;  // -1: another one, from Config.toml
}

void SetDisplayMode(int to) {
    const auto mode = static_cast<AuroraDisplayMode>(to);
    aurora_set_display_mode(mode);
    g_displayMode = static_cast<int>(aurora_get_display_mode());
    if (g_displayMode == to) RuntimeConfigFile::SetDisplayMode(std::string(kDisplayModeConfigNames[static_cast<size_t>(to)]));
}

void SetFrameRate(uint32_t to) {
    if (to == g_frameRate) return;
    g_frameRate = to;
    GX_SYNC_INLINE();
    aurora_set_frame_interpolation_fps(to);
    RuntimeConfigFile::SetFrameInterpolationFps(to);
    if (aurora_get_display_mode() == AURORA_DISPLAY_MODE_EXCLUSIVE) {
        // Re-apply exclusive mode so the display refresh tracks the new target.
        aurora_set_display_mode(AURORA_DISPLAY_MODE_EXCLUSIVE);
    }
}

#if defined(__APPLE__)
std::string MetalFxNote() {
    switch (aurora_get_metalfx_status()) {
    case AURORA_METALFX_ACTIVE: return "Active: upscaling the game image before the overlay.";
    case AURORA_METALFX_NOT_UPSCALING: return "Choose a lower resolution to use MetalFX.";
    case AURORA_METALFX_UNSUPPORTED: return "Requires macOS 13+, Metal, and a MetalFX-capable GPU.";
    case AURORA_METALFX_ERROR: return "Unavailable after a renderer error; turn it off and on to retry.";
    default: return aurora_is_metalfx_spatial_supported() ? "" : "Not available on this device.";
    }
}
#endif

void BindPicture() {
    using SettingsMenu::Bind;
    Bind("video.resolution_multiplier", {.get = ResolutionChoice, .set = [](int to) { SetResolutionScale(kResolutions[static_cast<size_t>(to)].scale); }, .normal = 1,
                                         .high = static_cast<int>(kResolutions.size()) - 1});
    Bind("video.display_mode", {.get = [] { return static_cast<int>(aurora_get_display_mode()); }, .set = SetDisplayMode, .high = 2});
    Bind("video.vsync", SwitchValue(g_vsync, false, [](bool on) {
        aurora_enable_vsync(on);
        RuntimeConfigFile::SetVsync(on);
    }));
    Bind("video.show_fps", SwitchValue(g_showFps, true, [](bool on) { RuntimeConfigFile::SetShowFps(on); }));
    Bind("video.low_detail_cpus", SwitchValue(g_lowDetailCpus, true, [](bool on) { RuntimeConfigFile::SetLowDetailCpus(on); }));
    Bind("video.low_detail_course", SwitchValue(g_lowDetailCourse, false, [](bool on) { RuntimeConfigFile::SetLowDetailCourse(on); }));
    Bind("video.widescreen", SwitchValue(g_widescreen, true, [](bool on) { RuntimeConfigFile::SetWidescreen(on); }));
    Bind("video.force_aspect", SwitchValue(g_forceAspect, false, [](bool on) {
        SetMkwForceAspect(on);
        RuntimeConfigFile::SetForceAspect(on);
    }));
    Bind("video.disable_bloom", {.get = [] { return (g_disabledPostProcessingPaths & 0x10u) != 0 ? 1 : 0; },
                                 .set = [](int to) {
                                     g_disabledPostProcessingPaths = to != 0 ? g_disabledPostProcessingPaths | 0x10u : g_disabledPostProcessingPaths & ~0x10u;
                                     RuntimeGameGraphicsOptions::SetDisabledPostProcessingPaths(g_disabledPostProcessingPaths);
                                     RuntimeConfigFile::SetDisabledPostProcessingPaths(g_disabledPostProcessingPaths);
                                 }});
    Bind("video.disable_copy_filter", SwitchValue(g_disableCopyFilter, true, [](bool on) {
        GX_SYNC_INLINE();
        aurora_set_disable_copy_filter(on);
        RuntimeConfigFile::SetDisableCopyFilter(on);
    }));
    Bind("video.skip_unready_pipelines", SwitchValue(g_skipUnreadyPipelines, true, [](bool on) {
        GX_SYNC_INLINE();
        aurora_set_skip_unready_pipelines(on);
        RuntimeConfigFile::SetSkipUnreadyPipelines(on);
    }));
    // The right end, a step past the most, is no limit (0).
    static constexpr int kLeast = 2000, kMost = 60000, kNoLimit = kMost + 1000;
    Bind("video.far_cpu_distance", {.get = [] {
                                        const uint32_t set = FarCpu::DrawDistance();
                                        return set == 0 ? kNoLimit : static_cast<int>(std::min<uint32_t>(set, kMost));
                                    },
                                    .set = [](int to) { FarCpu::SetDrawDistance(to > kMost ? 0 : static_cast<uint32_t>(std::max(to, kLeast))); },
                                    .normal = kNoLimit, .low = kLeast, .high = kNoLimit});
    // One of the player's own, from the configuration file, shows as the listed one below it.
    Bind("video.frame_interpolation_fps", {.get = [] {
                                               size_t at = 0;
                                               for (size_t i = 0; i < kFrameRates.size(); ++i) if (kFrameRates[i] <= g_frameRate) at = i;
                                               return static_cast<int>(at);
                                           },
                                           .set = [](int to) { SetFrameRate(kFrameRates[static_cast<size_t>(to)]); },
                                           .high = static_cast<int>(kFrameRates.size()) - 1,
                                           .changed = [] { return g_frameRate != 0; },
                                           .note = [] {
                                               AuroraPictureTiming timing{};
                                               aurora_get_picture_timing(&timing);
                                               return std::string(g_frameRate != 0 && timing.stride != 1
                                                                      ? "This computer can't keep up, so there are fewer pictures for now. A lower resolution helps." : "");
                                           }});
    static constexpr std::array<uint32_t, 3> kAhead{0, 50, 100};
    Bind("video.frame_interpolation_ahead", {.get = [] { return g_picturesAhead >= kAhead[2] ? 2 : g_picturesAhead >= kAhead[1] ? 1 : 0; },
                                             .set = [](int to) {
                                                 g_picturesAhead = kAhead[static_cast<size_t>(to)];
                                                 aurora_set_frame_interpolation_ahead(static_cast<float>(g_picturesAhead) / 100.0f);
                                                 RuntimeConfigFile::SetFrameInterpolationAhead(g_picturesAhead);
                                             },
                                             .high = 2});
    Bind("video.late_tick_start", SwitchValue(g_lateTickStart, false, [](bool on) {
        VI_HLE_SetLateTickStart(on);
        RuntimeConfigFile::SetLateTickStart(on);
    }));
    MenuValue overlay = SwitchValue(g_debugOverlay, false, [](bool on) {
        PerfStats::SetOverlayEnabled(on);
        RuntimeConfigFile::SetDebugOverlay(on);
    });
    overlay.shown = [] { return g_debugOptions; };
    Bind("video.debug_overlay", overlay);
#if defined(__APPLE__)
    MenuValue metalFx = SwitchValue(g_metalFxSpatialUpscaling, false, [](bool on) {
        aurora_set_metalfx_spatial(on);
        RuntimeConfigFile::SetMetalFxSpatialUpscaling(on);
    });
    metalFx.live = [] { return aurora_is_metalfx_spatial_supported(); };
    metalFx.note = MetalFxNote;
    Bind("video.metalfx_spatial_upscaling", metalFx);
#else
    Bind("video.metalfx_spatial_upscaling", {.get = [] { return 0; }, .shown = [] { return false; }});
#endif
    Bind("video.graphics_api", {.draw = [](float) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(GraphicsApiDisplayName());
    }});
}

void BindControls() {
    using SettingsMenu::Bind;
    Bind("controls.players", {.draw = [](float) { DrawControllerSettings(); }});
    Bind("controls.unknown", {.shown = controller_mapping_wizard::NeedsSetup, .draw = [](float) { controller_mapping_wizard::DrawSetupList(); }});
    Bind("controller.rumble", SwitchValue(g_rumbleEnabled, true, SetRumble));
    Bind("controls.wii_remotes", {.draw = [](float) { DrawWiiRemoteSetup(); }, .waiting = [] { return g_wiiRemotesEnabled != g_wiiRemotesAtLaunch; }});
    Bind("controls.expressions", {.shown = [] {
                                      const uint32_t port = static_cast<uint32_t>(g_controllerPort);
                                      return port < PAD_MAX_CONTROLLERS && !KeyboardActive(port) && PADGetIndexForPort(port) >= 0;
                                  },
                                  .draw = [](float) { DrawExpressionSettings(); }});
}

namespace debug_overlay {

constexpr float kGraphWindowMs = 2000.0f;
constexpr float kGameFrameMs = 1000.0f / 60.0f;
constexpr ImVec2 kGraphSize{420.0f, 90.0f};
constexpr ImU32 kNativeColor = IM_COL32(235, 235, 235, 255);
constexpr ImU32 kInterpolatedColor = IM_COL32(90, 200, 120, 255);
constexpr ImU32 kMissedColor = IM_COL32(255, 80, 80, 255);
constexpr ImU32 kLateColor = IM_COL32(255, 220, 60, 255);
// A present this far past its scheduled slot is visibly mistimed.
constexpr float kLatePresentMs = 1.0f;
constexpr ImU32 kBusyColor = IM_COL32(255, 170, 60, 220);
constexpr ImU32 kWaitColor = IM_COL32(110, 160, 255, 200);
constexpr ImVec4 kHeaderColor{0.55f, 0.8f, 1.0f, 1.0f};

struct StepSample {
    float ms = 0.0f;     // duration, also the plotted height
    float overlay = -1;  // optional second series (negative: none)
    ImU32 color = kNativeColor;
};

// Time-axis step plot: every sample is as wide as it lasted, so a hitch reads as a wide, tall
// step and graphs sharing kGraphWindowMs line up in time. Newest sample is at the right edge.
void DrawStepGraph(const char* id, const StepSample* samples, size_t count, float yMaxMs,
                   std::initializer_list<std::pair<float, const char*>> references, ImU32 overlayColor) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 end{origin.x + kGraphSize.x, origin.y + kGraphSize.y};
    ImGui::Dummy(kGraphSize);
    ImGui::PushID(id);
    draw->AddRectFilled(origin, end, IM_COL32(0, 0, 0, 110));
    const auto yOf = [&](float ms) {
        return end.y - std::clamp(ms / yMaxMs, 0.0f, 1.0f) * kGraphSize.y;
    };
    for (const auto& [ms, label] : references) {
        if (ms <= 0.0f || ms > yMaxMs) {
            continue;
        }
        const float y = yOf(ms);
        draw->AddLine(ImVec2(origin.x, y), ImVec2(end.x, y), IM_COL32(255, 255, 255, 60));
        draw->AddText(ImVec2(origin.x + 2.0f, y - ImGui::GetTextLineHeight()), IM_COL32(255, 255, 255, 120), label);
    }
    char top[32];
    std::snprintf(top, sizeof(top), "%.0f ms", yMaxMs);
    draw->AddText(ImVec2(end.x - ImGui::CalcTextSize(top).x - 2.0f, origin.y), IM_COL32(255, 255, 255, 120), top);

    const float pixelsPerMs = kGraphSize.x / kGraphWindowMs;
    float right = end.x;
    float previousY = -1.0f;
    float previousOverlayY = -1.0f;
    for (size_t i = count; i-- > 0 && right > origin.x;) {
        const StepSample& sample = samples[i];
        const float left = std::max(origin.x, right - sample.ms * pixelsPerMs);
        const float y = yOf(sample.ms);
        draw->AddLine(ImVec2(left, y), ImVec2(right, y), sample.color, 1.5f);
        if (previousY >= 0.0f) {
            draw->AddLine(ImVec2(right, y), ImVec2(right, previousY), sample.color, 1.0f);
        }
        previousY = y;
        if (sample.overlay >= 0.0f) {
            const float overlayY = yOf(sample.overlay);
            draw->AddLine(ImVec2(left, overlayY), ImVec2(right, overlayY), overlayColor, 1.0f);
            if (previousOverlayY >= 0.0f) {
                draw->AddLine(ImVec2(right, overlayY), ImVec2(right, previousOverlayY), overlayColor, 1.0f);
            }
            previousOverlayY = overlayY;
        }
        right = left;
    }
    ImGui::PopID();
}

// Events per second over the time the counted samples actually cover; a long hitch can make that
// more than the nominal one-second window.
float PerSecond(size_t count, float coveredMs) {
    return coveredMs > 0.0f ? static_cast<float>(count) * 1000.0f / coveredMs : 0.0f;
}

// Y range that keeps the expected frame time in the lower half and still shows spikes.
float GraphRange(float expectedMs, float worstMs) {
    float range = std::max(expectedMs * 2.0f, 8.0f);
    while (range < worstMs && range < 100.0f) {
        range *= 2.0f;
    }
    return range;
}

struct WindowStats {
    float fps = 0.0f;
    float onePercentLowFps = 0.0f;
    float worstMs = 0.0f;
    size_t count = 0;
};

// Stats over the newest samples covering `windowMs`.
template <typename T, typename F>
WindowStats ComputeStats(const T* samples, size_t count, float windowMs, F&& durationOf) {
    WindowStats stats;
    std::vector<float> durations;
    float total = 0.0f;
    for (size_t i = count; i-- > 0 && total < windowMs;) {
        const float ms = durationOf(samples[i]);
        if (ms <= 0.0f) {
            continue;
        }
        durations.push_back(ms);
        total += ms;
    }
    if (durations.empty() || total <= 0.0f) {
        return stats;
    }
    stats.count = durations.size();
    stats.fps = 1000.0f * static_cast<float>(durations.size()) / total;
    const size_t p99 = std::min(durations.size() - 1, durations.size() * 99 / 100);
    std::nth_element(durations.begin(), durations.begin() + static_cast<ptrdiff_t>(p99), durations.end());
    stats.onePercentLowFps = durations[p99] > 0.0f ? 1000.0f / durations[p99] : 0.0f;
    stats.worstMs = *std::max_element(durations.begin(), durations.end());
    return stats;
}

// Interpolation counters are cumulative; the overlay shows them as per-second rates.
struct InterpolationRates {
    Clock::time_point sampledAt{};
    AuroraFrameInterpolationDiagnostics last{};
    uint64_t lastSkippedSlots = 0;
    float sealedPerSecond = 0.0f;
    float lowMatchPercent = 0.0f;
    float lateFramesPerSecond = 0.0f;
    float skippedSlotsPerSecond = 0.0f;
};
InterpolationRates g_interpolationRates;

std::array<float, PerfStats::kFrameHistorySize> g_matchHistory{};
size_t g_matchHistoryWrite = 0;
uint64_t g_matchSampledFrame = UINT64_MAX;

void UpdateInterpolationRates(const AuroraFrameInterpolationDiagnostics& now) {
    InterpolationRates& rates = g_interpolationRates;
    const auto time = Clock::now();
    const uint64_t skipped = aurora_get_skipped_interpolation_slots();
    if (rates.sampledAt == Clock::time_point{} || now.framesSealed < rates.last.framesSealed) {
        rates.sampledAt = time;
        rates.last = now;
        rates.lastSkippedSlots = skipped;
        return;
    }
    const float seconds = std::chrono::duration<float>(time - rates.sampledAt).count();
    if (seconds < 1.0f) {
        return;
    }
    const auto delta = [](uint64_t current, uint64_t previous) {
        return static_cast<float>(current >= previous ? current - previous : 0);
    };
    const float sealed = delta(now.framesSealed, rates.last.framesSealed);
    rates.sealedPerSecond = sealed / seconds;
    rates.lowMatchPercent = sealed > 0 ? 100.0f * delta(now.framesLowMatch, rates.last.framesLowMatch) / sealed : 0;
    rates.lateFramesPerSecond = delta(now.framesLate, rates.last.framesLate) / seconds;
    rates.skippedSlotsPerSecond = delta(skipped, rates.lastSkippedSlots) / seconds;
    rates.sampledAt = time;
    rates.last = now;
    rates.lastSkippedSlots = skipped;
}

void SectionHeader(const char* text) {
    ImGui::Spacing();
    ImGui::TextColored(kHeaderColor, "%s", text);
}

void Legend(ImU32 color, const char* label) {
    ImGui::SameLine();
    ImGui::ColorButton(label, ImGui::ColorConvertU32ToFloat4(color),
                       ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder,
                       ImVec2(ImGui::GetTextLineHeight() * 0.6f, ImGui::GetTextLineHeight() * 0.6f));
    ImGui::SameLine(0.0f, 3.0f);
    ImGui::TextDisabled("%s", label);
}

void DrawPresentSection(uint32_t targetFps) {
    static std::array<AuroraPresentSample, 1024> history{};
    const uint32_t count = aurora_get_present_history(history.data(), static_cast<uint32_t>(history.size()));
    const WindowStats stats =
        ComputeStats(history.data(), count, 1000.0f, [](const AuroraPresentSample& s) { return s.intervalMs; });

    std::vector<StepSample> steps;
    steps.reserve(count);
    float interpolatedMs = 0.0f;
    float totalMs = 0.0f;
    float waitTotal = 0.0f;
    float waitWorst = 0.0f;
    size_t waitCount = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& sample = history[i];
        if (sample.intervalMs <= 0.0f) {
            continue;
        }
        steps.push_back({.ms = sample.intervalMs,
                         .overlay = sample.waitMs,
                         .color = sample.lateMs > kLatePresentMs ? kLateColor
                                  : sample.interpolated          ? kInterpolatedColor
                                                                 : kNativeColor});
    }
    float covered = 0.0f;
    size_t latePresents = 0;
    for (uint32_t i = count; i-- > 0 && covered < 1000.0f;) {
        const auto& sample = history[i];
        covered += sample.intervalMs;
        totalMs += sample.intervalMs;
        if (sample.interpolated) {
            interpolatedMs += sample.intervalMs;
        }
        waitTotal += sample.waitMs;
        waitWorst = std::max(waitWorst, sample.waitMs);
        latePresents += sample.lateMs > kLatePresentMs ? 1 : 0;
        ++waitCount;
    }

    SectionHeader("Presented frames (every frame sent to the display)");
    if (stats.count == 0) {
        ImGui::TextDisabled("No presents yet");
        return;
    }
    ImGui::Text("%.1f fps   1%% low %.1f   worst %.2f ms", stats.fps, stats.onePercentLowFps, stats.worstMs);
    ImGui::Text("interpolated %.0f%% of screen time   present wait avg %.2f / max %.2f ms",
                totalMs > 0 ? 100.0f * interpolatedMs / totalMs : 0.0f,
                waitCount ? waitTotal / static_cast<float>(waitCount) : 0.0f, waitWorst);
    if (latePresents > 0) {
        ImGui::TextColored(kWarnColor, "late presents %.1f/s: handed over more than %.0f ms too late",
                           PerSecond(latePresents, covered), kLatePresentMs);
    }
    const float expectedMs = targetFps != 0 ? 1000.0f / static_cast<float>(targetFps) : kGameFrameMs;
    char targetLabel[32];
    std::snprintf(targetLabel, sizeof(targetLabel), "%u fps", targetFps != 0 ? targetFps : 60u);
    DrawStepGraph("presents", steps.data(), steps.size(), GraphRange(expectedMs, stats.worstMs),
                  {{expectedMs, targetLabel}, {kGameFrameMs, "60 fps"}}, kWaitColor);
    ImGui::TextDisabled("Legend:");
    Legend(kNativeColor, "native");
    Legend(kInterpolatedColor, "interpolated");
    Legend(kLateColor, "late");
    Legend(kWaitColor, "present wait");
}

void DrawGameFrameSection() {
    std::array<PerfStats::FrameSample, PerfStats::kFrameHistorySize> history{};
    const size_t count = PerfStats::CopyFrameHistory(history.data(), history.size());
    SectionHeader("Game frames (60 Hz simulation + GX)");
    if (count == 0) {
        ImGui::TextDisabled("Collecting...");
        return;
    }
    const WindowStats stats = ComputeStats(history.data(), count, 1000.0f,
                                           [](const PerfStats::FrameSample& s) { return s.intervalMs; });
    std::vector<StepSample> steps;
    steps.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        steps.push_back({.ms = history[i].intervalMs,
                         .overlay = history[i].busyMs,
                         .color = history[i].missedRetrace ? kMissedColor : kNativeColor});
    }
    float busyTotal = 0.0f;
    float busyWorst = 0.0f;
    size_t busyCount = 0;
    size_t missed = 0;
    float covered = 0.0f;
    for (size_t i = count; i-- > 0 && covered < 1000.0f;) {
        covered += history[i].intervalMs;
        busyTotal += history[i].busyMs;
        busyWorst = std::max(busyWorst, history[i].busyMs);
        missed += history[i].missedRetrace ? 1 : 0;
        ++busyCount;
    }
    const float busyAverage = busyCount ? busyTotal / static_cast<float>(busyCount) : 0.0f;
    ImGui::Text("%.1f fps   1%% low %.1f   worst %.2f ms", stats.fps, stats.onePercentLowFps, stats.worstMs);
    if (missed > 0) {
        ImGui::TextColored(kWarnColor, "missed vblank %.1f/s", PerSecond(missed, covered));
    }
    ImGui::Text("game thread busy avg %.2f / max %.2f ms (budget %.2f ms, %.0f%% used)", busyAverage, busyWorst,
                kGameFrameMs, 100.0f * busyAverage / kGameFrameMs);
    DrawStepGraph("game", steps.data(), steps.size(), GraphRange(kGameFrameMs, stats.worstMs),
                  {{kGameFrameMs, "16.7 ms"}}, kBusyColor);
    ImGui::TextDisabled("Legend:");
    Legend(kNativeColor, "frame time");
    Legend(kMissedColor, "missed vblank");
    Legend(kBusyColor, "game thread busy");
}

void DrawInterpolationSection(uint32_t targetFps) {
    SectionHeader("framerate");
    AuroraFrameInterpolationDiagnostics diagnostics{};
    aurora_get_frame_interpolation_diagnostics(&diagnostics);
    UpdateInterpolationRates(diagnostics);
    if (targetFps == 0 || diagnostics.targetFps == 0) {
        ImGui::TextDisabled("default");
        return;
    }
    const float matchPercent =
        diagnostics.matchable ? 100.0f * static_cast<float>(diagnostics.matches) / diagnostics.matchable : 100.0f;
    if (g_matchSampledFrame != g_presentedFrame) {
        g_matchSampledFrame = g_presentedFrame;
        g_matchHistory[g_matchHistoryWrite] = matchPercent;
        g_matchHistoryWrite = (g_matchHistoryWrite + 1) % g_matchHistory.size();
    }
    const auto& rates = g_interpolationRates;
    AuroraPictureTiming timing{};
    aurora_get_picture_timing(&timing);
    ImGui::Text("%u pictures/s   shown %.1f ms after a step (preparing %.1f, graphics card %.1f)", targetFps,
                timing.delayMs, timing.preparationMs, timing.pictureWorkMs);
    ImGui::Text("draws matched %.0f%% (%u/%u, %u candidates)", matchPercent, diagnostics.matches,
                diagnostics.matchable, diagnostics.candidates);
    ImGui::Text("particles %u (new %u)   spinning %u   2D %u   textures, lights, colors %u", diagnostics.particles,
                diagnostics.newParticles, diagnostics.spinning, diagnostics.flat, diagnostics.changed);
    ImGui::Text("found by their place %u   carried along %u", diagnostics.placed, diagnostics.carried);
    // Matched but rejected by the motion gate: these repeat the end pose in every picture, which looks
    // like duplicated frames while every timing number stays healthy.
    ImGui::TextColored(diagnostics.frozen > 0 ? kWarnColor : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                       "frozen transforms %u (moved %u, turned %u, bad %u)   camera-arc %u", diagnostics.frozen,
                       diagnostics.frozenMoved, diagnostics.frozenTurned,
                       diagnostics.frozen - std::min(diagnostics.frozen, diagnostics.frozenMoved + diagnostics.frozenTurned),
                       diagnostics.rotationCompensated);
    const ImVec4 lowColor = rates.lowMatchPercent > 10.0f ? kWarnColor : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    ImGui::TextColored(lowColor, "low-match frames %.0f%%", rates.lowMatchPercent);
    const bool dropping = rates.skippedSlotsPerSecond > 0.5f || rates.lateFramesPerSecond > 0.5f;
    ImGui::TextColored(dropping ? kWarnColor : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                       "pictures dropped %.0f/s   late frames %.0f/s", rates.skippedSlotsPerSecond,
                       rates.lateFramesPerSecond);
    // Unmatched draws render their end-frame pose in every picture: low match means parts of the
    // scene move at 60 Hz even though presents run at the target rate.
    std::array<float, PerfStats::kFrameHistorySize> ordered{};
    for (size_t i = 0; i < ordered.size(); ++i) {
        ordered[i] = g_matchHistory[(g_matchHistoryWrite + i) % g_matchHistory.size()];
    }
    ImGui::PlotLines("##match", ordered.data(), static_cast<int>(ordered.size()), 0, "draws matched % (per game frame)",
                     0.0f, 100.0f, ImVec2(kGraphSize.x, 45.0f));
}

void DrawRendererSection(double refreshRate, bool vsync) {
    SectionHeader("Renderer");
    const AuroraStats* stats = aurora_get_stats();
    ImGui::Text("%s   display %.0f Hz   VSync %s", GraphicsApiDisplayName(), refreshRate, vsync ? "on" : "off");
    if (stats != nullptr) {
        ImGui::Text("%u draws (%u merged)   %u pipelines   %u compiling", stats->drawCallCount,
                    stats->mergedDrawCallCount, stats->createdPipelines, stats->queuedPipelines);
        ImGui::Text("upload/frame: vtx %.1f KB  idx %.1f KB  uni %.1f KB  tex %.1f KB", stats->lastVertSize / 1024.0f,
                    stats->lastIndexSize / 1024.0f, stats->lastUniformSize / 1024.0f,
                    stats->lastTextureUploadSize / 1024.0f);
    }
}

} // namespace debug_overlay

void DrawFpsOverlay() {
    AuroraPresentTiming presentTiming{};
    aurora_get_present_timing(&presentTiming);
    const uint32_t targetFps = aurora_get_interpolated_picture_rate();
    const double refreshRate = aurora_get_display_refresh_rate();
    const bool interpolationInactive =
        g_frameRate > AURORA_INTERPOLATION_DISPLAY_RATE && !aurora_display_shows_interpolation();
    static PacingWarning warning;
    const bool unevenPacing = !StartupScreenVisible() &&
        warning.Visible(targetFps, refreshRate, g_vsync, interpolationInactive, Clock::now());
    PerfStats::SetOverlayEnabled(g_debugOverlay);
    const bool showFps = g_showFps || g_debugOverlay;
    if (!showFps && !unevenPacing && !interpolationInactive) {
        return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    constexpr float kMargin = 10.0f;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - kMargin, kMargin), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.55f);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_AlwaysAutoResize |
                                         ImGuiWindowFlags_NoDecoration |
                                         ImGuiWindowFlags_NoFocusOnAppearing |
                                         ImGuiWindowFlags_NoInputs |
                                         ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoNav |
                                         ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("FPS Overlay", nullptr, kFlags)) {
        if (showFps && presentTiming.sampleCount == 0) {
            ImGui::TextUnformatted("FPS: --");
        } else if (showFps) {
            // Present timing includes the additional frames produced by
            // interpolation, so this remains the actual displayed FPS.
            ImGui::Text("FPS: %.1f", presentTiming.framesPerSecond);
            // Presents that repeat the image before them count here as well, so that
            // the counter alone could read 180 while the motion on screen is 60 Hz.
            // Surface the divergence instead of hiding it.
            if (presentTiming.effectiveFramesPerSecond <
                presentTiming.framesPerSecond * 0.95) {
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "Motion: %.1f",
                                   presentTiming.effectiveFramesPerSecond);
            }
        }
        if (interpolationInactive) {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f),
                               "%u FPS interpolation has no effect on a %.0f Hz display.", g_frameRate,
                               refreshRate);
        }
        if (unevenPacing) {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f),
                               "%u FPS interpolation on a %.0f Hz display without VSync is not smooth.\n"
                               "Enable VSync for smooth motion.",
                               targetFps, refreshRate);
        }
        if (g_debugOverlay) {
            ImGui::SetWindowFontScale(0.9f);
            debug_overlay::DrawPresentSection(targetFps);
            debug_overlay::DrawGameFrameSection();
            debug_overlay::DrawInterpolationSection(targetFps);
            debug_overlay::DrawRendererSection(refreshRate, g_vsync);
            ImGui::SetWindowFontScale(1.0f);
        }
    }
    ImGui::End();
}

// At the top while a race is recorded: how long the video is, or why it ended early. Not part of the video.
void DrawRecordingOverlay() {
    const RaceRecorder::Status status = RaceRecorder::CurrentStatus();
    if (g_topBarVisible || (!status.recording && status.notice.empty())) {
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, 10.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.8f);
    if (ImGui::Begin("Recording overlay", nullptr,
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings)) {
        if (!status.notice.empty()) {
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.25f, 1.0f), "%s", status.notice.c_str());
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "REC %u:%02u", status.seconds / 60, status.seconds % 60);
        }
    }
    ImGui::End();
}

void DrawShaderCompilationStatus() {
    const uint32_t queuedPipelines = aurora_get_queued_pipeline_count();
    if (queuedPipelines == 0) {
        return;
    }

    constexpr float kMargin = 10.0f;
    ImGui::SetNextWindowPos(ImVec2(kMargin, kMargin), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(7.0f, 4.0f));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_AlwaysAutoResize |
                                        ImGuiWindowFlags_NoDecoration |
                                        ImGuiWindowFlags_NoFocusOnAppearing |
                                        ImGuiWindowFlags_NoInputs |
                                        ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoNav |
                                        ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("Shader Compilation Status", nullptr, kFlags)) {
        ImGui::SetWindowFontScale(0.85f);
        if (aurora_get_prewarm_parked()) {
            ImGui::Text("%u shader%s deferred (out of memory; compile on use)", queuedPipelines,
                        queuedPipelines == 1 ? "" : "s");
        } else {
            ImGui::Text("%u shader%s compiling", queuedPipelines, queuedPipelines == 1 ? "" : "s");
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void DrawStartupScreen() {
    if (!StartupScreenVisible()) {
        return;
    }

    const SettingsMenu::Look look;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(viewport->Size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 255));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoDecoration |
                                        ImGuiWindowFlags_NoFocusOnAppearing |
                                        ImGuiWindowFlags_NoInputs |
                                        ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoNav |
                                        ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (ImGui::Begin("Wiicompiled Startup", nullptr, kFlags)) {
        // For minutes the only thing on the screen: in the menu's font, as big as the picture allows.
        SettingsMenu::PushBig();
        const float room = std::min(viewport->Size.y, viewport->Size.x * 0.6f);
        float y = viewport->Size.y * 0.5f - room * 0.1f;
        const auto centred = [&](const char* text, float share) {
            ImGui::SetWindowFontScale(1.0f);
            ImGui::SetWindowFontScale(room * share / std::max(1.0f, ImGui::GetFontSize()));
            const ImVec2 size = ImGui::CalcTextSize(text);
            ImGui::SetCursorPos(ImVec2(std::max(0.0f, (viewport->Size.x - size.x) * 0.5f), y));
            ImGui::TextUnformatted(text);
            y += size.y * 1.3f;
        };
        centred("WiiCompiled", 0.075f);
        if (g_bootShaderNotice && !g_bootShadersReady.load(std::memory_order_relaxed)) {
            char line[96];
            std::snprintf(line, sizeof(line), "Compiling shaders, please hold on: %u remaining",
                          aurora_get_queued_pipeline_count());
            centred(line, 0.05f);
        }
        centred("Press F10 to open settings", 0.035f);
        SettingsMenu::PopBig();
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

// Turns one Config.toml token into a host-pad button. Accepts the same positional
// names the controller wizard uses ("north", "left_shoulder", ...) via the shared
// ControllerNames table, plus a few Xbox-friendly aliases so a player can write
// "LB+RB+Y" without looking anything up. Returns INVALID for anything unknown, so a
// typo drops just that button, matching the rest of the config vocabulary.
SDL_GamepadButton ResolveHotkeyToken(std::string_view token) {
    struct Alias {
        std::string_view name;
        SDL_GamepadButton button;
    };
    static constexpr Alias kAliases[] = {
        {"a", SDL_GAMEPAD_BUTTON_SOUTH},
        {"b", SDL_GAMEPAD_BUTTON_EAST},
        {"x", SDL_GAMEPAD_BUTTON_WEST},
        {"y", SDL_GAMEPAD_BUTTON_NORTH},
        {"lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
        {"rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
        {"l1", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
        {"r1", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
        {"back", SDL_GAMEPAD_BUTTON_BACK},
        {"select", SDL_GAMEPAD_BUTTON_BACK},
        {"start", SDL_GAMEPAD_BUTTON_START},
        {"menu", SDL_GAMEPAD_BUTTON_START},
        {"guide", SDL_GAMEPAD_BUTTON_GUIDE},
        {"l3", SDL_GAMEPAD_BUTTON_LEFT_STICK},
        {"r3", SDL_GAMEPAD_BUTTON_RIGHT_STICK},
        {"up", SDL_GAMEPAD_BUTTON_DPAD_UP},
        {"down", SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {"left", SDL_GAMEPAD_BUTTON_DPAD_LEFT},
        {"right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT},
    };
    for (const Alias& alias : kAliases) {
        if (token == alias.name) {
            return alias.button;
        }
    }
    if (const ControllerNames::NativeButtonItem* item = ControllerNames::FindNativeButton(token)) {
        if (item->nativeButton != PAD_NATIVE_BUTTON_INVALID) {
            return static_cast<SDL_GamepadButton>(item->nativeButton);
        }
    }
    return SDL_GAMEPAD_BUTTON_INVALID;
}

// Parses the '+'-joined overlay_hotkey string. Case-insensitive, tolerates spaces, and
// treats "none"/"off"/empty as "no gamepad chord" (F10 and the mouse still open the menu).
std::vector<SDL_GamepadButton> ParseOverlayHotkey(std::string_view spec) {
    std::vector<SDL_GamepadButton> buttons;
    size_t begin = 0;
    while (begin <= spec.size()) {
        const size_t plus = spec.find('+', begin);
        const std::string_view raw =
            spec.substr(begin, plus == std::string_view::npos ? std::string_view::npos : plus - begin);
        std::string token;
        token.reserve(raw.size());
        for (char c : raw) {
            token += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        token = ControllerNames::TrimToken(token);
        if (token == "none" || token == "off" || token == "disabled") {
            return {};
        }
        if (!token.empty()) {
            const SDL_GamepadButton button = ResolveHotkeyToken(token);
            if (button != SDL_GAMEPAD_BUTTON_INVALID &&
                std::find(buttons.begin(), buttons.end(), button) == buttons.end()) {
                buttons.push_back(button);
            }
        }
        if (plus == std::string_view::npos) {
            break;
        }
        begin = plus + 1;
    }
    return buttons;
}

const std::vector<SDL_GamepadButton>& OverlayHotkeyButtons() {
    static const std::vector<SDL_GamepadButton> buttons =
        ParseOverlayHotkey(RuntimeConfigFile::OverlayHotkey());
    return buttons;
}

const char* HotkeyButtonShortName(SDL_GamepadButton button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return "A";
    case SDL_GAMEPAD_BUTTON_EAST: return "B";
    case SDL_GAMEPAD_BUTTON_WEST: return "X";
    case SDL_GAMEPAD_BUTTON_NORTH: return "Y";
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return "LB";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return "RB";
    case SDL_GAMEPAD_BUTTON_BACK: return "Back";
    case SDL_GAMEPAD_BUTTON_GUIDE: return "Guide";
    case SDL_GAMEPAD_BUTTON_START: return "Start";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return "L3";
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return "R3";
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return "Up";
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return "Down";
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return "Left";
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return "Right";
    default: {
        const char* name = SDL_GetGamepadStringForButton(button);
        return name != nullptr ? name : "?";
    }
    }
}

const std::string& OverlayHotkeyLabel() {
    static const std::string label = [] {
        std::string out;
        for (SDL_GamepadButton button : OverlayHotkeyButtons()) {
            if (!out.empty()) {
                out += "+";
            }
            out += HotkeyButtonShortName(button);
        }
        return out;
    }();
    return label;
}

void UpdateBootShaderState() {
    if (g_bootShadersReady.load(std::memory_order_relaxed)) {
        return;
    }
    const auto now = Clock::now();
    if (g_bootShaderWaitStart == Clock::time_point{}) {
        g_bootShaderWaitStart = now;
    }
    const uint32_t queued = aurora_get_queued_pipeline_count();
    if (queued > kBootShaderNoticeThreshold) {
        g_bootShaderNotice.store(true, std::memory_order_release);
    }
    if (queued == 0 || now - g_bootShaderWaitStart > kBootShaderWaitLimit) {
        g_bootShadersReady.store(true, std::memory_order_release);
    }
}

void DrawExitPrompt() {
    constexpr const char* kTitle = "Exit";
    if (!g_exitPromptOpen && !ImGui::IsPopupOpen(kTitle)) return;
    const SettingsMenu::Look look;
    const ImVec2 wide(ImGui::GetFontSize() * 8.0f, 0.0f);
    if (g_exitPromptOpen && !ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
    CenterPrompt();
    if (!ImGui::BeginPopupModal(kTitle, &g_exitPromptOpen, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted("Quit the game?");
    if (ImGui::Button("Exit", wide)) ExitForAuroraWindowClose();
    ImGui::SameLine();
    if (ImGui::Button("Cancel", wide)) g_exitPromptOpen = false;
    if (!g_exitPromptOpen) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void DrawRestartPrompt() {
    constexpr const char* kTitle = "Restart required";
    if (!g_restartPromptOpen && !ImGui::IsPopupOpen(kTitle)) return;
    const SettingsMenu::Look look;
    const ImVec2 wide(ImGui::GetFontSize() * 9.0f, 0.0f);
    if (g_restartPromptOpen && !ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
    CenterPrompt();
    if (!ImGui::BeginPopupModal(kTitle, &g_restartPromptOpen, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted(g_wiiRemotesEnabled ? "Wii Remotes will be used after you restart the game."
                                               : "Wii Remotes will stop being used after you restart the game.");
    if (ImGui::Button("Exit now", wide)) ExitForAuroraWindowClose();
    ImGui::SameLine();
    if (ImGui::Button("Restart later", wide)) g_restartPromptOpen = false;
    if (!g_restartPromptOpen) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// Which version this is, for bug reports; also the second line of the log.
std::pair<std::string, std::string> VersionAndBuild() {
    const std::string_view version = kMkw100Version;
    const size_t plus = std::min(version.find('+'), version.size());
    return {std::string(version.substr(0, plus)), std::string(version.substr(std::min(plus + 1, version.size())))};
}

void DrawSettingsMenu() {
    // MKW100_TEST_SHOW=<group, such as chaos> or odds: the menu open there, for a picture of it (=panel: race_studio.cpp). With -advanced
    // behind the group (chaos-advanced): scrolled down to its Advanced part, open.
    static const std::string_view wanted = [] { const char* v = std::getenv("MKW100_TEST_SHOW"); return std::string_view(v != nullptr ? v : ""); }();
    static constexpr std::string_view kEnd = "-advanced";
    static const bool advanced = wanted.ends_with(kEnd);
    static const std::string_view show = advanced ? wanted.substr(0, wanted.size() - kEnd.size()) : wanted;
    static constexpr std::array<std::pair<std::string_view, SettingsMenu::Group>, 11> kShow{{
        {"race", SettingsMenu::Group::Race}, {"localvs", SettingsMenu::Group::Race}, {"racers", SettingsMenu::Group::Racers}, {"items", SettingsMenu::Group::Items},
        {"odds", SettingsMenu::Group::Items}, {"elimination", SettingsMenu::Group::Elimination}, {"chaos", SettingsMenu::Group::Chaos},
        {"screen", SettingsMenu::Group::Screen},
        {"controls", SettingsMenu::Group::Controls}, {"recording", SettingsMenu::Group::Recording}, {"online", SettingsMenu::Group::Online}}};
    static const auto shown = std::find_if(kShow.begin(), kShow.end(), [](const auto& entry) { return entry.first == show; });
    if (shown != kShow.end()) g_topBarVisible = true;
    if (!g_topBarVisible) return;

    static bool bound = false;
    if (!bound) {
        bound = true;
        LocalVs::BindSettings();
        Chaos::BindSettings();
        RaceStudio::BindSettings();
        NetplayPanel::BindSettings();
        BindSound();
        BindRecording();
        BindSaveStates();
        BindPicture();
        BindControls();
        if (shown != kShow.end()) SettingsMenu::Show(shown->second, advanced ? SettingsMenu::kAdvanced : show == "odds" ? "local_vs.item_odds" : nullptr);
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::GetBackgroundDrawList()->AddRectFilled(viewport->Pos,
        ImVec2(viewport->Pos.x + viewport->Size.x, viewport->Pos.y + viewport->Size.y),
        IM_COL32(0, 0, 0, 110));
    static const std::pair<std::string, std::string> version = VersionAndBuild();
    const SettingsMenu::Wishes wishes = SettingsMenu::Draw(version.first, version.second);
    if (wishes.quit) g_exitPromptOpen = true;
    if (wishes.hide) SetTopBarVisible(false);
}

// Steam's desktop layout maps B to Escape on Valve controllers.
bool ValveControllerConnected() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&count);
    bool found = false;
    for (int i = 0; ids != nullptr && i < count && !found; ++i) {
        found = SDL_GetJoystickVendorForID(ids[i]) == 0x28DE && SDL_GetJoystickProductForID(ids[i]) != 0x11FF;
    }
    SDL_free(ids);
    return found;
}

bool IsToggleKey(const SDL_Event& event, SDL_Scancode code) {
    return event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == code;
}

// Host-side gamepad toggle chord, configurable via [video] overlay_hotkey (default
// LB+RB+Y). POLLED from live gamepad state (not read off a single button event) so a
// chord whose buttons land on different frames is still recognised on the frame the
// last one is held. Any connected gamepad counts, so it works on the controller the
// player actually holds. An empty/none chord disables the gamepad path entirely.
bool GamepadToggleComboHeld() {
    const std::vector<SDL_GamepadButton>& buttons = OverlayHotkeyButtons();
    if (buttons.empty()) {
        return false;
    }
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    bool held = false;
    for (int i = 0; i < count; ++i) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);
        if (pad == nullptr) {
            continue;
        }
        bool allHeld = true;
        for (SDL_GamepadButton button : buttons) {
            if (!SDL_GetGamepadButton(pad, button)) {
                allHeld = false;
                break;
            }
        }
        if (allHeld) {
            held = true;
            break;
        }
    }
    SDL_free(ids);
    return held;
}

bool IsMouseActivity(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        return true;
    default:
        return false;
    }
}

// Runs on the thread that pumps SDL events (the same one that calls Draw), so
// the SDL cursor calls are safe here.
void UpdateCursorAutoHide() {
    const bool shouldHide =
        !g_topBarVisible && Clock::now() - g_lastMouseActivity >= kCursorAutoHideDelay;
    if (shouldHide == g_cursorHidden) {
        return;
    }
    g_cursorHidden = shouldHide;
    // ImGui_ImplSDL3_NewFrame calls SDL_ShowCursor every frame unless this flag is set.
    if (shouldHide) {
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        SDL_HideCursor();
    } else {
        ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
        SDL_ShowCursor();
    }
}

// Alt+Enter toggles the display mode inside aurora without going through the
// F10 combo, so the active mode is compared against the last persisted one
// every frame and written back on change.
void PersistDisplayModeIfChanged() {
    const int active = static_cast<int>(aurora_get_display_mode());
    if (active == g_displayMode) {
        return;
    }
    g_displayMode = active;
    RuntimeConfigFile::SetDisplayMode(std::string(kDisplayModeConfigNames[static_cast<size_t>(active)]));
}

void ApplyInputBlockState() {
    const bool blocked = controller_mapping_wizard::IsActive() || g_rebind.active ||
                         g_exitPromptOpen || g_restartPromptOpen || g_topBarVisible || StartupScreenVisible() ||
                         NetplayPanel::Visible();
    PADBlockInput(blocked);
    InputBindings::SetInputBlocked(blocked);
}
} // namespace

void InitializeRuntimeSettings() noexcept {
    SettingsMenu::LoadFonts();
    LocalVs::Initialize();
    PAD_HLE_SetRumbleEnabled(g_rumbleEnabled);
    InputBindings::Reload();
    controller_mapping_wizard::LoadPersistedMappings();
    ApplyConfiguredMappings();
    AudioBackend::Instance().SetMasterVolume(static_cast<float>(g_audioVolumePercent) / 100.0f);
    AudioBackend::Instance().SetMuted(g_audioMuted);
    MusicAttenuation::SetMusicVolume(static_cast<float>(g_musicVolumePercent) / 100.0f);
    MusicAttenuation::SetSoundEffectsVolume(static_cast<float>(g_soundEffectsVolumePercent) / 100.0f);
    MusicAttenuation::SetUiVolume(static_cast<float>(g_uiVolumePercent) / 100.0f);
    MusicAttenuation::SetVoicesVolume(static_cast<float>(g_voicesVolumePercent) / 100.0f);
    MusicAttenuation::SetEnabled(g_attenuateMusicWhenMediaPlays);
    RuntimeGameGraphicsOptions::SetDisabledPostProcessingPaths(g_disabledPostProcessingPaths);
#if defined(__APPLE__)
    aurora_set_metalfx_spatial(g_metalFxSpatialUpscaling);
#endif
    aurora_set_pane_handover(true);
    aurora_set_frame_interpolation_fps(g_frameRate);
    aurora_set_frame_interpolation_ahead(static_cast<float>(g_picturesAhead) / 100.0f);
    aurora_set_display_mode(static_cast<AuroraDisplayMode>(g_displayMode));
    g_displayMode = static_cast<int>(aurora_get_display_mode());
    aurora_set_disable_copy_filter(g_disableCopyFilter);
    aurora_set_skip_unready_pipelines(g_skipUnreadyPipelines);
    VI_HLE_SetLateTickStart(g_lateTickStart);
    g_strapInputAccepted.store(false, std::memory_order_relaxed);
    g_startupDismissFrame.store(UINT64_MAX, std::memory_order_relaxed);
    g_bootShadersReady.store(false, std::memory_order_relaxed);
    g_bootShaderNotice = false;
    g_bootShaderWaitStart = {};
    PADBlockInput(false);
    InputBindings::SetInputBlocked(false);
}

void HandleEvents(const AuroraEvent* events) noexcept {
    // Gamepad chord toggle (LB+RB+Y), rising edge so holding the combo does not flap the menu.
    // Suppressed while the mapping wizard is capturing presses, so the chord is not eaten as a bind.
    // Runs before the event-batch check: a button press always produces an event, so this is reached
    // on the frame the chord completes even when only controller events are queued.
    static bool s_gamepadComboHeld = false;
    const bool comboHeld = GamepadToggleComboHeld();
    if (comboHeld && !s_gamepadComboHeld && !controller_mapping_wizard::IsActive()) {
        SetTopBarVisible(!g_topBarVisible);
    }
    s_gamepadComboHeld = comboHeld;
    if (!events) {
        return;
    }
    for (const AuroraEvent* ev = events; ev->type != AURORA_NONE; ++ev) {
        if (ev->type == AURORA_CONTROLLER_ADDED || ev->type == AURORA_CONTROLLER_REMOVED) {
            g_configuredControllerIndices.fill(std::numeric_limits<int32_t>::min());
        }
        if (ev->type != AURORA_SDL_EVENT) {
            continue;
        }
        controller_mapping_wizard::HandleSdlEvent(ev->sdl);
        if (!g_rebind.active && !g_topBarVisible && (ev->sdl.type == SDL_EVENT_KEY_UP || (ev->sdl.type == SDL_EVENT_KEY_DOWN && !ev->sdl.key.repeat))) {
            RaceStudio::HandleKey(uint32_t(ev->sdl.key.scancode), ev->sdl.type == SDL_EVENT_KEY_DOWN);
            SaveState::HandleKey(uint32_t(ev->sdl.key.scancode), ev->sdl.type == SDL_EVENT_KEY_DOWN);
        }
        if (g_rebind.active && (IsToggleKey(ev->sdl, SDL_SCANCODE_BACKSPACE) ||
                                IsToggleKey(ev->sdl, SDL_SCANCODE_DELETE))) {
            CompleteRebind(g_rebind.kind == RebindKind::Controller ? PAD_NATIVE_BUTTON_DISABLED
                                                                  : static_cast<uint32_t>(PAD_KEY_INVALID));
        }
        if (!g_rebind.active && IsToggleKey(ev->sdl, SDL_SCANCODE_F10)) {
            SetTopBarVisible(!g_topBarVisible);
            ApplyInputBlockState();
        }
        if (!g_rebind.active && g_muteHotkey != PAD_KEY_INVALID &&
            IsToggleKey(ev->sdl, static_cast<SDL_Scancode>(g_muteHotkey))) {
            g_audioMuted = !g_audioMuted;
            AudioBackend::Instance().SetMuted(g_audioMuted);
            RuntimeConfigFile::SetAudioMuted(g_audioMuted);
        }
        if (!g_rebind.active && IsToggleKey(ev->sdl, SDL_SCANCODE_ESCAPE)) {
            if (g_restartPromptOpen) {
                g_restartPromptOpen = false;
            } else if (g_exitPromptOpen) {
                g_exitPromptOpen = false;
            } else if (g_topBarVisible) {
                if (!SettingsMenu::Back()) SetTopBarVisible(false);
            } else if (!ValveControllerConnected()) {
                g_exitPromptOpen = true;
            }
            ApplyInputBlockState();
        }
        if (IsMouseActivity(ev->sdl)) {
            g_lastMouseActivity = Clock::now();
        }
    }
}

void ReleaseControllers() noexcept {
    // Aurora drives the LED white on first PADRead and never clears it, and the
    // exit paths terminate the process outright, so do it here.
    bool queued = false;
    for (uint32_t port = 0; port < PAD_MAX_CONTROLLERS; ++port) {
        const s32 index = PADGetIndexForPort(port);
        if (index < 0) continue;
        if (SDL_Gamepad* pad = PADGetSDLGamepadForIndex(static_cast<u32>(index))) {
            SDL_SetGamepadLED(pad, 0, 0, 0);
            queued = true;
        }
    }
    constexpr std::array<uint32_t, PAD_MAX_CONTROLLERS> stopAll{
        PAD_MOTOR_STOP_HARD, PAD_MOTOR_STOP_HARD, PAD_MOTOR_STOP_HARD, PAD_MOTOR_STOP_HARD};
    PADControlAllMotors(stopAll.data());
    Wiimote::Shutdown();
    // SDL hands LED and rumble reports to its own HIDAPI sender thread rather
    // than writing them here, so without this the process dies before the
    // controller ever receives them.
    if (queued) SDL_Delay(120);
}

void Draw() noexcept {
    // ImGui is only touched on this thread; the render worker replays a frozen copy.
    ApplyConfiguredMappings();
    PersistDisplayModeIfChanged();
    UpdateCursorAutoHide();
    UpdateBootShaderState();
    if (!StartupScreenVisible()) {
        DrawShaderCompilationStatus();
    }
    DrawFpsOverlay();
    DrawRecordingOverlay();
    LocalVs::DrawHud();
    Knockout::DrawHud();
    RaceDisplay::DrawHud();
    SaveState::DrawHud();
    RaceStudio::DrawPanel();
    NetplayPanel::Draw();
    DrawSettingsMenu();
    DrawRebindPrompt();
    DrawExitPrompt();
    DrawRestartPrompt();
    controller_mapping_wizard::Draw();
    // Keys and buttons work the menu, but not while the next one pressed is to be bound to something.
    SettingsMenu::Navigate((g_topBarVisible || g_exitPromptOpen || g_restartPromptOpen) && !g_rebind.active && !controller_mapping_wizard::IsActive());
    ApplyInputBlockState();
    DrawStartupScreen();
}

bool StartupScreenVisible() noexcept {
    return !g_strapInputAccepted.load(std::memory_order_acquire) ||
           !g_bootShadersReady.load(std::memory_order_acquire) ||
           g_presentedFrame < g_startupDismissFrame.load(std::memory_order_relaxed);
}

bool PreparingShaders() noexcept {
    return g_bootShaderNotice.load(std::memory_order_acquire) && !g_bootShadersReady.load(std::memory_order_acquire);
}

void NotifyStrapInputAccepted() noexcept {
    bool expected = false;
    if (g_strapInputAccepted.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        g_startupDismissFrame.store(g_presentedFrame + kStrapTransitionCoverFrames,
                                    std::memory_order_release);
    }
}

void AdvancePresentedFrame() noexcept { ++g_presentedFrame; }
} // namespace settings_overlay
