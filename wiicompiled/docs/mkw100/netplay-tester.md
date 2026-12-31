# Testing MKW100 online (netplay) with another PC

MKW100's online play is being tested. This page is for a friend who joins a room over the
internet. Everything runs on your own PC from your own game files, like the normal MKW100 install.

## 1. Install the online test version

You need everything from [INSTALL.md](../../INSTALL.md) (WiiCompiled with its build kit, your own
PAL disc's files, the .NET SDK and Git). Online play is part of the normal install (`main`) since
21.12.2026, so a new install follows INSTALL.md as it is.

**Already have MKW100 cloned?** Open PowerShell in its folder and get the newest version:

```powershell
git switch main
git pull
git submodule update --init
```

Then double-click **Install-MKW100.cmd** (INSTALL.md step 5) and wait for `Installed.`

Don't change any files in the folder. Both players need **exactly the same version**: the game
checks it when you join, and a build with local changes never matches. When the host updates,
run `git pull`, `git submodule update --init` and Install-MKW100.cmd again.

## 2. Connect the two PCs

The host's PC must be reachable from yours. Pick one:

- **Tailscale (easiest, no router settings).** Both install Tailscale from tailscale.com and sign in.
  The host shares their PC with you (the machine's **Share** option in Tailscale's admin console). The host's address is the one Tailscale shows, starting with `100.`.
- **Port forwarding.** The host forwards **UDP port 7100** on their router to their PC and tells you
  their public address. This does not work if their internet provider shares one public address
  between customers (CGNAT); use Tailscale then.

The first time a room opens, Windows asks whether to let WiiCompiled through the firewall: the host
allows it.

## 3. Join the room

1. Start **Play-MKW100.cmd**.
2. In the main menu, press the online button (Nintendo WFC), or press **F10** and pick **Online**.
3. Type your name and pick your character and vehicle.
4. **Join a room** tab: type the host's address (for example `100.101.102.103` or
   `100.101.102.103:7100`) and press **Join**.
5. Wait in the room; the host starts each race. After a race the game goes back to the room.

## 3b. Or: the game's own online pages (Worldwide), through the host's server

When the host runs **Host-OnlineServer.cmd** (an online server for the game's own online pages;
[netplay-server.md](netplay-server.md)), you need no room address and no panel:

1. Start **Play-Online.cmd** (not Play-MKW100.cmd) and type the host's address when it asks: their
   public address, or their Tailscale address (100.x). It remembers it; press Enter next time.
2. In the main menu: **Nintendo WFC**, then **Worldwide**, then VS. You find the host (and anyone
   else searching), vote on the course together, and race; after each race you go back to the
   vote.

The host forwards UDP 7200 and 7110-7125 instead of 7100 (or uses Tailscale). Nothing needs
forwarding on your side.

## 4. What to tell the host

- Did joining work? If the game showed a red message, what did it say?
- Did races feel smooth, or did they stutter or slow down?
- Did the game ever say the races **desynced** or that a player dropped?
- If something broke: send `console.log` from the newest folder in `play\UserData\Logs` (one folder
  per game start) and say roughly when it happened.

The host's PC sets the room. Laps, items and CPU racers come from the host's settings.
