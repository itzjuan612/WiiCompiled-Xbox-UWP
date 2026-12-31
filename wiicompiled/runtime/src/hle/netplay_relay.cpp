// mkw100 netplay host relay: see netplay_relay.h and docs/mkw100/netplay.md.
//
// The room: a client sends Join (its exe and pack hashes, name and racer choice) until it gets
// Welcome (its slot, a token) or Refuse (a different exe or pack, the room is full, or the race has
// started). Later datagrams carry the token, so a client whose address changes (a NAT mapping that
// expired while it loaded) is still known. Until the start every client gets the room (Room: every
// member's slot, name and racer) whenever it changes and every second. The host's game then sends
// Start (its race, as boot-race arguments and [local_vs] settings); the relay fills in every
// human's racer, closes the room and sends it to everyone until each one acknowledges it.
//
// Forwarding: each human's input for a race frame goes to every other client once, packed with the
// other humans' new frames into Bundle datagrams every kFlushInterval. Each client reports in its
// Input datagrams how far it knows every human's input (ack); a client whose ack stands still for
// kStall gets the frames after it again, which covers lost datagrams.
//
// Desync check: every client sends its race oracle trajectory hash every 120 race frames; the relay
// compares them and tells everyone the first time a human's race differs.
//
// Several races (the in-game panel, netplay_panel.cpp): after its race the host's game sends Reopen;
// once no game is still racing (each one's Ping says where it is), the relay forgets the race and
// opens the room for the next one, with the next race number. Every race datagram carries its race
// number, so a late one from the last race can't land in the next. Players who left (Leave, or
// nothing heard for kGone) are dropped from the room, and at each start the slots close up (0 to
// humans-1, the host's 0 first): Start tells each client its slot for the race.
//
// Watchers (Kind::Watch): a game that comes to the room while its race runs (a newcomer to the online
// pages' room) watches it: it owns no slot, gets the Start and, from race frame 0, every human's input
// (resent kWatchFrames at a time while it catches up: the slots keep the whole race), races it as the
// watched human's game would, and holds up nobody (no drops, no reopen wait). Reopen sends it away.
//
// Tests: MKW100_NETPLAY_RELAY_LAG=<ms> delays every datagram to and from the clients other than the
// host's own game (slot 0) by that much, one way, and MKW100_NETPLAY_RELAY_LOSS=<percent> drops that
// share in each direction, so an internet link can be tried on one PC. Lockstep makes the race
// itself independent of both.

#include "netplay_relay.h"

#include "netplay_protocol.h"
#include "runtime_log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

// Named, not anonymous: the runtime is built in unity batches, where another file's names would clash.
namespace NetplayRelayDetail {

using namespace NetplayWire;
using Clock = std::chrono::steady_clock;

// Race frames kept per slot (a human's, grown as its input comes): the whole race (up to 18 min, then
// the oldest go), so a game back from a hang (stall recovery) and a watcher get every frame they lack.
constexpr uint32_t kRing = 1u << 16;
constexpr uint32_t kRingGrow = 4096;
constexpr auto kFlushInterval = std::chrono::milliseconds(3);
constexpr auto kStall = std::chrono::milliseconds(40);
constexpr uint32_t kResendFrames = 8;
constexpr uint32_t kCatchUpFrames = 96;   // per slot and resend for a client far behind (back from a hang)
constexpr uint32_t kWatchFrames = 128;    // per slot and resend for a watcher catching up
// A game coming later than this into the race waits for the next one instead of watching: a watcher
// replays the race from its start, a few times faster than it runs (about 2.5x measured, 3 games on
// one PC), so later than this the wait to the live race gets long (MKW100_NETPLAY_WATCH_LATEST: race
// frames). 90 s: reaching the globe takes about a minute after the race starts (play-test 17.12).
constexpr uint32_t kWatchLatestFrames = 90 * 60;
constexpr uint32_t kRecordMax = 48;        // states per record
constexpr uint32_t kCheckLogEvery = 1200;  // race frames between "races agree" lines
constexpr auto kStatsInterval = std::chrono::seconds(10);
constexpr auto kGone = std::chrono::seconds(30);          // a client heard from no more is out of the room
constexpr auto kSlowSample = std::chrono::milliseconds(250);  // SlowKick's samples of who holds the race
constexpr auto kSlowWindow = std::chrono::seconds(10);        // and how far back they count
constexpr auto kStillRacing = std::chrono::seconds(10);   // a racing client quiet this long counts as done
constexpr auto kReopenWait = std::chrono::seconds(30);    // the most a reopen waits for racing games
// A human whose input stops coming while other games wait on it (its game crashed, hung or lost
// its connection, or a desync ended its race early) is dropped after this long: every game drives
// its racer with no input from the same race frame on (Kind::Drop), so the race goes on for the
// rest instead of each game timing it out on its own frame.
constexpr auto kDropStall = std::chrono::seconds(5);       // MKW100_NETPLAY_DROP_SECONDS changes it
// At the start barrier a game still loading pings every second; one heard from no more for this
// long while another is ready (it crashed or closed while loading) is dropped from race frame 0.
// Longer than kDropStall: loading can hold the game thread for seconds.
constexpr auto kDropLoading = std::chrono::seconds(15);
constexpr auto kDropRepeat = std::chrono::seconds(1);     // Drop again, for a lost datagram
// Auto input delay (NetplayRelay::SetMaxDelay): every client but tools and watchers gets an Echo this
// often; its round trip is the lowest of the last kEchoSamples (a game busy loading answers late).
constexpr auto kEchoInterval = std::chrono::seconds(1);
constexpr size_t kEchoSamples = 8;
constexpr uint32_t kDelayMarginMs = 25;  // a frame's phase and some jitter, past the two half round trips
constexpr uint32_t kDefaultMaxDelay = 12;

struct Entry {
    uint32_t frame = kNoFrame;
    std::array<uint8_t, kStateBytes> state{};
};

struct Client {
    sockaddr_in address{};
    uint32_t token = 0;
    uint32_t first = 0, count = 0;  // its slots
    uint32_t ack = kNoFrame;        // it knows every human's input up to this race frame
    Clock::time_point ackChanged{}, lastResend{};
    bool lagged = false;            // MKW100_NETPLAY_RELAY_LAG / _LOSS apply
    bool tool = false;              // a test tool (netplay_hub.py), not a game
    bool startAcked = false;
    bool left = false;              // sent Leave during a race: dropped when the room reopens
    bool watcher = false;           // watches the race (Kind::Watch): no slots, holds up nobody
    std::array<char, kNameBytes> name{};  // a watcher's (a member's is in members_)
    bool watchDiffers = false;      // a watcher's race differed from the racers' (logged once)
    uint32_t raceSlot = kNoFrame;   // its first slot in the last race (kNoFrame: it was not in it)
    std::deque<uint32_t> rttMs;     // its last Echo round trips
    Clock::time_point lastEcho{};
    Where where = Where::Room;
    Clock::time_point lastHeard{};
    uint64_t bytesIn = 0, bytesOut = 0;  // since the last traffic line
};

struct Delayed {
    Clock::time_point due;
    sockaddr_in address;
    std::vector<uint8_t> data;
    bool incoming;
};

struct Member {
    std::array<char, kNameBytes> name{};
    uint8_t character = kNoChoice, vehicle = kNoChoice;
    uint32_t vr = 0;  // the Join's (0: none)
    bool tool = false;
};

// A GP's points (the Start's series: per racer the total, u16 LE, and the last race's place, u8) are
// in the last race's slots: its humans first, then the CPUs. This race's humans come from the
// compacted slots, so the entries move with them: `fromOld` gives, per human of this race, its slot in
// the last race (kNoFrame: a newcomer). A newcomer starts with no points from a grid place nobody
// holds (the back); a human who left goes on as a CPU (right after the humans) with its points and
// place, so nobody else takes them; the last CPUs drop out as the racer count stays. Without this,
// whoever came after a leaver took the points of the human before it, and a newcomer a CPU's.
std::vector<uint8_t> RemapSeries(const uint8_t* bytes, size_t size, const std::vector<uint32_t>& fromOld, uint32_t oldHumans) {
    const size_t count = size / 3;
    std::vector<uint8_t> out(bytes, bytes + size);
    if (count == 0) return out;
    oldHumans = uint32_t(std::min<size_t>(oldHumans, count));
    using Entry = std::array<uint8_t, 3>;
    auto entry = [&](size_t i) { return Entry{bytes[i * 3], bytes[i * 3 + 1], bytes[i * 3 + 2]}; };
    std::vector<Entry> entries;
    std::vector<bool> newcomer;
    std::vector<bool> kept(oldHumans, false);
    bool moved = false;
    for (size_t i = 0; i < fromOld.size(); ++i) {
        const uint32_t old = fromOld[i];
        if (old < oldHumans && !kept[old]) {
            kept[old] = true;
            entries.push_back(entry(old));
            newcomer.push_back(false);
            moved = moved || old != i;
        } else {
            entries.push_back(Entry{0, 0, 0});
            newcomer.push_back(true);
            moved = true;
        }
    }
    unsigned leavers = 0;
    for (uint32_t old = 0; old < oldHumans; ++old) {
        if (kept[old]) continue;
        entries.push_back(entry(old));
        newcomer.push_back(false);
        ++leavers;
        moved = true;
    }
    if (!moved) return out;
    for (size_t i = oldHumans; i < count; ++i) {
        entries.push_back(entry(i));
        newcomer.push_back(false);
    }
    entries.resize(count);
    newcomer.resize(count);
    uint8_t lastPlace = 0;
    for (size_t i = 0; i < count; ++i) lastPlace = std::max(lastPlace, bytes[i * 3 + 2]);
    std::vector<bool> used(size_t(lastPlace) + 1, false);
    unsigned newcomers = 0;
    for (size_t i = 0; i < count; ++i) {
        if (newcomer[i]) ++newcomers;
        else used[entries[i][2]] = true;
    }
    uint8_t place = 1;
    for (size_t i = 0; i < count; ++i) {
        if (!newcomer[i]) continue;
        while (place <= lastPlace && used[place]) ++place;
        if (place <= lastPlace) entries[i][2] = place++;
    }
    for (size_t i = 0; i < count; ++i) std::memcpy(out.data() + i * 3, entries[i].data(), 3);
    RT_LOGF("netplay-relay", "GP points: %u newcomer(s) start with none; %u human(s) who left go on as CPUs with theirs; the rest keep their own\n",
            newcomers, leavers);
    return out;
}

struct CheckEntry {
    uint8_t slot = 0;
    uint64_t hash = 0;
    uint32_t reports = 0;
    bool differs = false;
};

uint32_t EnvNumber(const char* name) {
    const char* text = std::getenv(name);
    return text ? uint32_t(std::max(std::atol(text), 0L)) : 0u;
}

// NetplayRelay::SetWatching, or MKW100_NETPLAY_ROOM_WATCH until it is called.
std::atomic<bool> g_roomWatching{true};
std::atomic<bool> g_roomWatchingSet{false};
bool WatchingSetting() {
    if (!g_roomWatchingSet.load()) {
        if (const char* text = std::getenv("MKW100_NETPLAY_ROOM_WATCH"); text && *text) return text[0] != '0';
    }
    return g_roomWatching.load();
}

// NetplayRelay::SetMaxDelay, or MKW100_NETPLAY_MAX_DELAY until it is called.
std::atomic<uint32_t> g_maxDelay{kDefaultMaxDelay};
std::atomic<bool> g_maxDelaySet{false};
uint32_t MaxDelaySetting() {
    if (!g_maxDelaySet.load()) {
        if (const char* text = std::getenv("MKW100_NETPLAY_MAX_DELAY"); text && *text) {
            return std::min<uint32_t>(uint32_t(std::strtoul(text, nullptr, 10)), 60u);
        }
    }
    return g_maxDelay.load();
}

// NetplayRelay::SetSlowKick, or MKW100_NETPLAY_SLOW_KICK=PERCENT:SECONDS until it is called.
std::atomic<uint32_t> g_slowPercent{0}, g_slowSeconds{30};
std::atomic<bool> g_slowSet{false};
void SlowKickSettings(uint32_t& percent, uint32_t& seconds) {
    if (!g_slowSet.load()) {
        if (const char* text = std::getenv("MKW100_NETPLAY_SLOW_KICK"); text && *text) {
            char* end = nullptr;
            percent = uint32_t(std::strtoul(text, &end, 10));
            seconds = end && *end == ':' ? uint32_t(std::strtoul(end + 1, nullptr, 10)) : 30u;
            percent = std::min(percent, 100u);
            seconds = std::max(seconds, 5u);
            return;
        }
    }
    percent = g_slowPercent.load();
    seconds = g_slowSeconds.load();
}

class Relay {
public:
    Relay(const NetplayRelay::Options& options, Socket socket)
        : options_(options), socket_(socket), ring_(kSlots), owner_(kSlots, -1), lowest_(kSlots, kNoFrame),
          newest_(kSlots, kNoFrame), dropFrom_(kSlots, kNoFrame), advanced_(kSlots), ready_(kSlots, false), desynced_(kSlots, false), members_(kSlots),
          lagMs_(EnvNumber("MKW100_NETPLAY_RELAY_LAG")), lossPercent_(std::min(EnvNumber("MKW100_NETPLAY_RELAY_LOSS"), 90u)),
          dropStall_(EnvNumber("MKW100_NETPLAY_DROP_SECONDS") ? std::chrono::seconds(EnvNumber("MKW100_NETPLAY_DROP_SECONDS")) : kDropStall),
          tokens_(std::random_device{}()) {
        slowSince_.assign(kSlots, Clock::time_point{});
        SlowKickSettings(slowPercent_, slowSeconds_);
        maxDelay_ = MaxDelaySetting();
        watching_ = WatchingSetting();
        if (!watching_) RT_LOGF("netplay-relay", "newcomers wait for the next race (no watching)\n");
        if (slowPercent_) {
            RT_LOGF("netplay-relay", "slow players: one that alone holds the race under %u%% speed for %u s is dropped\n",
                    slowPercent_, slowSeconds_);
        }
        if (lagMs_ || lossPercent_) {
            RT_LOGF("netplay-relay", "test link for every client but slot 0: %u ms each way, %u%% loss\n", lagMs_, lossPercent_);
        }
    }

