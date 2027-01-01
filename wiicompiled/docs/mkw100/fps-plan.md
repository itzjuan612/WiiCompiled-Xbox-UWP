# FPS plan for big races (23.12.2026)

> **Old working notes.** The speeds in this file are from early test builds and no longer true. How fast each size runs today: [README](../../README.md#more-than-255-racers).

**24.12.: idea 1 is built and works** (`parallel-karts.md`: 1.5 to 1.7 times as fast with six threads, off by default). The rest is
still a plan, and the numbers below are from before it.

From the kept 1024-racer profile, the game's code and recorded kart positions. "Measured" and "estimated" are marked. All times: the laptop (Ryzen 7 PRO 6850U, 8 cores), Luigi
Circuit, no items. The recorder and the first test steps are described in `parallel-karts.md`.

## Where one picture's time goes at 1024

Real play draws every second race step. Measured: 196.8 ms per picture (117 ms for a step with drawing).
The split is the profile's shares, counted twice for what runs every step.

| Part | ms per picture | Can be shared between cores? |
|---|---|---|
| Karts (`Kart::Manager::Update`) | 116 | yes, see below |
| 3D model lists (`ScnMgr::UpdateScnRoot`, `ModelDirector::Update`) | 24 | probably: a walk over all models, mostly waiting for memory |
| Effects, items, AI manager, race info | 14 | partly, most of it is per racer |
| Drawing: HUD 8.5, models 10, waiting for the graphics thread 5, rest 4 | 27 | hard: one command stream in a fixed order |
| Sound: race logic 9, sound engine about 7 | 16 | the engine perhaps, risky |
| Rest | about 5 | |

The rows add up to a little over the measured total, because they come from two different runs.

**Next limit after the game thread:** the graphics (GX) thread works about 14% of the time in the profile,
16-21 ms per picture. So about 50 pictures a second is the ceiling before that one has to be split too.

## Idea 1: karts on several cores, in the game's order

**Who reads whom.** Of the 412 + 418 functions in the two loops, 16 use the kart manager and 10 of them fetch a kart from it:
- driving and AI loop (3): `UpdateSlipStream` looks at every kart, but only for the one racer named by Raceinfo +0x38, so at
  most one kart a step. The other two are online race data (0x8058D570) and balloon battle (0x8053B6F8).
- physics loop (7): `KartObjectCollision::Update` runs for every kart but fetches its own one (for the scale). The other six are
  items (cloud, lost items, item decision, item hits), the bump effect and the driver's finish pose.
- The regular contact is `CheckKartCollision` with the karts the entity search returns.
- Random numbers: only item decisions, item objects and the driver's idle animation.

**Rule:** karts are handed out in the game's order. A kart waits only for lower-numbered karts near it. The one kart that
looks at everybody runs alone: all before it finish first, all after it start later. Every kart then sees
exactly what it sees today, so races, checksums and online play stay the same.

**How long would karts wait?** Calculated from recorded positions (`waits.py`, in `G:\MKW100\perf1k-results\analysis`): equal work per kart, waiting only
for near karts, no other overhead. A kart's search radius is its collision radius + 25, so two karts meet at
very roughly 300 units (the collision radius itself is not looked up). 600 is the safe distance to use, because karts move during the loop.

| Race | Speed-up on 4 / 7 / 15 cores at 300 | at 600 |
|---|---|---|
| 512, start crowd | 3.8 / 6.4 / 11.4 | 3.3 / 4.8 / 5.9 |
| 512, later (4 samples) | 3.9-4.0 / 6.8-6.9 / 13.8-14.6 | 3.8-3.9 / 6.5-6.7 / 11.6-13.5 |
| 1536 (5 samples) | 3.7-3.9 / 5.8-6.7 / 9.4-13.6 | 2.9-3.8 / 3.8-6.3 / 4.4-11.0 |
| 2048 (5 samples) | 3.9-4.0 / 6.5-7.0 / 12.0-14.7 | 3.6-4.0 / 5.5-6.9 / 8.0-14.3 |
| 10,240 (4 samples, 2 races) | 3.2-4.0 / 4.6-6.9 / 6.1-14.6 | 2.4-3.9 / 2.8-6.8 / 3.0-13.9 |

So waiting for near karts is not the problem, except in a crowd. The limits will be memory, the lower clock with many busy
cores, and whatever the recorder still finds.

**What each thread needs of its own**
- a guest stack and `CpuContext` (the runtime already keeps the current context, call caches and
  floating-point mode per thread; the mode has to be set on each worker)
- the course collision's scratch (`KCLTypeHolder` 0x809C3BD8/DC/E0, `CourseMgr`, the controller) and the entity search's
  result list: about 145 instructions use these addresses, so they can be redirected like the wide-byte sites in `array-sites.txt`
- object collision's scratch (`ObjectsMgr::CheckCollision`, 0x809C44F8 to 0x809C4530)
- `entity_manager.cpp`: search results per thread. `wide_bytes.cpp` already uses atomics. About 35 native helpers
  run inside the loops; each needs a look.
- sounds, effects, items and damage: wait for all earlier karts first (rare: under 1% of the time)

**Could kill it:** a dependency through a pointer handed around, which static reading cannot see. That is what the recorder is for.

## Idea 2: the model lists on the same worker threads

5.3 ms a step is `UpdateScnRoot`'s own walk over the models and 2.1 ms `ModelDirector::Update`'s. Prefetching gained nothing
(6.3 to 6.1 ms), so one core just waits. Several cores can wait side by side: keep an array of the models, renewed when
the list changes, and split it. Same check: identical picture and checksums.

## Idea 3: rewriting the hottest kart code natively

Only after idea 1, because it multiplies with it. Course collision (`KCLController`, about 7% of all time) first: small, pure
arithmetic, and it removes part of the scratch problem. Then wheels and suspension (13%). Must match the original bit for bit.
All collision together is 12%, so no collision rewrite alone gains more than 1.14x.

## Idea 4: drawing

- HUD, 8.5 ms: half of it animates and re-calculates the matrices of the icons. An earlier marker cut was dropped (visibly broken or
  under 5%), so only a version with the same picture counts.
- Models, 10 ms: karts of the same character and vehicle send nearly the same material commands. Keep them and change only the matrices.

## What it could add up to (estimated)

| After | ms per picture at 1024 | Pictures/s |
|---|---|---|
| today (measured) | 197 | 5 |
| 1 karts on 5 cores (116 → 31-45) | 112-126 | 8-9 |
| 2 model lists (24 → 8) | 96-110 | 9-10 |
| effects, items and so on (14 → 6) | 88-102 | 10-11 |
| 3 hottest kart code twice as fast | 72-80 | 12-14 |
| 4 drawing and sound (43 → 27) | 56-64 | 16-18 |

30 pictures a second at full speed needs 33 ms. Laptop: about 512 racers. A PC with cores 1.5-2 times as fast: about 1024.

## Targets and the 10,240 race

The user's targets (23.12.): known bugs first (player count session), then 255 to 1024 racers playable at least, and a 10,240 race
should maybe not take hours.

Measured, first whole 10,240 race (Rainbow Road, one lap, recorded, 23.12.): 11,092 race steps in 3 h 24 min, 1.10 s a step.
The adaptive frame rate was on, so every second step was drawn, as in the 1024 measurement above (196.8 ms for two steps, 98 ms a
step). Ten times the racers cost about 11 times as much, on another track and with the recorder on: **nothing there grows much
faster than the number of racers any more**, and what helps at 1024 should help here.

The log's "lag ... retraces" lines are right in sum (3.38 h) but not step by step: `ProcessTimerEvents` hands on at most 16 retraces
at a time and carries the rest over. The swings between 0.2 and 3.5 s a step are therefore no measurement.

Estimated from the 1024 table above, if the time splits the same way (**not measured at 10,240**, profile it first):

| After | s per step | Whole race |
|---|---|---|
| today (measured) | 1.10 | 3 h 24 |
| karts on 5 cores | 0.63-0.70 | 1 h 55 to 2 h 10 |
| model lists | 0.54-0.61 | 1 h 40 to 1 h 55 |
| effects, items and so on | 0.49-0.57 | 1 h 30 to 1 h 45 |
| hottest kart code twice as fast | 0.40-0.45 | 1 h 15 to 1 h 20 |
| drawing and sound | 0.31-0.36 | 1 h 00 to 1 h 05 |

A crowd is the bad case for karts on several cores (2.4x on 4 cores at worst), so the slow end is the likelier one here.

## Order of work

0. Merge the player count session's final commit. Its crowd rule changes races past 255, so take new reference checksums there
   from that commit first; also profile a short 10,240 run.
1. Build; 12 and 255 racer checksums with `MKW100_TEST_KART_LOOPS` off and on.
2. Recorder build, 24 and 100 racers with items. **Stop if** far-apart karts depend on each other in most steps.
3. Worker threads for the driving and AI loop only (39% of kart time, no kart-kart contact). **Stop if** the checksums cannot be
   kept, or it gains less than 1.1x overall at 1024.
4. The physics loop with waiting. 5. Model lists. 6. Native course collision. 7. Drawing.

Every step: same checksums with 1, 2 and 6 threads, repeated runs, items on, then a look on screen.
