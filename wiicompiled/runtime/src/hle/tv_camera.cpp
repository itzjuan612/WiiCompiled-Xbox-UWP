// mkw100: see tv_camera.h.
//
// The game's race camera goes on following the player's racer. When it has worked out where it is (RaceCamera::Update), its view is
// made from the position (+0x64), the point it looks at (+0x70) and up (+0x7C): here those of our own camera take their place. They
// stay until the next RaceCamera::Update, so that everything that asks for the camera in between (what is drawn, how far karts
// are, sound) gets ours; then the game gets its own back, which it goes on from.

#include "hle/tv_camera.h"
#include "save_state.h"

#include "abi_bridge.h"
#include "guest_abi/player_slots.h"
#include "guest_abi/wide_bytes.h"
#include "guest_function_imports.h"
#include "hle/chaos.h"
#include "hle/knockout.h"
#include "hle/netplay.h"
#include "hle/race_studio.h"
#include "hle/start_grid.h"
#include "hle/tv_sound.h"
#include "local_vs.h"
#include "memory.h"
#include "runtime_log.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t kTvRacedata = 0x809BD728;     // Racedata*: racers +0x24
constexpr uint32_t kTvRaceinfo = 0x809BD730;     // Raceinfo*: frames +0x20, stage +0x28 (2: the race runs)
constexpr uint32_t kTvLaps = 0x20 + 0xB48 + 0x25;  // Racedata: u8, the race's laps (race_laps.cpp)
constexpr uint32_t kTvKarts = 0x809C18F8;        // Kart::Manager*: array of karts +0x20
constexpr uint32_t kTvCameraManager = 0x809C19B8;  // RaceCameraMgr*: array of cameras +0x14
constexpr uint32_t kTvOnRespawn = 0x805A49BC;    // RaceCamera::OnRespawn(this): at once behind its kart
constexpr uint32_t kTvPosition = 0x64;           // EGG::LookAtCamera: position, target, up

constexpr std::array<const char*, TvCamera::kViews> kTvNames{{"Behind you", "Behind the leader", "The biggest crowd", "TV: a new view every few seconds"}};
constexpr std::array<std::string_view, TvCamera::kViews> kTvWords{{"you", "leader", "crowd", "tv"}};

// How a view follows its kart, in course units: behind (in front if negative) and above it, and how far above it it looks.
struct TvShot { TvCamera::View who; float behind, above, look; };
constexpr TvShot kTvBehind{TvCamera::kLeader, 620, 230, 110};
constexpr TvShot kTvAbove{TvCamera::kCrowd, 1700, 1000, 0};
constexpr std::array<TvShot, 4> kTvTurns{{kTvBehind, kTvAbove, {TvCamera::kLeader, -900, 330, 60}, {TvCamera::kYou, 620, 230, 110}}};
constexpr uint32_t kTvTurn = 8 * 60;      // race steps for each
constexpr uint32_t kTvCrowdAgain = 600;   // the crowd view looks for a bigger one this often
// The leader's view stays g_tvStay with a racer who has lost the lead: what happened to them is worth seeing. When the leader is
// g_tvFinal from the finish it changes over at once, so that the winner is seen coming in.
constexpr uint32_t kTvFinalStay = 60;  // even then each is shown this long
constexpr uint32_t kTvGo = 241;        // the race frame of GO
constexpr float kTvNear = 3000.0f;
constexpr float kTvBall = 40.0f, kTvLeast = 0.25f;  // walls: the camera's size; it comes no nearer than this share of its way
constexpr float kTvSteep = 0.45f;     // a kart going down or up steeper than this: the camera keeps to this
constexpr float kTvWaits = 6000.0f;   // it watches a fall from where it was, up to this far away
constexpr uint32_t kTvGlide = 30;     // the way over to a kart nearer than kTvNear
constexpr uint32_t kTvFinish = 300;  // this long with a racer who has finished
constexpr float kTvCell = 2500.0f;        // a crowd: karts on a square this big

std::atomic<int> g_tvView{TvCamera::kYou};
std::atomic<uint32_t> g_tvStay{8 * 60};   // --race-camera-stay, in race steps
std::atomic<uint32_t> g_tvFrom{0};       // --race-camera-from: your own view until so long after GO
std::atomic<uint32_t> g_tvOwnEvery{0}, g_tvOwnFor{0};  // --race-camera-own: from the leader's view back to your own for a while
std::atomic<uint32_t> g_tvFinal{5 * 60};  // --race-camera-finish; 0: off

