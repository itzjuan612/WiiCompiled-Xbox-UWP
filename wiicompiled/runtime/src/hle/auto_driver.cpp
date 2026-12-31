// mkw100 `--race-auto`: a scripted human racer for headless tests.
//
// `--race-cpu` hands player 0 to the CPU driver (KartAIController::IsCPU and Kart::Link::IsCPU
// report a CPU), so the race has no real player at all and every code path that only runs for one
// is never tested. Two crashes came from such paths: AIRankManager walks over its real-player and
// group state (35b3b1c) only run with a human among the CPUs.
//
// With `--race-auto` player 0 stays a real local racer on GameCube port 1, and this fills that
// port's PADStatus each frame instead of a host controller: connected, accelerate held once the
// race has started, the stick steering at the midpoint of the checkpoint two ahead of the kart's
// current one (CKPT; the CPUs' ENPT route when that fails), the item button pressed every few seconds, and
// a short reverse when the kart has not moved for a while. The race stays deterministic
// with the same seeds `--race-cpu` uses, so its result hash is a regression baseline.
// MKW100_AUTO_ROUTE=<units> steers at the point that far ahead on the CPUs' route instead: the checkpoints'
// midpoints cut across bends (on DS Yoshi Falls the kart fell off there and needed twice the CPUs' time).

#include "auto_driver.h"
#include "save_state.h"

#include "boot_race.h"
#include "memory.h"
#include "hle/race_studio.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>
#include "hle/netplay.h"
#include "hle/pow_manager.h"

