// mkw100: see knockout.h.
//
// A racer who goes out gets the time of that moment as its finish time and the finished bit, as Retro Rewind does it in its knockout
// modes (rr_ko_modes.cpp), and its kart vanishes the way the game lets a racer vanish who left an online race: it shrinks
// (0x805813E8, part of the kart's update), then the game hides it and sets 0x80000 in its state. From then on the kart is not
// calculated any more (Kart::Player::UpdateKartSub and Update2 below, its items in item_cycler.cpp, its sounds in far_cpu.cpp, bumps
// in teams.cpp's check by far_pairs.cpp). Driving and bumping are most of the work of a big race, so it runs faster with every
// knockout.
//
// So that nobody takes it for a fault, those who go are thrown into the air first, as by a Bob-omb, and shrink up there; for three
// seconds the line at the top says how many went. The recorder puts the texts on its videos too.
//
// Places: whoever goes out is behind everybody still in and ahead of those who went before (race_positions.cpp). The last knockout
// ends the race: those who are left finish in the order they are in. Somebody who drives all laps finishes as in any race, which
// ends it by the game's own rules: with enough laps the knockout decides.
//
// Lap KO (chaos.h: knockout_lap, knockout_lap_racers): the same at the end of each lap. Lap r is over once all but those who go out
// have driven it, so whoever comes over the line last is out, as in Retro Rewind's (rr_ko_modes.cpp). In a big field the leader can be
// at the end of the next lap before that: then those in the last places go at once, or the race would end with rounds to spare. The
// race gets the laps this takes (Knockout::Laps, race_laps.cpp), so the first to drive them all has won and ends the race. With the
// knockout every so many seconds, falls or hits as well, everything counts together; without a number of its own the lap knockout
// spreads whoever is left over the laps that are left.

#include "hle/knockout.h"
#include "hle/race_display.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/chaos.h"
#include "hle/custom_messages.h"
#include "hle/race_moments.h"
#include "hle/race_studio.h"
#include "kart_workers.h"
#include "local_vs.h"
#include "memory.h"
#include "race_recorder.h"
#include "runtime_log.h"
#include "runtime_product.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kKnockoutRacedata = 0x809BD728;  // Racedata*: racers +0x24, the race's mode +0xB70 (0 Grand Prix, 1 VS)
constexpr uint32_t kKnockoutKarts = 0x809C18F8;     // Kart::Manager*: array of karts +0x20
constexpr uint32_t kKnockoutVanish = 0x805813A4;    // Kart::Movement, 1
constexpr uint32_t kKnockoutVisible = 0x80590A8C;   // Kart::Link::ToggleKartVisible(link, on)
constexpr uint32_t kKnockoutHidden = 0x80000;       // kart state +0xC: it has vanished
constexpr uint32_t kKnockoutBill = 0x08000000;     // the same word: in a Bullet Bill
constexpr uint32_t kKnockoutDamage = 0x805675DC;    // Kart::Damage::SetDamage(damage, kind, -, 1: also when mega, kind it became*, -)
constexpr uint32_t kKnockoutThrown = 7;            // the kind of an explosion
constexpr uint32_t kKnockoutWholeField = 1u << 10 | 1u << 11;  // the kinds of lightning and POW
constexpr uint32_t kKnockoutFlight = 45;           // race frames in the air before it shrinks
constexpr uint32_t kKnockoutBanner = 180;          // race frames the banner stays
constexpr uint32_t kKnockoutPatience = 300;         // race frames to vanish in; then it is hidden at once
// Standing still (chaos.h: knockout_still): no further than this from one spot, so rolling to and fro does not help. A kart is about 200
// long and does 80 a frame. Hardly any computer racer stands that still for 10 seconds, start jams of 10,240 included: none to two of a
// field in 18 recorded races (30.12.2026).
constexpr float kKnockoutSpot = 300.0f;
constexpr uint32_t kKnockoutStillEvery = 10;       // race frames between two looks at a racer
// A player who presses neither accelerate nor brake (Kart::Status +0x4, bits 1 and 2) stands still too while the field pushes the kart
// along or a slope lets it roll: 300 units come together in 10 seconds that way, and the time began anew each time. Time in which the
// kart goes faster than this between two looks does not count (a cannon, a Bullet Bill, thrown). For computer racers the distance alone counts, as before.
constexpr float kKnockoutPushed = 300.0f;
constexpr uint32_t kKnockoutPedals = 3;
constexpr uint32_t kKnockoutStillWarning = 5;      // seconds of countdown for a player
constexpr uint32_t kKnockoutPlayersOutWait = 300;  // race frames from the last player's "OUT!" to the end of the race (knockout_players)

struct KnockoutLeaving { uint32_t racer, since; bool shrinks; };
struct KnockoutRace {
    uint32_t raceinfo = 0, frame = 0, next = 0;
    uint32_t order = 0;  // how many went out
    uint32_t bannerUntil = 0;
    uint32_t lap = 1;    // Lap KO: the lap whose end knocks out next
    uint32_t endsAt = 0;  // no player is left: the race frame it ends at (knockout_players), 0: somebody is
    bool over = false;
    std::vector<KnockoutLeaving> leaving;
    MKW_SAVE_STATE_FIELDS(raceinfo, frame, next, order, bannerUntil, lap, endsAt, over, leaving)
};
KnockoutRace g_knockout;
// Lap KO in this race, set when it is set up. racers: how many go out at each lap line, 0: as many as it takes for these laps.
struct KnockoutPlan { uint32_t laps = 0, racers = 0; };
KnockoutPlan g_knockoutPlan;
MKW_SAVE_STATE(g_knockoutPlan);
constexpr uint32_t kKnockoutMostLaps = 99;         // the lap counter's most (race_laps.cpp)
struct KnockoutSpot { float x, y, z; uint32_t since; };  // where a racer has been since that race frame; 0: not looked at yet
std::array<KnockoutSpot, PlayerSlots::kMaxPlayers> g_knockoutSpot{};
bool g_knockoutSpots = false;
std::array<uint8_t, 4> g_knockoutWarn{};  // for the players on this screen: seconds left, 0 no warning
std::array<uint8_t, 4> g_knockoutPressed{};  // they pressed one of the pedals since the last look
MKW_SAVE_STATE(g_knockoutSpot, g_knockoutSpots, g_knockoutWarn, g_knockoutPressed);
// By racer. Written between two updates of the karts, read during them.
std::array<uint32_t, PlayerSlots::kMaxPlayers> g_knockoutOrder{};  // 0: still in, else the how-manieth to go out
std::array<uint8_t, PlayerSlots::kMaxPlayers> g_knockoutGone{};
bool g_knockoutAny = false, g_knockoutAnyGone = false;
std::array<std::atomic<uint8_t>, PlayerSlots::kMaxPlayers> g_knockoutHit{};  // this step; the karts may run on several threads
std::atomic<bool> g_knockoutAnyHit{false};
MKW_SAVE_STATE(g_knockout, g_knockoutOrder, g_knockoutGone, g_knockoutAny, g_knockoutAnyGone, g_knockoutHit, g_knockoutAnyHit);

