# Past 255 racers: what 512 and 1000+ would take

> **Old working notes.** The speeds in this file are from early test builds and no longer true. How fast each size runs today: [README](../../README.md#more-than-255-racers).

Research only, 02.12.2026, branch `research-past-255` (worktree `MKW100-1K`, from main `762e2e1`,
WiiCompiled 0.9.5). Nothing here is on main. The measurements use one diagnostic build (the byte
tracer below) and the normal main executable.

## Verdict

**Go for a separate research build, starting with 512 racers in headless VS.** Nothing found is a
wall. The work is large, mostly in one place, and its risk is in the sites a test doesn't reach.

- **512 headless VS race: about 3 to 4 weeks**, two thirds of it widening the 8-bit racer count and
  ids.
- **1000+: another 1 to 2 weeks on top**, mostly memory (archive sharing is required). It then runs
  at about **8 to 10 simulated frames per second** on this laptop: a 3-lap race takes about 10
  minutes of wall time, headless or windowed. That is the poor frame rate the request accepts. It is
  not something to fix.
- **Menus, Grand Prix, battle, Team VS, results pages, split screen, online and the packs (Retro
  Rewind, Item Fever)** were not traced. Each needs its own trace pass after the VS race works (add
  1 to 2 weeks per group, mostly testing).

| Part | Go? | Effort to 512 | Extra for 1000+ |
|---|---|---|---|
| 1. 8-bit racer count and ids | go, the main job | 2 to 3 weeks | a few days (more truncation sites, more testing) |
| 2. Fixed per-racer capacities | go, mechanical | 2 to 3 days | 1 day |
| 3. Memory | go | 2 to 3 days (bigger arena region) | 1 week (kart archive sharing) |
| 4. Growth with the square of the racer count | go, no blocker | none | none (kart collision about 12 ms of a ~110 ms frame) |
| 5. Start grid | go, must be fixed first | 1 to 2 days | same |

## 1. Where the racer index is a byte

### How it was measured

A new diagnostic build kind, like the existing `!trace-sbyte`:

- A line `!trace-ubyte` in `projects/mkwii/mkw100/array-sites.txt` makes the translator follow
  every `lbz`/`lbzu`/`lbzx`/`lbzux` (after the load) and every `stb`/`stbu`/`stbx`/`stbux` (before
  the store) with a call to `MKW100_TraceByte(value, address | store)`.
  - The code is in `ArrayOverflowSites.TraceByteAccess`. `PpcLifter` calls it after the player-slot
    rewrite, because that rewrite needs a single IR instruction. A first attempt that ran before it
    silently dropped `Racedata::ResetScenarios`, so the game crashed at boot.
- `MKW100_TraceByte` (`array_overflow.cpp`) keeps a flat table over 0x80000000..0x80900000. For each
  site it records:
  - the largest value below 0xFF;
  - how many 0xFF values it saw;
  - 32 value buckets;
  - a call count.
- It writes the file named by `MKW100_TRACE_UBYTE` every 2^24 calls and at exit.
- Cost: almost none. 12 racers finished in 62 s with the baseline hash `fa906b50b69477e8`. 255
  racers with items took 308 s.

Runs: VS with the item exercise on course 0x08, at 128, 254 and 255 racers, plus 12 for the
baseline. All four classified fully. A site is classified as:

- **id**: its largest value is N-1 in every run (127, 253, then 254 at 255 racers). This is a racer
  index or a loop over racers.
- **count**: its largest value is N in every run. This is a racer count or a place 1..N. At 255
  racers a count of 255 *is* 0xFF, so the 255 run confirms these sites by their 0xFF count instead.
- **partial**: its largest value grows with N but not every racer reaches it. Examples: who threw
  or was hit by an item, a Blooper or Spiny target, and the DriverMgr groups.

Classification uses 128 and 254. The 255 run agreed on 85 of 89 id sites and 112 of 113 count
sites.

### Result: 291 sites, 139 functions

The full list, with instruction, field offset and function, is in `docs/mkw100/past-255-byte-sites.tsv`.

| Kind | Sites | Loads / stores | Functions |
|---|---|---|---|
| id | 89 | 69 / 20 | 52 |
| count / place | 113 | 94 / 19 | 69 |
| partial (ids some racers reach) | 88 | 61 / 27 | 47 |

They touch 56 distinct field offsets; 17 sites index byte tables (`lbzx`/`stbx`). The main fields:

| Field | Sites | Who reads it |
|---|---|---|
| Racedata scenario player count (+0x24, u8) | 40 | Raceinfo, RaceScene, RacedataScenario, Kart, Item, Audio, HUD, Mii |
| GM / Raceinfo player rank (+0x20) | 27 + 13 partial | Raceinfo, Kart::Sub, Killer (Bullet Bill), AI, audio triggers |
| RaceinfoPlayer id (+0x8) | 15 | RaceinfoPlayer::Update / EndLap / EndRace |
| Kart pointers/settings player index (+0x10) | 11 | Kart::Player, Kart::Link, Item::PlayerObj |
| Item::Obj owner (+0x6C, +0x6D) | 12 + 17 partial | item spawn, collision, shadows, clipping, Bomb |
| Item::Manager counts (+0x0, +0x10) and Item::Player id/target (+0x18) | 26 + 13 partial | Item::Manager, Red Shell / Spiny targeting, Blooper, POW, Lightning, Thunder Cloud |
| Effects::Sub9d8 rank tables (indexed) and Effects::Player (+0x12E, +0x115/+0x116) | 21 | particle effects per racer |
| HUD map icon id (+0x1B4), CtrlRaceRankNum (+0x198) | 14 | race HUD |
| Audio::CharacterActor (+0x6EC), Audio::RaceMgr (+0x4D, +0x3E) | 13 | sound |
| DriverMgr positions (+0x161..) and groups (+0x20, +0x162..+0x168) | 22 | driver animations |
| Racedata players (+0xE0/E1/E8/E9, per-player rows +0x1D8.. every 0xF0) | 19 | RacedataScenario::Init, Racedata::InitRace |

None of the id sites stored or loaded 0xFF during these races. Of the partial sites, 53 to 58 did:
item owner and hit-by, targets, the POW user. Those are the places where 0xFF means "no racer".

### Can a side table avoid changing struct layouts? Yes, as a new translator site kind

Widening the structs is out: their layouts are shared by hundreds of functions and by the packs.
What works with the existing machinery:

- **A `wbyte` site kind:** the site's byte keeps living in the struct (the low 8 bits), and the high
  bits live in a runtime side table keyed by guest address. A listed `stb` writes both; a listed
  `lbz` returns `low | high << 8`. Registers already hold 32 bits, so arithmetic, compares and array
  indexing between a load and a store just work. This works like the `loadhook` and `sbyte` kinds
  (an `IrCall` that replaces the load or store). The side table can be a flat array per struct
  region, or a hash map, since the sites are few.
- **What it does not catch, and how to find each:**
  - **Truncation in registers.** `clrlwi rX, rX, 24` or `andi. rX, rX, 0xFF` on a u8 variable, for
    example a loop counter. These only misbehave once a value passes 255, so they are found by a
    second trace kind (log an `rlwinm ...,24,31` / `andi 0xFF` whose input has bits above 0xFF and
    is below 0x1000), run once `wbyte` makes 300+ racers possible. The 255 work needed the same two
    steps for `extsb`: 18 `sbyte` sites. The existing 18 sbyte sites must also become wide.
  - **Word copies of a struct.** `memcpy`, `lwz`/`stw` or `lmw`/`stmw` copies of a struct holding one
    of these bytes copy the low byte and lose the side table. The known one: Racedata copies the menu
    scenario into the race scenario at `Racedata::InitRace`. Hook each copy point and copy the side
    table too. Only tests find these: a racer count or owner that drops back to `N & 0xFF`.
  - **0xFF as "no racer".** Once ids pass 255, racer 255 (0x0FF) would read as "none" at every
    `cmplwi 0xFF` site. The cheapest way out is never to give a racer the id 255. Racers stay 0..N
    contiguous, which the game needs, but the side table stores "none" as 0xFFFF and each listed
    load maps it back to 0xFF. Racer 255 then needs its own value, for example 0x1FF, translated back
    at every listed site. Get this design right before writing sites: it is the most fiddly part.
- **Effort.** Site kind plus side table plus the 291 sites plus the 18 sbyte sites: about 1 week.
  The truncation and copy-point hunt at 300, 512 and 1000 racers: 1 to 2 weeks. The menus and other
  modes (not traced) come later.

Coverage limit, the same as the sbyte method: a site is found only if a test runs it. These runs
were CPU VS races with items on one course. GP, battle, teams, the scripted human, results pages and
menus each add their own sites. Ghosts, replays and online are out of scope.

## 2. Fixed per-racer capacities in MKW100's runtime

Everything below is sized by `PlayerSlots::kMaxPlayers` / `ArrayOverflow::kMaxPlayers` (255) or by
a constant chosen for 255:

| What | Where | Limit | 512 | 1000 |
|---|---|---|---|---|
| Player slot windows: 0x4000 per racer past 12 | `player_slots.h`: `kOverflowBase 0x81A00000`, 6 MiB | 396 racers | move: (512-12)×16 KiB = 7.8 MiB | 15.4 MiB, e.g. a new region at 0x83000000 (free; `memory.cpp` regions are one line each) |
| Class shadow windows | `array_overflow.h`: one 1 MiB span per class, `kWindows = 243` | largest window 0x180: 2,700 racers | constant only | constant only |
| RaceBalloons shadow: 0x1000 per object | `MKW100_ObjectArrayAdd` | Vec3 × (N-12) = 0xB64 at 255 | 0x1770: grow to 0x2000 | 0x2E50: 0x4000 |
| Effect group tables | `effect_groups.cpp`: `kMaxPlayers + kKartGroupBase` slots in the native-tables span | span is 1 MiB | constant | constant |
| Place strings "13th".."255th" | `custom_messages.cpp`: message index `0x7E00 + place` must stay below 0x7FFE; text at `kMenuText + 0x10000` | **509** | move the index base | move the index base, 16 KB of text |
| Position icons | `runtime/assets/rank_icons/rank_glyphs.bin`, digits put together while the race runs (`rank_compose.cpp`) | none | done | done |
| Position sort | `race_positions.cpp` `kPositionsMaxRacers` | 255 | constant, plus wide writes of the rank byte | same |
| DriverMgr longer allocation | `driver_manager.cpp`: `0x161 + kMaxPlayers` | 255 | constant | constant |
| AI rank, POW hits, KO modes | `ai_rank.cpp`, `pow_manager.cpp`, `rr_ko_modes.cpp`: `std::array<…, kMaxPlayers>` | 255 | constant | constant |
| Spatial index (EntityManager) | `entity_manager.cpp` `kMaxUnits = 2048` (karts + items + objects) | ~1,700 karts with items and objects out | fine | raise to 4096 (128 KB) |
| Scene groups | `scene_groups.cpp`: 768 × N/12 × 2 children | none | fine | fine (512 KB) |
| Effect pools | `effect_pools.cpp`: up to 4×, by boot heap headroom | cosmetic: failed effects past ~255 | missing effects | missing effects |
| Racer cap | `LocalVs::MaxRacers()`, F10 slider, `--race-players` | 255 | constant | constant |
| Translator guards | `array-sites.txt` `cmpimm 255` (Item Fever profile), the sbyte sites | 255 | packs only | packs only |
| Game: battle per-player tables | `minigame.kmg` rows of 2..12, already clamped | none | none | none |

All of these are constants or a moved region: 2 to 3 days with tests.

## 3. Memory

### Today at 255 racers

- The race-heap arena peaked at **4 of 40 MiB** in the 254 and 255 trace runs (course 0x08, default
  roster, items).
- In November it was 24 to 32 MiB. The difference is the low-detail CPU models (`kart_lod.cpp`,
  `0939b73`): CPU racers now load the `_4` kart archives, about half the size.
- **What a racer costs:**
  - about 100 KB of kart archive (`_4`; 200 KB for the full-detail archive the player gets);
  - about 85 KB of race objects (the November estimate from structsMem1).
  - About 185 KB in all, and up to 240 KB with a diverse roster.
- **Capacity:**
  - structsMem1: 7 MB;
  - the scene's MEM2 heap: 46 MB, shared by archives and structsMem2;
  - the debug heap: 62 MB, of which the arena is 40 MiB and structsDebug about 20 MB.
  - In all about 115 MB, of which about 80 MB is in use at 255 racers.

### Extrapolated

| Racers | Need (no sharing) | Need (archives shared per kart/character) | Fits today's 115 MB? |
|---|---|---|---|
| 255 | ~80 MB | ~60 MB | yes (measured) |
| 512 | ~130 to 140 MB | ~85 MB | no without sharing; yes with sharing or a bigger arena |
| 1000 | ~220 to 260 MB | ~110 to 130 MB | no; with sharing only just; needs both |

### The two levers

- **A bigger arena outside MEM2: cheap, 2 to 3 days.**
  - The guest space is a flat 4 GiB reservation, and `memory.cpp` adds regions with one
    `RegionConfig` each (that is how the slot and shadow regions exist).
  - A 256 MiB `MKW100_RACE_ARENA` region at 0xA0000000 sits between cached MEM2 (ends 0x98000000)
    and uncached MEM1 (0xC0000000). The arena in `race_heap.cpp` becomes an MEM heap there instead of
    40 MiB carved from the debug heap. The arena's own logic (zeroed blocks, the
    `MEMFindContainHeap` answer, remembered heaps) stays.
  - What to check: code that classifies addresses by range, for example the range checks in
    `race_oracle.cpp` (0x80000000..0x81A00000 and 0x90000000..0x98000000), and GX texture placement. Textures must sit in MEM1/MEM2
    (`rank_icons.cpp`), so archives that hold textures must not go there unless the GX layer accepts
    the region.
  - This alone carries a **512-racer run**.