// Game thread.
struct Tv {
    uint32_t raceinfo = 0, frame = 0;
    uint32_t turnSince = 0;   // --race-camera-own: the race frame this turn began at, yours or the leader's
    bool ownTurn = false;
    int view = TvCamera::kYou;
    TvShot shot = kTvBehind;
    bool on = false;          // the camera is ours
    bool cut = true;          // the next picture starts a new view
    uint32_t racer = 0, turn = 0, since = 0, placed = 0;
    uint32_t finished = 0;    // the race frame the filmed racer was first seen to have finished at
    uint32_t lostSince = 0;   // since when somebody else leads; 0: nobody
    uint32_t from = 0;        // gliding over from this racer, which began at since
    bool glides = false;
    std::array<float, 3> along{0, 0, 1};  // where the kart is heading, slowly followed
    float reach = 1.0f;       // how much of the way back to its place the camera has: less where a wall or the road is in between
    bool falls = false;       // the kart fell or is being put back: the camera waits where it was
    std::array<float, 3> stands{};
    bool swapped = false;
    std::array<uint32_t, 9> own{};        // the game's position, target and up
};
Tv g_tv;
std::array<Tv, 4> g_tvSplit{};  // split screen: for a player who is knocked out, on their own part of the screen
MKW_SAVE_STATE(g_tv, g_tvSplit);

struct TvVec { float x = 0, y = 0, z = 0; };
TvVec TvRead(uint32_t at) { return {Memory::ReadFloat32(at), Memory::ReadFloat32(at + 4), Memory::ReadFloat32(at + 8)}; }

uint32_t TvPointers(uint32_t racer) {
    const uint32_t manager = Memory::Read32(kTvKarts);
    const uint32_t karts = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    const uint32_t kart = Memory::IsObjectRam(karts) ? Memory::Read32(karts + 4 * racer) : 0;
    const uint32_t pointers = Memory::IsObjectRam(kart) ? Memory::Read32(kart) : 0;
    return Memory::IsObjectRam(pointers) ? pointers : 0;
}

// The kart's place (its body's physics, as chaos.cpp reads it) and the direction it moves in, which the game's camera follows too.
bool TvKart(uint32_t racer, TvVec& at, TvVec& along) {
    const uint32_t pointers = TvPointers(racer);
    const uint32_t body = pointers != 0 ? Memory::Read32(pointers + 8) : 0, movement = pointers != 0 ? Memory::Read32(pointers + 0x28) : 0;
    const uint32_t holder = Memory::IsObjectRam(body) ? Memory::Read32(body + 0x90) : 0;
    const uint32_t physics = Memory::IsObjectRam(holder) ? Memory::Read32(holder + 4) : 0;
    if (!Memory::IsObjectRam(physics) || !Memory::IsObjectRam(movement)) return false;
    at = TvRead(physics + 0x68);
    along = TvRead(movement + 0x80);
    return std::isfinite(at.x + at.y + at.z) && std::isfinite(along.x + along.y + along.z);
}

// Fell off, until Lakitu has it. (The low bits of +8 are also set for a kart that was hit: the camera stayed behind after every POW.)
bool TvPutBack(uint32_t racer) {
    const uint32_t pointers = TvPointers(racer), state = pointers != 0 ? Memory::Read32(pointers + 4) : 0;
    return Memory::IsObjectRam(state) && ((Memory::Read32(state + 0x4) & 0x10u) != 0);
}

// How much of the way from `from` to `to` is free of walls and road, from kTvLeast to 1.
float TvFree(CpuContext* ctx, const TvVec& from, const TvVec& to, float size) {
    const float x = to.x - from.x, y = to.y - from.y, z = to.z - from.z, length = std::sqrt(x * x + y * y + z * z);
    const float radius = kTvBall * std::min(size, 1.0f), step = radius * 1.5f;
    for (float d = step; d < length + step; d += step) {
        const float way = std::min(d, length) / length;
        if (StartGrid::Meets(ctx, from.x + x * way, from.y + y * way, from.z + z * way, radius)) return std::max((d - step) / length, kTvLeast);
    }
    return 1.0f;
}