    void Stop() { stop_.store(true); }

    void Run() {
        std::vector<uint8_t> buffer(2048);
        auto lastFlush = Clock::now();
        auto lastStats = lastFlush;
        while (!stop_.load()) {
            WaitReadable(socket_, 1);
            sockaddr_in from{};
            for (int size; (size = Receive(socket_, buffer.data(), buffer.size(), from)) > 0;) {
                Incoming(buffer.data(), size_t(size), from);
            }
            const auto now = Clock::now();
            while (!queue_.empty() && queue_.front().due <= now) {
                Delayed item = std::move(queue_.front());
                queue_.pop_front();
                if (item.incoming) Handle(item.data.data(), item.data.size(), item.address);
                else SendTo(socket_, item.data.data(), item.data.size(), item.address);
            }
            if (now - lastFlush >= kFlushInterval) {
                Flush();
                lastFlush = now;
            }
            RoomAndStart(now);
            DropGone(now);
            DropStalled(now);
            SlowKick(now);
            Echo(now);
            if (started_ && reopenAsked_ != Clock::time_point{}) {
                bool racing = false;
                for (const Client& client : clients_) {
                    racing = racing || (!client.tool && !client.watcher && !client.left && client.where == Where::Racing &&
                                        now - client.lastHeard < kStillRacing);
                }
                if (!racing || now - reopenAsked_ > kReopenWait) Reopen(now);
            }
            uint32_t known = UINT32_MAX;
            bool watchersLeft = false;
            for (Client& client : clients_) {
                // A watcher heard from no more (its game closed or left the race) goes.
                if (client.watcher && !client.left && now - client.lastHeard > kGone) {
                    RT_LOGF("netplay-relay", "watcher %s: nothing heard for %lld s; it stopped watching\n", client.name.data(),
                            (long long)std::chrono::duration_cast<std::chrono::seconds>(kGone).count());
                    client.left = true;
                }
                watchersLeft = watchersLeft || (client.watcher && client.left);
                if (client.watcher && client.left) continue;
                Resend(client, now);
                if (!client.tool && !client.watcher) known = std::min(known, client.ack == kNoFrame ? 0u : client.ack);
            }
            if (watchersLeft) RemoveLeft(true);
            known_.store(clients_.empty() ? 0u : known, std::memory_order_relaxed);
            if (raceStarted_ && now - lastStats >= kStatsInterval) {
                const double seconds = std::chrono::duration<double>(now - lastStats).count();
                // Per game client (not a test tool) and race frame, as payload bytes: what each player's
                // connection carries at any speed (add 28 bytes of UDP/IP per datagram).
                const uint32_t frame = newest_[0] == kNoFrame ? 0 : newest_[0];
                // None before the first race frames (the start barrier's traffic): no per-frame figures.
                const double frames = statsFrame_ != 0 && frame > statsFrame_ ? double(frame - statsFrame_) : 0.0;
                uint64_t up = 0, down = 0, games = 0;
                for (Client& client : clients_) {
                    if (!client.tool && !client.watcher) {
                        up += client.bytesIn;
                        down += client.bytesOut;
                        ++games;
                    }
                    client.bytesIn = client.bytesOut = 0;
                }
                RT_LOGF("netplay-relay",
                        "race %.0f frames/s; in %.1f KB/s (%.0f datagrams/s), out %.1f KB/s (%.0f/s), %u resends; "
                        "per game client and race frame: %.0f B up, %.0f B down\n",
                        frames / seconds, bytesIn_ / 1024.0 / seconds, datagramsIn_ / seconds, bytesOut_ / 1024.0 / seconds,
                        datagramsOut_ / seconds, resends_, games && frames ? double(up) / double(games) / frames : 0.0,
                        games && frames ? double(down) / double(games) / frames : 0.0);
                bytesIn_ = bytesOut_ = 0;
                datagramsIn_ = datagramsOut_ = resends_ = 0;
                lastStats = now;
                statsFrame_ = frame;
            }
        }
        // The host left the room: every other game leaves it too (twice: a datagram can get lost).
        for (int i = 0; i < 2; ++i) {
            for (const Client& client : clients_) {
                if (!Owns(client, 0)) Refuse(client.address, false, "the host closed the room");
            }
        }
        RT_LOGF("netplay-relay", "the host closed the room\n");
        ended_.store(true);
    }

