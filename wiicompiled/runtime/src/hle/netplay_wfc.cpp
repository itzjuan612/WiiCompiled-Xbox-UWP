// The game's own online pages (the main menu's Nintendo WFC button, section 0x55) on MKW100's own
// netplay instead of Nintendo WFC. The stock pages only talk to RKNet::Controller (0x809C20D8); DWC
// and GameSpy sit under it, and nothing of them can run here (docs/mkw100/online-research.md). So the
// pages stay and the controller's network side is replaced, step by step (docs/mkw100/netplay.md,
// "Plan: the game's own online menus").
//
// Step 1, the login: Pages::WFCConnect calls RKNet::Controller::Init, which starts MainNetworkLoop on
// the controller's task thread, and waits until CanExchangeFriendData (connection state idle or room).
// The stock MainLoop logs in through DWC (ConnectToWFC); here it reports the login at once. Leaving
// the online pages (ScheduleShutdown) logs out at once too.
//
// Off unless MKW100_NETPLAY_WFC=1: until the online pages reach a room, the Nintendo WFC button keeps
// opening the online panel (netplay_panel.cpp).

#include "netplay.h"
#include "netplay_lobby.h"
#include "local_vs.h"
#include "netplay_protocol.h"
#include "hle/custom_messages.h"

#include "abi_bridge.h"
#include "guest_function_imports.h"
#include "memory.h"
#include "recomp_mod_loader.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

extern "C" void OS__GetTime_HLE(CpuContext* ctx);  // os_time.cpp

