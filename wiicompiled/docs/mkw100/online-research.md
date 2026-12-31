# Online play for the MKW100 base game: roadblocks and options

Research only, 27.11.2026. Nothing was built, run or changed, and no game server was contacted.
Scope: the plain base game (`WiiCompiled.exe`, Mario Kart Wii PAL, up to 255 racers offline),
not the mod packs.

Sources:
- `projects/mkwii/MAP.txt`: symbols.
- `docs/mkw100/limit-sites.tsv`: `cmp 12` / `li 12` / `mulli 0xF0` candidates per function.
- The PAL `StaticR.rel` from `Assets/`, read with a small throw-away disassembler that was not
  committed (REL relocations unresolved, so `bl` targets in the listings are not meaningful).
- `runtime/src/hle/net/`.
- Public source:
  - rr-pulsar ([Retro-Rewind-Team/rr-pulsar](https://github.com/Retro-Rewind-Team/rr-pulsar),
    GPL-3): `GameSource/MarioKartWii/RKNet/*.hpp` and `PulsarEngine/Network/*`.
  - WiiLink WFC ([WiiLink24/wfc-server](https://github.com/WiiLink24/wfc-server), AGPL-3), and
    Retro Rewind's fork of it ([Retro-Rewind-Team/wfc-server](https://github.com/Retro-Rewind-Team/wfc-server)).
  - MKW-SP ([mkw-sp/mkw-sp](https://github.com/mkw-sp/mkw-sp), MIT).
- The tockdom / mkwiiki network protocol pages and wiimmfi.de could not be read: they redirect to
  mkwiiki.org, and both sites refuse automated fetches (HTTP 403). The section sizes below
  therefore come from rr-pulsar's headers, cross-checked against the game's own receive buffer
  size. Nothing here was verified against Wiimmfi.

## Short answer

The base game can't go online today, even with 12 players. Getting 13 to 100 players online is
not a matter of raising limits. These are the roadblocks:

1. **The stock send loop can't scale.** One RACE packet leaves a console about every 17 ms, and
   the peers take turns receiving it. With N consoles, each peer hears from you about
   30 / (N−1) times a second.
2. **12 is built into every netcode structure.** Per-aid arrays and loops, the matchmaking
   request, the connection callback and the aid↔player maps all assume 12.
3. **No public server can be used.** Each one needs either a PowerPC payload that the server
   sends and the console runs (the recompiled exe can't run new PowerPC code), or a console
   signature MKW100 doesn't have. Both are also communities built around 12-player rooms.

The practical way forward is an **MKW100-only relay server plus native replacement of the RKNet
transport and matchmaking** (option b below). Race code above `RKNet::PacketMgr` keeps its
interface. CPUs are simulated by one owner (the host), not in lockstep on every client.

---

## 1. Netcode limits (stock RKNet)

### 1.1 Layers

| Layer | What it is | Key symbols (PAL) |
|---|---|---|
| DWC (Nintendo SDK, GameSpy) | Login (NAS + GPCM), matchmaking (QR2 heartbeat, server browser, NAT negotiation), GT2 peer-to-peer UDP | `DWC_LoginAsync` 0x800D13F8, `DWCi_ConnectToAnybodyAsync` 0x800D4FE4, `DWC_SetupGameServer` 0x800D1984, `DWC_ConnectToGameServerAsync` 0x800D1AB4, `DWC_SendUnreliable` 0x800E8654, `DWC_SetRecvBuffer` 0x800E8750, `DWC_SetUserRecvCallback` 0x800E8780, `DWC_GetDirectConnectedAIDBitmap` 0x800D225C, `DWC_GetAidBitmap` 0x800D24B4 |
| `RKNet::Controller` (singleton at 0x809C20D8) | Connection state, matchmaking calls, buffers per aid, send loop | `MainLoop` 0x80657504, `StartMatching` 0x80659044, `TrySendNextRACEPacket` 0x80657E30, `SendAidNextRACEPacket` 0x80657FE4, `ProcessRACEPacket` 0x80659A84, `ConnectionAttemptCallback` 0x80658768, `UserRecvCallback` 0x806585F4 |
| `RKNet::PacketMgr` | Packs and unpacks race sections | `CreateRH1AndExportRH1andUSERandRacedata` 0x80654D08, `ProcessReceived` 0x806554A0, `UpdateAidsBitfield` 0x8065574C, `ProcessLagFrames` 0x80654B00 |
| Section handlers | ROOM / SELECT / USER / ITEM / EVENT / RH1 | `ROOMHandler` 0x8065AA88..., `SELECTHandler` 0x8065FE8C..., `USERHandler` 0x80662778..., `ITEMHandler` 0x8065C0EC..., `EVENTHandler` 0x8065B4E8..., `RH1Handler::ImportNewPackets` 0x806651B4 |

### 1.2 Packet layout

Every exchange is one "RACE packet" per peer (aid). It starts with a 0x10-byte header: magic,
CRC32 at +4 (`CalcRACEPacketCRC32` 0x80659A3C), then `u8 sizes[8]`, one per section
(rr-pulsar `RACEHeader.hpp`). The sections, sized from rr-pulsar `RH1.hpp`, `SELECT.hpp`,
`ROOM.hpp` and `USER.hpp`:

| Section | Max size | Per what | Notes |
|---|---|---|---|
| header | 0x10 | packet | magic, crc32, sizes[8] |
| RACEHEADER_1 | 0x28 | console | `aidsBelongingToPlayerIds[12]` at +0x18. Kart, character, team and star rank for 2 local players. Track and class. |
| RACEHEADER_2 | 0x28 | console | |
| SELECT (or ROOM, 4 bytes, in friend rooms) | 0x38 | console | `playersData[2]` at +0x10, `playerIdToAid[12]` at +0x28, winning course, phase, class |
| RACEDATA | 2 × 0x40 | local player | position, speed and state of each local kart |
| USER | 0xC0 | console | Mii data, VR/BR |
| ITEM | 2 × 0x08 | local player | held or trailing item |
| EVENT | ≤ 0xF8 | console | item uses and hits: a queue of entries |

The sum is 0x10+0x28+0x28+0x38+0x80+0xC0+0x10+0xF8 = **0x2E0 (736) bytes**. That is exactly the
receive buffer per aid, `fullReceivedPackets[12][0x2E0]` at controller +0x361 (rr-pulsar
`RKNetController.hpp`), so the sizes agree. Each section size is a `u8`, so no section can grow
past 0xFF (rr-pulsar `static_assert`s its extended RH1 and SELECT against 0xFF for this reason).
A packet carries **at most 2 local players** (RACEDATA, ITEM, `playersData[2]`). Twelve players
therefore needs at least 6 consoles.

### 1.3 Send cadence and why latency grows with N (measured from code)

Disassembly of `RKNet::Controller::TrySendNextRACEPacket` (0x80657E30..0x80657FE0). It runs on
every pass of the network main loop:

1. It reads `lastSentAid`, a `u8` at controller +0x360 (255 = none), and that aid's
   `lastRACEToSendTimes[aid]` (u64 ticks at +0x1E0).
2. It converts the elapsed ticks to ms: bus clock at 0x800000F8 / 4, and the 0x10624DD3 divide
   by 1000.
3. **If less than 17 ms have passed, it returns** (`cmplwi r4,17` / `blt` at 0x80657EA8).
4. Otherwise it walks the aids from `lastSentAid+1`, wrapping at 12 (0x80657ECC), for at most
   12 steps (0x80657FC8). It skips aids missing from the active sub's connection bitmap
   (sub = +0x38 + 0x58·`currentSub`, bitmap at sub+0x10) and its own aid (sub+0x21).
5. It sends `fullSendPackets[aid]` (+0x1B0) to **the first eligible aid only**, stores that aid
   as `lastSentAid`, records the send time (+0x1E0, +0x2A0), and stops.

So one console sends **one** RACE packet per 17 ms. A 16.7 ms frame is just under that, so in
practice it is one packet every other frame, about 30 per second, **shared round robin across
all peers**. This matches the user's note. Each peer gets a fresh state from you about
30 / (N−1) times a second:

| Consoles | Updates/s per peer | Gap between updates from one peer |
|---|---|---|
| 2 | 30 | 33 ms |
| 6 | 6 | 167 ms |
| 12 | 2.7 | 367 ms |
| 24 | 1.3 | 767 ms |
| 100 | 0.30 | 3.3 s |

Bandwidth stays small: 30 × 736 B ≈ 22 KB/s up per console at any N. It is the latency (age of
the remote state) that breaks. Remote karts are dead-reckoned from RACEDATA between updates, and
past about 12 the gaps are too long. Lowering the 17 ms gate or sending to all aids every frame
would fix the latency, but upload then grows to N × 22 KB/s (100 consoles: about 2.2 MB/s up per
client, and 4,950 NAT-punched links in the mesh).

### 1.4 Places where 12 lives in the netcode

From `limit-sites.tsv` and rr-pulsar's struct layouts. `li 12` in DWC functions is often an
error-path constant or a line number, so DWC candidates are not confirmed.

- **`RKNet::Controller`** (0x29C8 bytes):
  - `splitToSendRACEPackets[2][12]` +0xF0, `splitReceivedRACEPackets[2][12]` +0x150,
    `fullSendPackets[12]` +0x1B0.
  - `lastRACEToSendTimes[12]` +0x1E0, `lastRACERecivedTimes[12]` +0x240,
    `RACEToSendTimesTaken[12]` +0x2A0, `RACEReceivedTimesTaken[12]` +0x300.
  - `fullReceivedPackets[12][0x2E0]` +0x361, `lastSendBufferUsed[12]` +0x276C,
    `lastReceivedBufferUsed[12][8]` +0x279C.
  - `aidsBelongingToPlayerIds[12]` +0x2920, `disconnectedAids` +0x292C,
    `disconnectedPlayerIds` +0x2930.
  - Each `ControllerSub` (0x58 bytes, 2 of them) holds `connectionUserDatas[12]`.
- **Handlers**:
  - `RH1Handler` 0x260 = 0x20 + `rh1Data[12]` (0x30 each).
  - `SELECTHandler` 0x3F8, `receivedPackets[12]` at +0x40.
  - `ROOMHandler` 0x80, `toSendPackets[12]` + `receivedPackets[12]`.
  - `USERHandler`, `receivedPackets[12]` at +0xC8.
  - The ITEM and EVENT handlers keep per-aid arrays; their 12-checks are in
    `EVENTHandler::ProcessReceivedEntries` 0x8065BE40 (5× cmp12).
- **Code that bounds or uses 12**:
  - `TrySendNextRACEPacket` (wrap and loop, above).
  - `PacketMgr::CreateRH1AndExportRH1andUSERandRacedata` 0x80654D08 and
    `CreateAndExportRH1andUSER` 0x80655164 (7× cmp12 each).
  - `PacketMgr::GetRacedata` 0x80653ABC, `ExportRacedata` 0x80653960, `ProcessReceived`
    0x806554A0, `Update` 0x80653728, `ExportRH2` / `GetRH2` / `ClearSent*`.
  - `RH1Handler::GetPlayerCount` 0x806647D0 (6× cmp12).
  - `Controller::ProcessPlayerDisconnect` 0x80658990, `UpdateSubsAndVR` 0x80658DE0,
    `GetLocalPlayerId` 0x80659D58 (6× mulli 0xF0 into the race player slots).
  - `SELECTHandler::AllocatePlayerIdsToAids` 0x80662034, `InitPackets` 0x8065FFA4,
    `ProcessNewPacketVoting` 0x806614B0, `DecidePrivateTeams` 0x80662588.
  - `USERHandler::Prepare` 0x8066284C, `ROOMHandler::ExportROOMandUSER` 0x8065B048.
  - `Pages::SELECTStageMgr::PrepareRace_2case5a` 0x8065114C, `UpdateOnlineParams` 0x806515CC.
- **Room and match limits**:
  - `Controller::StartMatching` 0x80659044 loads `li r3,12` at 0x806590E8, the maximum entry
    count passed into DWC matchmaking.
  - `ConnectionAttemptCallback` 0x80658768 rejects past 12 (cmp12 at 0x806587B8 and 0x806587F8).
  - `RKNet::Controller::__ct` 0x80657004 sizes per-aid state by 12.
  - DWC matchmaking also has 12-sites: `DWCi_ProcessRecvMatchCommand`, `DWCi_StartMatch`,
    `DWCi_ResetMatchParam`, `DWCi_PostProcessConnection`, `DWCi_SetupGameServer_InterChange`,
    `DWCi_ProcessRequestMatch`, `DWC_GetSuspendMatch`, `DWCi_CheckResvCommand_Sub`.
- **Hard ceilings below the game code**:
  - The DWC aid is a `u8` and its aid bitmaps are `u32` (`DWC_GetAidBitmap`), so DWC can't
    address more than 32 consoles without rewriting DWC.
  - The section sizes are `u8`.
  - Player ids are 0..11 in `playerIdToAid[12]` / `aidsBelongingToPlayerIds[12]`.
- **What scales with N**:
  - The age of remote state (above).
  - Mesh links, N(N−1)/2.
  - NAT punches during matchmaking (also O(N²), and a single failure drops a player).
  - The SELECT vote and aid→player allocation (all-to-all).
  - EVENT traffic: each item hit is broadcast to every peer, and the EVENT queue is per console
    and fixed at ≤0xF8.
  - The lag-frame logic: `PacketMgr::GetMaxRH1Timer` 0x806545DC and `ProcessLagFrames` 0x80654B00
    hold the race back to the slowest peer, so the chance of a stall grows with N.

### 1.5 The race engine online past 12 (MKW100-specific)

The offline engine already runs 255 players (overflow player slots, shadow arrays, native
replacements; see `DESIGN.md`). The online-only paths past 12 were never traced or tested:

- `DriverMgr::CalcFinishType` reads `racePositions`, which is not kept for players 12+.
- The online HUD and name balloons, and `PacketMgr::GetHudSlotId` 0x80654918.
- `UpdateRaceinfoConnectionStatus` 0x80654984.

Online races also step on time, not per frame. A client that can't hold 60 fps (base 100 racers
holds 60 only with the three perf settings, `fps-limits.md`; 255 holds about 40) would lag the
race for everyone under the stock lag-frame rule.

## 2. Servers

### 2.1 What exists

- **Nintendo WFC**: shut down in 2014. The stock exe resolves `nas.nintendowifi.net` and friends,
  which no longer answer.
- **Wiimmfi**: closed source. The client must be patched (Wiimmfi patcher: hostnames plus code).
  Its documentation could not be read for this report (403). How it delivers code and how it
  caps rooms are unverified.
- **WiiLink WFC** (`wfc-server`, Go, AGPL-3, open source), and **Retro WFC**, Retro Rewind's fork
  of it. rr-pulsar is built only for Retro WFC (`WiiLink.hpp`: `WWFC_DOMAIN` = `play.rwfc.net`
  for `-DPROD`, test domains otherwise).

### 2.2 How a client logs in and matches (WiiLink / Retro WFC, from source)

1. **NAS** (`naswii.<domain>/ac`, HTTPS on stock): game code RMCP, console friend code, MAC,
   etc. Returns an auth token.
2. **Code payload (Wii clients)**. rr-pulsar hooks `DWCi_Auth_SendRequest` (0x800ED6E8):
   - It requests `http://nas.<domain>/payload?g=RMCPD00&s=<salt>&h=<sha256>`.
   - It gets back a block of up to 0x20000 bytes that starts with `WWFC/Payload`, checks the
     RSA-2048 signature, and **jumps to its entry point** (`WiiLink.cpp`).
   - Without rr-pulsar's hook, `wfc-server` serves DNS-patched clients by sending them an
     exploit over QR2 instead (`qr2/heartbeat.go`, "SBCM exploit").
   - Either way, Wii clients end up running PowerPC code that the server sent.
3. **GPCM** login: the client sends the authtoken, challenge/response (MD5), and optionally
   `wl:ver` / `wl:sig`. Signed clients prove themselves with the console's NG/AP certificate chain
   (ECDSA). Known shared device ids such as Dolphin's default are refused unless the server
   allows them (`gpcm/login.go`).
4. **QR2** host heartbeat (UDP): `gamename`, `publicip/port` (must match the source address),
   `rk` (mode/region key), `ev`/`eb` (VR/BR, checked 1..9999 for mariokartwii), `dwc_mtype`,
   `dwc_hoststate`, `dwc_pid`. The host also sends `numplayers`/`maxplayers`.
5. **Server browser**: clients search with a DWC filter string. The repo's own example is
   `maxplayers = 11 and numplayers < 11` (`serverbrowser/filter.go`). The server just evaluates
   the filter against heartbeat values.
6. **NAT negotiation**, then the GT2 peer-to-peer mesh. Rooms are groups (`qr2/group.go`): the
   host reserves, and joiners get an index.

### 2.3 What a server would have to allow for rooms over 12

- **The server barely enforces 12 itself.** No hard 12 was found in `qr2/heartbeat.go`,
  `qr2/group.go`, `serverbrowser/filter.go` or `gpcm/login.go`. The cap lives in the client:
  - the `maxplayers` it advertises;
  - the filter it searches with;
  - the 12 passed to DWC (`StartMatching`);
  - `ConnectionAttemptCallback`;
  - rr-pulsar's `CustomRandomizeServers` (0x800E4AD0), which drops rooms with ≥12 players.

  `race/`, `natneg/` and `nas/` were not read, so a cap there is not ruled out.
- **The clients would still be the problem**:
  - The DWC 32-aid ceiling.
  - The full mesh and NAT punching for every pair.
  - The round-robin send loop.

  A server that allowed 100 would just produce rooms that can't form or can't race.
- **Keeping 100-player rooms away from normal players**:
  - A custom `rk` (or custom region number, as rr-pulsar's `Region.cpp` writes into the login
    region and the matchmaking string) only matches clients that search with the same string.
  - That is a convention, not a guarantee: the server stores whatever `rk` arrives and checks it
    only for public mariokartwii values.
  - A modded client on a shared server could still be found by stock clients searching wide
    filters, and it would carry a different packet layout into their rooms. That would crash or
    desync them.
  - Real isolation needs a separate gamename/game code (issued by NAS) or a separate server.
- **Not our service.** `DESIGN.md` already decided: "Our own server, never Retro WFC." Running a
  client with a changed protocol on a community server risks bans and harms other players. Any
  test against Wiimmfi, WiiLink or Retro WFC needs their operators' consent first.

### 2.4 Why the public servers don't fit MKW100 specifically

- **Server-delivered PowerPC code can't run.** WiiCompiled translates `main.dol` and `StaticR.rel`
  (and Kamek modules) ahead of time. A jump to an untranslated guest address is fatal
  (`RuntimeCrash::FatalMissingGuestTarget`, `runtime/src/main.cpp`: "not translated (missing
  function)"), and no PowerPC interpreter exists in this tree.
  - The Wiimmfi payload, the WiiLink `WWFC/Payload` and the QR2 "SBCM exploit" are all new
    PowerPC code, sent at login.
  - To use them, someone would have to reimplement each payload natively, and keep it in step
    with every server-side update.
  - Upstream WiiCompiled has Retro-WFC-specific handling in the runtime: plaintext NAS for
    `nas.`/`naswii.`, `sake.gs.`, `gamestats*.gs.`, `race.gs.` (`network_ssl.cpp`), a recomp marker
    at 0x800017D8, and a disc-ID mirror for building the payload URL (`system_bridge.cpp`). How
    that upstream build runs the Retro WFC payload was not found in this tree. MKW100 ships Retro
    Rewind offline only.
- **No console signature.** The signed WiiLink path wants a real NG/AP certificate chain. MKW100
  has a fixed generated identity (`RuntimeGeneratedUserId` 0x14D4B5752, a configured MAC), the
  kind of shared device id servers refuse.
- **Protocol mismatch.** Anything over 12 needs a changed packet layout or transport (sections
  1.3 and 1.4), so MKW100 clients could never join normal rooms anyway.

## 3. What MKW100 already has

`runtime/src/hle/net/` is WiiCompiled's IOS network emulation, about 4,000 lines and modelled on
Dolphin:

| File | What it does |
|---|---|
| `network_core.cpp` | Device table for `/dev/net/kd/request`, `/dev/net/kd/time`, `/dev/net/ncd/manage`, `/dev/net/ip/top`, `/dev/net/ssl`. If `[network] enabled` is false, `ip/top` and `ssl` don't open, and "networking is disabled in Config.toml; online play is unavailable" is logged once (`Network_HLE_OpenDevice`). |
| `network_config.cpp` | NWC24/KD scheduler and time ioctls, NCD config (reports a wired, tested connection), a fixed user id and MAC, and a reentrant `NHTTPStartup` HLE (0x801D8D30). |
| `network_socket.cpp` | `SO*` sockets on host Winsock (socket, bind, connect, send/recv, poll, getaddrinfo), with Dolphin's error-code table. |
| `network_deferred.cpp` | DNS and blocking connects on a worker thread, with completions pumped on the guest scheduler. |
| `network_ssl.cpp` | `/dev/net/ssl` on SChannel (Windows) / mbedTLS: up to 4 sessions. Retro-WFC quirks: plaintext NAS/sake/gamestats hosts, and NAS `POST /ac` bodies buffered into one write. |

Config:
- The runtime's own default is `[network] enabled = true` (`runtime_config.h`, template and
  `NetworkEnabled(true)` fallback).
- **`Install-MKW100.ps1` writes `enabled = false`** for every MKW100 play folder (`Write-DefaultConfig`),
  and the README says "Online play is not supported: the installer turns networking off."

Does any online path work today, even with 12?
- **Base game: no.** Nothing rewrites Nintendo hostnames for the base game ("No host rewriting
  here", `network_core.cpp`). The stock DOL asks for `naswii.nintendowifi.net`, which is gone.
  There's no Wiimmfi/WiiLink patch, and the server payload couldn't run anyway (section 2.4).
- What the runtime does give us: working host sockets, DNS, TLS and the NWC24/NCD plumbing,
  reachable from translated guest code through IOS. **An MKW100-native transport doesn't need
  any of it.** It can open host UDP sockets directly from C++, like `discord_presence.cpp`
  already talks to a local socket.
- The deterministic headless runner is reusable for testing netcode:
  - race oracle hashes (`race_oracle.cpp`, `docs/mkw100/oracle-baseline*.json`);
  - `--lockstep`;
  - `MKW100_TEST_SERIES`.

## 4. Options

### (a) More peers over the stock peer-to-peer mesh

Widen every 12 in DWC and RKNet, send to all peers every frame, and keep DWC matchmaking on a
server that allows bigger rooms.

- **Effort: very high.** Roughly 60+ RKNet/DWC functions to rewrite or retarget (section 1.4).
  Every per-aid array in a 0x29C8-byte singleton moves to shadow memory. `u8` section sizes and
  2-player packets stay. DWC has a hard 32-console aid ceiling.
- **Risk: very high.**
  - O(N²) links, and every pair must NAT-punch. One failed pair drops a player or kills the
    room.
  - About N × 22 KB/s upload per client.
  - The lag-frame rule stalls everyone on the slowest of N.
  - Still needs a server, and no public one can be used (section 2.4).
- **Ceiling:** about 24-32 consoles in theory. Not 100.
- **Verdict: no.** Only useful to learn the code paths.

### (b) Relay / host-authoritative model (recommended)

Each client sends its own section data (RACEDATA, ITEM, EVENT, USER for its local players) to
one relay at a steady rate. The relay sends each client **one combined packet** per tick, with
every other racer's latest state.

- **Hook point:** the RKNet transport boundary, not the race code.
  - `Controller::TrySendNextRACEPacket`, `SendAidNextRACEPacket`, `UserRecvCallback`,
    `ProcessRACEPacket` and the matchmaking entry points (`StartSearchWW` /
    `StartSearchRegion` / `JoinRoom` / `StartRoom` / `StartMatching` / `ConnectToWFC`) become
    native (`REGISTER_NATIVE_FUNCTION_AS`).
  - `PacketMgr` keeps producing and consuming sections, now indexed by player (0..N−1) instead of
    aid (0..11).
  - DWC login, NAS and GPCM are skipped entirely.
- **Matchmaking:** room code or direct IP first, like MKW-SP's direct connect code. A lobby
  service later.
- **Server:** an MKW100-only relay. MKW-SP's Rust `gameserver` is a good template (MIT):
  - TCP control channel plus a UDP race channel.
  - libhydrogen key exchange and per-message secretbox.
  - Field validation ranges.
  - It hard-codes 12 players / 32 clients, has no replay counter on UDP, and broadcasts full
    state on every received packet. Those have to change.
- **Scaling to 100:** a full state of about 70 B per racer is about 7 KB per tick at 100, too big
  for one datagram at 60 Hz to everyone. So:
  - Interest management: nearby racers every tick, far ones at 10-15 Hz, positions only.
  - Delta and quantized encoding.
  - Server tick fixed at 30-60 Hz.

  At about 30 B per racer per tick for the near set (say 16) plus about 10 Hz for the rest:
  down ≈ 30 × 16 × 60 + 30 × 84 × 10 ≈ 54 KB/s per client. The relay sends 100 × that ≈
  5.4 MB/s out. That fits on one cheap server. This is an estimate, not measured.
- **Items and events:** EVENT entries go through the relay, so every client sees one ordered
  stream (a host-authoritative order, not peer-to-peer). Item rolls follow the stock rule (the
  local client decides its own roulette and ITEM reports it) or move to the host later.
- **Effort: high but bounded.**
  - About 15-25 native functions on the client.
  - Making the 12-wide handler arrays N-wide (the offline layout machinery from `DESIGN.md` 3/4
    applies).
  - Online HUD, results and names past 12 (milestone M6 in `DESIGN.md`).
  - The relay server.
- **Risk: medium.**
  - Online race paths past 12 are untraced.
  - Dead-reckoning quality at 10-15 Hz for far karts.
  - Lag-frame logic must be replaced by relay time, so one slow client can't stall 99.
  - Clients that can't hold 60 fps at 100 racers.

### (c) Humans online, CPUs simulated locally

Each client simulates every CPU itself, and only humans go over the network.

- **What determinism gives and what it doesn't.** MKW100 races are deterministic offline: the
  same inputs give the same trajectory hash (`oracle-baseline-100.json`, perf hashes in
  `fps-limits.md`). That holds only if every client feeds the AI **identical inputs on identical
  frames**. Online, remote humans arrive late and dead-reckoned. CPUs react to them (drafting,
  collisions, items, AI rank), so each client's CPUs drift apart within seconds, and CPU-vs-human
  item hits disagree.
- **Making it work needs deterministic lockstep** over every human's inputs:
  - Input delay of the worst round-trip time.
  - The slowest of 100 humans gates the whole race.
  - Any nondeterminism desyncs it. Heap layout differed run to run in `DESIGN.md` and needed
    fixes; wall-clock time base and alarms are still unaudited.

  That is a far bigger correctness project than (b).
- **Better variant: CPUs owned by the host (or the relay's chosen client).** The owner simulates
  each CPU and sends it like a local human through RACEDATA/ITEM/EVENT. Other clients
  dead-reckon CPUs exactly like humans.
  - This needs no cross-client determinism, and it reuses (b) entirely.
  - The owner's upload grows with CPU count. With 99 CPUs owned by one client, that client sends
    about 99 RACEDATA per tick, which still has to go to the relay. Ownership can be spread
    across clients.
  - Retro Rewind already carries a CPU roster in friend rooms (rr-pulsar
    `Network/FroomCPUs.cpp`, a roster in PulRH1/PulSELECT). How it simulates them was not read.
    It's worth reading before designing this.
- **Effort:** lockstep is very high. Host-owned CPUs are low on top of (b).
- **Risk:** lockstep is very high (desyncs). Host-owned CPUs are low.
- **Verdict:** do (c) as "host-owned CPUs" on top of (b). Keep deterministic lockstep only as a
  later option for small LAN rooms.

### Comparison

| | Max realistic | Client effort | Server | Main risk |
|---|---|---|---|---|
| (a) stock mesh, widened | about 24-32 | very high | needs DWC-compatible matchmaking that we don't have | O(N²) links, NAT, stalls |
| (b) relay | 100+ | high | own relay (MKW-SP-style) | untested online paths past 12, far-kart smoothness |
| (c) lockstep CPUs | small LAN | very high | any | desync |
| (c′) host-owned CPUs on (b) | 100+ | low (after b) | same as b | owner upload |

## 5. Recommended path and first milestone

**Path:** option (b) with host-owned CPUs. Our own relay, never a public WFC server. Native
transport and matchmaking at the `RKNet::Controller` boundary. Race code above `PacketMgr`
unchanged up to 12, and widened like the offline engine past 12.

**First prototype (M4a, "two exes, one race, more than 12 racers, localhost"):**

1. A tiny relay: a standalone C++ or Rust program on localhost UDP. It forwards each client's
   per-tick blob to the other client, with no crypto yet.
2. Client side, behind a new `[online]` config block (off by default):
   - Skip the WFC/DWC path. "Join" means connect to `relay_host:port` with a room code.
   - Natively replace `TrySendNextRACEPacket` / `SendAidNextRACEPacket` / `UserRecvCallback` so
     that `PacketMgr` sections travel to and from the relay every frame, not round robin.
3. Room setup without the online menus: both clients start from the headless/boot-race path with
   a fixed track, seed and racer list (for example 2 humans + 22 CPUs, all CPUs owned by client
   A). The online SELECT flow comes later.
4. Done when:
   - Both clients finish the same race.
   - Each sees the other's human and A's CPUs moving smoothly.
   - Finish order agrees on both.
   - The N=12 offline oracle hash is unchanged.

   Tests run one-on-one on one PC at first, so CPU load must be scheduled around the user's
   play (see test conventions).

Then:
- **M4b:** CPU ownership plus an EVENT/ITEM stream through the relay. Items hit the same racer on
  both clients.
- **M4c:** 2 machines on LAN, with packet loss and latency injection in the relay.
- **M5:** N headless clients against one relay (the existing headless runner, one human input bot
  each, `auto_driver.cpp`), scaled to 8 → 32 → 100. Measure relay bandwidth and client fps.
- **M6:** online menus, lobby, VR-less rooms, names/HUD/results for 100 (`DESIGN.md` M6).

## 6. Open questions for the user

1. **Who hosts the relay?** A self-run server (VPS or one player's PC with port forwarding), or
   LAN only at first? This decides whether NAT traversal is needed.
2. **Humans per room:** the target is "100 players", but how many of them human? 100 humans needs
   (b) with interest management. "8 humans + 92 CPUs" is much easier.
3. **Same-PC split screen online?** MKW100 supports up to 8 locals per exe. The stock packet
   carries only 2; the relay format can carry more.
4. **Cheating and trust:** is a friends-only room code with no anti-cheat acceptable for the
   prototype?
5. **Contact Retro Rewind / WiiLink?** Only if a shared server were ever wanted. The current
   recommendation is not to use one at all. Please confirm.
6. **Mod packs online later?** Each pack changes packet sections (rr-pulsar's PulRH1/PulSELECT).
   This plan is base game only.
7. **Time budget for the online UI:** reuse the stock online menus (wide-to-N SELECT, voting), or
   a simple MKW100 lobby page in the F10 overlay first?

## 7. User answers and new facts (27.11.2026)

- **CTGP's beta has 24-player rooms working online on a real Wii** (user). So a peer-to-peer
  mesh of up to 24 can work in practice. Option (a) is more realistic up to 24 than rated above,
  but it still can't reach 100. CTGP is closed source, and how it handled the send cadence,
  packet sizes and the server side is unknown here.
- **Lifting the caps when every client agrees:** yes, as long as all clients in a custom room run
  the same MKW100 build. Nobody else ever sees the changed protocol. "Not enforcing" isn't enough
  on its own, though:
  - The arrays are 12 wide, so they have to grow.
  - The round-robin send gate has to change, or more than 12 is laggy (section 1.3).
- **No paid hosting.** The relay is small enough to run on a player's PC, or inside the host's
  MKW100 exe. Reaching it needs port forwarding, or a free virtual LAN (Tailscale, ZeroTier) for
  friends. Free cloud tiers (for example Oracle Cloud's always-free VMs) are a later option. None
  of this was tried.
- **Testing without 13 game instances:** add *synthetic clients*. A small program, or a mode of
  the relay, that joins as N fake players and replays recorded kart states and inputs without
  running the game, using a few MB each. Two real exes plus 11-98 synthetic players then cover
  room sizes past 12 on one PC. A real-instance count test comes later, on more machines.
- **CPU fill is optional.** The host fills the empty slots with CPUs (host-owned CPUs, option c′):
  100 humans, 13-20 humans + bots, or 3 humans + 97 CPUs. With 97 CPUs on one host, that host
  sends about 97 karts per tick to the relay (about 90 KB/s at 30 B × 30 Hz, an estimate).
  Ownership can be split across humans if that turns out too much.
- **Wiimmfi vs separate server:** separate, for the reasons in 2.3/2.4. The recompiled exe can't
  run Wiimmfi's or WiiLink's login payload. MKW100 has no console signature. A >12 protocol must
  never meet normal rooms. Mods that use Wiimmfi keep the stock 12-player protocol, so they don't
  hit these problems.

## Not verified / gaps

- The tockdom/mkwiiki protocol pages and Wiimmfi docs were not reachable (403). Section sizes come
  from rr-pulsar headers plus the 0x2E0 buffer cross-check.
- `wfc-server` `race/`, `natneg/`, `nas/` and the Retro WFC fork's changes were not read.
- The DWC-internal connection limits (GT2 connection tables) were not traced. The 32 ceiling is
  from the u32 aid bitmap API.
- The 17 ms send gate is read from code. Packets per second on a real connection were not
  measured.
- How upstream WiiCompiled runs Retro Rewind online (payload execution) was not found in this
  tree.
- All bandwidth figures for option (b) are estimates.
