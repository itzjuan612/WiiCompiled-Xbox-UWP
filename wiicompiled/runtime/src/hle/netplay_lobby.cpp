// mkw100 online lobby: see netplay_lobby.h.
//
// Wire: every datagram starts with Header (little-endian, as everything in MKW100's netplay).
//   Search  client -> lobby  SearchBody; repeated every 500 ms until a Group arrives (flags: a test
//                            tool's fake member, any build, up to kMaxGroupPlayers players). Mode 5
//                            opens a friend room (a new group of its own), mode 6 joins the friend
//                            room `group` (Refuse when it is gone, closed or full)
//   Group   lobby -> client  GroupBody, the receiver's own view (aids 0-11), the group's totals and
//                            its race room's port (at the lobby's address); on every change and every
//                            second
//   Packet  both ways        a room packet; aid = where it goes (to the lobby) or where it came from
//   Leave   client -> lobby
//   Suspend client -> lobby  flags 1: the group takes no new members (its vote started), 0: again
//   Ping    client -> lobby  every second while in a group (a member quiet for kGone is dropped);
//                            version 5: PingBody (the game's VR) from the game thread, none from its
//                            keepalive thread; since 10.12.2026 also its course vote (8 bytes: a
//                            lobby takes the VR of a 4-byte one, no vote)
//   Refuse  lobby -> client  a friend room that can't be joined (since version 4; unused in version 3:
//                            games of another build or pack get groups of their own)
//   Presence client -> lobby PresenceBody: this game's profile id, its key, its status and its
//                            friends' profile ids; every 2 s while logged in to the online menus
//   Friends lobby -> client  FriendsBody: each of those friends' status; flags kFriendsTaken: the
//                            profile id is another game's (bound to another key), nothing else
//   FriendMii lobby -> client FriendMiiBody: a friend's Mii, for each friend Presence's needMii asks
//                            for whose game sent its own (what Nintendo's servers gave a new friend)
//   Others  lobby -> client  OthersBody: the group's members past the receiver's view (up to
//                            kMaxOthers), each one's VR, Mii and course vote, with every Group; for
//                            the friend room's second row of Mii bubbles and the vote page. A game of
//                            an older build ignores it
//   OthersAsk client -> lobby a byte: first. The game asks for the 12 others from index `first` (past
//                            24: the friend room's second row takes turns; 17.12.2026)
//   OthersPage lobby -> client OthersBody whose pad[0] is first and pad[1] the others' count: those
//                            12 (an older lobby ignores the question)

#include "netplay_lobby.h"

#include "netplay_protocol.h"
#include "netplay_relay.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace NetplayLobbyDetail {

using namespace NetplayWire;
using NetplayLobby::kMaxAids;
using NetplayLobby::kMaxGroupPlayers;
using NetplayLobby::kMaxMembers;
using NetplayLobby::kNoAid;
using Clock = std::chrono::steady_clock;

std::atomic<uint32_t> g_servedMembers{0};

constexpr uint32_t kLobbyMagic = 0x4C574B4Du;  // "MKWL"
constexpr uint8_t kLobbyVersion = 5;  // 2: views past 12 players, test tools; 3: the lobby runs the rooms;
                                      // 4: friend rooms (SearchBody.group), presence;
                                      // 5: each member's VR (up to 1,000,000) for the stock VR page
constexpr auto kGone = std::chrono::seconds(10);
constexpr auto kGroupEvery = std::chrono::seconds(1);
constexpr auto kSearchEvery = std::chrono::milliseconds(500);
constexpr auto kPingEvery = std::chrono::seconds(1);
constexpr size_t kLobbyNameBytes = 16;

enum class LobbyKind : uint8_t {
    Search = 1, Group = 2, Packet = 3, Leave = 4, Suspend = 5, Ping = 6, Refuse = 7, Presence = 8, Friends = 9,
    FriendMii = 10, Others = 11, OthersAsk = 12, OthersPage = 13
};

struct LobbyHeader {
    uint32_t magic = kLobbyMagic;
    uint8_t version = kLobbyVersion;
    LobbyKind kind = LobbyKind::Ping;
    uint8_t aid = kNoAid;
    uint8_t flags = 0;
};
static_assert(sizeof(LobbyHeader) == 8);

struct SearchBody {
    uint64_t build = 0;  // the game's build (the relay's): groups hold one build each
    uint8_t mode = 0;
    uint8_t players = 1;
    uint16_t reserved = 0;  // version 2: the host's room port (the host ran the race room)
    uint8_t flags = 0;  // kSearchTool
    uint8_t pad[3] = {};
    char name[kLobbyNameBytes] = {};
    uint64_t pack = 0;  // hash of the pack's name (the relay's): groups hold one pack each
    uint32_t group = 0;  // mode 6 (FriendJoin): the friend room to join
    uint32_t vr = 0;     // version 5: the player's VR (0: none)
};
static_assert(sizeof(SearchBody) == 48);

struct PingBody {
    uint32_t vr = 0;  // the player's VR now (it changes after each Worldwide race)
    uint8_t voted = 0;  // its course vote on the room's vote page (NetplayLobby::SetVote)
    int8_t course = -1;
    uint8_t pad[2] = {};
};
static_assert(sizeof(PingBody) == 8);
constexpr size_t kPingVrBytes = 4;  // an older game's ping: the VR only

struct GroupBody {
    uint32_t id = 0;
    uint8_t myAid = kNoAid;
    uint8_t hostAid = kNoAid;
    uint16_t aids = 0;
    uint8_t players[kMaxAids] = {};
    uint32_t hostAddress = 0;  // the race room's address, network byte order; 0: the lobby's own
    uint16_t hostRoomPort = 0;  // the race room's UDP port (0: none yet)
    uint8_t totalPlayers = 0;  // the whole group, past the view
    uint8_t totalMembers = 0;
    uint32_t vr[kMaxAids] = {};  // version 5: each aid's VR (0: none), for the stock VR page
};
static_assert(sizeof(GroupBody) == 76);

// Friend presence (step 5, F2). A lobby of an older build ignores Presence: friends stay offline.
constexpr uint8_t kFriendsTaken = 1;  // Friends' flags
struct PresenceBody {
    uint32_t pid = 0;
    uint32_t groupId = 0;
    uint64_t key = 0;
    uint8_t status = 0;
    uint8_t players = 0;
    uint8_t race = 0;
    uint8_t friendCount = 0;
    uint32_t friends[NetplayLobby::kPresenceFriends] = {};
    uint32_t needMii = 0;  // bit i: this game has no Mii for friends[i]
    uint8_t miiValid = 0;  // mii holds this game's own Mii
    uint8_t pad[3] = {};
    uint8_t mii[NetplayLobby::kMiiBytes] = {};  // RFL::StoreData
};
static_assert(sizeof(PresenceBody) == 224);
struct FriendMiiBody {
    uint32_t pid = 0;
    uint8_t mii[NetplayLobby::kMiiBytes] = {};
};
static_assert(sizeof(FriendMiiBody) == 80);
struct FriendEntry {
    uint32_t pid = 0;
    uint32_t groupId = 0;
    uint8_t online = 0;
    uint8_t status = 0;
    uint8_t players = 0;
    uint8_t race = 0;
};
static_assert(sizeof(FriendEntry) == 12);
struct FriendsBody {
    uint8_t count = 0;
    uint8_t pad[3] = {};
    FriendEntry entries[NetplayLobby::kPresenceFriends] = {};
};
static_assert(sizeof(FriendsBody) == 364);

