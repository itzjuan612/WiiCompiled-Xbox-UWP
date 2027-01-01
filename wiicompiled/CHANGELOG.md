# Patch notes

What changed in each version, newest first. F10 and the first lines of the log show your version; please give it when you report a problem.

Numbers: the middle one goes up with new features, the last one with fixes and smaller additions.

## 1.2.1 (1 January 2027)

Races of more than 12 racers can end differently than in 1.2.0. Races of 12 stay as in the original game.

- **New: skin against skin.** Each team, and each kind of computer racer, can wear one certain skin from your own Retro Rewind or Character Expansion folder: 500 of one against 500 of another. (F10, Racers, "Choose who the computer racers are" or "Team against team"; or `.\Start-Race.cmd -Racers 1001 -Rivals "500 fk-23 for red, 500 mr-5 for blue"`) The list in F10 shows each skin's head and only what is in your folder. Skins have no team colours, so with them every team has a rim in its colour on the minimap, and the name tags have it as always. Without the folder or the skin the racers have their normal look. No skins come with the game. (Only in the normal game, not in the Retro Rewind version)
- **The start grid uses every road where the track splits.** On Wario's Gold Mine, Grumble Volcano and others everybody lined up on one road, and the other one was empty. Now there are racers on both, so the grid is shorter. Shortcuts that need an item stay empty. On GCN Peach Beach nobody starts where the sea can cover the beach.
- **You start in the place that the counter shows.** Start places and place counter go by the same rule now: nearest to the line is 1st. Until now the counter could show another place than the one you started in, most of all in bends. (More than 12 racers)
- **Fewer racers fall at the start of races of 13 to 255 racers.** Computer racers who started behind a bend drove straight across it and off the road. They follow the road now, as in the bigger races (by IchNukeDichWeg). Nobody starts right in front of a jump any more, and no kart slides off its place on a slope before GO.
- **New: finish times in the results of VS races.** L or R switches the list after a race between names and times, and it stays that way for the next races. On a Wii Remote or Nunchuk it is the minus button. Racers who were still driving when the race ended have an estimated time, as in Grand Prix. (Retro Rewind keeps its own buttons; there your choice now stays for the next race too, except in its KO modes)
- **F10: the Chaos page is three groups now.** Chaos keeps the karts: engine class, gravity, sizes, handling, weight, and what everybody starts with. **Elimination** is new and has everything about who goes out, also Retro Rewind's "Lap KO knockouts per lap" (was in Race, Advanced). **Items** now has item rain, and under "Extra items" lightning, blue shells, Bob-ombs and items for everybody and extra rows of item boxes; "Size of Bullet Bills", "Size of explosions" and "Lightning lasts" are under its Advanced. Your settings stay as they are, and searching for "chaos" still finds all of them.
- **A Golden Mushroom on the road is one long boost when your hands are full**: four seconds, until you are hit, instead of a short one. With an empty item slot you still get to keep it. (Only with F10, Items, "Every item can lie on the road")
- **Battles of more than 12 racers: everybody has a start place of their own.** An arena has six start points for each team, so with 160 racers up to 14 karts stood on one, pushed each other apart during the countdown, and some fell over the edge. Teams still start on their own sides.
- **The window for picking Gecko codes is easier to use.** A `.gct` file holds no names, so its codes showed up as rows like "code at line 185", some of them only half a code. The window now says so, takes the names from the text list of the same codes if you have it, and puts each code together again. Without names you take the file as a whole. New for every list: a search box, "Only codes that work", tick all or none, your own names with a double-click, and the reason next to each code that can't be used. The codes you had ticked stay ticked.
- **Retro Rewind with Item Fever's items is easier to install.** Double-click `Play-RetroRewindItemFever.cmd`: if that version isn't there yet, it asks for your two folders and builds it. The installer asks too if you choose Retro Rewind in its very first run. It says at once if Python is missing or a version doesn't fit, and it works in a new folder as well, where the command from the guide stopped with an error. (Experimental, offline only)
- **A failed installation says why in a file.** `build_failure.txt` in the folder `build-logs` used to name only the step, and the reason was gone with the window. Now it has the reason, the MKW100 version and what was being built, so one file is enough to ask for help. Neither it nor `build_steps.txt` next to it contains the name of your user folder. A step that failed at once could also pass for a finished one on a busy PC.
- **Fixed: races of 600 racers and more went a little differently when every second picture was left out** (F10, Screen and sound; off by default). Which karts bump into each other no longer depends on it.
- **Fixed: "Draw distance of computer racers" did nothing in races of 256 racers and more** (F10, Screen and sound, Advanced; off by default).
- **Fixed: an online race could go out of step as soon as a kart was put back on the road**, when one player had more than 255 racers set in F10 and another did not. Everybody in the room still needs the same version.
- **Fixed: the game could freeze in the middle of a race** when two karts bumped into you at the same moment (found by IchNukeDichWeg), or touched certain things on the track, such as the smoke on Wario's Gold Mine or the boulders on DK Mountain. It was rare, and more likely with more racers and on a busy computer.
- **Fixed: Coin Runners could crash or never end with more than 12 racers.** It always has 12 now, and a sentence on the screen says so. Your racer count stays for all other modes. In a friend room of more than 12 people the round is a Balloon Battle instead.
- **Fixed: Retro Rewind's SW2 Rainbow Road crashed right after GO with more than 12 racers** ("Missing indirect jump target 0x81863032"). That track is one long lap of sections, and Retro Rewind's list of who has passed which part has room for 12 racers. Through the Fire and Flames, in its custom track pack, had the same fault. Its other one-lap tracks, such as Maka Wuhu, do not use that list.
- **Fixed: foreign pictures on the sails of the windmill on Moo Moo Meadows.** The start banner and the trees there, and the trees on Mario Circuit, were drawn twice as well. It happened only with "Low-detail course" switched on (F10, off by default). In older versions, switching that setting off helps.
- **Fixed: the licence showed a "?" for cups that you can already play.** Star, Special, Leaf and Lightning Cup, and 200cc, now show there with the trophies you won, also the ones from before. It happened with "All characters, vehicles and cups available" (F10, on by default); your save stays as it is.
- **Fixed: Retro Rewind's vehicle menu could show the wrong vehicles after a Grand Prix.** After the award ceremony it no longer went by the look you had picked, so the vehicles had other colours, and with Vacation Luigi the driver lay next to the bike. (Only the menu's picture)
- **Fixed: the place counter stopped at 12th** in Retro Rewind's battle without teams.
- **Fixed: most teammates had no coloured rim on the minimap** in team races of more than 255 racers.
- **Fixed: in big races the points in the results took ages to count up**, over a minute with 1,000 racers. It takes at most a second and a quarter now, as with 12.
- **Fixed: recording two races in a row** could leave the first race's video in the format it was written in, instead of an ordinary MP4. The same happened when another program had the video open just then.
- **Fixed: a recorded team race ended without the team averages.** The list went up to 1st place and the video stopped there. It now stays on for the page with the average of every team, about five seconds.
- **Fixed: continuing the same saved race a second time replaced the finished video of the first time.** The second one gets a name of its own now, "... (whole race) (2).mp4".
- **Fixed: after a new install, the first race from Start-Race.cmd or Continue-Race.cmd was already going on** behind the black "Compiling shaders" screen, for more than a minute. It waits until the screen is gone now, and so does the title.
- **Fixed: on a new installation, the very first start with Start-Race.cmd ended in the title screen** instead of the race, because the game makes its save file first. (Found by IchNukeDichWeg)
- **103 more shaders are prepared at the first start**, most of them for the award ceremony. Without them, parts of its scenery and some cups' trophies could show up late the first time.
- **The text while the game prepares its shaders is big enough to read.**
- **Start places come out the same on Windows and Mac** in the biggest races too. (By IchNukeDichWeg)
- **Big races run faster.** On a laptop with a Ryzen 7 PRO 6850U, races of about 1,000 racers went from 41 to 56 steps a second when every racer has their own kart and driver, and from 56 to 72 when they share a few (60 is full speed; three races each). Part of it is by IchNukeDichWeg.
- **Races of 100 to 255 racers run faster when many karts are in view**: at the start of a race with 255 racers, the same laptop went from about 40 to about 90 steps a second. Karts of a kind, and the heads on the minimap, are drawn together there now, as in bigger races. Not online and not with Retro Rewind or Item Fever.
- **Faster on Macs with Apple silicon**: a race step takes about a quarter less time, measured on an M5 Pro with 255, 1,000 and 2,500 racers. (By IchNukeDichWeg)
- **Mac: installing with one command works again**, and INSTALL.md has the steps. The script did not start, and the game it built left out parts of the picture in races of about 255 racers and more. (By IchNukeDichWeg)
- **Linux:** the same two repairs for its build script. Not tested yet.