    uint32_t Known() const { return known_.load(std::memory_order_relaxed); }
    bool Ended() const { return ended_.load(); }

private:
    bool Lost() { return lossPercent_ != 0 && loss_() % 100 < lossPercent_; }

    void Transmit(const sockaddr_in& to, bool lagged, const void* data, size_t size) {
        bytesOut_ += size;
        ++datagramsOut_;
        if (!lagged) {
            SendTo(socket_, data, size, to);
            return;
        }
        if (Lost()) return;
        const auto* bytes = static_cast<const uint8_t*>(data);
        queue_.push_back({Clock::now() + std::chrono::milliseconds(lagMs_), to, std::vector<uint8_t>(bytes, bytes + size), false});
    }

    void Send(Client& client, const void* data, size_t size) {
        client.bytesOut += size;
        Transmit(client.address, client.lagged, data, size);
    }

    Client* FindToken(uint32_t token) {
        if (token == 0) return nullptr;
        for (Client& client : clients_) {
            if (client.token == token) return &client;
        }
        return nullptr;
    }

    bool Owns(const Client& client, uint32_t slot) const { return slot >= client.first && slot < client.first + client.count; }

    void Incoming(const uint8_t* data, size_t size, const sockaddr_in& from) {
        bytesIn_ += size;
        ++datagramsIn_;
        Header header{};
        if (!ParseHeader(data, size, header)) {
            if (size >= 5 && std::memcmp(data, &kMagic, 4) == 0 && data[4] != kVersion) {
                Refuse(from, false, "this game's netplay version differs from the host's: both need the same MKW100 build");
            }
            return;
        }
        bool lagged = false;
        if (header.kind == Kind::Join) {
            lagged = (lagMs_ || lossPercent_) && header.slot != 0;
        } else if (const Client* client = FindToken(header.token)) {
            lagged = client->lagged;
        }
        if (!lagged) {
            Handle(data, size, from);
        } else if (!Lost()) {
            queue_.push_back({Clock::now() + std::chrono::milliseconds(lagMs_), from, std::vector<uint8_t>(data, data + size), true});
        }
    }

    void Handle(const uint8_t* data, size_t size, const sockaddr_in& from) {
        Header header{};
        if (!ParseHeader(data, size, header)) return;
        if (header.kind == Kind::Join) {
            HandleJoin(header, data, size, from);
            return;
        }
        if (header.kind == Kind::Watch) {
            HandleWatch(header, data, size, from);
            return;
        }
        Client* client = FindToken(header.token);
        if (!client) return;
        client->bytesIn += size;
        client->lastHeard = Clock::now();
        // A watcher's datagrams (its Pings) say how far it knows every human's input.
        if (client->watcher && started_ && header.race == race_ && header.ack != kNoFrame &&
            (client->ack == kNoFrame || header.ack > client->ack)) {
            client->ack = header.ack;
            client->ackChanged = client->lastHeard;
        }
        if (!SameAddress(client->address, from)) {
            RT_LOGF("netplay-relay", "slot %u moved from %s to %s\n", client->first, Describe(client->address).c_str(),
                    Describe(from).c_str());
            client->address = from;
        }
        // Race traffic of another race (a late datagram of the last one, or one before this start).
        const bool raceTraffic = header.kind == Kind::Input || header.kind == Kind::Ready || header.kind == Kind::Check;
        if (raceTraffic && (!started_ || header.race != race_)) return;
        switch (header.kind) {
        case Kind::Input:
            HandleInput(*client, header, data, size);
            break;
        case Kind::Ready:
            for (uint32_t slot = client->first; slot < client->first + client->count; ++slot) ready_[slot] = true;
            SendReadySet(*client);
            break;
        case Kind::Check:
            if (client->watcher) {
                if (size >= sizeof(Header) + sizeof(CheckBody)) {
                    CheckBody body{};
                    std::memcpy(&body, data + sizeof(Header), sizeof(body));
                    HandleWatcherCheck(*client, header.newest, body.hash);
                }
            } else if (size >= sizeof(Header) + sizeof(CheckBody)) {
                CheckBody body{};
                std::memcpy(&body, data + sizeof(Header), sizeof(body));
                HandleCheck(*client, header.newest, body.hash);
            }
            break;
        case Kind::Start:
            if (Owns(*client, 0)) HandleStart(data, size);
            break;
        case Kind::StartAck:
            if (header.race == race_) client->startAcked = true;
            break;
        case Kind::Echo: {
            const uint32_t rtt = NowMs() - header.newest;
            if (rtt < 5000) {
                client->rttMs.push_back(rtt);
                if (client->rttMs.size() > kEchoSamples) client->rttMs.pop_front();
            }
            break;
        }
        case Kind::Ping: {
            const Where where = Where(std::min<uint32_t>(header.count, uint32_t(Where::Room)));
            if (where != client->where) {
                client->where = where;
                roomDirty_ = true;
            }
            break;
        }
        case Kind::Reopen:
            if (Owns(*client, 0) && started_ && reopenAsked_ == Clock::time_point{}) {
                reopenAsked_ = Clock::now();
                RT_LOGF("netplay-relay", "the host is back in the room; it reopens once no game is racing\n");
            }
            break;
        case Kind::Leave:
            if (client->watcher) {
                if (!client->left) RT_LOGF("netplay-relay", "watcher %s stopped watching\n", client->name.data());
                client->left = true;
            } else if (Owns(*client, 0) && options_.lobbyRoom) {
                if (!stop_.exchange(true)) {  // a game sends Leave three times
                    RT_LOGF("netplay-relay", "the host (%s) left; the room closes\n", members_[0].name.data());
                }
            } else if (!Owns(*client, 0)) {
                RT_LOGF("netplay-relay", "slot %u (%s) left\n", client->first, members_[client->first].name.data());
                client->left = true;
                if (!started_) RemoveLeft();
            }
            break;
        default:
            break;
        }
    }

    // Drops the clients that left, and renumbers owner_ (an index into clients_).
    void RemoveLeft(bool watchersOnly = false) {
        bool removed = false;
        for (size_t i = clients_.size(); i-- > 0;) {
            if (!clients_[i].left || (watchersOnly && !clients_[i].watcher)) continue;
            for (uint32_t slot = clients_[i].first; slot < clients_[i].first + clients_[i].count; ++slot) members_[slot] = Member{};
            clients_.erase(clients_.begin() + std::ptrdiff_t(i));
            removed = true;
        }
        if (!removed) return;
        std::fill(owner_.begin(), owner_.end(), -1);
        for (size_t i = 0; i < clients_.size(); ++i) {
            for (uint32_t slot = clients_[i].first; slot < clients_[i].first + clients_[i].count; ++slot) owner_[slot] = int(i);
        }
        roomDirty_ = true;
    }

