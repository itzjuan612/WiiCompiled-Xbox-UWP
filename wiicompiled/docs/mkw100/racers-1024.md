# Past 255 racers: the racers-1024 build

> **Old working notes.** The speeds in this file are from early test builds and no longer true. How fast each size runs today: [README](../../README.md#more-than-255-racers).

Work in progress, 19 to 20.12.2026, branch `racers-1024` (worktree `MKW100-1K`, from main `24e56f7`
plus the research commit). Nothing here is on main and nothing is pushed. The plan and the
measurements behind it are in [past-255.md](past-255.md).

The build raises the base game's cap to 1024 racers (`PlayerSlots::kMaxPlayers`). Up to 255 racers
it behaves exactly like main: the 12- and 255-racer reference races give main's hashes. (Since 30.12 the
start on the road grid differs from 13 racers on, see "Smaller fields" below.)

## Reference races on the real start grid (28.12)

With `MKW100_TEST_ROAD_GRID=1`, items on, the lists `real` of the test scripts; 1 and 6 kart threads give the same hashes on both builds.
1.1.0 differs from main because any item can land on the road and be picked up: with `--chaos=all_land:0` both give main's hashes.

| Racers | main (1f14be3) | 1.1.0 (066ba0d) |
|---|---|---|
| 24 | `01df1ad64e7f9a07` / `2c5d83b4003d20fe` | `5975894e70475877` / `8389517d00ed9b76` |
| 255 | `a7d203cea9b171a6` / `d7b191d57df5e5e1` | `e8f6ef001f8c48bc` / `eeee4ac84a7328e0` |

These are from before the start fix for 13 racers and more ("Smaller fields" below), which changes both rows.

All hashes further down come from the old test grid (karts past the first places all on one spot) unless they say otherwise.

## Results (headless VS, course 0x08, CPU racers)

The two-race rows run `run-1k.ps1 -Series 2` (`MKW100_TEST_SERIES`, `--race-auto`): racer 0 is a
human driven by `auto_driver.cpp`, the results pages are tapped through and race 2 follows.

| Racers | Build | Result | Notes |
|---|---|---|---|
| 12 | w3 to w11 | `fa906b50b69477e8`, trajectory `f1a83d9a9ca37311` | = main |
| 255 (items) | w3, w5 to w11 | `99dbedf912f09a68`, trajectory `118b389bd3d3f9f2` | = main |
| 300 (items) | w3 | hang at boot | a u8 loop counter in `RacedataScenario::Init` never reached 300 |
| 300 (items) | w4 | races, 213 of 300 finish | racers 256 to 299 shared data with 0 to 43 wherever an id was cut to a byte |
| 512 (items) | w5 | crash at setup | the Mii scene's draw list outgrew its heap (see below) |
| 512 (items) | w6 | crash 50 s in | the race audio manager's actor table ran into the next heap object (see below) |
| 512 (items) | w7 | races to the end, classification incomplete | 7286 frames, no lag frame, 27 min. The race ends when racer 0 finishes (177th); the 335 racers still out got no time, and the oracle printed places as bytes (see below) |
| 512 (items) | w8 | races to the end, all 512 places | `a0770d66d68bcbbc`, trajectory `089f9fef62f9d3e7`; 8407 frames, no lag frame, 31 min. Racer 0 finished 130th; the 382 racers still out kept no time (`GMData::UpdateLocalPlayer`, below) |
| 512 (items) | w9 | races to the end, all 512 places and times | `5ad6444244ecf05b`, trajectory `efe3b478463211d4`; 8951 frames, no lag frame, 34 min. Racer 0 finished 241st; every racer still out at the end got its estimated time |
| 512 (items) | w11 | races to the end, all 512 places and times | `c4bdf65a00e40a4e`, trajectory `0d5037bdce9a85da`; 8674 frames, no lag frame, 9 min without traces. Racer 0 finished 135th; the forced finish gave the other 376 their times without nesting (w9 nested 271 levels, about 47 of the 64 KiB guest stack). Every object has a clip info (6656) |
| 1024 (items, 1 lap) | w8 | out of memory at setup, 46 s in | the race heaps and the arena (40 MiB) were full when the Lakitus were built: 1003 kart archives took 148 MB, of only 12 different files (see below) |
| 1024 (items, 1 lap) | w9 | races to the end, all 1024 places; one unmapped read | `163ac174fc2b6ada`, trajectory `a76c7993e512435c`; 5660 frames (2.2 fps with traces), 44 min. Racer 0 finished 423rd; every racer has a time. The runner failed the case on one read of unmapped memory in a Bob-omb's camera shake, which the runtime let through: a null clip info (`clip_info_limit.cpp`, below). The forced finish at racer 0's finish nested about 600 levels and ran past the end of the 64 KiB guest stack by about 40 KiB, unnoticed (`forced_finish.cpp`, below) |
| 1024 (items, 1 lap) | w10 | host stack overflow when racer 0 finished | every object got a clip info (12800) and no unmapped read came. Racer 0 finished near the front (55 racers were in at frame 3600), and the forced finish of the racers still out nested one level per racer until the host stack overflowed (exception 0xC00000FD; `forced_finish.cpp`, below) |
| 1024 (items, 1 lap) | w11 | races to the end, all 1024 places and times | `f3ffbddb362fb142`, trajectory `b933a687245fcc9c`; 4293 frames, no lag frame, 9.5 min without traces. Racer 0 finished 119th (1:07.615), and the forced finish gave the other 905 their times without nesting. The 222 racers then still behind the start line (the back of the grid) got what the game gives a racer that has not crossed it yet: 100 minutes times (laps + 2 - progress), here 200 to 226 minutes (5 minutes online). In w9 racer 0 finished at 1:34 and everyone had crossed. A few places have a time a few ms below the place before (racers finishing in the same frame), as in w9 |
| 300 (items, 1 lap, 2 races, racer 0 human) | w9 | race 1 to the end, crash setting up race 2 | race 1: `0196fa6645aa932f`, all 300 places and times, no lag frame; the results pages ran. Race 2 started from places cut to bytes (below): two racers on start rank 26, and place 256 wrote its racer id in front of `Raceinfo`'s position table, into a heap block header (found by `GameScene::FinalizeEnter`'s heap walk, an unmapped read) |
| 300 (items, 1 lap, 2 races, racer 0 human) | w10 | both races to the end, all 300 places and times each | race 1 `2b425099645ec65a`, trajectory `0aeb050add159e02`; race 2 `e9b585d049687847`, trajectory `0f6f71e9f9da3e63`; no lag frame, 19 min with traces. Racer 0 (human, `auto_driver.cpp`) 300th, then 298th |
| 300 (items, 1 lap, 2 races, racer 0 human) | w11 | = w10 | same hashes as w10 for both races, 5.7 min without traces. Racer 0 finished 298th in race 2, so the forced finish gave 2 racers their times: in w10 nested, in w11 flattened (`[forced-finish]` 1), with the same result |

## How racer values past 255 are kept

The game keeps the racer count (`Racedata` +0x24), racer ids and places in `u8` fields and cuts
them to 8 bits in registers. Changing every struct is not possible in a recompiled binary, so the
values are kept beside the game's bytes:

- **Side table** (`runtime/src/hle/wide_bytes.cpp`, `guest_abi/wide_bytes.h`). A value of 0x100 to
  0x7FF written at a `wbyte` site is kept by guest address, and the byte gets its low 8 bits. A read
  returns the kept value while the byte still holds those low bits; once anything else writes the
  byte, the byte wins. memcpy, memmove, memset and a new heap block move or forget kept values.
- **Translator site kinds** in `projects/mkwii/mkw100/array-sites.txt` (`ArrayOverflowSites.cs`):
  - `wbyte` (409 sites): `lbz`/`lbzx`/`stb`/`stbx` of a racer value go through the side table;
  - `wtrunc` (1489 sites): an `rlwinm` byte extract or `andi. 0xFF` keeps the whole value. 942 of
    them are the index cuts of u8 loop counters whose bound is a racer count, the rest are racer
    ids the 300-, 512- and 1024-racer traces saw cut;
  - `wclear`: a halfword or word store over kept bytes forgets them;
  - byte-extract `scale` and `sbyte` sites are wide-aware.
  - `wbyte`, `wtrunc` and `wclear` are left out when a pack is translated (`IsBaseGameOnly`): packs stay at 255 racers or
    fewer, and Item Fever has branches of its own at two `wbyte` addresses.
- **Runtime natives** read and write those fields through `WideBytes::Read`/`Write`.
- All of it is off unless a race of more than 255 racers is asked for (`WideBytes::Enable`: the
  `--race-players` option, the local VS count, or a player-slot count past 255). Up to 255 every
  site behaves like the plain byte access it replaces.

## Other changes for 1024

- Capacities: `kMaxPlayers` 1024 (player slots at 0x83000000, 16 MiB); base-game object tables at
  0x81A00000; MEM2 256 MiB, the extra 128 MiB going to the scenes' MEM2 heaps; EntityManager 8192
  units; effect group slots 1536; place messages at 0x7000 + place; start grid up to 96 block rows.
