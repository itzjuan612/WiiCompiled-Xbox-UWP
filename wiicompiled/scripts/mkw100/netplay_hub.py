"""Fake netplay humans for tests (runtime/src/hle/netplay.cpp, docs/mkw100/netplay.md).

Serves slots FIRST..LAST without running the game: answers the start barrier for every fake slot
and, whenever a real client has sent input up to race frame N, sends every fake slot's input up to N
too. A fake human holds accelerate and weaves gently; its input depends only on (slot, frame), so
every client gets the same.

Direct play (every real client lists the hub as a peer for the fake slots):
    python -I scripts/mkw100/netplay_hub.py --port 7300 --slots 2-99 --peer 127.0.0.1:7100 --peer 127.0.0.1:7101
Through a host (the hub joins the host's relay like a game, for all its slots at once):
    python -I scripts/mkw100/netplay_hub.py --join 127.0.0.1:7100 --slots 2-99
Through the online lobby (netplay_lobby.cpp): one fake lobby member with N players, in no game's
view; once the lobby's room closes it joins the host's race room (address from the lobby) for N
slots, and races every race of the room (each Start gives its slots and race number):
    python -I scripts/mkw100/netplay_hub.py --lobby 127.0.0.1:7200 --players 11
"""
from __future__ import annotations

import argparse
import math
import select
import socket
import struct
import time

MAGIC = 0x504E4B4D
VERSION = 6
# magic, version, kind, slot, count, newest race frame, ack, token, race number (netplay_protocol.h Header)
HEADER = struct.Struct("<IBBBBIIIB3x")
RECORD = struct.Struct("<BBHI")  # slot, count, reserved, newest
WINDOW = 16
NO_FRAME = 0xFFFFFFFF
INPUT, READY, JOIN, WELCOME, REFUSE, BUNDLE = 1, 2, 3, 4, 5, 6
PING, START, START_ACK = 10, 12, 13
WHERE_ROOM = 2
ANY_SLOT = 0xFF
# The online lobby (netplay_lobby.cpp): LobbyHeader, SearchBody, GroupBody.
LOBBY_MAGIC, LOBBY_VERSION = 0x4C574B4D, 5
LOBBY_HEADER = struct.Struct("<IBBBB")            # magic, version, kind, aid, flags
LOBBY_SEARCH = struct.Struct("<QBBHB3x16sQII")    # build, mode, players, reserved, flags, name, pack, friend room, VR
LOBBY_GROUP = struct.Struct("<IBBH12sIHBB")       # id, my aid, host aid, aids, players, room address (0: the lobby's), room port, totals
L_SEARCH, L_GROUP, L_PING, L_REFUSE = 1, 2, 6, 7
SEARCH_TOOL = 1
SEARCH_SHOW_FAKES = 2  # with SEARCH_TOOL: the lobby shows the fake players in the menus (puppets)
NO_CHOICE = 0xFF  # the fakes race the host's roster


PRESS_ITEM = False  # --press-item: also tap the item button (0x0004) at race frames 150-151 of every 300
MIRRORED: dict[int, bytes] = {}  # --mirror SLOT: that real client's Input::State per race frame
STATE_BYTES = 20