bool TvFinished(uint32_t raceinfo, uint32_t racer) {
    const uint32_t players = Memory::Read32(raceinfo + 0xC), player = Memory::IsObjectRam(players) ? Memory::Read32(players + 4 * racer) : 0;
    return Memory::IsObjectRam(player) && (Memory::Read32(player + 0x38) & 2) != 0;
}

bool TvWinnerIn(uint32_t raceinfo, uint32_t racers) {
    const uint32_t ranking = Memory::Read32(raceinfo + 0x18), id = Memory::IsObjectRam(ranking) ? WideBytes::Read(ranking) : racers;
    return id < racers && TvFinished(raceinfo, id);
}

// The racer in the best place who is still driving.
uint32_t TvLeader(uint32_t raceinfo, uint32_t racers) {
    const uint32_t players = Memory::Read32(raceinfo + 0xC), ranking = Memory::Read32(raceinfo + 0x18);
    if (!Memory::IsObjectRam(players) || !Memory::IsObjectRam(ranking)) return 0;
    for (uint32_t place = 0; place < racers; ++place) {
        const uint32_t id = WideBytes::Read(ranking + place);
        const uint32_t player = id < racers ? Memory::Read32(players + 4 * id) : 0;
        if (Memory::IsObjectRam(player) && (Memory::Read32(player + 0x38) & 2) == 0) return id;
    }
    return 0;
}

// The kart nearest to the middle of the fullest square, and how full that is.
uint32_t TvCrowd(uint32_t racers, uint32_t& size) {
    struct Square { uint32_t karts = 0; double x = 0, z = 0; };
    std::unordered_map<uint64_t, Square> squares;
    struct Kart { uint32_t id; uint64_t square; float x, z; };
    std::vector<Kart> karts;
    karts.reserve(racers);
    for (uint32_t id = 0; id < racers; ++id) {
        TvVec at, along;
        if (Knockout::Out(id) || !TvKart(id, at, along)) continue;
        const uint64_t key = uint64_t(uint32_t(int32_t(std::floor(at.x / kTvCell)))) << 32 | uint32_t(int32_t(std::floor(at.z / kTvCell)));
        Square& square = squares[key];
        ++square.karts;
        square.x += at.x;
        square.z += at.z;
        karts.push_back({id, key, at.x, at.z});
    }
    size = 0;
    uint64_t fullest = 0;
    Square most;
    for (const auto& [key, square] : squares) {
        if (square.karts > most.karts || (square.karts == most.karts && key < fullest)) { most = square; fullest = key; }
    }
    uint32_t best = 0;
    double nearest = 1e30;
    for (const Kart& kart : karts) {
        if (kart.square != fullest) continue;
        const double dx = kart.x - most.x / most.karts, dz = kart.z - most.z / most.karts, away = dx * dx + dz * dz;
        if (away < nearest) { nearest = away; best = kart.id; }
    }
    size = most.karts;
    return best;
}

void TvShow(Tv& tv, const TvShot& shot, uint32_t racer, uint32_t frame) {
    tv.shot = shot;
    tv.racer = racer;
    tv.since = frame;
    tv.finished = 0;
    tv.lostSince = 0;
    tv.glides = false;
    tv.cut = true;
}

void TvGiveBack(Tv& tv, uint32_t camera) {
    if (!tv.swapped) return;
    tv.swapped = false;
    for (uint32_t i = 0; i < 9; ++i) Memory::Write32(camera + kTvPosition + 4 * i, tv.own[i]);
}

float TvApart(uint32_t a, uint32_t b) {
    TvVec p, q, along;
    if (!TvKart(a, p, along) || !TvKart(b, q, along)) return 1e30f;
    return std::sqrt((p.x - q.x) * (p.x - q.x) + (p.y - q.y) * (p.y - q.y) + (p.z - q.z) * (p.z - q.z));
}

