#pragma once

// Wire format and socket helpers of mkw100 netplay: netplay.cpp (the game's client), netplay_relay.cpp
// (the host's relay) and scripts/mkw100/netplay_hub.py (fake humans for tests) speak it. Little-endian,
// as on every PC MKW100 runs on. docs/mkw100/netplay.md describes the exchange.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <charconv>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace NetplayWire {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kNoSocket = INVALID_SOCKET;
#else
using Socket = int;
constexpr Socket kNoSocket = -1;
#endif

constexpr uint32_t kMagic = 0x504E4B4Du;  // "MKNP"
constexpr uint8_t kVersion = 6;  // 6: VR as u32 (up to 1,000,000) in Join and Start
constexpr uint32_t kStateBytes = 0x14;    // Input::State without its vtable
constexpr uint32_t kSlots = 255;
constexpr uint32_t kNoFrame = UINT32_MAX;
constexpr uint32_t kSendWindow = 16;      // frames per Input datagram
constexpr size_t kMaxDatagram = 1200;     // below the MTU of every internet path
constexpr uint8_t kAnySlot = 0xFF;

enum class Kind : uint8_t {
    Input = 1,     // the sender's states for race frames newest-count+1..newest; ack (relay mode): the
                   // sender knows every human's state up to that race frame
    Ready = 2,     // the sender is at the start barrier
    Join = 3,      // client -> relay: slot = wanted first slot (kAnySlot: any), count = slots; JoinBody
    Welcome = 4,   // relay -> client: slot = first slot given, count = slots, token; WelcomeBody
    Refuse = 5,    // relay -> client: the reason, text
    Bundle = 6,    // relay -> client: count records, each a Record followed by its states
    Check = 7,     // client -> relay: newest = race frame; CheckBody
    Desync = 8,    // relay -> clients: DesyncBody
    ReadySet = 9,  // relay -> client: bitmap (32 bytes) of the humans at the start barrier
    Ping = 10,     // client -> relay outside the race: keeps the path (and a NAT mapping) open; count =
                   // where the client's game is (Where)
    Room = 11,     // relay -> clients, before the start: slot = capacity (0: open), newest = members,
                   // ack = index of the first entry, count entries of RoomEntry
    Start = 12,    // host's game -> relay -> clients: StartBody; the relay fills in every human's choice,
                   // and slot is the receiving client's (first) slot for this race
    StartAck = 13, // client -> relay: Start arrived
    Reopen = 14,   // host's game -> relay after its race: open the room for the next race once every
                   // game is out of the race
    Leave = 15,    // client -> relay: the player left the room
    Drop = 16,     // relay -> clients during a race: slot = a human whose input stopped while the others
                   // waited; newest = the first race frame every game drives its racer with no input
    Watch = 17,    // client -> relay during a race: watch it (JoinBody, as Join). Welcome (count 0: no slot
                   // of its own), then Start (slot: the human it watches) and every human's input from race
                   // frame 0; Refuse when no race runs. Its Pings carry its ack; it holds nobody up.
    Echo = 18,     // relay -> client, about once a second: newest = the relay's clock in ms; the client
                   // sends it straight back (its token), so the relay knows its round trip (auto delay)
};

// Ping.count: where the sending game is (the room shows it, and the relay reopens the room once no
// game is still racing).
enum class Where : uint8_t {
    Racing = 0,    // loading or racing (and command-line clients, which never come back)
    Finished = 1,  // its race is over (results pages)
    Room = 2,      // in the room (the menus)
};

struct Header {
    uint32_t magic;
    uint8_t version;
    Kind kind;
    uint8_t slot;
    uint8_t count;
    uint32_t newest;
    uint32_t ack;
    uint32_t token;  // relay mode: the token the relay gave this client (0 before it has one)
    uint8_t race;    // relay mode: the room's race number (Start gives it); race traffic of another
                     // race (a late datagram of the last one) is dropped. 0 in direct play.
    uint8_t reserved[3];
};
static_assert(sizeof(Header) == 24);

constexpr uint8_t kNoChoice = 0xFF;  // a racer choice left to the host's race (its roster)
constexpr size_t kNameBytes = 16;
struct JoinBody {
    uint64_t build;  // hash of the game's exe; 0: a test tool (netplay_hub.py), not checked
    uint64_t pack;   // hash of the pack's name (base game, Retro Rewind, ...)
    char name[kNameBytes];  // shown in the room, NUL-terminated
    uint8_t character;      // the player's racer (game ids), kNoChoice for the host's roster
    uint8_t vehicle;
    uint16_t reserved;
    uint32_t vr;  // the player's VR (1..1,000,000, netplay_vr.h), 0: none (5000 is used)
};
static_assert(sizeof(JoinBody) == 40);
struct WelcomeBody {
    uint16_t capacity;  // the most humans the host takes (0: up to 255)
    uint8_t delay;      // the host's input delay
    uint8_t reserved;
    uint32_t reserved2;
    uint64_t build;
};
constexpr uint8_t kRoomTool = 1;    // RoomEntry.flags: a test tool's fake human
constexpr uint8_t kRoomInRoom = 2;  // RoomEntry.flags: the player's game is in the room (not racing)
struct RoomEntry {
    uint8_t slot;
    uint8_t character;
    uint8_t vehicle;
    uint8_t flags;  // kRoomTool, kRoomInRoom
    char name[kNameBytes];
};
static_assert(sizeof(RoomEntry) == 20);
// Start: StartBody, then textLength bytes of text (the race: one boot-race argument per line, then
// "local_vs:KEY=VALUE" lines), then humans pairs of (character, vehicle), then humans VRs (u32, the
// Join's, little-endian; u16 up to protocol 5), then seriesLength bytes of the series so far (the
// host's game sends them after its text; the relay puts them last): per racer its points total (u16,
// little-endian) and its place in the last race (u8), so a newcomer between a GP's races has the same
// points and grid.
constexpr size_t kStartTextMax = 640;
struct StartBody {
    uint16_t humans;  // slots 0..humans-1
    uint8_t delay;
    uint8_t seriesRace;     // the online pages' room: 1 + the race's index in its series (0: not a series)
    uint16_t textLength;
    uint16_t seriesLength;  // the series so far (above), 0 for a series' first race
};
struct Record {
    uint8_t slot;
    uint8_t count;
    uint16_t reserved;
    uint32_t newest;  // race frame of the record's last state
};
static_assert(sizeof(Record) == 8);
struct CheckBody {
    uint64_t hash;  // the race oracle's trajectory hash at that race frame
};
struct DesyncBody {
    uint32_t frame;
    uint8_t slot;       // the human whose race differs
    uint8_t reference;  // the human whose hash came first
    uint16_t reserved;
    uint64_t hash;
    uint64_t referenceHash;
};

