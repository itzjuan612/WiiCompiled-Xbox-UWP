// OSMessageQueue HLE.

#include <cstdint>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "abi_bridge.h"
#include "memory.h"
#include "hle_stubs.h"
#include "ppc_runtime.h"
#include "runtime_log.h"
#include "os_internal.h"
#include "local_vs.h"
#include "save_state.h"
#include "guest_abi/guest_region.h"

// ============================================================================
// OSMessageQueue HLE
// ============================================================================
extern "C" void OS__InitMessageQueue_HLE_801a72fc(CpuContext* ctx)
{
    CpuContext* cpu = ctx ? ctx : &GetPersistentCpuContext();
    const uint32_t queuePtr = cpu->gpr[3];
    const uint32_t msgArrayPtr = cpu->gpr[4];
    const uint32_t msgCount = cpu->gpr[5];

    if (queuePtr == 0) {
        return;
    }

    try {
        // Clear send/recv thread queues
        ::Memory::Write32(queuePtr + kMsgQueueSendOffset + 0u, 0);
        ::Memory::Write32(queuePtr + kMsgQueueSendOffset + 4u, 0);
        ::Memory::Write32(queuePtr + kMsgQueueRecvOffset + 0u, 0);
        ::Memory::Write32(queuePtr + kMsgQueueRecvOffset + 4u, 0);

        ::Memory::Write32(queuePtr + kMsgQueueArrayOffset, msgArrayPtr);
        ::Memory::Write32(queuePtr + kMsgQueueCountOffset, msgCount);
        ::Memory::Write32(queuePtr + kMsgQueueFirstOffset, 0);
        ::Memory::Write32(queuePtr + kMsgQueueUsedOffset, 0);
    } catch (const ::Memory::AccessViolation& e) {
        LogMemoryError(RT_TAG_OS, "OS__InitMessageQueue", e);
    }
}
REGISTER_NATIVE_FUNCTION(0x801A72FC, OS__InitMessageQueue_HLE_801a72fc);

static bool MsgQueueIsFull(uint32_t queuePtr)
{
    const uint32_t used = ::Memory::Read32(queuePtr + kMsgQueueUsedOffset);
    const uint32_t count = ::Memory::Read32(queuePtr + kMsgQueueCountOffset);
    return count != 0 && used >= count;
}

static bool MsgQueueIsEmpty(uint32_t queuePtr)
{
    const uint32_t used = ::Memory::Read32(queuePtr + kMsgQueueUsedOffset);
    return used == 0;
}

static void MsgQueueEnqueue(uint32_t queuePtr, uint32_t msg)
{
    const uint32_t arrayPtr = ::Memory::Read32(queuePtr + kMsgQueueArrayOffset);
    const uint32_t count = ::Memory::Read32(queuePtr + kMsgQueueCountOffset);
    uint32_t first = ::Memory::Read32(queuePtr + kMsgQueueFirstOffset);
    uint32_t used = ::Memory::Read32(queuePtr + kMsgQueueUsedOffset);

    if (count == 0) {
        return;
    }

    const uint32_t index = (first + used) % count;
    ::Memory::Write32(arrayPtr + index * 4u, msg);
    ::Memory::Write32(queuePtr + kMsgQueueUsedOffset, used + 1u);
}

static void MsgQueueJam(uint32_t queuePtr, uint32_t msg)
{
    const uint32_t arrayPtr = ::Memory::Read32(queuePtr + kMsgQueueArrayOffset);
    const uint32_t count = ::Memory::Read32(queuePtr + kMsgQueueCountOffset);
    uint32_t first = ::Memory::Read32(queuePtr + kMsgQueueFirstOffset);
    uint32_t used = ::Memory::Read32(queuePtr + kMsgQueueUsedOffset);

    if (count == 0) {
        return;
    }

    first = (first == 0) ? (count - 1u) : (first - 1u);
    ::Memory::Write32(arrayPtr + first * 4u, msg);
    ::Memory::Write32(queuePtr + kMsgQueueFirstOffset, first);
    ::Memory::Write32(queuePtr + kMsgQueueUsedOffset, used + 1u);
}