// For the text on the screen.
uint32_t g_knockoutLeft = 0;     // racers still in, 0: no text
uint32_t g_knockoutNext = 0;     // of them go next
uint32_t g_knockoutNextLap = 0;  // and of them at the end of this lap
bool g_knockoutDanger = false;   // the player is one of them
std::mutex g_knockoutTextMutex;
VideoCaption::Text g_knockoutText;  // read by the thread that draws
MKW_SAVE_STATE(g_knockoutLeft, g_knockoutNext, g_knockoutNextLap, g_knockoutDanger, g_knockoutText);
std::atomic<uint32_t> g_knockoutShown{0};    // counts up while the race runs

void KnockoutShow(const VideoCaption::Text& text);

void KnockoutReset() {
    if (g_knockoutAny) {
        g_knockoutOrder.fill(0);
        g_knockoutGone.fill(0);
    }
    g_knockoutAny = g_knockoutAnyGone = false;
    if (g_knockoutSpots) g_knockoutSpot.fill({});
    g_knockoutSpots = false;
    g_knockoutWarn.fill(0);
    g_knockoutPressed.fill(0);
    for (auto& hit : g_knockoutHit) hit.store(0, std::memory_order_relaxed);
    g_knockoutAnyHit = false;
    g_knockout = KnockoutRace{};
    if (g_knockoutLeft != 0) KnockoutShow({});
    g_knockoutLeft = 0;
}

// 9000 as 9,000.
std::string KnockoutNumber(uint32_t number) {
    std::string text = std::to_string(number);
    for (size_t at = text.size(); at > 3; at -= 3) text.insert(at - 3, ",");
    return text;
}

void KnockoutShow(const VideoCaption::Text& text) {
    RaceRecorder::Caption(text);
    std::lock_guard lock(g_knockoutTextMutex);
    if (!(g_knockoutText == text)) g_knockoutText = text;
}

std::string g_knockoutBanner, g_knockoutBelow;
MKW_SAVE_STATE(g_knockoutBanner, g_knockoutBelow);

uint32_t KnockoutKart(uint32_t racer) {  // its Kart::Pointers
    const uint32_t manager = Memory::Read32(kKnockoutKarts);
    const uint32_t karts = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    const uint32_t kart = Memory::IsObjectRam(karts) ? Memory::Read32(karts + 4 * racer) : 0;
    const uint32_t pointers = Memory::IsObjectRam(kart) ? Memory::Read32(kart) : 0;
    return Memory::IsObjectRam(pointers) ? pointers : 0;
}

void KnockoutCall(CpuContext* ctx, uint32_t function, uint32_t r3, uint32_t r4, uint32_t r6 = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = r3;
    ctx->gpr[4] = r4;
    ctx->gpr[5] = 0;
    ctx->gpr[6] = r6;
    ctx->gpr[7] = ctx->gpr[8] = 0;
    InvokeIndirectCpu(function, ctx);
    *ctx = saved;
}

struct KnockoutRacer { uint32_t place, id, player; };
// Those still in, the leader first.
std::vector<KnockoutRacer> KnockoutField(uint32_t raceinfo, uint32_t racers) {
    std::vector<KnockoutRacer> field;
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(players)) return field;
    for (uint32_t id = 0; id < racers; ++id) {
        const uint32_t player = Memory::Read32(players + 4 * id);
        if (Memory::IsObjectRam(player) && (Memory::Read32(player + 0x38) & 2) == 0) field.push_back({WideBytes::Read(player + 0x20), id, player});
    }
    std::sort(field.begin(), field.end(), [](const KnockoutRacer& a, const KnockoutRacer& b) { return a.place < b.place; });
    return field;
}

uint32_t KnockoutLocals() { return std::clamp<uint32_t>(LocalVs::LocalPlayers(), 1, 4); }  // the players on this screen: the first racers

// "You fell off and are out", in split screen "Player 2 fell off and is out".
std::string KnockoutWho(uint32_t racer, const char* you, const char* they) {
    return KnockoutLocals() < 2 ? std::string("You ") + you : "Player " + std::to_string(racer + 1) + " " + they;
}

// How many go at once: the option, or a tenth of the field, which makes ten rounds; all but one if that is what it comes to.
uint32_t KnockoutAmount(uint32_t left, uint32_t racers) {
    const uint32_t set = uint32_t(Chaos::Value(Chaos::kKnockoutRacers));
    return left < 2 ? 0 : std::min(set != 0 ? set : (racers + 9) / 10, left - 1);
}

// The same at the end of this lap.
uint32_t KnockoutLapAmount(uint32_t left) {
    if (g_knockoutPlan.laps == 0 || left < 2) return 0;
    if (g_knockoutPlan.racers != 0) return std::min(g_knockoutPlan.racers, left - 1);
    const uint32_t rounds = g_knockoutPlan.laps > g_knockout.lap ? g_knockoutPlan.laps - g_knockout.lap + 1 : 1;
    return (left - 1 + rounds - 1) / rounds;
}

