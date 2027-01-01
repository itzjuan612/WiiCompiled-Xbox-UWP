# Installing MKW100 on a new PC

These steps are for a Windows PC that already has **WiiCompiled** (the Mario Kart Wii PC port) but nothing from MKW100 yet. MKW100 is built on your own PC from your own game files. Nothing here is downloaded as a finished game.

On a Mac, go to [Installing on a Mac](#installing-on-a-mac).

## What you need

- About **5 GB** of free disk space.
- An internet connection for the first build.
- Time: the first build takes a long while. Later updates are much faster.

## Step 1: Check your WiiCompiled folder

Open the folder where WiiCompiled is installed, for example `D:\Games\WiiCompiled`. It must contain all of these:

| Inside the WiiCompiled folder | What it is |
|---|---|
| `Base` | the WiiCompiled program files |
| `Toolkit` | the compiler tools |
| `BuildWorkspace\Assets\main.dol` and `BuildWorkspace\Assets\StaticR.rel` | the code from your own PAL (European) Mario Kart Wii disc |
| `BuildWorkspace\Dependencies` | libraries the build needs |
| `GameAssets\DATA` | the game data from your disc |

Use a current WiiCompiled: 0.9 or newer. Older ones (0.2.x) come with an older SDL library, and the build stops at `06_configure`. If any of them is missing, run the WiiCompiled installer again with its full build kit and let it finish. A copy that only has the game's `.exe` is not enough. Your disc must be the **PAL** version (game ID RMCP01).

Write down the folder's path; you'll need it in step 5.

## Step 2: Install the .NET SDK (version 8 or newer)

Open **PowerShell** (Start menu, type `PowerShell`) and run:

```powershell
winget install Microsoft.DotNet.SDK.8
```

Close PowerShell, open a new one, and check:

```powershell
dotnet --list-sdks
```

It must list at least one version that starts with 8 or higher. (Without winget, download the SDK, not the "runtime", from https://dotnet.microsoft.com/download.)

## Step 3: Install Git

```powershell
winget install Git.Git
```

Close PowerShell and open a new one so `git` is found. (Without winget: https://git-scm.com/download/win, default options are fine.)

## Step 4: Download MKW100

In PowerShell, go to the folder that should hold MKW100 (spaces in the path are fine) and download it:

```powershell
cd D:\Games
git clone --recurse-submodules https://github.com/vinichenzo279-wq/mkw100
```

This makes a folder `D:\Games\mkw100`. Don't forget `--recurse-submodules`: it also downloads the graphics library the build needs.

## Step 5: Build and install

Open the `mkw100` folder in Explorer and double-click **Install-MKW100.cmd**. A window opens and asks:

1. **WiiCompiled installation folder**: paste the path from step 1 and press Enter.
2. **Retro Rewind**: press Enter to skip it (or see the README if you have Retro Rewind 6).

Then it builds. It translates the game, builds the graphics layer, then compiles everything. Leave the window open until it says:

```
Installed. Run Play-MKW100.cmd. Settings and saves are kept on updates.
```

Your WiiCompiled folder is only read from; nothing in it is changed, and your normal WiiCompiled saves are left alone.

## Step 6: Play

Double-click **Play-MKW100.cmd** in the `mkw100` folder.

- The first start takes longer, once: a black screen says "Compiling shaders, please hold on" and counts down. Just wait, the game opens by itself after three minutes at most.
- On the first launch, create a new licence in the game's menus.
- Set the number of racers in **F10**, Race, or in the **Racers** row of the VS rules page.
- Press **F10** in the game for MKW100's settings (racers, teams, items, elimination, chaos, picture, sound, controls and more). They are saved in `play\UserData\Config.toml`.
- Online play is turned off.
- Big races are heavy. Start with about 100 racers and go up while "Game speed" at the bottom right stays near 100%.

## Updating later

Close the game, then double-click **Update-MKW100.cmd**. It shows what is new and asks before it does anything. Then it downloads the new version and builds it with the choices you made before.

- Your settings and saves stay. Copies of them go to `play\backups` first (the last three are kept).
- The version you had is kept too: **Previous-Version.cmd** switches back to it, and forward again.
- Did you save a race to disk (F6)? Finish it first: only the version that saved it can go on with it.
- F10 (at the top) and the first lines of the log say which version you have.

### You have the beta of 1.2.0

Start **Update-MKW100.cmd** in `mkw100-beta`. It moves that folder to the finished 1.2.0; settings and saves stay. If it stops with "Access to the path … is denied", start it once more: another program, such as a virus scanner, was looking at the files. The updater of 1.2.0 waits for that by itself.

### Updating by hand

**Is there no Update-MKW100.cmd in your folder?** Then you have 1.1.0 or older. Open PowerShell in the `mkw100` folder once and run these two, then double-click **Install-MKW100.cmd**:

```powershell
git pull
git submodule update --init
```

**Coming from the racers-10k branch?** It is finished, and `git pull` there brings nothing new any more. Everything in it is now in the main version. Open PowerShell in that `mkw100` folder once and run:

```powershell
git fetch origin
git switch main
```

Then double-click **Update-MKW100.cmd**. Settings and saves stay.

## Your own Mii

Double-click **My-Mii.cmd**, choose your Mii and click **Use this Mii**. It lists the Miis Dolphin has on this PC, and opens Wii Mii files (`.mii`, `.miigx`, `.mae`, `.rsd`, `RFL_DB.dat`). Then choose it in the game: licence settings, Change Mii. Dolphin's and WheelWizard's files are only read. Miis from a 3DS, Wii U or Switch don't work.

## If something goes wrong

The window shows an error and stops. The common ones:

| Error says | What to do |
|---|---|
| `Missing game data: ...GameAssets\DATA` | The path you typed is not the WiiCompiled folder. Check step 1 and run again. |
| `Missing user-owned main.dol` / `StaticR.rel` / `original cached dependencies` | Your WiiCompiled install has no build kit. Rerun the WiiCompiled installer with it (step 1). |
| `The game files are not the ones needed` or `The game in this WiiCompiled folder is ...` | The message says what was found: another region, another revision, or a changed or damaged file. MKW100 only works with an unmodified European (PAL) disc, `RMCP01`, although WiiCompiled itself also accepts the American and Japanese ones. Run the WiiCompiled installer again with a PAL disc image, then this one. |
| `dotnet.exe not on PATH` or `no SDK installed` | Do step 2 again, then open a **new** window and rerun. |
| `Python is needed` | Only for Item Fever's items in Retro Rewind, Gecko codes and 8P Splitscreen: install Python from python.org with "Add python.exe to PATH" ticked, then open a **new** window and rerun. |
| `git.exe is needed` | Do step 3 again, then open a new window and rerun. |
| `Aurora source (run "git submodule update --init" ...)` | You cloned without `--recurse-submodules`, or downloaded the code as a ZIP (a ZIP has no submodule). Run `git submodule update --init` in the `mkw100` folder, or clone as in step 4, then rerun. |
| `error NU1100: Unable to resolve 'YamlDotNet'` (or `Tomlyn`) | The .NET SDK could not download its packages. Check that you are online, update to the latest `mkw100` (it brings its own package source), then rerun. |
| `Close WiiCompiled.exe, then rerun the installer` | The game is still open. Close it and run the installer again. |
| `Build failed` | Something went wrong while building. The reason is in `build_failure.txt` in the folder `mkw100\build-logs\`: send it, and `build_steps.txt` from the same folder, to whoever helps you. |

If you want to start over, delete the `install-options.json` file in the `mkw100` folder. The installer then asks for your WiiCompiled folder again.

Retro Rewind and Item Fever versions are described in `README.md`.

## Installing on a Mac

For Macs with Apple silicon and macOS 14 or newer. You need about 5 GB of free disk space and your own disc image of the PAL version (game ID RMCP01). There is no installer window: you run these commands in **Terminal**.

**1. Tools.** Install Apple's command line tools and, with [Homebrew](https://brew.sh), the rest:

```bash
xcode-select --install
brew install git cmake ninja dotnet
```

**2. MKW100.** Don't forget `--recurse-submodules`:

```bash
git clone --recurse-submodules https://github.com/vinichenzo279-wq/mkw100
cd mkw100
```

**3. nodtool.** It takes the files out of the disc image:

```bash
curl -fsSL "https://github.com/encounter/nod/releases/download/v2.0.0-alpha.12/nodtool-macos-arm64" -o nodtool
chmod +x nodtool
```

**4. Build.** Put the path of your disc image after `--game`:

```bash
Launcher/local-build-macos.command --output-dir build-macos/Products --game /path/to/RMCP01.iso --nodtool ./nodtool
```

This makes `build-macos/Products/WiiCompiled.app`. An M5 Pro needs about 2 minutes for it, other Macs need longer.

**5. Tell the game where its files are.** Run this in the `mkw100` folder. It does nothing if you already have settings:

```bash
CONFIG="$HOME/Library/Application Support/WiiCompiled/Config.toml"
mkdir -p "$(dirname "$CONFIG")"
[ -e "$CONFIG" ] || printf '[paths]\ndvd_root = "%s/Assets/DATA"\n' "$PWD" > "$CONFIG"
```

If you have played WiiCompiled on this Mac: MKW100 uses the same settings and saves, in `~/Library/Application Support/WiiCompiled`. Copy that folder first if you want to keep them as they are.

If the game stops with "No DVD root is configured", open `Config.toml` in that folder. Below the line `[paths]`, add `dvd_root = "..."` with the full path of `mkw100/Assets/DATA`.

**6. Play.**

```bash
open build-macos/Products/WiiCompiled.app
```

Create a licence in the game's menus first. The number of racers is in **F10**, Race. The `.cmd` files in this folder are for Windows only.

**Updating:** close the game and run these in the `mkw100` folder. The disc image is not needed again.

```bash
git pull
git submodule update --init
Launcher/local-build-macos.command --output-dir build-macos/Products
```

Retro Rewind on a Mac and building by hand: `docs/building-macos.md`.
