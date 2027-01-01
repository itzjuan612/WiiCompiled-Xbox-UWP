// mkw100 netplay prototype: input lockstep over UDP. See netplay.h for the options and
// docs/mkw100/netplay.md for the design and its limits.
//
// What travels: the 20 bytes of a racer's Input::State (driving buttons, stick, quantised stick,
// motion flick) per race frame, exactly as the game holds it in guest memory, so no controller type
// matters. Frames are race frames (Raceinfo +0x20) while the race runs (stage 2).
//
// Where it goes: through a host (--netplay-host / --netplay-join, as across PCs), every client sends
// only to the host's relay (netplay_relay.cpp), which passes each human's input on to the others and
// compares the clients' race hashes; directly (--netplay-peer, tests on one PC), to every other client.
// The wire format is netplay_protocol.h.
//
// Where it hooks:
// - after Input::Manager::Update (0x805238F0) filled holder 0, the local racer's: after the game read this
//   client's controller, its fresh state is recorded for frame F + delay and sent (last kSendWindow
//   frames, so a lost datagram is covered by the next). Then the client waits until every human's
//   state for F is known, and writes the real local racer's into holder 0 (Netplay::LocalRacer:
//   racer 0 on every client; making each client's own racer its real local one desyncs).
// - every other human h drives racer h, a CPU-type racer that boot_race.cpp's IsCPU hooks report as
//   not CPU-controlled, so the kart reads its holder like a human's. Netplay pushes human h's state
//   into that holder each frame, and ControllerHolder::Update (0x80521198) skips the AI's update.
// Every client does the same with the same states on the same frame, so the race stays identical.

#include "hle/base_skins.h"
#include "kart_workers.h"
#include "netplay_protocol.h"

#include "netplay.h"
#include "netplay_relay.h"
#include "netplay_vr.h"
#include "runtime_exit.h"
#include "race_oracle.h"

#include "abi_bridge.h"
#include "audio_backend.h"
#include "hle_stubs.h"
#include "netplay_lobby.h"
#include "boot_race.h"
#include "hle/custom_messages.h"
#include "hle/gecko_codes.h"
#include "hle/mii_racers.h"
#include "guest_abi/player_slots.h"
#include "guest_function_imports.h"
#include "local_vs.h"
#include "memory.h"
#include "recomp_mod_loader.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "runtime_product.h"

#include <SDL3/SDL_events.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using NetplaySocket = NetplayWire::Socket;
constexpr NetplaySocket kNetplayNoSocket = NetplayWire::kNoSocket;
using NetplayKind = NetplayWire::Kind;
using NetplayHeader = NetplayWire::Header;

constexpr uint32_t kNetplayRaceinfoGlobal = 0x809BD730;  // Raceinfo*: RaceinfoPlayer** at +0xC
constexpr uint32_t kNetplayRaceinfoPlayers = 0xC;
constexpr uint32_t kNetplayRaceinfoFrames = 0x20;        // u32 race frames
constexpr uint32_t kNetplayRaceinfoStage = 0x28;         // u32: 1 countdown, 2 race, 3-4 finished
constexpr uint32_t kNetplayStageCountdown = 1;
constexpr uint32_t kNetplayStageRace = 2;
constexpr uint32_t kNetplayPlayerHolder = 0x48;          // RaceinfoPlayer: Input::ControllerHolder*
constexpr uint32_t kNetplayInputManager = 0x809BD70C;    // Input::Manager*: realControllerHolders[4] at +0x4
constexpr uint32_t kNetplayRealHolders = 0x4;
// ControllerHolder: inputStates[2] at +0x28 (current, previous), each an Input::State of 0x18 bytes
// with its vtable first, so the data is the 0x14 bytes after it.
constexpr uint32_t kNetplayHolderState = 0x28 + 4;
constexpr uint32_t kNetplayHolderPrevState = 0x28 + 0x18 + 4;
constexpr uint32_t kNetplayStateBytes = 0x14;

static_assert(kNetplayStateBytes == NetplayWire::kStateBytes);
constexpr uint32_t kNetplaySlots = NetplayWire::kSlots;
constexpr uint32_t kNetplayRealRacers = 12;  // racers 0-11: the scenario's own player slots
constexpr uint32_t kNetplayRing = 512;  // frames kept per slot
constexpr uint32_t kNetplayWatchRing = 1u << 14;  // a watcher's: about 4.5 min, from race frame 0
constexpr uint32_t kNetplaySendWindow = NetplayWire::kSendWindow;
constexpr uint32_t kNetplayMaxDelay = 60;
constexpr int kNetplayResendMs = 8;
// Through a host, over the internet: every input datagram carries the last 16 frames anyway, and an
// 8 ms resend while waiting cost about 2 KB per race frame upstream (relay-lag-c).
constexpr int kNetplayRelayResendMs = 30;
constexpr int kNetplayFirstFrameTimeoutMs = 120000;
// A client can stall for seconds (shader compiles, a busy PC); in lockstep that is only a pause.
constexpr int kNetplayTimeoutMs = 60000;
// Joining a host: how long to keep asking (the host may still be starting its game), and to wait in
// the room for the start.
constexpr int kNetplayJoinTimeoutMs = 120000;
constexpr int kNetplayLobbyTimeoutMs = 600000;
constexpr uint32_t kNetplayCheckFrames = 120;  // race frames between desync checks

using NetplayState = std::array<uint8_t, kNetplayStateBytes>;  // guest byte order, as in memory

struct NetplayPeer {
    uint32_t first = 0, last = 0;  // the slots this address serves
    std::string host;
    uint16_t port = 0;
    sockaddr_in address{};
};

struct NetplayRingEntry {
    uint32_t frame = UINT32_MAX;
    NetplayState state{};
};

bool g_netplayRequested = false;
uint32_t g_netplaySlot = 0;
bool g_netplaySlotGiven = false;
uint16_t g_netplayPort = 0;
uint32_t g_netplayDelay = 3;
bool g_netplayDelayGiven = false;
std::vector<NetplayPeer> g_netplayPeers;
// Playing through a host's relay (--netplay-host / --netplay-join): the one peer is the relay.
bool g_netplayRelay = false;
bool g_netplayHosting = false;
bool g_netplayRelayElsewhere = false;  // hosting a room another program runs (the online lobby's)
std::string g_netplayHostBind = "0.0.0.0";
uint16_t g_netplayHostPort = 0;
uint32_t g_netplayHumansWanted = 0;  // --netplay-humans (the host's room size)
std::string g_netplayJoinHost;
uint16_t g_netplayJoinPort = 0;
uint32_t g_netplayToken = 0;
std::string g_netplayName = "Player";                         // --netplay-name, shown in the room
std::optional<std::pair<uint32_t, uint32_t>> g_netplayRacer;  // --netplay-racer: this human's character, vehicle
uint32_t g_netplayComplete = UINT32_MAX;  // every human's state is known up to this race frame
std::array<bool, kNetplaySlots> g_netplayHuman{};    // slot is a human (own or a peer's)
std::array<uint32_t, kNetplaySlots> g_netplayVr{};   // each human's VR for this race (the host's Start)
// A dropped human's first race frame with no input (UINT32_MAX: racing). Through a host the relay
// drops a human whose input stopped while others waited (Kind::Drop), from the same frame on every
// game; the local timeout (NetplayResolve) is the last resort, mostly for direct play.
std::array<uint32_t, kNetplaySlots> g_netplayDropFrom = [] {
    std::array<uint32_t, kNetplaySlots> from{};
    from.fill(UINT32_MAX);
    return from;
}();

bool NetplayDroppedAt(uint32_t slot, uint32_t frame) { return frame >= g_netplayDropFrom[slot]; }
uint32_t g_netplayHumans = 0;                        // highest human slot + 1

NetplaySocket g_netplaySocket = kNetplayNoSocket;
bool g_netplayStarted = false;
std::vector<std::vector<NetplayRingEntry>> g_netplayStates;  // [slot][frame % g_netplayRingSize]
uint32_t g_netplayRingSize = kNetplayRing;
// Watching (Netplay::WfcWatch): a newcomer to the online pages' room while its race runs watches it,
// as the host's game (slot 0) races it: no input of its own, every human's from the host's relay, from
// race frame 0 on (Kind::Watch, netplay_relay.cpp). Behind the race it runs frames as fast as it can,
// silent (VI lockstep pacing), then on at the race's own pace; when the room goes on to its vote it
// leaves the race for its home section, where it joins the race room as everyone does.
bool g_watching = false;
bool g_watchLive = false;  // the watcher reached the racers once (its race shows from then on)
bool g_watchFast = false;          // catching up: VI lockstep and silence are this game's
bool g_watchLockstepOwn = false;   // VI turbo is on from here (not in a --lockstep test)
bool g_watchSilencedOwn = false;   // and the sound silenced here
std::chrono::steady_clock::time_point g_watchFastSince{};
uint32_t g_watchFastFrom = 0;      // the race frame catching up began at
uint32_t g_watchEndedFrames = 0;   // game frames since a watch ended (0: none ended): where it went
std::array<bool, kNetplaySlots> g_netplayReady{};
bool g_netplayBarrierPassed = false;
uint32_t g_netplayFirstFrame = UINT32_MAX;
uint32_t g_netplayLastFrame = UINT32_MAX;  // last race frame resolved
uint64_t g_netplayWaits = 0, g_netplayWaitUs = 0, g_netplayMaxWaitUs = 0, g_netplayFrames = 0;
// Since the last 600-frame note: the wait each human's input held this game (the slot that came
// last), and when the note was, for the log (online tests: whose input came late, the real speed).
std::vector<uint64_t> g_netplaySlotWaitUs;
std::chrono::steady_clock::time_point g_netplayNoteAt{};
uint8_t g_netplayRace = 0;  // through a host: the room's race number (Start gives it)

constexpr uint32_t kNetplaySectionMgr = 0x809C1E38;  // SectionMgr*: curSection at +0 (its id at +0)
constexpr uint32_t kNetplaySectionMainMenuFirst = 0x3F, kNetplaySectionMainMenuLast = 0x43;
constexpr uint32_t kNetplaySectionMainMenu = 0x41;   // SECTION_MAIN_MENU_FROM_MENU
constexpr uint32_t kNetplaySectionWifi1 = 0x55, kNetplaySectionWifi2 = 0x5A;  // the menus' online buttons
constexpr uint32_t kNetplaySectionWfcVote = 0x58;   // the online pages' VS vote section
constexpr uint32_t kNetplaySectionWfcRace = 0x68;   // the online pages' VS race (the stock online race)
constexpr uint32_t kNetplaySectionFriendVote = 0x60;  // a friend room's VS vote section
constexpr uint32_t kNetplaySectionFriendRace = 0x70;  // a friend room's VS race (the stock one)
constexpr uint32_t kNetplaySectionFriendRoom = 0x56;  // the online pages from a friend room's race: its room page

// The room, through a host: joining takes a slot, the room shows every member, and the host's game
// starts the race (Start: its race and every human's racer). The command line (--netplay-host /
// --netplay-join) waits in it before the game starts (Netplay::Validate, NetplayJoin) and races once.
// The in-game panel (netplay_panel.cpp) polls it once per frame from the menus (NetplayMenuFrame),
// starts each race from the main menu and comes back to it after every race.
using NetplayClock = std::chrono::steady_clock;

struct NetplayRoomEntry {
    uint32_t slot = 0;
    std::string name;
    uint8_t character = NetplayWire::kNoChoice, vehicle = NetplayWire::kNoChoice, flags = 0;
};

struct NetplayRoom {
    bool open = false;        // the socket is open: joining, in the room, or racing
    bool menu = false;        // the in-game panel's room (several races), not the command line's
    bool welcomed = false;
    bool started = false;     // the host's Start arrived: the race is set up, not begun yet
    bool sendStart = false;   // host: Start until the relay's comes back
    bool sendReopen = false;  // host, after a race: Reopen until the room is open again
    uint8_t roomRace = 0;     // the race number the relay's Room carries (the next race)
    uint8_t playedRace = 0;   // the last race this game raced in this room (0: none yet)
    uint32_t members = 0, capacity = 0;
    std::string summary;      // the room as last logged
    std::vector<NetplayRoomEntry> list, building;
    std::vector<uint8_t> join, start;
    std::string error;        // why the room ends (a refusal, the host gone)
    NetplayClock::time_point begin{}, lastSend{}, lastPing{}, lastHeard{}, lastNote{};
};
NetplayRoom g_room;
constexpr auto kNetplayRoomResend = std::chrono::milliseconds(250);
constexpr auto kNetplayHostGone = std::chrono::seconds(30);  // in the room: nothing from the host this long

// In-game room state shared with the panel, which may draw on another thread than the game's.
std::mutex g_panelMutex;
std::vector<std::function<void()>> g_panelCommands;  // the panel's actions, run at the next game frame
Netplay::PanelState g_panelState;
bool g_panelOpenRequest = false;
std::string g_panelError;    // the last action's or room's failure, shown in the panel (game thread)
bool g_menuRace = false;     // a race of the in-game room is set up (from its start to the menus again)
bool g_menuRaceSeen = false; // ... and its race scene has run
bool g_returning = false;    // after a race of the room: every section change goes to the main menu
// The room races for the game's own online pages (netplay_wfc.cpp): its races start from the vote
// section instead of the main menu, and the game goes back to the vote after each.
bool g_wfcRoom = false;
bool g_wfcFriend = false;  // that room is a friend room (its own vote and race sections, no VR)
uint32_t g_wfcFriendMode = 0;  // its mode (Netplay::SetWfcFriendMode): 0 VS, 1 team VS, 2 balloon, 3 coin
uint32_t g_netplayRaceSeconds = 0;  // the host's test limit for this race (0: none; "netplay:race_seconds=")
uint32_t g_netplayGpRaces = Netplay::kWfcGpRaces;  // this race's GP length (the host's: "netplay:gp_races=")
std::atomic<uint32_t> g_gpRacesSetting{0};          // the host's setting (0: not read yet)
int g_netplaySeriesRace = -1;  // the online pages' room: this race's index in its series (the Start's)
bool g_wfcGpOver = false;  // a friend room's GP ended with this race: back to the room page, not the vote
constexpr uint32_t kNetplaySectionNextRace = 0x4B;  // a results page's "next race"
constexpr uint32_t kNetplaySectionNextBattle = 0x4C;  // a battle's results page's "next" (f7-balloon: taken for Quit, left the room)
constexpr uint32_t kNetplaySectionBattleSetOver = 0x38;  // a battle's results once a team won the set (f7-balloon2)
bool g_wfcVoteDone = false;  // the vote's page asked for the stock race: its roulette is over
bool g_heldSceneChange = false;  // that SetNextSection was skipped: skip its RequestSceneChange too
// After a race of the room, as online: its results pages stay this long, then the game goes back to
// the room by itself, so nobody on them holds up the next race.
constexpr auto kNetplayResultsTime = std::chrono::seconds(30);  // 15 s was too short (ww-play-g)
NetplayClock::time_point g_resultsSince{};  // the race ended (Raceinfo stage 4) at
std::string g_savedLocalVs;  // a joiner's own [local_vs] race settings while the host's apply
bool g_localVsSaved = false;

// --netplay-auto-*: a game that plays the in-game room by itself, from its main menu (with
// --boot-menu, headless): it hosts or joins, the host starts each race once enough members are in
// the room, and it leaves after a number of races. For tests and the play-test bot; the races go
// exactly the way a player's do (the panel's own actions, the race started from the main menu).
struct NetplayAuto {
    enum class Mode { Off, Host, Join };
    Mode mode = Mode::Off;
    uint16_t port = Netplay::kPanelDefaultPort;
    std::string address;  // join: HOST[:PORT]
    uint32_t start = 2;   // host: members in the room before each race
    uint32_t races = 0;   // races before leaving; 0: until the room closes
    Netplay::PanelRace race;
    bool issued = false;
    uint32_t done = 0;
    NetplayClock::time_point doneAt{};
};
NetplayAuto g_auto;


NetplayState NetplayNeutral() {
    NetplayState state{};
    state[0x0C] = 7;  // quantisedStickX, centre (State +0x10, here without the vtable)
    state[0x0D] = 7;  // quantisedStickY
    return state;
}

NetplayRingEntry& NetplayEntry(uint32_t slot, uint32_t frame) {
    return g_netplayStates[slot][frame % g_netplayRingSize];
}

bool NetplayHas(uint32_t slot, uint32_t frame) {
    return NetplayEntry(slot, frame).frame == frame;
}

// Frames this far around the last resolved one share no ring entry with a frame still in use (the
// last one's state, the own frames NetplaySend repeats). A game back from a hang hears the others'
// newest frames, far ahead: storing them would overwrite frames it still has to resolve.
constexpr uint32_t kNetplayStoreMargin = 64;

void NetplayStore(uint32_t slot, uint32_t frame, const NetplayState& state) {
    if (g_netplayLastFrame != UINT32_MAX && (frame >= g_netplayLastFrame + g_netplayRingSize - kNetplayStoreMargin ||
                                             frame + g_netplayRingSize - kNetplayStoreMargin <= g_netplayLastFrame)) {
        return;
    }
    NetplayRingEntry& entry = NetplayEntry(slot, frame);
    entry.frame = frame;
    entry.state = state;
}

NetplayState NetplayReadState(uint32_t holder) {
    NetplayState state{};
    if (const uint8_t* source = Memory::GetPointer(holder + kNetplayHolderState, kNetplayStateBytes)) {
        std::memcpy(state.data(), source, state.size());
    }
    return state;
}

// A frame of input for a holder the game does not update itself (a remote human's): the current
// state becomes the previous one (the game finds new presses by comparing them), then the new one.
void NetplayPushState(uint32_t holder, const NetplayState& state) {
    uint8_t* current = Memory::GetPointer(holder + kNetplayHolderState, kNetplayStateBytes);
    uint8_t* previous = Memory::GetPointer(holder + kNetplayHolderPrevState, kNetplayStateBytes);
    if (!current || !previous) return;
    std::memcpy(previous, current, kNetplayStateBytes);
    std::memcpy(current, state.data(), kNetplayStateBytes);
}

void NetplayWriteState(uint32_t holder, const NetplayState& state) {
    if (uint8_t* target = Memory::GetPointer(holder + kNetplayHolderState, kNetplayStateBytes)) {
        std::memcpy(target, state.data(), state.size());
    }
}

uint32_t NetplayParseNumber(std::string_view text, uint32_t most, const char* option) {
    uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || end != text.data() + text.size() || value > most) {
        throw std::invalid_argument(std::string(option) + " expects 0 to " + std::to_string(most));
    }
    return value;
}

// MEM1 or MEM2: Input::Manager and the race's per-player objects live in MEM2 (0x90...).
bool NetplayGuestRam(uint32_t address) {
    return Memory::IsObjectRam(address);
}

void NetplayCloseSocket() {
    NetplayWire::Close(g_netplaySocket);
    g_netplaySocket = kNetplayNoSocket;
}

// The client's socket. Loopback only when every peer is on this PC: Windows Firewall asks about
// programs that listen on the network, and a test run is a new program path each time.
void NetplayOpenSocket(bool loopback) {
    g_netplaySocket = NetplayWire::OpenUdp(loopback ? INADDR_LOOPBACK : INADDR_ANY, g_netplayPort);
    if (g_netplaySocket == kNetplayNoSocket) {
        throw std::runtime_error(g_netplayPort ? "netplay: cannot bind UDP port " + std::to_string(g_netplayPort)
                                               : std::string("netplay: cannot open a UDP socket"));
    }
}

uint32_t NetplayHumanCount() {
    uint32_t humans = 0;
    for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) humans += g_netplayHuman[slot] ? 1 : 0;
    return humans;
}

void NetplayStart() {
    g_netplayStarted = true;
    g_netplayRingSize = g_watching ? kNetplayWatchRing : kNetplayRing;
    g_netplayStates.assign(g_netplayHumans, std::vector<NetplayRingEntry>(g_netplayRingSize));
    if (g_netplayRelay) {  // the socket is open since the join (Netplay::Validate)
        RT_LOGF("netplay", "slot %u through the host at %s:%u: %u humans (racers 0-%u), input delay %u race frames\n",
                g_netplaySlot, g_netplayJoinHost.c_str(), unsigned(g_netplayJoinPort), NetplayHumanCount(), g_netplayHumans - 1,
                g_netplayDelay);
        return;
    }
    bool allLoopback = true;
    for (NetplayPeer& peer : g_netplayPeers) {
        if (!NetplayWire::Resolve(peer.host, peer.port, peer.address)) {
            throw std::runtime_error("netplay: cannot resolve " + peer.host);
        }
        allLoopback = allLoopback && NetplayWire::IsLoopback(peer.address);
    }
    NetplayOpenSocket(allLoopback);
    RT_LOGF("netplay", "slot %u on UDP port %u: %u humans (racers 0-%u), %zu peer address(es), input delay %u race frames\n",
            g_netplaySlot, unsigned(g_netplayPort), NetplayHumanCount(), g_netplayHumans - 1, g_netplayPeers.size(), g_netplayDelay);
}

void NetplaySendTo(const void* data, int length) {
    for (const NetplayPeer& peer : g_netplayPeers) {
        NetplayWire::SendTo(g_netplaySocket, data, size_t(length), peer.address);
    }
}

// Every datagram this client sends carries how far it knows every human's input (the relay resends
// what comes after) and, through a host, its token.
NetplayHeader NetplayMakeHeader(NetplayKind kind, uint32_t count = 0, uint32_t newest = 0) {
    return NetplayWire::MakeHeader(kind, g_netplaySlot, count, newest, g_netplayComplete, g_netplayToken, g_netplayRace);
}

void NetplaySend(uint32_t newest) {
    if (g_watching) {
        // A watcher has no input to send: a Ping tells the relay how far it knows everyone's.
        const NetplayHeader ping = NetplayMakeHeader(NetplayKind::Ping, uint32_t(NetplayWire::Where::Racing));
        NetplaySendTo(&ping, int(sizeof(ping)));
        return;
    }
    std::array<uint8_t, sizeof(NetplayHeader) + kNetplaySendWindow * kNetplayStateBytes> buffer{};
    std::array<NetplayState, kNetplaySendWindow> states{};
    uint32_t count = 0;
    // Oldest first: the run of consecutive recorded frames that ends at `newest`.
    const uint32_t oldest = newest + 1 >= kNetplaySendWindow ? newest + 1 - kNetplaySendWindow : 0;
    for (uint32_t frame = oldest; frame <= newest; ++frame) {
        if (!NetplayHas(g_netplaySlot, frame)) {
            count = 0;
            continue;
        }
        states[count++] = NetplayEntry(g_netplaySlot, frame).state;
    }
    if (count == 0) return;
    const NetplayHeader header = NetplayMakeHeader(NetplayKind::Input, count, newest);
    std::memcpy(buffer.data(), &header, sizeof(header));
    std::memcpy(buffer.data() + sizeof(header), states.data(), count * kNetplayStateBytes);
    NetplaySendTo(buffer.data(), int(sizeof(header) + count * kNetplayStateBytes));
}

// Moves g_netplayComplete on over the race frames for which every human's state is known.
void NetplayAdvanceComplete() {
    if (g_netplayFirstFrame == UINT32_MAX) return;
    if (g_netplayComplete == UINT32_MAX) g_netplayComplete = g_netplayFirstFrame - 1;
    for (;;) {
        const uint32_t next = g_netplayComplete + 1;
        for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
            if (g_netplayHuman[slot] && !NetplayDroppedAt(slot, next) && !NetplayHas(slot, next)) return;
        }
        g_netplayComplete = next;
    }
}

// Another human's states for race frames newest-count+1..newest.
void NetplayStoreRun(uint32_t slot, uint32_t newest, uint32_t count, const uint8_t* states) {
    if (slot >= g_netplayHumans || !g_netplayHuman[slot] || (slot == g_netplaySlot && !g_watching)) return;
    g_netplayReady[slot] = true;  // racing, so past the start barrier
    const uint32_t first = newest + 1 - count;
    for (uint32_t i = 0; i < count; ++i) {
        NetplayState state{};
        std::memcpy(state.data(), states + i * kNetplayStateBytes, kNetplayStateBytes);
        NetplayStore(slot, first + i, state);
    }
}

