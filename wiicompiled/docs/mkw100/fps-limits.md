# Frame rate at high racer counts: where it goes and where it stops

> **Old working notes.** The speeds in this file are from early test builds and no longer true. How fast each size runs today: [README](../../README.md#more-than-255-racers).

Measured 17.11.2026 on branch `perf-high-count` (from `8262bb3`): AMD Ryzen 7 PRO 6850U laptop
(8 cores, Radeon 680M iGPU), windowed 1920x1111, course 0x08, CPU-only races, base game with
low-detail CPUs on (`0939b73`), Retro Rewind with its skins (no low-detail models there until 22.12.2026, see the last section). Every
number is a 1,200-frame windowed run (`MKW100_TEST_PERF`), two runs per setting, only runs where the
rest of the machine stayed near idle (the runner logs other processes' CPU).

## Short answer

- **The limit is the game thread, not the GPU.** At 128 and 255 racers the game thread is busy
  85-87% of wall time and never waits for vsync; the GX worker (29-35%), Aurora's FIFO thread
  (24-30%) and render worker (11-15%) all have headroom. A faster GPU would not help.
- **About 40% of the game thread at 255 is per-kart simulation** (physics, wheel physics, course
  collision, kart-kart collision, AI), spread flat over the game's own code: about 50 µs per racer
  per frame on this CPU, linear in the racer count. That part cannot be skipped
  without changing races, and it ran on one thread (since 25.12.2026 offline races of the base game use several: 255 racers
  x1.31, `parallel-karts.md`). **On one thread that is the limit:** on this machine 255 racers cannot pass about 65-70 fps even with free rendering and
  sound, and realistically about 40-45.
- **What was left on the table was waiting, and per-kart work nobody sees or hears.** Three
  changes, each behind a setting, take 255 racers from 32.6 to 39.6 fps (+21%), 128 from 48.3 to
  58.9 (+22%), 100 from 49.9 to the 60 fps cap, Retro Rewind 128 from 44.2 to 58.5 (+32%) and
  Retro Rewind 160 from 40.7 to 52.2 (+28%). None changes a race (same trajectory hash with every
  setting on or off), and the 12-racer hash stays `fa906b50b69477e8`.

## Results

frames/s, mean of two runs (A = before; each next column adds one change):

| Race | A: before | B: + layout follow | C: + async CopyTex | S: + far-CPU sound | D: + far-CPU draw 8000 | A → D |
|---|---|---|---|---|---|---|
| base 100 | 49.9 | | | | 60.0 (cap) | +20% |
| base 128 | 48.3 | 48.5 | 50.4 | 52.3 | **58.9** | +22% |
| base 255 | 32.6 | 33.4 | 35.3 | 38.9 | **39.6** | +21% |
| Retro Rewind 128 | 44.2 | | 49.2 | 51.5 | **58.5** | +32% |
| Retro Rewind 160 | 40.7 | | 42.6 | 44.4 | **52.2** | +28% |

Trajectories per race size were identical across A..D (base 100 `077599b6b0c1a255`, 128
`fd4299e581fc19ea`, 255 `3f97f15126723998`; RR 128 `73979561ecc29a9b`, 160 `4bed7fd444d446d4`). One
128 A run and one B run at 32-34 fps were taken while another session's builds ran; the table
uses the clean runs (raw rows: `perf_table.py`, see the end).

Headless oracle (`scripts/mkw100/run-hash.ps1`, stage `play-perf`): 12 racers give
`fa906b50b69477e8` with the defaults, with everything off and with everything on (async CopyTex,
far-CPU 8000); 128 racers give `a230580878163586` with everything on and with everything off (the
128 value depends on the stage's Config.toml, as noted in the build notes).

## Where the game thread's time goes

Share of game-thread samples (`profile_buckets.py`, stack-walking profiler):

| Bucket | base 128, A | base 255, A | base 255, D | RR 160, A | RR 160, D |
|---|---|---|---|---|---|
| sim: kart physics + collision | 27% | 36% | 41% | 33% | 42% |
| sim: CPU AI | 5% | 7% | 7% | 5% | 7% |
| sim: items, objects, course | 5% | 5% | 5% | 5% | 6% |
| wait: GX worker sync | 14.5% | 9% | 1% | 11% | 1% |
| render: model draw (scene gather, materials, display lists) | 14% | 10% | 11% | 14% | 11% |
| render: model calc (animation, world matrices) | 7% | 7% | 9% | 13% | 11% |
| render: HUD (layout animate + draw) | 7% | 8% | 9% | 4% | 7% |
| render: particles (calc + draw) | 7% | 6% | 7% | 5% | 6% |
| audio (race sound logic + sound thread) | 12% | 11% | 8% | 9% | 8% |
| VI pacing, other | 2% | 2% | 1% | 1% | 1% |

Per frame, from the clean A runs (128: 20.7 ms, 255: 30.7 ms), the cost grows by about 79 µs per
racer: kart physics/collision 42 µs, HUD 9 µs, AI 8 µs, audio 6 µs, model calc 4 µs, model draw
2 µs, the rest 8 µs. With D it grows by 65 µs per racer (128: 17.0 ms, 255: 25.3 ms), of which
about 50 µs is simulation. Everything else per frame (course, camera, effects, present) is roughly
8-9 ms.

## Where the shortcuts for the largest races begin

256 racers, offline, one player, no mod (`LocalVs::LargeField()`; 512 before 30.12.2026). `MKW100_TEST_LARGE_FIELD=<13 or more>` moves that for a test; a race of 12 never takes them.

It moves:

| What | Where | Can the race end differently? |
|---|---|---|
| Models are updated and gathered by our own code; karts of a kind are drawn together | `scene_groups.cpp`, `kart_archive_share.cpp` | no |
| Computer racers look at the standings every fourth step, not every step | `ai_rank.cpp` | **yes** |
| Far drivers skip most of their animations | `draw_distance.cpp` | no |
| Karts run on up to 11 helper threads instead of 6, in a freer order | `kart_loops.cpp`, `kart_workers.cpp` | no |
| Moving floors on several threads | `entity_manager.cpp` | should not; compare the results |
| Sectors for the places of all racers, worked out at once | `race_oracle.cpp` | should not; compare the results |
| Effects: none in a step without a picture, hidden ones every 15th step | `effects_order.cpp` | no |
| Sound sources sorted by our own code; only the nearest 11 computer racers are heard | `audio_source_cap.cpp`, `far_cpu.cpp` | no |
| Minimap heads drawn together | `child_draw_order.cpp` | no |
| Names above the racers off, unless switched on | `local_vs.cpp` | no |
| The step's clock (`VI_HLE_PaceLargeRace`) | `save_state.cpp` | no |

Sharing kart files needs racer numbers past a byte, which otherwise come past 255 racers only. A test number below 256 switches them on too.

It does not move, because these have a number of their own:

| What | From | Setting |
|---|---|---|
| Every second picture | never (512 in 1.2.0-beta1) | `[local_vs] half_pictures_from` |
| Shadows of far racers not drawn | 512 | `[video] far_looks_from` |
| Karts pass through each other in crowds, and past 1,100 units (3,000 without the shortcuts) | 600 | `kCrowdRacers`; everybody is solid below it |

So a fair test at 178 racers sets `MKW100_TEST_LARGE_FIELD=100`, once with `half_pictures_from = 0` and once with `100`.

## What was changed (all on branch `perf-high-count`)

### 1. Display-list and FIFO layout following — `[video] gx_follow_layout`, default on

nw4r's particle code (`DrawStrategyImpl::SetupGP`) asks for the vertex descriptor
(`GXGetVtxDesc`) about 780 times a frame. The game thread keeps a copy so it need not wait for the
GX worker, but marked it unknown whenever written bytes *might* contain a descriptor load: a byte
pair `08 5x..9x` anywhere. Inside vertex data that happens all the time (floats), and the next
query then waited for the worker to finish the whole frame queued so far: 6.6 waits a frame, 11-14%
of the game thread at 128 racers.

The game thread now parses the FIFO command stream it records (`GameFifoBytes`, gx_vertex.cpp):
it steps over vertex data (size from its copy) and XF payloads, applies CP layout loads to its copy,
and follows display lists (also those nw4r calls from the FIFO stream, command 0x40) with a
display-list walker whose result is cached per list (checked with the runtime's guest-write
generations, else an XXH3 digest; gx_dl.cpp). Wherever it cannot be sure of command boundaries
(inline GX work, display-list recording, an unknown opcode) it falls back to the old conservative
scan. Result at 128: 1 sync per race instead of 7,132. `MKW100_TEST_VTX_VERIFY=1` syncs and compares
the copy with the worker's state on every query: 0 differences over 936,462 queries.

On its own this gains little (about +2% at 255): the wait moves to the next sync point, `GXCopyTex`.

### 2. Copies and the end of a picture no longer wait (since 1.2.0 always)

WiiCompiled itself records `GXCopyTex` for the GX worker now, and the game calculates the next step while the worker finishes the
picture (`EndAuroraFrame(deferSync)`), up to the first GX call after it. So the setting `[video] gx_async_copy_tex` is gone, and pull
request 48 (`gx_async_frame`, the same idea) is not in. It found that the lens flare's glow came later when its 4x4 depth probe was
recorded as well; that has not been looked at here yet.

### 3. Far CPU racers — `[video] far_cpu_distance`, **default 0 (off)**

Since 23.12.2026 the setting is "CPU racer draw distance" on F10's Graphics page: 2,000 to 60,000 units
(Ctrl+click types a number) or no limit, drawing only, and it applies at once, also during a race. The
sound part below is only left for tests: `MKW100_TEST_FAR_CPU=<distance>`, with
`MKW100_TEST_FAR_PARTS=sound` for that part alone. The setting does not change a race: 255 racers with
items and a distance of 3,000 give the reference hashes.

From the camera distance the game already computes per kart each frame (ClipInfoMgr, the kart's
ClipInfo at `Kart::Player +0x6C`), races of more than 12 (far_cpu.cpp):

- **sound** (S): `Audio::KartActor::Update` runs only for every human and the 12 nearest CPUs.
  The others' held sounds (engine, road) stop by themselves; one-shot sounds playing finish.
  +4% at 128, +10% at 255. Audibly: the far field of 116-243 engines goes quiet.
- **draw** (D): a CPU kart's ClipInfo far distance becomes the setting, so the game's own clipping
  hides karts beyond it (median CPU distance at 128 on course 0x08: about 10,000-11,500 units).
  At 8000: +13% at 128, +2% at 255, +14% RR 128, +18% RR 160. Visible: CPUs further than the
  distance pop out.

`MKW100_TEST_FAR_PARTS=sound` / `draw` limits a test to one part; `MKW100_TEST_FAR_LOG` prints the
distance spread. Off by default because both are visible/audible trade-offs for the user to pick.

Not tried as gameplay-changing: cheaper AI or collision for far CPUs. Kart physics and collision
are the floor (below), and updating far CPUs less often changes who wins; that is a game-design
decision, not a free optimisation.

## What is left, and roughly how much

| Lever | Expected gain | Notes |
|---|---|---|
| HUD per racer (9 µs/racer, 8-9% at 255) | 5-8% at 255 | `MainLayout` animate + draw grows with racers (position tracker / map icons). Skipping far CPUs' icons or animating them every other frame. Not investigated further. |
| Remaining fixed syncs (`GXCopyDisp`, VI present, `GetTexObjLODAll`) | 1-3% | about 1-3% of the frame left in `GxWorker::Sync`. |
| Draw cut at 255 | small | With the draw cut on, 255 gains only 2%: the pack around the camera is still on screen, and most far karts were already clipped by the camera frustum. |
| Model calc for hidden CPUs (4 µs/racer) | 3-5% at 255 | nw4r still animates and builds matrices for clipped karts. |
| Adaptive 30 fps rendering (existing, F10) | up to ~1.5x on rendering | halves render + HUD + model draw per simulated frame; simulation unchanged. At 255 rendering is about 35-40% of the frame, so 30 fps rendering gives roughly 1.25x simulation rate, not 2x. |
| Kart simulation (42 µs/racer physics + collision, 8 µs AI) | none without changing races | flat over physics (27%), wheel physics (7%), course collision (10%), kart-kart collision (3%), AI (6%) at 255. Guest code on one thread. |

The hard ceiling, per racer: about 50 µs of simulation per racer per frame on this CPU. At 255
racers that alone is 12.7 ms, plus about 1-2 ms fixed simulation, so even with rendering, HUD and
sound at zero cost 255 racers stop around 65-70 fps here; 160 around 100, 128 around 120. With
rendering as it is after these changes the practical numbers are the D column: about 40 at 255,
about 52 at 160 (RR), 60 at 128 when the far-CPU draw cut is on. A faster single core moves all of
it proportionally; more cores do not, apart from the worker threads that already have headroom.

## Reproducing

- Stages: `MKW100-perf/play-perf` (base) and `play-rr-perf`, copies of the 094 stages.
- `scripts/mkw100/run-perf.ps1 -Stage play-perf -Name x -Players 255 [-Profile] [-Env 'K=V;K=V']`:
  one windowed perf run; refuses to start while a game runs, logs other processes' CPU.
- `scripts/mkw100/run-perf-queue.ps1 -Cases 'stage|name|players|env[|profile]', ...`: waits for 20 s
  with no game, compiler or linker running before each case.
- `scripts/mkw100/perf_table.py play-perf/perf-results [--prefix m255]`: fps, busy ms, load, trajectory.
- `MKW100_TEST_PROFILE` (test_profiler.cpp) now samples the game thread and the GX worker with full
  stack walks (Dawn / driver / ntdll frames keep their caller), and lists every thread's CPU time.
  `scripts/mkw100/profile_report.py PROFILE EXE` (exclusive, inclusive, `--callers`, `--filter`) and
  `profile_buckets.py PROFILE EXE` resolve it; use the exact exe that produced the profile.
  It also works on Apple silicon Macs, where the report scripts use `nm` if there is no `llvm-nm`.
- Overrides: `MKW100_TEST_GX_FOLLOW=0/1`, `MKW100_TEST_ASYNC_COPYTEX=0/1`, `MKW100_TEST_FAR_CPU=<d>`,
  `MKW100_TEST_FAR_PARTS`, `MKW100_TEST_VTX_VERIFY=1`.

## Check of 593d303 (bigger scene groups, Generous items by default)

Requested after the user saw lower frame rates. Windowed, same stage settings as above (low-detail
CPUs on, none of the new settings: the exes predate them), clean runs only, frames/s:

| Race | 8262bb3 (before) | 593d303 (after) | 593d303 with `item_distribution = "even"` |
|---|---|---|---|
| 128 | 49.3, 49.2, 47.2, 49.0 | 46.7, 46.7 | 46.2, 49.0, 49.1 |
| 128, `MKW100_TEST_ITEMS` | 36.4*, 42.9 | 43.8, 42.0 | |
| 255 | 33.0, 33.0 | 28.8, 29.0 | 32.8 |
| 255, `MKW100_TEST_ITEMS` | 31.9, 32.4 | 31.3, 33.1 | |

\* busier machine. With Even items 593d303 runs the same race as 8262bb3 (same trajectory hash) at
the same speed, so the bigger scene groups cost nothing measurable. The loss comes from the new
Generous default: more strong items in a normal race (more item objects, effects and their sounds),
about -5% at 128 and -12% at 255. The `MKW100_TEST_ITEMS` exercise forces items in both builds, so it
shows no difference.

## Far-pair kart collision skip at 512 and 1024 (22 Dec, merged into `racers-1024`)

Kart-on-kart collision (`Kart::Collision::CheckKartCollision` 0x8056F7F0) is skipped for a pair when
both karts are farther than 3000 from every camera. On by default in races of 1,000 or more (until 28.12. more than 255), never
online (each PC's camera differs, so lockstep peers would skip different pairs).
`MKW100_TEST_FAR_PAIRS=0` turns it off; another value sets the distance and applies past 12.

Since 23.12 (branch racers-10k) the search for the karts near a kart (`SearchUnit`, `entity_manager.cpp`) leaves these pairs out
itself. Before, each pair was found, handed to the game's code and skipped there. That is nothing in normal driving (about
107,000 pairs a frame at 10240 racers), but in the heap behind the finish line it was 14.7 million pairs, 98% of them far, and about 5
of the 5.5 seconds of a frame.

Measured headless with the profiler, 1200 frames, course 0x08, `MKW100_TEST_ROAD_GRID=1`, one run per
cell. "Old grid" is before cba3472, "new grid" after it (0 start respawns at both counts). The 12-racer
oracle hash is unchanged (`fa906b50b69477e8`).

| Racers, grid | Kart-kart share, off → on | Sim Hz, off → on | Busy ms/frame, off → on |
|---|---|---|---|
| 512, old | 3.9% → 0.2% | 9.97 → 11.81 | |
| 512, new | 4.7% → 0.1% | 12.05 → 11.62 | 71 → 70 |
| 1024, old | 10.1% → 1.0% | 5.40 → 6.20 | |
| 1024, new | 7.7% → 0.1% | 5.81 → 6.83 | 143 → 130 |

(Busy: mean of the last four 240-frame windows. The old-grid runs shared the machine with 1-2 cores of
other load, the new-grid runs with about 0.5.)

- **1024: about 8-10% less game-thread time.** Kart-kart was 7.7% of it and busy time fell 9%.
- **512: no speed gain shown.** Kart-kart is only 4-5% there and the run with the skip was slightly
  slower. The +18% of the old-grid pair was noise.
- Kart-kart takes about 3.3 ms a frame at 512 and 11 ms at 1024, against about 0.13 ms per racer for
  everything else. Extrapolated (not measured): about 15% of the frame at 2048, 25% at 4096.
- Those runs left out karts in memory past 0x94000000 (7 of 1024); fixed in the merge, so all 1024 and
  2048 karts are looked at now. The merged build's checks are in racers-1024.md.
- Late in the new-grid 1024 run 1007 of 1017 karts were past 20000 from the camera, so this is close to
  the best case. With the camera inside the pack fewer pairs are skipped.
- Kart::Manager::Update is still 40-48% of the samples, ApplyPhysics 22-28%; both are mostly per kart.
- Not checked on screen.

## Retro Rewind: low-detail CPUs (22.12.2026)

Reported: at 160 racers the "Low-detail CPU racers" setting did nothing in Retro Rewind. It was off
for every Retro Rewind build, because the skin archives (`Race/Kart/<kart>-<char>-<n>.szs`) have no
`_4` (split-screen) files. But at most 100 CPUs wear a skin (`kSkinnedRacers`); the others load the
disc's archives, which have them. Now a CPU with the stock look gets the low-detail models and a CPU
with a skin keeps its full ones. Netplay races with Retro Rewind keep full models for everybody:
skins are dealt at random on each PC, and the models change the race.

Racers in low detail (headless, 6.14.3): 0 of 12, 15 of 100, 75 of 160; with Character Expansion 62
of 160, with Item Fever's items 75 of 160.

Windowed, 160 racers, course 0x08, Retro Rewind 6.14.3, 1,200 frames, runs alternating, rest of the
PC near idle:

| `MKW100_TEST_KART_LOD` | Low-detail racers | fps, run a | fps, run b | Mean | Gain |
|---|---|---|---|---|---|
| 0 (as before) | 0 | 36.6 | 37.6 | 37.1 | |
| unset (the default) | 75 | 41.0 | 40.7 | 40.8 | +10% |
| 2 (skinned CPUs too) | 159 | 46.8 | 46.4 | 46.6 | +26% |

Setting 2 is for measuring only: the skinned CPUs then load the stock archives, so no CPU shows its
skin. As in the base game, a race with low-detail CPUs differs from one without (their drivers are
not animated); with 0, 100 racers give the result from before the change (`7eb53738510f0032`).

## HUD order and far karts at 1024 and 2048 (23.12.2026)

Branch `perf-1k-pairs` (f6eeb3f, on `racers-1024` 882a42f). Headless, course 0x08,
`MKW100_TEST_ROAD_GRID=1`, no items. Two identical runs differ by up to about 4%.

### Not drawing far karts: the one large gain

The game draws a kart up to 100,000 units away (`ClipInfo` +0x8 holds the square). It skips what is
outside the view, but a player starts at the back, so nearly the whole field is ahead and in view, most
of it a few pixels tall. `MKW100_TEST_FAR_CPU=<distance>` with `MKW100_TEST_FAR_PARTS=draw`, 1024 racers,
60 seconds of racing (3600 frames) with adaptive 30 fps rendering on as in real play
(`MKW100_TEST_ADAPTIVE=1`), one run each:

| Not drawn past | Busy ms per rendered frame | First 32 s / next 24 s | Peak vertex / index / storage buffers, MiB |
|---|---|---|---|
| no limit | 196.8 | 192.7 / 202.1 | 20.6 / 12.5 / 32.0 |
| 20,000 | 180.7 (-8%) | 172.5 (-11%) / 191.6 (-5%) | 16.8 / 10.2 / 26.3 |
| 12,000 | 175.3 (-11%) | 169.8 (-12%) / 182.7 (-10%) | 9.9 / 6.1 / 15.5 |
| 8,000 | 177.1 (-10%) | 172.8 (-10%) / 182.8 (-10%) | 6.2 / 3.8 / 9.6 |

(Means of the 240-frame windows after the one with the loading in it: all seven, the first four, the
last three.) 8,000 and 12,000 are the same
within noise. All four runs have the same trajectory at every checkpoint.

With every frame drawn (the first 20 seconds only) the same setting looks better than real play: at
1024 116.9 to 98.7 ms and 7.9 to 9.9 Hz at 8,000; at 2048, with the sound part on, 224.2 to 184.3 ms,
4.2 to 5.4 Hz, and vertex / index / storage peaks from 42.2 / 25.5 / 66.1 to 5.6 / 3.4 / 8.5 MiB (the
index buffer was 80% full without a limit). Adaptive rendering was not measured at 2048.

In a profile the difference is the drawing itself (materials, display lists, matrices) and 6.6 ms less
waiting for the GX worker. Still off by default.

#### How it looks (23.12.2026)

The same race at the same frames, in a window, adaptive 30 fps on. A test race starts racer 0 in last
place, where the CPU driver jams in Luigi Circuit's last bend and never has the pack in view. So
`MKW100_TEST_START_PLACE=<place>` (start_grid.cpp) swaps the last racer's grid slot with that place.

| Seen from | 20,000 | 12,000 |
|---|---|---|
| last place | same picture as without a limit (1 s and 5 s) | the far end of the field is missing at the start |
| 600th, in the last bend | the leaders are missing from about 3 s on, hard to see | the front of the pack is missing on the straight for the first 5 s |
| 330th, start of the straight | not run | nothing missing, and next to no gain (5.2-5.8 against 5.1-5.6 FPS) |

FPS counter from 600th place in the first 5 s: 4.2-4.9 without a limit, 4.6-4.9 at 20,000, 4.7-5.3 at
12,000. The user found 12,000 "quite noticeable" and saw the cut-off at 20,000 too, looking back from a
ramp. Decision (23.12.2026): a setting with a distance of the player's choice, off by default, because
seeing every kart is the point of these races and 8% does not make them playable. To be looked at again
if other gains get them close.

### Sound

- `sound_ahead.cpp`: most of the time in `Audio::RaceMgr::Calc` outside the engine sounds was waiting for memory, as
  every kart, driver and item reads its position and state through several pointers in a row. The actors come in the
  same order every step, so their data is now asked for a few places ahead: 9.4% to 7.0% of the game thread's time at
  1024 racers (1.1.0, M5 Pro, three profiles each). `MKW100_TEST_OLD_LOOPS=1` leaves it out, and the faster HUD sort too.
- `FarCpu_UpdateSoundActors` (`far_cpu.cpp`) walks the list of all sound sources in every step, 7,579 of them with 1,000
  racers, and spent most of its time waiting for memory. It now remembers what it read at each place of the list and
  asks for it 16 places ahead. Which sources are heard and their order stay the same (compared step by step at 255 and
  1,000 racers, near sounds on and off, and with the player knocked out). Steps a second on the M5 Pro, 8 kart threads,
  no window, while other programs used some of the Mac: 49.4 to 54.0 at 2,500 (five pairs), 23.8 to 27.7 at 5,000
  (three pairs), faster in every pair. At 1,000 both reach 60.
- Muting all but the 12 nearest CPUs (`MKW100_TEST_FAR_PARTS=sound`) gains nothing at 1024: 7.97 against
  7.92 Hz. `Audio::KartActor::Update` is 2.9 ms of a 135 ms frame there. (At 255 it gave 10%, see above.)
- All sound is 11 ms (8%): 5.3 ms the sound thread, 4.9 ms the race's sound logic. That is the most that
  removing sound altogether could give.
- The sound part read the racer id as a byte, so past 255 racers it muted the wrong karts; fixed in f6eeb3f.

### Effects

- `effects_ahead.cpp`: `Effects::Mgr::Update` looks at about forty places in memory per kart, most of them through several
  pointers in a row. The karts come in the same order every step, so their data is now asked for a few places ahead:
  `Effects::Player::Update` takes 10 to 13% less time at 1024 racers (M5 Pro), under 1% of the game thread's time. Most of what
  is left is calculating. `MKW100_TEST_OLD_LOOPS=1` leaves it out, and the faster HUD sort too.

### HUD draw order (`child_draw_order.cpp`)

`ControlGroup::Draw` (0x805C2948) selection-sorts its children by z on every draw, and the minimap has a
head per racer. The wrapper leaves the same order in O(n log n): 2.4 to 0.3 ms at 1024. The whole frame
shows nothing at 1024; at 2048 it is 224.2 ms against 230.4 and 239.6 ms with the game's sort (-3% and
-6%, close to the difference between two identical runs). It grows with the square of the racer count,
so it matters more above that. `MKW100_TEST_OLD_LOOPS=1` keeps the game's sort,
`MKW100_TEST_VERIFY_LOOPS=1` compares every order with a plain selection sort: 0 wrong at 255 and 1024.

12 racers give `fa906b50b69477e8` and 255 with items `99dbedf912f09a68`, as before. Trajectories after 1200
frames, old and new sort alike: 1024 `ffc87fdc42febb7f`, 2048 `7f9163db466d26ee`. Adaptive runs have
their own at 1024 (`bcf9af4acc856121`), with and without the draw limit. Probably the far-pair skip, whose
camera distances then change only on rendered frames; not checked.

### Model lists (`model_lists.cpp`)

Every step `ScnMgr::UpdateScnRoot` goes through all models of the scene up to three times, to note which are too far
away or hidden. The models are a linked list, so the next one's address is only known once the one before it has come
from memory, and most of the time went on waiting for that. The walks now remember the order from the step before and
ask for the next models early. In a profile on an M5 Pro with 1024 racers, the function went from 9.7% of the game
thread's time to 6.0%. Going through the list natively but without asking early only gave about 0.4 points.
`MKW100_TEST_OLD_LOOPS=1` keeps the game's walks, `MKW100_TEST_VERIFY_LOOPS=1` lets the game do each one again and
compares.

### Item points (`item_cycler.cpp`)

The game keeps for each racer the item point of the course it is nearest to, and looks at the points up to two steps away in every
step. In a big race that check now reads a point's neighbours once a race, not from the game's memory for every racer.
A racer whose nearest point changes still goes through the game's code. Mac, M5 Pro, 8 kart threads, no window, Luigi Circuit,
PRs 56 to 59 included: 48.5 to 49.8 steps a second with 2,500 racers (three pairs of runs, +2.6%), 24.1 to 24.7 with 5,000 (two pairs).
With 1,000 both are at the limit of 60. The races come out the same.

### Shadow lists (`scene_groups.cpp`)

The shadows are two linked lists of models, walked for every picture. In a big race the walk already remembered the order of the last
one, to ask memory early for the models ahead, but both lists wrote into the same memory of it, so each found the other's order and
the early questions were for nothing. Now each list has its own, and the distance data of a model is asked for early too. Mac, M5 Pro,
8 kart threads, no window, Luigi Circuit, PRs 56 to 60 included: 49.8 to 52.5 steps a second with 2,500 racers (three pairs of runs,
+5%), 24.8 to 26.1 with 5,000 (two pairs). With 1,000 both are at the limit of 60. Which shadows are drawn, and in which order, stays
the same.

### Tried and dropped

| Idea | At 1024 | Why it is not in |
|---|---|---|
| `gx_async_copy_tex` | 113.3 ms against 113.1 and 114.6 | no gain; still off by default |
| Unit bounds copied next to the search points (`entity_manager.cpp`) | 1.8 to 1.7 ms | the search visits as many points as before |
| Flat table for the far-pair lookup | 1.5 to 1.0 ms | half a millisecond, and it grows slowly with the racer count |
| Prefetching the model list before `ScnMgr::UpdateScnRoot` walks it | 6.3 to 6.1 ms | the three walks seem to wait on the L3 cache and address lookups, not on memory |
