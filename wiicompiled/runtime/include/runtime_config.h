#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <toml.hpp>
#include "platform/host_platform.h"
#include "host_file.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#include <shlobj.h>
#endif
#else
#include <cstdlib>
#include <unistd.h>
#endif

struct RuntimeUserConfig {
    std::optional<uint32_t> localVsPlayers;
    std::optional<std::string> localVsGraphicsMemory;    // "auto", "save" or "full" (LocalVs::PlanStart)
    std::optional<bool> localVsUnlocks;
    std::optional<bool> localVsDiversity;
    std::optional<uint32_t> localVsHalfPicturesFrom;     // racers from which every second picture is drawn, 0 never (render_30fps until 1.1.0: no longer read)
    std::optional<bool> localVsAdaptiveFps;
    std::optional<bool> localVsPlainMap;                // the game's own way of drawing the minimap in the biggest races (default false)
    std::optional<bool> localVsSimplePlace;              // plain digits for your place past 12 racers (default false)
    std::optional<bool> localVsBigRaceNames;             // names above the racers also in the biggest races (default false)
    std::optional<bool> localVsSeveralCores;
    std::optional<bool> localVsInstantBoxes;
    std::optional<std::string> localVsRivals;            // who the computer racers are (hle/rivals.h)
    std::optional<std::string> localVsCpuSkins;          // base game: "off", "retro_rewind", "character_expansion"
    std::optional<std::string> localVsCpuMiis;           // base game: "none", "some", "all" (mii_racers.cpp)
    std::optional<std::string> skinsRetroRewind;         // [paths] a Retro Rewind Character (or RetroRewind6) folder
    std::optional<std::string> skinsCharacterExpansion;  // [paths] the same from Character Expansion
    std::optional<bool> localVsMyStuff;                  // replacement files from the My Stuff folder (default true)
    std::optional<std::string> myStuffFolder;            // [paths] my_stuff: the My Stuff folder (default <exe>/MyStuff)
    std::optional<uint32_t> localVsLaps;                 // 0: the game's 3, else 1..9
    std::optional<uint32_t> localVsStartPosition;        // your grid position in race 1: 0 last, 65535 random
    std::map<std::string, int> chaos;                   // [chaos]: the chaos options by name (hle/chaos.h)
    std::optional<bool> localVsCarefulCpus;              // computer racers drive more carefully, offline (default false; cpu_way.cpp)
    std::optional<std::string> localVsCrowd;             // from 1,000 racers on: karts in a crowd "push", "through", "solid" (LocalVs::CrowdRule)
    std::optional<std::string> localVsItemWaits;         // seconds without lightning, blue shells, Bloopers, POW Blocks (hle/item_waits.h)
    std::optional<std::string> localVsItemsOut;          // how many items may be out at once: "original", "some", "field" (LocalVs::ItemsOut)
    std::optional<bool> localVsCrowdThrough;             // before 28.12.2026: false was "solid"
    std::optional<bool> localVsResultsScroll;            // past 12 racers: the results roll up to the winner by themselves (default false)
    std::optional<bool> localVsRacerTotal;               // past 255 racers: the count under your place (default false)
    std::optional<std::string> localVsViewLabel;         // "with", "instead", "off": whose view it is while the camera films another racer (hle/race_display.h)
    std::optional<bool> localVsPlaceSound;               // the sound when your place changes (default true)
    std::optional<uint32_t> localVsCpuDifficulty;        // 0: the rules page, 1..5 Easy..Impossible
    std::optional<uint32_t> localVsVeryHardBoost;        // CPU speed added above Hard (40)
    std::optional<uint32_t> localVsImpossibleBoost;      // (80)
    std::optional<uint32_t> localVsLapKoPerLap;          // 0: Retro Rewind's setting, else 1..25
    std::optional<bool> localVsImpossibleCpus;
    std::optional<std::string> localVsScoring;           // "steps" (default), "classic_spread", "classic_top12", "linear"
    std::optional<bool> localVsMinimap;                  // show the minimap (default true)
    std::optional<bool> localVsMegaCloud;                // base game, offline: a Thunder Cloud makes its holder giant (default false)
    std::optional<std::string> localVsItemDistribution;  // "even", "generous", "tight", "classic_top11"
    std::optional<std::string> localVsItemOddsYou, localVsItemOddsCpu;  // "bullet:3,star:0.5:1:4" (item_slots.cpp)
    std::optional<std::string> localVsItemCycler;        // "off", "debug", "infinite"
    std::optional<uint32_t> localVsTeams;                // Team VS past 12: 2..8 teams
    std::optional<uint32_t> localVsTeamSize;             // 0: by team count, else racers per team
    std::optional<std::string> localVsTeamScoring;       // "average" or "total"
    std::optional<bool> localVsTeamHits;                 // items hit teammates (default true)
    std::optional<bool> localVsSpeedometer;              // HUD speedometer (default true)
    std::optional<std::string> localVsWarnings;          // "all", "nearest" (default), "blue" (shell_warning.cpp)
    std::optional<std::string> localVsTeamColour;        // "random" or a colour name ("red".."cyan")
    std::optional<std::string> localVsTeamColourP2, localVsTeamColourP3, localVsTeamColourP4;  // split screen
    std::optional<bool> localVsTeamCustom;               // team_sizes instead of count/size
    std::optional<std::string> localVsTeamSizes;         // per colour, "10,0,40,..." (0 = unused)
    std::optional<uint32_t> localVsBattleRed;            // battle past 12: red team size, 0 = even
    std::optional<std::string> localVsBattleTeam;        // battle past 12: "random", "red", "blue"
    // [netplay]: the in-game online panel's last choices (netplay_panel.cpp)
    std::optional<std::string> netplayName, netplayJoin;
    std::optional<uint32_t> netplayCharacter, netplayVehicle, netplayPort, netplayCourse, netplayRacers, netplayDelay;
    std::optional<uint32_t> netplaySlowPercent, netplaySlowSeconds;  // the host's slow-player drop (0%: off)
    std::optional<bool> netplayThisPcOnly;
    std::optional<bool> netplayWatching;  // the host's room shows its races to newcomers
    std::optional<uint32_t> netplayGpRaces;  // races per friend room GP, as host (1..32; default 4)
    // Some settings are read during static initialization, before dialogs are available.
    std::string loadError;
    std::optional<bool> widescreen;
    std::optional<bool> forceAspect;
    bool legacyForceAspect = false;
    std::optional<int32_t> windowPosX;
    std::optional<int32_t> windowPosY;
    std::optional<uint32_t> windowWidth;
    std::optional<uint32_t> windowHeight;
    std::optional<float> resolutionMultiplier;
    std::optional<std::string> graphicsApi;
    std::optional<std::string> displayMode;
    std::optional<uint32_t> frameInterpolationFps;
    std::optional<uint32_t> frameInterpolationAhead;
    std::optional<bool> metalFxSpatialUpscaling;
    std::optional<bool> skipUnreadyPipelines;
    std::optional<bool> vsync;
    std::optional<bool> gxWorker;
    std::optional<bool> disableCopyFilter;
    std::optional<bool> lytForcePacketPath;
    std::optional<uint32_t> pipelineCompileWorkers;
    std::optional<uint32_t> prewarmMinFreeMb;
    std::optional<std::string> overlayHotkey;
    std::optional<bool> textureReplacements;
    std::optional<bool> textureDumps;
    std::optional<bool> showFps;
    std::optional<bool> recordRaces;
    std::optional<bool> recordHighQuality;
    std::optional<uint32_t> saveStateMinutes;           // [save_states] autosave_minutes
    std::optional<std::string> saveStateFolder;         // [save_states] folder
    std::optional<bool> lowDetailCpus;
    std::optional<uint32_t> farCpuDistance;
    std::optional<uint32_t> farShadowsDistance;          // hle/far_cpu.cpp: course units, 0 the game's own; from farLooksFrom racers on
    std::optional<uint32_t> farLooksFrom;
    std::optional<bool> nearSoundsOnly;                  // [audio] near_sounds_only
    std::optional<bool> lowDetailCourse;
    std::optional<bool> debugOverlay;
    // Unlocks the Advanced debug options in the settings overlay; hand-edited only.
    std::optional<bool> debugOptions;
    std::optional<bool> lateTickStart;
    std::optional<uint32_t> disabledPostProcessingPaths;
    std::optional<float> audioVolume;
    std::optional<float> audioMusicVolume;
    std::optional<float> audioSoundEffectsVolume;
    std::optional<float> audioUiVolume;
    std::optional<float> audioVoicesVolume;
    std::optional<bool> audioMuted;
    std::optional<bool> audioMixWorker;
    std::optional<bool> attenuateMusicWhenMediaPlays;
    // Real Wii Remotes passed through to the game's own Bluetooth stack. Off hands
    // Nintendo controllers (e.g. the Wii U Pro Controller) to SDL as plain gamepads.
    std::optional<bool> wiiRemotes;
    // Look for remotes in pairing mode (1+2 / SYNC) while none is connected.
    std::optional<bool> wiiAutoPair;
    // The console's Wii Remote settings (SYSCONF BT.BAR, BT.SENS, BT.SPKV, BT.MOT).
    std::optional<bool> wiiSensorBarAbove;
    std::optional<int32_t> wiiIrSensitivity;
    std::optional<int32_t> wiiSpeakerVolume;
    std::optional<bool> wiiRumble;
    // Outside a Steam launch, ask a running Steam client for a game controller layout while
    // the window has focus instead of its desktop one (buttons bound to mouse and keyboard).
    std::optional<bool> steamInputOverride;
    std::optional<uint32_t> steamInputAppId;
    std::optional<bool> networkEnabled;
    std::optional<bool> discordPresenceEnabled;
    // The application ID of the WiiCompiled Discord application. This is only
    // used by the base product; Retro Rewind supplies its own ID through the
    // standard Dolphin /dev/dolphin interface.
    std::optional<std::string> discordClientId;
    std::optional<std::string> nandRoot;
    std::optional<std::string> dvdRoot;
    // The one canonical Retro Rewind installation, owned and updated by the frontend. Setup records
    // it here instead of copying the pack, so an asset-only update is visible on the next launch.
    std::optional<std::string> retroRewindRoot;
    std::vector<std::string> overlayRoots;
    // Controller mappings use Wii/GameCube button names as keys and up to two
    // comma-separated SDL-style physical button names ("south", or
    // "dpad_up,left_shoulder") as values; pressing either bound button counts.
    std::array<std::optional<std::string>, 12> controllerButtons;
    // [controller.gamecube1..4] and [controller.wii1..4]: one F10 row's own bindings, in the same form. The
    // GameCube rows fall back to the shared keys above; the Wii Remote rows hold Classic Controller keys.
    std::array<std::map<std::string, std::string>, 8> controllerRowButtons;
    // Per-port overrides of controllerButtons ("a_1" .. "right_4", the suffix is port + 1).
    // A port falls back to the shared controllerButtons entry while its override is unset, so
    // configs written before per-port bindings keep applying to every port unchanged.
    std::array<std::array<std::optional<std::string>, 12>, 4> controllerPortButtons;
    std::optional<bool> rumbleEnabled;
    // Shake a motion controller to press the D-pad, like shaking a Wii Remote.
    std::optional<bool> motionTrick;
    std::optional<int32_t> motionTrickSensitivity;
    std::optional<int32_t> muteHotkey;
    std::map<std::string, std::string> controllerExpressions;
};