static uint32_t MsgQueueDequeue(uint32_t queuePtr)
{
    const uint32_t arrayPtr = ::Memory::Read32(queuePtr + kMsgQueueArrayOffset);
    const uint32_t count = ::Memory::Read32(queuePtr + kMsgQueueCountOffset);
    uint32_t first = ::Memory::Read32(queuePtr + kMsgQueueFirstOffset);
    uint32_t used = ::Memory::Read32(queuePtr + kMsgQueueUsedOffset);

    if (count == 0 || used == 0) {
        return 0;
    }

    const uint32_t msg = ::Memory::Read32(arrayPtr + first * 4u);
    first = (first + 1u) % count;
    ::Memory::Write32(queuePtr + kMsgQueueFirstOffset, first);
    ::Memory::Write32(queuePtr + kMsgQueueUsedOffset, used - 1u);
    return msg;
}

namespace {
// Shared blocking-loop body for OSSendMessage/OSJamMessage/OSReceiveMessage: with interrupts
// off, wait for the queue shape the op needs, apply it, wake the opposite queue, and return 1,
// or return 0 immediately if non-blocking. Only the predicate/action/offsets differ per caller.
template <typename Ready, typename Apply>
int32_t MsgQueueOp(CpuContext* cpu, const char* who, uint32_t queuePtr, bool block,
                   Ready ready, Apply apply, uint32_t wakeOffset, uint32_t blockOffset)
{
    const int32_t irqState = OS__DisableInterrupts_801a65ac();

    while (true) {
        try {
            if (ready(queuePtr)) {
                apply(queuePtr);
                cpu->gpr[3] = queuePtr + wakeOffset;
                OSWakeupThread_HLE_801aaaa4(cpu);
                cpu->gpr[3] = 1;
                OS__RestoreInterrupts_801a65d4(irqState);
                return 1;
            }
        } catch (const ::Memory::AccessViolation& e) {
            LogMemoryError(RT_TAG_OS, who, e);
            cpu->gpr[3] = 0;
            OS__RestoreInterrupts_801a65d4(irqState);
            return 0;
        }

        if (!block) {
            cpu->gpr[3] = 0;
            OS__RestoreInterrupts_801a65d4(irqState);
            return 0;
        }

        cpu->gpr[3] = queuePtr + blockOffset;
        OSSleepThread_HLE_801aa9b8(cpu);
    }
}
} // namespace

void RankSound_TestBeat();  // rank_sound_pitch.cpp

// The sound thread gets one beat for every 3 ms of sound (nw4r's SoundThread::AxCallbackFunc), and its queue holds four. Sequences,
// such as the jingles for a change of place, go on by one step a beat; the music is a stream and does not. In the largest races a
// whole picture's sound can be made before that thread has its turn, and beats past the fourth were thrown away: the jingles came
// out slow. Here they are owed, and the thread gets them as soon as there is space.
namespace SoundBeats {
constexpr uint32_t kMostOwed = 64;  // 192 ms; the sound catches up on 100 ms at most
uint32_t s_owed = 0;
MKW_SAVE_STATE(s_owed);

// Tests: MKW100_TEST_SOUND_BEATS=1 prints once a second how many beats were sent, lost and handled, and the blocks of sound.
struct Count {
    uint32_t sent = 0, late = 0, lost = 0, handled = 0, mostOwed = 0;
};
Count s_count;

void Print()
{
    static const bool on = std::getenv("MKW100_TEST_SOUND_BEATS") != nullptr;
    if (!on) return;
    RankSound_TestBeat();
    using Clock = std::chrono::steady_clock;
    static Clock::time_point last = Clock::now();
    static uint32_t blocks = Audio_HLE_BlocksDelivered();
    const double seconds = std::chrono::duration<double>(Clock::now() - last).count();
    if (seconds < 1.0) return;
    const uint32_t now = Audio_HLE_BlocksDelivered();
    std::printf("[sound-beats] %.3f s blocks %u sent %u queue-full %u lost %u handled %u most-owed %u large %d\n", seconds, now - blocks,
                s_count.sent, s_count.late, s_count.lost, s_count.handled, s_count.mostOwed, LocalVs::LargeField() ? 1 : 0);
    s_count = {};
    blocks = now;
    last = Clock::now();
}

bool IsSend(const CpuContext* cpu) { return cpu->lr == MKW_GADDR(800A48B0) + 0xC4u; }
bool IsReceive(const CpuContext* cpu) { return cpu->lr == MKW_GADDR(800A4AF0) + 0x28u; }

void Sent(bool taken)
{
    ++s_count.sent;
    if (!taken) {
        ++s_count.late;
        static const bool before = std::getenv("MKW100_TEST_SOUND_BEATS_LOSE") != nullptr;  // tests: as it was
        if (!before && s_owed < kMostOwed && LocalVs::LargeField()) {
            ++s_owed;
        } else {
            ++s_count.lost;
        }
        s_count.mostOwed = std::max(s_count.mostOwed, s_owed);
    }
    Print();
}

void Received(uint32_t queue)
{
    ++s_count.handled;
    if (s_owed != 0 && !MsgQueueIsFull(queue)) {
        --s_owed;
        MsgQueueEnqueue(queue, 1);  // the beat's message
    }
}
} // namespace SoundBeats

