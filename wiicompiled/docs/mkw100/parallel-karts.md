# Updating karts on several cores

The wider plan: `fps-plan.md`.

Offline GP, VS and balloon battle races of more than 12 racers in the base game update their karts on several CPU cores. To turn it off: F10 >
Race > Advanced > "Use several CPU cores for the karts", or `several_cores = false` under `[local_vs]` in `Config.toml`. It takes effect
at once. The race should come out the same either way.

It uses half of the threads the PC has, less one, and at most six: 6 on an 8-core CPU, 5 on a 6-core one, 3 on a 4-core one. More than
four to six gained nothing on the laptop it was measured on.

It stays off online, in Team VS, with several people at one PC, and in the packs (Retro Rewind, Item Fever and the others)
and the Gecko code game. Those run the game's own loop on one core, as before. What limits the frame rate otherwise: `fps-limits.md`.

Balloon battles use these threads too. The balloon manager's methods that change the shared pool (`Grab`, `Release`, `Transfer`) run in
kart order through `WaitForEarlier`, as does the reset helper at `0x80538E00`; `BalloonMgr_Calc` updates the 5,000 balloon objects on
the same worker threads. `MKW100_TEST_BALLOON_SERIAL=1` keeps that balloon update on one thread for tests.

## Why

At 1024 racers `Kart::Manager::Update` (0x8058FFE8) was 49.6% of the game thread's samples (kept profile
`n2prof1024`, every frame drawn), in two loops over all karts:

| Loop | Share | Inside |
|---|---|---|
| driving: `Kart::Player::UpdateKartSub` 0x8058EEB4 | 19.5% | AI 6.8%, movement 5.8%, physics state 3.0%, status 1.8%, hitboxes 1.0% |
| physics: `Kart::Player::Update2` 0x8058EEBC | 29.9% | `ApplyPhysics` 27.5% (wheels 7.2%, suspension 5.6%, body against the course 4.7%), matrices 1.6%, driver 0.7% |

The time is spread flat: the largest single function has 2.2%. Rewriting some of them natively gains a few
percent. Running karts side by side was the only change found that gains much more.

## The rule: every kart sees what it would have seen in the game's order

The game updates kart 0, then 1, and so on; each sees the ones before it as already moved. The race must not depend
on the number of cores, so a kart here waits for exactly the earlier karts that it can touch, and no others.

1. **Before each loop** `KartLoops_MakePlans` lists the pairs of karts that can touch: hitboxes that overlap in the
   entity index, karts at the same item or course object, a CPU driver and its rival, ink, stars and megas. Human
   drivers are fences: every CPU driver looks at them.
2. **`kart_workers.cpp`** hands the karts out in order. A thread that gets a kart waits for the earlier ones in its
   list. The last kart runs on the game thread, after all others.
