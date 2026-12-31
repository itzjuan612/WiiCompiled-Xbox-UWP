#pragma once

#include "abi_bridge.h"

void VI_HLE_ForceRetrace(CpuContext*);
void VI_HLE_PollRetrace(CpuContext*);
void VI_HLE_IdlePollRetrace(CpuContext*);  // mkw100: lockstep retraces from the idle loop
void VI_HLE_WaitForNextRetracePoll();
bool VI_HLE_IsAdvancingRetrace();
void Audio_HLE_Poll(CpuContext*);
uint32_t Audio_HLE_BlocksDelivered();  // mkw100: how long the sound may hold up a race (os_scheduler.cpp)
bool OS_HLE_InterruptsEnabled() noexcept;

#define PPC_NATIVE_OVERRIDE_VOID(address, name, args, call)