namespace NetplayWfcImpl {

constexpr uint32_t kController = 0x809C20D8;       // RKNet::Controller*
constexpr uint32_t kControllerState = 0x28;        // ConnectionState
constexpr uint32_t kControllerShutdown = 0x2755;   // bool: shut down on the next main loop
constexpr uint32_t kControllerVr = 0x2764, kControllerBr = 0x2768;
constexpr uint32_t kStateShutdown = 0, kStateIdle = 5;
constexpr uint32_t kSectionMgr = 0x809C1E38;       // SectionMgr*: the current section at +0
constexpr uint32_t kSectionActivePages = 0x354, kSectionLayerCount = 0x37C;  // Section
constexpr uint32_t kPageId = 0x4;                  // Page
constexpr uint32_t kSectionWifi = 0x55;            // SECTION_P1_WIFI
constexpr uint32_t kSaveManager = 0x809BD748;      // RKSYS::Mgr* (SaveDataManager)
constexpr uint32_t kSaveManagerBusy = 0x25000;     // bool: a load or save runs
constexpr uint32_t kSectionParams = 0x98;          // SectionMgr: SectionParams*
constexpr uint32_t kLocalPlayerMiis = 0x238;       // SectionParams: MiiGroup localPlayerMiis
constexpr uint32_t kMiiGroupMiis = 0x4;            // MiiGroup: Mii** (one per slot, 0 when empty)
constexpr uint32_t kPageDataStatement = 0x85;      // PAGE_WFC_DATA_STATEMENT
constexpr uint32_t kDataStatementNext = 0x578;     // WFCDataStatement: PushButton nextButton
constexpr uint32_t kPageAllowData = 0x86;          // PAGE_WFC_DATA_ALLOW
constexpr uint32_t kAllowDataNext = 0x58C;         // WFCAllowData: PushButton nextButton
constexpr uint32_t kButtonId = 0x240;              // PushButton: s32 id
constexpr uint32_t kPageWfcMain = 0x8B;            // PAGE_WFC_MAIN (Worldwide / Regional / Friends)
constexpr uint32_t kWfcMainWorldwide = 0x230;      // WFCMainMenu: PushButton worldwideButton
constexpr uint32_t kPageWfcModeSelect = 0x8C;      // PAGE_WFC_MODE_SELECT (VS / Battle)
constexpr uint32_t kWfcModeVs = 0x208;             // WFCModeSelect: PushButton vsButton
constexpr uint32_t kWfcMainFriends = 0x6D8;        // WFCMainMenu: FriendStatusButton friendsButton
constexpr uint32_t kPageMessage = 0x4D;            // a message box (A goes back)
constexpr uint32_t kPageWfcFriends = 0x8D;         // PAGE_WFC_FRIENDS_MENU (Roster / Register / Create Room)
constexpr uint32_t kWfcFriendsRoster = 0x230, kWfcFriendsCreateRoom = 0x6E0;
constexpr uint32_t kPageFriendList = 0x96, kFriendListFirstButton = 0x268;  // FriendList: FriendButton[5]
constexpr uint32_t kPageFriendInfo = 0x97, kFriendInfoJoin = 0x42C;          // FriendInfo: JoinFriendButton
constexpr uint32_t kFriendButtonIndex = 0x258;     // FriendButton: u32 friendIdx

// RKNet::Controller, the room side (the stock MainLoop's room branch, mirrored by the room pump).
constexpr uint32_t kControllerRoomType = 0xE8;     // 1 VS worldwide, 2 VS regional, 3/4 battle, 5+ friends
constexpr uint32_t kControllerAction = 0xEC;       // 1 leave the room, 2 suspend matching, 3 resume
constexpr uint32_t kControllerSubs = 0x38, kSubSize = 0x58;
constexpr uint32_t kControllerCurrentSub = 0x291C;
constexpr uint32_t kControllerLastSendAid = 0x360;  // u8, 0xFF when the search starts
constexpr uint32_t kStateRoom = 6;
constexpr uint32_t kRoomTypeFriendHost = 5, kRoomTypeFriendJoin = 6;  // StartRoom / JoinRoom
constexpr uint32_t kSubFriendIndex = 0x1C;          // ControllerSub: the friend JoinRoom joins
constexpr uint32_t kFriendStatusTable = 0x25EC;     // RKNet::Controller: Friend[30] (StatusData first)
// ControllerSub
constexpr uint32_t kSubConnectionCount = 0x8, kSubPlayerCount = 0xC, kSubAvailableAids = 0x10;
constexpr uint32_t kSubDirectAids = 0x14, kSubGroupId = 0x18, kSubLocalPlayers = 0x20, kSubLocalAid = 0x21;
constexpr uint32_t kSubHostAid = 0x22, kSubUserData = 0x23, kSubSuspended = 0x53;
constexpr uint32_t kUserHandler = 0x809C2108, kRh1Handler = 0x809C2118, kAidMask = 0x809C1F50;
constexpr uint32_t kSelectHandler = 0x809C2100;    // RKNet::SELECTHandler*
constexpr uint32_t kSelectOwnCharacter = 28, kSelectOwnVehicle = 29;  // its send packet: local player 0's racer
constexpr uint32_t kSelectOwnVote = 30;            // s8: local player 0's course vote (-1 random)
constexpr uint8_t kSelectNoVote = 0x43;             // a course vote not given yet
constexpr uint32_t kSelectCourse = 60;             // s8: the vote's course, -1 until it is decided
constexpr uint32_t kSectionWfcVote = 0x58;
constexpr uint32_t kSectionFriendVote = 0x60;      // a friend room's VS vote (after the host's Start); + the mode
constexpr uint32_t kFriendModeVs = 0, kFriendModeTeamVs = 1, kFriendModeBalloon = 2, kFriendModeCoin = 3;  // the Start's mode buttons
constexpr uint32_t kSectionFriendRoomPage = 0x56;  // the online pages after a friend room's GP: its room page

bool GuestRam(uint32_t address) {
    return Memory::IsObjectRam(address);
}

bool Flag(const char* name) {
    const char* value = std::getenv(name);
    return value && value[0] && value[0] != '0';
}

// When the vote's waiting page (0x50) last showed, for the log of a room left from it.
std::chrono::steady_clock::time_point g_voteWaitShown{};

uint32_t Controller() {
    const uint32_t controller = Memory::Read32(kController);
    return GuestRam(controller) ? controller : 0;
}

// The current section's id and its top page's id (0xFFFFFFFF: none).
void Where(uint32_t& section, uint32_t& page) {
    section = page = 0xFFFFFFFFu;
    const uint32_t mgr = Memory::Read32(kSectionMgr);
    if (!GuestRam(mgr)) return;
    const uint32_t current = Memory::Read32(mgr);
    if (!GuestRam(current)) return;
    section = Memory::Read32(current);
    const uint32_t layers = Memory::Read32(current + kSectionLayerCount);
    if (layers == 0 || layers > 11) return;
    const uint32_t top = Memory::Read32(current + kSectionActivePages + (layers - 1) * 4);
    if (GuestRam(top)) page = Memory::Read32(top + kPageId);
}

// MKW100_NETPLAY_WFC_TEST=1 (tests): once the main menu has settled, go to the online pages as the
// Nintendo WFC button does.
// The section's top page (0 when none).
uint32_t TopPage() {
    const uint32_t mgr = Memory::Read32(kSectionMgr);
    const uint32_t current = GuestRam(mgr) ? Memory::Read32(mgr) : 0;
    if (!GuestRam(current)) return 0;
    const uint32_t layers = Memory::Read32(current + kSectionLayerCount);
    if (layers == 0 || layers > 11) return 0;
    const uint32_t top = Memory::Read32(current + kSectionActivePages + (layers - 1) * 4);
    return GuestRam(top) ? top : 0;
}

// The test presses Next on the first-time pages (the data statement, twice, then "allow sending
// data"), as a player does once.
void TestPressDataStatement(CpuContext* ctx) {
    static uint32_t shown = 0;
    const uint32_t page = TopPage();
    const uint32_t id = page ? Memory::Read32(page + kPageId) : 0;
    if (id != kPageDataStatement && id != kPageAllowData) {
        shown = 0;
        return;
    }
    if (++shown % 120 != 0) return;
    const uint32_t button = page + (id == kPageDataStatement ? kDataStatementNext : kAllowDataNext);
    RT_LOGF("netplay", "wfc test: page 0x%02X's Next button (id %d) is pressed\n", id, int(Memory::Read32(button + kButtonId)));
    const CpuContext saved = *ctx;
    ctx->gpr[3] = page;
    ctx->gpr[4] = button;
    ctx->gpr[5] = 0;
    if (id == kPageDataStatement)
        MKW_GUEST_NEXT(80648404)(ctx);  // Pages::WFCDataStatement::OnButtonClick(page, button, hudSlot)
    else
        MKW_GUEST_NEXT(80648AFC)(ctx);  // Pages::WFCAllowData::OnButtonClick(page, button, hudSlot)
    *ctx = saved;
}

void ServeLobbyOnce();

void TestFrame(CpuContext* ctx, uint32_t section) {
    static const bool test = Flag("MKW100_NETPLAY_WFC_TEST");
    static uint32_t settled = 0;
    static bool sent = false;
    if (test && sent) TestPressDataStatement(ctx);
    if (!test || sent) return;
    const uint32_t mgr = Memory::Read32(kSectionMgr);
    if (!GuestRam(mgr) || section < 0x3F || section > 0x43 || Memory::Read32(mgr + 0x30) != 0) {
        settled = 0;
        return;
    }
    if (++settled < 300) return;
    // MKW100_NETPLAY_WFC_TEST_WAIT=1 (the play-test's bot, which serves the lobby): go online only
    // once a player searches, so the player's game hosts the room and the bot joins it.
    static const bool wait = Flag("MKW100_NETPLAY_WFC_TEST_WAIT");
    if (wait && NetplayLobby::ServedMembers() == 0) {
        ServeLobbyOnce();
        if (settled % 600 == 300) RT_LOGF("netplay", "wfc test: waiting for a player to search\n");
        return;
    }
    sent = true;
    RT_LOGF("netplay", "wfc test: the main menu goes to the online pages (section 0x55)\n");
    const CpuContext saved = *ctx;
    // The license page puts the license's Mii in SectionParams::localPlayerMiis; --boot-menu skips
    // that page. The online section's driver models need that Mii (without one, the Mii head's
    // model callback writes over OS memory at 0x800000D4): a default Mii stands in.
    const uint32_t params = Memory::Read32(mgr + kSectionParams);
    const uint32_t miis = GuestRam(params) ? Memory::Read32(params + kLocalPlayerMiis + kMiiGroupMiis) : 0;
    if (GuestRam(miis) && !GuestRam(Memory::Read32(miis))) {
        RT_LOGF("netplay", "wfc test: no license Mii (the license page was skipped); a default Mii stands in\n");
        ctx->gpr[3] = params + kLocalPlayerMiis;
        ctx->gpr[4] = 0;
        ctx->gpr[5] = 0;
        MKW_GUEST_NEXT(805FA748)(ctx);  // MiiGroup::LoadDefaultMii(group, idx, 0)
    }
    // SetNextSection and RequestSceneChange, as a page's button does (BootRace::StartMenuRace).
    ctx->gpr[3] = mgr;
    ctx->gpr[4] = kSectionWifi;
    ctx->gpr[5] = 0;
    MKW_GUEST_NEXT(80635A3C)(ctx);
    ctx->gpr[3] = mgr;
    ctx->gpr[4] = 0;
    ctx->gpr[5] = 0xFF;
    MKW_GUEST_NEXT(80635AC8)(ctx);
    *ctx = saved;
}

// The test, in the online pages: Worldwide on the WFC main page, then VS on the mode page (each
// once, a second after the page shows).
// MKW100_NETPLAY_WFC_TEST_FRIENDS=host: Friends, then Create Room; =join: Friends, the roster, the
// first friend, Join (once the friend list shows it in a room). Instead of Worldwide.
// The friend room host's Start, then a mode on the messages page (Pages::FriendRoomMessages::
// OnModeButtonClick 0x805DCD78, mode = the button's id: 0 VS, 1 team VS, 2 balloon, 3 coin): a ROOM
// packet "start" (event 1, the mode, a sequence number) through RKNet::ROOMHandler (0x809C20E0,
// SetToSend 0x8065AE70) to every game, and the same in the friend room manager (page 0x9C) for this
// game: the packet at +0x2C60, the sender's aid at +0x2C64, the sequence at +0x2AF8.
constexpr uint32_t kPageFriendRoomManager = 0x9C, kPageFriendRoom = 0x9D;
constexpr uint32_t kPageGlobeSearch = 0x8F;  // Worldwide's search page (the globe)
constexpr uint32_t kRoomHandler = 0x809C20E0;
constexpr uint32_t kRoomRecvPackets = 0x38;     // ROOMHandler: the packet received from each aid (u32)
constexpr uint32_t kManagerSequence = 0x2AF8, kManagerOwnPacket = 0x2C60, kManagerOwnAid = 0x2C64;
uint32_t CurrentSub(uint32_t controller);
bool RoomRacersTestDone();
bool FriendRoomStart(CpuContext* ctx, uint32_t mode) {
    const uint32_t sectionMgr = Memory::Read32(kSectionMgr);
    const uint32_t section = GuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
    const uint32_t manager = GuestRam(section) ? Memory::Read32(section + 0x8 + kPageFriendRoomManager * 4) : 0;
    const uint32_t handler = Memory::Read32(kRoomHandler);
    const uint32_t controller = Controller();
    if (!GuestRam(manager) || !GuestRam(handler) || !controller) return false;
    const uint8_t sequence = uint8_t(Memory::Read8(manager + kManagerSequence) + 1);
    Memory::Write8(manager + kManagerSequence, sequence);
    const uint32_t packet = 1u << 24 | (mode & 0xFFFF) << 8 | sequence;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = handler;
    ctx->gpr[4] = packet;
    MKW_GUEST_FUNC(8065AE70)(ctx);  // RKNet::ROOMHandler::SetToSend
    *ctx = saved;
    Memory::Write32(manager + kManagerOwnPacket, packet);
    Memory::Write8(manager + kManagerOwnAid, Memory::Read8(CurrentSub(controller) + kSubLocalAid));
    return true;
}

// MKW100_NETPLAY_WFC_TEST_JOIN_FILE: a joiner waits on its friend list until that file exists (the
// play-test script makes it once the host's race runs: a newcomer mid-race, seen from the host).
bool TestJoinAllowed() {
    static const char* file = std::getenv("MKW100_NETPLAY_WFC_TEST_JOIN_FILE");
    static bool allowed = !file || !file[0], logged = false;
    if (allowed) return true;
    if (std::FILE* f = std::fopen(file, "rb")) {
        std::fclose(f);
        allowed = true;
        RT_LOGF("netplay", "wfc test: %s is there: joining the friend's room\n", file);
    } else if (!logged) {
        logged = true;
        RT_LOGF("netplay", "wfc test: waiting on the friend list until %s is there\n", file);
    }
    return allowed;
}

void TestPressFriends(CpuContext* ctx, uint32_t page, uint32_t id, bool host) {
    static bool pressedMain = false, pressedFriends = false, pressedFriend = false, pressedJoin = false;
    static bool pressedStart = false;
    if (host && id != kPageFriendRoom) pressedStart = false;  // the room page again (a GP is over): Start again
    // A joiner back on the friend pages out of any room (its Join was refused, the room having closed
    // just then, or the host closed it later; play-test 15.12.2026: the bot gave up after one try)
    // walks to the friend's room again.
    const bool inRoom = NetplayLobby::Active() && NetplayLobby::Current().id != 0;
    if (!host && pressedJoin && !inRoom && (id == kPageWfcMain || id == kPageWfcFriends || id == kPageFriendList)) {
        pressedMain = pressedFriends = pressedFriend = pressedJoin = false;
        RT_LOGF("netplay", "wfc test: out of the friend's room; joining it again\n");
    }
    const CpuContext saved = *ctx;
    ctx->gpr[3] = page;
    ctx->gpr[5] = 0;
    if (id == kPageWfcMain && !pressedMain) {
        pressedMain = true;
        RT_LOGF("netplay", "wfc test: Friends is pressed\n");
        ctx->gpr[4] = page + kWfcMainFriends;
        MKW_GUEST_NEXT(8064BEA0)(ctx);  // Pages::WFCMainMenu::OnFriendsButtonClick
    } else if (id == kPageWfcFriends && !pressedFriends) {
        pressedFriends = true;
        RT_LOGF("netplay", "wfc test: %s is pressed\n", host ? "Create Room" : "Friend Roster");
        ctx->gpr[4] = page + (host ? kWfcFriendsCreateRoom : kWfcFriendsRoster);
        if (host) {
            MKW_GUEST_NEXT(8064D330)(ctx);  // Pages::WFCFriendsMenu::OnCreateRoomButtonClick
        } else {
            MKW_GUEST_NEXT(8064D0A0)(ctx);  // Pages::WFCFriendsMenu::OnRosterButtonClick
        }
    } else if (id == kPageFriendList && !host && !pressedFriend && TestJoinAllowed()) {
        // The first button is the first friend in the list's order (friends in rooms first).
        const uint32_t button = page + kFriendListFirstButton;
        const uint32_t friendIndex = Memory::Read32(button + kFriendButtonIndex);
        const uint32_t controller = Controller();
        const uint8_t status = controller && friendIndex < 30 ? Memory::Read8(controller + kFriendStatusTable + friendIndex * 12 + 5) : 0;
        if (status == 3 || status == 4) {
            pressedFriend = true;
            RT_LOGF("netplay", "wfc test: friend %u (status %u) is pressed\n", friendIndex, unsigned(status));
            ctx->gpr[4] = button;
            MKW_GUEST_NEXT(805D4D08)(ctx);  // Pages::FriendList::OnFriendButtonClick
        }
    } else if (id == kPageFriendRoom && host && !pressedStart) {
        // Start, then VS, once the room has the players the test waits for
        // (MKW100_NETPLAY_WFC_TEST_START_PLAYERS, the lobby's totals; default 2).
        static const char* wantText = std::getenv("MKW100_NETPLAY_WFC_TEST_START_PLAYERS");
        const uint32_t want = wantText && wantText[0] ? uint32_t(std::atoi(wantText)) : 2;
        const NetplayLobby::Group& group = NetplayLobby::Current();
        // MKW100_NETPLAY_WFC_TEST_START_MODE: the mode button (0 VS, 1 team VS, 2 balloon, 3 coin).
        static const char* modeText = std::getenv("MKW100_NETPLAY_WFC_TEST_START_MODE");
        const uint32_t mode = modeText && modeText[0] ? uint32_t(std::atoi(modeText)) & 3 : kFriendModeVs;
        static const char* const kModeNames[] = {"VS", "team VS", "balloon battle", "coin battle"};
        if (group.totalPlayers >= want && RoomRacersTestDone() && FriendRoomStart(ctx, mode)) {
            pressedStart = true;
            RT_LOGF("netplay", "wfc test: Start, %s is chosen (%u players)\n", kModeNames[mode], unsigned(group.totalPlayers));
        }
    } else if (id == kPageFriendInfo && !host && !pressedJoin) {
        pressedJoin = true;
        RT_LOGF("netplay", "wfc test: Join is pressed\n");
        ctx->gpr[4] = page + kFriendInfoJoin;
        MKW_GUEST_NEXT(805D6678)(ctx);  // Pages::FriendInfo::OnJoinButtonClick
    }
    *ctx = saved;
}

void TestPressWorldwide(CpuContext* ctx) {
    static uint32_t shownPage = 0, frames = 0;
    static bool pressedMain = false, pressedMode = false;
    const uint32_t page = TopPage();
    const uint32_t id = page ? Memory::Read32(page + kPageId) : 0;
    if (id != shownPage) {
        shownPage = id;
        frames = 0;
    }
    ++frames;
    static const char* friends = std::getenv("MKW100_NETPLAY_WFC_TEST_FRIENDS");
    if (friends && friends[0]) {
        // Each page a second after it shows, then every second (the friend list waits for presence).
        if (page && frames >= 60 && frames % 60 == 0) TestPressFriends(ctx, page, id, std::strcmp(friends, "host") == 0);
        return;
    }
    if (frames != 60) return;
    const CpuContext saved = *ctx;
    if (id == kPageWfcMain && !pressedMain) {
        pressedMain = true;
        RT_LOGF("netplay", "wfc test: Worldwide is pressed\n");
        ctx->gpr[3] = page;
        ctx->gpr[4] = page + kWfcMainWorldwide;
        ctx->gpr[5] = 0;
        MKW_GUEST_NEXT(8064BCE8)(ctx);  // Pages::WFCMainMenu::OnWorldwideButtonClick(page, button, hudSlot)
    } else if (id == kPageWfcModeSelect && !pressedMode) {
        pressedMode = true;
        RT_LOGF("netplay", "wfc test: VS is pressed\n");
        ctx->gpr[3] = page;
        ctx->gpr[4] = page + kWfcModeVs;
        ctx->gpr[5] = 0;
        MKW_GUEST_NEXT(8064C610)(ctx);  // Pages::WFCModeSelect::OnModeButtonClick(page, button, hudSlot)
    }
    *ctx = saved;
}

// ---- the room pump ----
//
// The stock MainLoop (the network task) ran the room on DWC: in state 5 with a room type set it
// started the matching (ConnectToAnybodyAsync) and went to state 6; in state 6 it handled the
// controller's action (leave, suspend, resume), refreshed the current ControllerSub from DWC
// (UpdateSubsAndVR), and sent the RACE packets (CombineSplitSendPackets, TrySendNextRACEPacket,
// DWC_SendUnreliable) and the USER packet. Here the lobby (netplay_lobby.cpp) stands for DWC and the
// same steps run once per frame on the game thread (the network task ended at the login).

uint32_t g_recvBuffer = 0;  // a guest buffer for received packets (ProcessRACEPacket copies them)
constexpr uint32_t kRecvBufferBytes = 0x800;
uint16_t g_lastAids = 0;
uint32_t g_lastGroup = 0;
bool g_openForNewcomers = false;  // the host reopened the lobby's room during a race (RaceRoomFrame)
bool g_onRoomPage = false;         // the host is on a friend room's page between GPs (open for newcomers)
// A newcomer back from watching a friend room's race, on the room page section's first page (see
// RaceRoomFrame): its sub says the room is open, so the stock waiting page lets it on to the room page.
bool g_watchedRoomPage = false;
bool g_roomPageStarted = false;    // and pressed Start there: the room closes for the vote

std::string LobbyHost(uint16_t& port) {
    std::string host = "127.0.0.1";
    port = NetplayLobby::kDefaultPort;
    const char* text = std::getenv("MKW100_NETPLAY_LOBBY");
    if (text && text[0]) NetplayWire::ParseHostPort(text, host, port);
    return host;
}

// The first of the race room ports of a lobby this game serves (MKW100_NETPLAY_ROOM_PORT).
uint16_t RoomPort() {
    const char* text = std::getenv("MKW100_NETPLAY_ROOM_PORT");
    const int port = text ? std::atoi(text) : 0;
    return uint16_t(port > 0 && port < 65536 ? port : NetplayLobby::kDefaultRoomPort);
}

void ServeLobbyOnce() {
    static bool tried = false;
    if (tried) return;
    tried = true;
    const char* text = std::getenv("MKW100_NETPLAY_LOBBY_SERVE");
    if (!text || !text[0]) return;
    const int port = std::atoi(text);
    const char* keys = std::getenv("MKW100_NETPLAY_FRIEND_KEYS");  // where it keeps friend code owners
    if (keys && keys[0]) NetplayLobby::SetFriendKeysFile(keys);
    NetplayLobby::Serve(uint16_t(port > 0 && port < 65536 ? port : NetplayLobby::kDefaultPort), RoomPort());
}

uint32_t CurrentSub(uint32_t controller) {
    const uint32_t index = Memory::Read32(controller + kControllerCurrentSub);
    return controller + kControllerSubs + (index & 1) * kSubSize;
}

// A member left the group: what the stock ConnectionClosedCallback does for its aid.
void PlayerLeft(CpuContext* ctx, uint32_t controller, uint8_t aid) {
    RT_LOGF("netplay", "wfc: aid %u left the room\n", aid);
    ctx->gpr[3] = controller;
    ctx->gpr[4] = aid;
    MKW_GUEST_NEXT(80658990)(ctx);  // RKNet::Controller::ProcessPlayerDisconnect(controller, aid)
    ctx->gpr[3] = Memory::Read32(kUserHandler);
    ctx->gpr[4] = aid;
    if (GuestRam(ctx->gpr[3])) MKW_GUEST_NEXT(80662B00)(ctx);  // RKNet::USERHandler::ProcessPlayerDisconnect
    ctx->gpr[3] = Memory::Read32(kRh1Handler);
    ctx->gpr[4] = aid;
    if (GuestRam(ctx->gpr[3])) MKW_GUEST_NEXT(8066410C)(ctx);  // RKNet::RH1Handler::Reset(handler, aid)
    const uint32_t mask = Memory::Read32(kAidMask);
    if (GuestRam(mask)) Memory::Write32(mask + 4, Memory::Read32(mask + 4) & ~(1u << aid));
}

// UpdateSubsAndVR, from the lobby's group.
void UpdateSub(uint32_t controller) {
    const uint32_t sub = CurrentSub(controller);
    const NetplayLobby::Group& group = NetplayLobby::Current();
    Memory::Write8(sub + kSubSuspended, NetplayLobby::Suspended() && !g_watchedRoomPage ? 1 : 0);
    if (group.id == 0 || group.aids == 0) {
        Memory::Write32(sub + kSubConnectionCount, 0);
        Memory::Write32(sub + kSubPlayerCount, 0);
        Memory::Write32(sub + kSubAvailableAids, 0);
        Memory::Write32(sub + kSubDirectAids, 0);
        Memory::Write32(sub + kSubGroupId, 0);
        Memory::Write8(sub + kSubLocalAid, NetplayLobby::kNoAid);
        Memory::Write8(sub + kSubHostAid, NetplayLobby::kNoAid);
        for (uint32_t i = 0; i < NetplayLobby::kMaxAids * 4; ++i) Memory::Write8(sub + kSubUserData + i, 0);
        return;
    }
    uint32_t connections = 0, players = 0;
    for (uint32_t aid = 0; aid < NetplayLobby::kMaxAids; ++aid) {
        const bool here = (group.aids >> aid) & 1;
        uint8_t atConsole = 0;
        if (here) {
            ++connections;
            atConsole = aid == group.myAid ? Memory::Read8(sub + kSubLocalPlayers) : group.players[aid];
            players += atConsole;
        }
        Memory::Write8(sub + kSubUserData + aid * 4, atConsole);
        for (uint32_t i = 1; i < 4; ++i) Memory::Write8(sub + kSubUserData + aid * 4 + i, 0);
    }
    Memory::Write32(sub + kSubConnectionCount, connections);
    // The live view's "You will join the next race. Estimated no. players: N" (BMG 1338, 1339 in
    // battle; 0x807EFADC, outside the region map, so not wrapped) shows this playerCount: a watcher
    // gets the room's own count past 12, not the 12-aid view's (only the live view reads it then).
    if (Netplay::Watching() && group.totalPlayers > players) {
        static uint32_t logged = 0;
        if (logged != group.totalPlayers) {
            logged = group.totalPlayers;
            RT_LOGF("netplay", "wfc: watching: the room's %u players in the live view's estimate (the 12-aid view has %u)\n",
                    group.totalPlayers, players);
        }
        players = group.totalPlayers;
    }
    Memory::Write32(sub + kSubPlayerCount, players);
    Memory::Write32(sub + kSubAvailableAids, group.aids);
    Memory::Write32(sub + kSubDirectAids, group.aids & ~(1u << group.myAid));
    Memory::Write32(sub + kSubGroupId, group.id);
    Memory::Write8(sub + kSubLocalAid, group.myAid);
    Memory::Write8(sub + kSubHostAid, group.hostAid);
}

void RoomPump(CpuContext* ctx) {
    const uint32_t controller = Controller();
    if (!controller) return;
    const uint32_t state = Memory::Read32(controller + kControllerState);
    const uint32_t roomType = Memory::Read32(controller + kControllerRoomType);
    const CpuContext saved = *ctx;
    if (state == kStateIdle && roomType >= 1 && roomType <= kRoomTypeFriendJoin) {
        // ConnectToAnybodyAsync (1-4), DWC_SetupGameServer (5, StartRoom: a friend room this game
        // hosts), DWC_ConnectToGameServerByGroupID (6, JoinRoom: the friend's room, its group id from
        // the friend's status): the lobby's search.
        Memory::Write8(controller + kControllerLastSendAid, 0xFF);
        // The search's start time (the sub's first 8 bytes): RH1Handler::Update has the host close
        // the room (action 2, suspend matching) 40 s after it, or at 6 players.
        OS__GetTime_HLE(ctx);  // OSGetTime -> r3:r4
        const uint32_t sub = CurrentSub(controller);
        Memory::Write32(sub + 0, ctx->gpr[3]);
        Memory::Write32(sub + 4, ctx->gpr[4]);
        *ctx = saved;
        uint16_t port = 0;
        const std::string host = LobbyHost(port);
        const uint8_t localPlayers = Memory::Read8(CurrentSub(controller) + kSubLocalPlayers);
        uint32_t group = 0;
        if (roomType == kRoomTypeFriendJoin) {
            const uint32_t friendIndex = Memory::Read32(CurrentSub(controller) + kSubFriendIndex);
            group = friendIndex < 30 ? Memory::Read32(controller + kFriendStatusTable + friendIndex * 12) : 0;
            RT_LOGF("netplay", "wfc: joining friend %u's room %u\n", friendIndex, group);
        }
        NetplayLobby::SetVr(Netplay::OwnVr());
        NetplayLobby::Search(host, port, NetplayLobby::Mode(roomType),  // VS and battle groups apart
                             localPlayers, Netplay::BuildHash(), Netplay::PackHash(), Netplay::PlayerName(), group);
        g_lastAids = 0;
        g_lastGroup = 0;
        Memory::Write32(controller + kControllerState, kStateRoom);
        RT_LOGF("netplay", "wfc: room type %u: searching through the lobby\n", roomType);
        return;
    }
    if (state == kStateShutdown && NetplayLobby::Active()) {
        // The game logged out (a results page's Quit after a room race): out of the lobby's room too.
        RT_LOGF("netplay", "wfc: logged out; leaving the lobby's room\n");
        NetplayLobby::Leave();
        return;
    }
    if (state == kStateRoom && NetplayLobby::TakeRefusal()) {
        // A friend room that is gone, closed or full: as DWC's failed connect, the controller goes
        // back to idle with a light error (RKNet::Controller::SetError 0x80656920, type 3: the
        // waiting page shows its message, no disconnect).
        Memory::Write32(controller + kControllerState, kStateIdle);
        Memory::Write32(controller + kControllerRoomType, 0);
        ctx->gpr[3] = controller;
        ctx->gpr[4] = 3;
        ctx->gpr[5] = 0;
        MKW_GUEST_FUNC(80656920)(ctx);
        *ctx = saved;
        RT_LOGF("netplay", "wfc: the friend room can't be joined; back to the friend pages\n");
        return;
    }
    if (state != kStateRoom || !NetplayLobby::Active()) return;
    switch (Memory::Read32(controller + kControllerAction)) {
    case 1:  // leave the room
        NetplayLobby::Leave();
        Memory::Write8(controller + 0x25E9, 2);
        Memory::Write8(controller + 0x25EA, 0);
        Memory::Write8(controller + 0x25EB, 0);
        Memory::Write8(controller + 0x25E8, 0xFF);
        ctx->gpr[3] = controller;
        MKW_GUEST_NEXT(80658D3C)(ctx);  // RKNet::Controller::InitSubs
        Memory::Write32(controller + kControllerState, kStateIdle);
        Memory::Write32(controller + kControllerRoomType, 0);
        Memory::Write32(controller + kControllerAction, 0);
        *ctx = saved;
        {
            uint32_t section = 0, page = 0;
            Where(section, page);
            const auto shown = g_voteWaitShown;
            if (shown != std::chrono::steady_clock::time_point{}) {
                RT_LOGF("netplay", "wfc: left the room (the game asked: section 0x%X, page 0x%X, %.0f s after the vote's waiting page showed)\n",
                        section, page, std::chrono::duration<double>(std::chrono::steady_clock::now() - shown).count());
            } else {
                RT_LOGF("netplay", "wfc: left the room (the game asked: section 0x%X, page 0x%X)\n", section, page);
            }
        }
        return;
    case 2:
        // The stock host closes the room 40 s after its search; while a room race runs it stays open
        // for newcomers (RaceRoomFrame), who join at the next vote. On a friend room's page between
        // GPs it is the host's Start: the room closes (the page waits for that; f5-a: left the room).
        if (g_onRoomPage) g_roomPageStarted = true;
        if (!g_openForNewcomers || g_onRoomPage) NetplayLobby::Suspend(true);
        Memory::Write32(controller + kControllerAction, 0);
        break;
    case 3:
        NetplayLobby::Suspend(false);
        Memory::Write32(controller + kControllerAction, 0);
        break;
    default:
        break;
    }
    static std::vector<NetplayLobby::Packet> received;
    received.clear();
    NetplayLobby::SetVr(Netplay::OwnVr());  // after a Worldwide race too: the others' VR page shows it
    NetplayLobby::Poll(received);
    const NetplayLobby::Group& group = NetplayLobby::Current();
    if (group.id != g_lastGroup || group.aids != g_lastAids) {
        if (group.id == g_lastGroup) {
            for (uint8_t aid = 0; aid < NetplayLobby::kMaxAids; ++aid)
                if (((g_lastAids >> aid) & 1) && !((group.aids >> aid) & 1)) PlayerLeft(ctx, controller, aid);
        }
        RT_LOGF("netplay", "wfc: room group %u: aid %u of aids 0x%03X (host aid %u)\n", group.id, group.myAid,
                unsigned(group.aids), group.hostAid);
        g_lastGroup = group.id;
        g_lastAids = group.aids;
    }
    if (!received.empty() && !g_recvBuffer) {
        ctx->gpr[3] = controller;
        ctx->gpr[4] = kRecvBufferBytes;
        ctx->gpr[5] = 32;
        MKW_GUEST_NEXT(8065832C)(ctx);  // RKNet::Controller::Alloc(controller, size, align)
        g_recvBuffer = GuestRam(ctx->gpr[3]) ? ctx->gpr[3] : 0;
        if (!g_recvBuffer) RT_LOGF("netplay", "wfc: no guest buffer for received packets\n");
    }
    for (const auto& packet : received) {
        if (!g_recvBuffer || packet.bytes.empty() || packet.bytes.size() > kRecvBufferBytes) continue;
        if (!((group.aids >> packet.aid) & 1)) continue;
        for (size_t i = 0; i < packet.bytes.size(); ++i) Memory::Write8(g_recvBuffer + uint32_t(i), packet.bytes[i]);
        ctx->gpr[3] = packet.aid;
        ctx->gpr[4] = g_recvBuffer;
        ctx->gpr[5] = uint32_t(packet.bytes.size());
        MKW_GUEST_NEXT(806585F4)(ctx);  // RKNet::Controller::UserRecvCallback(aid, packet, size)
    }
    UpdateSub(controller);
    ctx->gpr[3] = controller;
    MKW_GUEST_NEXT(80657AB0)(ctx);  // RKNet::Controller::CombineSplitSendPackets
    ctx->gpr[3] = controller;
    MKW_GUEST_NEXT(80657E30)(ctx);  // RKNet::Controller::TrySendNextRACEPacket (DWC_SendUnreliable below)
    ctx->gpr[3] = Memory::Read32(kUserHandler);
    if (GuestRam(ctx->gpr[3])) MKW_GUEST_NEXT(806629C0)(ctx);  // RKNet::USERHandler::Update
    *ctx = saved;
}

// ---- the room's races (step 4) ----
//
// Once the lobby's room closes (the host suspended matching), its games join the group's race room,
// which the lobby runs at its own address (netplay_lobby.cpp), the host's game for slot 0. In the vote
// section the host waits for the vote's course and for every member of the lobby's room to be in the
// race room, then starts the race (Netplay::WfcRoomStart); every game races it from the vote section
// (netplay.cpp) and comes back to the vote after it. When the host leaves, the race room closes and
// the lobby opens a new one on another port for the group's next host: the games join that one.
uint32_t FriendRoomRacers(uint32_t players) {
    const uint32_t wanted = uint32_t(std::max(LocalVs::DesiredCount(), 2));
    return std::clamp<uint32_t>(wanted, std::max<uint32_t>(players, 2), NetplayLobby::kMaxFriendPlayers);
}

bool OwnMii(CpuContext* ctx, std::array<uint8_t, NetplayLobby::kMiiBytes>& mii);
uint32_t CurrentLicense();

// This game's name in the room's race (the roster: the others' results show it, netplay.cpp): its
// licence Mii's name (RFL StoreData +2, 10 UTF-16BE characters) in UTF-8, cut to the roster's 15
// bytes, or --netplay-name when given (the default "Player" is not).
std::string RoomName(CpuContext* ctx) {
    const std::string given = Netplay::PlayerName();
    if (given != "Player") return given;
    static std::string name;
    static uint32_t forLicense = 0xFFFFFFFF;
    const uint32_t license = CurrentLicense();
    if (license != forLicense) {
        forLicense = license;
        name.clear();
        std::array<uint8_t, NetplayLobby::kMiiBytes> mii{};
        if (OwnMii(ctx, mii)) {
            for (uint32_t i = 0; i < 10; ++i) {
                const uint32_t c = uint32_t(mii[2 + 2 * i]) << 8 | mii[3 + 2 * i];
                if (c == 0) break;
                std::string utf8;
                if (c < 0x80) utf8 = char(c);
                else if (c < 0x800) utf8 = {char(0xC0 | c >> 6), char(0x80 | (c & 0x3F))};
                else utf8 = {char(0xE0 | c >> 12), char(0x80 | ((c >> 6) & 0x3F)), char(0x80 | (c & 0x3F))};
                if (name.size() + utf8.size() > NetplayWire::kNameBytes - 1) break;
                name += utf8;
            }
        }
        RT_LOGF("netplay", "wfc: this game's name in the room: \"%s\"\n", name.empty() ? given.c_str() : name.c_str());
    }
    return name.empty() ? given : name;
}

// The cover over a friend room newcomer back from watching (Netplay::JoiningCover) goes once its
// character page (0x6B) or the vote shows, it left the friend room's pages once there (not the
// watched race's sections, which come first), or after 20 s.
void JoiningCoverFrame(uint32_t section) {
    static std::chrono::steady_clock::time_point since{};
    static bool sawRoomPages = false;
    if (!Netplay::JoiningCover()) {
        since = {};
        sawRoomPages = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (since == std::chrono::steady_clock::time_point{}) since = now;
    const uint32_t top = TopPage();
    const uint32_t topId = top ? Memory::Read32(top + kPageId) : 0;
    const bool racerPage = topId >= 0x6B && topId <= 0x6D;
    const bool vote = section >= kSectionFriendVote && section <= kSectionFriendVote + kFriendModeCoin;
    const bool roomPages = section == kSectionFriendRoomPage || section == kSectionWifi;
    sawRoomPages = sawRoomPages || roomPages;
    const bool late = now - since > std::chrono::seconds(20);
    if (racerPage || vote || (sawRoomPages && !roomPages) || late) {
        if (late) RT_LOGF("netplay", "wfc: the newcomer's character page took more than 20 s (section 0x%02X, page 0x%02X)\n", section, topId);
        Netplay::SetJoiningCover(false);
    }
}

void RaceRoomFrame(CpuContext* ctx, uint32_t section) {
    JoiningCoverFrame(section);
    static bool linked = false, started = false, sawUndecided = false;
    static uint32_t linkedGroup = 0, linkedPort = 0, lastSection = 0, sentRacer = 0xFFFF;
    const NetplayLobby::Group& group = NetplayLobby::Current();
    if (linked && (!NetplayLobby::Active() || group.id != linkedGroup)) {
        RT_LOGF("netplay", "wfc: the lobby's room is gone; leaving the race room\n");
        Netplay::PanelLeave();
        linked = false;
        sentRacer = 0xFFFF;
    }
    if (linked && group.hostRoomPort != 0 && group.hostRoomPort != linkedPort) {
        RT_LOGF("netplay", "wfc: the race room moved to port %u (a new host); joining it\n", unsigned(group.hostRoomPort));
        linked = false;
        started = false;
        sentRacer = 0xFFFF;
    }
    if (!NetplayLobby::Active() || group.id == 0) return;
    // A friend room (room type 5 or 6): its own vote section, up to 100 players, the host's racer count.
    const uint32_t controller = Controller();
    const uint32_t roomType = controller ? Memory::Read32(controller + kControllerRoomType) : 0;
    const bool friendRoom = roomType == kRoomTypeFriendHost || roomType == kRoomTypeFriendJoin;
    // Its mode, as the host's Start chose it: the stock pages go to that mode's vote section (0x60 VS,
    // 0x61 team VS, 0x62 balloon, 0x63 coin).
    const bool inFriendVote = friendRoom && section >= kSectionFriendVote && section <= kSectionFriendVote + kFriendModeCoin;
    if (inFriendVote && linked) Netplay::SetWfcFriendMode(section - kSectionFriendVote);
    const uint32_t friendMode = inFriendVote ? section - kSectionFriendVote : Netplay::WfcFriendMode();
    const uint32_t voteSection = friendRoom ? kSectionFriendVote + friendMode : kSectionWfcVote;
    // The whole group, past this game's view of it (12 players at most; netplay_lobby.cpp).
    const uint32_t members = group.totalMembers;
    // A newcomer to a friend room that joined during a race waits on the room page; the host's Start
    // (its ROOM packet) is long gone, so when the room closes for the next vote the newcomer's page
    // gets that Start as if from the host: the ROOM packet "start" (VS) in ROOMHandler's received
    // packet of the host's aid (+0x38 + aid * 4), every frame until the page leaves (after 3 s, so a
    // real Start, which closes the room too, goes first). Changing the section straight to the vote
    // instead crashed in the vote's driver models (f5-b): the page's own way sets them up. The room
    // page section after a GP (0x56) too: a newcomer that watched a race comes back there.
    static uint32_t closedFrames = 0;
    const uint32_t top = TopPage();
    const bool waiting = friendRoom && !linked && members >= 2 && group.myAid != group.hostAid &&
                         (section == kSectionWifi || section == kSectionFriendRoomPage) && top &&
                         Memory::Read32(top + kPageId) == kPageFriendRoom && NetplayLobby::Suspended();
    // A newcomer that watched a friend room's race comes back to the room page section (0x56; it has
    // no racer yet for the vote). Its first page, FriendRoomWaiting (0x9B, AfterControlUpdate
    // 0x805DD7C4), waits there while the sub says the room is suspended (+0x53, the room at its vote:
    // it asks to resume matching), and the room's vote waited for this newcomer until the room broke
    // up (watch-fr-i). Until the room page shows, its sub says open: the page goes on to the room page,
    // where the room's Start comes as for any newcomer (above), then the racer pages and the vote.
    {
        static bool roomPageSeen = false;
        const uint32_t topId = top ? Memory::Read32(top + kPageId) : 0;
        if (section != kSectionFriendRoomPage || linked || !friendRoom) roomPageSeen = false;
        else if (topId == kPageFriendRoomManager || topId == kPageFriendRoom) roomPageSeen = true;
        const bool hold = friendRoom && !linked && section == kSectionFriendRoomPage && !roomPageSeen;
        if (hold && !g_watchedRoomPage) RT_LOGF("netplay", "wfc: back from watching: the room page's wait lets this newcomer on\n");
        g_watchedRoomPage = hold;
    }
    closedFrames = waiting ? closedFrames + 1 : 0;
    const uint32_t roomHandler = Memory::Read32(kRoomHandler);
    // A newcomer back from watching gets it at once: its room is at the vote the watched race went
    // on to, so no real Start can come (behind the cover, netplay.cpp's JoiningCover).
    const uint32_t startAfter = Netplay::JoiningCover() ? 1 : 180;
    if (closedFrames >= startAfter && group.hostAid < NetplayLobby::kMaxAids && GuestRam(roomHandler)) {
        if (closedFrames == startAfter) RT_LOGF("netplay", "wfc: the friend room went on to its vote without this newcomer; its page gets the Start%s\n",
                                                startAfter == 1 ? " (back from watching: at once)" : "");
        // The mode as far as this game knows it (VS for a first-time newcomer: the race's own
        // settings come with the host's Start anyway, and its next vote is the right one).
        Memory::Write32(roomHandler + kRoomRecvPackets + group.hostAid * 4, 1u << 24 | (Netplay::WfcFriendMode() & 0xFF) << 8 | 0x7Fu);
    }
    // A newcomer waiting on its search page (or a friend room's page) while the room races watches the
    // race (Netplay::WfcWatch; MKW100_NETPLAY_NO_WATCH=1: not; MKW100_NETPLAY_FRIEND_WATCH=0: not in
    // friend rooms), after 5 s there so the globe shows the room's bubbles (their animation waits for
    // a full room, which a racing room's few players never make: play-test 17.12). The live view's
    // waiting page then covers the catch-up. The race room refuses while no race runs, or once it is
    // too far along (MKW100_NETPLAY_WATCH_LATEST), so it asks again every few seconds. A friend room's
    // watcher comes back to its room page after the race (see above).
    {
        static const bool noWatch = std::getenv("MKW100_NETPLAY_NO_WATCH") != nullptr;
        static const bool friendWatch = [] {
            const char* text = std::getenv("MKW100_NETPLAY_FRIEND_WATCH");
            return !text || text[0] != '0';
        }();
        static std::chrono::steady_clock::time_point onPageSince{}, lastAsk{};
        const uint32_t topId = top ? Memory::Read32(top + kPageId) : 0;
        const bool onPage = section == kSectionWifi && (topId == kPageGlobeSearch || (friendRoom && friendWatch && topId == kPageFriendRoom));
        const auto now = std::chrono::steady_clock::now();
        if (!onPage) onPageSince = {};
        else if (onPageSince == std::chrono::steady_clock::time_point{}) onPageSince = now;
        if (!noWatch && onPage && !linked && members >= 2 && group.myAid != group.hostAid && !NetplayLobby::Suspended() &&
            !group.hostAddress.empty() && group.hostRoomPort != 0 && !Netplay::PanelSnapshot().inRoom &&
            now - onPageSince > std::chrono::seconds(5) && now - lastAsk > std::chrono::seconds(5)) {
            lastAsk = now;
            Netplay::WfcWatch(group.hostAddress + ":" + std::to_string(group.hostRoomPort), RoomName(ctx), friendRoom);
        }
    }
    const uint32_t handler = Memory::Read32(kSelectHandler);
    // This game's course vote, for the games whose view has no room for it (their vote pages count
    // the whole room's votes; see "Players past 12 on the vote page").
    {
        const uint8_t vote = section == voteSection && GuestRam(handler) ? Memory::Read8(handler + kSelectOwnVote) : kSelectNoVote;
        NetplayLobby::SetVote(vote != kSelectNoVote, int8_t(vote));
    }
    if (!linked && members >= 2 && NetplayLobby::Suspended() && GuestRam(handler)) {
        Netplay::PanelPlayer player;
        player.name = RoomName(ctx);
        player.character = Memory::Read8(handler + kSelectOwnCharacter);
        player.vehicle = Memory::Read8(handler + kSelectOwnVehicle);
        if (group.hostAddress.empty() || group.hostRoomPort == 0) return;
        const std::string address = group.hostAddress + ":" + std::to_string(group.hostRoomPort);
        const bool host = group.myAid == group.hostAid;
        RT_LOGF("netplay", "wfc: the room closed with %u games; joining its race room at %s%s\n", members, address.c_str(),
                host ? " as its host" : "");
        Netplay::WfcRoomJoin(address, player, host, friendRoom);
        linked = true;
        linkedGroup = group.id;
        linkedPort = group.hostRoomPort;
    }
    // The racer: the vote page puts this game's choice in SELECTHandler's send packet as it opens
    // (Pages::Vote::BeforeEntranceAnimations -> SetPlayerData); before that the packet holds none
    // (play-test ww-play-b raced the default racers). Each new choice goes to the race room.
    if (linked && section == voteSection && GuestRam(handler)) {
        const uint32_t character = Memory::Read8(handler + kSelectOwnCharacter);
        const uint32_t vehicle = Memory::Read8(handler + kSelectOwnVehicle);
        const uint32_t racer = character << 8 | vehicle;
        if (character <= 0x2F && vehicle <= 0x23 && racer != sentRacer) {
            sentRacer = racer;
            Netplay::PanelPlayer player;
            player.name = RoomName(ctx);
            player.character = character;
            player.vehicle = vehicle;
            RT_LOGF("netplay", "wfc: racing as character 0x%02X, vehicle 0x%02X\n", character, vehicle);
            Netplay::PanelSetPlayer(player);
        }
    }
    // Newcomers between races: while a room race runs (from its start to its results' end) the host
    // reopens the lobby's room, as the stock host reopens matching once a race starts. A newcomer
    // waits on its search page; when the race is over the host closes the room again, the newcomer's
    // search page sees it closed and goes to the vote with everyone, and joins the race room (open by
    // then), so the host's start waits for it.
    // A friend room is open on its room page too, between GPs, until the host's Start.
    g_onRoomPage = linked && group.myAid == group.hostAid && friendRoom && section == kSectionFriendRoomPage;
    if (!g_onRoomPage) g_roomPageStarted = false;
    const bool open = linked && group.myAid == group.hostAid &&
                      (Netplay::MenuRace() || (g_onRoomPage && !g_roomPageStarted)) &&
                      group.totalPlayers < (friendRoom ? NetplayLobby::kMaxFriendPlayers : NetplayLobby::kMaxGroupPlayers);
    if (open != g_openForNewcomers) {
        g_openForNewcomers = open;
        NetplayLobby::Suspend(!open);
        RT_LOGF("netplay", "wfc: %s\n", open ? "the race is on; the room takes newcomers for the next race"
                                             : "the room takes no newcomers (vote)");
    }
    if (section != lastSection) {
        lastSection = section;
        started = false;
        sawUndecided = false;
    }
    if (!linked || section != voteSection || group.myAid != group.hostAid || started || !GuestRam(handler)) return;
    // The course of this vote: a course still decided from the last one is not it.
    const int8_t course = int8_t(Memory::Read8(handler + kSelectCourse));
    static std::chrono::steady_clock::time_point decidedAt;
    if (course < 0) {
        sawUndecided = true;
        decidedAt = {};
    }
    if (course < 0 || !sawUndecided) return;
    // The roulette plays out first: the race starts once the host's vote page asks for the race
    // (Netplay::WfcVoteDone), or 20 s after the course was decided if it never does.
    const auto now = std::chrono::steady_clock::now();
    if (decidedAt == std::chrono::steady_clock::time_point{}) decidedAt = now;
    if (!Netplay::WfcVoteDone() && now - decidedAt < std::chrono::seconds(20)) return;
    const Netplay::PanelState room = Netplay::PanelSnapshot();
    // Every player of the lobby's room in the race room (its slots: a game's, or a test tool's many).
    if (!room.welcomed || !room.roomOpen || room.starting || Netplay::WfcRoomMembers() < group.totalPlayers) return;
    started = true;
    // Worldwide: 24 racers. A friend room: the host's Racers setting (the VS rules page's row, or F10 >
    // Race), 2-100 and never fewer than the room's players; CPUs fill the rest.
    const uint32_t racers = friendRoom ? FriendRoomRacers(group.totalPlayers) : Netplay::kWorldwideRacers;
    // A friend room races GPs: kWfcGpRaces races whose points add up, then the room page. Worldwide:
    // every race on its own (VR).
    static uint32_t gpRaces = 0, gpGroup = 0, gpLength = Netplay::kWfcGpRaces;
    if (group.id != gpGroup) {
        gpGroup = group.id;
        gpRaces = 0;
    }
    // Each GP takes the host's setting at its start (F10 > Online: changing it during a GP counts
    // from the next).
    if (gpRaces % gpLength == 0) {
        gpLength = Netplay::GpRacesSetting();
        gpRaces = 0;
    }
    const int series = friendRoom ? int(gpRaces++ % gpLength) : 0;
    // A friend room's battle (its Start's Balloon or Coin): the room's race is that battle, on the
    // vote's arena (red and blue teams, as every MKW100 battle).
    const uint32_t battle = !friendRoom ? 0 : friendMode == kFriendModeBalloon ? 1 : friendMode == kFriendModeCoin ? 2 : 0;
    // Team VS: the room's race in the game's own red/blue team mode.
    const bool teams = friendRoom && friendMode == kFriendModeTeamVs;
    RT_LOGF("netplay", "wfc: the vote chose course 0x%02X; starting the room's %s (%u racers%s)\n", unsigned(course),
            battle == 2 ? "coin battle" : battle ? "balloon battle" : teams ? "team VS race" : "race", racers,
            friendRoom ? (", GP race " + std::to_string(series + 1) + " of " + std::to_string(gpLength)).c_str() : "");
    // DIAG MKW100_NETPLAY_TEST_COURSE=<id>: the host's test game races that course whatever the vote
    // chose (the vote pages still show theirs): a course-dependent fault, every run.
    static const long testCourse = [] { const char* t = std::getenv("MKW100_NETPLAY_TEST_COURSE"); return t && t[0] ? std::strtol(t, nullptr, 0) : -1L; }();
    const uint32_t raced = testCourse >= 0 ? uint32_t(testCourse) : uint32_t(course);
    if (raced != uint32_t(course)) RT_LOGF("netplay", "wfc test: course 0x%02X instead\n", raced);
    Netplay::WfcRoomStart(raced, racers, series, battle, teams, friendRoom ? gpLength : 0);
}

// ---- The friend room host's racer count, on the room page ----
// Pages::FriendRoom (page 0x9D) has a help bar at the bottom, a CtrlMenuInstructionText at +0xC40,
// which the page fills as its buttons are selected (OnActivate, OnButtonSelect 0x805D92A0: BMG 4370,
// 4372, 4374, ...; CtrlMenuInstructionText::SetMessage 0x807E9A38). For the friend room's host it
// shows the racer count instead ("Racers: 24 (L / R)"), and the L/R shoulder buttons change it (the
// D-pad moves through the page's buttons; play-test 09.12) (held, it
// repeats), from the room's players (at least 2) to 100: LocalVs::SetDesiredCount, the setting the
// VS rules page's Racers row and F10 > Race edit too, which the host's Start takes
// (FriendRoomRacers). The page's roster has 12 places (this game's view of the room, see
// netplay_lobby.cpp); a room of more players shows its whole count there too, for every game
// ("Players: 37   Racers: 40  (L / R)" for the host, "Players: 37" else; the bubbles show 12, a
// second row 12 more, and past 24 that row takes turns).
constexpr uint32_t kFriendRoomHelp = 0xC40;
constexpr uint32_t kRoomPageStockHelp = 4370;  // the page's first help text (OnActivate)
constexpr uint32_t kRacersLabelSlot = 31;     // CustomMessages::LabelBmg
constexpr uint32_t kRacersLabelFont = 4372;   // the Start button's help: a message the help bar reads
std::string g_roomHelpShown;  // the text this game's help bar shows ("": the stock text). Game thread.
uint32_t g_roomHeld = 0;       // frames L/R has been held
int g_roomDirectionBefore = 0;
std::atomic<int> g_padDirection{0};  // L (-1) or R (1) held at the last pad read (Netplay::NoteMenuShoulders)
// Test (MKW100_NETPLAY_WFC_TEST_RACERS=N, N presses of R, -N of L, before the test's Start).
int g_testRacersPresses = 0;
bool g_testRacersRead = false;
int g_testPadDirection = 0;    // pad 0 holds R (1) or L (-1) this frame
uint32_t g_testPadFrames = 0;

bool InFriendRoom() {
    const uint32_t controller = Controller();
    const uint32_t roomType = controller ? Memory::Read32(controller + kControllerRoomType) : 0;
    if (roomType != kRoomTypeFriendHost && roomType != kRoomTypeFriendJoin) return false;
    return NetplayLobby::Active() && NetplayLobby::Current().id != 0;
}

bool FriendRoomHost() {
    const NetplayLobby::Group& group = NetplayLobby::Current();
    return InFriendRoom() && group.myAid == group.hostAid;
}

uint32_t RoomRacers() {
    return FriendRoomRacers(NetplayLobby::Current().totalPlayers);
}

// This game's help bar text on the room page: "" keeps the stock text.
std::string RoomHelpText() {
    if (!InFriendRoom()) return "";
    const uint32_t players = NetplayLobby::Current().totalPlayers;
    const bool past12 = players > NetplayLobby::kMaxAids;
    if (FriendRoomHost()) {
        const std::string racers = "Racers: " + std::to_string(RoomRacers()) + "  (L / R)   GP: " +
                                   std::to_string(Netplay::GpRacesSetting()) + " races";
        return past12 ? "Players: " + std::to_string(players) + "   " + racers : racers;
    }
    return past12 ? "Players: " + std::to_string(players) : "";
}

// The room page of the current section (pages are made with their section), or 0.
uint32_t FriendRoomPage() {
    const uint32_t sectionMgr = Memory::Read32(kSectionMgr);
    const uint32_t section = GuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
    const uint32_t page = GuestRam(section) ? Memory::Read32(section + 0x8 + kPageFriendRoom * 4) : 0;
    return GuestRam(page) ? page : 0;
}

bool RoomRacersTestDone() {
    if (!g_testRacersRead) {
        g_testRacersRead = true;
        const char* text = std::getenv("MKW100_NETPLAY_WFC_TEST_RACERS");
        g_testRacersPresses = text ? std::atoi(text) : 0;
    }
    return g_testRacersPresses == 0 && g_testPadDirection == 0;
}

// The room page, every frame: the host's L/R, and the help bar when its text changed.
void RoomHelpRefresh(CpuContext* ctx, uint32_t page, uint32_t bmg) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = page + kFriendRoomHelp;
    ctx->gpr[4] = bmg;  // the hook below puts this game's text in, if it has one
    ctx->gpr[5] = 0;
    InvokeIndirectCpu(0x807E9A38, ctx);
    *ctx = saved;
}

void RoomRacersFrame(CpuContext* ctx, uint32_t page) {
    if (!FriendRoomHost()) {
        g_roomHeld = 0;
        const std::string text = RoomHelpText();
        if (text != g_roomHelpShown) RoomHelpRefresh(ctx, page, text.empty() ? kRoomPageStockHelp : kRacersLabelFont);
        return;
    }
    // The test presses like a player: 8 frames down, 8 up.
    RoomRacersTestDone();
    if (g_testRacersPresses != 0 || g_testPadDirection != 0) {
        if (++g_testPadFrames >= 8) {
            g_testPadFrames = 0;
            if (g_testPadDirection != 0) {
                g_testPadDirection = 0;
            } else {
                g_testPadDirection = g_testRacersPresses > 0 ? 1 : -1;
                g_testRacersPresses -= g_testPadDirection;
            }
        }
    }
    // The pad as the menus get it (pad.cpp: every GameCube port after the bindings, so a PC
    // controller too): the section's controller holder for player 0 is not set up in the online
    // pages (GetControllerHolder(0) gives 0, and the input manager's first holder showed no actions
    // for a held Right: f9-c, f9-f), so the room page reads L/R itself.
    int step = 0;
    {
        const int direction = g_padDirection.load();
        const bool held = direction != 0;
        g_roomHeld = held ? g_roomHeld + 1 : 0;
        const bool pressed = held && direction != g_roomDirectionBefore;
        g_roomDirectionBefore = direction;
        if (pressed || (g_roomHeld > 18 && g_roomHeld % 3 == 0)) step = direction;
    }
    uint32_t racers = RoomRacers();
    if (step != 0) {
        const uint32_t players = NetplayLobby::Current().totalPlayers;
        const int lowest = int(std::max<uint32_t>(players, 2));
        const int highest = std::min<int>(int(NetplayLobby::kMaxFriendPlayers), LocalVs::MaxRacers());
        const int next = std::clamp(int(racers) + step, lowest, std::max(lowest, highest));
        if (next != int(racers)) {
            LocalVs::SetDesiredCount(next);
            racers = RoomRacers();
            RT_LOGF("netplay", "wfc: the friend room's racers: %u (the host's %s)\n", racers, step > 0 ? "R" : "L");
        }
    }
    if (RoomHelpText() != g_roomHelpShown) RoomHelpRefresh(ctx, page, kRacersLabelFont);
}

// ---- The friend room's second row of Mii bubbles (players 13-24) ----
// Pages::FriendRoomManager (page 0x9C) has 24 bubbles (FriendMatchingPlayer, 0x1A0 each at +0x1C8):
// one for each console's player and one for its guest, index aid * 2 + guest, each showing its
// MiiGroup's (+0x2A44) Mii of that index. Its AfterControlUpdate (0x805DA140) keeps a 12-entry list
// of the bubbles shown (+0x2ADC, count +0x2AE8), in one row: the bubble's x is 50 * (index - (n -
// 1) / 2) of the n shown, at y 140 (FriendMatchingPlayer::Join 0x805D987C places it and plays its
// join animation, SetTarget 0x805D9994 slides it, Leave 0x805D99F8; OnUpdate 0x805D9700 slides x and
// puts y back every frame). Online games have no guests, so the page never uses the 12 guest
// bubbles: here they show the room's players past this game's view (NetplayLobby::Others, each
// one's Mii from its game through the lobby), in a second row below the first. The manager's own
// list and its count stay as they are.
//
// Past 24 the second row takes turns (OthersTurns, below); each turn's bubbles join again (their
// join animation).
constexpr uint32_t kRoomMgrBubbles = 0x1C8, kBubbleSize = 0x1A0, kRoomMgrMiiGroup = 0x2A44;
constexpr uint32_t kMiiGroupCount = 0x28;  // MiiGroup: miiCount
constexpr uint32_t kBubbleIndex = 0x190, kBubblePane = 0x194;  // FriendMatchingPlayer: id * 2 + guest; all_null
constexpr uint32_t kPaneY = 0x30;                                 // lyt::Pane: translation y
constexpr float kSecondRowY = 80.0f;                              // the first row is at 140
// Past 24 (a friend room holds up to 100; Others has 12) a page's 12 places for the others take
// turns: every 3 s they show the next 12 of the players past this game's view, which the game asks
// the lobby for half a second before (NetplayLobby::AskOthers), then the first 12 again. An older
// lobby answers no question: the places keep the first 12. For the friend room's second row of
// bubbles and the VR page's rows past 12.
constexpr uint32_t kOthersTurnFrames = 180, kOthersAskFrames = 30;  // a turn; asked this long before it
struct OthersTurns {
    uint32_t turn = 0;    // which 12 show (0: Others, n: from n * 12 on)
    uint32_t frames = 0;  // into this turn
    bool asked = false;   // the next turn's 12, from the lobby
    std::vector<NetplayLobby::Other> turnOthers;  // turn > 0: its 12, as the lobby sent them
    uint32_t turnsLogged = 0, pastLogged = 0;     // the log names the first few turns of each room size

