// mkw100-server: MKW100's online lobby alone, on a PC or server every player's game can reach. It is
// the lobby the games run (runtime/src/hle/netplay_lobby.cpp) with every group's race room (a relay,
// netplay_relay.cpp, on a port of its own), so no player needs a reachable port of their own.
// docs/mkw100/netplay-server.md says how to build it and run it on a free cloud server.
//
//   mkw100-server [--port 7200] [--rooms 7110-7125] [--log FILE]
//
// On Windows, Host-OnlineServer.cmd builds and starts it (scripts/mkw100/host-online-server.ps1).
//
// Games find it at MKW100_NETPLAY_LOBBY=SERVER:PORT. The server's firewall lets in UDP on the lobby
// port and on every room port. MKW100_NETPLAY_LOBBY_VIEW, MKW100_NETPLAY_RELAY_LAG and
// MKW100_NETPLAY_RELAY_LOSS work as in a game that serves the lobby (test settings).

#include "netplay_lobby.h"
#include "netplay_relay.h"
#include "runtime_log.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

namespace {

void Usage(std::FILE* to) {
    std::fprintf(to,
                 "usage: mkw100-server [--port PORT] [--rooms FIRST-LAST] [--log FILE] [--friends FILE]\n"
                 "                     [--slow-kick PERCENT:SECONDS] [--max-delay FRAMES] [--no-watching]\n"
                 "  --port PORT         the lobby's UDP port (default %u)\n"
                 "  --rooms FIRST-LAST  the race rooms' UDP ports, one a group (default %u-%u)\n"
                 "  --log FILE          also append the log to FILE\n"
                 "  --friends FILE      keep which game owns each friend code in FILE (else until the\n"
                 "                      server stops)\n"
                 "  --slow-kick P:S     drop a player whose game alone holds a race under P%% of full\n"
                 "                      speed for S seconds (e.g. 50:30; default off)\n"
                 "  --max-delay FRAMES  raise a race's input delay for far-away players up to this many\n"
                 "                      race frames (default 12; 0: always the host's delay)\n"
                 "  --no-watching       newcomers wait for the next race instead of watching the one\n"
                 "                      that runs\n",
                 unsigned(NetplayLobby::kDefaultPort), unsigned(NetplayLobby::kDefaultRoomPort),
                 unsigned(NetplayLobby::kDefaultRoomPort + NetplayLobby::kDefaultRoomPorts - 1));
}

bool ParsePort(const std::string& text, uint16_t& port) {
    char* end = nullptr;
    const long value = std::strtol(text.c_str(), &end, 10);
    if (text.empty() || *end != '\0' || value < 1 || value > 65535) return false;
    port = uint16_t(value);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    uint16_t port = NetplayLobby::kDefaultPort;
    uint16_t firstRoom = NetplayLobby::kDefaultRoomPort;
    uint16_t lastRoom = uint16_t(NetplayLobby::kDefaultRoomPort + NetplayLobby::kDefaultRoomPorts - 1);
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--port" && hasValue) {
            if (!ParsePort(argv[++i], port)) {
                std::fprintf(stderr, "mkw100-server: --port takes a port from 1 to 65535\n");
                return 2;
            }
        } else if (arg == "--rooms" && hasValue) {
            const std::string range = argv[++i];
            const size_t dash = range.find('-');
            if (dash == std::string::npos || !ParsePort(range.substr(0, dash), firstRoom) ||
                !ParsePort(range.substr(dash + 1), lastRoom) || lastRoom < firstRoom) {
                std::fprintf(stderr, "mkw100-server: --rooms takes FIRST-LAST, e.g. 7110-7125\n");
                return 2;
            }
        } else if (arg == "--log" && hasValue) {
            const char* path = argv[++i];
            MkwServerLogFile() = std::fopen(path, "a");
            if (!MkwServerLogFile()) {
                std::fprintf(stderr, "mkw100-server: cannot write the log file %s\n", path);
                return 2;
            }
        } else if (arg == "--slow-kick" && hasValue) {
            const std::string value = argv[++i];
            char* end = nullptr;
            const unsigned long percent = std::strtoul(value.c_str(), &end, 10);
            const unsigned long seconds = end && *end == ':' ? std::strtoul(end + 1, nullptr, 10) : 30ul;
            if (value.empty() || percent > 100 || seconds < 5 || seconds > 600) {
                std::fprintf(stderr, "mkw100-server: --slow-kick takes PERCENT:SECONDS, e.g. 50:30 (0 is off, 5-600 s)\n");
                return 2;
            }
            NetplayRelay::SetSlowKick(uint32_t(percent), uint32_t(seconds));
        } else if (arg == "--max-delay" && hasValue) {
            const std::string value = argv[++i];
            char* end = nullptr;
            const unsigned long frames = std::strtoul(value.c_str(), &end, 10);
            if (value.empty() || *end != '\0' || frames > 60) {
                std::fprintf(stderr, "mkw100-server: --max-delay takes race frames from 0 (off) to 60, e.g. 12\n");
                return 2;
            }
            NetplayRelay::SetMaxDelay(uint32_t(frames));
        } else if (arg == "--no-watching") {
            NetplayRelay::SetWatching(false);
        } else if (arg == "--friends" && hasValue) {
            NetplayLobby::SetFriendKeysFile(argv[++i]);
        } else if (arg == "-h" || arg == "--help") {
            Usage(stdout);
            return 0;
        } else {
            Usage(stderr);
            return 2;
        }
    }
    if (port >= firstRoom && port <= lastRoom) {
        std::fprintf(stderr, "mkw100-server: the lobby port %u is in the room ports %u-%u\n", unsigned(port),
                     unsigned(firstRoom), unsigned(lastRoom));
        return 2;
    }
    if (!NetplayLobby::Serve(port, firstRoom, uint16_t(lastRoom - firstRoom + 1))) return 1;
    for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
}
