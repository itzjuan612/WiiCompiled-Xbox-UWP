#pragma once

#include "abi_bridge.h"

// hle/gx/gx_fatal_stubs.cpp includes nothing but this header and reaches
// std::fprintf / std::snprintf / std::abort through it.
#include <cstdio>
#include <cstdlib>
#include <string>

extern thread_local std::string g_layoutPanicControl;

// VI Utils
void VI_HLE_ForceRetrace(CpuContext* ctx);
void VI_HLE_PollRetrace(CpuContext* ctx);
void VI_HLE_ProcessRetracesDeferred(int maxToProcess);
void VI_HLE_WaitForNextRetracePoll();
void VI_HLE_PaceLargeRace();
inline thread_local uint32_t g_pacedDisplayQueue = 0;
// mkw100 lockstep (M1b): once enabled, VI retraces stop following the wall clock. Each frame the
// guest presents earns one retrace, paid out only when the scheduler idles (the guest is waiting
// for it), so every produced frame sees exactly one retrace however long the host took.
void VI_HLE_EnableLockstep();
bool VI_HLE_LockstepEnabled();
// Turbo (a netplay watcher catching up with a race, netplay.cpp): retraces every 1 ms instead of the
// display's period, so the game runs its frames as fast as it can produce them; off: the period again.
void VI_HLE_SetTurbo(bool on);
bool VI_HLE_TurboEnabled();
// The scheduler idle loop's retrace poll. Same as VI_HLE_PollRetrace unless lockstep is enabled.
void VI_HLE_IdlePollRetrace(CpuContext* ctx);
void VI_HLE_RetraceWhenIdle();
// Single owner of the Aurora frame presentation sequence (seal, optional pace
// to the VI retrace boundary, pre-warm the next frame). paceToRetrace is true
// for the GXCopyDisp producer path and false for retrace-context presents.
void VI_HLE_PresentFrame(bool presentedXfb, bool paceToRetrace);
// Late tick start (see late_tick_start.h): hold each tick until shortly before the retrace it waits for.
void VI_HLE_SetLateTickStart(bool enabled);
// GXDrawDone reports the drawing thread; OSSleepThread reports every guest wait.
void VI_HLE_NoteDrawThread();
void VI_HLE_NoteGuestWait();
bool VI_HLE_IsAdvancingRetrace();
void VI_HLE_SetXfbReady(uint32_t xfbAddr); // Called by GXCopyDisp to signal EFB→XFB copy
void Audio_HLE_Tick(CpuContext* ctx, uint32_t deltaMicros);
void Audio_HLE_Poll(CpuContext* ctx);
// How many 3 ms sound blocks the game has made so far.
uint32_t Audio_HLE_BlocksDelivered();
// Deferred twin of Audio_HLE_Poll for the long host waits that already service
// retraces and alarms (the VI retrace pacing loop, the Aurora frame-worker wait
// callback). Runs the AI DMA tick on an isolated register file the way
// OS_HLE_ProcessAlarmsDeferred does, so it is safe to call from the middle of an
// arbitrary translated function.
void Audio_HLE_PollDeferred();
bool OS_HLE_InterruptsEnabled() noexcept;
extern "C" void OS_HLE_ProcessAlarmsDeferred(int maxToProcess);
extern "C" void OS_HLE_BeginDeferredGuestCallbacks();
extern "C" void OS_HLE_EndDeferredGuestCallbacks();


// Defines and registers a faithful native reimplementation that REPLACES the translated function
// at a PPC address (not a stub; genuine not-yet-implemented entries live in hle/gx/gx_fatal_stubs.cpp
// and abort). The translator regex-parses these macro names to skip that address at build time, so
// renaming requires updating Translator.Cli/Program.cs, RuntimeNativeGuestEffectAnalyzer.cs,
// TranslatedBuildShardEmitter.cs and RuntimeNativeFunctionAbiProvider.cs together.

// addr_hex is the PAL address (see guest_abi/guest_region.h). The translator reads arg_list as
// the guest ABI, so the unused wrapper keeps it checked against the implementation.
#define PPC_NATIVE_OVERRIDE(addr_hex, name, ret_type, arg_list, call_list) \
    [[maybe_unused]] static ret_type native_signature_##addr_hex arg_list { return name call_list; } \
    REGISTER_NATIVE_FUNCTION(0x##addr_hex, name)

#define PPC_NATIVE_OVERRIDE_VOID(addr_hex, name, arg_list, call_list) \
    [[maybe_unused]] static void native_signature_##addr_hex arg_list { name call_list; } \
    REGISTER_NATIVE_FUNCTION(0x##addr_hex, name)