namespace {

constexpr uint32_t kRaceinfoGlobal = 0x809BD730;     // Raceinfo*: players** at +0xC, stage at +0x28
constexpr uint32_t kRaceinfoStage = 0x28;            // u32, 2 once the race is running
constexpr uint32_t kRaceinfoPlayerCheckpoint = 0xA;  // u16, the racer's current checkpoint
constexpr uint32_t kKartManager = 0x809C18F8;        // Kart::Manager*: KartPlayer** at +0x20
constexpr uint32_t kKmpManager = 0x809BD6E8;         // KMP::Manager*: Section<CKPT>* at +0x20
constexpr uint32_t kKmpCkptSection = 0x20;           // Holder** at +0, u16 count at +4
constexpr uint32_t kCkptRight = 0x8;                 // CKPT: Vec2 left (x, z) at +0, Vec2 right
constexpr uint32_t kCkptNext = 0x13;                 // u8, 0xFF on the last checkpoint
constexpr uint32_t kLookAhead = 2;                   // checkpoints ahead of the current one
constexpr uint32_t kKmpEnphSection = 0xC;            // PointGroup {u8 start, length, prev[6], next[6]}
constexpr uint32_t kKmpEnptSection = 0x10;           // ENPT: Vec3 position, float width (0x14)
constexpr float kRouteAhead = 2500.0f;               // units ahead on the route, about half a second

constexpr uint32_t kItemPeriod = 240;                // frames between item presses
constexpr uint32_t kStuckFrames = 90;                // moved less than kStuckDistance in this long: back up
constexpr float kStuckDistance = 200.0f;
constexpr uint32_t kReverseFrames = 60;

uint32_t g_frame = 0;
uint32_t g_lastProgressFrame = 0;
float g_stuckX = 0, g_stuckZ = 0;
uint32_t g_reverseUntil = 0;
MKW_SAVE_STATE(g_frame, g_lastProgressFrame, g_stuckX, g_stuckZ, g_reverseUntil);
struct AutoOwnState { uint32_t frame = 0, progress = 0, reverse = 0; float x = 0, z = 0; };
std::array<AutoOwnState, 4> g_autoLocals{};  // FillLocalPads: the values above for players 2 to 4
MKW_SAVE_STATE(g_autoLocals);
struct AutoPowState { uint32_t pressed = 0, until = 0; bool dodged = false; };
std::array<AutoPowState, 4> g_autoPow{};  // AutoDodgePow
MKW_SAVE_STATE(g_autoPow);
std::chrono::steady_clock::time_point g_finishedAt{};  // of this race; none before the finish

bool InGuestRam(uint32_t address) {
    return Memory::IsObjectRam(address);
}

// Kart::Link::GetKartPosition (0x8059020C) and GetMtx (0x80590264), read directly.
bool KartPose(uint32_t kart, float& x, float& y, float& z, float& forwardX, float& forwardZ) {
    const uint32_t pointers = Memory::Read32(kart);
    if (!InGuestRam(pointers)) return false;
    const uint32_t body = Memory::Read32(pointers + 8);
    if (!InGuestRam(body)) return false;
    const uint32_t holder = Memory::Read32(body + 0x90);
    if (!InGuestRam(holder)) return false;
    const uint32_t physics = Memory::Read32(holder + 4);
    if (!InGuestRam(physics)) return false;
    x = Memory::ReadFloat32(physics + 0x68);
    y = Memory::ReadFloat32(physics + 0x6C);
    z = Memory::ReadFloat32(physics + 0x70);
    const uint32_t mtx = holder + 0x9C;  // Mtx34, the kart's +Z axis is its forward
    forwardX = Memory::ReadFloat32(mtx + 0x08);
    forwardZ = Memory::ReadFloat32(mtx + 0x28);
    return std::isfinite(x) && std::isfinite(z) && std::isfinite(forwardX) && std::isfinite(forwardZ);
}

// Midpoint of checkpoint `index`'s left and right points, `ahead` links further along.
bool CheckpointTarget(uint32_t index, uint32_t ahead, float& x, float& z) {
    const uint32_t manager = Memory::Read32(kKmpManager);
    if (!InGuestRam(manager)) return false;
    const uint32_t section = Memory::Read32(manager + kKmpCkptSection);
    if (!InGuestRam(section)) return false;
    const uint32_t count = Memory::Read16(section + 4);
    const uint32_t holders = Memory::Read32(section);
    if (count == 0 || index >= count || !InGuestRam(holders)) return false;
    for (uint32_t i = 0; i < ahead; ++i) {
        const uint32_t raw = Memory::Read32(Memory::Read32(holders + index * 4));
        const uint32_t next = Memory::Read8(raw + kCkptNext);
        index = next >= count ? 0 : next;
    }
    const uint32_t raw = Memory::Read32(Memory::Read32(holders + index * 4));
    x = 0.5f * (Memory::ReadFloat32(raw) + Memory::ReadFloat32(raw + kCkptRight));
    z = 0.5f * (Memory::ReadFloat32(raw + 4) + Memory::ReadFloat32(raw + kCkptRight + 4));
    return true;
}

uint32_t Raw(uint32_t section, uint32_t index) {
    return Memory::Read32(Memory::Read32(Memory::Read32(section) + index * 4));
}

// The point `ahead` units on along the CPUs' route from where the kart is beside it (a little further when it is far from
// it), on the paths CPUs take without a mushroom (a point with setting 1, +0x10, = 1 needs one). A point's holder has
// its record at +4, a path's and a checkpoint's at +0.
struct AutoRoutePoint { float x = 0, y = 0, z = 0; uint32_t next = 0; bool drivable = false; };

bool RouteTarget(float x, float y, float z, float ahead, float& tx, float& tz) {
    const uint32_t manager = Memory::Read32(kKmpManager);
    if (!InGuestRam(manager)) return false;
    const uint32_t points = Memory::Read32(manager + kKmpEnptSection);
    const uint32_t paths = Memory::Read32(manager + kKmpEnphSection);
    if (!InGuestRam(points) || !InGuestRam(paths)) return false;
    const uint32_t count = Memory::Read16(points + 4), groups = Memory::Read16(paths + 4);
    std::vector<AutoRoutePoint> route(count);
    std::vector<uint8_t> withoutItem(groups, 0);
    for (uint32_t g = 0; g < groups; ++g) {
        const uint32_t raw = Raw(paths, g), first = Memory::Read8(raw), end = first + Memory::Read8(raw + 1);
        if (first == end || end > count) continue;
        withoutItem[g] = 1;
        for (uint32_t i = first; i < end; ++i) {
            const uint32_t point = Memory::Read32(Memory::Read32(Memory::Read32(points) + i * 4) + 4);
            route[i] = {Memory::ReadFloat32(point), Memory::ReadFloat32(point + 4), Memory::ReadFloat32(point + 8), i + 1, false};
            if (Memory::Read16(point + 0x10) == 1) withoutItem[g] = 0;
        }
    }
    for (uint32_t g = 0; g < groups; ++g) {
        if (!withoutItem[g]) continue;
        const uint32_t raw = Raw(paths, g), first = Memory::Read8(raw), end = first + Memory::Read8(raw + 1);
        for (uint32_t i = first; i < end; ++i) route[i].drivable = true;
        route[end - 1].next = count;
        for (uint32_t k = 0; k < 6 && route[end - 1].next == count; ++k) {
            const uint32_t next = Memory::Read8(raw + 8 + k);  // 0xFF for none
            if (next < groups && withoutItem[next]) route[end - 1].next = Memory::Read8(Raw(paths, next));
        }
    }
    uint32_t at = count;
    float best = 1e30f, along = 0, off = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const AutoRoutePoint& a = route[i];
        if (!a.drivable || a.next >= count) continue;
        const AutoRoutePoint& b = route[a.next];
        const float dx = b.x - a.x, dz = b.z - a.z, length2 = dx * dx + dz * dz;
        const float t = length2 > 1 ? std::clamp(((x - a.x) * dx + (z - a.z) * dz) / length2, 0.0f, 1.0f) : 0.0f;
        const float ex = a.x + t * dx - x, ez = a.z + t * dz - z, ey = a.y + t * (b.y - a.y) - y;  // roads over each other
        const float error = ex * ex + ez * ez + 4 * ey * ey;
        if (error < best) { best = error; at = i; along = t; off = std::sqrt(ex * ex + ez * ez); }
    }
    if (at == count) return false;
    float left = ahead + 0.5f * off;
    for (uint32_t step = 0;; ++step) {
        const AutoRoutePoint& a = route[at];
        const AutoRoutePoint& b = route[a.next];
        const float length = std::max(1.0f, std::hypot(b.x - a.x, b.z - a.z)), rest = (1 - along) * length;
        if (left <= rest || step >= count || b.next >= count) {
            const float t = std::min(along + left / length, 1.0f);
            tx = a.x + t * (b.x - a.x);
            tz = a.z + t * (b.z - a.z);
            return true;
        }
        left -= rest;
        at = a.next;
        along = 0;
    }
}