void KnockoutOut(CpuContext* ctx, const KnockoutRacer& racer, uint32_t ms, uint32_t frame) {
    if (const uint32_t timer = Memory::Read32(racer.player + 0x40); Memory::IsObjectRam(timer)) {
        Memory::Write16(timer + 4, uint16_t(std::min(ms / 60000, 99u)));
        Memory::Write8(timer + 6, uint8_t(ms / 1000 % 60));
        Memory::Write16(timer + 8, uint16_t(ms % 1000));
        Memory::Write8(timer + 0xA, 1);
    }
    Memory::Write32(racer.player + 0x38, Memory::Read32(racer.player + 0x38) | 0x22);  // finished, vanished
    g_knockoutOrder[racer.id] = ++g_knockout.order;
    g_knockoutAny = true;
    const uint32_t pointers = KnockoutKart(racer.id);
    const uint32_t damage = pointers != 0 ? Memory::Read32(pointers + 0x2C) : 0;
    if (!Memory::IsObjectRam(damage) || !Memory::IsObjectRam(Memory::Read32(pointers + 0x28))) return;
    KnockoutCall(ctx, kKnockoutDamage, damage, kKnockoutThrown, 1);  // refused by those in a star, a bullet or Lakitu's hands: they only shrink
    g_knockout.leaving.push_back({racer.id, frame, false});
}

// The karts on their way out: which of them are gone by now.
void KnockoutLeave(CpuContext* ctx, uint32_t frame) {
    std::erase_if(g_knockout.leaving, [&](KnockoutLeaving& one) {
        const uint32_t pointers = KnockoutKart(one.racer);
        const uint32_t state = pointers != 0 ? Memory::Read32(pointers + 4) : 0;
        if (!Memory::IsObjectRam(state)) return true;
        if (!one.shrinks) {
            if (frame - one.since < kKnockoutFlight) return false;
            one = {one.racer, frame, true};
            KnockoutCall(ctx, kKnockoutVanish, Memory::Read32(pointers + 0x28), 1);
        }
        if ((Memory::Read32(state + 0xC) & kKnockoutHidden) == 0) {
            if (frame - one.since < kKnockoutPatience) return false;
            KnockoutCall(ctx, kKnockoutVisible, Memory::Read32(pointers + 0x28), 0);
            Memory::Write32(state + 0xC, (Memory::Read32(state + 0xC) & ~0x40000u) | kKnockoutHidden);
        }
        // Out in a Bullet Bill: nothing of the kart is calculated any more, so it would stay in it, and the boxes give nobody one while any
        // kart is (Item::SlotData::DecideItem, 0x807BB7F8).
        Memory::Write32(state + 0xC, Memory::Read32(state + 0xC) & ~kKnockoutBill);
        g_knockoutGone[one.racer] = 1;
        g_knockoutAnyGone = true;
        return true;
    });
}

uint32_t KnockoutClock(uint32_t raceinfo) {  // Raceinfo's timer manager, its first timer, in ms
    const uint32_t clock = Memory::Read32(raceinfo + 0x14);
    return !Memory::IsObjectRam(clock) ? 0 : Memory::Read16(clock + 8) * 60000u + Memory::Read8(clock + 0xA) * 1000u + Memory::Read16(clock + 0xC);
}

// The racer who drove all laps first, -1: nobody yet. Knocked out racers have the finished bit too.
int64_t KnockoutFinisher(uint32_t raceinfo, uint32_t racers) {
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    int64_t first = -1;
    uint32_t best = 0;
    for (uint32_t id = 0; Memory::IsObjectRam(players) && id < racers; ++id) {
        const uint32_t player = Memory::Read32(players + 4 * id);
        if (g_knockoutOrder[id] != 0 || !Memory::IsObjectRam(player) || (Memory::Read32(player + 0x38) & 2) == 0) continue;
        if (const uint32_t place = WideBytes::Read(player + 0x20); first < 0 || place < best) { first = id; best = place; }
    }
    return first;
}

// Only `last` is still driving, and somebody has driven all laps: that one has won, the race is over.
void KnockoutAfterFinish(CpuContext* ctx, uint32_t frame, uint32_t ms, uint32_t last, int64_t winner) {
    g_knockout.over = true;
    RT_LOGF("knockout", "race frame %u: only racer %u still drives, racer %d had finished first, ending the race\n", frame, last, int(winner));
    RaceMoments::Add(last >= KnockoutLocals() ? "Only one is still driving: the race is over" : KnockoutWho(last, "are the only one still driving: the race is over", "is the only one still driving: the race is over"));
    LocalVs::FinishRace(ctx, ms);
}

