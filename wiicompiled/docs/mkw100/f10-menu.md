# The F10 menu

F10 (or Start on a gamepad to leave it) opens MKW100's settings: nine groups at the left, the settings of one at the right, and a bar at the bottom that explains
the one you point at. Written on 30.12.2026 from the design the user chose (test list at the end).

- **Racers** stand first on the first page, as the biggest thing in the menu.
- Each setting has a short name. What it does, when it counts, what it costs in FPS (red) and what it normally is are in the bar at the bottom.
- **Advanced**, closed at the bottom of a group, has the technical and rarely used ones.
- Settings with **Restart** behind their name say "Needs a restart of the game." in the bar. Once changed: "Restart the game to use this change." in yellow, and "Restart the game to use your changes." stays at the bottom of the menu. With a racer count that needs one: "Restart the game to race with 1,000 racers. Until then: 255."
- A setting that needs another one is indented under it and grey while that one is off.
- A green dot marks a setting that is not as normal; the groups show how many there are. **Reset** at the top right puts one group back, after asking.
- **Find a setting** (Ctrl+F) searches the names, the help, the Config.toml keys and other words people use ("star", "blue shell", "fullscreen").
- Mouse; arrow keys, Space or Enter and Escape; or a gamepad: D-pad, A, B, L1 and R1 for the next group, Start to close. Ctrl+click a slider to type a number.
- The text follows the display scaling and the size of the window. In a narrow window the groups go above the settings; in a low one they stand closer together, so that all are in view.

Config.toml, the command line and when a setting counts are the same as before.

## Every setting

The lists of the old menu (the bar with Local VS, Chaos, Online, Resolution, Graphics, Version, Controller settings, Audio) and where each entry is now. "Was in F9 only" ones are also still in the race controls (F9).

### Race

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
|  | Racers (the big number at the top) | `[local_vs] players` | Local VS | next VS race or cup; more than the game was started for: after a restart |
|  | Laps | `[local_vs] laps` | Local VS | next race |
|  | Your start position | `[local_vs] start_position` | Local VS | a series' first race |
|  | CPU difficulty | `[local_vs] cpu_difficulty` | Local VS | next race |
|  | Karts in a crowd | `[local_vs] crowd` | Local VS | at once |
|  | Scoring | `[local_vs] scoring` | Local VS | next race |
|  | Full results of the last race | none | Local VS, at the bottom | shown after a race |
| Advanced | Computer racers drive more carefully | `[local_vs] careful_cpus` | Local VS | at once |
| Advanced | Very Hard speed | `[local_vs] very_hard_boost` | Local VS | next race |
| Advanced | Impossible speed | `[local_vs] impossible_boost` | Local VS | next race |
| Advanced | Use several CPU cores for the karts | `[local_vs] several_cores` | Local VS | at once |
| Advanced | Finish this race or battle now | none | Local VS, debug button | at once |

### Racers

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
| Who you race against | Varied characters, karts and bikes | `[local_vs] diverse_roster` | Local VS | next series |
| Who you race against | Choose who the computer racers are | `[local_vs] rivals` | Local VS | next series |
| Who you race against | its list | `[local_vs] rivals` | Local VS | next series |
| Who you race against, Teams | the skin of a kind, in both lists | `[local_vs] rivals` (`fk-23` instead of the character) | new in 1.2.1 | next series; the first one after a restart, if "Custom characters" was off; not in Retro Rewind |
| Who you race against | Computer racers as Miis | `[local_vs] cpu_miis` | Local VS | next series; not in Retro Rewind |
| Who you race against | Read the Miis folder again | none | Local VS | next race |
| Who you race against | Custom characters | `[local_vs] cpu_skins` | Local VS | after a restart; not in Retro Rewind |
| Who you race against | All characters, vehicles and cups available | `[local_vs] unlock_all` | Local VS | next character selection |
| Teams | Team against team | `[local_vs] rivals` (the fourth part of a kind) | Local VS, the box "Each has a team" at the bottom of the kinds | next series, Team VS past 12 racers |
| Teams | its list | `[local_vs] rivals` | Local VS | next series |
| Teams | Make teams by | `[local_vs] team_size`, `team_custom` | Local VS | next series |
| Teams | Teams | `[local_vs] teams` | Local VS | next series |
| Teams | Racers in each team | `[local_vs] team_size` | Local VS | next series |
| Teams | Racers in each team | `[local_vs] team_sizes` | Local VS | next series |
| Teams | Your team colour | `[local_vs] team_colour` | Local VS | next series |
| Teams | Items hit teammates | `[local_vs] team_hits` | Local VS | next race |
| Teams | Last team standings | none | Local VS | shown after a team race |
| Advanced | Team score | `[local_vs] team_scoring` | Local VS | next series |