float SteerSign() {
    static const float sign = [] {
        const char* value = std::getenv("MKW100_AUTO_STEER_SIGN");
        return value && value[0] == '-' ? -1.0f : 1.0f;
    }();
    return sign;
}

// The press that dodges a POW Block: trick input 1, D-pad up on a GameCube pad (GCNController::UpdateImpl 0x805201B0), counted on
// the frame it goes down. It holds for 10 race frames (Kart::Movement +0x152, set at 0x80581118; ApplyPOWDamage 0x80568064 asks for
// it), and within 8 frames of the hit it still works (0x80581124). The game's own computer racers give the same input one frame
// before the last shock (0x8072A7A0). Here it comes 4 frames before, as the pad is read ahead of the race. Karts and bikes alike, but
// a bike also starts a wheelie with it, in which it turns badly: D-pad down (input 2) ends that as soon as the game lets it, after 20
// frames (MovementBike::TryStartWheelie 0x80588798). In the air nothing hits, so nothing is pressed.
uint32_t AutoDodgePow(uint32_t player, uint32_t kart) {
    constexpr uint32_t kGround = 0x40000, kWheelie = 0x20000000, kPowDamage = 11;
    constexpr int32_t kBefore = 4;
    const uint32_t pointers = Memory::Read32(kart);
    if (player >= g_autoPow.size() || !InGuestRam(pointers)) return 0;
    const uint32_t state = Memory::Read32(pointers + 4), damage = Memory::Read32(pointers + 0x2C);
    if (!InGuestRam(state) || !InGuestRam(damage)) return 0;
    AutoPowState& own = g_autoPow[player];
    const uint32_t bits = Memory::Read32(state + 4);
    const int32_t left = PowBlock::FramesUntilSmash(player);
    if (left == PowBlock::kNoPow || left > kBefore) own.dodged = false;
    if (g_frame < own.until) return PAD_BUTTON_UP;
    // Landed in the shock, so that it hit before the press: not dodged yet (+0xCC & 2), in its first frames (+0xC4).
    const bool late = Memory::Read32(damage + 0x1C) == kPowDamage && Memory::Read32(damage + 0xC4) < 6 && (Memory::Read16(damage + 0xCC) & 2) == 0;
    const uint32_t since = own.pressed != 0 ? g_frame - own.pressed : 1000;
    const bool early = left >= 0 && left <= kBefore && !own.dodged && (bits & kGround) != 0;  // kNoPow is more than kBefore
    if (early || (late && since > 3)) {  // the hit throws the kart up: late counts in the air too
        own = {g_frame, g_frame + 2, true};
        RT_LOGF("race-auto", "player %u dodges the POW, %s the shock\n", player + 1, early ? "just before" : "just after");
        return PAD_BUTTON_UP;
    }
    return since < 90 && (bits & kWheelie) != 0 && since % 4 < 2 ? PAD_BUTTON_DOWN : 0;
}