// The last ones go out. lap: at the end of a lap, else because the time is up.
void KnockoutRound(CpuContext* ctx, uint32_t raceinfo, uint32_t racers, uint32_t frame, bool lap) {
    std::vector<KnockoutRacer> field = KnockoutField(raceinfo, racers);
    const uint32_t left = uint32_t(field.size()), amount = lap ? KnockoutLapAmount(left) : KnockoutAmount(left, racers);
    if (amount == 0) return;
    const uint32_t ms = KnockoutClock(raceinfo);
    if (left - amount <= 1) {
        if (const int64_t winner = KnockoutFinisher(raceinfo, racers); winner >= 0) return KnockoutAfterFinish(ctx, frame, ms, field.front().id, winner);
        g_knockout.over = true;
        RT_LOGF("knockout", "race frame %u: the last knockout, %u racers left, racer %u wins\n", frame, left, field.front().id);
        RaceMoments::Add("The last knockout: " + std::string(field.front().id >= KnockoutLocals() ? "the leader wins" : KnockoutLocals() < 2 ? "you win" : KnockoutWho(field.front().id, "", "wins")));
        LocalVs::FinishRace(ctx, ms);
        return;
    }
    const uint32_t locals = KnockoutLocals();
    const bool spare = Chaos::Value(Chaos::kKnockoutMe) == 0;
    uint32_t out = 0;
    bool me = false;
    for (auto it = field.rbegin(); it != field.rend() && out < amount; ++it) {
        if (spare && it->id < locals) continue;
        me |= it->id == 0;
        if (locals > 1 && it->id < locals) {
            RT_LOGF("knockout", "race frame %u: player %u is out\n", frame, it->id + 1);
            RaceMoments::Add(KnockoutWho(it->id, "", "is knocked out"));
        }
        KnockoutOut(ctx, *it, ms, frame);
        ++out;
    }
    if (out == 0) {  // split screen: only players who can't be knocked out are left
        g_knockout.over = true;
        const int64_t winner = KnockoutFinisher(raceinfo, racers);
        RT_LOGF("knockout", "race frame %u: only players who stay in are left, racer %u wins\n", frame, winner >= 0 ? uint32_t(winner) : field.front().id);
        LocalVs::FinishRace(ctx, ms);
        return;
    }
    RT_LOGF("knockout", "race frame %u: %u out, %u left%s\n", frame, out, left - out, me ? ", the player is out" : "");
    g_knockout.bannerUntil = frame + kKnockoutBanner;
    g_knockoutBanner = "LAST " + KnockoutNumber(out) + " ELIMINATED!";
    g_knockoutBelow = KnockoutNumber(left - out) + " left";
    RaceMoments::Add((me && locals < 2 ? "Knocked out, " : "Knockout: " + std::to_string(out) + " out, ") + std::to_string(left - out) + " left");
}

// Lap KO: whether this lap is over (see the top), and who has won.
void KnockoutLap(CpuContext* ctx, uint32_t raceinfo, uint32_t racers, uint32_t frame) {
    if (const int64_t winner = KnockoutFinisher(raceinfo, racers); winner >= 0) {
        g_knockout.over = true;
        RT_LOGF("knockout", "race frame %u: racer %u has driven all %u laps and wins\n", frame, uint32_t(winner), g_knockoutPlan.laps);
        RaceMoments::Add("The last lap is over: " + (uint32_t(winner) >= KnockoutLocals() ? std::string("the leader wins") : KnockoutLocals() < 2 ? std::string("you win") : KnockoutWho(uint32_t(winner), "", "wins")));
        LocalVs::FinishRace(ctx, KnockoutClock(raceinfo));
        return;
    }
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    if (!Memory::IsObjectRam(players)) return;
    uint32_t left = 0, driven = 0;  // still in; and of them over the line at the end of this lap
    bool lapAhead = false;          // somebody is a whole lap further
    for (uint32_t id = 0; id < racers; ++id) {
        const uint32_t player = g_knockoutOrder[id] == 0 ? Memory::Read32(players + 4 * id) : 0;
        if (!Memory::IsObjectRam(player)) continue;
        const int lap = int16_t(Memory::Read16(player + 0x24));  // 0 on the grid, 1 from the start line on
        ++left;
        driven += lap > int(g_knockout.lap);
        lapAhead |= lap > int(g_knockout.lap) + 1;
    }
    const uint32_t amount = KnockoutLapAmount(left);
    if (amount == 0 || (driven + amount < left && !lapAhead)) return;
    RT_LOGF("knockout", "race frame %u: lap %u of %u is over, %u of %u have driven it\n", frame, g_knockout.lap, g_knockoutPlan.laps, driven, left);
    KnockoutRound(ctx, raceinfo, racers, frame, true);
    ++g_knockout.lap;
}

// Whether this racer has stood in one place for `seconds`. Looked at every few race frames.
bool KnockoutStoodStill(uint32_t id, uint32_t frame, uint32_t seconds) {
    const uint32_t pointers = KnockoutKart(id);
    if (pointers == 0) return false;
    const uint32_t state = Memory::Read32(pointers + 4), damage = Memory::Read32(pointers + 0x2C);
    const uint32_t body = Memory::Read32(pointers + 8), holder = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Memory::IsObjectRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!Memory::IsObjectRam(state) || !Memory::IsObjectRam(damage) || !Memory::IsObjectRam(physics)) return false;
    KnockoutSpot& spot = g_knockoutSpot[id];
    const KnockoutSpot now{Memory::ReadFloat32(physics + 0x68), Memory::ReadFloat32(physics + 0x6C), Memory::ReadFloat32(physics + 0x70), frame};
    const float x = now.x - spot.x, y = now.y - spot.y, z = now.z - spot.z;
    g_knockoutSpots = true;
    const bool player = id < KnockoutLocals(), lakitu = (Memory::Read32(state + 4) & 0x10u) != 0;
    // MKW100_TEST_STILL=1 logs what a player's kart does; =old by the rule up to beta1, where only the distance counted.
    static const std::string test = [] { const char* t = std::getenv("MKW100_TEST_STILL"); return std::string(t ? t : ""); }();
    const bool trace = !test.empty();
    const bool idle = player && test != "old" && std::exchange(g_knockoutPressed[id], uint8_t(0)) == 0;
    const float moved = x * x + y * y + z * z;
    const uint32_t before = spot.since;
    if (spot.since == 0 || lakitu || (!idle && moved > kKnockoutSpot * kKnockoutSpot)) spot = now;  // Lakitu has it: from anew
    else if (idle) {
        const bool counts = Memory::Read32(damage + 0x1C) == 0xFFFFFFFFu && moved <= kKnockoutPushed * kKnockoutPushed;
        spot = now;
        spot.since = counts ? before : std::min(before + kKnockoutStillEvery, frame);
    } else if (Memory::Read32(damage + 0x1C) != 0xFFFFFFFFu) spot.since = std::min(spot.since + kKnockoutStillEvery, frame);  // hit: that time does not count
    const uint32_t stood = frame - spot.since;
    if (player && before != 0 && spot.since == frame && frame - before >= 180)
        RT_LOGF("knockout", "race frame %u: player %u no longer stands still after %u frames (%s, %.0f units)\n", frame, id + 1, frame - before,
                lakitu ? "Lakitu" : idle ? "hit" : "drives", std::sqrt(moved));
    if (trace && player && frame % 60 < kKnockoutStillEvery)
        RT_LOGF("knockout", "race frame %u: player %u at (%.0f, %.0f, %.0f), %.0f units, %s, state %08X, damage %d, stood %u, left %u\n", frame, id + 1, now.x, now.y, now.z,
                std::sqrt(moved), idle ? "no pedal" : "a pedal", Memory::Read32(state + 4), int32_t(Memory::Read32(damage + 0x1C)), stood, g_knockoutWarn[id]);
    if (id < g_knockoutWarn.size()) {
        const uint32_t left = stood >= seconds * 60 ? 0 : (seconds * 60 - stood + 59) / 60;
        g_knockoutWarn[id] = left <= kKnockoutStillWarning && stood >= 60 && Chaos::Value(Chaos::kKnockoutMe) != 0 ? uint8_t(left) : 0;
    }
    return stood >= seconds * 60;
}