// Whether the racer is about to finish: the way left at their own pace so far.
bool TvAlmostIn(uint32_t raceinfo, uint32_t racer, uint32_t frame, uint32_t within = g_tvFinal) {
    const uint32_t players = Memory::Read32(raceinfo + 0xC);
    const uint32_t player = Memory::IsObjectRam(players) ? Memory::Read32(players + 4 * racer) : 0;
    if (within == 0 || frame <= kTvGo || !Memory::IsObjectRam(player)) return false;
    const float done = Memory::ReadFloat32(player + 0xC) - 1.0f;  // laps
    const float left = float(Memory::Read8(Memory::Read32(kTvRacedata) + kTvLaps)) - done;
    return done > 0.5f && left > 0 && left * float(frame - kTvGo) < float(within) * done;
}

// Not the race of tv any more, or not running: left to the menu, or a new one that has not stepped yet.
bool TvSameRace(const Tv& tv = g_tv) {
    const uint32_t raceinfo = Memory::Read32(kTvRaceinfo);
    return Memory::IsObjectRam(raceinfo) && raceinfo == tv.raceinfo && Memory::Read32(raceinfo + 0x20) >= tv.frame;
}

uint32_t TvRaceCamera(uint32_t screen = 0) {
    const uint32_t manager = Memory::Read32(kTvCameraManager);
    const uint32_t cameras = Memory::IsObjectRam(manager) ? Memory::Read32(manager + 0x14) : 0;
    return Memory::IsObjectRam(cameras) ? Memory::Read32(cameras + 4 * screen) : 0;
}

// Split screen: whoever is knocked out watches the leader on their own part of the screen; the others keep theirs.
void TvSplitFrame(uint32_t raceinfo, uint32_t frame, uint32_t stage, uint32_t racers) {
    const uint32_t locals = Netplay::Active() ? 0 : std::min<uint32_t>(LocalVs::LocalPlayers(), uint32_t(g_tvSplit.size()));
    for (uint32_t i = 0; i < g_tvSplit.size(); ++i) {
        Tv& tv = g_tvSplit[i];
        if (raceinfo != tv.raceinfo || frame < tv.frame) {
            tv = Tv{};
            tv.raceinfo = raceinfo;
        }
        tv.frame = frame;
        if (locals < 2 || i >= locals || stage < 2 || racers < 2 || !Knockout::Out(i)) {
            tv.on = false;
            continue;
        }
        if (tv.on && (stage > 2 || (!Knockout::Out(tv.racer) && TvFinished(raceinfo, tv.racer)))) continue;  // stays with the winner
        const uint32_t leader = TvLeader(raceinfo, racers);
        if (tv.on && leader == tv.racer) {
            tv.lostSince = 0;
            continue;
        }
        if (tv.on && !Knockout::Out(tv.racer)) {
            if (tv.lostSince == 0) tv.lostSince = frame;
            if (frame - tv.lostSince < g_tvStay) continue;
        }
        TvShow(tv, kTvBehind, leader, frame);
        tv.on = true;
        RT_LOGF("tv-camera", "race frame %u: player %u is out and watches racer %u\n", frame, i + 1, leader);
    }
}

} // namespace

const char* TvCamera::Name(int view) { return kTvNames[size_t(std::clamp(view, 0, kViews - 1))]; }
void TvCamera::Set(int view) { g_tvView = std::clamp(view, 0, kViews - 1); }
int TvCamera::Current() { return g_tvView; }

void TvCamera::DrawSettings() {
    if (Current() != kLeader) return;
    const auto seconds = [](const char* label, int least, int most, std::atomic<uint32_t>& steps) {
        int value = int(steps.load() / 60);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0f);
        if (ImGui::SliderInt(label, &value, least, most, value == 0 ? "Off" : "%d s", ImGuiSliderFlags_AlwaysClamp)) steps = uint32_t(value) * 60;
    };
    seconds("Stay with one who lost the lead", 0, 60, g_tvStay);
    seconds("Back to you every", 0, 120, g_tvOwnEvery);
    if (g_tvOwnEvery == 0) return;
    if (g_tvOwnFor == 0) g_tvOwnFor = 5 * 60;
    seconds("... for", 1, 60, g_tvOwnFor);
}

int TvCamera::ByWord(std::string_view word) {
    const auto it = std::find(kTvWords.begin(), kTvWords.end(), word);
    return it == kTvWords.end() ? -1 : int(it - kTvWords.begin());
}