// Others: the members a game's view has no room for (see "Past 12 players" below).
struct OtherEntry {
    uint32_t vr = 0;
    uint8_t hasMii = 0;      // 0: no Mii came from its game (the receiver shows a default one)
    uint8_t defaultMii = 0;  // hasMii 0: which of the game's default Miis (a puppet's: one for each)
    uint8_t voted = 0;       // its course vote (an older lobby sends 0: none)
    int8_t course = 0;
    uint8_t mii[NetplayLobby::kMiiBytes] = {};  // RFL::StoreData
};
static_assert(sizeof(OtherEntry) == 84);
struct OthersBody {
    uint8_t count = 0;
    uint8_t pad[3] = {};
    OtherEntry entries[NetplayLobby::kMaxOthers] = {};  // the first `count` are sent
};
static_assert(sizeof(OthersBody) == 4 + 84 * NetplayLobby::kMaxOthers);

template <class Body>
std::vector<uint8_t> Datagram(LobbyKind kind, uint8_t aid, uint8_t flags, const Body* body, size_t bodySize = sizeof(Body)) {
    LobbyHeader header;
    header.kind = kind;
    header.aid = aid;
    header.flags = flags;
    std::vector<uint8_t> out(sizeof(header) + (body ? bodySize : 0));
    std::memcpy(out.data(), &header, sizeof(header));
    if (body) std::memcpy(out.data() + sizeof(header), body, bodySize);
    return out;
}

bool ParseLobby(const uint8_t* data, int size, LobbyHeader& header) {
    if (size < int(sizeof(LobbyHeader))) return false;
    std::memcpy(&header, data, sizeof(header));
    return header.magic == kLobbyMagic && header.version == kLobbyVersion;
}

// ---- the lobby (its own thread) ----
//
// Past 12 players. The stock pages and RKNet know 12 aids and 12 players a room; a group here keeps
// up to kMaxGroupPlayers, and every game sees its own part of it, its view: itself, the host, then
// the group's earliest other members, as long as they fit in 12 players (MKW100_NETPLAY_LOBBY_VIEW
// on the lobby's game: fewer, for tests). A view numbers its members with aids of its own, which
// stay while the member stays in it (as DWC's aids do). A room packet goes from the sender's view
// to the receiver's (its aid there), and only to a receiver that sees the sender. A later member
// sees the earliest ones, who don't see it: the packets they send the host (the host: its first
// other member) are copied to every member that sees them but that they don't see, so its pages get
// the host's vote and the others' USER data. Its own packets reach only those that see it. Test
// tools' fake members (netplay_hub.py --lobby) count in the group but are in no view.
//
// Visible fakes (a test tool's Search with kSearchShowFakes, netplay_hub.py --show): for the menus
// to show a full room on one PC, the lobby adds a puppet for each fake player (up to 12). A puppet
// has no game and no address. It is in the views after the real members (as many as fit), and it
// sends a copy of each room packet the template sends that viewer: the template is the group's
// earliest game that isn't the host (a bot), which doesn't see the puppets itself. A RACE packet
// names no sender (the vote packet's player-to-aid map is the host's, which every game echoes), so
// each puppet shows as one more player with the template's Mii, racer and vote. Puppets count in
// no total: the fake players themselves (the tool member) do, and race as before. Puppets past a
// view are among its Others (the friend room's second row of bubbles), and past those (a friend room
// past 24) only their votes reach the games (after the Others entries: Beyond).
//
// Others: each game also gets the members its view has no room for (games and puppets, in the
// group's order, up to kMaxOthers), with each one's VR and Mii: its game's own, from that game's
// Presence (sent on the same socket as its Search, so the lobby knows whose it is); a puppet's is
// the template's. The stock friend room page has a bubble for each player and a guest of each
// console, and online games never have guests, so the 12 guest bubbles show these.

constexpr uint8_t kNoMember = 0xFF;
constexpr uint8_t kSearchTool = 1;  // SearchBody.flags: a test tool's fake member
constexpr uint8_t kSearchShowFakes = 2;  // with kSearchTool: puppets show its fake players in the views

struct Member {
    sockaddr_in address{};
    uint8_t players = 1;
    bool tool = false;
    bool puppet = false;           // a visible fake (see above): no game, no address
    uint8_t owner = 0xFF;          // a puppet's tool member
    uint32_t vr = 0;  // the Search's, then each Ping's
    bool voted = false;  // its course vote (each Ping's)
    int8_t course = -1;
    Clock::time_point votedAt{};
    bool hasMii = false;  // mii came with its game's Presence
    std::array<uint8_t, NetplayLobby::kMiiBytes> mii{};
    std::string name;
    Clock::time_point heard{};
    std::array<uint8_t, kMaxAids> view{};  // this member's aids: aid -> member index (kNoMember: free)
    Member() { view.fill(kNoMember); }
    uint8_t AidOf(uint8_t member) const {
        for (uint8_t a = 0; a < kMaxAids; ++a)
            if (view[a] == member) return a;
        return kNoAid;
    }
};
struct LobbyGroup {
    uint32_t id = 0;
    uint8_t mode = 0;
    uint64_t build = 0, pack = 0;  // its games' (set by the first game; tools join any group)
    NetplayRelay::Room* room = nullptr;  // its race room, on roomPort of the lobby's own address
    uint16_t roomPort = 0;
    bool suspended = false;
    uint8_t host = kNoMember;  // member index: the earliest game (never a tool)
    std::vector<std::unique_ptr<Member>> members = std::vector<std::unique_ptr<Member>>(kMaxMembers);
    uint32_t Players() const {
        uint32_t total = 0;
        for (const auto& m : members) total += m && !m->puppet ? m->players : 0;
        return total;
    }
    uint32_t Count() const {
        uint32_t count = 0;
        for (const auto& m : members) count += m && !m->puppet ? 1 : 0;
        return count;
    }
    bool Empty() const { return Count() == 0; }
    bool HasGame() const {
        for (const auto& m : members)
            if (m && !m->tool && !m->puppet) return true;
        return false;
    }
    // A real game's member (not a test tool's, not a puppet).
    bool Game(size_t i) const { return i < members.size() && members[i] && !members[i]->tool && !members[i]->puppet; }
    bool Puppet(size_t i) const { return i < members.size() && members[i] && members[i]->puppet; }
    // The game whose packets the puppets copy: the earliest game that isn't the host, or (tests:
    // MKW100_NETPLAY_LOBBY_TEST_TEMPLATE=NAME, play-netplay-menu's second bot) the game of that name,
    // whenever it joined (play-test 16.12.2026: the window joined before the second bot).
    uint8_t Template() const {
        static const char* wanted = std::getenv("MKW100_NETPLAY_LOBBY_TEST_TEMPLATE");
        if (wanted && wanted[0])
            for (size_t i = 0; i < members.size(); ++i)
                if (Game(i) && i != host && members[i]->name == wanted) return uint8_t(i);
        for (size_t i = 0; i < members.size(); ++i)
            if (Game(i) && i != host) return uint8_t(i);
        return 0xFF;
    }
};

// The most players a view shows: 12, the stock pages' room.
uint32_t ViewPlayers() {
    static const uint32_t players = [] {
        const char* text = std::getenv("MKW100_NETPLAY_LOBBY_VIEW");
        const int value = text ? std::atoi(text) : 0;
        return value >= 1 && value <= int(kMaxAids) ? uint32_t(value) : kMaxAids;
    }();
    return players;
}

class Server {
public:
    bool Start(uint16_t port, uint16_t firstRoomPort, uint16_t roomPorts) {
        socket_ = OpenUdp(INADDR_ANY, port);
        if (socket_ == kNoSocket) return false;
        firstRoomPort_ = firstRoomPort;
        roomPorts_ = std::max<uint16_t>(roomPorts, 1);
        LoadKeys();
        std::thread([this] { Run(); }).detach();
        return true;
    }

private:
    void Run() {
        auto lastGroups = Clock::now();
        uint8_t buffer[kMaxDatagram + 64];
        for (;;) {
            WaitReadable(socket_, 100);
            sockaddr_in from{};
            for (int size; (size = Receive(socket_, buffer, sizeof(buffer), from)) > 0;) Handle(buffer, size, from);
            const auto now = Clock::now();
            if (now - lastGroups >= kGroupEvery) {
                lastGroups = now;
                DropQuiet(now);
                for (auto& [id, group] : groups_) {
                    ReplaceClosedRoom(group);
                    SendGroup(group);
                }
            }
        }
    }