// Whoever fell off or was hit in this step goes out, those further back first. The last one left wins, also when all of them went at once.
void KnockoutStruck(CpuContext* ctx, uint32_t raceinfo, uint32_t racers, uint32_t frame) {
    const bool falls = Chaos::Value(Chaos::kKnockoutFall) != 0, hits = Chaos::Value(Chaos::kKnockoutHit) != 0;
    if (!falls && !hits) return;
    const bool struck = g_knockoutAnyHit.exchange(false, std::memory_order_relaxed);
    std::vector<uint8_t> why(racers, 0);  // 1: fell, 2: hit, 3: stood still
    const uint32_t still = uint32_t(Chaos::Value(Chaos::kKnockoutStill));
    for (uint32_t id = 0; still != 0 && id < std::min(KnockoutLocals(), racers); ++id) {
        const uint32_t pointers = KnockoutKart(id), state = pointers != 0 ? Memory::Read32(pointers + 4) : 0;
        if (Memory::IsObjectRam(state) && (Memory::Read32(state + 4) & kKnockoutPedals) != 0) g_knockoutPressed[id] = 1;
    }
    bool any = false;
    for (uint32_t id = 0; id < racers; ++id) {
        if (struck && g_knockoutHit[id].exchange(0, std::memory_order_relaxed) != 0 && hits) why[id] = 2;
        if (falls && g_knockoutOrder[id] == 0) {
            const uint32_t pointers = KnockoutKart(id), state = pointers != 0 ? Memory::Read32(pointers + 4) : 0;
            if (Memory::IsObjectRam(state) && (Memory::Read32(state + 4) & 0x10u) != 0) why[id] = 1;  // until Lakitu has it (tv_camera.cpp)
        }
        if (still != 0 && why[id] == 0 && g_knockoutOrder[id] == 0 && id % kKnockoutStillEvery == frame % kKnockoutStillEvery && KnockoutStoodStill(id, frame, still)) why[id] = 3;
        any |= why[id] != 0;
    }
    if (!any) return;
    const std::vector<KnockoutRacer> field = KnockoutField(raceinfo, racers);
    uint32_t left = uint32_t(field.size());
    if (left < 2) return;
    const uint32_t ms = KnockoutClock(raceinfo), before = left, locals = KnockoutLocals();
    const bool spare = Chaos::Value(Chaos::kKnockoutMe) == 0;
    for (auto it = field.rbegin(); it != field.rend() && left > 1; ++it) {
        if (why[it->id] == 0 || (spare && it->id < locals)) continue;
        KnockoutOut(ctx, *it, ms, frame);
        --left;
        if (why[it->id] == 3) RT_LOGF("knockout", "race frame %u: racer %u stood still\n", frame, it->id);
        if (it->id < locals) {
            const bool fell = why[it->id] == 1, stood = why[it->id] == 3;
            g_knockoutWarn[it->id] = 0;
            RT_LOGF("knockout", "race frame %u: player %u is out (%s), %u left\n", frame, it->id + 1, fell ? "fell off" : stood ? "stood still" : "hit", left);
            RaceMoments::Add((fell ? KnockoutWho(it->id, "fell off and are out, ", "fell off and is out, ") : stood ? KnockoutWho(it->id, "stood still and are out, ", "stood still and is out, ") : KnockoutWho(it->id, "were hit and are out, ", "was hit and is out, ")) + std::to_string(left) + " left");
        }
    }
    if (left == before) return;
    static uint32_t logged = 0;
    if (before / 100 != left / 100 || left < 10 || logged++ < 5) RT_LOGF("knockout", "race frame %u: %u left\n", frame, left);
    g_knockoutLeft = left;
    if (left > 1) return;
    const auto last = std::find_if(field.begin(), field.end(), [](const KnockoutRacer& r) { return g_knockoutOrder[r.id] == 0; });
    const uint32_t winner = last == field.end() ? field.front().id : last->id;
    if (const int64_t finisher = KnockoutFinisher(raceinfo, racers); finisher >= 0) return KnockoutAfterFinish(ctx, frame, ms, winner, finisher);
    g_knockout.over = true;
    RT_LOGF("knockout", "race frame %u: racer %u is the last one driving\n", frame, winner);
    RaceMoments::Add(winner >= locals ? "The last one driving wins" : KnockoutWho(winner, "are the last one driving: you win", "is the last one driving and wins"));
    LocalVs::FinishRace(ctx, ms);
}

