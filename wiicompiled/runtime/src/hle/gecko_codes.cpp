// mkw100: see gecko_codes.h. The types and their exact behaviour are the public Gecko code handler's
// (Dolphin's docs/codehandler.s), with these differences:
//   * every code starts with fresh ba/po and conditions, so one code can't upset the next;
//   * lines that change game code were built in by gecko_to_kamek.py (Skip), or pick one of the words
//     the translator compiled at that place (Hook, and plain writes at a run-time patch site:
//     RecompMod::IsRuntimePatchWord). Any other write into translated code is refused: nothing here
//     could run it. The code is then switched off, and the log says which and why;
//   * past 12 racers "is this a pointer into MEM1" also accepts MEM2 (BigGrid);
//   * an address that is not memory switches the code off too, where a console would crash.

#include "hle/gecko_codes.h"

#include "abi_bridge.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "recomp_mod_loader.h"
#include "runtime_log.h"

#include <dolphin/pad.h>

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

// The module's layout (gecko_to_kamek.py, build()).
constexpr uint32_t kModule = 0x81800000;
constexpr uint32_t kTextOffset = kModule + 16;  // ASCII hex: where the text part starts
constexpr uint32_t kMaxModule = 0x100000;

constexpr uint32_t kRegisters = 0x80001808;       // 16 registers, where some codes' own ASM expects them
constexpr uint32_t kBlocks = kRegisters + 0x40;   // 16 repeat/return blocks of two words
constexpr uint32_t kDefaultBase = 0x80000000;
constexpr uint32_t kMaxSteps = 200000;            // lines one code may run per frame

enum class Act : uint32_t { Skip = 0, Hook = 1, Call = 2 };
struct Action {
    Act act;
    uint32_t address;
    uint32_t word;
};
struct Code {
    std::string name;
    uint32_t begin = 0, end = 0;  // its lines in guest memory
    bool off = false;
};

std::vector<Code> g_codes;
std::unordered_map<uint32_t, Action> g_actions;  // by line address

struct Stop {
    std::string why;
};

[[noreturn]] void Refuse(const char* what, uint32_t address) {
    char text[128];
    std::snprintf(text, sizeof(text), "%s 0x%08X", what, address);
    throw Stop{text};
}

// Codes may use the uncached addresses of the same memory.
uint32_t Normal(uint32_t address) {
    const uint32_t top = address >> 28;
    return top == 0xC || top == 0xD ? address & ~0x40000000u : address;
}

// The runtime also maps memory at its physical addresses, from 0 up. No code can use those on a
// console, so one that gets there followed a bad pointer.
bool IsMemory(uint32_t address, uint32_t size) {
    return address >= 0x80000000u && Memory::Contains(address, size);
}

uint32_t Readable(uint32_t address, uint32_t size) {
    address = Normal(address);
    if (!IsMemory(address, size)) Refuse("reads what is not memory:", address);
    return address;
}
uint32_t Read32(uint32_t address) { return Memory::Read32(Readable(address, 4)); }
uint32_t Read16(uint32_t address) { return Memory::Read16(Readable(address, 2)); }
uint32_t Read8(uint32_t address) { return Memory::Read8(Readable(address, 1)); }

void Write(uint32_t address, uint32_t size, uint32_t value) {
    address = Normal(address);
    if (!IsMemory(address, size)) Refuse("writes to what is not memory:", address);
    if (RecompMod::IsExecutableAddress(address) || RecompMod::IsExecutableAddress(address + size - 1)) {
        if (size != 4 || (address & 3) || !RecompMod::IsRuntimePatchWord(address, value))
            Refuse("writes game code that was not built in, at", address);
    }
    if (size == 4) Memory::Write32(address, value);
    else if (size == 2) Memory::Write16(address, uint16_t(value));
    else Memory::Write8(address, uint8_t(value));
}

// More racers than the game was made for: MKW100 then keeps larger tables elsewhere.
bool BigGrid() {
    const uint32_t karts = Memory::Read32(0x809C18F8);  // Kart::Manager*, u8 player count at +0x24
    return IsMemory(karts, 0x28) && WideBytes::Read(karts + 0x24) > 12;
}

uint32_t Register(uint32_t n) { return kRegisters + 4 * (n & 15); }
uint32_t Block(uint32_t p) { return kBlocks + 8 * (p & 15); }