    bool Find(const sockaddr_in& from, LobbyGroup*& group, uint8_t& member) {
        for (auto& [id, g] : groups_) {
            for (size_t i = 0; i < g.members.size(); ++i) {
                if (g.members[i] && SameAddress(g.members[i]->address, from)) {
                    group = &g;
                    member = uint8_t(i);
                    return true;
                }
            }
        }
        return false;
    }

    void Handle(const uint8_t* data, int size, const sockaddr_in& from) {
        LobbyHeader header;
        if (!ParseLobby(data, size, header)) return;
        const uint8_t* body = data + sizeof(header);
        const int bodySize = size - int(sizeof(header));
        LobbyGroup* group = nullptr;
        uint8_t member = kNoMember;
        const bool known = Find(from, group, member);
        if (known) group->members[member]->heard = Clock::now();
        switch (header.kind) {
        case LobbyKind::Search: {
            if (known) {
                SendGroup(*group);
                return;
            }
            if (bodySize < int(sizeof(SearchBody))) return;
            SearchBody search;
            std::memcpy(&search, body, sizeof(search));
            const bool tool = (search.flags & kSearchTool) != 0;
            Join(from, search, tool);
            return;
        }
        case LobbyKind::Ping:
            if (known && bodySize >= int(kPingVrBytes)) {
                PingBody ping;
                std::memcpy(&ping, body, std::min<size_t>(sizeof(ping), size_t(bodySize)));
                Member& m = *group->members[member];
                m.vr = ping.vr;
                if (bodySize >= int(sizeof(PingBody))) {
                    const bool voted = ping.voted != 0;
                    const int8_t course = voted ? ping.course : -1;
                    // A vote changed: the others hear it now (their vote pages count it, see Others).
                    if (voted != m.voted || course != m.course) {
                        m.voted = voted;
                        m.course = course;
                        m.votedAt = Clock::now();
                        SendGroup(*group);
                    }
                }
            }
            return;
        case LobbyKind::Packet:
            if (known && group->Game(member)) Forward(*group, member, header.aid, data, size);
            return;
        case LobbyKind::Leave:
            if (known) Remove(*group, member, "left");
            return;
        case LobbyKind::Suspend:
            // The host's only: a newcomer's stock pages asked too (wfc25-late) and closed the room.
            if (known && member == group->host && group->suspended != (header.flags != 0)) {
                group->suspended = header.flags != 0;
                RT_LOGF("netplay", "lobby: group %u %s\n", group->id, group->suspended ? "takes no new players" : "is open again");
                SendGroup(*group);  // its members' pages follow it (a newcomer's search page goes on to the vote)
            }
            return;
        case LobbyKind::OthersAsk:
            if (known && bodySize >= 1 && group->Game(member) && !group->members[member]->tool) {
                SendOthersPage(*group, member, body[0]);
            }
            return;
        case LobbyKind::Presence:
            if (bodySize >= int(sizeof(PresenceBody))) {
                PresenceBody presence;
                std::memcpy(&presence, body, sizeof(presence));
                HandlePresence(presence, from);
            }
            return;
        default:
            return;
        }
    }

    // ---- friend presence ----
    //
    // A profile id (the number behind a friend code) belongs to the first key the lobby sees with it:
    // a hash of the licence's DWC user id, which the game never shows or sends to others (friend
    // codes come from the profile id alone). Another game with the same profile id but another key
    // gets kFriendsTaken and nothing else, so nobody can pose as a friend whose code they know. The
    // bindings stay in the lobby's keys file when it has one (SetFriendKeysFile), else for as long as
    // the lobby runs. A game that sent no Presence for kGone is offline.
    struct PresenceEntry {
        uint64_t key = 0;
        Clock::time_point heard{};
        bool seen = false;  // sent Presence since the lobby started (a file's binding alone: offline)
        PresenceBody last;
        Clock::time_point lastRefusal{};
        bool hasMii = false;
        std::array<uint8_t, NetplayLobby::kMiiBytes> mii{};
    };

    void LoadKeys() {
        if (keysPath_.empty()) return;
        FILE* file = std::fopen(keysPath_.c_str(), "r");
        if (!file) return;
        unsigned long pid = 0;
        unsigned long long key = 0;
        uint32_t loaded = 0;
        while (std::fscanf(file, "%lu %llx", &pid, &key) == 2) {
            if (pid && key && presence_.find(uint32_t(pid)) == presence_.end()) {
                presence_[uint32_t(pid)].key = key;
                ++loaded;
            }
        }
        std::fclose(file);
        RT_LOGF("netplay", "lobby: %u friend code binding(s) from %s\n", loaded, keysPath_.c_str());
    }

    void SaveKey(uint32_t pid, uint64_t key) {
        if (keysPath_.empty()) return;
        FILE* file = std::fopen(keysPath_.c_str(), "a");
        if (!file) return;
        std::fprintf(file, "%u %016llx\n", pid, static_cast<unsigned long long>(key));
        std::fclose(file);
    }

    void HandlePresence(const PresenceBody& presence, const sockaddr_in& from) {
        if (presence.pid == 0 || presence.key == 0) return;
        const auto now = Clock::now();
        auto [it, added] = presence_.try_emplace(presence.pid);
        PresenceEntry& entry = it->second;
        if (added || entry.key == 0) {
            entry.key = presence.key;
            SaveKey(presence.pid, presence.key);
            RT_LOGF("netplay", "lobby: profile %u is bound to its first game's key\n", presence.pid);
        } else if (entry.key != presence.key) {
            if (now - entry.lastRefusal >= std::chrono::seconds(60)) {
                entry.lastRefusal = now;
                RT_LOGF("netplay", "lobby: a game sent profile %u with another key; refused (the code is taken)\n",
                        presence.pid);
            }
            const auto out = Datagram<FriendsBody>(LobbyKind::Friends, kNoAid, kFriendsTaken, nullptr);
            SendTo(socket_, out.data(), out.size(), from);
            return;
        }
        if (!entry.seen || now - entry.heard >= kGone || entry.last.status != presence.status ||
            entry.last.groupId != presence.groupId) {
            RT_LOGF("netplay", "lobby: profile %u is online, status %u, %u player(s), room %u\n", presence.pid,
                    unsigned(presence.status), unsigned(presence.players), presence.groupId);
        }
        entry.seen = true;
        entry.heard = now;
        entry.last = presence;
        if (presence.miiValid) {
            entry.hasMii = true;
            std::memcpy(entry.mii.data(), presence.mii, entry.mii.size());
            // The same game's group member (its Presence and its Search share a socket): its Mii for Others.
            LobbyGroup* group = nullptr;
            uint8_t member = kNoMember;
            if (Find(from, group, member)) {
                Member& m = *group->members[member];
                m.hasMii = true;
                std::memcpy(m.mii.data(), presence.mii, m.mii.size());
            }
        }
        FriendsBody reply;
        const uint32_t count = std::min<uint32_t>(presence.friendCount, NetplayLobby::kPresenceFriends);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t pid = presence.friends[i];
            if (!pid || pid == presence.pid) continue;
            FriendEntry& out = reply.entries[reply.count++];
            out.pid = pid;
            const auto found = presence_.find(pid);
            if (found == presence_.end() || !found->second.seen || now - found->second.heard >= kGone) continue;
            const PresenceBody& last = found->second.last;
            out.online = 1;
            out.status = last.status;
            out.players = last.players;
            out.race = last.race;
            out.groupId = last.groupId;
        }
        const auto out = Datagram(LobbyKind::Friends, kNoAid, 0, &reply);
        SendTo(socket_, out.data(), out.size(), from);
        // The Miis it lacks, of friends whose games sent theirs (online now or before, since the lobby started).
        for (uint32_t i = 0; i < count; ++i) {
            if (!(presence.needMii & (1u << i))) continue;
            const auto found = presence_.find(presence.friends[i]);
            if (found == presence_.end() || !found->second.hasMii) continue;
            FriendMiiBody body;
            body.pid = presence.friends[i];
            std::memcpy(body.mii, found->second.mii.data(), sizeof(body.mii));
            const auto mii = Datagram(LobbyKind::FriendMii, kNoAid, 0, &body);
            SendTo(socket_, mii.data(), mii.size(), from);
        }
    }