3. **Rare shared things** (`kart_gates.cpp`: random numbers, sounds, effects, items, damage; `scene_groups.cpp`: hiding
   or showing a model, which changes the scene's model lists) wait for **all** earlier
   karts, at the moment they are called.
4. **Every helper thread has its own** processor state (rounding mode too), guest stack, entity search results,
   object hit lists and copy of the scratch memory. The translator sends 348 loads and stores of scratch memory
   through `guest_abi/kart_scratch.h`; the list is in `projects/mkwii/mkw100/array-sites.txt`.
5. Two things that would make everybody wait are answered natively: where on the road the others are heading
   (0x8073C394, from notes) and the scene lights (0x8059197C, set after the loop).

6. **Neighbours keep their order too.** If karts A and B both push kart X, their pushes must add up in the game's order: float
   sums in another order differ in the last bit. `KartLoops_Neighbours` therefore orders everything that touches the same kart.
7. **Moving floors** (escalators, conveyor belts, falling rocks; `kart_gates.cpp`) keep notes in themselves while a kart asks them:
   where they are in this frame, and the triangles near that kart. One kart at a time has a floor, in any order. Each kart gets its
   own triangles back when it asks again. A kart still waits for all earlier ones
   - at a floor that moves in this frame and that nobody before it has asked yet: it has to see the floor where it was a frame ago
     if none of them asks. Which floors move is looked up before each loop;
   - if it asks a floor of which it has not listed the triangles in this loop.

   Until 30.12.2026 every kart near a moving floor waited for all earlier karts. Without that, on an M5 Pro with six threads and
   1,000 racers on the course's grid, no window: Toad's Factory 27.6 -> 38.8 steps a second, Coconut Mall 36.3 -> 37.8 (means of two
   runs, less than 1% apart). With 255 racers both ways reach 60, and one of the two loops takes 3.0 -> 1.3 ms and 2.1 -> 1.3 ms.
8. **The item roulette** reads one state bit of every other kart. It gets the bits noted at the start of the loop, or the new ones for
   the karts before it, instead of waiting for everybody.

Online the loops stay on one thread, whatever the setting says.

## Finding what one kart takes from another

A race that differs shows only a different checksum, up to 600 frames late. These find the kart, the frame and the code:

- `MKW100_TEST_KART_SUMS=<file>,<first>,<last>`: a checksum of each of the 26 objects of every kart after each loop
  (`kart_sums.cpp`). `scripts/mkw100/kart_sums_diff.py A B` names the first kart and object that differ.
- `MKW100_TEST_KART_RAW=<file>,<first>,<last>`: the objects themselves; `kart_raw_diff.py A B` prints the words.
- The recorder, a build with `-DMKW100_ACCESS_TRACE=ON` in its own folder (`kart_access_trace.cpp`): every byte that two
  karts touch in the same loop, by the code that touches it.
  `MKW100_TEST_KART_TRACE=<first race frame>,<every>,<how many>`; `MKW100_TEST_KART_TRACE_ONE=<kart>` keeps only what that
  kart reads from others. `kart_trace_report.py LOG EXE` names the functions.
- `MKW100_TEST_KART_TRACE_PLAN=1` with it checks the plan: it lists only accesses of two karts that neither the plan nor a wait
  keeps in order. **Run it after every change to the kart loops or to native code they call.** Harmless entries it has with 255
  racers: `UpdateCharacterInk` (karts that share a light and have no ink write the same), `CheckKartCollision` (one ball for all
  items, behind a lock), and karts' own units in the entity index (the AI's search for obstacles skips karts; a unit's place in
  the index moves together with the index).
- A floor that one kart at a time has (`AccessTrace::KartHolds`) is listed only if a kart also touches it without having it.
- The recorder sees guest memory only, not state that native code keeps on the host side.
- `MKW100_TEST_SCENE_LISTS=1`: checks the scene's model lists every 60 frames. Two karts that hid or showed a model at once broke
  them (missing karts and drivers on screen); no race checksum shows that. Neither the recorded frames nor the list of functions
  the loops call had it: Bullet Bills, falls and knockouts are rare, and the lists are reached through objects.

## Switches (tests)

| Variable | |
|---|---|
| `MKW100_TEST_KART_THREADS=<n>` | that many threads, the game's own included; 1: the game's own loop. Without it the setting counts |
| `MKW100_TEST_KART_SWITCH=<n>` | turns the setting on or off every n frames, like clicks on the F10 checkbox |
| `MKW100_TEST_KART_PHASES=1/2/3` | only driving / only physics / both |
| `MKW100_TEST_KART_LOOPS=1` | the native loops on one thread (same race) |
| `MKW100_TEST_BALLOON_SERIAL=1` | balloon battles: keep the balloon object update on one thread |

## Results

25.12.2026, on an 8-core laptop, six threads against one.

**The same race.** Whole races with items came out identical, result and every kart's path: 255 racers on Luigi Circuit (three laps and
five), Mushroom Gorge, Coconut Mall, Rainbow Road and in 200cc; a GP race of 100; 24 and 13 racers. So did 255 racers on two
threads, and with the setting switched every 97 frames. The scene's model lists stayed whole, and the recorder's plan check found
nothing that matters in 1,000 frames each on Luigi Circuit and Coconut Mall. Not checked: other courses, play on screen, other PCs.

