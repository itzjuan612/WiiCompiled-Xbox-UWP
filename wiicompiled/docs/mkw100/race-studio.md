# Starting a race straight away, race controls and chaos options

For offline races: pick everything in one window (or one command), then steer the race with keys or a small panel, and change how the
game plays. Everything here is off unless you ask for it.

## The start window

`Start-Race.cmd` in the MKW100 folder opens it: track, character, vehicle, racers (up to 10240), laps, your place on the grid, who drives (you
or the computer), the other racers and their looks, the camera, recording, and the chaos options below. "Copy as command" gives the same race as one line:

```
.\Start-Race.cmd -Track "Rainbow Road" -Character "Dry Bowser" -Vehicle "Piranha Prowler" -Racers 1024 -Driver computer -Record
.\Start-Race.cmd -Racers 1024 -Chaos "size:50,cc:400"
.\Start-Race.cmd -Racers 255 -GiveMe bulletfirst -FromLap 1
.\Start-Race.cmd -Racers 255 -Laps 12 -Chaos "knockout:30" -Camera tv -Driver computer
.\Start-Race.cmd -Racers 1024 -Chaos "size:300" -Save Giants
.\Start-Race.cmd -Setup Giants
.\Start-Race.cmd -Racers 1000 -Rivals "500 Bowser on Bowser Bike, 500 Wario on Wario Bike"
.\Start-Race.cmd -Surprise
.\Start-Race.cmd -List
```

Names may be shortened as long as one entry fits. `-List` shows every track, character, vehicle and chaos option. `-Start` is a place, `first`
or `last`; `-Rivals` is `varied` or `standard`; `-ShowCommand` prints the game's own options instead of starting it; `-Game` names another
`WiiCompiled.exe` than `play\WiiCompiled.exe`. The window remembers its last choices (`UserData\race-studio.json`), the game's settings stay as they are.

"Give me" (`-GiveMe`) hands you items while you race: a star, a mega or a Bullet Bill again and again, several in turn, or a Bullet Bill first and
then star and mega in turn. "From lap" (`-FromLap`) says when it begins: 0 is GO, 1 is when you first come over the start line, which from the back of a
big field takes up to a whole lap of its own, 2 a lap later.

**Setups.** Type a name next to "Setup" and press Save to keep everything in the window under it; picking a name brings it back (`-Save`, `-Setup`; they
are in `UserData\race-setups.json`). "Surprise me" (`-Surprise`) picks another track, character with a vehicle that fits, and two to four chaos options
from values that play well; racers, laps and the rest stay. On the command line what you name yourself wins over both.

**The other racers** (`-Rivals`, or "Choose" in the window): everybody, the standard twelve, or up to twelve kinds you choose, each a character (or any), a vehicle (or any that
fits) and how many of them. The numbers are shares, the field is always full: `Bowser, Daisy` is half and half, `any on Quacker` puts everybody on the Quacker,
`3 Peach, 1 Funky Kong on Flame Runner` is three to one. You are not counted in, so against 1000 racers it is 999 that are shared out. The kinds are mixed all over the
start grid; with `, together` at the end each kind stands in one block, the first in front. Vehicles go by the American or the PAL name (Flame Runner is the Bowser Bike).
For races from the game's menus the same is in F10, Racers, "Choose who the computer racers are" (`rivals` under `[local_vs]` in Config.toml), from the next series on:
Grand Prix, VS and battle, offline.

**Teams with their own characters and vehicles** (more than 12 racers): put a colour behind each kind, `1000 Mario for red, 1000 Luigi on Mach Bike for green`. The
numbers are the team sizes. Kinds with the same colour are one team, `any light for blue` takes the characters of one weight, and the word `teams` at the end gives every kind a
colour by itself. You are in the team with your character, else in the first. It is a team race then: names and map in the team's colour, teams in the results. In F10 it is
"Each has a team" under the same setting, for Team VS from the menus; there the colour you chose for yourself counts first. The game's own option is a fourth part, the colour's
number: `--race-teams --race-rivals=0:any:1000:1,7:22:1000:4` (1 red, 2 orange, 3 yellow, 4 green, 5 blue, 6 purple, 7 pink, 8 cyan, 9 lime, 10 brown, 11 white, 12 magenta).