- `kart_archive_share.cpp`: past 255 racers, racers with the same vehicle and character share one
  kart archive. Every racer loads its own (about 140 KB, in the race scene's MEM2 archive heap),
  and at 1024 racers 1003 of them took 148 MB for 12 different files: the struct heaps (6.5 MB
  MEM1, 27.8 MB MEM2, 19.7 MB debug) and the 40 MiB arena were full before the Lakitus were built
  (heap walk of the crash dump, `heapwalk.py`). `ArchiveFile::Load` (0x80518E10, through its one
  wrapper in `hud_speedometer.cpp`) mounts a kart archive whose path and heap match a loaded one
  from that copy (one `EGG::Archive` mount more), and the four functions that free an archive
  (destructor, `ClearAll`, `Unmount`, `ClearArchive`) leave it to the last file still using it.
  With every racer on a different file there are at most about 360 vehicle and character pairs.
- `clip_info_limit.cpp`: past 12 racers (until 28.12.2026: past 255), `ClipInfoMgr` holds 512 + 12 per racer clip infos
  instead of 512. Every kart (`Kart::Player` +0x6C), every pooled item object (`Item::Obj` +0xA4,
  from each item's `InitSelf`; the pools grow by about 5.5 objects per racer) and every course
  object takes one at setup, and `ClipInfoMgr::Insert` (0x80787AB8) returns null once the 512 are
  gone, which none of its callers checks. The 512- and 1024-racer crash dumps show the manager
  full (512 of 512); a null clip info is read and written at guest address 0, the physical MEM1
  mirror of the OS globals at 0x80000000 (at 1024 racers the disc id there was overwritten), and
  at 1024 racers a Bob-omb's camera shake (`RaceCameraMgr::ApplyShaking`) read a position pointer
  from there and touched unmapped memory (r1k-1024b). `ClipInfoMgr::CreateInstance` (0x8078746C,
  the constructor inlined) builds the bigger array the way it builds its own. `Insert` logs the
  requests it refuses (`[clip-info]`) at any racer count. Main has the same overflow: in the
  255-racer run (which this build leaves as main has it) 1000 to 2000 objects got no clip info at
  setup; with the scaled item pools (about 5.5 objects per racer) the 512 run out from roughly 60
  to 70 racers. Not changed on main.
- `effects_order.cpp`: past 255 racers, `Effects::Sub9d8::Update` (0x8067DE14, the per-screen kart
  order that decides whose effects play) runs natively in 32 bits. The game's version reads rank 256
  as "no rank", and its rank repair sums ranks in 16 bits (wraps from 362 racers) and then indexes
  the order array out of bounds.
- `scene_groups.cpp`: the race and menu scenes' draw lists and groups are scaled by players / 12 as
  before, but the Mii scene (`ScnMgrMii`, vtable 0x808B6920) keeps the stock sizes. It holds one
  Mii model whatever the racer count, and it lives in MiiRenderMgr's own heap, which the race heap
  fallback does not cover. Scaled for 512 racers it asked that heap for 404,964 bytes, got nothing,
  and the race crashed at its first Mii.
- Array class 12, `character_actors` (`guest_abi/array_overflow.h`): the race audio manager at
  0x809C4740 (0x4758 bytes) that every `Audio::CharacterActor` links into keeps
  `CharacterActor* actors[12]` at +0x3FEC and `u32 table[12][3]` at +0x3F58, indexed by the
  actor's racer index without a bound. Past 12 racers the actor table runs past its end: main
  overwrites the manager's sound objects at +0x4020 to +0x43E8 from racer 13 on (no crash seen),
  and at 512 racers racer 481's entry replaced the vtable of the next heap object, which the audio
  code then called (r1k-512z). Racers 12+ of both tables now use the class windows; the manager's
  init (0x8086817C) and its two resets set them up, the table to -1 like the game's own slots.
  The game only reads slots 0..11 back.
- `Raceinfo::GetInitialPhysicsValues` (0x80536544): the racer's `RaceinfoPlayer` is looked up with
  the index cut to a byte, so racers 256+ took the start data of racers 0+. Seen in the 512-racer
  trace only.
- End of a race: when racer 0 finishes, `Raceinfo::EndPlayerRace` (0x80533C6C) passes the number of
  finished racers and the racer count, both cut to bytes, to `GMData::vf_0x24` (0x80533C34), which
  times the racers still out only while finished < count; both now keep the whole value, and so
  does the u8 finished counter at Raceinfo +0x1C. The step it runs, `GMData::UpdateLocalPlayer`
  (vtable +0xC, 0x80535DE8), ends the race of every racer still out (estimated time) in a loop up
  to the racer count read as a byte (0x80535E58): at 512 racers it ran 0 times (w8), now it reads
  the whole count.
- `forced_finish.cpp` (w11): each racer that loop finishes goes through `EndPlayerRace` and
  `vf_0x24` again, which starts the loop again one level deeper, so the game nests one level per
  racer still out (0xB0 bytes of guest stack each; 12 racers: at most 11 levels). The guest main
  stack is 64 KiB (0x80389180 to 0x80399180), enough for about 330 levels; past it the frames run
  over the DOL's `.sdata2`, `.sbss`, `.sdata` and `.bss`. 1024 racers with racer 0 423rd (w9) ran
  about 40 KiB past it unnoticed; with racer 0 near the front (w10) the host stack overflowed too.
  Past 255 racers a nested `vf_0x24` that would start the loop again now returns 0 at once: the
  loop one level up gives the next racer still out its time, in the order the nested loops would
  (by racer index, skipping finished racers). The 0 keeps `EndPlayerRace` from setting the race
  stage at that level; the game sets it when the last racer's finish finds everyone in. Logged as
  `[forced-finish]`. At 255 racers (main) it is at most 254 levels, about 44 of the 64 KiB.
- The race oracle (`race_oracle.cpp`) reads places through the side table; it printed and hashed
  them as bytes, which showed places past 255 as 0 to 255. Up to 255 racers nothing is kept, so the
  hashes stay those of main.
- The 512-racer traces' other new sites: racer ids cut to a byte in kart movement and collisions,
  item hits, shells, item boxes, Blooper, Bullet Bill, mushroom, trick and mega boosts, the name and
  item balloons (40 in w8, 26 in w9, `gen_trunc_sites.py`); the place and racer count reads of the
  shell target choices; the blue shell's target (ObjKouraTogezo +0x2EC, every load and store); the
  lightning user's id (`Item::Player::UseThunder`); and three resets of a racer field to 12 (none),
  which as plain stores kept an old racer past 255 whose low byte is 12 (268, 524, 780).
- A second race (series test, w10): the last race's place (`RacedataPlayer` +0xE2) becomes the next
  start rank (+0xE1), which `Raceinfo`'s ctor indexes its position table with. Both were copied as
  bytes, for racers 0 to 11 by the game's unrolled copies (`Racedata::UpdatePrevFromCur` 0x80531CE4,
  `RacedataScenario::AdvanceRace` 0x8052E770, the +0xE2 copy in `Racedata::InitRace`) and for the
  rest by main's `player_slots.cpp` and `local_vs.cpp`, which also wrote the place itself as a byte.
  Now all of them keep the whole place. Also from the series trace: `Raceinfo::__dt` and
  `Kart::Manager::__dt` destroy as many racers as the count read as a byte (300: 44; 512 and 1024:
  none); the leaderboard pages read the count and the local racer's place as bytes (a place of 257
  counted as a win); a CPU routine next to the human racer (0x807308DC) compared its own place
  with the human's through bytes and racer indexes cut to a byte (also 0x80742348); the lightning
  native in `local_vs.cpp` read the racer id as a byte.

## Second race at 1024: course objects with empty per-racer arrays

A two-race menu Grand Prix of 1024 crashed in the second race (`ScnGroup::G3dProc` jumping to 0
through a kart shadow model whose vtable had a byte set to 1). Nine course object constructors size
a per-racer array with `new[](count)` or `new[](count * 4)`, reading the race scenario's racer count
(Racedata +0x24) as a plain byte: past 255 racers that is the count & 0xFF, at 512 and 1024 racers 0.
The object then writes `array[racer & 0xFF] = 1` whenever a kart touches it (0x806B9164, from
`KartObjectCollision::Update` through `ObjectsMgr::CheckCollision`), or runs its count-wide loops
over the array, so the bytes land in whatever the heap put behind it: in the second race, the kart
shadow models. The count loads before the nine allocations are `wbyte` sites now (the end of
`array-sites.txt`). r1k-gp1024f1 (w31): both races to the end, places 1 to 1024 in each, every racer
timed, no heap damage; 12 and 255 racers (items, cfg255) give main's hashes.

The writer was found with debugging switches that stay in the runtime, off unless set:
`MKW100_HEAP_GUARD=1` seals the heap block header after every kart shadow block and reports a
change (`[heap-guard]`), and a racer byte store into a sealed header logs its host stack;
`MKW100_HEAP_TRAP=<low>-<high>` (with `MKW100_HEAP_TRAP_LOAD=<n>` for one load only) makes the
pages of the odd sealed headers in that range read-only and logs every write into them that is not
the heap's own code, with the host stack and the model being processed (`[heap-trap]`). The REL
code is in `Assets/StaticR.rel` (loaded at 0x805102E0), for reading instruction words.

Still open at 1024: 27 to 61 karts, all racers 256 and up, are put back on the course in the first
seconds by the course collision's fall floor (`Kart::Collision::CheckTriggersAndOOB`, logged by
`[start-check] out of course`); their grid slots are on the road, so they drive off it first.

## 2048 racers

`kMaxPlayers` is 2048 (`player_slots.h`, `array_overflow.h`) and the wide-byte limit 0x1000. What
moved or grew: the player slots (0x83000000, 32 MiB); the effect group tables and menu texts, now a
region of their own at 0x88000000 (4 MiB; 2050 effect groups' activity lists take 900 KB, more than
their half of the last class span); the base game's object tables at 0x81A00000 (one per object,
`kObjectTableSpacing`, 0x6000 at 2048); EntityManager units (8 per racer); place texts up to 2048th
(msg indices 0x7000 + place, racer names for the online results moved to 0x7900, first 1024 racers);
the renderer's per-frame buffers (`patches/aurora/0001`: storage 96 MiB, vertex 64, index 32;
48 MiB of storage overflowed at 2048), with `patches/aurora/0003` asking the GPU for buffers past
WebGPU's 256 MiB default, since each of the 5 staging buffers holds them all (312 MiB). The array
classes still fit their 1 MiB spans (the largest window, 384 bytes, times 2037).