- **Sharing kart archives per kart/character/detail level: about 1 week. Needed for 1000.**
  - The default roster loads the same 13 combinations over and over. A diverse roster needs at most
    a few dozen.
  - Hook `ArchiveMgr::LoadKartArchive` (0x80540E3C), so that a racer whose
    (kart, character, detail) is already loaded points its holder at that archive and never frees it.
  - The model resources are read-only; every racer still builds its own model instances, which are
    part of the 85 KB.
  - Risk: code that writes into a resource file (material or texture patching per racer). Test
    visually.

## 4. Anything that grows with the square of the racer count

- **How it was measured.** Headless `MKW100_TEST_PERF` runs (1,200 frames, course 0x08) with the
  stack profiler, normal main executable.
  - Headless frame rates are paced in steps of 60 Hz: 192, 224 and 255 racers all read about 30 Hz.
    So the numbers below are the game thread's CPU time per frame from the profiler, not the frame
    rate.
  - Other sessions' tests ran during part of the first series. The second series and the profiles
    ran on an idle PC.

| Racers | Game thread per frame | Kart physics + collision | Kart-to-kart collision (`CheckKartCollision`, inclusive) |
|---|---|---|---|
| 128 | 17.9 ms | 7.5 ms (58 µs/racer) | 0.25 ms |
| 255 | 29.9 ms | 15.0 ms (59 µs/racer) | 0.78 ms (3.1× for 2× racers) |

