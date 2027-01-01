# Your own Gecko codes

You can build MKW100 with Gecko codes you already have: PAL Mario Kart Wii codes, as you would use them
on a Wii or in Dolphin. The game with your codes is a separate one in `play-gecko\`. Your normal game in
`play\` doesn't change, and nothing is on unless you ask for it.

## Picking codes from a list

Double-click **Pick-GeckoCodes.cmd** and open the list you downloaded (**python** must be installed). It
shows every code, says which can't be used and why, and builds the game with the ones you tick. Next time
the same codes are ticked again. The picked codes are kept in `GeckoCodes\picked\my-codes.txt`.

- **Search** finds a code by its name. **Tick all** and **Tick none** go for the rows you see, so after a
  search they take only what was found.
- **Double-click** a code to give it your own name. It is remembered; an empty name brings the old one back.
- A code that can't be used is grey, with a short reason next to it. Click it for the exact one, and for what
  the list says about blanks to fill in. **Only codes that work** hides those codes.

**A `.gct` file holds no names**, only the lines of all its codes one after the other. The `.txt` or Dolphin
`.ini` of the same list shows them: open the `.gct`, then choose that list with **Get names from a list**.
The window compares the lines, puts the pieces of each code together again and remembers the list for next
time. If you have the text list anyway, you can also open just that. Without names you can take everything
in the file that works. **Advanced: single parts** shows the parts one by one, with a few words on what
each changes, but a part can be half of a code.

MKW100 downloads no codes itself: they belong to the people who wrote them.

## Adding codes by hand

1. Put your codes in a text file, or put several files in one folder. A folder named `GeckoCodes` in the
   checkout is a good place: git ignores it. **python** must be on PATH.
2. Run the installer with that file or folder:

   ```powershell
   ./Install-MKW100.ps1 -GeckoCodes 'D:\Mods\my-codes.txt'
   ```

3. Read the end of its output. It says how many codes were built in, and names each code it left out
   with the reason. `build-logs\gecko_codes.json` holds the same list.
4. Start **Play-GeckoCodes.cmd**.

The installer remembers the file. **After you change a list, run it again**: codes are translated when
the game is built, so a new code needs a new build. `-NoGeckoCodes` turns it off. The game with codes
takes the checkout's one mod slot, like Retro Rewind or Item Fever; use a second clone to have both.

## What a list looks like

These are read:

- **Text lists**: `$Name`, then the code lines, then notes starting with `*`. Lists without `$` work
  too: a name, the code lines and notes, with an empty line between codes.
- **Dolphin's `.ini` files**: the `[Gecko]` part. If the file has a `[Gecko_Enabled]` part, only the
  codes ticked there are used.
- **`.gct` files**: these hold no names, so codes are called "code at line N".

```
$Name of the code [author]
04XXXXXX XXXXXXXX
*A note
```

**Fill in the blanks first.** Many lists have codes with letters such as `XXXX` or `YYYY`, where you
choose a button or a value. Replace them as the code's notes say. A code with blanks is left out.

**PAL only.** Codes for the American, Japanese or Korean game change other places, and many sites list
the American ones first (`RMCE01`). You need `RMCP01`. A list that says it is for another game is
refused. If it doesn't say so, MKW100 compares each code with your game and warns when it looks like one
for another region. It can't tell for every code, so check where your list is from.

**Buttons.** Codes that read a Wii Remote (`283457E2`) need a real Wii Remote. Codes that read a GameCube
controller (`28348200`) work with your normal controller. A code's notes often give both.

## Which codes work

| Kind of code | Works |
|---|---|
| Changes to the game's code (`04`, `C2`, `C6`, `00`, `02`, `06`, `08`) | yes, built into the game |
| The same, while a button is held | yes: both versions are built in, and the game switches between them |
| Changes to data, conditions, pointers, counters, loops, registers (`20`-`2F`, `40`-`4F`, `60`-`69`, `80`-`8D`, `A0`-`AF`, `CC`, `CE`, `E0`, `E2`) | yes, run once per frame as on a console |
| Routines run every frame (`C0`) | yes |
| Hooks found by a search or a checksum (`F6`, `F2`, `F4`) | yes, looked up in your game when it is built |
| Code written into free memory while the game runs | no: MKW100 can't run code that didn't exist when it was built |
| Hooks at a place only known while the game runs | no, for the same reason |
| Changes inside a function MKW100 replaces with its own, or console code only those used (the GameCube controller driver) | no: the change would do nothing |

A code is taken whole or left out whole, never in part. A line that is cut off or has a wrong digit leaves
its whole code out too, with the line number in the message. If two codes change the same place in different
ways, the first one in your list is kept and the other is left out; the message names both.

### How many public codes that is

Counted on two public lists of PAL codes (December 2026):

| List | Complete codes | Accepted |
|---|---|---|
| An old one, mostly from 2009-2012 (RC24's copy) | 133 | 127 (95%) |
| A current one (RoGamer97's collection) | 153 | 153 (100%) |

Another 84 and 27 codes in them have blanks to fill in. With values filled in, 95% and 98% of all codes
in the lists are accepted. "Accepted" means that MKW100 can build the code in: 388 codes of both lists
were compiled into one game together. It doesn't mean that every one was played.

### Tested in races

| Test | Result |
|---|---|
| No codes, 12 racers | `fa906b50b69477e8` / `f1a83d9a9ca37311`, as main |
| No codes, 255 racers with items | `99dbedf912f09a68` / `118b389bd3d3f9f2`, as main before the POW and Blooper fix (now `781f39c15326dadb` / `dd58715ea28a204e`) |
| MKW100's own test codes (they only write to free memory), 12 and 255 racers | the same results as without codes; every code wrote the right values |
| No HUD [Anarion] | no HUD in the race, 12 and 255 racers |
| Crazy Bullet Bill [toonlink444], moved from the American game | on with A+B of a (simulated) GameCube controller; changes the race |
| Ultimate License Unlocker [mdmwii] | sets its unlock flags in the loaded save |
| Always have item [Volderbeek] | gives the first 12 racers the item, at 12 and 255 racers |
| Fully Controllable Bullet Bill [RoGamer97's list] | builds and races finish; not driven by hand |

With Crazy Bullet Bill held on from the start, 48 of 48 and 255 of 255 racers finish on the grid a player
gets (`--race-auto`). In all-CPU test races (`--race-cpu`) past about 24 racers some never finish: the
last rows of that grid start off the road, Lakitu lowers those karts onto it, and they hang in the air.
That is the code, not MKW100: it clears a whole word of kart flags every frame, and "being lowered by
Lakitu" is one of them. So a kart that falls off the track while the code is on may hang as well.

Real controllers, and playing by hand, are not tested yet.

## Good to know

- **Online play is off** in this game: hosting, joining and the online pages. Every player's game has to
  run the same code.
- **It starts at 12 racers**, because codes were made for 12. You can raise the number in F10. A code
  that loops over the racers will still handle 12, and one that keeps something per racer may then break.
  Past 12 racers MKW100 keeps some of the game's tables in the console's second memory; a code's check
  that a pointer is in the first one (`DE000000 80008180`) then accepts both.
- **Speed and look** may differ from a console where a code depends on the console's timing or hardware.
- A code that does something impossible while the game runs (a write to a place that is no memory, say)
  is switched off, not the game. `UserData\Logs` has the reason in a `[gecko]` line.
- MKW100 hooks some game functions itself. A code in one of those is built in, and the report carries a
  note: if such a code acts oddly, that is the first place to look.
- **Only use lists you trust.** A code can change anything in the game, your save included.
- Codes belong to their authors. Don't share a game built with them; share the list's address instead.

## For developers

`scripts/mkw100/gecko_to_kamek.py` checks the lists and writes one Kamek chunk for `translate-mod`
(profile `gecko-codes`, module base `0x81800000`). Hooks and routines become module code, fixed changes
to game code become Kamek patches, and changes made only at times become run-time patch sites
(`RuntimePatchSites`). The lists themselves go into the chunk as text, and
`runtime/src/hle/gecko_codes.cpp` runs them once per frame after the controllers are read. It follows
the public code handler, except that every code starts with fresh `ba`/`po` and conditions. It never
writes to translated code that wasn't prepared for it.

Apart from the codes this executable counts as the base game (`RuntimeProduct::IsRetroRewind()` is
false), so the base game's settings work in it. Tests: `python scripts/mkw100/test_gecko_to_kamek.py`, and in
the game `gecko-test-codes.txt` with `check_gecko_run.py` (both in `scripts/mkw100`).
To check a list without building:

```powershell
python -I scripts/mkw100/gecko_to_kamek.py --codes my-codes.txt --map projects/mkwii/MAP.txt --natives runtime/src --dol Assets/main.dol --rel Assets/StaticR.rel
```