    uint32_t First() const { return turn * NetplayLobby::kMaxOthers; }
    // This frame's 12 (active: the page shows the others); turned: a turn starts this frame.
    const std::vector<NetplayLobby::Other>& Frame(bool active, const char* what, bool& turned) {
        turned = false;
        const uint32_t past = active ? uint32_t(NetplayLobby::Others().size() + NetplayLobby::Beyond().size()) : 0;
        const uint32_t turns = past > NetplayLobby::kMaxOthers ? (past + NetplayLobby::kMaxOthers - 1) / NetplayLobby::kMaxOthers : 1;
        if (past != pastLogged) {
            pastLogged = past;
            turnsLogged = 0;
        }
        if (turns > 1) {
            const uint32_t next = (turn + 1) % turns;
            ++frames;
            if (next != 0 && !asked && frames >= kOthersTurnFrames - kOthersAskFrames) {
                NetplayLobby::AskOthers(next * NetplayLobby::kMaxOthers);
                asked = true;
            }
            if (frames >= kOthersTurnFrames) {
                const NetplayLobby::OthersPage& page = NetplayLobby::LastOthersPage();
                const bool ready =
                    next == 0 || (page.received && page.first == next * NetplayLobby::kMaxOthers && !page.others.empty());
                const uint32_t to = ready ? next : 0;
                if (to != 0) turnOthers = page.others;
                turned = to != turn || to != 0;
                if (turned && turnsLogged < 4) {
                    ++turnsLogged;
                    const uint32_t from = to * NetplayLobby::kMaxOthers;
                    const size_t n = to != 0 ? turnOthers.size() : std::min<size_t>(NetplayLobby::Others().size(), NetplayLobby::kMaxOthers);
                    RT_LOGF("netplay", "wfc: %s: players %u-%u of the %u past this game's view%s\n", what, from + 1,
                            unsigned(from + n), past, next != 0 && !ready ? " (the lobby sent no more: back to the first)" : "");
                }
                turn = to;
                frames = 0;
                asked = false;
            }
        } else if (turn != 0) {
            turn = 0;
            frames = 0;
            asked = false;
            turned = true;
        }
        return turn != 0 ? turnOthers : NetplayLobby::Others();
    }
};
struct RoomOthers {
    uint32_t manager = 0;  // the page these bubbles are on (0: none shown)
    uint32_t count = 0;    // bubbles shown (others 0..count-1)
    std::array<std::array<uint8_t, NetplayLobby::kMiiBytes>, NetplayLobby::kMaxOthers> mii{};
    std::array<bool, NetplayLobby::kMaxOthers> hasMii{};
    OthersTurns turns;  // past 24
};
RoomOthers g_roomOthers;

uint32_t GuestBubble(uint32_t manager, uint32_t other) {
    return manager + kRoomMgrBubbles + (other * 2 + 1) * kBubbleSize;
}

// FriendMatchingPlayer::Join(bubble, index, count) or SetTarget(...), or Leave(bubble).
void CallBubble(CpuContext* ctx, uint32_t function, uint32_t bubble, uint32_t index = 0, uint32_t count = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = bubble;
    ctx->gpr[4] = index;
    ctx->gpr[5] = count;
    if (function == 0x805D987Cu) MKW_GUEST_FUNC(805D987C)(ctx);
    else if (function == 0x805D9994u) MKW_GUEST_FUNC(805D9994)(ctx);
    else MKW_GUEST_FUNC(805D99F8)(ctx);
    *ctx = saved;
}

// A Mii into MiiGroup `group` at `index`: MiiGroup::LoadMii(group, index, RFL::StoreData*)
// 0x805FA610, or LoadDefaultMii(group, index, from.defaultMii) 0x805FA748 when its game sent none.
void LoadMiiInto(CpuContext* ctx, uint32_t group, uint32_t index, const NetplayLobby::Other& from) {
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0xA0;
    const uint32_t data = ctx->gpr[1] + 0x20;
    for (uint32_t i = 0; i < NetplayLobby::kMiiBytes; ++i) Memory::Write8(data + i, from.mii[i]);
    ctx->gpr[3] = group;
    ctx->gpr[4] = index;
    if (from.hasMii) {
        ctx->gpr[5] = data;
        MKW_GUEST_FUNC(805FA610)(ctx);
    } else {
        ctx->gpr[5] = from.defaultMii;
        MKW_GUEST_FUNC(805FA748)(ctx);
    }
    *ctx = saved;
}

// The Mii of guest bubble `other` (the room page's MiiGroup, index other * 2 + 1).
void LoadOtherMii(CpuContext* ctx, uint32_t manager, uint32_t other, const NetplayLobby::Other& from) {
    LoadMiiInto(ctx, manager + kRoomMgrMiiGroup, other * 2 + 1, from);
}

// After the manager's AfterControlUpdate: the second row follows NetplayLobby::Others.
void RoomOthersFrame(CpuContext* ctx, uint32_t manager) {
    if (g_roomOthers.manager != manager) g_roomOthers = RoomOthers{manager};
    RoomOthers& shown = g_roomOthers;
    const bool inRoom = InFriendRoom();
    bool turned = false;
    const auto& others = shown.turns.Frame(inRoom, "the friend room's second row", turned);
    const uint32_t miiCount = Memory::Read32(manager + kRoomMgrMiiGroup + kMiiGroupCount);
    uint32_t want = inRoom ? uint32_t(std::min<size_t>(others.size(), NetplayLobby::kMaxOthers)) : 0;
    while (want > 0 && (want - 1) * 2 + 1 >= miiCount) --want;
    if (turned) {
        // A new turn: every bubble of the row joins again with its new Mii.
        for (uint32_t k = want; k < shown.count; ++k) CallBubble(ctx, 0x805D99F8u, GuestBubble(manager, k));
        for (uint32_t k = 0; k < want; ++k) {
            LoadOtherMii(ctx, manager, k, others[k]);
            shown.mii[k] = others[k].mii;
            shown.hasMii[k] = others[k].hasMii;
            CallBubble(ctx, 0x805D987Cu, GuestBubble(manager, k), k, want);
        }
        shown.count = want;
        return;
    }
    // Leaving: the last ones (the lobby's list keeps its order, so the row shrinks from its end).
    for (uint32_t k = want; k < shown.count; ++k) {
        CallBubble(ctx, 0x805D99F8u, GuestBubble(manager, k));
    }
    for (uint32_t k = 0; k < want; ++k) {
        const NetplayLobby::Other& other = others[k];
        const bool changed = k >= shown.count || shown.hasMii[k] != other.hasMii || shown.mii[k] != other.mii;
        if (!changed) continue;
        LoadOtherMii(ctx, manager, k, other);
        shown.mii[k] = other.mii;
        shown.hasMii[k] = other.hasMii;
        if (k >= shown.count) CallBubble(ctx, 0x805D987Cu, GuestBubble(manager, k), k, want);
    }
    if (want != shown.count) {
        for (uint32_t k = 0; k < std::min(want, shown.count); ++k) {
            CallBubble(ctx, 0x805D9994u, GuestBubble(manager, k), k, want);
        }
        RT_LOGF("netplay", "wfc: the friend room's second row shows %u bubble(s) (players past this game's view)\n", want);
        shown.count = want;
    }
}

// After a bubble's OnUpdate: a second-row bubble goes back to its row (OnUpdate puts y at 140).
void RoomOthersBubbleFrame(uint32_t bubble) {
    const uint32_t manager = g_roomOthers.manager;
    if (!manager || g_roomOthers.count == 0) return;
    if (bubble < manager + kRoomMgrBubbles || bubble >= manager + kRoomMgrBubbles + 24 * kBubbleSize) return;
    const uint32_t index = Memory::Read32(bubble + kBubbleIndex);
    if (!(index & 1) || index / 2 >= g_roomOthers.count) return;
    const uint32_t pane = Memory::Read32(bubble + kBubblePane);
    if (GuestRam(pane)) Memory::WriteFloat32(pane + kPaneY, kSecondRowY);
}

// ---- Friends (docs/mkw100/netplay.md, step 5, F1: codes and registering) ----
// The stock friend code is DWC::CreateFriendKey of the licence's DWC user data: its profile id
// (gsProfileId, given by Nintendo's server at the first login) and the game code. RKNet::FriendMgr
// holds the licence's user data twice: +0x1C, and +0x5C, the copy DWC logs in with. When +0x5C is
// dirty after the login, Pages::WFCConnect::AfterControlUpdate copies it into the licence and saves
// (right after the profile request 0x80672E14 below). The roster is DWC::AccFriendData[30] (12 bytes:
// id_data, two words); bits 11-12 of id_data are its type (1 login id, 2 friend key: registered by
// code, 3 profile id) and bit 13 "buddy" (the friend added you back; DWC::IsBuddyFriendData needs
// type 3 and it). FriendMgr+0x204 is DWC's roster, which FriendCodesController::SaveMgrToRKSYS copies
// into the licence when the controller's friendsListIsChanged (+0x2754) is set.
constexpr uint32_t kFriendMgr = 0x809C2110;            // RKNet::FriendMgr*
constexpr uint32_t kFriendMgrUserData = 0x1C;          // DWC::AccUserData (0x40 bytes)
constexpr uint32_t kFriendMgrDwcUserData = 0x5C;       // DWC::AccUserData, DWC's copy
constexpr uint32_t kFriendMgrDwcFriends = 0x204;       // DWC::AccFriendData[30], DWC's roster
constexpr uint32_t kFriendMgrFriends = 0x9C;           // DWC::AccFriendData[30], the save-side roster
constexpr uint32_t kUserDataSize = 0x40;
constexpr uint32_t kUserDataPseudoId = 0x4, kUserDataAuthenticId = 0x10, kUserDataProfileId = 0x1C;
constexpr uint32_t kFriendDataSize = 12, kFriendCount = 30;
bool g_friendSavePending = false;  // the licence's friend data waits to be saved (SaveFriendData)
constexpr uint32_t kFriendTypeLoginId = 1, kFriendTypeKey = 2, kFriendTypeProfile = 3, kFriendBuddy = 4;
constexpr uint32_t kControllerFriends = 0x25EC;        // RKNet::Friend[30] (12 bytes)
constexpr uint32_t kControllerFriendAddedBack = 9;     // bool hasAddedBack
constexpr uint32_t kControllerFriendsChanged = 0x2754; // bool friendsListIsChanged

uint32_t FriendMgr() {
    const uint32_t mgr = Memory::Read32(kFriendMgr);
    return GuestRam(mgr) ? mgr : 0;
}

uint32_t FriendType(uint32_t idData) { return (idData >> 11) & 3; }

// DWC::CreateFriendKey(userData): the 12-digit friend code.
uint64_t FriendKey(CpuContext* ctx, uint32_t userData) {
    const CpuContext saved = *ctx;
    ctx->gpr[3] = userData;
    MKW_GUEST_FUNC(800EC6BC)(ctx);
    const uint64_t key = (uint64_t(ctx->gpr[3]) << 32) | ctx->gpr[4];
    *ctx = saved;
    return key;
}

std::string FriendCodeText(uint64_t code) {
    char text[24];
    std::snprintf(text, sizeof(text), "%04u-%04u-%04u", unsigned(code / 100000000ull % 10000),
                  unsigned(code / 10000ull % 10000), unsigned(code % 10000));
    return text;
}

// The licence's friend data in the save (RKSYS::Mgr +0x38, licences 0x93F0 apart, the current one at
// +0x36): DWC user data at +0x8FB8 (0x40 bytes) and the roster at +0x8E50 (30 x 12 bytes), which
// RKNet::FriendMgr::ReadDataFromRKSYS (0x806632FC) loads into both its copies.
constexpr uint32_t kLicenses = 0x38, kLicenseSize = 0x93F0, kLicenseDwcUserData = 0x8FB8, kLicenseFriends = 0x8E50;
constexpr uint32_t kMenuData = 0x809C1E38;  // its +0x90: RKSYSRequester
constexpr uint32_t kMenuDataRequester = 0x90;

uint32_t CurrentLicense() {
    const uint32_t save = Memory::Read32(kSaveManager);
    if (!GuestRam(save)) return 0;
    const int16_t index = int16_t(Memory::Read16(save + 0x36));
    if (index < 0 || index > 3) return 0;
    return save + kLicenses + uint32_t(index) * kLicenseSize;
}

// RKNet::FriendMgr::ReadDataFromRKSYS copies the licence's friend data when the manager is made; a
// licence chosen or loaded after that (tests boot straight to the menu, and f1-c's second run found
// neither the profile id nor the roster its first run had saved) leaves it empty. Takes the licence's
// own then: its DWC user data when the manager has none with a profile id, its roster when the
// manager's is empty.
void LoadFriendDataFromLicense(uint32_t mgr, uint32_t userData) {
    const uint32_t license = CurrentLicense();
    if (!license) return;
    const uint32_t saved = license + kLicenseDwcUserData;
    const bool savedProfile = Memory::Read32(saved) == kUserDataSize &&
                              FriendType(Memory::Read32(saved + kUserDataAuthenticId)) == kFriendTypeLoginId &&
                              Memory::Read32(saved + kUserDataProfileId) != 0;
    const bool haveProfile = Memory::Read32(userData) == kUserDataSize &&
                             FriendType(Memory::Read32(userData + kUserDataAuthenticId)) == kFriendTypeLoginId &&
                             Memory::Read32(userData + kUserDataProfileId) != 0;
    if (savedProfile && !haveProfile) {
        for (uint32_t offset = 0; offset < kUserDataSize; offset += 4) {
            const uint32_t word = Memory::Read32(saved + offset);
            Memory::Write32(mgr + kFriendMgrUserData + offset, word);
            Memory::Write32(userData + offset, word);
        }
        RT_LOGF("netplay", "wfc: the friend manager had no profile id; took the licence's (%u)\n",
                Memory::Read32(userData + kUserDataProfileId));
    }
    bool mgrEmpty = true, savedAny = false;
    for (uint32_t i = 0; i < kFriendCount; ++i) {
        mgrEmpty = mgrEmpty && FriendType(Memory::Read32(mgr + kFriendMgrDwcFriends + i * kFriendDataSize)) == 0;
        savedAny = savedAny || FriendType(Memory::Read32(license + kLicenseFriends + i * kFriendDataSize)) != 0;
    }
    if (mgrEmpty && savedAny) {
        for (uint32_t offset = 0; offset < kFriendCount * kFriendDataSize; offset += 4) {
            const uint32_t word = Memory::Read32(license + kLicenseFriends + offset);
            Memory::Write32(mgr + kFriendMgrFriends + offset, word);
            Memory::Write32(mgr + kFriendMgrDwcFriends + offset, word);
        }
        RT_LOGF("netplay", "wfc: the friend manager's roster was empty; took the licence's\n");
    }
}

// At the login: a licence that never logged in to Nintendo WFC has no profile id, so no friend code.
// It gets a random one once, the way a first real login sets it (DWCi_Acc_SetLoginIdToUserData
// 0x800EC184: the authentic login id, the profile id, the checksum, the dirty flag), and
// SaveFriendData puts it in the save, so the licence keeps its code. A licence with a profile id (an earlier
// MKW100 login, or Nintendo WFC / Wiimmfi) keeps it. The authentic login id is the licence's pseudo
// id (made from the console id) with the authentic type: DWC::CheckHasProfile wants type 1 there.
void EnsureProfile(CpuContext* ctx) {
    const uint32_t mgr = FriendMgr();
    if (!mgr) {
        RT_LOGF("netplay", "wfc: no friend manager at the login; no friend code\n");
        return;
    }
    const uint32_t userData = mgr + kFriendMgrDwcUserData;
    LoadFriendDataFromLicense(mgr, userData);
    if (Memory::Read32(userData) != kUserDataSize) {
        // DWC's copy is made by the real login, which netplay fakes. The licence's own (+0x1C) is
        // there once RKNet::Controller::ConnectToWFC has run; a licence that never went online gets
        // it made as ConnectToWFC does (RKNet::FriendMgr::CreateAccUserData, 0x806635A8).
        if (Memory::Read32(mgr + kFriendMgrUserData) != kUserDataSize) {
            const CpuContext saved = *ctx;
            ctx->gpr[3] = mgr;
            MKW_GUEST_FUNC(806635A8)(ctx);
            *ctx = saved;
            RT_LOGF("netplay", "wfc: the licence had no DWC user data; made it\n");
        }
        if (Memory::Read32(mgr + kFriendMgrUserData) != kUserDataSize) {
            RT_LOGF("netplay", "wfc: the licence has no DWC user data (size word 0x%08X); no friend code\n",
                    Memory::Read32(mgr + kFriendMgrUserData));
            return;
        }
        for (uint32_t offset = 0; offset < kUserDataSize; offset += 4) {
            Memory::Write32(userData + offset, Memory::Read32(mgr + kFriendMgrUserData + offset));
        }
    }
    const uint32_t profile = Memory::Read32(userData + kUserDataProfileId);
    if (FriendType(Memory::Read32(userData + kUserDataAuthenticId)) == kFriendTypeLoginId && profile != 0) {
        RT_LOGF("netplay", "wfc: the licence's profile id is %u, friend code %s\n", profile,
                FriendCodeText(FriendKey(ctx, userData)).c_str());
        return;
    }
    std::random_device random;
    const uint32_t newProfile = std::uniform_int_distribution<uint32_t>(1u, 0x7FFFFFFFu)(random);
    Memory::Write32(userData + kUserDataAuthenticId,
                    (Memory::Read32(userData + kUserDataPseudoId) & 0x7FFu) | (kFriendTypeLoginId << 11));
    Memory::Write32(userData + kUserDataAuthenticId + 4, Memory::Read32(userData + kUserDataPseudoId + 4));
    Memory::Write32(userData + kUserDataAuthenticId + 8, Memory::Read32(userData + kUserDataPseudoId + 8));
    const CpuContext saved = *ctx;
    ctx->gpr[3] = userData;
    ctx->gpr[4] = userData + kUserDataAuthenticId;
    ctx->gpr[5] = newProfile;
    MKW_GUEST_FUNC(800EC184)(ctx);  // DWCi_Acc_SetLoginIdToUserData
    *ctx = saved;
    for (uint32_t offset = 0; offset < kUserDataSize; offset += 4) {
        Memory::Write32(mgr + kFriendMgrUserData + offset, Memory::Read32(userData + offset));
    }
    g_friendSavePending = true;
    RT_LOGF("netplay", "wfc: the licence gets profile id %u, friend code %s\n", newProfile,
            FriendCodeText(FriendKey(ctx, userData)).c_str());
}

// MKW100_NETPLAY_WFC_TEST_FRIEND=<profile id> (tests): once logged in, that profile's friend code is
// registered as the stock Register page does: in the licence's friend list (the section's FriendList,
// FriendList::AddFriend 0x805D255C, which the friend pages count and show) and as a friend key in
// DWC's roster at the same index. Game thread (WfcFrame).
constexpr uint32_t kSectionFriendList = 0x404;  // Section: FriendList* (the online sections)
void TestRegisterFriend(CpuContext* ctx) {
    static bool done = false;
    static const char* value = std::getenv("MKW100_NETPLAY_WFC_TEST_FRIEND");
    const uint32_t mgr = FriendMgr();
    const uint32_t controller = Controller();
    if (done || !value || !mgr || !controller || Memory::Read32(controller + kControllerState) != kStateIdle) return;
    const uint32_t sectionMgr = Memory::Read32(kSectionMgr);
    const uint32_t section = GuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
    const uint32_t list = GuestRam(section) ? Memory::Read32(section + kSectionFriendList) : 0;
    if (!GuestRam(list)) return;
    done = true;
    const uint32_t profile = uint32_t(std::strtoul(value, nullptr, 0));
    // The friend's code: CreateFriendKey on the licence's first copy with that profile id, put back.
    const uint32_t copy = mgr + kFriendMgrUserData;
    const uint32_t own = Memory::Read32(copy + kUserDataProfileId);
    Memory::Write32(copy + kUserDataProfileId, profile);
    const uint64_t code = FriendKey(ctx, copy);
    Memory::Write32(copy + kUserDataProfileId, own);
    // The code goes on the guest stack below the current frame (the called functions get their own).
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x40;
    const uint32_t codeAt = ctx->gpr[1] + 0x10;
    Memory::Write32(codeAt, uint32_t(code >> 32));
    Memory::Write32(codeAt + 4, uint32_t(code));
    ctx->gpr[3] = list;
    ctx->gpr[4] = codeAt;
    MKW_GUEST_FUNC(805D2778)(ctx);  // FriendList::GetFriendIdx
    uint32_t index = ctx->gpr[3];
    if (index >= kFriendCount) {
        ctx->gpr[1] = saved.gpr[1] - 0x40;
        ctx->gpr[3] = list;
        ctx->gpr[4] = codeAt;
        MKW_GUEST_FUNC(805D255C)(ctx);  // FriendList::AddFriend -> its index
        index = ctx->gpr[3];
    }
    *ctx = saved;
    if (index >= kFriendCount) {
        RT_LOGF("netplay", "wfc test: friend code %s could not be added (the list is full)\n", FriendCodeText(code).c_str());
        return;
    }
    const uint32_t entry = mgr + kFriendMgrDwcFriends + index * kFriendDataSize;
    if (FriendType(Memory::Read32(entry)) == 0) {
        ctx->gpr[3] = entry;
        ctx->gpr[4] = 0;
        ctx->gpr[5] = uint32_t(code >> 32);
        ctx->gpr[6] = uint32_t(code);
        MKW_GUEST_FUNC(800EC764)(ctx);  // DWC::CreateFriendKeyToken
        *ctx = saved;
    }
    g_friendSavePending = true;
    RT_LOGF("netplay", "wfc test: friend code %s (profile %u) registered in slot %u, roster type %u\n",
            FriendCodeText(code).c_str(), profile, index, FriendType(Memory::Read32(entry)));
}

// The roster at the login, in the log: each friend's slot, type, buddy bit and profile id.
void LogRoster() {
    const uint32_t mgr = FriendMgr();
    if (!mgr) return;
    std::string text;
    uint32_t count = 0;
    for (uint32_t i = 0; i < kFriendCount; ++i) {
        const uint32_t entry = mgr + kFriendMgrDwcFriends + i * kFriendDataSize;
        const uint32_t idData = Memory::Read32(entry);
        if (FriendType(idData) == 0) continue;
        ++count;
        char item[64];
        std::snprintf(item, sizeof(item), " %u:type %u%s id %u", i, FriendType(idData),
                      (idData & (kFriendBuddy << 11)) ? " buddy" : "", Memory::Read32(entry + 4));
        text += item;
    }
    RT_LOGF("netplay", "wfc: %u friend(s) in the roster%s\n", count, text.c_str());
}

// OpenHost: you only add the person you want to join; nobody has to add you back. So every friend in
// the roster counts as added back: a friend key (a code registered on the stock page, which DWC turned
// into the friend's profile id once both had added each other) becomes the profile id with the buddy
// bit at once, and the controller's hasAddedBack is set (RKNet::Controller::SetFriendsAddedBack's
// field). The changed roster is saved the stock way (friendsListIsChanged, as BuddyFriendCallback).
// Pages::WFCConnect::AfterControlUpdate does this right after the login (0x80647130..0x80647268):
// DWC's user data into the licence when it is dirty (a new profile id), the roster always, then
// RKSYSRequester::RequestSaveLicense (inlined there: a request when none runs, +0x14 and +0x0C clear).
// Netplay fakes the login after the page has passed that point, so it saves the same way itself:
// after giving the licence a profile id, and when OpenHost changes the roster. Tried every frame
// until the requester is free.
void SaveFriendData(CpuContext* ctx) {
    if (!g_friendSavePending) return;
    const uint32_t mgr = FriendMgr();
    const uint32_t license = CurrentLicense();
    const uint32_t menuData = Memory::Read32(kMenuData);
    const uint32_t requester = GuestRam(menuData) ? Memory::Read32(menuData + kMenuDataRequester) : 0;
    if (!mgr || !license || !GuestRam(requester)) return;
    if (Memory::Read8(requester + 0x14) != 0 || Memory::Read32(requester + 0x0C) != 0) return;  // a save or load runs
    const uint32_t userData = mgr + kFriendMgrDwcUserData;
    if (Memory::Read32(userData) == kUserDataSize && (Memory::Read32(userData + 0x20) & 1)) {
        const CpuContext saved = *ctx;
        ctx->gpr[3] = mgr;
        MKW_GUEST_FUNC(80663610)(ctx);  // RKNet::FriendMgr::ClearAccUserDataDirtyFlag
        *ctx = saved;
        for (uint32_t offset = 0; offset < kUserDataSize; offset += 4) {
            Memory::Write32(license + kLicenseDwcUserData + offset, Memory::Read32(userData + offset));
        }
    }
    for (uint32_t offset = 0; offset < kFriendCount * kFriendDataSize; offset += 4) {
        Memory::Write32(license + kLicenseFriends + offset, Memory::Read32(mgr + kFriendMgrDwcFriends + offset));
    }
    Memory::Write8(requester + 0x02, 1);
    Memory::Write8(requester + 0x16, 0);
    g_friendSavePending = false;
    RT_LOGF("netplay", "wfc: the licence's profile id and friend roster go into the save\n");
}

// The licence's friend list (the section's FriendList: 30 entries of 0x1D8 bytes, the friend code a u64
// at +0, as FriendList::GetFriendIdx 0x805D2778 reads them) is what the friend pages show; DWC's roster
// is what decides "?" or online (GetFriendSearchType). A code registered on the stock page landed in
// the list but not in the roster (play-test 09.12: the bot on the list as "?", "0 friend(s) in the
// roster" at the login), so a list entry whose roster slot is empty becomes that friend in the roster:
// its profile id (a friend code's low 32 bits) with the buddy bit, as OpenHost wants.
constexpr uint32_t kFriendListEntrySize = 0x1D8;    // FriendList (UI): FriendListEntry[30], the code at +0
constexpr uint32_t kFriendListEntryFriend = 0x8;    // FriendListEntry: Friend (vtable first)

// The section's friend list (FriendList at Section +0x404 in the online sections), or 0.
uint32_t SectionFriendList() {
    const uint32_t sectionMgr = Memory::Read32(kSectionMgr);
    const uint32_t section = GuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
    const uint32_t list = GuestRam(section) ? Memory::Read32(section + kSectionFriendList) : 0;
    return GuestRam(list) ? list : 0;
}

void OpenHostFriends() {
    const uint32_t controller = Controller();
    const uint32_t mgr = FriendMgr();
    if (!controller || !mgr) return;
    const uint32_t state = Memory::Read32(controller + kControllerState);
    if (state != kStateIdle && state != kStateRoom) return;
    bool changed = false;
    const uint32_t list = SectionFriendList();
    for (uint32_t i = 0; i < kFriendCount; ++i) {
        const uint32_t entry = mgr + kFriendMgrDwcFriends + i * kFriendDataSize;
        if (list && FriendType(Memory::Read32(entry)) == 0) {
            const uint32_t codeHigh = Memory::Read32(list + i * kFriendListEntrySize);
            const uint32_t codeLow = Memory::Read32(list + i * kFriendListEntrySize + 4);
            if (codeLow != 0) {  // a profile id is never 0
                Memory::Write32(entry, (kFriendTypeProfile | kFriendBuddy) << 11);
                Memory::Write32(entry + 4, codeLow);
                Memory::Write32(entry + 8, 0);
                RT_LOGF("netplay", "wfc: friend %u (%s, profile %u) was on the friend list but not in the "
                        "roster; added (OpenHost)\n", i,
                        FriendCodeText((uint64_t(codeHigh) << 32) | codeLow).c_str(), codeLow);
                changed = true;
            }
        }
        const uint32_t idData = Memory::Read32(entry);
        const uint32_t type = FriendType(idData);
        if (type == kFriendTypeKey) {
            const uint32_t profile = Memory::Read32(entry + 4);  // a friend code's low 32 bits
            Memory::Write32(entry, (kFriendTypeProfile | kFriendBuddy) << 11);
            Memory::Write32(entry + 4, profile);
            Memory::Write32(entry + 8, 0);
            RT_LOGF("netplay", "wfc: friend %u (profile %u) counts as added back (OpenHost)\n", i, profile);
            changed = true;
        } else if (type == kFriendTypeProfile && !(idData & (kFriendBuddy << 11))) {
            Memory::Write32(entry, idData | (kFriendBuddy << 11));
            RT_LOGF("netplay", "wfc: friend %u (profile %u) counts as added back (OpenHost)\n", i,
                    Memory::Read32(entry + 4));
            changed = true;
        }
        const uint32_t addedBack = controller + kControllerFriends + i * 12 + kControllerFriendAddedBack;
        const bool friendThere = FriendType(Memory::Read32(entry)) == kFriendTypeProfile;
        if (friendThere && Memory::Read8(addedBack) == 0) Memory::Write8(addedBack, 1);
    }
    if (changed) {
        Memory::Write8(controller + kControllerFriendsChanged, 1);
        g_friendSavePending = true;
    }
}

// F2, friend presence: the stock friend list shows each friend's state from the controller's
// friends[i] (RKNet::Controller::GetFriendSearchType 0x80659FA4: not added back or DWC status +8 zero
// -> offline; room status +5 zero -> online; 3/4 and 11-14 friend rooms; 5/8 worldwide). The stock
// MainLoop filled them from DWC's GameSpy status (UpdateStatusDatas 0x8065A0B4); here the lobby
// does: every 2 s while logged in, this game sends its profile id, its key, its status and its
// friends' profile ids (NetplayLobby::SendPresence), and each answer fills friends[i].
//
// The key: a hash of the licence's DWC login ids (its random user id with the profile id), which only
// this licence has and the game never shows (a friend code is the profile id's). The lobby binds a
// profile id to the first key it sees, so a game can't take a code that is someone else's.
constexpr uint32_t kControllerFriendStatus = 0x5;    // RKNet::StatusData.status
constexpr uint32_t kControllerFriendDwcStatus = 0x8; // DWC_STATUS_* (0 offline, 1 online)
constexpr auto kPresenceEvery = std::chrono::seconds(2);
constexpr uint8_t kFriendStatusOnline = 2, kFriendStatusWorldwide = 5, kFriendStatusBattle = 8;
constexpr uint8_t kFriendStatusRoomHost = 3, kFriendStatusRoomMember = 4;  // FROOM_OPEN, FROOM_NON_HOST

uint64_t PresenceKey(uint32_t userData) {
    uint64_t hash = 0xCBF29CE484222325ull ^ 0x4D4B573130304650ull;  // FNV-1a, salted ("MKW100FP")
    for (uint32_t offset = kUserDataPseudoId; offset < kUserDataProfileId; ++offset) {
        hash ^= Memory::Read8(userData + offset);
        hash *= 0x100000001B3ull;
    }
    return hash ? hash : 1;
}

struct FriendShown {
    uint32_t pid = 0;
    bool online = false;
    uint8_t status = 0;
};
FriendShown g_friendShown[kFriendCount];
bool g_presenceTaken = false;

// The licence's Mii as RFL::StoreData (what the stock profile upload sent Nintendo's servers, and
// what a new friend's game downloaded): Mii::ComputeRFLStoreData (0x8052758C) from the licence's
// CreateID (+0x16), read from the console's Mii database. False when the licence has none.
constexpr uint32_t kLicenseMiiCreateId = 0x16;
constexpr uint32_t kLicenseFriendData = 0x59D0;     // FriendData[30] (0x1C0 each): the friend list's
constexpr uint32_t kFriendFlags = 0x18;             // Friend: u16 flags; 2: its data (Mii) is not here yet
bool OwnMii(CpuContext* ctx, std::array<uint8_t, NetplayLobby::kMiiBytes>& mii) {
    const uint32_t license = CurrentLicense();
    if (!license) return false;
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    const uint32_t dest = ctx->gpr[1] + 0x10;
    const uint32_t createId = ctx->gpr[1] + 0x60;  // a 4-aligned copy of the licence's 8 bytes
    for (uint32_t i = 0; i < 8; ++i) Memory::Write8(createId + i, Memory::Read8(license + kLicenseMiiCreateId + i));
    ctx->gpr[3] = dest;
    ctx->gpr[4] = createId;
    MKW_GUEST_FUNC(8052758C)(ctx);  // Mii::ComputeRFLStoreData(dest, createId)
    const bool ok = (ctx->gpr[3] & 0xFF) != 0;
    if (ok)
        for (uint32_t i = 0; i < mii.size(); ++i) mii[i] = Memory::Read8(dest + i);
    *ctx = saved;
    return ok;
}

// A friend's Mii from the lobby into the friend list's entry, as FriendReceiver does with the data
// it downloaded (Friend::SetData 0x80519980: the Mii, clears flag 2), then FriendList::UpdateStatuses.
void ApplyFriendMii(CpuContext* ctx, uint32_t list, uint32_t index, const std::array<uint8_t, NetplayLobby::kMiiBytes>& mii) {
    const uint32_t friendObj = list + index * kFriendListEntrySize + kFriendListEntryFriend;
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    const uint32_t data = ctx->gpr[1] + 0x20;
    for (uint32_t i = 0; i < mii.size(); ++i) Memory::Write8(data + i, mii[i]);
    Memory::Write32(ctx->gpr[1] + 0x8, 0);  // the 9th argument (game region), on the stack
    ctx->gpr[3] = friendObj;
    ctx->gpr[4] = data;
    ctx->gpr[5] = 0;   // location
    ctx->gpr[6] = 0;   // longitude
    ctx->gpr[7] = 0;   // latitude
    ctx->gpr[8] = 0;
    ctx->gpr[9] = 0;   // Wii friend code
    ctx->gpr[10] = 0;
    MKW_GUEST_FUNC(80519980)(ctx);  // Friend::SetData
    // (The licence save that g_friendSavePending asks for stores it with the friend: f10-room's
    // joiner's rksys.dat had the host's Mii in its friend 0 data, as f9-g's before.)
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = list;
    MKW_GUEST_FUNC(805D2A50)(ctx);  // FriendList::UpdateStatuses
    *ctx = saved;
}

// What this game's own status says to its friends; a status the friend's game can't act on yet
// (worldwide: joining a friend there needs F3) shows as online there.
uint8_t ShownStatus(uint8_t status) {
    return status == kFriendStatusWorldwide || status == kFriendStatusBattle ? kFriendStatusOnline : status;
}

void FriendPresence(CpuContext* ctx) {
    const uint32_t controller = Controller();
    const uint32_t mgr = FriendMgr();
    if (!controller || !mgr) return;
    const uint32_t state = Memory::Read32(controller + kControllerState);
    if (state != kStateIdle && state != kStateRoom) return;
    const uint32_t userData = mgr + kFriendMgrUserData;
    const uint32_t pid = Memory::Read32(userData + kUserDataProfileId);
    if (Memory::Read32(userData) != kUserDataSize || pid == 0 ||
        FriendType(Memory::Read32(userData + kUserDataAuthenticId)) != kFriendTypeLoginId) {
        return;
    }
    uint32_t pids[kFriendCount] = {};
    for (uint32_t i = 0; i < kFriendCount; ++i) {
        const uint32_t entry = mgr + kFriendMgrDwcFriends + i * kFriendDataSize;
        if (FriendType(Memory::Read32(entry)) == kFriendTypeProfile) pids[i] = Memory::Read32(entry + 4);
    }
    static auto lastSent = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now - lastSent >= kPresenceEvery) {
        lastSent = now;
        NetplayLobby::OwnPresence own;
        own.pid = pid;
        own.key = PresenceKey(userData);
        own.status = kFriendStatusOnline;
        if (state == kStateRoom && NetplayLobby::Active()) {
            const uint32_t roomType = Memory::Read32(controller + kControllerRoomType);
            const NetplayLobby::Group& group = NetplayLobby::Current();
            if (roomType == kRoomTypeFriendHost || roomType == kRoomTypeFriendJoin) {
                // In a friend room: friends join it by its id (OpenHost: whoever hosts it).
                own.status = roomType == kRoomTypeFriendHost ? kFriendStatusRoomHost : kFriendStatusRoomMember;
                own.groupId = group.id;
            } else {
                own.status = roomType >= 3 && roomType <= 4 ? kFriendStatusBattle : kFriendStatusWorldwide;
            }
            own.players = group.totalPlayers;
        }
        static bool haveMii = false, triedMii = false;
        static std::array<uint8_t, NetplayLobby::kMiiBytes> mii{};
        if (!triedMii) {
            triedMii = true;
            haveMii = OwnMii(ctx, mii);
            RT_LOGF("netplay", "wfc: %s\n", haveMii ? "the licence's Mii goes to friends through the lobby"
                                                    : "the licence has no Mii for friends (none in the console's Mii database)");
        }
        own.hasMii = haveMii;
        own.mii = mii;
        const uint32_t list = SectionFriendList();
        for (uint32_t i = 0; i < kFriendCount; ++i) {
            if (!pids[i]) continue;
            own.friends.push_back(pids[i]);
            const bool pending = list && (Memory::Read16(list + i * kFriendListEntrySize + kFriendListEntryFriend + kFriendFlags) & 2);
            own.needMii.push_back(pending);
        }
        uint16_t port = 0;
        const std::string host = LobbyHost(port);
        NetplayLobby::SendPresence(host, port, own);
    }
    std::vector<NetplayLobby::FriendPresence> answer;
    std::vector<std::pair<uint32_t, std::array<uint8_t, NetplayLobby::kMiiBytes>>> miis;
    bool taken = false;
    const bool answered = NetplayLobby::FriendsAnswer(answer, taken, miis);
    if (const uint32_t list = SectionFriendList()) {
        for (const auto& [pid, mii] : miis) {
            for (uint32_t i = 0; i < kFriendCount; ++i) {
                if (pids[i] != pid) continue;
                const uint32_t flags = list + i * kFriendListEntrySize + kFriendListEntryFriend + kFriendFlags;
                if (!(Memory::Read16(flags) & 2)) break;  // it has its Mii already
                ApplyFriendMii(ctx, list, i, mii);
                RT_LOGF("netplay", "wfc: friend %u (profile %u): its Mii came through the lobby (flags now 0x%X)\n", i, pid,
                        unsigned(Memory::Read16(flags)));
                g_friendSavePending = true;
                break;
            }
        }
    }
    if (!answered) return;
    if (taken != g_presenceTaken) {
        g_presenceTaken = taken;
        RT_LOGF("netplay", "wfc: %s\n", taken ? "the lobby says this friend code is another game's: friends see this game as offline"
                                               : "the lobby takes this game's friend code again");
    }
    if (taken) return;
    for (uint32_t i = 0; i < kFriendCount; ++i) {
        const NetplayLobby::FriendPresence* found = nullptr;
        for (const auto& f : answer)
            if (pids[i] && f.pid == pids[i]) found = &f;
        const bool online = found && found->online;
        const uint8_t status = online ? ShownStatus(found->status) : 0;
        const uint32_t slot = controller + kControllerFriends + i * 12;
        Memory::Write32(slot + 0, online ? found->groupId : 0);  // StatusData.hostDWCgroupid
        Memory::Write8(slot + 4, 0xFF);                           // region: any
        Memory::Write8(slot + kControllerFriendStatus, status);
        Memory::Write8(slot + 6, online ? found->players : 0);
        Memory::Write8(slot + 7, online ? found->race : 0);
        Memory::Write8(slot + kControllerFriendDwcStatus, online ? 1 : 0);
        FriendShown& shown = g_friendShown[i];
        if (shown.pid == pids[i] && shown.online == online && shown.status == status) continue;
        const bool logIt = pids[i] != 0 || shown.pid != 0;
        shown = FriendShown{pids[i], online, status};
        if (!logIt) continue;
        const CpuContext saved = *ctx;
        ctx->gpr[3] = controller;
        ctx->gpr[4] = i;
        MKW_GUEST_FUNC(80659FA4)(ctx);  // RKNet::Controller::GetFriendSearchType: what the friend list shows
        const uint32_t searchType = ctx->gpr[3];
        *ctx = saved;
        RT_LOGF("netplay", "wfc: friend %u (profile %u) is %s, status %u, friend list search type %u\n", i, pids[i],
                online ? "online" : "offline", unsigned(status), searchType);
    }
}

}  // namespace NetplayWfcImpl


