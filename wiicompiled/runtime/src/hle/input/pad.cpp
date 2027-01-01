#include "hle/auto_driver.h"
#include "hle/gecko_codes.h"
#include "hle/netplay.h"
#include "hle_stubs.h"
#include "memory.h"
#include "hle/controller_status_contract.h"
#include "input_bindings.h"
#include "local_vs.h"
#include "runtime_log.h" // R26_PAD_TRACE
#include "wiimote_host.h"
#include "motion_trick.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include <SDL3/SDL_gamepad.h>
#include <dolphin/pad.h>

namespace {

std::atomic<bool> g_rumbleEnabled{true};

bool NativeButtonHeld(SDL_Gamepad* gamepad, uint32_t nativeButton) {
    if (gamepad == nullptr || nativeButton == PAD_NATIVE_BUTTON_INVALID ||
        nativeButton >= SDL_GAMEPAD_BUTTON_COUNT) {
        return false;
    }
    return SDL_GetGamepadButton(gamepad, static_cast<SDL_GamepadButton>(nativeButton));
}

// A digital button bound to L or R has no analog travel of its own. On real
// hardware the click only engages at full depression, so report a full pull.
void FillTriggersHeldByButtons(PADStatus* statuses) {
    if (InputBindings::InputBlocked()) {
        return;
    }
    for (uint32_t port = 0; port < PAD_CHANMAX; ++port) {
        if (statuses[port].err != PAD_ERR_NONE) {
            continue;
        }
        const s32 index = PADGetIndexForPort(port);
        if (index < 0) {
            continue;
        }
        SDL_Gamepad* gamepad = PADGetSDLGamepadForIndex(static_cast<u32>(index));
        if (gamepad == nullptr) {
            continue;
        }
        const auto scan = [&](PADButtonMapping* mappings, u32 count) {
            if (mappings == nullptr) {
                return;
            }
            for (u32 i = 0; i < count; ++i) {
                const PADButtonMapping& mapping = mappings[i];
                if (mapping.padButton != PAD_TRIGGER_L && mapping.padButton != PAD_TRIGGER_R) {
                    continue;
                }
                if (!NativeButtonHeld(gamepad, mapping.nativeButton)) {
                    continue;
                }
                if (mapping.padButton == PAD_TRIGGER_L) {
                    statuses[port].triggerLeft = 255;
                } else {
                    statuses[port].triggerRight = 255;
                }
            }
        };
        u32 count = 0;
        PADButtonMapping* mappings = PADGetButtonMappings(port, &count);
        scan(mappings, count);
        count = 0;
        mappings = PADGetAltButtonMappings(port, &count);
        scan(mappings, count);
    }
}

void WritePadStatus(uint32_t base, const PADStatus& status) {
    const auto guestStatus = PadStatusContract::Encode({
        status.button,
        status.stickX,
        status.stickY,
        status.substickX,
        status.substickY,
        status.triggerL,
        status.triggerR,
        status.analogA,
        status.analogB,
        status.err,
    });
    uint8_t* dst = Memory::GetPointer(base, guestStatus.size());
    std::memcpy(dst, guestStatus.data(), guestStatus.size());
}

} // namespace

extern "C" bool PAD_HLE_RumbleEnabled()
{
    return g_rumbleEnabled.load(std::memory_order_relaxed);
}

extern "C" void PAD_HLE_SetRumbleEnabled(bool enabled)
{
    g_rumbleEnabled.store(enabled, std::memory_order_relaxed);
}

extern "C" uint32_t PAD__Init_HLE()
{
    return PADInit() ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF2F0, PAD__Init_HLE, uint32_t, (), ());

