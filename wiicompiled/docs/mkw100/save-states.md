# Save states

For offline races on Windows and on Macs with Apple silicon. Two kinds:

| | F5 and F8 | On disk |
|---|---|---|
| Save | **F5** | **F6**, or by itself every 5 to 60 minutes (F10, Recording, "Long races on disk"; off by default) |
| Go back | **F8**, as often as you like | `Continue-Race.cmd`, after the game was closed or crashed |
| Kept | in memory, until you leave the race | in `UserData\SaveStates`, or a folder you pick |
| Which races | every offline race | the race that `Start-Race.cmd` started the game with |
| While the race is recorded | no | yes, and the video goes on too |

## On disk

`Continue-Race.cmd` goes on from the newest saved race. `.\Continue-Race.cmd -File "<file>"` takes another one. The game first sets the race up
as it did the first time, which takes as long as then, and then goes on from the saved moment.

- **Only the build of the game that saved a race can go on with it.** After an update the game says so and does nothing to the file. Finish a
  long race before you update.
- **A system update can end it too.** The saved race has addresses inside files of Windows or macOS. If an update changed those files, the game says so
  instead of going on. Finish a long race before you let the computer restart for updates.
- **On a Mac** there is no `Start-Race.cmd` and no `Continue-Race.cmd`. A race can be saved when the program was started with the race's options
  (`--race=0x08 --race-players=100`), and it goes on when you start the program with `--continue-race`, or `--continue-race=<file>`, and no other
  option. The files are in `~/Library/Application Support/WiiCompiled/SaveStates`, or in `UserData/SaveStates` of a portable folder.
- **The last good save is safe.** A new one is written under another name (`.part`), checked to be complete, and only then takes the place of the
  last one, which stays as "... (before).mkwstate". Automatic saves (" auto" in the name) never replace one you made with F6. When
  the newest file is damaged, `Continue-Race.cmd` takes the one before it.
- **Room:** each file is about as large as the race's memory, and there are up to four a race. The game leaves 1 GB free on the drive and says so when
  there is too little. The automatic ones are deleted when the race is over; those from F6 stay until you delete them.
- **Memory:** the file is written straight to the drive, 4 MB at a time, so saving needs little memory even with 10,240 racers. The race
  stands still while it is written.
- `[save_states] autosave_minutes` and `folder` in `UserData\Config.toml` are the same settings.

### With a video

A race that is recorded goes on in a second file, "... (part 2).mp4". When the race is over, the game puts the parts together in
"... (whole race).mp4", without encoding anything again, and deletes the last part. The first one stays: it may have more of the race than was
used. Continue the same save again and the next one is called "... (whole race) (2).mp4"; no video is ever replaced. Where the two meet, no picture is missing or there twice; the sound can be off by up to a fiftieth of a second. If the parts cannot be
put together, they stay as they are and follow each other without a gap.

## How it works

`runtime/src/hle/save_state.cpp` explains what a state is, `save_state_disk.h` the file. In short: the guest's memory, the variables of the runtime
that are named with `MKW_SAVE_STATE`, and the guest's threads. Those have stacks of the host with addresses in them, and after a restart
nothing is where it was. So every address in a stack that points into a known block of memory (the program, Windows' own files, the stacks, the
guest's memory) is moved with that block (`HostContext::PutMoved`).

New variables have to be named with `MKW_SAVE_STATE`. For the file they also must be written as bytes: a struct with a container or a time point
in it lists its members with `MKW_SAVE_STATE_FIELDS`, and the compiler says so if it is missing.

Tests: `MKW100_TEST_SAVE_DISK=<frame>,<later frame>` writes a file after the first race frame and ends the game after the second one as a
crash does. A run with `--continue-race` then has to come to the same result as a race without a break.

## Karts drawn together

From 256 racers on, karts of the same kind are drawn as one (`hle/kart_archive_share.cpp`, `patches/aurora/0008-racer-instances.patch`). What that needs is not in a state:

- **The shapes on the graphics card** are kept per "epoch". Every load begins a new one, so the first picture after it records them again from the kart files in the game's memory. That holds for F8 and for a file.
- **Which racers share a kart file**, and the paint of karts in a star, are saved: the game's memory points at them.
- **The lists the helper threads and the "ahead" readers use** (`effects_ahead`, `model_lists`, `sound_ahead`, `kart_gates`) are made anew in every step.

Files have a version of their own since 1.2.0 (`kStateVersion`). An older file is refused with a sentence, before anything of it is read.