// The option knockout_players: once every player on this screen is out the race ends, a few seconds later so that they see they are. The
// others get the places they have then, all ahead of those who are out. Never while the computer drives for the player: nobody is
// playing then, and LocalPlayers is 0 in a --race-cpu race.
bool KnockoutPlayersOut(CpuContext* ctx, uint32_t raceinfo, uint32_t frame) {
    const uint32_t players = Chaos::Value(Chaos::kKnockoutPlayers) != 0 && !RaceStudio::ComputerDrives() ? std::min<uint32_t>(LocalVs::LocalPlayers(), 4) : 0;
    bool out = players != 0 && !g_knockout.over;
    for (uint32_t id = 0; out && id < players; ++id) out = g_knockoutOrder[id] != 0;
    if (!out) {
        g_knockout.endsAt = 0;
        return false;
    }
    if (g_knockout.endsAt == 0) {
        g_knockout.endsAt = frame + kKnockoutPlayersOutWait;
        RT_LOGF("knockout", "race frame %u: no player is left, the race ends at %u\n", frame, g_knockout.endsAt);
    }
    if (frame < g_knockout.endsAt) return false;
    g_knockout.over = true;
    RT_LOGF("knockout", "race frame %u: the race ends, no player is left\n", frame);
    RaceMoments::Add("No player is left: the race is over");
    LocalVs::FinishRace(ctx, KnockoutClock(raceinfo));
    return true;
}

void KnockoutTexts(uint32_t frame) {
    if (g_knockout.endsAt > frame) {
        VideoCaption::Text text;
        text.line = (KnockoutLocals() < 2 ? "You are out.  Race ends in " : "All players are out.  Race ends in ") + std::to_string((g_knockout.endsAt - frame + 59) / 60);
        return KnockoutShow(text);
    }
    for (uint32_t id = 0; g_knockoutLeft >= 2 && id < KnockoutLocals(); ++id) {
        if (g_knockoutWarn[id] == 0 || g_knockoutOrder[id] != 0) continue;
        VideoCaption::Text text;
        text.line = (KnockoutLocals() < 2 ? std::string("Drive!") : "Player " + std::to_string(id + 1) + ", drive!") + "  Out in " + std::to_string(g_knockoutWarn[id]);
        text.alarm = true;
        return KnockoutShow(text);
    }
    if (g_knockout.next == 0 && g_knockoutPlan.laps == 0 && g_knockoutLeft >= 2) {  // no rounds: only how many are left
        VideoCaption::Text text;
        text.line = KnockoutNumber(g_knockoutLeft) + " left";
        return KnockoutShow(text);
    }
    if (g_knockoutLeft < 2 || (g_knockoutNext == 0 && g_knockoutNextLap == 0)) return KnockoutShow({});
    VideoCaption::Text text;
    text.line = KnockoutNumber(g_knockoutLeft) + " left";
    text.alarm = g_knockoutDanger;
    if (g_knockoutNext != 0) {
        const uint32_t seconds = (g_knockout.next - std::min(frame, g_knockout.next) + 59) / 60;
        text.line += "    last " + KnockoutNumber(g_knockoutNext) + " out in " + std::to_string(seconds);
        text.alarm |= seconds <= 5;
    }
    if (g_knockoutNextLap + 1 == g_knockoutLeft) text.line += "    lap " + std::to_string(g_knockout.lap) + ": the first one wins";
    else if (g_knockoutNextLap != 0) text.line += "    last " + KnockoutNumber(g_knockoutNextLap) + " out after lap " + std::to_string(g_knockout.lap);
    if (frame < g_knockout.bannerUntil) {
        text.line.clear();  // in its place, so that it covers nothing more of the race
        text.banner = g_knockoutBanner + "   " + g_knockoutBelow;
    }
    KnockoutShow(text);
}

} // namespace

void Knockout::NewRace() {
    KnockoutReset();
    g_knockoutPlan = {};
}

// 150 racers: 15 a lap make 10 laps, 12: 2 a lap and 6 laps. 10,240 at 1 a lap would take 10,239 laps: 104 go out in each of 99 then.
void Knockout::PlanLaps(uint32_t racedata) {
    g_knockoutPlan = {};
    if (Chaos::Value(Chaos::kKnockoutLap) == 0 || RuntimeProduct::IsRetroRewind()) return;  // that one has a Lap KO of its own
    if (Memory::Read32(racedata + 0xB70) > 1 || Memory::Read32(racedata + 0xB74) != 0) return;  // Grand Prix and VS, a race (not its intro)
    const uint32_t racers = std::min<uint32_t>(WideBytes::Read(racedata + 0x24), PlayerSlots::kMaxPlayers);
    if (racers < 2) return;
    const uint32_t others = racers - 1, set = uint32_t(Chaos::Value(Chaos::kKnockoutLapRacers)), laps = uint32_t(std::max(LocalVs::Laps(), 0));
    if (set != 0) {
        const uint32_t out = std::max(set, (others + kKnockoutMostLaps - 1) / kKnockoutMostLaps);
        g_knockoutPlan = {(others + out - 1) / out, out};
    } else {
        const uint32_t tenth = (racers + 9) / 10;
        g_knockoutPlan = {std::min(laps != 0 ? laps : (others + tenth - 1) / tenth, others), 0};
    }
    RT_LOGF("knockout", "Lap KO: %u racers, %u laps, %u out after the first\n", racers, g_knockoutPlan.laps, KnockoutLapAmount(racers));
}

uint32_t Knockout::Laps() { return g_knockoutPlan.laps; }