public:
    void SetKeysFile(const std::string& path) { keysPath_ = path; }

private:

    // The member that a sender's packets are copied from, for the members it doesn't see: the host,
    // whom every view has (the host itself: its first other member).
    static uint8_t CopiedFrom(const LobbyGroup& g, uint8_t sender) {
        if (sender != g.host) return g.host;
        for (uint8_t a = 0; a < kMaxAids; ++a) {
            const uint8_t m = g.members[sender]->view[a];
            if (m != kNoMember && m != sender) return m;
        }
        return kNoMember;
    }

    void Forward(LobbyGroup& g, uint8_t from, uint8_t aid, const uint8_t* data, int size) {
        if (aid >= kMaxAids) return;
        const Member& sender = *g.members[from];
        const uint8_t to = sender.view[aid];
        if (to == kNoMember || to == from || !g.Game(to)) return;  // a puppet's packets go nowhere
        std::vector<uint8_t> out(data, data + size);
        const auto deliver = [&](uint8_t receiver) {
            const Member& m = *g.members[receiver];
            const uint8_t seen = m.AidOf(from);
            if (seen == kNoAid) return;  // the receiver doesn't see the sender
            reinterpret_cast<LobbyHeader*>(out.data())->aid = seen;
            SendTo(socket_, out.data(), out.size(), m.address);
        };
        deliver(to);
        if (from == g.Template()) {
            // The puppets the receiver sees send it the same packet.
            const Member& m = *g.members[to];
            for (uint8_t a = 0; a < kMaxAids; ++a) {
                if (!g.Puppet(m.view[a])) continue;
                reinterpret_cast<LobbyHeader*>(out.data())->aid = a;
                SendTo(socket_, out.data(), out.size(), m.address);
            }
        }
        if (to != CopiedFrom(g, from)) return;
        for (size_t i = 0; i < g.members.size(); ++i) {
            const uint8_t other = uint8_t(i);
            if (other == from || other == to || !g.Game(other)) continue;
            if (sender.AidOf(other) != kNoAid) continue;  // the sender sends it its own
            deliver(other);
        }
    }

    // Every game's view after the group changed (see above). Aids stay with their members; a member
    // that drops out of a view frees its aid, a new one takes the lowest free aid.
    static void UpdateViews(LobbyGroup& g) {
        const uint32_t limit = ViewPlayers();
        const uint8_t templateMember = g.Template();
        for (size_t i = 0; i < g.members.size(); ++i) {
            if (!g.Game(i)) continue;
            Member* viewer = g.members[i].get();
            std::vector<bool> want(g.members.size(), false);
            uint32_t players = 0;
            const auto add = [&](size_t m) {
                if (m >= g.members.size() || !g.members[m] || g.members[m]->tool || want[m]) return;
                if (m != i && players + g.members[m]->players > limit) return;
                want[m] = true;
                players += g.members[m]->players;
            };
            add(i);
            add(g.host);
            for (size_t m = 0; m < g.members.size(); ++m)
                if (!g.Puppet(m)) add(m);
            // Puppets last, for every game but the template (it sends their packets: none to itself).
            if (i != templateMember && templateMember != kNoMember)
                for (size_t m = 0; m < g.members.size(); ++m)
                    if (g.Puppet(m)) add(m);
            for (uint8_t a = 0; a < kMaxAids; ++a)
                if (viewer->view[a] != kNoMember && !want[viewer->view[a]]) viewer->view[a] = kNoMember;
            for (size_t m = 0; m < g.members.size(); ++m) {
                if (!want[m] || viewer->AidOf(uint8_t(m)) != kNoAid) continue;
                for (uint8_t a = 0; a < kMaxAids; ++a) {
                    if (viewer->view[a] == kNoMember) {
                        viewer->view[a] = uint8_t(m);
                        break;
                    }
                }
            }
        }
    }

    static uint8_t FirstGame(const LobbyGroup& g) {
        for (size_t i = 0; i < g.members.size(); ++i)
            if (g.Game(i)) return uint8_t(i);
        return kNoMember;
    }

    static bool FriendRoom(uint8_t mode) {
        return mode == uint8_t(NetplayLobby::Mode::FriendHost) || mode == uint8_t(NetplayLobby::Mode::FriendJoin);
    }
    static uint32_t MaxPlayers(uint8_t mode) { return FriendRoom(mode) ? NetplayLobby::kMaxFriendPlayers : kMaxGroupPlayers; }
    static const char* ModeName(uint8_t mode) {
        if (FriendRoom(mode)) return "friend room";
        switch (NetplayLobby::Mode(mode)) {
            case NetplayLobby::Mode::Regional: return "regional VS";
            case NetplayLobby::Mode::BattleWorldwide: return "worldwide battle";
            case NetplayLobby::Mode::BattleRegional: return "regional battle";
            default: return "worldwide VS";
        }
    }

    // A friend room's id: random, as it is what friends join with (Presence shows it to them).
    uint32_t NewFriendRoomId() {
        for (;;) {
            const uint32_t id = (uint32_t(random_()) & 0x7FFFFFFFu) | 0x40000000u;
            if (groups_.find(id) == groups_.end()) return id;
        }
    }

    void Refuse(const sockaddr_in& from, uint32_t group, const char* why) {
        RT_LOGF("netplay", "lobby: %s can't join friend room %u: %s\n", Describe(from).c_str(), group, why);
        const auto out = Datagram<SearchBody>(LobbyKind::Refuse, kNoAid, 0, nullptr);
        SendTo(socket_, out.data(), out.size(), from);
    }

    void Join(const sockaddr_in& from, const SearchBody& search, bool tool) {
        const uint8_t mode = search.mode == uint8_t(NetplayLobby::Mode::FriendJoin)
                                 ? uint8_t(NetplayLobby::Mode::FriendHost)  // the room's own mode
                                 : search.mode;
        const uint32_t players = tool ? std::clamp<uint32_t>(search.players, 1, MaxPlayers(mode))
                                      : std::clamp<uint32_t>(search.players, 1, 4);
        LobbyGroup* target = nullptr;
        if (search.mode == uint8_t(NetplayLobby::Mode::FriendJoin)) {
            const auto it = groups_.find(search.group);
            if (it == groups_.end() || it->second.mode != mode) return Refuse(from, search.group, "there is no such room");
            LobbyGroup& g = it->second;
            if (!tool && g.HasGame() && (g.build != search.build || g.pack != search.pack))
                return Refuse(from, search.group, "another MKW100 build or pack");
            if (g.suspended) return Refuse(from, search.group, "it takes no new players now");
            if (g.Players() + players > MaxPlayers(mode) || g.Count() >= kMaxMembers) return Refuse(from, search.group, "it is full");
            target = &g;
        } else if (mode != uint8_t(NetplayLobby::Mode::FriendHost)) {
            for (auto& [id, g] : groups_) {
                const bool sameGame = tool || !g.HasGame() || (g.build == search.build && g.pack == search.pack);
                if (g.mode == mode && sameGame && !g.suspended && g.Players() + players <= MaxPlayers(mode) &&
                    g.Count() < kMaxMembers) {
                    target = &g;
                    break;
                }
            }
        }
        if (!target) {
            const uint32_t id = FriendRoom(mode) ? NewFriendRoomId() : nextId_++;
            target = &groups_[id];
            target->id = id;
            target->mode = mode;
        }
        uint8_t index = 0;
        while (index < kMaxMembers && target->members[index]) ++index;
        if (index >= kMaxMembers) return;
        auto member = std::make_unique<Member>();
        member->address = from;
        member->players = uint8_t(players);
        member->tool = tool;
        member->vr = search.vr;
        member->name.assign(search.name, strnlen(search.name, kLobbyNameBytes));
        member->heard = Clock::now();
        target->members[index] = std::move(member);
        ++g_servedMembers;
        if (tool && (search.flags & kSearchShowFakes)) {
            // Its fake players as puppets in the views (see above): a full view, a full row of Others,
            // and past those (a friend room past 24) members whose votes count (Beyond).
            uint32_t made = 0;
            for (uint8_t p = 0; p < kMaxMembers && made < players; ++p) {
                if (target->members[p]) continue;
                auto puppet = std::make_unique<Member>();
                puppet->puppet = true;
                puppet->owner = index;
                puppet->name = "fake " + std::to_string(++made);
                target->members[p] = std::move(puppet);
            }
            RT_LOGF("netplay", "lobby: %u puppet(s) show the fake players in the views\n", made);
        }
        if (target->host == kNoMember) target->host = FirstGame(*target);
        if (!tool && !target->room) {
            target->build = search.build;
            target->pack = search.pack;
            OpenRoom(*target);
        }
        UpdateViews(*target);
        RT_LOGF("netplay", "lobby: %s (%s) joins group %u (%s) as member %u%s, %u players in it; host member %u\n",
                target->members[index]->name.c_str(), Describe(from).c_str(), target->id, ModeName(mode), index,
                tool ? " (a test tool's fake players)" : "", target->Players(), target->host);
        SendGroup(*target);
    }

    void Remove(LobbyGroup& group, uint8_t member, const char* why) {
        RT_LOGF("netplay", "lobby: member %u %s group %u\n", member, why, group.id);
        group.members[member].reset();
        --g_servedMembers;
        for (auto& m : group.members)  // its puppets go with it
            if (m && m->puppet && m->owner == member) m.reset();
        if (group.host == member) group.host = FirstGame(group);
        if (group.Empty()) {
            CloseRoom(group);
            groups_.erase(group.id);
            return;
        }
        UpdateViews(group);
        SendGroup(group);
    }

    void DropQuiet(Clock::time_point now) {
        std::vector<std::pair<uint32_t, uint8_t>> quiet;
        for (auto& [id, g] : groups_)
            for (size_t i = 0; i < g.members.size(); ++i)
                if (g.members[i] && !g.members[i]->puppet && now - g.members[i]->heard > kGone) quiet.emplace_back(id, uint8_t(i));
        for (auto [id, m] : quiet) {
            auto it = groups_.find(id);
            if (it != groups_.end() && it->second.members[m]) Remove(it->second, m, "timed out of");
        }
    }

    // Each member's own view of the group (a tool's: none, only the host's room and the totals).
    void SendGroup(const LobbyGroup& group) {
        GroupBody base;
        base.id = group.id;
        base.hostRoomPort = group.roomPort;  // at the lobby's own address (hostAddress 0)
        base.totalPlayers = uint8_t(std::min<uint32_t>(group.Players(), 255));
        base.totalMembers = uint8_t(std::min<uint32_t>(group.Count(), 255));
        const uint8_t templateMember = group.Template();
        for (size_t i = 0; i < group.members.size(); ++i) {
            const Member* m = group.members[i].get();
            if (!m || m->puppet) continue;
            GroupBody body = base;
            if (!m->tool) {
                body.myAid = m->AidOf(uint8_t(i));
                body.hostAid = group.host != kNoMember ? m->AidOf(group.host) : kNoAid;
                for (uint8_t a = 0; a < kMaxAids; ++a) {
                    if (m->view[a] == kNoMember) continue;
                    const Member& seen = *group.members[m->view[a]];
                    body.aids |= uint16_t(1u << a);
                    body.players[a] = seen.players;
                    body.vr[a] = seen.puppet && templateMember != kNoMember ? group.members[templateMember]->vr : seen.vr;
                }
            }
            const auto out = Datagram(LobbyKind::Group, kNoAid, group.suspended ? 1 : 0, &body);
            SendTo(socket_, out.data(), out.size(), m->address);
            if (!m->tool) SendOthers(group, uint8_t(i));
        }
    }

    // Member j as an entry of game `to`'s Others (or OthersPage).
    static void FillOther(const LobbyGroup& group, size_t j, uint8_t templateMember, OtherEntry& entry) {
        const Member* source = group.members[j].get();
        const bool puppet = source->puppet;
        if (puppet) source = templateMember != kNoMember ? group.members[templateMember].get() : nullptr;
        entry.defaultMii = uint8_t(j % NetplayLobby::kDefaultMiis);
        if (!source) return;
            entry.vr = source->vr;
            entry.voted = source->voted ? 1 : 0;
            entry.course = source->course;
            if (puppet && entry.voted) {
                // A puppet votes a course of its own (the template's random vote made every row the
                // same, play-test 10.12.2026): a course, or an arena in a battle's vote.
                entry.course = int8_t(source->course >= 32 ? 32 + j % 10 : (j * 5) % 32);
                // MKW100_NETPLAY_LOBBY_TEST_PUPPET_VOTE_DELAY=N (tests): the puppets vote N seconds
                // after the template (the host's hold for the votes past 12).
                static const int delay = [] {
                    const char* text = std::getenv("MKW100_NETPLAY_LOBBY_TEST_PUPPET_VOTE_DELAY");
                    return text ? std::atoi(text) : 0;
                }();
                if (delay > 0 && Clock::now() - source->votedAt < std::chrono::seconds(delay)) entry.voted = 0;
            }
        // A puppet shows a default Mii of its own (with the template's they all looked the same).
        entry.hasMii = source->hasMii && !puppet ? 1 : 0;
        if (entry.hasMii) std::memcpy(entry.mii, source->mii.data(), sizeof(entry.mii));
    }

    // Is member j among the members game `to`'s view has no room for?
    static bool PastView(const LobbyGroup& group, const Member& m, size_t j, uint8_t to) {
        return j != to && (group.Game(j) || group.Puppet(j)) && m.AidOf(uint8_t(j)) == kNoAid;
    }

    // The 12 of them from `first` (OthersAsk): the friend room page's turns past 24.
    void SendOthersPage(const LobbyGroup& group, uint8_t to, uint8_t first) {
        const Member& m = *group.members[to];
        const uint8_t templateMember = group.Template();
        OthersBody body;
        uint32_t seen = 0;
        for (size_t j = 0; j < group.members.size(); ++j) {
            if (!PastView(group, m, j, to)) continue;
            if (seen++ < first || body.count >= NetplayLobby::kMaxOthers) continue;
            FillOther(group, j, templateMember, body.entries[body.count++]);
        }
        body.pad[0] = first;
        body.pad[1] = uint8_t(std::min<uint32_t>(seen, 255));
        const auto out = Datagram(LobbyKind::OthersPage, kNoAid, 0, &body, 4 + sizeof(OtherEntry) * body.count);
        SendTo(socket_, out.data(), out.size(), m.address);
    }

    // The members game `to`'s view has no room for (see "Others" above).
    void SendOthers(const LobbyGroup& group, uint8_t to) {
        const Member& m = *group.members[to];
        const uint8_t templateMember = group.Template();
        OthersBody body;
        for (size_t j = 0; j < group.members.size() && body.count < NetplayLobby::kMaxOthers; ++j) {
            if (!PastView(group, m, j, to)) continue;
            FillOther(group, j, templateMember, body.entries[body.count++]);
        }
        // Past those, only the votes (a byte count, then voted and course for each): an older game
        // reads no further than the entries.
        std::vector<uint8_t> beyond(1, 0);
        uint32_t seen = 0;
        for (size_t j = 0; j < group.members.size() && beyond[0] < 200; ++j) {
            if (j == to || !(group.Game(j) || group.Puppet(j)) || m.AidOf(uint8_t(j)) != kNoAid) continue;
            if (seen++ < body.count) continue;  // among the entries
            const Member* source = group.members[j].get();
            const bool puppet = source->puppet;
            if (puppet) source = templateMember != kNoMember ? group.members[templateMember].get() : nullptr;
            const bool voted = source && source->voted;
            const int8_t course = !voted ? int8_t(-1) : puppet ? int8_t(source->course >= 32 ? 32 + j % 10 : (j * 5) % 32) : source->course;
            beyond.push_back(voted ? 1 : 0);
            beyond.push_back(uint8_t(course));
            ++beyond[0];
        }
        auto out = Datagram(LobbyKind::Others, kNoAid, 0, &body, 4 + sizeof(OtherEntry) * body.count);
        out.insert(out.end(), beyond.begin(), beyond.end());
        SendTo(socket_, out.data(), out.size(), m.address);
    }

    // ---- the race rooms ----
    //
    // Every group gets its race room here, a relay (netplay_relay.cpp) on a port of the lobby's own
    // address from firstRoomPort_ on: every game, the host's included, only sends to the lobby's PC
    // or server, so no player needs a reachable port. The host's game joins it for slot 0 and starts
    // the races; when it leaves, the relay closes the room for everyone, and the group gets a new room
    // (on the next port, so its games see it is a new one) for its next host.
    void OpenRoom(LobbyGroup& group) {
        for (uint16_t tried = 0; tried < roomPorts_; ++tried) {
            const uint16_t port = uint16_t(firstRoomPort_ + nextRoom_ % roomPorts_);
            nextRoom_ = uint16_t((nextRoom_ + 1) % roomPorts_);
            bool used = false;
            for (const auto& [id, g] : groups_) used = used || (g.room && g.roomPort == port);
            if (used) continue;
            NetplayRelay::Options options;
            options.bindHost = "0.0.0.0";
            options.port = port;
            options.delay = kRoomDelay;
            options.build = group.build;
            options.pack = group.pack;
            options.packName = "the room's";
            options.lobbyRoom = true;
            group.room = NetplayRelay::OpenRoom(options);
            if (!group.room) continue;  // the port is taken on this PC
            group.roomPort = port;
            RT_LOGF("netplay", "lobby: group %u's race room is on UDP port %u\n", group.id, unsigned(port));
            return;
        }
        RT_LOGF("netplay", "lobby: no free race room port (%u from %u) for group %u\n", unsigned(roomPorts_),
                unsigned(firstRoomPort_), group.id);
    }

    void CloseRoom(LobbyGroup& group) {
        if (!group.room) return;
        NetplayRelay::CloseRoom(group.room);
        group.room = nullptr;
        group.roomPort = 0;
    }

    void ReplaceClosedRoom(LobbyGroup& group) {
        if (group.room ? !NetplayRelay::RoomClosed(group.room) : !group.HasGame()) return;
        if (group.room) RT_LOGF("netplay", "lobby: group %u's race room closed (its host left)\n", group.id);
        CloseRoom(group);
        if (group.HasGame()) OpenRoom(group);
    }

    static constexpr uint32_t kRoomDelay = 4;  // Netplay::kWfcRoomDelay; the host's Start sets the race's
    Socket socket_ = kNoSocket;
    uint16_t firstRoomPort_ = 0, roomPorts_ = 1, nextRoom_ = 0;
    uint32_t nextId_ = 1;
    std::mt19937 random_{std::random_device{}()};
    std::map<uint32_t, LobbyGroup> groups_;
    std::map<uint32_t, PresenceEntry> presence_;  // profile id -> its key and newest Presence
    std::string keysPath_;
};