namespace RuntimeConfigFile {

// Narrow path strings are UTF-8 everywhere in the runtime; string() and the
// char path constructor would use the ANSI codepage on Windows, which drops
// characters the codepage cannot represent.
inline std::string PathToUtf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

inline std::filesystem::path PathFromUtf8(std::string_view text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

inline constexpr const char* kConfigFileName = "Config.toml";
inline constexpr const char* kApplicationDirectoryName = "WiiCompiled";

// Optional packager-supplied seed for the first-run Config.toml. When this file sits next to the
// executable (inside the appx for packaged builds), its contents are copied verbatim into the user
// configuration on first launch instead of the built-in template below, so an installation can ship
// sensible defaults (paths, resolution, button bindings). It is only consulted when the user config
// does not exist yet; once created the user config is authoritative and is never overwritten.
inline constexpr const char* kBundledDefaultConfigFileName = "Config.default.toml";

// Portable layout. A directory holding kPortableMarkerFileName is a portable root; every piece of
// runtime user state (Config.toml, NAND, Cache, Logs) lives in <root>/UserData instead of
// %LOCALAPPDATA%. The marker is searched for from the executable's directory upwards, which is what
// makes an installation survive being moved or carried on removable media.
inline constexpr const char* kPortableMarkerFileName = "portable.txt";
inline constexpr const char* kPortableUserDataDirectoryName = "UserData";

// The installed layout puts products two levels below the root (<root>/Install/Base/game.exe). The
// bound is deliberately small so an unrelated marker far up a drive can never capture an ordinary
// installation.
inline constexpr int kPortableSearchDepth = 4;

inline std::string Trim(std::string_view text) {
    size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

inline bool IsSupportedResolutionMultiplier(float value) {
    static constexpr std::array values{0.0f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f};
    return std::find(values.begin(), values.end(), value) != values.end();
}

// Must stay in step with the backend table in main.cpp, which is what actually
// maps these to AuroraBackend.
inline bool IsSupportedGraphicsApi(std::string_view value) {
#if defined(__APPLE__)
    static constexpr std::array<std::string_view, 2> values{"auto", "metal"};
// only vulkan for linux
#elif defined(__linux__)
    static constexpr std::array<std::string_view, 2> values{"auto", "vulkan"};
#elif defined(_WIN32)
    static constexpr std::array<std::string_view, 3> values{"auto", "d3d12", "vulkan"};
#endif
    return std::find(values.begin(), values.end(), value) != values.end();
}

inline bool IsSupportedDisplayMode(std::string_view value) {
    static constexpr std::array<std::string_view, 3> values{
        "windowed", "borderless", "exclusive",
    };
    return std::find(values.begin(), values.end(), value) != values.end();
}

// 0 keeps the native rate and 1 follows the display.
inline bool IsSupportedFrameInterpolationFps(uint32_t value) {
    return value <= 1 || (value > 60 && value <= 1000);
}

// How far ahead of the game the pictures between its steps are, in hundredths of a step.
inline bool IsSupportedFrameInterpolationAhead(uint32_t value) {
    return value <= 100;
}

inline std::optional<std::filesystem::path> ExecutableDirectory() {
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return std::nullopt;
        }
        if (length < buffer.size() - 1) {
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
#elif defined(__APPLE__)
    return RuntimePlatform::ExecutableDirectory();
#else
    // /proc/self/exe is a Linux-specific magic symlink to the running executable; readlink()
    // does not NUL-terminate and silently truncates if the buffer is too small, so this grows
    // the buffer until the result no longer fills it completely, the same doubling strategy as
    // the Windows branch above uses for GetModuleFileNameW.
    std::string buffer(256, '\0');
    for (;;) {
        const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (length < 0) {
            return std::nullopt;
        }
        if (static_cast<size_t>(length) < buffer.size()) {
            buffer.resize(static_cast<size_t>(length));
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
#endif
}

// The portable root this executable lives under, or nullopt for a normal installation. The answer
// cannot change while the process runs, so it is resolved exactly once: every user-state path
// derives from it and they must not disagree with each other.
inline const std::optional<std::filesystem::path>& PortableRootDirectory() {
    static const std::optional<std::filesystem::path> root = []() -> std::optional<std::filesystem::path> {
        const auto executableDirectory = ExecutableDirectory();
        if (!executableDirectory) {
            return std::nullopt;
        }
        std::filesystem::path current = *executableDirectory;
        for (int level = 0; level <= kPortableSearchDepth; ++level) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(current / kPortableMarkerFileName, ec)) {
                return current;
            }
            const auto parent = current.parent_path();
            if (parent.empty() || parent == current) {
                break;
            }
            current = parent;
        }
        return std::nullopt;
    }();
    return root;
}

inline std::filesystem::path ApplicationDataDirectory() {
    if (const auto& portableRoot = PortableRootDirectory()) {
        return *portableRoot / kPortableUserDataDirectoryName;
    }
#if defined(_WIN32) && WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
    PWSTR rawPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &rawPath)) && rawPath) {
        const std::filesystem::path directory = std::filesystem::path(rawPath) / kApplicationDirectoryName;
        CoTaskMemFree(rawPath);
        return directory;
    }
#elif defined(_WIN32)
    // Packaged (Store/UWP/Xbox) apps: delegate to the platform layer, which
    // resolves the per-package LocalAppData location via the redirected
    // LOCALAPPDATA environment variable (the OS rewrites the AppData env
    // vars for packaged processes).
    return RuntimePlatform::ApplicationDataDirectory(kApplicationDirectoryName);
#elif defined(__APPLE__)
    return RuntimePlatform::ApplicationDataDirectory(kApplicationDirectoryName);
#else
    // XDG Base Directory spec equivalent of FOLDERID_LocalAppData: $XDG_DATA_HOME if set and
    // non-empty, otherwise its default of $HOME/.local/share.
    if (const char* xdgDataHome = std::getenv("XDG_DATA_HOME"); xdgDataHome && *xdgDataHome) {
        return std::filesystem::path(xdgDataHome) / kApplicationDirectoryName;
    }
    if (const char* home = std::getenv("HOME"); home && *home) {
        return std::filesystem::path(home) / ".local" / "share" / kApplicationDirectoryName;
    }
#endif
    return std::filesystem::current_path() / kApplicationDirectoryName;
}

inline std::filesystem::path ResolveConfigPath() {
    return ApplicationDataDirectory() / kConfigFileName;
}

inline std::mutex& ConfigWriteMutex() {
    static std::mutex mutex;
    return mutex;
}

