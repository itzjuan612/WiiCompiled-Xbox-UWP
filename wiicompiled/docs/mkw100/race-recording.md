# Recording races as video

An option, **off by default**: F10, Recording, "Record races as video" (`[video] record_races` in `UserData\Config.toml`).
While it is on, every race becomes an MP4 file in `UserData\Recordings`, for example
`2026-12-23 07-05-12 Luigi Circuit 1024 racers.mp4`. The page also has a button that opens the folder.

It is there for races the PC cannot play at full speed. A replay would have to draw (and partly compute) all racers
again, so it would run as slowly as the race. A video is smooth on every PC.

## How it works

- **Every picture gets the time of its race step.** The game computes 60 steps for a second of race and never skips one;
  when the PC is too slow, the race runs in slow motion. A picture drawn after step 600 belongs to second 10 of the
  video, however long the PC took for it. With the adaptive frame rate every second step is drawn: an even 30 FPS.
- **The sound is made at the pace of the race.** Normally the game makes its sound by the clock (32,000 samples a
  second), also when the race runs slower. While a race is recorded, `RaceRecorder::SoundMicros` holds the sound within
  25 ms ahead and 40 ms behind of the race's own time. At full speed that is what the clock says anyway.
- **What you hear meanwhile:** at full speed nothing changes. A race down to about 60% of full speed sounds slower and
  deeper; below that the speakers stay silent (`AudioBackend::SetPace`). The file has the sound at normal speed, and
  at full volume even when the game is muted.
- **The game waits for the encoder** if it falls behind (48 pictures may queue up), so nothing is missing in the video.
  Online the other players would wait too: there a picture is left out and the one before it stays longer.
- The F10 menu, the FPS counter and the "REC" sign at the top are not in the video.

One file per race, from the first step of the race (the camera's flight over the course) until ten seconds after the
finish, the way to the next part of the game, or a restart. The pause menu is not recorded: the video goes on where the
race goes on. With "Results scroll by themselves" (more than 12 racers) the video goes on until the list has reached the winner,
and in a team race also shows the next page, where the teams stand above the first place. Course introductions and award ceremonies are not recorded. A game that watches an online race it joined
late starts recording once it has caught up.

## The file

H.264 and AAC in an MP4, made with the video functions of Windows (Media Foundation), on the graphics card if it can and
on the processor otherwise. Nothing has to be installed and nothing new is shipped. On other systems, and on Windows
editions without media features, the option is not shown.

As large as the picture is drawn or shown, whichever is more, at most 1920x1080. A window that changes its shape during
a race gets black bars. The bit rate follows the size: about 12 Mbit/s at 1920x1080 at most, which is just under 100 MB
a minute. **High quality** (F10, below the first switch; `[video] record_high_quality`, off by default) takes about four times
that, for videos that are cut or uploaded: a crowd in motion is hard to compress, and YouTube compresses it once more. A
race drawn at 30 pictures a second gets half of either.

While it is written the file is a fragmented MP4, which can be played up to its last half second even if the game or the
PC crashes. At the end it is copied into an ordinary one, without encoding it again; that takes from half a second to
ten (187 MB on a USB drive) and does not hold up the game. When the game's window is closed during a race, the window
goes at once and the process stays until the file is complete, at most a minute. If a copy was not finished, the video
stays as it was written, and the next recording deletes the unfinished copy (`.mp4.part`).

Recording needs 5 GB of free space to start and ends when less than 2 GB are left.

A race that was saved to disk goes on with its video after a crash: `save-states.md`.

## Measured

23.12.2026, on a laptop with a Ryzen 7 PRO 6850U and its built-in graphics, at 1920x1080:

| Race | Speed | Pictures | File |
|---|---|---|---|
| 12 racers | full speed, with and without recording | 60 a second | 98 MB a minute |
| 512 racers, a whole race of 84 s | 20 steps a second, with and without recording | 30 a second (adaptive frame rate) | 50 MB a minute |
| 1024 racers, the first 27 s | 10 steps a second, with and without recording | 30 a second (adaptive frame rate) | 51 MB a minute |

- **Memory:** 100 to 170 MB more (512 racers: 2802 MB instead of 2634 MB, 1024 racers: 2869 MB instead of 2764 MB).
- **The race** is the same: every result and the checksum of all karts' ways are identical with and without recording.
- **Sound and picture** stay together at any speed. The same race at full speed, at 25 steps a second and at one step a
  second gives the same sound within 15 ms; two recordings at full speed differ by up to 10 ms.
- **A game stopped from outside** (its process ended) in the middle of a race left a file with all pictures up to then.
  Recording also goes on while the window is minimized.

## Code

| File | Part |
|---|---|
| `runtime/src/race_recorder.cpp` | which races, the race's time, sound pace, one writer thread per video |
| `runtime/src/race_video_file.cpp` | the MP4 file (Media Foundation) |
| `patches/aurora/0007-race-recording.patch` | copies the finished picture of a frame to memory, converted to NV12 on the graphics card (`aurora_begin_capture`) |
| `vi.cpp`, `audio.cpp`, `race_oracle.cpp`, `audio_backend.cpp` | the hooks: end of a frame, sound blocks, race steps, playing at a slower pace |

Test switches:

- `MKW100_TEST_RECORD=1` records without changing the setting. A scripted boot race (`--race-auto`, `--race-cpu`) then
  goes on after the finish until its video has the ten seconds after it, and ends the game. Not with
  `MKW100_TEST_RESULTS=<seconds>`: it counts real time, which cuts the video of a slow race short.
- `MKW100_TEST_ADAPTIVE=1` with it: a boot race draws every step otherwise, 60 pictures a second instead of 30.
- `MKW100_TEST_HOST_DELAY=<microseconds>` waits that long in every race step, to try a slow game with few racers.
- `MKW100_TEST_PAUSE=<race frame>` pauses a `--race-auto` race there for about three seconds.