void NetplayReceiveAll() {
    std::array<uint8_t, 2048> buffer{};
    sockaddr_in from{};
    bool stored = false;
    for (int received; (received = NetplayWire::Receive(g_netplaySocket, buffer.data(), buffer.size(), from)) > 0;) {
        NetplayHeader header{};
        if (!NetplayWire::ParseHeader(buffer.data(), size_t(received), header)) continue;
        const uint8_t* body = buffer.data() + sizeof(header);
        const size_t bodySize = size_t(received) - sizeof(header);
        // Through a host: race traffic of another race (a late datagram of the last one) is dropped.
        if (g_netplayRelay && header.race != g_netplayRace &&
            (header.kind == NetplayKind::Bundle || header.kind == NetplayKind::ReadySet || header.kind == NetplayKind::Desync ||
             header.kind == NetplayKind::Drop)) {
            continue;
        }
        switch (header.kind) {
        case NetplayKind::Echo: {  // through a host: straight back, for its round trip (auto input delay)
            const NetplayHeader echo = NetplayMakeHeader(NetplayKind::Echo, 0, header.newest);
            NetplaySendTo(&echo, int(sizeof(echo)));
            break;
        }
        case NetplayKind::Refuse:  // through a host: the host closed the room (the in-game room ends after this race)
            if (g_room.open && g_room.error.empty()) {
                g_room.error = std::string(reinterpret_cast<const char*>(body), bodySize);
                RT_LOGF("netplay", "the host: %s\n", g_room.error.c_str());
            }
            break;
        case NetplayKind::Input:  // direct play: one peer's states
            if (header.count == 0 || header.count > kNetplaySendWindow || bodySize != header.count * kNetplayStateBytes ||
                header.newest + 1 < header.count) {
                break;
            }
            NetplayStoreRun(header.slot, header.newest, header.count, body);
            stored = true;
            break;
        case NetplayKind::Ready:  // direct play
            if (header.slot < g_netplayHumans && g_netplayHuman[header.slot]) g_netplayReady[header.slot] = true;
            break;
        case NetplayKind::Bundle: {  // through a host: runs of several humans' states
            size_t at = 0;
            for (uint32_t i = 0; i < header.count && at + sizeof(NetplayWire::Record) <= bodySize; ++i) {
                NetplayWire::Record record{};
                std::memcpy(&record, body + at, sizeof(record));
                at += sizeof(record);
                const size_t bytes = size_t(record.count) * kNetplayStateBytes;
                if (record.count == 0 || at + bytes > bodySize || record.newest + 1 < record.count) break;
                NetplayStoreRun(record.slot, record.newest, record.count, body + at);
                at += bytes;
                stored = true;
            }
            break;
        }
        case NetplayKind::ReadySet:  // through a host: who is at the start barrier
            if (bodySize >= 32) {
                for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
                    if ((body[slot / 8] >> (slot % 8)) & 1) g_netplayReady[slot] = true;
                }
            }
            break;
        case NetplayKind::Desync:
            if (bodySize >= sizeof(NetplayWire::DesyncBody)) {
                NetplayWire::DesyncBody desync{};
                std::memcpy(&desync, body, sizeof(desync));
                RT_LOGF("netplay", "DESYNC at race frame %u: slot %u's race (%016llx) differs from slot %u's (%016llx)\n", desync.frame,
                        unsigned(desync.slot), (unsigned long long)desync.hash, unsigned(desync.reference),
                        (unsigned long long)desync.referenceHash);
            }
            break;
        case NetplayKind::Drop:  // through a host: a human whose input stopped while the others waited
            if (header.slot < g_netplayHumans && g_netplayHuman[header.slot] && header.newest < g_netplayDropFrom[header.slot]) {
                const uint32_t slot = header.slot, from = header.newest;
                const bool late = g_netplayLastFrame != UINT32_MAX && g_netplayLastFrame >= from &&
                                  g_netplayDropFrom[slot] == UINT32_MAX;
                g_netplayDropFrom[slot] = from;
                if (slot == g_netplaySlot) {
                    RT_LOGF("netplay", "the host dropped this game from race frame %u (its input stopped, or it held the race back); "
                            "its racer gets no input from there, as on every other game\n", from);
                } else {
                    RT_LOGF("netplay", "the host dropped slot %u from race frame %u (its input stopped); its racer gets no input from there\n",
                            slot, from);
                }
                if (late) {
                    RT_LOGF("netplay", "  (this game was already at race frame %u: its race may differ from the others' now)\n",
                            g_netplayLastFrame);
                }
                stored = true;
            }
            break;
        default:
            break;
        }
    }
    if (stored) NetplayAdvanceComplete();
}

void NetplayWaitReadable(int timeoutMs) {
    NetplayWire::WaitReadable(g_netplaySocket, timeoutMs);
    // Waiting on peers blocks the game thread, which is also the window's: let the window take its
    // messages so Windows does not mark it "Not responding" (play-mirror-a: 16 s at the start
    // barrier). Only queued; the game handles the events at its next frame as usual.
    static auto lastPump = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - lastPump > std::chrono::milliseconds(50)) {
        lastPump = now;
        SDL_PumpEvents();
    }
}

// Through a host, from the Start to the start barrier: a thread pings the relay every second, since
// loading the race (and compiling its shaders) can hold the game thread for half a minute (room test
// rec-a-room3: 35 s), and the relay drops a game it hears nothing from while the others are ready
// (stall recovery). A game that crashed or closed stops pinging; one still loading does not.
struct NetplayKeepalive {
    std::mutex mutex;
    NetplayHeader ping{};
    NetplaySocket socket = kNetplayNoSocket;
    std::vector<sockaddr_in> peers;
    bool armed = false;
};
NetplayKeepalive g_keepalive;

void NetplayKeepaliveArm(bool on) {
    std::lock_guard<std::mutex> lock(g_keepalive.mutex);
    g_keepalive.armed = on && g_netplayRelay;
    if (!g_keepalive.armed) return;
    g_keepalive.ping = NetplayMakeHeader(NetplayKind::Ping, uint32_t(NetplayWire::Where::Racing));
    g_keepalive.socket = g_netplaySocket;
    g_keepalive.peers.clear();
    for (const NetplayPeer& peer : g_netplayPeers) g_keepalive.peers.push_back(peer.address);
    static std::once_flag started;
    std::call_once(started, [] {
        std::thread([] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                std::lock_guard<std::mutex> lock(g_keepalive.mutex);
                if (!g_keepalive.armed) continue;
                for (const sockaddr_in& peer : g_keepalive.peers) {
                    NetplayWire::SendTo(g_keepalive.socket, &g_keepalive.ping, sizeof(g_keepalive.ping), peer);
                }
            }
        }).detach();
    });
}

// Through a host, before the race: a ping every second keeps the path open while the game loads (a
// NAT mapping can expire after half a minute without traffic).
void NetplayPing() {
    static auto last = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(1)) return;
    last = now;
    const NetplayHeader ping = NetplayMakeHeader(NetplayKind::Ping, uint32_t(NetplayWire::Where::Racing));
    NetplaySendTo(&ping, int(sizeof(ping)));
    NetplayReceiveAll();
}

// Through a host: the race oracle's trajectory hash every kNetplayCheckFrames race frames; the relay
// compares every human's and reports the first difference.
void NetplaySendCheck(uint32_t frame) {
    std::array<uint8_t, sizeof(NetplayHeader) + sizeof(NetplayWire::CheckBody)> datagram{};
    const NetplayHeader header = NetplayMakeHeader(NetplayKind::Check, 0, frame);
    const NetplayWire::CheckBody body{RaceOracle::Trajectory()};
    std::memcpy(datagram.data(), &header, sizeof(header));
    std::memcpy(datagram.data() + sizeof(header), &body, sizeof(body));
    NetplaySendTo(datagram.data(), int(datagram.size()));
}

// Start barrier, at the first countdown frame: every client holds there until all humans are in
// the race scene, so no countdown runs while a client is still loading or compiling shaders. Peers
// already past it count as ready through their race datagrams.
void NetplayStartBarrier() {
    g_netplayBarrierPassed = true;
    NetplayKeepaliveArm(false);
    RT_LOGF("netplay", "countdown reached; waiting for every human to load\n");
    const NetplayHeader ready = NetplayMakeHeader(NetplayKind::Ready);
    const auto start = std::chrono::steady_clock::now();
    // Through a host every Ready is answered at once, so without a pause the two would ping-pong as
    // fast as the round trip (about 4,800 datagrams/s on one PC, relay-c).
    const auto every = std::chrono::milliseconds(g_netplayRelay ? 50 : kNetplayResendMs);
    auto lastReady = start - every;
    for (;;) {
        NetplayReceiveAll();
        // Announce before checking, so the last one to arrive still tells the waiting ones (and a
        // lost announcement is covered by the race datagrams, which count as ready too).
        if (std::chrono::steady_clock::now() - lastReady >= every) {
            NetplaySendTo(&ready, int(sizeof(ready)));
            lastReady = std::chrono::steady_clock::now();
        }
        bool all = true;
        for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
            if (g_netplayHuman[slot] && slot != g_netplaySlot && !g_netplayReady[slot]) all = false;
        }
        if (all) break;
        if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(kNetplayFirstFrameTimeoutMs)) {
            RT_LOGF("netplay", "a human never reached the countdown; starting anyway\n");
            break;
        }
        NetplayWaitReadable(8);
    }
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    RT_LOGF("netplay", "every human is ready after %lld ms; countdown starts\n", (long long)waited.count());
}

uint32_t NetplayMissing(uint32_t frame) {
    for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
        if (g_netplayHuman[slot] && !NetplayDroppedAt(slot, frame) && !NetplayHas(slot, frame)) return slot;
    }
    return UINT32_MAX;
}

// Waits until every human's state for `frame` is known (or drops the ones that never come).
void NetplayResolve(uint32_t frame) {
    if (g_netplayFirstFrame == UINT32_MAX) {
        g_netplayFirstFrame = frame;
        RT_LOGF("netplay", "race running at race frame %u\n", frame);
    }
    // Neutral for frames nobody could record yet (the first `delay` frames), identically everywhere.
    for (uint32_t f = frame; f < frame + g_netplayDelay && !g_watching; ++f) {
        if (!NetplayHas(g_netplaySlot, f) && f < g_netplayFirstFrame + g_netplayDelay) {
            NetplayStore(g_netplaySlot, f, NetplayNeutral());
        }
    }
    NetplayAdvanceComplete();
    const auto start = std::chrono::steady_clock::now();
    const int timeoutMs = g_netplayFrames == 0 ? kNetplayFirstFrameTimeoutMs : kNetplayTimeoutMs;
    NetplaySend(frame + g_netplayDelay);
    auto lastSend = start;
    auto lastNote = start;
    NetplayReceiveAll();
    bool waited = false;
    uint32_t lastMissing = UINT32_MAX;
    for (uint32_t missing = NetplayMissing(frame); missing != UINT32_MAX; missing = NetplayMissing(frame)) {
        waited = true;
        lastMissing = missing;
        const auto now = std::chrono::steady_clock::now();
        if (now - lastNote > std::chrono::seconds(5)) {
            lastNote = now;
            RT_LOGF("netplay", "race frame %u: still waiting for slot %u (%lld s)\n", frame, missing,
                    (long long)std::chrono::duration_cast<std::chrono::seconds>(now - start).count());
        }
        // Dropping a human desyncs the race for good, so it is the last resort: read once more
        // first, in case this thread itself was the one held up.
        if (now - start > std::chrono::milliseconds(timeoutMs) && (NetplayReceiveAll(), NetplayMissing(frame) != UINT32_MAX)) {
            for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
                if (g_netplayHuman[slot] && !NetplayDroppedAt(slot, frame) && !NetplayHas(slot, frame)) {
                    g_netplayDropFrom[slot] = frame;
                    RT_LOGF("netplay", "slot %u timed out at race frame %u; its racer gets no input from now on\n", slot, frame);
                }
            }
            break;
        }
        if (now - lastSend > std::chrono::milliseconds(g_netplayRelay ? kNetplayRelayResendMs : kNetplayResendMs)) {
            NetplaySend(frame + g_netplayDelay);
            lastSend = now;
        }
        NetplayWaitReadable(2);
        NetplayReceiveAll();
    }
    if (waited) {
        const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start).count());
        ++g_netplayWaits;
        g_netplayWaitUs += us;
        if (us > g_netplayMaxWaitUs) g_netplayMaxWaitUs = us;
        if (lastMissing != UINT32_MAX) {
            if (g_netplaySlotWaitUs.size() <= lastMissing) g_netplaySlotWaitUs.resize(lastMissing + 1, 0);
            g_netplaySlotWaitUs[lastMissing] += us;
        }
    }
    ++g_netplayFrames;
    if (g_netplayFrames == 1) g_netplayNoteAt = std::chrono::steady_clock::now();
    if (g_netplayFrames % 600 == 0) {
        // The real speed since the last note, and the humans whose input this game waited for most.
        const auto now = std::chrono::steady_clock::now();
        const double seconds = std::chrono::duration<double>(now - g_netplayNoteAt).count();
        g_netplayNoteAt = now;
        std::vector<std::pair<uint64_t, uint32_t>> slots;
        for (uint32_t slot = 0; slot < g_netplaySlotWaitUs.size(); ++slot) {
            if (g_netplaySlotWaitUs[slot]) slots.emplace_back(g_netplaySlotWaitUs[slot], slot);
        }
        std::sort(slots.rbegin(), slots.rend());
        std::string most;
        for (size_t i = 0; i < slots.size() && i < 3; ++i) {
            char text[48];
            std::snprintf(text, sizeof(text), "%sslot %u %.1f s", i ? ", " : "; waited most for ", slots[i].second,
                          double(slots[i].first) / 1e6);
            most += text;
        }
        g_netplaySlotWaitUs.assign(g_netplaySlotWaitUs.size(), 0);
        RT_LOGF("netplay", "race frame %u: %llu frames, waited on %llu, mean wait %.2f ms, max %.2f ms; %.0f race frames/s%s\n",
                frame, (unsigned long long)g_netplayFrames, (unsigned long long)g_netplayWaits,
                g_netplayWaits ? double(g_netplayWaitUs) / double(g_netplayWaits) / 1000.0 : 0.0,
                double(g_netplayMaxWaitUs) / 1000.0, seconds > 0 ? (g_netplayFrames == 600 ? 599 : 600) / seconds : 0.0,
                most.c_str());
    }
    g_netplayLastFrame = frame;
}

// Human `slot`'s state for the last resolved frame (neutral for a dropped human).
NetplayState NetplayStateFor(uint32_t slot) {
    if (g_netplayLastFrame != UINT32_MAX && !NetplayDroppedAt(slot, g_netplayLastFrame) && NetplayHas(slot, g_netplayLastFrame)) {
        return NetplayEntry(slot, g_netplayLastFrame).state;
    }
    return NetplayNeutral();
}

uint32_t NetplayRaceinfo() {
    const uint32_t raceinfo = Memory::Read32(kNetplayRaceinfoGlobal);
    return NetplayGuestRam(raceinfo) ? raceinfo : 0;
}

// Lockstep runs from the first countdown frame: what a racer holds in the countdown decides its start
// boost (or burnout), so no client's own controller may drive racer 0 there. Before 02.12.2026 it ran
// from the race stage only, and the first menu play-test desynced at its first check: the player held
// accelerate in the countdown, the bot's scripted driver held nothing. MKW100_NETPLAY_RACE_ONLY=1
// brings that back, for a before/after test.
bool NetplayRacing(uint32_t raceinfo) {
    if (!raceinfo) return false;
    static const bool raceOnly = std::getenv("MKW100_NETPLAY_RACE_ONLY") != nullptr;
    const uint32_t stage = Memory::Read32(raceinfo + kNetplayRaceinfoStage);
    return stage == kNetplayStageRace || (stage == kNetplayStageCountdown && !raceOnly);
}

bool NetplayHumanRacer(uint32_t racer) {
    return racer < g_netplayHumans && g_netplayHuman[racer];
}

uint32_t NetplayHolderOf(uint32_t raceinfo, uint32_t slot) {
    const uint32_t players = Memory::Read32(raceinfo + kNetplayRaceinfoPlayers);
    if (!NetplayGuestRam(players)) return 0;
    const uint32_t player = Memory::Read32(players + slot * 4);
    if (!NetplayGuestRam(player)) return 0;
    const uint32_t holder = Memory::Read32(player + kNetplayPlayerHolder);
    return NetplayGuestRam(holder) ? holder : 0;
}

// The human whose racer's input holder is `holder`, or UINT32_MAX.
uint32_t NetplayHumanForHolder(uint32_t raceinfo, uint32_t holder) {
    const uint32_t players = Memory::Read32(raceinfo + kNetplayRaceinfoPlayers);
    if (!NetplayGuestRam(players)) return UINT32_MAX;
    for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
        if (!g_netplayHuman[slot]) continue;
        const uint32_t player = Memory::Read32(players + slot * 4);
        if (player && Memory::Read32(player + kNetplayPlayerHolder) == holder) return slot;
    }
    return UINT32_MAX;
}

void NetplayTrace(uint32_t frame, const char* what, uint32_t slot, const NetplayState& state) {
    static const bool trace = std::getenv("MKW100_NETPLAY_TRACE") != nullptr;
    if (!trace) return;
    std::fprintf(stderr, "[netplay-trace] f%u %s s%u %02x%02x %02x%02x q%u,%u\n", frame, what, slot, state[0], state[1],
                 state[2], state[3], unsigned(state[0x0C]), unsigned(state[0x0D]));
}

// Test (MKW100_NETPLAY_TEST_HANG=<race frame>[:<seconds>], default 20 s): this game's thread stops
// at that race frame for that long, sending and reading nothing, as a game that hung or lost its
// connection. The relay drops it (Kind::Drop) and the others race on; when it comes back it drives
// its own racer with no input from the drop frame too, so every game still runs the same race.
void NetplayTestHang(uint32_t frame) {
    static uint32_t at = UINT32_MAX, seconds = 20;
    static const bool parsed = [] {
        if (const char* text = std::getenv("MKW100_NETPLAY_TEST_HANG"); text && *text) {
            char* end = nullptr;
            at = uint32_t(std::strtoul(text, &end, 0));
            if (end && *end == ':') seconds = uint32_t(std::strtoul(end + 1, nullptr, 0));
        }
        return true;
    }();
    (void)parsed;
    if (frame != at) return;
    at = UINT32_MAX;
    RT_LOGF("netplay", "test: this game hangs at race frame %u for %u s\n", frame, seconds);
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    RT_LOGF("netplay", "test: this game goes on\n");
}

// Test (MKW100_NETPLAY_TEST_SLOW=<ms>[:<race frame>], from race frame 600 by default): this game
// sleeps that long every race frame from then on, as a slow PC holding the race back (the relay's
// slow-player drop, NetplayRelay::SetSlowKick).
void NetplayTestSlow(uint32_t frame) {
    static uint32_t ms = 0, from = 600;
    static const bool parsed = [] {
        if (const char* text = std::getenv("MKW100_NETPLAY_TEST_SLOW"); text && *text) {
            char* end = nullptr;
            ms = uint32_t(std::strtoul(text, &end, 0));
            if (end && *end == ':') from = uint32_t(std::strtoul(end + 1, nullptr, 0));
        }
        return true;
    }();
    (void)parsed;
    if (ms == 0 || frame < from) return;
    if (frame == from) RT_LOGF("netplay", "test: this game sleeps %u ms every race frame from race frame %u\n", ms, from);
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Test probe (MKW100_NETPLAY_PROBE=1): every 300 race frames, per racer (up to 16), the item
// player's human flag and held item and the kart's speed fields, to check that remote humans get
// human treatment. MKW100_NETPLAY_GIVE_ITEM=<ItemId> (4: mushroom): from race frame 600, every 300
// frames, every racer holding nothing gets that item (Item::PlayerInventory::SetItem), and the log
// says which of last round's were used. MKW100_NETPLAY_GIVE_RACERS=<n>: only racers 0..n-1 get it
// (e.g. bullets for the scripted drivers, to put a human in the lead). Both run at the same race
// frame on every client, so the lines are part of the race and must match across clients.
void NetplayProbe(CpuContext* ctx, uint32_t frame) {
    static const bool probe = std::getenv("MKW100_NETPLAY_PROBE") != nullptr;
    static const long give = [] {
        const char* text = std::getenv("MKW100_NETPLAY_GIVE_ITEM");
        return text && *text ? std::strtol(text, nullptr, 0) : -1L;
    }();
    static const uint32_t giveRacers = [] {
        const char* text = std::getenv("MKW100_NETPLAY_GIVE_RACERS");
        return text && *text ? uint32_t(std::strtoul(text, nullptr, 0)) : 0xFFFFFFFFu;
    }();
    if ((!probe && give < 0) || frame == 0) return;
    static std::vector<uint8_t> given;
    if (frame % 300 == 120 && give >= 0) {
        // Before the fakes' tap at 150: a remote human's item gone already was used by something else
        // (the AI's item logic).
        const uint32_t im = Memory::Read32(0x809C3618);
        if (!NetplayGuestRam(im)) return;
        const uint32_t players = Memory::Read32(im + 0x14);
        uint32_t early = 0, total = 0;
        for (uint32_t r = 1; r < given.size(); ++r) {
            if (!given[r] || !NetplayHumanRacer(r)) continue;
            ++total;
            early += Memory::Read32(players + r * 0x248 + 0x88 + 4) != uint32_t(give);
        }
        std::fprintf(stderr, "[netplay-probe] f%u remote humans' items gone before their tap: %u/%u\n", frame, early, total);
        return;
    }
    if (frame % 300 != 0) return;
    const uint32_t manager = Memory::Read32(0x809C3618);  // Item::Manager::sInstance
    if (!NetplayGuestRam(manager)) return;
    const uint32_t count = Memory::Read8(manager + 0x10);
    const uint32_t items = Memory::Read32(manager + 0x14);  // Item::Player[count], 0x248 each
    const uint32_t karts = NetplayGuestRam(Memory::Read32(0x809C18F8)) ? Memory::Read32(Memory::Read32(0x809C18F8) + 0x20) : 0;
    if (!NetplayGuestRam(items)) return;
    given.resize(count, 0);
    uint32_t used[3] = {}, had[3] = {};  // slot 0's racer, the other humans, CPUs (the same on every client)
    for (uint32_t r = 0; r < count; ++r) {
        const uint32_t item = items + r * 0x248;
        const uint32_t held = Memory::Read32(item + 0x88 + 4);
        const uint32_t kind = r == 0 ? 0 : (NetplayHumanRacer(r) ? 1 : 2);
        if (given[r]) {
            ++had[kind];
            if (held != uint32_t(give)) ++used[kind];
            given[r] = 0;
        }
        if (probe && r < 16) {
            uint32_t move = 0;
            if (NetplayGuestRam(karts)) {
                const uint32_t kart = Memory::Read32(karts + r * 4);
                if (NetplayGuestRam(kart)) move = Memory::Read32(kart + 0x1C + 0x28);
            }
            const auto f = [&](uint32_t off) { return NetplayGuestRam(move) ? Memory::ReadFloat32(move + off) : 0.0f; };
            std::fprintf(stderr, "[netplay-probe] f%u r%u kind%u human%u held%02x n%u move %.3f %.3f %.3f %.3f %.3f %.3f\n",
                         frame, r, kind, unsigned(Memory::Read8(item + 0x19)), held, Memory::Read32(item + 0x88 + 8),
                         f(0x14), f(0x18), f(0x1C), f(0x20), f(0x2C), f(0x158));
        }
        if (give < 0 || frame < 600 || held != 0x14 || r >= giveRacers) continue;
        const CpuContext saved = *ctx;
        ctx->gpr[3] = uint32_t(give);
        InvokeIndirectCpu(0x80799BE8, ctx);  // Item::Manager::IsThereCapacityForItem
        const bool room = (ctx->gpr[3] & 0xFF) != 0;
        *ctx = saved;
        if (!room) continue;
        ctx->gpr[3] = item + 0x88;
        ctx->gpr[4] = uint32_t(give);
        ctx->gpr[5] = 0;
        InvokeIndirectCpu(0x807BC940, ctx);  // Item::PlayerInventory::SetItem
        *ctx = saved;
        given[r] = Memory::Read32(item + 0x88 + 4) == uint32_t(give);
    }
    if (give >= 0 && frame > 600) {
        std::fprintf(stderr, "[netplay-probe] f%u item 0x%lX used: local %u/%u, remote humans %u/%u, CPUs %u/%u\n", frame,
                     give, used[0], had[0], used[1], had[1], used[2], had[2]);
    }
}

// The race's end. GMDataVS::CanRaceEnd (0x80536054) asks whether this client's local racers are done,
// and every client has different ones on screen, so clients left the race at different race frames
// (mirror-a: client 1 at its own racer's finish, while client 0 raced on and waited for it).
// CanRaceEnd is only reached through the game mode's vtable, which the native table does not see, so
// in netplay its vtable slot points at kNetplayCanRaceEnd instead: the race may end once every
// human has finished. LocalVs::PollFinishNow ends it for everyone 30 s after the leader or at 5:00,
// as online. Every client sees the same race, so every client ends it at the same race frame.
constexpr uint32_t kNetplayCanRaceEnd = 0x819FF200;  // a free native address
constexpr uint32_t kNetplayVsCanRaceEnd = 0x80536054;

void NetplayPatchRaceEnd(uint32_t raceinfo) {
    static uint32_t patched = 0;
    if (raceinfo == patched) return;
    // The game mode object: the Raceinfo field whose vtable holds CanRaceEnd.
    for (uint32_t field = 0; field < 0x60; field += 4) {
        const uint32_t object = Memory::Read32(raceinfo + field);
        if (!NetplayGuestRam(object)) continue;
        const uint32_t vtable = Memory::Read32(object);
        if (!NetplayGuestRam(vtable)) continue;
        for (uint32_t slot = 0; slot < 0x40; slot += 4) {
            const uint32_t entry = Memory::Read32(vtable + slot);
            if (entry == kNetplayCanRaceEnd) { patched = raceinfo; return; }  // the same vtable, done before
            if (entry != kNetplayVsCanRaceEnd) continue;
            Memory::Write32(vtable + slot, kNetplayCanRaceEnd);
            RT_LOGF("netplay", "race end: GMDataVS::CanRaceEnd (vtable 0x%08X +0x%X) waits for every human\n", vtable, slot);
            patched = raceinfo;
            return;
        }
    }
}

// The [local_vs] settings that change the race (not frame rate or HUD ones). The host sends the ones
// it has set, and every joiner races with exactly those (in memory only: Config.toml keeps its own).
#define NETPLAY_LOCAL_VS_KEYS(X)                                                                                     \
    X("laps", localVsLaps) X("cpu_difficulty", localVsCpuDifficulty) X("very_hard_boost", localVsVeryHardBoost)     \
    X("impossible_boost", localVsImpossibleBoost) X("impossible_cpus", localVsImpossibleCpus)                      \
    X("lap_ko_per_lap", localVsLapKoPerLap) X("item_distribution", localVsItemDistribution)                       \
    X("item_cycler", localVsItemCycler) X("instant_boxes", localVsInstantBoxes) X("diversity", localVsDiversity)   \
    X("unlocks", localVsUnlocks) X("scoring", localVsScoring) X("teams", localVsTeams) X("team_size", localVsTeamSize) \
    X("team_scoring", localVsTeamScoring) X("team_hits", localVsTeamHits) X("team_custom", localVsTeamCustom)       \
    X("team_sizes", localVsTeamSizes) X("battle_red", localVsBattleRed) X("battle_team", localVsBattleTeam)

template <typename T>
std::string NetplayFormatValue(const std::optional<T>& value) {
    if constexpr (std::is_same_v<T, std::string>) return *value;
    else if constexpr (std::is_same_v<T, bool>) return *value ? "1" : "0";
    else return std::to_string(*value);
}

template <typename T>
void NetplayParseValue(std::optional<T>& value, std::string_view text) {
    if constexpr (std::is_same_v<T, std::string>) {
        value = std::string(text);
    } else if constexpr (std::is_same_v<T, bool>) {
        value = text == "1";
    } else {
        T number{};
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
        if (ec == std::errc{} && end == text.data() + text.size()) value = number;
    }
}

std::string NetplayLocalVsText() {
    const auto& config = RuntimeConfigFile::Get();
    std::string text;
#define NETPLAY_LOCAL_VS_FORMAT(key, field) \
    if (config.field) text += std::string("local_vs:") + key + "=" + NetplayFormatValue(config.field) + "\n";
    NETPLAY_LOCAL_VS_KEYS(NETPLAY_LOCAL_VS_FORMAT)
#undef NETPLAY_LOCAL_VS_FORMAT
    return text;
}

// The host's settings replace this game's (unset ones too), before LocalVs::Initialize reads them.
void NetplayApplyLocalVs(const std::vector<std::pair<std::string, std::string>>& values) {
    auto& config = RuntimeConfigFile::Mutable();
#define NETPLAY_LOCAL_VS_RESET(key, field) config.field.reset();
    NETPLAY_LOCAL_VS_KEYS(NETPLAY_LOCAL_VS_RESET)
#undef NETPLAY_LOCAL_VS_RESET
    for (const auto& [key, value] : values) {
#define NETPLAY_LOCAL_VS_SET(name, field) \
        if (key == name) NetplayParseValue(config.field, value);
        NETPLAY_LOCAL_VS_KEYS(NETPLAY_LOCAL_VS_SET)
#undef NETPLAY_LOCAL_VS_SET
    }
}

#ifndef MKW100_SOURCE_ID
#define MKW100_SOURCE_ID ""
#endif

// This game's build for netplay: games built from the same source (each on its own PC) match. A
// build from a changed checkout has no source id and is matched by a hash of its exe. Never 0, which
// marks a test tool; 1 when the exe can't be read.
uint64_t NetplayBuildHash() {
    constexpr std::string_view source = MKW100_SOURCE_ID;
    if (!source.empty()) {
        const std::string text = "mkw100 netplay source " + std::string(source);
        const uint64_t hash = NetplayWire::Fnv1a(text.data(), text.size());
        return hash > 1 ? hash : 2;
    }
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (length == 0 || length >= path.size()) return 1;
    path.resize(length);
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
#else
    std::ifstream file("/proc/self/exe", std::ios::binary);
#endif
    if (!file) return 1;
    uint64_t hash = 0xCBF29CE484222325ull;
    std::vector<char> chunk(1 << 20);
    uint64_t total = 0;
    for (;;) {
        file.read(chunk.data(), std::streamsize(chunk.size()));
        const size_t got = size_t(file.gcount());
        if (got == 0) break;
        total += got;
        // 8 bytes at a time: about 0.1 s for an 80 MB exe.
        size_t i = 0;
        for (; i + 8 <= got; i += 8) {
            uint64_t word = 0;
            std::memcpy(&word, chunk.data() + i, 8);
            hash = (hash ^ word) * 0x100000001B3ull;
        }
        hash = NetplayWire::Fnv1a(chunk.data() + i, got - i, hash);
    }
    hash = (hash ^ total) * 0x100000001B3ull;
    return hash ? hash : 1;
}

// The host's Start: its race (boot-race arguments and [local_vs] settings) and every human's racer.
// The host's own race already is that race; a joiner drops its own race options for the host's.
void NetplayApplyStart(const uint8_t* data, size_t size) {
    NetplayWire::StartBody body{};
    std::memcpy(&body, data, sizeof(body));
    const size_t textLength = std::min<size_t>(body.textLength, size - sizeof(body));
    if (body.humans < 1 || body.humans > kNetplaySlots || sizeof(body) + textLength + body.humans * 2u > size) {
        throw std::runtime_error("netplay: the host sent a bad start");
    }
    const std::string text(reinterpret_cast<const char*>(data) + sizeof(body), textLength);
    const uint8_t* choices = data + sizeof(body) + textLength;
    // The series: the race's index in it, and for a later race the host's points so far.
    g_netplaySeriesRace = body.seriesRace ? int(body.seriesRace) - 1 : -1;
    const size_t seriesAt = sizeof(body) + textLength + body.humans * 6u;  // after the u32 VRs
    // Every game takes them from the relay, the host too: the relay moved them to the race's slots.
    if (g_netplaySeriesRace > 0 && body.seriesLength && seriesAt + body.seriesLength <= size) {
        BootRace::SetSeriesState(data + seriesAt, body.seriesLength);
    }
    // A friend room's mode from the race itself: a newcomer between races never got the host's Start
    // (it went through the VS vote), so its next vote is the battle's.
    if (g_wfcFriend) {
        const uint32_t mode = text.find("--race-battle=coin\n") != std::string::npos ? 3u
                              : text.find("--race-battle\n") != std::string::npos   ? 2u
                              : text.find("--race-teams\n") != std::string::npos    ? 1u
                                                                                     : 0u;
        if (mode != g_wfcFriendMode) {
            RT_LOGF("netplay", "wfc: the friend room's mode is %u (from the host's race)\n", mode);
            g_wfcFriendMode = mode;
        }
    }
    std::string race;
    if (!g_netplayHosting) {
        BootRace::ResetSetup();
        g_netplayRaceSeconds = 0;
        g_netplayGpRaces = Netplay::kWfcGpRaces;  // a host without the setting: the stock 4
        std::vector<std::pair<std::string, std::string>> localVs;
        size_t at = 0;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            const std::string line = text.substr(at, end - at);
            at = end + 1;
            if (line.empty()) continue;
            if (line.starts_with("local_vs:")) {
                const size_t equals = line.find('=');
                if (equals != std::string::npos) localVs.emplace_back(line.substr(9, equals - 9), line.substr(equals + 1));
            } else if (line.starts_with("netplay:race_seconds=")) {
                g_netplayRaceSeconds = uint32_t(std::strtoul(line.c_str() + 21, nullptr, 10));
            } else if (line.starts_with("netplay:gp_races=")) {
                g_netplayGpRaces = std::clamp<uint32_t>(uint32_t(std::strtoul(line.c_str() + 17, nullptr, 10)), 1, Netplay::kWfcGpRacesMax);
            } else if (!BootRace::ParseArgument(line)) {
                throw std::runtime_error("netplay: the host's race has an option this game doesn't know: " + line);
            }
        }
        // The in-game room: this game's own settings come back when it leaves (NetplayRoomClose), and
        // LocalVs takes the host's now (at the command line it reads them once the game starts).
        if (g_room.menu && !g_localVsSaved) {
            g_savedLocalVs = NetplayLocalVsText();
            g_localVsSaved = true;
        }
        NetplayApplyLocalVs(localVs);
        if (g_room.menu) LocalVs::Initialize();
    }
    for (uint32_t slot = 0; slot < body.humans; ++slot) {
        const uint8_t character = choices[slot * 2], vehicle = choices[slot * 2 + 1];
        if (character != NetplayWire::kNoChoice && vehicle != NetplayWire::kNoChoice) BootRace::SetRacer(slot, character, vehicle);
    }
    for (uint32_t slot = 0; slot < body.humans; ++slot) g_netplayHuman[slot] = true;
    // Each human's VR (Worldwide scores it): after the racers when the host's relay sent them.
    // Protocol 6: u32 each (VR up to 1,000,000), little-endian.
    const bool vrs = sizeof(body) + textLength + body.humans * 6u <= size;
    for (uint32_t slot = 0; slot < body.humans; ++slot) {
        const uint8_t* vr = choices + body.humans * 2 + slot * 4;
        g_netplayVr[slot] = vrs ? uint32_t(vr[0]) | (uint32_t(vr[1]) << 8) | (uint32_t(vr[2]) << 16) | (uint32_t(vr[3]) << 24) : 0;
    }
    g_netplayHumans = body.humans;
    // Through a host, the Start's delay holds for every game, the host's too: the relay may have
    // raised the host's for players far away (its round trips; delay-c: the host kept its 4 while the
    // other game raced with 7, and that one waited on the host's input).
    if (!g_netplayDelayGiven || g_netplayRelay) g_netplayDelay = std::min<uint32_t>(body.delay, kNetplayMaxDelay);
    for (const std::string& arg : BootRace::SetupArguments()) race += " " + arg;
    RT_LOGF("netplay", "the host started the race: %u humans, input delay %u,%s\n", g_netplayHumans, g_netplayDelay, race.c_str());
    NetplayKeepaliveArm(true);
}