## 1.2.0 (31 December 2026)

The finished version of the two betas: everything under 1.2.0-beta2 below is in it. Races of more than 12 racers can end differently than in 1.1.0.

### New since 1.2.0-beta2
- **Fixed: a rare crash in the middle of a race**, reported from an Item Fever race with a giant banana. Both betas have this fault, in every mode; 1.1.0 does not.
- **Fixed: in a new install, vehicles and characters were missing** at the start of the first races on each track, until the countdown or longer. The list of shaders that the game prepares when it starts was out of date and was missing from the play folder. There is a new one, from all tracks, arenas and menus. The first start works through it on a black screen with a counter: about 90 seconds on our laptop, three minutes at most. If the game opens before the counter is at 0, some can still be missing in the first race. Use Play-MKW100.cmd for that first start: a race from Start-Race.cmd or Continue-Race.cmd would already run behind that screen.
- **Fixed: the finish music started too early** in races of 256 racers and more when you were further back than 255th place: it came when one certain computer racer finished, not when you did.
- **Fixed: installing or updating could stop with "Access to the path … is denied"** while another program, such as a virus scanner, was looking at the files. It waits up to ten seconds now, and an update then copies the files instead of moving the folder.

## 1.2.0-beta2 (31 December 2026)

**This is a beta**: less tested than a normal version. Keep your 1.1.0 folder and install the beta in a folder of its own. **Update-MKW100.cmd** moves you on to 1.2.0 when it is out.