### Items

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
| From item boxes | Item distribution | `[local_vs] item_distribution` | Local VS | next race |
| From item boxes | What the item boxes give | `[chaos] item` | Chaos | next race |
| From item boxes | Item odds | `[local_vs] item_odds_you`, `item_odds_cpu` | Local VS | next race |
| From item boxes | Instant item boxes | `[local_vs] instant_boxes` | Local VS | next race |
| From item boxes | Thunder Cloud makes you giant | `[local_vs] mega_cloud` | Local VS | at once; hidden where the mod has its own |
| On the road | Items out at once | `[local_vs] items_out` | Local VS | next race |
| On the road | Every item can lie on the road | `[chaos] all_land` | Chaos | next race |
| Item rain | Items a second | `[chaos] item_rain` | Chaos | next race |
| Item rain | Stars, megas and Bullet Bills | `[chaos] rain_power` | Chaos | next race |
| Item rain | Thunder Clouds too | `[chaos] rain_cloud` | Chaos | next race |
| Item rain | Item boxes a second | `[chaos] box_rain` | Chaos | next race |
| Extra items | An item for everybody every | `[chaos] items_every` | Chaos | next race |
| Extra items | Lightning every | `[chaos] lightning` | Chaos | next race |
| Extra items | Blue shells a minute | `[chaos] blue_shells` | Chaos | next race |
| Extra items | Bob-ombs for other racers every | `[chaos] bombs_every` | Chaos | next race |
| Extra items | For how many of them | `[chaos] bombs_racers` | Chaos | next race |
| Extra items | Extra rows of item boxes a lap | `[chaos] extra_boxes` | Chaos | next race |
| Advanced | Item waiting times | `[local_vs] item_waits` | Local VS | next race; not in Retro Rewind |
| Advanced | Lightning lasts | `[chaos] lightning_length` | Chaos | next race |
| Advanced | Bullet Bills at once | `[chaos] bullets` | Chaos | next race |
| Advanced | Size of Bullet Bills | `[chaos] bullet_size` | Chaos | next race |
| Advanced | Size of explosions | `[chaos] explosions` | Chaos | next race |
| Advanced | Item cycler | `[local_vs] item_cycler` | Local VS | at once |

### Elimination

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
|  | Lap KO: the last ones go out after every lap | `[chaos] knockout_lap` | Chaos | next race |
|  | Racers out each lap | `[chaos] knockout_lap_racers` | Chaos | next race |
|  | Knockout every | `[chaos] knockout` | Chaos | next race |
|  | Racers out at a time | `[chaos] knockout_racers` | Chaos | next race |
|  | Falling off puts you out | `[chaos] knockout_fall` | Chaos | next race |
|  | Being hit puts you out | `[chaos] knockout_hit` | Chaos | next race |
|  | Blue shells spare you | `[chaos] knockout_no_blue` | Chaos | next race |
|  | Standing still puts you out | `[chaos] knockout_still` | Chaos | next race |
|  | You can be knocked out | `[chaos] knockout_me` | Chaos | next race |
|  | Race ends when all players are out | `[chaos] knockout_players` | Chaos | next race |
| Advanced | Lap KO knockouts per lap | `[local_vs] lap_ko_per_lap` | Local VS | next race; Retro Rewind only |