- **Almost everything is linear.** Per racer the frame grows by about 94 µs (kart physics and
  collision 58, then models, HUD, AI and audio). The fixed part is about 6 ms. The bucket shares at
  128 and 255 are the same within a few points (HUD 6 → 7%, AI 6 → 7%, audio 12%).
- **The only part growing faster is kart-to-kart collision.** The spatial index is native
  (`entity_manager.cpp`, sweep and prune on x), and the neighbours found per kart grow with density.
  Modeled as n²:
  - 3 ms at 512, 12 ms at 1000;
  - more on the start grid, where everyone stands within a few thousand units.
  - It is visible but not the limit. If it matters, a grid in x and z instead of the 1-D sweep in
    `SearchUnit` is a local change, because the index is already native.
- **Position sorting** (`race_positions.cpp`) is an insertion sort from the previous ranks: about
  linear per frame in a race.

### Extrapolated game-thread time (this laptop, Ryzen 7 PRO 6850U)

| Racers | Per frame | Simulated frames/s | 3-lap race (~6,000 frames) |
|---|---|---|---|
| 255 | 30 ms | 33 | 3 min |
| 512 | 6 + 48 + 3 = 57 ms | ~17 | 6 min |
| 1000 | 6 + 94 + 12 = 112 ms | ~9 | 11 min |