inline void EnsureConfigFile() {
    std::lock_guard<std::mutex> lock(ConfigWriteMutex());
    const std::filesystem::path path = ResolveConfigPath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec || std::filesystem::exists(path, ec)) {
        return;
    }

    std::ostringstream output;

    // Prefer a packager-supplied default shipped next to the executable (inside the appx for
    // packaged builds). Fall back to the built-in template when it is absent, empty, or unreadable.
    bool seededFromBundled = false;
    if (const auto executableDirectory = ExecutableDirectory()) {
        std::ifstream bundled(*executableDirectory / kBundledDefaultConfigFileName, std::ios::binary);
        if (bundled) {
            const std::string seeded((std::istreambuf_iterator<char>(bundled)),
                                     std::istreambuf_iterator<char>());
            if (!seeded.empty()) {
                output << seeded;
                seededFromBundled = true;
            }
        }
    }
    if (!seededFromBundled) {
    output << "# WiiCompiled user configuration\n"
              "# Set paths.dvd_root to an extracted Mario Kart Wii DATA directory.\n\n"
              "[video]\n"
              "widescreen = true\n"
              "force_aspect = false\n"
              "resolution_multiplier = 1.0\n"
              "frame_interpolation_fps = 0\n"
              "frame_interpolation_ahead = 0\n"
              "display_mode = \"windowed\"\n"
              "graphics_api = \"auto\"\n"
              "skip_unready_pipelines = true\n"
              "vsync = false\n"
              "# Runs GX command processing on its own thread. Read once, at startup.\n"
              "gx_worker = true\n"
              "disable_copy_filter = true\n"
              "show_fps = true\n"
              "# Gamepad chord that opens the settings overlay: native button names\n"
              "# (left_shoulder, north, dpad_up, start, ...) joined by '+' - aliases\n"
              "# like \"LB+RB+Y\" also work. \"none\" disables the chord (F10 and the\n"
              "# mouse still open it). Read once, at startup.\n"
              "# overlay_hotkey = \"LB+RB+Y\"\n"
              "# Dolphin-style custom textures. When enabled, the renderer indexes\n"
              "# texture_replacements/ next to this file at startup and substitutes\n"
              "# any tex1_<W>x<H>_<hash>[_<tlut hash>]_<format>.dds or .png it finds\n"
              "# there for the matching game texture. texture_dumps writes every\n"
              "# unmatched texture to Cache/texture_dumps under the name a\n"
              "# replacement would need. Both are read once, at startup.\n"
              "texture_replacements = false\n"
              "texture_dumps = false\n\n"
              "[audio]\n"
              "volume = 1.0\n"
              "music_volume = 1.0\n"
              "sound_effects_volume = 1.0\n"
              "ui_volume = 1.0\n"
              "voices_volume = 1.0\n"
              "muted = false\n"
              "attenuate_music_when_media_plays = false\n"
              "# Runs the AX/DSP voice mix on its own thread, joined before the\n"
              "# guest can observe it. Set to false to mix inline on the guest\n"
              "# thread exactly as the runtime did before.\n"
              "mix_worker = true\n\n"
              "[network]\n"
              "enabled = true\n\n"
              "[controller]\n"
              "steam_input_override = true\n"
              "# steam_input_app_id = 480\n\n"
              "[discord]\n"
              "# Rich Presence talks only to a locally-running Discord client.\n"
              "# Retro Rewind supplies its official app ID automatically. Set this\n"
              "# to WiiCompiled's Discord application ID for basic base-game presence.\n"
              "enabled = true\n"
              "# client_id = \"123456789012345678\"\n\n"
              "[paths]\n"
              "# dvd_root = \"D:\\\\MarioKartWii\\\\DATA\"\n"
              "# nand_root = \"D:\\\\WiiNand\"\n"
              "# retro_rewind_root = \"D:\\\\RetroRewind\\\\RetroRewind6\"\n"
              "# overlay_roots = [\"D:\\\\RetroRewind\"]\n";
    }
    RuntimeHostFile::WriteAtomically(path, output.str(), false);
}

