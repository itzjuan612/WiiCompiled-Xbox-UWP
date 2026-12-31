#pragma once

#include <cstdint>
#include <string>

// mkw100 netplay host relay (docs/mkw100/netplay.md, "Playing across PCs"): runs in the host's game
// on its own thread. Every client, the host's own game included, sends only to the relay, and the
// relay passes every human's input on to the others, so only the host needs a reachable UDP port.
// The online lobby runs the same relay for each of its rooms (OpenRoom), on the lobby's PC or
// server, so no player needs a reachable port.
namespace NetplayRelay {
struct Options {
    std::string bindHost;  // "0.0.0.0": every network; "127.0.0.1": this PC only
    uint16_t port = 0;
    uint32_t humans = 0;   // the room's capacity (0: up to 255 humans)
    uint32_t delay = 0;    // input delay handed to joiners that don't set their own
    uint64_t build = 0;    // the host's exe hash; joiners must match
    uint64_t pack = 0;     // hash of the host's pack name; joiners must match
    std::string packName;
    // A room the online lobby runs (netplay_lobby.cpp) instead of the host's game: the host's game
    // joins it for slot 0 like any client, and when the host leaves (Leave, or nothing heard for the
    // relay's kGone outside a race) the room closes for everyone.
    bool lobbyRoom = false;
};
// Binds the port and starts the relay thread (stopping a running one first). Throws when the port
// can't be bound.
void Start(const Options& options);
// The host leaves: every other game is told the room closed, and the thread and port are released.
void Stop();
// The race frame up to which every game client (not a test tool) knows every human's input; 0 while
// one has not said yet. The host's game waits for it before it exits, since the relay goes with it.
uint32_t ClientsKnowUpTo();

// Slow players, for every room opened from now on (the host's settings; the server's --slow-kick):
// a human that alone holds the race under `percent` of full speed (60 race frames/s) for `seconds`
// is dropped from the race (its racer gets no input from there) and told why; it leaves the room
// after the race. percent 0: off (the default; MKW100_NETPLAY_SLOW_KICK=PERCENT:SECONDS sets it too).
void SetSlowKick(uint32_t percent, uint32_t seconds);

// Input delay, for every room opened from now on (the server's --max-delay): at each start the room
// raises the host's input delay so that the slowest two players' input still comes in time (their
// round trips to the room, measured about once a second, the lowest of the last few), up to
// `frames` race frames. 0: the host's delay as it is. Default 12 (MKW100_NETPLAY_MAX_DELAY sets it
// too, until this is called).
void SetMaxDelay(uint32_t frames);

// Newcomers who come while a race runs watch it (Kind::Watch), for every room opened from now on
// (the server's --no-watching: not; they wait for the next race). On by default
// (MKW100_NETPLAY_ROOM_WATCH=0 turns it off too, until this is called).
void SetWatching(bool on);

// The online lobby's rooms: the same relay, each on its own port and thread, as many as it likes
// (Start/Stop above are the host's game's one room).
class Room;
// Binds options.port and starts the room's thread; nullptr when the port can't be bound.
Room* OpenRoom(const Options& options);
// True once the room closed itself (its host left); CloseRoom still has to free it.
bool RoomClosed(const Room* room);
// Ends the room (telling its games, unless it closed itself) and frees it. Not from its own thread.
void CloseRoom(Room* room);
} // namespace NetplayRelay