**Skin against skin.** Instead of a character, a kind can have one certain skin from your Retro Rewind or Character Expansion folder:
`-Racers 1001 -Rivals "500 fk-23 for red, 500 mr-5 for blue"`. The name is that of its files, character and number: `ma_bike-mr-5.szs` is Mario's skin 5 on
the Mach Bike (`ma-5` is taken for `mr-5` too). In the window it is the column behind the vehicle. They drive the vehicles the skin is there for, or the one you
name (`fk-23 on Flame Runner`). The folder is found as for "Their looks" below, whose setting can stay on `usual`; then Character Expansion counts if both are
there. Without the folder, the skin or the vehicle these racers have the character's normal look; Start-Race and the log (`rivals`, `base-skins`) say why. Skins have
no team colours: every team has a rim in its colour on the minimap then, and its colour on the name tags. Up to 255 racers they have the full models. In a bigger
race everybody with the same skin shares one file and has its simple driver model. In about 100 of the 389 Character Expansion skins that model is another
character's: up to 1,024 racers of a race get the full one instead, and in races of more than 4,096 those skins are left out. Split screen has the normal looks
only. The game's own option: `--race-rivals=fk-23:any:500:1,mr-5:any:500:5`. In F10 it is the list beside the character.

**Their looks** (`-Looks`): `usual`, `cx` (Character Expansion) or `rr` (Retro Rewind). The other racers then wear custom characters from the folder of that mod,
which has to be there: a `play-rr-cx` or `play-rr` folder next to the game's, or `skins_character_expansion` / `skins_retro_rewind` under `[paths]` in Config.toml. Off
unless you ask for it, as these files have no simple models for racers far away: they cost frame rate. Past 255 racers, 255 of them get one, spread
over the field. F10 (Racers, "Custom characters") sets the same for every race.
`everybody` (`--race-skins=cx:all`) makes every computer racer one of the custom characters, in any size of race, with their own heads on the minimap and in the
results and their own voices; the folder's characters are dealt out in turn, so `-Rivals` does not apply. In a big race each has a simple model far away.
`-OwnLook fk-23` (`--race-own-skin=fk-23`) gives you one yourself: the character and number are those of the file in the folder (`ma_bike-fk-23.szs` is Funky Kong
number 23 on the Mach Bike), and the character and vehicle you pick have to be the file's.

**Whom you see** (`-Camera leader`): `-CameraFrom 5` stays with you until five seconds after GO, `-CameraStay 8` is how long it stays with somebody who has lost the
lead, and `-CameraBack 20:5` goes back to you every 20 seconds for 5, but not while the winner comes in. The F9 window has the last two for a race that is running.

**"Unknown command-line option".** The message ("... only accepts --race[=<course id>], ...") means that the game is older than the window: after an update of the
files, run `Install-MKW100.cmd` again, which rebuilds the game and keeps settings and saves. The window says so itself now.

**My Stuff.** The button opens the folder `MyStuff` next to the game: tracks, textures and music there replace the game's files of the same name (see
`runtime/src/hle/my_stuff.cpp`). It works together with everything here. The start grid and the extra item boxes read the road, the computer's route and the checkpoints of
whatever track is loaded, so most custom tracks should do; one with a broken route or without room gets the plain rows behind the line. No custom track was tried past 255 racers.

**The list of moments.** Next to every recorded video is a text file with the same name: what happened to you and when, in the time of the video.

```
0:00 1024 racers
0:04 GO
0:31 Bullet Bill
0:41 Up 212 places, now 803rd
1:10 Lightning
```

It has stars, megas, Bullet Bills, lightning, hits, falls, laps, places won or lost (3% of the field or more within ten seconds), the winner, knockouts and your
finish. The same thing again within a few seconds is not told twice.