bool TvCamera::ParseArgument(std::string_view arg) {
    // --race-camera-stay=<0..60 s>, --race-camera-finish=<0..30 s>, --race-camera-from=<0..60 s>
    const auto seconds = [&](std::string_view name, int most, std::atomic<uint32_t>& steps) {
        if (!arg.starts_with(name)) return false;
        const std::string_view text = arg.substr(name.size());
        int value = -1;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || end != text.data() + text.size() || value < 0 || value > most) {
            throw std::invalid_argument(std::string(name) + " expects a number of seconds from 0 to " + std::to_string(most));
        }
        steps = uint32_t(value) * 60;
        return true;
    };
    if (seconds("--race-camera-stay=", 60, g_tvStay) || seconds("--race-camera-finish=", 30, g_tvFinal) || seconds("--race-camera-from=", 60, g_tvFrom)) return true;
    if (constexpr std::string_view kOwn = "--race-camera-own="; arg.starts_with(kOwn)) {  // <every 1..600 s>:<for 1..60 s>
        unsigned every = 0, length = 0;
        char rest = 0;
        if (std::sscanf(std::string(arg.substr(kOwn.size())).c_str(), "%u:%u%c", &every, &length, &rest) != 2 || every < 1 || every > 600 || length < 1 || length > 60) {
            throw std::invalid_argument("--race-camera-own expects <every 1 to 600 seconds>:<for 1 to 60 seconds>, such as 20:5");
        }
        g_tvOwnEvery = every * 60;
        g_tvOwnFor = length * 60;
        return true;
    }
    constexpr std::string_view kStart = "--race-camera=";
    if (!arg.starts_with(kStart)) return false;
    const int view = ByWord(arg.substr(kStart.size()));
    if (view < 0) throw std::invalid_argument("--race-camera expects you, leader, crowd or tv");
    g_tvView = view;
    return true;
}

