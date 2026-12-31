# Netplay prototype: input lockstep

Step 1 of online play (see `online-research.md`). Branch `online-lockstep`.

## Why lockstep first

The research doc recommends a relay with state sync for large human counts. The smallest
thing that gives a real multiplayer race, though, is **input lockstep**, which is how Dolphin
netplay runs Mario Kart Wii:

- Every client runs the same race from the same fixed seeds and simulates every racer.
- A client sends only its own racer's GameCube pad state for each race frame.
- Every client applies all pads on the same race frame, so the race stays identical everywhere.

What it gives:
- **CPUs cost no network traffic.** They're deterministic, so filling the field with CPUs
  (3 humans + 97 CPUs) is free.
- **No RKNet, DWC, server, login or online menus.** The stock send loop is skipped entirely.
- **Desyncs are easy to check.** The race oracle's per-600-frame trajectory hashes and the result
  hash must match on every client.

The cost: each frame waits for the slowest client's input (input delay plus round-trip time), and
the slowest PC sets the pace. That is fine for a few humans on LAN or nearby, but not for 100
humans worldwide. That case is still the relay design in `online-research.md`, which can reuse
the transport, room setup and test harness built here.

## Protocol 2: any number of humans (since 30.11.2026)

- **Racers:** human h drives racer h. Racer 0 is the race's one real local racer on every client;
  every other human is a CPU-type racer. So every client has the same racer types, whatever its own
  slot, and the CPUs (rubber-banding against the human) behave the same everywhere. The screen
  (`hudPlayerIds[0]`) shows the client's own racer.
- **What travels:** a racer's `Input::State` (20 bytes: driving buttons, stick, quantised stick,
  motion flick), read from holder 0 right after `Input::Manager::Update` (0x805238F0) read this
  client's controller. Any controller type works the same.
- **Applying it:** after `Input::Manager::Update`, holder 0 gets slot 0's state, and every other
  human's holder (`RaceinfoPlayer + 0x48`) gets one frame of its owner's state (previous <- current,
  so new presses register). From the countdown on, `KartAIController::IsCPU` reports those racers as
  not CPU, so the AI leaves them alone, and `ControllerHolder::Update` (0x80521198) skips the AI's
  update of their holders.