- Windowed play adds rendering on other threads, which have headroom (`docs/mkw100/fps-limits.md`).
- The three perf settings on branch `perf-high-count` take off about 15 µs per racer.
- The single game thread is the floor: the simulation cannot be split across threads.

## 5. Start grid and course

`start_grid.cpp` places racers past 12 in two ways.

**Headless (CPU-driven) races: blocks of the 12-kart grid.**
- Blocks sit side by side, up to 9 per block row and 24 block rows. Each block must lie inside the
  checkpoint quads; after that come straight block rows.
- 512 racers need 43 blocks. Course 0x08 fits 4 per row, so about 11 rows, roughly 60,000 units
  back.
- The check only asks "on the course", not "behind the start line". Deep blocks can land on later
  parts of the course, ahead of the line. Racers there start "before lap 1" and never count a lap:
  the same symptom as Retro Rewind's 46 stuck racers at 200 (lap 65535, never leaving the grid).
- **Fix:**
  - accept only slots whose checkpoint is in the last part of the lap (the checkpoint index is in the
    CKPT data `OnCourse` already walks);
  - pack karts tighter: about 200-unit lanes instead of the 12-kart grid's own spacing, and more
    lanes per row on wide courses.
  - A day, plus testing on a few courses.

**Interactive races: the road grid.**
- It follows the course's driving line backwards: 3 to 6 lanes, 350 units per row, from 700 units
  behind the line.