    // In the room: a client heard from no more for kGone (its game closed) is out. The host's own game
    // is never dropped; in a lobby room the host's game going quiet closes the room.
    void DropGone(Clock::time_point now) {
        if (started_) return;
        bool any = false;
        for (Client& client : clients_) {
            if (options_.lobbyRoom && Owns(client, 0) && now - client.lastHeard > kGone) {
                RT_LOGF("netplay-relay", "the host (%s): nothing heard for %lld s; the room closes\n", members_[0].name.data(),
                        (long long)std::chrono::duration_cast<std::chrono::seconds>(kGone).count());
                stop_.store(true);
                return;
            }
            if (!Owns(client, 0) && !client.left && now - client.lastHeard > kGone) {
                RT_LOGF("netplay-relay", "slot %u (%s): nothing heard for %lld s; out of the room\n", client.first,
                        members_[client.first].name.data(),
                        (long long)std::chrono::duration_cast<std::chrono::seconds>(kGone).count());
                client.left = true;
                any = true;
            }
        }
        if (any) RemoveLeft();
    }

    // After a race: forget it and open the room for the next one.
    void Reopen(Clock::time_point now) {
        // The race is over: its watchers go (each comes back as a member for the next race).
        for (Client& client : clients_) {
            if (!client.watcher) continue;
            if (!client.left) Refuse(client.address, client.lagged, "the race is over");
            client.left = true;
        }
        watcherHashes_.clear();
        started_ = false;
        raceStarted_ = false;
        reopenAsked_ = {};
        humans_ = 0;
        if (++race_ == 0) race_ = 1;
        for (auto& slot : ring_) std::vector<Entry>().swap(slot);
        std::fill(lowest_.begin(), lowest_.end(), kNoFrame);
        std::fill(newest_.begin(), newest_.end(), kNoFrame);
        std::fill(dropFrom_.begin(), dropFrom_.end(), kNoFrame);
        std::fill(slowSince_.begin(), slowSince_.end(), Clock::time_point{});
        slowSamples_.clear();
        std::fill(ready_.begin(), ready_.end(), false);
        std::fill(desynced_.begin(), desynced_.end(), false);
        checks_.clear();
        fresh_.clear();
        statsFrame_ = 0;
        for (Client& client : clients_) {
            client.ack = kNoFrame;
            client.ackChanged = now;
            client.startAcked = false;
            if (!Owns(client, 0) && now - client.lastHeard > kGone) client.left = true;  // a command-line game that exited
        }
        RemoveLeft();
        known_.store(0, std::memory_order_relaxed);
        roomDirty_ = true;
        RT_LOGF("netplay-relay", "the room is open again (race %u next), %zu game(s) in it\n", unsigned(race_), clients_.size());
    }

    uint32_t Capacity() const { return options_.humans ? std::min<uint32_t>(options_.humans, kSlots) : kSlots; }

    // Before the start: the room to everyone when it changed, and every second. After it: Start again
    // to whoever has not acknowledged it.
    void RoomAndStart(Clock::time_point now) {
        if (started_) {
            if (now - lastStart_ < std::chrono::milliseconds(250)) return;
            lastStart_ = now;
            for (Client& client : clients_) {
                if (client.startAcked || client.left) continue;
                Header header = MakeHeader(Kind::Start, client.first, 0, 0, kNoFrame, client.token, race_);
                std::memcpy(start_.data(), &header, sizeof(header));
                Send(client, start_.data(), start_.size());
            }
            return;
        }
        if (!roomDirty_ && now - lastRoom_ < std::chrono::seconds(1)) return;
        roomDirty_ = false;
        lastRoom_ = now;
        std::vector<RoomEntry> entries;
        for (uint32_t slot = 0; slot < kSlots; ++slot) {
            if (owner_[slot] < 0) continue;
            const Client& owner = clients_[size_t(owner_[slot])];
            const uint8_t flags = uint8_t((members_[slot].tool ? kRoomTool : 0) | (owner.where == Where::Room ? kRoomInRoom : 0));
            RoomEntry entry{uint8_t(slot), members_[slot].character, members_[slot].vehicle, flags, {}};
            std::memcpy(entry.name, members_[slot].name.data(), kNameBytes);
            entries.push_back(entry);
        }
        constexpr size_t kPerDatagram = (kMaxDatagram - sizeof(Header)) / sizeof(RoomEntry);
        for (Client& client : clients_) {
            for (size_t first = 0; first < entries.size(); first += kPerDatagram) {
                const size_t count = std::min(kPerDatagram, entries.size() - first);
                std::vector<uint8_t> datagram(sizeof(Header) + count * sizeof(RoomEntry));
                const Header header = MakeHeader(Kind::Room, options_.humans > 255 ? 0 : options_.humans, uint32_t(count),
                                                 uint32_t(entries.size()), uint32_t(first), client.token, race_);
                std::memcpy(datagram.data(), &header, sizeof(header));
                std::memcpy(datagram.data() + sizeof(header), entries.data() + first, count * sizeof(RoomEntry));
                Send(client, datagram.data(), datagram.size());
            }
        }
    }

    // The host's game starts the race: the slots close up (whoever left made a gap), every member's
    // racer goes in, and the room closes.
    void HandleStart(const uint8_t* data, size_t size) {
        if (started_ || reopenAsked_ != Clock::time_point{} || size < sizeof(Header) + sizeof(StartBody)) return;
        StartBody body{};
        std::memcpy(&body, data + sizeof(Header), sizeof(body));
        const size_t text = std::min<size_t>(body.textLength, size - sizeof(Header) - sizeof(body));
        const size_t series = std::min<size_t>(body.seriesLength, size - sizeof(Header) - sizeof(body) - text);
        RemoveLeft();
        std::vector<size_t> order(clients_.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [this](size_t a, size_t b) { return clients_[a].first < clients_[b].first; });
        std::vector<Member> members(kSlots);
        std::vector<uint32_t> fromOld;  // per human of this race: its slot in the last race
        uint32_t humans = 0;
        for (const size_t i : order) {
            Client& client = clients_[i];
            for (uint32_t k = 0; k < client.count; ++k) {
                members[humans + k] = members_[client.first + k];
                fromOld.push_back(client.raceSlot == kNoFrame ? kNoFrame : client.raceSlot + k);
            }
            client.raceSlot = humans;
            if (client.first != humans) {
                RT_LOGF("netplay-relay", "slot %u is slot %u for this race\n", client.first, humans);
            }
            client.first = humans;
            humans += client.count;
            client.where = Where::Racing;
            client.startAcked = false;
        }
        members_ = std::move(members);
        std::fill(owner_.begin(), owner_.end(), -1);
        for (size_t i = 0; i < clients_.size(); ++i) {
            for (uint32_t slot = clients_[i].first; slot < clients_[i].first + clients_[i].count; ++slot) owner_[slot] = int(i);
        }
        if (humans == 0) return;
        body.delay = uint8_t(AutoDelay(body.delay));
        body.humans = uint16_t(humans);
        body.textLength = uint16_t(text);
        body.seriesLength = uint16_t(series);
        start_.assign(sizeof(Header) + sizeof(body) + text + humans * 6 + series, 0);
        std::memcpy(start_.data() + sizeof(Header), &body, sizeof(body));
        std::memcpy(start_.data() + sizeof(Header) + sizeof(body), data + sizeof(Header) + sizeof(body), text);
        for (uint32_t slot = 0; slot < humans; ++slot) {
            start_[sizeof(Header) + sizeof(body) + text + slot * 2] = members_[slot].character;
            start_[sizeof(Header) + sizeof(body) + text + slot * 2 + 1] = members_[slot].vehicle;
            for (uint32_t b = 0; b < 4; ++b)
                start_[sizeof(Header) + sizeof(body) + text + humans * 2 + slot * 4 + b] = uint8_t(members_[slot].vr >> (8 * b));
        }
        if (series) {
            const std::vector<uint8_t> moved = RemapSeries(data + sizeof(Header) + sizeof(body) + text, series, fromOld, lastRaceHumans_);
            std::memcpy(start_.data() + sizeof(Header) + sizeof(body) + text + humans * 6, moved.data(), series);
        }
        humans_ = humans;
        lastRaceHumans_ = humans;
        started_ = true;
        lastStart_ = Clock::time_point{};
        RT_LOGF("netplay-relay", "the host started the race with %u humans; the room is closed\n", humans);
    }

