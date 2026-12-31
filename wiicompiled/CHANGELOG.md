# Patch notes

What changed in each version, newest first. F10 and the first lines of the log show your version; please give it when you report a problem.

Numbers: the middle one goes up with new features, the last one with fixes and smaller additions.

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