- At 1000 racers that is 167 rows, about 59,000 units: on most courses more than a lap, so the walk
  wraps around.
- Same fix: more lanes (8 to 12 at 200 units, as wide as the road allows) and a check that stops
  before the line comes round again.
- Course choice matters past about 500 racers: wide, long start straights (for example course 0x08)
  hold far more.

**Other course limits.**
- Collision past 256 entities is native already.
- Course objects take their slots from the same spatial index (2048 units).
- Nothing else found is per racer.

## Cheapest path to a first 512-racer headless run

In order. Each step can be checked with the headless harness. The 12-racer hash `fa906b50b69477e8`
must stay unchanged at every step.

1. **Capacities (2 days).**
   - `kMaxPlayers` → 512 in `player_slots.h` and `array_overflow.h`.
   - Move the player-slot region to a new 8 MiB region (0x83000000).
   - Grow the RaceBalloons shadow; move the place message index base; generate rank icons to 512.
   - Set the separate build's cap to 512.
   - Check: 255 still gives the same hash as before the change, so nothing moved.
2. **Arena region (2 days).** A 256 MiB arena region outside MEM2 for `race_heap.cpp`. Check: 255
   racers with `MKW100_TEST_KART_LOD=0`, the worst case, logs no `[race-heap] out of memory`.
3. **Start grid (1 to 2 days).** Only slots behind the line, denser blocks. Check: 255 and 300 racers
   (still a u8 count up to 255, so test 255 first) on courses 0x08 and 0x01 finish with every racer
   classified.
4. **`wbyte` site kind (1 week).**
   - Translator kind plus side table in the runtime.
   - List the 291 traced sites and turn the 18 `sbyte` sites wide.
   - Copy the side table at `Racedata::InitRace`'s scenario copy.
   - Design the "none" value before listing sites (see above).
   - Check: 255 gives an unchanged result, because every value still fits in the low byte.
5. **First run past 255 (1 to 2 weeks of iterations).**
   - Run 300 racers with a truncation tracer (`rlwinm …,24,31` / `andi. 0xFF` with input above 0xFF)
     plus the byte tracer.
   - List each new site; repeat at 400 and 512 until a VS race classifies all 512 racers.
   - Use `run-case-long.ps1` or a longer timeout: a 512-racer race takes about 6 minutes headless.
   - Then items.

After that: archive sharing for 1000, then GP, battle, teams, results pages and menus, each with a
trace pass.

## Files from this study (worktree `MKW100-1K`, not committed)

- The tracer:
  - `ArrayOverflowSites.cs` (`TraceBytes`, `TraceByteAccess`);
  - `PpcLifter.cs` (the call after the player-slot rewrite);
  - `GuestHelperEffectCatalog.cs`;
  - `array_overflow.cpp` / `.h` (`MKW100_TraceByte`);
  - the `!trace-ubyte` line at the end of `array-sites.txt`. Remove it before any normal build.
- `docs/mkw100/past-255-byte-sites.tsv`: the 291 classified sites.
- `play-1k/traces/k1-t*.txt`: the raw traces (12, 128, 254, 255).
- `play-1k/perf/`: the perf runs and the `prof128`/`prof255` profiles.
- Stage `play-1k` is a copy of `MKW100-095/play-095`. It holds `WiiCompiled-main.exe` (the normal
  main build) and `WiiCompiled-trace.exe`. Runner: `build-logs/pr-integration/run-1k.ps1` (90-minute
  timeout).