Built on the newest WiiCompiled. The big speedup for the largest races is by **patchzyy**, who makes WiiCompiled.

Races of more than 12 racers can end differently than in 1.1.0. Races of 12 stay as in the original game.

### New since 1.2.0-beta1
- **Races of up to 255 racers, the most you can have online, now start exactly the same on Windows and Mac.** Larger ones can still differ. (With IchNukeDichWeg)
- **Fixed: the same race could end differently** on several processor cores on tracks with moving floors, such as Rainbow Road, when a racer came back from a fall. (Found and fixed by IchNukeDichWeg)
- **Fixed: races of 256 racers and more on Bowser's Castle could end differently each time**, because of the flame poles. (Found and fixed by IchNukeDichWeg)
- **Fixed: races of 256 racers and more could crash**, more often once the first racers had finished. 1.2.0-beta1 has this fault, 1.1.0 does not.
- **Your racer with the computer driving goes back to the road** when it is stuck twice in the same place. (By IchNukeDichWeg)
- **Fixed: vehicles were missing in the menus** after a race of 256 racers and more: yours in the course menu, and some in the vehicle menu.
- **Fixed: minimap icons beside the road** in races of 256 racers and more, when racers were hit. Hit icons also spin at their normal speed again, and drawing them takes less work.
- **Fixed: standing still did not always put you out**: when others pushed your kart or it rolled down a slope, the time began anew. Without accelerating or braking it goes on now. It counts only while "Falling off puts you out" or "Being hit puts you out" is on.
- **Fixed: "1st place view" and "left" stayed on the screen** for a moment after leaving a race.
- **Minimap icons are mixed again** in the biggest races: the leaders lie on top, as in the game, instead of one character above all others. F10 has the game's own way of drawing them too, which is slower. (F10, Screen and sound, "Minimap drawn the game's own way"; off by default)
- **Knocked out, you hear the race on**: the music no longer stops in the last lap, and a new leader no longer brings the place jingle in its lowest pitch.
- **Fixed: the sounds for a change of place came out slow** in races of 256 racers and more, up to three times as long as normal with every second picture left out. Other short jingles are made the same way and should be right again too.
- **Fixed: the race got quieter after you were knocked out.** A few seconds later the karts and the other sounds dropped by up to half until the end of the race.
- **Every picture is drawn again**: both settings that leave out every second one are off by default. They stay in F10. If you never changed them, they switch off by themselves.
- **The sound no longer stays late after a hitch**: what had piled up is played a little faster until it is gone.
- **With the minimap off**, its icons cost nothing any more in races of 256 racers and more.
- **F10 says plainly when a change needs a restart of the game**, in yellow: next to the racer count, at the setting, and at the bottom of the menu for as long as one is waiting.
- **"Effects of far racers" is gone** from F10: leaving them out made races no faster. Every racer's dust and sparks are drawn again.