    // The relay's clock for Echo, in ms (wraps after 49 days; only differences count).
    static uint32_t NowMs() {
        return uint32_t(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
    }

    // Every game in the room or the race gets an Echo about once a second; it sends it straight back.
    void Echo(Clock::time_point now) {
        if (!maxDelay_) return;
        for (Client& client : clients_) {
            if (client.tool || client.watcher || client.left || now - client.lastEcho < kEchoInterval) continue;
            client.lastEcho = now;
            const Header header = MakeHeader(Kind::Echo, client.first, 0, NowMs(), kNoFrame, client.token);
            Send(client, &header, sizeof(header));
        }
    }

    // A client's round trip to the relay: the lowest of its last Echoes (kNoFrame: none yet).
    static uint32_t RoundTrip(const Client& client) {
        if (client.rttMs.empty()) return kNoFrame;
        return *std::min_element(client.rttMs.begin(), client.rttMs.end());
    }

    // The input delay for this race (HandleStart, the slots already closed up): a human's input for
    // race frame f + delay leaves its game at frame f and reaches another's through the relay in about
    // half of each one's round trip, which must fit in the delay's frames. So the two slowest round
    // trips decide it, never below the host's own delay, at most maxDelay_.
    uint32_t AutoDelay(uint32_t hostDelay) {
        if (!maxDelay_) return hostDelay;
        uint32_t slowest = 0, second = 0, slowSlot = kNoFrame, secondSlot = kNoFrame;
        std::string trips;
        for (const Client& client : clients_) {
            if (client.tool || client.watcher || client.count == 0) continue;
            const uint32_t rtt = RoundTrip(client);
            if (rtt == kNoFrame) continue;
            if (trips.size() < 160) trips += (trips.empty() ? "" : ", ") + std::to_string(client.first) + ": " + std::to_string(rtt) + " ms";
            if (rtt > slowest) {
                second = slowest, secondSlot = slowSlot;
                slowest = rtt, slowSlot = client.first;
            } else if (rtt > second) {
                second = rtt, secondSlot = client.first;
            }
        }
        if (trips.empty()) return hostDelay;
        const uint32_t needMs = (slowest + second) / 2 + kDelayMarginMs;
        const uint32_t frames = (needMs * 60 + 999) / 1000;
        const uint32_t delay = std::max(hostDelay, std::min(frames, std::max(maxDelay_, hostDelay)));
        RT_LOGF("netplay-relay", "round trips to the room (slot: ms) %s; input delay %u race frames%s\n", trips.c_str(), delay,
                delay != hostDelay ? (" (the host's " + std::to_string(hostDelay) + ", raised for slots " + std::to_string(slowSlot) +
                                      (secondSlot != kNoFrame ? " and " + std::to_string(secondSlot) : std::string()) + ")").c_str()
                                   : "");
        return delay;
    }

    void Refuse(const sockaddr_in& to, bool lagged, const std::string& reason) {
        std::vector<uint8_t> datagram(sizeof(Header));
        const Header header = MakeHeader(Kind::Refuse, kAnySlot);
        std::memcpy(datagram.data(), &header, sizeof(header));
        datagram.insert(datagram.end(), reason.begin(), reason.begin() + std::min<size_t>(reason.size(), kMaxDatagram - sizeof(Header)));
        Transmit(to, lagged, datagram.data(), datagram.size());
    }

    void SendWelcome(Client& client) {
        std::array<uint8_t, sizeof(Header) + sizeof(WelcomeBody)> datagram{};
        const Header header = MakeHeader(Kind::Welcome, client.first, client.count, 0, kNoFrame, client.token);
        WelcomeBody body{};
        body.capacity = uint16_t(options_.humans);
        body.delay = uint8_t(options_.delay);
        body.build = options_.build;
        std::memcpy(datagram.data(), &header, sizeof(header));
        std::memcpy(datagram.data() + sizeof(header), &body, sizeof(body));
        Send(client, datagram.data(), datagram.size());
    }

    void HandleJoin(const Header& header, const uint8_t* data, size_t size, const sockaddr_in& from) {
        const bool lagged = (lagMs_ || lossPercent_) && header.slot != 0;
        JoinBody body{};
        std::memcpy(&body, data + sizeof(Header), std::min(size - sizeof(Header), sizeof(body)));
        body.name[kNameBytes - 1] = 0;
        // A member's Join again, with its token: a new name or racer for the next race (the panel's
        // "Change racer"), taken while the room is open.
        if (Client* member = FindToken(header.token)) {
            member->lastHeard = Clock::now();
            member->address = from;
            if (!started_ && member->count == 1) {
                Member& entry = members_[member->first];
                entry.vr = body.vr;
                if (std::memcmp(entry.name.data(), body.name, kNameBytes) != 0 || entry.character != body.character ||
                    entry.vehicle != body.vehicle) {
                    std::memcpy(entry.name.data(), body.name, kNameBytes);
                    entry.character = body.character;
                    entry.vehicle = body.vehicle;
                    roomDirty_ = true;
                    RT_LOGF("netplay-relay", "slot %u is now %s (racer 0x%02X:0x%02X)\n", member->first, body.name,
                            unsigned(body.character), unsigned(body.vehicle));
                }
            }
            SendWelcome(*member);
            return;
        }
        // A repeated Join (the Welcome was lost): the same answer.
        for (Client& client : clients_) {
            if (SameAddress(client.address, from)) {
                client.lastHeard = Clock::now();
                SendWelcome(client);
                return;
            }
        }
        if (body.build != 0 && body.build != options_.build) {
            RT_LOGF("netplay-relay", "refused %s: a different exe\n", Describe(from).c_str());
            Refuse(from, lagged, "this game's MKW100 build differs from the host's: both need the same version of the online-lockstep branch, built with no local changes");
            return;
        }
        if (body.build != 0 && body.pack != options_.pack) {
            RT_LOGF("netplay-relay", "refused %s: a different pack\n", Describe(from).c_str());
            Refuse(from, lagged, "this game runs a different pack than the host's (" + options_.packName + ")");
            return;
        }
        if (started_) {
            // The host is back in the room and it reopens once no game is racing: no answer yet, the
            // newcomer repeats its Join (a Worldwide newcomer from the lobby's room comes in then).
            if (reopenAsked_ != Clock::time_point{}) return;
            Refuse(from, lagged, "the race has already started");
            return;
        }
        const uint32_t count = std::max<uint32_t>(header.count, 1);
        uint32_t first = kNoFrame;
        if (header.slot == kAnySlot) {
            // The first free run of `count` slots; slot 0 is the host's.
            for (uint32_t start = 1; start + count <= Capacity() && first == kNoFrame; ++start) {
                bool free = true;
                for (uint32_t slot = start; slot < start + count; ++slot) free = free && owner_[slot] < 0;
                if (free) first = start;
            }
        } else if (header.slot + count <= Capacity()) {
            bool free = true;
            for (uint32_t slot = header.slot; slot < header.slot + count; ++slot) free = free && owner_[slot] < 0;
            if (free) first = header.slot;
        }
        if (first == kNoFrame) {
            Refuse(from, lagged, header.slot == kAnySlot ? "the room is full (" + std::to_string(Capacity()) + " humans)"
                                                         : "slot " + std::to_string(header.slot) + " is taken or past the room's " +
                                                               std::to_string(Capacity()) + " humans");
            return;
        }
        Client client;
        client.address = from;
        do client.token = uint32_t(tokens_()); while (client.token == 0 || FindToken(client.token));
        client.first = first;
        client.count = count;
        client.ackChanged = Clock::now();
        client.lastHeard = client.ackChanged;
        client.lagged = lagged;
        client.tool = body.build == 0;
        for (uint32_t slot = first; slot < first + count; ++slot) {
            owner_[slot] = int(clients_.size());
            Member& member = members_[slot];
            member = Member{};
            std::memcpy(member.name.data(), body.name, kNameBytes);
            member.character = count == 1 ? body.character : kNoChoice;
            member.vehicle = count == 1 ? body.vehicle : kNoChoice;
            member.vr = count == 1 ? body.vr : 0;
            member.tool = client.tool;
        }
        clients_.push_back(client);
        roomDirty_ = true;
        uint32_t joined = 0;
        for (uint32_t slot = 0; slot < kSlots; ++slot) joined += owner_[slot] >= 0;
        if (count == 1) {
            RT_LOGF("netplay-relay", "slot %u (%s) joined from %s: %u in the room\n", first, body.name, Describe(from).c_str(), joined);
        } else {
            RT_LOGF("netplay-relay", "slots %u-%u joined from %s (%s): %u in the room\n", first, first + count - 1,
                    Describe(from).c_str(), body.build == 0 ? "a test tool" : "a game", joined);
        }
        SendWelcome(clients_.back());
    }

    // A game that comes while the race runs watches it (see "Watchers" above).
    void HandleWatch(const Header& header, const uint8_t* data, size_t size, const sockaddr_in& from) {
        const bool lagged = lagMs_ || lossPercent_;
        JoinBody body{};
        std::memcpy(&body, data + sizeof(Header), std::min(size - sizeof(Header), sizeof(body)));
        body.name[kNameBytes - 1] = 0;
        for (Client& client : clients_) {
            if (client.watcher && !client.left && (SameAddress(client.address, from) || (header.token && client.token == header.token))) {
                client.lastHeard = Clock::now();
                SendWelcome(client);  // a repeated Watch: the Welcome was lost
                return;
            }
        }
        if (body.build != 0 && (body.build != options_.build || body.pack != options_.pack)) {
            Refuse(from, lagged, "this game's MKW100 build or pack differs from the host's");
            return;
        }
        if (!watching_) {
            Refuse(from, lagged, "this room does not show its races to newcomers; wait for the next one");
            return;
        }
        if (!started_ || reopenAsked_ != Clock::time_point{}) {
            Refuse(from, lagged, "no race to watch");
            return;
        }
        static const uint32_t latest = [] {
            const char* value = std::getenv("MKW100_NETPLAY_WATCH_LATEST");
            return value ? uint32_t(std::strtoul(value, nullptr, 0)) : kWatchLatestFrames;
        }();
        if (Reach(0) != kNoFrame && Reach(0) > latest) {
            Refuse(from, lagged, "the race is too far along to watch; wait for the next one");
            return;
        }
        Client client;
        client.address = from;
        do client.token = uint32_t(tokens_()); while (client.token == 0 || FindToken(client.token));
        client.first = 0;  // the human it watches: the host's (racer 0, the real local racer everywhere)
        client.count = 0;
        client.watcher = true;
        client.where = Where::Racing;
        client.ackChanged = client.lastHeard = Clock::now();
        client.lagged = lagged;
        std::memcpy(client.name.data(), body.name, kNameBytes);
        clients_.push_back(client);
        RT_LOGF("netplay-relay", "watcher %s came from %s at race frame %u (%u humans); it watches slot 0\n", body.name,
                Describe(from).c_str(), Reach(0), humans_);
        SendWelcome(clients_.back());
    }

    // A watcher's race against the racers' (every race's first hash at each check frame is kept).
    void HandleWatcherCheck(Client& client, uint32_t frame, uint64_t hash) {
        const auto it = watcherHashes_.find(frame);
        if (it == watcherHashes_.end()) return;
        if (it->second != hash) {
            if (!client.watchDiffers) {
                client.watchDiffers = true;
                RT_LOGF("netplay-relay", "watcher %s: DESYNC at race frame %u (%016llx, the racers' %016llx)\n", client.name.data(), frame,
                        (unsigned long long)hash, (unsigned long long)it->second);
            }
        } else if (frame % kCheckLogEvery == 0) {
            RT_LOGF("netplay-relay", "watcher %s: race frame %u agrees with the racers'\n", client.name.data(), frame);
        }
    }

    bool Has(uint32_t slot, uint32_t frame) const {
        const uint32_t at = frame % kRing;
        return at < ring_[slot].size() && ring_[slot][at].frame == frame;
    }

    void HandleInput(Client& client, const Header& header, const uint8_t* data, size_t size) {
        if (!Owns(client, header.slot) || header.count == 0 || header.count > kSendWindow ||
            size != sizeof(Header) + header.count * kStateBytes || header.newest + 1 < header.count) {
            return;
        }
        if (!raceStarted_) {
            // Every human's stall clock starts with the race's first input.
            std::fill(advanced_.begin(), advanced_.end(), Clock::now());
            raceStarted_ = true;
        }
        ready_[header.slot] = true;
        if (header.ack != kNoFrame && (client.ack == kNoFrame || header.ack > client.ack)) {
            client.ack = header.ack;
            client.ackChanged = Clock::now();
        }
        const uint32_t first = header.newest + 1 - header.count;
        std::vector<Entry>& kept = ring_[header.slot];
        if (header.newest % kRing >= kept.size()) kept.resize(std::min<size_t>(kRing, (header.newest % kRing / kRingGrow + 1) * kRingGrow));
        for (uint32_t i = 0; i < header.count; ++i) {
            const uint32_t frame = first + i;
            if (frame >= dropFrom_[header.slot]) break;  // dropped: every game drives its racer with no input
            if (frame % kRing >= kept.size()) continue;  // (wrapped past the race's first 18 min)
            Entry& entry = kept[frame % kRing];
            if (entry.frame == frame) continue;
            entry.frame = frame;
            std::memcpy(entry.state.data(), data + sizeof(Header) + i * kStateBytes, kStateBytes);
            fresh_.emplace_back(header.slot, frame);
            if (lowest_[header.slot] == kNoFrame || frame < lowest_[header.slot]) lowest_[header.slot] = frame;
            if (newest_[header.slot] == kNoFrame || frame > newest_[header.slot]) {
                newest_[header.slot] = frame;
                advanced_[header.slot] = Clock::now();
            }
        }
    }

    // Race frames below this are known for `slot` (0: none yet).
    uint32_t Reach(uint32_t slot) const { return newest_[slot] == kNoFrame ? 0 : newest_[slot] + 1; }

    // During a race: a human whose input has not moved on for kDropStall while a game is further on
    // (waiting on it) is dropped from the first race frame the relay lacks, and every client hears so
    // (again every kDropRepeat, for a lost datagram; a game that comes back hears it too and drives its
    // own racer with no input from then on, so it stays in step). The host's own game runs this relay
    // unless it is a lobby room, so its slot 0 is only dropped there.
    void DropStalled(Clock::time_point now) {
        if (!started_) return;
        if (!raceStarted_) {
            DropLoading(now);
            SendDrops(now);
            return;
        }
        uint32_t ahead = 0;  // the furthest a game (not a test tool) has come
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (owner_[slot] >= 0 && !clients_[size_t(owner_[slot])].tool && dropFrom_[slot] == kNoFrame) {
                ahead = std::max(ahead, Reach(slot));
            }
        }
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (dropFrom_[slot] != kNoFrame || owner_[slot] < 0 || (slot == 0 && !options_.lobbyRoom)) continue;
            const uint32_t reach = Reach(slot);
            if (reach >= ahead || now - advanced_[slot] < dropStall_) continue;
            // The first frame missing from the ring (a run lost before the game went quiet), or the next one.
            uint32_t from = reach;
            const uint32_t low = lowest_[slot] == kNoFrame ? reach : std::max(lowest_[slot], reach > kRing ? reach - kRing : 0u);
            for (uint32_t frame = reach; frame-- > low;) {
                if (!Has(slot, frame)) from = frame;
            }
            dropFrom_[slot] = from;
            const Client& client = clients_[size_t(owner_[slot])];
            RT_LOGF("netplay-relay",
                    "slot %u (%s): no new input for %lld s while a game is at race frame %u; dropped from race frame %u "
                    "(every game drives its racer with no input from there)%s\n",
                    slot, members_[slot].name.data(),
                    (long long)std::chrono::duration_cast<std::chrono::seconds>(now - advanced_[slot]).count(), ahead, from,
                    client.left ? ", it had left" : "");
            lastDrop_ = {};
        }
        SendDrops(now);
    }

