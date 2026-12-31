#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <dolphin/pad.h>

struct CpuContext;

// mkw100 netplay prototype (docs/mkw100/online-research.md, docs/mkw100/netplay.md): input
// lockstep between MKW100 processes. Every client runs the same boot race with the same fixed
// seeds and simulates every racer. Human h drives racer h (slot h). Each client sends only its own
// racer's driving input (the game's Input::State, after the controller is read) per race frame,
// and every client applies all humans' inputs on the same race frame, so CPUs need no traffic.
//
// Racer 0 is the race's one real local racer on every client; every other human is a CPU-type racer
// whose AI input is replaced by the human's (Input::AIControllerHolder::CopyCPUInputs). So every
// client's race has exactly the same racer types, whatever its own slot. The screen shows the
// client's own racer.
//
// Through a host (other PCs; netplay_relay.cpp): only the host needs a reachable UDP port. The host's
// race (its --race... options and [local_vs] race settings) goes to everyone at the start, so a
// joiner needs no race options.
//   --netplay-host=[ADDRESS:]PORT    host on this UDP port (ADDRESS 127.0.0.1: this PC only); the
//                                    host's own game is slot 0
//   --netplay-humans=N               with --netplay-host: start once N humans are in the room
//   --netplay-join=HOST:PORT         join a host; it gives this client the first free slot
//   --netplay-slot=N                 ask for this slot (tests)
//   --netplay-racer=CHAR:VEHICLE     this human's racer (game ids, e.g. 0x16:0x17); else the
//                                    host's --race-player for the slot, else the host's roster
//   --netplay-name=NAME              shown in the room (15 characters)
// Direct (every client lists every other; tests on one PC):
//   --netplay-slot=N                 this client's racer (0..254)
//   --netplay-port=P                 local UDP port (optional through a host)
//   --netplay-peer=S@HOST:PORT       another client and its slot (repeat per client)
//   --netplay-peer=A-B@HOST:PORT     slots A..B, all served from one address (scripts/mkw100/
//                                    netplay_hub.py's fake humans)
// Both:
//   --netplay-delay=D                input delay in race frames (default 3; joiners take the host's)
// The in-game room, played by the game itself from its main menu (with --boot-menu; tests and bots):
//   --netplay-auto-host=PORT         host a room on 127.0.0.1:PORT
//   --netplay-auto-join=HOST[:PORT]  join one
//   --netplay-auto-start=N           host: start each race once N members are in the room (default 2)
//   --netplay-auto-race=COURSE:RACERS host: the race (default 0x08:12)
//   --netplay-auto-races=K           leave after K races (default 0: stay until the room closes)
namespace Netplay {
// False when `arg` is not a netplay option; throws on a malformed one.
bool ParseArgument(std::string_view arg);
// After all arguments: checks the options fit together, and joins the host (waiting for its answer).
// Throws when they don't fit or the host refuses.
void Validate(int argc, char** argv);
bool Active();
// The host's test limit for the race (MKW100_NETPLAY_TEST_RACE_SECONDS on the host, sent with its
// Start): every game ends the race this many seconds after its start (LocalVs::PollFinishNow). 0: none.
uint32_t RaceSeconds();
uint32_t LocalSlot();
// The race's one real local racer on this client: racer 0 (slot 0's) on every client. The others
// watch their own racer as a CPU-type racer. MKW100_NETPLAY_OWN_RACER=1 tries each client's own
// racer instead (it desyncs: the CPUs drive relative to the real local racer).
uint32_t LocalRacer();
// Netplay: the race shows only this client's racer (the 1-player section, own racer on screen 0).
bool OwnView();
// Racer `racer` is a human playing on another client's input (a CPU-type racer, not CPU-controlled).
bool IsRemoteHuman(uint32_t racer);
// The race scene is set up and running (Raceinfo stage 1 countdown or later).
bool RaceSceneRunning();
// PADRead, game thread: removes Start during the race (no pausing in a netplay race).
void FilterPads(PADStatus* statuses);
// Before a test race's game exits at its finish (race_oracle.cpp): the host waits until every
// client has every human's input up to the last race frame, since the relay exits with it.
void LetPeersFinish();

// The in-game room (runtime/src/netplay_panel.cpp, docs/mkw100/netplay.md "Playing from the menus"):
// the panel hosts or joins a room through a host, the host picks the course and starts, every game in
// the room starts that race from its main menu, and everyone comes back to the room after it. The
// actions take effect at the next game frame; the panel may call them from any thread.
constexpr uint16_t kPanelDefaultPort = 7100;
struct PanelPlayer {
    std::string name;
    uint32_t character = 0xFF;  // game ids; 0xFF: the host's roster
    uint32_t vehicle = 0xFF;
};
struct PanelRace {
    uint32_t course = 0x08;
    uint32_t racers = 12;  // humans and CPUs (at least the humans)
    uint32_t delay = 4;    // input delay in race frames
    bool varied = false;   // CPUs: every character once, none of the humans' (--race-roster=varied)
    int series = -1;       // the online pages' room: the race's index in its series (a friend room's GP), -1 none
    uint32_t battle = 0;   // 0 a race, 1 a balloon battle, 2 a coin battle (--race-battle)
    bool teams = false;    // a team VS race, red and blue (--race-teams)
    uint32_t gpRaces = 0;  // a friend room's GP: its length (the host's setting at the GP's start; 0 none)
};
struct PanelMember {
    uint32_t slot = 0;
    std::string name;
    uint8_t character = 0xFF, vehicle = 0xFF;
    bool tool = false;    // a test tool's fake human
    bool inRoom = false;  // in the room (not still racing or on the results pages)
};
struct PanelState {
    bool inRoom = false;    // a room is open: joining, in it, or racing
    bool welcomed = false;  // the host took this game in
    bool hosting = false;
    bool racing = false;    // a race of the room is set up or running (until the menus again)
    bool roomOpen = false;  // the room takes a start (the last race is over for everyone)
    bool starting = false;  // the host started; the race begins shortly
    bool wfc = false;       // the online pages' race room: the game's own pages show it, not the panel
    int resultsLeft = -1;   // the race is over: seconds left on its results pages (-1: not there)
    bool watching = false;  // this game watches the room's race (a newcomer mid-race): no racer of its own
    bool catchingUp = false;  // watching, and not at the racers yet (loading, or replaying fast)
    int behindSeconds = 0;    // catching up: about how long to the live race (0: not known yet, -1: slower than the racers)
    uint32_t slot = 0;
    uint32_t capacity = 0;
    std::string address;    // the host's address (joined), or the port (hosting)
    std::string error;      // why the last action or room failed
    std::vector<PanelMember> members;
};
void PanelHost(uint16_t port, bool thisPcOnly, uint32_t delay, const PanelPlayer& player);
void PanelJoin(const std::string& address, const PanelPlayer& player);
void PanelSetPlayer(const PanelPlayer& player);  // a new name or racer, for the next race
void PanelStartRace(const PanelRace& race);      // host
void PanelLeave();
PanelState PanelSnapshot();
// True once after one of the menus' online buttons was pressed (they open the panel).
bool PanelOpenRequested();
// SectionMgr::SetNextSection (race_oracle.cpp): the online buttons (Nintendo WFC) go back to the main
// menu and open the panel; after a race of the room the game goes back to the main menu and the room.
uint32_t RouteSection(uint32_t id);
constexpr uint32_t kRouteHold = 0xFFFFFFFF;  // RouteSection: skip this SetNextSection (stay on the page)
// SectionMgr::RequestSceneChange (netplay.cpp's wrapper): true once after a held SetNextSection,
// whose page then asks for the change; skipping it too keeps the page (wfc6-fixes: the change went
// ahead with no next section and the game panicked loading it).
bool TakeHeldSceneChange();
// A race of the in-game room runs: the race oracle reports it but the game goes on after it.
bool MenuRace();
// DIAG MKW100_TEST_WATCH_FAST=FROM:TO: an offline test race runs race frames FROM to TO the way a
// watcher catches up (half rate, VI turbo unless --lockstep, silent). Called every race scene update.
void TestWatchFast(CpuContext* ctx, uint32_t raceFrame);
// Worldwide (the online pages' room): its races score VR, not the series' points (local_vs.cpp's
// UpdatePoints). RacerVr: a racer's VR before the race (a human's from its license, through the
// host's Start; 5000 for a CPU). SetOwnVr: this game's human's VR after it (MKW100's VR file, the
// licence at most 9999). OwnVr: this game's human's VR now. VR runs 1..1,000,000 (netplay_vr.h).
bool VrRace();
uint32_t RacerVr(uint32_t racer);
void SetOwnVr(uint32_t vr);
uint32_t OwnVr();
uint32_t RoomRace();  // through a host: the room's race number (its Start's)
// --netplay-auto-host / --netplay-auto-join (with --boot-menu): this game plays the in-game room by
// itself (tests, the play-test bot). Its scripted driver then taps nothing in the menus.
bool AutoMenu();
// This PC's IPv4 addresses (not loopback), for a host to tell the others.
std::vector<std::string> LocalAddresses();
// The online version players compare: the id of the source this game was built from, or "local
// changes" (then only the same exe joins).
std::string BuildId();
// The build hash games compare when they join (same source or same exe), and the player's name
// (--netplay-name).
uint64_t BuildHash();
uint64_t PackHash();  // of the pack's name, which games compare too
std::string PlayerName();
// MKW100_NETPLAY_WFC=1: the Nintendo WFC button opens the game's own online pages on MKW100's online
// (netplay_wfc.cpp) instead of the online panel. WfcFrame runs once per frame (Input::Manager::Update).
bool WfcMenus();
// The online pages' room races (step 4): once the lobby's room closes, its games join the group's
// race room, which the lobby runs (netplay_lobby.cpp), the host's game for slot 0; the host starts
// each race with the vote's course, every game races it from the vote section, and goes back to the
// vote after it.
constexpr uint32_t kWfcRoomDelay = 4;           // input delay in race frames
constexpr uint32_t kWorldwideRacers = 24;       // Worldwide rooms: humans and CPUs to fill (user, 04.12.2026)
constexpr uint32_t kWfcGpRaces = 4;             // races per GP (their points add up), like a cup: the default
constexpr uint32_t kWfcGpRacesMax = 32;
// A friend room's GP length: the host's setting ([netplay] gp_races, F10 > Online), which the host
// takes at each GP's start and sends with every race of it ("netplay:gp_races="). GpRaces: this
// race's GP (every game of the race, from the host's Start). 18.12.2026, user: "a setting to choose
// how many races".
uint32_t GpRacesSetting();
void SetGpRacesSetting(uint32_t races);
uint32_t GpRaces();
// Joins the race room at HOST:PORT; host: as the room's host (slot 0, it starts the races).
void WfcRoomJoin(const std::string& address, const PanelPlayer& player, bool host, bool friendRoom = false);
// Watches the race running in the race room at HOST:PORT (a newcomer to the online pages' room while
// it races): the race as the host's game races it, no input of its own; when the room goes on to its
// vote the game leaves for Worldwide's vote or the friend room's page. A room with no race refuses.
void WfcWatch(const std::string& address, const std::string& name, bool friendRoom);
bool Watching();
// A friend room newcomer back from watching a race, until its character page shows: its game goes
// through the room page and gets the host's Start there on its own (the stock way in for a
// newcomer, which sets up the vote's driver models), at once and behind a full-screen cover
// (netplay_panel.cpp), so the player sees the watched race's results, then the character page.
// The others never leave their vote. 18.12.2026, user: "can it just go directly into the voting".
bool JoiningCover();
void SetJoiningCover(bool on);
// Host; series: the race's index in a GP (0 its first); battle and teams as PanelRace's.
void WfcRoomStart(uint32_t course, uint32_t racers, int series, uint32_t battle = 0, bool teams = false, uint32_t gpRaces = 0);
// A friend room's mode, as the host's Start chose it (the messages page's button id: 0 VS, 1 team VS,
// 2 balloon, 3 coin): its vote section is 0x60 + mode and the stock race section that vote leaves for
// 0x70 + mode.
void SetWfcFriendMode(uint32_t mode);
uint32_t WfcFriendMode();
bool WfcRoom();             // the room is open for the online pages (game thread)
uint32_t WfcRoomMembers();  // members in it, back from their races (0 before this game is in)
bool WfcVoteDone();         // the vote's roulette is over (its page asked for the stock race)
void WfcFrame(CpuContext* ctx);
// The room race's results: seconds left before they time out (-1: not on them).
float ResultsSecondsLeft();
// The results' countdown (netplay_wfc.cpp): Section::CreateSectionPages (local_vs.cpp's wrapper) adds
// its page to a room race's section; a page's activation (race_oracle.cpp's wrapper) shows it.
void WfcSectionPages(CpuContext* ctx, uint32_t section);
void WfcPageActivated(CpuContext* ctx, uint32_t page);
// MKW100_NETPLAY_WFC_TEST=1: pad 0 stays connected (-1: no test) and presses A now (1) on the
// character, kart, drift, cup and course pages of the online pages (their default choices).
int WfcTestPad();
int WfcTestPadDirection();  // test: pad 0 holds D-pad Right (1) or Left (-1) on the friend room page
void NoteMenuShoulders(bool l, bool r);  // pad.cpp, every read: L/R of any GameCube port
} // namespace Netplay