What it passes to the game: `--race-studio` (a race to play or watch, not a test: it goes on to the results and the menus), `--race=<track>`,
`--race-players=`, `--race-laps=`, `--race-roster=`, `--race-player=0:<character>:<vehicle>`, `--race-start=<place>`, `--race-cpu` (the
game's own computer driver drives your racer; the camera and the display stay yours unless `--race-camera` says otherwise), `--race-camera-from=5` (your own view until 5 seconds after GO, then the one chosen), `--item-odds=bullet:3,star:0.5` (item boxes give that item so many times as often, 0 to 100, in the places that can get it; three numbers, `star:0.5:1:4`, are for the front, middle and back third of the field; `--item-odds-you=` and `--item-odds-cpu=` are for human or computer racers only; F10, Items, has it as "Item odds"), `--race-items=recommended|frantic|basic|none` (the rules page's item choice; it counts at any number of racers, together with the odds), `--race-end-after-first=5` (the race ends that many seconds after the first racer finished, 0 to 600; the others finish in the places they are in), `--race-same-in-every-view` (from 1,000 racers on, whom the camera films changes a race a little, as karts far from it do not bump into each other; with this it goes the same way in every view, to record it once from your kart and once from the leader's), `--race-number=random` (with the computer driving you, the same settings are the same race every time; this makes it another one from the start on, and the log and the first line of a video's list of moments say its number: `--race-number=<number>` is that race again; `-RaceNumber` and a box in the start window; when you drive yourself no two races are the same anyway), `--race-record` (records this run without turning the setting on), `--race-results=scroll` (the results roll by themselves from your place up to the winner, or down to the last place if you won; F10, Screen and sound, has it as "Results scroll by themselves"; a video goes on until they are there), `--race-careful-cpus` (the computer racers fall off the road and get stuck at walls less often, offline, in a race of any size: one that is about to leave the road steers to its middle, and one that has stood at a wall for 8 seconds goes back with Lakitu; F10, Race, Advanced, has it as "Computer racers drive more carefully"; off by default, as races then end differently; `-CarefulCpus` and a box in the start window), `--race-camera=you|leader|crowd|tv`, `--race-camera-stay=8` (the leader's view stays this many seconds, 0 to 60, with a racer who has lost the lead before it goes on to the new leader), `--race-camera-finish=5` (it goes to the leader at once when they are about this many seconds from the finish, 0 to 30; 0: it does not), `--race-skins=off|rr|cx`, `--race-rivals=<character>:<vehicle>:<share>,...` (the game's numbers or `any`, and `together`), `--chaos=<name>:<number>,...` and
`--race-help=<lap>:<item or repeat=...>,...` (the items for you; `use=0` before them leaves them in your slot instead of using them at once, so `--race-help=0:use=0,0:mushroom` starts you with a mushroom; the words are in `race_studio.cpp`).

## Race controls (F9)

In an offline race, while the panel is open or after a start from the window:

| Key | What it does |
|---|---|
| 1 to 9 | gives you a star, mega, Bullet Bill, Bob-omb, golden mushroom, Spiny Shell, lightning, triple red shells, POW block |
| 0 | keeps an item going: off, star, mega, Bullet Bill, star and mega in turn, the three in turn, star with Bob-ombs |
| B | looks back, and ahead again with the next press; held down: looks back until you let go |
| N | looks back now and then: 2.5 seconds of every 12 |
| V | the camera: behind you, behind the leader, the biggest crowd, TV |
| C | a simple driver drives for you, or stops (in a race you started as the driver; it is no match for the game's own). It dodges POW Blocks |

The panel has the other items too, "Use it at once" (off: the item waits in your slot), and "Karts bump into each other". They use the game's own item
code: a Bullet Bill waits until the road is under you, nothing is given while you fall. A race with this help is not a clean result.

**The camera** shows somebody else while the race goes on as it was, and the display on the screen is that racer's: place, item, lap, time, speed and the arrow on
the map (`race_display.cpp`). The warning of a shell on its way to you is left out until the view is yours again. Sounds stay yours.
A label over the place says whose view it is: "1st place view", "2nd place view" and "The winner has finished" once the camera has gone on to the next one,
"Crowd view", and "TV: ..." for the TV view; nothing on your own racer. It is in recorded videos too. "Say whose view it is" in the panel (`[local_vs] view_label`,
`--race-view-label=with|instead|off` for one run) can put it in the place of the place number instead, or leave it out. TV changes every eight seconds: behind the
leader, over the biggest crowd, in front of the leader, behind you. It does not look out for walls, so a hill or a tunnel can get in the way for a
moment. Offline and with one player only, from GO to the finish.

## Chaos options (F10: Items, Elimination and Chaos)

They count from the next race on, for everybody in it, in Grand Prix, VS and battle; never online and not in time trials. Config.toml keeps them
in `[chaos]`. With everything at its normal value the game is not touched: the test races give the same results to the bit.

| Name | Range | Normal | What it does |
|---|---|---|---|
| `cc` | 0 to 9999 | 0 | engine class. 0: the race's own. 200 is 1.5 times 150cc, then it grows with the square root: 1000 is 3.4 times, 9999 is 10.6 times. Below 150 it takes the game's own 50cc or 100cc for the computer drivers |
| `size` | 5 to 1000 % | 100 | size of the karts, on screen and for hits. Speed stays. 50 is about as small as after lightning |
| `my_size` | 0 to 1000 % | 0 | your own; 0 is like the others. The camera moves away from a giant and closer to a small kart |
| `size_mix` | 0, 1 | 0 | every kart another size, from half to twice |
| `size_wave` | 0 to 60 s | 0 | karts grow and shrink, half to twice |
| `bullet_size` | 0 to 1000 % | 0 | Bullet Bills, on screen and for hits; 0 is as big as the kart. Big ones for small karts, or the other way round |
| `gravity` | 5 to 1000 % | 100 | |
| `weight` | 1 to 1000 % | 100 | how hard karts push each other |
| `my_weight` | 0 to 1000 % | 0 | your own; 0 is like the others. Low: everybody pushes you around |
| `handling` | 10 to 500 % | 100 | |
| `acceleration` | 5 to 1000 % | 100 | |
| `grip` | 5 to 200 % | 100 | turning on every kind of road; low is like ice |
| `off_road` | 0, 1 | 1 | 0: grass and sand do not slow you down |
| `item` | -2 to 18 | -1 | what item boxes give: -2 completely random, -1 as usual, else one item only, with enough of it for everybody (up to 255 at once) |
| `bullets` | 0 to 5000 | 0 | Bullet Bills at once: item boxes give them until so many racers are in one. 0 is the game's own rule, none while anybody is in one |
| `everyone` | 0 to 3 | 0 | everybody starts with a star, a mega or a Bullet Bill |
| `everyone_first` | 0 to 120 s | 0 | the first time this many seconds after GO |
| `everyone_again` | 0 to 120 s | 0 | and again after so many seconds. With Bullet Bills, a racer who is jammed for 4 seconds goes back with Lakitu |
| `everyone_who` | 0 to 3 | 0 | who gets it: 0 everybody, 1 the light characters, 2 the medium ones, 3 the heavy ones |
| `items_every` | 0 to 600 s | 0 | an item for everybody every so many seconds, as from an item box: the roulette spins, with the odds of your place. Nothing for those who still hold one. A big field gets them within one second |
| `item_rain` | 0 to 60 a second | 0 | items fall round you, or round the racer on camera (not with `--race-same-in-every-view`), from under the ceiling where there is one. Eleven kinds; megas, Golden Mushrooms, Bullet Bills and blue shells are gone once they touch the road, and the first three do nothing to a kart that touches them in the air. `all_land` changes that, and is on by default with more than 12 racers |
| `all_land` | -1 to 1 | -1 | every item can lie on the road, see below: 0 never, 1 always, -1 with more than 12 racers, so that a race of 12 stays the original's. Not in modded games: Retro Rewind and Item Fever keep their own way |
| `rain_cloud` | 0, 1 | 0 | item rain has Thunder Clouds too. Only while every item can lie on the road |
| `rain_power` | 0 to 100% | 20 | how many stars, Mega Mushrooms and Bullet Bills item rain has. 100 is as in 1.1.0, about 26% of all items; 20 is a fifth of that, about 5%. Mushrooms, bananas, shells, fake boxes and Bob-ombs fall instead |
| `lightning` | 0 to 600 s | 0 | lightning for everybody every so many seconds. The last racer who is not you sends it, so it can hit you; stars and Bullet Bills are safe as always |
| `lightning_length` | 10 to 2000 % | 100 | how long lightning keeps karts small, also from item boxes. 100 is the game's own time, longest for those in front. Thunder clouds stay as they are |
| `explosions` | 10 to 2000 % | 100 | Bob-ombs and blue shells: the fireball and what it hits |
| `blue_shells` | 0 to 300 a minute | 0 | racers behind the first quarter get blue shells, on top of the item boxes |
| `bombs_every` | 0 to 600 s | 0 | Bob-ombs for some of the other racers every so many seconds, straight into their hands. Nothing for those who hold an item; others get them each time |
| `bombs_racers` | 1 to 100 % | 10 | how many of the others get one |
| `extra_boxes` | 0 to 20 | 0 | more rows of item boxes a lap, up to five boxes across the road each, away from the track's own |
| `box_rain` | 0 to 10 | 0 | item boxes a second that fall onto the road around you; each stays there for 12 seconds, or until somebody takes it when item boxes do not come back at once |
| `knockout` | 0 to 600 s | 0 | every so many seconds the racers at the back go out, see below |
| `knockout_racers` | 0 to 5000 | 0 | how many at a time; 0 is a tenth of the field, which makes ten rounds |
| `knockout_lap` | 0, 1 | 0 | Lap KO: at the end of each lap the last ones go out, see below. Not in Retro Rewind, which has its own |
| `knockout_lap_racers` | 0 to 5000 | 0 | how many each lap; 0 fits the field and the laps |
| `knockout_me` | 0, 1 | 1 | 0: you cannot be sent out before the last knockout |
| `knockout_fall` | 0, 1 | 0 | elimination: whoever falls off is out, and the last one driving wins. Also together with `knockout`. With `knockout_me:0` you stay in |
| `knockout_hit` | 0 to 3 | 0 | whoever is hit is out: 1 by anything (items, stars, giants, things on the course) but lightning and POW, 2 only by an explosion, 3 by lightning and POW too, which can end the race at once |
| `knockout_no_blue` | 0, 1 | 0 | with `knockout_hit`: a blue shell knocks nobody out, neither the leader nor those near its explosion. They still get hit, and a fall after it still counts with `knockout_fall`. Bob-ombs count as before |
| `knockout_still` | 0 to 120 s | 10 | with `knockout_fall` or `knockout_hit`: whoever stays in one place for so long is out too. Time after a hit or with Lakitu does not count, and a countdown warns you for the last 5 seconds. 0: off |
| `knockout_players` | 0, 1 | 0 | with any elimination: the race ends 5 seconds after the last player on this screen went out. Those still driving get the places they have then. Not while the computer drives for you |
| `mega_swap` | 0 to 120 s | 0 | you and the others take turns as giants, that many seconds each, you first: a Mega Mushroom for the one side, half size for the other |
| `random_hits` | 0, 1 | 0 | every hit does something else |
| `go` | 0, 1 | 0 | you never stop accelerating |

**Knockout.** The first one is so many seconds after GO. Those in the last places go out: they are thrown into the air as by a Bob-omb, their karts shrink and are gone, and the game stops calculating them, so a big race runs faster with
each round. A line at the top of the screen says how many are left, how many go next and when, and for three seconds after a round how many went; it is red for the last five seconds and while you are one of them. It is on recorded videos too (`video_caption.cpp`). If you go out, the camera follows the leader (V changes
that) until the race is over. The last knockout ends the race: whoever is ahead then has won. Places at the end: the later out, the better. Somebody who drives all
laps before that ends the race as usual, so set enough laps; the start window says about how many. With 1024 racers and `knockout:30,knockout_racers:100` there are 11 rounds in 5:30.
In split screen with 2 to 4 players, whoever goes out watches the leader on their own part of the screen while the others drive on. Item rain falls near each player still in, in turns, and `knockout_me:0` keeps all of you in.
Item boxes go by the place among those still in, so the back of what is left gets lightning, stars and Bullet Bills as the back of the whole field did.
For Grand Prix and VS, offline.

**Lap KO.** The same at the end of each lap: once all the others have driven the lap, those still on it go out, until one is left. The race gets the laps that takes and the lap counter shows them.
With `knockout_lap_racers:0` the laps you set (F10 or `--race-laps`; Start-Race.cmd always sets them) are shared out evenly; without any, a tenth of the field goes each lap: 12 racers have 6 laps with 2 out,
150 have 10 with 15, 10,240 have 10 with 1,024. With a number the laps follow from it and the Laps setting does not count: 150 racers at 25 have 6. There are 99 laps at most, so 10,240 racers lose 104 a lap even at 1.
Whoever is first over the last line has won, and the race ends there. In a very big field the leader can be a whole lap further before a lap is settled; then the last places go at once.
It goes together with the knockout every so many seconds and with elimination by falls and hits: whatever comes first counts, and with 0 the rest of the field is shared out over the laps that are left. With a number the race can then end before its last lap.
A player who is out watches the others, or the race ends then (`knockout_players`). `knockout_me:0` works here too.

**Every item on the road** (`all_land`). A racer who is hit drops what it holds. In the game only shells, bananas, mushrooms, stars, fake boxes and Bob-ombs
stay on the road; now lightning, POW Blocks, Bloopers, Mega and Golden Mushrooms, Bullet Bills and blue shells do too. Whoever drives over one, you or a computer
racer, gets it as the game does it with mushrooms and stars: at once. Only a Golden Mushroom and a blue shell go into the hand, if it is empty; otherwise the Golden
Mushroom is one boost of four seconds, until you are hit, and the blue shell is lost. A Mega Mushroom or Bullet Bill goes into the hand if the kart can't take it at that moment.
Item rain drops all kinds but the Thunder Cloud. Lightning is rare there, 0.5% of the items or about one in 20 seconds at 10 a second, as it hits the whole field. With `rain_cloud` that one comes too: it can't lie on the road, so it comes down on the racer closest to where it would fall. Nobody ever drops one.
Each kind keeps its limit, with two more of these seven, and they are gone after 20 seconds, as item boxes give no lightning while all there may be lie around. When all there
may be of a kind are out, the game takes away the oldest that has lain for 5 seconds.
`landing_items.cpp` has the details. For Grand Prix, VS and battle, offline.

**The start grid for other sizes.** Karts bigger than usual stand that much farther apart at the start (`size` 300: three times, with `size_mix` twice more, as
some karts then are twice that big), and farther from the edges of the road. If the field does not fit like that, they stand as far apart as they can, down to the usual
distances. If that is not enough either, they stand inside each other. A kart of yours that is bigger than the rest (`my_size`) starts in the middle of the road
with room around it, the others where they always do. Smaller karts keep the usual distances as
long as the field fits on the road in half a lap; a bigger field of them stands closer, down to the same share of their size (never closer than 0.3 of the usual), before it
takes more of the lap or the grass. What is said about bigger karts also holds for 2 to 12 racers, who otherwise take the game's own grid.


The ranges are wide on purpose. Extreme values and mixes can break a race: karts go through walls at a few times the normal speed, giant karts do not
fit on a small track. Each option was tried on its own in a short race, and six mixes of three to eight options for 1200 frames (build x33). They found one fault: from 200cc on,
`gravity` scaled an entry of the race's racer table instead of an airborne kart's gravity (a guest call in `cc200.cpp` overwrites r4), which ended the race before GO.

**Where the ideas are from.** Mario Kart Wii modders did most of this first; their work is described on the Custom Mario Kart Wiiki (mkwiiki.org),
among others 200cc in Pulsar and the 400cc and 999,999cc modes, Item Rain, No Friction, and Melg's Randomized Item & Object Collision. The code here is our own.

**How.** `runtime/src/hle/chaos.cpp`, with the hooks of `cc200.cpp`. Speed: the kart stats after `Kart::ComputeStats` and the game's speed
globals. Gravity: the value the game sets each frame before `Kart::Status::UpdateFromInput`, and the wheels'. Size: `+0x160` of the kart's movement
while `Kart::Movement::UpdateScale` (0x8058160C) runs, which makes both the drawn scale and the hit size from it. Items: the result of the item box's decision; the limit of
a single chosen item goes up (`item_limits.cpp`), or most boxes would give a mushroom. Camera: `EGG::LookAtCamera::DoUpdateMatrix` (0x80214770). Hits: the kind passed to `Kart::Damage::SetDamage`.
Lightning: `Item::ObjThunder::ApplyToPlayers` (0x807B7C20), what the item itself calls; how long it lasts: `Kart::Movement::ApplyShockEffect` (0x80580778). Items for everybody: `Item::Player::DecideItem` (0x80798C38), what an item box calls. Knockout: `knockout.cpp`, with the way karts of racers who leave an online race vanish.
Item boxes: `extra_boxes.cpp` adds entries to the track's list of objects before the game makes them. The camera: `tv_camera.cpp`. The list of moments: `race_moments.cpp`. The other racers: `rivals.cpp`, dealt in `boot_race.cpp` for a race started here and with the
series' racers in `local_vs.cpp` for one from the menus.

`MKW100_TEST_STUDIO=<race frame>:<command>,...` works the panel in tests (commands in `race_studio.cpp`). `MKW100_TEST_SHOW=panel` or `=chaos` (or `=items`, `=elimination`) starts with the
panel or the F10 menu at that group open, for pictures of them.