- **Human treatment (01.12.2026):** a CPU-type racer also gets CPU paths outside the AI. Netplay
  gives remote humans the human ones (`boot_race.cpp`):
  - `DriverMgr::IsPlayerComputer` (0x807BD5BC, true for a human despite its name) reports them as
    human. `Item::Player::Init` stores it as the item player's human flag (+0x19), which picks the
    human item odds in `ItemSlotData::DecideItem`. Before, remote humans rolled CPU items.
  - Full kart and driver models (06.12.2026, `kart_lod.cpp`): past 12 racers CPU-type racers get the
    low-detail models, whose driver ("model_cpu") has no animations. Remote humans had them too, so a
    joiner saw no trick animation (nor leaning) on its own racer. Humans now keep the full models, and
    netplay ignores the PC's "Low-detail CPU racers" setting: the models change the race, so every
    client must pick the same racers. With Retro Rewind nobody gets them in netplay (22.12.2026): its
    skins, which decide who does, are dealt at random on each PC.
  - Blooper ink (06.12.2026, `netplay.cpp`): `Effects::Player`'s constructor makes the ink effects
    (+0x2A0..+0x2BC, 8 objects) by the raw racer type, so a CPU-type racer has only some of them.
    When a remote human was inked, `UpdateItemEffect` (0x80694D0C) and
    `UpdateGessoEffectsVisibility` (0x806B37CC) used the missing ones: a crash (the bot of play-test
    menu-1206-045858, racer 12 of 24, which froze the 13-human room). Netplay clears the ink flag
    (+0x69) of a racer without all 8 and skips the visibility update for it: no ink is drawn on that
    screen, and the race is the same (effects only).
  - `Kart::Link::IsCPU` reports them as not CPU for its Kart callers only (return address
    0x80570000-0x805A0000: Kart::Move 0x8057A8B4, where a CPU's boost speed factor jumps to its
    target and a human's ramps up; 0x8057B9BC, 0x80587D68, Kart::Status 0x805959D4, 0x80597A88).
    Effects and the AI keep the CPU answer: `Effects::Player::__ct` allocates by the raw racer type,
    and not CPU there crashed `UpdateNonItemEffects`.
  - Not needed: the Very Hard / Impossible speed bonus (`ai_impossible.cpp`) only raises the AI's
    speed limit, and the AI does not drive remote humans. Measured on Very Hard: CPUs' limit 120,
    the local and the remote humans' 84. The AI does not use a remote human's items either.
  - `MKW100_NETPLAY_CPU_PATHS=1` turns this off, for before/after tests.
- **Slots and addresses:** up to 255 slots; `--netplay-peer=A-B@HOST:PORT` serves a range of slots
  from one address (`scripts/mkw100/netplay_hub.py`'s fake humans). Through a host (below), the
  host's relay serves every other slot.
- **Race end (01.12.2026), as online:** the race ends for everyone at the same race frame, when
  every human has finished, every racer but one has finished (the last place is decided; since
  02.12.2026), 30 s after the leader finished, or 5:00 after the start, whichever comes first. The rest finish in their current places (`LocalVs::PollFinishNow`). The game's own
  `GMDataVS::CanRaceEnd` (0x80536054) asks whether this client's local racers are done, which
  differs per client: in mirror-a client 1 left at its own racer's finish while client 0 raced on
  and waited for it. That function is only reached through the game mode's vtable, so netplay points
  its vtable slot at a native function at 0x819FF200 (`Netplay_CanRaceEnd`: every human finished).
- **Controller:** a missing controller reads as connected and idle in netplay, so the race does not
  stop on "connect a controller" (the playable test after the CPU fixes hung there).
- **Waiting keeps the window alive:** while netplay waits on peers (start barrier, a late input)
  it lets the window take its messages every 50 ms (`SDL_PumpEvents`, events handled at the next
  frame), so Windows does not mark it "Not responding". A wait never desyncs: lockstep holds every
  client until the slow one catches up. Through a host a human whose input stops for 5 s is dropped
  (stall recovery, below); in direct play only 60 s of silence drops a peer.
- **Open:** Wii Remote input is untested. Other CPU checks read the racer type inline (about 50
  sites, mostly results, HUD and online game modes); none found so far changes the driving.

## Playing across PCs: through a host (since 01.12.2026)

One player hosts, the others join the host by address. Every client sends only to the host, so
only the host needs a UDP port the others can reach. Tested on one PC only so far (several
processes, with a simulated internet link); nobody has joined from another PC yet.

**Host** (its own game is slot 0; it starts the race once `--netplay-humans` are in the room, the
host included):

    WiiCompiled.exe --race=0x08 --race-players=24 --netplay-racer=0x16:0x17 --netplay-host=7100 --netplay-humans=2 --netplay-delay=4

**Join** (no race options: the host sends its race; it gets the first free slot and the host's input
delay):

    WiiCompiled.exe --netplay-join=HOST:7100 --netplay-racer=0x0A:0x10 --netplay-name=Sam

- **The room (since 01.12.2026):** the joining game asks the host for a slot before it starts
  (`Netplay::Validate`, no window yet), and keeps asking for up to 2 minutes, so it can be started
  before the host. It sends its name (`--netplay-name`) and racer (`--netplay-racer=CHAR:VEHICLE`;
  else the host's `--race-player` for that slot, else the host's roster). The host refuses a game
  whose exe differs from its own (a hash of the exe file) or that runs another pack, when the room is
  full, or once the race has started; the joining game stops with that message. Until the start,
  every game gets the room (each member's slot, name and racer) when it changes and every second,
  and logs it.
- **The start:** once `--netplay-humans` are in, the host's game sends its race: its boot-race
  options (course, racers, CPU tier, mode, laps, `--race-player` for CPUs) and the `[local_vs]`
  settings that change the race (laps, items, CPU difficulty, teams, ...; not frame rate or HUD).
  The relay adds every human's racer and sends it to everyone until each one acknowledges it. A
  joining game drops its own race options for the host's (its Config.toml keeps its own settings:
  the host's are applied in memory only).
- **The race:** the same lockstep race as before. The host waits at the countdown until everyone
  has loaded, as before. Slot h drives racer h, with its own racer. The
  relay lives in the host's game, so the host leaving ends the race for everyone; when a headless
  test race ends, the host's game waits (up to 20 s) until every client has every input to the last
  race frame before it exits.
- **Forwarding (`netplay_relay.cpp`, a thread in the host's game):** each human's input for a race
  frame goes to every other client once, packed with the other humans' new frames into one datagram
  (at most 1200 bytes) every 3 ms. Each client says in every datagram up to which race frame it
  knows every human's input; when that stands still for 40 ms, the host sends it the next 8 frames
  again, which covers lost datagrams. While a client waits for a frame, it resends its own input
  every 30 ms (8 ms in direct play). A client whose address changes (a NAT mapping that expired
  while it loaded) is recognised by the token the host gave it, and pings the host every second
  while it loads.
- **Desync check:** every client sends the race oracle's trajectory hash (every racer's place,
  lap, progress and state flags, folded in every race frame) every 120 race frames. The host
  compares them, logs `DESYNC at race frame F` for the first difference per human and tells every
  client, and logs every 1200 race frames that the races agree. Two different PCs (different CPUs)
  have never shared a race, so this is the first thing to watch in a real test.
- **Stall recovery (protocol 5, 06.12.2026):** lockstep waits for every human, so one game that
  crashes, hangs or loses its connection holds up the whole room. Before, each game gave up on its
  own after 60 s, each at its own race frame, which split the race for good. Now the relay drops
  a human whose newest input has not moved on for 5 s while another game is further on
  (`MKW100_NETPLAY_DROP_SECONDS` changes it), from the first race frame it lacks, and tells every
  game (`Kind::Drop`, repeated every second). Every game drives that racer with no input from the
  same frame, so the race goes on for the others and stays the same everywhere. A game that comes
  back hears it too and does the same with its own racer, so it stays in step (watching its racer
  stand still). While a game loads its race it pings the relay from a thread every second (loading
  and shader compiles held the game thread for 35 s in a 3-game room test, rec-a-room3, which the
  first version took for a crash). The relay keeps about 68 s of input per human (4096 frames, made at a human's first
  input) and resends a client far behind 96 frames at a time, so that game gets every frame it
  missed; it stays behind the others by about as long as it was gone. A client stores no frame
  that would overwrite one it has yet to resolve (the others' newest, far ahead of it). At the start barrier a game heard from no more for 15 s while another is ready
  (it crashed or closed while loading) is dropped from race frame 0 and counts as ready. This also
  covers a desync: games whose races split end them at different frames, and the one still racing
  no longer waits for the one that finished. A desync itself cannot be undone mid-race (no game
  state is sent); the next race starts fresh. The host's own game runs the relay, so its slot 0 is
  only dropped by a lobby room's relay. The local 60 s timeout stays as the last resort.
  Test: `run-netplay.ps1 -Relay -HangClient 1 -HangAt 1200` (`MKW100_NETPLAY_TEST_HANG=<frame>:<s>`:
  that game stops for 20 s, sending nothing).

**Reaching the host:** any of these, all free:
- **A virtual LAN** (Tailscale, ZeroTier): everyone installs it and joins the host's network; `HOST`
  is the host's address in it. Nothing to set up on a router.
- **Port forwarding:** the host forwards UDP port 7100 on its router to its PC; `HOST` is its public
  IP address.
- **One network** (LAN): `HOST` is the host PC's local address.

Windows Firewall asks whether the game may use the network the first time it hosts (and perhaps
when it joins). The host must allow it for the network the others come from. A joining game only
gets answers to datagrams it sent itself, which a firewall normally lets through either way. Not
tried yet.

**Input delay:** a race frame can only run once every human's input for it has arrived, so each
frame waits for the slowest round trip to the host minus `delay` race frames (16.7 ms each). Rule
of thumb: delay = ping in ms / 16.7 + 1, so 3 on a LAN, 4-5 at 50 ms, 7 at 100 ms. A higher delay
makes the race smoother and the controls later.

**Automatic input delay** (since 17.12.2026): the host's delay (the panel's, or 4 in the online
pages' rooms) is the least; the relay raises it at each start for the players far away. About once a
second it sends every game in the room or the race an Echo (`Kind::Echo`, its clock in ms); the game
sends it straight back, and the relay keeps the lowest of each game's last 8 round trips (a game busy
loading answers late). A human's input for race frame f + delay leaves its game at frame f and
reaches another game through the relay in about half of each one's round trip, so the two slowest
round trips decide it: delay = ((rtt1 + rtt2) / 2 + 25 ms) / 16.7 ms, rounded up, at most 12 race
frames (`NetplayRelay::SetMaxDelay`, the server's `--max-delay`, `Host-OnlineServer.cmd -MaxDelay`,
`MKW100_NETPLAY_MAX_DELAY`; 0 keeps the host's). The relay logs each start's round trips and the
delay. Each game's 600-frame line adds its real speed and the humans it waited for most ("waited most
for slot N x s"), so an online test's logs show whose input came late.

**Bandwidth** (the relay logs its traffic every 10 s: `[netplay-relay] race N frames/s; in ... out ...`):

Each player sends one datagram per race frame with its last 16 frames of input (340 bytes). It
receives about 29 bytes per other human per race frame, plus a few datagram headers. Measured per
race frame and game client: 340 B up and 231 B down with 7 other humans (relay-d), 340 B up and
2,880 B down with 99 (relay-100). At 60 race frames/s, plus 28 bytes of UDP/IP per datagram:

| Humans | Each player receives | Each player sends | The host sends in all |
|---|---|---|---|
| 2 | about 5 KB/s | about 22 KB/s | about 5 KB/s |
| 12 | about 25-35 KB/s | about 22 KB/s | about 0.3-0.4 MB/s (3 Mbit/s) |
| 24 | about 45-60 KB/s | about 22 KB/s | about 1.1-1.4 MB/s (10 Mbit/s) |
| 100 | about 175 KB/s (from the measured 2,880 B per race frame) | about 22 KB/s | about 17 MB/s (140 Mbit/s) |

So a player's PC can host about 12-24 humans on a usual home upload. 100 humans need a server
with a fast upload. Most frames repeat the last input, so sending only the changes would cut this
several times (not done yet).

**Test on one PC:** `run-netplay.ps1 -Relay` makes client 0 the host and the others (and the fake
humans' hub) join it. `-Lag <ms>` and `-Loss <percent>` make the host's relay hold back and drop
datagrams to and from every other client (`MKW100_NETPLAY_RELAY_LAG` / `_LOSS`), like an internet
link.

## Playing from the menus: the online panel (since 02.12.2026)

No command line: start the game as usual. The main menu's online button (Nintendo WFC, 1 or 2
players) opens the **online panel** instead of WFC, which this game can't reach; F10 > Online has the same, and opens
it too. The panel covers the main menu, whose controls are off while it shows (as with F10); use the
mouse.

- **You:** your name (15 characters) and racer: character, then a kart or bike of its weight class.
  In a room, "Use for the next race" changes them between races.
- **Host a room:** the UDP port (7100), "Only this PC" (two game windows on one PC, for testing:
  nobody else can reach it) and the input delay. "Open the room" starts the relay in your game, and
  the panel lists this PC's addresses to give the others (on Tailscale or ZeroTier, its address
  there; with port forwarding, the public address). Reaching the host and the firewall work as above.
- **Join a room:** the host's address, `HOST` or `HOST:PORT` (7100 when left out). "Join" asks the
  host for a slot for up to 20 seconds; a refusal (another exe or pack, a full room, a race already
  running) shows in red and the panel stays.
- **The room:** every member's slot, name, racer, and whether they are in the room or still racing.
  The host picks the course (in cup order, or random), the number of racers (players and CPUs: the
  rest are CPUs, at least the players, at most the build's limit) and the input delay, and presses
  "Start the race". Laps, items, CPU difficulty and teams are the host's settings (F10),
  which every game races with; a joiner gets its own back when it leaves.
- **The race:** every game in the room starts it from its main menu (the host's race set up as the
  boot race sets it up, then the race section, as a menu page does), waits at the countdown for
  everyone, and races as before. After the race its results pages count down from 15 s ("Back to
  the room in N s" at the top), then the game leaves them by itself, as online, so nobody on them
  holds up the room; a player can also leave them sooner with the pages' own buttons. Back in the
  main menu the panel shows the room again. The host's room opens for the next race once no game is still
  racing (each game tells the host where it is every second; a game quiet for 10 s counts as done,
  and at most 30 s are waited). The host can start the next race as soon as the room is open; a
  player still on the results pages joins that race when they get back.
- **Leaving:** "Leave the room" tells the host; "Close the room" (the host) tells everyone, whose
  panels show that the host closed it. A game heard from no more for 30 s is out of the room; a
  joiner that hears nothing from the host for 30 s leaves it.
- **Between races** players can join (until the host starts) and leave. At each start the slots
  close up (0 to players-1, the host 0), and the start tells each game its slot for that race.
- **Remembered** in Config.toml's `[netplay]`: name, racer, port, "Only this PC", the address last
  joined, course, racers and input delay.

How it hooks: `SectionMgr::SetNextSection` (race_oracle.cpp's wrapper, `Netplay::RouteSection`)
turns the online sections (0x55 and 0x5A) into the main menu (0x41) and asks for the panel, and
after a race of the room sends every section change to the main menu until it is there. The room
runs once per game frame from `Input::Manager::Update` (`NetplayMenuFrame`), so the panel never waits
on the network; the panel only draws (`runtime/src/netplay_panel.cpp`) and queues its actions. A race
starts once the game is in the main menu with no section change under way: `BootRace::StartMenuRace`
writes the menu scenario as `--race` does and calls `SetNextSection` and `RequestSceneChange`. The
race oracle reports the race (result and trajectory lines, the desync check) but does not end the
game. Wire format 4 adds a race number to every datagram, so a late datagram of one race can't land
in the next, plus `Reopen` (the host is back in the room) and `Leave`; `Ping` says where the game is.

**Lockstep covers the countdown (02.12.2026).** It used to run from the race stage only, so in the
countdown racer 0 was driven by each game's own controller. The first menu play-test desynced at
its first check: the player held accelerate in the countdown (the start boost), the bot held
nothing. The command-line tests never showed it because every scripted driver held nothing there.
Now lockstep starts at the first countdown frame (`MKW100_NETPLAY_RACE_ONLY=1` restores the old way
for a before/after test), and remote humans get their own countdown input too, so they can boost.
`run-netplay.ps1 -CountdownInput` and `run-netplay-menu.ps1 -CountdownInput` make each scripted
driver hold accelerate in its own pattern there (`MKW100_NETPLAY_COUNTDOWN_INPUT=1`).

**Play-test on one PC:** `scripts/mkw100/play-netplay-menu.ps1 -Windows 2` opens two game windows,
each with its own copy of the stage's save and settings (host in one with "Only this PC", join
`127.0.0.1` in the other); each run gets a new folder under `build-logs/netplay` (`-Name`, or the
time). `-Windows 1 -Bot join` adds a headless player that waits in its own main menu, joins the
window's room once it is open and races every race until the room closes (the host's view);
`-Bot host` a headless host that starts a race whenever 2 players are in its room (a joiner's view:
join `127.0.0.1` from the window).

**Automated test of the room (no person needed):** `scripts/mkw100/run-netplay-menu.ps1 -Name <new>
[-Games 2-4] [-Races 2] [-Players 12]` starts every game headless in its main menu
(`--boot-menu[=LICENSE]`: the game's own developer boot arguments `-s -l -p`, as Pulsar's "boot into
Wiimmfi", so no title screen), one hosts and the others join through the panel's own actions
(`--netplay-auto-host=PORT`, `--netplay-auto-join=HOST[:PORT]`, `--netplay-auto-start=N`,
`--netplay-auto-race=COURSE:RACERS`, `--netplay-auto-races=K`), the host starts each race from the
main menu, the scripted drivers tap through the results, and everyone comes back to the room for
the next race. It passes when every game raced every race and the race oracle's lines of every
race match.

## How it worked before (protocol 1, up to 4 humans)

- **Hook:** `PADRead` (`runtime/src/hle/input/pad.cpp`), after every local input source.
  `statuses[0]` is this client's own input (host pad, or `--race-auto`'s scripted driver, which
  now steers the netplay slot's kart).
- **Frame key:** the race frame counter (Raceinfo +0x20) while the race runs (stage 2).
  - At frame F the client records its own pad for F + delay.
  - It sends its last 16 frames to every peer over UDP, so loss is covered by redundancy. It
    resends every 8 ms while waiting.
  - It blocks until every peer's pad for F has arrived.
  - The first `delay` frames are neutral on every client.
- **Start barrier:** at the first countdown frame every client waits until all peers are in the
  race scene (a ready datagram, or any race datagram), so no countdown runs while a client is still
  loading.
- **Outside the race** (loading, countdown, results) inputs are not exchanged. Remote slots read as
  connected and idle. So there is no start boost yet.
- **Seeds:** netplay forces the fixed race seeds `--race-cpu` / `--race-auto` use
  (`RacedataScenario::InitRNG` in `boot_race.cpp`).
- **Peers:** a full mesh of up to 4 clients (slots 0-3 = `--race-locals` players). A peer that
  sends nothing for 60 s (120 s on the first frame, while the others load) is dropped, and its
  racer gets no input.

Options: `--netplay-slot=N --netplay-port=P --netplay-peer=S@HOST:PORT ... [--netplay-delay=D]`,
together with a boot race (`--race-auto --race-locals=<clients>` for tests).

## Test

`scripts/mkw100/run-netplay.ps1 -Name <new> [-Clients 2] [-Players 12] [-Delay 3]` starts the
clients headless on localhost:
- each in its own portable stage under `build-logs/netplay/<Name>/`;
- with `--lockstep`, so VI retraces follow produced frames.

It then compares their oracle lines. "SAME RACE" means every client saw the same race. It
refuses to start while a game is running.

Short test races (18.12.2026): `MKW100_NETPLAY_TEST_RACE_SECONDS=N` on the hosting game ends every
race N seconds after its start, each racer in its place at that moment. The host sends it with its
Start (a `netplay:race_seconds=N` line), so every game of the race, a watcher's too, ends it at the
same race frame (LocalVs::PollFinishNow, beside the 5:00 limit). `play-netplay-menu.ps1
-RaceSeconds 30` sets it for every game it starts.

## Known limits (prototype)

- **View.** By default (`--netplay-view=own`) the race runs in the 1-player section, and its one
  screen shows this client's racer. `RacedataScenario::InitScreens` still makes every human a real
  local racer with a controller, so they all take pad input; only the screen order
  (`hudPlayerIds`, settings +0x1C) puts the own racer first. `--netplay-view=split` shows every
  human's screen.
- **A human client.** `run-netplay.ps1 -Human`: client 0 is a normal window with your controller,
  at wall-clock speed, and the others are headless scripted drivers. Netplay counts as a scripted
  race (`BootRace::Scripted`), so every client takes the same paths and prints the race oracle.
- **GameCube pad input only.** Wii Remote and Classic Controller input are not exchanged yet.
- **Menus:** the online panel hosts and joins rooms (base-game courses, VS races; no track vote,
  battle or GP from the panel yet). On the command line, through a host, the host's race and every
  player's racer are sent at the start; directly, all clients must use the same `--race...` options
  and `[local_vs]` race settings. Always the same build.
- **Desync check at run time only through a host.** Directly, a desync is only found afterwards, by
  comparing logs.
- **No countdown sync**, so no start boosts.
- **Determinism between different PCs is not tested.** Same exe, but different CPUs. The host's
  desync check reports the first race frame where they part.

## Status

| Date | What | Result |
|---|---|---|
| 27.11.2026 | Code written | not built yet (the PC was busy) |
| 28.11.2026 | 2 clients, 12 racers (np2-12a) | same race on both, but player 2 never drove: the boot race bound a pad for player 1 only. Fixed: players 2-4 get GameCube pads on ports 2-4 (`BindExtraLocalPads`, ids 0x224/0x324/0x424) |
| 28.11.2026 | 2 clients, 12 racers (np2-12b..f) | 4 of 5 the same race. Both failures (b, e) came from the 10 s peer timeout: one client stalled for over 10 s, its peer dropped it and fed neutral input, and the race split 2 frames later. Inputs were identical up to the drop (traces), so the simulation is deterministic. Fixed: 60 s timeout with a final socket read, a "still waiting" note every 5 s, and test clients get the stage's shader cache |
| 28.11.2026 | 2 clients, 12 racers (np2-12g..i), 24 racers (np2-24a) | all passed. 12: result `79a6034d33dd8878` on every client and every run (also c, d, f). 24: `3706e075748b5b86`. Longest wait was the first frame (the peer still loading, 17 s); in-race stalls up to 3.9 s just paused both clients |
| 28.11.2026 | 3 clients, 12 racers (np3-12a, b) | identical on all 3 at every checkpoint (to race frame 4,800 and 12,000), but neither finished: about 6-7 race frames/s, and in b a scripted driver stayed stuck, so "everyone finished" never came |
| 28.11.2026 | 3 and 4 clients, 12 racers, 1 lap, 30 fps rendering, finish at race frame 4200 (np3-12c, np4-12a) | both passed: 3 clients `b552ae1d9b1d11a2`, 4 clients `80fba89d05d87795`. 11 min each. After the first frame (up to 24 s while the last client loaded) nobody waited on anybody |
| 29.11.2026 | Own view: each client shows only its racer (np2-own-a, b) | same race as split view (`79a6034d33dd8878`, the same times). In a, filling the unused screen entries with none (0xFF) made the HUD rank number and the race audio read racer 0xFF; b keeps every local racer listed with the own one first: no bad reads |
| 30.11.2026 | Playable test (play-1): your window + 1 headless bot | same race on both until you closed it, but Mario ignored your keyboard: 0x8061B5A4 binds every SectionPad slot from the address it is called on (holder i = slot i), and called on slot 1's address it bound player 1 to port 2. So player 1 got player 2's input in every netplay run so far (the bots steered from the wrong kart, hence the stuck 4:34 times). Also: your window was still compiling shaders when its countdown ran |
| 30.11.2026 | Fixes, 2 bots (np2-pads-a) | ids for ports 2-4 first, then one bind from the SectionPad itself: player 1 on port 1 (`actual=0x124`). Start barrier at the first countdown frame. Same race on both (`8de75a5fb9a1b788`), bots 2:02 and 1:44 |
| 30.11.2026 | Playable test (play-2): you on the keyboard + 1 bot | you drove Mario, both clients identical. A pause softlocked both: the pause press is a synced input, so both paused, and the paused race frame stood still, so the frozen inputs could never unpause. Windows Firewall asked for every run (a new exe path each run, listening on every interface) |
| 30.11.2026 | Fixes, 2 bots (np2-pause-a) | Start stripped from netplay input in the race scene (no pausing, as online). Loopback-only socket when every peer is on 127.x: no firewall prompt. Same race as before (`8de75a5fb9a1b788`) |
| 30.11.2026 | 2 clients, 100 racers (np2-100a) | passed: `93d5c44dd656c3a5`, finished at race frame 6944, 4 min, longest in-race wait 113 ms. The 98 CPUs cost no network traffic |
| 30.11.2026 | Playable, 100 racers (play-100a): you + 1 bot | passed: you drove the whole race (2nd of 100, 1:36.183), same race on both (`0add080fdc48e964`). Your window: 4,168 of 6,973 race frames took more than one refresh (both games simulate all 100 racers on one PC) |
| 30.11.2026 | Humans past 4 (protocol 2, below): 2 clients + 6 fake humans (ns8-12f) | same race on both; the weaving fakes drive by their own input (none finished by race frame 6000, the CPUs did). Getting there: native hooks on vtable-only functions never fire (moved to Input::Manager::Update and ControllerHolder::Update); MEM2 addresses were rejected by a MEM1-only check; Kart::Link::IsCPU false crashed Effects::Player; KartAIController::IsCPU false during setup overflowed AI::Manager's human list |
| 30.11.2026 | 100 humans: 2 clients + 98 fake humans, 100 racers (ns100-a) | passed: same race on both (`7c8c1c41bff101ae`), 6000 race frames in 1.9 min, longest wait 1.0 s |
| 01.12.2026 | CPU paths for remote humans: 2 clients + 4 fakes + 2 CPUs, all Funky Kong / Flame Runner, Very Hard, a mushroom for every empty-handed racer every 300 frames, the fakes tap item 150 frames later (`-Probe -GiveItem 4`; cpub-before with `MKW100_NETPLAY_CPU_PATHS=1`, cpub-fixed) | both same race on both clients. Before: remote humans' item human flag 0 (CPU odds); fixed: 1. Speed limit 84 for every human, 120 for the Very Hard CPUs, in both. Remote humans used their mushrooms only on their tap (the one early use per round is client 1's own scripted driver) |
| 01.12.2026 | Same with 98 fakes, 100 racers (cpub-100) | passed: same race on both (`95a7dcdb2c91e069`); 11 of 99 remote humans got a mushroom per round (the item's object capacity), all used on the tap |
| 01.12.2026 | Playable, 100 racers (play-cpub-a): you on Funky Kong / Flame Runner + 1 bot + 10 fakes + 88 CPUs | inputs felt normal (about 50% game speed at 30 fps on this PC). The weaving fakes stuck in a wall at once, so no contact with them. The race waited on "connect a controller" until your pad was connected. After you closed it the bot raced on alone (the stuck fakes never finish) |
| 01.12.2026 | Fakes copy the bot (`-Mirror`), 12 racers, 1 lap (mirror-a) | the fakes drove the course, but the clients left the race at different frames: client 1 at its own racer's finish (`CanRaceEnd` asks about this client's racers), client 0 waited for it. Fixed: shared race end, below |
| 01.12.2026 | Shared race end (mirror-b) | passed: both clients end at race frame 3806, 30 s after the leader, same result (`2652a4555bd5254b`). The fakes were still racing then (places 7-12) |
| 01.12.2026 | Playable, 24 racers (play-mirror-a): you + 1 bot + 14 mirrored fakes + 8 CPUs, controller off at the start | same race on both (`57756db553944637`), you 2nd in 1:31.654, race ended 30 s after the leader. Bumping the fakes works. The window froze for a while: it waited 16 s at the start barrier for the headless client to load (the window's thread blocked), and your controller, switched on then, was picked up after it; connecting it cost up to 0.9 s (client 1's longest wait). Also seen: a Thunder Cloud in 2nd of 24 that did not pass to a CPU (racers 16-23), a >12 item issue outside netplay, own task |
| 01.12.2026 | Window messages during waits (pump-a) | same race as mirror-b (`2652a4555bd5254b`) |
| 01.12.2026 | Through a host (relay-a): client 0 hosts, client 1 and the hub join; 2 clients + 6 mirrored fakes, 12 racers, 1 lap | passed: the same race as direct play (`2652a4555bd5254b`, also mesh-relaybuild on this build), and the run-time check says the 2 races agree |
| 01.12.2026 | Simulated internet (relay-lag-a): 50 ms each way, 5% loss, delay 7 | the host's game finished first and exited, and the relay with it, so client 1 never got its last frames (dropped 2 fakes after 60 s). Fixed: the host waits (up to 20 s) until every client has every input to the last race frame |
| 01.12.2026 | Same, delay 3 (relay-lag-b) | the same race on both clients, but not the race without lag: the hub sent a fake's frame as neutral when the copied frame had not arrived yet. Fixed in the hub (a test tool) |
| 01.12.2026 | Same (relay-lag-c, relay-lag-e) | passed: the same race as without lag (`2652a4555bd5254b`), races agree. Headless it ran about 16 race frames/s: delay 3 covers 50 ms of round trip, not 100. Clients resend their input every 30 ms through a host (8 ms cost about 2 KB per race frame upstream) |
| 01.12.2026 | Final build (relay-d) | passed, same race. The start barrier sends 19 datagrams/s instead of about 4,800 (every Ready was answered at once) |
| 01.12.2026 | Refusal: host with 12 racers, joiner with 13 | the host refuses ("the race settings differ"), and the joining game stops with that message, exit 1. The runtime then crashes in its error path, as it does after any startup error (a bad `--race` too) |
| 01.12.2026 | 100 humans through a host (relay-100): 2 clients + 98 mirrored fakes, 1 lap | passed: same race on both (`b01d4c1ca551786d`, frame 5078), races agree at every check. Per game client and race frame 341 B up, about 2,880 B down |
| 01.12.2026 | The room (lobby-a): the joiner gets no race options, only `--netplay-join`; 2 clients + 6 fakes, 12 racers | passed: the joiner sees the room (8 members with names), gets the host's race at the start, and the race is the same as before (`2652a4555bd5254b`) |
| 01.12.2026 | Own racers and a host-only option (lobby-b): host Funky Kong / Flame Runner, client 1 `--netplay-racer=0x0A:0x10`, `--race-very-hard` on the host only | passed: both games log the same race (`--race-very-hard --race-player=0:0x16:0x17 --race-player=1:0x0A:0x10`), same result on both (`ab891c3857f7fa8d`), races agree |
| 01.12.2026 | 100 humans through the room (lobby-100) | passed: the room (100 members, 2 datagrams) and the start (100 racers) arrive; same race as relay-100 (`b01d4c1ca551786d`) |
| 02.12.2026 | Wire format 4 and the room rewritten for the panel: the command line through a host (menu-lobby-a) and directly (menu-mesh-a), as lobby-a | passed: both the same race as before (`2652a4555bd5254b`) |
| 02.12.2026 | The online panel: host and join from the menus, race from the main menu, back to the room | not tried yet (needs a person at the menus) |
| 02.12.2026 | Your play-tests of the panel (menu-a, menu-c): you host, 1 bot joins | the room, the start and the way back worked, but the races split at the first check: lockstep began at the race stage, so the countdown input (start boost) was each game's own. Also: the race waited 30 s after all but one finished, and the bot's results pages held the room |
| 02.12.2026 | Countdown in lockstep: `run-netplay -RaceOnly -CountdownInput` (cd-before-a), `-CountdownInput` (cd-after-a), lobby-a again (cd-lobby-a) | before: split at race frame 360. After: the same race on both (`e3cd9bc633793b17`). lobby-a unchanged (`2652a4555bd5254b`). Every earlier test matched only because the scripted driver presses nothing in the countdown |
| 02.12.2026 | Room test, headless (`run-netplay-menu.ps1`, roomtest-a, b): 2 games boot into the main menu, host and join, 2 races | stuck at the first race start: the menu-started race had no controller bound for player 1, so it waited on "connect a controller". Fixed: `StartMenuRace` binds the GameCube pad when none is expected |
| 02.12.2026 | Same (roomtest-c) | both races the same on both games, both games back in the room after each, race end at "all but one finished" (race frames 2547, 2537). But the host's game then left: room datagrams are not read during a race, so it counted the race as 30 s of silence from the host. Fixed: the silence clock restarts after each race |
| 02.12.2026 | Same (roomtest-d) | passed: both games boot into the main menu, host and join, race twice and leave the room cleanly (exit 0). Same races on both: race 1 `468647a99fb12112`, race 2 `d4be48a31a65cb79` |
| 02.12.2026 | Your play-test of the joiner's view (joiner-a): a headless bot hosts, you join from the panel | stuck before the countdown: the bot's race lost player 1's controller on the way in (a real gamepad was plugged into the PC; roomtest-d had none) and waited on "connect a controller". Fixed: a room bot binds its GameCube pad again at InitScreens and at the race's controller check. roomtest-e with the gamepad plugged in: passed |
| 02.12.2026 | Same (joiner-b) | the race ran, but your racer had a spectator's camera and the game had no sound at all (not muted in its settings). The camera: racer 0 is the real local racer on every client, so a joiner's own racer is a CPU-type racer |
| 02.12.2026 | Each client's own racer as its real local one (own-cd-a, own-lobby-a, own-room-a; `MKW100_NETPLAY_OWN_RACER=1` keeps it as an experiment) | desync in all three: the CPUs drive relative to the real local racer (racers 3 and 5 of 8 differed from the first race frame), and the joiner's own racer never moved. Back to racer 0 on every client (back-cd-a, back-lobby-a `2652a4555bd5254b`, back-room-a: all passed). The joiner's camera needs a fix in the camera code instead |
| 02.12.2026 | A joiner's camera and "you" (camlog-b, cam2-*, ui-*) | the TV camera came from RaceCamera::Update: bit 0x4 of its flags (+0x334) is set when 0x80531FC8 ("this screen only watches") says the screen's racer is not the real local one. That check now counts this client's own racer as its own; the camlog shows the joiner's bit 0x4 clear. The minimap's own marker, the name balloons and the results' orange "this is you" row also look for player type 0: during those calls only, the own racer and racer 0 swap types and local player numbers (+0x5; the race code never sees it). With the type alone, the results row took the "you" path with a CPU's local player number, -1, as an animation index and both joiners crashed after race 1 (fix-room3-a). Results: CtrlRaceResult::Fill, called directly by the leaderboard pages (Load at 0x807F51D4 is never reached). cd, lobby and a 3-game room: same races as before |
| 02.12.2026 | Your play-test (joiner-c, joiner-d) | joiner-c: still the TV camera, and the orange results row on the bot host's racer. joiner-d: the bot host, idle in its room's main menu for ~7 minutes, went back to the title screen and on to the demo race; the race oracle closed it, so the join had no answer. Fixed: while a room of the panel is open and no room race is set up, any other section goes back to the main menu (logged) |
| 02.12.2026 | Your play-test (joiner-e) | the camera follows your own racer; the results row is yours. The minimap still marked the bot as you: each marker takes its look once, in CtrlRace2DMapCharacter::InitSelf, by the local player number. The swap now covers InitSelf too. Checks (fix-room3-c, fix-cd-c `18cd88d952fb4da2`, fix-lobby-c `2652a4555bd5254b`): passed. idle-a: a bot host alone in its room for 10 minutes; the game wanted section 0x44 (the title screen) and stayed in the main menu, no demo race, the bot still up Points not carried over from race to race: that comes with the room's menus (not done yet) |
| 02.12.2026 | Your play-test (joiner-f) | the minimap still marked the bot: InitSelf is reached only through its vtable (the native wrapper never ran), and the race's pages are built before the old patch point. Its slot now goes to a native function too, and the three slots are patched at the game's first frame (the swap does nothing without netplay). fix-room3-d, fix-cd-d `18cd88d952fb4da2`, fix-lobby-d `2652a4555bd5254b`: passed, 3 slots patched. Your gamepad dropped and came back once in joiner-f (both games logged it at the same moment; no earlier play-test had it); the game then asked for it as player 2's |
| 03.12.2026 | Your play-test (joiner-g), then view-a / view-b (`MKW100_NETPLAY_VIEW_LOG=1`: the first calls of each own-view hook) | still the bot on the minimap. view-a: every hook runs, but the marker's OnUpdate calls its CalculatePosition, so the swap ran twice and the inner one swapped back (the own racer read type 1, local -1 there). Only the outermost swap acts now; view-b: CalculatePosition runs inside the outer swap. fix-room3-e, fix-cd-e `18cd88d952fb4da2`, fix-lobby-e `2652a4555bd5254b`: passed |
| 03.12.2026 | Your play-test (joiner-h), then view-c..e | minimap right now. The sounds (item roulette and use, lap, finish) were the bot's: Audio::KartActor::Link caches a kart's local flag (0x2) and local player number per sound actor, and only that actor plays the 2D sounds (and registers with Audio::RaceMgr::SetKartSound). During Link only, the own kart reads as local and racer 0's as not; the kart flag is put back at once (the race code reads it). The kart link is Link's 2nd argument (it stores it at +0x98 itself: view-d read it too early). view-e on the joiner: racer 1 actor local 1 / local player 0, racer 0 not local; same race `e3cd9bc633793b17`. fix-room3-g, fix-cd-g `18cd88d952fb4da2`, fix-lobby-g `2652a4555bd5254b`: passed |
| 03.12.2026 | Your play-test (joiner-i), then view-f | sounds sometimes yours, sometimes the bot's: four more audio spots read the kart's local flag: Audio::CharacterActor::Link (the driver's voice), Audio::ObjectActor::Link (an object's sound tied to a local kart: item box hit, goal, Lakitu; called in the race), Audio::RaceMgr::Init and RaceRSARPlayer::LoadCharacterGroups (the local drivers' voice sets). One helper (NetplayOwnKartLocal) now swaps the local player numbers and the own and racer 0 kart flags during all five calls. view-f on the joiner: racer 1's kart and voice actors local, racer 0's not, init and voice sets swapped both karts; same race `e3cd9bc633793b17`. fix-room3-h, fix-cd-h `18cd88d952fb4da2`, fix-lobby-h `2652a4555bd5254b`: passed |
| 03.12.2026 | Your play-test (joiner-j), then view-g | the other sounds right now; the item roulette still the bot's: Item::Player::Init caches its racer's local player number at +0x234, and only a local one (< 4) plays the item sounds (roulette spin and stop, item use). During Init only, the local player numbers of racer 0 and the own racer swap; the types do not (Init also caches whether the racer is a CPU, which the item code uses). view-g on the joiner: own item player local 0, racer 0's -1; same race `e3cd9bc633793b17`. fix-room3-i, fix-cd-i `18cd88d952fb4da2`, fix-lobby-i `2652a4555bd5254b`: passed |
| 03.12.2026 | Your play-test (joiner-k) | item roulette sound is yours now; no other sound heard as the bot's. The joiner's view and sound are done |
| 06.12.2026 | Your play-test (menu-1206-041747, Worldwide, 24 racers, you slot 1 of 3), then lod-24, lodreg-a, -room3, -cd, -lobby | no trick animation on your own racer (the trick itself counted): past 12 racers the CPU-type racers, so every human but slot 0, had the low-detail driver, which has no animations (`kart_lod.cpp`). Humans keep the full models now, and netplay ignores the PC's low-detail setting. lod-24 (2 clients, 24 racers): "racer 1 is a netplay human" on both, same race (`6de4448bc9160e7e`). At 8 racers nothing changes: a `e3cd9bc633793b17`, cd `18cd88d952fb4da2`, lobby `2652a4555bd5254b`, room3 same on all three |
| 06.12.2026 | Your 13-human test (menu-1206-045858: you, 11 fakes, the bot as slot 12): froze for minutes; then ink-a, hang-a, wfc-ink-a/b, f1-a..d, rec-a/b/c (a, cd, lobby, room3) | not a desync: the bot crashed when its own racer (slot 12, a CPU-type racer) was inked (`Effects::Player` has only some ink effects for a CPU-type racer), and every other game waited on it, then each timed it out after 60 s on its own frame. Fixed: the ink guard (wfc-ink-a: 8 catches in the bot's own race, no crash; wfc-ink-b: slot 12 of 13 humans, races 1 and 2 the same on both games), and stall recovery, protocol 5 (hang-a: client 1 of 3 stopped 20 s at race frame 900, dropped from 903 after 5 s, same race on all three `99e393cfff7b5116`). The first version dropped a game loading for 35 s in rec-a-room3 (still the same races): the loading keepalive fixed it (rec-c-room3: no drop). ink-a (24 racers, 11 fakes, bloopers) same race `5031eaa01b03c056`. At 8 racers nothing changes: a `e3cd9bc633793b17`, cd `18cd88d952fb4da2`, lobby `2652a4555bd5254b`, room3 same on all three. Friend codes (F1) kept across runs (f1-d). Two runs hit the webgpu_dawn startup crash (not ours). Fakes are not shown in the globe or vote pages: they are network-only test players |
| 06.12.2026 | Item sweep (sweep-a-*, b-4): every item 0-18 in turn, 24 racers, 11 fakes, the second game at slot 12 (`run-netplay.ps1 -HighSlot`, its own racer past 12 as the 13th human of a room), `-GiveItem` every 300 frames, 1 lap | the scripted drivers stay at the back, so back-of-the-pack items hardly come up by themselves (the user's point); handing them out covers every item. All 19 the same race on both games, no crash, no drop, no desync (9-14 rounds used per item). The first mushroom run crawled at 2 race frames/s on the second game (no crash, the drop rightly stayed off since it moved on); its rerun passed: PC load, not the item |
| 06.12.2026 | F2 friend presence: f2-a, f2-b (one game serving the lobby, `netplay_friend.py` fakes), the server's `--friends` file, f1-f2, rec-f2-a, rec-f2-room3 | the friend list's status now comes from the lobby (Presence / Friends): a fake friend in an open room showed as search type 3, offline as 1, online as 2; a code sent with another key is refused (taken), and the binding is kept in a file. f2-a found the fake tool's Presence 4 bytes short of the C struct (padded to 144), which the lobby ignored; fixed in the tool. f1-f2: code and friend kept across runs; a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games |
| 06.12.2026 | F3 friend rooms: f3-a..e (two games, the host serving the lobby; f3-e with 11 hub fakes and refused hubs), f3-r1 (the standalone server, a fake friend in a room that doesn't exist), f3-ww, f1-f3, rec-f3-a, rec-f3-room3 | Create Room opens a friend room (lobby version 4, group id in the search) and the friend joins it from the friend list: Join needs the friend's data, so the Mii now comes through the lobby (f3-c found Join doing nothing while it was pending; f3-b found the skipped Mii download from Nintendo's server disconnecting the game; f3-a found Create Room needing a friend in the licence's friend list, not just DWC's roster). f3-e: 13 players in 3 games in the friend room; a gone room and a full one refused. f3-r1: the game's refused Join goes back to the friend pages, no disconnect. f3-ww: Worldwide still reaches the race. f1-f3: code and friend kept; a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games |
| 07.12.2026 | F4 friend room races: f4-a, f4-b (host Racers 16), f4-c (Racers 24, 11 hub fakes), f4-ww, f1-f4, rec-f4-a, rec-f4b-room3 | the host's Start (VS) takes the room through the friend vote (section 0x60) into the lockstep race with the host's racer count; f4-a found the vote leaving for the stock friend race (section 0x70), which `netplay.cpp` now holds as it holds Worldwide's. f4-b: 2 races of 16 racers, the races agree at every check; f4-c: 13 humans (the joiner at slot 12), 24 racers, 2 races, agree. f4-ww: Worldwide 2 races of 24 racers, agree. f1-f4: code and friend kept; a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games (rec-f4-room3 lost a game to the webgpu_dawn startup crash, not ours; rerun rec-f4b-room3 passed) |
| 07.12.2026 | F5 friend room GPs: f5-a, f5-b (13 humans, 24 racers), f5-c, f5-d, f5-e (late joiner during race 2), f5-ww, f1/a/room3 regressions | a friend room races GPs of 4 races with points adding up, then the room page, whose Start begins the next GP. The Start carries the race's GP index and the points so far (relay changed: the server needs rebuilding). f5-a found the room page's second Start leaving the room (the open room ignored the close); f5-b found a late joiner crashing on a direct section change to the vote (now its page gets the host's ROOM start); f5-c found a newcomer taking a CPU's points (now newcomers start with 0, f5-e). Worldwide unchanged (f5-ww); a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games |
| 07.12.2026 | A human leaving mid-GP: f6-a, f6-b, f6-c (3 games, slot 1 leaves after race 1), f6-late, f6-ww, f1/a/room3 regressions | the human after a leaver took the leaver's points (the slots close up at each Start). The relay now moves the points to this race's slots: everyone keeps their own, a leaver's racer goes on as a CPU with its points, a newcomer starts with none (F5's newcomer step moved from the host's game into the relay). Relay changed again: the server needs rebuilding. a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games |
| 07.12.2026 | Friend battles: f7-balloon, -balloon2, -balloon3 (a whole GP), f7-coin, f7-vs, f1/a/room3 regressions | Balloon and Coin from the friend room's Start go through their own votes (0x62, 0x63) into the lockstep race as battles, GPs of 4 rounds, then the room page. f7-balloon found a battle's results "next" (0x4C) taken for Quit; f7-balloon2 found the menus' battle set ending after 2 team wins (0x38): it asks for 4 now. Coin: one round's totals differed on the joiner's results page (after the battle; the next round uses the host's). No relay change. a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games |
| 07.12.2026 | Friend team VS: f8-team, f8-team3 (a whole GP), f1/a/room3 regressions | Team VS from the friend room's Start goes through its vote (0x61) into the lockstep race in the game's team mode (section 0x24), GPs of 4, then the room page; same totals on both games, agree. No relay change. a `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games |
| 07.12.2026 | Friend room racer count: f9-a..f (input), f9-g, f1/a/room3 regressions | The host's room page help bar shows "Racers: N (Left / Right)"; D-pad Left/Right (read from the GameCube pad state in `pad.cpp`: the online pages' controller holder 0 is not set up) changes it from the players (min 2) to 100. f9-g: 12 → 16 with 4 Right presses, raced 16 on both games, agree. f1 hash `FD03C7660ED2FD2C` kept; a `e3cd9bc633793b17`; room3 the same 2 races on all 3 games |
| 08.12.2026 | Coin battle desync: coin-a..k, f10-coin, f1/a/room3 regressions | f7-coin's totals came from a desync (relay "DESYNC" at frame 3840). Two per-view inputs into the race: driver animations drew from the shared Raceinfo Random (now their own generator in netplay), and a coin respawns only out of every screen's view (ClipInfo at 0x80881E5C: now always out of view in netplay). coin-j/coin-k whole battles "SAME RACE", traces identical; f10-coin GP totals equal. f1 kept (`73A87230706C7BEF`); a `e3cd9bc633793b17`; room3 same races |
| 08.12.2026 | Room page past 12: f10-room2, f1/a/room3 regressions | The room page's help bar shows the whole room's players past 12 for every game (host: "Players: 13   Racers: 16 (Left / Right)", joiner: "Players: 13 (12 on this page)"). 2 races of 16 (13 humans, joiner slot 12), agree. f1 kept (`CCDAFE0A0939547E`); a `e3cd9bc633793b17`; room3 same races |
| 08.12.2026 | VR past 9999 merged (053d358): vrm-ww, vrm-gp2, server smoke test, f1/a/room3 regressions | Lobby version 5 (both branches had taken 4); the GP series in Start now follows the u32 VRs (`humans * 6`). vrm-ww: both games at 250,000 VR, the same changes on both (-302 / -279), `online_vr.txt` written. vrm-gp2: 3 games, one leaves after race 1, points carry through 4 races on both games. The server alone: VR through the lobby, pack refusal, room reopened. a `e3cd9bc633793b17`; room3 same races |
| 08.12.2026 | Every course and arena (sweep), sw-coin0x22, coin22-a/hv/rng/dump/clip* | All 32 courses and 20 arena rounds kept the same race but the coin battle on 0x22 (frame 2520). View-dependent (with every game showing racer 0: in sync); not the random draws or the coin manager; a ClipInfo caller: object class 0x808DC774. Now out of view in netplay; all 10 coin arenas, balloon 0x22, VS 0x08 / 0x1C in sync again; a `e3cd9bc633793b17`; room3 same races |
| 27.12.2026 | Shell warnings for a joiner (written, not built or tested) | the beep of a blue or red shell asks for the target racer's local player number, which only racer 0 has: a joiner heard the host's warnings and none of their own. `shell_warning.cpp` leaves out racer 0's on a joiner and plays the own racer's after the shell's update. Sound only |

3-4 headless clients on one PC are slow (about 7 race frames/s here, 14.8 GB RAM and an integrated
GPU: every client draws a 3-4 player split screen). `run-netplay.ps1 -Laps 1 -Render30 -FinishAt 4200`
keeps a run to about 11 minutes. Neither option changes the race logic, and every client uses the same
settings.

Diagnostics: `run-netplay.ps1 -TraceFrames N` sets `MKW100_NETPLAY_TRACE` (every pad read in the race,
with the applied pads) and `MKW100_TEST_TRACE_FRAMES` (the race oracle prints every racer's state per
frame). Diffing the two clients' traces finds the first frame where inputs or state differ.
`-Probe` (`MKW100_NETPLAY_PROBE`) logs every 300 race frames each racer's item human flag, held item
and Kart::Move speed fields; `-GiveItem <ItemId>` (`MKW100_NETPLAY_GIVE_ITEM`) also hands every
empty-handed racer that item, makes the fakes tap item, and logs who used it. The probe lines are
part of the race and are compared like the oracle. `-Mirror`: the fakes copy the last client's
input (its scripted driver) frame by frame instead of weaving, so they drive the course from their
own grid spots (slower than the driver: they bump walls it misses). A fake frame goes out only once
the copied frame has arrived, so lag and loss can't change the fakes' input (relay-lag-b: frames
sent as neutral before the copy arrived made a different race, the same on both clients). `-Extra` passes more game arguments
(`--race-very-hard`).

Racer 0's slow times (4-5 min) are the scripted driver getting stuck on course 0x08, not netplay:
the same input reaches both clients.

## Next steps

1. ~~3 and 4 clients on localhost~~ (done 28.11.2026).
2. ~~A playable test~~ (done 30.11.2026 and 01.12.2026).
3. ~~Past 4 humans~~ (protocol 2, 30.11.2026), ~~a host relay for other PCs and a run-time desync
   check~~ (01.12.2026, one PC only).
4. The in-game online menu. Done: the room, the host's race sent to everyone, each player's own
   racer (command line, 01.12.2026); the online panel, races started from the main menu and back to
   the room after each race (02.12.2026). Next: a track vote, battle and team modes from the panel,
   and the packs' own courses.
5. A real test across PCs: the branch is on GitHub (03.12.2026) with a tester guide,
   [netplay-tester.md](netplay-tester.md). Games built on different PCs match by an id of the code
   folders' git trees (`MKW100_SOURCE_ID`, shown in the panel as "Online version"). The desync check
   shows whether different CPUs keep the same race.
6. Countdown sync (start boosts), Wii Remote input.

## VR past 9999 (design, 07.12.2026)

Worldwide VR goes up to 1,000,000, as in Retro Rewind, so big rooms (13-255 racers) can give and
keep more VR. Code: `runtime/src/hle/netplay_vr.h` (the formula, the file), `netplay.cpp`
(own VR, Start), `local_vs.cpp` (`ScoreVr`), `netplay_lobby.cpp` (lobby v5), `netplay_wfc.cpp` (the
stock pages).

**How Retro Rewind does it** (rr-pulsar `PulsarEngine/Network/Rating`, GPL-3.0, read 07.12.2026):
- Storage: its own file `RRRating.pul` in the mod folder, 100 entries of (profile id, VR, BR), keyed
  by the licence's WFC profile id. The licence's u16 `Rating` (+0x9018) holds VR / 100 in memory;
  when the save is written it gets the original stock value back, so the save stays a stock one. A
  profile without an entry starts at its licence's stock VR, 1:1 (5000 stays 5000). The server
  keeps a copy too (`wl:mkw_vrbr` reports, a download at login).
- Wire: the stock USER/SELECT packets carry VR / 100 (`sumPoints`), and the SELECT packet's
  `decimalVR` the last two digits; each game adds them back up.
- Display: the VR page (`FillVRControl`, 0x8064AB08), the WFC records (0x8085FC0C) and the
  Worldwide results (`WWLeaderboardFillRows`, 0x8085CE8C) print the full number as text
  (`swprintf "%d"` into the stock text boxes), with an animation of its own for the count.
- Scaling: per opponent beaten 1..24 VR, per opponent lost to 0..-19, from a cubic B-spline over
  the stock curve's control points {0, 1, 8, 50, 125}, stretched for the 1,000,000 range
  (bias 749,900, scale 0.0000020004; a loss weighs the VR gap 16 times). Gains fall above
  150,000 VR (to a tenth at 850,000); losses shrink below 15,000 VR (a 7.5th at 0); one race takes at
  most 50 (at 15,000 VR) up to 209 (from 50,000); changes between -1.01 and 0 count as 0; a server
  multiplier (weekends) and a regional damping on top. Equal VRs: +17.8 per opponent beaten,
  -17.8 per opponent lost to. The change is cut to an integer only after the whole race.

**MKW100's version:**
- **Storage:** `<nand_root>/mkw100/online_vr.txt`, one line a licence: `licence=N profile=P vr=V`
  (text, so a player can read or fix it; written to a temporary file and renamed). It sits next to
  the save, so a copied NAND folder (a test stage, play-rr's own save) takes its VR along. The
  profile id is the licence's DWC one (+0x8FB8 +0x1C, which the F1 login gives every licence); a
  line of another profile id is a deleted and remade licence in that slot, which starts again. The
  licence's u16 keeps min(VR, 9999): the save stays a stock one, older builds read a valid VR, and
  every stock place that clamps VR to 1..9999 (0x8064F6DA and the leaderboards) still sees a value
  it expects. Not RR's VR / 100: that would show 50 for 5000 on every page not patched.
- **Existing VR:** a licence without a line starts at its stock VR, 1:1 (0 or out of range: 5000),
  so nobody loses or gains anything by updating. The first Worldwide race writes its line.
- **Wire:** netplay protocol 6. `JoinBody.vr` is u32 (the struct stays 40 bytes: a u16 reserved
  before it), and Start appends each human's VR as u32 (6 bytes a human with the racer choice).
  Lobby version 5 (4 on the branch before the merge; friend rooms took 4): `SearchBody.vr` (its
  last 4 bytes, after the friend room's `group`), a `PingBody` with the VR on every game-thread
  ping (it changes after each race), and `GroupBody.vr[12]`, each aid's VR in the receiver's view.
  Every game and the server (`runtime/netplay-server`, `Host-OnlineServer.cmd` rebuilds it) need
  the same build; an older one is refused by the version check (as with every protocol bump), and
  the build hash keeps different builds out of each other's groups anyway.
- **Display:** the results pages (`local_vs.cpp` `FillRaceRow`) already pass u32 to `FillScore`
  (0x807F56D4), which prints with message 1314 (an integer) into `total_score`, an 11-character text
  box in `position_12players.brlyt` (Race.szs): 7 digits fit, and `FillScoreDiff`'s count works on
  floats (exact up to 16,777,216). So only the u16 truncation went. The VR page (page 0x91) and the
  WFC records get a native wrapper each that writes the full number after the stock fill
  (`point_2` / `point_sha_2` with message 5105; `score` with 0x2052): this game's own VR, the
  others' from the lobby's `GroupBody.vr`. Rows the lobby has no VR for keep the stock number.
- **Scaling with racer count:** RR's per-pair spline in VR units, summed over every other racer,
  then times sqrt(11 / (racers - 1)) past 12 racers, and the loss cap divided by the same factor.
  A bigger room gives and takes more than a 12-racer one, but not in proportion to its size
  (otherwise the last of 255 would lose 4,500 a race):

  | everyone at | racers | 1st | middle | last |
  |---|---|---|---|---|
  | 5,000 | 12 / 24 / 100 / 255 | +196 / +283 / +589 / +943 | -4 / -3 / -2 / 0 | -5 / -7 / -14 / -22 |
  | 60,000 | 12 / 24 / 100 / 255 | +196 / +283 / +589 / +943 | -18 / -13 / -6 / 0 | -197 / -284 / -590 / -944 |
  | 600,000 | 12 / 24 / 100 / 255 | +82 / +119 / +248 / +397 | -70 / -91 / -175 / -273 | -197 / -284 / -590 / -944 |

  CPUs still count as 5000 (decided 04.12): one human at 200,000 among 23 CPUs gets +123 for a win
  and -303 for last. Kept from MKW100: the winner gains at least 1. Left out: RR's server
  multiplier and regional damping. Changed: RR's loss cap goes above 0 below about 4,000 VR (a last
  place there would gain); MKW100 stops it at 0, so a loser there loses nothing.
- **Determinism:** the formula is native float code, the same on every game of one build; every
  game has the same VRs (the host's Start) and places, so the same changes for everyone (the
  results show every racer's).

Tests (07.12.2026, branch vr-expanded): the formula alone against a Python model (every table value,
the 1 / 1,000,000 ends, no place); the server builds with lobby v4 (v5 after the merge). vr-a-wfc (Worldwide through the
stock pages, 2 games, 24 racers; g0 keeps its save's 5000, g1 starts at 250,000 with the test switch
`MKW100_NETPLAY_TEST_VR`): the VR page showed 5000 and 250000 on both games, then each race's new
values; 3 races, the same changes on both games (g1: -251, -285, -303 for 21st, 23rd, 24th; g0:
-7 each), `online_vr.txt` written on both (4979 and 249161), races agree. At 8 racers nothing
changes: a `e3cd9bc633793b17`, cd `18cd88d952fb4da2`, lobby `2652a4555bd5254b`, room3 the same on
all three. Not yet play-tested: how the 6-digit numbers look on the VR page and the results.

Not done: the friend rooms have no VR (as stock); RR's server-side copy and leaderboard (MKW100's
server could keep one later); BR (battle) is still stock.

## Watching a race (newcomers, 16.12.2026)

A game that comes to an online pages' room while it races used to wait on its search page (or the
friend room's page) until the race was over. Now it watches the race:

- **Asking** (`netplay_wfc.cpp`, RaceRoomFrame): a newcomer in the lobby's group, not yet in its race
  room, 3 s on the globe (page 0x8F) or the friend room page (0x9D) of section 0x55, while the room is
  open (not suspended: the host is racing), asks the group's race room for its race every 5 s
  (`Netplay::WfcWatch`). `MKW100_NETPLAY_NO_WATCH=1` turns this off.
- **Relay** (`netplay_relay.cpp`, `Kind::Watch` = 17, same body as Join): while a race runs, the
  relay takes the game as a watcher: a client with no slots, Welcome then the race's Start, its
  header slot 0 (it watches the host). With no race it refuses ("no race to watch"). The slots now
  keep the whole race (grown 4096 frames at a time, up to 65536 = 18 min; was a ring of 4096), so a
  watcher gets every human's input from race frame 0: live frames as everyone does, and while its
  ack lags, resends of 128 frames per slot every 40 ms (its Pings carry its ack). A watcher holds up
  nobody: no drops, no wait at the reopen, not in the "known" frame, no Desync broadcast; its Checks
  are compared with the race's first hash per check frame (kept for the whole race), logged as
  "watcher X: race frame N agrees with the racers'" or "DESYNC". At the reopen the relay sends
  watchers away (Refuse "the race is over") and drops them.
- **The watcher's race** (`netplay.cpp`): the game races it as the host's game does: slot 0 (racer 0,
  the real local racer on every game, so its camera and HUD are the host's), but slot 0's input
  comes from the relay like every other human's, and it sends none (its "input" datagrams are Pings
  with its ack). Its input ring is 16384 frames (4.5 min) instead of 512, so it holds the race from
  frame 0. No VR for a watched race (`Netplay::VrRace`). It starts the race from whatever page it is
  on (`NetplayInMainMenu` is true for a watcher).
- **Catching up**: while the inputs it holds run more than 60 frames past the frame it is at, it
  runs frames as fast as it can: VI turbo (`VI_HLE_SetTurbo`, new: a retrace every 1 ms instead of
  16.7), the game's own half-rate rendering (`LocalVs::ForceHalfRate`: a frame drawn of two, as the
  adaptive frame skip; the simulation is unchanged) and the sound silenced (`AudioBackend::SetSilenced`).
  Within 8 frames it goes back to the display's period, full rendering and sound. Logged as "watch:
  catching up" / "watch: caught up at race frame N (F frames in S s, R frames/s)". (VI lockstep
  pacing was tried first: headless, every frame waited out its 250 ms stall fallback.)
- **Leaving**: when the room closes (the host is back at its vote; the lobby's group is suspended),
  the relay sends it away, its results pages time out, or they ask for their next section, the
  watcher leaves the race (wherever it is) for Worldwide's vote (0x58) or, in a friend room, the room
  page (0x56: its character pages come first, as for any newcomer; the newcomer's ROOM start packet
  now also works there), leaves the race room and joins it as a member from there, as every
  newcomer does.
- **Tests** (f3 `-LateJoin -LatePattern 'race 1 starts from the menu' -LateDelay 15`, Worldwide): in
  watch-ww-b the third game came at race frame 3698, caught up at 12568 of the race's 12572 (86 frames/s
  headless with VI turbo alone), its race agreed with the racers' at every check, it left for the vote
  when the room closed and raced race 2 as slot 2 (3 races agree). watch-ww-a found the lockstep
  pacing problem. With the half-rate rendering a friend room watcher caught up at 152 frames/s
  (watch-fr-d: 5601 frames in 36.8 s).
- **On screen**: a banner at the top (netplay_panel.cpp, `PanelState::watching`) says the game is
  watching and joins the next race, and while it catches up how many seconds behind the racers it
  is (play-test menu-1217-135618 found the watch with no banner looked like racing as Mario with no
  sound: the view is the host bot's racer).
- **The game's own live view (research, 17.12.2026)**: a stock newcomer whose globe search finds a
  room mid-race goes through `Pages::GlobeSearch::PrepareLiveView` (0x80609E84: the course, each
  player's SELECT racer, Miis and engine class from RH1) to section 0x6A/0x6B (VS) or 0x6E/0x6F
  (battle), with the pages `LiveViewWaiting` and `LiveViewHUD`. Spectating there is Racedata's game
  type (+0xB74) 6, which Raceinfo's constructor turns into its flag +0x2D (`RaceScene::isSpectating`):
  with it `RaceScene::UpdateRaceInstances` skips `AI::Manager::Update`, `DriverMgr::Update` and the
  item and kart updates, and the karts move only from the peers' RACEDATA
  (`RKNet::PacketMgr::UpdateAsSpectator`). MKW100's lockstep sends inputs, not kart states, so its
  watcher keeps its own simulation (game type as before, flag 0) and only the section changes:
  `MKW100_NETPLAY_WATCH_SECTION=0x6A` (experiment, BootRace::RaceSection). live-a: the watcher's race in
  section 0x6A (pages 0x93, then 0x49 in the race, 0x48 after) agreed with the racers' at every check
  to race frame 13200, caught up at 119 frames/s, and its results asked for the vote (0x58) themselves.
  Play-test 17.12: the live view showed, but no button switched racers, the replay's countdown
  showed first and the globe's bubbles were skipped. Now (the default for every watcher; 0 in the
  variable: the race's usual section):
  - **Switching racers**: the stock actions never fire (holder 0 carries the host's inputs), so the
    real controller's D-pad left/right (Input::State's trick 3/4) or stick pushed left/right calls
    `Pages::RaceHUD::ChangeFocusedPlayer` (0x80856B74) on the live view HUD (page 0x49); its
    BeforeControlUpdate moves the camera. A watcher's ChangeFocusedPlayer cycles through the race's
    humans who have not finished (the stock one: every racer of the first 12); following a CPU racer
    crashed in `Audio::RaceMgr::Calc` (live-f). live-g: racers 0 and 1 every 10 s
    (`MKW100_NETPLAY_TEST_WATCH_SWITCH=1`), the race agreed, race 2 raced.
    Play-test 18.12 (friend room): the stock A / B did switch racers (through the same
    ChangeFocusedPlayer), left / right never reached the game; the overlay now says "A / B".
  - **The Thunder Cloud**: `Item::ObjKumo`'s camera effect (0x807B09F0) calls the race camera
    manager's per-screen object at +0x18 through vtable +0x8, empty in the live view: crashed
    (live-b). A watcher skips it when empty (live-c, live-d: skipped, races agreed).
  - **The catch-up shows the stock "Please wait"** (play-test 17.12 asked for the game's own page,
    not a black cover): the live view's waiting page stays until the replay is live (below), with a
    line at the top, "Joining the race in progress: about N s" (netplay_panel.cpp). N is the gap over
    the replay's measured speed less the racers' 60 frames/s (150 frames/s until measured), no longer
    the gap in seconds of race.
  - **The globe's bubbles**: the watcher asks after 5 s on the globe page (was 3 s). Their animation
    waits for a full room, which a racing room's few players never make (play-test 17.12).
  - **The waiting page** (play-test 17.12: the race showed at its start and seemed stuck): the live
    view's `LiveViewWaiting` (page 0x93) leaves for its HUD a second in unless Raceinfo's spectating
    flag is set (`AfterControlUpdate`, 0x8064A298). A watcher keeps it until its replay is live.
    live-h: the page held through 35 s of catch-up (5123 frames, 145 frames/s), then the HUD.
  - **The host's choice**: `NetplayRelay::SetWatching(false)` (the server's `--no-watching`,
    `Host-OnlineServer.cmd -NoWatching`, the panel's "Newcomers watch the race in progress",
    `MKW100_NETPLAY_ROOM_WATCH=0`) refuses every watcher; newcomers wait as before.
  - **Too late to watch**: the relay refuses a watcher once the race is past 90 s
    (`MKW100_NETPLAY_WATCH_LATEST`, race frames; 60 s at first, but reaching the globe takes about a
    minute after the race starts, and live-l's newcomer came at 62 s): the replay runs about 2.5x the
    race with 3 games on one PC, so the wait would get long. The game waits on the globe for the next
    race as before (late-a: 75 s in with 60 s, refused, raced race 2).
  - **The live view's cameras** (play-test 17.12: switching moved the minimap's head, not the view;
    the stock live view films the race with its own moving cameras). `RaceCameraMgr`'s constructor
    (0x805A8468) makes one camera a racer, and its live view mode (+0x25, the cinematic
    `AutoCameraMoverRace`), only when Racedata's game type (+0xB74) is 6; else one a screen, and
    `ChangeFocusedPlayer` (0x805A9B04) put a camera that is not there on screen (live-i: "the screen's
    camera" of racer 1 was garbage). `RouteHolder::Init` (0x806F0AD8) keeps the course's camera routes
    once a racer only then too (else the director read past them for racer 1 and jumped to 0, live-k).
    The watcher's race keeps its own game type (6 sets Raceinfo's spectating flag: no simulation), and
    around those two and 0x805A4C08 the game type reads 6 (`MKW100_NETPLAY_WATCH_CAMERA=0`: not).
    (`RaceCamera::Init`, 0x805A2034, was meant to be one of them, but its wrapper never ran: the
    own-camera wrapper has that address and the runtime ignores a second native at one address.
    live-n and the play-tests passed without it; removed 18.12.2026.) Pitfall: 0x8058998C and 0x8058BE20 check game type 6 too,
    but they are kart movement (a spectator's karts follow the packets): with them, live-m desynced
    10 s into the live race. live-n: 24 cameras, the screen shows the switched racer's camera, the
    watcher agreed to the end and raced race 2 (3 races agree).
  - **"Estimated no. players"** (the live view's BMG 1338, 1339 in battle, 0x807EFADC): RKNetController's
    current sub's playerCount, the game's 12-aid view. A watcher's sub gets the room's own count past 12
    (netplay_wfc.cpp `UpdateSub`; 0x807EFADC is outside the region map, so not wrapped).
  - **The relay's resends**: a watcher whose race has not run yet (ack none) gets its first frames once
    a second, no longer every 40 ms (the play-test's stuck watcher got ~130 KB/s).
  - **Diagnostic**: "watch: N updates in the race scene: stage S, ..." every 2 s while a watcher's race
    has not run yet (the play-test's never left stage 0, while the PC ran 3 games at 15-27 frames/s
    after a controller was plugged in).
- **Friend rooms** (since 17.12; `MKW100_NETPLAY_FRIEND_WATCH=0`: not, the newcomer waits on its
  room page as before): a newcomer on the room page while the room races watches it the same way.
  It has no racer yet, so after the race it goes back to the room page section (0x56), not straight to
  the vote (that crashed in the vote's driver models, f5-b). There the first page,
  `FriendRoomWaiting` (0x9B, `AfterControlUpdate` 0x805DD7C4, state 2), waits while the controller
  sub says the room is suspended (+0x53; the room at its vote) and asks to resume matching, while the
  room's vote (its page 0x50) waits for every game in the room: both waited until the room broke up
  (watch-fr-c, watch-fr-d, watch-fr-i). Until the room page shows, the newcomer's sub now says the
  room is open, so the page goes on to the room page, which gets the room's Start as any late
  newcomer's does (netplay_wfc.cpp `RaceRoomFrame`), then the racer pages and the vote. The room's
  mode the watched race had stays after the watch (`NetplayWatchRoomClose`), so a battle room's
  newcomer goes to the battle vote. watch-fr-j (2-lap GP, 12 racers): watched race 2 (agreed to
  7200), room page, Start, racer pages, vote, raced race 3 (3 races agree).
  Play-test 18.12: the room page and the "host's" Start looked like the room had been reset to let
  the newcomer in (the others never leave their vote; only the newcomer's game takes that way in).
  Now (`Netplay::JoiningCover`) from the end of the watch (`NetplayWatchRoomClose`) a black screen
  with "Joining the room's next race..." (netplay_panel.cpp) covers it until the character page
  (0x6B) or the vote shows (20 s at most), and the Start comes the first frame the room page shows
  instead of after 3 s (no real Start can come: the room is at its vote). The player sees the
  watched race's results, a moment of black, the character page. join-cover-b (f3 -LateJoin, 24
  racers, 120 s races, GP of 2): watched race 1 (caught up at 142 frames/s, racer switches), cover
  on after the results, the Start the room page's first frame, cover off at 0x6B, vote, race 2
  with 3 humans (3 races agree); speedometers on every game, no duplicate natives.
  The host's view (19.12.2026): `play-netplay-menu.ps1 -Bot friend-join-late` (you host, the bot
  joins; bot2 waits on its friend list, `MKW100_NETPLAY_WFC_TEST_JOIN_FILE`, until the script makes
  that file 5 s into your first race, then joins). Headless the same with f3 `-JoinFile`: joinlate-b
  (24 racers, 60 s races, GP of 2): bot2 came at race frame 575, caught up at 1758 (119 frames/s),
  cover, raced races 2-4 as slot 2 (3 races agree); the host went results, vote, as always.
  **Watcher desyncs** (fixed 20.12.2026, below). The relay's check of a watcher's race found it off the racers' in
  live-m (frame 6720), join-cover-b (2040, before it caught up or switched racers) and joinlate-b
  (2400); other watch runs agreed at every check. Only the watcher's view of that race (and its
  results) are wrong; its next race starts from the host's Start and agreed every time.
  19.12.2026: desyncs came on hazard courses (0x19 SNES Ghost Valley 2, 0x1B N64 Sherbet Land),
  not on 0x09. course-1b (f3 with `MKW100_NETPLAY_TEST_COURSE=0x1B`, trace every 10 frames, joined
  at 255, caught up at 2577): the first difference was at frame 1940 and in one CPU only (racer 8,
  lap 1 at (-24366, 26234)), which slowed sharply in the racers' games as if hit, and drove on at
  full speed in the watcher's; no kart was within 360 units. So a course object did something else
  in the watcher's game. Not the half-rate path: an offline 24-CPU race on 0x1B (scratchpad rc,
  `--race-cpu --headless --lockstep`) at full rate and at forced half rate had the same trajectory
  at every 600 frames to 4200, and the same result. Two watchers of one race (f3
  `-FullRateWatcher`: g3 joins with g2, `MKW100_NETPLAY_TEST_WATCH_FULL_RATE=1` draws every frame
  while catching up) agreed with the racers in watch2-b (that race had no such hit).
  **Fixed (20.12.2026): the Bullet Bill read past a 12-entry table.** The same race in every run:
  `MKW100_AUTO_RACE_CLOCK=N` (auto_driver.cpp; each test game's own, f3 `-G0Env`/`-G1Env`) times
  the bots' item presses and stuck checks by race frame + N instead of the driver's calls since
  boot, which the menus' length shifted. With course-1b's phases (171 on the host, 68 on the other
  racer) rep-1b-b and rep-1b-c ran course-1b's race again frame for frame, "DESYNC at race frame
  2280" with the same hashes each time. In rep-1b-b g2 watched in the live view and g3 with the
  usual camera (`MKW100_NETPLAY_WATCH_CAMERA=0`): g3 matched the racers at every frame, g2 parted at
  racer 8. `MKW100_NETPLAY_TEST_KART=R:FROM:TO` (per race frame and racer: input, a hash of each
  kart part, the item, raw words with `MKW100_NETPLAY_TEST_KART_RAW=K:N[@W],...`; race frame =
  trace frame + 239) showed every gameplay part of racer 8 change at once at race frame 2174, its
  input the same as the racers'. Racer 8 had fired a Bullet Bill at 1922 from rank 22; on the
  racers' games it ended at 2174 at rank 11, on both live view watchers it ran on at full speed to
  rank 3. Kart::Killer::Activate (0x8059B7B8) sets the rank the bullet runs to (Killer +0x14; after
  180 frames it ends at that rank or better, after 480 anyway): the racer's rank less an entry of a
  12-entry s16 table by kart count (StaticR rodata 0x80891FB0: 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5,
  about half the field), which it copies to its stack frame and indexes with the kart count less 1.
  Past 12 karts that reads the stack past the copy, whatever earlier code left there, and the live
  view runs other camera code before. Now in netplay races past 12 karts a wrapper
  (`Netplay_KillerActivate_8059b7b8`) sets that rank from the table's own pattern, (karts - 1) / 2
  places (11 of 24), the same on every game; the log says "racer N's Bullet Bill at race frame F
  runs from rank A to rank B (the game's read past its 12-kart table: rank C)". fix-1b-a (rep-1b-c
  again with the fix): racer 8's read gave rank 5342 and 5502 on the two racers (both past its
  rank, so the bullet ended after its 180 frames on both, which is why the racers agreed) and rank
  1 on both watchers; all four now ran it to rank 11. The watchers agreed with the racers at every
  check to the end (race frame 3600), the four traces were the same in all 8688 racer-frames, and
  race 2 ran with all four games (4 races agree). fix-19-a (0x19, 90 s races, the bots' own item
  timing, two watchers): six Bullet Bills, the same on all four games, the watchers agreed at every
  check, the traces were the same in all 27495 racer-frames, and race 2 ran with all four. Offline
  races past 12 karts still take whatever the stack holds there.
  **A frozen game no longer holds the room (19.12.2026).** In joinlate-a the host's game left the room
  from its vote page and the room closed for everyone. The PC's controller went to sleep then too,
  but that was not it: netplay reads a missing pad as connected and idle (`Netplay::FilterPads`), the
  test games' pad 0 as well (`WfcTestPad`), and the gamepad Wii Remote emulation uses only gamepads on
  the Wii Remote ports. The newcomer (bot2) had stopped for good at its watched race's load (page
  0x93) and stayed in the lobby's group: its keepalive thread (`netplay_lobby.cpp`, for a game
  thread that waits, up to 60 s in a lockstep race) kept pinging, so the room's vote waited on it
  until the stock host gave up (controller action 1, leave). Now the keepalive stops once the game
  thread has not polled the lobby for 90 s (`kStuck`): the lobby times the game out and the room goes
  on without it. freeze-a (f3 `-JoinFile -G2Freeze 0x93`: `MKW100_NETPLAY_TEST_FREEZE_PAGE` stops a
  game's thread once that page shows; 24 racers, 60 s races, GP of 2): bot2 froze at 0x93, its
  keepalive stopped 90 s later, the host's vote page showed, "member 2 timed out", the vote chose
  its course and race 2 ran with the two others. The stock vote has a limit of its own: with the
  cutoff moved to 300 s (`MKW100_NETPLAY_TEST_STUCK_SECONDS`), a game frozen on the friend room
  vote's waiting page (`-G2Freeze 0x50@0x60`; 0x50 shows while logging in too) held the others' vote
  for 180 s, then both asked to leave and the room closed (freeze-vote-b). With 90 s (freeze-vote-c)
  the lobby dropped it about 100 s in and race 2 ran with the other two: 80 s to spare. "wfc: left
  the room" now says the section, page and seconds since the vote's waiting page showed. A stall watchdog (`netplay_wfc.cpp`
  `StallWatchdog`) logs, once the game thread has run no frame for 30 s, the translation running,
  its LR and the guest stack's saved LRs (freeze-a: lr 0x80622DEC, the page activation), and once
  frames come again, "wfc: game frames again after about N s" (how close healthy stalls come). Healthy
  games under heavy load showed it too (watch2-b: 4 test games and another race on the PC, a member
  loading its race, a newcomer on page 0x85) but none came near 90 s. The freeze itself (bot2 at
  0x93 in joinlate-a) came once; the watchdog will show where if it comes again.

## One native an address (18.12.2026)

The runtime keeps one native function at a guest address; a second registration there is dropped
with "Duplicate native registration for X (0x...) ignored" in the log (abi_bridge.cpp). Three of
this branch's wrappers met another one that way, so they never ran:
- `HudSpeedo_InitControlGroup` (0x8060245C, the race HUD's speedometers) met the online pages'
  `Netplay_MoreControls`: this branch's builds always showed local_vs.cpp's overlay speedometer
  (play-test 18.12: "it seems to always use the fallback speedometer online"). Now a helper,
  `HudSpeedoInitControlGroup`, that `Netplay_MoreControls` calls first.
- `TeamUi_BalloonUpdateInfo` (0x807F0044, team colours of the name tags) met
  `Netplay_NameBalloonInfo`: now `TeamUiBalloonTint`, called after the online name.
- `Netplay_LiveCamera_805a2034` (RaceCamera::Init's live view game type) met
  `Netplay_RaceCameraInit`: removed (the live view passed its tests without it).
A test's log should show none of these lines.

## Plan: the game's own online menus (from 03.12.2026)

Goal: the main menu's Nintendo WFC button leads through the game's own pages (Worldwide, Regional,
Friends, the friend room, the vote) into a room of MKW100 players, and a room plays a GP: races in a
row with points, a track vote before each.

The stock pages only talk to `RKNet::Controller` (singleton 0x809C20D8; symbols cover it: `MainLoop`
0x80657504, `ConnectToWFC` 0x80658B9C, `StartSearchWW` 0x806561B4, `StartSearchRegion` 0x80656270,
`JoinFriend` 0x806564A4, `JoinRoom` 0x80656704, `StartRoom` 0x806567D8, `GetConnectionState`
0x80658148, its state at +0x28: shutdown, login start, authorised, friends synced, matching, idle,
room). DWC and GameSpy sit under it. So MKW100 keeps the pages and replaces the controller's network
side with native code that talks to our room/lobby, filling the same fields the pages read (state,
the room's player counts and ids, the host, friends).

Pages and sections (rr-pulsar `Identifiers.hpp`): WFC connect 0x84, WFC main 0x8B (Worldwide /
Regional / Friends), globe search 0x8F, vote 0x92, friend list 0x96, friend room 0x9D; sections
0x55 (1P Wi-Fi), 0x56 / 0x57 (from a friend room / from finding a friend), 0x58 (VS vote), 0x60
(friend room VS vote), 0x68 (Wi-Fi VS race).

Steps, each with a headless test and a play-test:

1. **Connect**: the WFC button runs the stock connect page; `ConnectToWFC` and `MainLoop` report a
   login at once (no DWC), so the WFC main page opens. Back returns to the main menu.
   Headless done (04.12.2026, `runtime/src/hle/netplay_wfc.cpp`, behind `MKW100_NETPLAY_WFC=1`;
   `MKW100_NETPLAY_WFC_TEST=1` drives it): main menu → section 0x55 → the first-time pages (data
   statement 0x85 twice, "allow sending data" 0x86) → login → WFC main 0x8B, connection state idle.
   What it took:
   - `MainLoop` (0x80657504) sets state 5 and VR/BR, without DWC; `ScheduleShutdown` (0x806561A8)
     logs out at once.
   - The ServerMgr request 0x80672E14 (sends the player's Mii and profile to Nintendo's SAKE server
     right after the login) is answered "no request": it failed, set controller error state 7, and
     the game went to the disconnect error page (section 0x78, page 0x89).
   - The section froze at first for a test-only reason: `--boot-menu` skips the license page, which
     is what puts the license's Mii in `SectionParams::localPlayerMiis` (+0x238). The online
     section's driver models (`MenuDriverModelMgr::__ct` 0x80830180 → `MiiHeadsModel` → `InitModel`
     0x8055C580) then built a Mii head with no scene objects, and `ModelCalcCallback::__ct`
     (0x8056022C) wrote its callback to "scene object 0" + 0xD4 = OS memory 0x800000D4 (the current
     OS context). The next thread switch waited forever (the save thread never ran, so the ghost
     page's ghost load looked like the cause). The test now loads a default Mii there first. A
     real player always passes the license page; a run that skips it must fill that Mii.
   Still open for the play-test: the pages with a real pad, Back to the main menu, the panel route
   (the WFC button opens the panel while the flag is off). The globe scene logs thousands of "a
   model could not join its scene group" (seen before this work too, in the room tests).
2. **Worldwide / Regional**: the globe search asks our lobby for an open room (or opens one), and the
   room's members show as found players. The lobby is a small server; it first runs on the host's PC,
   later on free hosting (the user picks).
   Headless done (04.12.2026): two games, each Worldwide → VS, find each other through the lobby,
   the host closes the room, both vote and enter the Wi-Fi VS race section 0x68 on the same course.
   What it took:
   - `runtime/src/hle/netplay_lobby.cpp`: a UDP lobby (its own thread, in the game started with
     `MKW100_NETPLAY_LOBBY_SERVE=PORT`; games find it at `MKW100_NETPLAY_LOBBY=HOST:PORT`, default
     127.0.0.1:7200). It groups searching games by room type (12 aids a group, the first member is
     the host, a quiet member is dropped after 10 s, a suspended group takes no one new), sends each
     member the group every second, and forwards the game's RACE packets aid to aid.
   - The stock `MainLoop` ran the room on its network task; that task ends at the login here, so a
     room pump runs its room branch once per frame on the game thread (`WfcFrame`): in state 5 with
     a room type (set by `StartSearchWW` etc.) it starts the lobby search and goes to state 6; in
     state 6 it handles the controller's action (+0xEC: 1 leave, 2 suspend, 3 resume), delivers
     received packets through `UserRecvCallback` (0x806585F4, a guest buffer from
     `Controller::Alloc`), fills the current `ControllerSub` from the group (what `UpdateSubsAndVR`
     read from DWC: counts, aid bitmaps, group id, own and host aid, players per console, suspended),
     then calls `CombineSplitSendPackets`, `TrySendNextRACEPacket` and `USERHandler::Update`.
     `DWC_SendUnreliable` (0x800E8654) sends through the lobby. A member that leaves gets the stock
     `ConnectionClosedCallback`'s steps (`ProcessPlayerDisconnect`, USER and RH1 resets).
   - The sub's first 8 bytes are the search's start time (OSGetTime): `RH1Handler::Update` has the
     host suspend matching (close the room) 40 s after it or at 6 players, and the globe search page
     moves on to the vote only once the sub says "suspended" (`GlobeSearch` 0x80609CF8, with
     `USERHandler` 0x80662C88 ready). Without the time the room never closed.
   - Worldwide shows the character (0x6B), kart (0x6C) and drift (0x6D) pages while it searches;
     the test taps A on them (`WfcTestPad`, pad.cpp).
   Still open: the race itself. Section 0x68's stock race (its RACE packets through the lobby) runs
   about 30 s, then the game logs out to the disconnect page; step 4 replaces it with the lockstep
   race anyway. The bot as a play-test partner; Regional and battle are the same path, untested.
3. **Vote**: the stock vote page; the room collects every member's course and picks one the stock way
   (a random vote wins), then starts the race.
4. **The race**: section 0x68 is the stock online race (RKNet race packets, 12 players). MKW100 starts
   its lockstep local VS race instead, then comes back to the vote section, keeping the points: a GP
   of N races, the totals on the results pages.
   Headless done (04.12.2026): two games search, vote, race 24 racers in lockstep (the relay's
   checks agree), come back to the vote, vote again and race again, the points adding up over a GP of
   4 races (`Netplay::kWfcGpRaces`). What it took:
   - The race room: once the lobby's room closes, its host opens the in-game room's relay
     (`Netplay::WfcRoomHost`, UDP `MKW100_NETPLAY_ROOM_PORT`, default 7110) and the others join it
     (`WfcRoomJoin`) at the host address and room port the lobby's Group carries (the host's Search
     sends its room port). Each joins with the racer it picked before the search (SELECTHandler's
     send packet, +28 character / +29 vehicle).
   - The start: in the vote section the host waits for the vote's course (SELECTHandler +60, s8,
     -1 until decided; a course left from the last vote is skipped until it was -1 once) and for
     every lobby member in the race room, then `WfcRoomStart(course, kWorldwideRacers = 24)`. Every
     game starts the race from the vote section (`NetplayInMainMenu` is the settled vote section
     for this room), cutting the vote's roulette short; a later SetNextSection(0x68) from the vote
     pages goes to the room's race section instead (`RouteSection`). After the race the results
     time out after 15 s and the game goes back to section 0x58 instead of the main menu.
   - Points: `BootRace::SetSeriesRace` before each room race: race 1 of a GP clears every racer's
     totals (menu scenario player +0xD8 / +0xDA) and the race number (+0xB6C); a later race calls
     `RacedataScenario::AdvanceRace` (0x8052E770, local_vs.cpp wraps it past 12) and sets the race
     number, which the game resets after a race that did not end through its own "next race" page.
   - The headless test drives the races with `--race-auto` (the scripted driver; it taps nothing
     outside a race while `MKW100_NETPLAY_WFC_TEST` drives the pages).
   Still open: the GP's end (an overall standings page after race 4), VR (shown, not kept), and
   other PCs: the lobby gives the host's address as it sees it, so a host on the lobby's own PC
   shows as 127.0.0.1.
   Later (05.12.2026): Worldwide scores VR (kept in the license); every Worldwide race is a series'
   first, so no points or grid carry over. Newcomers between races (wfc28-late: a third game
   searching during race 1 raced races 2-4 with the same results on all three games): while a room
   race runs the host reopens the lobby's room (only the host's Suspend counts, repeated with its
   pings); a newcomer waits on its search page, and when the race is over the host closes the room
   again, so the newcomer goes to the vote with everyone and joins the race room, whose relay holds
   its Join until the room reopens. Field items' redo rolls (item_limits.cpp) restart from their
   seed at every race: carried over, they parted a newcomer's race from the others' (wfc26-late).
   Watching the race while waiting: since 16.12.2026 (below, "Watching a race"). Not yet: friend rooms' GPs
   for newcomers (they need the host's series in the Start).
   Past 12 players (05.12.2026): the stock pages have room for 12 aids and 12 players, so a lobby
   group (up to `NetplayLobby::kMaxGroupPlayers` = 24 players in up to 100 games) shows each game
   its own view of at most 12 players: itself, the host, then the earliest others. Each view has
   its own aids, which stay put while the member is in the group. The lobby passes a room packet
   only to a member that sees its sender. What a sender sends the host (the host: its first other
   member) is copied to the members that see the sender but whom the sender doesn't see, so
   everyone hears the host and the votes. The Group also carries the whole group's players and
   games (lobby version 2): the host keeps the room open for newcomers while it has fewer than 24
   players, and its start waits until that many players are in the race room. The stock pages
   list only the view. `MKW100_NETPLAY_LOBBY_VIEW=N` (on the lobby's game) makes views smaller for
   tests. `netplay_hub.py --lobby HOST:PORT --players N` is a cheap test member: N fake players that
   count in the group's totals and join the race room, but are in no game's view. Tests:
   wfc29-view / wfc30-view (3 games with views of 2, so the third game is outside the others'
   views): races 1-3 agree on all three. wfc29-hub (2 games plus 11 fake players: 13 humans and
   11 CPUs) raced in lockstep, then crashed the host at the race end. AutoCameraMoverRace, the
   auto camera once the camera's racer has finished, keeps 12 per-kart entries on a type-4 course
   camera but walks every kart, and karts past 12 wrote past its object. The crash dump showed
   kart 16's weight (0.027) as the current action of the camera's action machine, the next heap
   block (`race_camera.cpp` leaves those karts out). The bug was there for every race past 12
   racers, but only on a type-4 course camera, and only when the heap's leftovers in the
   never-initialized timers were nonzero, so a headless test rarely meets it. wfc30-hub with the
   fix: 4 races, 13 humans, the relay's checks agree. wfc30-view: races 1-3 agree.
   Regressions: wfcreg-a `e3cd9bc633793b17`, the room of 3 games the same on all three, cd
   `18cd88d952fb4da2`, lobby `2652a4555bd5254b`.
   A server anyone can reach (06.12.2026; netplay-server.md): the lobby now runs every group's
   race room too. The room is a relay (`NetplayRelay::OpenRoom`) on a port of the lobby's own
   address, from a range (7110-7125 by default). The host's game no longer runs a relay: it joins
   the lobby's room for slot 0 (`g_netplayRelayElsewhere`, `WfcRoomJoin(address, player, host)`)
   and starts the races from there. Every game sends only to the lobby's PC or server, so no
   player needs a reachable port, and the old "the host shows as 127.0.0.1" problem is gone. The
   Group carries the room's port with address 0, meaning "at the lobby's address". When the host
   leaves the room (Leave, or quiet for 30 s outside a race), the room closes. The lobby opens a
   new one on the next port, and the games rejoin when they see the port change. Lobby protocol 3:
   Search also sends the pack's name hash, and the lobby groups games by mode, build and pack
   (another build gets a group of its own instead of a refusal). `runtime/netplay-server` is the
   lobby alone (lobby and relay sources, plus a logging stand-in), for Linux or Windows. Tests:
   - A server smoke test, without games: room handout, slot 0 kept for the host, another pack
     refused by the room but given its own group, the host's Leave closing the room, and a new
     room on the next port.
   - wfc32-srv: the server as its own process, 2 games plus 11 fake players. 13 humans raced in
     lockstep through the server's room, and every relay check agreed.
   - wfc32-view: the server, 3 games with views of 2. Races 1-3 agree on all three.
   - wfc31-srv / wfc31-view: the lobby in a game, as before. 13 humans, and races 1-3 agree on
     all three games.
   Regressions unchanged.
   Hosting (user, 06.12.2026): on the host's own PC. `Host-OnlineServer.cmd` builds and runs the
   server and shows the router and firewall steps (UDP 7200 and 7110-7125). `Play-Online.cmd`
   starts the game with the online pages and the server's address, which it remembers. Not tested
   across the internet yet: that needs a player on another network, with the same version.
   Play-tests on one PC (`play-netplay-menu.ps1`):
   - `-Bot worldwide-late`: two bots race first, and the script beeps when to search, to join
     between races.
   - `-FakePlayers N`: hub players join once the window searches, for more than 12 humans.
   - `-Lobby HOST:PORT`: every game uses a separate server. The bot then waits on a private lobby
     port for the script's trigger, which the script sends once the window searches.
   With a bot, the script stops the bots and hub when the windows close.
5. **Friends** (plan, 06.12.2026; user: friend rooms next, OpenHost). The game's own friend pages
   stay (all named in the map: `FriendList` 0x805D1E84, `Pages::FriendList`, `Pages::FriendInfo`
   with `OnJoinButtonClick` 0x805D6678, `Pages::FriendRoom` 0x805D7F78 with Start, Messages and Add
   Friends, `FriendCodesController`, the licence's `RKSYS::LicenseFriends`); the network side under
   them (DWC friend status, `RKNet::Controller::JoinFriend` 0x806564A4, `StartRoom` 0x806567D8,
   `UpdateFriendsStatus` 0x80656B6C, `SetFriendsAddedBack` 0x80656CA0) talks to our server instead.
   - **Codes:** the stock friend code (`DWC::CreateFriendKey` from the licence's profile id). The
     login gives a licence without one a random profile id once, kept in its DWC user data like a
     real login, so its code never changes. A secret key per licence (UserData) goes with it; the
     server binds the id to the first key it sees, so nobody else can use that code on that server.
   - **Registering:** the stock "register friend code" page and checksum. OpenHost: a friend counts
     as added back at once (`SetFriendsAddedBack`); you only add the person you want to join, and
     nobody has to add you.
   - **Presence:** every few seconds a game sends the server its id and its friends' ids; the server
     answers each: offline, online, or in a friend room (open or closed, players). The friend list's
     stock status icons show it.
   - **Joining (OpenHost):** Friend list → friend → Join puts you in the room that friend is in,
     whoever hosts it. Past 12 players the room pages show views, as Worldwide does.
   - **The room:** Friends → open a room (you host) or join one. The stock friend room page lists the
     members; the host's Start leads to the mode (VS / Battle), the friend room vote (section 0x60)
     and the lockstep race in the server's race room. The host picks the racer count (2-100, or
     humans only) on the room page, with a control MKW100 adds there (the stock page has none);
     every game shows it.
   - **GP:** 4 races with points (each race's and the totals' results pages), the GP's overall
     standings after race 4, then back to the room. No VR, as in stock friend rooms. Newcomers join
     between races with the GP's points so far (the host's series goes in the Start).
   Order, each with a headless test (two games plus `netplay_hub.py` fakes past 12) and a play-test:
   F1 codes and registering; F2 presence on the friend list; F3 opening and joining a room, the room
   page's members (13+ players); F4 Start, vote, race, the racer count; F5 the GP (totals, GP end,
   newcomers). Then the internet test with a friend, which uses all of it.
   - **F1 done headless (06.12.2026, `netplay_wfc.cpp`):** at the faked login a licence without a
     profile id gets a random one (`DWCi_Acc_SetLoginIdToUserData`; a licence that never went
     online first gets its DWC user data from `RKNet::FriendMgr::CreateAccUserData`, as
     `ConnectToWFC` makes it). The stock connect page saves friend data right after the real login
     (0x80647130: DWC user data into the licence at +0x8FB8 when dirty, the roster at +0x8E50, then
     `RKSYSRequester::RequestSaveLicense`), before the faked one, so netplay does the same itself
     once the requester is free. `FriendMgr::ReadDataFromRKSYS` fills the manager when it is made,
     which a test booting straight to the menu does before the licence is there, so the login also
     takes the licence's profile id and roster when the manager has none. OpenHost: every code
     registered (a friend key, type 2) becomes that profile id (type 3) with the buddy bit, and the
     controller's added-back flag is set, so the friend counts as added back without adding you.
     Test f1-d (two runs on one save, `MKW100_NETPLAY_WFC_TEST_FRIEND=<profile id>` registers a code
     on run 1): run 1 "gets profile id 2020226050, friend code 3670-9244-6210", friend 0 added back,
     saved; run 2 the same id and code, "1 friend(s) in the roster 0:type 3 buddy id 123456789". The
     secret key per licence (server binding) waits for F2, where the server first sees ids. Not yet
     play-tested: registering a code on the stock page, the code shown on the friend list.
   - **F2 done headless (06.12.2026, `netplay_lobby.cpp`, `netplay_wfc.cpp`):** the stock friend
     list asks `RKNet::Controller::GetFriendSearchType` (0x80659FA4) for each friend, which reads
     the controller's `friends[i]` (+0x25EC, 12 bytes each): not added back (+9) or DWC status (+8)
     zero -> 1, offline; room status (+5) zero -> 2, online; 2-4 and 11-14 as they are (3 open
     friend room, 4 in one); 5 and 8 worldwide (5-10 by region). The stock MainLoop filled them from
     DWC's GameSpy status (`UpdateStatusDatas` 0x8065A0B4, through `DWC::GetFriendStatusData`
     0x800CE190); our login replaces that loop, so they stayed offline. Now, every 2 s while logged
     in, the game sends the lobby a Presence (lobby kind 8): its profile id, its key, its status (2
     online, 5 Worldwide, 8 battle; friend rooms come with F3), its room's players, and the
     roster's profile ids; the lobby answers Friends (kind 9) with each friend's status, and the
     game writes them into `friends[i]` (status, players, race, room id; DWC status 1 when online).
     A friend's worldwide status shows as online for now: Join there needs F3. A friend whose
     Presence is 10 s old is offline.
     - **Code binding:** the key is a hash of the licence's DWC login ids (its random user id with
       the profile id), which no other licence has and the game never shows (a friend code is the
       profile id's alone). The lobby binds each profile id to the first key it sees; Presence with
       that id and another key gets Friends with the "taken" flag and nothing else, so nobody can
       pose as a friend whose code they know. `mkw100-server --friends FILE` keeps the bindings
       across restarts (`host-online-server.ps1` uses `build-server/logs/mkw100-friends.txt`), as
       does `MKW100_NETPLAY_FRIEND_KEYS=FILE` for a lobby a game serves; without one they last until
       the lobby stops. (F2 kept the lobby's version at 3; F3 moved it to 4, see below.)
     - **Fake friends:** `scripts/mkw100/netplay_friend.py --lobby HOST:PORT --pid N [--status S
       --players P --room R --friend PID ...]` acts as a game logged in with profile id N (it prints
       N's friend code), and prints what the lobby says about its friends.
     - **Tests:** f2-b (the f1-d save, profile 2020226050 with friend 123456789, the game serving the
       lobby; fakes): friend 0 offline (search type 1) -> fake A online in an open room with 4
       players -> "status 3, friend list search type 3"; A saw the game online (status 2 in the
       menu, 5 with 1 player once it searched Worldwide); fakes B and C with the game's and A's
       profile ids and other keys were refused (taken); A gone -> offline after 10 s; A back with
       status 2 -> search type 2. The game's key was the same in f2-a and f2-b. The standalone
       server loaded a binding from its `--friends` file and refused another key for it after the
       restart. Not yet play-tested: the stock friend list's icons for an online friend.
   - **F3 done headless (06.12.2026, `netplay_lobby.cpp`, `netplay_wfc.cpp`):** Friends → Create
     Room opens a friend room and a friend joins it from the friend list, through the lobby.
     - **Stock flow:** WFC menu → Friends (`WFCFriendsMenu`, page 0x8D) → Create Room (needs at least
       one friend in the licence's friend list, else message page 0x4D) or Friend Roster (page 0x96)
       → a friend → `FriendInfo` (page 0x97), whose Join works only while the friend's status is 3
       (an open friend room) → `FriendRoomWaiting` (page 0x9B) calls `RKNet::Controller::StartRoom`
       (room type 5) or `JoinRoom` (0x80656704, room type 6, the friend's index at the sub's +0x1C)
       → the friend room pages (0x9C manager, 0x9D room).
     - **Lobby (version 4):** the Search body (48 bytes) carries a group id. Mode 5 (friend host)
       always makes a new group with a random id (`0x40000000 | random`); mode 6 (friend join)
       joins the group with that id. The lobby answers Refuse (kind 7) when that room doesn't
       exist, is another build or pack, takes no newcomers, or is full (friend rooms hold up to
       `kMaxFriendPlayers` = 100 players). The game then sets connection state 5 and a light error
       (`Controller::SetError` type 3), and the stock page goes back with message page 0x4D.
     - **Presence:** a game in a friend room sends status 3 (host) or 4 (member) with the group id
       as its room, so a friend's Join knows which room to ask for (OpenHost: join whoever's room
       your friend is in).
     - **The friend's Mii:** the stock friend pages show a friend (and allow Join) only once its data
       came: flag 2 of the friend's entry is "pending" until `FriendReceiver` downloads the Mii from
       Nintendo's server (`ServerMgr` 0x806742D4), whose failure disconnected the game (state 7).
       That download is skipped now; instead each Presence carries the licence's own Mii (76-byte
       RFL store data, from its Mii id via `Mii::ComputeRFLStoreData` 0x8052758C) and which
       friends' Miis are still missing, and the lobby sends those (FriendMii, kind 10). The game
       puts them in with `Friend::SetData` (0x80519980, clears flag 2) and
       `FriendList::UpdateStatuses`. They are not saved yet (they come again at each login).
     - **Test registering:** `MKW100_NETPLAY_WFC_TEST_FRIEND=<profile id>` now registers the code as
       the stock Register page does, in the licence's friend list (`FriendList::AddFriend`
       0x805D255C) and DWC's roster at the same index, so the friend pages count it.
       `MKW100_NETPLAY_WFC_TEST_FRIENDS=host|join` presses Friends → Create Room, or Friends →
       Friend Roster → the friend once its status is 3 → Join.
     - **Past 12:** `netplay_hub.py --friend-room ID` puts fake players into a friend room. The room
       page's own count (`FriendRoomManager` +0x2AE8) shows the games in its view (12 at most), as
       Worldwide does; the lobby's totals have everyone. `netplay_friend.py --borrow-mii PID` gives a
       fake friend a game's Mii, so the game's friend list shows it and allows Join.
     - **Tests:** f3-d: the host (fresh save, friend 123456789 registered) "joins group 1321141860
       (friend room)" → page 0x9D; the joiner (the host's code registered) got the host's Mii
       through the lobby, saw status 3, pressed Join, "joining friend 0's room 1321141860", aid 1
       of 2 → page 0x9D. f3-e: the same with 11 hub fakes: 13 players in 3 games in the lobby's
       group; the host's room page counts 1, then 2 (the joiner) players; a hub asking for room
       12345 was refused ("no such room"), and one with 99 players for the real room ("it is
       full"). f3-r1 (the standalone server as the lobby): a fake friend says it hosts room 12345
       and lends the game's Mii; the game's Join was refused, back to state 5 and message page
       0x4D, no disconnect. Not yet: the room page past 12 (it shows 12 at most), the host's Start
       (F4), saving received Miis.
   - **F4 done headless (07.12.2026, `netplay_wfc.cpp`, `netplay.cpp`):** the host's Start, the
     vote and the lockstep race in friend rooms, with the host's racer count.
     - **Start (stock):** `Pages::FriendRoom::OnStartButtonClick` (0x805D906C) opens the messages
       page (0x9E) in its mode list; `FriendRoomMessages::OnModeButtonClick` (0x805DCD78) sends a
       ROOM packet "start" (event 1, the mode: 0 VS, 1 team VS, 2 balloon, 3 coin, and a sequence
       number) through `RKNet::ROOMHandler::SetToSend` (0x8065AE70). ROOM packets go through the
       lobby like every room packet, so every game in the room gets it and the stock pages take
       them to the friend room's VS vote (section 0x60); the stock host also closes matching then
       (action 2), so the lobby's room closes and the games join its race room, as in Worldwide.
     - **Race:** in section 0x60 the host waits for the vote's course and for every player of the
       lobby's room in the race room, then starts the race; the vote's way to the stock friend
       race (section 0x70) is held and the lockstep race goes instead (`netplay.cpp` knows the room
       is a friend room from `WfcRoomJoin`: its vote and race sections, and no VR, as stock friend
       rooms have none). After the race every game goes back to the vote (0x60), and the next race
       starts the same way; the host reopens the room during races for newcomers (up to 100
       players), who join at the next vote. A friend room keeps status 3 while racing, so friends
       can still Join.
     - **Racer count:** the host's own Racers setting (the VS rules page's Racers row, or F10 >
       Race), 2-100 and never fewer than the room's players; CPUs fill the rest. Every game
       races with the count in the host's start. A control on the room page itself (the plan) is
       not there yet.
     - **Tests:** `MKW100_NETPLAY_WFC_TEST_FRIENDS=host` now also starts the room (VS) once the
       lobby's room has `MKW100_NETPLAY_WFC_TEST_START_PLAYERS` players (default 2), the way the
       mode button does. f4-a (before the race change): Start → both games through the vote in
       section 0x60, then the stock race 0x70. f4-b (host Racers 16): 2 races of 16 racers (2
       humans), "2 races agree" at every check to frame 8400, back to the vote after each. f4-c
       (host Racers 24, 11 hub fakes): 13 humans, the joiner at slot 12, 24 racers, 2 races, the
       races agree at every check.
     - **Not yet:** friend battles (balloon, coin: their own vote and race sections, as Worldwide
       battle), team VS, the racer count control on the room page, the GP (F5). (All done
       since: below.)
   - **F5 done headless (07.12.2026, `netplay_wfc.cpp`, `netplay.cpp`, `boot_race.cpp`,
     `netplay_relay.cpp`):** a friend room races GPs: 4 races (`kWfcGpRaces`) whose points add up,
     then the room page; the host's Start there begins the next GP. (This replaces F4's endless
     vote after vote.)
     - **Points:** the netplay series (`BootRace::SetSeriesRace`, already there for menu rooms):
       race 0 clears every racer's points, a later race carries each racer's total and its place
       in the last race (the next grid) into the menu scenario, so every results page shows the
       race's points and the totals. Worldwide stays every race on its own (VR).
       The place goes into +0xE2 (the last race's place) as well as +0xE1 (the start place): past
       12 `RaceConfig::Scenario::initRace` copies +0xE2 over +0xE1 (player_slots.cpp). Play-test
       18.12.2026: a newcomer who watched race 1 of 100 racers had nothing there, raced race 2 with
       every start rank 0 (Raceinfo's ctor writes one entry before its position table: the heap
       broke) and stopped with "racer 0 has rank 0 of 100"; headless watch100-a the same (f3
       -LateJoin -LatePattern 'race 1 starts from the menu' -Racers 100, 40 s races). watch100-c:
       the newcomer raced race 2 with the racers' grid (same grid hash), 3 races agree, a GP of 2
       (`-GpRaces 2`) over after race 2 on every game, races 3-4 the next GP.
     - **GP length (18.12.2026, user: "a setting to choose how many races"):** the host's
       `[netplay] gp_races` (1-32, default 4; F10 > Online > Advanced "Grand Prix races in a friend room"; the host's
       room page help bar shows "GP: N races"). Each GP takes the setting at its first race;
       the host's Start sends it with every race of the GP (`netplay:gp_races=N`), so every game,
       a newcomer's too, ends the GP after the same race (`Netplay::GpRaces`). A host without the
       line sends none: its games' 4.
     - **Start (protocol):** `StartBody` gets `seriesRace` (1 + the race's index in its GP, 0 not a
       series) and `seriesLength`: from a GP's second race the host's game sends the series so far
       after its text (per racer the total, u16, and the last place, u8); the relay puts it after
       the VRs. Every game takes the index and the points from the Start, so a newcomer between
       races has the same points and grid as everyone (lockstep needs that: wfc25-late crashed
       on a grid of its own). The protocol version stays 5 (the lobby already keeps builds apart).
     - **Newcomers mid-GP:** the host keeps the room open during races (and on the room page
       between GPs); a newcomer waits on the room page. The host's Start went long ago, so when the
       room closes for the next vote the newcomer's page gets it as if from the host (the ROOM
       packet "start" in `ROOMHandler`'s received packet of the host's aid, +0x38 + aid * 4) and
       takes its own way to the vote; changing the section straight to the vote crashed in the
       vote's driver models (f5-b). The host puts newcomers in after the last race's humans with
       no points and the grid places of the CPUs that drop out (the racer count stays); without
       that a newcomer took over a CPU's points (f5-c).
     - **GP end:** after race 4 every game goes to section 0x56 (the online pages from a friend
       room's race: the room page) instead of the vote. There the stock host's Start closes
       matching; the room was open for newcomers, so that close went unanswered and the page left
       the room (f5-a); now the host's Start on the room page always closes it.
     - **Tests:** f5-a (2 games, 12 racers, 1 lap): a GP of 4 races, the same points on both, the
       room page, the second Start (the room-page close bug). f5-b (13 humans with 11 hub fakes,
       24 racers): 2 whole GPs, the second from the room page, the joiner at slot 12, the same
       points on both; its late joiner crashed (the direct section change). f5-c (12 racers): the
       late joiner joined during race 2, got the Start, raced races 3 and 4 as slot 2 with the
       host's points, "3 races agree", and the next GP; but the late joiner had CPU racer 2's 13
       points. f5-e (after the newcomer fix): "GP: 1 newcomer(s) after the last race's 2 humans
       start with no points", race 3 points racer 2 = 0 on both, races 3 and 4 agree, race 5 a new
       GP from 0. (f5-d's harness read the host's profile line while it was still being written,
       so the joiner registered profile 0: the harness now waits for ", friend code".)
       `f3.ps1 -LateJoin` starts a third game during GP race 2. Regressions on the same build:
       f1 code and friend kept, a `e3cd9bc633793b17`, room3 the same 2 races on all 3 games,
       f5-ww Worldwide 2 races of 24, agree.
     - **Not yet:** a GP awards page (the race 4 totals page is the standings). Friend battles: below.
   - **A human leaving mid-GP (07.12.2026, `netplay_relay.cpp`):** at each Start the slots close up
     (whoever left made a gap), so the host's series, in the last race's slots, no longer matched:
     the human after a leaver took the leaver's points (and a newcomer a CPU's, which F5 fixed in the
     host's game). The relay is the one that knows who raced where, so it now moves the points:
     each client keeps its first slot of the last race (`raceSlot`), and `RemapSeries` gives every
     human of this race its own entry, a newcomer none (from a grid place nobody holds), and a human
     who left goes on as a CPU right after the humans with its points and place; the last CPUs drop
     out (the racer count stays). Every game, the host too, takes the points from the relay's Start.
     F5's newcomer step in `netplay.cpp` went into this. Test switch:
     `MKW100_NETPLAY_WFC_TEST_LEAVE_AFTER=N[:SLOT]` makes a joiner (the one at SLOT) send Leave and
     close after room race N (`f3.ps1 -Third -LeaveAfter 1:1` starts 3 games and gives it to both
     joiners).
     - **Tests:** f6-a: the leaver was the last human (slot 2), nothing to move. f6-b: slot 1 left
       after race 1; race 2's points racer 0 2, racer 1 0 (the old slot 2, its own 0, not the
       leaver's 1), racer 2 1 (the leaver's, now a CPU), agree on both games (the switch then
       also fired for the new slot 1 after race 2: now only after race N exactly). f6-c: slot 1
       left after race 1 (totals racer 1 1, racer 2 2); races 2-4 with racer 1 2 (its own) and
       racer 2 1 (the leaver's CPU), the same points on both games, agree. f6-late (F5's late
       joiner, now through the relay): "1 newcomer(s) start with none", race 3 racer 2 = 0.
       f6-ww: Worldwide 2 races, agree. f1 code and friend kept; a `e3cd9bc633793b17`; room3 the
       same 2 races on all 3 games.
   - **Friend battles (07.12.2026, `netplay_wfc.cpp`, `netplay.cpp`, `boot_race.cpp`):** the host's
     Start, then Balloon or Coin, takes the room through that mode's vote and into the room's lockstep
     race as a battle on the voted arena (red and blue teams, as every MKW100 battle), in GPs of 4
     rounds whose points add up, then the room page, as VS.
     - **Sections:** the stock friend room has a vote section and a race section per mode: 0x60 +
       mode and 0x70 + mode (0 VS, 1 team VS, 2 balloon, 3 coin; f7-balloon: 0x62). The room's mode
       (`Netplay::SetWfcFriendMode`) is the vote section each game reaches, and from the Start's own
       race settings (`--race-battle[=coin]`) for a newcomer, which never saw the Start button (its
       page gets the Start packet with the mode it knows, VS the first time; the race itself is the
       host's). The host's `WfcRoomStart` gets the battle type (`PanelRace::battle`).
     - **Results:** a battle's results page leaves for section 0x4C (VS's: 0x4B), which the room took
       for Quit and left (f7-balloon). The menus' battle set ends once a team's wins (menu global
       context +0x68 red, +0x6C blue) reach +0x64, then the results leave for 0x38 (f7-balloon2: 2
       wins, round 2); a friend room battle now asks for 4 wins (the GP's rounds) and a new GP starts
       with none, so no set ends before the GP; 0x38 after round 4 counts as the GP's end.
     - **Tests:** f7-balloon3 (2 games, 12 racers): a whole balloon GP (arenas 0x23, 0x26, 0x26,
       0x20; team wins red 1 blue 2 by round 4), the same totals on both games, the room page, the
       next GP from round 1; 46 checks agree. f7-coin: 2 coin battles agree; after round 1 racer 2's
       total was 13 on the host, 10 on the joiner: the battle ends on the same frame on both
       ("every racer but one finished", frame 11031), so the difference comes after it, on the results
       pages; from round 2 every game races with the host's points (both 13), so only a last round's
       own totals page can show other numbers. f7-vs: VS friend GP unchanged. f1 code and friend
       kept (the first try crashed at startup in func_800060A4, before any online code; rerun
       passed); a `e3cd9bc633793b17`; room3 the same 2 races on all 3 games.
     - **Not yet:** a coin battle's last totals page from the host's numbers. (08.12.2026: the
       different totals were a desync in the race, now fixed: "Coin battles in sync" below.)
   - **Friend team VS (07.12.2026):** the host's Start, then Team VS, goes through its vote (section
     0x61) into the room's lockstep race in the game's own red/blue team mode (`--race-teams`, section
     0x24 with its team standings page), GPs of 4 as VS. The results' "next" is VS's 0x4B, the GP's
     end too. A newcomer learns the mode from the Start's `--race-teams`. Teams: slot order, every
     other racer red (BootRace, as offline team VS).
     - **Tests:** f8-team (2 games, 12 racers, 1 lap): vote 0x61, section 0x24, 3 races, the same
       totals on both. f8-team3: a whole GP (totals racer 2 10, 22, 34, 49 on both), the room page,
       the next GP from 0; 22 checks agree. (f8-team2 never raced: the harness read a stale `$Matches`
       for the host's profile, so the joiner had a path for a friend code; it uses `[regex]::Match`
       now.) f1 code and friend kept; a `e3cd9bc633793b17`; room3 the same 2 races on all 3 games.
   - **The host's racer count on the room page (07.12.2026, `netplay_wfc.cpp`, `input/pad.cpp`):**
     the friend room page (page 0x9D) has a help bar at the bottom (CtrlMenuInstructionText at
     page+0xC40, `SetMessage` 0x807E9A38, filled with BMG 4370/4372/4374/4375 as its buttons are
     selected). For the room's host it shows "Racers: N  (L / R)" instead (a
     `CustomMessages::LabelBmg` label, slot 31, in BMG 4372's font), and the L/R shoulder buttons
     change N (D-pad Left/Right until 09.12, which the play-test found clashes with moving through
     the page's buttons)
     (held, it repeats after 18 frames, every 3) from the room's players (at least 2) to 100:
     `LocalVs::SetDesiredCount`, the setting the VS rules page's Racers row and F10 > Race edit,
     which the host's Start takes (`FriendRoomRacers`). Joiners keep the stock help text.
     - **Input:** in the online menus the section's controller holder for player 0
       (`GetControllerHolder(0)` 0x805EEE0C) is 0 (f9-c), and the input manager's first holder
       (0x809BD70C +4) showed no actions for a held Right (f9-f), so the page reads the D-pad from
       `pad.cpp`: every GameCube port's PADStatus after the bindings (so a PC controller too).
       A real Wii Remote's D-pad does not go through there.
     - **Test switch:** `MKW100_NETPLAY_WFC_TEST_RACERS=N` (N presses of Right, -N of Left, 8 frames
       down and 8 up, before the test's Start; `f3.ps1 -TestRacers N`).
     - **Tests:** f9-g (2 games, 12 racers, 1 lap, 4 Right presses): the help bar 12, then 13, 14,
       15, 16; "starting race 1: course 0x13, 16 racers (2 humans)" and 16 racers on both games, 4
       checks agree. (f9-d crashed at startup in func_800060A4 again, before any online code; the
       rerun passed.) f1 code and friend kept (`FD03C7660ED2FD2C` after both runs); a
       `e3cd9bc633793b17`; room3 the same 2 races on all 3 games.
   - **Coin battles in sync (08.12.2026, `netplay.cpp`):** f7-coin's different totals were a desync:
     its relay logged "DESYNC" at race frame 3840 (and 3720 in round 2), missed then because the
     friend GP went on. Its inputs were the same on both games to the race's end (coin-a's input
     trace); with every game showing racer 0 (test switch `MKW100_NETPLAY_TEST_HOST_VIEW=1`) the
     battle stayed in sync (coin-b), with each game showing its own racer it desynced at the same
     frame every run (coin-c, 4920). Two things in the race read what this game's screen shows:
     - **Driver animations drew from the race's shared Random.** `DriverController::Update`
       (0x807CB360, the call returning to 0x807CB888) and the controller code at 0x807C6A44 (returning
       to 0x807C6BB0) pick animations with `Random::NextLimited` on the Raceinfo random, the one the
       coin manager's coin spawns draw from too; their draws differ per view (coin-d: the joiner made
       one more at frame 1158), so every later coin spawn moved on one game. In netplay races those
       two calls get a generator of the game's own (`NetplayPresentationDraw`).
     - **A coin respawns only out of every screen's view.** The coin manager (0x80881994) asks the
       coin for its ClipInfo (`Object::GetClipInfo` 0x8067DA54, returning to 0x80881E5C) and respawns it
       only when all four per-screen bytes at +0x20 say clipped: the renderer's culling for this
       game's camera (coin-h: the coin manager's object was the same on both games through frame 5390,
       not at 5391; coin-i: the same pickups on both). In netplay races that spot counts as out of
       view: coins respawn on their timer alone.
     - **The desync check is blind in battles:** it hashes place, lap, completion and state flags,
       and a battle has no completion, so karts can be apart until a score changes. The race trace
       (`MKW100_TEST_TRACE_EVERY`) now prints the battle score and each kart's x/z bits.
     - **More objects read their ClipInfo the same way** (59 functions: item box lines, cannons,
       Poihana, falling objects, ...; most for effects). The sweep (below) found one more that
       changes the race: the object class with vtable 0x808DC774 on coin arena 0x22. Its Calc
       (0x8087A718, calls returning to 0x8087AD84 / 0x8087ADAC) takes a branch for each part the
       screen of a given index sees, and the part's state function (0x80875D70, returning to
       0x80875DD8) does extra work only when some screen sees it. sw-coin0x22: a CPU racer's coin
       pickup came one race frame apart on the two games (frame 2253, the same kart positions),
       and the relay's check differed from frame 2520. With every caller forced it stayed in sync;
       forcing either call site alone did too. Those calls now count as out of view in netplay as
       well (`NetplayClipForced`).
     - **The sweep (08.12.2026):** every course (0x00-0x1F, VS, 1 lap) and every arena (0x20-0x29,
       balloon and coin, 7200 race frames) through the relay, 12 racers, each game showing its own
       racer, the race trace every 30 frames compared too (scratchpad `sweep.ps1`). Everything kept
       the same race but sw-coin0x22; after the fix all 10 coin arenas, balloon on 0x22 and VS on
       0x08 / 0x1C again "SAME RACE" with identical traces; a `e3cd9bc633793b17`, room3 the same 2
       races on all 3 games. Scripted drivers don't go everywhere a player does, so a course can
       still hide one: test switch `MKW100_NETPLAY_TEST_CLIP=log` logs each caller once, `all`
       forces every one, `LR,LR` (hex) forces those, for bisecting the next one.
     - **Diagnostics added:** `MKW100_NETPLAY_TEST_RNG_LOG=FROM:TO` (every `Random::Next` /
       `NextLimited` with caller and result; scratchpad `rngdiff.py` finds the first shared draw that
       differs), `MKW100_NETPLAY_TEST_DUMP=GLOBAL:SIZE:FROM:TO` (an object's changed 64-byte blocks per
       frame), `MKW100_NETPLAY_TEST_HOST_VIEW=1`.
     - **Tests:** coin-j (arena 0x20) and coin-k (0x24), 2 games through the relay, whole battles:
       "SAME RACE", every check agrees, coin-j's trace (scores and kart positions every 30 frames)
       identical on both. f10-coin (friend room coin GP, 2 rounds): the same totals on both games after
       each round, no desync. f1 code and friend kept (`73A87230706C7BEF` after both runs); a
       `e3cd9bc633793b17` unchanged; room3 the same 2 races on all 3 games.
   - **The room page past 12 (08.12.2026, `netplay_wfc.cpp`):** the page's roster has 12 places (this
     game's view of the room, `netplay_lobby.cpp`), so a room of more players also shows its whole count
     in the help bar, for every game: the host's "Players: 37   Racers: 40  (L / R)", a joiner's
     "Players: 37  (12 on this page)"; up to 12 players the host's shows the racers alone and a
     joiner's the stock help (`RoomHelpText`, refreshed from the page's AfterControlUpdate when it
     changes). f10-room2 (11 hub fakes + 2 games, the host waiting for 13 with `-StartPlayers 13`):
     the host's help bar "Racers: 16", then "Players: 13   Racers: 16" when the joiner came; the
     joiner's "Players: 13  (12 on this page)"; 2 races of 16 racers (13 humans, the joiner at slot
     12), 4 checks agree. f1 kept (`CCDAFE0A0939547E` after both runs); a `e3cd9bc633793b17`; room3
     the same 2 races on all 3 games.
   - **A second row of Mii bubbles (09.12.2026, `netplay_wfc.cpp`, `netplay_lobby.cpp`):** the friend
     room's bubbles (Pages::FriendRoomManager, page 0x9C) are one row of up to 12 players, but the page
     has 24 bubbles: a player and a guest for each console (index aid * 2 + guest), and online games
     never have guests. The lobby now sends each game, with every Group, an Others message: the
     members past its view (up to 12), each one's VR and Mii (its game's, from its Presence, which
     goes on the same socket as its Search; a puppet's is the template's). The game shows them in
     the guest bubbles (MiiGroup::LoadMii 0x805FA610, or a default Mii; FriendMatchingPlayer::Join
     0x805D987C, SetTarget 0x805D9994, Leave 0x805D99F8) as a second row at y 80 below the first
     (y 140; a hook on the bubble's OnUpdate 0x805D9700 keeps it there). Visible fakes now go up to
     24, so one PC can fill both rows. Test bub-b (f3.ps1 -Fakes 22 -Show, 24 players): the host's
     page 12 + a second row of 12, the joiner's 2 + 12; the race of 100 agrees. Headless only; how
     the second row looks is still to be play-tested.
   - **Past 24, the second row takes turns (17.12.2026, `netplay_wfc.cpp`, `netplay_lobby.cpp`):**
     Others hold 12, so players 25-100 had no bubble. Every 3 s the row now shows the next 12 of the
     players past this game's view, then the first 12 again; each turn's bubbles join again (their
     join animation). Half a second before a turn the game asks the lobby for those 12 (OthersAsk,
     a byte: the first index), and the lobby answers with an OthersPage (an Others body whose pad
     bytes are the first index and the count past the view). An older lobby ignores the question,
     and the row keeps the first 12. The joiner's help bar now reads "Players: 42" (the "12 on
     this page" no longer held). Test room40-b (f3: 2 games, 40 fakes `--show`): the joiner (2 in
     its view) turns through 13-24, 25-36, 37-40 of 40, the host (12 in its view) through 13-24,
     25-30 of 30. Headless only.
   - **Players past 12 on the globe and the VR page (09.12.2026, `netplay_wfc.cpp`):** the Worldwide
     globe (Pages::GlobeSearch 0x8F: 12 RandomMatchingPlayer bubbles on a circle) and the VR page
     (page 0x91: 12 rows) have no room for more, so the players past 12 (the same Others message)
     take turns: every 3 s the showing bubbles / filled rows switch to the next of the others and
     then back to their own players. Their Miis go into a MiiGroup of 12 of their own, made in the
     pages' OnInit (SELECTStageMgr 0x8064FCFC, GlobeSearch 0x80608268) from the current heap, as
     the pages make theirs (made later, the heap panics: "DAME DAME", eggExpHeap.cpp:174, test
     others-ww-a). A bubble points at it (+0x1A8 group, +0x1AC index, then SetMii 0x80607B58) and
     gets its own back before the page goes. A row is filled as FillVRControl fills it: Mii face
     (SetMiiPane 0x8063E3DC on chara_icon / chara_icon_sha), name (BMG 9501 with the Mii), VR; its
     own player comes back through FillVRControl. Test others-ww-c (f3.ps1 -Worldwide -Fakes 22
     -Show): the host's 12 bubbles and 12 rows show players 1-12 past 12, the joiner's 2 rows show
     1-2, 3-4, ... 9-10; the races agree. Play-test (09.12.2026): every Mii looked the same and each
     turn played the bubbles' appearing sound again. Now a fake player past 12 shows one of the
     game's 6 default Miis (Others entry +5, MiiGroup::LoadDefaultMii's index) instead of the
     template's, a bubble's Mii panes (chara, chara_light_01/02) are set without SetMii (it ends
     with UIControl::PlaySound), and a VR row goes back to its own player without FillVRControl
     (it plays the row's animations again, AnimationGroup::PlayAnimationAtFrame). Test others-ww-d.
     Second play-test: an other's Mii covered the player's own bubble, even before anyone was found.
     The turns now skip this game's own bubbles (the first GlobeSearch +0x18C, its local players)
     and VR rows (FillVRControl's isLocal). Test others-ww-e: the host turns 11 bubbles and rows,
     the joiner 1.
     **Votes past 24 (16.12.2026, `netplay_lobby.cpp`):** Others hold 12 (the pages' second row),
     so in a friend room past 24 (up to 100) the votes from player 25 on never reached the host: not
     counted, not waited for, never drawn. The lobby now sends, after the Others entries, the votes
     of the members past them (a count byte, then voted and course for each: an older game reads no
     further than its entries); `NetplayLobby::Beyond()`. They count on the vote page, the host's
     hold waits for them, and its draw takes them as it takes the Others'. Test puppets may now go
     past 24 (all a hub's players). Test beyond-a (f3: 2 games, 40 fakes `--show`, 48 racers):
     "42/42 voted (12/12 here, 12/12 past 12, 18/18 past 24)" on the host, the joiner 2 + 12 + 28;
     race 2's course came from player 14 past 12 (one past 24), 2 races of 42 humans agree.
     **Second ring / row and 24 rows (16.12.2026):** play-test: the turns were "messy". Now the
     pages get 12 more controls in their OnInit (Page::InitControlGroup 0x8060245C: the globe's 16
     and the VR page's 15 raised by 12; heap-allocated like the others' Mii group). Globe: 12 more
     RandomMatchingPlayer bubbles (constructor 0x80607158, Load 0x80607224) show the others on an
     outer ring (radius 192, between the first ring's bubbles: that ring is radius 140, 30 degrees
     apart, position +404/+408 written to the pane +392 at the end of the bubble's calc 0x806074C0)
     and, once the first row flies up (bubble state +396 2..4, row y 141, 68.4 apart), in a second
     row under it (y 77); they glide there (12% a frame), appear and go with animation group 4 (1
     appearing, 3 going) and the stock sound 58. VR page: 12 more rows (LayoutUIControl 0x8063D798,
     loaded as Pages::VR::OnInit 0x8064A58C loads its rows: variant "Member%02d", anims 0/1/1), and
     with players past 12 all 24 go in 3 columns of 8 at 0.66 size (x -172/0/172, y 140 down by
     26.4: the control's position +0x04 and +0x1C; hidden flag +0x80). The 3 s turns stay for more
     than 24. Tests globe2-a, vr24-a (f3 -Worldwide -Fakes 22 -Show): both games' outer ring, then
     the second row at y 77, 24 rows in 3 columns (row 13 at -172,34, row 24 at 172,-45), the race
     with 24 humans.
     **18.12.2026 (play-test of a friend room of 42):** the page showed 24, and the new rows were red
     with no "Race Rating". The new rows now take turns past 24 as the friend room's second row does
     (OthersTurns: every 3 s the next 12 from the lobby's OthersPage). Their colour: a row's three
     animation groups (68 bytes each from +152, the current animation at +56) are 0/1/1 for another
     game's player and 0/0/0 for this game's own; the new rows had 0/0/0 and now get 0/1/1. Test
     vr42-a/b (f3: 2 games, 40 fakes `--show`): the joiner's rows turn through 13-24, 25-36, 37-40 of
     40, the host's 13-24, 25-30 of 30.
     The retest (18.12) still showed them red: the colour is the stock FillVRControl's (0x8064AB08)
     team panes, not the animations. For each row it also sets the panes red_null / blue_null
     (LayoutUIControl::SetPaneVisible 0x8063E54C: red 1 blue 0 for team 0, red 0 blue 1 for team 1,
     both hidden without teams) and the label under the number, pts_2 / pts_sha_2
     (LayoutUIControl::SetMessage 0x8063DCBC: BMG 9700 "Race Rating", 9701 for a battle's). The new
     rows got neither (the layout's default shows red_null). Now each new row gets both hidden and
     the label of the page's own rows (their FillVRControl's type), with the page's pane name
     strings checked first. The globe's second row also waits for the page's own bubbles now
     (play-test: they showed on the character pages behind it, before the search). vr24-b (f3
     -Worldwide -Fakes 22 -Show): the new bubbles show with page 0x8F, not on 0x6B-0x6D; both
     games' new rows get the label 9700; 2 races of 24 humans.
   - **The vote page past 12 (10.12.2026, `netplay_wfc.cpp`, `netplay_lobby.cpp`, `netplay.cpp`):**
     play-test 09.12: "1/12, then 12 voters" in a room of 24; players past the host's view voted
     for nothing. Each game now sends its course vote (SELECTHandler +30; 0x43 none, -1 random)
     with its lobby ping (8-byte PingBody, at once when it changes; a lobby takes a 4-byte one's VR
     as before), and the lobby passes it in the Others entries (their 2 spare bytes: an older
     lobby sends no vote). On Pages::Vote (BeforeControlUpdate 0x806437E8 wrapped): the counter
     counts the whole room (view + Others; BMG 2009 on +0x354); every 3 s the rows of other games'
     players show the Others' votes (Mii and course, without Fill's sound), then their own again;
     the host's draw in SELECTHandler::DecideTrack (Random::NextLimited returning to 0x80661DDC,
     netplay.cpp's wrapper) covers the Others with the same odds, and an Other's win goes out as
     the view's first voter of another game with the Other's course (its received vote set first),
     so the first decided packet carries it, as stock. Once decided (phase +61 == 2) the winning
     row shows the Other who voted that course (else a random voter's row stays). The server needs
     rebuilding for the votes to pass.
     Play-test 10.12 ("can't see all the votes, they all vote random; votes past 12 shouldn't get
     discarded"): the host now holds its decision while Others haven't voted (its MenuScene::OnCalc
     0x805552C8 sees its own vote, +30, as not given, so PrepareAndExportPacket's "every aid voted"
     check waits; up to 20 s; an Other's own page votes random when its time runs out). Puppets
     past a view vote courses of their own (j * 5 % 32, or arena 32 + j % 10) instead of the
     template's random; `MKW100_NETPLAY_LOBBY_TEST_PUPPET_VOTE_DELAY=N` (lobby's game) makes them
     vote N s late. Tests vote-ww-e/f: the host waits at 12/24 until 24/24, an Other's win shows on
     both games' winning row, the same courses, races agree.
     Tests vote-ww-a..d (24 players, 12 past the host's view): "24/24 voted"; Others won 6 of 11
     draws; the winning row shown on both games; the same course on both, races agree.
     `MKW100_NETPLAY_WFC_TEST_HOST_VOTE_WAIT=N` (the host's test game votes N s later).
   - **The other humans' names on the results (09.12.2026, `netplay.cpp`, `netplay_wfc.cpp`,
     `custom_messages.cpp`):** every racer but a game's own is a CPU-type racer in Racedata (racer 0
     is the real local one), so CtrlRaceResult::FillName 0x807F52F4 showed the character's name for
     every other human, in the view or past it (play-test: "cpu names, not Mii names"). A game in a
     Worldwide or friend room now joins the race room with its licence Mii's name (RFL StoreData
     +2, UTF-8, 15 bytes; --netplay-name when given), and a human's results row (racers
     0..humans-1 are the room's slots) gets the roster's name on its player_name pane through a
     runtime message (CustomMessages::RacerNameBmg: ids 0x00FD0000 + racer, msg indices 0x7B00 +
     racer, font of Common.bmg 9501). Hooked after CtrlRaceResult::Fill (its wrapper; Fill calls
     FillName statically) and FillName (local_vs.cpp's rows past 12). Test names-ww-b: both games'
     rows show "fake human" for the hub's players up to racer 22.
     The race's name balloons the same way (play-test 15.12: "the name tags read as a regular CPU's
     name"): after CtrlRaceNameBalloon::UpdateInfo 0x807F0044 (called when a balloon takes a racer,
     not every frame), a remote human's "chara_name" pane gets the roster's name. Tests tags-ww-a..c:
     the bot's game shows the host's licence Mii name ("no name" in the test saves) and "fake human"
     over the fakes. tags-ww-a and -c raced slower than earlier tests (7-12 and 40-60 frames/s; the
     host waited on the bot's game or the hub, not the other way); the balloon hook ran a few dozen
     times in all, so the PC's other load is the likelier cause. Watch it in the next tests.
   - **"a model could not join its scene group" in the menus (09.12.2026, `scene_groups.cpp`):**
     not a full group: RendererMenu::DrawModels inserts its scene's group 0 again every frame
     (ScnMgr::InsertGroup 0x80564140) while it is still in, and ScnGroup::Insert refuses a model
     that has a parent (+4). Stock and harmless (it stays drawn); no longer logged. The missing
     karts a player saw on character select in the second of two windows have no log trace yet.
   - **Play-test tools for one PC (08.12.2026, `play-netplay-menu.ps1`, `netplay_lobby.cpp`):**
     - `-Bot friend-join` / `-Bot friend-host [-StartPlayers N] [-Mode 0-3]`: a headless friend. The
       window and the bot keep their saves in `build-logs/netplay/friend-saves` (codes and registered
       friends stay between runs). Once the window is online the bot starts with the window's code
       registered (`MKW100_NETPLAY_WFC_TEST_FRIEND`) and the script prints the bot's code for the
       player to register. friend-join joins the window's room; friend-host opens one and starts it.
     - `-FakePlayers N -ShowFakes` (Worldwide bot, or friend-join): the fake players also show in the
       window's menus. The lobby makes a puppet for each (up to a view of 12): a member with no game
       that is in the views after the real members and sends each viewer a copy of every room packet
       the template sends it (the earliest game that isn't the host: the bot, which doesn't see the
       puppets). The RACE packet names no sender and the vote packet's player-to-aid map is the
       host's, so each puppet is one more player with the bot's Mii, racer and vote. Puppets count
       in no total; the hub's fake players still count and race. With friend-host (15.12.2026, to
       see a joiner's friend room past 12): a second headless bot ("bot2") joins the bot's room
       before the window and is the template; -FakePlayers at most 21, and the bot starts at all 24
       unless -StartPlayers says otherwise. Test fhost-show-a (f3 -Third: host g0, g1 the template,
       g2 in the window's place, 21 fakes): g2's room page counts 12 and its second row 12 bubbles,
       a puppet's vote past 12 wins on its vote page, 2 races with 24 humans. Play-test 16.12: the
       window joined before bot2 (a new save's first start takes minutes) and became the template,
       so it showed 2 + 12. The lobby now takes the template by name
       (MKW100_NETPLAY_LOBBY_TEST_TEMPLATE=bot2, set on the bot that serves it) whenever it joins,
       and bot2 starts as soon as the bot's code is known. Test fhost-show-b (the window's stand-in
       joins first, bot2 8 s later): its page goes from 2 to 12 plus a second row of 12, "Players:
       24", a vote past 12 wins, the race has 24 humans. puppet-a (f3, 11 hub fakes with `--show`): the host's room page counts 12
       players, the VR page 12 rows, "Players: 13" in the help bar, the race 13 humans, checks agree;
       puppet-off (the same without `--show`): the page counts 2 as before. Server smoke test passes.
     - The Worldwide VS / Battle page (0x8C) showed the licence's u16 VR on its VS button (message
       4202 from OnInit, the call returning to 0x8064C37C: the user saw 5000 there and 250000 on the
       VR page); the full VR replaces it now (vrbtn-ww).
   - **Checked, no change (08.12.2026):** the host leaving when every joiner left (f6-b) is the
     stock game: alone in the vote, it shows its waiting page (0x50) and then a message (page 0x51)
     and goes back to the menus. A GP awards page: the stock online friend room has none either (the
     4th race's totals, then the room). Received Miis are saved: the licence save the received Mii
     asks for stores it with the friend (f10-room's joiner's rksys.dat holds the host's Mii in its
     friend 0 data, as f9-g's did).

Play-tested (04.12.2026, ww-play-a, `play-netplay-menu.ps1 -Windows 1 -Bot worldwide`): the bot
joined the user's Worldwide room and both voted. In the stock race section 0x68 MKW100's racer count
filled the empty slots with CPUs the stock race treats as players: the two humans started 11th and
12th, a CPU (Waluigi) showed as a player head on the minimap and got VR on the stock results page;
the race dropped after 30 s. All of it goes with step 4's lockstep race.

Decided (user, 04.12.2026): racer count in online rooms. Friend rooms: the host picks the total
racers (2-100, or no CPUs at all) on the room page; every game in the room uses it. Worldwide: a
fixed safe default the lobby sends with the group, 24 racers (humans plus CPUs to fill), so no
stranger forces a heavy room; later maybe a lobby setting or a room vote. CPUs cost no network in
lockstep, but every PC simulates every racer and the slowest PC sets the pace.

Open questions: which free hosting for the lobby (the server runs anywhere, `runtime/netplay-server`;
netplay-server.md suggests Oracle Cloud's Always Free tier; the user picks); VR/BR (probably just shown, not kept); how many
players the stock pages can list (12 per room on the pages; a bigger room shows each game a view
of 12, step 4's "Past 12 players"; listing everyone would need changed pages).

Related work: MKW-Server (github.com/mkw-server: an MKW-SP fork for Wii and Dolphin, a Go relay
`mkw-server`, and a wfc-server fork; GPL-3.0 / AGPL-3.0; work in progress as of 15.11.2026). It moves
stock online play from peer-to-peer to a server that rebroadcasts the game's own race packets, so it
keeps the game's state sync and its 12-player room. Its client patches DWC/GT2 inside the game, needs
a WFC login, and is a PowerPC payload, none of which MKW100's recompiled exe can load (see
`online-research.md`). Worth reading if MKW100 moves to state sync for 100 humans worldwide: its
design docs on a server-led countdown start (`RaceManager::m_canCountdownStart`,
`MiscPacketHandler::updateAsRacer`), a match-making replacement for DWC, and server-side item
decisions. Its README says it does not merge code written by an agent.
