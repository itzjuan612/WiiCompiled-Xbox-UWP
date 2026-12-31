// mkw100 racers-1024: where every racer is all through a race (tests).
//
// MKW100_TEST_POSITIONS=<every> writes a sample of all racers every that many race frames to
// MKW100_TEST_POSITIONS_FILE (positions.bin in the working folder without it), for finding out where
// a big field gets stuck: a minute into the first full race of 10240, nearly all of them stood in one
// place (23.12.2026). The file is a row of samples, little-endian: four u32 ("POS1", race frame,
// stage, racers), then one Record per racer.

#include "start_route.h"

#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace position_trace {

struct Record {
    float x, y, z;               // Kart::Physics +0x68
    float speed, limit;          // Kart::Movement +0x20, and the CPU driver's limit at +0x1C
    float completion;            // RaceinfoPlayer +0xC: laps
    float targetX, targetZ;      // where its CPU drives to (route tracker +0x14)
    uint16_t place, flags;       // flags: 1 finished, 2 on the ground, 4 waits for a respawn
    uint8_t point, state;        // route point ahead; AI::Player's state: 0 before GO, 1 CPU, 2 player,
    uint8_t lap, pad;            // 3 ghost, 4 after the race, 5 after a battle; 0xFF unknown
};
static_assert(sizeof(Record) == 40);

uint32_t Object(uint32_t address) {
    const uint32_t object = Memory::Read32(address);
    return Memory::IsObjectRam(object) ? object : 0;
}

void Fill(uint32_t kart, uint32_t player, Record& r) {
    r = {};
    r.state = r.point = 0xFF;
    if (Memory::IsObjectRam(player)) {
        r.completion = Memory::ReadFloat32(player + 0xC);
        r.place = uint16_t(WideBytes::Read(player + 0x20));
        r.lap = Memory::Read8(player + 0x25);
        if (Memory::Read32(player + 0x38) & 2) r.flags |= 1;
    }
    const uint32_t pointers = Memory::IsObjectRam(kart) ? Object(kart) : 0;
    if (pointers == 0) return;
    if (const uint32_t body = Object(pointers + 8)) {
        if (const uint32_t holder = Object(body + 0x90)) {
            if (const uint32_t physics = Object(holder + 4)) {
                r.x = Memory::ReadFloat32(physics + 0x68);
                r.y = Memory::ReadFloat32(physics + 0x6C);
                r.z = Memory::ReadFloat32(physics + 0x70);
            }
        }
    }
    if (const uint32_t state = Object(pointers + 4)) {
        const uint32_t flags = Memory::Read32(state + 4);
        if (flags & 0x40000) r.flags |= 2;
        if (flags & 0x10) r.flags |= 4;
    }
    if (const uint32_t movement = Object(pointers + 0x28)) {
        r.speed = Memory::ReadFloat32(movement + 0x20);
        r.limit = Memory::ReadFloat32(movement + 0x1C);
    }
    const uint32_t controller = Object(pointers + 0x38), ai = controller ? Object(controller + 0x10) : 0;
    if (ai == 0) return;
    const uint32_t action = Memory::Read32(ai) - ai - 0x38;
    if (action % 0x2C == 0 && action / 0x2C < 6) r.state = uint8_t(action / 0x2C);
    const uint32_t driving = Object(ai + 0x144), holder = driving ? Object(driving + 0x3C) : 0;
    if (const uint32_t tracker = holder ? Object(holder + 0x14) : 0) {
        r.point = Memory::Read8(tracker + 8);
        r.targetX = Memory::ReadFloat32(tracker + 0x14);
        r.targetZ = Memory::ReadFloat32(tracker + 0x1C);
    }
}