int HexDigit(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Reads the text part at `at`; false when it is damaged.
bool Hex(uint32_t& at, uint32_t digits, uint32_t& value) {
    if (at < kModule || at + digits > kModule + kMaxModule || !Memory::Contains(at, digits)) return false;
    value = 0;
    for (uint32_t i = 0; i < digits; ++i) {
        const int d = HexDigit(Memory::Read8(at++));
        if (d < 0) return false;
        value = value << 4 | uint32_t(d);
    }
    return true;
}

bool Load() {
    uint32_t at = kTextOffset, text = 0, sites = 0, words = 0, size = 0;
    if (!Hex(at, 8, text) || text >= kMaxModule) return false;
    at = kModule + text;
    if (!Hex(at, 8, sites) || sites > kMaxModule / 16) return false;
    at += 16 * sites;  // this and the next table are the translator's
    if (!Hex(at, 8, words) || words > kMaxModule / 8) return false;
    at += 8 * words;
    if (!Hex(at, 8, size) || size < 16 || size > kMaxModule) return false;
    // The decoded data goes into the module's BSS, after the text.
    const uint32_t data = (at + 2 * size + 3) & ~3u;
    if (!Memory::Contains(data, size)) return false;
    for (uint32_t i = 0; i < size; ++i) {
        uint32_t byte = 0;
        if (!Hex(at, 2, byte)) return false;
        Memory::Write8(data + i, uint8_t(byte));
    }
    const auto word = [&](uint32_t offset) { return Memory::Read32(data + offset); };
    const auto fits = [&](uint64_t offset, uint64_t bytes) { return offset + bytes <= size; };
    const uint32_t codes = word(0), actions = word(4), codesAt = word(8), actionsAt = word(12);
    if (!fits(codesAt, uint64_t(codes) * 16) || !fits(actionsAt, uint64_t(actions) * 16)) return false;
    for (uint32_t i = 0; i < codes; ++i) {
        const uint32_t record = codesAt + 16 * i;
        const uint32_t lines = word(record), count = word(record + 4), name = word(record + 8), length = word(record + 12);
        if (!fits(lines, uint64_t(count) * 8) || !fits(name, length)) return false;
        Code code;
        for (uint32_t c = 0; c < length; ++c) code.name += char(Memory::Read8(data + name + c));
        code.begin = data + lines;
        code.end = code.begin + 8 * count;
        g_codes.push_back(std::move(code));
    }
    for (uint32_t i = 0; i < actions; ++i) {
        const uint32_t record = actionsAt + 16 * i;
        g_actions[data + word(record)] = {Act(word(record + 4)), word(record + 8), word(record + 12)};
    }
    return true;
}

// Runs a C0 routine: guest code on the game's own stack, everything put back after it.
void Call(CpuContext* ctx, uint32_t address) {
    const CpuContext saved = *ctx;
    ctx->gpr[1] = (saved.gpr[1] - 0x100) & ~15u;
    Memory::Write32(ctx->gpr[1], saved.gpr[1]);
    InvokeIndirectCpu(address, ctx);
    *ctx = saved;
}

void Run(CpuContext* ctx, const Code& code) {
    uint32_t ba = kDefaultBase, po = kDefaultBase;
    uint32_t status = 0;  // bit 0 set: lines don't act; every condition pushes one bit
    uint32_t line = code.begin;
    for (uint32_t steps = 0; line != code.end; ++steps) {
        if (line < code.begin || line >= code.end || ((line - code.begin) & 7)) Refuse("jumps out of its own lines, to", line);
        if (steps >= kMaxSteps) Refuse("runs in circles at", line);
        const uint32_t here = line;
        const uint32_t first = Memory::Read32(line);
        const uint32_t b = Memory::Read32(line + 4);
        line += 8;
        const bool on = (status & 1) == 0;
        const uint32_t type = first >> 28 == 0xF ? first >> 24 & 0xFE : first >> 24 & 0xEE;
        const uint32_t a = first & 0x01FFFFFF;
        const uint32_t base = first & 0x10000000 ? po : ba & 0xFE000000;
        // Payload lines, skipped whether or not the line acts.
        const auto skip = [&](uint32_t lines) {
            if (lines > (code.end - line) / 8) Refuse("is cut short at", here);
            line += 8 * lines;
        };
        const auto push = [&] { status = status << 1 | (status & 1); };

        const auto found = g_actions.find(here);
        const Action* const action = found == g_actions.end() ? nullptr : &found->second;
        const bool builtIn = action && action->act == Act::Skip;

        switch (type) {
        case 0x00:
        case 0x02: {
            if (!on || builtIn) break;
            const uint32_t size = type == 0x00 ? 1 : 2;
            for (uint32_t i = 0; i <= b >> 16; ++i) Write(base + a + i * size, size, b);
            break;
        }
        case 0x04:
            if (on && !builtIn) Write((base + a) & ~3u, 4, b);
            break;
        case 0x06: {
            const uint32_t payload = line;
            if (b > code.end - line) Refuse("is cut short at", here);
            skip((b + 7) / 8);
            if (!on || builtIn) break;
            uint32_t i = 0;
            // Words where possible: a run-time patch site takes only whole ones.
            if (((base + a) & 3) == 0)
                for (; i + 4 <= b; i += 4) Write(base + a + i, 4, Memory::Read32(payload + i));
            for (; i < b; ++i) Write(base + a + i, 1, Memory::Read8(payload + i));
            break;
        }
        case 0x08: {
            const uint32_t payload = line;
            skip(1);
            if (!on || builtIn) break;
            const uint32_t shape = Memory::Read32(payload), step = Memory::Read32(payload + 4);
            const uint32_t size = shape >> 28 == 0 ? 1 : shape >> 28 == 1 ? 2 : 4;
            uint32_t address = base + a, value = b;
            for (uint32_t i = 0; i <= (shape >> 16 & 0xFFF); ++i) {
                Write(address, size, value);
                address += shape & 0xFFFF;
                value += step;
            }
            break;
        }

        // Conditions. An odd address ends the one before first.
        case 0x20: case 0x22: case 0x24: case 0x26:
        case 0x28: case 0x2A: case 0x2C: case 0x2E:
        case 0xA0: case 0xA2: case 0xA4: case 0xA6:
        case 0xA8: case 0xAA: case 0xAC: case 0xAE:
        case 0xCE: {
            if (a & 1) status >>= 1;
            const bool before = (status & 1) == 0;
            push();
            if (before) {
                bool met;
                if (type == 0xCE) {
                    const uint32_t half = base >> 16;
                    met = half >= b >> 16 && half < (b & 0xFFFF);
                    // "Is this a pointer into MEM1", asked of the game's tables: past 12 racers
                    // some of them are in MEM2, where a console never has them.
                    if (b >> 16 == 0x8000 && (b & 0xFFFF) <= 0x8180 && half >= 0x9000 && half < 0x9800)
                        met = BigGrid();
                } else {
                    uint32_t left, right;
                    if (type <= 0x26) {
                        left = Read32((base + a) & ~3u);
                        right = b;
                    } else if (type <= 0x2E) {
                        left = Read16((base + a) & ~1u) & ~(b >> 16);
                        right = b & 0xFFFF;
                    } else if (type <= 0xA6) {
                        const uint32_t n = b >> 28, m = b >> 24 & 15, mask = ~b & 0xFFFF;
                        const auto value = [&](uint32_t r) {
                            return Read16(r == 15 ? (base + a) & ~1u : Memory::Read32(Register(r)));
                        };
                        left = value(m) & mask;
                        right = value(n) & mask;
                    } else {
                        left = (a >> 4 & 0xFFFF) & ~(b >> 16);
                        right = b & 0xFFFF;
                    }
                    switch (type >> 1 & 3) {
                    case 0: met = left == right; break;
                    case 1: met = left != right; break;
                    case 2: met = left > right; break;
                    default: met = left < right; break;
                    }
                }
                if (!met) status |= 1;
            }
            if (type >= 0xA8 && type <= 0xAE) {
                // The line counts how often it was reached, in its own address field.
                const bool clear = !before || ((a & 8) && (status & 1) == 0);
                Memory::Write32(here, clear ? first & ~0x000FFFF0u
                                            : (first & ~0x000FFFF0u) | ((first + 0x10) & 0x000FFFF0u));
            }
            break;
        }

        case 0x40: case 0x42: case 0x48: case 0x4A: {
            if (!on) break;
            uint32_t value = b;
            if (a & 0x1000) value += Memory::Read32(Register(a));
            if (a & 0x10000) value += base;
            if ((type & 2) == 0) value = Read32(value);
            uint32_t& target = type < 0x48 ? ba : po;
            target = a & 0x100000 ? target + value : value;
            break;
        }
        case 0x44:
        case 0x4C:
            if (on) Write(base + b + (a & 0x1000 ? Memory::Read32(Register(a)) : 0), 4, type == 0x44 ? ba : po);
            break;
        case 0x46:
        case 0x4E:
            if (on) (type == 0x46 ? ba : po) = line + uint32_t(int32_t(int16_t(a)));
            break;

        case 0x60:
            if (!on) break;
            Memory::Write32(Block(b), line);
            Memory::Write32(Block(b) + 4, a & 0xFFFF);
            break;
        case 0x62: {
            if (!on) break;
            const uint32_t left = Memory::Read32(Block(b) + 4);
            if (left == 0) break;
            Memory::Write32(Block(b) + 4, left - 1);
            line = Memory::Read32(Block(b));
            break;
        }
        case 0x64: case 0x66: case 0x68: {
            const uint32_t when = a >> 20 & 3;  // 0: conditions met, 1: not met, 2 and 3: always
            if (when == 0 ? !on : when == 1 && on) break;
            if (type == 0x64) {
                line = Memory::Read32(Block(b));
                break;
            }
            if (type == 0x68) Memory::Write32(Block(b), line);
            line += uint32_t(int32_t(int16_t(a)) * 8);
            break;
        }

        case 0x80: {
            if (!on) break;
            uint32_t value = b;
            if (a & 0x10000) value += base;
            if (a & 0x100000) value += Memory::Read32(Register(a));
            Memory::Write32(Register(a), value);
            break;
        }
        case 0x82: {
            if (!on) break;
            const uint32_t address = a & 0x10000 ? base + b : b;
            const uint32_t size = a >> 20 & 3;
            Memory::Write32(Register(a), size == 0 ? Read8(address) : size == 1 ? Read16(address) : Read32(address));
            break;
        }
        case 0x84: {
            if (!on) break;
            uint32_t address = a & 0x10000 ? base + b : b;
            const uint32_t sizeCode = a >> 20 & 3, size = sizeCode == 0 ? 1 : sizeCode == 1 ? 2 : 4;
            const uint32_t value = Memory::Read32(Register(a));
            for (uint32_t i = 0; i <= (a >> 4 & 0xFFF); ++i, address += size) Write(address, size, value);
            break;
        }
        case 0x86:
        case 0x88: {
            if (!on) break;
            // The first value is rN or [rN], and the result goes back there; the second the line's
            // own word, or [word (+ba/po)] (86), or rM or [rM] (88).
            uint32_t target = Register(a);
            if (a & 0x10000) target = Read32(target);
            const uint32_t left = Read32(target);
            uint32_t right = type == 0x86 ? b : Memory::Read32(Register(b));
            if (a & 0x20000) right = Read32(type == 0x86 ? base + right : right);
            uint32_t result;
            switch (a >> 20 & 15) {
            case 0: result = right + left; break;
            case 1: result = right * left; break;
            case 2: result = right | left; break;
            case 3: result = right & left; break;
            case 4: result = right ^ left; break;
            case 5: result = left & 32 ? 0 : right << (left & 31); break;
            case 6: result = left & 32 ? 0 : right >> (left & 31); break;
            case 7: result = std::rotl(right, int(left & 31)); break;
            case 8: result = uint32_t(int32_t(right) >> (left & 32 ? 31 : left & 31)); break;
            case 9: result = std::bit_cast<uint32_t>(std::bit_cast<float>(right) + std::bit_cast<float>(left)); break;
            case 10: result = std::bit_cast<uint32_t>(std::bit_cast<float>(right) * std::bit_cast<float>(left)); break;
            default: result = left; break;
            }
            Write(target, 4, result);
            break;
        }
        case 0x8A:
        case 0x8C: {
            if (!on) break;
            const auto value = [&](uint32_t r) { return r == 15 ? base : Memory::Read32(Register(r)); };
            uint32_t from = value(a >> 4 & 15), to = value(a & 15);
            (type == 0x8A ? to : from) += b;
            for (uint32_t i = 0; i < (a >> 8 & 0xFFFF); ++i) Write(to + i, 1, Read8(from + i));
            break;
        }

        case 0xC0:
            skip(b);
            if (!on) break;
            if (!action || action->act != Act::Call) Refuse("has a routine that was not built in, at", here);
            Call(ctx, action->address);
            break;
        case 0xC2: case 0xC4: case 0xC6:
            if (type != 0xC6) skip(b);
            if (!on || builtIn) break;
            if (!action || action->act != Act::Hook) Refuse("has a hook that was not built in, at", here);
            Write(action->address, 4, action->word);
            break;
        case 0xCC: {
            // Flips each time the conditions around it become met; the state stays in the line.
            uint32_t state = b;
            if ((state >> 1 & 1) == (status & 1)) {
                state = ((state & ~2u) | (status & 1) << 1) ^ 2;
                if (state & 2) state ^= 1;
                Memory::Write32(here + 4, state);
            }
            status = (status & ~1u) | (state & 1);
            break;
        }

        case 0xE0:
        case 0xE2:
            if (type == 0xE0) status = 0;
            else {
                status >>= a & 31;
                if ((status & 2) == 0) status ^= a >> 20 & 1;
            }
            if (b >> 16) ba = b & 0xFFFF0000;
            if (b & 0xFFFF) po = b << 16;
            break;
        case 0xF0: return;
        case 0xF6:
            // Searched when the game was built (gecko_to_kamek.py, resolve): b is where it was found.
            if ((first & 0x300) != 0x300) Refuse("has a search that was not worked out, at", here);
            skip(a & 0xFF);
            push();
            if (on) po = b;
            break;
        default: Refuse("has a line of an unknown type, at", here);
        }
    }
}

// DIAG MKW100_TEST_GECKO_DUMP=ADDRESS[>OFFSET...]:WORDS (hex, words decimal; ">" follows the pointer
// there): logs these words every 10 s of game frames, at most 60 times. Several, split by commas.
// scripts/mkw100/check_gecko_run.py compares them with what the test codes should do.
void TestDump() {
    static const char* const text = std::getenv("MKW100_TEST_GECKO_DUMP");
    static uint32_t frame = 0, dumps = 0;
    if (!text || ++frame % 600 != 0 || dumps >= 60) return;
    ++dumps;
    for (const char* at = text; *at;) {
        char* end = nullptr;
        uint32_t address = uint32_t(std::strtoul(at, &end, 16));
        while (*end == '>' && IsMemory(address, 4))
            address = Memory::Read32(address) + uint32_t(std::strtoul(end + 1, &end, 16));
        if (*end != ':') {
            RT_LOGF("gecko", "test: no memory on the way at 0x%08X\n", address);
            end += std::strcspn(end, ":,");
        }
        const uint32_t words = *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 10)) : 0;
        if (words != 0 && words <= 64 && IsMemory(address, words * 4)) {
            std::string line;
            for (uint32_t i = 0; i < words; ++i) {
                char word[12];
                std::snprintf(word, sizeof(word), " %08X", Memory::Read32(address + 4 * i));
                line += word;
            }
            RT_LOGF("gecko", "test %08X:%s\n", address, line.c_str());
        }
        if (*end != ',') break;
        at = end + 1;
    }
}

} // namespace