    // Slow players (NetplayRelay::SetSlowKick). Lockstep runs every game at the slowest one's speed:
    // the others' input runs ahead of it while they wait. Every kSlowSample the relay notes the lowest
    // race frame the racing humans reached and the one human alone at it (none when several share it).
    // A human alone at the bottom in 70% of the last kSlowWindow's samples while the race ran under the
    // host's percent of 60 frames/s, for the host's seconds, is dropped as a stalled one is (every game
    // drives its racer with no input from there), told why (Refuse: its room ends after this race) and
    // leaves the room when it reopens. Games equally slow (several on one PC) take turns at the bottom,
    // so none is singled out; a far-away player whose input arrives late holds the race the same way.
    // The host's own game (slot 0 outside a lobby room) is never dropped.
    void SlowKick(Clock::time_point now) {
        if (slowPercent_ == 0 || !raceStarted_ || now - lastSlowSample_ < kSlowSample) return;
        lastSlowSample_ = now;
        uint32_t low = kNoFrame, lowSlot = kNoFrame, lows = 0, high = 0;
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (owner_[slot] < 0 || dropFrom_[slot] != kNoFrame) continue;
            const Client& client = clients_[size_t(owner_[slot])];
            if (client.tool || client.left) continue;
            const uint32_t reach = Reach(slot);
            high = std::max(high, reach);
            if (low == kNoFrame || reach < low) {
                low = reach;
                lowSlot = slot;
                lows = 1;
            } else if (reach == low) {
                ++lows;
            }
        }
        if (low == kNoFrame) return;
        slowSamples_.push_back({now, low, lows == 1 && high > low ? lowSlot : kNoFrame});
        while (now - slowSamples_.front().at > kSlowWindow) slowSamples_.pop_front();
        const SlowSample& first = slowSamples_.front();
        const double seconds = std::chrono::duration<double>(now - first.at).count();
        if (seconds < 3.0) return;
        const double speed = low > first.reach ? double(low - first.reach) / seconds : 0.0;  // race frames/s
        const bool slow = speed < 0.6 * double(slowPercent_);
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            size_t held = 0;
            for (const SlowSample& sample : slowSamples_) held += sample.slot == slot;
            const bool holds = slow && held * 10 >= slowSamples_.size() * 7 && owner_[slot] >= 0 &&
                               dropFrom_[slot] == kNoFrame && !(slot == 0 && !options_.lobbyRoom);
            if (!holds) {
                slowSince_[slot] = {};
                continue;
            }
            Client& client = clients_[size_t(owner_[slot])];
            if (slowSince_[slot] == Clock::time_point{}) {
                slowSince_[slot] = now;
                RT_LOGF("netplay-relay", "slot %u (%s) holds the race back: %.0f race frames/s (%.0f%%, under %u%%); dropped after %u s of this\n",
                        slot, members_[slot].name.data(), speed, speed / 0.6, slowPercent_, slowSeconds_);
                continue;
            }
            if (now - slowSince_[slot] < std::chrono::seconds(slowSeconds_)) continue;
            for (uint32_t own = client.first; own < client.first + client.count && own < humans_; ++own) {
                if (dropFrom_[own] == kNoFrame) dropFrom_[own] = Reach(own);
                slowSince_[own] = {};
            }
            client.left = true;  // out of the room when it reopens
            char reason[256];
            std::snprintf(reason, sizeof reason,
                          "your game ran the race at %.0f%% speed for %u s, which held every racer back (this room drops "
                          "players under %u%%); your racer stops here and you leave the room after this race",
                          speed / 0.6, slowSeconds_, slowPercent_);
            Refuse(client.address, client.lagged, reason);
            RT_LOGF("netplay-relay", "slot %u (%s): held the race under %u%% for %u s (%.0f%% now); dropped from race frame %u "
                    "(every game drives its racer with no input from there), out of the room after the race\n",
                    slot, members_[slot].name.data(), slowPercent_, slowSeconds_, speed / 0.6, Reach(slot));
            lastDrop_ = {};
            slowSamples_.clear();
            break;
        }
    }

    // At the start barrier: a game not ready and heard from no more for kDropLoading while another is
    // ready. It counts as ready from then on (ReadySet), so the waiting games start the countdown.
    void DropLoading(Clock::time_point now) {
        bool someReady = false;
        for (uint32_t slot = 0; slot < humans_; ++slot) someReady = someReady || ready_[slot];
        if (!someReady) return;
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (ready_[slot] || dropFrom_[slot] != kNoFrame || owner_[slot] < 0 || (slot == 0 && !options_.lobbyRoom)) continue;
            const Client& client = clients_[size_t(owner_[slot])];
            if (now - client.lastHeard < kDropLoading) continue;
            dropFrom_[slot] = 0;
            ready_[slot] = true;
            RT_LOGF("netplay-relay", "slot %u (%s): nothing heard for %lld s while loading; dropped from the start (its racer gets no input)\n",
                    slot, members_[slot].name.data(),
                    (long long)std::chrono::duration_cast<std::chrono::seconds>(now - client.lastHeard).count());
            lastDrop_ = {};
        }
    }

    void SendDrops(Clock::time_point now) {
        if (now - lastDrop_ < kDropRepeat) return;
        bool any = false;
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (dropFrom_[slot] == kNoFrame) continue;
            any = true;
            for (Client& client : clients_) {
                const Header header = MakeHeader(Kind::Drop, slot, 0, dropFrom_[slot], kNoFrame, client.token, race_);
                Send(client, &header, sizeof(header));
            }
        }
        if (any) lastDrop_ = now;
    }

    // Packs records into Bundle datagrams for one client.
    class Packer {
    public:
        Packer(Relay& relay, Client& client) : relay_(relay), client_(client) { buffer_.resize(sizeof(Header)); }
        void Add(uint32_t slot, uint32_t from, uint32_t to) {
            while (from <= to) {
                const uint32_t last = std::min(to, from + kRecordMax - 1);
                const size_t bytes = sizeof(Record) + (last - from + 1) * kStateBytes;
                if (buffer_.size() + bytes > kMaxDatagram || records_ == 255) Finish();
                const Record record{uint8_t(slot), uint8_t(last - from + 1), 0, last};
                const auto* raw = reinterpret_cast<const uint8_t*>(&record);
                buffer_.insert(buffer_.end(), raw, raw + sizeof(record));
                for (uint32_t frame = from; frame <= last; ++frame) {
                    const auto& state = relay_.ring_[slot][frame % kRing].state;
                    buffer_.insert(buffer_.end(), state.begin(), state.end());
                }
                ++records_;
                from = last + 1;
            }
        }
        // Sends what is packed; true when anything was sent since the Packer was made.
        bool Finish() {
            if (records_ != 0) {
                const Header header = MakeHeader(Kind::Bundle, kAnySlot, records_, 0, kNoFrame, client_.token, relay_.race_);
                std::memcpy(buffer_.data(), &header, sizeof(header));
                relay_.Send(client_, buffer_.data(), buffer_.size());
                buffer_.resize(sizeof(Header));
                records_ = 0;
                sent_ = true;
            }
            return sent_;
        }

    private:
        Relay& relay_;
        Client& client_;
        std::vector<uint8_t> buffer_;
        uint32_t records_ = 0;
        bool sent_ = false;
    };

    // Every client gets the other humans' new frames.
    void Flush() {
        if (fresh_.empty()) return;
        std::sort(fresh_.begin(), fresh_.end());
        fresh_.erase(std::unique(fresh_.begin(), fresh_.end()), fresh_.end());
        for (Client& client : clients_) {
            if (client.watcher && (client.left || !client.startAcked)) continue;
            Packer packer(*this, client);
            for (size_t i = 0; i < fresh_.size();) {
                const uint32_t slot = fresh_[i].first;
                size_t j = i;
                while (j + 1 < fresh_.size() && fresh_[j + 1].first == slot && fresh_[j + 1].second == fresh_[j].second + 1) ++j;
                if (!Owns(client, slot)) packer.Add(slot, fresh_[i].second, fresh_[j].second);
                i = j + 1;
            }
            packer.Finish();
        }
        fresh_.clear();
    }

    // A client that has not moved on for kStall gets the frames after its ack again.
    void Resend(Client& client, Clock::time_point now) {
        if (!raceStarted_ || now - client.ackChanged < kStall || now - client.lastResend < kStall) return;
        if (client.watcher && !client.startAcked) return;
        // A watcher whose race has not started yet knows nothing yet (ack none): its first frames
        // once a second, not each kStall (a play-test watcher held in its race's start got the same
        // 128 frames 25 times a second, ~130 KB/s, while the PC was struggling).
        if (client.watcher && client.ack == kNoFrame && now - client.lastResend < std::chrono::seconds(1)) return;
        Packer packer(*this, client);
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (Owns(client, slot) || lowest_[slot] == kNoFrame) continue;
            const uint32_t from = client.ack == kNoFrame ? lowest_[slot] : std::max(client.ack + 1, lowest_[slot]);
            const bool behind = (client.ack != kNoFrame || client.watcher) && newest_[slot] != kNoFrame &&
                                (client.ack == kNoFrame || newest_[slot] > client.ack + 2 * kResendFrames);
            const uint32_t chunk = !behind ? kResendFrames : client.watcher ? kWatchFrames : kCatchUpFrames;
            uint32_t to = std::min(newest_[slot], from + chunk - 1);
            if (dropFrom_[slot] != kNoFrame && to != kNoFrame && to >= dropFrom_[slot]) {
                if (dropFrom_[slot] == 0) continue;
                to = dropFrom_[slot] - 1;
            }
            for (uint32_t frame = from; frame <= to && to != kNoFrame;) {
                if (!Has(slot, frame)) {
                    ++frame;
                    continue;
                }
                uint32_t last = frame;
                while (last + 1 <= to && Has(slot, last + 1)) ++last;
                packer.Add(slot, frame, last);
                frame = last + 1;
            }
        }
        client.lastResend = now;
        if (packer.Finish()) ++resends_;
    }

    void SendReadySet(Client& client) {
        std::array<uint8_t, sizeof(Header) + 32> datagram{};
        const Header header = MakeHeader(Kind::ReadySet, kAnySlot, 0, 0, kNoFrame, client.token, race_);
        std::memcpy(datagram.data(), &header, sizeof(header));
        for (uint32_t slot = 0; slot < humans_; ++slot) {
            if (ready_[slot]) datagram[sizeof(Header) + slot / 8] |= uint8_t(1u << (slot % 8));
        }
        Send(client, datagram.data(), datagram.size());
    }

    void HandleCheck(const Client& client, uint32_t frame, uint64_t hash) {
        CheckEntry& entry = checks_[frame];
        if (entry.reports++ == 0) {
            entry.slot = uint8_t(client.first);
            entry.hash = hash;
            watcherHashes_.emplace(frame, hash);  // the whole race's, for watchers far behind
        } else if (hash != entry.hash) {
            entry.differs = true;
            if (!desynced_[client.first]) {
                desynced_[client.first] = true;
                RT_LOGF("netplay-relay", "DESYNC at race frame %u: slot %u's race (%016llx) differs from slot %u's (%016llx)\n", frame,
                        client.first, (unsigned long long)hash, entry.slot, (unsigned long long)entry.hash);
                std::array<uint8_t, sizeof(Header) + sizeof(DesyncBody)> datagram{};
                DesyncBody body{frame, uint8_t(client.first), entry.slot, 0, hash, entry.hash};
                std::memcpy(datagram.data() + sizeof(Header), &body, sizeof(body));
                for (Client& other : clients_) {
                    const Header header = MakeHeader(Kind::Desync, kAnySlot, 0, frame, kNoFrame, other.token, race_);
                    std::memcpy(datagram.data(), &header, sizeof(header));
                    Send(other, datagram.data(), datagram.size());
                }
            }
        }
        // Frames everyone has reported long ago: a line now and then that the races agree.
        while (!checks_.empty() && checks_.begin()->first + 600 < frame) {
            const auto& [old, result] = *checks_.begin();
            if (old % kCheckLogEvery == 0) {
                RT_LOGF("netplay-relay", "race frame %u: %u races %s\n", old, result.reports, result.differs ? "differ" : "agree");
            }
            checks_.erase(checks_.begin());
        }
    }

    NetplayRelay::Options options_;
    Socket socket_;
    std::vector<Client> clients_;
    std::vector<std::vector<Entry>> ring_;
    std::vector<int> owner_;
    std::vector<uint32_t> lowest_, newest_;
    std::vector<uint32_t> dropFrom_;            // a dropped human's first race frame with no input (kNoFrame: racing)
    std::vector<Clock::time_point> advanced_;   // when each human's newest race frame last moved on
    Clock::time_point lastDrop_{};              // the last Drop round
    std::vector<bool> ready_, desynced_;
    std::vector<Member> members_;
    bool roomDirty_ = false, started_ = false;
    std::atomic<bool> stop_{false};
    std::atomic<bool> ended_{false};      // Run has returned
    std::atomic<uint32_t> known_{0};      // NetplayRelay::ClientsKnowUpTo, written by the relay thread
    uint8_t race_ = 1;                    // the race the room is in (or opens for next)
    Clock::time_point reopenAsked_{};     // the host's Reopen, waiting for racing games
    uint32_t humans_ = 0;  // set at the start
    uint32_t lastRaceHumans_ = 0;  // the last start's (the series' slots), kept when the room reopens
    std::vector<uint8_t> start_;  // the Start datagram everyone gets (its header filled per client)
    Clock::time_point lastRoom_{}, lastStart_{};
    std::vector<std::pair<uint32_t, uint32_t>> fresh_;  // (slot, race frame) received since the last flush
    std::map<uint32_t, CheckEntry> checks_;
    std::map<uint32_t, uint64_t> watcherHashes_;  // per check frame of this race, its first hash (for watchers)
    struct SlowSample {
        Clock::time_point at;
        uint32_t reach;  // the lowest race frame the racing humans reached
        uint32_t slot;   // the human alone at it (kNoFrame: none)
    };
    std::deque<SlowSample> slowSamples_;       // the last kSlowWindow's (SlowKick)
    std::vector<Clock::time_point> slowSince_;  // since when each human holds the race back ({}: not)
    Clock::time_point lastSlowSample_{};
    uint32_t slowPercent_ = 0, slowSeconds_ = 30;
    uint32_t maxDelay_ = kDefaultMaxDelay;
    bool watching_ = true;
    bool raceStarted_ = false;
    uint32_t lagMs_, lossPercent_;
    Clock::duration dropStall_;
    std::mt19937 loss_{12345};
    std::mt19937 tokens_;
    std::deque<Delayed> queue_;
    uint64_t bytesIn_ = 0, bytesOut_ = 0;
    uint32_t statsFrame_ = 0;
    uint32_t datagramsIn_ = 0, datagramsOut_ = 0, resends_ = 0;
};