void TvCamera::RaceFrame(uint32_t raceinfo) {
    Tv& tv = g_tv;
    const uint32_t frame = Memory::Read32(raceinfo + 0x20), stage = Memory::Read32(raceinfo + 0x28);
    const uint32_t racedata = Memory::Read32(kTvRacedata);
    if (raceinfo != tv.raceinfo || frame < tv.frame) {
        tv = Tv{};
        tv.raceinfo = raceinfo;
    }
    tv.frame = frame;
    int view = g_tvView;
    if (g_tvFrom != 0 && frame < kTvGo + g_tvFrom) view = kYou;
    const uint32_t racers = Memory::IsObjectRam(racedata) ? std::min<uint32_t>(WideBytes::Read(racedata + 0x24), PlayerSlots::kMaxPlayers) : 0;
    TvSplitFrame(raceinfo, frame, stage, racers);
    if (view != kLeader) {
        tv.turnSince = frame;
        tv.ownTurn = false;
    } else if (g_tvOwnEvery != 0 && stage == 2 && racers > 1) {  // your own turn, but never when the winner comes in
        const uint32_t leader = TvLeader(raceinfo, racers), since = frame - tv.turnSince;
        const bool over = TvWinnerIn(raceinfo, racers);
        const bool change = tv.ownTurn ? since >= g_tvOwnFor || over || TvAlmostIn(raceinfo, leader, frame, 7 * 60)
                                       : since >= g_tvOwnEvery && !over && !TvAlmostIn(raceinfo, leader, frame, g_tvOwnFor + 9 * 60);
        if (change) {
            tv.ownTurn = !tv.ownTurn;
            tv.turnSince = frame;
            RT_LOGF("tv-camera", "race frame %u: %s\n", frame, tv.ownTurn ? "your own turn" : "back to the leader");
        }
        if (tv.ownTurn) view = kYou;
    }
    if (view == kYou && Knockout::Out(0)) view = kLeader;  // your own kart is gone
    // The race is over: the picture stays with whom it showed, until the results have their own.
    if (stage > 2 && tv.on && tv.view == kLeader && view == kLeader && !Knockout::Out(tv.racer)) return;
    if (view == kYou || stage != 2 || racers < 2 || Netplay::Active() || LocalVs::LocalPlayers() > 1) {
        tv.on = false;
        tv.view = kYou;
        return;
    }
    const auto look = [&](TvShot shot) {
        if (shot.who == kYou && Knockout::Out(0)) shot.who = kLeader;
        uint32_t size = 0;
        const uint32_t racer = shot.who == kLeader ? TvLeader(raceinfo, racers) : shot.who == kCrowd ? TvCrowd(racers, size) : 0;
        TvShow(tv, shot, racer, frame);
        RT_LOGF("tv-camera", "race frame %u: racer %u (%s%s)\n", frame, racer, shot.who == kLeader ? "the leader" : shot.who == kCrowd ? "the crowd, karts " : "you",
                shot.who == kCrowd ? std::to_string(size).c_str() : "");
    };
    if (view != tv.view) {
        tv.view = view;
        tv.turn = 0;
        look(view == kTv ? kTvTurns[0] : view == kCrowd ? kTvAbove : kTvBehind);
    } else if (view == kTv && frame - tv.since >= kTvTurn) {
        look(kTvTurns[++tv.turn % kTvTurns.size()]);
    } else if (view == kLeader && !Knockout::Out(tv.racer) && TvFinished(raceinfo, tv.racer)) {  // stay a moment with who has just come in
        if (tv.finished == 0) tv.finished = frame; else if (frame - tv.finished >= kTvFinish) look(kTvBehind);
    } else if (view == kLeader && !Knockout::Out(tv.racer) && TvWinnerIn(raceinfo, racers)) {
        // After the winner somebody finishes all the time: follow this one until they are in too.
    } else if (view == kLeader && !Knockout::Out(tv.racer)) {
        const uint32_t leader = TvLeader(raceinfo, racers), last = tv.racer;
        if (leader == last) {
            tv.lostSince = 0;
        } else {
            if (tv.lostSince == 0) tv.lostSince = frame;
            const bool final = frame - tv.since >= kTvFinalStay && TvAlmostIn(raceinfo, leader, frame);
            if (final || frame - tv.lostSince >= g_tvStay) {
                const float apart = TvApart(last, leader);
                if (final) RT_LOGF("tv-camera", "the leader is about to finish\n");
                look(kTvBehind);
                if (apart <= kTvNear) {
                    tv.from = last;
                    tv.glides = true;
                    tv.cut = false;
                    RT_LOGF("tv-camera", "gliding over from racer %u, %.0f away\n", last, double(apart));
                }
            }
        }
    } else if (view == kCrowd && frame - tv.since >= kTvCrowdAgain) {
        look(kTvAbove);
    } else if (Knockout::Out(tv.racer)) {
        look(tv.shot);
    }
    tv.on = true;
}

int TvCamera::Shown() { return g_tv.on && TvSameRace() ? int(g_tv.racer) : -1; }
int TvCamera::ShownOn(uint32_t screen) {
    if (screen < g_tvSplit.size() && g_tvSplit[screen].on && TvSameRace(g_tvSplit[screen])) return int(g_tvSplit[screen].racer);
    return screen == 0 ? Shown() : -1;
}
uint32_t TvCamera::Leader(uint32_t raceinfo, uint32_t racers) { return TvLeader(raceinfo, racers); }
TvCamera::Filming TvCamera::Films() { return {g_tv.shot.who, g_tv.view == kTv}; }