// The per-race state, before each race's start.
void NetplayResetRace() {
    NetplayKeepaliveArm(false);
    g_netplayStarted = false;
    g_netplayStates.clear();
    g_netplayReady.fill(false);
    g_netplayBarrierPassed = false;
    g_netplayFirstFrame = UINT32_MAX;
    g_netplayLastFrame = UINT32_MAX;
    g_netplayComplete = UINT32_MAX;
    g_netplayHuman.fill(false);
    g_netplayDropFrom.fill(UINT32_MAX);
    g_netplayHumans = 0;
    g_netplayWaits = g_netplayWaitUs = g_netplayMaxWaitUs = g_netplayFrames = 0;
    g_netplaySlotWaitUs.clear();
}

// Where this game is, for the relay's room (and its reopening after a race).
NetplayWire::Where NetplayWhere() {
    if (!g_netplayRequested) return NetplayWire::Where::Room;
    if (!g_room.menu && !g_room.started) return NetplayWire::Where::Room;  // the command line's room, before the start
    const uint32_t raceinfo = NetplayRaceinfo();
    return raceinfo && Memory::Read32(raceinfo + kNetplayRaceinfoStage) >= 4 ? NetplayWire::Where::Finished
                                                                           : NetplayWire::Where::Racing;
}

// The license's VR (RKSYS::LicenseMgr::GetVR: the current license's Rating at +0x9014, its points
// at +0x9018; licenses at RKSYS::Mgr +0x38, 0x93F0 apart, the current one at +0x36), which the
// Worldwide races score. VR past 9999 (netplay_vr.h): the full VR (up to 1,000,000) lives in
// MKW100's own file next to the save, keyed by licence and profile id; the licence keeps min(VR, 9999)
// for the stock pages and saves.
constexpr uint32_t kNetplaySaveManager = 0x809BD748;  // RKSYS::Mgr*
constexpr uint32_t kNetplayLicenses = 0x38, kNetplayLicenseSize = 0x93F0, kNetplayLicenseVr = 0x9018;
constexpr uint32_t kNetplayLicenseUserData = 0x8FB8;  // DWC::AccUserData: size word 0x40, profile id at +0x1C

int32_t NetplayLicenseIndex() {
    const uint32_t save = Memory::Read32(kNetplaySaveManager);
    if (!NetplayGuestRam(save)) return -1;
    const int16_t license = int16_t(Memory::Read16(save + 0x36));
    return license < 0 || license > 3 ? -1 : license;
}

uint32_t NetplayLicense() {
    const int32_t license = NetplayLicenseIndex();
    if (license < 0) return 0;
    return Memory::Read32(kNetplaySaveManager) + kNetplayLicenses + uint32_t(license) * kNetplayLicenseSize;
}

uint32_t NetplayLicenseProfile(uint32_t license) {
    const uint32_t user = license + kNetplayLicenseUserData;
    return Memory::Read32(user) == 0x40 ? Memory::Read32(user + 0x1C) : 0;
}

// The license's VR as the menus last saw it (game thread): a command line's Join is built before the
// game's memory exists (wfc14-vr: reading the save manager then crashed every command-line race).
std::atomic<uint32_t> g_netplayOwnVr{0};

void NetplayReadOwnVr() {
    const uint32_t license = NetplayLicense();
    if (!license) return;
    g_netplayOwnVr = NetplayVr::Load(uint32_t(NetplayLicenseIndex()), NetplayLicenseProfile(license),
                                     Memory::Read16(license + kNetplayLicenseVr));
}

uint32_t NetplayOwnVr() {
    const uint32_t vr = g_netplayOwnVr;
    return vr >= NetplayVr::kMinVr && vr <= NetplayVr::kMaxVr ? vr : NetplayVr::kStartVr;
}

// The Join datagram: this game's exe and pack, name and racer. Sent again with the token (a member
// already), it changes this member's name and racer.
std::vector<uint8_t> NetplayJoinDatagram(uint32_t wanted) {
    static const uint64_t build = NetplayBuildHash();
    const std::string packName(RuntimeProduct::Active().displayName);
    std::optional<std::pair<uint32_t, uint32_t>> racer = g_netplayRacer;
    if (!racer && wanted != NetplayWire::kAnySlot) racer = BootRace::RacerFor(wanted);
    std::vector<uint8_t> join(sizeof(NetplayHeader) + sizeof(NetplayWire::JoinBody));
    const NetplayHeader header = NetplayWire::MakeHeader(NetplayKind::Join, wanted, 1, 0, NetplayWire::kNoFrame, g_netplayToken);
    NetplayWire::JoinBody body{};
    body.build = build;
    body.pack = NetplayWire::Fnv1a(packName.data(), packName.size());
    std::memcpy(body.name, g_netplayName.data(), std::min(g_netplayName.size(), sizeof(body.name) - 1));
    body.character = racer ? uint8_t(racer->first) : NetplayWire::kNoChoice;
    body.vehicle = racer ? uint8_t(racer->second) : NetplayWire::kNoChoice;
    body.vr = NetplayOwnVr();
    std::memcpy(join.data(), &header, sizeof(header));
    std::memcpy(join.data() + sizeof(header), &body, sizeof(body));
    return join;
}

// Every player's codes change their own game only: the races would come apart, and some codes are
// cheats. The one check for direct play, hosting, joining and the online pages' rooms.
void NetplayRefuseGeckoCodes() {
    if (RecompMod::HasGeckoCodes()) {
        throw std::runtime_error("online play is off in the game with your own Gecko codes; use a game without them");
    }
}

// Opens the room: the relay first when hosting (the host's own game joins it like any other), then
// this game's socket. Joining goes on in NetplayRoomPoll.
void NetplayRoomOpen(bool menu) {
    NetplayRefuseGeckoCodes();
    if (!g_netplayPeers.empty()) {
        throw std::invalid_argument("--netplay-peer is for direct play; with --netplay-host or --netplay-join the host passes inputs on");
    }
    if (g_netplayHosting && !g_netplayRelayElsewhere && !g_netplayJoinHost.empty()) {
        throw std::invalid_argument("use --netplay-host or --netplay-join, not both");
    }
    if (g_netplayHosting && !g_netplayRelayElsewhere) {
        const std::string packName(RuntimeProduct::Active().displayName);
        NetplayRelay::Start({g_netplayHostBind, g_netplayHostPort, g_netplayHumansWanted, g_netplayDelay, NetplayBuildHash(),
                             NetplayWire::Fnv1a(packName.data(), packName.size()), packName});
        g_netplayJoinHost = g_netplayHostBind == "0.0.0.0" ? "127.0.0.1" : g_netplayHostBind;
        g_netplayJoinPort = g_netplayHostPort;
    }
    NetplayPeer relay;
    relay.first = 0;
    relay.last = kNetplaySlots - 1;
    relay.host = g_netplayJoinHost;
    relay.port = g_netplayJoinPort;
    if (!NetplayWire::Resolve(relay.host, relay.port, relay.address)) {
        if (g_netplayHosting && !g_netplayRelayElsewhere) NetplayRelay::Stop();
        throw std::runtime_error("netplay: cannot find the host " + relay.host);
    }
    NetplayOpenSocket(NetplayWire::IsLoopback(relay.address));
    g_netplayPeers.assign(1, relay);
    g_netplayRelay = true;
    g_room = NetplayRoom{};
    g_room.open = true;
    g_room.menu = menu;
    // The host's own game takes slot 0 unless told otherwise; a joiner takes the first free one. Its
    // racer: --netplay-racer, else its --race-player for that slot, else the host's roster.
    g_room.join = NetplayJoinDatagram(g_netplaySlotGiven || g_netplayHosting ? g_netplaySlot : NetplayWire::kAnySlot);
    const auto now = NetplayClock::now();
    g_room.begin = g_room.lastHeard = g_room.lastNote = now;
    g_room.lastSend = now - std::chrono::seconds(1);
    RT_LOGF("netplay", "joining the host at %s:%u as %s\n", relay.host.c_str(), unsigned(relay.port), g_netplayName.c_str());
}

// Host: the Start datagram for its race (the boot-race options and [local_vs] race settings); its
// header is filled in when sent.
void NetplayBuildStart() {
    std::string text;
    for (const std::string& arg : BootRace::SetupArguments()) text += arg + "\n";
    text += NetplayLocalVsText();
    // Tests (MKW100_NETPLAY_TEST_RACE_SECONDS=N, the host's): every game of the race ends it N s after
    // its start (play-test 18.12.2026: bots racing 100 racers at 15 fps for minutes).
    static const uint32_t testSeconds = [] {
        const char* value = std::getenv("MKW100_NETPLAY_TEST_RACE_SECONDS");
        return value ? uint32_t(std::strtoul(value, nullptr, 10)) : 0u;
    }();
    g_netplayRaceSeconds = testSeconds;
    if (testSeconds) text += "netplay:race_seconds=" + std::to_string(testSeconds) + "\n";
    if (g_netplaySeriesRace >= 0) text += "netplay:gp_races=" + std::to_string(g_netplayGpRaces) + "\n";
    if (text.size() > NetplayWire::kStartTextMax) {
        throw std::runtime_error("netplay: the race options are too long to send (" + std::to_string(text.size()) + " bytes, at most " +
                                 std::to_string(NetplayWire::kStartTextMax) + ")");
    }
    // A later race of a series (a friend room's GP): the points so far go with it, for newcomers.
    // They are in the last race's slots: the relay moves them to this race's (who left, who came).
    const std::vector<uint8_t> series = g_netplaySeriesRace > 0 ? BootRace::SeriesBytes() : std::vector<uint8_t>{};
    NetplayWire::StartBody startBody{};
    startBody.delay = uint8_t(g_netplayDelay);
    startBody.seriesRace = uint8_t(g_netplaySeriesRace >= 0 ? g_netplaySeriesRace + 1 : 0);
    startBody.textLength = uint16_t(text.size());
    startBody.seriesLength = uint16_t(series.size());
    g_room.start.assign(sizeof(NetplayHeader) + sizeof(startBody) + text.size() + series.size(), 0);
    std::memcpy(g_room.start.data() + sizeof(NetplayHeader), &startBody, sizeof(startBody));
    std::memcpy(g_room.start.data() + sizeof(NetplayHeader) + sizeof(startBody), text.data(), text.size());
    if (!series.empty()) {
        std::memcpy(g_room.start.data() + sizeof(NetplayHeader) + sizeof(startBody) + text.size(), series.data(), series.size());
    }
}

void NetplayRoomSend(NetplayClock::time_point now) {
    if (now - g_room.lastSend >= kNetplayRoomResend) {
        g_room.lastSend = now;
        if (!g_room.welcomed) {
            NetplaySendTo(g_room.join.data(), int(g_room.join.size()));  // until answered: datagrams get lost
            return;
        }
        if (g_room.sendStart && !g_room.started && !g_room.start.empty()) {
            const NetplayHeader header = NetplayMakeHeader(NetplayKind::Start);
            std::memcpy(g_room.start.data(), &header, sizeof(header));
            NetplaySendTo(g_room.start.data(), int(g_room.start.size()));  // until the relay's Start comes back
        }
        if (g_room.sendReopen) {
            const NetplayHeader reopen = NetplayMakeHeader(NetplayKind::Reopen);
            NetplaySendTo(&reopen, int(sizeof(reopen)));
        }
    }
    // Keeps the path open and tells the room where this game is.
    if (g_room.welcomed && now - g_room.lastPing >= std::chrono::seconds(1)) {
        g_room.lastPing = now;
        const NetplayHeader ping = NetplayMakeHeader(NetplayKind::Ping, uint32_t(NetplayWhere()));
        NetplaySendTo(&ping, int(sizeof(ping)));
    }
}

void NetplayRoomTake(const NetplayHeader& reply, const uint8_t* body, size_t bodySize) {
    g_room.roomRace = reply.race;
    g_room.capacity = reply.slot;
    if (reply.ack == 0) g_room.building.clear();
    if (reply.ack != g_room.building.size()) return;  // a piece got lost: the next round brings it all
    for (uint32_t i = 0; i < reply.count && (i + 1) * sizeof(NetplayWire::RoomEntry) <= bodySize; ++i) {
        NetplayWire::RoomEntry entry{};
        std::memcpy(&entry, body + i * sizeof(entry), sizeof(entry));
        entry.name[sizeof(entry.name) - 1] = 0;
        g_room.building.push_back({entry.slot, entry.name, entry.character, entry.vehicle, entry.flags});
    }
    if (g_room.building.size() < reply.newest) return;
    g_room.list = g_room.building;
    g_room.members = reply.newest;
    std::string summary, names;
    for (size_t i = 0; i < g_room.list.size(); ++i) {
        const NetplayRoomEntry& entry = g_room.list[i];
        summary += std::to_string(entry.slot) + entry.name + char('0' + entry.flags) + ";";
        if (i < 8) names += std::string(names.empty() ? "" : ", ") + std::to_string(entry.slot) + " " + entry.name;
    }
    if (summary != g_room.summary) {
        g_room.summary = summary;
        RT_LOGF("netplay", "room: %u in it (%s%s)\n", g_room.members, names.c_str(), g_room.members > 8 ? ", ..." : "");
    }
}

void NetplayRoomStart(const NetplayHeader& reply, const uint8_t* body, size_t bodySize) {
    if (!g_room.welcomed || bodySize < sizeof(NetplayWire::StartBody)) return;
    const NetplayHeader ack = NetplayWire::MakeHeader(NetplayKind::StartAck, g_netplaySlot, 0, 0, NetplayWire::kNoFrame, g_netplayToken,
                                                      reply.race);
    if (g_room.started || (g_room.playedRace != 0 && reply.race == g_room.playedRace)) {
        // A resend of this start (or of the last race's, late): the acknowledgement got lost.
        NetplaySendTo(&ack, int(sizeof(ack)));
        return;
    }
    g_netplayRace = reply.race;
    if (reply.slot != NetplayWire::kAnySlot) g_netplaySlot = reply.slot;  // the slots close up at each start
    NetplayResetRace();
    NetplayApplyStart(body, bodySize);
    const NetplayHeader ownAck = NetplayMakeHeader(NetplayKind::StartAck);
    for (int i = 0; i < 3; ++i) NetplaySendTo(&ownAck, int(sizeof(ownAck)));
    g_room.started = true;
    g_room.sendStart = false;
}

void NetplayRoomHandle(const uint8_t* data, size_t size) {
    NetplayHeader reply{};
    if (!NetplayWire::ParseHeader(data, size, reply)) return;
    const uint8_t* body = data + sizeof(reply);
    const size_t bodySize = size - sizeof(reply);
    g_room.lastHeard = NetplayClock::now();
    switch (reply.kind) {
    case NetplayKind::Echo: {  // straight back, for this game's round trip (auto input delay)
        const NetplayHeader echo = NetplayMakeHeader(NetplayKind::Echo, 0, reply.newest);
        NetplaySendTo(&echo, int(sizeof(echo)));
        break;
    }
    case NetplayKind::Refuse:
        g_room.error = std::string(reinterpret_cast<const char*>(body), bodySize);
        RT_LOGF("netplay", "the host: %s\n", g_room.error.c_str());
        break;
    case NetplayKind::Welcome:
        if (!g_room.welcomed && bodySize >= sizeof(NetplayWire::WelcomeBody) && reply.token != 0) {
            g_room.welcomed = true;
            g_netplaySlot = reply.slot;
            g_netplayToken = reply.token;
            RT_LOGF("netplay", "joined as slot %u after %lld ms\n", g_netplaySlot,
                    (long long)std::chrono::duration_cast<std::chrono::milliseconds>(NetplayClock::now() - g_room.begin).count());
        }
        break;
    case NetplayKind::Room:
        NetplayRoomTake(reply, body, bodySize);
        break;
    case NetplayKind::Start:
        NetplayRoomStart(reply, body, bodySize);
        break;
    default:
        break;  // race traffic: NetplayReceiveAll's
    }
}

// One round in the room, without waiting: what is due goes out, what came in is taken.
void NetplayRoomPoll() {
    NetplayRoomSend(NetplayClock::now());
    std::array<uint8_t, 2048> buffer{};
    sockaddr_in from{};
    for (int received; (received = NetplayWire::Receive(g_netplaySocket, buffer.data(), buffer.size(), from)) > 0;) {
        NetplayRoomHandle(buffer.data(), size_t(received));
    }
}