std::string g_friendKeysFile;  // SetFriendKeysFile, for the lobby Serve starts

// ---- the client (the game thread) ----

struct ClientState {
    Socket socket = kNoSocket;
    sockaddr_in lobby{};
    bool active = false;
    bool suspended = false;       // this game asked for it
    bool groupSuspended = false;  // the lobby says the group takes no new members
    bool toldSuspend = false;     // this game sent Suspend (the host repeats it with its pings)
    SearchBody search;
    std::string lobbyHost;  // as this game was given it: the race rooms are there too
    bool refused = false;   // the lobby refused the search (a friend room that can't be joined)
    NetplayLobby::Group group;
    std::vector<NetplayLobby::Other> others;  // the lobby's newest Others
    std::vector<NetplayLobby::Vote> beyond;  // and the votes past them
    NetplayLobby::OthersPage page;           // the newest OthersPage
    Clock::time_point lastSent{};
    bool voted = false;  // SetVote: this game's course vote, with each ping
    int8_t course = -1;
};
ClientState g_client;

// Friend presence, the client side: the lobby it goes to (resolved once per host:port) and the newest
// Friends answer.
struct PresenceClient {
    std::string resolvedFor;
    sockaddr_in lobby{};
    bool resolved = false;
    bool answered = false;  // a Friends arrived since FriendsAnswer last took one
    bool taken = false;
    std::vector<NetplayLobby::FriendPresence> friends;
    std::vector<std::pair<uint32_t, std::array<uint8_t, NetplayLobby::kMiiBytes>>> miis;  // FriendMii, not taken yet
};
PresenceClient g_presence;