inline Header MakeHeader(Kind kind, uint32_t slot, uint32_t count = 0, uint32_t newest = 0, uint32_t ack = kNoFrame,
                         uint32_t token = 0, uint8_t race = 0) {
    return Header{kMagic, kVersion, kind, uint8_t(slot), uint8_t(count), newest, ack, token, race, {}};
}

inline uint64_t Fnv1a(const void* data, size_t size, uint64_t hash = 0xCBF29CE484222325ull) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 0x100000001B3ull;
    }
    return hash;
}

inline bool Startup() {
#ifdef _WIN32
    static const bool started = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return started;
#else
    return true;
#endif
}

inline void Close(Socket socket) {
    if (socket == kNoSocket) return;
#ifdef _WIN32
    closesocket(socket);
#else
    close(socket);
#endif
}

// A non-blocking UDP socket bound to address:port (host byte order; port 0: any free port).
inline Socket OpenUdp(uint32_t address, uint16_t port) {
    if (!Startup()) return kNoSocket;
    Socket socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket == kNoSocket) return kNoSocket;
#ifdef _WIN32
    // A datagram to an address that isn't listening (yet) makes Windows report WSAECONNRESET on the
    // next recvfrom; switch that off (SIO_UDP_CONNRESET).
    BOOL off = FALSE;
    DWORD returned = 0;
    WSAIoctl(socket, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &returned, nullptr, nullptr);
    u_long nonBlocking = 1;
    ioctlsocket(socket, FIONBIO, &nonBlocking);
#else
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL, 0) | O_NONBLOCK);
#endif
    // Many slots arrive in bursts.
    int bufferBytes = 4 << 20;
    setsockopt(socket, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufferBytes), sizeof(bufferBytes));
    setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufferBytes), sizeof(bufferBytes));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(address);
    local.sin_port = htons(port);
    if (bind(socket, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        Close(socket);
        return kNoSocket;
    }
    return socket;
}

inline bool Resolve(const std::string& host, uint16_t port, sockaddr_in& out) {
    if (!Startup()) return false;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || !result) return false;
    out = *reinterpret_cast<sockaddr_in*>(result->ai_addr);
    out.sin_port = htons(port);
    freeaddrinfo(result);
    return true;
}

// HOST:PORT, or PORT alone (host left as it was).
inline bool ParseHostPort(std::string_view text, std::string& host, uint16_t& port) {
    const size_t colon = text.rfind(':');
    const std::string_view number = colon == std::string_view::npos ? text : text.substr(colon + 1);
    uint32_t value = 0;
    const auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (number.empty() || ec != std::errc{} || end != number.data() + number.size() || value == 0 || value > 65535) {
        return false;
    }
    if (colon != std::string_view::npos) {
        if (colon == 0) return false;
        host = std::string(text.substr(0, colon));
    }
    port = uint16_t(value);
    return true;
}

inline bool IsLoopback(const sockaddr_in& address) {
    return (ntohl(address.sin_addr.s_addr) >> 24) == 127;
}

inline bool SameAddress(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

inline std::string Describe(const sockaddr_in& address) {
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &address.sin_addr, text, sizeof(text));
    return std::string(text) + ":" + std::to_string(ntohs(address.sin_port));
}

inline void SendTo(Socket socket, const void* data, size_t size, const sockaddr_in& to) {
    sendto(socket, reinterpret_cast<const char*>(data), int(size), 0, reinterpret_cast<const sockaddr*>(&to), sizeof(to));
}

// One datagram, or 0 when none is waiting.
inline int Receive(Socket socket, void* buffer, size_t size, sockaddr_in& from) {
#ifdef _WIN32
    int fromLength = sizeof(from);
#else
    socklen_t fromLength = sizeof(from);
#endif
    const int received = int(recvfrom(socket, reinterpret_cast<char*>(buffer), int(size), 0,
                                      reinterpret_cast<sockaddr*>(&from), &fromLength));
    return received > 0 ? received : 0;
}

inline void WaitReadable(Socket socket, int timeoutMs) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(socket, &readable);
    timeval timeout{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    select(int(socket + 1), &readable, nullptr, nullptr, &timeout);
}

inline bool ParseHeader(const uint8_t* data, size_t size, Header& header) {
    if (size < sizeof(Header)) return false;
    std::memcpy(&header, data, sizeof(header));
    return header.magic == kMagic && header.version == kVersion;
}

} // namespace NetplayWire