int Netplay::WfcTestPad() {
    using namespace NetplayWfcImpl;
    static const bool test = Flag("MKW100_NETPLAY_WFC_TEST");
    if (!test || !WfcMenus()) return -1;
    const uint32_t page = TopPage();
    const uint32_t id = page ? Memory::Read32(page + kPageId) : 0;
    static uint32_t reads = 0;
    // The course pages (the vote), and the friend tests' message page (0x4D: a friend room that
    // couldn't be joined) to go back to the friend pages.
    static const char* friendsTest = std::getenv("MKW100_NETPLAY_WFC_TEST_FRIENDS");
    const bool message = id == kPageMessage && friendsTest && friendsTest[0];
    if ((id < 0x6B || id > 0x6F) && !message) {
        reads = 0;
        return 0;
    }
    ++reads;
    // MKW100_NETPLAY_WFC_TEST_HOST_VOTE_WAIT=N: the lobby host's game waits N seconds on the course
    // pages first (the vote page's turns show the others' votes meanwhile).
    static const char* waitText = std::getenv("MKW100_NETPLAY_WFC_TEST_HOST_VOTE_WAIT");
    const NetplayLobby::Group& group = NetplayLobby::Current();
    const uint32_t wait = waitText && group.id != 0 && group.myAid == group.hostAid ? uint32_t(std::atoi(waitText)) * 60 : 0;
    return reads >= 60 + wait && reads % 60 < 6 ? 1 : 0;  // a second on the page, then a tap each second
}