// --netplay-host / --netplay-join: the room, before the game starts (Netplay::Validate), so the slot,
// the humans and the race are known when the race is set up. The host's game starts the race once
// --netplay-humans are in the room.
void NetplayJoin() {
    if (g_netplayHosting && g_netplayHumansWanted < 2) {
        throw std::invalid_argument("--netplay-host needs --netplay-humans=N (2 to 255): the humans in the race, you included");
    }
    NetplayRoomOpen(false);
    if (g_netplayHosting) NetplayBuildStart();
    for (;;) {
        const auto now = NetplayClock::now();
        if (!g_room.welcomed && now - g_room.begin > std::chrono::milliseconds(kNetplayJoinTimeoutMs)) {
            throw std::runtime_error("netplay: no answer from the host at " + g_netplayJoinHost + ":" + std::to_string(g_netplayJoinPort) +
                                     " (is its game running, and is its UDP port reachable?)");
        }
        if (now - g_room.begin > std::chrono::milliseconds(kNetplayLobbyTimeoutMs)) {
            throw std::runtime_error("netplay: the race did not start within 10 minutes");
        }
        if (g_netplayHosting && g_room.welcomed && g_room.members >= g_netplayHumansWanted) g_room.sendStart = true;
        if (now - g_room.lastNote > std::chrono::seconds(5)) {
            g_room.lastNote = now;
            const long long seconds = (long long)std::chrono::duration_cast<std::chrono::seconds>(now - g_room.begin).count();
            if (g_room.welcomed) {
                RT_LOGF("netplay", "in the room, %u in it, waiting for the host to start (%lld s)\n", g_room.members, seconds);
            } else {
                RT_LOGF("netplay", "still waiting for the host at %s:%u (%lld s)\n", g_netplayJoinHost.c_str(), unsigned(g_netplayJoinPort),
                        seconds);
            }
        }
        NetplayRoomPoll();
        if (!g_room.error.empty()) throw std::runtime_error("netplay: the host refused: " + g_room.error);
        if (g_room.started) return;
        NetplayWire::WaitReadable(g_netplaySocket, 50);
    }
}

// The in-game room ----------------------------------------------------------------------------------

void NetplayWatchFast(bool fast, uint32_t frame, CpuContext* ctx = nullptr);  // below, with the race's input hook

// Leaves the room (telling the host, or closing the room for everyone when hosting) and puts this
// game's own race settings back.
void NetplayRoomClose(bool tell) {
    // A room another program runs closes for everyone when its host leaves (netplay_relay.cpp).
    if (g_room.open && tell && g_room.welcomed && (!g_netplayHosting || g_netplayRelayElsewhere)) {
        const NetplayHeader leave = NetplayMakeHeader(NetplayKind::Leave);
        for (int i = 0; i < 3; ++i) NetplaySendTo(&leave, int(sizeof(leave)));
    }
    if (g_netplayHosting && !g_netplayRelayElsewhere) NetplayRelay::Stop();
    if (g_room.open) RT_LOGF("netplay", "left the room\n");
    NetplayCloseSocket();
    g_netplayPeers.clear();
    g_netplayRelay = false;
    g_netplayHosting = false;
    g_netplayRelayElsewhere = false;
    g_netplayJoinHost.clear();
    g_netplayToken = 0;
    g_netplaySlot = 0;
    g_netplayRace = 0;
    g_room = NetplayRoom{};
    NetplayResetRace();
    g_netplayRequested = false;
    g_menuRace = false;
    g_menuRaceSeen = false;
    g_returning = false;
    g_wfcRoom = false;
    g_wfcFriend = false;
    g_wfcFriendMode = 0;
    g_netplaySeriesRace = -1;
    g_wfcGpOver = false;
    g_wfcVoteDone = false;
    NetplayWatchFast(false, g_netplayLastFrame);
    g_watching = false;
    BootRace::ResetSetup();
    BootRace::EndMenuRace();
    if (g_localVsSaved) {
        std::vector<std::pair<std::string, std::string>> values;
        size_t at = 0;
        while (at < g_savedLocalVs.size()) {
            size_t end = g_savedLocalVs.find('\n', at);
            if (end == std::string::npos) end = g_savedLocalVs.size();
            const std::string line = g_savedLocalVs.substr(at, end - at);
            at = end + 1;
            const size_t equals = line.find('=');
            if (line.starts_with("local_vs:") && equals != std::string::npos) values.emplace_back(line.substr(9, equals - 9), line.substr(equals + 1));
        }
        NetplayApplyLocalVs(values);
        LocalVs::Initialize();
        g_localVsSaved = false;
    }
}

void NetplaySetPlayer(const Netplay::PanelPlayer& player) {
    g_netplayName = player.name.empty() ? std::string("Player") : player.name.substr(0, NetplayWire::kNameBytes - 1);
    if (player.character <= 0x2F && player.vehicle <= 0x23) g_netplayRacer = std::make_pair(player.character, player.vehicle);
    else g_netplayRacer.reset();
}

// The online pages' room: its vote section (Worldwide's or a friend room's, one per mode: 0x60 VS,
// 0x61 team VS, 0x62 balloon, 0x63 coin), and the stock race section its vote leaves for (0x70 + the mode).
uint32_t NetplayWfcVoteSection() {
    return g_wfcFriend ? kNetplaySectionFriendVote + g_wfcFriendMode : kNetplaySectionWfcVote;
}
uint32_t NetplayWfcRaceSection() {
    return g_wfcFriend ? kNetplaySectionFriendRace + g_wfcFriendMode : kNetplaySectionWfcRace;
}

// The main menu, settled (no section change under way): where a race of the room starts. For the
// online pages' room: their vote section.
bool NetplayInMainMenu() {
    const uint32_t sectionMgr = Memory::Read32(kNetplaySectionMgr);
    if (!NetplayGuestRam(sectionMgr)) return false;
    const uint32_t section = Memory::Read32(sectionMgr);
    if (!NetplayGuestRam(section)) return false;
    const uint32_t id = Memory::Read32(section);
    if (Memory::Read32(sectionMgr + 0x30) != 0) return false;
    if (g_watching) return true;  // a watcher starts the race from its search page (or the friend room's)
    if (g_wfcRoom) return id == NetplayWfcVoteSection() || (g_wfcGpOver && id == kNetplaySectionFriendRoom);
    return id >= kNetplaySectionMainMenuFirst && id <= kNetplaySectionMainMenuLast;
}

// Where the game goes after a race of the room: a friend room's next vote, or its room page once
// its GP is over (the host starts the next GP there).
uint32_t NetplayRoomHome() {
    if (g_wfcRoom && g_wfcGpOver) return kNetplaySectionFriendRoom;
    return g_wfcRoom ? NetplayWfcVoteSection() : kNetplaySectionMainMenu;
}

void NetplayMenuBeginRace(CpuContext* ctx) {
    g_room.started = false;
    g_room.playedRace = g_netplayRace;
    g_netplayRequested = true;
    g_menuRace = true;
    g_menuRaceSeen = false;
    g_wfcVoteDone = false;
    g_heldSceneChange = false;
    g_wfcGpOver = false;
    RaceOracle::Reset();
    // The online pages' room (Worldwide) scores VR, not a GP's points: every race is a series' first,
    // so nothing carries over from the last race (its places set the next grid otherwise). A newcomer
    // between races (wfc25-late) has no last race: its grid differed and its race crashed ("racer 0
    // has rank 0 of 24"). Friend rooms' GPs (kWfcGpRaces) will need the host's series in its Start.
    BootRace::SetSeriesRace(g_wfcRoom && g_netplayRace > 0 ? std::max(g_netplaySeriesRace, 0) : -1);
    RT_LOGF("netplay", "race %u starts from the menu: %s %u, %u humans\n", unsigned(g_netplayRace), g_watching ? "watching slot" : "slot",
            g_netplaySlot, g_netplayHumans);
    if (!BootRace::StartMenuRace(ctx)) throw std::runtime_error("netplay: the race could not be started from this menu");
}

// The race of the room is over (its results are done): back to the menus and the room.
void NetplayMenuRaceOver() {
    if (g_auto.mode != NetplayAuto::Mode::Off) ++g_auto.done;
    g_wfcGpOver = g_wfcRoom && g_wfcFriend && g_netplaySeriesRace >= int(g_netplayGpRaces) - 1;
    if (g_wfcGpOver) RT_LOGF("netplay", "wfc: the GP is over (race %d of %u); back to the room page\n", g_netplaySeriesRace + 1,
                             g_netplayGpRaces);
    g_returning = true;
    g_netplayRequested = false;
    g_menuRace = false;
    g_menuRaceSeen = false;
    BootRace::EndMenuRace();
    if (g_netplayHosting) g_room.sendReopen = true;
    g_room.building.clear();
    // Room datagrams were not read during the race: the host's silence clock starts again here.
    g_room.lastHeard = NetplayClock::now();
    // Test (MKW100_NETPLAY_WFC_TEST_LEAVE_AFTER=N or N:SLOT): a joiner (only the one racing at SLOT)
    // leaves the room after room race N and closes its game, as a player who quits mid-GP.
    if (g_wfcRoom && !g_netplayHosting) {
        static const std::pair<int, int> leaveAfter = [] {
            const char* value = std::getenv("MKW100_NETPLAY_WFC_TEST_LEAVE_AFTER");
            if (!value) return std::pair<int, int>{0, -1};
            const char* colon = std::strchr(value, ':');
            return std::pair<int, int>{std::atoi(value), colon ? std::atoi(colon + 1) : -1};
        }();
        if (leaveAfter.first > 0 && int(g_netplayRace) == leaveAfter.first &&
            (leaveAfter.second < 0 || leaveAfter.second == int(g_netplaySlot))) {
            RT_LOGF("netplay", "wfc test: leaving the room after race %d\n", int(g_netplayRace));
            NetplayRoomClose(true);
            RuntimeFlushAndExit(EXIT_SUCCESS);
        }
    }
}

void NetplayPublishPanel() {
    Netplay::PanelState state;
    if (g_menuRace && g_resultsSince != NetplayClock::time_point{}) {
        const auto left = kNetplayResultsTime - (NetplayClock::now() - g_resultsSince);
        state.resultsLeft = int(std::max<long long>(0, (std::chrono::duration_cast<std::chrono::milliseconds>(left).count() + 999) / 1000));
    }
    state.inRoom = g_room.open && g_room.menu;
    state.welcomed = state.inRoom && g_room.welcomed;
    state.hosting = state.inRoom && g_netplayHosting;
    state.racing = g_menuRace;
    state.roomOpen = state.welcomed && g_room.roomRace != 0 && g_room.roomRace != g_room.playedRace;
    state.starting = state.inRoom && (g_room.sendStart || g_room.started);
    state.wfc = state.inRoom && g_wfcRoom;
    state.watching = g_watching && g_menuRace;
    state.catchingUp = state.watching && !g_watchLive;
    if (state.catchingUp && g_netplayComplete != UINT32_MAX && g_netplayLastFrame != UINT32_MAX &&
        g_netplayComplete > g_netplayLastFrame) {
        // Seconds to the live race: the gap shrinks by the replay's speed less the racers' 60 frames/s
        // (play-test 17.12: the gap in seconds of race read as a poor estimate). The replay's speed is
        // measured each second (smoothed); before it is known, 150 frames/s (live-h's).
        static NetplayClock::time_point at{};
        static uint32_t atFrame = 0;
        static double rate = 0;
        const auto now = NetplayClock::now();
        if (!g_watchFast || at == NetplayClock::time_point{} || g_netplayLastFrame < atFrame) {
            at = now;
            atFrame = g_netplayLastFrame;
            if (!g_watchFast) rate = 0;
        } else if (now - at >= std::chrono::seconds(1)) {
            const double measured = double(g_netplayLastFrame - atFrame) / std::chrono::duration<double>(now - at).count();
            rate = rate > 0 ? 0.5 * rate + 0.5 * measured : measured;
            at = now;
            atFrame = g_netplayLastFrame;
        }
        const double gain = (rate > 0 ? rate : 150.0) - 60.0;
        state.behindSeconds = gain >= 6.0 ? int(double(g_netplayComplete - g_netplayLastFrame) / gain) + 1 : -1;
    }
    state.slot = g_netplaySlot;
    state.capacity = g_room.capacity;
    if (state.inRoom) {
        state.address = state.hosting ? std::to_string(g_netplayHostPort) : g_netplayJoinHost + ":" + std::to_string(g_netplayJoinPort);
    }
    state.error = g_panelError;
    for (const NetplayRoomEntry& entry : g_room.list) {
        state.members.push_back({entry.slot, entry.name, entry.character, entry.vehicle, (entry.flags & NetplayWire::kRoomTool) != 0,
                                 (entry.flags & NetplayWire::kRoomInRoom) != 0});
    }
    std::lock_guard lock(g_panelMutex);
    g_panelState = std::move(state);
}

void NetplayAutoFrame();

// A section change from the game thread, as a page's button does: SectionMgr::SetNextSection(id),
// RequestSceneChange (BootRace::StartMenuRace).
void NetplayGoToSection(CpuContext* ctx, uint32_t sectionMgr, uint32_t id) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = sectionMgr;
    ctx->gpr[4] = id;
    ctx->gpr[5] = 0;
    MKW_GUEST_NEXT(80635A3C)(ctx);
    if (Memory::Read32(sectionMgr + 0xC) != id) Memory::Write32(sectionMgr + 0xC, id);
    ctx->gpr[3] = sectionMgr;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = 0xFF;
    MKW_GUEST_NEXT(80635AC8)(ctx);
    *ctx = saved;
}

// Where a watcher goes after the race it watched: Worldwide's vote, or a friend room's page (its
// character pages come first, as for any newcomer to a friend room: netplay_wfc.cpp's RaceRoomFrame).
uint32_t NetplayWatchHome() {
    return g_wfcFriend ? kNetplaySectionFriendRoom : kNetplaySectionWfcVote;
}

// Out of the race room after the watch, keeping the friend room's mode the watched race had: the
// room's Start for this newcomer leads to that mode's vote (a battle room's to the battle vote).
void NetplayWatchRoomClose() {
    const bool friendRoom = g_wfcFriend;
    const uint32_t mode = g_wfcFriendMode;
    NetplayRoomClose(true);
    if (friendRoom) {
        g_wfcFriendMode = mode;
        Netplay::SetJoiningCover(true);  // until its character page (netplay_wfc.cpp's RaceRoomFrame)
    }
}

// The watch is over (the room went on to its vote, the host's relay sent the watcher away, or the
// results timed out): out of the race now, wherever it is, and out of the race room (it joins it
// as a member from its home section, as every newcomer does).
void NetplayWatchEnd(CpuContext* ctx, const std::string& why) {
    const uint32_t sectionMgr = Memory::Read32(kNetplaySectionMgr);
    if (!NetplayGuestRam(sectionMgr) || Memory::Read32(sectionMgr + 0x30) != 0) return;  // a section change under way
    const uint32_t home = NetplayWatchHome();
    RT_LOGF("netplay", "watch: %s at race frame %u; leaving the race for section 0x%02X\n", why.c_str(), g_netplayLastFrame, home);
    NetplayMenuRaceOver();
    NetplayWatchRoomClose();
    NetplayGoToSection(ctx, sectionMgr, home);
    g_watchEndedFrames = 1;
}

// The race of the room is over (Raceinfo stage 4, the same race frame everywhere): its results pages
// count down, then the game leaves them for the main menu and the room (unless the player already
// did, through the pages' own buttons: SectionMgr::SetNextSection, Netplay::RouteSection).
void NetplayResultsFrame(CpuContext* ctx) {
    if (!g_menuRace || !g_menuRaceSeen) {
        g_resultsSince = {};
        return;
    }
    const uint32_t raceinfo = NetplayRaceinfo();
    if (!raceinfo || Memory::Read32(raceinfo + kNetplayRaceinfoStage) < 4) return;
    const auto now = NetplayClock::now();
    if (g_resultsSince == NetplayClock::time_point{}) g_resultsSince = now;
    if (now - g_resultsSince < kNetplayResultsTime) return;
    const uint32_t sectionMgr = Memory::Read32(kNetplaySectionMgr);
    if (!NetplayGuestRam(sectionMgr) || Memory::Read32(sectionMgr + 0x30) != 0) return;  // a section change under way
    if (g_watching) {
        g_resultsSince = {};
        NetplayWatchEnd(ctx, "the watched race's results timed out");
        return;
    }
    RT_LOGF("netplay", "race %u: its results pages timed out; back to the room\n", unsigned(g_netplayRace));
    g_resultsSince = {};
    NetplayMenuRaceOver();
    // SetNextSection(main menu) and RequestSceneChange, as a page's button does (BootRace::StartMenuRace).
    const uint32_t home = NetplayRoomHome();
    const CpuContext saved = *ctx;
    ctx->gpr[3] = sectionMgr;
    ctx->gpr[4] = home;
    ctx->gpr[5] = 0;
    MKW_GUEST_NEXT(80635A3C)(ctx);
    if (Memory::Read32(sectionMgr + 0xC) != home) Memory::Write32(sectionMgr + 0xC, home);
    ctx->gpr[3] = sectionMgr;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = 0xFF;
    MKW_GUEST_NEXT(80635AC8)(ctx);
    *ctx = saved;
}

// Every game frame (Input::Manager::Update): the panel's actions, the room, and the start of its races.
void NetplayMenuFrame(CpuContext* ctx) {
    NetplayReadOwnVr();
    // A new VR after a Worldwide race: the relay takes the member's Join again once the room is open
    // (not during a race), so the next race's Start has it.
    static uint32_t sentVr = 0;
    if (g_room.open && g_room.welcomed && g_wfcRoom && g_room.roomRace != 0 && g_room.roomRace != g_room.playedRace) {
        const uint32_t vr = NetplayOwnVr();
        if (sentVr == 0) sentVr = vr;
        if (vr != sentVr) {
            sentVr = vr;
            g_room.join = NetplayJoinDatagram(g_netplaySlot);  // with the token: this member's new VR
            for (int i = 0; i < 3; ++i) NetplaySendTo(g_room.join.data(), int(g_room.join.size()));
            RT_LOGF("netplay", "wfc: VR %u for the next race\n", unsigned(vr));
        }
    } else if (!g_room.open) {
        sentVr = 0;
    }
    std::vector<std::function<void()>> commands;
    {
        std::lock_guard lock(g_panelMutex);
        commands.swap(g_panelCommands);
    }
    for (auto& command : commands) {
        try {
            g_panelError.clear();
            command();
        } catch (const std::exception& error) {
            g_panelError = error.what();
            RT_LOGF("netplay", "%s\n", error.what());
            // A room that could not be opened or joined is closed; a failed start leaves it as it is.
            if (!g_menuRace && !(g_room.open && g_room.welcomed)) NetplayRoomClose(false);
        }
    }
    if (g_watchEndedFrames && ++g_watchEndedFrames % 120 == 0 && g_watchEndedFrames <= 600) {
        const uint32_t sectionMgr = Memory::Read32(kNetplaySectionMgr);
        const uint32_t section = NetplayGuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
        RT_LOGF("netplay", "watch: %u frames after the watch: section 0x%02X, next 0x%02X, change %u\n", g_watchEndedFrames,
                NetplayGuestRam(section) ? Memory::Read32(section) : 0xFFu, NetplayGuestRam(sectionMgr) ? Memory::Read32(sectionMgr + 0xC) : 0xFFu,
                NetplayGuestRam(sectionMgr) ? Memory::Read32(sectionMgr + 0x30) : 0xFFu);
    }
    if (g_watching && g_room.open) {
        // The room closed (its vote is on) or the lobby is gone: the watch is over.
        const bool closed = !NetplayLobby::Active() || NetplayLobby::Current().id == 0 || NetplayLobby::Suspended();
        if (g_menuRace && g_menuRaceSeen && (closed || !g_room.error.empty())) {
            NetplayWatchEnd(ctx, closed ? std::string("the room went on to its vote") : "the host: " + g_room.error);
        } else if (!g_menuRace && closed) {
            RT_LOGF("netplay", "watch: the room went on to its vote before the watch began\n");
            NetplayRoomClose(true);
        }
    }
    if (g_room.open && g_room.menu) {
        try {
            const auto now = NetplayClock::now();
            if (!g_menuRace) {
                if (g_returning && NetplayInMainMenu()) g_returning = false;
                NetplayRoomPoll();
                if (g_room.welcomed && g_room.error.empty() && now - g_room.lastHeard > kNetplayHostGone) {
                    g_room.error = "no word from the host for 30 seconds";
                }
                if (!g_room.welcomed && g_room.error.empty() && now - g_room.begin > std::chrono::seconds(20)) {
                    g_room.error = "no answer from the host at " + g_netplayJoinHost + ":" + std::to_string(g_netplayJoinPort) +
                                   " (is its room open, and is its UDP port reachable?)";
                }
                if (g_room.sendReopen && g_room.roomRace != g_room.playedRace) g_room.sendReopen = false;
                if (g_room.started && g_room.error.empty() && NetplayInMainMenu()) NetplayMenuBeginRace(ctx);
            } else if (g_room.welcomed && now - g_room.lastPing >= std::chrono::seconds(1)) {
                // Loading, racing or on the results pages: the room learns where this game is (race
                // datagrams are the race code's).
                g_room.lastPing = now;
                const NetplayHeader ping = NetplayMakeHeader(NetplayKind::Ping, uint32_t(NetplayWhere()));
                NetplaySendTo(&ping, int(sizeof(ping)));
            }
        } catch (const std::exception& error) {
            g_room.error = error.what();
        }
        if (!g_room.error.empty() && !g_menuRace) {
            g_panelError = g_room.error;
            NetplayRoomClose(false);
        }
    }
    if (g_room.open && g_room.menu) NetplayResultsFrame(ctx);
    NetplayAutoFrame();
    NetplayPublishPanel();
}

void NetplayPanelCommand(std::function<void()> command) {
    std::lock_guard lock(g_panelMutex);
    g_panelCommands.push_back(std::move(command));
}

uint32_t NetplayMembersInRoom() {
    uint32_t count = 0;
    for (const NetplayRoomEntry& entry : g_room.list) count += (entry.flags & NetplayWire::kRoomInRoom) != 0;
    return count;
}

// --netplay-auto-*: once per game frame, after the room's own work. Acts only in the settled main menu,
// as a player at the panel would.
void NetplayAutoFrame() {
    if (g_auto.mode == NetplayAuto::Mode::Off || g_menuRace || g_returning || !NetplayInMainMenu()) return;
    const auto now = NetplayClock::now();
    if (!g_auto.issued) {
        g_auto.issued = true;
        Netplay::PanelPlayer player;
        player.name = g_netplayName;
        if (g_netplayRacer) {
            player.character = g_netplayRacer->first;
            player.vehicle = g_netplayRacer->second;
        }
        if (g_auto.mode == NetplayAuto::Mode::Host) {
            RT_LOGF("netplay", "auto: hosting a room on 127.0.0.1:%u from the main menu\n", unsigned(g_auto.port));
            Netplay::PanelHost(g_auto.port, true, g_auto.race.delay, player);
        } else {
            RT_LOGF("netplay", "auto: joining the room at %s from the main menu\n", g_auto.address.c_str());
            Netplay::PanelJoin(g_auto.address, player);
        }
        return;
    }
    {
        std::lock_guard lock(g_panelMutex);
        if (!g_panelCommands.empty()) return;  // the host or join action runs at the next frame
    }
    // A bot nobody plays with does not linger (a hidden game blocks the next test).
    static const NetplayClock::time_point since = now;
    if (g_auto.done == 0 && now - since > std::chrono::minutes(10)) {
        RT_LOGF("netplay", "auto: no race in 10 minutes; leaving\n");
        NetplayRoomClose(true);
        RuntimeFlushAndExit(3);
    }
    if (g_netplayHosting && g_auto.races == 0 && g_auto.done > 0 && g_room.welcomed && g_room.list.size() <= 1) {
        RT_LOGF("netplay", "auto: everyone else left after %u races; closing the room\n", g_auto.done);
        NetplayRoomClose(true);
        RuntimeFlushAndExit(EXIT_SUCCESS);
    }
    if (!g_room.open && g_auto.mode == NetplayAuto::Mode::Join && g_auto.done == 0) {
        // Not joined yet (no room there, or it refused): ask again, as a player would.
        static NetplayClock::time_point lastTry{};
        if (lastTry == NetplayClock::time_point{}) {
            RT_LOGF("netplay", "auto: no room at %s yet (%s); asking again\n", g_auto.address.c_str(), g_panelError.c_str());
        }
        if (now - lastTry < std::chrono::seconds(2)) return;
        lastTry = now;
        g_auto.issued = false;
        return;
    }
    if (!g_room.open) {
        // Closed by the host, refused, or never answered: fine only once the races ran (a bot that
        // follows the host's races until it closes the room, or one whose races all ran).
        const bool fine = g_auto.done > 0 && (g_auto.races == 0 || g_auto.done >= g_auto.races);
        RT_LOGF("netplay", "auto: the room is gone after %u races%s%s\n", g_auto.done, g_panelError.empty() ? "" : ": ",
                g_panelError.c_str());
        RuntimeFlushAndExit(fine ? EXIT_SUCCESS : 3);
    }
    if (g_auto.races != 0 && g_auto.done >= g_auto.races) {
        // The host waits until everyone is back in the room (at most 30 s), so closing the room cuts
        // nobody's results short.
        if (g_auto.doneAt == NetplayClock::time_point{}) g_auto.doneAt = now;
        if (g_netplayHosting && NetplayMembersInRoom() < g_room.list.size() && now - g_auto.doneAt < std::chrono::seconds(30)) return;
        RT_LOGF("netplay", "auto: %u races done; leaving the room\n", g_auto.done);
        NetplayRoomClose(true);
        RuntimeFlushAndExit(EXIT_SUCCESS);
    }
    if (g_netplayHosting && g_room.welcomed && !g_room.sendStart && !g_room.started && g_room.roomRace != 0 &&
        g_room.roomRace != g_room.playedRace && NetplayMembersInRoom() >= g_auto.start) {
        Netplay::PanelStartRace(g_auto.race);
    }
}

} // namespace

extern "C" void Netplay_CanRaceEnd(CpuContext* ctx) {
    if (!g_netplayRequested) {
        // An offline race after a race of the in-game room: the vtable slot still points here.
        MKW_GUEST_NEXT(80536054)(ctx);
        return;
    }
    const uint32_t raceinfo = NetplayRaceinfo();
    uint32_t done = 1;
    if (raceinfo) {
        const uint32_t players = Memory::Read32(raceinfo + kNetplayRaceinfoPlayers);
        for (uint32_t slot = 0; slot < g_netplayHumans && done; ++slot) {
            if (!g_netplayHuman[slot]) continue;
            const uint32_t player = NetplayGuestRam(players) ? Memory::Read32(players + slot * 4) : 0;
            if (NetplayGuestRam(player) && !(Memory::Read32(player + 0x38) & 2)) done = 0;  // still racing
        }
    }
    ctx->gpr[3] = done;
}
REGISTER_NATIVE_FUNCTION_AS(0x819FF200, Netplay_CanRaceEnd, "Netplay_CanRaceEnd");

