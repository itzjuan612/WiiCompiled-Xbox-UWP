# CPU racers as Miis

For your own Mii, see `My-Mii.cmd` in INSTALL.md; this page is about the computer racers.

`[local_vs] cpu_miis = "none"` (default), `"some"` (every second CPU) or `"all"`; F10, Racers,
"CPU racers as Miis". Offline GP, VS and battles of the base game, from the next series. Not online,
not in Retro Rewind. Code: `runtime/src/hle/mii_racers.cpp`.

## The Miis

Put files in `UserData/Miis` (made on the first race with the setting on):

- Wii Mii files of 74 bytes, or 76 bytes with a checksum (a wrong checksum is refused);
- `RFL_DB.dat`, the Wii's Mii database (up to 100 Miis).

The folder is read once, and again after "Read the Miis folder again" or a change of the setting. Every
file is checked with the limits the game's own Mii library uses; a bad one is skipped and the log
(`[mii-racers]`) says why. Without usable Miis the CPUs get made-up ones. Nothing is written to a save
or a Mii database, and no Mii files are shipped.

Every Mii races once before one comes twice. The body and the kart's weight class follow the Mii's
height and weight, as for a player's own Mii.

3DS, Wii U and Switch Miis (92, 96, 72, 88 bytes) are recognised and skipped. Their editors have more
parts than the Wii's (hair, eyes, glasses), so a part the Wii lacks has to be replaced by a similar one
from a hand-made table. It can be done, but the Mii would not always look the same.

## How it works

- `OnInitRace` fills the Mii and the character id (0x18-0x2B) in the menu scenario's CPU slots.
- Heads are built the way online racers' are, with one expression. Measured: 66,624 bytes of the race's
  memory each (seven expressions would take about 262,976, from the code). Racers with the same Mii
  share a face. 254 different faces are about 16 MB. Past 12 racers they spill from the scene's heap
  into MKW100's extra arena: 255 racers passed 16 of its 40 MB, against 4 on main (logged in 4 MB steps).
  So no cap on different Miis is needed.
- Names (results and the tags over the karts) come from the Mii. The game's tags only have character
  names for CPUs, so `NameOnPane` writes the Mii's. The ranking after a GP lists the award scenario's
  slots, not the menu scenario's (`AwardSlot`).
- Pictures on the minimap and in the results are drawn once a scene with the Mii library's own
  `RFLMakeIcon` (0x800C4E00), which the game contains but never calls: 64x64, about 8 KB each.

## Tests

`MKW100_TEST_CPU_MIIS=none|some|all|N` (the first N CPUs) overrides the setting;
`MKW100_TEST_MII_FACES=N` limits the different faces. A direct-boot race deals the same way each run.

Checked on 24.12.2026 (base game, Windows):

| Test | Result |
|---|---|
| Off, 12 racers | `fa906b50b69477e8` / `f1a83d9a9ca37311`, as main |
| Off, 255 racers with items | `99dbedf912f09a68` / `118b389bd3d3f9f2`, as main |
| All Miis, full races at 12: Luigi Circuit, Moo Moo Meadows (items) | everyone finishes |
| Every second CPU, 12 racers, course 0x0D (items) | everyone finishes, 6 of 11 CPUs are Miis |
| All Miis, full races at 255 (items), and a one-lap one with 2 local players (course 0x02) | everyone finishes |
| 254 different made-up Miis at 255 racers | full race; no face shared |
| 4-player split screen, balloon battle, Grand Prix with its ceremony | names, pictures and podium checked by eye |
| Import: 16 good Miis from 6 files, 9 bad or unsupported files | good ones once each, bad ones skipped with a reason |

A race with Miis has another result than one without: their bodies and karts have other weights.

## Open points

- Not tried with Mii files from a real Wii, only with made-up ones in the same format.
- The faces have one expression: they do not smile or frown as a local player's Mii does.
- 3DS and Wii U Miis (see above).
