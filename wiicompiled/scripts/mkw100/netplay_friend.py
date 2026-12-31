#!/usr/bin/env python3
"""A fake online friend for tests and play-tests (docs/mkw100/netplay.md, step 5 Friends, F2).

It tells an MKW100 online lobby that profile --pid is online with --status, every 2 s, the way a game
logged in to the online menus does, and prints what the lobby answers about its --friend profile ids.
Register the fake's friend code in the game (MKW100_NETPLAY_WFC_TEST_FRIEND=<pid> in tests) and the
game's friend list shows it online.

  python scripts/mkw100/netplay_friend.py --lobby 127.0.0.1:7200 --pid 123456789 --friend <game's pid>
"""

import argparse
import hashlib
import socket
import struct
import sys
import time

LOBBY_MAGIC, LOBBY_VERSION = 0x4C574B4D, 5
LOBBY_HEADER = struct.Struct("<IBBBB")  # magic, version, kind, aid, flags
L_PRESENCE, L_FRIENDS, L_FRIEND_MII = 8, 9, 10
MII_BYTES = 0x4C
FRIENDS_TAKEN = 1
PRESENCE = struct.Struct("<IIQBBBB30IIB3x76s")  # pid, room, key, status, players, race, friend count, friends, need Mii, Mii valid, Mii (224 bytes)
FRIEND = struct.Struct("<IIBBBB")  # pid, room, online, status, players, race
MAX_FRIENDS = 30


def friend_code(pid: int) -> str:
    """DWC's friend code for a profile id (Mario Kart Wii: game id RMCJ in every region)."""
    digest = hashlib.md5(struct.pack("<I", pid) + b"JCMR").digest()
    text = "%012d" % (((digest[0] >> 1) << 32) | pid)
    return f"{text[0:4]}-{text[4:8]}-{text[8:12]}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--lobby", default="127.0.0.1:7200", help="HOST:PORT of the lobby")
    parser.add_argument("--pid", type=int, required=True, help="the fake's profile id")
    parser.add_argument("--key", type=lambda t: int(t, 0), default=None,
                        help="its key (default: from the profile id; another key tests a taken code)")
    parser.add_argument("--status", type=int, default=2,
                        help="RKNet::FriendStatus: 2 online, 3/4 friend room host/member, 5 worldwide")
    parser.add_argument("--players", type=int, default=0)
    parser.add_argument("--race", type=int, default=0)
    parser.add_argument("--room", type=int, default=0, help="its room's group id")
    parser.add_argument("--friend", type=int, action="append", default=[], help="a friend's profile id")
    parser.add_argument("--seconds", type=float, default=60.0, help="stop after this long (0: never)")
    parser.add_argument("--borrow-mii", type=int, default=0,
                        help="use this profile's Mii (asked from the lobby: a game must have sent it) as the fake's own")
    args = parser.parse_args()

    host, port = args.lobby.rsplit(":", 1)
    lobby = (socket.gethostbyname(host), int(port))
    key = args.key if args.key is not None else (0x46414B45 << 32) | args.pid  # "FAKE"
    friends = args.friend[:MAX_FRIENDS]
    if args.borrow_mii and args.borrow_mii not in friends:
        friends = (friends + [args.borrow_mii])[:MAX_FRIENDS]
    own_mii = None

    def presence() -> bytes:
        need = 0
        if args.borrow_mii and own_mii is None:
            need = 1 << friends.index(args.borrow_mii)
        body = PRESENCE.pack(args.pid, args.room, key, args.status, args.players, args.race, len(friends),
                             *(friends + [0] * (MAX_FRIENDS - len(friends))), need, 1 if own_mii else 0,
                             own_mii or bytes(MII_BYTES))
        return LOBBY_HEADER.pack(LOBBY_MAGIC, LOBBY_VERSION, L_PRESENCE, 0xFF, 0) + body

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(0.25)
    print(f"fake friend {args.pid} (friend code {friend_code(args.pid)}): status {args.status} at {lobby[0]}:{lobby[1]}",
          flush=True)
    start = time.monotonic()
    last_sent = 0.0
    last_text = None
    while args.seconds <= 0 or time.monotonic() - start < args.seconds:
        now = time.monotonic()
        if now - last_sent >= 2.0:
            last_sent = now
            sock.sendto(presence(), lobby)
        try:
            data, sender = sock.recvfrom(2048)
        except socket.timeout:
            continue
        except ConnectionResetError:  # Windows: the lobby's port is closed (not running yet)
            continue
        if sender != lobby or len(data) < LOBBY_HEADER.size:
            continue
        magic, version, kind, _, flags = LOBBY_HEADER.unpack_from(data)
        if magic != LOBBY_MAGIC or version != LOBBY_VERSION:
            continue
        if kind == L_FRIEND_MII and len(data) >= LOBBY_HEADER.size + 4 + MII_BYTES:
            (pid,) = struct.unpack_from("<I", data, LOBBY_HEADER.size)
            if pid == args.borrow_mii and own_mii is None:
                own_mii = bytes(data[LOBBY_HEADER.size + 4:LOBBY_HEADER.size + 4 + MII_BYTES])
                print(f"[{now - start:6.1f} s] borrowed profile {pid}'s Mii", flush=True)
                last_sent = 0.0  # send it at once
            continue
        if kind != L_FRIENDS:
            continue
        if flags & FRIENDS_TAKEN:
            text = "the lobby says this profile id is another game's (taken)"
        else:
            count = data[LOBBY_HEADER.size] if len(data) > LOBBY_HEADER.size else 0
            items = []
            for i in range(min(count, MAX_FRIENDS)):
                offset = LOBBY_HEADER.size + 4 + i * FRIEND.size
                if offset + FRIEND.size > len(data):
                    break
                pid, room, online, status, players, race = FRIEND.unpack_from(data, offset)
                items.append(f"{pid} " + (f"online status {status} players {players} room {room}" if online else "offline"))
            text = "friends: " + ("; ".join(items) if items else "none")
        if text != last_text:
            last_text = text
            print(f"[{now - start:6.1f} s] {text}", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