template <typename T>
inline std::optional<T> FindConfigValue(
    const toml::value& document, std::string_view section, std::string_view key) {
    try {
        return toml::find<T>(document, std::string(section), std::string(key));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

inline std::optional<uint32_t> FindConfigUint(
    const toml::value& document, std::string_view section, std::string_view key) {
    const auto value = FindConfigValue<int64_t>(document, section, key);
    if (!value || *value < 0 || static_cast<uint64_t>(*value) > UINT32_MAX) {
        return std::nullopt;
    }
    return static_cast<uint32_t>(*value);
}

inline std::optional<int32_t> FindConfigInt(
    const toml::value& document, std::string_view section, std::string_view key) {
    const auto value = FindConfigValue<int64_t>(document, section, key);
    if (!value || *value < INT32_MIN || *value > INT32_MAX) {
        return std::nullopt;
    }
    return static_cast<int32_t>(*value);
}

inline std::optional<float> FindConfigFloat(
    const toml::value& document, std::string_view section, std::string_view key) {
    std::optional<double> value = FindConfigValue<double>(document, section, key);
    if (!value) {
        if (const auto integer = FindConfigValue<int64_t>(document, section, key)) {
            value = static_cast<double>(*integer);
        }
    }
    if (!value || !std::isfinite(*value) ||
        *value < -static_cast<double>(std::numeric_limits<float>::max()) ||
        *value > static_cast<double>(std::numeric_limits<float>::max())) {
        return std::nullopt;
    }
    return static_cast<float>(*value);
}

inline void AppendOverlayRoots(RuntimeUserConfig& config, const std::string& roots) {
    size_t begin = 0;
    while (begin < roots.size()) {
        const size_t end = roots.find(';', begin);
        std::string root = Trim(std::string_view(roots).substr(begin, end - begin));
        if (!root.empty()) {
            config.overlayRoots.push_back(std::move(root));
        }
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    }
}

// F10's controller row as its [controller.<table>]: gamecube1..gamecube4, then wii1..wii4.
inline std::string ControllerRowTable(size_t row) {
    return row < 4 ? "gamecube" + std::to_string(row + 1) : "wii" + std::to_string(row - 3);
}

// Reads every supported setting out of a parsed Config.toml document.
inline RuntimeUserConfig ParseConfigDocument(const toml::value& document) {
    RuntimeUserConfig config;

    static constexpr std::array<std::string_view, 12> buttonKeys = {
        "a", "b", "x", "y", "start", "z", "l", "r", "up", "down", "left", "right",
    };
    for (size_t index = 0; index < buttonKeys.size(); ++index) {
        config.controllerButtons[index] =
            FindConfigValue<std::string>(document, "controller", buttonKeys[index]);
    }

    config.rumbleEnabled = FindConfigValue<bool>(document, "controller", "rumble");
    config.motionTrick = FindConfigValue<bool>(document, "controller", "motion_trick");
    if (const auto value = FindConfigInt(document, "controller", "motion_trick_sensitivity"); value && *value >= 1 && *value <= 5) {
        config.motionTrickSensitivity = *value;
    }
    if (auto value = FindConfigInt(document, "audio", "mute_key")) {
        config.muteHotkey = *value;
    }

    if (const auto* section = document.contains("controller") ? &document.at("controller") : nullptr;
        section != nullptr && section->is_table()) {
        for (const auto& [key, value] : section->as_table()) {
            if (key.rfind("expr_", 0) == 0 && value.is_string()) {
                config.controllerExpressions[key] = value.as_string();
                continue;
            }
            // mkw100: [controller.gamecube1..4] / [controller.wii1..4], one F10 row's own bindings.
            // Checked before the per-port keys below, whose filter skips every other key.
            if (value.is_table()) {
                for (size_t row = 0; row < config.controllerRowButtons.size(); ++row) {
                    if (key != ControllerRowTable(row)) {
                        continue;
                    }
                    for (const auto& [button, binding] : value.as_table()) {
                        if (binding.is_string()) {
                            config.controllerRowButtons[row][button] = binding.as_string();
                        }
                    }
                }
                continue;
            }
            // "<button>_<port + 1>" overrides of the shared [controller] bindings. No button
            // name contains an underscore, so the last underscore always splits off the port.
            const auto split = key.find_last_of('_');
            if (split == std::string::npos || split == 0 || split + 2 != key.size() ||
                key[split + 1] < '1' || key[split + 1] > '4' || !value.is_string()) {
                continue;
            }
            const std::string button(key.substr(0, split));
            for (size_t index = 0; index < buttonKeys.size(); ++index) {
                if (button == buttonKeys[index]) {
                    config.controllerPortButtons[key[split + 1] - '1'][index] = value.as_string();
                    break;
                }
            }
        }
    }

    config.localVsPlayers = FindConfigUint(document, "local_vs", "players");
    config.localVsGraphicsMemory = FindConfigValue<std::string>(document, "local_vs", "graphics_memory");
    config.localVsUnlocks = FindConfigValue<bool>(document, "local_vs", "unlock_all");
    config.localVsDiversity = FindConfigValue<bool>(document, "local_vs", "diverse_roster");
    config.localVsHalfPicturesFrom = FindConfigUint(document, "local_vs", "half_pictures_from");
    config.localVsAdaptiveFps = FindConfigValue<bool>(document, "local_vs", "adaptive_30fps");
    config.localVsPlainMap = FindConfigValue<bool>(document, "local_vs", "plain_map");
    config.localVsSimplePlace = FindConfigValue<bool>(document, "local_vs", "simple_place");
    config.localVsBigRaceNames = FindConfigValue<bool>(document, "local_vs", "big_race_names");
    config.localVsSeveralCores = FindConfigValue<bool>(document, "local_vs", "several_cores");
    config.localVsInstantBoxes = FindConfigValue<bool>(document, "local_vs", "instant_boxes");
    config.localVsRivals = FindConfigValue<std::string>(document, "local_vs", "rivals");
    config.localVsCpuSkins = FindConfigValue<std::string>(document, "local_vs", "cpu_skins");
    config.localVsCpuMiis = FindConfigValue<std::string>(document, "local_vs", "cpu_miis");
    config.skinsRetroRewind = FindConfigValue<std::string>(document, "paths", "skins_retro_rewind");
    config.skinsCharacterExpansion = FindConfigValue<std::string>(document, "paths", "skins_character_expansion");
    config.localVsMyStuff = FindConfigValue<bool>(document, "local_vs", "my_stuff");
    config.myStuffFolder = FindConfigValue<std::string>(document, "paths", "my_stuff");
    config.localVsLaps = FindConfigUint(document, "local_vs", "laps");
    config.localVsStartPosition = FindConfigUint(document, "local_vs", "start_position");
    config.localVsCarefulCpus = FindConfigValue<bool>(document, "local_vs", "careful_cpus");
    config.localVsCrowd = FindConfigValue<std::string>(document, "local_vs", "crowd");
    config.localVsItemWaits = FindConfigValue<std::string>(document, "local_vs", "item_waits");
    config.localVsItemsOut = FindConfigValue<std::string>(document, "local_vs", "items_out");
    config.localVsCrowdThrough = FindConfigValue<bool>(document, "local_vs", "crowd_through");
    if (document.contains("chaos") && document.at("chaos").is_table()) {
        for (const auto& [name, value] : document.at("chaos").as_table()) {
            if (const auto number = FindConfigInt(document, "chaos", name)) config.chaos[name] = *number;
        }
    }
    config.localVsResultsScroll = FindConfigValue<bool>(document, "local_vs", "results_scroll");
    config.localVsRacerTotal = FindConfigValue<bool>(document, "local_vs", "racer_total");
    config.localVsPlaceSound = FindConfigValue<bool>(document, "local_vs", "place_sound");
    config.localVsViewLabel = FindConfigValue<std::string>(document, "local_vs", "view_label");
    config.localVsCpuDifficulty = FindConfigUint(document, "local_vs", "cpu_difficulty");
    config.localVsVeryHardBoost = FindConfigUint(document, "local_vs", "very_hard_boost");
    config.localVsImpossibleBoost = FindConfigUint(document, "local_vs", "impossible_boost");
    config.localVsLapKoPerLap = FindConfigUint(document, "local_vs", "lap_ko_per_lap");
    config.localVsImpossibleCpus = FindConfigValue<bool>(document, "local_vs", "impossible_cpus");
    config.localVsMinimap = FindConfigValue<bool>(document, "local_vs", "minimap");
    config.localVsMegaCloud = FindConfigValue<bool>(document, "local_vs", "mega_cloud");
    config.localVsScoring = FindConfigValue<std::string>(document, "local_vs", "scoring");
    config.localVsItemDistribution = FindConfigValue<std::string>(document, "local_vs", "item_distribution");
    config.localVsItemOddsYou = FindConfigValue<std::string>(document, "local_vs", "item_odds_you");
    config.localVsItemOddsCpu = FindConfigValue<std::string>(document, "local_vs", "item_odds_cpu");
    config.localVsItemCycler = FindConfigValue<std::string>(document, "local_vs", "item_cycler");
    config.localVsTeams = FindConfigUint(document, "local_vs", "teams");
    config.localVsTeamSize = FindConfigUint(document, "local_vs", "team_size");
    config.localVsTeamScoring = FindConfigValue<std::string>(document, "local_vs", "team_scoring");
    config.localVsTeamHits = FindConfigValue<bool>(document, "local_vs", "team_hits");
    config.localVsSpeedometer = FindConfigValue<bool>(document, "local_vs", "speedometer");
    config.localVsWarnings = FindConfigValue<std::string>(document, "local_vs", "warnings");
    config.localVsTeamColour = FindConfigValue<std::string>(document, "local_vs", "team_colour");
    config.localVsTeamColourP2 = FindConfigValue<std::string>(document, "local_vs", "team_colour_p2");
    config.localVsTeamColourP3 = FindConfigValue<std::string>(document, "local_vs", "team_colour_p3");
    config.localVsTeamColourP4 = FindConfigValue<std::string>(document, "local_vs", "team_colour_p4");
    config.localVsTeamCustom = FindConfigValue<bool>(document, "local_vs", "team_custom");
    config.localVsTeamSizes = FindConfigValue<std::string>(document, "local_vs", "team_sizes");
    config.localVsBattleRed = FindConfigUint(document, "local_vs", "battle_red");
    config.localVsBattleTeam = FindConfigValue<std::string>(document, "local_vs", "battle_team");
    config.netplayName = FindConfigValue<std::string>(document, "netplay", "name");
    config.netplayJoin = FindConfigValue<std::string>(document, "netplay", "join");
    config.netplayCharacter = FindConfigUint(document, "netplay", "character");
    config.netplayVehicle = FindConfigUint(document, "netplay", "vehicle");
    config.netplayPort = FindConfigUint(document, "netplay", "port");
    config.netplayCourse = FindConfigUint(document, "netplay", "course");
    config.netplayRacers = FindConfigUint(document, "netplay", "racers");
    config.netplayDelay = FindConfigUint(document, "netplay", "delay");
    config.netplaySlowPercent = FindConfigUint(document, "netplay", "slow_kick_percent");
    config.netplaySlowSeconds = FindConfigUint(document, "netplay", "slow_kick_seconds");
    config.netplayThisPcOnly = FindConfigValue<bool>(document, "netplay", "this_pc_only");
    config.netplayWatching = FindConfigValue<bool>(document, "netplay", "watching");
    config.netplayGpRaces = FindConfigUint(document, "netplay", "gp_races");
    config.widescreen = FindConfigValue<bool>(document, "video", "widescreen");
    config.forceAspect = FindConfigValue<bool>(document, "video", "force_aspect");
    if (!config.forceAspect) {
        // Legacy key; it always forced a 16:9 game.
        config.forceAspect = FindConfigValue<bool>(document, "video", "force_16_9");
        config.legacyForceAspect = config.forceAspect.has_value();
        if (config.forceAspect.value_or(false)) {
            config.widescreen = true;
        }
    }
    config.windowPosX = FindConfigInt(document, "video", "window_x");
    config.windowPosY = FindConfigInt(document, "video", "window_y");
    if (auto value = FindConfigUint(document, "video", "window_width"); value && *value != 0) {
        config.windowWidth = *value;
    }
    if (auto value = FindConfigUint(document, "video", "window_height"); value && *value != 0) {
        config.windowHeight = *value;
    }
    if (auto value = FindConfigFloat(document, "video", "resolution_multiplier");
        value && IsSupportedResolutionMultiplier(*value)) {
        config.resolutionMultiplier = *value;
    }
    if (auto value = FindConfigValue<std::string>(document, "video", "graphics_api")) {
        if (IsSupportedGraphicsApi(*value)) {
            config.graphicsApi = *value;
        } else {
            std::cerr << "[runtime] Unknown video.graphics_api=\"" << *value
                      << "\", using the automatic backend" << std::endl;
        }
    }
    if (auto value = FindConfigValue<std::string>(document, "video", "display_mode");
        value && IsSupportedDisplayMode(*value)) {
        config.displayMode = *value;
    }
    if (auto value = FindConfigUint(document, "video", "frame_interpolation_fps");
        value && IsSupportedFrameInterpolationFps(*value)) {
        config.frameInterpolationFps = *value;
    }
    if (auto value = FindConfigUint(document, "video", "frame_interpolation_ahead");
        value && IsSupportedFrameInterpolationAhead(*value)) {
        config.frameInterpolationAhead = *value;
    }
    config.metalFxSpatialUpscaling =
        FindConfigValue<bool>(document, "video", "metalfx_spatial_upscaling");
    config.skipUnreadyPipelines = FindConfigValue<bool>(document, "video", "skip_unready_pipelines");
    config.vsync = FindConfigValue<bool>(document, "video", "vsync");
    config.gxWorker = FindConfigValue<bool>(document, "video", "gx_worker");
    config.disableCopyFilter = FindConfigValue<bool>(document, "video", "disable_copy_filter");
    config.lytForcePacketPath = FindConfigValue<bool>(document, "video", "lyt_force_packet_path");
    config.pipelineCompileWorkers = FindConfigUint(document, "video", "pipeline_compile_workers");
    config.prewarmMinFreeMb = FindConfigUint(document, "video", "prewarm_min_free_mb");
    config.overlayHotkey = FindConfigValue<std::string>(document, "video", "overlay_hotkey");
    config.showFps = FindConfigValue<bool>(document, "video", "show_fps");
    config.recordRaces = FindConfigValue<bool>(document, "video", "record_races");
    config.recordHighQuality = FindConfigValue<bool>(document, "video", "record_high_quality");
    config.saveStateMinutes = FindConfigUint(document, "save_states", "autosave_minutes");
    config.saveStateFolder = FindConfigValue<std::string>(document, "save_states", "folder");
    config.lowDetailCpus = FindConfigValue<bool>(document, "video", "low_detail_cpus");
    config.farCpuDistance = FindConfigUint(document, "video", "far_cpu_distance");
    config.farShadowsDistance = FindConfigUint(document, "video", "far_shadows_distance");
    config.farLooksFrom = FindConfigUint(document, "video", "far_looks_from");
    config.nearSoundsOnly = FindConfigValue<bool>(document, "audio", "near_sounds_only");
    config.lowDetailCourse = FindConfigValue<bool>(document, "video", "low_detail_course");
    config.debugOverlay = FindConfigValue<bool>(document, "video", "debug_overlay");
    config.debugOptions = FindConfigValue<bool>(document, "video", "debug_options");
    config.lateTickStart = FindConfigValue<bool>(document, "video", "late_tick_start");
    config.textureReplacements = FindConfigValue<bool>(document, "video", "texture_replacements");
    config.textureDumps = FindConfigValue<bool>(document, "video", "texture_dumps");
    if (auto value = FindConfigUint(document, "video", "disabled_post_processing_paths");
        value && (*value & ~0x10u) == 0) {
        config.disabledPostProcessingPaths = *value & 0x10u;
    }

    auto readVolume = [&](std::string_view key) -> std::optional<float> {
        auto value = FindConfigFloat(document, "audio", key);
        return value && *value >= 0.0f && *value <= 1.0f ? value : std::nullopt;
    };
    config.audioVolume = readVolume("volume");
    config.audioMusicVolume = readVolume("music_volume");
    config.audioSoundEffectsVolume = readVolume("sound_effects_volume");
    config.audioUiVolume = readVolume("ui_volume");
    config.audioVoicesVolume = readVolume("voices_volume");
    config.audioMuted = FindConfigValue<bool>(document, "audio", "muted");
    config.audioMixWorker = FindConfigValue<bool>(document, "audio", "mix_worker");
    config.attenuateMusicWhenMediaPlays =
        FindConfigValue<bool>(document, "audio", "attenuate_music_when_media_plays");
    config.wiiRemotes = FindConfigValue<bool>(document, "controller", "wii_remotes");
    config.wiiAutoPair = FindConfigValue<bool>(document, "controller", "wii_auto_pair");
    if (const auto bar = FindConfigValue<std::string>(document, "controller", "wii_sensor_bar")) {
        if (*bar == "above" || *bar == "below") config.wiiSensorBarAbove = *bar == "above";
    }
    if (const auto value = FindConfigInt(document, "controller", "wii_ir_sensitivity"); value && *value >= 1 && *value <= 5) {
        config.wiiIrSensitivity = *value;
    }
    if (const auto value = FindConfigInt(document, "controller", "wii_speaker_volume"); value && *value >= 0 && *value <= 127) {
        config.wiiSpeakerVolume = *value;
    }
    config.wiiRumble = FindConfigValue<bool>(document, "controller", "wii_rumble");
    config.steamInputOverride = FindConfigValue<bool>(document, "controller", "steam_input_override");
    if (const auto value = FindConfigUint(document, "controller", "steam_input_app_id"); value && *value != 0) {
        config.steamInputAppId = *value;
    }
    config.networkEnabled = FindConfigValue<bool>(document, "network", "enabled");
    config.discordPresenceEnabled = FindConfigValue<bool>(document, "discord", "enabled");
    config.discordClientId = FindConfigValue<std::string>(document, "discord", "client_id");

    config.nandRoot = FindConfigValue<std::string>(document, "paths", "nand_root");
    config.dvdRoot = FindConfigValue<std::string>(document, "paths", "dvd_root");
    config.retroRewindRoot = FindConfigValue<std::string>(document, "paths", "retro_rewind_root");
    if (auto roots = FindConfigValue<std::vector<std::string>>(document, "paths", "overlay_roots")) {
        for (auto& root : *roots) {
            root = Trim(root);
            if (!root.empty()) {
                config.overlayRoots.push_back(std::move(root));
            }
        }
    } else if (auto roots = FindConfigValue<std::string>(document, "paths", "overlay_roots")) {
        AppendOverlayRoots(config, *roots);
    }

    return config;
}

// A parse failure discards the whole document (every value silently falls back to
// a built-in default), which otherwise surfaces far later as an unrelated error
// such as "No DVD root is configured". Keep the parser's own message - toml++
// names the exact file, line and column - so startup can report the real cause.
inline std::string& ConfigParseError() {
    static std::string error;
    return error;
}

inline bool ConfigParseFailed() {
    return !ConfigParseError().empty();
}

inline RuntimeUserConfig ParseConfig(std::istream& input, std::string sourceName = "Config.toml") {
    auto invalid = [&](std::string reason, std::optional<toml::source_location> location = {}) {
        RuntimeUserConfig config;
        std::ostringstream details;
        details << "Edit " << sourceName;
        if (location) {
            details << " at line " << location->first_line_number() << ", column " << location->first_column_number();
        }
        details << ".\n\n" << reason
                << "\n\nFor Windows paths, use forward slashes (\"D:/Games/DATA\") or double each "
                   "backslash (\"D:\\\\Games\\\\DATA\").";
        config.loadError = details.str();
        return config;
    };
    try {
        const auto document = toml::parse(input, sourceName);
        if (document.contains("paths")) {
            const auto& paths = document.at("paths");
            if (!paths.is_table()) {
                return invalid("Expected a [paths] table.", paths.location());
            }
            for (const auto* key : {"dvd_root", "nand_root", "retro_rewind_root"}) {
                if (!paths.contains(key)) continue;
                const auto& value = paths.at(key);
                if (!value.is_string()) {
                    return invalid(std::string(key) + " must be a quoted path.", value.location());
                }
#if defined(_WIN32)
                const auto& path = value.as_string();
                if (std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 0x20; })) {
                    return invalid(std::string(key) + " contains a control character.", value.location());
                }
#endif
            }
        }
        return ParseConfigDocument(document);
    } catch (const toml::syntax_error& error) {
        if (!error.errors().empty()) {
            const auto& first = error.errors().front();
            if (first.locations().empty()) return invalid(first.title());
            return invalid(first.title(), first.locations().front().first);
        }
        return invalid("Invalid TOML syntax.");
    } catch (const std::exception& exception) {
        ConfigParseError() = exception.what() != nullptr ? exception.what() : "invalid TOML";
        std::cerr << "[runtime-config] Invalid TOML; using built-in defaults: "
                  << exception.what() << std::endl;
        return invalid(exception.what());
    }
}