// NetplayRelay::Start / Stop (the game thread). Plain pointers: a game that exits while hosting
// skips their destructors (a joinable std::thread's would end the process with an error).
Relay* g_relay = nullptr;
std::thread* g_thread = nullptr;
Socket g_socket = kNoSocket;

} // namespace NetplayRelayDetail

void NetplayRelay::Start(const Options& options) {
    using namespace NetplayRelayDetail;
    Stop();
    uint32_t address = INADDR_ANY;
    if (options.bindHost != "0.0.0.0") {
        sockaddr_in resolved{};
        if (!Resolve(options.bindHost, options.port, resolved)) {
            throw std::runtime_error("netplay host: cannot resolve " + options.bindHost);
        }
        address = ntohl(resolved.sin_addr.s_addr);
    }
    const Socket socket = OpenUdp(address, options.port);
    if (socket == kNoSocket) {
        throw std::runtime_error("netplay host: cannot use UDP port " + std::to_string(options.port) + " (in use?)");
    }
    RT_LOGF("netplay-relay", "hosting on %s:%u, room for %u humans, input delay %u\n", options.bindHost.c_str(), unsigned(options.port),
            options.humans ? options.humans : kSlots, options.delay);
    g_relay = new Relay(options, socket);
    g_thread = new std::thread([relay = g_relay] { relay->Run(); });
    g_socket = socket;
}

