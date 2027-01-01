# Updating MKW100

Two kinds of updates come from outside: a new **WiiCompiled** release, and a new build of a **pack** (Retro Rewind, Item Fever). This page says what each one touches and how to take it.

## A new WiiCompiled release

MKW100 is a fork of [patchzyy/Wiicompiled](https://github.com/patchzyy/Wiicompiled). Its git history records upstream 0.9.3 (`f02d000`) as its base and 0.9.4 (`ffbde83`) and 0.9.5 (`v0.9.5`, `6e41ad0`) as merged, so a new release is an ordinary merge:

```bash
git remote add upstream https://github.com/patchzyy/Wiicompiled.git   # once
git fetch upstream
git checkout -b wiicompiled-<version> origin/main
git merge upstream/main
```

Resolve the conflicts, then follow the checklist below. Places where conflicts are likely:

| Area | Why |
|---|---|
| `README.md` | Ours is MKW100's. Keep ours and copy upstream's into `README-UPSTREAM.md`. |
| `.gitignore` | Keep both sides' lines. |
| `runtime/src/hle/gx/*`, `runtime/src/hle/input/pad.cpp`, `runtime/src/main.cpp` | Both sides change them (GX speed-ups, `--race-auto`, headless). Keep both changes; an MKW100 line usually has a comment saying why. |
| `translator/src/Translator.Core/CodeGen/*` | Upstream's code generator; MKW100's translator changes are in `Lifting/` (site rewrites) and `Analysis/GuestHelperEffectCatalog.cs`. A conflict here needs a careful read. |
| `aurora-main` (submodule) | Take upstream's commit. MKW100's aurora changes are patches in `patches/aurora/`, applied by the build to a private copy; check they still apply: `git -C aurora-main apply --check ../patches/aurora/*.patch`. |

Checklist after the merge (headless, `build-logs/pr-integration/run-case.ps1`; results only compare within one play folder, since `UserData/Config.toml` affects races past 12 racers):

1. Base build passes.
2. 12 racers still gives `fa906b50b69477e8`. A different result here means a change in the game's behaviour (upstream fixed something that changes races, or a merge mistake); find out which before going on.
3. 128 and 255 racers, a 40-racer battle and a 40-racer Team VS finish, with the same results as the build before the merge where nothing in upstream's changes should affect them.
4. Retro Rewind and Item Fever builds pass, and 12 and 100 racers finish (`run-rr.ps1`, `run-if.ps1`).
5. A short play test from the menus (character select, a race, results, the next race).

The 0.9.4 merge (2026-11-14) changed none of these results.

The 0.9.5 merge (2026-12-02) kept 12 racers at `fa906b50b69477e8` and gave 100 racers the same result as the 0.9.4 build (`10be4520248cf7ee` in one play folder). Its conflicts were upstream's per-port controller bindings (kept as the fallback of the F10 row bindings) and GX FIFO / worker changes. Plain Retro Rewind seeds its random numbers from the host clock (only the RR + Item Fever build replays a fixed sequence), so its result hashes vary between runs of the same exe: compare that a race finishes, not its hash. Pack exes for comparison must also be built from the same MKW100 commit: an older exe may lack a later fix that changes races (for example the Thunder Cloud pass fix moved Item Fever's 12-racer hash).

## A new build of a pack (Retro Rewind, Item Fever)

MKW100's pack fixes hold addresses inside one build of each pack's `Code.pul`: the `profile=` sites in `projects/mkwii/mkw100/array-sites.txt` and `player-slot-sites.txt`, and the hooks in `runtime/src/hle/rr_skins.cpp` and `item_fever.cpp`. A new pack build moves its code, so those addresses point at other instructions.

What happens on its own:

- **The build does not fail.** `translate-mod` prints the Kamek code SHA-1 of the pack. If the profile is listed in `projects/mkwii/mkw100/mod-builds.txt` and the digest is not, it leaves that profile's sites out and prints a warning.
- **The game does not crash.** The runtime (`runtime/src/hle/mod_build.cpp`) recognises the same digests. With an unknown one it turns the pack hooks off and caps that pack at **12 racers** (`LocalVs::MaxRacers`), so races run like the unmodified pack. The log says `mod-build: WARNING: this Code.pul is not a build ...`.

To bring big races back for the new build:

1. Note the new digest (the build log line `[mkw100] retro-rewind Kamek code SHA-1 ...`).
2. For each `profile=` site and each address in `rr_skins.cpp` / `item_fever.cpp`, find the same instruction in the new `Code.pul`. Most functions only move; matching the surrounding instructions (with branch offsets and `lis`/`addi` address halves masked) finds them. Re-check by hand any site whose surroundings changed.
3. Update the addresses, then put the new digest in **both** `mod-builds.txt` and `mod_build.cpp` (keep the old line only if both builds are still supported, which needs both address sets, so normally replace it; Retro Rewind does keep both, see below).
4. Run the pack's 12- and 100-racer checks and a menu play test.

### Retro Rewind: more than one build at once

Retro Rewind keeps every supported build (today 6.13.5, 6.14.0 and 6.14.3), so a player whose WheelWizard has not updated yet still gets big races. One MKW100 exe is translated from one `Code.pul` and supports that build; rebuild for the other. The pieces:

