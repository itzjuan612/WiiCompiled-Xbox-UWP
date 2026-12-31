// mkw100: see race_moments.h. Everything is read from the race once a step; nothing here changes it.

#include "hle/race_moments.h"
#include "save_state.h"

#include "guest_abi/wide_bytes.h"
#include "hle/knockout.h"
#include "hle/netplay.h"
#include "boot_race.h"
#include "memory.h"
#include "race_recorder.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kMomentsRacedata = 0x809BD728;  // Racedata*: racers +0x24, laps +0xB8D (the race's scenario at +0x20)
constexpr uint32_t kMomentsKarts = 0x809C18F8;     // Kart::Manager*: array of karts +0x20
constexpr uint32_t kMomentsGo = 240;               // the race frame of GO
constexpr int64_t kMomentsNever = -100000;

// What a kart is in, each told again only once it has been over for a while: a star given again and again is one moment.
enum MomentKind : uint32_t { kMomentStar, kMomentMega, kMomentBullet, kMomentLightning, kMomentHit, kMomentFell, kMomentFirst, kMomentKinds };
struct MomentText { const char* text; int64_t apart; };  // race frames
constexpr std::array<MomentText, kMomentKinds> kMomentTexts{{{"Star", 180}, {"Mega Mushroom", 180}, {"Bullet Bill", 180}, {"Lightning", 300},
    {"Hit", 300}, {"Fell off", 180}, {"In first place", 1200}}};

constexpr int64_t kMomentsFinishAfter = 30;  // the last one driving gets its place a little after its race has ended
constexpr int64_t kMomentsPlaceEvery = 600;  // the place is compared with that of ten seconds ago

struct Moments {
    bool on = false, finished = false, winner = false;
    int64_t frame = 0;
    std::array<int64_t, kMomentKinds> last{};
    int lap = 0;
    uint32_t place = 0;
    int64_t placeFrame = 0;
    int64_t finishAt = 0;  // the frame the player's race ended; 0 before
};
Moments g_moments;
std::mutex g_momentsMutex;
std::vector<std::string> g_momentsAdded;
bool g_momentsStrike = false;
MKW_SAVE_STATE(g_moments, g_momentsStrike);

std::string MomentPlace(uint32_t place) {
    const uint32_t tens = place % 100, ones = place % 10;
    const char* const ending = tens >= 11 && tens <= 13 ? "th" : ones == 1 ? "st" : ones == 2 ? "nd" : ones == 3 ? "rd" : "th";
    return std::to_string(place) + ending;
}

void MomentIs(MomentKind kind, bool now) {
    if (!now) return;
    int64_t& last = g_moments.last[kind];
    const bool again = g_moments.frame - last > kMomentTexts[kind].apart;
    last = g_moments.frame;
    if (again) RaceRecorder::Moment(kMomentTexts[kind].text);
}

} // namespace

void RaceMoments::Add(std::string text) {
    std::lock_guard lock(g_momentsMutex);
    if (g_momentsAdded.size() < 100) g_momentsAdded.push_back(std::move(text));
}

void RaceMoments::Lightning() {
    std::lock_guard lock(g_momentsMutex);
    g_momentsStrike = true;
}