void GeckoCodes::NotePads(const PADStatus* statuses) {
    static const bool present = RecompMod::HasGeckoCodes();
    if (!present) return;
    // As the serial interface delivers it: buttons with the 0x80 bit that is always set, then the
    // sticks and triggers as unsigned bytes (sticks at rest are 0x80).
    constexpr uint32_t kBuffer = 0x80348200, kStride = 12;
    // DIAG MKW100_TEST_GECKO_PAD=BUTTONS (hex): the codes, not the game, see these held on port 1.
    static const char* const test = std::getenv("MKW100_TEST_GECKO_PAD");
    static const uint32_t held = test ? uint32_t(std::strtoul(test, nullptr, 16)) : 0;
    for (uint32_t i = 0; i < PAD_CHANMAX; ++i) {
        const PADStatus& pad = statuses[i];
        const uint32_t at = kBuffer + i * kStride;
        const uint32_t extra = i == 0 ? held : 0;
        const bool here = pad.err == PAD_ERR_NONE || extra;
        const auto stick = [here](int8_t v) { return uint8_t(here ? int(v) + 128 : 0); };
        Memory::Write16(at, here ? uint16_t(((pad.button | extra) & 0x1F7F) | 0x80) : uint16_t(0));
        Memory::Write8(at + 2, stick(pad.stickX));
        Memory::Write8(at + 3, stick(pad.stickY));
        Memory::Write8(at + 4, stick(pad.substickX));
        Memory::Write8(at + 5, stick(pad.substickY));
        Memory::Write8(at + 6, here ? pad.triggerL : uint8_t(0));
        Memory::Write8(at + 7, here ? pad.triggerR : uint8_t(0));
    }
}

void GeckoCodes::Frame(CpuContext* ctx) {
    static const bool present = RecompMod::HasGeckoCodes();
    if (!present) return;
    static const bool loaded = [] {
        if (Load()) {
            RT_LOGF("gecko", "%zu code(s) from your own lists are on; online play is off\n", g_codes.size());
            for (const Code& code : g_codes) RT_LOGF("gecko", "on: %s\n", code.name.c_str());
            return true;
        }
        g_codes.clear();
        RT_LOGF("gecko", "WARNING: the built-in code lists are damaged; codes that run every frame are off\n");
        return false;
    }();
    if (!loaded) return;
    for (Code& code : g_codes) {
        if (code.off) continue;
        try {
            Run(ctx, code);
        } catch (const Stop& stop) {
            code.off = true;
            RT_LOGF("gecko", "switched off: %s: it %s\n", code.name.c_str(), stop.why.c_str());
        }
    }
    TestDump();
}