- `runtime/include/guest_abi/rr_versions.inc` lists the builds (`MKW_RR_BUILD`: id, Kamek code SHA-1, version, name) and, per hand-written Retro Rewind address, where it is in each later build (`MKW_RR_ADDR(6.13.5, 6.14.0, 6.14.3)`, one column per build in build order). The hooks in `rr_skins.cpp`, `rr_voices.cpp`, `rr_ko_modes.cpp`, `rr_sections.cpp`, `local_vs.cpp`, `boot_race.cpp` and `array_overflow.h` keep naming 6.13.5 addresses: registrations and `MKW_GUEST_NEXT` move through `GuestRegion::Translate`, data addresses through `RrVersions::Map`.
- `translate-mod` detects the build from the `Code.pul` (for RR + Item Fever from the combined marker), prints `[mkw100] module is Retro Rewind 6.14.0 ...`, moves the native index with the same table (`Translator.Core/RetroRewindVersions.cs`) and writes `cpp/mkw100_rr_build.cpp`, which sets `kMkwRetroRewindBuild` in the exe.
- Site lines in `array-sites.txt` / `player-slot-sites.txt` carry `build=<SHA-1 prefix>` and apply only to that build. Plan lines in `rr-item-fever.txt` can carry the same tag (`stub-rr`, `nest-bl`, `nest-ctr` name Retro Rewind module addresses).
- `mod-builds.txt` and `Build-MKW100.ps1` (`$knownPul`) list every build. The runtime (`mod_build.cpp`) accepts only the build the exe was made from and logs `this exe was built for ..., but the Code.pul is ...` otherwise (12 racers, pack hooks off).
- Layout changes go next to the address: `rr_ko_modes.cpp` moves the KO::Mgr fields by 6 bytes for 6.14.0 (its new `localOrder`/`fieldSize`) and Pulsar::System's fields from 0x80 on by 0x5C (KO manager 0xF0 -> 0x14C, racer count 0x108 -> 0x164; the rr-pulsar source does not show this, the binary does: compare the offsets loaded off `System::sInstance` in both Code.pul files). `RrVersions::Is614Layout()` is true for 6.14.0 and 6.14.3, which keeps 6.14.0's layouts. `rr_skins.cpp` handles 6.14.0's Outfit C check, which reads the license's VR directly instead of calling `GetUserVR`.
- Retro Rewind's static per-racer arrays move too, and a 12-entry array written by player id overflows into whatever the new build put after it. 6.14.0 put the Settings manager pointer 0x54 bytes after CustomItems' fallback-item flags (a 100-racer race read settings through a garbage pointer), so those accesses got `index` sites in both builds. After an update, check the headless runs for `unmapped guest touch` and look at what sits after each 12-entry array the hooks or sites do not cover.
- Some of those arrays are only written on certain tracks, so a race on Luigi Circuit proves nothing about them. 6.14.3 marks tracks of one long lap with sections by `RR` (0x5252) in the header of the KMP's checkpoints: SW2 Rainbow Road, and Through the Fire and Flames in the custom track pack. There its hook on `RaceinfoPlayer::UpdateCheckPoint` (0x81855898) notes the passed checkpoints in 12 rows of 32 bytes, and racer 70's row was the hook node of a function called every race frame (issue 71). `rr_sections.cpp` keeps the rows of racers from 12 on. A hook that only newer builds have is named by an address at the end of 6.13.5's static memory, see the "sections" rows of `rr_versions.inc`.
- Retro Rewind updates ship as a delta zip (6.14.0: 1144 files): a 6.14.0 install is the 6.13.5 pack with the zip on top. Stage it that way for tests. 6.14.3 came as a full zip (`6.14.3-full.zip`, 4510 files).
- The RR + Item Fever marker sits at module offset 0xBFF00, just below Item Fever's code (0xC0000). 6.14.3's code and bss run to 0xB2C14, past the 0xAFF00 it used to be at; a later build that grows past 0xBF000 needs a higher `if-offset` and marker.

A new Retro Rewind build: add an `MKW_RR_BUILD` line, a column of addresses (`rr_versions.h` `Pair::moved` and `MapTo` get one more entry), its `build=` sites (all `mulli rX, rY, 0xF0` in the module are slot sites), its plan lines and digests; compare the rr-pulsar source between the two tags for layout changes of the structures the hooks read.

### Retro Rewind with Item Fever's items

The experimental combined build (`-ItemFeverItems`, docs/mkw100/rr-item-fever.md) depends on both packs' builds at once:

- `scripts/mkw100/combine_pul.py` stops when either `Code.pul` is not a build listed in `mod-builds.txt`, so a pack update first goes through the steps above for that pack.
- Its plan, `projects/mkwii/mkw100/rr-item-fever.txt`, holds addresses inside both packs' modules (kept patches, Retro Rewind's code check, `chain` sites). Those need the same remeasuring.
- Its site lists come from the two packs' `profile=` sites through `projects/mkwii/mkw100/profile-merges.txt`, so they follow automatically.
- The runtime recognises it by the marker `combine_pul.py` writes (both source digests), checked against the digests in `mod_build.cpp`.