// The finish. RaceinfoPlayer::EndRace gives a racer with a screen on this game (race scenario player
// +0x6, s8, -1: none) a real controller holder at +0x48, and AI::Player::UpdatePostRaceDriving then
// copies the AI's post-race inputs into it (RaceinfoPlayer::CopyCPUInputs); Raceinfo::EndPlayerRace
// ends that screen's ghost writing. Each game's screen shows its own racer, so a finish differed per
// game: play-test ww-play-d desynced at the race frame the host's human won, in 2 of 4 races, racer 0
// first. During both calls the racer counts as having a screen exactly when it is racer 0 (the real
// local racer on every game, Netplay::LocalRacer), screen 0, the same everywhere.
namespace {
constexpr uint32_t kNetplayPlayerScreen = 0x6;  // race scenario RacedataPlayer, s8

struct NetplayCanonicalScreen {
    uint32_t field = 0;
    uint8_t saved = 0;
    explicit NetplayCanonicalScreen(uint32_t racer) {
        const uint32_t racedata = Memory::Read32(PlayerSlots::kRacedataGlobal);
        if (!g_netplayRequested || !NetplayGuestRam(racedata) || racer >= PlayerSlots::kMaxPlayers) return;
        field = PlayerSlots::PlayerAddress(racedata, racedata + PlayerSlots::kScenarioOffsets[0], racer) + kNetplayPlayerScreen;
        saved = Memory::Read8(field);
        const uint8_t canonical = racer == Netplay::LocalRacer() ? 0 : 0xFF;
        if (saved != canonical) {
            RT_LOGF("netplay", "finish: racer %u's screen is %d on this game, %d on every game\n", racer, int(int8_t(saved)),
                    int(int8_t(canonical)));
        }
        Memory::Write8(field, canonical);
    }
    ~NetplayCanonicalScreen() {
        if (field) Memory::Write8(field, saved);
    }
};
}  // namespace

void RaceLaps_EndRace(CpuContext* ctx, void (*next)(CpuContext*));  // race_laps.cpp: with a set lap count
void SectorsAhead_TakeBack();  // race_oracle.cpp: a finish looks at the other racers

// RaceinfoPlayer::EndRace(this, timer, ...): this +0x8 is the racer.
extern "C" void Netplay_EndRace_805347f4(CpuContext* ctx) {
    SectorsAhead_TakeBack();
    NetplayCanonicalScreen screen(Memory::Read8(ctx->gpr[3] + 0x8));
    RaceLaps_EndRace(ctx, MKW_GUEST_NEXT(805347F4));
}
REGISTER_NATIVE_WRAPPER_AS(0x805347F4, Netplay_EndRace_805347f4, "Netplay_EndRace_805347f4");

// Raceinfo::EndPlayerRace(this, racer).
extern "C" void Netplay_EndPlayerRace_80533c6c(CpuContext* ctx) {
    SectorsAhead_TakeBack();
    NetplayCanonicalScreen screen(ctx->gpr[4] & 0xFF);
    MKW_GUEST_NEXT(80533C6C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80533C6C, Netplay_EndPlayerRace_80533c6c, "Netplay_EndPlayerRace_80533c6c");

// Diagnostic (MKW100_NETPLAY_TEST_RNG_LOG=FROM:TO): every Random::Next / NextLimited call in race
// frames FROM..TO with its caller, instance and result, to find race code whose random draws differ
// between games (a draw only one game makes shifts every later one).
namespace {
bool NetplayRngLogFrame(uint32_t& frame) {
    static uint32_t from = 1, to = 0;
    static const bool on = [] {
        const char* text = std::getenv("MKW100_NETPLAY_TEST_RNG_LOG");
        if (!text) return false;
        from = uint32_t(std::strtoul(text, nullptr, 0));
        const char* colon = std::strchr(text, ':');
        to = colon ? uint32_t(std::strtoul(colon + 1, nullptr, 0)) : UINT32_MAX;
        return true;
    }();
    if (!on) return false;
    const uint32_t raceinfo = NetplayRaceinfo();
    if (!raceinfo) return false;
    frame = Memory::Read32(raceinfo + 0x20);  // Raceinfo::raceFrames
    return frame >= from && frame <= to;
}
}  // namespace

// The coin battle's coin manager (0x80881994) respawns a coin only where no screen sees it: it asks the
// coin for its ClipInfo (Object::GetClipInfo, vtable +0x30, the call returning to 0x80881E5C) and wants
// all four per-screen bytes at +0x20 set (1: clipped, out of that screen's view). That is the renderer's
// culling of each game's own camera, and each game's camera follows its own racer, so a coin came back
// on one game and not the other (coin-h: the coin manager was the same on both games through race frame
// 5390 and not at 5391; coin-i: the same coin pickups on both). In netplay races the spot counts as out
// of every screen's view: coins respawn on their timer alone, the same on every game.
//
// The same for one object class (vtable 0x808DC774) that sw-coin0x22 found in a coin battle on arena
// 0x22: its Calc (0x8087A718, calls returning to 0x8087AD84 / 0x8087ADAC) goes through its parts and
// takes a branch only for a part that the screen of a given index sees, and its part's state function
// (0x80875D70, call returning to 0x80875DD8) does extra work only when some screen sees it. A CPU
// racer's coin pickup came one race frame apart on the two games (race frame 2253, the same kart
// positions on both). Forcing either of the two fixed it; both count as out of view now. The 59 other
// callers were left alone: every course (VS) and arena (balloon, coin) stayed in sync with each game
// showing its own racer (sweep 08.12.2026). MKW100_NETPLAY_TEST_CLIP finds the next one.
static bool NetplayClipForced(uint32_t lr) {
    switch (lr) {
    case 0x80881E5Cu:  // the coin manager's respawn
    case 0x80875DD8u:  // vtable 0x808DC774's part state
    case 0x8087AD84u:  // vtable 0x808DC774's Calc
    case 0x8087ADACu:
        return true;
    default:
        return false;
    }
}

extern "C" void Netplay_ObjectGetClipInfo_8067da54(CpuContext* ctx) {
    const uint32_t lr = uint32_t(ctx->lr);
    MKW_GUEST_NEXT(8067DA54)(ctx);
    // Test switch MKW100_NETPLAY_TEST_CLIP: "log" logs each caller once, "all" also forces every
    // caller's answer, "LR,LR,..." (hex) forces those callers'. In an offline test race too (with the
    // netplay callers above forced as well).
    static const std::string testClip = [] {
        const char* text = std::getenv("MKW100_NETPLAY_TEST_CLIP");
        return std::string(text ? text : "");
    }();
    if (!g_netplayRequested && (testClip.empty() || !BootRace::Scripted())) return;
    bool force = NetplayClipForced(lr);
    if (!testClip.empty()) {
        static std::set<uint32_t> seen;
        if (seen.insert(lr).second) RT_LOGF("netplay", "clip test: caller %08X\n", lr);
        char hex[16];
        std::snprintf(hex, sizeof(hex), "%08X", lr);
        if (testClip == "all" || testClip.find(hex) != std::string::npos) force = true;
    }
    if (!force) return;
    const uint32_t clip = ctx->gpr[3];
    if (!NetplayGuestRam(clip)) return;
    static bool logged = false;
    if (!logged) {
        logged = true;
        RT_LOGF("netplay", "objects: coin respawns and the coin arena objects ignore what each game's screen sees (every game the same)\n");
    }
    Memory::Write32(clip + 0x20, 0x01010101u);
}
REGISTER_NATIVE_WRAPPER_AS(0x8067DA54, Netplay_ObjectGetClipInfo_8067da54, "Netplay_ObjectGetClipInfo_8067da54");

// The driver models' animations (DriverController::Update, 0x807CB360, and the controller code at
// 0x807C6A44) pick some animations at random from the race's shared Random, the one the coin
// battle's coin spawns (0x80881994) and objects draw from too. Each game shows its own racer, and its
// drivers' animations differ (coin-c: the joiner made one more draw at race frame 1158), so every
// later shared draw shifted on one game only: the coins came up elsewhere and a coin battle desynced
// (f7-coin, coin-a..c; with every game showing racer 0 it stayed in sync, coin-b). In netplay races
// those two calls draw from a generator of this game's own instead: animations are presentation.
bool NetplayPresentationDraw(uint32_t lr) {
    return g_netplayRequested && (lr == 0x807CB888u || lr == 0x807C6BB0u);
}

uint32_t NetplayPresentationRandom() {
    static uint32_t state = 0x2545F491u;  // xorshift32
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

extern "C" void Netplay_RandomNext_80555578(CpuContext* ctx) {
    const uint32_t self = ctx->gpr[3], lr = uint32_t(ctx->lr);
    if (NetplayPresentationDraw(lr)) {
        ctx->gpr[3] = NetplayPresentationRandom();
        return;
    }
    MKW_GUEST_NEXT(80555578)(ctx);
    if (uint32_t frame = 0; NetplayRngLogFrame(frame)) {
        std::fprintf(stderr, "[rng] f%u next this %08X lr %08X -> %08X\n", frame, self, lr, ctx->gpr[3]);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80555578, Netplay_RandomNext_80555578, "Netplay_RandomNext_80555578");

// The Bullet Bill (Kart::Killer::Activate, called by Kart::Movement::ActivateBullet) sets the rank it
// runs to (Killer +0x14: after 180 frames it ends at that rank or better, after 480 frames anyway): the
// racer's rank less an entry of a 12-entry s16 table by kart count (0x80891FB0: 1, 1, 1, 1, 2, 2, 3, 3,
// 4, 4, 5, 5, about half the field), which it copies to its stack frame and indexes with the kart count
// less 1. Past 12 karts that reads the stack past the copy: whatever earlier code left there. A live
// view watcher runs other camera code, so its Bullet Bills ran to other ranks than the racers' (rep-1b-b
// and rep-1b-c: racer 8's, from rank 22, ended at rank 11 at race frame 2174 on the racers' games and
// ran on to rank 3 on the watchers'; the relay saw the watchers' DESYNC at 2280). In netplay races past
// 12 karts the entry continues the table, (karts - 1) / 2: every game the same.
extern "C" void Netplay_KillerActivate_8059b7b8(CpuContext* ctx) {
    const uint32_t killer = ctx->gpr[3];
    KartWorkers::WaitForEarlier();  // the item choice asks every kart for its Bullet Bill
    MKW_GUEST_NEXT(8059B7B8)(ctx);
    if (!g_netplayRequested || !NetplayGuestRam(killer)) return;
    const uint32_t manager = Memory::Read32(0x809C18F8);  // Kart::Manager
    const uint32_t raceinfo = Memory::Read32(0x809BD730);
    if (!NetplayGuestRam(manager) || !NetplayGuestRam(raceinfo)) return;
    const uint32_t karts = Memory::Read8(manager + 0x24);
    if (karts <= 12) return;
    const uint32_t pointers = Memory::Read32(killer);  // Kart::Link: the kart's pointers
    const uint32_t settings = NetplayGuestRam(pointers) ? Memory::Read32(pointers) : 0;
    const uint32_t players = Memory::Read32(raceinfo + 0x0C);
    if (!NetplayGuestRam(settings) || !NetplayGuestRam(players)) return;
    const uint32_t racer = Memory::Read8(settings + 0x10);
    const uint32_t player = Memory::Read32(players + racer * 4);
    if (!NetplayGuestRam(player)) return;
    const int32_t rank = Memory::Read8(player + 0x20);
    const int32_t target = std::max<int32_t>(1, rank - int32_t((karts - 1) / 2));
    const int32_t game = int16_t(Memory::Read16(killer + 0x14));
    Memory::Write16(killer + 0x14, uint16_t(target));
    RT_LOGF("netplay", "racer %u's Bullet Bill at race frame %u runs from rank %d to rank %d (the game's read past its "
                       "12-kart table: rank %d)\n",
            racer, Memory::Read32(raceinfo + 0x20), rank, target, game);
}
REGISTER_NATIVE_WRAPPER_AS(0x8059B7B8, Netplay_KillerActivate_8059b7b8, "Netplay_KillerActivate_8059b7b8");

void NetplayVotePick(CpuContext* ctx, uint32_t voters);  // netplay_wfc.cpp
extern "C" void Netplay_RandomNextLimited_805555cc(CpuContext* ctx) {
    KartWorkers::WaitForEarlier();  // karts may run on several threads (kart_loops.cpp): in the game's order
    const uint32_t self = ctx->gpr[3], limit = ctx->gpr[4], lr = uint32_t(ctx->lr);
    if (NetplayPresentationDraw(lr)) {
        ctx->gpr[3] = limit ? uint32_t((uint64_t(NetplayPresentationRandom()) * limit) >> 32) : 0;
        return;
    }
    MKW_GUEST_NEXT(805555CC)(ctx);
    // SELECTHandler::DecideTrack's draw of the vote's winner: players past 12 (netplay_wfc.cpp).
    if (lr == 0x80661DDCu) NetplayVotePick(ctx, limit);
    if (uint32_t frame = 0; NetplayRngLogFrame(frame)) {
        std::fprintf(stderr, "[rng] f%u limited %u this %08X lr %08X -> %u\n", frame, limit, self, lr, ctx->gpr[3]);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805555CC, Netplay_RandomNextLimited_805555cc, "Netplay_RandomNextLimited_805555cc");

void NetplayCameraLog(uint32_t frame);  // below, with the camera hooks

// Diagnostic (MKW100_NETPLAY_TEST_KART=R:FROM:TO, R a racer or "all"): in race frames FROM..TO, each
// such racer's input (its holder's state: a CPU's is the AI's decision) and a hash of the first 0x300
// bytes of each object its Kart::Pointers' first 25 words point to, words that look like guest pointers
// left out (heap addresses differ between games): which part of which kart differs first between two
// games. Then " | item ID COUNT" (its Item::Player's inventory) and, with MKW100_NETPLAY_TEST_KART_RAW,
// raw words of some of its objects.
void NetplayKartDump(uint32_t raceinfo, uint32_t frame) {
    static uint32_t first = 0, last = 0, from = 0, to = 0;
    static const bool on = [] {
        const char* text = std::getenv("MKW100_NETPLAY_TEST_KART");
        if (!text || !text[0]) return false;
        char* end = nullptr;
        if (text[0] == 'a') {
            first = 0;
            last = UINT32_MAX;
            end = const_cast<char*>(std::strchr(text, ':'));
        } else {
            first = last = uint32_t(std::strtoul(text, &end, 0));
        }
        from = end && *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 0)) : 0;
        to = end && *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 0)) : UINT32_MAX;
        return true;
    }();
    if (!on || !raceinfo || frame < from || frame > to) return;
    const auto pointerLike = [](uint32_t v) { return Memory::IsObjectRam(v); };
    const uint32_t manager = Memory::Read32(0x809C18F8);
    const uint32_t karts = NetplayGuestRam(manager) ? Memory::Read32(manager + 0x20) : 0;
    if (!NetplayGuestRam(karts)) return;
    const uint32_t count = Memory::Read8(manager + 0x24);
    char text[64];
    for (uint32_t racer = first; racer <= last && racer < count; ++racer) {
        std::string line = "[kart] f" + std::to_string(frame) + " r" + std::to_string(racer);
        if (const uint32_t holder = NetplayHolderOf(raceinfo, racer)) {
            line += " input ";
            for (uint32_t i = 0; i < kNetplayStateBytes; ++i) {
                std::snprintf(text, sizeof(text), "%02X", unsigned(Memory::Read8(holder + kNetplayHolderState + i)));
                line += text;
            }
        }
        const uint32_t kart = Memory::Read32(karts + racer * 4);
        const uint32_t pointers = NetplayGuestRam(kart) ? Memory::Read32(kart) : 0;
        line += " objects";
        for (uint32_t w = 0; w < 25 && NetplayGuestRam(pointers); ++w) {  // 24: the Bullet Bill (Kart::Killer)
            const uint32_t object = Memory::Read32(pointers + w * 4);
            const uint32_t bytes = w == 24 ? 0x48 : 0x300;  // the Bullet Bill's known fields only
            uint32_t hash = 2166136261u;
            if (NetplayGuestRam(object) && NetplayGuestRam(object + bytes - 4)) {
                for (uint32_t o = 0; o < bytes; o += 4) {
                    const uint32_t v = Memory::Read32(object + o);
                    if (!pointerLike(v)) hash = (hash ^ v) * 16777619u;
                }
            } else {
                hash = 0;
            }
            std::snprintf(text, sizeof(text), " %08X", hash);
            line += text;
        }
        const uint32_t items = Memory::Read32(0x809C3618);  // Item::Manager::sInstance
        if (NetplayGuestRam(items) && racer < Memory::Read8(items + 0x10)) {
            const uint32_t inventory = Memory::Read32(items + 0x14) + racer * 0x248 + 0x88;  // Item::Player +0x88
            if (NetplayGuestRam(inventory)) {
                std::snprintf(text, sizeof(text), " | item %X %u", Memory::Read32(inventory + 4), Memory::Read32(inventory + 8));
                line += text;
            }
        }
        // MKW100_NETPLAY_TEST_KART_RAW=K:N[@W][,K:N[@W]...]: N words of object K from word W on (K 24 is
        // the Bullet Bill, Kart::Killer), one " | raw K@W" group each.
        struct RawPart { uint32_t object, words, start; };
        static std::vector<RawPart> rawParts = [] {
            std::vector<RawPart> parts;
            const char* value = std::getenv("MKW100_NETPLAY_TEST_KART_RAW");
            for (const char* p = value; p && *p;) {
                char* end = nullptr;
                RawPart part{uint32_t(std::strtoul(p, &end, 0)), 16, 0};
                if (end && *end == ':') part.words = std::min<uint32_t>(uint32_t(std::strtoul(end + 1, &end, 0)), 0x100);
                if (end && *end == '@') part.start = uint32_t(std::strtoul(end + 1, &end, 0));
                if (part.object < 25) parts.push_back(part);
                p = end && *end == ',' ? end + 1 : nullptr;
            }
            return parts;
        }();
        for (const RawPart& part : rawParts) {
            if (!NetplayGuestRam(pointers)) break;
            const uint32_t object = Memory::Read32(pointers + part.object * 4);
            std::snprintf(text, sizeof(text), " | raw %u@%u", part.object, part.start);
            line += text;
            for (uint32_t w = part.start; w < part.start + part.words && NetplayGuestRam(object + w * 4); ++w) {
                std::snprintf(text, sizeof(text), " %08X", Memory::Read32(object + w * 4));
                line += text;
            }
        }
        std::fprintf(stderr, "%s\n", line.c_str());
    }
    // The race camera manager's live view bytes (+0x24..+0x27: +0x25 live view on, +0x27 the racer it
    // follows) and its camera count: gameplay code that asks "is this kart the one on screen" reads them.
    const uint32_t cameras = Memory::Read32(0x809C19B8);
    if (NetplayGuestRam(cameras))
        std::fprintf(stderr, "[kart-cam] f%u b24 %08X n %u/%u\n", frame, Memory::Read32(cameras + 0x24), Memory::Read32(cameras + 0x1C),
                     Memory::Read32(cameras + 0x20));
}

// Diagnostic (MKW100_NETPLAY_TEST_DUMP=GLOBAL:SIZE:FROM:TO, numbers in hex or decimal): in race
// frames FROM..TO, every 64-byte block of the object *GLOBAL that changed since the last frame, as
// hex, to diff two games' copies of a manager (desync hunting).
void NetplayObjectDump() {
    static uint32_t global = 0, size = 0, from = 0, to = 0;
    static const bool on = [] {
        const char* text = std::getenv("MKW100_NETPLAY_TEST_DUMP");
        if (!text) return false;
        char* end = nullptr;
        global = uint32_t(std::strtoul(text, &end, 0));
        size = end && *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 0)) : 0;
        from = end && *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 0)) : 0;
        to = end && *end == ':' ? uint32_t(std::strtoul(end + 1, &end, 0)) : 0;
        return global != 0 && size != 0;
    }();
    if (!on) return;
    const uint32_t raceinfo = NetplayRaceinfo();
    if (!raceinfo) return;
    const uint32_t frame = Memory::Read32(raceinfo + 0x20);
    if (frame < from || frame > to) return;
    const uint32_t object = Memory::Read32(global);
    if (!NetplayGuestRam(object)) return;
    static std::vector<uint8_t> last;
    if (last.size() != size) last.assign(size, 0xA5);
    for (uint32_t block = 0; block < size; block += 64) {
        const uint32_t n = std::min<uint32_t>(64, size - block);
        bool changed = false;
        uint8_t bytes[64];
        for (uint32_t i = 0; i < n; ++i) {
            bytes[i] = Memory::Read8(object + block + i);
            if (bytes[i] != last[block + i]) changed = true;
            last[block + i] = bytes[i];
        }
        if (!changed) continue;
        char line[200];
        int at = std::snprintf(line, sizeof(line), "[dump] f%u +%05X ", frame, block);
        for (uint32_t i = 0; i < n && at < int(sizeof(line)) - 3; ++i) at += std::snprintf(line + at, sizeof(line) - at, "%02X", bytes[i]);
        std::fprintf(stderr, "%s\n", line);
    }
}
void NetplayPatchOwnViewVtables();  // below, with the camera hooks

namespace {
// A watcher's pace: while the race's inputs it holds run more than a second ahead of the frame it is
// at, it runs frames as fast as it can (VI turbo: a retrace every 1 ms), draws only every other one
// (the game's half-rate path) and is silent; once
// within a few frames of them, at the race's own pace with sound again.
void NetplayWatchFast(bool fast, uint32_t frame, CpuContext* ctx) {
    if (fast == g_watchFast) return;
    // DIAG MKW100_NETPLAY_TEST_WATCH_FULL_RATE=1: catching up draws every frame (desync hunting: a
    // second watcher of the same race, the half-rate path against none).
    static const bool fullRate = std::getenv("MKW100_NETPLAY_TEST_WATCH_FULL_RATE") != nullptr;
    if (!fullRate) LocalVs::ForceHalfRate(ctx, fast);  // the game's own half-rate rendering: a frame drawn of two
    g_watchFast = fast;
    if (fast) {
        g_watchFastSince = std::chrono::steady_clock::now();
        g_watchFastFrom = frame;
        g_watchLockstepOwn = !VI_HLE_LockstepEnabled();  // a --lockstep test runs as fast as it can already
        if (g_watchLockstepOwn) VI_HLE_SetTurbo(true);
        g_watchSilencedOwn = !AudioBackend::Instance().Silenced();
        if (g_watchSilencedOwn) AudioBackend::Instance().SetSilenced(true);
        RT_LOGF("netplay", "watch: race frame %u, the race is at %u; catching up\n", frame, g_netplayComplete);
        return;
    }
    if (g_watchLockstepOwn) VI_HLE_SetTurbo(false);
    if (g_watchSilencedOwn) AudioBackend::Instance().SetSilenced(false);
    g_watchLockstepOwn = g_watchSilencedOwn = false;
    if (frame == UINT32_MAX || frame < g_watchFastFrom) return;  // the watch ended while catching up
    g_watchLive = true;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_watchFastSince).count();
    RT_LOGF("netplay", "watch: caught up at race frame %u (%u frames in %.1f s, %.0f frames/s)\n", frame, frame - g_watchFastFrom,
            seconds, seconds > 0 ? double(frame - g_watchFastFrom) / seconds : 0.0);
}

// The camera the live view shows (RaceCameraMgr 0x809C19B8: +0x14 a camera a racer, +0x18 the
// screens' cameras, +0x1C their count, +0x27 the focused racer), for the log: whose camera is on screen.
void NetplayLogLiveCamera(const char* when) {
    const uint32_t manager = Memory::Read32(0x809C19B8);
    if (!NetplayGuestRam(manager)) return;
    const uint32_t count = Memory::Read32(manager + 0x1C);
    const uint32_t cameras = Memory::Read32(manager + 0x14);
    const uint32_t screens = Memory::Read32(manager + 0x18);
    const uint32_t shown = NetplayGuestRam(screens) ? Memory::Read32(screens) : 0;
    int racer = -1;
    for (uint32_t i = 0; i < count && i < 256 && NetplayGuestRam(cameras); ++i) {
        if (Memory::Read32(cameras + i * 4) == shown) racer = int(i);
    }
    RT_LOGF("netplay", "watch: %s: cameras %u, focused racer %u, the screen shows racer %d's camera\n", when, count,
            unsigned(Memory::Read8(manager + 0x27)), racer);
}