extern "C" int32_t OS__SendMessage_HLE_801a735c(CpuContext* ctx)
{
    CpuContext* cpu = ctx ? ctx : &GetPersistentCpuContext();
    const uint32_t queuePtr = cpu->gpr[3];
    const uint32_t msg = cpu->gpr[4];
    const uint32_t flags = cpu->gpr[5];
    const bool block = (flags & 1u) != 0;

    if (queuePtr == 0) {
        cpu->gpr[3] = 0;
        return 0;
    }

    const bool beat = SoundBeats::IsSend(cpu);
    // Append, then wake receivers blocked on the receive queue (offset 0x08);
    // a full queue parks this thread on the send queue.
    const int32_t taken = MsgQueueOp(
        cpu, "OS__SendMessage", queuePtr, block,
        [](uint32_t queue) { return !MsgQueueIsFull(queue); },
        [msg](uint32_t queue) { MsgQueueEnqueue(queue, msg); },
        kMsgQueueRecvOffset, kMsgQueueSendOffset);
    if (beat) SoundBeats::Sent(taken != 0);
    return taken;
}
REGISTER_NATIVE_FUNCTION(0x801A735C, OS__SendMessage_HLE_801a735c);

extern "C" int32_t OS__ReceiveMessage_HLE_801a7424(CpuContext* ctx)
{
    CpuContext* cpu = ctx ? ctx : &GetPersistentCpuContext();
    const uint32_t queuePtr = cpu->gpr[3];
    const uint32_t outMsgPtr = cpu->gpr[4];
    const uint32_t flags = cpu->gpr[5];
    const bool block = (flags & 1u) != 0;

    if (queuePtr == 0) {
        cpu->gpr[3] = 0;
        return 0;
    }

    const bool beat = SoundBeats::IsReceive(cpu);
    // Pop, then wake senders now that there is space; an empty queue parks this
    // thread on the receive queue.
    return MsgQueueOp(
        cpu, "OS__ReceiveMessage", queuePtr, block,
        [](uint32_t queue) { return !MsgQueueIsEmpty(queue); },
        [outMsgPtr, beat](uint32_t queue) {
            const uint32_t msg = MsgQueueDequeue(queue);
            if (beat) SoundBeats::Received(queue);
            if (outMsgPtr != 0) {
                ::Memory::Write32(outMsgPtr, msg);
            }
        },
        kMsgQueueSendOffset, kMsgQueueRecvOffset);
}
REGISTER_NATIVE_FUNCTION(0x801A7424, OS__ReceiveMessage_HLE_801a7424);

extern "C" int32_t OS__JamMessage_HLE_801a7500(CpuContext* ctx)
{
    CpuContext* cpu = ctx ? ctx : &GetPersistentCpuContext();
    const uint32_t queuePtr = cpu->gpr[3];
    const uint32_t msg = cpu->gpr[4];
    const uint32_t flags = cpu->gpr[5];
    const bool block = (flags & 1u) != 0;

    if (queuePtr == 0) {
        cpu->gpr[3] = 0;
        return 0;
    }

    // Prepend instead of append; otherwise identical to OSSendMessage.
    return MsgQueueOp(
        cpu, "OS__JamMessage", queuePtr, block,
        [](uint32_t queue) { return !MsgQueueIsFull(queue); },
        [msg](uint32_t queue) { MsgQueueJam(queue, msg); },
        kMsgQueueRecvOffset, kMsgQueueSendOffset);
}
REGISTER_NATIVE_FUNCTION(0x801A7500, OS__JamMessage_HLE_801a7500);