def state(slot: int, frame: int, mirror: bool) -> bytes:
    """Input::State without its vtable, guest (big-endian) byte order: buttonActions, buttonRaw,
    stick x/y floats, quantised stick x/y (0-14, 7 centre), motion flicks, 4 unknown bytes."""
    if mirror:
        # The mirrored client's own input for this frame (neutral before it has any): the fake drives
        # like that client's driver, from its own grid spot.
        raw = bytearray(MIRRORED.get(frame, bytes(STATE_BYTES)))
        if PRESS_ITEM and frame % 300 in (150, 151):
            raw[1] |= 0x04
        return bytes(raw)
    stick_x = 0.35 * math.sin(frame / 90.0 + slot)
    quantised = max(0, min(14, round((stick_x + 1.0) * 7.0)))
    buttons = 0x0001 | (0x0004 if PRESS_ITEM and frame % 300 in (150, 151) else 0)
    return struct.pack(">HHffBBBB4x", buttons, 0, stick_x, 0.0, quantised, 7, 0, 0)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--slots", help="FIRST-LAST")
    parser.add_argument("--lobby", help="through the online lobby: HOST:PORT of the lobby")
    parser.add_argument("--players", type=int, default=1, help="--lobby: the fake member's players")
    parser.add_argument("--friend-room", type=int, default=0,
                        help="--lobby: join this friend room (its group id) instead of Worldwide")
    parser.add_argument("--show", action="store_true",
                        help="--lobby: the fake players show in the menus (copies of the first non-host game's room packets)")
    parser.add_argument("--port", type=int, help="direct play: this hub's UDP port")
    parser.add_argument("--peer", action="append", default=[], help="direct play: HOST:PORT of a real client")
    parser.add_argument("--join", help="through a host: HOST:PORT of the host's relay")
    parser.add_argument("--idle-exit", type=float, default=90.0, help="exit after this many seconds without traffic")
    parser.add_argument("--press-item", action="store_true", help="tap the item button every 300 race frames")
    parser.add_argument("--mirror", type=int, default=-1,
                        help="slot of a real client whose input every fake copies (drives better than weaving)")
    args = parser.parse_args()
    if sum([bool(args.join), bool(args.port is not None and args.peer), bool(args.lobby)]) != 1:
        parser.error("give --join HOST:PORT, --lobby HOST:PORT, or --port with --peer")
    if not args.lobby and not args.slots:
        parser.error("--slots FIRST-LAST is needed without --lobby")
    global PRESS_ITEM
    PRESS_ITEM = args.press_item
    if args.lobby:
        first, last = ANY_SLOT, ANY_SLOT + args.players - 1  # the relay gives the slots
    else:
        first, last = (int(x) for x in args.slots.split("-"))
    slots = range(first, last + 1)

    lobby_sock = None
    lobby_addr = None
    lobby_last = 0.0
    lobby_group = None  # (suspended, host address, room port) once the lobby has put the fake in a group

    def lobby_tick() -> None:
        """Search until the lobby answers, then ping every second; take the group's host room."""
        nonlocal lobby_last, lobby_group
        if lobby_sock is None:
            return
        now = time.monotonic()
        if now - lobby_last >= (1.0 if lobby_group else 0.5):
            lobby_last = now
            if lobby_group:
                lobby_sock.sendto(LOBBY_HEADER.pack(LOBBY_MAGIC, LOBBY_VERSION, L_PING, 0xFF, 0), lobby_addr)
            else:
                mode = 6 if args.friend_room else 1  # FriendJoin / Worldwide
                search = LOBBY_SEARCH.pack(0, mode, args.players, 0, SEARCH_TOOL | (SEARCH_SHOW_FAKES if args.show else 0), b"fake players", 0, args.friend_room, 0)
                lobby_sock.sendto(LOBBY_HEADER.pack(LOBBY_MAGIC, LOBBY_VERSION, L_SEARCH, 0xFF, 0) + search, lobby_addr)
        while True:
            try:
                data, _ = lobby_sock.recvfrom(2048)
            except (BlockingIOError, ConnectionResetError):
                break
            if len(data) < LOBBY_HEADER.size:
                continue
            magic, version, kind, _, flags = LOBBY_HEADER.unpack_from(data)
            if magic == LOBBY_MAGIC and version == LOBBY_VERSION and kind == L_REFUSE and not lobby_group:
                print(f"netplay hub: the lobby refused friend room {args.friend_room} (gone, full or closed)", flush=True)
                raise SystemExit(3)
            if magic != LOBBY_MAGIC or version != LOBBY_VERSION or kind != L_GROUP:
                continue
            if len(data) < LOBBY_HEADER.size + LOBBY_GROUP.size:
                continue
            gid, _, _, _, _, address, room_port, total_players, total_members = LOBBY_GROUP.unpack_from(data, LOBBY_HEADER.size)
            # The race room: at the lobby's own address unless the group says otherwise.
            host = socket.inet_ntoa(struct.pack("<I", address)) if address else (lobby_addr[0] if room_port else "")
            group = (flags != 0, host, room_port)
            if group != lobby_group:
                print(f"netplay hub: lobby group {gid}, {total_players} players in {total_members} games, "
                      f"{'closed' if flags else 'open'}, host room {host}:{room_port}", flush=True)
            lobby_group = group

    if args.lobby:
        host, port = args.lobby.rsplit(":", 1)
        lobby_addr = (socket.gethostbyname(host), int(port))
        lobby_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        lobby_sock.bind(("127.0.0.1" if lobby_addr[0].startswith("127.") else "0.0.0.0", 0))
        lobby_sock.setblocking(False)
        # The lobby's room closes (the host's vote): its race room is open then.
        deadline = time.monotonic() + 600.0
        while not (lobby_group and lobby_group[0] and lobby_group[1] and lobby_group[2]):
            if time.monotonic() > deadline:
                print("netplay hub: the lobby's room never closed", flush=True)
                return 1
            lobby_tick()
            time.sleep(0.05)
        args.join = f"{lobby_group[1]}:{lobby_group[2]}"

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
    if args.join:
        host, port = args.join.rsplit(":", 1)
        relay = (socket.gethostbyname(host), int(port))
        peers = [relay]
        sock.bind(("127.0.0.1" if relay[0].startswith("127.") else "0.0.0.0", 0))
    else:
        peers = [(host, int(port)) for host, port in (p.rsplit(":", 1) for p in args.peer)]
        sock.bind(("127.0.0.1", args.port))
    sock.setblocking(False)

    token = 0
    race = 0  # through a host: the race number its Start gives
    if args.join:
        # Join for every fake slot at once; build 0 marks a test tool (no exe or pack check). JoinBody:
        # build, pack, name, character, vehicle, reserved, VR (0: none; the relay gives a several-slot
        # Join none anyway, so the fakes count as 5000).
        body = struct.pack("<QQ16sBBHI", 0, 0, b"fake human", NO_CHOICE, NO_CHOICE, 0, 0)
        join = HEADER.pack(MAGIC, VERSION, JOIN, ANY_SLOT if args.lobby else first, len(slots), 0, NO_FRAME, 0, 0) + body
        deadline = time.monotonic() + 120.0
        while not token:
            if time.monotonic() > deadline:
                print("netplay hub: no answer from the host", flush=True)
                return 1
            sock.sendto(join, relay)
            lobby_tick()
            readable, _, _ = select.select([sock], [], [], 0.25)
            while readable:
                try:
                    data, _ = sock.recvfrom(2048)
                except (BlockingIOError, ConnectionResetError):
                    break
                if len(data) < HEADER.size:
                    continue
                magic, version, kind, slot, count, _, _, given, _ = HEADER.unpack_from(data)
                if magic != MAGIC or version != VERSION:
                    continue
                if kind == REFUSE:
                    print("netplay hub: the host refused: " + data[HEADER.size:].decode(errors="replace"), flush=True)
                    return 1
                if kind == WELCOME and (slot == first or args.lobby) and count == len(slots):
                    token = given
                    first, last = slot, slot + count - 1
                    slots = range(first, last + 1)
                    break
        print(f"netplay hub: slots {first}-{last} joined the host at {args.join}", flush=True)
    else:
        print(f"netplay hub: slots {first}-{last} on 127.0.0.1:{args.port} for {len(peers)} client(s)", flush=True)

    newest = -1          # highest race frame a real client has sent input for (weaving fakes)
    sent = -1            # highest race frame the fakes have sent
    racing = False       # through a host: race data seen, so the start barrier is passed
    last_traffic = time.monotonic()
    last_resend = 0.0
    last_ready = 0.0
    last_ping = 0.0
    # --mirror: a fake frame is sent only once the mirrored client's input for it is known, so the
    # fakes' input never depends on timing or loss (a frame sent as neutral would stay neutral).
    mirror_lo = None     # lowest mirrored race frame seen
    frontier = -1        # every mirrored frame from mirror_lo up to here is known
    ready: list[int] = []
    sent_frames: set[int] = set()

    def send_run(first_frame: int, upto: int) -> None:
        count = upto + 1 - first_frame
        if count <= 0:
            return
        known = frontier if args.mirror >= 0 else newest
        ack = known if args.join and known >= 0 else NO_FRAME
        for slot in slots:
            payload = b"".join(state(slot, f, args.mirror >= 0) for f in range(first_frame, upto + 1))
            datagram = HEADER.pack(MAGIC, VERSION, INPUT, slot, count, upto, ack, token, race) + payload
            for peer in peers:
                sock.sendto(datagram, peer)

    def send_window(upto: int) -> None:
        if args.mirror >= 0:
            send_run(max(mirror_lo, upto + 1 - WINDOW), upto)
        else:
            send_run(upto + 1 - min(WINDOW, upto + 1), upto)

    def mirror_store(frame: int, data: bytes) -> None:
        nonlocal mirror_lo, frontier
        if frame in MIRRORED:
            return
        MIRRORED[frame] = data
        if mirror_lo is None or frame < mirror_lo:
            mirror_lo = frame  # an earlier start (a late resend): walk up from it again
            frontier = frame - 1
        while frontier + 1 in MIRRORED:
            frontier += 1
            if frontier not in sent_frames:
                ready.append(frontier)

    def send_ready() -> None:
        for slot in (slots if not args.join else [first]):  # through a host, one Ready covers all its slots
            datagram = HEADER.pack(MAGIC, VERSION, READY, slot, 0, 0, NO_FRAME, token, race)
            for peer in peers:
                sock.sendto(datagram, peer)

    def take(sender: int, count: int, frame: int, states: bytes) -> None:
        nonlocal newest
        if args.mirror >= 0:
            if sender == args.mirror and len(states) >= count * STATE_BYTES:
                for i in range(count):
                    mirror_store(frame - count + 1 + i, states[i * STATE_BYTES:(i + 1) * STATE_BYTES])
        else:
            # Weaving fakes go as far as the real clients' input reaches.
            newest = max(newest, frame)

    while True:
        readable, _, _ = select.select([sock], [], [], 0.002)
        if readable:
            while True:
                try:
                    data, _ = sock.recvfrom(4096)
                except (BlockingIOError, ConnectionResetError):
                    break
                if len(data) < HEADER.size:
                    continue
                magic, version, kind, sender, count, frame, _, _, number = HEADER.unpack_from(data)
                if magic != MAGIC or version != VERSION:
                    continue
                last_traffic = time.monotonic()
                if kind == READY and not args.join:
                    send_ready()
                elif kind == START and args.join:
                    # The host started the race: its race number goes on every race datagram from now,
                    # and the slots are this client's for the race (they close up at each start).
                    # Acknowledge, or the relay keeps sending it.
                    if number != race and race != 0:
                        # The room's next race: its frames start again from 0.
                        newest, sent, racing = -1, -1, False
                        MIRRORED.clear()
                        sent_frames.clear()
                        ready.clear()
                        mirror_lo, frontier = None, -1
                    if number != race:
                        first, last = sender, sender + len(slots) - 1
                        slots = range(first, last + 1)
                        print(f"netplay hub: race {number}, slots {first}-{last}", flush=True)
                    race = number
                    sock.sendto(HEADER.pack(MAGIC, VERSION, START_ACK, first, 0, 0, NO_FRAME, token, race), relay)
                elif kind == INPUT and count > 0:
                    take(sender, count, frame, data[HEADER.size:])
                elif kind == BUNDLE:
                    racing = True
                    at = HEADER.size
                    for _ in range(count):
                        if at + RECORD.size > len(data):
                            break
                        slot, n, _, last_frame = RECORD.unpack_from(data, at)
                        at += RECORD.size
                        take(slot, n, last_frame, data[at:at + n * STATE_BYTES])
                        at += n * STATE_BYTES
        now = time.monotonic()
        lobby_tick()
        if args.join and now - last_ping > 1.0:
            # In the room as far as the relay's start count goes (a test tool never blocks a reopen).
            sock.sendto(HEADER.pack(MAGIC, VERSION, PING, first, WHERE_ROOM, 0, NO_FRAME, token, race), relay)
            last_ping = now
        if args.join and race != 0 and not racing and now - last_ready > 0.1:
            send_ready()  # through a host: until the race runs (the relay counts these slots as ready)
            last_ready = now
        if ready:
            # Newly known mirrored frames, in runs of consecutive frames of at most WINDOW.
            frames = sorted(set(ready))
            ready.clear()
            start = 0
            for i in range(1, len(frames) + 1):
                if i == len(frames) or frames[i] != frames[i - 1] + 1 or i - start == WINDOW:
                    send_run(frames[start], frames[i - 1])
                    start = i
            sent_frames.update(frames)
            sent = frontier
            last_resend = now
        elif args.mirror < 0 and newest > sent:
            send_window(newest)
            sent = newest
            last_resend = now
        elif sent >= 0 and now - last_resend > (0.04 if args.join else 0.008):
            # Cover a lost datagram while the clients wait (through a host, only the hub's link to it).
            send_window(sent)
            last_resend = now
        if now - last_traffic > args.idle_exit:
            print(f"netplay hub: no traffic for {args.idle_exit:.0f} s, last frame {sent}; exiting", flush=True)
            return 0


if __name__ == "__main__":
    raise SystemExit(main())