void RaceMoments::RaceFrame(uint32_t raceinfo) {
    std::vector<std::string> added;
    bool strike = false;
    {
        std::lock_guard lock(g_momentsMutex);
        added.swap(g_momentsAdded);
        strike = std::exchange(g_momentsStrike, false);
    }
    Moments& m = g_moments;
    if (!RaceRecorder::Recording()) {
        m.on = false;
        return;
    }
    const uint32_t racedata = Memory::Read32(kMomentsRacedata), players = Memory::Read32(raceinfo + 0xC);
    const uint32_t karts = Memory::Read32(kMomentsKarts);
    const uint32_t own = Netplay::Active() ? Netplay::LocalSlot() : 0;
    const uint32_t racers = Memory::IsObjectRam(racedata) ? WideBytes::Read(racedata + 0x24) : 0;
    const uint32_t player = Memory::IsObjectRam(players) && own < racers ? Memory::Read32(players + 4 * own) : 0;
    const uint32_t array = Memory::IsObjectRam(karts) ? Memory::Read32(karts + 0x20) : 0;
    const uint32_t kart = Memory::IsObjectRam(array) ? Memory::Read32(array + 4 * own) : 0;
    const uint32_t pointers = Memory::IsObjectRam(kart) ? Memory::Read32(kart) : 0;
    const uint32_t state = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 4) : 0;
    const uint32_t damage = Memory::IsObjectRam(pointers) ? Memory::Read32(pointers + 0x2C) : 0;
    if (!Memory::IsObjectRam(player) || !Memory::IsObjectRam(state) || !Memory::IsObjectRam(damage)) return;
    const int64_t frame = Memory::Read32(raceinfo + 0x20);
    const uint32_t stage = Memory::Read32(raceinfo + 0x28);
    if (!m.on || frame < m.frame) {
        m = Moments{};
        m.on = true;
        m.last.fill(kMomentsNever);
        RaceRecorder::Moment(std::to_string(racers) + (racers == 1 ? " racer" : " racers") +
                             (BootRace::RaceNumberMix() != 0 ? ", race number " + std::to_string(BootRace::RaceNumber()) : ""));  // 0:00, as chapters need it
    }
    const bool go = m.frame < kMomentsGo && frame >= kMomentsGo;
    m.frame = frame;
    if (go) RaceRecorder::Moment("GO");
    for (const std::string& text : added) RaceRecorder::Moment(text);
    if (stage < 2 || m.finished) return;

    const uint32_t flags = Memory::Read32(player + 0x38);
    const bool out = Knockout::Out(own);
    if ((flags & 2) != 0) {
        if (m.finishAt == 0) m.finishAt = frame;
        if (!out && frame - m.finishAt < kMomentsFinishAfter) return;
        m.finished = true;
        if (out) return;  // knockout.cpp told it
        const uint32_t timer = Memory::Read32(player + 0x40);
        char time[32] = "";
        if (Memory::IsObjectRam(timer)) {
            std::snprintf(time, sizeof time, ", %u:%02u.%03u", Memory::Read16(timer + 4), Memory::Read8(timer + 6), Memory::Read16(timer + 8));
        }
        RaceRecorder::Moment("Finish: " + MomentPlace(WideBytes::Read(player + 0x20)) + " of " + std::to_string(racers) + time);
        return;
    }

    // state +0x4, +0x8, +0xC: the kart's flags as race_studio.cpp and far_pairs.cpp read them; 0x80 of +0xC: small from lightning.
    const uint32_t s4 = Memory::Read32(state + 4), s8 = Memory::Read32(state + 8), sC = Memory::Read32(state + 0xC);
    const uint32_t hit = Memory::Read32(damage + 0x1C);  // what the kart is going through, -1 nothing; 0xA, 0xF and 0x11: lightning
    const bool small = (sC & 0x80u) != 0;
    MomentIs(kMomentLightning, strike || (small && hit == 0xA));
    MomentIs(kMomentStar, (s8 & 0x80000000u) != 0);
    MomentIs(kMomentMega, (sC & 0x8000u) != 0);
    MomentIs(kMomentBullet, (sC & 0x08000000u) != 0);
    MomentIs(kMomentFell, (s4 & 0x10u) != 0);
    MomentIs(kMomentHit, hit != 0xFFFFFFFFu && hit != 0xA && hit != 0xF && hit != 0x11);

    const uint32_t laps = Memory::Read8(racedata + 0xB8D);
    if (const int lap = int16_t(Memory::Read16(player + 0x24)); lap > m.lap) {
        m.lap = lap;
        if (frame > kMomentsGo + 600 && uint32_t(lap) <= laps) {  // not the start line right after GO
            RaceRecorder::Moment(lap > 1 && uint32_t(lap) == laps ? "Last lap" : "Lap " + std::to_string(lap));
        }
    }

    const uint32_t place = WideBytes::Read(player + 0x20);
    MomentIs(kMomentFirst, place == 1 && frame > kMomentsGo + 600);
    if (m.place == 0 || frame < kMomentsGo + 300) {
        m.place = place;
        m.placeFrame = frame;
    } else if (frame - m.placeFrame >= kMomentsPlaceEvery) {
        const int64_t up = int64_t(m.place) - int64_t(place), enough = std::max<int64_t>(4, int64_t(racers) * 3 / 100);
        if (up >= enough || -up >= enough) {
            RaceRecorder::Moment((up > 0 ? "Up " : "Down ") + std::to_string(up > 0 ? up : -up) + " places, now " + MomentPlace(place));
        }
        m.place = place;
        m.placeFrame = frame;
    }

    if (!m.winner) {
        const uint32_t ranking = Memory::Read32(raceinfo + 0x18);
        const uint32_t first = Memory::IsObjectRam(ranking) ? WideBytes::Read(ranking) : racers;
        const uint32_t leader = first < racers ? Memory::Read32(players + 4 * first) : 0;
        if (Memory::IsObjectRam(leader) && !Knockout::Out(first) && (Memory::Read32(leader + 0x38) & 2) != 0) {
            m.winner = true;
            RaceRecorder::Moment("The winner is over the line");
        }
    }
}
