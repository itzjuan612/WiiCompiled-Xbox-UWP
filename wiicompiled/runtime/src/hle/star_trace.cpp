// mkw100 tests: do karts in a star hit everyone they touch, whatever their racer number?
//
// MKW100_TEST_STAR_TRACE=1 counts, for every pair of a kart in a star and one that is not:
// - near: frames the two were within kNear units of each other, seen from outside the game's search;
// - tested: how many of those the game's kart to kart check (Kart::Collision::CheckKartCollision
//   0x8056F7F0, wrapped in teams.cpp) looked at in that frame, past its "already done" mask;
// - hits: how often the check set the star's damage (3) on the other kart;
// - immune: near frames in which Kart::Damage::SetDamage (0x805675DC) refuses any hit, because the kart
//   is hurt, blinking after a hit, in a Bullet Bill or a cannon, or respawning.
// MKW100_TEST_STAR_TRACE=<n> from 2 up also puts every n-th racer in a star (Kart::Movement::ActivateStar
// 0x80580268), first at frame 600, then every 600 frames. Counted by the star kart's number, and logged
// with every hit racer 0 took or missed. The user's 4096-racer race (22.12.2026) felt as if some CPUs'
// stars did not hit.

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "memory.h"
#include "runtime_log.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <unordered_set>
#include <vector>

namespace start_route {
bool KartPosition(uint32_t racer, float& x, float& y, float& z);  // start_route.cpp
}

namespace star_trace {

constexpr uint32_t kRacedata = 0x809BD728;     // scenario at +0x20: count (wbyte) at +0x24
constexpr uint32_t kKartManager = 0x809C18F8;  // Kart::Manager*: KartPlayer** at +0x20
constexpr float kNear = 130.0f;                // karts are about 150 wide and 200 long: touching for sure
constexpr uint32_t kStarDamage = 3;
constexpr uint32_t kLogFrames = 600;

struct Group { uint32_t first, last; uint64_t near = 0, tested = 0, immune = 0, hits = 0; };
std::array<Group, 6> g_groups{{{0, 15}, {16, 255}, {256, 1023}, {1024, 2047}, {2048, 4095}, {4096, 10239}}};
std::unordered_set<uint64_t> g_tested;  // (star, other) looked at this frame
uint32_t g_ownLogged = 0;

bool On() {
    static const bool on = std::getenv("MKW100_TEST_STAR_TRACE") != nullptr;
    return on;
}

uint32_t GiveEvery() {
    static const uint32_t every = uint32_t(std::strtoul(std::getenv("MKW100_TEST_STAR_TRACE"), nullptr, 0));
    return every >= 2 ? every : 0;
}

struct Kart {
    uint32_t racer = 0, state = 0, damage = 0, movement = 0;
    // +8 0x80000000: in a star. +0xC 0x08000000: a Bullet Bill, whose hits (damage 6) come before the star's.
    bool star() const { return (Memory::Read32(state + 8) & 0x80000000) != 0 && (Memory::Read32(state + 0xC) & 0x08000000) == 0; }
    // SetDamage's own refusals (0x80567618..0x80567768), a hit that is still running included.
    bool immune() const {
        const uint32_t f4 = Memory::Read32(state + 4), f8 = Memory::Read32(state + 8), fc = Memory::Read32(state + 0xC);
        return (f8 & 0x80000112) != 0 || (fc & 0x0A0C6100) != 0 || (f4 & 0x10) != 0 || Memory::Read32(damage + 0x1C) != 0xFFFFFFFF;
    }
};

// From a Kart::Link's pointer table: +0 settings (racer id at +0x10), +4 state, +0x28 movement, +0x2C
// damage.
bool FromPointers(uint32_t pointers, Kart& k) {
    if (!Memory::IsObjectRam(pointers)) return false;
    const uint32_t settings = Memory::Read32(pointers);
    k.state = Memory::Read32(pointers + 4);
    k.damage = Memory::Read32(pointers + 0x2C);
    k.movement = Memory::Read32(pointers + 0x28);
    if (!Memory::IsObjectRam(settings) || !Memory::IsObjectRam(k.state) || !Memory::IsObjectRam(k.damage)) return false;
    k.racer = WideBytes::Read(settings + 0x10);
    return true;
}

Group* GroupOf(uint32_t racer) {
    for (auto& g : g_groups) if (racer >= g.first && racer <= g.last) return &g;
    return nullptr;
}

uint64_t Key(uint32_t star, uint32_t other) { return uint64_t(star) << 32 | other; }

// Before and after the game's check of `collision`'s kart (+4: its pointers) against `other` (a Link).
struct Pair {
    Kart star, other;
    bool counted = false;
    uint32_t damageBefore = 0;

