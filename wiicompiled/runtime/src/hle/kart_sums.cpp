// mkw100: test only. MKW100_TEST_KART_SUMS=<file>,<first race frame>,<last>: after each of the two kart loops (kart_loops.cpp) one
// checksum per kart and per object its Kart::Pointers name, so that two runs can be compared down to the first kart that differs
// (scripts/mkw100/kart_sums_diff.py). MKW100_TEST_KART_RAW=<file>,<first>,<last>: the objects themselves (kart_raw_diff.py).
#include "guest_abi/array_overflow.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {
constexpr uint32_t KartSums_Slots = 40, KartSums_Bytes = 0x100, KartSums_Movement = 10;  // 24, 25: the body's physics, 26 up: the CPU driver's

struct KartSums_Object { uint32_t at, size; };
// The driver's objects: AI controller, player, driving, route and its three points, what driving names from +0x40 on, character.
KartSums_Object KartSums_Driver(uint32_t slot, uint32_t kart) {
    const auto next = [](uint32_t at, uint32_t field) { return Memory::IsObjectRam(at) ? Memory::Read32(at + field) : 0; };
    const uint32_t ai = Memory::Read32(0x809C2BE8);
    const uint32_t controller = Memory::IsObjectRam(ai) ? Memory::Read32(ai + MKW100_IndexScaled(4 * kart, 1, 4) + 0x24) : 0;
    const uint32_t player = next(controller, 0x10), driving = next(player, 0x144), route = next(driving, 0x3C);
    switch (slot) {
        case 26: return {controller, 0x18};
        case 27: return {player, 0x160};
        case 28: return {driving, 0x98};
        case 29: return {route, 0x24};
        case 30: case 31: case 32: return {next(route, 0xC + 4 * (slot - 30)), 0x40};
        case 39: return {next(player, 0x158), 0x210};
        default: return {next(driving, 0x40 + 4 * (slot - 33)), 0x40};  // 33..38: +0x40..+0x54
    }
}
struct KartSums_File { FILE* f = nullptr; uint32_t first = 0, last = 0; };
KartSums_File KartSums_Open(const char* variable) {
    KartSums_File k;
    const char* v = std::getenv(variable);
    if (v == nullptr) return k;
    char name[260] = {};
    if (std::sscanf(v, "%259[^,],%u,%u", name, &k.first, &k.last) == 3) k.f = std::fopen(name, "wb");
    return k;
}
uint32_t KartSums_Hash(uint32_t at, uint32_t size) {
    const uint8_t* p = static_cast<const uint8_t*>(Memory::GetPointer(at, size));
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < size; i += 4) {
        uint32_t w;
        std::memcpy(&w, p + i, 4);
        w = __builtin_bswap32(w);
        if (Memory::IsObjectRam(w)) w = 1;  // addresses differ from run to run
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return uint32_t(h ^ (h >> 32));
}
}  // namespace

void KartSums_Note(uint32_t phase, uint32_t players, uint32_t count) {
    static const KartSums_File sums = KartSums_Open("MKW100_TEST_KART_SUMS"), raw = KartSums_Open("MKW100_TEST_KART_RAW");
    if (sums.f == nullptr && raw.f == nullptr) return;
    const uint32_t info = Memory::Read32(0x809BD730);
    const uint32_t frame = Memory::IsObjectRam(info) ? Memory::Read32(info + 0x20) : 0;
    const bool sum = sums.f != nullptr && frame >= sums.first && frame <= sums.last;
    const bool all = raw.f != nullptr && frame >= raw.first && frame <= raw.last;
    if (!sum && !all) return;
    static std::vector<uint32_t> row, bytes;
    row.assign({0x4B53554Du, frame, phase, count});
    bytes = row;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t pointers = Memory::Read32(Memory::Read32(players + 4 * i));
        for (uint32_t s = 0; s < KartSums_Slots; ++s) {
            const uint32_t holder = Memory::Read32(Memory::Read32(pointers + 8) + 0x90);
            const KartSums_Object driver = s >= 26 ? KartSums_Driver(s, i) : KartSums_Object{};
            const uint32_t object = s >= 26 ? driver.at : s == 24 ? holder : s == 25 ? Memory::Read32(holder + 4) : Memory::Read32(pointers + 4 * s);
            const uint32_t size = s >= 26 ? driver.size : s == KartSums_Movement ? 0x290 : s == 25 ? 0x1B0 : KartSums_Bytes;
            const bool there = Memory::IsObjectRam(object) && Memory::IsObjectRam(object + size);
            row.push_back(there ? KartSums_Hash(object, size) : 0);
            if (!all) continue;
            const size_t at = bytes.size();
            bytes.resize(at + 1 + 0x290 / 4, 0);
            bytes[at] = object;
            if (there) std::memcpy(&bytes[at + 1], Memory::GetPointer(object, size), size);
        }
    }
    if (sum) { std::fwrite(row.data(), 4, row.size(), sums.f); std::fflush(sums.f); }
    if (all) { std::fwrite(bytes.data(), 4, bytes.size(), raw.f); std::fflush(raw.f); }
}