// Tests (MKW100_AUTO_POW set): how each POW hit on the racer ended.
void AutoPowResult(uint32_t player, uint32_t kart) {
    const uint32_t pointers = Memory::Read32(kart), damage = InGuestRam(pointers) ? Memory::Read32(pointers + 0x2C) : 0;
    if (!InGuestRam(damage) || Memory::Read32(damage + 0x1C) != 11 || Memory::Read32(damage + 0xC4) != 9) return;  // the press counts for 8 frames
    RT_LOGF("race-auto", "player %u was hit by the POW, %s\n", player + 1, (Memory::Read16(damage + 0xCC) & 2) != 0 ? "dodged" : "not dodged");
}

// The race runs and is not paused: its frame count goes on.
bool StudioRaceRuns() {
    static uint32_t last = 0, still = 0;
    MKW_SAVE_STATE_OWN(last, still);
    const uint32_t raceinfo = Memory::Read32(kRaceinfoGlobal);
    if (!InGuestRam(raceinfo) || Memory::Read32(raceinfo + kRaceinfoStage) != 2) return false;
    const uint32_t frames = Memory::Read32(raceinfo + 0x20);
    still = frames == last ? still + 1 : 0;
    last = frames;
    return still < 3;
}

} // namespace

// With both tests on, the written keys go through the menus first and the driver takes over after the last of them.
static bool g_menuKeysFirst = std::getenv("MKW100_TEST_MENU_KEYS") != nullptr;
void AutoDriver::MenuKeysDone() { g_menuKeysFirst = false; }

bool AutoDriver::MenuAuto() {
    static const bool on = std::getenv("MKW100_TEST_MENU_AUTO") != nullptr;
    return on;
}