void TakeFriendMiiDatagram(const uint8_t* buffer, int size) {
    if (size < int(sizeof(LobbyHeader) + sizeof(FriendMiiBody)) || g_presence.miis.size() >= 64) return;
    FriendMiiBody body;
    std::memcpy(&body, buffer + sizeof(LobbyHeader), sizeof(body));
    std::array<uint8_t, NetplayLobby::kMiiBytes> mii{};
    std::memcpy(mii.data(), body.mii, mii.size());
    g_presence.miis.emplace_back(body.pid, mii);
}

void TakeFriends(const LobbyHeader& header, const uint8_t* buffer, int size) {
    g_presence.answered = true;
    g_presence.taken = (header.flags & kFriendsTaken) != 0;
    g_presence.friends.clear();
    if (g_presence.taken || size < int(sizeof(LobbyHeader) + sizeof(FriendsBody))) return;
    FriendsBody body;
    std::memcpy(&body, buffer + sizeof(LobbyHeader), sizeof(body));
    for (uint32_t i = 0; i < std::min<uint32_t>(body.count, NetplayLobby::kPresenceFriends); ++i) {
        const FriendEntry& e = body.entries[i];
        g_presence.friends.push_back({e.pid, e.online != 0, e.status, e.players, e.race, e.groupId});
    }
}

void SendToLobby(const std::vector<uint8_t>& datagram) {
    if (g_client.socket != kNoSocket) SendTo(g_client.socket, datagram.data(), datagram.size(), g_client.lobby);
}

// The keepalive: a game whose thread waits (a lockstep race waiting for a human, up to 60 s; play-test
// ww-play-c) does not Poll, and the lobby drops a member quiet for kGone. While this game is in a
// group, a thread of its own pings when the game thread has not for two ping periods.
// A game thread that has not polled for kStuck is stuck for good (no wait of its own lasts that long),
// so the pings stop: the lobby drops this game and the room goes on without it (joinlate-a: a
// newcomer frozen loading its watched race held the room's vote until the host's game left).
constexpr auto kStuck = std::chrono::seconds(90);
std::atomic<bool> g_keepAlive{false};
std::atomic<int64_t> g_lastPing{0};  // Clock ticks of the last Ping or Search sent
std::atomic<int64_t> g_lastPoll{0};  // Clock ticks of the game thread's last Poll