bool Netplay::WfcMenus() {
    // Off with the player's own Gecko codes: the button then opens the panel, which says why.
    static const bool on = NetplayWfcImpl::Flag("MKW100_NETPLAY_WFC") && !RecompMod::HasGeckoCodes();
    return on;
}

int Netplay::WfcTestPadDirection() {
    return NetplayWfcImpl::g_testPadDirection;
}

void Netplay::NoteMenuShoulders(bool l, bool r) {
    NetplayWfcImpl::g_padDirection.store(r && !l ? 1 : l && !r ? -1 : 0);
}

// Pages::FriendRoom::AfterControlUpdate: the host's racer count (NetplayWfcImpl::RoomRacersFrame).
extern "C" void NetplayWfc_FriendRoomAfterControlUpdate_805d8508(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(805D8508)(ctx);
    if (!Netplay::WfcMenus()) return;
    NetplayWfcImpl::RoomRacersFrame(ctx, page);
}
REGISTER_NATIVE_WRAPPER_AS(0x805D8508, NetplayWfc_FriendRoomAfterControlUpdate_805d8508, "NetplayWfc_FriendRoomAfterControlUpdate_805d8508");

// Pages::FriendRoomManager::AfterControlUpdate: the second row of bubbles (NetplayWfcImpl::RoomOthersFrame).
extern "C" void NetplayWfc_FriendRoomManagerAfterControlUpdate_805da140(CpuContext* ctx) {
    const uint32_t manager = ctx->gpr[3];
    MKW_GUEST_NEXT(805DA140)(ctx);
    if (!Netplay::WfcMenus()) return;
    NetplayWfcImpl::RoomOthersFrame(ctx, manager);
}
REGISTER_NATIVE_WRAPPER_AS(0x805DA140, NetplayWfc_FriendRoomManagerAfterControlUpdate_805da140,
                           "NetplayWfc_FriendRoomManagerAfterControlUpdate_805da140");

// Pages::FriendRoomManager::OnActivate / OnDeactivate: the page shows its bubbles afresh.
extern "C" void NetplayWfc_FriendRoomManagerOnActivate_805d9db0(CpuContext* ctx) {
    MKW_GUEST_NEXT(805D9DB0)(ctx);
    NetplayWfcImpl::g_roomOthers = NetplayWfcImpl::RoomOthers{};
}
REGISTER_NATIVE_WRAPPER_AS(0x805D9DB0, NetplayWfc_FriendRoomManagerOnActivate_805d9db0,
                           "NetplayWfc_FriendRoomManagerOnActivate_805d9db0");
extern "C" void NetplayWfc_FriendRoomManagerOnDeactivate_805da0f4(CpuContext* ctx) {
    MKW_GUEST_NEXT(805DA0F4)(ctx);
    NetplayWfcImpl::g_roomOthers = NetplayWfcImpl::RoomOthers{};
}
REGISTER_NATIVE_WRAPPER_AS(0x805DA0F4, NetplayWfc_FriendRoomManagerOnDeactivate_805da0f4,
                           "NetplayWfc_FriendRoomManagerOnDeactivate_805da0f4");

// FriendMatchingPlayer::OnUpdate: a second-row bubble keeps its row.
extern "C" void NetplayWfc_FriendMatchingPlayerOnUpdate_805d9700(CpuContext* ctx) {
    const uint32_t bubble = ctx->gpr[3];
    MKW_GUEST_NEXT(805D9700)(ctx);
    NetplayWfcImpl::RoomOthersBubbleFrame(bubble);
}
REGISTER_NATIVE_WRAPPER_AS(0x805D9700, NetplayWfc_FriendMatchingPlayerOnUpdate_805d9700,
                           "NetplayWfc_FriendMatchingPlayerOnUpdate_805d9700");

// CtrlMenuInstructionText::SetMessage(control, bmg, info): the room page's help bar shows the
// host's racer count and a room's players past 12 (RoomHelpText), whatever its buttons ask for.
extern "C" void NetplayWfc_InstructionSetMessage_807e9a38(CpuContext* ctx) {
    using namespace NetplayWfcImpl;
    if (Netplay::WfcMenus()) {
        const uint32_t page = FriendRoomPage();
        if (page != 0 && ctx->gpr[3] == page + kFriendRoomHelp) {
            const std::string text = RoomHelpText();
            if (text != g_roomHelpShown) {
                RT_LOGF("netplay", "wfc: the room page's help bar shows \"%s\" (asked for BMG %u)\n", text.c_str(),
                        unsigned(ctx->gpr[4]));
            }
            g_roomHelpShown = text;
            if (!text.empty()) {
                ctx->gpr[4] = CustomMessages::LabelBmg(kRacersLabelSlot, text, kRacersLabelFont);
                ctx->gpr[5] = 0;
            }
        }
    }
    MKW_GUEST_NEXT(807E9A38)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x807E9A38, NetplayWfc_InstructionSetMessage_807e9a38, "NetplayWfc_InstructionSetMessage_807e9a38");

void NetplayWfcShowCountDown(CpuContext* ctx);  // below, with the countdown page

namespace NetplayWfcImpl {
// The friend room page's own count of the room's players (Pages::FriendRoomManager, page 0x9C:
// playerCount +0x2AE8, from the ROOM and USER packets), in the log when it changes.
void FriendRoomLog() {
    const uint32_t sectionMgr = Memory::Read32(kSectionMgr);
    const uint32_t section = GuestRam(sectionMgr) ? Memory::Read32(sectionMgr) : 0;
    const uint32_t manager = GuestRam(section) ? Memory::Read32(section + 0x8 + 0x9C * 4) : 0;
    static uint32_t last = 0xFFFFFFFFu;
    const uint32_t count = GuestRam(manager) ? Memory::Read32(manager + 0x2AE8) : 0xFFFFFFFFu;
    if (count == last) return;
    last = count;
    if (count <= 100) RT_LOGF("netplay", "wfc: the friend room page counts %u player(s)\n", count);
}
}  // namespace NetplayWfcImpl

namespace NetplayWfcImpl {
// Stall watchdog: once the game thread has run no frame (WfcFrame) for 30 s, a thread of its own logs
// where the game's code is: the translation running, its LR and the guest stack's saved LRs, a few
// samples, once a stall (joinlate-a: a newcomer stopped for good at its watched race's load, page
// 0x93, and left no clue; the room's vote waited on it).
void StallWatchdog(CpuContext* ctx) {
    static std::atomic<uint32_t> frames{0};
    static std::atomic<CpuContext*> context{nullptr};
    context.store(ctx);
    frames.fetch_add(1);
    static const bool started = [] {
        std::thread([] {
            uint32_t last = 0;
            int quiet = 0;
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                const uint32_t now = frames.load();
                // The end of a stall it logged: how long it was (the lobby keepalive gives up at 90 s,
                // the stock vote at 180 s: how close healthy stalls come).
                if (now != last && quiet >= 30)
                    RT_LOGF("netplay", "wfc: game frames again after about %d s without one (frame %u)\n", quiet, now);
                quiet = now == last ? quiet + 1 : 0;
                last = now;
                if (quiet != 30) continue;
                CpuContext* stalled = context.load();
                for (int sample = 0; sample < 3 && stalled; ++sample) {
                    char line[256];
                    int at = std::snprintf(line, sizeof(line), "wfc: no game frame for 30 s (after frame %u): active 0x%08X lr 0x%08X, saved LRs", now,
                                           RecompMod::CurrentTranslatedExecutionAddress(), uint32_t(stalled->lr));
                    uint32_t sp = uint32_t(stalled->gpr[1]);
                    for (int f = 0; f < 8 && GuestRam(sp) && at > 0 && at < int(sizeof(line)) - 12; ++f) {
                        sp = Memory::Read32(sp);
                        if (!GuestRam(sp)) break;
                        at += std::snprintf(line + at, sizeof(line) - at, " 0x%08X", Memory::Read32(sp + 4));
                    }
                    RT_LOGF("netplay", "%s\n", line);
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
            }
        }).detach();
        return true;
    }();
    (void)started;
}
}  // namespace NetplayWfcImpl

void Netplay::WfcFrame(CpuContext* ctx) {
    using namespace NetplayWfcImpl;
    if (!WfcMenus()) return;
    StallWatchdog(ctx);
    NetplayWfcShowCountDown(ctx);
    uint32_t section = 0, page = 0;
    Where(section, page);
    TestFrame(ctx, section);
    static const bool test = Flag("MKW100_NETPLAY_WFC_TEST");
    if (test) TestPressWorldwide(ctx);
    ServeLobbyOnce();
    RoomPump(ctx);
    RaceRoomFrame(ctx, section);
    TestRegisterFriend(ctx);
    FriendRoomLog();
    OpenHostFriends();
    FriendPresence(ctx);
    SaveFriendData(ctx);
    // Each change of section, top page or connection state, in the log (few: menus only).
    static uint32_t lastSection = 0xFFFFFFFEu, lastPage = 0xFFFFFFFEu, lastState = 0xFFFFFFFEu, lastBusy = 0xFFFFFFFEu;
    const uint32_t controller = Controller();
    const uint32_t state = controller ? Memory::Read32(controller + kControllerState) : 0xFFFFFFFFu;
    const uint32_t save = Memory::Read32(kSaveManager);
    const uint32_t busy = GuestRam(save) ? Memory::Read8(save + kSaveManagerBusy) : 0xFFFFFFFFu;
    if (section != lastSection || page != lastPage || state != lastState || busy != lastBusy) {
        RT_LOGF("netplay", "wfc: section 0x%02X, page 0x%02X, connection state %d, save busy %d\n", section, page,
                int(state), int(busy));
        lastSection = section;
        lastPage = page;
        lastState = state;
        lastBusy = busy;
    }
}

// RKNet::Controller::MainLoop (the network task's body, reached from MainNetworkLoop): logged in at
// once, no DWC. The task then ends; the pages read the state, not the task.
extern "C" void Netplay_WfcMainLoop_80657504(CpuContext* ctx) {
    using namespace NetplayWfcImpl;
    if (!Netplay::WfcMenus()) {
        MKW_GUEST_NEXT(80657504)(ctx);
        return;
    }
    const uint32_t controller = Controller();
    if (!controller) return;
    Memory::Write32(controller + kControllerVr, 5000);
    Memory::Write32(controller + kControllerBr, 5000);
    EnsureProfile(ctx);
    LogRoster();
    Memory::Write32(controller + kControllerState, kStateIdle);
    RT_LOGF("netplay", "wfc: logged in (MKW100's own online, no Nintendo WFC)\n");
}
REGISTER_NATIVE_WRAPPER_AS(0x80657504, Netplay_WfcMainLoop_80657504, "Netplay_WfcMainLoop_80657504");

// RKNet::Controller::ScheduleShutdown: the stock main loop would log out on its next pass; this one
// has ended, so the logout happens here.
extern "C" void Netplay_WfcScheduleShutdown_806561a8(CpuContext* ctx) {
    using namespace NetplayWfcImpl;
    MKW_GUEST_NEXT(806561A8)(ctx);
    if (!Netplay::WfcMenus()) return;
    const uint32_t controller = Controller();
    if (!controller || Memory::Read32(controller + kControllerState) == kStateShutdown) return;
    Memory::Write8(controller + kControllerShutdown, 0);
    Memory::Write32(controller + kControllerState, kStateShutdown);
    RT_LOGF("netplay", "wfc: logged out\n");
}
REGISTER_NATIVE_WRAPPER_AS(0x806561A8, Netplay_WfcScheduleShutdown_806561a8, "Netplay_WfcScheduleShutdown_806561a8");

// ServerMgr request 0x80672E14 (WFCConnect::AfterControlUpdate, right after the login): it sends
// the player's Mii and profile to Nintendo's servers (SAKE) and the page waits for it. With no such
// server the request failed, ServerMgr reported the error (RKNet::Controller error, connection
// state 7) and the game went to the "disconnected" error page. MKW100's online sends nothing
// there: "no request" (0), and the page goes on.
extern "C" void Netplay_WfcServerProfileRequest_80672e14(CpuContext* ctx) {
    if (!Netplay::WfcMenus()) {
        MKW_GUEST_NEXT(80672E14)(ctx);
        return;
    }
    static bool logged = false;
    if (!logged) {
        logged = true;
        RT_LOGF("netplay", "wfc: the profile upload to Nintendo's servers is skipped\n");
    }
    ctx->gpr[3] = 0;
}
REGISTER_NATIVE_WRAPPER_AS(0x80672E14, Netplay_WfcServerProfileRequest_80672e14, "Netplay_WfcServerProfileRequest_80672e14");

// ServerMgr request 0x806742D4 (FriendReceiver::TryReceiveData): downloads a newly registered
// friend's Mii and profile from Nintendo's servers (SAKE). With no such server it failed the same
// way (connection state 7, the "disconnected" page, test f3-b). Skipped: the friend shows without a
// Mii (a "?") until MKW100's lobby carries Miis.
extern "C" void Netplay_WfcServerFriendRequest_806742d4(CpuContext* ctx) {
    if (!Netplay::WfcMenus()) {
        MKW_GUEST_NEXT(806742D4)(ctx);
        return;
    }
    static bool logged = false;
    if (!logged) {
        logged = true;
        RT_LOGF("netplay", "wfc: the friend data download from Nintendo's servers is skipped\n");
    }
    ctx->gpr[3] = 0;
}
REGISTER_NATIVE_WRAPPER_AS(0x806742D4, Netplay_WfcServerFriendRequest_806742d4, "Netplay_WfcServerFriendRequest_806742d4");

// DWC_SendUnreliable(aid, buffer, size): the room's RACE packets go through the lobby.
extern "C" void Netplay_WfcSendUnreliable_800e8654(CpuContext* ctx) {
    using namespace NetplayWfcImpl;
    if (!Netplay::WfcMenus()) {
        MKW_GUEST_NEXT(800E8654)(ctx);
        return;
    }
    const uint8_t aid = uint8_t(ctx->gpr[3]);
    const uint32_t buffer = ctx->gpr[4];
    const uint32_t size = ctx->gpr[5];
    if (!GuestRam(buffer) || size == 0 || size > NetplayWire::kMaxDatagram) {
        ctx->gpr[3] = 0;
        return;
    }
    static std::vector<uint8_t> bytes;
    bytes.resize(size);
    for (uint32_t i = 0; i < size; ++i) bytes[i] = Memory::Read8(buffer + i);
    NetplayLobby::Send(aid, bytes.data(), size);
    ctx->gpr[3] = 1;
}
REGISTER_NATIVE_WRAPPER_AS(0x800E8654, Netplay_WfcSendUnreliable_800e8654, "Netplay_WfcSendUnreliable_800e8654");

// Pages::SELECTStageMgr::SetModeTypes writes the stock online race into Racedata (online VS mode, the
// RKNet players); the vote pages need it while they run (wfc8-modes: skipping it always crashed the
// vote page). Once the room's own race was set up (BootRace::StartMenuRace) a later call would turn
// that race into an online VS race of 14 players (wfc7-hold, the joiner's race 2: GMDataOnlineVS
// crashed), so from then on it is skipped.
// The results' countdown. Worldwide shows the race end menu (WWRaceEnd 0x46, its quit question
// WWRaceEndQuit 0x47) with a countdown page over it (WWRaceEndCountDown 0x45: a
// CountDownTimerControl showing the page's Countdown {float seconds; bool running; s32 shown} at
// +0x1D0). The room's races end in the offline results instead, whose last page (0x22, next race or
// quit) times out after Netplay's results time: the countdown page goes over that one and shows the
// time left. Its OnActivate hands its Countdown to pages 0x46 and 0x47 (+0xB1C, +0x8B8), which the
// offline section has not: with them missing it would write at 0xB1C, so that part is done here.
namespace {
constexpr uint32_t kSectionPagesAt = 0x8;  // Section: Page* pages[id] at +0x8 + id * 4
constexpr uint32_t kPageCountDown = 0x45, kPageRaceEnd = 0x46, kPageRaceEndQuit = 0x47, kPageResultsMenu = 0x22;
constexpr uint32_t kCountDown = 0x1D0;      // WWRaceEndCountDown: Countdown
constexpr uint32_t kCountDownRunning = kCountDown + 4, kCountDownShown = kCountDown + 8;
constexpr uint32_t kCountDownPageTimer = 0x1DC;  // WWRaceEndCountDown +0x1DC, -1 on activation

uint32_t PageOf(uint32_t section, uint32_t id) {
    return section ? Memory::Read32(section + kSectionPagesAt + id * 4) : 0;
}

uint32_t CurrentSection() {
    const uint32_t mgr = Memory::Read32(NetplayWfcImpl::kSectionMgr);
    return mgr ? Memory::Read32(mgr) : 0;
}

bool OwnCountDown(uint32_t section) {
    return PageOf(section, kPageRaceEnd) == 0 || PageOf(section, kPageRaceEndQuit) == 0;
}
}  // namespace

void Netplay::WfcSectionPages(CpuContext* ctx, uint32_t section) {
    if (!Netplay::WfcRoom() || PageOf(section, kPageResultsMenu) == 0 || PageOf(section, kPageCountDown) != 0) return;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = section;
    ctx->gpr[4] = kPageCountDown;
    InvokeIndirectCpu(MKW_GADDR(80622D08), ctx);  // Section::CreateAndInitPage
    *ctx = saved;
    RT_LOGF("netplay", "wfc: the room race's section has the results countdown\n");
}

// The results menu's activation only asks for the countdown; NetplayWfcShowCountDown adds it a frame
// later, once the menu is the section's top layer (not from inside the section's own layer change).
bool g_countDownWanted = false;