inline void CarryOverConfigFile();  // below, with the functions that write the file

inline RuntimeUserConfig LoadConfigFile() {
    EnsureConfigFile();
    CarryOverConfigFile();
    std::ifstream file(ResolveConfigPath(), std::ios::binary);
    return file ? ParseConfig(file, PathToUtf8(ResolveConfigPath())) : RuntimeUserConfig{};
}

inline const RuntimeUserConfig& Get() {
    static RuntimeUserConfig config = LoadConfigFile();
    return config;
}

inline RuntimeUserConfig& Mutable() {
    return const_cast<RuntimeUserConfig&>(Get());
}

inline constexpr std::array<std::string_view, 12> kControllerButtonKeys = {
    "a", "b", "x", "y", "start", "z", "l", "r", "up", "down", "left", "right",
};

inline const std::optional<std::string>& ControllerButton(size_t index) {
    static const std::optional<std::string> empty;
    return index < Get().controllerButtons.size() ? Get().controllerButtons[index] : empty;
}

// Sets section.key (section may be a dotted table path) to a TOML literal, keeping the rest of the
// document's keys, order and comments. Returns nullopt when the document or value does not parse.
inline std::optional<std::string> UpdateSettingText(const std::string& text, std::string_view section,
                                                    std::string_view key, std::string_view value) {
    try {
        auto root = toml::parse_str<toml::ordered_type_config>(text);
        auto literal = toml::parse_str<toml::ordered_type_config>("v = " + std::string(value));
        auto* table = &root;
        std::istringstream path{std::string(section)};
        for (std::string part; std::getline(path, part, '.');) {
            auto& parent = table->as_table();
            if (!parent.contains(part)) {
                parent[part] = toml::ordered_value(toml::ordered_table{});
            }
            table = &parent.at(part);
            if (!table->is_table()) {
                return std::nullopt;
            }
        }
        if (table->as_table_fmt().fmt == toml::table_format::implicit) {
            table->as_table_fmt().fmt = toml::table_format::multiline;
        }
        auto& slot = table->as_table()[std::string(key)];
        auto& updated = literal.as_table().at("v");
        updated.comments() = slot.comments();
        slot = std::move(updated);
        return toml::format(root);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// Removes the table at section (a dotted path), keeping the rest of the document's keys; a missing
// table removes nothing. Returns nullopt when the document does not parse.
inline std::optional<std::string> RemoveTableText(const std::string& text, std::string_view section) {
    try {
        auto root = toml::parse_str<toml::ordered_type_config>(text);
        auto* table = &root;
        std::istringstream path{std::string(section)};
        std::string part;
        std::getline(path, part, '.');
        for (std::string next; std::getline(path, next, '.'); part = next) {
            if (!table->is_table() || !table->as_table().contains(part)) {
                return toml::format(root);
            }
            table = &table->as_table().at(part);
        }
        if (table->is_table()) {
            table->as_table().erase(part);
        }
        return toml::format(root);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// Rewrites the file with edit(text), keeping unrelated settings and user-specific paths. This is
// used by the in-game F10 menu. An unparseable file is left untouched.
// edit(text) returns the new file text, or nullopt to leave the file alone.
template <class Operations = RuntimeHostFile::FileOperations, typename Edit>
inline bool RewriteConfigFile(const std::filesystem::path& path, Edit&& edit) {
    std::lock_guard<std::mutex> lock(ConfigWriteMutex());
    std::error_code ec;
    const auto target = RuntimeHostFile::WriteTarget(path, ec);
    if (ec || target.empty()) return false;
    std::string existing;
    std::unique_ptr<FILE, decltype(&std::fclose)> input(RuntimeHostFile::Open(target, "rb"), &std::fclose);
    if (input) {
        char buffer[4096];
        size_t count;
        while ((count = std::fread(buffer, 1, sizeof(buffer), input.get())) != 0) existing.append(buffer, count);
        const bool read = std::feof(input.get()) && !std::ferror(input.get());
        const bool closed = std::fclose(input.release()) == 0;
        if (!read || !closed) return false;
    } else if (errno != ENOENT) {
        return false;
    }
    const std::optional<std::string> updated = edit(existing);
    if (!updated) {
        std::cerr << "[runtime-config] Not updating invalid " << PathToUtf8(path) << std::endl;
        return false;
    }

    if (!RuntimeHostFile::WriteAtomically<Operations>(target, *updated)) {
        std::cerr << "[runtime-config] Unable to write " << PathToUtf8(path) << std::endl;
        return false;
    }
    return true;
}

template <class Operations = RuntimeHostFile::FileOperations>
inline bool WriteSettingFile(const std::filesystem::path& path, std::string_view section,
                             std::string_view key, std::string_view value) {
    return RewriteConfigFile<Operations>(
        path, [&](const std::string& text) { return UpdateSettingText(text, section, key, value); });
}

template <typename Edit>
inline bool RewriteConfig(Edit&& edit) {
    return RewriteConfigFile(ResolveConfigPath(), std::forward<Edit>(edit));
}

inline bool WriteSetting(std::string_view section, std::string_view key, std::string_view value) {
    return WriteSettingFile(ResolveConfigPath(), section, key, value);
}

inline std::string FormatString(std::string_view value) {
    return toml::format(toml::value(std::string(value)));
}

// Settings stay as they are after an update, except where MKW100 changed a default: a saved value that is the old default goes away once,
// so that the new default counts. Any other saved value was a choice and stays. [local_vs] defaults_seen is the newest number here that
// this file has been through; whoever picks the old value again after that keeps it.
// Changed a default? Add a row with the next number and the OLD default.
struct ChangedDefault { int number; std::string_view section, key, was; };
inline constexpr std::array<ChangedDefault, 7> kChangedDefaults = {{
    {1, "local_vs", "scoring", "classic_spread"},  // now "steps"
    {1, "local_vs", "crowd", "through"},           // now "solid"
    {1, "local_vs", "item_distribution", "even"},  // now "generous"
    {1, "local_vs", "several_cores", "false"},     // now true
    {1, "chaos", "all_land", "0"},                 // now -1: on past 12 racers, offline
    {2, "local_vs", "half_pictures_from", "512"},  // now 0: never
    {2, "local_vs", "adaptive_30fps", "true"},     // now false
}};

// The file's text after that, or nullopt when there is nothing to change or it does not parse. `changed` gets the names.
inline std::optional<std::string> CarryOverText(const std::string& text, std::vector<std::string>* changed = nullptr) {
    try {
        auto root = toml::parse_str<toml::ordered_type_config>(text);
        const auto find = [&root](std::string_view section, std::string_view key) -> toml::ordered_value* {
            auto& sections = root.as_table();
            const std::string name(section), entry(key);
            if (!sections.contains(name) || !sections.at(name).is_table()) return nullptr;
            auto& table = sections.at(name).as_table();
            return table.contains(entry) ? &table.at(entry) : nullptr;
        };
        const auto word = [](const toml::ordered_value& value) -> std::string {
            if (value.is_string()) return value.as_string();
            if (value.is_integer()) return std::to_string(value.as_integer());
            if (value.is_boolean()) return value.as_boolean() ? "true" : "false";
            return {};
        };
        const toml::ordered_value* mark = find("local_vs", "defaults_seen");
        const int64_t seen = mark && mark->is_integer() ? mark->as_integer() : 0;
        int newest = 0;
        for (const ChangedDefault& entry : kChangedDefaults) {
            newest = std::max(newest, entry.number);
            if (entry.number <= seen) continue;
            const toml::ordered_value* saved = find(entry.section, entry.key);
            if (!saved || word(*saved) != entry.was) continue;
            root.as_table().at(std::string(entry.section)).as_table().erase(std::string(entry.key));
            if (changed) changed->push_back(std::string(entry.section) + "." + std::string(entry.key));
        }
        if (seen >= newest) return std::nullopt;
        return UpdateSettingText(toml::format(root), "local_vs", "defaults_seen", std::to_string(newest));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

inline void CarryOverConfigFile() {
    const std::filesystem::path path = ResolveConfigPath();
    std::ifstream file(path, std::ios::binary);
    if (!file) return;
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    file.close();
    if (!CarryOverText(text)) return;
    std::vector<std::string> changed;
    const bool written = RewriteConfigFile(path, [&changed](const std::string& now) {
        changed.clear();
        return CarryOverText(now, &changed);
    });
    if (!written) return;
    for (const std::string& name : changed) {
        std::cerr << "[runtime-config] " << name << " had an old default; it follows the new one now" << std::endl;
    }
}

inline bool SetResolutionMultiplier(float value) {
    Mutable().resolutionMultiplier = value;
    std::ostringstream formatted;
    formatted << value;
    return WriteSetting("video", "resolution_multiplier", formatted.str());
}

inline bool SetWindowSize(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) {
        return false;
    }
    Mutable().windowWidth = width;
    Mutable().windowHeight = height;
    const bool wroteWidth = WriteSetting("video", "window_width", std::to_string(width));
    const bool wroteHeight = WriteSetting("video", "window_height", std::to_string(height));
    return wroteWidth && wroteHeight;
}

inline bool SetWindowPosition(int32_t x, int32_t y) {
    Mutable().windowPosX = x;
    Mutable().windowPosY = y;
    const bool wroteX = WriteSetting("video", "window_x", std::to_string(x));
    const bool wroteY = WriteSetting("video", "window_y", std::to_string(y));
    return wroteX && wroteY;
}

inline bool SetFrameInterpolationFps(uint32_t value) {
    if (!IsSupportedFrameInterpolationFps(value)) {
        return false;
    }
    Mutable().frameInterpolationFps = value;
    return WriteSetting("video", "frame_interpolation_fps", std::to_string(value));
}

inline bool SetFrameInterpolationAhead(uint32_t value) {
    if (!IsSupportedFrameInterpolationAhead(value)) {
        return false;
    }
    Mutable().frameInterpolationAhead = value;
    return WriteSetting("video", "frame_interpolation_ahead", std::to_string(value));
}

inline bool SetMetalFxSpatialUpscaling(bool value) {
    Mutable().metalFxSpatialUpscaling = value;
    return WriteSetting("video", "metalfx_spatial_upscaling", value ? "true" : "false");
}

inline bool SetDisplayMode(std::string value) {
    if (!IsSupportedDisplayMode(value)) {
        return false;
    }
    Mutable().displayMode = value;
    return WriteSetting("video", "display_mode", FormatString(value));
}

inline bool SetGraphicsApi(std::string value) {
    if (!IsSupportedGraphicsApi(value)) {
        return false;
    }
    Mutable().graphicsApi = value;
    return WriteSetting("video", "graphics_api", FormatString(value));
}

inline bool SetSkipUnreadyPipelines(bool value) {
    Mutable().skipUnreadyPipelines = value;
    return WriteSetting("video", "skip_unready_pipelines", value ? "true" : "false");
}

inline bool SetVsync(bool value) {
    Mutable().vsync = value;
    return WriteSetting("video", "vsync", value ? "true" : "false");
}

inline bool SetDisableCopyFilter(bool value) {
    Mutable().disableCopyFilter = value;
    return WriteSetting("video", "disable_copy_filter", value ? "true" : "false");
}

inline bool SetShowFps(bool value) {
    Mutable().showFps = value;
    return WriteSetting("video", "show_fps", value ? "true" : "false");
}

inline bool SetRecordRaces(bool value) {
    Mutable().recordRaces = value;
    return WriteSetting("video", "record_races", value ? "true" : "false");
}

inline bool SetRecordHighQuality(bool value) {
    Mutable().recordHighQuality = value;
    return WriteSetting("video", "record_high_quality", value ? "true" : "false");
}

inline bool SetSaveStateMinutes(uint32_t value) {
    Mutable().saveStateMinutes = value;
    return WriteSetting("save_states", "autosave_minutes", std::to_string(value));
}

inline bool SetSaveStateFolder(std::string value) {
    Mutable().saveStateFolder = value;
    return WriteSetting("save_states", "folder", FormatString(value));
}

inline bool SetLowDetailCpus(bool value) {
    Mutable().lowDetailCpus = value;
    return WriteSetting("video", "low_detail_cpus", value ? "true" : "false");
}

inline bool SetLowDetailCourse(bool value) {
    Mutable().lowDetailCourse = value;
    return WriteSetting("video", "low_detail_course", value ? "true" : "false");
}

inline bool SetFarCpuDistance(uint32_t value) {
    Mutable().farCpuDistance = value;
    return WriteSetting("video", "far_cpu_distance", std::to_string(value));
}

inline bool SetDebugOverlay(bool value) {
    Mutable().debugOverlay = value;
    return WriteSetting("video", "debug_overlay", value ? "true" : "false");
}

inline bool SetLateTickStart(bool value) {
    Mutable().lateTickStart = value;
    return WriteSetting("video", "late_tick_start", value ? "true" : "false");
}

inline bool SetDisabledPostProcessingPaths(uint32_t value) {
    Mutable().disabledPostProcessingPaths = value;
    std::ostringstream formatted;
    formatted << "0x" << std::hex << std::uppercase << value;
    return WriteSetting("video", "disabled_post_processing_paths", formatted.str());
}

inline std::optional<std::string> ControllerRowButton(size_t row, std::string_view key) {
    if (row >= Get().controllerRowButtons.size()) {
        return std::nullopt;
    }
    const auto& own = Get().controllerRowButtons[row];
    const auto it = own.find(std::string(key));
    return it == own.end() ? std::nullopt : std::optional<std::string>(it->second);
}

inline bool SetControllerRowButton(size_t row, std::string_view key, std::string value) {
    if (row >= Get().controllerRowButtons.size()) {
        return false;
    }
    Mutable().controllerRowButtons[row][std::string(key)] = value;
    return WriteSetting("controller." + ControllerRowTable(row), key, FormatString(value));
}

// Removes the row's table, so the row takes its controller's preset again.
inline bool ClearControllerRow(size_t row) {
    if (row >= Get().controllerRowButtons.size()) {
        return false;
    }
    Mutable().controllerRowButtons[row].clear();
    return RewriteConfig(
        [&](const std::string& text) { return RemoveTableText(text, "controller." + ControllerRowTable(row)); });
}

// Per-port bindings are stored as "[controller] <key>_<port + 1>" (a_1 .. right_4). The shared
// [controller] bindings remain the fallback for ports that were never rebound individually.
inline constexpr size_t kControllerPortCount = 4;

inline std::string PortControllerButtonKey(uint32_t port, size_t index) {
    if (port >= kControllerPortCount || index >= kControllerButtonKeys.size()) {
        return {};
    }
    return std::string(kControllerButtonKeys[index]) + "_" + std::to_string(port + 1);
}

// The port's own override when set, else the shared binding that every port used before
// per-port bindings existed.
inline const std::optional<std::string>& PortControllerButton(uint32_t port, size_t index) {
    static const std::optional<std::string> empty;
    if (port < kControllerPortCount && index < kControllerButtonKeys.size()) {
        const auto& portValue = Get().controllerPortButtons[port][index];
        if (portValue) {
            return portValue;
        }
    }
    return ControllerButton(index);
}

inline bool SetPortControllerButton(uint32_t port, size_t index, std::string value) {
    const std::string key = PortControllerButtonKey(port, index);
    if (key.empty()) {
        return false;
    }
    Mutable().controllerPortButtons[port][index] = value;
    return WriteSetting("controller", key, FormatString(value));
}

inline std::string ControllerExpression(const std::string& key) {
    const auto it = Get().controllerExpressions.find(key);
    return it == Get().controllerExpressions.end() ? std::string() : it->second;
}

inline bool SetControllerExpression(const std::string& key, const std::string& value) {
    Mutable().controllerExpressions[key] = value;
    return WriteSetting("controller", key, FormatString(value));
}

inline bool RumbleEnabled(bool fallback = true) {
    return Get().rumbleEnabled.value_or(fallback);
}

inline bool SetRumbleEnabled(bool value) {
    Mutable().rumbleEnabled = value;
    return WriteSetting("controller", "rumble", value ? "true" : "false");
}

inline bool MotionTrickEnabled(bool fallback = false) {
    return Get().motionTrick.value_or(fallback);
}

inline bool SetMotionTrickEnabled(bool value) {
    Mutable().motionTrick = value;
    return WriteSetting("controller", "motion_trick", value ? "true" : "false");
}

inline int32_t MotionTrickSensitivity(int32_t fallback = 3) {
    return Get().motionTrickSensitivity.value_or(fallback);
}

inline bool SetMotionTrickSensitivity(int32_t value) {
    Mutable().motionTrickSensitivity = value;
    return WriteSetting("controller", "motion_trick_sensitivity", std::to_string(value));
}

inline int32_t MuteHotkey(int32_t fallback) {
    return Get().muteHotkey.value_or(fallback);
}

inline bool SetMuteHotkey(int32_t value) {
    Mutable().muteHotkey = value;
    return WriteSetting("audio", "mute_key", std::to_string(value));
}

inline bool SetAudioVolume(float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    Mutable().audioVolume = value;
    std::ostringstream formatted;
    formatted << value;
    return WriteSetting("audio", "volume", formatted.str());
}

inline bool SetMusicVolume(float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    Mutable().audioMusicVolume = value;
    std::ostringstream formatted;
    formatted << value;
    return WriteSetting("audio", "music_volume", formatted.str());
}

inline bool SetSoundEffectsVolume(float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    Mutable().audioSoundEffectsVolume = value;
    std::ostringstream formatted;
    formatted << value;
    return WriteSetting("audio", "sound_effects_volume", formatted.str());
}

inline bool SetUiVolume(float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    Mutable().audioUiVolume = value;
    std::ostringstream formatted;
    formatted << value;
    return WriteSetting("audio", "ui_volume", formatted.str());
}

inline bool SetVoicesVolume(float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    Mutable().audioVoicesVolume = value;
    std::ostringstream formatted;
    formatted << value;
    return WriteSetting("audio", "voices_volume", formatted.str());
}

inline bool SetAudioMuted(bool value) {
    Mutable().audioMuted = value;
    return WriteSetting("audio", "muted", value ? "true" : "false");
}

inline bool SetAudioMixWorker(bool value) {
    Mutable().audioMixWorker = value;
    return WriteSetting("audio", "mix_worker", value ? "true" : "false");
}

inline bool SetAttenuateMusicWhenMediaPlays(bool value) {
    Mutable().attenuateMusicWhenMediaPlays = value;
    return WriteSetting("audio", "attenuate_music_when_media_plays", value ? "true" : "false");
}

inline bool WidescreenEnabled(bool fallback = false) {
    return Get().widescreen.value_or(fallback);
}

inline bool ForceAspectEnabled(bool fallback = false) {
    return Get().forceAspect.value_or(fallback);
}

inline bool SetForceAspect(bool value) {
    Mutable().forceAspect = value;
    return WriteSetting("video", "force_aspect", value ? "true" : "false");
}

// The in-memory value stays as booted; SCGetAspectRatio must not change mid-session.
inline bool SetWidescreen(bool value) {
    return WriteSetting("video", "widescreen", value ? "true" : "false");
}

// Rewrites a legacy force_16_9 as force_aspect plus the widescreen it implied.
inline void MigrateLegacyForceAspect() {
    if (!Get().legacyForceAspect) {
        return;
    }
    const bool force = ForceAspectEnabled();
    if ((!force || WriteSetting("video", "widescreen", "true")) &&
        WriteSetting("video", "force_aspect", force ? "true" : "false")) {
        Mutable().legacyForceAspect = false;
    }
}

inline bool WindowPosition(int32_t& x, int32_t& y) {
    if (!Get().windowPosX || !Get().windowPosY) {
        return false;
    }
    x = *Get().windowPosX;
    y = *Get().windowPosY;
    return true;
}

inline uint32_t WindowWidth(uint32_t fallback) {
    return Get().windowWidth.value_or(fallback);
}

inline uint32_t WindowHeight(uint32_t fallback) {
    return Get().windowHeight.value_or(fallback);
}

inline float ResolutionMultiplier(float fallback = 1.0f) {
    return std::max(0.0f, Get().resolutionMultiplier.value_or(fallback));
}

inline bool MetalFxSpatialUpscaling(bool fallback = false) {
    return Get().metalFxSpatialUpscaling.value_or(fallback);
}

inline float AudioVolume(float fallback = 1.0f) {
    return std::clamp(Get().audioVolume.value_or(fallback), 0.0f, 1.0f);
}

inline float MusicVolume(float fallback = 1.0f) {
    return std::clamp(Get().audioMusicVolume.value_or(fallback), 0.0f, 1.0f);
}

inline float SoundEffectsVolume(float fallback = 1.0f) {
    return std::clamp(Get().audioSoundEffectsVolume.value_or(fallback), 0.0f, 1.0f);
}

inline float UiVolume(float fallback = 1.0f) {
    return std::clamp(Get().audioUiVolume.value_or(fallback), 0.0f, 1.0f);
}

inline float VoicesVolume(float fallback = 1.0f) {
    return std::clamp(Get().audioVoicesVolume.value_or(fallback), 0.0f, 1.0f);
}

inline bool AudioMuted(bool fallback = false) {
    return Get().audioMuted.value_or(fallback);
}

// Off-thread AX/DSP mix. Default on; false restores the fully synchronous mix.
inline bool AudioMixWorkerEnabled(bool fallback = true) {
    return Get().audioMixWorker.value_or(fallback);
}

// Off by default: while the worker's ring is full the game thread waits without feeding audio,
// which crackles in splitscreen races.
inline bool GxWorkerEnabled(bool fallback = false) {
    return Get().gxWorker.value_or(fallback);
}

// Whether background music should duck automatically for other media playback.
inline bool AttenuateMusicWhenMediaPlays(bool fallback = false) {
    return Get().attenuateMusicWhenMediaPlays.value_or(fallback);
}

// Bluetooth Wii Remotes. Read once before SDL's joystick subsystem comes up, so a
// change only takes effect on the next launch.
// On by default: off, SDL's own Wii driver takes a remote as an ordinary gamepad.
inline bool WiiRemotesEnabled(bool fallback = true) {
    return Get().wiiRemotes.value_or(fallback);
}

inline bool SetWiiRemotesEnabled(bool value) {
    if (!WriteSetting("controller", "wii_remotes", value ? "true" : "false")) return false;
    Mutable().wiiRemotes = value;
    return true;
}

inline bool SteamInputOverrideEnabled(bool fallback = true) {
    return Get().steamInputOverride.value_or(fallback);
}

// Spacewar, Valve's Steamworks sample app, available to every Steam account.
inline uint32_t SteamInputAppId(uint32_t fallback = 480) {
    return Get().steamInputAppId.value_or(fallback);
}

// Off by default: the search, repeated while no remote is connected, can stutter other Bluetooth devices.
inline bool WiiAutoPairEnabled(bool fallback = false) {
    return Get().wiiAutoPair.value_or(fallback);
}

inline bool SetWiiAutoPairEnabled(bool value) {
    Mutable().wiiAutoPair = value;
    return WriteSetting("controller", "wii_auto_pair", value ? "true" : "false");
}

// Defaults are the console's.
inline bool WiiSensorBarAbove(bool fallback = false) {
    return Get().wiiSensorBarAbove.value_or(fallback);
}

inline bool SetWiiSensorBarAbove(bool value) {
    Mutable().wiiSensorBarAbove = value;
    return WriteSetting("controller", "wii_sensor_bar", value ? "\"above\"" : "\"below\"");
}

inline int32_t WiiIrSensitivity(int32_t fallback = 3) {
    return Get().wiiIrSensitivity.value_or(fallback);
}

inline bool SetWiiIrSensitivity(int32_t value) {
    Mutable().wiiIrSensitivity = value;
    return WriteSetting("controller", "wii_ir_sensitivity", std::to_string(value));
}

inline int32_t WiiSpeakerVolume(int32_t fallback = 0x59) {
    return Get().wiiSpeakerVolume.value_or(fallback);
}

inline bool SetWiiSpeakerVolume(int32_t value) {
    Mutable().wiiSpeakerVolume = value;
    return WriteSetting("controller", "wii_speaker_volume", std::to_string(value));
}

inline bool WiiRumbleEnabled(bool fallback = true) {
    return Get().wiiRumble.value_or(fallback);
}

inline bool SetWiiRumbleEnabled(bool value) {
    Mutable().wiiRumble = value;
    return WriteSetting("controller", "wii_rumble", value ? "true" : "false");
}

// Pictures per second for frame interpolation, 0 to disable it (see IsSupportedFrameInterpolationFps).
inline uint32_t FrameInterpolationFps(uint32_t fallback = 0) {
    return Get().frameInterpolationFps.value_or(fallback);
}

inline uint32_t FrameInterpolationAhead(uint32_t fallback = 0) {
    return Get().frameInterpolationAhead.value_or(fallback);
}

// Whether to skip draws whose graphics pipeline has not finished compiling yet.
inline bool SkipUnreadyPipelines(bool fallback = true) {
    return Get().skipUnreadyPipelines.value_or(fallback);
}

inline bool Vsync(bool fallback = false) {
    return Get().vsync.value_or(fallback);
}

inline bool DisableCopyFilter(bool fallback = true) {
    return Get().disableCopyFilter.value_or(fallback);
}

// Debug bisect: route every nw4r::lyt quad through the generic display-list
// packet path instead of the raw-bridge direct draw.
inline bool LytForcePacketPath(bool fallback = false) {
    return Get().lytForcePacketPath.value_or(fallback);
}

// Threads compiling graphics pipelines at once. Zero (the default) lets the renderer pick
// per driver: one where shaders compile against shared CPU/GPU memory, the full pool elsewhere.
inline uint32_t PipelineCompileWorkers(uint32_t fallback = 0) {
    return Get().pipelineCompileWorkers.value_or(fallback);
}

// Free memory the renderer keeps in reserve before it stops precompiling pipelines in the
// background (megabytes). Zero (the default) uses the platform value: 900 on Xbox, where
// speculative compiles that outrun the shared CPU/GPU heap are what froze and crashed
// online play. Raise it for a larger safety margin, lower it so more shaders finish
// precompiling at the cost of a smaller margin.
inline uint32_t PrewarmMinFreeMb(uint32_t fallback = 0) {
    return Get().prewarmMinFreeMb.value_or(fallback);
}

inline bool ShowFps(bool fallback = true) {
    return Get().showFps.value_or(fallback);
}

// mkw100: every race becomes a video file (race_recorder.cpp).
inline bool RecordRaces(bool fallback = false) {
    return Get().recordRaces.value_or(fallback);
}

// mkw100: those videos with about four times the data (race_video_file.cpp).
inline bool RecordHighQuality(bool fallback = false) {
    return Get().recordHighQuality.value_or(fallback);
}

// mkw100: a race is written to disk every so many minutes, 0: never. And where; empty: SaveStates in the user data folder (hle/save_state.cpp).
inline uint32_t SaveStateMinutes(uint32_t fallback = 0) {
    return Get().saveStateMinutes.value_or(fallback);
}
inline std::string SaveStateFolder() {
    return Get().saveStateFolder.value_or(std::string());
}

// mkw100: CPU racers past 12 use the game's split-screen low-detail models (hle/kart_lod.cpp).
// mkw100: [video] far_cpu_distance, far_cpu.cpp: 0 off, else the draw distance of CPU racers.
inline uint32_t FarCpuDistance(uint32_t fallback = 0) {
    return Get().farCpuDistance.value_or(fallback);
}

inline bool LowDetailCpus(bool fallback = true) {
    return Get().lowDetailCpus.value_or(fallback);
}

// mkw100: past 12 racers the course loads its split-screen model (hle/kart_lod.cpp).
inline bool LowDetailCourse(bool fallback = false) {
    return Get().lowDetailCourse.value_or(fallback);
}

inline bool DebugOverlay(bool fallback = false) {
    return Get().debugOverlay.value_or(fallback);
}

// `[video] debug_options = true` unlocks the Advanced debug options (the debug overlay). Without it
// they stay hidden and off, even if debug_overlay is still saved as true.
inline bool DebugOptions(bool fallback = false) {
    return Get().debugOptions.value_or(fallback);
}

// Start each game tick shortly before the retrace it waits for, so the controller is read later.
inline bool LateTickStart(bool fallback = false) {
    return Get().lateTickStart.value_or(fallback);
}

inline bool TextureReplacements(bool fallback = false) {
    return Get().textureReplacements.value_or(fallback);
}

// Dumping only produces the names a replacement would need, so main.cpp
// gates it on TextureReplacements() as well.
inline bool TextureDumps(bool fallback = false) {
    return Get().textureDumps.value_or(fallback);
}

inline uint32_t DisabledPostProcessingPaths(uint32_t fallback = 0) {
    return Get().disabledPostProcessingPaths.value_or(fallback) & 0x10u;
}

inline std::string GraphicsApi(std::string fallback = "auto") {
    return Get().graphicsApi.value_or(std::move(fallback));
}

inline std::string DisplayMode(std::string fallback = "windowed") {
    return Get().displayMode.value_or(std::move(fallback));
}

inline std::string OverlayHotkey(std::string fallback = "left_shoulder+right_shoulder+north") {
    return Get().overlayHotkey.value_or(std::move(fallback));
}

inline bool NetworkEnabled(bool fallback = true) {
    return Get().networkEnabled.value_or(fallback);
}

inline std::string NandRoot(std::string fallback = "") {
    return Get().nandRoot.value_or(std::move(fallback));
}

inline std::string DvdRoot(std::string fallback = "") {
    return Get().dvdRoot.value_or(std::move(fallback));
}

// The one resolver for configured paths. A relative value means the same thing
// everywhere it can be configured: relative to the config file that named it,
// never to the process working directory (docs/WHEELWIZARD_CONTRACT.md).
inline std::filesystem::path ResolveRelativeTo(const std::filesystem::path& base,
                                               const std::string& value) {
    std::filesystem::path path = PathFromUtf8(value);
    if (path.is_relative()) {
        path = base / path;
    }
    return path.lexically_normal();
}

inline std::filesystem::path ResolveRelativeToConfig(const std::string& value) {
    return ResolveRelativeTo(ResolveConfigPath().parent_path(), value);
}

// The extracted DATA directory. Empty when nothing is configured.
inline std::filesystem::path ResolvedDvdRoot() {
    const std::string configured = DvdRoot();
    return configured.empty() ? std::filesystem::path{} : ResolveRelativeToConfig(configured);
}

/// The canonical Retro Rewind installation the frontend owns, or "" when none is recorded.
inline std::string RetroRewindRoot(std::string fallback = "") {
    return Get().retroRewindRoot.value_or(std::move(fallback));
}

inline bool DiscordPresenceEnabled(bool fallback = true) {
    return Get().discordPresenceEnabled.value_or(fallback);
}

inline std::string DiscordClientId(std::string fallback = "1543984562369990706") {
    return Get().discordClientId.value_or(std::move(fallback));
}

inline const std::vector<std::string>& OverlayRoots() {
    return Get().overlayRoots;
}

inline void LogLoadedConfig() {
    static const bool logged = [] {
        const auto& config = Get();
        const auto configPath = ResolveConfigPath();
        std::cout << "[runtime-config] " << PathToUtf8(configPath);
        if (!std::filesystem::exists(configPath)) {
            std::cout << " not found; using built-in defaults";
        } else if (ConfigParseFailed()) {
            std::cout << " present but INVALID; fell back to built-in defaults";
        } else {
            std::cout << " loaded";
            if (config.widescreen) {
                std::cout << " widescreen=" << (*config.widescreen ? "true" : "false");
            }
            if (config.windowWidth || config.windowHeight) {
                std::cout << " window=" << config.windowWidth.value_or(0) << "x"
                          << config.windowHeight.value_or(0);
            }
            if (config.resolutionMultiplier) {
                std::cout << " resolution_multiplier=" << *config.resolutionMultiplier;
            }
            if (config.dvdRoot) {
                std::cout << " dvd_root=" << *config.dvdRoot;
            }
            if (config.graphicsApi) {
                std::cout << " graphics_api=" << *config.graphicsApi;
            }
            if (config.frameInterpolationFps) {
                std::cout << " frame_interpolation_fps=" << *config.frameInterpolationFps;
            }
            if (config.frameInterpolationAhead) {
                std::cout << " frame_interpolation_ahead=" << *config.frameInterpolationAhead;
            }
            if (config.skipUnreadyPipelines) {
                std::cout << " skip_unready_pipelines=" << (*config.skipUnreadyPipelines ? "true" : "false");
            }
            if (config.vsync) {
                std::cout << " vsync=" << (*config.vsync ? "true" : "false");
            }
            if (config.disableCopyFilter) {
                std::cout << " disable_copy_filter=" << (*config.disableCopyFilter ? "true" : "false");
            }
            if (config.lytForcePacketPath) {
                std::cout << " lyt_force_packet_path=" << (*config.lytForcePacketPath ? "true" : "false");
            }
            if (config.pipelineCompileWorkers) {
                std::cout << " pipeline_compile_workers=" << *config.pipelineCompileWorkers;
            }
            if (config.prewarmMinFreeMb) {
                std::cout << " prewarm_min_free_mb=" << *config.prewarmMinFreeMb;
            }
            if (config.overlayHotkey) {
                std::cout << " overlay_hotkey=\"" << *config.overlayHotkey << "\"";
            }
            if (config.showFps) {
                std::cout << " show_fps=" << (*config.showFps ? "true" : "false");
            }
            if (config.debugOverlay) {
                std::cout << " debug_overlay=" << (*config.debugOverlay ? "true" : "false");
            }
            if (config.debugOptions) {
                std::cout << " debug_options=" << (*config.debugOptions ? "true" : "false");
            }
            if (config.textureReplacements) {
                std::cout << " texture_replacements=" << (*config.textureReplacements ? "true" : "false");
            }
            if (config.textureDumps) {
                std::cout << " texture_dumps=" << (*config.textureDumps ? "true" : "false");
            }
            if (config.audioVolume) {
                std::cout << " audio_volume=" << *config.audioVolume;
            }
            if (config.audioMuted) {
                std::cout << " audio_muted=" << (*config.audioMuted ? "true" : "false");
            }
            if (config.networkEnabled) {
                std::cout << " network_enabled=" << (*config.networkEnabled ? "true" : "false");
            }
            if (config.discordPresenceEnabled) {
                std::cout << " discord_enabled=" << (*config.discordPresenceEnabled ? "true" : "false");
            }
            if (config.nandRoot) {
                std::cout << " nand_root=" << *config.nandRoot;
            }
            if (config.retroRewindRoot) {
                std::cout << " retro_rewind_root=" << *config.retroRewindRoot;
            }
        }
        std::cout << std::endl;
        return true;
    }();
    (void)logged;
}

} // namespace RuntimeConfigFile