bool TvCamera::Place(CpuContext* ctx, uint32_t camera) {
    uint32_t screen = 0;
    while (screen < g_tvSplit.size() && !(g_tvSplit[screen].on && camera == TvRaceCamera(screen))) ++screen;
    Tv& tv = screen < g_tvSplit.size() ? g_tvSplit[screen] : g_tv;
    if (!tv.on || (&tv == &g_tv && camera != TvRaceCamera()) || !TvSameRace(tv)) return false;
    TvVec at, along;
    if (!TvKart(tv.racer, at, along)) return false;
    if (tv.glides) {
        TvVec last, unused;
        const float way = float(tv.frame - tv.since) / float(kTvGlide);
        if (way >= 1.0f || Knockout::Out(tv.from) || !TvKart(tv.from, last, unused)) {
            tv.glides = false;
        } else {
            const float rest = 1.0f - way * way * (3.0f - 2.0f * way);
            at = {at.x + (last.x - at.x) * rest, at.y + (last.y - at.y) * rest, at.z + (last.z - at.z) * rest};
        }
    }
    const float length = std::sqrt(along.x * along.x + along.y * along.y + along.z * along.z);
    if (length > 0.01f) {
        const float follow = tv.cut ? 1.0f : tv.frame != tv.placed ? 0.08f : 0.0f;
        tv.along[0] += (along.x / length - tv.along[0]) * follow;
        tv.along[1] += (along.y / length - tv.along[1]) * follow;
        tv.along[2] += (along.z / length - tv.along[2]) * follow;
    }
    const bool cut = tv.cut, steps = tv.frame != tv.placed;
    tv.cut = false;
    tv.placed = tv.frame;
    tv.along[1] = std::clamp(tv.along[1], -kTvSteep, kTvSteep);
    const float now = std::max(0.01f, std::sqrt(tv.along[0] * tv.along[0] + tv.along[1] * tv.along[1] + tv.along[2] * tv.along[2]));
    const float kart = Chaos::RacerSize(tv.racer), size = kart > 1.0f ? kart : std::sqrt(kart);  // a small one looks small
    const float back = tv.shot.behind * size / now;
    std::array<float, 9> ours{at.x - tv.along[0] * back, at.y - tv.along[1] * back + tv.shot.above * size, at.z - tv.along[2] * back,
                                    at.x, at.y + tv.shot.look * size, at.z, 0.0f, 1.0f, 0.0f};
    // A fall is watched from where the camera was: going down with the kart it would end up under the water.
    const float dx = tv.stands[0] - at.x, dy = tv.stands[1] - at.y, dz = tv.stands[2] - at.z;
    const bool falls = !cut && !tv.glides && TvPutBack(tv.racer) && dx * dx + dy * dy + dz * dz < kTvWaits * kTvWaits;
    if (falls) {
        for (uint32_t i = 0; i < 3; ++i) ours[i] = tv.stands[i];
    } else {
        const TvVec from{at.x, at.y + 150.0f * size, at.z}, to{ours[0], ours[1], ours[2]};
        const float free = TvFree(ctx, from, to, size);
        if (cut || tv.falls || free < tv.reach) tv.reach = free; else if (steps) tv.reach += (free - tv.reach) * 0.08f;
        ours[0] = from.x + (to.x - from.x) * tv.reach;
        ours[1] = from.y + (to.y - from.y) * tv.reach;
        ours[2] = from.z + (to.z - from.z) * tv.reach;
        for (uint32_t i = 0; i < 3; ++i) tv.stands[i] = ours[i];
    }
    tv.falls = falls;
    for (uint32_t i = 0; i < 9; ++i) {
        const uint32_t place = camera + kTvPosition + 4 * i;
        if (!tv.swapped) tv.own[i] = Memory::Read32(place);
        Memory::WriteFloat32(place, ours[i]);
    }
    tv.swapped = true;
    return true;
}

// RaceCamera::Update(this, paused)
extern "C" void TvCamera_Update_805a21d0(CpuContext* ctx) {
    const uint32_t camera = ctx->gpr[3];
    if (g_tv.swapped && !TvSameRace()) g_tv.swapped = false;  // the camera of a race that is over
    if (g_tv.swapped && camera == TvRaceCamera()) {
        TvGiveBack(g_tv, camera);
        if (!g_tv.on && !Knockout::Out(0) && Memory::Read32(g_tv.raceinfo + 0x28) == 2) {  // back to the player's own kart
            const CpuContext saved = *ctx;
            InvokeIndirectCpu(kTvOnRespawn, ctx);
            *ctx = saved;
        }
    }
    for (uint32_t i = 0; i < g_tvSplit.size(); ++i) {
        Tv& tv = g_tvSplit[i];
        if (tv.swapped && !TvSameRace(tv)) tv.swapped = false;
        if (tv.swapped && camera == TvRaceCamera(i)) TvGiveBack(tv, camera);
    }
    const int buttons = !g_tv.on && camera == TvRaceCamera() ? RaceStudio::LookBack(ctx) : -1;
    MKW_GUEST_NEXT(805A21D0)(ctx);
    RaceStudio::LookedBack(ctx, buttons, (Memory::Read16(camera + 0x334) & 0x20) != 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x805A21D0, TvCamera_Update_805a21d0, "TvCamera_Update_805a21d0");