**Speed.** Luigi Circuit with items, 1,200 to 1,440 frames of the race's first half minute, no window, every picture drawn, no other game
running, average of two runs:

| Racers | One thread | Six threads | |
|---|---|---|---|
| 13 | 5.7 ms (177 FPS) | 5.5 ms (181 FPS) | x1.02 |
| 24 | 7.7 ms (129 FPS) | 7.7 ms (131 FPS) | x1.01 |
| 50 | 11.4 ms (88 FPS) | 10.1 ms (99 FPS) | x1.13 |
| 100 | 18.1 ms (55 FPS) | 15.5 ms (65 FPS) | x1.17 |
| 255 | 31.5 ms (32 FPS) | 24.0 ms (42 FPS) | x1.31 |

FPS here is 1000 / ms, without the 60 FPS limit of the game. Up to 24 racers it gains nothing worth having and costs nothing.

### More than 255 racers

23 and 24.12.2026. The same laptop (Ryzen 7 PRO 6850U, 8 cores), Luigi Circuit, no window, no items, every second step drawn, nothing else running. The real start
grid (`MKW100_TEST_ROAD_GRID=1`; without it all karts past the grid of a test race start on one spot, which no real race does). First
1200 race steps, at 10,240 the first 120.

| Racers | One thread | Six threads | Gain | Steps per second |
|---|---|---|---|---|
| 512 | 62.2 s | 40.2 s | 1.55x | 19.3 → 29.9 |
| 1024 | 116.7 s | 69.8 s | 1.67x | 10.3 → 17.2 |
| 10,240 | 1528 ms a picture | 891 ms a picture | 1.7x | about 1.3 → 2.2 |

- 255 racers, old test grid: 35.9 → 24.3 s, 1.47x. 1024 on the old grid by threads: 2: 1.29x, 4: 1.62x, 6: 1.63x, 8: 1.66x. More than
  four to six threads hardly helps on this laptop.
- What is left is mostly the rest of the game thread: model lists, effects, drawing, sound (`fps-plan.md`).

**Same race, checked by checksum:**

| Race | Threads | Compared |
|---|---|---|
| 255, items, whole race | 2, 4, 6, 7 | running checksum every 600 steps, places and times, against the game's own loops |
| 12, no items, whole race | 6 asked for, stays on one | the same: 12 racers or fewer are never split |
| 255 at 200cc; Mushroom Gorge; Mushroom Gorge at 200cc | 4 or 6 | first 1800 steps |
| 1024, and 1024 on Mushroom Gorge at 200cc | 6 | first 1200 steps |
| 1024 and 512 on the real start grid | 6 | first 1200 steps |
| 10,240 on the real start grid | 6 | first 120 steps, every kart's objects after every loop (`MKW100_TEST_KART_SUMS`) |

At 10,240, 22 of the 409,600 objects differ from the start and never change: memory past the end of the object or never written (heap
headers, leftovers of files), seen with `MKW100_TEST_KART_RAW`. The plan check with 255 racers (200 steps from step 10 and from 1200)
lists only the ink light (all karts write the same value), the entity index numbers and the item test ball (both locked).

**The freeze of 24.12.2026** (10,240 racers, 6 threads, race frame 7328; fixed in 08f9eaa): the queue to the GX worker takes one writer, and
an empty record stood in it, at which the game waited for good. Karts write to it (a star recolours a kart's models every frame). Which
other writer met them was not found, so the commit text, which names two karts, says more than is known. Since then a kart's thread keeps
its notices for the main thread, and any other queue write from a kart waits for its turn; the 10,240 race then ran to the end.

**What that does not cover:** the plan check looked at parts of one race with 255 karts on one course. A gap it did not meet would show
more often with more karts, so with 1024 to 10,240 racers a race is known to repeat only as far as the runs above went.