### New
- **Races of 256 racers and more are much faster**: in steps of the race a second (60 is full speed), 1,024 racers with a mix of characters and vehicles went from 11.7 to 38.8, with every picture drawn. With fewer kinds of karts 1,024 racers went from 10.7 to about 50 and 504 from 20.8 to 54. Measured on one laptop, on Luigi Circuit; other tracks and PCs differ. Karts of the same kind are drawn together, and the work is spread over more processor cores. (By patchzyy; offline, normal game, one player)
- **Smaller races past 12 racers need less work too**: 255 racers went from 38.7 to 58 steps a second in the same test. Moving floors such as escalators and conveyor belts no longer hold all karts up, a late picture no longer waits for the clock, and models, sounds and effects wait less for memory. (By IchNukeDichWeg)
- **What it leaves out is up to you**: shadows of far racers, the sounds of far karts, names above the racers, and from how many racers on every second picture is drawn. (F10, Screen and sound)
- **Long races on disk**: F6 keeps a race from Start-Race.cmd in a file, and Continue-Race.cmd goes on with it, also after a crash. It can save by itself every few minutes. On a Mac it works only for a race started with options, without these two files. Only the version of the game that saved a race can go on with it. (F10, Recording, "Long races on disk"; off by default)
- **Update-MKW100.cmd** shows what is new, asks, copies your settings and saves, and then downloads and builds the new version. **Previous-Version.cmd** brings back the one you had.
- **My-Mii.cmd** puts your own Mii into the game, from Dolphin or a Wii Mii file.
- **Pick-GeckoCodes.cmd** shows the Gecko codes with a box to tick for each.
- **Plain digits for your place**, in the same spot as the usual numbers. (F10, Screen and sound; off by default)
- **Lap KO in the normal game**: after every lap the last racers go out, until one is left. You choose how many go each lap, or leave it to the game; the race gets the laps to match. Offline Grand Prix and VS, 2 to 10,240 racers, also in split screen. (F10, Chaos, "Lap KO"; off by default. Retro Rewind keeps its own.)
- **"Team against team"**, such as 1000 Marios against 1000 Luigis, is one switch now. (F10, Racers, Teams)
- **Waiting times of lightning, blue shells, POW Blocks and Bloopers**: how many seconds the item boxes give none after GO, and again after one was used. The game's own times are the default. (F10, Items, Advanced, "Item waiting times"; `--item-waits=`)
- **Elimination without blue shells**: with "Being hit puts you out", blue shells can hit without knocking anybody out. (F10, Chaos, "Blue shells spare you"; off by default)
- **Elimination: standing still** for 10 seconds puts you out too, with a countdown. (F10, Chaos, "Standing still puts you out"; on by default)
- **Elimination: the race can end when all players are out**, a few seconds after the last one; the computer racers get the places they have then. In split screen it waits for all of you. (F10, Chaos, "Race ends when all players are out"; off by default)
- **"OUT!" instead of "FINISH!"** on your screen when you are knocked out. A real finish still says "FINISH!".

### Changed
- **Every picture is drawn**, in races of any size. A big race can run slower than normal for it; 30 pictures a second, with the race closer to full speed, is a choice now, always or only when a race slows down. (F10, Screen and sound, Advanced, "Always every second picture" and "Every second picture when a race slows down"; both off by default)
- **Names above the racers** are off in races of 256 racers and more, and only the 12 karts nearest to you, yours included, are heard there. (F10, Screen and sound)
- **A new F10 menu**: eight groups instead of a bar with long lists, the racer count first and biggest, one short line for each setting, and its explanation and FPS cost at the bottom when you point at it. The technical ones are under "Advanced". It shows what you changed, can reset a group, and has a search. It works with mouse, keyboard and gamepad. Your settings stay as they are; `docs/mkw100/f10-menu.md` says where each one is now.
- **Lightning, POW Blocks, Bloopers and blue shells** come out of your item boxes at the game's normal rate again past 12 racers. Computer racers still get them far less often. Offline.
- **Item warnings** past 12 racers: a blue shell goes first, and stars or Mega Mushrooms behind you only show when they are close. (F10, Screen and sound, "Item warnings")
- **Your settings stay after an update**, except where we changed a default: if yours was still the old one, it follows the new one, once. This covers points, crowds, items on the road, item distribution and several CPU cores. You can switch any of them back in F10.
- **Wrong game files**: the installer and the game now say what is wrong with them, what they found and that you need the PAL version.
- **Item rain** drops only a fifth as many stars, Mega Mushrooms and Bullet Bills, and more ordinary items instead. (F10, Chaos, Item rain, "Stars, megas and Bullet Bills"; 100% is as before)