void Netplay::WfcPageActivated(CpuContext*, uint32_t page) {
    const uint32_t id = Memory::Read32(page + 4);
    if (id == 0x50) NetplayWfcImpl::g_voteWaitShown = std::chrono::steady_clock::now();
    // DIAG MKW100_NETPLAY_TEST_FREEZE_PAGE=<id>[@<section>]: the game thread stops for good once that
    // page shows (in that section) (a game frozen in the room, as joinlate-a's newcomer on 0x93): what
    // the room does without it. 0x50@0x60: on the friend room vote's waiting page (0x50 shows while
    // logging in too).
    static long freezeSection = -1;
    static const long freezePage = [] {
        const char* t = std::getenv("MKW100_NETPLAY_TEST_FREEZE_PAGE");
        if (!t || !t[0]) return -1L;
        if (const char* at = std::strchr(t, '@')) freezeSection = std::strtol(at + 1, nullptr, 0);
        return std::strtol(t, nullptr, 0);
    }();
    uint32_t section = 0, top = 0;
    if (freezePage >= 0) NetplayWfcImpl::Where(section, top);
    if (freezePage >= 0 && id == uint32_t(freezePage) && (freezeSection < 0 || section == uint32_t(freezeSection))) {
        RT_LOGF("netplay", "wfc test: page 0x%X (section 0x%X): this game's thread stops here for good\n", id, section);
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    if (id != kPageResultsMenu || !Netplay::WfcRoom() || !Netplay::MenuRace()) return;
    g_countDownWanted = true;
}

// Once a frame (WfcFrame, outside the section's update): the countdown over the results menu once it
// is the top layer (Section: Page* layers[] at +0x354, their count at +0x37C).
void NetplayWfcShowCountDown(CpuContext* ctx) {
    if (!g_countDownWanted) return;
    const uint32_t section = CurrentSection();
    const uint32_t countDown = PageOf(section, kPageCountDown);
    const uint32_t layers = section ? Memory::Read32(section + 0x37C) : 0;
    if (!Netplay::MenuRace() || countDown == 0 || Netplay::ResultsSecondsLeft() < 0.0f) {
        g_countDownWanted = false;
        return;
    }
    if (layers == 0 || layers >= 10) return;  // ten layers at most
    if (Memory::Read32(section + 0x354 + (layers - 1) * 4) != PageOf(section, kPageResultsMenu)) return;
    g_countDownWanted = false;
    const CpuContext saved = *ctx;
    ctx->gpr[3] = section;
    ctx->gpr[4] = kPageCountDown;
    ctx->gpr[5] = 0;
    InvokeIndirectCpu(MKW_GADDR(80622DA0), ctx);  // Section::AddPageLayer
    *ctx = saved;
    // The countdown goes under the menu, as Worldwide's (its race end menu is pushed over it): the top
    // layer (the last one, Section::GetTopLayerPage) takes the input, and with the countdown on top the
    // menu's next race and quit buttons did nothing (wfc22-countdown: every race timed out).
    const uint32_t count = Memory::Read32(section + 0x37C);
    const uint32_t top = section + 0x354 + (count - 1) * 4;
    if (count == layers + 1 && Memory::Read32(top) == countDown) {
        Memory::Write32(top, Memory::Read32(top - 4));
        Memory::Write32(top - 4, countDown);
    }
    RT_LOGF("netplay", "wfc: results countdown shown, %.0f s left, %u layers, top page 0x%X\n",
            double(Netplay::ResultsSecondsLeft()), count, Memory::Read32(Memory::Read32(top) + 4));
}

// WWRaceEndCountDown::OnActivate.
extern "C" void Netplay_CountDownActivate_8064d994(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    if (!OwnCountDown(CurrentSection())) {
        MKW_GUEST_NEXT(8064D994)(ctx);
        return;
    }
    Memory::Write32(page + kCountDownPageTimer, 0xFFFFFFFFu);
    Memory::WriteFloat32(page + kCountDown, std::max(Netplay::ResultsSecondsLeft(), 0.0f));
    Memory::Write8(page + kCountDownRunning, 1);
    Memory::Write32(page + kCountDownShown, 0xFFFFFFFFu);
    // The game's OnActivate ends by pushing the race end menu (vtable +0x24 with page 70, 0x46), which
    // this section has not: an empty layer, and the next Section::Update called through it
    // (wfc21-diag: 4 layers, the last one null). The results menu is already under the countdown.
}
REGISTER_NATIVE_WRAPPER_AS(0x8064D994, Netplay_CountDownActivate_8064d994, "Netplay_CountDownActivate_8064d994");

// WWRaceEndCountDown::BeforeControlUpdate: the Countdown counts 1/60 s a call; it follows the
// results' own clock instead (frame skip, and the time already gone on the leaderboards).
extern "C" void Netplay_CountDownUpdate_8064db00(CpuContext* ctx) {
    const float left = Netplay::ResultsSecondsLeft();
    if (left >= 0.0f && OwnCountDown(CurrentSection())) {
        Memory::WriteFloat32(ctx->gpr[3] + kCountDown, left + 1.0f / 60.0f);
    }
    MKW_GUEST_NEXT(8064DB00)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8064DB00, Netplay_CountDownUpdate_8064db00, "Netplay_CountDownUpdate_8064db00");

extern "C" void Netplay_WfcSetModeTypes_80651854(CpuContext* ctx) {
    if (Netplay::WfcRoom() && Netplay::MenuRace()) {
        RT_LOGF("netplay", "wfc: the vote's stock race setup is skipped (the room's race is set up)\n");
        return;
    }
    MKW_GUEST_NEXT(80651854)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80651854, Netplay_WfcSetModeTypes_80651854, "Netplay_WfcSetModeTypes_80651854");

// ---- VR past 9999 on the stock pages (netplay_vr.h) ----
//
// The stock pages read the u16 VR (the licence's, the USER packet's), which holds at most 9999 now.
// Where a page shows a VR, the full one replaces the number after the stock fill: the VR page
// (page 0x91, before the vote: its own, and each other game's as that game told the lobby) and the
// licence's WFC records. The text boxes hold 11 characters (Race.szs / the menu layouts), so
// 1,000,000 fits.
namespace {
constexpr uint32_t kPageSelectStageMgr = 0x90;  // SELECTStageMgr: PlayerInfo infos[] at +0x1F4 (0xC each)
constexpr uint32_t kStageMgrInfos = 0x1F4;      // PlayerInfo: aid +0, hudSlotId +1, vr +8 (0xFFFF: none)
constexpr uint32_t kVrPageControls = 0x7B8, kVrPageControlSize = 0x174;  // Pages::VR: vrControls[12]
constexpr uint32_t kPanePoint = 0x8089991C, kPanePointShadow = 0x80899924;  // "point_2", "point_sha_2"
constexpr uint32_t kVrNumberMessage = 5105;     // the VR page's number message (FillVRControl)
constexpr uint32_t kPaneScore = 0x808AF418;     // "score" (WFC records)
constexpr uint32_t kRecordsVrMessage = 0x2052;  // WFC records row 0: VR

// LayoutUIControl::SetTextBoxMessage(control, pane, bmg, info) with intToPass[0] = value; the
// Text::Info sits below the caller's stack (the message holder copies it).
void SetNumber(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t bmg, uint32_t value) {
    const CpuContext saved = *ctx;
    const uint32_t info = (saved.gpr[1] - 0x200) & ~0xFu;
    for (uint32_t i = 0; i < 0xC4; i += 4) Memory::Write32(info + i, 0);
    Memory::Write32(info, value);
    ctx->gpr[1] = info - 0x80;
    ctx->gpr[3] = control; ctx->gpr[4] = pane; ctx->gpr[5] = bmg; ctx->gpr[6] = info;
    InvokeIndirectCpu(MKW_GADDR(8063DCBC), ctx);
    *ctx = saved;
}
}  // namespace

// ---- Players past 12 on the VR page and the Worldwide globe ----
//
// The VR page (page 0x91: 12 rows) and the globe of a Worldwide search (Pages::GlobeSearch, page
// 0x8F: 12 bubbles, RandomMatchingPlayer at +0x304, 0x1B8 each) have a place for 12 players. Past
// 12 (NetplayLobby::Others: the room's players past this game's view) they take turns: every 3 s
// the first rows / the showing bubbles switch to the other players and back. The others' Miis go
// into a MiiGroup of their own (0x98 bytes, MiiGroup::MiiGroup 0x805F9E78, Init(group, 12, 4, heap)
// 0x805FA04C), made with the page that shows them (see MakeOthersGroup). A VR row is filled as FillVRControl fills it: the Mii's face
// (LayoutUIControl::SetMiiPane 0x8063E3DC on chara_icon and chara_icon_sha, texture 2), its name
// (BMG 9501 with the Mii in Text::Info +0x48, on mii_name) and the VR (point_2, point_sha_2), and its
// own player comes back the same way (FillVRControl itself would play the row's appearing again). A bubble shows the
// Mii of its MiiGroup* (+0x1A8) and index (+0x1AC) through RandomMatchingPlayer::SetMii 0x80607B58.
void VrPageRow(uint32_t page, uint32_t index, uint32_t player, uint32_t team, uint32_t type, bool local);
namespace {
constexpr uint32_t kOthersFlipFrames = 180;
constexpr uint32_t kStageMgrMiiGroup = 0x290;  // SELECTStageMgr: MiiGroup (12, index playerId)
constexpr uint32_t kPaneCharaIcon = 0x808998F9, kPaneCharaIconShadow = 0x80899904, kPaneMiiName = 0x80899913;
constexpr uint32_t kMiiNameMessage = 9501;
constexpr uint32_t kGlobeLocalPlayers = 0x18C;
constexpr uint32_t kGlobePlayers = 0x304, kGlobePlayerSize = 0x1B8, kGlobeMiiGroup = 0x1A8, kGlobeMiiIndex = 0x1AC;

// A MiiGroup of the others' Miis (index k: NetplayLobby::Others()[k]), made with a page: during its
// OnInit, as the page makes its own (the current heap: the section's; at run time the heaps refuse,
// "DAME DAME", eggExpHeap.cpp:174, test others-ww-a). It goes with the page's section.
struct OthersGroup {
    uint32_t owner = 0, group = 0;  // the page it was made with; 0: none
    uint32_t loaded = 0;
    std::array<std::array<uint8_t, NetplayLobby::kMiiBytes>, NetplayLobby::kMaxOthers> mii{};
    std::array<bool, NetplayLobby::kMaxOthers> hasMii{};
    std::array<uint8_t, NetplayLobby::kMaxOthers> defaultMii{};
};
OthersGroup g_vrOthers;     // with SELECTStageMgr (page 0x90), whose section has the VR page
OthersGroup g_globeOthers;  // with GlobeSearch (page 0x8F)

void MakeOthersGroup(CpuContext* ctx, OthersGroup& g, uint32_t owner, const char* what) {
    g = OthersGroup{};
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = 0x98;
    ctx->gpr[4] = 4;
    ctx->gpr[5] = 0;  // the current heap
    MKW_GUEST_FUNC(80229814)(ctx);  // EGG::Heap::Alloc(size, align, heap)
    const uint32_t group = ctx->gpr[3];
    if (NetplayWfcImpl::GuestRam(group)) {
        ctx->gpr[1] = saved.gpr[1] - 0x80;
        ctx->gpr[3] = group;
        MKW_GUEST_FUNC(805F9E78)(ctx);  // MiiGroup::MiiGroup
        ctx->gpr[1] = saved.gpr[1] - 0x80;
        ctx->gpr[3] = group;
        ctx->gpr[4] = NetplayLobby::kMaxOthers;
        ctx->gpr[5] = 4;
        ctx->gpr[6] = 0;  // the current heap, as the pages' own
        MKW_GUEST_FUNC(805FA04C)(ctx);  // MiiGroup::Init
    }
    *ctx = saved;
    if (!NetplayWfcImpl::GuestRam(group) || Memory::Read32(group + NetplayWfcImpl::kMiiGroupCount) != NetplayLobby::kMaxOthers) {
        RT_LOGF("netplay", "wfc: no Mii group for the players past 12 on the %s; it keeps 12\n", what);
        return;
    }
    g.owner = owner;
    g.group = group;
}

// The others' Miis in g's group (made with page `owner`), or 0: list (a turn's 12), or Others.
uint32_t OthersMiiGroup(CpuContext* ctx, OthersGroup& g, uint32_t owner, const std::vector<NetplayLobby::Other>* list = nullptr) {
    if (!g.group || g.owner != owner) return 0;
    const auto& others = list ? *list : NetplayLobby::Others();
    const uint32_t count = uint32_t(std::min<size_t>(others.size(), NetplayLobby::kMaxOthers));
    for (uint32_t k = 0; k < count; ++k) {
        if (k < g.loaded && g.hasMii[k] == others[k].hasMii && g.mii[k] == others[k].mii &&
            g.defaultMii[k] == others[k].defaultMii)
            continue;
        NetplayWfcImpl::LoadMiiInto(ctx, g.group, k, others[k]);
        g.mii[k] = others[k].mii;
        g.hasMii[k] = others[k].hasMii;
        g.defaultMii[k] = others[k].defaultMii;
    }
    g.loaded = std::max(g.loaded, count);
    return g.group;
}

uint32_t OthersMii(uint32_t group, uint32_t k) {
    const uint32_t miis = Memory::Read32(group + 4);
    return NetplayWfcImpl::GuestRam(miis) ? Memory::Read32(miis + k * 4) : 0;
}

// The VR page's rows as FillVRControl filled them, and whether they show the others now.
struct VrRowArgs { bool valid = false; uint32_t player = 0, team = 0, type = 0; bool local = false; };
struct VrFlip {
    uint32_t page = 0, frames = 0;
    bool showingOthers = false;
    std::array<bool, 12> flipped{};
    uint32_t next = 0;  // the first of the others the next turn shows
    std::array<VrRowArgs, 12> rows{};
};
VrFlip g_vrFlip;

void CallSetMiiPane(CpuContext* ctx, uint32_t control, uint32_t pane, uint32_t group, uint32_t index) {
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = control; ctx->gpr[4] = pane; ctx->gpr[5] = group; ctx->gpr[6] = index; ctx->gpr[7] = 2;
    MKW_GUEST_FUNC(8063E3DC)(ctx);
    *ctx = saved;
}

// A row's Mii (index k of MiiGroup group), name and, vr != 0, VR, set as FillVRControl sets them but
// without its animations (it plays the row's appearing again).
void ShowVrRowOn(CpuContext* ctx, uint32_t control, uint32_t group, uint32_t k, uint32_t vr);
void ShowVrRow(CpuContext* ctx, uint32_t page, uint32_t row, uint32_t group, uint32_t k, uint32_t vr) {
    ShowVrRowOn(ctx, page + kVrPageControls + row * kVrPageControlSize, group, k, vr);
}
void ShowVrRowOn(CpuContext* ctx, uint32_t control, uint32_t group, uint32_t k, uint32_t vr) {
    CallSetMiiPane(ctx, control, kPaneCharaIcon, group, k);
    CallSetMiiPane(ctx, control, kPaneCharaIconShadow, group, k);
    // The name: BMG 9501 with the Mii in the Text::Info (as FillVRControl).
    const CpuContext saved = *ctx;
    const uint32_t info = (saved.gpr[1] - 0x200) & ~0xFu;
    for (uint32_t i = 0; i < 0xC4; i += 4) Memory::Write32(info + i, 0);
    Memory::Write32(info + 0x48, OthersMii(group, k));
    ctx->gpr[1] = info - 0x80;
    ctx->gpr[3] = control; ctx->gpr[4] = kPaneMiiName; ctx->gpr[5] = kMiiNameMessage; ctx->gpr[6] = info;
    InvokeIndirectCpu(MKW_GADDR(8063DCBC), ctx);
    *ctx = saved;
    if (vr != 0) {
        SetNumber(ctx, control, kPanePoint, kVrNumberMessage, vr);
        SetNumber(ctx, control, kPanePointShadow, kVrNumberMessage, vr);
    }
}

// A VR page row's own player's VR: this game's, or the lobby's for a player of another game, or the
// stock number (SELECTStageMgr's PlayerInfo +8); 0 for "---".
uint32_t OwnRowVr(uint32_t mgr, uint32_t player, bool local) {
    if (!mgr || player >= 12) return 0;
    const uint32_t info = mgr + kStageMgrInfos + player * 0xC;
    const uint16_t stock = Memory::Read16(info + 8);
    if (stock == 0xFFFF) return 0;
    const uint8_t aid = Memory::Read8(info), slot = Memory::Read8(info + 1);
    uint32_t vr = 0;
    if (local) vr = Netplay::OwnVr();
    else if (slot == 0 && aid < NetplayLobby::kMaxAids) vr = NetplayLobby::Current().vr[aid];
    return vr != 0 ? vr : stock;
}

// The globe's bubbles that show another player's Mii now: their own MiiGroup and index.
struct GlobeFlip {
    uint32_t page = 0, frames = 0, group = 0;
    bool showingOthers = false;
    uint32_t next = 0;  // the first of the others the next turn shows
    std::array<bool, 12> flipped{};
    std::array<uint32_t, 12> ownGroup{}, ownIndex{};
};
GlobeFlip g_globeFlip;
bool VrExtraFrame(CpuContext* ctx, uint32_t page);  // below
bool GlobeExtraFrame(CpuContext* ctx, uint32_t page);  // below
void MakeGlobeExtra(CpuContext* ctx, uint32_t page);

// The bubble's Mii panes, as RandomMatchingPlayer::SetMii 0x80607B58 sets them (chara,
// chara_light_01, chara_light_02) but without the sound it ends with (UIControl::PlaySound): every
// turn played the appearing sound again (user play-test, 09.12.2026).
constexpr uint32_t kPaneChara = 0x80896F83, kPaneCharaLight1 = 0x80896F89, kPaneCharaLight2 = 0x80896F98;
void CallGlobeSetMii(CpuContext* ctx, uint32_t bubble) {
    const uint32_t group = Memory::Read32(bubble + kGlobeMiiGroup), index = Memory::Read32(bubble + kGlobeMiiIndex);
    for (const uint32_t pane : {kPaneChara, kPaneCharaLight1, kPaneCharaLight2}) CallSetMiiPane(ctx, bubble, pane, group, index);
}

bool GlobeBubbleShowing(CpuContext* ctx, uint32_t bubble) {
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = bubble;
    MKW_GUEST_FUNC(80607BE4)(ctx);  // RandomMatchingPlayer::IsShowing
    const bool showing = (ctx->gpr[3] & 0xFF) != 0;
    *ctx = saved;
    return showing;
}

// The bubbles back to their own players (also before the page goes: the others' group goes with the scene).
void GlobeRestore(CpuContext* ctx, uint32_t page) {
    GlobeFlip& g = g_globeFlip;
    if (g.page != page) return;
    for (uint32_t k = 0; k < 12; ++k) {
        if (!g.flipped[k]) continue;
        g.flipped[k] = false;
        const uint32_t bubble = page + kGlobePlayers + k * kGlobePlayerSize;
        if (Memory::Read32(bubble + kGlobeMiiGroup) != g.group) continue;  // the page set it again itself
        Memory::Write32(bubble + kGlobeMiiGroup, g.ownGroup[k]);
        Memory::Write32(bubble + kGlobeMiiIndex, g.ownIndex[k]);
        CallGlobeSetMii(ctx, bubble);
    }
    g.showingOthers = false;
}
}  // namespace

// ---- Players past 12 on the vote page ----
//
// Pages::Vote (page 0x92) has 12 rows (VoteControl, at +0x4C8, 376 bytes each): every 5 frames
// FillVoteControl 0x80643F8C gives a player whose vote came in the next row (+0x1698: rows filled;
// +0x1668 + player * 4: its row, -1 none), and FillVotesCounter 0x80644430 sets "voted / players"
// (BMG 2009 with two numbers, on the control at +0x354). The stock vote only knows this game's view
// of the room (12 players; netplay_lobby.cpp), so players past it voted for nothing (play-test
// 09.12.2026: "1/12, then 12 voters" in a room of 24). Their votes now come with the lobby's Others
// (NetplayLobby::SetVote, from each game's SELECTHandler +30), and:
//  - The counter counts the whole room: the view's votes and players plus the others'.
//  - The rows take turns as the VR page's do: every 3 s the rows of other games' players show the
//    others who voted (their Mii and course: the row's course text, SetMessageAll 0x8063DDB4, and
//    SetMiiPane on chara_icon / chara_icon_sha, without Fill's sound), then their own players again.
//  - The host's roulette counts them: SELECTHandler::DecideTrack 0x80661CE8 draws the winner among
//    the view's votes (Random::NextLimited 0x805555CC, returning to 0x80661DDC), then reads that
//    voter's course. The draw now covers the others too, each with the same odds; when one of them
//    wins, the draw names the view's first voter of another game, whose received vote (SELECTHandler
//    +0x56 + aid * 0x38) becomes the winner's course first. So the decided course (+60) and winner
//    (+62) go out in the first decided packet, as stock (a client keeps the first it gets, and sets
//    the winner's vote to the course as well).
//  - Once decided (SELECTHandler +61, the phase, is 2), the turns stop, and the roulette's winning
//    row (the winner's, +62) shows the other player who voted that course when the row's own player
//    didn't (a random row with no such other stays its own: it came out as that course).
//  - No vote past 12 is lost: the stock host decides as soon as its view has voted
//    (SELECTHandler::PrepareAndExportPacket 0x80661288: the voted aids, +0x3F0, with its own vote,
//    +30, cover the room's aids, and +60 is still -1). While some of the others haven't voted, the
//    host's MenuScene::OnCalc 0x805552C8 (which runs SELECTHandler::Update) sees its own vote as not
//    given yet, so the check waits; up to 20 s after the view was done (an other's own vote page
//    votes random when its time runs out, so they come in; one that never does is not waited for).
//    Its vote is back after OnCalc (its own page, and the next packet, see it).
namespace {
constexpr uint32_t kVoteRows = 0x4C8, kVoteRowSize = 376;
constexpr uint32_t kVoteRowOfPlayer = 0x1668;  // s32[12]
constexpr uint32_t kVoteCounter = 0x354;
constexpr uint32_t kVoteCounterMessage = 2009, kRandomCourseMessage = 4353;
constexpr uint32_t kVotePaneCharaIcon = 0x80899236, kVotePaneCharaIconShadow = 0x80899241;
constexpr uint32_t kStageMgrPlayerCount = 0x284;
constexpr uint32_t kSelectPhase = 61, kSelectWinnerAid = 62;
constexpr uint8_t kSelectPhaseDecided = 2;  // GetWinningCourse / GetWinningVoter answer from then on
constexpr uint32_t kSelectReceived = 0x40, kSelectReceivedSize = 0x38, kSelectReceivedVote = 0x16;  // + aid * size
constexpr uint32_t kVoteRknetSubs = 10524, kVoteRknetSubSize = 88, kVoteRknetSubAids = 72, kVoteRknetSubOwnAid = 89;
constexpr int kVoteNoCourse = -2;

uint32_t VoteRknetSub() {
    const uint32_t controller = Memory::Read32(NetplayWfcImpl::kController);
    if (!NetplayWfcImpl::GuestRam(controller)) return 0;
    return controller + Memory::Read32(controller + kVoteRknetSubs) * kVoteRknetSubSize;
}

// Player p's course vote (SELECTHandler::GetCourseVote): -1 random, kVoteNoCourse none.
int VotePlayerVote(uint32_t handler, uint32_t mgr, uint32_t p) {
    const uint32_t sub = VoteRknetSub();
    if (!sub || p >= 12) return kVoteNoCourse;
    const uint32_t info = mgr + kStageMgrInfos + p * 0xC;
    const uint8_t aid = Memory::Read8(info), slot = Memory::Read8(info + 1);
    if (aid >= 12 || slot >= 2) return kVoteNoCourse;
    const uint8_t vote = aid == Memory::Read8(sub + kVoteRknetSubOwnAid)
                             ? Memory::Read8(handler + NetplayWfcImpl::kSelectOwnVote + slot * 8)
                             : Memory::Read8(handler + kSelectReceived + aid * kSelectReceivedSize + kSelectReceivedVote + slot * 8);
    return vote == NetplayWfcImpl::kSelectNoVote ? kVoteNoCourse : int(int8_t(vote));
}

uint32_t VoteCourseMessage(int course) {
    if (course < 0) return kRandomCourseMessage;
    return course >= 32 ? 9368 + uint32_t(course - 32) : 9300 + uint32_t(course);
}

struct VoteFlip {
    uint32_t page = 0, frames = 0;
    bool showingOthers = false, sawUndecided = false, decided = false, winnerShown = false;
    uint32_t next = 0;
    std::array<bool, 12> flipped{};
    std::array<int, 12> rowPlayer{}, rowVote{};  // each filled row's player and vote, as filled
    VoteFlip() { rowPlayer.fill(-1); rowVote.fill(kVoteNoCourse); }
};
VoteFlip g_voteFlip;

void ShowVoteRow(CpuContext* ctx, uint32_t page, uint32_t row, uint32_t group, uint32_t k, int course) {
    const uint32_t control = page + kVoteRows + row * kVoteRowSize;
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = control; ctx->gpr[4] = VoteCourseMessage(course); ctx->gpr[5] = 0;
    MKW_GUEST_FUNC(8063DDB4)(ctx);  // LayoutUIControl::SetMessageAll
    *ctx = saved;
    CallSetMiiPane(ctx, control, kVotePaneCharaIcon, group, k);
    CallSetMiiPane(ctx, control, kVotePaneCharaIconShadow, group, k);
}

void SetVoteCounter(CpuContext* ctx, uint32_t page, uint32_t voted, uint32_t total) {
    const CpuContext saved = *ctx;
    const uint32_t info = (saved.gpr[1] - 0x200) & ~0xFu;
    for (uint32_t i = 0; i < 0xC4; i += 4) Memory::Write32(info + i, 0);
    Memory::Write32(info + 0, voted);
    Memory::Write32(info + 4, total);
    ctx->gpr[1] = info - 0x80;
    ctx->gpr[3] = page + kVoteCounter; ctx->gpr[4] = kVoteCounterMessage; ctx->gpr[5] = info;
    MKW_GUEST_FUNC(8063DDB4)(ctx);
    *ctx = saved;
}

// The rows of other games' players back to them.
void VoteRestore(CpuContext* ctx, uint32_t page, uint32_t mgr) {
    VoteFlip& g = g_voteFlip;
    for (uint32_t row = 0; row < 12; ++row) {
        if (!g.flipped[row]) continue;
        g.flipped[row] = false;
        if (mgr && g.rowPlayer[row] >= 0)
            ShowVoteRow(ctx, page, row, mgr + kStageMgrMiiGroup, uint32_t(g.rowPlayer[row]), g.rowVote[row]);
    }
    g.showingOthers = false;
}
}  // namespace

// The host's draw of the vote's winner (DecideTrack's Random::NextLimited(voters)): see above.
// (Called from netplay.cpp's Random::NextLimited wrapper, after the draw.)
void NetplayVotePick(CpuContext* ctx, uint32_t voters) {
    if (!Netplay::WfcMenus()) return;
    const NetplayLobby::Group& group = NetplayLobby::Current();
    if (!NetplayLobby::Active() || group.id == 0 || group.myAid != group.hostAid) return;
    const auto& others = NetplayLobby::Others();
    const auto& beyond = NetplayLobby::Beyond();  // past 24: their votes only
    std::vector<uint32_t> voted;  // index k: others[k], or beyond[k - others.size()]
    for (uint32_t k = 0; k < others.size(); ++k)
        if (others[k].voted) voted.push_back(k);
    for (uint32_t k = 0; k < beyond.size(); ++k)
        if (beyond[k].voted) voted.push_back(uint32_t(others.size()) + k);
    if (voted.empty()) return;
    static std::mt19937 random{std::random_device{}()};
    const uint32_t draw = uint32_t(random() % (voters + voted.size()));
    if (draw < voters) {
        RT_LOGF("netplay", "vote: %u vote(s) here and %u past 12; one here wins\n", voters, unsigned(voted.size()));
        return;
    }
    const uint32_t winnerIndex = voted[draw - voters];
    struct { int8_t course; } winner{winnerIndex < others.size() ? others[winnerIndex].course
                                                                  : beyond[winnerIndex - others.size()].course};
    // The view's voters in DecideTrack's order (aids 0-11 of the room; this game's local players at
    // its aid), and the first of another game.
    const uint32_t handler = Memory::Read32(NetplayWfcImpl::kSelectHandler), sub = VoteRknetSub();
    if (!NetplayWfcImpl::GuestRam(handler) || !sub) return;
    const uint32_t aids = Memory::Read32(sub + kVoteRknetSubAids);
    const uint8_t ownAid = Memory::Read8(sub + kVoteRknetSubOwnAid);
    uint32_t index = 0, carrier = 0xFF, carrierIndex = 0;
    for (uint32_t aid = 0; aid < 12; ++aid) {
        if (!(aids & (1u << aid))) continue;
        if (aid == ownAid) {
            for (uint32_t slot = 0; slot < 2; ++slot)
                if (Memory::Read8(handler + NetplayWfcImpl::kSelectOwnVote + slot * 8) != NetplayWfcImpl::kSelectNoVote) ++index;
            continue;
        }
        if (Memory::Read8(handler + kSelectReceived + aid * kSelectReceivedSize + kSelectReceivedVote) == NetplayWfcImpl::kSelectNoVote) continue;
        if (carrier == 0xFF) carrier = aid, carrierIndex = index;
        ++index;
    }
    if (carrier == 0xFF || index != voters) {
        RT_LOGF("netplay", "vote: a player past 12 won, but the view's votes don't match (%u of %u, aid %u); a vote here wins\n",
                index, voters, carrier);
        return;
    }
    Memory::Write8(handler + kSelectReceived + carrier * kSelectReceivedSize + kSelectReceivedVote, uint8_t(winner.course));
    ctx->gpr[3] = carrierIndex;
    RT_LOGF("netplay", "vote: %u vote(s) here and %u past 12; player %u past 12 wins (course %d), on aid %u's row\n", voters,
            unsigned(voted.size()), winnerIndex + 1, int(winner.course), carrier);
}

// The host's hold for the votes past 12 (see above), around MenuScene::OnCalc.
namespace {
constexpr uint32_t kSelectVotedAids = 0x3F0;
constexpr uint8_t kSelectPhaseVoting = 1;
constexpr auto kVoteHoldMost = std::chrono::seconds(20);
struct VoteHold {
    bool masked = false;
    uint8_t own = 0;
    uint32_t handler = 0;
    std::chrono::steady_clock::time_point since{};
    bool gaveUp = false;
};
VoteHold g_voteHold;
}  // namespace

void NetplayVoteHoldBefore() {
    VoteHold& h = g_voteHold;
    h.masked = false;
    const NetplayLobby::Group& group = NetplayLobby::Current();
    if (!NetplayLobby::Active() || group.id == 0 || group.myAid != group.hostAid) return;
    const uint32_t handler = Memory::Read32(NetplayWfcImpl::kSelectHandler), sub = VoteRknetSub();
    if (!NetplayWfcImpl::GuestRam(handler) || !sub) return;
    const uint8_t own = Memory::Read8(handler + NetplayWfcImpl::kSelectOwnVote);
    const bool voting = Memory::Read8(handler + kSelectPhase) == kSelectPhaseVoting &&
                        int8_t(Memory::Read8(handler + NetplayWfcImpl::kSelectCourse)) == -1 && own != NetplayWfcImpl::kSelectNoVote;
    const uint32_t aids = Memory::Read32(sub + kVoteRknetSubAids);
    const uint32_t votedAids = Memory::Read32(handler + kSelectVotedAids) | 1u << Memory::Read8(sub + kVoteRknetSubOwnAid);
    if (!voting || (votedAids & aids) != aids) {  // not deciding this frame anyway
        h.since = {};
        h.gaveUp = false;
        return;
    }
    const auto& others = NetplayLobby::Others();
    uint32_t waiting = 0;
    for (const NetplayLobby::Other& other : others) waiting += other.voted ? 0 : 1;
    for (const NetplayLobby::Vote& vote : NetplayLobby::Beyond()) waiting += vote.voted ? 0 : 1;
    if (waiting == 0 || h.gaveUp) return;
    const auto now = std::chrono::steady_clock::now();
    if (h.since == std::chrono::steady_clock::time_point{}) {
        h.since = now;
        RT_LOGF("netplay", "vote: every vote here is in; waiting for %u vote(s) past 12\n", waiting);
    }
    if (now - h.since >= kVoteHoldMost) {
        h.gaveUp = true;
        RT_LOGF("netplay", "vote: %u vote(s) past 12 still missing after 20 s; deciding without them\n", waiting);
        return;
    }
    h.masked = true;
    h.own = own;
    h.handler = handler;
    Memory::Write8(handler + NetplayWfcImpl::kSelectOwnVote, NetplayWfcImpl::kSelectNoVote);
}

void NetplayVoteHoldAfter() {
    VoteHold& h = g_voteHold;
    if (!h.masked) return;
    h.masked = false;
    if (Memory::Read8(h.handler + NetplayWfcImpl::kSelectOwnVote) == NetplayWfcImpl::kSelectNoVote)
        Memory::Write8(h.handler + NetplayWfcImpl::kSelectOwnVote, h.own);
}

// Pages::Vote::BeforeControlUpdate: the counter, the turns and the winning row (see above).
void NetplayVotePageFrame(CpuContext* ctx, uint32_t page) {
    VoteFlip& g = g_voteFlip;
    if (g.page != page) g = VoteFlip{}, g.page = page;
    const NetplayLobby::Group& group = NetplayLobby::Current();
    if (!NetplayLobby::Active() || group.id == 0) return;
    const uint32_t mgr = PageOf(CurrentSection(), kPageSelectStageMgr);
    const uint32_t handler = Memory::Read32(NetplayWfcImpl::kSelectHandler);
    if (!mgr || !NetplayWfcImpl::GuestRam(handler)) return;
    const auto& others = NetplayLobby::Others();
    const uint32_t players = std::min<uint32_t>(Memory::Read32(mgr + kStageMgrPlayerCount), 12);
    const bool decided = Memory::Read8(handler + kSelectPhase) == kSelectPhaseDecided;
    if (!decided) {
        g.sawUndecided = true;
        g.decided = false;
        g.winnerShown = false;
    }
    // The rows filled so far, and what they show.
    uint32_t votedHere = 0;
    for (uint32_t p = 0; p < players; ++p) {
        const int32_t row = int32_t(Memory::Read32(page + kVoteRowOfPlayer + p * 4));
        if (row < 0 || row >= 12) continue;
        ++votedHere;
        if (g.rowPlayer[row] != int(p)) {
            g.rowPlayer[row] = int(p);
            g.rowVote[row] = VotePlayerVote(handler, mgr, p);
            g.flipped[row] = false;
        }
    }
    std::vector<uint32_t> voted;
    for (uint32_t k = 0; k < others.size() && k < NetplayLobby::kMaxOthers; ++k)
        if (others[k].voted) voted.push_back(k);
    const auto& beyond = NetplayLobby::Beyond();  // past 24: their votes count too
    uint32_t votedBeyond = 0;
    for (const NetplayLobby::Vote& vote : beyond) votedBeyond += vote.voted ? 1 : 0;
    if (!others.empty()) {
        const uint32_t all = votedHere + uint32_t(voted.size()) + votedBeyond,
                       total = players + uint32_t(others.size() + beyond.size());
        SetVoteCounter(ctx, page, all, total);
        static uint32_t lastCounter = 0, logged = 0;
        if ((all << 16 | total) != lastCounter && logged < 30) {
            lastCounter = all << 16 | total;
            ++logged;
            RT_LOGF("netplay", "vote page: %u/%u voted (%u/%u here, %u/%u past 12, %u/%u past 24)\n", all, total, votedHere,
                    players, unsigned(voted.size()), unsigned(others.size()), votedBeyond, unsigned(beyond.size()));
        }
    }
    if (decided && g.sawUndecided && !g.decided) {
        g.decided = true;
        VoteRestore(ctx, page, mgr);
    }
    if (decided && g.sawUndecided && !g.winnerShown) {
        // The roulette: its rows back to their players (above), and the winning row, once the page has
        // filled it (the host may decide before every row is in), to the other player who voted the
        // decided course when its own player didn't.
        const int course = int(int8_t(Memory::Read8(handler + NetplayWfcImpl::kSelectCourse)));
        const uint8_t winnerAid = Memory::Read8(handler + kSelectWinnerAid);
        int winnerRow = -1;
        for (uint32_t p = 0; p < players; ++p) {
            const uint32_t info = mgr + kStageMgrInfos + p * 0xC;
            if (Memory::Read8(info) == winnerAid && Memory::Read8(info + 1) == 0)
                winnerRow = int32_t(Memory::Read32(page + kVoteRowOfPlayer + p * 4));
        }
        if (winnerRow < 0 || winnerRow >= 12) return;  // not filled yet
        g.winnerShown = true;
        if (g.rowVote[winnerRow] == course || voted.empty()) return;
        // The other player who voted this course; else, when the row's own vote was a course, one who
        // voted random (it came out as this course). A random row with no such other stays its own.
        int shown = -1;
        for (const uint32_t k : voted)
            if (shown < 0 && others[k].course == course) shown = int(k);
        for (const uint32_t k : voted)
            if (shown < 0 && g.rowVote[winnerRow] >= 0 && others[k].course < 0) shown = int(k);
        const uint32_t othersGroup = OthersMiiGroup(ctx, g_vrOthers, mgr);
        if (shown < 0 || !othersGroup) return;
        ShowVoteRow(ctx, page, uint32_t(winnerRow), othersGroup, uint32_t(shown), others[shown].course);
        RT_LOGF("netplay", "vote: the winning row %d shows player %d past 12 (course %d)\n", winnerRow, shown + 1, course);
        return;
    }
    if (decided) return;
    const uint32_t count = uint32_t(voted.size());
    if (count == 0 && !g.showingOthers) return;
    if (++g.frames < kOthersFlipFrames && count != 0) return;
    g.frames = 0;
    if (g.showingOthers || count == 0) {
        VoteRestore(ctx, page, mgr);
        return;
    }
    const uint32_t othersGroup = OthersMiiGroup(ctx, g_vrOthers, mgr);
    if (!othersGroup) return;
    const uint32_t sub = VoteRknetSub();
    const uint8_t ownAid = sub ? Memory::Read8(sub + kVoteRknetSubOwnAid) : 0xFF;
    if (g.next >= count) g.next = 0;
    const uint32_t first = g.next;
    uint32_t shown = 0;
    for (uint32_t row = 0; row < 12 && g.next < count; ++row) {
        const int p = g.rowPlayer[row];
        if (p < 0 || Memory::Read8(mgr + kStageMgrInfos + uint32_t(p) * 0xC) == ownAid) continue;  // this game's own rows stay
        const uint32_t k = voted[g.next];
        ShowVoteRow(ctx, page, row, othersGroup, k, others[k].course);
        g.flipped[row] = true;
        ++g.next, ++shown;
    }
    if (g.next >= count) g.next = 0;
    g.showingOthers = shown != 0;
    static uint32_t logged = 0;
    if (shown && logged++ < 6)
        RT_LOGF("netplay", "vote page: %u row(s) show the votes of players past 12 (%u-%u of %u), then their own again\n", shown,
                first + 1, first + shown, count);
}

void VrPageRow(uint32_t page, uint32_t index, uint32_t player, uint32_t team, uint32_t type, bool local) {
    if (index >= 12) return;
    if (g_vrFlip.page != page) g_vrFlip = VrFlip{page};
    g_vrFlip.rows[index] = VrRowArgs{true, player, team, type, local};
}

// Pages::VR::AfterControlUpdate: every 3 s the first rows switch between their players and the others.
extern "C" void Netplay_VrPageAfterControlUpdate_8064aac4(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(8064AAC4)(ctx);
    if (!Netplay::WfcMenus()) return;
    VrFlip& g = g_vrFlip;
    if (VrExtraFrame(ctx, page)) return;  // 24 rows in 3 columns (below): no turns
    if (g.page != page) return;  // no row filled on this page yet
    const auto& others = NetplayLobby::Others();
    const uint32_t count = uint32_t(std::min<size_t>(others.size(), 12));
    if (count == 0 && !g.showingOthers) return;
    if (++g.frames < kOthersFlipFrames && count != 0) return;
    g.frames = 0;
    if (!g.showingOthers && count != 0) {
        const uint32_t group = OthersMiiGroup(ctx, g_vrOthers, PageOf(CurrentSection(), kPageSelectStageMgr));
        if (!group) return;
        // The page's rows show the next of the others; with fewer rows than others, they take turns.
        if (g.next >= count) g.next = 0;
        const uint32_t first = g.next;
        uint32_t shown = 0;
        for (uint32_t row = 0; row < 12 && g.next < count; ++row) {
            if (!g.rows[row].valid || g.rows[row].local) continue;  // this game's own rows stay
            ShowVrRow(ctx, page, row, group, g.next, g.rows[row].type == 1 ? others[g.next].vr : 0);
            g.flipped[row] = true;
            ++g.next, ++shown;
        }
        if (g.next >= count) g.next = 0;
        g.showingOthers = shown != 0;
        static uint32_t logged = 0;
        if (shown && logged++ < 6)
            RT_LOGF("netplay", "vr page: %u row(s) show players %u-%u past 12 (then their own again)\n", shown, first + 1,
                    first + shown);
    } else if (g.showingOthers) {
        // Back to the rows' own players (the page's MiiGroup: SELECTStageMgr +0x290, index playerId).
        const uint32_t mgr = PageOf(CurrentSection(), kPageSelectStageMgr);
        for (uint32_t row = 0; row < 12; ++row) {
            if (!g.flipped[row]) continue;
            g.flipped[row] = false;
            const VrRowArgs& own = g.rows[row];
            if (!mgr || own.player >= 12) continue;
            ShowVrRow(ctx, page, row, mgr + kStageMgrMiiGroup, own.player,
                      own.type == 1 ? OwnRowVr(mgr, own.player, own.local) : 0);
        }
        g.showingOthers = false;
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8064AAC4, Netplay_VrPageAfterControlUpdate_8064aac4, "Netplay_VrPageAfterControlUpdate_8064aac4");

// Pages::GlobeSearch::AfterControlUpdate: every 3 s the showing bubbles switch to the others and back.
extern "C" void Netplay_GlobeAfterControlUpdate_806092c0(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(806092C0)(ctx);
    if (!Netplay::WfcMenus()) return;
    GlobeFlip& g = g_globeFlip;
    if (g.page != page) {
        g = GlobeFlip{page};
    }
    if (GlobeExtraFrame(ctx, page)) {  // the second ring and row (below) show them
        if (g.showingOthers) GlobeRestore(ctx, page);
        return;
    }
    const auto& others = NetplayLobby::Others();
    const uint32_t count = uint32_t(std::min<size_t>(others.size(), 12));
    if (count == 0 && !g.showingOthers) return;
    if (++g.frames < kOthersFlipFrames && count != 0) return;
    g.frames = 0;
    if (g.showingOthers || count == 0) {
        GlobeRestore(ctx, page);
        return;
    }
    const uint32_t group = OthersMiiGroup(ctx, g_globeOthers, page);
    if (!group) return;
    g.group = group;
    // The showing bubbles show the next of the others; with fewer bubbles than others, they take turns.
    if (g.next >= count) g.next = 0;
    const uint32_t first = g.next;
    uint32_t shown = 0;
    // Not this game's own bubbles: the first GlobeSearch +0x18C (its local players, the licence's Mii
    // in BeforeControlUpdate 0x80608D6C); the others' come after them. Play-test 09.12.2026: an other's
    // Mii covered the player's own, even before anyone was found.
    const uint32_t locals = std::min<uint32_t>(Memory::Read32(page + kGlobeLocalPlayers), 12);
    for (uint32_t b = locals; b < 12 && g.next < count; ++b) {
        const uint32_t bubble = page + kGlobePlayers + b * kGlobePlayerSize;
        if (!GlobeBubbleShowing(ctx, bubble)) continue;
        g.ownGroup[b] = Memory::Read32(bubble + kGlobeMiiGroup);
        g.ownIndex[b] = Memory::Read32(bubble + kGlobeMiiIndex);
        Memory::Write32(bubble + kGlobeMiiGroup, group);
        Memory::Write32(bubble + kGlobeMiiIndex, g.next);
        CallGlobeSetMii(ctx, bubble);
        g.flipped[b] = true;
        ++g.next, ++shown;
    }
    if (g.next >= count) g.next = 0;
    g.showingOthers = shown != 0;
    static uint32_t logged = 0;
    if (shown && logged++ < 6)
        RT_LOGF("netplay", "globe: %u bubble(s) show players %u-%u past 12 (then their own again)\n", shown, first + 1,
                first + shown);
}
REGISTER_NATIVE_WRAPPER_AS(0x806092C0, Netplay_GlobeAfterControlUpdate_806092c0, "Netplay_GlobeAfterControlUpdate_806092c0");

// SELECTStageMgr::OnInit / GlobeSearch::OnInit: the Mii group for the players past 12, with the page's own.
extern "C" void Netplay_SelectStageMgrOnInit_8064fcfc(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(8064FCFC)(ctx);
    if (Netplay::WfcMenus()) MakeOthersGroup(ctx, g_vrOthers, page, "VR page");
}
REGISTER_NATIVE_WRAPPER_AS(0x8064FCFC, Netplay_SelectStageMgrOnInit_8064fcfc, "Netplay_SelectStageMgrOnInit_8064fcfc");

// Pages::Vote::BeforeControlUpdate and the host's draw in DecideTrack: the vote page past 12.
extern "C" void Netplay_VoteBeforeControlUpdate_806437e8(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(806437E8)(ctx);
    if (Netplay::WfcMenus()) NetplayVotePageFrame(ctx, page);
}
REGISTER_NATIVE_WRAPPER_AS(0x806437E8, Netplay_VoteBeforeControlUpdate_806437e8, "Netplay_VoteBeforeControlUpdate_806437e8");
extern "C" void Netplay_MenuSceneOnCalc_805552c8(CpuContext* ctx) {
    const bool wfc = Netplay::WfcMenus();
    if (wfc) NetplayVoteHoldBefore();
    MKW_GUEST_NEXT(805552C8)(ctx);
    if (wfc) NetplayVoteHoldAfter();
}
REGISTER_NATIVE_WRAPPER_AS(0x805552C8, Netplay_MenuSceneOnCalc_805552c8, "Netplay_MenuSceneOnCalc_805552c8");
extern "C" void Netplay_GlobeOnInit_80608268(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(80608268)(ctx);
    if (Netplay::WfcMenus()) {
        MakeOthersGroup(ctx, g_globeOthers, page, "globe");
        if (g_globeOthers.group) MakeGlobeExtra(ctx, page);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x80608268, Netplay_GlobeOnInit_80608268, "Netplay_GlobeOnInit_80608268");

// Pages::GlobeSearch::BeforeExitAnimations / OnActivate: its bubbles back to their own Miis.
extern "C" void Netplay_GlobeBeforeExit_80608d1c(CpuContext* ctx) {
    GlobeRestore(ctx, ctx->gpr[3]);
    MKW_GUEST_NEXT(80608D1C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80608D1C, Netplay_GlobeBeforeExit_80608d1c, "Netplay_GlobeBeforeExit_80608d1c");
extern "C" void Netplay_GlobeOnActivate_80608494(CpuContext* ctx) {
    GlobeRestore(ctx, ctx->gpr[3]);
    MKW_GUEST_NEXT(80608494)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x80608494, Netplay_GlobeOnActivate_80608494, "Netplay_GlobeOnActivate_80608494");

// Pages::VR::FillVRControl(page, index, playerId, team, type, isLocal): type 1 shows the VR.
extern "C" void Netplay_FillVrControl_8064ab08(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3], index = ctx->gpr[4], player = ctx->gpr[5];
    const uint32_t type = ctx->gpr[7] & 0xFF;
    const bool local = (ctx->gpr[8] & 0xFF) != 0;
    VrPageRow(page, index, player, ctx->gpr[6], type, local);
    MKW_GUEST_NEXT(8064AB08)(ctx);
    if (!Netplay::WfcMenus() || type != 1 || index >= 12 || player >= 12) return;
    const uint32_t mgr = PageOf(CurrentSection(), kPageSelectStageMgr);
    if (!mgr) return;
    const uint32_t info = mgr + kStageMgrInfos + player * 0xC;
    if (Memory::Read16(info + 8) == 0xFFFF) return;  // the stock "---"
    const uint8_t aid = Memory::Read8(info), slot = Memory::Read8(info + 1);
    uint32_t vr = 0;
    if (local) vr = Netplay::OwnVr();
    else if (slot == 0 && aid < NetplayLobby::kMaxAids) vr = NetplayLobby::Current().vr[aid];
    if (vr == 0) return;  // keep the stock number (a game of an older lobby, a second local player)
    const uint32_t control = page + kVrPageControls + index * kVrPageControlSize;
    SetNumber(ctx, control, kPanePoint, kVrNumberMessage, vr);
    SetNumber(ctx, control, kPanePointShadow, kVrNumberMessage, vr);
    static uint32_t logged = 0;
    if (logged < 24) {
        ++logged;
        RT_LOGF("netplay", "vr page: row %u (player %u, aid %u%s) shows VR %u\n", index, player, unsigned(aid),
                local ? ", this game" : "", vr);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8064AB08, Netplay_FillVrControl_8064ab08, "Netplay_FillVrControl_8064ab08");

// The licence's WFC records (page, row, control): row 0 is the VR.
extern "C" void Netplay_FillWfcRecords_8085fc0c(CpuContext* ctx) {
    const uint32_t row = ctx->gpr[4], control = ctx->gpr[5];
    MKW_GUEST_NEXT(8085FC0C)(ctx);
    if (row != 0 || !control) return;
    const uint32_t vr = Netplay::OwnVr();
    if (vr <= 9999) return;  // the licence's own number is right
    SetNumber(ctx, control, kPaneScore, kRecordsVrMessage, vr);
    RT_LOGF("netplay", "vr: WFC records show VR %u\n", vr);
}
REGISTER_NATIVE_WRAPPER_AS(0x8085FC0C, Netplay_FillWfcRecords_8085fc0c, "Netplay_FillWfcRecords_8085fc0c");

// LayoutUIControl::SetTextBoxMessage(control, pane, bmg, info). The Worldwide VS / Battle page (0x8C)
// puts the licence's u16 VR on its VS button in OnInit (message 4202, the call returning to
// 0x8064C37C); the full VR replaces it there (the user's play-test: 5000 there, 250000 on the VR page).
extern "C" void Netplay_SetTextBoxMessage_8063dcbc(CpuContext* ctx) {
    if (uint32_t(ctx->lr) == 0x8064C37Cu && ctx->gpr[5] == 4202 && Netplay::WfcMenus()) {
        const uint32_t info = ctx->gpr[6];
        const uint32_t vr = Netplay::OwnVr();
        if (info && vr != Memory::Read32(info)) {
            RT_LOGF("netplay", "vr: the Worldwide VS button shows VR %u (the licence's %u)\n", vr, Memory::Read32(info));
            Memory::Write32(info, vr);
        }
    }
    MKW_GUEST_NEXT(8063DCBC)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8063DCBC, Netplay_SetTextBoxMessage_8063dcbc, "Netplay_SetTextBoxMessage_8063dcbc");


// ---- The Worldwide globe's second ring and row (16.12.2026) ----
//
// Play-test 16.12.2026: the globe's turns (every 3 s the bubbles switch to the players past 12) were
// "messy"; the friend room shows them in a second row. The globe (Pages::GlobeSearch) has 12
// RandomMatchingPlayer bubbles (0x1B8 each, constructor 0x80607158, Load(bubble, index) 0x80607224):
// while it searches they sit on a ring around the globe (radius 140, 30 degrees apart; position +404,
// +408 in the layout's units, written to the bubble's pane +392 at the end of its calc 0x806074C0,
// x times 0.73 on a wide screen), and once the room is complete they fly into a row at the top
// (state +396: 2 circling, 3 flying, 4 there; y 141, 68.4 apart). Their animation group 4 is 0
// hidden, 1 appearing, 2 shown, 3 going (IsShowing 0x80607BE4).
//
// Here the page gets 12 more bubbles, made in its OnInit (its control group 16 + 12, the current
// heap, as its Mii group for the others): the players past 12 (NetplayLobby::Others) show in them
// as the others' Miis (g_globeOthers), on an outer ring between the first ring's bubbles while it
// searches and in a second row under the first once the first flies up. Their state stays 1, and
// this code moves them (a little each frame, so they glide). The 3 s turns stay for a room past 24
// (there are no more bubbles).
namespace {
constexpr uint32_t kGlobeExtra = 12, kGlobeStockControls = 16;
constexpr uint32_t kGlobeBubbleState = 396, kGlobeBubblePos = 404;
constexpr float kGlobeOuterRadius = 192.0f, kGlobeRowY = 141.0f, kGlobeRowGap = 64.0f, kGlobeRowStep = 68.4f;
struct GlobeExtra {
    uint32_t page = 0;
    std::array<uint32_t, kGlobeExtra> bubble{};
    std::array<bool, kGlobeExtra> shown{};
    std::array<float, kGlobeExtra> x{}, y{};
    uint32_t frames = 0;
    bool row = false;
};
GlobeExtra g_globeExtra;

uint32_t GlobeCall(CpuContext* ctx, uint32_t fn, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0, uint32_t r6 = 0) {
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = r5; ctx->gpr[6] = r6;
    switch (fn) {
    case 0x80229814: MKW_GUEST_FUNC(80229814)(ctx); break;  // EGG::Heap::Alloc(size, align, heap)
    case 0x80607158: MKW_GUEST_FUNC(80607158)(ctx); break;  // RandomMatchingPlayer::RandomMatchingPlayer
    case 0x8060246C: MKW_GUEST_FUNC(8060246C)(ctx); break;  // Page::AddControl(page, index, control, 0)
    case 0x80607224: MKW_GUEST_FUNC(80607224)(ctx); break;  // RandomMatchingPlayer::Load(bubble, index)
    case 0x8063D74C: MKW_GUEST_FUNC(8063D74C)(ctx); break;  // UIControl::PlaySound(control, id, -1)
    default: break;
    }
    const uint32_t result = ctx->gpr[3];
    *ctx = saved;
    return result;
}

// A bubble's animation group 4 to anim (1 appearing, 3 going), from its start.
void GlobeBubbleAnim(CpuContext* ctx, uint32_t bubble, uint32_t anim) {
    const uint32_t groups = Memory::Read32(bubble + 152);
    if (!NetplayWfcImpl::GuestRam(groups)) return;
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = groups + 4 * 68;
    ctx->gpr[4] = anim;
    ctx->fpr[1].d = 0.0;
    MKW_GUEST_FUNC(8063C91C)(ctx);  // AnimationGroup::PlayAnimationAtFrame
    *ctx = saved;
}
uint32_t GlobeBubbleAnimNow(uint32_t bubble) {
    const uint32_t groups = Memory::Read32(bubble + 152);
    return NetplayWfcImpl::GuestRam(groups) ? Memory::Read32(groups + 4 * 68 + 56) : 0;
}

void GlobeWritePos(uint32_t bubble, float x, float y) {
    uint32_t bits;
    std::memcpy(&bits, &x, 4);
    Memory::Write32(bubble + kGlobeBubblePos, bits);
    std::memcpy(&bits, &y, 4);
    Memory::Write32(bubble + kGlobeBubblePos + 4, bits);
}

void MakeGlobeExtra(CpuContext* ctx, uint32_t page) {
    g_globeExtra = GlobeExtra{};
    uint32_t made = 0;
    for (uint32_t k = 0; k < kGlobeExtra; ++k) {
        const uint32_t bubble = GlobeCall(ctx, 0x80229814, kGlobePlayerSize, 4, 0);
        if (!NetplayWfcImpl::GuestRam(bubble)) break;
        GlobeCall(ctx, 0x80607158, bubble);
        GlobeCall(ctx, 0x8060246C, page, kGlobeStockControls + k, bubble, 0);
        GlobeCall(ctx, 0x80607224, bubble, k);
        g_globeExtra.bubble[k] = bubble;
        ++made;
    }
    if (made == kGlobeExtra) g_globeExtra.page = page;
    RT_LOGF("netplay", "globe: %u more bubble(s) for the players past 12%s\n", made,
            made == kGlobeExtra ? "" : " (not all: none are used)");
}

int GlobeExtraIndex(uint32_t bubble) {
    if (!g_globeExtra.page) return -1;
    for (uint32_t k = 0; k < kGlobeExtra; ++k)
        if (g_globeExtra.bubble[k] == bubble) return int(k);
    return -1;
}

// Each frame (GlobeSearch::AfterControlUpdate): who shows, and where they go. True: the extra
// bubbles show the others (the page's own turns stay off).
bool GlobeExtraFrame(CpuContext* ctx, uint32_t page) {
    GlobeExtra& g = g_globeExtra;
    if (g.page != page) return false;
    const auto& others = NetplayLobby::Others();
    const uint32_t count = uint32_t(std::min<size_t>(others.size(), kGlobeExtra));
    if (others.size() > kGlobeExtra) return false;  // more than fit: the turns
    const uint32_t group = OthersMiiGroup(ctx, g_globeOthers, page);
    if (!group) return true;
    // Only with the page's own bubbles (play-test 18.12.2026: they showed on the globe behind the
    // character pages, before the search; the stock ones wait for it).
    bool stockShowing = false;
    for (uint32_t i = 0; i < 12 && !stockShowing; ++i)
        stockShowing = GlobeBubbleShowing(ctx, page + kGlobePlayers + i * kGlobePlayerSize);
    // The first row flies up once the room is complete: the second follows.
    const uint32_t first = page + kGlobePlayers;
    if (!g.row && Memory::Read32(first + kGlobeBubbleState) >= 2) {
        g.row = true;
        RT_LOGF("netplay", "globe: the %u bubble(s) past 12 go to a second row\n", count);
    }
    const bool refresh = (++g.frames % 60) == 0;  // the others' order can change
    uint32_t appeared = 0;
    for (uint32_t k = 0; k < kGlobeExtra; ++k) {
        const uint32_t bubble = g.bubble[k];
        const bool want = k < count && stockShowing;
        const float angle = 1.5707963f - (float(k) + 0.5f) * 0.5235988f;
        if (want && !g.shown[k]) {
            g.shown[k] = true;
            g.x[k] = kGlobeOuterRadius * std::cos(angle);
            g.y[k] = kGlobeOuterRadius * std::sin(angle);
            Memory::Write32(bubble + kGlobeMiiGroup, group);
            Memory::Write32(bubble + kGlobeMiiIndex, k);
            CallGlobeSetMii(ctx, bubble);
            Memory::Write32(bubble + kGlobeBubbleState, 1);
            const uint32_t now = GlobeBubbleAnimNow(bubble);
            if (now == 0 || now == 3) GlobeBubbleAnim(ctx, bubble, 1);
            ++appeared;
        } else if (!want && g.shown[k]) {
            g.shown[k] = false;
            const uint32_t now = GlobeBubbleAnimNow(bubble);
            if (now == 1 || now == 2) GlobeBubbleAnim(ctx, bubble, 3);
        } else if (want && refresh) {
            Memory::Write32(bubble + kGlobeMiiGroup, group);
            Memory::Write32(bubble + kGlobeMiiIndex, k);
            CallGlobeSetMii(ctx, bubble);
        }
        if (!g.shown[k]) continue;
        const float tx = g.row ? kGlobeRowStep * (float(k) - 0.5f * float(count - 1)) : kGlobeOuterRadius * std::cos(angle);
        const float ty = g.row ? kGlobeRowY - kGlobeRowGap : kGlobeOuterRadius * std::sin(angle);
        g.x[k] += (tx - g.x[k]) * 0.12f;
        g.y[k] += (ty - g.y[k]) * 0.12f;
    }
    if (g.frames % 120 == 0 && count) {
        static uint32_t posLogged = 0;
        const uint32_t pane = Memory::Read32(g.bubble[0] + 392), last = Memory::Read32(g.bubble[count - 1] + 392);
        auto f = [](uint32_t a) { const uint32_t v = Memory::Read32(a); float x; std::memcpy(&x, &v, 4); return x; };
        if (posLogged++ < 12 && NetplayWfcImpl::GuestRam(pane) && NetplayWfcImpl::GuestRam(last))
            RT_LOGF("netplay", "globe: %s; bubble 1 at %.0f,%.0f, bubble %u at %.0f,%.0f, showing %u (anim %u)\n",
                    g.row ? "second row" : "outer ring", f(pane + 44), f(pane + 48), count, f(last + 44), f(last + 48),
                    unsigned(GlobeBubbleShowing(ctx, g.bubble[0])), GlobeBubbleAnimNow(g.bubble[0]));
    }
    if (appeared) {
        GlobeCall(ctx, 0x8063D74C, g.bubble[0], 58, uint32_t(-1));  // the stock bubbles' appearing sound
        static uint32_t logged = 0;
        if (logged++ < 8) RT_LOGF("netplay", "globe: %u more player(s) past 12 show (%u in all)\n", appeared, count);
    }
    return true;
}
}  // namespace


// RandomMatchingPlayer's calc: the extra bubbles' places (written before it puts them on the pane).
extern "C" void Netplay_GlobeBubbleCalc_806074c0(CpuContext* ctx) {
    const int k = GlobeExtraIndex(ctx->gpr[3]);
    if (k >= 0) {
        Memory::Write32(ctx->gpr[3] + kGlobeBubbleState, 1);
        GlobeWritePos(ctx->gpr[3], g_globeExtra.x[k], g_globeExtra.y[k]);
    }
    MKW_GUEST_NEXT(806074C0)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x806074C0, Netplay_GlobeBubbleCalc_806074c0, "Netplay_GlobeBubbleCalc_806074c0");

// ---- The VR page's rows past 12 (16.12.2026) ----
//
// The VR page (Pages::VR, OnInit 0x8064A58C) has 12 rows (LayoutUIControl, 0x174 each, at +0x7B8;
// control group 15, rows at 3-14), in 2 columns of 6 (x -130 / 130, y 140 down by 40: the control's
// position +0x04 x, +0x08 y, +0x10/+0x14 scale, and the same at +0x1C as loaded). A row stays hidden
// (+0x80) until FillVRControl fills it. The page gets 12 more rows, loaded as its own (the layout's
// variant of the same index, anims 0/1/1), and with players past 12 all 24 go in 3 columns of 8 at
// two thirds of their size: the others (NetplayLobby::Others) in the new rows, as ShowVrRow fills a
// row. Past 24 the new rows take turns (NetplayWfcImpl::OthersTurns, 18.12.2026: a friend room of 42
// showed 24).
namespace {
constexpr uint32_t kVrExtra = 12, kVrStockControls = 15;
constexpr uint32_t kControlHidden = 0x80, kControlPos = 0x04, kControlLoadedPos = 0x1C;
constexpr float kVrColumn = 172.0f, kVrTop = 140.0f, kVrLine = 26.4f, kVrScale = 0.66f;
struct VrExtra {
    uint32_t page = 0;
    std::array<uint32_t, kVrExtra> row{};
    std::array<bool, kVrExtra> shown{};
    std::array<float, 12> stockX{}, stockY{};
    uint32_t frames = 0;
    bool laidOut = false;
    NetplayWfcImpl::OthersTurns turns;  // past 24
};
VrExtra g_vrExtra;

// A control's animation groups' current animations (each group 68 bytes, the animation at +56).
std::string AnimIds(uint32_t control) {
    const uint32_t groups = Memory::Read32(control + 152), count = Memory::Read32(control + 156);
    if (!NetplayWfcImpl::GuestRam(groups)) return "-";
    std::string text;
    for (uint32_t i = 0; i < std::min<uint32_t>(count, 8); ++i)
        text += (i ? "/" : "") + std::to_string(int32_t(Memory::Read32(groups + i * 68 + 56)));
    return text + " (" + std::to_string(count) + ")";
}

float ReadF(uint32_t a) { const uint32_t v = Memory::Read32(a); float x; std::memcpy(&x, &v, 4); return x; }
void WriteF(uint32_t a, float x) { uint32_t v; std::memcpy(&v, &x, 4); Memory::Write32(a, v); }
void PlaceControl(uint32_t control, float x, float y, float scale) {
    for (const uint32_t at : {kControlPos, kControlLoadedPos}) {
        WriteF(control + at, x);
        WriteF(control + at + 4, y);
        WriteF(control + at + 0xC, scale);
        WriteF(control + at + 0x10, scale);
    }
}
void VrRowAnim(CpuContext* ctx, uint32_t control, uint32_t group, uint32_t anim) {
    const uint32_t groups = Memory::Read32(control + 152);
    if (!NetplayWfcImpl::GuestRam(groups)) return;
    const CpuContext saved = *ctx;
    ctx->gpr[1] = saved.gpr[1] - 0x80;
    ctx->gpr[3] = groups + group * 68;
    ctx->gpr[4] = anim;
    ctx->fpr[1].d = ReadF(0x808998A8);  // the page's start frame
    MKW_GUEST_FUNC(8063C91C)(ctx);  // AnimationGroup::PlayAnimationAtFrame
    *ctx = saved;
}

// What FillVRControl sets on a row besides its Mii, name and number (play-test 18.12.2026: the new
// rows were red, with no "Race Rating"): the team panes red_null / blue_null (both hidden without
// teams; Others carry no team, so the new rows show none) and the label under the number, pts_2 /
// pts_sha_2 (BMG 9700 "Race Rating", 9701 for a battle's rating), SetPaneVisible 0x8063E54C and
// SetMessage 0x8063DCBC. The names are the page's own strings (checked before use).
constexpr uint32_t kVrPaneRed = 0x80899940, kVrPaneBlue = 0x80899949, kVrPaneLabel = 0x80899930, kVrPaneLabelShadow = 0x80899936;
constexpr uint32_t kVrLabelRace = 9700, kVrLabelBattle = 9701;
bool GuestNameIs(uint32_t address, const char* name) {
    for (uint32_t i = 0;; ++i) {
        if (Memory::Read8(address + i) != uint8_t(name[i])) return false;
        if (name[i] == 0) return true;
    }
}
void VrRowLooks(CpuContext* ctx, uint32_t row, uint32_t label) {
    static const bool names = GuestNameIs(kVrPaneRed, "red_null") && GuestNameIs(kVrPaneBlue, "blue_null") &&
                              GuestNameIs(kVrPaneLabel, "pts_2") && GuestNameIs(kVrPaneLabelShadow, "pts_sha_2");
    static bool logged = false;
    if (!logged) {
        logged = true;
        if (names) RT_LOGF("netplay", "vr page: the new rows get no team panes and label %u\n", label);
        else RT_LOGF("netplay", "vr page: the page's pane names differ; the new rows keep their layout's look (label %u)\n", label);
    }
    if (!names) return;
    const CpuContext saved = *ctx;
    for (const uint32_t pane : {kVrPaneRed, kVrPaneBlue}) {
        ctx->gpr[1] = saved.gpr[1] - 0x80;
        ctx->gpr[3] = row; ctx->gpr[4] = pane; ctx->gpr[5] = 0;
        InvokeIndirectCpu(MKW_GADDR(8063E54C), ctx);  // LayoutUIControl::SetPaneVisible
        *ctx = saved;
    }
    for (const uint32_t pane : {kVrPaneLabel, kVrPaneLabelShadow}) {
        ctx->gpr[1] = saved.gpr[1] - 0x80;
        ctx->gpr[3] = row; ctx->gpr[4] = pane; ctx->gpr[5] = label; ctx->gpr[6] = 0;
        InvokeIndirectCpu(MKW_GADDR(8063DCBC), ctx);  // LayoutUIControl::SetMessage
        *ctx = saved;
    }
}

void MakeVrExtra(CpuContext* ctx, uint32_t page) {
    g_vrExtra = VrExtra{};
    const CpuContext saved = *ctx;
    // The loader, the variant name and the anim table on the stack below the caller's.
    const uint32_t area = (saved.gpr[1] - 0x300) & ~0xFu;
    const uint32_t loader = area, variant = area + 0x40, anims = area + 0x60;
    char format[16] = {};
    for (uint32_t i = 0; i + 1 < sizeof format; ++i) format[i] = char(Memory::Read8(0x808998D4 + i));
    {  // one integer conversion, nothing else (it goes to the host's snprintf)
        const char* percent = std::strchr(format, '%');
        const bool ok = percent && !std::strchr(percent + 1, '%') && std::strspn(percent + 1, "0123456789") < 3 &&
                        percent[1 + std::strspn(percent + 1, "0123456789")] == 'd';
        if (!ok) {
            RT_LOGF("netplay", "vr page: unexpected row variant format; it keeps 12 rows\n");
            return;
        }
    }
    uint32_t made = 0;
    for (uint32_t k = 0; k < kVrExtra; ++k) {
        ctx->gpr[1] = area - 0x80;
        ctx->gpr[3] = kVrPageControlSize; ctx->gpr[4] = 4; ctx->gpr[5] = 0;
        MKW_GUEST_FUNC(80229814)(ctx);  // EGG::Heap::Alloc(size, align, the current heap)
        const uint32_t row = ctx->gpr[3];
        if (!NetplayWfcImpl::GuestRam(row)) break;
        ctx->gpr[1] = area - 0x80; ctx->gpr[3] = row;
        MKW_GUEST_FUNC(8063D798)(ctx);  // LayoutUIControl::LayoutUIControl
        ctx->gpr[1] = area - 0x80; ctx->gpr[3] = page; ctx->gpr[4] = kVrStockControls + k; ctx->gpr[5] = row; ctx->gpr[6] = 0;
        MKW_GUEST_FUNC(8060246C)(ctx);  // Page::AddControl
        for (uint32_t i = 0; i < 0x40; i += 4) Memory::Write32(loader + i, 0);
        Memory::Write32(loader, row);
        char name[16];
        std::snprintf(name, sizeof name, format, int(k));  // the page's own format ("...%d"): row k's place
        for (uint32_t i = 0; i < sizeof name; ++i) Memory::Write8(variant + i, uint8_t(name[i]));
        for (uint32_t i = 0; i < 48; i += 4) Memory::Write32(anims + i, Memory::Read32(0x80899878 + i));
        ctx->gpr[1] = area - 0x80;
        ctx->gpr[3] = loader; ctx->gpr[4] = 0x808998DF; ctx->gpr[5] = 0x808998E7; ctx->gpr[6] = variant; ctx->gpr[7] = anims;
        MKW_GUEST_FUNC(805C2C60)(ctx);  // ControlLoader::Load(dir, file, variant, anims)
        *ctx = saved;
        VrRowAnim(ctx, row, 0, 0);
        VrRowAnim(ctx, row, 1, 1);
        VrRowAnim(ctx, row, 2, 1);
        ctx->gpr[1] = area - 0x80; ctx->gpr[3] = loader; ctx->gpr[4] = uint32_t(-1);
        MKW_GUEST_FUNC(805C2C20)(ctx);  // ControlLoader::~ControlLoader
        *ctx = saved;
        Memory::Write8(row + kControlHidden, 1);
        g_vrExtra.row[k] = row;
        ++made;
    }
    *ctx = saved;
    if (made == kVrExtra) g_vrExtra.page = page;
    RT_LOGF("netplay", "vr page: %u more row(s) for the players past 12 (variant format \"%s\")%s\n", made, format,
            made == kVrExtra ? "" : " (not all: none are used)");
}

bool VrExtraFrame(CpuContext* ctx, uint32_t page) {
    VrExtra& g = g_vrExtra;
    if (g.page != page) return false;
    bool turned = false;
    const auto& others = g.turns.Frame(true, "the VR page's rows past 12", turned);
    const uint32_t count = uint32_t(std::min<size_t>(others.size(), kVrExtra));
    if (count == 0 && !g.laidOut) return false;
    const uint32_t group = OthersMiiGroup(ctx, g_vrOthers, PageOf(CurrentSection(), kPageSelectStageMgr), &others);
    if (!group) return false;
    if (!g.laidOut) {
        g.laidOut = true;
        for (uint32_t i = 0; i < 12; ++i) {
            const uint32_t control = page + kVrPageControls + i * kVrPageControlSize;
            g.stockX[i] = ReadF(control + kControlLoadedPos);
            g.stockY[i] = ReadF(control + kControlLoadedPos + 4);
        }
        RT_LOGF("netplay", "vr page: %u player(s) past 12: 24 rows in 3 columns\n", count);
    }
    // All 24 places: the page's rows first, then the new ones, 3 to a line.
    for (uint32_t i = 0; i < 12 + kVrExtra; ++i) {
        const uint32_t control = i < 12 ? page + kVrPageControls + i * kVrPageControlSize : g.row[i - 12];
        const float x = (float(i % 3) - 1.0f) * kVrColumn, y = kVrTop - float(i / 3) * kVrLine;
        PlaceControl(control, x, y, kVrScale);
    }
    const bool refresh = (++g.frames % 60) == 0 || turned;
    for (uint32_t k = 0; k < kVrExtra; ++k) {
        const uint32_t row = g.row[k];
        const bool want = k < count;
        if (want && (!g.shown[k] || refresh)) {
            ShowVrRowOn(ctx, row, group, k, others[k].vr);
            if (!g.shown[k]) {
                // Another game's player, as the page's own rows of them (groups 0/1/1; this game's
                // player's row is 0/0/0), with no team and the page's label.
                VrRowAnim(ctx, row, 1, 1);
                VrRowAnim(ctx, row, 2, 1);
                bool battle = false;
                if (g_vrFlip.page == page)
                    for (const VrRowArgs& args : g_vrFlip.rows) battle = battle || (args.valid && args.type == 2);
                VrRowLooks(ctx, row, battle ? kVrLabelBattle : kVrLabelRace);
            }
            Memory::Write8(row + kControlHidden, 0);
            g.shown[k] = true;
        } else if (!want && g.shown[k]) {
            Memory::Write8(row + kControlHidden, 1);
            g.shown[k] = false;
        }
    }
    static uint32_t logged = 0;
    if (refresh && logged == 1) {
        std::string stock;
        for (uint32_t i = 0; i < 12; ++i) stock += " " + AnimIds(page + kVrPageControls + i * kVrPageControlSize);
        RT_LOGF("netplay", "vr page: animations, the page's rows:%s; the new rows: %s %s\n", stock.c_str(),
                AnimIds(g.row[0]).c_str(), AnimIds(g.row[1]).c_str());
    }
    if (refresh && logged++ < 4) {
        const uint32_t last = g.row[count ? count - 1 : 0];
        RT_LOGF("netplay", "vr page: rows past 12: %u shown; row 13 at %.0f,%.0f scale %.2f, row %u at %.0f,%.0f\n", count,
                ReadF(g.row[0] + 0x4C), ReadF(g.row[0] + 0x50), ReadF(g.row[0] + 0x58), 12 + count, ReadF(last + 0x4C),
                ReadF(last + 0x50));
    }
    return true;
}
}  // namespace


extern "C" void Netplay_VrPageOnInit_8064a58c(CpuContext* ctx) {
    const uint32_t page = ctx->gpr[3];
    MKW_GUEST_NEXT(8064A58C)(ctx);
    if (Netplay::WfcMenus()) MakeVrExtra(ctx, page);
}
REGISTER_NATIVE_WRAPPER_AS(0x8064A58C, Netplay_VrPageOnInit_8064a58c, "Netplay_VrPageOnInit_8064a58c");

// Page::InitControlGroup(page, count): room for the 12 more bubbles (GlobeSearch::OnInit, 16) and
// rows (Pages::VR::OnInit, 15). The race HUD's speedometers too (hud_speedometer.cpp; one native an
// address: its own wrapper was ignored for this one).
bool HudSpeedoInitControlGroup(CpuContext* ctx);
extern "C" void Netplay_MoreControls_8060245c(CpuContext* ctx) {
    if (HudSpeedoInitControlGroup(ctx)) return;
    if (Netplay::WfcMenus()) {
        if (ctx->lr == 0x80608344u && ctx->gpr[4] == kGlobeStockControls) ctx->gpr[4] += kGlobeExtra;
        if (ctx->lr == 0x8064A620u && ctx->gpr[4] == kVrStockControls) ctx->gpr[4] += kVrExtra;
    }
    MKW_GUEST_NEXT(8060245C)(ctx);
}
REGISTER_NATIVE_WRAPPER_AS(0x8060245C, Netplay_MoreControls_8060245c, "Netplay_MoreControls_8060245c");