void Knockout::RaceFrame(CpuContext* ctx, uint32_t raceinfo) {
    const uint32_t frame = Memory::Read32(raceinfo + 0x20), stage = Memory::Read32(raceinfo + 0x28);
    if (raceinfo != g_knockout.raceinfo || frame < g_knockout.frame || stage < 2) {
        if (g_knockout.raceinfo != 0) KnockoutReset();
        if (stage < 2) return;
        g_knockout.raceinfo = raceinfo;
    }
    g_knockout.frame = frame;
    const uint32_t every = uint32_t(Chaos::Value(Chaos::kKnockout)) * 60, racedata = Memory::Read32(kKnockoutRacedata);
    const bool once = Chaos::Value(Chaos::kKnockoutFall) != 0 || Chaos::Value(Chaos::kKnockoutHit) != 0;
    if ((every == 0 && !once && g_knockoutPlan.laps == 0) || stage != 2 || g_knockout.over || !Memory::IsObjectRam(racedata) || Memory::Read32(racedata + 0xB70) > 1) {
        if (g_knockoutLeft != 0) KnockoutShow({});
        g_knockoutLeft = 0;
        return;
    }
    const uint32_t racers = std::min<uint32_t>(WideBytes::Read(racedata + 0x24), PlayerSlots::kMaxPlayers);
    if (g_knockout.next == 0 && every != 0) g_knockout.next = frame + every;  // from GO on
    KnockoutLeave(ctx, frame);
    // MKW100_TEST_KNOCK_OUT=<race frame>:<racer>,...: this racer is hit then (knockout_hit), to test who watches what.
    static const std::string test = [] { const char* t = std::getenv("MKW100_TEST_KNOCK_OUT"); return t ? "," + std::string(t) : std::string(); }();
    for (size_t at = 0; at < test.size() && (at = test.find(',', at)) != std::string::npos; ++at) {
        unsigned when = 0, who = 0;
        if (std::sscanf(test.c_str() + at, ",%u:%u", &when, &who) == 2 && when == frame) Hit(who, kKnockoutThrown);
    }
    KnockoutStruck(ctx, raceinfo, racers, frame);
    if (every != 0 && !g_knockout.over && frame >= g_knockout.next) {
        g_knockout.next += every;
        KnockoutRound(ctx, raceinfo, racers, frame, false);
    }
    if (g_knockoutPlan.laps != 0 && !g_knockout.over) KnockoutLap(ctx, raceinfo, racers, frame);
    if (KnockoutPlayersOut(ctx, raceinfo, frame)) return;
    ++g_knockoutShown;
    if (frame % 15 != 0 && g_knockoutLeft != 0) {
        KnockoutTexts(frame);
        return;
    }
    const std::vector<KnockoutRacer> field = KnockoutField(raceinfo, racers);
    const uint32_t left = uint32_t(field.size()), amount = every != 0 ? KnockoutAmount(left, racers) : 0;
    const uint32_t lapAmount = KnockoutLapAmount(left);
    if (left == 1 && racers > 1) {  // the others are over the line or out
        if (const int64_t winner = KnockoutFinisher(raceinfo, racers); winner >= 0) return KnockoutAfterFinish(ctx, frame, KnockoutClock(raceinfo), field.front().id, winner);
    }
    const uint32_t locals = KnockoutLocals();
    // In the last lap everybody but the leader is among them: no alarm for that.
    const uint32_t last = std::max(amount, lapAmount + 1 < left ? lapAmount : 0);
    g_knockoutDanger = last != 0 && Chaos::Value(Chaos::kKnockoutMe) != 0 && std::any_of(field.begin() + (left - last), field.end(), [&](const KnockoutRacer& r) { return r.id < locals; });
    g_knockoutNext = amount;
    g_knockoutNextLap = lapAmount;
    g_knockoutLeft = left;
    KnockoutTexts(frame);
}

void Knockout::Hit(uint32_t racer, uint32_t kind) {
    const int which = Chaos::Value(Chaos::kKnockoutHit);
    static std::array<std::atomic<uint32_t>, 32> seen{};
    if (kind < seen.size() && seen[kind].fetch_add(1, std::memory_order_relaxed) < 2) RT_LOGF("knockout", "racer %u hit, kind %u\n", racer, kind);
    if (racer >= g_knockoutHit.size() || (which == 2 && kind != kKnockoutThrown)) return;
    if (which == 1 && kind < 32 && (kKnockoutWholeField >> kind & 1u) != 0) return;
    g_knockoutHit[racer].store(1, std::memory_order_relaxed);
    g_knockoutAnyHit.store(true, std::memory_order_relaxed);
}

// Kart::Collision::CheckItemCollision asks the item's own function (0x805731B0 blue shell, 0x805731C8 Bob-omb) and gives the hit right
// after it. For a mega kart (state +0x14, 8) it asks no function: an explosion hits it at once, and Item::Manager lists nothing else for it
// (0x80799D2C). So for that one the list (+0x264) tells, cleared before as its length is not kept. A Bob-omb among them counts.
namespace {
thread_local bool t_knockoutItems = false, t_knockoutBlue = false;
constexpr uint32_t kKnockoutItemManager = 0x809C3618, kKnockoutItemList = 0x264, kKnockoutListed = 16;
}

void Knockout::ItemsBegin(uint32_t collision) {
    t_knockoutBlue = false;
    t_knockoutItems = Chaos::Value(Chaos::kKnockoutHit) != 0 && Chaos::Value(Chaos::kKnockoutNoBlue) != 0;
    if (!t_knockoutItems) return;
    const uint32_t pointers = Memory::Read32(collision + 4), state = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 4) : 0;
    if (!Memory::IsObjectRam(state) || (Memory::Read32(state + 0x14) & 8u) == 0) return;
    KartWorkers::WaitForEarlier();  // one list for all karts
    const uint32_t manager = Memory::Read32(kKnockoutItemManager);
    for (uint32_t i = 0; i < kKnockoutListed; ++i) Memory::Write32(manager + kKnockoutItemList + 4 * i, 0);
}

void Knockout::ItemsEnd() { t_knockoutItems = t_knockoutBlue = false; }
void Knockout::Exploded(bool blueShell) { t_knockoutBlue = blueShell; }

bool Knockout::ByBlueShell(bool any) {
    if (!t_knockoutItems) return false;
    if (!any) return std::exchange(t_knockoutBlue, false);
    const uint32_t manager = Memory::Read32(kKnockoutItemManager);
    bool blue = false;
    for (uint32_t i = 0; i < kKnockoutListed; ++i) {
        const uint32_t object = Memory::Read32(manager + kKnockoutItemList + 4 * i);
        if (!Memory::IsObjectRam(object)) break;
        const uint32_t kind = Memory::Read32(object + 4);
        if (kind == 9 && Memory::Read8(object + 0x1D8) == 0) return false;
        blue |= kind == 5 && Memory::Read8(object + 0x334) == 0;
    }
    return blue;
}