### Fixed
- **Item Fever past 12 racers**: the Ice Flower and the Penguin Suit freeze everybody, the Wand works for and on everybody, a Boo Mushroom steals by driving through others (in Retro Rewind with Item Fever's items at 12 racers too), computer racers pick up rained items, and a thrown Thunder Cloud reaches its target.
- The old position digits no longer flash at the start of a race or when your place changes quickly.
- Your own lightning bolt, and explosions such as those of Moonview Highway's bomb cars, stayed invisible in big races.
- The blue shell's warning beep went silent or stuttered in big races.
- Warnings for stars and Mega Mushrooms behind you mostly stayed hidden past 12 racers.
- Moonview Highway: past 12 racers, a car that has just hit you spares you for a moment again, as in the original game.
- Retro Rewind: a battle without teams and with more than 12 racers no longer crashes after the results.
- Online: you hear the shell warnings for your own racer, not the host's.
- Results list: the D-pad scrolls with Retro Rewind and similar packs too, and keeps scrolling while held.
- Installing no longer stops when a security notice is published for one of the build tools.
- Mac: the packaged app lacked files that the game needs to start.
- Gecko codes: a code with a damaged or missing line is left out completely, with a message that names the line.
- "The computer drives for me" (F9) dodges POW Blocks now, as the game's own computer racers do.
- In big races, racers who start inside an item box could get lightning right at GO. Now the game's 30 seconds without it count for them too.
- When everybody keeps getting Bullet Bills, a racer jammed as a Bullet Bill for 4 seconds is now put back on the track by Lakitu. Before, it could be stuck there for more than a minute.
- Computer racers of one chosen character with "Any vehicle" get all 12 vehicles of their weight, not only the standard kart and the standard bike.
- The sound when your place changes no longer jumps to a much higher note at exactly 255th place.
- The lap counter shows laps above 8, up to 99.
- Elimination: when somebody has driven all laps, they are named the winner, and the race ends once only one is still driving. `--race-end-after-first` waits for a real finish, not for the first knockout.
- After a race started with Start-Race.cmd without a licence, the results show your character's name instead of an empty line.

## 1.1.0 (29 December 2026)

Races of more than 12 racers can end differently than in 1.0.0. Races of 12 stay as in the original game.

### New
- **Every item can lie on the road** and be picked up, also lightning, Mega Mushrooms and Bullet Bills. A Golden Mushroom or blue shell goes into your hand if it is empty. On past 12 racers, offline. (F10, Chaos)
- **Item rain** drops those items too, lightning only rarely. Thunder Clouds only if you switch them on. (F10, Chaos; off by default)
- **Your own item odds**: for you and for computer racers, by place too if you want. (F10, Local VS)
- **Teams with their own character and vehicle**, such as 1,000 Marios against 1,000 Luigis. (F10, Local VS)
- **Elimination** by falls, hits or both: the last one driving wins. (F10, Chaos)
- **Racer count** first in F10, Local VS: type it in or use the quick buttons. The Racers row in the game's rules menu goes in round steps, up to 10,240.
- **More options in F10**: no minimap, a Thunder Cloud that makes you giant, more careful computer racers, everybody a custom character (needs the Character Expansion files). All off by default.
- **Start-Race.cmd**: any character in any vehicle.
- **First place's view** shows the display and plays the sounds of the racer you see.
- **Red notes in F10** say which settings cost FPS.
- **Save states (F5 and F8) on Apple silicon Macs**, by IchNukeDichWeg.
- **A version number**, and these notes.

### Changed
- **Crowds**: karts no longer pass through each other in a jam. From 600 racers on they still do, but only far away from you. (F10, Local VS)
- **Simpler points** past 12 racers. The old choices are still there. (F10, Local VS)
- **Triple shells and bananas** come out of item boxes again in races of about 500 racers and more. (F10, Local VS, "Items out at once")
- Lakitu no longer takes your kart back for standing still while the computer drives it.

### Fixed
- Past 255 racers, boost flames and other effects of some racers showed on others.
- Some start places in big races faced a wall.
- After a race started with Start-Race.cmd the game froze on the way to the next course.

## 1.0.0 (28 December 2026)

The first version with a number: everything up to that day.
- VS races with 1 to 255 racers, and up to 10,240 offline as an experiment.
- Karts on several CPU cores.
- Save states: F5 saves a running race, F8 goes back to it.
- Race recording, race controls (F9) and chaos options (F10).
- Computer racers as Miis, your own Gecko codes, custom tracks and textures in My Stuff.
- Online play (being tested), 8 player split screen, Retro Rewind and Item Fever.
- Insane Kart Wii and Formula Kart Wii are no longer supported.