    Pair(uint32_t collision, uint32_t link) {
        if (!On()) return;
        Kart a, b;
        if (!FromPointers(Memory::Read32(collision + 4), a) || !FromPointers(Memory::Read32(link), b)) return;
        if (a.star() == b.star()) return;
        const uint32_t bit = (b.racer & 63) < 32 ? 1u << (b.racer & 63) : 0;
        if (Memory::Read16(a.state + 0x84) & bit) return;  // the game's mask: this racer is done
        star = a.star() ? a : b;
        other = a.star() ? b : a;
        g_tested.insert(Key(star.racer, other.racer));
        damageBefore = Memory::Read32(other.damage + 0x1C);
        counted = true;
    }
    ~Pair() {
        if (!counted || Memory::Read32(other.damage + 0x1C) != kStarDamage || damageBefore == kStarDamage) return;
        if (Group* g = GroupOf(star.racer)) ++g->hits;
        if (other.racer == 0) RT_LOGF("star-trace", "racer 0 hit by the star of racer %u\n", star.racer);
    }
};

void RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    if (!On()) return;
    const uint32_t racedata = Memory::Read32(kRacedata), manager = Memory::Read32(kKartManager);
    if (!Memory::IsObjectRam(racedata) || !Memory::IsObjectRam(manager)) return;
    const uint32_t racers = WideBytes::Read(racedata + 0x24), frame = Memory::Read32(raceinfo + 0x20);
    const uint32_t karts = Memory::Read32(manager + 0x20);
    if (racers == 0 || racers > PlayerSlots::kMaxPlayers || !Memory::IsObjectRam(karts)) return;
    std::vector<Kart> all(racers);
    std::vector<std::array<float, 3>> at(racers);
    std::vector<uint32_t> stars;
    for (uint32_t r = 0; r < racers; ++r) {
        const uint32_t kart = Memory::Read32(karts + 4 * r);
        at[r] = {1e9f, 1e9f, 1e9f};
        if (!Memory::IsObjectRam(kart) || !FromPointers(Memory::Read32(kart), all[r])) { all[r].state = 0; continue; }
        start_route::KartPosition(r, at[r][0], at[r][1], at[r][2]);
        if (all[r].star()) stars.push_back(r);
    }
    for (const uint32_t s : stars) {
        Group* g = GroupOf(s);
        for (uint32_t r = 0; g && r < racers; ++r) {
            if (r == s || all[r].state == 0) continue;
            const float dx = at[r][0] - at[s][0], dy = at[r][1] - at[s][1], dz = at[r][2] - at[s][2];
            if (dx * dx + dy * dy + dz * dz > kNear * kNear || all[r].star()) continue;
            const bool tested = g_tested.count(Key(s, r)) != 0, immune = all[r].immune();
            ++g->near;
            g->tested += tested;
            g->immune += immune;
            if (r == 0 && g_ownLogged++ < 400) {
                RT_LOGF("star-trace", "frame %u: racer %u's star %.0f units from racer 0, %s%s (damage %d)\n", frame, s,
                        std::sqrt(dx * dx + dy * dy + dz * dz), tested ? "tested" : "NOT TESTED", immune ? ", racer 0 immune" : "",
                        int(Memory::Read32(all[r].damage + 0x1C)));
            }
        }
    }
    g_tested.clear();
    if (frame % kLogFrames != 0 || frame == 0 || Memory::Read32(raceinfo + 0x28) != 2) return;
    for (uint32_t r = GiveEvery(); GiveEvery() != 0 && r < racers; r += GiveEvery()) {
        if (all[r].state == 0 || all[r].star() || !Memory::IsObjectRam(all[r].movement)) continue;
        const CpuContext saved = *ctx;
        ctx->gpr[3] = all[r].movement;
        InvokeIndirectCpu(0x80580268, ctx);
        *ctx = saved;
    }
    RT_LOGF("star-trace", "frame %u, %zu karts in a star now\n", frame, stars.size());
    for (const auto& g : g_groups) {
        if (g.near != 0) {
            RT_LOGF("star-trace", "  stars of racers %u-%u: near %llu, tested %llu, immune %llu, hits %llu\n", g.first, g.last,
                    (unsigned long long)g.near, (unsigned long long)g.tested, (unsigned long long)g.immune, (unsigned long long)g.hits);
        }
    }
}

} // namespace star_trace

namespace StarTrace {
void RaceFrame(CpuContext* ctx, uint32_t raceinfo) { star_trace::RaceFrame(ctx, raceinfo); }
void* PairBegin(uint32_t collision, uint32_t link) { return star_trace::On() ? new star_trace::Pair(collision, link) : nullptr; }
void PairEnd(void* pair) { delete static_cast<star_trace::Pair*>(pair); }
} // namespace StarTrace