bool Knockout::Any() { return g_knockoutAny; }
uint32_t Knockout::StillIn(uint32_t racers) { return g_knockoutAny && g_knockout.order < racers ? racers - g_knockout.order : racers; }

uint32_t Knockout::PlaceInField(uint32_t place, uint32_t racers) {
    const uint32_t left = StillIn(racers);
    if (left == racers || place == 0 || place > left) return place;  // left is 1 or more then
    return uint32_t((uint64_t(place - 1) * racers + left - 1) / left) + 1;
}
bool Knockout::Out(uint32_t racer) { return g_knockoutAny && racer < g_knockoutOrder.size() && g_knockoutOrder[racer] != 0; }
double Knockout::PlaceKey(uint32_t racer) { return -1.0e9 + double(g_knockoutOrder[racer]); }
bool Knockout::Gone(uint32_t racer) { return g_knockoutAnyGone && racer < g_knockoutGone.size() && g_knockoutGone[racer] != 0; }

bool Knockout::GoneKart(uint32_t kart) {
    if (!g_knockoutAnyGone) return false;
    const uint32_t pointers = Memory::Read32(kart), settings = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers) : 0;
    return Memory::IsObjectRam(settings) && Gone(WideBytes::Read(settings + 0x10));
}

void Knockout::DrawHud() {
    static uint32_t last = 0;
    static double since = 0;
    const uint32_t shown = g_knockoutShown;
    const double now = ImGui::GetTime();
    if (shown != last) { last = shown; since = now; }
    VideoCaption::Text text;
    {
        std::lock_guard lock(g_knockoutTextMutex);
        text = g_knockoutText;
    }
    if ((text.line.empty() && text.banner.empty()) || RaceDisplay::Left() || now - since > 3.0) return;  // no race, or it stands still
    const ImGuiViewport* const view = ImGui::GetMainViewport();
    ImDrawList* const list = ImGui::GetForegroundDrawList();
    const auto draw = [&](const std::string& line, float share, float top, ImU32 colour) {
        if (line.empty()) return;
        const float size = view->Size.y * share;
        const ImVec2 wide = ImGui::GetFont()->CalcTextSizeA(size, 10000.0f, 0.0f, line.c_str());
        const ImVec2 at(view->Pos.x + (view->Size.x - wide.x) / 2, view->Pos.y + view->Size.y * top);
        list->AddRectFilled(ImVec2(at.x - size / 2, at.y - size / 6), ImVec2(at.x + wide.x + size / 2, at.y + wide.y + size / 6), IM_COL32(15, 15, 30, 170), size / 4);
        list->AddText(ImGui::GetFont(), size, at, colour, line.c_str());
    };
    draw(text.line, 0.035f, 0.02f, text.alarm ? IM_COL32(255, 90, 80, 255) : IM_COL32(235, 235, 235, 255));
    draw(text.banner, 0.045f, 0.015f, IM_COL32(255, 225, 60, 255));
}

// Kart::Player::UpdateKartSub(this) and Update2(this): one after the other for all karts in Kart::Manager::Update.
void ChaosHeldSize(uint32_t kart);  // chaos.cpp
extern "C" void Knockout_KartSub_8058eeb4(CpuContext* ctx) {
    const uint32_t kart = ctx->gpr[3];
    if (Knockout::GoneKart(kart)) return;
    MKW_GUEST_NEXT(8058EEB4)(ctx);
    ChaosHeldSize(kart);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058EEB4, Knockout_KartSub_8058eeb4, "Knockout_KartSub_8058eeb4");

extern "C" void Knockout_Kart2_8058eebc(CpuContext* ctx) {
    if (Knockout::GoneKart(ctx->gpr[3])) return;
    MKW_GUEST_NEXT(8058EEBC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8058EEBC, Knockout_Kart2_8058eebc, "Knockout_Kart2_8058eebc");

// "OUT!" instead of "FINISH!" on the part of the screen whose player was knocked out. Pages::RaceHUD::BeforeControlUpdate shows it: two
// countdown controls of 0x198 bytes a player at +0x58, the first of them gets message 1205 ("FINISH!") by LayoutUIControl::SetMessage.
// Its font has only the letters of the game's own words: O, U, T and ! are among them.
namespace {
constexpr uint32_t kKnockoutFinishBmg = 1205, kKnockoutOutSlot = 32, kKnockoutSetsFinish = 0x80857290;
constexpr uint32_t kKnockoutHudCounts = 0x58, kKnockoutHudCountsBytes = 2 * 0x198;
uint32_t g_knockoutHud = 0;  // the RaceHUD being updated
}

extern "C" void Knockout_RaceHud_80856cec(CpuContext* ctx) {
    g_knockoutHud = ctx->gpr[3];
    MKW_GUEST_NEXT(80856CEC)(ctx);
    g_knockoutHud = 0;
}
REGISTER_NATIVE_WRAPPER_AS(0x80856CEC, Knockout_RaceHud_80856cec, "Knockout_RaceHud_80856cec");

extern "C" void Knockout_FinishMessage_8063ddb4(CpuContext* ctx) {
    if (g_knockoutHud != 0 && ctx->gpr[4] == kKnockoutFinishBmg && ctx->lr == kKnockoutSetsFinish && Knockout::Any()) {
        const uint32_t player = (ctx->gpr[3] - Memory::Read32(g_knockoutHud + kKnockoutHudCounts)) / kKnockoutHudCountsBytes;
        if (player < KnockoutLocals() && Knockout::Out(player)) {
            ctx->gpr[4] = CustomMessages::LabelBmg(kKnockoutOutSlot, "OUT!", kKnockoutFinishBmg);
            RT_LOGF("knockout", "race frame %u: player %u sees OUT!\n", g_knockout.frame, player + 1);
        }
    }
    MKW_GUEST_NEXT(8063DDB4)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8063DDB4, Knockout_FinishMessage_8063ddb4, "Knockout_FinishMessage_8063ddb4");
