#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// mkw100 online lobby (docs/mkw100/netplay.md, "Plan: the game's own online menus", step 2): what
// Nintendo WFC's matchmaking and DWC's transport did for the game's own online pages.
//
// A game that searches (Worldwide or Regional) asks the lobby for a group; the lobby puts it in the
// open group of that kind (a new one when there is none or it is full). A group holds up to
// kMaxGroupPlayers; each game sees its own view of it, at most 12 players (the stock pages' room),
// with aids 0-11 of its own (netplay_lobby.cpp). Every member gets its view (its aids, the host's
// aid, the players at each console) and the group's totals whenever it changes and every second. The
// game's own room packets (RACE packets: USER, SELECT, RH1, ...) go aid to aid through the lobby,
// which is all the stock pages need: they show the found players, run the vote and choose the
// course themselves.
//
// The lobby also runs every group's race room (step 4's lockstep races): a relay
// (netplay_relay.cpp) on a UDP port of its own address, from a range of room ports. Every game, the
// host's included, sends only to the lobby's address, so no player needs a reachable port.
//
// The lobby runs in one game (MKW100_NETPLAY_LOBBY_SERVE=PORT, or the bot of a play-test) on its own
// thread, or alone on a server (runtime/netplay-server). Games find it at MKW100_NETPLAY_LOBBY=HOST:PORT
// (127.0.0.1:7200). Games of another build or pack get groups of their own.
namespace NetplayLobby {

constexpr uint16_t kDefaultPort = 7200;
constexpr uint32_t kMaxAids = 12;           // a game's view: the stock pages' 12 aids (and 12 players)
constexpr uint32_t kMaxGroupPlayers = 24;   // a Worldwide group: Netplay::kWorldwideRacers
constexpr uint32_t kMaxMembers = 100;       // games (and test tools) in a group
constexpr uint8_t kNoAid = 0xFF;

// The controller's room type: 1 VS worldwide, 2 VS regional, 3 battle worldwide, 4 battle regional,
// 5 a friend room this game opens, 6 a friend room this game joins (by its group id).
enum class Mode : uint8_t { Worldwide = 1, Regional = 2, BattleWorldwide = 3, BattleRegional = 4, FriendHost = 5, FriendJoin = 6 };
constexpr uint32_t kMaxFriendPlayers = 100;  // a friend room's players (the host picks the racer count, up to 100)

constexpr uint16_t kDefaultRoomPort = 7110;  // the first race room port
constexpr uint16_t kDefaultRoomPorts = 16;     // race room ports from there (a room a group)

// Server: binds 0.0.0.0:port and starts the lobby thread; the groups' race rooms take ports
// firstRoomPort to firstRoomPort + roomPorts - 1. False when the port can't be bound.
bool Serve(uint16_t port, uint16_t firstRoomPort = kDefaultRoomPort, uint16_t roomPorts = kDefaultRoomPorts);
// The games in the served lobby's groups (0 when this game serves none). Any thread.
uint32_t ServedMembers();

// Client (the game thread only).
struct Group {
    uint32_t id = 0;         // 0: not in a group (yet)
    uint8_t myAid = kNoAid;
    uint8_t hostAid = kNoAid;
    uint16_t aids = 0;       // bit per aid in the group, this game's included
    uint8_t players[kMaxAids] = {};  // players at each aid's console
    std::string hostAddress;  // the race room's address: the lobby's, as this game was given it
    uint16_t hostRoomPort = 0;  // the race room's UDP port (0: none yet)
    uint8_t totalPlayers = 0;   // the whole group's players, past this game's view
    uint8_t totalMembers = 0;   // the whole group's games (and test tools' fake members)
    uint32_t vr[kMaxAids] = {};  // each aid's VR as its game last told the lobby (0: none)
};
struct Packet {
    uint8_t aid;  // the sender
    std::vector<uint8_t> bytes;
};
// Starts asking the lobby at host:port for a group of this mode (repeats until it answers).
// build and pack: the relay's hashes of this game's exe and pack name (groups hold one of each).
// Mode FriendHost opens a new friend room (this game hosts it); FriendJoin joins friend room `group`.
void Search(const std::string& host, uint16_t port, Mode mode, uint8_t localPlayers, uint64_t build, uint64_t pack,
            const std::string& name, uint32_t group = 0);
// This game's VR, sent with the search and every ping (the others' stock VR page shows it).
void SetVr(uint32_t vr);
// This game's course vote on the room's vote page (SELECTHandler's, -1: random), or none: sent with
// every ping (at once when it changes), so the games whose view has no room for this game count it
// (Other::voted / course; the vote page's players past 12).
void SetVote(bool voted, int8_t course);
// Leaves the group (and the search).
void Leave();
// No new members for the group (the host's vote started), or again.
void Suspend(bool suspended);
// Once per frame: reads the lobby's datagrams, keeps the group up to date and queues packets.
void Poll(std::vector<Packet>& received);
bool Active();               // searching or in a group
bool TakeRefusal();          // the lobby refused the search (a friend room gone, closed or full); once
const Group& Current();
bool Suspended();
// A room packet to the game at aid (through the lobby).
void Send(uint8_t aid, const void* data, uint32_t size);

// Friend presence (step 5, F2): each game logged in to the online menus tells the lobby its profile
// id, a key only it has, its status and its friends' profile ids, every few seconds; the lobby answers
// each friend's status. A profile id belongs to the first key the lobby saw with it.
constexpr uint32_t kPresenceFriends = 30;  // the roster's 30 friends
constexpr uint32_t kMiiBytes = 0x4C;       // RFL::StoreData
struct OwnPresence {
    uint32_t pid = 0;
    uint64_t key = 0;
    uint8_t status = 0;    // RKNet::FriendStatus (2 online; 3/4 in a friend room, host/member; 5 worldwide ...)
    uint8_t players = 0;   // its room's players
    uint8_t race = 0;      // the room's race number
    uint32_t groupId = 0;  // its room (the friend room friends join)
    std::vector<uint32_t> friends;
    std::vector<bool> needMii;  // per friends[i]: this game has no Mii for that friend yet
    bool hasMii = false;        // mii is this game's own Mii (from its licence)
    std::array<uint8_t, kMiiBytes> mii{};
};
struct FriendPresence {
    uint32_t pid = 0;
    bool online = false;
    uint8_t status = 0, players = 0, race = 0;
    uint32_t groupId = 0;
};
// The group's members past this game's view (games and visible fakes, up to kMaxOthers), as the lobby
// last said: for the friend room page's second row of Mii bubbles. Empty out of a group.
constexpr uint32_t kMaxOthers = 12;  // the stock friend room page's guest bubbles
constexpr uint32_t kDefaultMiis = 6;  // the game's default Miis (MiiGroup::LoadDefaultMii's index)
struct Other {
    uint32_t vr = 0;
    bool hasMii = false;  // false: its game sent none (default Mii defaultMii stands in)
    uint8_t defaultMii = 0;
    bool voted = false;   // its course vote on the room's vote page (SetVote), if any
    int8_t course = -1;   // the voted course (-1: random)
    std::array<uint8_t, kMiiBytes> mii{};
};
const std::vector<Other>& Others();
// The votes of the group's players past those (past 24: a friend room holds up to 100), which the
// lobby sends after the Others entries (play-test 10.12.2026: no vote may be left out). Empty out of a
// group or from an older lobby.
struct Vote {
    bool voted = false;
    int8_t course = -1;  // -1: random
};
const std::vector<Vote>& Beyond();
// Past 24 (Others holds 12): the next of the others, as the friend room page's turns show them. Ask
// for the 12 from `first` (an index past this game's view, as Others counts them: Others is 0-11);
// the lobby's answer is the newest OthersPage (an older lobby answers none). The game thread.
struct OthersPage {
    bool received = false;
    uint32_t first = 0;   // the index of others[0] among the players past this game's view
    uint32_t total = 0;   // the players past this game's view
    std::vector<Other> others;
};
void AskOthers(uint32_t first);
const OthersPage& LastOthersPage();

// The served lobby keeps its profile id bindings in this file (before Serve; none: in memory only).
void SetFriendKeysFile(const std::string& path);
// Sends this game's presence to the lobby at host:port (any time, in a group or not; the game thread).
void SendPresence(const std::string& host, uint16_t port, const OwnPresence& own);
// The lobby's newest answer, once: false when none came since the last call. taken: another game
// holds this profile id (the answer has no friends then). miis: friends' Miis (profile id, Mii) that
// came since the last call, answer or not.
bool FriendsAnswer(std::vector<FriendPresence>& friends, bool& taken,
                   std::vector<std::pair<uint32_t, std::array<uint8_t, kMiiBytes>>>& miis);

} // namespace NetplayLobby