void AutoDriver::FillLocalPads(PADStatus* statuses) {
    static const uint32_t locals = [] { const char* t = std::getenv("MKW100_TEST_SPLIT_PADS"); return t ? uint32_t(std::strtoul(t, nullptr, 0)) : 0u; }();
    for (uint32_t i = 1; i < std::min<uint32_t>(locals, 4); ++i) {
        AutoOwnState& own = g_autoLocals[i];
        const auto swap = [&] {
            std::swap(own.frame, g_frame);
            std::swap(own.progress, g_lastProgressFrame);
            std::swap(own.reverse, g_reverseUntil);
            std::swap(own.x, g_stuckX);
            std::swap(own.z, g_stuckZ);
        };
        swap();
        FillPad(statuses[i], i);
        swap();
    }
}

void AutoDriver::FillPad(PADStatus& status, uint32_t player) {
    if (g_menuKeysFirst) return;
    // Tests: MKW100_TEST_MENU_AUTO drives the same way without a boot race: it taps A through the
    // title screen and menus (their default choices: Grand Prix, 50cc, the first cup), drives the
    // races and taps through the results, so a series started from the menus runs to its end.
    // Race studio (hle/race_studio.cpp): it drives for the player while the race runs, on the CPUs' route, and only as long
    // as they want; the menus, the start, a pause and the results are the player's.
    const bool studio = RaceStudio::ComputerDrives();
    if (studio ? !StudioRaceRuns() : (!BootRace::AutoDriven() || BootRace::Studio()) && !MenuAuto()) {
        // A race to watch needs no controller: without one the game would stop at its "controller disconnected" screen.
        if (BootRace::Studio() && player == 0 && status.err != PAD_ERR_NONE) {
            status = PADStatus{};
            status.err = PAD_ERR_NONE;
        }
        return;
    }
    ++g_frame;
    const PADStatus own = status;
    status = PADStatus{};
    status.err = PAD_ERR_NONE;

    // Tests: MKW100_TEST_AWARD_HOLD presses nothing during the award ceremony (game mode 11), so
    // its results page stays up for a screenshot instead of being skipped.
    static const bool holdAward = std::getenv("MKW100_TEST_AWARD_HOLD") != nullptr;
    if (holdAward) {
        const uint32_t racedata = Memory::Read32(0x809BD728);
        if (InGuestRam(racedata) && Memory::Read32(racedata + 0x20 + 0xB50) == 11) return;
    }

    const uint32_t raceinfo = Memory::Read32(kRaceinfoGlobal);
    const uint32_t kartManager = Memory::Read32(kKartManager);
    if (!InGuestRam(raceinfo) || !InGuestRam(kartManager)) {
        // Outside a race: tap A so any screen waiting for a press moves on. A game playing netplay's
        // in-game room by itself waits in the main menu: a tap there would leave it. The online pages'
        // test (MKW100_NETPLAY_WFC_TEST) presses its own buttons there.
        if (Netplay::AutoMenu() || Netplay::WfcTestPad() >= 0) return;
        status.button = (g_frame / 15) % 2 == 0 ? PAD_BUTTON_A : 0;
        return;
    }
    const uint32_t stage = Memory::Read32(raceinfo + kRaceinfoStage);
    if (stage <= 2) g_finishedAt = {};
    if (stage < 2) {
        // Countdown: holding A early would burn out. Netplay tests (MKW100_NETPLAY_COUNTDOWN_INPUT=1):
        // each human holds A in its own pattern, as players do, so a countdown input that lockstep
        // does not carry desyncs the test.
        static const bool countdownInput = std::getenv("MKW100_NETPLAY_COUNTDOWN_INPUT") != nullptr;
        if (countdownInput && stage == 1 && Netplay::Active()) {
            const uint32_t frames = Memory::Read32(raceinfo + 0x20);
            if ((frames / 24 + Netplay::LocalSlot()) % 3 == 0) status.button = PAD_BUTTON_A;
        }
        return;
    }
    if (stage > 2) {  // finished: tap A through the results pages
        // MKW100_TEST_RESULTS_PAD=<seconds>: for that long after the finish the pad is the player's own,
        // to look through the results of a race this drove.
        static const std::chrono::seconds ownPad{[] { const char* t = std::getenv("MKW100_TEST_RESULTS_PAD"); return t ? std::atoi(t) : 0; }()};
        const auto now = std::chrono::steady_clock::now();
        if (g_finishedAt == std::chrono::steady_clock::time_point{}) g_finishedAt = now;
        // MKW100_TEST_RESULTS_DPAD=<seconds> (tests): that long after the finish, once, it uses the results list's D-pad:
        // three taps down, down held for four seconds, right twice, left once, two taps up. "[local-vs] results: row" in the log.
        static const int dpadAt = [] { const char* t = std::getenv("MKW100_TEST_RESULTS_DPAD"); return t ? std::atoi(t) : 0; }();
        if (dpadAt > 0) {
            static uint32_t dpadFrame = 0;
            MKW_SAVE_STATE_OWN(dpadFrame);
            if (now - g_finishedAt < std::chrono::seconds(dpadAt)) {
                dpadFrame = 0;
                return;
            }
            struct Press { uint32_t from, to; u16 button; };
            static constexpr Press kPresses[] = {{0, 8, PAD_BUTTON_DOWN}, {40, 48, PAD_BUTTON_DOWN}, {80, 88, PAD_BUTTON_DOWN}, {140, 380, PAD_BUTTON_DOWN},
                                                 {440, 448, PAD_BUTTON_RIGHT}, {480, 488, PAD_BUTTON_RIGHT}, {520, 528, PAD_BUTTON_LEFT},
                                                 {560, 568, PAD_BUTTON_UP}, {600, 608, PAD_BUTTON_UP}};
            const uint32_t at = dpadFrame++;
            for (const Press& press : kPresses) {
                if (at >= press.from && at < press.to) status.button = press.button;
            }
            return;
        }
        if (now - g_finishedAt < ownPad) {
            if (own.err == PAD_ERR_NONE) status = own;
            return;
        }
        status.button = (g_frame / 20) % 2 == 0 ? PAD_BUTTON_A : 0;
        return;
    }
    // Tests: MKW100_TEST_PAUSE=<race frame> pauses the race there for about three seconds: Start, then A on the pause
    // menu's first entry, which goes on.
    static const uint32_t pauseAt = [] { const char* t = std::getenv("MKW100_TEST_PAUSE"); return t ? uint32_t(std::strtoul(t, nullptr, 0)) : 0u; }();
    static uint32_t pausedAt = 0;
    MKW_SAVE_STATE_OWN(pausedAt);
    if (pauseAt != 0 && Memory::Read32(raceinfo + 0x20) >= pauseAt) {
        if (pausedAt == 0) pausedAt = g_frame;
        const uint32_t paused = g_frame - pausedAt;
        if (paused < 200) {
            status.button = paused < 5 ? PAD_BUTTON_START : paused >= 180 && paused < 185 ? PAD_BUTTON_A : 0;
            return;
        }
    }
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    const uint32_t player0 = InGuestRam(players) ? Memory::Read32(players + player * 4) : 0;
    const uint32_t karts = Memory::Read32(kartManager + 0x20);
    const uint32_t kart = InGuestRam(karts) ? Memory::Read32(karts + player * 4) : 0;
    if (!InGuestRam(player0) || !InGuestRam(kart)) {
        status.button = PAD_BUTTON_A;
        return;
    }

    // DIAG MKW100_AUTO_RACE_CLOCK=N: the item presses and the stuck check count race frames (Raceinfo
    // +0x20) plus N, not this driver's calls since boot: a netplay test race then comes out the same in
    // every run (the menus' length shifted every bot's item presses; watcher desync hunting), and N
    // picks another such race.
    static const char* raceClockText = std::getenv("MKW100_AUTO_RACE_CLOCK");
    static const bool raceClock = raceClockText != nullptr;
    static const uint32_t raceClockOffset = raceClock ? uint32_t(std::strtoul(raceClockText, nullptr, 0)) : 0;
    const uint32_t clock = raceClock ? Memory::Read32(raceinfo + 0x20) + raceClockOffset : g_frame;
    if (raceClock && clock < g_lastProgressFrame) {  // a new race
        g_lastProgressFrame = clock;
        g_reverseUntil = 0;
    }
    const uint32_t checkpoint = Memory::Read16(player0 + kRaceinfoPlayerCheckpoint);
    float x = 0, y = 0, z = 0, fx = 0, fz = 1, tx = 0, tz = 0;
    float steer = 0.0f;
    const bool posed = KartPose(kart, x, y, z, fx, fz);
    if (posed && clock - g_lastProgressFrame >= kStuckFrames) {
        const float mx = x - g_stuckX, mz = z - g_stuckZ;
        if (mx * mx + mz * mz < kStuckDistance * kStuckDistance && g_reverseUntil < clock) {
            g_reverseUntil = clock + kReverseFrames;
        }
        g_stuckX = x; g_stuckZ = z; g_lastProgressFrame = clock;
    }
    static const float routeAhead = [] { const char* t = std::getenv("MKW100_AUTO_ROUTE"); return t ? std::strtof(t, nullptr) : 0.0f; }();
    const float onRoute = studio && routeAhead <= 0 ? 1800.0f : routeAhead;
    if (posed && ((onRoute > 0 && RouteTarget(x, y, z, onRoute, tx, tz)) || CheckpointTarget(checkpoint, kLookAhead, tx, tz) ||
                  RouteTarget(x, y, z, kRouteAhead, tx, tz))) {
        const float dx = tx - x, dz = tz - z;
        const float length = std::sqrt(dx * dx + dz * dz);
        const float flen = std::sqrt(fx * fx + fz * fz);
        if (length > 1.0f && flen > 1e-3f) {
            // Signed angle from forward to the target in the ground plane.
            const float cross = (fx * dz - fz * dx) / (length * flen);
            const float dot = (fx * dx + fz * dz) / (length * flen);
            steer = SteerSign() * std::atan2(cross, dot) * 2.0f;  // full lock at ~30 degrees
        }
    }
    const bool reversing = clock < g_reverseUntil;
    if (reversing) {
        steer = -steer;
    }
    steer = std::clamp(steer, -1.0f, 1.0f);
    status.stickX = static_cast<s8>(std::lround(steer * 100.0f));
    status.button = reversing ? PAD_BUTTON_B : PAD_BUTTON_A;
    if (!reversing && clock % kItemPeriod < 2) {
        status.button |= PAD_TRIGGER_L;
        status.triggerL = 255;
    }
    // MKW100_AUTO_POW=1 or 0: dodge POW Blocks or not. As it comes only when driving for the player (F9), so that the results of
    // --race-auto tests stay the same; recordings switch it on.
    static const int dodge = [] { const char* t = std::getenv("MKW100_AUTO_POW"); return t ? std::atoi(t) : -1; }();
    if (dodge < 0 ? studio : dodge != 0) status.button |= AutoDodgePow(player, kart);
    if (dodge >= 0) AutoPowResult(player, kart);
    if (studio && own.err == PAD_ERR_NONE) {  // still the player's: pause, look back, use an item
        status.button |= own.button & (PAD_BUTTON_START | PAD_BUTTON_X | PAD_TRIGGER_L | PAD_TRIGGER_R | PAD_TRIGGER_Z);
        status.triggerL = std::max(status.triggerL, own.triggerL);
    }
    if (g_frame % 600 == 0) {
        RT_LOGF("race-auto", "frame %u (race frame %u) checkpoint %u pos (%.0f, %.0f) target (%.0f, %.0f) steer %d%s\n", g_frame,
                Memory::Read32(raceinfo + 0x20), checkpoint, x, z, tx, tz, int(status.stickX), reversing ? " reversing" : "");
    }
}