### Chaos

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
| Speed and size | Engine class | `[chaos] cc` | Chaos | next race |
| Speed and size | Gravity | `[chaos] gravity` | Chaos | next race |
| Speed and size | Size of the karts | `[chaos] size` | Chaos | next race |
| Speed and size | Size of your kart | `[chaos] my_size` | Chaos | next race |
| Speed and size | Every kart another size | `[chaos] size_mix` | Chaos | next race |
| Speed and size | Karts grow and shrink | `[chaos] size_wave` | Chaos | next race |
| For everybody | Everybody starts with | `[chaos] everyone` | Chaos | next race |
| For everybody | Who gets it | `[chaos] everyone_who` | Chaos | next race |
| For everybody | The first time | `[chaos] everyone_first` | Chaos | next race |
| For everybody | And again every | `[chaos] everyone_again` | Chaos | next race |
| For everybody | You and the others take turns as giants | `[chaos] mega_swap` | Chaos | next race |
| For everybody | Every hit does something else | `[chaos] random_hits` | Chaos | next race |
| For everybody | You never stop accelerating | `[chaos] go` | Chaos | next race |
| Advanced | Handling | `[chaos] handling` | Chaos | next race |
| Advanced | Acceleration | `[chaos] acceleration` | Chaos | next race |
| Advanced | Grip in turns | `[chaos] grip` | Chaos | next race |
| Advanced | Off-road slows karts down | `[chaos] off_road` | Chaos | next race |
| Advanced | Weight | `[chaos] weight` | Chaos | next race |
| Advanced | Weight of your kart | `[chaos] my_weight` | Chaos | next race |

### Screen and sound

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
| During the race | Minimap | `[local_vs] minimap` | Local VS | at once |
| During the race | Speedometer | `[local_vs] speedometer` | Local VS | at once |
| During the race | Racer count under your place | `[local_vs] racer_total` | Local VS | at once |
| During the race | Minimap drawn the game's own way | `[local_vs] plain_map` | new | at once |
| During the race | Plain digits for your place | `[local_vs] simple_place` | new | at once |
| During the race | Names above racers in the biggest races | `[local_vs] big_race_names` | new | at once |
| During the race | Results scroll by themselves | `[local_vs] results_scroll` | Local VS | at once |
| During the race | Item warnings | `[local_vs] warnings` | Local VS | at once |
| Picture | Resolution | `[video] resolution_multiplier` | Resolution | at once |
| Picture | Display mode | `[video] display_mode` | Graphics | at once |
| Picture | VSync | `[video] vsync` | Graphics | at once |
| Picture | Show FPS | `[video] show_fps` | Graphics | at once |
| Picture | Low-detail computer racers | `[video] low_detail_cpus` | Graphics | next race |
| Picture | Low-detail course | `[video] low_detail_course` | Graphics | next race |
| Sound | Master volume | `[audio] volume` | Audio | at once |
| Sound | Music | `[audio] music_volume` | Audio | at once |
| Sound | Sound effects | `[audio] sound_effects_volume` | Audio | at once |
| Sound | Menu sounds | `[audio] ui_volume` | Audio | at once |
| Sound | Voices | `[audio] voices_volume` | Audio | at once |
| Sound | Mute | `[audio] muted` | Audio | at once |
| Sound | Mute shortcut | `[audio] mute_key` | Audio | at once |
| Sound | Hear only the karts near you | `[audio] near_sounds_only` | new | at once |
| Sound | Sound when your place changes | `[local_vs] place_sound` | Local VS | at once |
| Sound | Mute the music while other media plays | `[audio] attenuate_music_when_media_plays` | Audio | at once |
| Advanced | Aspect ratio | `[video] widescreen` | Graphics | after a restart |
| Advanced | Keep that aspect ratio | `[video] force_aspect` | Graphics | at once |
| Advanced | No bloom | `[video] disabled_post_processing_paths`, 0x10 | Graphics | next race or menu |
| Advanced | No copy filter | `[video] disable_copy_filter` | Graphics | at once |
| Advanced | Draw distance of computer racers | `[video] far_cpu_distance` | Graphics | at once |
| Advanced | Shadows of far racers | `[video] far_shadows_distance`, 0 always | new | at once |
| Advanced | Leave them out from, how many racers | `[video] far_looks_from` | new | at once |
| Advanced | Race frame interpolation | `[video] frame_interpolation_fps` | Graphics | at once |
| Advanced | MetalFX spatial upscaling | `[video] metalfx_spatial_upscaling` | Graphics | at once; Mac only |
| Advanced | Skip things whose shaders are not ready | `[video] skip_unready_pipelines` | Graphics | at once |
| Advanced | Every second picture when a race slows down | `[local_vs] adaptive_30fps` | Local VS | at once |
| Advanced | Always every second picture, from how many racers | `[local_vs] half_pictures_from`, 0 never | Local VS | next race |
| Advanced | Graphics memory | `[local_vs] graphics_memory` | Local VS | after a restart |
| Advanced | Mix the sound on a thread of its own | `[audio] mix_worker` | Audio | at once |
| Advanced | My Stuff folder | `[local_vs] my_stuff` | Local VS | after a restart |
| Advanced | Graphics API | `[video] graphics_api` (not changed here) | Graphics | only shown |