void NetplayRelay::Stop() {
    using namespace NetplayRelayDetail;
    if (!g_relay) return;
    g_relay->Stop();
    g_thread->join();
    delete g_thread;
    delete g_relay;
    g_thread = nullptr;
    g_relay = nullptr;
    Close(g_socket);
    g_socket = kNoSocket;
}

void NetplayRelay::SetWatching(bool on) {
    NetplayRelayDetail::g_roomWatching.store(on);
    NetplayRelayDetail::g_roomWatchingSet.store(true);
}

void NetplayRelay::SetMaxDelay(uint32_t frames) {
    NetplayRelayDetail::g_maxDelay.store(std::min(frames, 60u));
    NetplayRelayDetail::g_maxDelaySet.store(true);
}

void NetplayRelay::SetSlowKick(uint32_t percent, uint32_t seconds) {
    NetplayRelayDetail::g_slowPercent.store(std::min(percent, 100u));
    NetplayRelayDetail::g_slowSeconds.store(std::max(seconds, 5u));
    NetplayRelayDetail::g_slowSet.store(true);
}

uint32_t NetplayRelay::ClientsKnowUpTo() {
    return NetplayRelayDetail::g_relay ? NetplayRelayDetail::g_relay->Known() : 0;
}

// The lobby's rooms.
class NetplayRelay::Room {
public:
    NetplayRelayDetail::Relay* relay = nullptr;
    std::thread* thread = nullptr;
    NetplayWire::Socket socket = NetplayWire::kNoSocket;
};

NetplayRelay::Room* NetplayRelay::OpenRoom(const Options& options) {
    using namespace NetplayRelayDetail;
    const Socket socket = OpenUdp(INADDR_ANY, options.port);
    if (socket == kNoSocket) return nullptr;
    Room* room = new Room;
    room->socket = socket;
    room->relay = new Relay(options, socket);
    room->thread = new std::thread([relay = room->relay] { relay->Run(); });
    return room;
}

bool NetplayRelay::RoomClosed(const Room* room) {
    return room && room->relay->Ended();
}

void NetplayRelay::CloseRoom(Room* room) {
    using namespace NetplayRelayDetail;
    if (!room) return;
    room->relay->Stop();
    room->thread->join();
    delete room->thread;
    delete room->relay;
    Close(room->socket);
    delete room;
}