// PADRead: gathers every GameCube pad source for the frame and writes the statuses to guest memory.
extern "C" uint32_t PAD__Read_HLE(uint32_t statusPtr)
{
    if (statusPtr == 0) {
        return 0;
    }

    PADStatus statuses[PAD_CHANMAX]{};
    uint32_t rumbleMask = PADRead(statuses);
    Wiimote::SampleGamepads();

    FillTriggersHeldByButtons(statuses);
    InputBindings::Apply(statuses);
    MotionTrick::Apply(statuses);
    // --race-auto only; with netplay the scripted driver steers this client's own racer.
    AutoDriver::FillPad(statuses[0], Netplay::Active() ? Netplay::LocalSlot() : 0);
    if (!Netplay::Active()) AutoDriver::FillLocalPads(statuses);
    if (const int wfcTest = Netplay::WfcTestPad(); wfcTest >= 0) {
        if (statuses[0].err != PAD_ERR_NONE) {
            statuses[0] = PADStatus{};
            statuses[0].err = PAD_ERR_NONE;
        }
        if (wfcTest > 0) statuses[0].button |= PAD_BUTTON_A;
        if (const int direction = Netplay::WfcTestPadDirection(); direction != 0) {
            statuses[0].button |= direction > 0 ? PAD_TRIGGER_R : PAD_TRIGGER_L;
        }
    }
    {
        // The friend room page's racer count reads the L/R shoulder buttons here (netplay_wfc.cpp):
        // the D-pad moves through the page's buttons.
        bool left = false, right = false;
        for (const PADStatus& status : statuses) {
            if (status.err != PAD_ERR_NONE) continue;
            left = left || (status.button & PAD_TRIGGER_L) != 0;
            right = right || (status.button & PAD_TRIGGER_R) != 0;
        }
        Netplay::NoteMenuShoulders(left, right);
    }
    // DIAG MKW100_TEST_MENU_PRESS=<reads>: pad 0 presses A for 6 reads every <reads> reads (from
    // read 600), walking the menus with their default choices.
    if (static const long every = [] { const char* t = std::getenv("MKW100_TEST_MENU_PRESS"); return t ? std::strtol(t, nullptr, 0) : 0L; }();
        every > 0) {
        static uint32_t reads = 0;
        ++reads;
        // Pad 0 stays connected between presses, so a run without a real controller isn't paused
        // on "controller disconnected".
        if (statuses[0].err != PAD_ERR_NONE) {
            statuses[0] = PADStatus{};
            statuses[0].err = PAD_ERR_NONE;
        }
        if (reads >= 600 && (reads % uint32_t(every)) < 6) {
            statuses[0].button |= PAD_BUTTON_A;
        }
    }
    // DIAG MKW100_TEST_MENU_KEYS="600 A 60 L L R*90 r shot": pad 0 plays this, a step after the other: a number waits that many reads,
    // A B U D L R S (Start) T (the L trigger) press that button (l r u d: the stick) for 6 reads or *<reads>, 24 reads apart, any other word goes to the log.
    // 2:A presses on controller 2 (to 4); a controller that has steps counts as connected from the start.
    if (static const char* const keys = std::getenv("MKW100_TEST_MENU_KEYS"); keys != nullptr) {
        struct Step { char key; uint32_t hold, gap; std::string word; uint32_t pad = 0; };
        static const std::vector<Step> steps = [] {
            std::vector<Step> all;
            std::istringstream text(keys);
            for (std::string word; text >> word;) {
                uint32_t pad = 0;
                if (word.size() > 2 && word[0] >= '1' && word[0] <= '4' && word[1] == ':') {
                    pad = uint32_t(word[0] - '1');
                    word.erase(0, 2);
                }
                const size_t star = word.find('*');
                const bool key = std::strchr("ABUDLRSTudlr", word[0]) != nullptr && (word.size() == 1 || star == 1);
                if (std::isdigit(static_cast<unsigned char>(word[0]))) all.push_back({0, 0, uint32_t(std::stoul(word)), ""});
                else if (key) all.push_back({word[0], star == 1 ? uint32_t(std::stoul(word.substr(2))) : 6u, 24, "", pad});
                else all.push_back({0, 0, 1, word});
            }
            return all;
        }();
        static size_t at = 0;
        static uint32_t reads = 0;
        static const uint32_t pads = [] { uint32_t most = 0; for (const Step& step : steps) most = std::max(most, step.pad); return most + 1; }();
        for (uint32_t i = 0; i < pads; ++i) {
            if (statuses[i].err == PAD_ERR_NONE) continue;
            statuses[i] = PADStatus{};
            statuses[i].err = PAD_ERR_NONE;
        }
        if (at >= steps.size()) {
            AutoDriver::MenuKeysDone();
        } else {
            const Step& step = steps[at];
            if (reads == 0 && !step.word.empty()) RT_LOGF("menu-keys", "%s: %d racers wanted\n", step.word.c_str(), LocalVs::WantedCount());
            if (reads < step.hold) {
                PADStatus& pad = statuses[step.pad];
                switch (step.key) {
                case 'A': pad.button |= PAD_BUTTON_A; break;
                case 'B': pad.button |= PAD_BUTTON_B; break;
                case 'U': pad.button |= PAD_BUTTON_UP; break;
                case 'D': pad.button |= PAD_BUTTON_DOWN; break;
                case 'L': pad.button |= PAD_BUTTON_LEFT; break;
                case 'R': pad.button |= PAD_BUTTON_RIGHT; break;
                case 'S': pad.button |= PAD_BUTTON_START; break;
                case 'T': pad.button |= PAD_TRIGGER_L; break;
                case 'u': pad.stickY = 100; break;
                case 'd': pad.stickY = -100; break;
                case 'l': pad.stickX = -100; break;
                case 'r': pad.stickX = 100; break;
                default: break;
                }
            }
            if (++reads >= step.hold + step.gap) { ++at; reads = 0; }
        }
    }
    // R26_PAD_TRACE: host-to-guest PAD sample. Do not synthesize inputs.
    // Bounded to the first 3000 reads or 24 changes to avoid per-frame logs.
    if (const char* diag = std::getenv("MKW100_R26_INPUT_DIAG"); diag && std::strcmp(diag, "1") == 0) {
        static uint32_t calls = 0, transitions = 0;
        static uint16_t prevButtons = 0xFFFFu;
        static int prevError = 999;
        const uint32_t current = ++calls;
        const PADStatus& s = statuses[0];
        const bool changed = s.button != prevButtons || s.err != prevError;
        if (current <= 3000 && (current == 1 || current % 120 == 0 || (changed && transitions < 24))) {
            const int portIndex = PADGetIndexForPort(0);
            SDL_Gamepad* device = portIndex < 0 ? nullptr : PADGetSDLGamepadForIndex(static_cast<u32>(portIndex));
            RT_LOGF("r26-input", "PADRead n=%u count=%u port0=%d sdl=%d err=%d buttons=0x%04X stick=(%d,%d) rawSouth=%d blocked=%d\n",
                    current, PADCount(), portIndex, device ? 1 : 0, int(s.err), unsigned(s.button),
                    int(s.stickX), int(s.stickY),
                    device ? int(SDL_GetGamepadButton(device, SDL_GAMEPAD_BUTTON_SOUTH)) : -1,
                    InputBindings::InputBlocked() ? 1 : 0);
        }
        if (changed) { ++transitions; prevButtons = s.button; prevError = s.err; }
    }

    // Netplay: no pausing in the race (the inputs themselves are exchanged in hle/netplay.cpp, after
    // the game turned them into driving input).
    Netplay::FilterPads(statuses);

    try {
        for (uint32_t i = 0; i < PAD_CHANMAX; ++i) {
            WritePadStatus(statusPtr + static_cast<uint32_t>(i * PadStatusContract::kGuestStatusSize),
                           statuses[i]);
        }
        GeckoCodes::NotePads(statuses);
    } catch (const Memory::AccessViolation&) {
        return 0;
    }

    return rumbleMask;
}
PPC_NATIVE_OVERRIDE(801AF44C, PAD__Read_HLE, uint32_t, (uint32_t statusPtr), (statusPtr));

extern "C" uint32_t PAD__Reset_HLE(uint32_t mask)
{
    return PADReset(mask) ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF0DC, PAD__Reset_HLE, uint32_t, (uint32_t mask), (mask));

extern "C" uint32_t PAD__Recalibrate_HLE(uint32_t mask)
{
    return PADRecalibrate(mask) ? 1u : 0u;
}
PPC_NATIVE_OVERRIDE(801AF1E4, PAD__Recalibrate_HLE, uint32_t, (uint32_t mask), (mask));

extern "C" void PAD__ControlMotor_HLE(int32_t chan, uint32_t command)
{
    if (command == PAD_MOTOR_RUMBLE && !g_rumbleEnabled.load(std::memory_order_relaxed)) {
        command = PAD_MOTOR_STOP;
    }
    PADControlMotor(chan, command);
}
PPC_NATIVE_OVERRIDE_VOID(801AF908, PAD__ControlMotor_HLE, (int32_t chan, uint32_t command), (chan, command));