// MKW100_TEST_FINISH_TRACE=<racer>: one line a race frame about that racer's kart, from its finish on
// (its buttons, what the CPU driver wants and what the kart does), 200 lines.
void FinishLine(uint32_t frame, uint32_t kart, uint32_t player) {
    static uint32_t lines = 0;
    if (lines >= 200 || !Memory::IsObjectRam(player)) return;
    static char before[512] = {};
    const uint32_t pointers = Memory::IsObjectRam(kart) ? Object(kart) : 0;
    const uint32_t state = pointers ? Object(pointers + 4) : 0, movement = pointers ? Object(pointers + 0x28) : 0;
    const uint32_t controller = pointers ? Object(pointers + 0x38) : 0, ai = controller ? Object(controller + 0x10) : 0;
    const uint32_t holder = Object(player + 0x48), inputs = ai ? Object(ai + 0x140) : 0;
    const uint32_t pad = holder ? Object(holder + 4) : 0;
    if (!state || !movement || !ai || !holder || !inputs) return;
    char line[512];
    std::snprintf(line, sizeof line,
                  "frame %u flags %x | state %08x %08x %08x %08x %08x | speed %.2f soft %.2f limit %.2f base %.2f +24 %.3f +28 %.3f +30 %.3f | "
                  "holder %08x buttons %04x stick %.2f pad %08x %04x | ai %04x %.2f action %u flags %08x | race mode %u type %u flags %x\n",
                  frame, Memory::Read32(player + 0x38), Memory::Read32(state + 4), Memory::Read32(state + 8), Memory::Read32(state + 0xC),
                  Memory::Read32(state + 0x10), Memory::Read32(state + 0x14), Memory::ReadFloat32(movement + 0x20),
                  Memory::ReadFloat32(movement + 0x18), Memory::ReadFloat32(movement + 0x1C), Memory::ReadFloat32(movement + 0x14),
                  Memory::ReadFloat32(movement + 0x24), Memory::ReadFloat32(movement + 0x28), Memory::ReadFloat32(movement + 0x30), holder,
                  Memory::Read16(holder + 0x2C), Memory::ReadFloat32(holder + 0x30), pad, pad ? Memory::Read16(pad + 0x94) : 0,
                  Memory::Read16(inputs + 0xC), Memory::ReadFloat32(inputs + 0x10), (Memory::Read32(ai) - ai - 0x38) / 0x2C, Memory::Read32(ai + 0x160),
                  Memory::Read32(Memory::Read32(0x809BD728) + 0xB70), Memory::Read32(Memory::Read32(0x809BD728) + 0xB74),
                  Memory::Read32(Memory::Read32(0x809BD728) + 0xB90));
    if (Memory::Read32(player + 0x38) & 2) {
        if (lines == 0) RT_LOGF("finish", "before: %s", before);
        RT_LOGF("finish", "%s", line);
        ++lines;
    } else {
        std::snprintf(before, sizeof before, "%s", line);
    }
}

} // namespace position_trace

void PositionTrace::RaceFrame(uint32_t raceinfo) {
    static const int watched = [] { const char* e = std::getenv("MKW100_TEST_FINISH_TRACE"); return e ? std::atoi(e) : -1; }();
    if (watched >= 0 && Memory::Read32(raceinfo + 0x28) >= 2) {
        const uint32_t manager = Memory::Read32(0x809C18F8), karts = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x20) : 0;
        const uint32_t players = Memory::Read32(raceinfo + 0xC);
        if (Memory::IsObjectRam(karts) && Memory::IsObjectRam(players))
            position_trace::FinishLine(Memory::Read32(raceinfo + 0x20), Memory::Read32(karts + 4 * watched), Memory::Read32(players + 4 * watched));
    }
    static const uint32_t every = [] { const char* e = std::getenv("MKW100_TEST_POSITIONS"); return e ? uint32_t(std::atoi(e)) : 0u; }();
    if (every == 0) return;
    const uint32_t frame = Memory::Read32(raceinfo + 0x20), stage = Memory::Read32(raceinfo + 0x28);
    static uint32_t lastFrame = ~0u;
    if (stage == 0 || frame % every != 0 || frame == lastFrame) return;
    lastFrame = frame;
    static std::FILE* const file = [] { const char* f = std::getenv("MKW100_TEST_POSITIONS_FILE"); return std::fopen(f ? f : "positions.bin", "wb"); }();
    const uint32_t racedata = Memory::Read32(0x809BD728), manager = Memory::Read32(0x809C18F8);
    if (!file || !Memory::IsObjectRam(racedata) || !Memory::IsObjectRam(manager)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24);
    const uint32_t karts = Memory::Read32(manager + 0x20), players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(karts) || !Memory::IsObjectRam(players)) return;
    static std::vector<position_trace::Record> sample;
    sample.resize(racers);
    for (uint32_t r = 0; r < racers; ++r) position_trace::Fill(Memory::Read32(karts + 4 * r), Memory::Read32(players + 4 * r), sample[r]);
    const uint32_t head[4] = {0x31534F50, frame, stage, racers};
    std::fwrite(head, sizeof head, 1, file);
    std::fwrite(sample.data(), sizeof(position_trace::Record), racers, file);
    std::fflush(file);
    static bool logged = false;
    if (!logged) RT_LOGF("positions", "%u racers every %u race frames\n", racers, every);
    logged = true;
}