void KeepAliveThread() {
    const int64_t late = std::chrono::duration_cast<Clock::duration>(kPingEvery * 2).count();
    // DIAG MKW100_NETPLAY_TEST_STUCK_SECONDS=N: another limit (a long one: what the room does on its own).
    static const char* stuckText = std::getenv("MKW100_NETPLAY_TEST_STUCK_SECONDS");
    const auto stuckSeconds = stuckText && stuckText[0] ? std::chrono::seconds(std::atoi(stuckText)) : kStuck;
    const int64_t stuck = std::chrono::duration_cast<Clock::duration>(stuckSeconds).count();
    bool quiet = false;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!g_keepAlive.load()) continue;
        const int64_t now = Clock::now().time_since_epoch().count();
        if (now - g_lastPoll.load() >= stuck) {
            if (!quiet) {
                quiet = true;
                RT_LOGF("netplay", "lobby: the game thread has not run for %lld s; no more keepalive pings (the room goes on without this game)\n",
                        static_cast<long long>(stuckSeconds.count()));
            }
            continue;
        }
        quiet = false;
        if (now - g_lastPing.load() < late) continue;
        g_lastPing.store(now);
        SendToLobby(Datagram<SearchBody>(LobbyKind::Ping, kNoAid, 0, nullptr));
    }
}

}  // namespace NetplayLobbyDetail