### Controls

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
| Players | Players and their devices, presets, buttons and keys, Shake to trick | `[controller]`, also `motion_trick`, `motion_trick_sensitivity`; keyboard and devices in the pad files | Controller settings | at once |
| Players | Unrecognized controllers: Set up, Fix mapping | none | Controller settings | at once |
| All controllers | Vibration | `[controller] rumble` | Controller settings | at once |
| Advanced | Wii Remote setup (Bluetooth) | `[controller]` wii_remotes, wii_auto_pair, wii_sensor_bar, wii_ir_sensitivity | Controller settings | pairing at once, the rest after a restart |
| Advanced | Dolphin expressions | the expressions file | Controller settings, in "Customize buttons" | at once |

### Recording

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
| Video | Record races as video | `[video] record_races` | Graphics | next race |
| Video | High quality | `[video] record_high_quality` | Graphics | next race |
| Video | Your videos | none | Graphics | at once |
| Video | "The game cannot record videos on this system." | none | new (the part was just missing) | systems that cannot record |
| Long races on disk | Save by itself | `[save_states] autosave_minutes` | new | at once; Windows only |
| Long races on disk | Save the race | none | new (F6) | at once; Windows only |
| Long races on disk | Saved races | none | new | at once; Windows only |
| Long races on disk | Where they are kept | `[save_states] folder` | new | at once; Windows only |
| During an offline race | The computer drives for me | not saved | F9 only | at once |
| During an offline race | Camera | not saved | F9 only | at once |
| During an offline race | when the camera on the leader changes over | not saved | F9 only | at once |
| During an offline race | Say whose view it is | `[local_vs] view_label` | F9 only | at once |
| During an offline race | Look back now and then | not saved | F9 only | at once |
| During an offline race | Race controls (F9) | not saved | F9 only | at once |

### Online

| Part | Setting | Config.toml | Was in | Counts from |
|---|---|---|---|---|
|  | You, Host a room, Join a room | `[netplay]` name, character, vehicle, port, this_pc_only, delay, slow_kick_percent, slow_kick_seconds, watching, join | Online (a button to a window of its own) | at once |
| Advanced | Grand Prix races in a friend room | `[netplay] gp_races` | Local VS | the room's next Grand Prix |

Also from the old bar: the version is in the title (point at it for the build and the changelog), "Hide (F10)" and "Exit game" (was "X") are at the top right. The old button "Everything back to normal" is the "Reset" of each group.

