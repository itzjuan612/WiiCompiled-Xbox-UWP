#pragma once

// mkw100: loops over all racers that do not wait for memory at each one.
//
// With hundreds of racers nothing of the last step is in the processor's cache any more, and what a loop needs of a racer lies behind
// several pointers in a row, so most of its time is waiting. The racers come in the same order every step: the loop remembers where the
// data of each one was, and asks for that of the ones a few places further on. The loops of the sound actors, the effects and the
// models do the same with lists of their own (sound_ahead.cpp, effects_ahead.cpp, model_update_ahead.cpp).
//
// Only a hint: guest memory is read and never written, and nothing else uses what is remembered. Where it is out of date (another race,
// a racer taken out of the list), that costs a little time for some steps.
//
// Tests: MKW100_TEST_ASK_AHEAD=0 leaves it out.

#include "guest_abi/flat_memory.h"
#include "guest_abi/wide_bytes.h"
#include "guest_flat_memory.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

inline bool AsksAhead() {
    static const bool on = [] {
        const char* value = std::getenv("MKW100_TEST_ASK_AHEAD");
        return !value || std::strcmp(value, "0") != 0;
    }();
    return on;
}

// For one loop on the game's thread. kLines: how many cache lines of a racer it remembers at most.
template <uint32_t kLines>
struct PlacesAhead {
#if defined(__APPLE__) && defined(__aarch64__)
    static constexpr uint32_t kLine = 128;
#else
    static constexpr uint32_t kLine = 64;
#endif
    static constexpr uint32_t kPlaces = 6, kMost = 0x10000;
    static constexpr uint32_t kAgain = 16;  // steps after which a racer's data is looked up again

    // What the work on one racer reads.
    struct Reads {
        uint32_t lines = 0, numbers = 0;
        uint32_t line[kLines] = {}, number[2] = {};  // a line: its address / kLine

        // `size` bytes at object +offset. No object: nothing.
        void Add(uint32_t object, uint32_t offset, uint32_t size = 4) {
            const uint32_t address = object + offset;
            if (object == 0) return;
            for (uint32_t at = address / kLine; at <= (address + size - 1) / kLine; ++at) {
                bool known = lines == kLines;
                for (uint32_t i = 0; i < lines && !known; ++i) known = line[i] == at;
                if (!known) line[lines++] = at;
            }
        }
        // The same for a racer's number, place or count: past 255 its value is kept outside guest memory (guest_abi/wide_bytes.h).
        void AddNumber(uint32_t object, uint32_t offset) {
            Add(object, offset);
            if (object != 0 && numbers < 2) number[numbers++] = object + offset;
        }
        // Adds object +offset and returns the pointer there. Nothing in guest memory is trusted: 0 where there is none.
        uint32_t Follow(uint32_t object, uint32_t offset) {
            const uint32_t address = object + offset;
            const uint8_t* const host = object != 0 && (address & 3) == 0 ? GuestFlat::HostPointer(address) : nullptr;
            if (host == nullptr) return 0;
            Add(object, offset);
            return uint32_t(host[0]) << 24 | uint32_t(host[1]) << 16 | uint32_t(host[2]) << 8 | host[3];
        }
    };

    std::vector<Reads> places;
    uint32_t step = 0;

    // Before the work on the racer at `place`, counted from 0 in every step.
    void Ask(uint32_t place) const {
        // Half of a racer's data at a time: a processor drops requests past what it can keep open.
        for (uint32_t half = 0; half < 2; ++half) {
            const uint32_t ahead = place + (half == 0 ? kPlaces : kPlaces / 2);
            if (ahead >= places.size()) continue;
            const Reads& next = places[ahead];
            for (uint32_t i = half; i < next.lines; i += 2) __builtin_prefetch(MKW_FLAT_GUEST_BASE + next.line[i] * kLine);
            for (uint32_t i = half; i < next.numbers; i += 2) WideBytes::Ask(next.number[i]);
        }
    }

    // After the work, when all of it is at hand: now and then look(Reads&) says anew what it read.
    template <typename F>
    void Keep(uint32_t place, F look) {
        if (place == 0) ++step;
        if (place >= kMost || !AsksAhead()) return;
        if (place < places.size() && (place + step) % kAgain != 0) return;
        if (place >= places.size()) places.resize(place + 1);
        Reads reads;
        look(reads);
        places[place] = reads;
    }
};