namespace NetplayLobby {
using namespace NetplayLobbyDetail;

bool Serve(uint16_t port, uint16_t firstRoomPort, uint16_t roomPorts) {
    static std::unique_ptr<Server> server;
    if (server) return true;
    auto created = std::make_unique<Server>();
    created->SetKeysFile(g_friendKeysFile);
    if (!created->Start(port, firstRoomPort, roomPorts)) {
        RT_LOGF("netplay", "lobby: port %u could not be bound\n", unsigned(port));
        return false;
    }
    server = std::move(created);
    RT_LOGF("netplay", "lobby: serving on UDP port %u, race rooms on %u-%u\n", unsigned(port), unsigned(firstRoomPort),
            unsigned(firstRoomPort + std::max<uint16_t>(roomPorts, 1) - 1));
    return true;
}

void Search(const std::string& host, uint16_t port, Mode mode, uint8_t localPlayers, uint64_t build, uint64_t pack,
            const std::string& name, uint32_t group) {
    Leave();
    static std::once_flag keepAlive;
    std::call_once(keepAlive, [] { std::thread(KeepAliveThread).detach(); });
    if (!Resolve(host, port, g_client.lobby)) {
        RT_LOGF("netplay", "lobby: %s could not be resolved\n", host.c_str());
        return;
    }
    if (g_client.socket == kNoSocket) g_client.socket = OpenUdp(INADDR_ANY, 0);
    if (g_client.socket == kNoSocket) return;
    const uint32_t vr = g_client.search.vr;  // SetVr's
    g_client.search = SearchBody{};
    g_client.search.vr = vr;
    g_client.search.build = build;
    g_client.search.mode = uint8_t(mode);
    g_client.search.players = localPlayers ? localPlayers : 1;
    g_client.search.pack = pack;
    g_client.search.group = group;
    g_client.lobbyHost = host;
    g_client.refused = false;
    std::strncpy(g_client.search.name, name.c_str(), kLobbyNameBytes - 1);
    g_client.group = Group{};
    g_client.page = OthersPage{};
    g_client.active = true;
    g_client.suspended = false;
    g_client.groupSuspended = false;
    g_client.toldSuspend = false;
    g_client.lastSent = Clock::time_point{};
    const char* what = mode == Mode::Regional ? "regional" : mode == Mode::FriendHost ? "opening a friend room"
                       : mode == Mode::FriendJoin ? "joining a friend room" : "worldwide";
    RT_LOGF("netplay", "lobby: searching (%s%s) at %s:%u\n", what,
            mode == Mode::FriendJoin ? (" " + std::to_string(group)).c_str() : "", host.c_str(), unsigned(port));
}

void Leave() {
    if (!g_client.active) return;
    const auto out = Datagram<SearchBody>(LobbyKind::Leave, kNoAid, 0, nullptr);
    for (int i = 0; i < 3; ++i) SendToLobby(out);
    g_keepAlive.store(false);
    g_client.active = false;
    g_client.group = Group{};
    g_client.others.clear();
    g_client.beyond.clear();
    g_client.page = OthersPage{};
    RT_LOGF("netplay", "lobby: left\n");
}

void Suspend(bool suspended) {
    g_client.suspended = suspended;
    g_client.toldSuspend = true;
    if (g_client.active) SendToLobby(Datagram<SearchBody>(LobbyKind::Suspend, kNoAid, suspended ? 1 : 0, nullptr));
}

void Poll(std::vector<Packet>& received) {
    if (!g_client.active || g_client.socket == kNoSocket) return;
    const auto now = Clock::now();
    g_lastPoll.store(now.time_since_epoch().count());
    const bool inGroup = g_client.group.id != 0;
    if (now - g_client.lastSent >= (inGroup ? std::chrono::duration_cast<Clock::duration>(kPingEvery) : kSearchEvery)) {
        g_client.lastSent = now;
        g_lastPing.store(now.time_since_epoch().count());
        PingBody ping;
        ping.vr = g_client.search.vr;
        ping.voted = g_client.voted ? 1 : 0;
        ping.course = g_client.course;
        SendToLobby(inGroup ? Datagram(LobbyKind::Ping, kNoAid, 0, &ping)
                            : Datagram(LobbyKind::Search, kNoAid, 0, &g_client.search));
        // The host's Suspend again: a lost one would leave the room open or closed for good.
        if (inGroup && g_client.toldSuspend && g_client.group.myAid == g_client.group.hostAid) {
            SendToLobby(Datagram<SearchBody>(LobbyKind::Suspend, kNoAid, g_client.suspended ? 1 : 0, nullptr));
        }
    }
    uint8_t buffer[kMaxDatagram + 64];
    sockaddr_in from{};
    for (int size; (size = Receive(g_client.socket, buffer, sizeof(buffer), from)) > 0;) {
        LobbyHeader header;
        if (!ParseLobby(buffer, size, header)) continue;
        if (header.kind == LobbyKind::Friends && g_presence.resolved && SameAddress(from, g_presence.lobby)) {
            TakeFriends(header, buffer, size);
            continue;
        }
        if (header.kind == LobbyKind::FriendMii && g_presence.resolved && SameAddress(from, g_presence.lobby)) {
            TakeFriendMiiDatagram(buffer, size);
            continue;
        }
        if (!SameAddress(from, g_client.lobby)) continue;
        if (header.kind == LobbyKind::Group && size >= int(sizeof(header) + sizeof(GroupBody))) {
            GroupBody body;
            std::memcpy(&body, buffer + sizeof(header), sizeof(body));
            Group next;
            next.id = body.id;
            next.myAid = body.myAid;
            next.hostAid = body.hostAid;
            next.aids = body.aids;
            std::memcpy(next.players, body.players, sizeof(next.players));
            std::memcpy(next.vr, body.vr, sizeof(next.vr));
            if (body.hostAddress) {
                in_addr address{};
                address.s_addr = body.hostAddress;
                char text[INET_ADDRSTRLEN] = {};
                inet_ntop(AF_INET, &address, text, sizeof(text));
                next.hostAddress = text;
            } else if (body.hostRoomPort) {
                next.hostAddress = g_client.lobbyHost;  // the lobby runs the room
            }
            next.hostRoomPort = body.hostRoomPort;
            next.totalPlayers = body.totalPlayers;
            next.totalMembers = body.totalMembers;
            if (next.id != g_client.group.id || next.aids != g_client.group.aids || next.hostAid != g_client.group.hostAid ||
                next.totalPlayers != g_client.group.totalPlayers) {
                RT_LOGF("netplay", "lobby: group %u, aid %u, host aid %u, aids 0x%03X; %u players in %u games\n", next.id,
                        next.myAid, next.hostAid, unsigned(next.aids), unsigned(next.totalPlayers), unsigned(next.totalMembers));
            }
            g_client.group = next;
            g_client.groupSuspended = header.flags != 0;
        } else if (header.kind == LobbyKind::Others && size >= int(sizeof(header) + 4)) {
            OthersBody body;
            std::memcpy(&body, buffer + sizeof(header), std::min<size_t>(sizeof(body), size_t(size) - sizeof(header)));
            const uint32_t count = std::min<uint32_t>({body.count, kMaxOthers,
                                                       uint32_t((size_t(size) - sizeof(header) - 4) / sizeof(OtherEntry))});
            if (count != g_client.others.size()) {
                RT_LOGF("netplay", "lobby: %u player(s) past this game's view\n", count);
            }
            g_client.others.resize(count);
            // The votes past them (a newer lobby): after the entries that came.
            const size_t beyondAt = sizeof(header) + 4 + sizeof(OtherEntry) * count;
            g_client.beyond.clear();
            if (size_t(size) > beyondAt) {
                const uint32_t n = std::min<uint32_t>(buffer[beyondAt], uint32_t((size_t(size) - beyondAt - 1) / 2));
                for (uint32_t i = 0; i < n; ++i)
                    g_client.beyond.push_back(Vote{buffer[beyondAt + 1 + i * 2] != 0, int8_t(buffer[beyondAt + 2 + i * 2])});
            }
            for (uint32_t i = 0; i < count; ++i) {
                g_client.others[i].vr = body.entries[i].vr;
                g_client.others[i].hasMii = body.entries[i].hasMii != 0;
                g_client.others[i].defaultMii = uint8_t(body.entries[i].defaultMii % kDefaultMiis);
                g_client.others[i].voted = body.entries[i].voted != 0;
                g_client.others[i].course = body.entries[i].course;
                std::memcpy(g_client.others[i].mii.data(), body.entries[i].mii, kMiiBytes);
            }
        } else if (header.kind == LobbyKind::OthersPage && size >= int(sizeof(header) + 4)) {
            OthersBody body;
            std::memcpy(&body, buffer + sizeof(header), std::min<size_t>(sizeof(body), size_t(size) - sizeof(header)));
            const uint32_t count = std::min<uint32_t>({body.count, kMaxOthers,
                                                       uint32_t((size_t(size) - sizeof(header) - 4) / sizeof(OtherEntry))});
            OthersPage& page = g_client.page;
            page.received = true;
            page.first = body.pad[0];
            page.total = body.pad[1];
            page.others.resize(count);
            for (uint32_t i = 0; i < count; ++i) {
                Other& other = page.others[i];
                other.vr = body.entries[i].vr;
                other.hasMii = body.entries[i].hasMii != 0;
                other.defaultMii = uint8_t(body.entries[i].defaultMii % kDefaultMiis);
                other.voted = body.entries[i].voted != 0;
                other.course = body.entries[i].course;
                std::memcpy(other.mii.data(), body.entries[i].mii, kMiiBytes);
            }
        } else if (header.kind == LobbyKind::Packet && header.aid < kMaxAids) {
            received.push_back(Packet{header.aid, std::vector<uint8_t>(buffer + sizeof(header), buffer + size)});
        } else if (header.kind == LobbyKind::Refuse) {
            RT_LOGF("netplay", "lobby: refused\n");
            g_client.active = false;
            g_client.refused = true;
            g_client.group = Group{};
        }
    }
    g_keepAlive.store(g_client.active && g_client.group.id != 0);
}

uint32_t ServedMembers() { return g_servedMembers.load(); }

const std::vector<Vote>& Beyond() {
    static const std::vector<Vote> none;
    return g_client.active && g_client.group.id != 0 ? g_client.beyond : none;
}

const std::vector<Other>& Others() {
    static const std::vector<Other> none;
    return g_client.active && g_client.group.id != 0 ? g_client.others : none;
}

void AskOthers(uint32_t first) {
    if (!g_client.active || g_client.group.id == 0 || first > 255) return;
    const uint8_t body[4] = {uint8_t(first), 0, 0, 0};
    std::vector<uint8_t> out = Datagram<SearchBody>(LobbyKind::OthersAsk, kNoAid, 0, nullptr);
    out.insert(out.end(), body, body + sizeof(body));
    SendToLobby(out);
}

const OthersPage& LastOthersPage() {
    static const OthersPage none;
    return g_client.active && g_client.group.id != 0 ? g_client.page : none;
}

void SetFriendKeysFile(const std::string& path) { g_friendKeysFile = path; }

void SendPresence(const std::string& host, uint16_t port, const OwnPresence& own) {
    const std::string target = host + ":" + std::to_string(port);
    if (g_presence.resolvedFor != target) {
        g_presence.resolvedFor = target;
        g_presence.resolved = Resolve(host, port, g_presence.lobby);
        if (!g_presence.resolved) RT_LOGF("netplay", "lobby: %s could not be resolved (friends)\n", host.c_str());
    }
    if (!g_presence.resolved) return;
    if (g_client.socket == kNoSocket) g_client.socket = OpenUdp(INADDR_ANY, 0);
    if (g_client.socket == kNoSocket) return;
    PresenceBody body;
    body.pid = own.pid;
    body.key = own.key;
    body.groupId = own.groupId;
    body.status = own.status;
    body.players = own.players;
    body.race = own.race;
    for (size_t i = 0; i < own.friends.size() && body.friendCount < kPresenceFriends; ++i) {
        if (i < own.needMii.size() && own.needMii[i]) body.needMii |= 1u << body.friendCount;
        body.friends[body.friendCount++] = own.friends[i];
    }
    if (own.hasMii) {
        body.miiValid = 1;
        std::memcpy(body.mii, own.mii.data(), sizeof(body.mii));
    }
    const auto out = Datagram(LobbyKind::Presence, kNoAid, 0, &body);
    SendTo(g_client.socket, out.data(), out.size(), g_presence.lobby);
}

bool FriendsAnswer(std::vector<FriendPresence>& friends, bool& taken,
                   std::vector<std::pair<uint32_t, std::array<uint8_t, kMiiBytes>>>& miis) {
    // Poll reads the socket while this game is in a lobby group; otherwise read it here.
    if (!g_client.active && g_client.socket != kNoSocket) {
        uint8_t buffer[kMaxDatagram + 64];
        sockaddr_in from{};
        for (int size; (size = Receive(g_client.socket, buffer, sizeof(buffer), from)) > 0;) {
            LobbyHeader header;
            if (!ParseLobby(buffer, size, header) || !g_presence.resolved || !SameAddress(from, g_presence.lobby)) continue;
            if (header.kind == LobbyKind::Friends) TakeFriends(header, buffer, size);
            if (header.kind == LobbyKind::FriendMii) TakeFriendMiiDatagram(buffer, size);
        }
    }
    miis.swap(g_presence.miis);
    g_presence.miis.clear();
    if (!g_presence.answered) return false;
    g_presence.answered = false;
    friends = g_presence.friends;
    taken = g_presence.taken;
    return true;
}

void SetVr(uint32_t vr) {
    g_client.search.vr = vr;  // Search keeps it
}

void SetVote(bool voted, int8_t course) {
    if (!voted) course = -1;
    if (voted == g_client.voted && course == g_client.course) return;
    g_client.voted = voted;
    g_client.course = course;
    g_client.lastSent = {};  // the next Poll pings at once
}

bool Active() { return g_client.active; }
bool TakeRefusal() {
    const bool refused = g_client.refused;
    g_client.refused = false;
    return refused;
}
const Group& Current() { return g_client.group; }
// The lobby's word, or this game's own Suspend while it is the host (the lobby takes no other's).
bool Suspended() {
    const bool host = g_client.group.id != 0 && g_client.group.myAid == g_client.group.hostAid;
    return g_client.groupSuspended || (g_client.suspended && host);
}

void Send(uint8_t aid, const void* data, uint32_t size) {
    if (!g_client.active || g_client.group.id == 0 || size > kMaxDatagram) return;
    LobbyHeader header;
    header.kind = LobbyKind::Packet;
    header.aid = aid;
    std::vector<uint8_t> out(sizeof(header) + size);
    std::memcpy(out.data(), &header, sizeof(header));
    std::memcpy(out.data() + sizeof(header), data, size);
    SendToLobby(out);
}

} // namespace NetplayLobby