**In 1.2.1 the old Chaos page became three groups** (the user's wish: it had 42 settings). What comes from an item or falls from the sky is in Items, who goes out is in Elimination, and what changes how karts are
and drive is in Chaos. The Config.toml keys are the same, still under `[chaos]`, and searching for "chaos" finds all of them. "Reset" of a group only puts back what is in it now.

## Adding a setting

1. `runtime/src/settings_menu_table.cpp`: one row, where it should stand. Its key is `<section>.<key>` as in Config.toml.
2. In the file the setting belongs to, in its `BindSettings()`: `SettingsMenu::Bind("<key>", {.get = ..., .set = ..., .normal = ..., .low = ..., .high = ...})`. `set` also writes Config.toml.
3. A line in the list above.

A chaos option needs only its line in `Chaos::kEntries` and the row. What each field means is in `runtime/include/settings_menu.h`. If one half is missing the log says so
(`settings-menu`); a setting without a row still shows under Screen and sound, Advanced. `settings_menu.cpp` draws everything and knows no setting by name.

Nothing of the menu runs while it is closed: `settings_overlay::Draw` returns at its first check, and the settings are handed over the first time it opens.

`MKW100_TEST_SHOW=race`, `racers`, `items`, `elimination`, `chaos`, `screen`, `controls`, `recording` or `online` starts with the menu open at that group (`odds`: at the item odds), for pictures. With `-advanced` behind it, such as
`chaos-advanced`, the page is scrolled down to its Advanced part, which is open.

## To test

When the PC is free, in this order. First build: all of it was only written.

### 1. Settings from 1.1.0

`docs/mkw100/f10-menu-test.toml` has every setting of the menu that 1.1.0 kept, with another value than the usual one. "Use Wii Remotes" is left on, and "Custom sizes" off.

1. Keep your own `play/UserData/Config.toml` as a copy. Put the test file in its place, start the game and open F10 without changing anything. Every group shows the values in the third column of the big table below, and what is new in 1.2.0 is at its normal value.
2. Go through all groups, close the game, and compare the file with the test file (`fc.exe`): the same settings with the same values. Opening the menu writes nothing; only the window's place and size may be new.
3. The same file with 1.1.0 itself shows the same values in its old menu.
4. Add `[local_vs] unknown = 1` and a comment, change one setting: the unknown setting is still there.
5. Your own file back: the menu shows what it showed in 1.1.0.

### 2. The menu itself

1. F10 opens and closes it, in the game's menus and in a race; Escape and the Hide button close it; the game's controls are off while it is open and work again after. Closing it with A or Enter on "Hide" must not press anything in the game.
2. Open Advanced in each of the nine groups (in the normal game Elimination has no Advanced): nothing cut off, no text over other text. The log has no `settings-menu` line.
3. Change one switch, one list and one slider, close the game, start it again: they are kept, with green dots and counts. Reset asks, then puts only that group back.
4. Find "star", "fullscreen", "zzz". Escape first clears the search, then closes the menu.
5. Keyboard only, then a gamepad only: reach every kind of control, open a list and leave it with B, change group with L1 and R1, close with Start (the game must not pause by it).
6. Bind a key and a gamepad button: the button pressed must not also press something in the menu. Escape can still be bound.
7. Small window (640 x 480), 1920 x 1080, 4K at 150% or 200% scaling, and a window moved between two displays of different scaling.
8. FPS in the same race (255 racers) before and after this version, menu closed: the same.
9. Mac and Linux: it starts, and the text is a normal font and not a pixel font.

### 3. Every setting once

From normal settings, not from the test file. In each group: change it, look, put it back. "Counts from" in the lists above says whether that needs a new race or a new start.

| Group | Setting | With the test file | Change it, and see |
|---|---|---|---|
| Race | Racers | `150` | type 24 and press F10 at once: a VS race has 24 racers |
| Race | Laps | `5` | 2: the race has 2 laps |
| Race | Your start position | `9` | First: you start in front; later Grand Prix races go by the standings |
| Race | CPU difficulty | `3` | Easy, then Rules page: the race is easy, then as the rules page says |
| Race | Karts in a crowd | `"through"` | race with 600 racers, change it during a jam: it counts at once |
| Race | Scoring | `"linear"` | Simple steps: the results give the points the help bar shows |
| Race | Full results of the last race | - | after a race: everybody is in the list, you are marked |
| Race | Computer racers drive more carefully | `true` | switch it on during a race on Rainbow Road: fewer fall from then on |
| Race | Very Hard speed | `60` | 0, difficulty Very Hard: slower racers from the next race |
| Race | Impossible speed | `120` | 200, difficulty Impossible: faster racers from the next race |
| Race | Use several CPU cores for the karts | `false` | switch it during a race of 255: the FPS change |
| Race | Finish this race or battle now | - | in a race: it ends with everyone in place |
| Racers | Varied characters, karts and bikes | `false` | on: the field is mixed again in the next series |
| Racers | Choose who the computer racers are | - | switch it on: one line of any character; the next series has them |
| Racers | the list of who they are | - | Funky Kong on the Flame Runner: all computer racers are; a second line and "starts together" work |
| Racers | the skin of a kind | `rivals = "fk-23:any:100:1,mr-5:any:100:5"` | with a skins folder: the list shows heads, only vehicles the skin has; the next race has them. Without one: a sentence below says why they look normal |
| Racers | Computer racers as Miis | `"some"` | All of them: Miis drive in the next series |
| Racers | Read the Miis folder again | - | put a Mii file in UserData/Miis, press it: the count in the help bar is right after the next race |
| Racers | Custom characters | `"retro_rewind"` | the help bar counts the skins or names the missing folder; Off counts after a restart |
| Racers | All characters, vehicles and cups available | `false` | on: everything is there once the character selection is opened again |
| Racers | Team against team | `rivals = "0:any:100:1,7:any:100:4"` | off: the list goes away. On again: Marios in red against Luigis in green, Team VS with 24 racers has those teams |
| Racers | the list of teams | - | change a colour and a number: the text below counts them right, the race has them |
| Racers | Make teams by | `team_size = 8` | grey while Team against team is on. Each of the three shows its own setting below |
| Racers | Teams | `5` | (by Team count) 3 teams: Team VS with 24 racers has 3 |
| Racers | Racers in each team (by size) | `8` | (by Team size) 6: 24 racers make 4 teams |
| Racers | Racers in each team (each colour) | `"20,0,0,10,0,0,0,0,0,0,0,0"` | (Custom sizes) red 16, green 8 with 24 racers: just that |
| Racers | Your team colour | `"blue"` | Random: another colour can come |
| Racers | Items hit teammates | `false` | on: a shell hits a teammate |
| Racers | Last team standings | - | after a Team VS race: the right points |
| Racers | Team score | `"total"` | Average per member: the team results show averages |
| Items | Item distribution | `"tight"` | Generous: the help bar changes with it; stronger items further forward from the next race |
| Items | What the item boxes give | `4` | The game's own: normal items; Only Bananas: only those |
| Items | Item odds | `item_odds_you = "star:3", item_odds_cpu = "banana:0"` | both numbers are in the table. Star 0 for you: none come. Type a number and press F10 at once: it is kept |
| Items | Instant item boxes | `false` | on, 24 racers: the item is there at once |
| Items | Thunder Cloud makes you giant | `true` | the Thunder Cloud strikes you: you are giant; off: small |
| Items | Items out at once | `"field"` | 30: with 24 racers as in the original |
| Items | Every item can lie on the road | `0` | the first choice: with 24 racers a racer who is hit drops lightning and the like |
| Items | Items a second | `10` | items fall; the FPS line is red in the help bar |
| Items | Stars, megas and Bullet Bills | 20% (new in 1.2.0) | None: no stars, megas and Bullet Bills fall |
| Items | Thunder Clouds too | `1` | with item rain: a Thunder Cloud comes now and then |
| Items | Item boxes a second | `3` | boxes fall and go after 12 s, also without item rain |
| Items | An item for everybody every | `20` | an item in empty hands every 20 s |
| Items | Lightning every | `45` | lightning every 45 s |
| Items | Blue shells a minute | `6` | about six a minute |
| Items | Bob-ombs for other racers every | `25` | others get Bob-ombs every 25 s |
| Items | For how many of them | `50` | about half of them; grey while the one above is off |
| Items | Extra rows of item boxes a lap | `4` | four more rows of boxes |
| Items | Item waiting times | the game's own times (new in 1.2.0) | Lightning 0: it can come right at GO. Not there in Retro Rewind |
| Items | Lightning lasts | `300` | small three times as long |
| Items | Bullet Bills at once | `12` | The game's own (far left): one at a time |
| Items | Size of Bullet Bills | `300` | a big Bullet Bill |
| Items | Size of explosions | `400` | a huge fireball |
| Items | Item cycler | `"debug"` | Y and D-pad picks an item in a race; Infinite items: it is not used up |
| Elimination | Lap KO: the last ones go out after every lap | off (new in 1.2.0) | the Lap KO list below |
| Elimination | Racers out each lap | Fits the field (new in 1.2.0) | the Lap KO list below |
| Elimination | Knockout every | `30` | a round every 30 s; Off: none |
| Elimination | Racers out at a time | `2` | two go each time; grey while Knockout is off |
| Elimination | Falling off puts you out | `1` | you fall: "OUT!" |
| Elimination | Being hit puts you out | `2` | the four choices; By any hit: a banana puts you out |
| Elimination | Blue shells spare you | off (new in 1.2.0) | you lead and a blue shell comes: you fly but stay in |
| Elimination | Standing still puts you out | after 10 s (new in 1.2.0) | stand still: a countdown, then out. Grey while falls and hits are both off |
| Elimination | You can be knocked out | `0` | with it off you stay in after a fall |
| Elimination | Race ends when all players are out | off (new in 1.2.0) | you go out: the race ends after a few seconds |
| Elimination | Lap KO knockouts per lap | `7` | Retro Rewind only: a Lap KO with 24 racers takes that many each lap; not there in the normal game |
| Chaos | Engine class | `500` | the help bar says how many times as fast; The game's own: normal speed |
| Chaos | Gravity | `50` | long jumps |
| Chaos | Size of the karts | `60` | small karts |
| Chaos | Size of your kart | `200` | only yours is big |
| Chaos | Every kart another size | `1` | all sizes |
| Chaos | Karts grow and shrink | `10` | they grow and shrink in 10 s |
| Chaos | Everybody starts with | `2` | at GO everybody is giant |
| Chaos | Who gets it | `1` | only light ones (Toad, babies) |
| Chaos | The first time | `15` | 15 s after GO instead of at once |
| Chaos | And again every | `40` | again after 40 s |
| Chaos | You and the others take turns as giants | `20` | you and the others take turns |
| Chaos | Every hit does something else | `1` | a banana does something else |
| Chaos | You never stop accelerating | `1` | the kart drives without the button |
| Chaos | Handling | `200` | it turns more sharply |
| Chaos | Acceleration | `300` | top speed at once after a stop |
| Chaos | Grip in turns | `30` | it slides |
| Chaos | Off-road slows karts down | `0` | grass does not slow you |
| Chaos | Weight | `400` | bumps throw karts further |
| Chaos | Weight of your kart | `10` | everybody pushes you around |
| Screen and sound | Minimap | `false` | it comes and goes during a race |
| Screen and sound | Speedometer | `false` | the same |
| Screen and sound | Racer count under your place | `true` | the count under your place with 300 racers from 13th on |
| Screen and sound | Results scroll by themselves | `true` | the results roll up to the winner |
| Screen and sound | Item warnings | the second choice (new in 1.2.0) | All: a warning for a red shell behind you too |
| Screen and sound | Resolution | `1.5` | 4x: sharper at once. 6x and 8x are grey with 120 FPS |
| Screen and sound | Display mode | `"borderless"` | each of the three; Alt+Enter changes what the menu shows |
| Screen and sound | VSync | `true` | at once |
| Screen and sound | Show FPS | `false` | the number at the top right |
| Screen and sound | Low-detail computer racers | `false` | 24 racers: simpler models from the next race |
| Screen and sound | Low-detail course | `true` | 24 racers: fuller course from the next race |
| Screen and sound | Master volume | `0.9` | 0: silent |
| Screen and sound | Music | `0.8` | only the music |
| Screen and sound | Sound effects | `0.7` | only the effects |
| Screen and sound | Menu sounds | `0.6` | only the menu sounds |
| Screen and sound | Voices | `0.5` | only the voices |
| Screen and sound | Mute | `true` | the key of the next setting switches it, in the menu too |
| Screen and sound | Mute shortcut | `16` | it shows M. Bind another key: that one mutes |
| Screen and sound | Sound when your place changes | `false` | the sound comes when your place changes |
| Screen and sound | Mute the music while other media plays | `true` | play a video in a browser: the music stops, the help bar says so |
| Screen and sound | Aspect ratio | `false` | 16:9 after a restart |
| Screen and sound | Keep that aspect ratio | `true` | a tall window: black bars; off: none |
| Screen and sound | No bloom | `disabled_post_processing_paths = 0x10` | the glow is back from the next race |
| Screen and sound | No copy filter | `false` | a little sharper at once |
| Screen and sound | Draw distance of computer racers | `20000` | No limit (far right): far karts are back at once |
| Screen and sound | Race frame interpolation | `120` | Off: 60 again; 180 works on a fast display |
| Screen and sound | MetalFX spatial upscaling | `true` | Mac only; not there elsewhere |
| Screen and sound | Skip things whose shaders are not ready | `false` | on: no stutter with new effects |
| Screen and sound | Every second picture when a race slows down | `false` | a race of 500 that slows down draws at 30 |
| Screen and sound | Always every second picture | `300` | a race of 300 draws every second picture, one of 255 all of them |
| Screen and sound | Graphics memory | `"save"` | Full after a restart (memory in the Task Manager) |
| Screen and sound | Mix the sound on a thread of its own | `false` | no gap in the sound while switching |
| Screen and sound | My Stuff folder | `false` | on, a course file in the folder: it is there after a new start; the help bar counts it |
| Screen and sound | Graphics API | - | it names the one in the log |
| Controls | Players, devices, buttons, Shake to trick | `motion_trick = true, motion_trick_sensitivity = 5` | "Shake to trick" is on at the highest level, and the devices, presets, buttons and keys set in 1.1.0 are still there; bind one button and one key |
| Controls | Unrecognized controllers | - | only there with such a device: Set up starts the assistant |
| Controls | Vibration | `false` | on: it shakes at a hit |
| Controls | Wii Remote setup (Bluetooth) | `wii_auto_pair, wii_sensor_bar = "above", wii_ir_sensitivity = 4` | the three are shown so; a Wii Remote can be paired; "Use Wii Remotes" asks for a new start |
| Controls | Dolphin expressions | - | expressions set in 1.1.0 are there; Import from Dolphin answers |
| Recording | Record races as video | `true` | a race makes a video; the help bar counts its seconds |
| Recording | High quality | `true` | off: the next video is smaller |
| Recording | Your videos | - | the folder opens |
| Recording | "The game cannot record videos on this system." | - | Linux only: the text instead of the four above |
| Recording | Save by itself | `5` | a race from Start-Race.cmd is saved every 5 minutes |
| Recording | Save the race | - | "Race saved to disk", as with F6 |
| Recording | Saved races | - | the folder opens |
| Recording | Where they are kept | the folder | Windows' own window; the help bar shows the folder picked |
| Recording | The computer drives for me | - | the computer drives; F9 shows the same |
| Recording | Camera | - | each of the four; V does the same with F9 open |
| Recording | when the camera on the leader changes over | - | there with "Behind the leader": the seconds count |
| Recording | Say whose view it is | `"instead"` | each of the three with the camera on the leader |
| Recording | Look back now and then | - | it looks back now and then while the computer drives |
| Recording | Race controls (F9) | - | the menu closes, the F9 window is there |
| Online | You, Host a room, Join a room | as in its `[netplay]` part | Name "Tester", Luigi on the Standard Kart M, port 7200, delay 6, 40% for 45 s, address 100.64.0.9:7200. Open a room for this PC only: the menu closes, the room's window comes |
| Online | Grand Prix races in a friend room | `8` | 2: the friend room's next Grand Prix has 2 races |

### Lap KO
1. 12 racers, Lap KO on, "Fits the field": 6 laps, two go out after each; the last one left wins; the results have everybody in the right place.
2. 150 racers: 10 laps, 15 each. Racers set to 3 each lap, and laps set to 5: the numbers fit.
3. You are among the last over the line: "OUT!". With "You can be knocked out" off you stay in.
4. Split screen with two players; "Race ends when all players are out".
5. Together with "Falling off puts you out" and "Being hit puts you out".
6. A Grand Prix of four races: points and standings.
7. Save state (F5, F8) in the middle of a Lap KO race.
8. Retro Rewind, online and battle: nothing of it happens.