r2k-2048b (w41): Luigi Circuit, 1 lap, 2048 racers (one human on the scripted pad) to the end, every
racer placed and timed, 10 start respawns, the index buffer at 26.7 of 32 MiB.
r2k-gp2048b: a Grand Prix race through the menus, every racer placed and timed. Memory at the race's
start, all scene heaps and the arena together: 93 MiB free at 1024 through the menus, 13 MiB at 2048
(27 of the arena's 40 MiB in use; a boot race of 2048 leaves 48 MiB), so about 80 MiB per 1024 racers.

## 4096 racers (22.12)

r4k-gp4096a (w44, items, 1 lap, menus, Luigi Circuit): one Grand Prix race to the end, exit code 0,
all 4096 places and times, no neighbouring pair out of order, 2 start respawns, 5795 frames, result
`bcc4022aa0910c60`, trajectory `0a2701d27c5bfd66`. 13 minutes from the start of the game to the
race, 43 minutes of race (2.3 frames a second on the test PC). Not verified: the results pages, a
second race, other courses.

| | 4096 |
|---|---|
| Grid | 342 rows, 120,050 of the lap's 151,625 units, none skipped, usual distances |
| Arena | 143 of 192 MiB in use at the race's start, 144 at its end; the other struct heaps full |
| Frame buffers | vertex 65 of 128 MiB, index 39 of 64, storage 95 of 192, uniform 64 of 192 (vertex and index pass 2048's size) |
| Process | 5.3 GB private; 405 MB of the PC's 14.8 GB free at the lowest |

What it took:

- Load time first. The course intro (`prepare: type=5`) builds the whole field, `GameScene::reinit`
  empties its heaps and the race builds it again. `ReleaseOverflow` (`race_heap.cpp`) freed the
  blocks made in other heaps in hash-map order, and `RecycleRegion_` (0x80198B40) walks the sorted
  free list from its lowest block on each free, so the cost grew with the square of the block count:
  57.5% of a 14.6-minute load at 2048 (r2k-gp2048c's profile). They are freed from the highest
  address down now: 630,000 blocks in 30 s, and about 6 minutes from the start of the game to the
  race through the menus (r2k-gp2048d).
- Memory: 4096 need about 160 MiB more than 2048. MEM2 cannot grow (its uncached mirror ends at the
  locked cache, 0xE0000000), so the arena is a RAM of its own, `Memory::kExtraRam*`: 192 MiB at
  0x84000000 with a physical alias at 0x04000000 (textures and display lists reach the GPU by
  physical address; `CanonicalizeGxMainRamAddress` and `GuestFlat::Backing::Extra` know it). The
  system's debug heap keeps the 40 MiB the arena took from it. At 2048 the whole arena is still free
  at the race's start and end, with 7 to 9 MiB left in the debug heap. The runtime's "is this guest RAM"
  tests go through `Memory::IsObjectRam`.
- Moved above MEM2, where the GPU never reads: the player slots (64 MiB at 0xA0000000) and, from
  0xA4000000 in 2 MiB parts, the native tables, the menu texts, the EntityManager's units and the
  windows of input_manager, driver_manager and archive_manager, which pass 1 MiB (`ClassBase`). The
  other class spans stay at 0x82000000: the packs' tables have fixed addresses there.
- `WideBytes::kLimit` 0x2000 (the count itself is 0x1000), EntityManager 32,000 units (point
  numbers are s16), 8192 effect slots, place messages from 0x6000.
- Renderer: about twice 2048's 44/27/64 MiB (vertex/index/storage). A game started for more than
  2048 racers doubles the frame buffers (`aurora_set_frame_buffer_scale`,
  `LocalVs::FrameBufferScale`); without that start `MaxRacers` stays at 2048 and F10 says so. The
  5 staging buffers then come to about 3 GB: a lot for a PC with 16 GB and integrated graphics.
- Track: rows 350 apart, 12 lanes at most. 2048 racers took 60,200 units on Luigi Circuit, 4096 need
  about 120,000 of its 151,600. Laps along the CPU route: Ghost Valley 2 140,000, Yoshi Falls
  143,900, Luigi Circuit 151,600, Peach Beach 154,200, Moo Moo Meadows 159,300 up to DK Mountain
  368,100. The first two need 10 lanes on average all the way round. `BuildRoadGrid` stops after one
  lap now, and tries again with rows and lanes at 0.85, 0.7 and 0.6 of the distance. Not checked:
  DS Peach Gardens, whose last route points lead back to a group without a previous one.

The user then raced it through the menus (22.12, w44): two full races of 4096 with the results pages
between them (SNES Mario Circuit 3 and Ghost Valley 2) and back to the menu, no crash. What that
showed:

- Ghost Valley 2: 3143 respawns in the first 20 seconds. 3905 karts fit at the usual distances, so
  the grid used 0.85 of them; its outer lanes stood on the course's 602 loose blocks (objects 0x13C,
  0x16F, 0x170), which drop. The grid takes the course's own floor now (`CourseFloorOnly`,
  `start_grid.cpp`) and the objects' floors only for a field that does not fit without them. Measured
  in the course file, the solid road has room for about 4200 karts at the usual distances, 5700 at 0.85.
  Same start with it (r4k-gv2-w46, CPU racers, `MKW100_TEST_ROAD_GRID=1`, 20 s): 3720 fit at the usual
  distances, so all 4096 at 0.85, and 1187 respawns. The first 40 (the log's limit) come from frame 421 on, from
  karts that started on the solid road and fell 200 to 9300 units from there: driven or pushed off a
  course without walls, no longer dropped at GO.
- The results pages ended after 10 seconds, with about 800 of 4096 racers seen. Past 12 racers they
  stay 60 seconds, counted again from each scroll (A still ends them, online keeps the room's clock),
  and a held stick or D-pad crosses the whole field in about 20 seconds (`local_vs.cpp`). Checked at 1024 racers
  (r1k-hold-w45): last row after 9.4 s of holding, page ended 60 s after the last scroll.
- 69 and 77 seconds to free the blocks a race leaves in other heaps (1.3 million and 300,000). They
  are freed in one pass down the free list now (`DescendingFree`, `race_heap.cpp`). `MKW100_HEAP_CHECK=1`
  works out before each clean-up what the heap's lists must be and compares every block after it: 0 wrong of
  8731 free and 77,215 used after both races of a 1024-racer pair, with the one pass and with the game's own
  free (`MKW100_TEST_GAME_FREE=1`) alike. (Free lists of two runs cannot be compared: they vary by about 200 bytes.)
- Stars that seemed not to hit: no racer-number limit. `MKW100_TEST_STAR_TRACE=16` (`star_trace.cpp`, every
  16th racer in a star every 10 s) at 1024 racers, 2500 frames, far-pair skip off: 324 frames with a kart
  within 130 units of a star's, 321 of them checked by the game, the other kart hurt or protected after a hit in
  all of them; 19, 908 and 1382 hits by the stars of racers 0-15, 16-255 and 256-1023 (r1k-star0-w46). Racers
  past 1023 were not measured. A kart that was just hit cannot be hit again while it spins and blinks, which
  is the likely reason in a dense field.
- The far-pair skip did drop star hits between far CPUs: the check it skips is also what makes a star, a
  mega mushroom and a Bullet Bill hit. Karts in one of those are never far now (`Pair_Hits`,
  `far_pairs.cpp`): 14, 1267 and 1766 hits in the same test with the skip on (r1k-star-w46).
- Known and left alone: the game marks "this pair is done" in 16 bits by racer number mod 64
  (kart state +0x84), so numbers 64 apart share a bit. A check is only lost when both karts met such a
  number earlier in the same frame.

## Past 4096: what 5120, 8192 and 10240 need (study, 22.12)

| | 4096 | 5120 | 8192 | 10240 |
|---|---|---|---|---|
| Arena, MiB (76 KB per racer) | 144 | 220 | 447 | 599 |
| Tracks (of 31) with room at the usual distances | 31 | 29 | 12 | 5 |
| ... at 0.7 / 0.6 of them | 31 / 31 | 31 / 31 | 31 / 31 | 29 / 31 |
| Vertex / index / storage used per frame, MiB | 65 / 39 / 95 | 81 / 49 / 119 | 130 / 78 / 190 | 163 / 98 / 238 |
| Frame buffers against 2048's (now 2x) | 2x | 2x | 3x | 3x |

- The arena's 192 MiB are full at about 4,750 racers and cannot grow in place (MEM2 follows), so even
  5120 needs a second area. 0xA0000000 to 0xC0000000 has 512 MiB if the player slots (160 MiB at 10240)
  and native tables move above 0xE0004000: enough for 10240. Texture addresses reach the GPU as 29 bits,
  so textures stay in the first areas; display lists and arrays have more.
- `kMaxPlayers` sizes the slots, class windows, objadd tables, place messages and rank tables; most only
  need their room moved. `WideBytes::kLimit` (0x2000) has to pass the count: 0x4000.
- EntityManager: point numbers are s16, so 32,000 units at most: 3 per racer at 10240. Read as u16 they
  would give 65,000; the game's own code may not touch them for that.
- Memory of the PC: 4096 took 5.3 GB and left 405 MB of 14.8 GB free. 8192 and more need smaller frame
  buffers first (5 staging buffers of all kinds, about 3 GB now): fewer of them, or far karts not drawn.
- Time: 13 minutes of loading and 43 of racing for one lap at 4096 (2.3 frames a second). In
  proportion 10240 takes about 1.8 hours of racing.

Track space needs no larger tracks or smaller karts up to 10240 by lap length; narrow roads can still
make a course skip karts. The second area is the big step and serves every count alike, so the limits
are best raised to 10240 once, then tested at 5120, 8192 and 10240 with short runs (load and the first
20 seconds) before one full race.

## 10240 racers: the code (branch racers-10k, 22.12)

What the study above asked for, in one change.

- **Limit:** `PlayerSlots::kMaxPlayers` is 10240, `WideBytes::kLimit` 0x4000. A start of the game is made for
  up to 255 racers, with the frame buffers the 255-racer version always had, or for the racers setting (or
  `--race-players`) rounded up to a multiple of 2048 (`LocalVs::PlanStart`); the menu offers up to that many,
  F10 also more, from the next start. Online stays at 255 (`LocalVs::MaxOnlineRacers`). Loops that set up every slot stop at
  `PlayerSlots::Capacity()`, so small races do not pay for 10240.
- **Memory map:** slots at 0xE1000000 (90 MiB, 9 KiB windows), native tables at 0xE8000000 (7 parts of
  4 MiB). A start for more than 4096 racers gets a second extra RAM of 512 MiB at 0xA0000000 (physical
  0x20000000). It is a second arena (`race_heap.cpp`): objects go there first, archives to the first
  one first, each to the other when its own is full.
- **Textures:** a GXTexObj keeps 29 address bits; the 30th is kept beside them (`gx_texture.cpp`).
- **EntityManager:** point numbers are read as u16 in the native code, for up to 65,000 units.
- **PowMgr:** past 4096 racers its widened copy is a fixed table, not on the game's stack.
- **Frame buffers:** `aurora_set_frame_buffers` (`patches/aurora/0005`) replaces the scale of 1 or 2: 200 MiB of
  vertices, 120 of indices, 300 of storage and 200 of uniforms at 10240.
- **Full frame buffers:** they are mapped memory of a fixed size, and one byte too many ended the program
  ("ByteBuffer overflow"). On Ghost Valley 2, 4096 racers filled 80 / 48 / 125 / 76 MiB of 128 / 64 / 192 /
  192, so a field of 10240 in one view needs more than there is. `patches/aurora/0006` now leaves out a draw
  that no longer fits; 3D draws leave the last sixteenth to the HUD. Which draws those are depends on the
  draw order, so `far_cpu.cpp` acts first: after a frame that filled a buffer to 85%, only the nearest CPU
  karts are drawn, a tenth fewer each frame until it is back under, and a fiftieth more each frame below 70%.
  Only drawing changes, never the race. Frame interpolation's copies stop at three quarters of the uniforms.
- **HUD draw order** (`child_draw_order.cpp`, from branch perf-1k-pairs): the sort of a control's children
  without the n^2 comparisons, 2.4 -> 0.3 ms a frame at 1024.
- **Points:** a series total stops at 65,535. A win gives racers x 1.25 points, so the leader gets there in
  the 6th race at 10240 and the 13th at 4096.
- **Graphics memory** (F10, `[local_vs] graphics_memory`): 5 staging buffers ("full") or 2 ("save", about
  2.5 GB less at 10240; the game waits for the graphics card sooner). "auto", the default, saves only past
  2048 racers on a PC with less than 24 GB.

Checked by reading: the scene's groups and draw lists count in 32 bits; the start grid walks the lap
with no limit on karts.

First runs (build x1, Luigi Circuit, headless, CPU racers, road grid, race frame 300 and then every racer
placed; "auto" graphics memory, so 2 staging buffers on this PC with 14.8 GB):

| | 12 | 255 (items, cfg255) | 5120 | 8192 | 10240 |
|---|---|---|---|---|---|
| Result | main's hashes | main's hashes | `9f3084af615d052d` | `7dd09cfa65a13d05` | `6f33d4153a97b799` |
| Loading and race together, minutes | | | 7 | 14 | 20 |
| Start grid spacing | | | 1.0 | 0.7 | 0.7 (603 rows) |
| Arenas in use, MiB of 704 | | | 188 | 419 | 573 |
| Game's private memory, GB | | | 3.2 | 4.0 | 4.6 |

Frame buffers at 10240 (vertex / index / storage / uniform): 86 / 52 / 134 / 90 of 200 / 120 / 300 / 200 MiB
with most karts out of sight; more in view needs more. Lowest free memory of the PC during that run: 449 MB.

Build x2 (the full-buffer handling and the HUD draw order added), all headless:

| | Result |
|---|---|
| 12, 255 (items, cfg255) | main's hashes |
| 255 (items, cfg255) with 5% of the frame buffers (`MKW100_TEST_FRAME_BUFFERS=5`) | main's hashes too, no crash: about 131,000 draws left out over the race, 230, 169 and then 125 karts drawn when a buffer filled, all of them again after |

Later builds, 23.12:

| | Result |
|---|---|
| x3: 12, 255 (items, cfg255) | main's hashes |
| x3: 255 (items, cfg255), 5% of the frame buffers, CPU racers drawn up to 3000 units | main's hashes, no crash |
| x3: 10240 through the menus, in a window, 1 lap | loading 22 minutes, then the course fly-by (about 800 updates at 1.25 a second), up to the countdown, where the user closed it. No errors; 4.9 to 5.0 GB private, 906 MB the lowest free memory of the PC, 592 of 704 MiB in the arenas, frame buffers at 67% with the whole field in view |
| x4: 5120, in a window, to race frame 428 | all minimap heads and the place counter on screen, 1.6 to 2.5 updates a second, 3.25 GB private |
| x5: 512, in a window, items, every 8th racer put in a star at frame 600, racer count on | only the karts in a star glow, the same vehicle and character beside them does not; normal colours after; "358th /512" on the counter; at most 256 models with their own colours logged, 80 KiB |
| x5: 5120, in a window, the x4 race again | 16 to 31 models with a star's colours at frame 428, where most of the field glowed in x4; no errors. Read from the log: the window was minimized |
| x5: 300 on N64 Sherbet Land, 1 lap, headless | the frost uses the copies too: 64 or more models had one at frame 600 with no kart in a star, and gave it back |
| x5: 300 (items, 1 lap), two races in a row, headless | `8f2741aca02d3e11`, then `fa19c73bac3b4029`; stars in both, no colours left over |
| x5: 12; 255 (items, cfg255); the same with 5% of the frame buffers and CPU racers drawn up to 3000 units | main's hashes, no crash |

The 10240 window race had two faults on screen. Half the minimap's heads and the place counter were
missing: `team_ui.cpp`, `rank_icons.cpp`, `kart_lod.cpp` and `blue_shell.cpp` took an address past 0xA0000000
for no object, so nothing in the second extra RAM counted. They ask `Memory::IsObjectRam` now. The overlay
(speed, game speed, the counter without icons) hid itself 250 ms after the last HUD update, less than one
update takes there; it now allows for two updates more (`hudStep`, `local_vs.cpp`).

Not run yet at 10240: a second race (a whole race and its results: "The first whole race at 10240" below). Past 4096 in general: other courses, and "full" graphics memory.

## 260th from the very back (23.12)

The second 10240 race in a window (x10240-gp2, build x5, menus) took 49 minutes to its countdown: loading
20.5, the course fly-by 11 (794 updates), loading again for the race 14.5, the pan over the grid 2.7. The
place counter then said 260th, with the player at the very back. Two faults:

- **A lap ahead.** A racer that stands in the start line's own checkpoint on its first frame counts as
  having crossed the line (`RaceinfoPlayer::UpdateCheckPoint` 0x80534DF8 calls `EndLap`: the lap progress
  "fell" from the constructor's 0.999999). Nobody stands there on a 12-kart grid. The road grid of a big field
  goes round almost the whole lap, and its last rows reach that checkpoint from behind: past about 4,900
  racers on Luigi Circuit, 4096 on short courses. The last 260 of 10240 were 1st to 260th, with a lap less
  to drive. Past 255 racers, a racer more than half a lap back on the grid now stays in lap 0 until GO
  (`race_laps.cpp`).
- **The start position setting did nothing.** The game deals the first race's start places after
  `PrepareRace` had written the setting's (racer i starts in place count - i, so the player is last).
  `LocalVs::AfterInitRace` swaps them now.

`[start-check] places at the countdown` is logged once per race past 255 racers: how many racers are more than
50 places off their start, and how many count as over the line. Racers in one row swap places, and so do
neighbouring rows where they stand close together (0.6 of the usual spacing on DS Yoshi Falls), no more.

| Build x6, Luigi Circuit (last line: x12) | Racer 0 starts / is | More than 50 places off | Over the line |
|---|---|---|---|
| 512, menus, start position 100, in a window | 100 / 105 | 0 (most 23) | 0 |
| 5120, headless | 5120 / 5120 | 5 (most 76) | 0 |
| 10240, headless | 10240 / 10240 | 173 (most 137) | 0 |
| 10240, headless, DS Yoshi Falls, build x12 | 10240 / 10212 | 1457 (most 252) | 0 |

**The last row's route point.** Past 255 racers every CPU gets the route point ahead of its slot
(`start_route.cpp`). Racers 0 to 11 were left out as "the game's own 12 slots at the front", but they start
last: the CPUs next to the player at the very back kept point 0. They get theirs now. This changes results
past 255 racers; `MKW100_TEST_START_SKIP12=1` leaves them out again, to compare with older ones.

**Smaller fields (30.12).** The route point ahead and the first goals (`SetGoals`, below) were only for races past 255 racers. The road
grid of a smaller field reaches round bends too, and there every CPU drove straight at point 0. Now both apply from 13 racers on when the
race has the road grid, which every race with a player in it has. Racers put back in the first 600 frames, 255 racers, one run each, Mac
M5 Pro, headless, `MKW100_TEST_ROAD_GRID=1 MKW100_TEST_START_WINDOW=600 --lockstep`:

| Course | Before | Now |
|---|---|---|
| Wario's Gold Mine (0x07) | 58 | 27 |
| Rainbow Road (0x0D) | 72 | 31 |
| Bowser's Castle (0x0C) | 1 | 1 |
| GBA Bowser Castle 3 (0x1E) | 8 | 4 |
| Luigi Circuit (0x08) | 0 | 0 |
| Wario's Gold Mine, karts pass through each other (`MKW100_TEST_FAR_PAIRS=1`) | 41 | 0 |
| Rainbow Road, karts pass through each other | 35 | 0 |

So nobody drives off the road at the start by themselves any more on these two courses; those who still fall are pushed. Over the first
1200 frames the gain is small (Wario's Gold Mine 168 to 152, Rainbow Road 173 to 159): many are pushed off at the next bend instead.
On all 32 tracks together (31.12, based on 1.2.0, the same options) 325 racers were put back before and 286 now. Besides those two tracks
GBA Shy Guy Beach gains (16 to 2). SNES Ghost Valley 2 is a little worse: 26, 43, 72 and 63 before and 27, 51, 70 and 90 now with 120,
200, 240 and 255 racers. Nobody falls there when karts pass through each other, before or now.
Results of 13 to 255 racers on the road grid change with this, so in an online race everyone needs the same version. The block grid of
CPU-driven test races and races of up to 12 stay as they were. `MKW100_TEST_NO_START_ROUTE=1` with `MKW100_TEST_START_STRAIGHT=1` gives
the start as before, to compare.

## The start grid of 10240 on every course (23.12)

A grid test: `MKW100_TEST_GRID_FOR=10240` lays out the grid of a 10240-racer field and puts a smaller field on
every 20th place of it (512 racers), so one course takes a minute and a half. `[start-check]` then counts
who respawns in the first 1200 frames (with the place they left the road at), who never leaves the grid, and whose
place is not the one they start in.

**One way round the lap.** At a fork the grid took the first path back, whatever it was. On Rainbow Road, Dry
Dry Ruins, Koopa Cape, DS Delfino Square and DS Peach Gardens that was a shortcut CPUs only take with a mushroom (route
point setting 1 = 1); on DS Peach Gardens it ended in a path of one point, so a field that needs closer rows got
no road grid at all. Now it is the first path without an item that comes from the start line (`FindRouteWay`,
`start_grid.cpp`).

**Rows end at walls.** The rows went on as far as there was floor. On DS Yoshi Falls a third of the
lap has grass outside the invisible walls, and the outer lanes stood there.

**Two closer spacings**, 0.55 and 0.5 of the usual one, for courses where 10240 do not fit at 0.6: that is Wario's
Gold Mine only (8,600 places at 0.6, 12,300 at 0.5). Worked out from the course files; the smallest others are
Rainbow Road (10,270), SNES Ghost Valley 2 (10,830) and Koopa Cape (11,050) at 0.6.

**A route point behind a wall.** Where the road splits, a CPU picks a branch and drives to its points one after the other. In a crowd
many are pushed onto another branch and kept heading for the old one: on Coconut Mall's upper floor one pushed against the rail between
two corridors for a minute (10,000 racers, 25.12.2026). Past 255 racers every CPU is looked at once a second (`cpu_way.cpp`). One that
has hardly moved for two seconds and has a wall within 1000 units on the way to its point gets the next point ahead that it can drive to
(floor all along, no wall), set by the game's own function for a respawn. The log counts them (`[cpu-way]`); `MKW100_TEST_CPU_WAY=0`
only counts, `=none` does not look. Looking changes nothing in the race: what the collision code keeps between two calls is put back
(`KartScratch::Kept`). Without that, the first look of a frame fixed the place of the escalators before they had moved.

**Which way at GO.** A CPU drives straight at its route point, with a sideways offset that the game takes from
the grid column (left, middle, right). In a grid as wide as the road every row crossed itself. The offset is the
slot's own place across the road now. Where the straight way to the route point leaves the road (inside a bend), the CPU
gets a first goal of its own on the route's line (`SetGoals`): looked for 1300 to 3500 units ahead, with 250, 180 or 100
units of floor to spare on both sides for 4500 units.

**The checkpoint of a row.** The game looks for a racer's first checkpoint outward from the start line, from
above. On 17 of the 32 courses parts of the road pass over each other (26% of the lap on Maple Treeway, 24% on GCN DK
Mountain, 9% on Rainbow Road), and a racer there could get the other road's checkpoint and a place far from its own. The
grid follows the checkpoints back from row to row now and gives each racer its row's (`StartCheck_RacerSetup_80534194`; since 1.2.1
that of its own slot, from 13 racers on).
It also uses the checkpoints' real links: the records' own "next" is missing where paths split, which made quads
across the course and left holes in the grid.

**Held until GO.** A kart that is put down on a banked stretch of the road can get a push from the slope, and until GO a
kart falls at only 1.3 units a frame. On DS Yoshi Falls four light bikes of 512 floated off the inner edge of the first bend at
15 units a frame, up to 6,500 units away, and dropped at GO. The checks above missed them: their roster has other
vehicles there. Until GO a kart stays within 60 units of its place now (`BeforeGo`, `start_route.cpp`), on the road
grid from 13 racers on. (Until 1.2.0 past 255 only: of 255 racers 79 moved more than 100 units before GO on all 32 courses
together, up to 1,865 on Wario's Gold Mine.) `[start-check] before GO` logs how many karts moved and how many are off the road:

| 512 racers on the grid of 10240, DS Yoshi Falls, mixed roster | Moved more than 100 units | Off the road at GO |
|---|---|---|
| Let go (`MKW100_TEST_START_SLIDE`) | 10 (farthest 6,500) | 4 |
| Held | 0 (farthest 79) | 0 |

| 512 racers on the grid of 10240, first 1200 frames | Yoshi Falls: respawned | Rainbow Road: respawned | Rainbow Road: more than 50 places off |
|---|---|---|---|
| The game's columns (build x9) | 7 | 80 | 33 |
| Lanes (x9) | 12 | 77 | 33 |
| Lanes and first goals (x10) | 4 | 83 | 33 |
| Rows end at walls, no mushroom paths (x11) | 7 | 74 | 40 |

On Yoshi Falls nobody falls in the first 200 frames after GO, and nobody starts more than 15 places off. What is left on
Rainbow Road is no fault of the grid's places: CPUs fall off that course all through a race, with 12 racers as with 512 (about once a
lap each, see "Rainbow Road" below).

**Forks and jumps.** At a fork the rows go across all branches, but every CPU got the grid's own way as its first goal. On Rainbow Road
9 of 512 stood on the other branch, drove into the wall between the two and stood there until the game put them back after 13
seconds; a CPU takes the branch it stands on now. And no kart makes a jump from a standing start: 10 fell into the gap behind the
ramp before the hairpin, from up to 2,500 units before its edge. No rows stand within 3000 units before a gap of 300 units or more now,
unless a jump pad throws the karts over it.

**Not it: the start phase.** For the first 8 seconds the game gives every CPU the first speed of its table (0x80742C0C, the speed
groups' start phase), which is meant for a start straight, and the first run suggested that CPUs fall off Rainbow Road's last bend
because of it. Leaving it out changed nothing: 139 falls in the first 1260 frames after GO without it, 132 with it (512 racers).

**The scripted driver.** `--race-auto` steered at the middle of the checkpoint two ahead, which cuts across bends: on DS Yoshi
Falls, from the last of 10240 places, it fell off once and finished last of 512 in 1:27.6. `MKW100_AUTO_ROUTE=1800` steers
at the point 1800 units ahead on the CPU route: 505th in 0:57.8, no fall (2500 units: 1:01.6). Without the switch the driver is the old one, so
older results stay comparable. `--race-gp` ran on Luigi Circuit whatever `--race` said (a Grand Prix takes its course from the
cup); its first race keeps the course of `--race` now.

**Checks of build x14.** 12 and 255 racers give the same results as main (`fa906b50b69477e8`, `99dbedf912f09a68`), 255 also with
frame buffers of 5% of their size. A Grand Prix of 512 racers from the 10240 grid on DS Yoshi Falls: all placed and
timed, the player from last to 456th in 0:53.551, 5 respawns in the first 1200 frames. 300 racers on Luigi Circuit with the switches
below give one and the same race with builds x6 to x10 and another one from x11 on: the rows on the start straight end at
the walls since then.

**All 32 courses (24.12., builds x24 and x25).** The same test, 512 racers spread over the 10240 places, on every course: all 10240 places fit
everywhere, nobody stays on the grid, nobody starts over the line, and nobody is more than 50 places off, except one on DK Summit. The grid
takes 55% of the lap on DK Summit and practically all of it on Coconut Mall. Who respawned in the first 1200 frames, of 512:

| Course | Respawned | Grid, of the lap | Course | Respawned | Grid, of the lap |
|---|---|---|---|---|---|
| Rainbow Road | 78 | 89% | Koopa Cape | 22 | 97% |
| SNES Ghost Valley 2 | 75 | 86% | N64 DK's Jungle Parkway | 21 | 95% |
| Wario's Gold Mine | 74 | 97% | N64 Sherbet Land | 12 | 72% |
| GBA Bowser Castle 3 | 50 | 70% | Toad's Factory | 10 | 82% |
| Maple Treeway | 43 | 93% | Dry Dry Ruins | 10 | 69% |
| Mushroom Gorge | 37 | 83% | DK Summit | 7 | 55% |
| Bowser's Castle | 33 | 74% | GCN DK Mountain | 4 | 91% |
| N64 Bowser's Castle | 30 | 93% | the other 16 | 0 to 3 | 67 to 100% |
| Grumble Volcano | 25 | 95% | | | |

They fall in the bends and at the gaps where CPUs fall in any race, not at the start. One small thing is left: on Koopa Cape the rows on the
grass near (-10500, 25400, -55500) lead 8 of the 512 against a wall, and the game puts them back after 14 seconds.

**What the test found.** Three courses failed for one reason: course objects that read the racer count as a byte, which is 0 at 512, 1024 and
10240 racers. The Chain Chomps of Mario Circuit and GCN Mario Circuit look at one racer a frame, (i + 1) % count, and ran past the last kart
(unmapped reads, on GCN Mario Circuit a crash). The leaves of Maple Treeway make an effect for each racer, made none, and crashed at the first kart that
touched them. A scan for loads of the count that are not in `array-sites.txt` found about 30 more that did less harm (touch flags that were never
cleared, cannons, Cataquacks, the thunder cloud's next holder); all are sites now. The leaves and the chimney smoke read at most 256 (`loadhook 2`):
only racers with a screen use their effects, and 10240 for each of 67 objects would take 170 MB.

**Checks of build x25.** The three courses that failed run through the test without an unmapped read, and so do Moonview Highway, GCN Peach Beach, DK
Summit, GCN DK Mountain and N64 Sherbet Land, whose objects changed as well. 12 and 255 racers give the same results as main. Four races of 512 and 1536
racers give the same as before the change, and with `[local_vs] crowd_through` off the race is the one of `MKW100_TEST_CROWD=0`.

**The whole field loads on all 32 courses (24.12., build x31).** With 10240 real racers instead of 512 on their places, 11 courses had run out of
memory while loading (build x25: "out of memory: size=124" with the arenas full, on courses 03, 04, 0a, 0b, 0c, 0e, 0f, 10, 13, 14 and 15). The splash models
(5.56 KB a racer, 54 MB together, on courses with water, lava or quicksand) were a large part that hardly anybody misses: past 4096 racers only the
first 4096 have them (`EffectPlayer_FewerSplashes_8059092c`, `effect_groups.cpp`). Now all 32 load, in 30 to 54 s, with 4.6 GB at most for the whole game. Checked up to the race scene's first update (`MKW100_TEST_LOAD_ONLY`), not raced.

**Every road, and the counter's order (31.12.2026, for 1.2.1).** Where the road splits behind the start line the rows stood on one branch
only. Now the other roads get rows too, all that need no item (`BuildRoadGrid`, `RoadRows`): the grid's own way first, then each other road
from where it joins, as far back as the own way goes, but not within 400 units of a place that is there already, as many a path of the route
is only another lane of the same road. The field is that much shorter. Not in a field that its own road holds in 3500 units, and only with
the first goals from the slot (`GuidedStart`, from 13 racers on, see "Smaller fields" above): without them a CPU drives straight for the
route's first point, whatever road it stands on. Read from the track files, Wario's Gold Mine has a second road 1,100 units behind the line,
within the field of 100 racers; 11 of the 32 courses have one within that of 1,000 and 20 within that of 2,500 (Grumble Volcano 15,200 units
back).

All places are then given out by the game's own lap progress, which the place counter goes by (`Checkpoints::Progress`, in the game's single
precision): every depth of checkpoint groups has the same share of the lap, every checkpoint of a group the same share of that, however long
they are, and in a checkpoint it is how far a kart is between its line and the next one's. Until 1.2.0 the places went by row and lane, and
neighbours in a row, or rows in a bend, are often the other way round for the game: at the countdown 192 of 1,000 racers on GCN DK Mountain
were more than 50 places off, at most 241. This order counts from 13 racers on.

`[start-check] places at the countdown` says how many are off at all, by more than 5 and by more than 50 places. To compare:
`MKW100_TEST_GRID_ONE_ROAD` (no other roads) and `MKW100_TEST_GRID_ROW_ORDER` (places by row and lane); both together lay the grid of 1.2.0
past 255 racers. For 13 to 255 it takes `MKW100_TEST_START_NO_RUN_UP`, `MKW100_TEST_START_SLIDE`, `MKW100_TEST_START_STRAIGHT` and
`MKW100_TEST_NO_START_ROUTE` as well.

Test switches: `MKW100_TEST_START_STRAIGHT` (no first goals), `MKW100_TEST_START_COLUMNS` (the start as before: the game's
offsets, no first goals), `MKW100_TEST_GRID_SQUEEZE`, `MKW100_TEST_START_SLIDE`, `MKW100_START_TRACE=<racers>` (their
positions from the pan on).

## Loading a big field (23.12)

`MKW100_TEST_PROFILE_LOAD=<file>` on build x6, 10240 racers, Luigi Circuit, headless: 690 s from the start of
the race scene to its first update.

| Part | Time | Why | Now |
|---|---|---|---|
| Kart files | 150 s | `ArchiveMgr::LoadKartArchive` 0x80540E3C hands each racer's file to the loading thread and waits for it frame by frame, at least 1/60 s per racer, though nearly all only mount a shared copy | a shared copy is mounted at once (`kart_archive_share.cpp`) |
| Finding memory | about 470 s | `AllocFromHead_` 0x8019899C walks a heap's free list from its start for each of 4.3 million blocks, in up to four heaps; the list grows with every racer's gaps | an index of the free blocks, the same blocks given out (`heap_free_index.cpp`) |
| Hiding models | 35 s | `ScnGroup::Remove` 0x8006ECF0 moves every model behind the one taken out, one at a time | one move of the rest (`scene_groups.cpp`) |
| The rest | about 35 s | | |

Build x8, 5120 racers: the race scene is built in about 10 s, its 2,227,529 allocations take 192 ms. At 1024
racers the first heap's allocations went from 1002 to 85 ms, and the race is the same one: 1200 frames give
result `1c1fea3aac81f90d` and trajectory `1eaa589a60d056a1` with x6 and with x7.

Build x12, 10240 racers, DS Yoshi Falls, headless: loading takes under a minute, the pan over the grid 2.5
minutes (171 updates) and the countdown 3.5; the whole run to 10 frames after GO, with every racer's
result, 7.5 minutes. The game uses 4.7 GB, and 634 of the 704 MiB of extra guest memory (Luigi Circuit:
573; the course decides, about 6 KB more per racer).

`MKW100_TEST_HEAP_VERIFY=1` compares every search with the game's own walk and every change with its whole
list, and logs the count (`[race-heap] free index`): 843,341 comparisons at 512 racers, none different. A list
that changed outside the four wrapped calls (a heap of one block that the game writes itself) is read again
from the start, logged as `out of step`.

The sampler itself hung the game once: it stopped the game thread inside an allocation, with the process
heap's lock held, and then grew its own list. It makes room before it stops a thread now (`test_profiler.cpp`).

## The heap behind the finish line (23.12)

The first full race of 10240 (Yoshi Falls, 1 lap, in a window, recorded) got to the line and no further.
The player, last on the grid, came through at 1:22.6 as 10238th; by race frame 4600 all but 416 karts stood
within 6000 units of him in one heap just past the line. That heap also stopped the clock: 14.7 million
kart pairs to check a frame instead of about 107,000, 0.18 steps a second instead of 1.27.

It was the lap count setting (`race_laps.cpp`), at any field size. With a set lap count (F10 "Laps",
`--race-laps`) the game's end-of-lap code runs with the competition bit of the mode flags, the only way it
reads another count than 3. The same code ends a racer's race (`RaceinfoPlayer::EndRace`, 0x805347F4), and two
functions below it test that bit as well: 0x8058F04C, which in a Grand Prix gives a finished kart of a
competition the state in which it ignores its buttons (Kart::State +0x14 bit 0x40000), and
`GMDataVS::CanRaceEnd`, which ends a VS race by another rule. The CPU driver of a finished kart went on
pressing the accelerator, at 80% speed as the game means it to, and the kart rolled to a stop within 5 seconds
and 4000 units; the player's own kart did the same. With 12 racers that looks like parking; at 512 most
of the finishers stood in two heaps, and past a few thousand no one gets through. `EndRace` now runs with
the race's own flags (`RaceLaps_EndRace`).

| Finished racers at race frame | 2100 | 2400 | 2700 | 3000 | 3300 |
|---|---|---|---|---|---|
| before: finished, of them standing | 85, 39 | 195, 148 | 272, 246 | 334, 304 | 427, 377 |
| now | 87, 0 | 205, 0 | 271, 3 | 339, 9 | 431, 5 |

(512 racers on the grid of 10240, Yoshi Falls, 1 lap, headless.) A race with the lap count left alone was
never affected (12 and 255 racers: the same hashes as before), and neither was Retro Rewind, which leaves
these hooks out.

The place counter was right all along. Karts that have finished are ahead of everyone who has not, so
driving past parked finishers gains no place: in the 512 race the player, last on the grid, reaches the line for
the first time as 493rd with a lap still to go, while the leaders finish there, and stays between 441st and
505th until his own finish. Nor were they karts that had fallen off before the start: before GO 4 of the 10240 moved
more than 100 units, none was off the road, and of the 120 respawns logged in the first 20 seconds none came
back near the line. (The 4096 build of 22.12 did not hold the karts in their places until GO yet; there karts
did fall off during the countdown and were put back at the line's own respawn point.)

`MKW100_TEST_POSITIONS=<every N race frames>` with `MKW100_TEST_POSITIONS_FILE=<path>` writes every kart's place,
speed, driver state and target to a file, 40 bytes a kart (`position_trace.cpp`);
`MKW100_TEST_FINISH_TRACE=<racer>` logs one racer's buttons on their way from its driver to its kart, 200 frames
from its finish on.

## Rainbow Road with a big field (23.12)

The opposite of Yoshi Falls: a long lap, no walls. Tested headless with builds x20 and x21 as a Grand Prix of one lap,
mixed roster, the road grid of 10240: 512 racers spread over it, and 2048 on its last 2048 places, which are as close together as a
full field and have the player's kart among them, last.

**The test driver.** `--race-auto` presses the pad for racer 0 and falls off this course again and again (54 falls in 11 laps
of 12 racers). `--race-cpu` hands racer 0 to the game's own CPU driver, with the player's camera and race display; it needs
`MKW100_TEST_ROAD_GRID=1`, or past 12 racers the grid is not the one on the road.

**Falling is the game's own.** CPUs fall off about once a lap each, whatever the field:

| Racers | 12 | 512, spread over the grid | 512, spread, to the end | 2048, packed |
|---|---|---|---|---|
| Falls per racer and lap | 0.82 | 0.93 | 0.98 | 1.36 |

A fall takes about 370 frames in every field: 120 down, 150 until the kart drives again, 100 until it is back at speed. Nobody
stands for longer than that anywhere on the lap, except on the banked outside of the narrow part after respawn point 7, where karts
that run up the bank into its wall slide back down, 1 to 2 seconds.

**Respawn places.** The game puts karts back on twelve places behind a respawn point (`respawn_point.cpp`: three rows 300 apart, four
columns), chosen by racer number. In the packed field 721 of the first 954 (76%) would have come down where somebody had been put
within the last 200 frames, up to 14 on one place; close to the camera they push each other off. Past 255 racers a respawn point has
up to 96 places (`StartGrid::RespawnPlaces`): twelve rows and eight columns, only where the road goes on at its height
without a gap or wall, 200 units from its edge, with free room above. A kart gets the nearest one nobody was put on in the last 200 frames:
4% share one. `MKW100_TEST_RESPAWN12` keeps the twelve. Up to 255 racers nothing changes.

**The crowd round the player.** The first full race here (rr10240-full, build x22, 23.12) had to be stopped at race frame 4,513. The
player, last at the start, was 9,963rd at frame 908; from frame 2,160 on it stood in a crowd of 400 to 950 karts within 3000 units
and got nowhere until the end, back in 10,237th place, while the rest of the field drove on (middle of the field: 1.16 laps). Far karts drive through
each other (see "Far-pair kart collision skip"), so they came to the camera in any number and on top of each other, became solid there
all at once, threw each other into the air and filled the road.

Build x23 let a kart that comes near the camera, or has stood for a second, pass through others until none was within 120 units. Not
enough: in the next race (rr10240-b) the player stood again from frame 4,100 to 5,400 (0.23 to 0.29 laps), in a pile up to 1,000 units
high. Karts push each other from about 200 units on, so a crowd whose karts are more than 120 apart still packs solid. Now a crowd is
told by its density: how many other karts are within 250 units of one (from the position traces):

| | middle kart | 90% of the karts have at most | share with 5 or more |
|---|---|---|---|
| 512 racers, two laps on DS Yoshi Falls | 0 to 2 | 1 to 7 | 26% at the start, 0 to 11% after |
| 10240, within 3000 units of the player, frames 2,400 to 4,200 | 2 to 4 | 5 to 10 | 16 to 47% |
| 10240 with all bumping off, frames 5,400 to 9,900 | 4 to 14 | 8 to 22 | 32 to 89% |

A kart with six or more others that close, and every kart that close to such a one, passes through others until at most two are left and
none is within 120 units (`far_pairs.cpp`; F10, "Karts in a crowd: Drive through each other", `[local_vs] crowd`; `MKW100_TEST_CROWD=0` turns it off in tests). Karts in a star, a mega mushroom or a Bullet Bill
hit as always. Not run yet at 10240.

1536 racers on the last grid places of 10240, Rainbow Road, the player in the middle of them (j0/j1), to race frame 1800:

| | the player's lap count, 300 to 1800 | place at 1800 | near karts standing |
|---|---|---|---|
| no crowd rule | 0.157 to 0.178 | 1485 | 44% |
| build x23 | 0.157 to 0.178 | 1467 | 42% |
| build x24 | 0.158 to 0.299 | 882 | 24% |

512 racers, two laps on DS Yoshi Falls: about the same share of near karts standing as before (12%). 12 and 255 racers keep main's hashes.

**Push apart, or always solid (28.12.).** The rule above ends for a kart only when at most two others are within 250 units, which
karts on the same line never reach: a train of karts inside each other can last the whole race. Two causes in the game's own driver
(`AI::ENPTController`, 0x8073CF00 and 0x8073C394): at each route point a CPU's distance from the middle of the road is cut to the width there, so
one narrow stretch puts all on one line; and it only changes to another of twelve places across the road if one is free, which in a big field
none is. "Karts in a crowd" (F10; `[local_vs] crowd`) has three ways now; the default is `"solid"` (measured below). `"through"` is the rule above. `"push"`: passing through is for karts in a jam (standing for 60 frames, or below 20 units a frame for 40 in the thick of a
crowd) and for those that come from far away; they are moved apart sideways, at most 4 units a frame, only on a floor and only where 130 units to
that side there is one, and are solid from 150 units on. Each CPU also goes to a lane of its own over the next route points, 150
units a point (`FarPairs_Lane`; near the camera or not, no search). `"solid"`: always solid near the camera. The old `crowd_through = false` counts as solid.
All three only from 600 racers on (`LocalVs::kCrowdRacers`); with fewer every kart is solid everywhere.
`MKW100_TEST_CROWD=push|through|solid`, `MKW100_TEST_LANES=0`. `[far-pairs] crowd` in the log, every 600 frames of the race: how many
karts near the camera are inside each other (less than 100 units apart), how many times, for how long, and how many stand.

Measured 28. and 29.12.2026 on the real start grid with items, two laps, the player last on the grid, before the array sites of "Racer 256 took
itself for racer 0" were added. "Stood" is the player's and the average racer's time standing, "inside" the karts near the player that are
inside another one, on average. One race each:

| Racers, course | Rule | Stood, player / average | Inside / near the player | Player's laps | Falls |
|---|---|---|---|---|---|
| 1,024 Yoshi Falls | through | 4 s / 3.4 s | 5.85 | | |
| | push (30) | 0 / 3.5 | 4.95 | | |
| | solid | 0 / 2.6 | 1.46 / 43 | 2.00 | 135 |
| 1,024 Rainbow Road | through | 10 / 10.8 | 2.13 | | |
| | push (30) | 8 / 10.5 | 4.36 | | |
| | solid | 10 / 11.2 | 1.45 / 42 | 1.20 | 2,494 |
| 5,000 Yoshi Falls, 120 s | push (12) | 11 / 3.4 | 11.15 | | |
| | solid | 2 / 3.5 | 5.15 | | |
| 10,240 Yoshi Falls, 90 s | push (30) | 8 / 3.4 | 95 / 315 | 0.85 | 2,823 |
| | solid | 4 / 3.6 | 51 / 271 | 1.47 | 2,527 |
| 10,240 Rainbow Road, 90 s | through | 6 / 5.9 | 67 / 198 | -0.24 | 12,828 |
| | solid | 10 / 6.8 | 74 / 327 | -0.77 | 16,203 |

(The player's laps: the game's race completion minus 1, below 0 before the first crossing of the line.) At 10,240 nobody stood longer than 30
seconds with any rule. On Yoshi Falls 7,979 were home after 90 s with solid, 8,338 with push. On Rainbow Road all rules still have a big jam at
the end; solid has about a quarter more falls there, and as many racers without a lap (8,712 against 8,532). Far fewer karts are inside each
other with solid at 1,024 and on Yoshi Falls, so it is the default.

Again with those array sites (solid, 1,024 racers, one race each): Yoshi Falls: stood 2 s, average 2.9 s, inside 1.98 of 70, 144 falls, nobody
without a lap. Rainbow Road: 7 s, 11.4 s, 1.27 of 34, 2,505 falls, nobody without a lap. Not worse, so the rule stays.

The limit, every kart solid everywhere on Rainbow Road, racers without a lap after 150 s: 504: 2, 600: 14, 750: 104, 999: 313 (0 with the old
rule); so 600. Speed on Luigi Circuit, steps a second: 504 21.3 and 20.5; 750 13.9 and 14.0; 999 10.7 and 10.4, with far karts passing through
12.1 and 13.2; 1,024 through 12.0 and 12.2, solid 11.5 twice (about 5% slower).

**The first whole race at 10240** (rr10240-b, 23.12, build x23, Rainbow Road, one lap, recorded; Dry Bowser on the Piranha Prowler, driven by
the CPU from the last place): 11,092 frames in 3 hours 24 minutes, 0.9 a second. All 10240 racers have a time and a place, none out of
order: 1st 1:04.482, the player 10,051st in 3:05.040, last 3:58.520. The game used 5 GB. It is no test of the crowd rule: from frame 5,378 on
kart-to-kart bumping was switched off from outside (`MKW100_TEST_FAR_PAIRS`' distance set to 100 in the running game), and the player was given
stars, Bullet Bills, mega mushrooms and bob-ombs. Two faults at the end: the winner's "+12800" showed as "+1280" (the text box had room for
five characters; `LocalVs_TextRoom_805cdbe4`), and a fatal error window as the recorded race closed, after the video was complete (0x6BF,
an error number that Windows' own code raises and handles itself; `SehLogger` in `main.cpp` took it for a crash).

**How long a full race takes.** Karts that are both far from the camera do not collide, so a dense
field makes no jam by itself: in the packed field a racer without a fall drove its first 0.85 laps in 2,700 frames (middle of 919),
with one fall in 3,400, with two in 4,000. The last of 10240 starts 0.05 of a
lap past the line, a lap down on the leaders, so it drives almost two laps (0.05 to 2.0).
The run was ended by hand at race frame 6990: 218 racers had finished, none of them stood behind the line. 2048 racers ran at 4.1 steps a
second from start to end. Not run: the same race with the game's twelve respawn places, to compare.

## Minimap past 1500 racers (22.12)

The map was empty at 2048. A marker's depth is `racers - 0.1 x place` (`CtrlRace2DMapCharacter::
CalculatePosition` 0x807EB3CC): 1843 to 2048 there, read from the running game, all in front of what
the 2D screen shows, while 1024's still fit. Past 12 racers the places share a 12-racer race's
depths (`TeamUiMapDepth`). The map's methods also skipped `team_ui.cpp`'s wrappers since online play
(`Netplay_MapUpdate` and the two like it called the translations directly), so the team colours on
the map were never applied; main has this too (fixed there by pull request 23). A picture of
r2k-gp2048d's window shows the heads at 2048.

## Finish order past 255 racers (22.12)

At 2048 some places had a faster time than the place before: 296 neighbouring pairs in r2k-gp2048b,
up to 15 ms. The game ranks finished racers by `0.01 x racer number + (6000099 - time in ms)` every
frame (0x805336D8), so past 100 racers the number outweighs a millisecond, up to 20 ms at 2048. That
gives the order of all but 10 of about 2000 neighbouring pairs in two races; those 10 miss by under
1 ms, not explained. Past 255 racers the number's part now stays below 1 ms (`race_positions.cpp`).
From 101 to 255 it is the game's, off by 2.5 ms at most, so the 255 hashes stay. Sorting the racers
that finish in one frame (`FinishOrder`, w42) was not enough: r2k-gp2048c still had 52 pairs, up to
13 ms, because the next frame's ranking undid it.

Since then no neighbouring pair is out of order: 1024 (r1k-gp1024-w43) and both 2048 races below.

r2k-gp2048d (w44, items, 1 lap, menus): two races of a Grand Prix with the results pages between
them, exit code 0, every racer placed and timed in both, 37.5 minutes in all, 7 start respawns each.

| Race | Course | Frames | Result | Trajectory | Grid |
|---|---|---|---|---|---|
| 1 | Luigi Circuit | 3956 | `6807c6752039c79e` | `c33128c1202393f8` | 171 rows, 60,200 units |
| 2 | Moo Moo Meadows | 2919 | `f8a18532e45821d2` | `36660a78e2be8793` | 196 rows, 68,950 units |

12 and 255 racers keep main's hashes in the same build. Not verified at 2048: other courses, 3 laps,
the award ceremony.

## Start grid past 12 (22.12)

The road grid (`start_grid.cpp`) lays rows back along the CPU route, measures each row's road with
the checkpoint quads, the fall-boundary AREAs and the course collision (`CourseMgr::IsColliding`
0x8078F500), and stands karts on the floor found. Past 255 racers (since 30.12 from 13 on) each CPU takes its slot's route
point and `ENPTController::Init` runs again (`start_route.cpp`). 1024 racers, Luigi Circuit: 0
start respawns (52 before). Rainbow Road still loses most far-back karts over the edge after the
start, at 200 racers too; not solved. (Since 23.12 none is off the road before GO, see "Rainbow Road with a big field".)

**On the road while there is room (24.12., build x32).** The rows went out to the walls whatever the field, so 100 racers had karts on the grass
on 10 of the 32 courses (31 on GCN Mario Circuit, 30 on Bowser's Castle, 23 on N64 DK's Jungle Parkway, 22 on GCN Peach Beach, 20 on Mario Circuit, 18 on Dry
Dry Ruins, 14 on Luigi Circuit, and 7, 4 and 1). Now the grid is first laid without the off-road kinds (KCL 0x02 to 0x04), and kept if it
takes no more than half of the lap (`kGridRoadPart`). 100 to 1024 racers fit that way on every course, with nobody on the off-road: 100 in 9 to 17 rows, 1024
in 86 to 191 rows, 11 to 30% of the lap. So do 2048 on 26 courses, 3072 on 15, and 4096 on GCN DK Mountain only. A field that needs more gets the
grid it had, off-road included; 10240 always does. In races of 100 on six courses no more karts fell than before, and the three courses that had nobody on the
grass (DK Summit, DS Peach Gardens, Rainbow Road) give the same race to the bit. Results of races on this grid change wherever the field now stands elsewhere; `MKW100_TEST_GRID_OFF_ROAD=1` lays the old one, to compare.
`MKW100_TEST_GRID_COUNTS=<racers>,...` lays the grids of these fields too and logs them. Races of the CPU-driven tests stand on the block grid and are
the same as before.

## Far-pair kart collision skip, on from 1,000 racers (22.12, limit moved 28.12)

**From 1,000 racers on since 28.12. (not built or run yet), past 255 before.** With 256 to 999 racers all karts are solid now, near and far from the
camera, and "Karts in a crowd" does nothing. At 512 the skip had saved nothing measurable, and karts had 0 to 2 others close by outside
the start. So every hash below for 256 to 999 racers is of the old rule; `MKW100_TEST_FAR_PAIRS=3000` gives that one back, to compare.

**Results past 255 racers change on purpose.** Two karts that are both more than 3000 units from
every camera no longer test each other for kart-to-kart collision (`far_pairs.cpp`; how it works and
what it saves: [fps-limits.md](fps-limits.md)). It is on by default (see above for how many racers) and off online,
where every PC must simulate the same race. Up to 255 racers nothing changes.

The hashes recorded in this file past 255 racers were made without it. To compare with them, set
`MKW100_TEST_FAR_PAIRS=0`.

Since 23.12 the search for the karts near a kart (`SearchUnit`, `entity_manager.cpp`) leaves these pairs out itself
(`FarPairs_Units`), with the same races as before: 512 racers on Rainbow Road's 10240 grid `458da039d663b4d3` /
`3f930c157617fa3d` with builds x21 and x22, 12 and 255 main's hashes. `MKW100_TEST_FAR_PAIRS=0` turns that off too. `MKW100_TEST_PERF=<frames>` above 120
sets how long a performance run is, for fields where 1200 frames take a quarter of an hour.

Checked on the merged build (bd5533d, course 0x08, headless, CPU racers):

| Racers | Result |
|---|---|
| 12 | main's hashes |
| 255 (items, cfg255) | main's hashes |
| 512 (items, 1 lap, road grid) | races to the end, all 512 places: `5430436a683a6f6a`, trajectory `e8419da8bd8cdde1`, race frame 2227 (495 of the times given by the forced finish) |
| 1024 (1200 frames, road grid) | no crash, 8.2 Hz; all 1024 karts looked at, 94% of the pair checks skipped |
| 2048 (1200 frames, road grid) | no crash, 4.1 Hz; all 2048 karts looked at, 98% of the pair checks skipped |

Not checked: the hashes past 255 with the skip set to 0 on this build, the gain at 2048 (no run
without the skip to compare with), 4096 racers, and how far karts look on screen.

## Finding sites

Two diagnostic site lines make a tracing build when added at the top of `array-sites.txt` (after
the two comment lines); the committed list has neither. Builds w1 to w10 had both, w11 is the
first normal build.

- `!trace-trunc` (env `MKW100_TRACE_TRUNC=<file>`): every byte extract, `extsb` and unlisted byte
  store that cuts a value of 0x100 to 0x7FF.
- `!trace-wide` (env `MKW100_TRACE_WIDE=<file>`): every unlisted load or store that touches a byte
  holding a kept value.

The scripts used here (`gen_trunc_sites.py`, `analyze1k.py`, `u8loops.py`, `gen_loop_sites.py`,
`queue1k.ps1`) are in the session notes, not in the repo. `gen_trunc_sites.py` turns a trace's new
byte extracts into `wtrunc` lines, leaving out what the 255-racer trace also shows (cuts of values
that are no racer ids).

## A kart's paint past 255 racers (23.12)

A star, and the frost after falling into N64 Sherbet Land's icy water, change a kart's colours:
`Kart::StarAnmMgr::SetModelColorsImpl` (0x8056BE20) writes them as TEV colour register 1 of every material
of the racer's kart and driver models, in the model file. Past 255 racers that file is shared
(`kart_archive_share.cpp`), so one racer in a star painted everyone with the same vehicle and character.
At 5120 racers most of the field glowed 3 seconds after the start. Only the look: who is in a star, and who
gets hit, was right. racers-1024 has it from build w9 on.

A painted racer's models now get a copy of the file's colours (`ScnMdl` +0x168, where the engine keeps the
colours of a model with colour animations), and give it back when the paint comes off. The copies have
2 MiB, about 1 KB for a racer with low-detail models; past that a racer in a star does not glow. Nothing
else a racer changes on its models is in the shared file: size (mega, shock, crushed), pose and visibility
are in the racer's own objects, a Bullet Bill is a model of its own, full driver models have their own copy
of the face animations' textures, and low-detail drivers have no animations.

## Racer 256 took itself for racer 0 (29.12.2026)

A player in a 5,000-racer race on Bowser's Castle had boost flames nearly all the time without a boost.
Cause: 327 places read the whole racer number and then cut it to a byte for an index, a comparison or a
call, so racers 256, 512, 768 ... worked on racer 0. Traces had not found them, because a trace only shows
what its race reaches: these are boosts from panels, tricks and zippers, damage, stars and lightning, the
respawn picture (Lakitu and the fade), the computer driver's setup and routes, items made for a racer, and
objects that act on the kart that touches them. `scripts/mkw100/racer_cuts.py` follows the numbers through
the code instead and prints what is left; every one it found is now a `wtrunc` line, except 18 that index
tables of fixed size, are packed into bits, or belong to battle and online code. Nothing changes up to 255
racers. Above, races end differently than before.

A whole number must not index a table with fewer entries. The mine carts of Wario's Gold Mine make smoke effects for 256 racers
only, and the first version of these lines read past them: a jump to address 0 at 1,000 racers. Those two cuts stay as they were, and
racers past the first 256 make no smoke (`cc200.cpp`). All the other lines were checked for their table's size, and every course is
raced at 1,000 racers before a merge.

## Start places that face a wall (29.12.2026)

Every kart of a row looks along the route beside it, so just before a bend the outer ones looked straight at the wall (Bowser's Castle, a
player's picture). `TurnFromWalls` (start_grid.cpp): a kart with a wall within 1,000 units ahead looks along its own way round the bend, at a
place 1,300 to 3,500 units further on along the route: the smallest turn with 2,000 units of free road. All others keep their direction, so
only the courses below start differently. `MKW100_TEST_START_NO_TURN=1` only counts, to compare; the `[start-grid] facing` line has the numbers.

The course collision also counts the back of a triangle, up to about 300 units behind it: over a bridge, stairs or an escalator with a wall
as its underside every place "touches" a wall. So a wall is only one whose push is against the way (`WallAgainst`, from the collision info).

Places that faced a wall, by racers, on the courses that have some (course ids in hex):

| Racers | Courses | Places | Still facing one |
|---|---|---|---|
| 100 | 4 | 04: 5, 10: 5, 16: 25, 1f: 1 | 0 |
| 255 | 14 | 16: 29, 13: 16, 10: 15, 1e: 9, others 1 to 6 (01 04 07 0a 0b 0f 14 17 1d 1f) | 0 |
| 1,024 | 21 | 19: 51, 16: 34, 0a: 29, others 1 to 25; none on 00 02 03 05 08 0c 0d 11 15 18 1a | 0 |
| 5,000 | 31 | 1c: 368, 19: 210, 16: 184, 0c: 128, 08: 8, none on 1f | 44, of them 32 on 1c |
| 10,240 | 32 | 1c: 638, 19: 374, 1e: 338, 0c: 245, 08: 21 | 54, of them 40 on 1c |

## Items out at once (29.12.2026)

The game lets 30 items be out or held in the whole race, a number for 12 racers. Over it no box gives triple shells or bananas, and the oldest
items on the road go. A big field is over it a second after the first boxes. F10 "Items out at once" (`[local_vs] items_out`, offline):
`"original"` is always 30, `"field"` 30 for every 12 racers, `"some"` (default) 30 up to 255 racers, then growing to the field's number at 1,000
(about 140 at 504). `ItemLimits_ItemsOut` in item_limits.cpp; `MKW100_TEST_ITEMS_OUT=<n>` sets it for a test. Online always the default.

Steps a second on Luigi Circuit, three laps, real grid, average of two runs that were within 5% of each other, and how many boxes gave a triple shell or banana:

| Racers | 30 | 60 | 90 | 120 | 160 | 250 | 320 | field |
|---|---|---|---|---|---|---|---|---|
| 100 | 59.1, 0.7% | 58.7, 2.9% | | | | 58.6, 2.5% | | |
| 255 | 42.6, 0.4% | 37.5, 1.2% | 35.0, 2.7% | | 34.0, 4.8% | | 35.8, 4.5% | 35.6, 4.5% |
| 504 | 21.6, 0.1% | | | 21.9, 2.3% | | | 20.4, 5.8% | 20.3, 5.8% |

100 racers run at the game's full 60 with any number, so the row says nothing about the cost there. At 255 already 60 items cost 12%, so the
default stays at 30 for small fields.

## What costs FPS (29.12.2026)

Steps a second on Luigi Circuit, three laps, real grid, computer racers, headless, average of two runs taken in turns on the same laptop,
plugged in (Ryzen 7 PRO 6850U). 60 is the game's full speed. The red notes in F10 come from here and from "Items out at once".

| Racers | main (1f14be3) | 1.1.0, defaults | 1.1.0, items don't land | 1.1.0, item rain 10 a second |
|---|---|---|---|---|
| 100 | 59.5 | 59.6 | | 59.2 (one run) |
| 255 | 44.2 | 43.9 | 43.6 | 31.4 |
| 504 | 20.3 | 21.8 | 22.1 | 18.3 (one run) |
| 1,024 | 12.0 | 11.7 | 11.3 | |

Two runs of the same case differ by up to 3%, so main and 1.1.0 are level at 255 and 1,024, and items that land cost nothing that can be
measured. Item rain makes a race of 255 about 30% slower and one of 504 about 15%; with 100 this laptop still has time to spare, so that row
says nothing about the cost there. Always solid instead of Drive through (Crowds) costs about 5% at 1,024.

## Known limits and open points

- Racer 255 is the game's "none" (0xFF) and stays a plain byte, so it can read as "no racer"
  wherever the game checks for 0xFF.
- Traced: the VS race (12 to 1024 racers, CPUs only) and a two-race VS series of 300 with racer 0
  human (results pages, the second race). Menus, Grand Prix (standings, awards), battle, Team VS,
  split screen, online and the packs each need their own trace pass.
- Not acted on: `Effects::Player::Reset` (0x8068ECC0 to 0x8068ED2C) keeps count / 3, 2 * count / 3
  and the count in bytes (+0x114 to +0x116), which `Effects::Player::UpdateInkEffect` compares with
  the racer's place to pick the Blooper ink splash drawn on the kart: past 255 racers some racers
  get a heavier splash (cosmetic); `DriverMgr` race positions (online only); `Kart::Manager::__ct`
  count loads used only in battle (0x8058FBB0, 0x8058FBBC, 0x8058FC20); the finish order kept at `RaceinfoPlayer` +0x52 (0x8053488C, read
  only by the time trial ranking graph); `Racedata::InitCredits` copies of the place fields (the
  credits after a Grand Prix); the VR sum over all racers at 0x8052E870 (online); controller ids
  (`SectionPad`, 0x124: channel and type) and sound ids cut to bytes on purpose.
- Never a `wtrunc` site: `RaceinfoPlayer::EndLap` 0x80534BC8 computes laps - 1 as laps + 0xFF cut to
  a byte; trunc traces of 1-lap races show it (0x100).
- At 512 racers the effect pools (doubled, 300 effects) fill up and some effects are not created
  (cosmetic, logged once).
- Position counter: every place past 12th is composed at run time (`rank_compose.cpp`) from
  `rank_icons/rank_glyphs.bin` (digits and suffixes as 4x ink masks, 1.5 MB), coloured by its share of
  the field (`PaletteFor`; until 25.12 the places to 255th were `rankNNN.tpl` files in green and blue);
  a worker thread composes the asked place. Like the game's own counter, it takes a new place only when it is turned away: one picture is
  asked for halfway through turning away and goes in at the hidden moment, and until it is ready the counter keeps its icon.
  If the place has moved on by then, the counter turns again. `MKW100_TEST_RANK_ICONS=1` logs how often the counter was late
  and what it shows at its first 10 frames of each race. A picture per place
  would be 47 KB each. The overlay counter (used when a race can have no pictures at all: no glyph file or
  no memory; while the first picture is being composed the counter is hidden) packed place and count
  into 8 + 24 bits: 1021st of 1024 showed as "253/1027"; it now uses 16 bits each and four-digit
  widths (`local_vs.cpp`). With `[local_vs] racer_total` (F10, "Racer count under your place",
  off by default) the icon has the racer count under the place, from 13th place on. About 256
  pictures are kept.
- The sound when your place changes hardly ever stops in a big race. `[local_vs] place_sound = false` (F10, "Sound when your
  place changes", on by default) turns it off in any race, at once (`rank_sound_pitch.cpp`).
- The game's sound thread goes before the race and follows the clock. With thousands of karts one of its blocks can take longer than
  the 3 ms it lasts; then the next one is always due and the race never gets a turn again (seen once in a while with 2,048 racers,
  right after GO). So the idle loop lets the sound hold up the race for 50 ms at most (`os_scheduler.cpp`); then sound is left out.
  Not while a race is recorded: there the sound follows the race, and all of it is made. `MKW100_TEST_SOUND_COST=<microseconds>`
  makes every block cost more, to test this.
- Playing it: `--race-auto` drives racer 0 with the scripted test pad (no controller); a plain
  `--race=<course> --race-players=N [--race-laps=N]` boot race, or the menus with Racers set past
  255 (F10 or the VS rules page, `[local_vs] players`), give a human racer 0.
- The race audio manager's `u32 [12]` at +0x4728 (random values its reset fills) is indexed by
  racer at 0x80863EB8 and only read: past 12 racers it reads beyond the object, in main as well.
  Left as it is, since nothing writes past slot 11 (an `objadd` site could give racers 12+ their
  own values).