// A watcher in the game's own live view (sections 0x6A/0x6B, MKW100_NETPLAY_WATCH_SECTION) switches
// the racer it follows as the stock live view does: Pages::RaceHUD::ChangeFocusedPlayer (0x80856B74,
// the HUD's OnNext/OnPrevPlayerSwitch: next = 0, previous = 1 in r5), whose BeforeControlUpdate then
// moves the camera (RaceCameraMgr::ChangeFocusedPlayer). The stock actions never fire here: holder 0
// carries the watched host's inputs. So this reads the real controller (holder 0 before the host's
// state goes in): D-pad (Input::State's trick: 3 left, 4 right) or the stick pushed left or right.
}  // namespace
extern "C" void Netplay_HudChangeFocus_80856b74(CpuContext* ctx);  // below
namespace {
constexpr uint32_t kNetplayLiveViewHudPage = 0x49;  // its race HUD page (live-a: activated in the race)
void NetplayWatchSwitch(CpuContext* ctx, uint32_t holder) {
    static int lastDirection = 0;
    static uint32_t logIn = 0;  // frames to the camera's log line after a switch
    if (logIn != 0 && --logIn == 0) NetplayLogLiveCamera("half a second after the switch");
    const NetplayState pad = NetplayReadState(holder);
    const uint8_t trick = pad[14], stickX = pad[12];  // Input::State +0x12 trick, +0x10 quantised stick X (0..14)
    int direction = trick == 4 || stickX >= 12 ? 1 : trick == 3 || stickX <= 2 ? -1 : 0;
    // Test (MKW100_NETPLAY_TEST_WATCH_SWITCH=1): "next" every 10 s of the live race, for headless runs.
    static const bool testSwitch = std::getenv("MKW100_NETPLAY_TEST_WATCH_SWITCH") != nullptr;
    static uint32_t testFrames = 0;
    ++testFrames;
    if (testSwitch) direction = testFrames % 600 >= 300 && testFrames % 600 < 310 ? 1 : 0;  // not the scripted driver's stick
    const bool pressed = direction != 0 && direction != lastDirection;
    lastDirection = direction;
    if (!pressed || (g_watchFast && !testSwitch)) return;
    const uint32_t sectionMgr = Memory::Read32(kNetplaySectionMgr);
    const uint32_t section = NetplayGuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
    if (!NetplayGuestRam(section)) return;
    const uint32_t id = Memory::Read32(section);
    if (id < 0x6A || id > 0x6F) return;
    const uint32_t hud = Memory::Read32(section + 0x8 + kNetplayLiveViewHudPage * 4);
    if (!NetplayGuestRam(hud)) return;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = hud;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = direction < 0 ? 1 : 0;
    Netplay_HudChangeFocus_80856b74(ctx);
    *ctx = saved;
    const uint32_t driverMgr = Memory::Read32(0x809C2F38);  // DriverMgr::ChangeFocusedPlayer's (+0x1EC)
    RT_LOGF("netplay", "watch: %s racer: the HUD follows racer %u (driver focus %u, camera switch pending %u)\n",
            direction < 0 ? "previous" : "next", Memory::Read32(hud + 100),
            NetplayGuestRam(driverMgr) ? unsigned(Memory::Read8(driverMgr + 0x1EC)) : 0xFFu, unsigned(Memory::Read8(hud + 104)));
    logIn = 30;
}

// Pages::RaceHUD::ChangeFocusedPlayer (0x80856B74: r3 the HUD, r5 0 next / 1 previous), also called
// by the live view HUD's BeforeControlUpdate once the followed racer finished. The stock one cycles
// through every racer of the first 12; the stock live view has only humans, and following a CPU racer
// (MKW100's low-detail karts) crashed in Audio::RaceMgr::Calc (live-f). For a watcher it cycles
// through the race's humans who have not finished (all of them, past 12 too), as the stock one does:
// the HUD's racer (+0x64), its camera switch request (+0x68) and DriverMgr's focus (+0x1EC).
extern "C" void Netplay_HudChangeFocus_80856b74(CpuContext* ctx) {
    if (!g_watching || g_netplayHumans == 0) { MKW_GUEST_NEXT(80856B74)(ctx); return; }
    const uint32_t hud = ctx->gpr[3];
    const int step = ctx->gpr[5] == 0 ? 1 : -1;
    const uint32_t current = Memory::Read32(hud + 100);
    const uint32_t raceinfo = Memory::Read32(kNetplayRaceinfoGlobal);
    const uint32_t players = NetplayGuestRam(raceinfo) ? Memory::Read32(raceinfo + 0xC) : 0;
    const auto finished = [&](uint32_t racer) {
        const uint32_t player = NetplayGuestRam(players) ? Memory::Read32(players + racer * 4) : 0;
        return NetplayGuestRam(player) && (Memory::Read32(player + 0x38) & 0x10) != 0;
    };
    const int humans = int(g_netplayHumans);
    for (int i = 1; i <= humans; ++i) {
        const uint32_t racer = uint32_t(((int(current) + step * i) % humans + humans) % humans);
        if (racer == current) break;
        if (!NetplayHumanRacer(racer) || finished(racer)) continue;
        Memory::Write8(hud + 104, 1);
        const uint32_t driverMgr = Memory::Read32(0x809C2F38);
        if (NetplayGuestRam(driverMgr)) Memory::Write8(driverMgr + 0x1EC, uint8_t(racer));
        Memory::Write32(hud + 100, racer);
        break;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80856B74, Netplay_HudChangeFocus_80856b74, "Netplay_HudChangeFocus_80856b74");

void NetplayWatchPace(CpuContext* ctx, uint32_t frame) {
    const uint32_t known = g_netplayComplete == UINT32_MAX ? frame : g_netplayComplete;
    const uint32_t ahead = known > frame ? known - frame : 0;
    if (!g_watchFast && ahead <= 60 && !g_watchLive) {
        g_watchLive = true;  // came in close enough to the racers: no catching up
        RT_LOGF("netplay", "watch: live at race frame %u\n", frame);
        NetplayLogLiveCamera("live");
    }
    if (!g_watchFast && ahead > 60) NetplayWatchFast(true, frame, ctx);
    else if (g_watchFast && ahead <= 8) {
        NetplayWatchFast(false, frame, ctx);
        NetplayLogLiveCamera("caught up");
    }
}
}  // namespace

// Input::Manager::Update (0x805238F0): once per frame, after it read the controllers into the real
// controller holders. (RealControllerHolder::Update itself is reached only through a vtable the
// translated game does not route through the native table.)
extern "C" void Netplay_InputManagerUpdate_805238f0(CpuContext* ctx) {
    MKW_GUEST_NEXT(805238F0)(ctx);
    GeckoCodes::Frame(ctx);  // the player's own codes, as a console's code handler runs them
    NetplayMenuFrame(ctx);  // the in-game room (netplay_panel.cpp): its actions, datagrams and race start
    Netplay::WfcFrame(ctx);  // the game's own online pages (netplay_wfc.cpp)
    NetplayPatchOwnViewVtables();
    if (!g_netplayRequested) return;
    const uint32_t manager = Memory::Read32(kNetplayInputManager);
    if (!NetplayGuestRam(manager)) return;
    const uint32_t holder = manager + kNetplayRealHolders;  // holder 0, racer 0's
    if (!g_netplayStarted) NetplayStart();
    const uint32_t raceinfo = NetplayRaceinfo();
    if (g_menuRace && raceinfo && Memory::Read32(raceinfo + kNetplayRaceinfoStage) >= 1) g_menuRaceSeen = true;
    if (raceinfo) NetplayPatchRaceEnd(raceinfo);
    if (g_netplayRelay && !g_netplayBarrierPassed) NetplayPing();
    if (!g_netplayBarrierPassed && raceinfo && Memory::Read32(raceinfo + kNetplayRaceinfoStage) >= 1) {
        NetplayStartBarrier();
    }
    if (g_watching && !g_watchLive && raceinfo) {
        // Diagnostic: a play-test watcher's race never left its start (stage 0) in a window.
        static uint32_t calls = 0;
        if (++calls % 120 == 0 && calls <= 3600 && !NetplayRacing(raceinfo)) {
            const uint32_t sectionMgr = Memory::Read32(kNetplaySectionMgr);
            const uint32_t section = NetplayGuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
            const uint32_t pages = NetplayGuestRam(section) ? Memory::Read32(section) : 0;
            RT_LOGF("netplay", "watch: %u updates in the race scene: stage %u, race frames %u, section 0x%02X, known to %u\n", calls,
                    Memory::Read32(raceinfo + kNetplayRaceinfoStage), Memory::Read32(raceinfo + kNetplayRaceinfoFrames), pages,
                    g_netplayComplete);
        }
        if (calls > 3600 || NetplayRacing(raceinfo)) calls = calls > 3600 ? calls : 0;
    }
    if (!NetplayRacing(raceinfo)) {
        // Keep answering peers that are still finishing their race frames.
        if (g_netplayLastFrame != UINT32_MAX) {
            NetplayReceiveAll();
            NetplaySend(g_netplayLastFrame + g_netplayDelay);
        }
        return;
    }
    const uint32_t frame = Memory::Read32(raceinfo + kNetplayRaceinfoFrames);
    const bool newFrame = frame != g_netplayLastFrame;
    if (newFrame) {
        if (g_netplayLastFrame != UINT32_MAX && frame != g_netplayLastFrame + 1) {
            RT_LOGF("netplay", "race frame jumped from %u to %u\n", g_netplayLastFrame, frame);
        }
        // This client's controller, just read into holder 0: its input for frame + delay.
        if (!g_watching && !NetplayHas(g_netplaySlot, frame + g_netplayDelay)) {
            NetplayStore(g_netplaySlot, frame + g_netplayDelay, NetplayReadState(holder));
        }
        NetplayTestHang(frame);
        NetplayTestSlow(frame);
        NetplayResolve(frame);
        if (g_watching) NetplayWatchPace(ctx, frame);
        if (g_watching) NetplayWatchSwitch(ctx, holder);
        if (g_netplayRelay && frame % kNetplayCheckFrames == 0) NetplaySendCheck(frame);
    }
    // Holder 0 is the one real local racer's (Netplay::LocalRacer: this client's own, or racer 0).
    const uint32_t real = Netplay::LocalRacer();
    const NetplayState state = NetplayStateFor(real);
    NetplayWriteState(holder, state);
    NetplayTrace(frame, "real", real, state);
    // Every other human drives a CPU-type racer that the game treats as not CPU-controlled (no AI;
    // boot_race.cpp's IsCPU hooks), so nothing else updates its holder: one frame of input each.
    if (newFrame) {
        for (uint32_t slot = 0; slot < g_netplayHumans; ++slot) {
            if (!g_netplayHuman[slot] || slot == real) continue;
            if (const uint32_t remote = NetplayHolderOf(raceinfo, slot)) {
                const NetplayState remoteState = NetplayStateFor(slot);
                NetplayPushState(remote, remoteState);
                NetplayTrace(frame, "remote", slot, remoteState);
            }
        }
        NetplayProbe(ctx, frame);
        NetplayCameraLog(frame);
        NetplayObjectDump();
        NetplayKartDump(raceinfo, frame);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805238F0, Netplay_InputManagerUpdate_805238f0, "Netplay_InputManagerUpdate_805238f0");

// ControllerHolder::Update(this, bool writeGhostFrame): every holder's update. A CPU-type racer's
// holder gets here from AIControllerHolder::CopyCPUInputs (0x805219AC, the AI's input; only reached
// through a vtable, so this direct callee is the hook). A remote human's holder is fed by netplay
// instead, so in the race the AI's update of it is skipped.
extern "C" void Netplay_HolderUpdate_80521198(CpuContext* ctx) {
    const uint32_t holder = ctx->gpr[3];
    if (g_netplayRequested && g_netplayStarted) {
        const uint32_t raceinfo = NetplayRaceinfo();
        if (NetplayRacing(raceinfo) && g_netplayLastFrame != UINT32_MAX) {
            const uint32_t slot = NetplayHumanForHolder(raceinfo, holder);
            if (slot != UINT32_MAX && slot != Netplay::LocalRacer()) return;  // a remote human's: netplay feeds it
        }
    }
    MKW_GUEST_NEXT(80521198)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80521198, Netplay_HolderUpdate_80521198, "Netplay_HolderUpdate_80521198");

// The camera of a client whose own racer is not its real local racer (a joiner: racer 0 is the real
// local racer on every client, its own racer a CPU-type racer, Kart settings flags 0x1 instead of
// 0x2). The race camera treated it as a watched racer: RaceCamera::Init links a camera to its kart
// only when the racer's screen matches (a CPU racer has none), and the screen counted as a
// spectator's (below). Both are presentation only; the race code never reads them.
constexpr uint32_t kNetplayKartManager = 0x809C18F8;  // Kart::Manager*: karts at +0x20
constexpr uint32_t kNetplayCameraPlayer = 0x9C;       // RaceCamera: s8 racer
constexpr uint32_t kNetplayKartCamera = 0x24;         // Kart pointers: RaceCamera*
constexpr uint32_t kNetplayKartSettings = 0x4;        // Kart pointers: settings*, flags at +0x14

// The kart pointers of `camera`'s racer when it is this client's own racer and not its real local one.
uint32_t NetplayOwnKartPointers(uint32_t camera) {
    if (!g_netplayRequested || g_netplaySlot == Netplay::LocalRacer() || !NetplayGuestRam(camera)) return 0;
    const int32_t racer = int8_t(Memory::Read8(camera + kNetplayCameraPlayer));
    if (racer != int32_t(g_netplaySlot)) return 0;
    const uint32_t manager = Memory::Read32(kNetplayKartManager);
    if (!NetplayGuestRam(manager)) return 0;
    const uint32_t karts = Memory::Read32(manager + 0x20);
    const uint32_t kart = NetplayGuestRam(karts) ? Memory::Read32(karts + uint32_t(racer) * 4) : 0;
    const uint32_t pointers = NetplayGuestRam(kart) ? Memory::Read32(kart) : 0;
    return NetplayGuestRam(pointers) && NetplayGuestRam(Memory::Read32(pointers + kNetplayKartSettings)) ? pointers : 0;
}

// RaceCamera::Init
extern "C" void Netplay_RaceCameraInit_805a2034(CpuContext* ctx) {
    const uint32_t camera = ctx->gpr[3];
    MKW_GUEST_NEXT(805A2034)(ctx);
    const uint32_t pointers = NetplayOwnKartPointers(camera);
    if (!pointers) return;
    if (Memory::Read32(pointers + kNetplayKartCamera) != 0) return;
    Memory::Write32(pointers + kNetplayKartCamera, camera);
    RT_LOGF("netplay", "camera: follows own racer %u as a player's camera\n", g_netplaySlot);
}
REGISTER_NATIVE_WRAPPER_AS(0x805A2034, Netplay_RaceCameraInit_805a2034, "Netplay_RaceCameraInit_805a2034");

// The live view's cameras (play-test 17.12: switching racer moved the minimap's head but not the view,
// which was the usual one behind the kart; the stock live view films the race with its own cameras).
// RaceCameraMgr's constructor (0x805A8468) makes one camera a racer, and sets its live view mode
// (+0x25), only when Racedata's game type (+0xB74) is 6, the stock live view's: else it makes the
// local players' only, and RaceHUD's switch (RaceCameraMgr::ChangeFocusedPlayer, 0x805A9B04) picked
// a camera that is not there. RaceCamera::Init (0x805A2034) and 0x805A4C08 check the game type too,
// and RouteHolder::Init (0x806F0AD8) keeps the
// course's camera routes once a racer only then (else once a screen: live-k's camera director read
// past them for racer 1 and jumped to address 0). (RaceCamera::Init's wrapper of this never ran:
// Netplay_RaceCameraInit above has the address, and the runtime ignores a second native there. The
// live view passed its play-tests without it, so it is gone, 18.12.2026.) A watcher's race keeps its own game type (6 sets Raceinfo's
// spectating flag: no simulation, the karts moved by peers' RACEDATA packets instead), so around
// those calls only the camera code sees 6. Not the kart movement's checks (0x8058998C, 0x8058BE20:
// a spectator's karts follow the packets): live-m, with them, desynced 10 s into the live race.
// MKW100_NETPLAY_WATCH_CAMERA=0: not (the usual camera, which cannot switch racer).
bool NetplayWatchCameras() {
    static const bool off = [] {
        const char* text = std::getenv("MKW100_NETPLAY_WATCH_CAMERA");
        return text && std::strcmp(text, "0") == 0;
    }();
    // The watcher's race section (boot_race.cpp RaceSection: the live view's unless
    // MKW100_NETPLAY_WATCH_SECTION says otherwise). Not the current section's id: the cameras are made
    // while the race scene loads, with the section manager still on the globe's (live-i: 1 camera).
    static const bool liveView = [] {
        const char* value = std::getenv("MKW100_NETPLAY_WATCH_SECTION");
        if (!value) return true;
        const unsigned long section = std::strtoul(value, nullptr, 0);
        return section >= 0x6A && section <= 0x6F;
    }();
    // DIAG MKW100_TEST_LIVE_CAMERAS=1: an offline test race (--race-cpu) makes the live view's cameras
    // too, the same race filmed as a watcher films it (watcher desync hunting, deterministic).
    static const bool test = std::getenv("MKW100_TEST_LIVE_CAMERAS") != nullptr;
    if (test && !g_netplayRequested && BootRace::Scripted()) return true;
    return g_watching && g_menuRace && liveView && !off;
}

class NetplayLiveViewGameType {
public:
    NetplayLiveViewGameType() {
        if (!NetplayWatchCameras()) return;
        racedata_ = Memory::Read32(0x809BD728);
        if (!NetplayGuestRam(racedata_)) {
            racedata_ = 0;
            return;
        }
        saved_ = Memory::Read32(racedata_ + 0xB74);
        Memory::Write32(racedata_ + 0xB74, 6);
    }
    ~NetplayLiveViewGameType() {
        if (racedata_) Memory::Write32(racedata_ + 0xB74, saved_);
    }
    bool On() const { return racedata_ != 0; }
private:
    uint32_t racedata_ = 0, saved_ = 0;
};

extern "C" void Netplay_RaceCameraMgrCtor_805a8468(CpuContext* ctx) {
    const NetplayLiveViewGameType liveView;
    const uint32_t manager = ctx->gpr[3];
    MKW_GUEST_NEXT(805A8468)(ctx);
    if (liveView.On()) {
        RT_LOGF("netplay", "watch: the live view's cameras: %u (one a racer), live view mode %u\n", Memory::Read32(manager + 28),
                unsigned(Memory::Read8(manager + 37)));
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x805A8468, Netplay_RaceCameraMgrCtor_805a8468, "Netplay_RaceCameraMgrCtor_805a8468");

extern "C" void Netplay_RouteHolderInit_806f0ad8(CpuContext* ctx) {
    const NetplayLiveViewGameType liveView;
    MKW_GUEST_NEXT(806F0AD8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806F0AD8, Netplay_RouteHolderInit_806f0ad8, "Netplay_RouteHolderInit_806f0ad8");

extern "C" void Netplay_LiveCamera_805a4c08(CpuContext* ctx) {
    const NetplayLiveViewGameType liveView;
    MKW_GUEST_NEXT(805A4C08)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x805A4C08, Netplay_LiveCamera_805a4c08, "Netplay_LiveCamera_805a4c08");

// Pages::LiveViewWaiting::AfterControlUpdate (0x8064A298): the live view's waiting page (0x93) leaves
// for its race HUD (0x49) a second in, unless Raceinfo's spectating flag (+0x2D) is set. A watcher
// keeps it until its replay reached the racers: the race shows only once it is live.
extern "C" void Netplay_LiveViewWaitingUpdate_8064a298(CpuContext* ctx) {
    if (g_watching && !g_watchLive) return;
    MKW_GUEST_NEXT(8064A298)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8064A298, Netplay_LiveViewWaitingUpdate_8064a298, "Netplay_LiveViewWaitingUpdate_8064a298");

// Item::ObjKumo's camera effect (0x807B09F0, called by ObjKumo::Update when the Thunder Cloud strikes):
// it calls the race camera manager's (0x809C19B8) per-screen object at +0x18 through its vtable +0x8.
// In the live view section (a watcher's race, BootRace::RaceSection) that entry is empty and the call
// went to address 0 (live-b: crashed at race frame ~6000). The effect is the camera's only (the race
// agrees without it), so a watcher skips it when there is nothing to call.
extern "C" void Netplay_KumoCameraEffect_807b09f0(CpuContext* ctx) {
    if (g_watching) {
        const uint32_t mgr = Memory::Read32(0x809C19B8);
        const uint32_t list = NetplayGuestRam(mgr) ? Memory::Read32(mgr + 0x18) : 0;
        const uint32_t object = NetplayGuestRam(list) ? Memory::Read32(list) : 0;
        const uint32_t vtable = NetplayGuestRam(object) ? Memory::Read32(object) : 0;
        if (!NetplayGuestRam(vtable) || Memory::Read32(vtable + 0x8) == 0) {
            static bool logged = false;
            if (!logged) RT_LOGF("netplay", "watch: the live view's camera has no Thunder Cloud effect; skipped\n");
            logged = true;
            return;
        }
    }
    MKW_GUEST_NEXT(807B09F0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807B09F0, Netplay_KumoCameraEffect_807b09f0, "Netplay_KumoCameraEffect_807b09f0");

// Diagnostic (MKW100_NETPLAY_CAMERA_LOG=1): every 300 race frames, the race camera manager's state.
void NetplayCameraLog(uint32_t frame) {
    static const bool log = std::getenv("MKW100_NETPLAY_CAMERA_LOG") != nullptr;
    if (!log || frame % 300 != 0) return;
    const uint32_t racedata = Memory::Read32(0x809BD728);
    const uint32_t mgr = Memory::Read32(0x809C19B8);
    const uint32_t mover = Memory::Read32(0x809C1998);
    std::string line = "camera-log f" + std::to_string(frame);
    char text[160];
    std::snprintf(text, sizeof(text), " cameraMode %u gameMode %u hud0 %u mover 0x%08X(vt 0x%08X) mgr 0x%08X",
                  NetplayGuestRam(racedata) ? Memory::Read32(racedata + 0xB74) : 0xFFFFFFFFu,
                  NetplayGuestRam(racedata) ? Memory::Read32(racedata + 0xB70) : 0xFFFFFFFFu,
                  NetplayGuestRam(racedata) ? unsigned(Memory::Read8(racedata + 0x20 + 0xB48 + 0x1C)) : 0xFFu, mover,
                  NetplayGuestRam(mover) ? Memory::Read32(mover) : 0, mgr);
    line += text;
    if (NetplayGuestRam(mgr)) {
        std::snprintf(text, sizeof(text), " n %u/%u b36 %02X%02X%02X%02X", Memory::Read32(mgr + 28), Memory::Read32(mgr + 32),
                      Memory::Read8(mgr + 36), Memory::Read8(mgr + 37), Memory::Read8(mgr + 38), Memory::Read8(mgr + 39));
        line += text;
        const uint32_t cameras = Memory::Read32(mgr + 20);
        for (uint32_t i = 0; i < std::min<uint32_t>(Memory::Read32(mgr + 28), 4) && NetplayGuestRam(cameras); ++i) {
            const uint32_t camera = Memory::Read32(cameras + i * 4);
            if (!NetplayGuestRam(camera)) continue;
            std::snprintf(text, sizeof(text), " [cam%u vt 0x%08X racer %d f820 0x%04X b828 %u b830 %u]", i, Memory::Read32(camera),
                          int(int8_t(Memory::Read8(camera + 156))), Memory::Read16(camera + 820), Memory::Read16(camera + 828),
                          Memory::Read8(camera + 830));
            line += text;
        }
    }
    RT_LOGF("netplay", "%s\n", line.c_str());
}

// Racedata 0x80531FC8 (named LoadNextGPTrack in the symbol map; it is "this screen only watches"):
// true for camera modes 2+ and when the racer shown on screen r4 (hudPlayerIds) is neither a real local
// nor an online racer. RaceCamera::Update, its only caller, then sets camera flag 0x4 (+0x334): the
// broadcast camera that cuts between trackside shots. A joiner's own racer is a CPU-type racer, so it
// got that camera (joiner-c, 02.12.2026). Its own racer's screen is a player's, not a spectator's.
extern "C" void Netplay_ScreenWatches_80531fc8(CpuContext* ctx) {
    const uint32_t racedata = ctx->gpr[3];
    const uint32_t screen = ctx->gpr[4];
    if (g_netplayRequested && g_netplaySlot != Netplay::LocalRacer() && screen < 4 &&
        Memory::Read32(racedata + 0xB74) < 2 &&  // camera mode: normal race
        int8_t(Memory::Read8(racedata + 0xB84 + screen)) == int32_t(g_netplaySlot)) {
        ctx->gpr[3] = 0;
        return;
    }
    MKW_GUEST_FUNC(80531FC8)(ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x80531FC8, Netplay_ScreenWatches_80531fc8, "Netplay_ScreenWatches_80531fc8");

// The race's pages find "you" by the player type (0: the real local racer): the minimap's own marker
// (CtrlRace2DMapCharacter InitSelf, OnUpdate and CalculatePosition), the name balloons (none over your own kart,
// CtrlRaceNameBalloon::UpdateInfo) and the results' "this is you" row (CtrlRaceResult::Fill). For a
// joiner those showed racer 0, the host's (joiner-c), and the orange results row went to the bot
// host (joiner-d). During those calls only, the joiner's own racer
// has the real local type and racer 0 the CPU type, and both are put back before the call returns:
// the race code, which runs between page updates, never sees it. The local player number (+0x5: 0 for
// player 1, -1 for a CPU) goes with the type: the results row colours "you" by it, and a CPU's -1 as
// an animation index crashed both joiners (fix-room3-a). The hooks nest (the marker's OnUpdate calls
// its CalculatePosition): only the outermost swaps, or the inner one swapped them back (view-a: the
// joiner's own marker read type 1, local -1 in CalculatePosition, so the minimap still showed the host).
struct NetplayOwnTypeSwap {
    static constexpr uint32_t kType = 0x10, kLocalPlayer = 0x5;
    static inline bool active = false;  // game thread only
    uint32_t real = 0, own = 0, realType = 0, ownType = 0;
    uint8_t realLocal = 0, ownLocal = 0;
    bool swapType = true;
    // swapType false: only the local player numbers (+0x5), for code that also caches the type.
    explicit NetplayOwnTypeSwap(bool type = true) : swapType(type) {
        if (active || !g_netplayRequested || g_netplaySlot == Netplay::LocalRacer()) return;
        const uint32_t racedata = Memory::Read32(PlayerSlots::kRacedataGlobal);
        if (!NetplayGuestRam(racedata)) return;
        const uint32_t scenario = racedata + PlayerSlots::kScenarioOffsets[0];
        real = PlayerSlots::PlayerAddress(racedata, scenario, Netplay::LocalRacer());
        own = PlayerSlots::PlayerAddress(racedata, scenario, g_netplaySlot);
        realType = Memory::Read32(real + kType);
        ownType = Memory::Read32(own + kType);
        realLocal = Memory::Read8(real + kLocalPlayer);
        ownLocal = Memory::Read8(own + kLocalPlayer);
        if (swapType) {
            Memory::Write32(real + kType, ownType);
            Memory::Write32(own + kType, realType);
        }
        Memory::Write8(real + kLocalPlayer, ownLocal);
        Memory::Write8(own + kLocalPlayer, realLocal);
        active = true;
    }
    ~NetplayOwnTypeSwap() {
        if (!real) return;
        active = false;
        if (swapType) {
            Memory::Write32(real + kType, realType);
            Memory::Write32(own + kType, ownType);
        }
        Memory::Write8(real + kLocalPlayer, realLocal);
        Memory::Write8(own + kLocalPlayer, ownLocal);
    }
    NetplayOwnTypeSwap(const NetplayOwnTypeSwap&) = delete;
    NetplayOwnTypeSwap& operator=(const NetplayOwnTypeSwap&) = delete;
};

// Diagnostic (MKW100_NETPLAY_VIEW_LOG=1): the first calls of each own-view hook, with what the swap did.
void NetplayViewLog(const char* what, uint32_t* count, const NetplayOwnTypeSwap& swap, uint32_t marker) {
    static const bool log = std::getenv("MKW100_NETPLAY_VIEW_LOG") != nullptr;
    if (!log || ++*count > 6) return;
    const uint32_t player = marker && NetplayGuestRam(marker) ? Memory::Read8(marker + 0x1B4) : 0xFF;
    RT_LOGF("netplay", "view-log %s #%u: marker 0x%08X player %u, slot %u, local racer %u, swapped %d, own type %u local %d\n",
            what, *count, marker, player, g_netplaySlot, Netplay::LocalRacer(), swap.real != 0 ? 1 : (NetplayOwnTypeSwap::active ? 2 : 0),
            swap.own ? Memory::Read32(swap.own + NetplayOwnTypeSwap::kType) : 99u,
            swap.own ? int(int8_t(Memory::Read8(swap.own + NetplayOwnTypeSwap::kLocalPlayer))) : 99);
}

// CtrlRaceNameBalloon::UpdateInfo: called directly by its OnUpdate. Team colours (team_ui.cpp) after
// the name: one native an address.
void NetplayRacerNameOnPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t racer, const char* what);
void TeamUiBalloonTint(CpuContext* ctx, uint32_t balloon, uint32_t player);
extern "C" void Netplay_NameBalloonInfo_807f0044(CpuContext* ctx) {
    const uint32_t balloon = ctx->gpr[3], racer = ctx->gpr[4] & 0xFF;
    {
        NetplayOwnTypeSwap swap;
        static uint32_t viewLogCount = 0;
        NetplayViewLog("balloon", &viewLogCount, swap, 0);
        MKW_GUEST_NEXT(807F0044)(ctx);
    }
    constexpr uint32_t kCharaNamePane = 0x808A9F56;  // "chara_name"
    NetplayRacerNameOnPane(ctx, balloon, kCharaNamePane, racer, "name balloon");
    MiiRacers::NameOnPane(ctx, balloon, kCharaNamePane, racer);
    TeamUiBalloonTint(ctx, balloon, racer);
}
REGISTER_NATIVE_WRAPPER_AS(0x807F0044, Netplay_NameBalloonInfo_807f0044, "Netplay_NameBalloonInfo_807f0044");

// The race's sounds find "you" by the kart's local flag (0x2 in its settings' flags, +0x14) and the
// local player number: each sound actor caches them when it is linked to a kart, and only a local
// player's actors play the 2D sounds (joiner-h: a joiner heard the host's item roulette, item use,
// lap, finish; joiner-i: still some, from the voice and object actors). During those calls only, the
// own kart reads as the local one and racer 0's as not, with the local player numbers swapped too.
// The kart flag is put back at once: the race code (items, respawn, collisions) reads it.
uint32_t NetplayKartSettingsOf(uint32_t racer) {
    const uint32_t manager = Memory::Read32(kNetplayKartManager);
    if (!NetplayGuestRam(manager)) return 0;
    const uint32_t karts = Memory::Read32(manager + 0x20);
    const uint32_t kart = NetplayGuestRam(karts) ? Memory::Read32(karts + racer * 4) : 0;
    const uint32_t pointers = NetplayGuestRam(kart) ? Memory::Read32(kart) : 0;
    const uint32_t settings = NetplayGuestRam(pointers) ? Memory::Read32(pointers + kNetplayKartSettings) : 0;
    return NetplayGuestRam(settings) ? settings : 0;
}

struct NetplayOwnKartLocal {
    static constexpr uint32_t kFlags = 0x14, kLocal = 0x2;
    NetplayOwnTypeSwap type;
    uint32_t settings[2] = {}, flags[2] = {};
    uint32_t player = 0xFF;  // a link's racer
    // link: a kart's link (Kart pointers*), whose kart alone may change (an actor's Link, before the
    // kart manager lists every kart); 0: the own kart and racer 0's, from the kart manager.
    explicit NetplayOwnKartLocal(uint32_t link) {
        if (!type.real) return;
        if (link) {
            const uint32_t pointers = NetplayGuestRam(link) ? Memory::Read32(link) : 0;
            const uint32_t object = NetplayGuestRam(pointers) ? Memory::Read32(pointers) : 0;
            const uint32_t kartSettings = NetplayGuestRam(pointers) ? Memory::Read32(pointers + kNetplayKartSettings) : 0;
            player = NetplayGuestRam(object) ? Memory::Read8(object + 0x10) : 0xFF;
            if (!NetplayGuestRam(kartSettings)) return;
            if (player == g_netplaySlot) Set(0, kartSettings, true);
            else if (player == Netplay::LocalRacer()) Set(1, kartSettings, false);
            return;
        }
        Set(0, NetplayKartSettingsOf(g_netplaySlot), true);
        Set(1, NetplayKartSettingsOf(Netplay::LocalRacer()), false);
    }
    ~NetplayOwnKartLocal() {
        for (int i = 1; i >= 0; --i) {
            if (settings[i]) Memory::Write32(settings[i] + kFlags, flags[i]);
        }
    }
    bool Changed() const { return settings[0] || settings[1]; }
    NetplayOwnKartLocal(const NetplayOwnKartLocal&) = delete;
    NetplayOwnKartLocal& operator=(const NetplayOwnKartLocal&) = delete;

private:
    void Set(int i, uint32_t kartSettings, bool local) {
        if (!kartSettings) return;
        settings[i] = kartSettings;
        flags[i] = Memory::Read32(kartSettings + kFlags);
        Memory::Write32(kartSettings + kFlags, local ? (flags[i] | kLocal) : (flags[i] & ~kLocal));
    }
};

void NetplayAudioLog(const char* what, uint32_t actor, const NetplayOwnKartLocal& swap, uint32_t localAt,
                     uint32_t playerAt) {
    static const bool log = std::getenv("MKW100_NETPLAY_VIEW_LOG") != nullptr;
    static uint32_t logged = 0;
    if (!log || logged++ >= 48) return;
    RT_LOGF("netplay", "view-log %s: actor 0x%08X racer %u (slot %u), swapped %d, flag changed %d, actor local %d, local player %d\n",
            what, actor, swap.player, g_netplaySlot, swap.type.real != 0 ? 1 : 0, swap.Changed() ? 1 : 0,
            localAt ? int(Memory::Read8(actor + localAt)) : -9,
            playerAt ? int(int8_t(Memory::Read8(actor + playerAt))) : -9);
}

// Audio::KartActor::Link(actor, link): the kart's sound actor caches the local flag (+0xE0) and the
// local player number (+0xB3) and, if local, registers with Audio::RaceMgr::SetKartSound. Link stores
// the link at +0x98 itself, first thing, so it comes from the argument.
extern "C" void Netplay_KartActorLink_80707534(CpuContext* ctx) {
    const uint32_t actor = ctx->gpr[3];
    NetplayOwnKartLocal swap(ctx->gpr[4]);
    MKW_GUEST_NEXT(80707534)(ctx);
    NetplayAudioLog("audio-kart", actor, swap, 0xE0, 0xB3);
}
REGISTER_NATIVE_WRAPPER_AS(0x80707534, Netplay_KartActorLink_80707534, "Netplay_KartActorLink_80707534");

// Audio::CharacterActor::Link(actor, link): the driver's voice (item use, hits, finish).
extern "C" void Netplay_CharacterActorLink_80863a9c(CpuContext* ctx) {
    const uint32_t actor = ctx->gpr[3];
    NetplayOwnKartLocal swap(ctx->gpr[4]);
    MKW_GUEST_NEXT(80863A9C)(ctx);
    NetplayAudioLog("audio-voice", actor, swap, 0x6FA, 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x80863A9C, Netplay_CharacterActorLink_80863a9c, "Netplay_CharacterActorLink_80863a9c");

// Audio::ObjectActor::Link(actor, link): an object's sound tied to a kart when the kart is local (item
// box hit, the goal, Lakitu). Called in the race (Itembox::OnCollision); only the flag read changes.
extern "C" void Netplay_ObjectActorLink_8070cda8(CpuContext* ctx) {
    const uint32_t actor = ctx->gpr[3];
    NetplayOwnKartLocal swap(ctx->gpr[4]);
    MKW_GUEST_NEXT(8070CDA8)(ctx);
    NetplayAudioLog("audio-object", actor, swap, 0, 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x8070CDA8, Netplay_ObjectActorLink_8070cda8, "Netplay_ObjectActorLink_8070cda8");

// Audio::RaceMgr::Init and Audio::RaceRSARPlayer::LoadCharacterGroups (the local drivers' voice sets):
// both go over the karts by their local flag.
extern "C" void Netplay_AudioRaceMgrInit_80710a00(CpuContext* ctx) {
    NetplayOwnKartLocal swap(0);
    MKW_GUEST_NEXT(80710A00)(ctx);
    NetplayAudioLog("audio-init", 0, swap, 0, 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x80710A00, Netplay_AudioRaceMgrInit_80710a00, "Netplay_AudioRaceMgrInit_80710a00");
extern "C" void Netplay_LoadCharacterGroups_80716170(CpuContext* ctx) {
    NetplayOwnKartLocal swap(0);
    MKW_GUEST_NEXT(80716170)(ctx);
    NetplayAudioLog("audio-voices", 0, swap, 0, 0);
}
REGISTER_NATIVE_WRAPPER_AS(0x80716170, Netplay_LoadCharacterGroups_80716170, "Netplay_LoadCharacterGroups_80716170");

// Item::Player::Init(itemPlayer, player): the item player caches its racer's local player number at
// +0x234, and only a local one (< 4) plays the item sounds (the roulette spin and stop, item use;
// joiner-j: a joiner heard the host's roulette). Only the local numbers swap: Init also caches whether
// the racer is a CPU, which the item code uses.
extern "C" void Netplay_ItemPlayerInit_807976e0(CpuContext* ctx) {
    const uint32_t itemPlayer = ctx->gpr[3];
    const uint32_t player = ctx->gpr[4] & 0xFF;
    NetplayOwnTypeSwap swap(false);
    MKW_GUEST_NEXT(807976E0)(ctx);
    static const bool log = std::getenv("MKW100_NETPLAY_VIEW_LOG") != nullptr;
    if (log && (player == g_netplaySlot || player == Netplay::LocalRacer())) {
        RT_LOGF("netplay", "view-log item-player: racer %u (slot %u), swapped %d, local player %d\n", player,
                g_netplaySlot, swap.real != 0 ? 1 : (NetplayOwnTypeSwap::active ? 2 : 0),
                int(int32_t(Memory::Read32(itemPlayer + 0x234))));
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x807976E0, Netplay_ItemPlayerInit_807976e0, "Netplay_ItemPlayerInit_807976e0");

// Blooper ink on a racer whose effects were made for a CPU (06.12.2026, menu-1206-045858: the bot, a
// joiner as slot 12 of 13 humans, crashed at race frame 4493 with its own racer inked; the other
// games then waited for it). Effects::Player keeps eight ink effects at +0x2A0..+0x2BC, which its
// constructor creates by the racer's raw type: a CPU-type racer has some of them null (the dump: +0x2AC
// to +0x2BC). In netplay every human but slot 0 is CPU-type, yet the ink flag (+0x69) was set on the
// joiner's own racer, most likely through what counts it as the local player (Item::Player::Init's
// local number, above). Then UpdateItemEffect's ink branch (0x8069557C, while +0x724 != -1 and +0x69)
// and UpdateGessoEffectsVisibility (0x806B37CC) called through the null objects. A racer without its
// ink effects now shows none: the flag is cleared before UpdateItemEffect (which clears it at its end
// anyway), and the visibility update is skipped. The stock game never inks such a racer, and effects
// do not feed the race, so nothing else changes.
constexpr uint32_t kNetplayEffectsInk = 0x2A0, kNetplayEffectsInkCount = 8, kNetplayEffectsInked = 0x69;

bool NetplayEffectsHaveInk(uint32_t player) {
    if (!NetplayGuestRam(player)) return false;
    for (uint32_t i = 0; i < kNetplayEffectsInkCount; ++i) {
        if (!NetplayGuestRam(Memory::Read32(player + kNetplayEffectsInk + i * 4))) return false;
    }
    return true;
}

void NetplayEffectsInkLog(uint32_t player, const char* what) {
    static uint32_t logged = 0;
    if (logged++ < 8) {
        RT_LOGF("netplay", "effects: racer effects 0x%08X have no ink effects; %s\n", player, what);
    }
}

// Effects::Player::UpdateItemEffect(player)
extern "C" void Netplay_EffectsUpdateItem_80694d0c(CpuContext* ctx) {
    const uint32_t player = ctx->gpr[3];
    if (NetplayGuestRam(player) && Memory::Read8(player + kNetplayEffectsInked) != 0 && !NetplayEffectsHaveInk(player)) {
        Memory::Write8(player + kNetplayEffectsInked, 0);
        NetplayEffectsInkLog(player, "its ink flag is cleared (no ink shown)");
    }
    MKW_GUEST_NEXT(80694D0C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80694D0C, Netplay_EffectsUpdateItem_80694d0c, "Netplay_EffectsUpdateItem_80694d0c");

// Effects::Player::UpdateGessoEffectsVisibility(player): called every frame for every racer, from
// UpdateItemEffect. For a racer without the ink effects it would only reach them through null.
extern "C" void Netplay_EffectsGessoVisibility_806b37cc(CpuContext* ctx) {
    if (!NetplayEffectsHaveInk(ctx->gpr[3])) return;
    MKW_GUEST_NEXT(806B37CC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806B37CC, Netplay_EffectsGessoVisibility_806b37cc, "Netplay_EffectsGessoVisibility_806b37cc");

// The room race's results: the other humans' names. Every racer but this game's own is a CPU-type
// racer in Racedata (racer 0 is the real local one, see LocalRacer), so CtrlRaceResult::FillName
// showed their characters' names (play-test 09.12.2026: "cpu names, not Mii names"). A human's row
// (racers 0..humans-1 are the room's slots, as the host's Start numbered them) gets the name the
// room's roster has for that slot (its game's licence Mii name, netplay_wfc.cpp), on the row's
// "player_name" pane. This game's own row keeps the game's (its licence Mii).
// The same for the race's name balloons over the karts (CtrlRaceNameBalloon::UpdateInfo, its
// "chara_name" pane; play-test 15.12.2026: "the name tags read as a regular CPU's name").
void NetplayRacerNameOnPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t racer, const char* what);
void NetplayResultName(CpuContext* ctx, uint32_t control, uint32_t racer) {
    constexpr uint32_t kNamePane = 0x808AA39F;  // "player_name" (local_vs.cpp's results rows)
    NetplayRacerNameOnPane(ctx, control, kNamePane, racer, "results");
}
void NetplayRacerNameOnPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t racer, const char* what) {
    if (!g_menuRace || racer == g_netplaySlot || racer >= g_netplayHumans || !g_netplayHuman[racer]) return;
    const NetplayRoomEntry* entry = nullptr;
    for (const NetplayRoomEntry& e : g_room.list) if (e.slot == racer) entry = &e;
    if (!entry || entry->name.empty()) return;
    const uint32_t bmg = CustomMessages::RacerNameBmg(racer, entry->name);
    if (!bmg || !NetplayGuestRam(control)) return;
    const CpuContext saved = *ctx;
    const uint32_t info = (saved.gpr[1] - 0x200) & ~0xFu;
    for (uint32_t i = 0; i < 0xC4; i += 4) Memory::Write32(info + i, 0);
    ctx->gpr[1] = info - 0x80;
    ctx->gpr[3] = control; ctx->gpr[4] = pane; ctx->gpr[5] = bmg; ctx->gpr[6] = info;
    InvokeIndirectCpu(0x8063DCBCu, ctx);  // LayoutUIControl::SetTextBoxMessage
    *ctx = saved;
    static uint32_t logged = 0;
    if (logged < 48) {
        ++logged;
        RT_LOGF("netplay", "%s: racer %u shows the name \"%s\"\n", what, racer, entry->name.c_str());
    }
}

// The results name a player by the Mii of the licence. A race started from the command line (Start-Race.cmd) has no licence, and the
// row stayed without a name (the Luigi race, 29.12.2026): the character's name then, as for a computer racer. FillName(row, player)
// takes that one for a racer of type 1.
void NetplayResultCharacterName(CpuContext* ctx, uint32_t control, uint32_t racer) {
    constexpr uint32_t kResultPlayers = 0x28, kResultPlayerSize = 0xF0, kResultPlayerType = 0x10;
    if (racer >= 4 || !BootRace::StartedInRace() || Netplay::Active()) return;
    const uint32_t type = Memory::Read32(0x809BD728) + kResultPlayers + racer * kResultPlayerSize + kResultPlayerType;
    if (Memory::Read32(type) != 0) return;
    const CpuContext saved = *ctx;
    Memory::Write32(type, 1);
    ctx->gpr[3] = control;
    ctx->gpr[4] = racer;
    MKW_GUEST_NEXT(807F52F4)(ctx);
    Memory::Write32(type, 0);
    *ctx = saved;
}

// CtrlRaceResult::Fill(row, place, player): called directly by the leaderboard pages (GP/VS update and
// total, WW update). It plays the orange "this is you" animation when that player's type is 0.
extern "C" void Netplay_ResultFill_807f5fec(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3], racer = ctx->gpr[5];
    BaseSkins::g_resultRacer = racer;
    {
        NetplayOwnTypeSwap swap;
        static uint32_t viewLogCount = 0;
        NetplayViewLog("result-fill", &viewLogCount, swap, 0);
        MKW_GUEST_NEXT(807F5FEC)(ctx);
    }
    NetplayResultCharacterName(ctx, control, racer);
    NetplayResultName(ctx, control, racer);
}

// CtrlRaceResult::FillName(row, player): local_vs.cpp fills the rows of results past 12 with it
// (Fill calls it statically, which never reaches a wrapper; Fill's own wrapper covers that).
extern "C" void Netplay_ResultFillName_807f52f4(CpuContext* ctx) {
    const uint32_t control = ctx->gpr[3], racer = ctx->gpr[4];
    MKW_GUEST_NEXT(807F52F4)(ctx);
    NetplayResultCharacterName(ctx, control, racer);
    NetplayResultName(ctx, control, racer);
}
REGISTER_NATIVE_WRAPPER_AS(0x807F52F4, Netplay_ResultFillName_807f52f4, "Netplay_ResultFillName_807f52f4");
REGISTER_NATIVE_WRAPPER_AS(0x807F5FEC, Netplay_ResultFill_807f5fec, "Netplay_ResultFill_807f5fec");

// The others are reached only through their vtables: NetplayPatchOwnViewVtables points those vtable
// slots at these free native addresses. They go on through the function's own address, so that
// team_ui.cpp's wrappers there (one per address) run: calling the translation directly had skipped
// them, and with them the team colours on the map.
// CtrlRace2DMapCharacter::InitSelf: when the race's pages are built, each minimap marker takes the
// "player" look by its racer's local player number (joiner-e, joiner-f: the joiner's marker was the
// host's; a native wrapper on InitSelf never ran).
constexpr uint32_t kNetplayMapUpdate = 0x807EB250, kNetplayMapPosition = 0x807EB3CC, kNetplayMapInit = 0x807EAECC;
constexpr uint32_t kNetplayMapUpdateNative = 0x819FF210, kNetplayMapPositionNative = 0x819FF214,
                   kNetplayMapInitNative = 0x819FF218;
extern "C" void Netplay_MapUpdate(CpuContext* ctx) {
    NetplayOwnTypeSwap swap;
    static uint32_t viewLogCount = 0;
    NetplayViewLog("map-update", &viewLogCount, swap, ctx->gpr[3]);
    InvokeIndirectCpu(kNetplayMapUpdate, ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x819FF210, Netplay_MapUpdate, "Netplay_MapUpdate");
extern "C" void Netplay_MapPosition(CpuContext* ctx) {
    NetplayOwnTypeSwap swap;
    static uint32_t viewLogCount = 0;
    NetplayViewLog("map-position", &viewLogCount, swap, ctx->gpr[3]);
    InvokeIndirectCpu(kNetplayMapPosition, ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x819FF214, Netplay_MapPosition, "Netplay_MapPosition");
extern "C" void Netplay_MapInit(CpuContext* ctx) {
    NetplayOwnTypeSwap swap;
    static uint32_t viewLogCount = 0;
    NetplayViewLog("map-init", &viewLogCount, swap, ctx->gpr[3]);
    InvokeIndirectCpu(kNetplayMapInit, ctx);
}
REGISTER_NATIVE_FUNCTION_AS(0x819FF218, Netplay_MapInit, "Netplay_MapInit");

// Once per game, at its first frame (the markers are built before a race's first frame, so a patch
// then came too late for InitSelf): the static vtables (StaticR's data) that hold those functions.
// Without netplay the swap does nothing, so the patched slots behave as the originals.
void NetplayPatchOwnViewVtables() {
    static bool done = false;
    if (done) return;
    done = true;
    uint32_t patched = 0;
    for (uint32_t address = 0x80880000; address < 0x80900000; address += 4) {
        const uint32_t entry = Memory::Read32(address);
        const uint32_t native = entry == kNetplayMapUpdate     ? kNetplayMapUpdateNative
                                : entry == kNetplayMapPosition ? kNetplayMapPositionNative
                                : entry == kNetplayMapInit     ? kNetplayMapInitNative
                                                               : 0;
        if (native) {
            Memory::Write32(address, native);
            ++patched;
        }
    }
    RT_LOGF("netplay", "own view: %u page vtable slot(s) find \"you\" by this client's own racer\n", patched);
}

bool Netplay::ParseArgument(std::string_view arg) {
    if (arg.starts_with("--netplay-slot=")) {
        g_netplaySlot = NetplayParseNumber(arg.substr(15), kNetplaySlots - 1, "--netplay-slot");
        g_netplaySlotGiven = true;
        g_netplayRequested = true;
        return true;
    }
    if (arg.starts_with("--netplay-host=")) {
        // [ADDRESS:]PORT; the address defaults to every network (0.0.0.0).
        if (!NetplayWire::ParseHostPort(arg.substr(15), g_netplayHostBind, g_netplayHostPort)) {
            throw std::invalid_argument("--netplay-host expects PORT or ADDRESS:PORT");
        }
        g_netplayHosting = true;
        g_netplayRequested = true;
        return true;
    }
    if (arg.starts_with("--netplay-name=")) {
        g_netplayName = std::string(arg.substr(15, NetplayWire::kNameBytes - 1));
        if (g_netplayName.empty()) g_netplayName = "Player";
        return true;
    }
    if (arg.starts_with("--netplay-racer=")) {
        // CHARACTER:VEHICLE, game ids, decimal or 0x hex (0x16:0x17 is Funky Kong on the Flame Runner).
        const std::string_view text = arg.substr(16);
        const size_t colon = text.find(':');
        const auto number = [](std::string_view field, uint32_t most) {
            int base = 10;
            if (field.starts_with("0x") || field.starts_with("0X")) {
                field.remove_prefix(2);
                base = 16;
            }
            uint32_t value = 0;
            const auto [end, ec] = std::from_chars(field.data(), field.data() + field.size(), value, base);
            if (field.empty() || ec != std::errc{} || end != field.data() + field.size() || value > most) {
                throw std::invalid_argument("--netplay-racer expects CHARACTER:VEHICLE, e.g. 0x16:0x17");
            }
            return value;
        };
        if (colon == std::string_view::npos) throw std::invalid_argument("--netplay-racer expects CHARACTER:VEHICLE, e.g. 0x16:0x17");
        g_netplayRacer = std::make_pair(number(text.substr(0, colon), 0x2F), number(text.substr(colon + 1), 0x23));
        return true;
    }
    if (arg.starts_with("--netplay-humans=")) {
        g_netplayHumansWanted = NetplayParseNumber(arg.substr(17), kNetplaySlots, "--netplay-humans");
        return true;
    }
    if (arg.starts_with("--netplay-join=")) {
        if (!NetplayWire::ParseHostPort(arg.substr(15), g_netplayJoinHost, g_netplayJoinPort) || g_netplayJoinHost.empty()) {
            throw std::invalid_argument("--netplay-join expects HOST:PORT");
        }
        g_netplayRequested = true;
        return true;
    }
    if (arg.starts_with("--netplay-port=")) {
        g_netplayPort = uint16_t(NetplayParseNumber(arg.substr(15), 65535, "--netplay-port"));
        g_netplayRequested = true;
        return true;
    }
    if (arg.starts_with("--netplay-delay=")) {
        g_netplayDelay = NetplayParseNumber(arg.substr(16), kNetplayMaxDelay, "--netplay-delay");
        g_netplayDelayGiven = true;
        return true;
    }
    if (arg.starts_with("--netplay-peer=")) {
        // S@HOST:PORT or A-B@HOST:PORT
        const std::string_view text = arg.substr(15);
        const size_t at = text.find('@');
        const size_t colon = text.rfind(':');
        if (at == std::string_view::npos || colon == std::string_view::npos || colon < at + 2) {
            throw std::invalid_argument("--netplay-peer expects SLOT@HOST:PORT or FIRST-LAST@HOST:PORT");
        }
        const std::string_view slots = text.substr(0, at);
        const size_t dash = slots.find('-');
        NetplayPeer peer;
        peer.first = NetplayParseNumber(slots.substr(0, dash), kNetplaySlots - 1, "--netplay-peer slot");
        peer.last = dash == std::string_view::npos ? peer.first
                                                    : NetplayParseNumber(slots.substr(dash + 1), kNetplaySlots - 1, "--netplay-peer slot");
        if (peer.last < peer.first) throw std::invalid_argument("--netplay-peer: FIRST-LAST with FIRST <= LAST");
        peer.host = std::string(text.substr(at + 1, colon - at - 1));
        peer.port = uint16_t(NetplayParseNumber(text.substr(colon + 1), 65535, "--netplay-peer port"));
        g_netplayPeers.push_back(peer);
        g_netplayRequested = true;
        return true;
    }
    if (arg == "--netplay-view=own") return true;  // the only view since remote humans are CPU-type racers
    // The automated room (NetplayAutoFrame), from the main menu (--boot-menu): no boot race.
    if (arg.starts_with("--netplay-auto-host=")) {
        g_auto.mode = NetplayAuto::Mode::Host;
        g_auto.port = uint16_t(NetplayParseNumber(arg.substr(20), 65535, "--netplay-auto-host"));
        return true;
    }
    if (arg.starts_with("--netplay-auto-join=")) {
        g_auto.mode = NetplayAuto::Mode::Join;
        g_auto.address = std::string(arg.substr(20));
        if (g_auto.address.empty()) throw std::invalid_argument("--netplay-auto-join expects HOST or HOST:PORT");
        return true;
    }
    if (arg.starts_with("--netplay-auto-start=")) {
        g_auto.start = std::max<uint32_t>(1, NetplayParseNumber(arg.substr(21), kNetplaySlots, "--netplay-auto-start"));
        return true;
    }
    if (arg.starts_with("--netplay-auto-races=")) {
        g_auto.races = NetplayParseNumber(arg.substr(21), 1000, "--netplay-auto-races");
        return true;
    }
    if (arg.starts_with("--netplay-auto-race=")) {
        // COURSE:RACERS, e.g. 0x08:12
        const std::string_view text = arg.substr(20);
        const size_t colon = text.find(':');
        if (colon == std::string_view::npos) throw std::invalid_argument("--netplay-auto-race expects COURSE:RACERS, e.g. 0x08:12");
        std::string_view course = text.substr(0, colon);
        int base = 10;
        if (course.starts_with("0x") || course.starts_with("0X")) {
            course.remove_prefix(2);
            base = 16;
        }
        uint32_t id = 0;
        const auto [end, ec] = std::from_chars(course.data(), course.data() + course.size(), id, base);
        if (course.empty() || ec != std::errc{} || end != course.data() + course.size() || id > 0x1F) {
            throw std::invalid_argument("--netplay-auto-race: the course is 0 to 0x1F");
        }
        g_auto.race.course = id;
        g_auto.race.racers = NetplayParseNumber(text.substr(colon + 1), kNetplaySlots, "--netplay-auto-race racers");
        return true;
    }
    return false;
}

void Netplay::Validate(int argc, char** argv) {
    if (g_auto.mode != NetplayAuto::Mode::Off) {
        if (g_netplayRequested) throw std::invalid_argument("--netplay-auto-* plays the in-game room: no other --netplay-host/-join/-port");
        if (!BootRace::BootMenu()) throw std::invalid_argument("--netplay-auto-* needs --boot-menu");
        g_auto.race.delay = g_netplayDelay;
        return;
    }
    if (!g_netplayRequested) return;
    NetplayRefuseGeckoCodes();
    (void)argc;
    (void)argv;
    if (g_netplayHosting || !g_netplayJoinHost.empty()) {
        NetplayJoin();
        return;
    }
    if (g_netplayPort == 0 || g_netplayPeers.empty()) {
        throw std::invalid_argument("netplay needs --netplay-host, --netplay-join, or --netplay-port with at least one --netplay-peer");
    }
    g_netplayHuman[g_netplaySlot] = true;
    for (const NetplayPeer& peer : g_netplayPeers) {
        for (uint32_t slot = peer.first; slot <= peer.last; ++slot) {
            if (g_netplayHuman[slot]) {
                throw std::invalid_argument("--netplay-peer: slot " + std::to_string(slot) + " is given twice (or is this client's own)");
            }
            g_netplayHuman[slot] = true;
        }
    }
    for (uint32_t slot = 0; slot < kNetplaySlots; ++slot) {
        if (g_netplayHuman[slot]) g_netplayHumans = slot + 1;
    }
    if (!g_netplayHuman[0]) {
        throw std::invalid_argument("netplay: slot 0 must be a human (racer 0 is the race's real local racer)");
    }
}

bool Netplay::Active() {
    return g_netplayRequested;
}

uint32_t Netplay::GpRacesSetting() {
    if (g_gpRacesSetting.load() == 0) {
        const auto& config = RuntimeConfigFile::Get();
        g_gpRacesSetting = std::clamp<uint32_t>(config.netplayGpRaces.value_or(kWfcGpRaces), 1, kWfcGpRacesMax);
    }
    return g_gpRacesSetting.load();
}

void Netplay::SetGpRacesSetting(uint32_t races) {
    races = std::clamp<uint32_t>(races, 1, kWfcGpRacesMax);
    g_gpRacesSetting = races;
    RuntimeConfigFile::WriteSetting("netplay", "gp_races", std::to_string(races));
}

uint32_t Netplay::GpRaces() {
    return g_netplayGpRaces;
}

uint32_t Netplay::RaceSeconds() {
    return g_netplayRequested ? g_netplayRaceSeconds : 0;
}

uint32_t Netplay::LocalSlot() {
    return g_netplaySlot;
}

uint32_t Netplay::LocalRacer() {
    // MKW100_NETPLAY_OWN_RACER=1 (experiment): each client's own racer is its real local one. It
    // desyncs (own-cd-a, own-lobby-a, own-room-a, 02.12.2026): the CPUs' driving depends on where the
    // real local racer is (racers 3 and 5 of 8 differed from the first race frame), and the joiner's
    // own racer never moved. So racer 0 stays the real local racer on every client.
    static const bool own = std::getenv("MKW100_NETPLAY_OWN_RACER") != nullptr;
    return own && g_netplaySlot < kNetplayRealRacers ? g_netplaySlot : 0;
}

bool Netplay::IsRemoteHuman(uint32_t racer) {
    return g_netplayRequested && racer != Netplay::LocalRacer() && racer < g_netplayHumans && g_netplayHuman[racer];
}

bool Netplay::RaceSceneRunning() {
    const uint32_t raceinfo = NetplayRaceinfo();
    return raceinfo && Memory::Read32(raceinfo + kNetplayRaceinfoStage) >= 1;
}

bool Netplay::OwnView() {
    // Test (MKW100_NETPLAY_TEST_HOST_VIEW=1): every game's screen shows racer 0, the host's view
    // (desync hunting: race code that reads which racer has a screen).
    static const bool hostView = std::getenv("MKW100_NETPLAY_TEST_HOST_VIEW") != nullptr;
    return g_netplayRequested && !hostView;
}

void Netplay::LetPeersFinish() {
    // The in-game room's host stays (its relay with it), so nothing to wait for.
    if (g_room.menu || !g_netplayHosting || !g_netplayStarted || g_netplayLastFrame == UINT32_MAX) return;
    const auto start = std::chrono::steady_clock::now();
    while (NetplayRelay::ClientsKnowUpTo() < g_netplayLastFrame) {
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(20)) {
            RT_LOGF("netplay", "a client still lacks inputs up to race frame %u after 20 s; closing the host anyway\n",
                    g_netplayLastFrame);
            return;
        }
        NetplayReceiveAll();
        NetplayWaitReadable(20);
    }
    RT_LOGF("netplay", "every client has the race up to frame %u after %lld ms; the host can close\n", g_netplayLastFrame,
            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

void Netplay::FilterPads(PADStatus* statuses) {
    if (!g_netplayRequested) return;
    // A missing controller reads as connected and idle: the game would otherwise stop the race on
    // "connect a controller", which stops every client's race (online the race goes on).
    for (uint32_t port = 0; port < PAD_CHANMAX; ++port) {
        if (statuses[port].err != PAD_ERR_NONE) {
            statuses[port] = PADStatus{};
            statuses[port].err = PAD_ERR_NONE;
        }
    }
    // No pausing in a netplay race, as online: a pause would stop every client's race frame, and the
    // frozen inputs could never unpause it.
    if (NetplayRaceinfo()) {
        for (uint32_t port = 0; port < PAD_CHANMAX; ++port) statuses[port].button &= ~PAD_BUTTON_START;
    }
}

// The in-game room (netplay_panel.cpp). The panel's actions run at the next game frame
// (NetplayMenuFrame), on the game thread, like everything else here.

void Netplay::PanelHost(uint16_t port, bool thisPcOnly, uint32_t delay, const PanelPlayer& player) {
    NetplayPanelCommand([=] {
        if (g_room.open) NetplayRoomClose(true);
        g_netplayHosting = true;
        g_netplayHostBind = thisPcOnly ? "127.0.0.1" : "0.0.0.0";
        g_netplayHostPort = port;
        g_netplayHumansWanted = 0;  // up to 255; the host starts when it likes
        g_netplaySlot = 0;
        g_netplaySlotGiven = false;
        g_netplayDelay = std::clamp<uint32_t>(delay, 1, kNetplayMaxDelay);
        g_netplayDelayGiven = true;
        NetplaySetPlayer(player);
        NetplayRoomOpen(true);
    });
}

// The room's address typed in the panel (HOST or HOST:PORT), trimmed.
void NetplayParseRoomAddress(const std::string& address, std::string& host, uint16_t& port) {
    host = address;
    port = Netplay::kPanelDefaultPort;
    while (!host.empty() && host.back() == ' ') host.pop_back();
    while (!host.empty() && host.front() == ' ') host.erase(host.begin());
    if (host.find(':') != std::string::npos && !NetplayWire::ParseHostPort(host, host, port)) {
        throw std::invalid_argument("the host's address is HOST or HOST:PORT, e.g. 100.64.1.2:7100");
    }
    if (host.empty()) throw std::invalid_argument("type the host's address first");
}

void Netplay::PanelJoin(const std::string& address, const PanelPlayer& player) {
    NetplayPanelCommand([=] {
        if (g_room.open) NetplayRoomClose(true);
        std::string host;
        uint16_t port = 0;
        NetplayParseRoomAddress(address, host, port);
        g_netplayHosting = false;
        g_netplayJoinHost = host;
        g_netplayJoinPort = port;
        g_netplaySlotGiven = false;
        g_netplayDelayGiven = false;
        NetplaySetPlayer(player);
        NetplayRoomOpen(true);
    });
}

void Netplay::PanelSetPlayer(const PanelPlayer& player) {
    NetplayPanelCommand([=] {
        NetplaySetPlayer(player);
        if (!g_room.open || !g_room.welcomed) return;
        g_room.join = NetplayJoinDatagram(g_netplaySlot);  // with the token: this member's new racer
        for (int i = 0; i < 3; ++i) NetplaySendTo(g_room.join.data(), int(g_room.join.size()));
    });
}

void Netplay::PanelStartRace(const PanelRace& race) {
    NetplayPanelCommand([=] {
        if (!g_room.open || !g_room.menu || !g_netplayHosting || !g_room.welcomed) return;
        if (g_room.roomRace == g_room.playedRace) throw std::runtime_error("the last race is still ending for someone");
        const uint32_t humans = std::max<uint32_t>(g_room.members, 1);
        const uint32_t most = uint32_t(LocalVs::MaxOnlineRacers());
        if (humans > most) throw std::runtime_error("more players than this build's " + std::to_string(most) + " racers");
        // Coin Runners has 12 racers at most (local_vs.h). A room of more people has nobody to leave out: it plays Balloon Battle there.
        const bool tooMany = race.battle == 2 && humans > LocalVs::kCoinRacers;
        const uint32_t battle = tooMany ? 1 : race.battle;
        const uint32_t wanted = std::clamp<uint32_t>(std::max(race.racers, humans), 1, most);
        const uint32_t racers = battle == 2 ? std::min(wanted, LocalVs::kCoinRacers) : wanted;
        if (tooMany) LocalVs::Note("Coin Runners has room for 12 players and you are " + std::to_string(humans) + ".\nThis is a Balloon Battle instead.");
        else if (racers != wanted) LocalVs::NoteCoinRacers();
        BootRace::ResetSetup();
        char course[32];
        std::snprintf(course, sizeof(course), "--race=0x%02X", unsigned(race.course));
        BootRace::ParseArgument(course);
        BootRace::ParseArgument("--race-players=" + std::to_string(racers));
        if (race.varied) BootRace::ParseArgument("--race-roster=varied");
        if (battle) BootRace::ParseArgument(battle == 2 ? "--race-battle=coin" : "--race-battle");
        if (race.teams && !battle) BootRace::ParseArgument("--race-teams");
        g_netplayDelay = std::clamp<uint32_t>(race.delay, 1, kNetplayMaxDelay);
        g_netplaySeriesRace = race.series;
        if (race.gpRaces) g_netplayGpRaces = std::clamp<uint32_t>(race.gpRaces, 1, Netplay::kWfcGpRacesMax);
        NetplayBuildStart();
        g_room.sendStart = true;
        g_room.lastSend = NetplayClock::now() - std::chrono::seconds(1);
        RT_LOGF("netplay", "starting race %u: %scourse 0x%02X, %u racers (%u humans), input delay %u\n", unsigned(g_room.roomRace),
                battle == 2 ? "coin battle, " : battle ? "balloon battle, " : race.teams ? "team VS, " : "", unsigned(race.course),
                racers, humans,
                g_netplayDelay);
    });
}

void Netplay::PanelLeave() {
    NetplayPanelCommand([] { NetplayRoomClose(true); });
}

Netplay::PanelState Netplay::PanelSnapshot() {
    std::lock_guard lock(g_panelMutex);
    return g_panelState;
}

bool Netplay::PanelOpenRequested() {
    std::lock_guard lock(g_panelMutex);
    const bool requested = g_panelOpenRequest;
    g_panelOpenRequest = false;
    return requested;
}

uint32_t Netplay::RouteSection(uint32_t id) {
    if (g_returning && g_room.open) return NetplayRoomHome();  // a second section change after the race
    if (g_wfcRoom && id == NetplayWfcRaceSection()) {
        // The vote's result page leaves for the stock online race; the room's own race goes instead.
        // Until the room's race starts the page stays as it is, the roulette's course showing; the
        // host starts the race once its own roulette is over (netplay_wfc.cpp).
        if (g_menuRace) return BootRace::Section();
        if (!g_wfcVoteDone) RT_LOGF("netplay", "wfc: the vote's roulette is over; waiting for the room's race\n");
        g_wfcVoteDone = true;
        g_heldSceneChange = true;
        return Netplay::kRouteHold;
    }
    if (g_menuRace && g_watching && g_menuRaceSeen) {
        // The watched race's results pages asked for their next section: the watcher's home instead.
        const uint32_t home = NetplayWatchHome();
        RT_LOGF("netplay", "watch: the results asked for section 0x%02X; leaving for section 0x%02X\n", id, home);
        NetplayMenuRaceOver();
        NetplayWatchRoomClose();
        return home;
    }
    if (g_menuRace) {
        if (!g_menuRaceSeen) return id;  // the race is still loading
        // A battle whose last round ended its set (a team won as many rounds as asked: BootRace) goes on
        // to the set's end; that is the GP's end too.
        const bool battleSetOver = id == kNetplaySectionBattleSetOver && g_netplaySeriesRace >= int(g_netplayGpRaces) - 1;
        if (g_wfcRoom && id != kNetplaySectionNextRace && id != kNetplaySectionNextBattle && !battleSetOver) {
            // The online pages' room: the results' Quit (play-test ww-play-d: section 0x41, the game
            // logged out of its online state) leaves the room instead of going back to the vote.
            RT_LOGF("netplay", "race %u over and the player quit (next section 0x%02X): leaving the room\n",
                    unsigned(g_netplayRace), id);
            NetplayMenuRaceOver();
            NetplayRoomClose(true);
            return id;
        }
        RT_LOGF("netplay", "race %u over (next section 0x%02X): back to the room\n", unsigned(g_netplayRace), id);
        NetplayMenuRaceOver();
        return NetplayRoomHome();
    }
    if (id == kNetplaySectionWifi1 && Netplay::WfcMenus()) {
        RT_LOGF("netplay", "online button (section 0x%02X): the game's own online pages\n", id);
        return id;
    }
    if (id == kNetplaySectionWifi1 || id == kNetplaySectionWifi2) {
        // Nintendo WFC is out of reach of this game: the online buttons open the netplay panel.
        RT_LOGF("netplay", "online button (section 0x%02X): the netplay panel opens\n", id);
        std::lock_guard lock(g_panelMutex);
        g_panelOpenRequest = true;
        return kNetplaySectionMainMenu;
    }
    if (g_room.open && g_room.menu && !g_wfcRoom && (id < kNetplaySectionMainMenuFirst || id > kNetplaySectionMainMenuLast)) {
        // A room waits in the main menu. Left idle there, the game goes back to the title screen and
        // on to its demo race (joiner-d: the bot host played the demo after ~7 minutes and the race
        // oracle closed it, so nobody could join). Its own races go through g_menuRace above.
        RT_LOGF("netplay", "the room stays in the main menu (section 0x%02X wanted)\n", id);
        return kNetplaySectionMainMenu;
    }
    return id;
}

void Netplay::WfcRoomJoin(const std::string& address, const PanelPlayer& player, bool host, bool friendRoom) {
    if (!host) {
        PanelJoin(address, player);
    } else {
        // The host of a room the online lobby runs: slot 0, and it starts the races (PanelStartRace).
        NetplayPanelCommand([=] {
            if (g_room.open) NetplayRoomClose(true);
            std::string relayHost;
            uint16_t relayPort = 0;
            NetplayParseRoomAddress(address, relayHost, relayPort);
            g_netplayHosting = true;
            g_netplayRelayElsewhere = true;
            g_netplayJoinHost = relayHost;
            g_netplayJoinPort = relayPort;
            g_netplayHumansWanted = 0;
            g_netplaySlot = 0;
            g_netplaySlotGiven = true;
            g_netplayDelay = kWfcRoomDelay;
            g_netplayDelayGiven = true;
            NetplaySetPlayer(player);
            NetplayRoomOpen(true);
        });
    }
    NetplayPanelCommand([friendRoom] {
        g_wfcRoom = g_room.open;
        g_wfcFriend = g_room.open && friendRoom;
    });
}

void Netplay::WfcWatch(const std::string& address, const std::string& name, bool friendRoom) {
    NetplayPanelCommand([=] {
        if (g_room.open) return;
        std::string host;
        uint16_t port = 0;
        NetplayParseRoomAddress(address, host, port);
        g_netplayHosting = false;
        g_netplayRelayElsewhere = false;
        g_netplayJoinHost = host;
        g_netplayJoinPort = port;
        g_netplaySlotGiven = false;
        g_netplayDelayGiven = false;
        PanelPlayer player;
        player.name = name;
        NetplaySetPlayer(player);
        NetplayRoomOpen(true);
        // A Watch instead of the Join (the same body): no slot, the race as the host's game races it.
        const NetplayHeader watch = NetplayWire::MakeHeader(NetplayKind::Watch, NetplayWire::kAnySlot);
        std::memcpy(g_room.join.data(), &watch, sizeof(watch));
        g_watching = true;
        g_watchLive = false;
        g_wfcRoom = true;
        g_wfcFriend = friendRoom;
        RT_LOGF("netplay", "watch: asking the race room at %s for its race\n", address.c_str());
    });
}

bool Netplay::Watching() {
    return g_watching;
}

std::atomic<bool> g_joiningCover{false};  // set on the game thread, drawn on the UI thread

bool Netplay::JoiningCover() {
    return g_joiningCover.load();
}

void Netplay::SetJoiningCover(bool on) {
    if (g_joiningCover.exchange(on) != on)
        RT_LOGF("netplay", "watch: %s\n", on ? "the screen is covered until this newcomer's character page"
                                              : "the cover is off");
}

void Netplay::WfcRoomStart(uint32_t course, uint32_t racers, int series, uint32_t battle, bool teams, uint32_t gpRaces) {
    PanelRace race;
    race.series = series;
    race.gpRaces = gpRaces;
    race.battle = battle;
    race.teams = teams;
    race.course = course;
    race.racers = racers;
    race.delay = kWfcRoomDelay;
    race.varied = true;
    PanelStartRace(race);
}

void Netplay::SetWfcFriendMode(uint32_t mode) {
    NetplayPanelCommand([mode] {
        if (mode == g_wfcFriendMode) return;
        RT_LOGF("netplay", "wfc: the friend room's mode is %u (vote section 0x%02X)\n", mode, kNetplaySectionFriendVote + mode);
        g_wfcFriendMode = mode;
    });
}

uint32_t Netplay::WfcFriendMode() {
    return g_wfcFriendMode;
}

bool Netplay::WfcRoom() {
    return g_wfcRoom && g_room.open;
}

bool Netplay::TakeHeldSceneChange() {
    const bool held = g_heldSceneChange;
    g_heldSceneChange = false;
    return held;
}

extern "C" void Netplay_RequestSceneChange_80635ac8(CpuContext* ctx) {
    if (Netplay::TakeHeldSceneChange()) return;  // netplay held the section this change is for
    MKW_GUEST_NEXT(80635AC8)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80635AC8, Netplay_RequestSceneChange_80635ac8, "Netplay_RequestSceneChange_80635ac8");

bool Netplay::WfcVoteDone() {
    return g_wfcVoteDone;
}

uint32_t Netplay::WfcRoomMembers() {
    return g_wfcRoom && g_room.welcomed ? NetplayMembersInRoom() : 0;
}

void Netplay::TestWatchFast(CpuContext* ctx, uint32_t raceFrame) {
    static uint32_t from = UINT32_MAX, to = 0;
    static const bool on = [] {
        const char* text = std::getenv("MKW100_TEST_WATCH_FAST");
        if (!text || !text[0]) return false;
        from = uint32_t(std::strtoul(text, nullptr, 0));
        const char* colon = std::strchr(text, ':');
        to = colon ? uint32_t(std::strtoul(colon + 1, nullptr, 0)) : UINT32_MAX;
        return true;
    }();
    if (!on || g_netplayRequested || !BootRace::Scripted()) return;
    const bool fast = raceFrame >= from && raceFrame < to;
    if (fast != g_watchFast) {
        RT_LOGF("netplay", "watch test: race frame %u: catching up %s\n", raceFrame, fast ? "starts" : "ends");
        NetplayWatchFast(fast, raceFrame, ctx);
    }
}

bool Netplay::MenuRace() {
    return g_room.menu && g_menuRace;
}

float Netplay::ResultsSecondsLeft() {
    if (!g_menuRace || g_resultsSince == NetplayClock::time_point{}) return -1.0f;
    const std::chrono::duration<float> left = kNetplayResultsTime - (NetplayClock::now() - g_resultsSince);
    return std::max(0.0f, left.count());
}

bool Netplay::VrRace() {
    return g_wfcRoom && !g_wfcFriend && g_room.menu && g_menuRace && !g_watching;  // no VR in friend rooms (stock), nor watched
}

uint32_t Netplay::RoomRace() {
    return g_netplayRace;
}

uint32_t Netplay::RacerVr(uint32_t racer) {
    // Racer = slot for the humans (IsRemoteHuman); a Join without one (a test tool) and the CPUs: 5000.
    const uint32_t vr = racer < g_netplayHumans && g_netplayHuman[racer] ? g_netplayVr[racer] : 0;
    return vr >= NetplayVr::kMinVr && vr <= NetplayVr::kMaxVr ? vr : NetplayVr::kStartVr;
}

void Netplay::SetOwnVr(uint32_t vr) {
    const uint32_t license = NetplayLicense();
    if (license == 0) return;
    vr = NetplayVr::Clamp(vr);
    // The full VR into MKW100's file, the licence (stock pages, the save) at most 9999.
    NetplayVr::Save(uint32_t(NetplayLicenseIndex()), NetplayLicenseProfile(license), vr);
    Memory::Write16(license + kNetplayLicenseVr, NetplayVr::LicenceVr(vr));
    g_netplayOwnVr = vr;
}

uint32_t Netplay::OwnVr() {
    return NetplayOwnVr();
}

bool Netplay::AutoMenu() {
    return g_auto.mode != NetplayAuto::Mode::Off;
}

std::string Netplay::BuildId() {
    constexpr std::string_view source = MKW100_SOURCE_ID;
    return source.empty() ? std::string("local changes") : std::string(source);
}

uint64_t Netplay::BuildHash() {
    static const uint64_t build = NetplayBuildHash();
    return build;
}

uint64_t Netplay::PackHash() {
    const std::string packName(RuntimeProduct::Active().displayName);
    return NetplayWire::Fnv1a(packName.data(), packName.size());
}

std::string Netplay::PlayerName() {
    return g_netplayName;
}

std::vector<std::string> Netplay::LocalAddresses() {
    std::vector<std::string> addresses;
    if (!NetplayWire::Startup()) return addresses;
    char name[256] = {};
    if (gethostname(name, int(sizeof(name) - 1)) != 0) return addresses;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(name, nullptr, &hints, &result) != 0) return addresses;
    for (addrinfo* entry = result; entry; entry = entry->ai_next) {
        const sockaddr_in* address = reinterpret_cast<const sockaddr_in*>(entry->ai_addr);
        if (NetplayWire::IsLoopback(*address)) continue;
        char text[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &address->sin_addr, text, sizeof(text));
        if (std::find(addresses.begin(), addresses.end(), text) == addresses.end()) addresses.emplace_back(text);
    }
    freeaddrinfo(result);
    return addresses;
}
