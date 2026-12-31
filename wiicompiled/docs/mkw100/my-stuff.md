# My Stuff folder

A folder in each play stage where you drop replacement game files: custom tracks, texture and UI
archives, music, character and kart archives. The game loads them in place of the disc's or the
mod pack's files, like Riivolution's My Stuff folder on a Wii.

Code: `runtime/src/hle/my_stuff.cpp` (setting, folder), `ApplyMyStuff` in
`runtime/src/hle/storage/dvd.cpp` (matching).

## Where

`MyStuff\` next to the stage's executable:

| Stage | Folder |
|---|---|
| base game | `play\MyStuff\` |
| Retro Rewind | `play-rr\MyStuff\` |
| Item Fever | `play-if\MyStuff\` |
| Retro Rewind + Item Fever items | `play-rr-if\MyStuff\` |
| 8P Splitscreen | `play-ss8\MyStuff\` |

Make the folder if it isn't there. `[paths] my_stuff = "..."` in the stage's
`UserData\Config.toml` names another folder (relative paths are relative to that file). The
environment variable `MKW100_MY_STUFF` overrides both: a folder, or `0` for off (tests).

## How files are matched

The game's file table is built once, at start (`DVDInit`): the disc, then each mod's Riivolution
overlay (Retro Rewind's `RetroRewind6\`, Item Fever, 8P), then the base game's
CPU skins. My Stuff is applied **last**, so the order is **My Stuff > mod > disc**.

Each file in My Stuff (subfolders included) is matched:

1. **By path**, when it is in a subfolder that mirrors the disc: `MyStuff\Race\Course\castle_course.szs`
   replaces only `/Race/Course/castle_course.szs`. A copied `files\` folder works too
   (`MyStuff\files\Race\Course\...`).
2. **By name**, otherwise: `MyStuff\castle_course.szs` (or in any folder of your own, like
   `MyStuff\Tracks\castle_course.szs`) replaces every game file named `castle_course.szs`, as
   Riivolution's My Stuff does. Names compare without case.

Only files the game already has are replaced, with two exceptions where a new file is useful:

- a mirrored path in a folder the game already has (`MyStuff\sound\strm\<name>.brstm`) is added;
- music (`.brstm`) whose name no game file has is added to `/sound/strm/`. Retro Rewind and other
  Pulsar packs look up a track's music there by slot name, which is how Retro Rewind's own My Stuff
  option maps its folder.

Files and folders starting with `.` are ignored. Anything else that matches nothing is logged and
not used.

## Log

`UserData\Logs\...` (and stderr) get one line per file at start and one the first time the game
reads it:

```
[my-stuff] /Race/Course/castle_course.szs <- ...\MyStuff\castle_course.szs (2451968 -> 2602200 bytes)
[my-stuff] /sound/strm/n_Circuit32_n.brstm <- ...\MyStuff\n_Circuit32_n.brstm (... bytes)
[my-stuff] no game file is named notes.txt; not used
[my-stuff] ...\MyStuff: 2 file(s) loaded (0 added); 1 file(s) matched nothing
[my-stuff] game read /Race/Course/castle_course.szs from My Stuff
```

## Setting

On by default: an empty or missing folder changes nothing. F10 > Screen and sound > Advanced has **My Stuff
folder: replacement files (needs restart)**, which also shows how many files were loaded;
`[local_vs] my_stuff = false` in `Config.toml` is the same switch. The folder is read at start, so
changes (new files, the switch) apply from the next start.

## What doesn't work

- **Code mods.** Gecko codes ([they have their own way in](gecko-codes.md)), Kamek and Pulsar code (`.pul`, `.bin` code), cheats and Riivolution
  memory patches aren't file swaps. A file of that name in My Stuff replaces the file, but code the
  build compiled into the executable doesn't change: MKW100 translates mod code ahead of time.
- **Tracks that need other code or another slot.** A custom track replaces an existing course file
  and plays in that course's slot, with that slot's music, minimap and name. Tracks that need new
  slots, cups or a distribution's own code (CT-specific objects, KMP features a distribution adds)
  need the mod. In Retro Rewind, its tracks are numbered files (`/Race/Course/0.szs` is the one
  a race in Luigi Circuit's slot loads, with `/sound/strm/0_N.brstm` as its music): replace those
  names (look them up in its `Tracks` and `strm` folders) to change an RR track or its music.
- **Size limits.** The game loads archives into fixed-size heaps. A replacement much bigger than the
  original (high-resolution texture packs, huge tracks) can fail to load or crash; the log shows
  both sizes. Dolphin-style texture packs (PNG files by texture hash) aren't supported: textures
  must be inside the game's own `.szs` archives.
- **Matching by name reaches a mod's copies too.** Retro Rewind keeps a UI archive per language in
  folders like `/Acene/UI/`, `/Ccene/UI/`; a flat `Race_E.szs` replaces all of them, as on a Wii.
  Mirror the path (`MyStuff\Scene\UI\Race_E.szs`) to replace one only.
- **Music names a mod remaps.** Mods that pick music by track slot (Retro Rewind) don't use the
  disc's course music names for their tracks: name the `.brstm` the way the mod does (its `strm`
  folder, Retro Rewind's My Stuff conventions). Music fast-lap versions are separate files
  (`_n` / `_f`, `_N` / `_F`).
- **Files a mod reads from the SD card** (save data, a pack's own settings) don't go through the disc table and can't be replaced this way.
- **Online.** Every player in a room needs the same files: a different track file desyncs a
  lockstep race. Don't use My Stuff tracks online unless everyone has them.
- **Changes while running.** The table is built once at start.

## Tests

Headless 12-racer races (`--race-cpu --race=0x08`) in private stages, 2026-12-22:

| Case | Result |
|---|---|
| base, empty folder | `fa906b50b69477e8` (the baseline) |
| base, switched off (`MKW100_MY_STUFF=0`) | `fa906b50b69477e8`, "My Stuff folder is off" |
| base, byte-identical copies (course by name, `Race\Common.szs` and `sound\strm\...brstm` by path, `Race_E.szs` in an own folder, a `.txt`, a hidden file, an unknown `.brstm`) | `fa906b50b69477e8`; 6 loaded, 1 added, `.txt` unused, hidden skipped |
| base, Moo Moo Meadows as `beginner_course.szs` + its music as `n_Circuit32_n.brstm` | `4ce64cb2edbff1a5`, race finished; the game read the course, `Common.szs` and the music from My Stuff |
| Retro Rewind 6.13.5, empty / off | race finished (RR headless races aren't deterministic: three runs, three hashes) |
| Retro Rewind, Moo Moo Meadows as `0.szs` + its music as `0_N.brstm`, `Race_E.szs` | race finished; RR's own `0.szs` (1760214 bytes) and `0_N.brstm` replaced, all three read from My Stuff |
