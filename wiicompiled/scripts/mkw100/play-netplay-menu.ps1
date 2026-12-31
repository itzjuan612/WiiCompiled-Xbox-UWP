# mkw100 netplay from the menus, on one PC: opens -Windows normal game windows, each with its own
# portable stage (hard links to the exe and DLLs, a copy of the stage's save, controller bindings and
# shader cache) under build-logs/netplay/<Name>/w<n>, so they can host and join each other through the
# in-game online panel (the menus' online button, or F10 > Online). Host with "Only this PC" ticked and
# join 127.0.0.1.
#
# -Bot join: also a headless player that waits in its own main menu, joins the room at 127.0.0.1:-Port
#            once a window opens it, and races every race the host starts until the room closes.
# -Bot host: a headless host that opens a room at 127.0.0.1:-Port and starts a race whenever 2 players
#            are in the room (the joiner's view: join 127.0.0.1 from a window).
#
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot join
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot host
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 2
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot none -OnlinePages
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot worldwide
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot worldwide -FakePlayers 11
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot worldwide-late
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot worldwide -Lobby 127.0.0.1:7200
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot friend-join
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot friend-host [-StartPlayers N] [-Mode 0-3]
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot friend-host -FakePlayers 21 -ShowFakes
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot friend-late [-Mode 0-3]
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot friend-join-late -RaceSeconds 60
#
# -Bot friend-join / friend-host (set -OnlinePages): a friend for the friend pages. Your window and the
#               bot keep their saves between runs (build-logs/netplay/friend-saves), so friend codes
#               and registered friends stay. Once your window is online (Nintendo WFC), the bot
#               starts with your friend code registered, and the script prints the bot's code: add it
#               under Friends > Register Friend Code (once; it counts as added back at once).
#               friend-join: the bot joins your room once you open one (Friends > Create Room).
#               friend-host: the bot opens a room; join it from your friend list. It starts once the
#               room has -StartPlayers players, with mode -Mode, and again after each GP.
#               friend-late: the bot opens a room, a second bot joins it, and they race a GP without
#               you. The script beeps twice when their race starts; join then (your friend list >
#               the bot > Join): you come in mid-race, watch it, then pick your racer and join the
#               GP's next race. (Not with -Lobby.)
#               friend-join-late: as friend-join, and a second bot (bot2) waits on its friend list
#               until your room's first race has run for 5 s, then joins: a newcomer mid-race seen
#               from the host (it watches, then picks its racer and joins your next race; your vote
#               waits for it). (Not with -Lobby.)
#
# -OnlinePages: the Nintendo WFC button opens the game's own online pages on MKW100's online
#               (MKW100_NETPLAY_WFC=1, netplay_wfc.cpp) instead of the online panel.
# -Bot worldwide (sets -OnlinePages): a headless bot that serves the online lobby (UDP 7200) and,
#               once a window searches Worldwide > VS, goes online itself and joins that room; it
#               votes, races (the scripted driver) and votes again with the window.
# -Bot worldwide-late (sets -OnlinePages): two headless bots find each other on Worldwide and race;
#               your window opens at once: go to Nintendo WFC > Worldwide and wait there (don't
#               press VS yet). The script beeps twice when the bots' race starts; press VS then, and
#               you come in mid-race: you watch it, then join their next race.
# -FakePlayers N (with a worldwide bot): once a window searches, netplay_hub.py adds N fake players
#               to the room. They count for the room's start and race as humans (driven by the hub),
#               but the pages show no one past the room's view of 12 players. With -Bot friend-join:
#               they join your friend room once you open it. With -Bot friend-host: they join the
#               bot's room, and a second bot ("bot2", headless) joins it too (with -ShowFakes the
#               fakes copy its packets, so you see them, whoever joins first); the bot starts once
#               everyone is in (-StartPlayers, default the fakes + you + the two bots).
#               At most 22 fakes with a worldwide bot (24 a room), 97 with a friend bot (100).
# -ShowFakes (with -FakePlayers): the fake players also show in your menus (the globe, the vote,
#               the friend room page), as many as fit the 12-player view, each a copy of the bot;
#               in a friend room up to 12 more fill the bubbles' second row (-FakePlayers 22),
#               and past 24 that row takes turns every 3 s (e.g. -Bot friend-join -FakePlayers 40),
#               on the Worldwide globe and the VR page they take turns with the first 12 every 3 s
#               (the ones past 12 each show one of the game's default Miis)
#               (its Mii, racer and vote): a full room's look on one PC. The lobby makes them from
#               the room packets of the first game that isn't the host (netplay_lobby.cpp,
#               puppets): your game, or with friend-host the second bot.
# -Lobby HOST:PORT (sets -OnlinePages): every game uses that online server instead of a bot's own
#               lobby, e.g. 127.0.0.1:7200 while Host-OnlineServer.cmd runs on this PC.
# -RaceSeconds N: every online race ends N seconds after its start, everyone in their place at that
#               moment (MKW100_NETPLAY_TEST_RACE_SECONDS: the hosting game's counts, so every game
#               started here gets it), e.g. -RaceSeconds 30 for short test races.
# -BotVr N:     the bots' VR (MKW100_NETPLAY_TEST_VR; your own game keeps yours), e.g. 250000 to see
#               6-digit VR. With -Bot friend-host -FakePlayers the fakes copy bot2, so they show it too:
#   .\scripts\mkw100\play-netplay-menu.ps1 -Windows 1 -Bot friend-host -FakePlayers 21 -ShowFakes -BotVr 250000
#
# With a bot, the script stays until the windows close, then stops the bots and fake players.
# Each run gets a new folder (-Name, or the time). It refuses to start while any game is running.
param(
    [string]$Name = '',
    [ValidateRange(0, 4)][int]$Windows = 2,
    [ValidateSet('none', 'join', 'host', 'worldwide', 'worldwide-late', 'friend-join', 'friend-host', 'friend-late', 'friend-join-late')][string]$Bot = 'none',
    # -Bot friend-host: the bot starts its room once it has this many players (the lobby's totals).
    [ValidateRange(2, 100)][int]$StartPlayers = 2,
    # -Bot friend-*: the bot's friend room mode (0 VS, 1 team VS, 2 balloon battle, 3 coin battle).
    [ValidateRange(0, 3)][int]$Mode = 0,
    [int]$Port = 7100,
    [string]$Exe = '',
    # A play folder with the runtime DLLs and a Config.toml whose nand_root holds a save with a license.
    [string]$Stage = '',
    # The bot host's race.
    [string]$Course = '0x08',
    [ValidateRange(2, 255)][int]$Players = 12,
    [switch]$OnlinePages,
    # Fake players in the window's Worldwide room (a worldwide bot) or friend room (friend-join).
    [ValidateRange(0, 97)][int]$FakePlayers = 0,
    # The fake players show in the menus too (see above).
    [switch]$ShowFakes,
    # An online server (HOST:PORT) instead of a bot's own lobby.
    [string]$Lobby = '',
    # The bots' VR (0: their saves' own), e.g. 250000 for 6-digit VR.
    [ValidateRange(0, 1000000)][int]$BotVr = 0,
    # Online races end this many seconds after their start (0: as usual), e.g. 30.
    [ValidateRange(0, 600)][int]$RaceSeconds = 0
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root = Split-Path $repo -Parent
$worldwide = $Bot -like 'worldwide*'
$friendBot = $Bot -like 'friend-*'
if ($FakePlayers -gt 0 -and !$worldwide -and !$friendBot) { throw '-FakePlayers needs -Bot worldwide, worldwide-late, friend-join or friend-host' }
if ($ShowFakes -and $FakePlayers -eq 0) { throw '-ShowFakes needs -FakePlayers' }
if ($worldwide -and $FakePlayers -gt 22) { throw '-FakePlayers: at most 22 with a worldwide bot (a Worldwide room holds 24)' }
# friend-late: the bot hosts as with friend-host, and starts with the second bot, without you.
$friendHost = $Bot -eq 'friend-host' -or $Bot -eq 'friend-late'
if ($Bot -eq 'friend-late' -and $Lobby) { throw '-Bot friend-late needs the bot''s own lobby (no -Lobby)' }
if ($Bot -eq 'friend-join-late' -and $Lobby) { throw '-Bot friend-join-late needs the bot''s own lobby (no -Lobby)' }
# friend-host with fake players: a second bot joins the room too (the puppets' template, see above).
$secondBot = ($Bot -eq 'friend-host' -and $FakePlayers -gt 0) -or $Bot -eq 'friend-late'
if ($secondBot) {
    if ($FakePlayers -gt 97) { throw '-FakePlayers: at most 97 with -Bot friend-host (a room holds 100: you, two bots and the fakes)' }
    $without = if ($Bot -eq 'friend-late') { 2 } else { 3 }
    if (!$PSBoundParameters.ContainsKey('StartPlayers')) { $StartPlayers = [Math]::Min(100, $FakePlayers + $without) }
}
$hubShow = if ($ShowFakes) { @('--show') } else { @() }
if ($Lobby -and $Lobby -notmatch ':\d+$') { $Lobby += ':7200' }
if (!$Exe) { $Exe = Join-Path $repo 'native-build-win/WiiCompiled.exe' }
if (!$Stage) { $Stage = Join-Path $root 'MKW100-094/play-094' }
$configPath = Join-Path $Stage 'UserData/Config.toml'
foreach ($path in @($Exe, $Stage, $configPath)) {
    if (!(Test-Path -LiteralPath $path)) { throw "Missing: $path" }
}
$busy = Get-Process | Where-Object { $_.ProcessName -match '^(WiiCompiled|RetroRewind|ItemFever|SplitScreen8|MKW100(?!-server))' }
if ($busy) { throw ('A game is running (' + (($busy | ForEach-Object ProcessName) -join ', ') + '); not starting.') }

$configText = [IO.File]::ReadAllText($configPath)
$save = if ($configText -match '(?m)^nand_root\s*=\s*"([^"]+)"') { $Matches[1] } else { Join-Path $Stage 'UserData/NAND' }
if (!(Test-Path -LiteralPath $save)) { throw "Missing the stage's save: $save" }
if (!$Name) { $Name = 'menu-' + (Get-Date -Format 'MMdd-HHmmss') }
$out = Join-Path $repo "build-logs/netplay/$Name"
for ($n = 2; Test-Path $out; ++$n) { $out = Join-Path $repo "build-logs/netplay/$Name-$n" }
$joinFlag = Join-Path $out 'bot2-join-now.txt'  # friend-join-late: the second bot joins once it is there
New-Item -ItemType Directory -Force $out | Out-Null
if ($worldwide -or $friendBot -or $Lobby) { $OnlinePages = $true }
# Friend tests keep both saves between runs: friend codes and registered friends stay.
$friendSaves = Join-Path $repo 'build-logs/netplay/friend-saves'
if ($OnlinePages) { $env:MKW100_NETPLAY_WFC = '1' }  # the games started below inherit it
if ($Lobby) { $env:MKW100_NETPLAY_LOBBY = $Lobby }
# Every racer's state every 30 race frames in each game's stdout: a play-test's desync can be
# located afterwards (its first racer and frame). Not part of the race.
$env:MKW100_TEST_TRACE_EVERY = '30'
if ($RaceSeconds -gt 0) { $env:MKW100_NETPLAY_TEST_RACE_SECONDS = "$RaceSeconds" }  # the games started below inherit it

function New-Stage([string]$Dir, [bool]$Bindings, [string]$KeptSave = '') {
    New-Item -ItemType Directory -Force (Join-Path $Dir 'UserData') | Out-Null
    New-Item -ItemType HardLink -Path (Join-Path $Dir 'WiiCompiled.exe') -Target (Resolve-Path $Exe).Path | Out-Null
    Get-ChildItem -LiteralPath $Stage -File | Where-Object { $_.Extension -in '.dll', '.bin', '.db' } | ForEach-Object {
        New-Item -ItemType HardLink -Path (Join-Path $Dir $_.Name) -Target $_.FullName | Out-Null
    }
    foreach ($folder in @('mkw100_assets', 'rank_icons')) {
        # The build's own position icons (the 0.9.4 stage's rank030..032.tpl are damaged).
        $built = Join-Path (Split-Path (Resolve-Path $Exe).Path) $folder
        $source = if ($folder -eq 'rank_icons' -and (Test-Path $built)) { $built } else { Join-Path $Stage $folder }
        if (Test-Path $source) { New-Item -ItemType Junction -Path (Join-Path $Dir $folder) -Target $source | Out-Null }
    }
    Set-Content -LiteralPath (Join-Path $Dir 'portable.txt') -Value '1' -Encoding ascii
    $cache = Join-Path $Stage 'UserData/Cache'
    if (Test-Path $cache) { Copy-Item -LiteralPath $cache -Destination (Join-Path $Dir 'UserData/Cache') -Recurse }
    if ($Bindings) {
        Get-ChildItem -LiteralPath (Join-Path $Stage 'UserData') -File | Where-Object { $_.Name -ne 'Config.toml' } |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $Dir 'UserData') }
    }
    $copy = Join-Path $Dir 'UserData/NAND'
    if ($KeptSave) {
        # A save kept between runs: made from the stage's once.
        $copy = $KeptSave
        if (!(Test-Path -LiteralPath $copy)) {
            New-Item -ItemType Directory -Force (Split-Path $copy) | Out-Null
            Copy-Item -LiteralPath $save -Destination $copy -Recurse
        }
    } else {
        Copy-Item -LiteralPath $save -Destination $copy -Recurse
    }
    $text = [regex]::Replace($configText, '(?m)^nand_root\s*=.*$', ('nand_root = "' + $copy.Replace('\', '/') + '"'))
    [IO.File]::WriteAllText((Join-Path $Dir 'UserData/Config.toml'), $text, [Text.UTF8Encoding]::new($false))
}

# A log line of a running game (its stderr file, still open for writing).
function Test-LogLine([string]$Path, [string]$Text) {
    if (!(Test-Path -LiteralPath $Path)) { return $false }
    try {
        $stream = [IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite')
        try { return ([IO.StreamReader]::new($stream)).ReadToEnd().Contains($Text) } finally { $stream.Dispose() }
    } catch { return $false }
}

# Waits for that line; false once every window closed or after $Seconds.
function Wait-LogLine([string]$Path, [string]$Text, [int]$Seconds) {
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        if (Test-LogLine $Path $Text) { return $true }
        if ($windowProcs.Count -gt 0 -and @($windowProcs | Where-Object { !$_.HasExited }).Count -eq 0) { return $false }
        Start-Sleep -Seconds 1
    }
    return $false
}

# A test tool's Search (lobby protocol 4: header, then SearchBody, 8 + 48 bytes) to a bot's private lobby: a bot
# waiting for a searching player (MKW100_NETPLAY_WFC_TEST_WAIT) counts it and goes online. Sent
# every second until the bot's log says so (its lobby opens only once it settled in its menu).
function Send-LobbyTrigger([int]$TriggerPort, [string]$BotLog) {
    $bytes = [byte[]]::new(56)
    [BitConverter]::GetBytes([uint32]0x4C574B4D).CopyTo($bytes, 0)
    $bytes[4] = 5     # lobby version
    $bytes[5] = 1     # Search
    $bytes[6] = 0xFF  # no aid
    $bytes[16] = 1    # mode
    $bytes[17] = 1    # players
    $bytes[20] = 1    # flags: a test tool (opens no race room)
    [Text.Encoding]::ASCII.GetBytes('trigger').CopyTo($bytes, 24)  # name: 16 bytes at most
    $udp = [Net.Sockets.UdpClient]::new()
    try {
        for ($i = 0; $i -lt 180; ++$i) {
            [void]$udp.Send($bytes, $bytes.Length, '127.0.0.1', $TriggerPort)
            if (Test-LogLine $BotLog 'goes to the online pages') { return $true }
            Start-Sleep -Seconds 1
        }
        return $false
    } finally { $udp.Close() }
}

$windowProcs = @()
function Start-Windows {
    for ($n = 0; $n -lt $Windows; ++$n) {
        $dir = Join-Path $out "w$n"
        $kept = if ($friendBot) { Join-Path $friendSaves "window$n" } else { '' }
        New-Stage $dir $true $kept
        $script:windowProcs += Start-Process -FilePath (Join-Path $dir 'WiiCompiled.exe') -WorkingDirectory $dir -PassThru `
            -RedirectStandardOutput (Join-Path $dir 'stdout.txt') -RedirectStandardError (Join-Path $dir 'stderr.txt')
        Write-Host "window ${n}: $dir"
    }
}
# A late joiner's window opens only once the bots race, so its search always lands mid-race (a
# window open from the start could find the bots while their room was still open: play-test
# menu-1206-041747 joined their first race).
Start-Windows

# A headless bot; $Environment: variables only it gets.
$helpers = @()
function Start-Bot([string]$BotName, [string[]]$Arguments, [hashtable]$Environment, [string]$KeptSave = '') {
    $dir = Join-Path $out $BotName
    New-Stage $dir $false $KeptSave
    if ($BotVr -gt 0) {
        $Environment = $Environment.Clone()
        $Environment.MKW100_NETPLAY_TEST_VR = "$BotVr"
    }
    foreach ($key in $Environment.Keys) { Set-Item "Env:$key" $Environment[$key] }
    $process = Start-Process -FilePath (Join-Path $dir 'WiiCompiled.exe') -ArgumentList $Arguments -WorkingDirectory $dir -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $dir 'stdout.txt') -RedirectStandardError (Join-Path $dir 'stderr.txt')
    foreach ($key in $Environment.Keys) { Remove-Item "Env:$key" -ErrorAction SilentlyContinue }
    Write-Host "${BotName}: $dir"
    $script:helpers += $process
}

$triggerPort = 7299  # a waiting bot's private lobby, with -Lobby
if ($Bot -eq 'worldwide') {
    # The online pages' own test driver: it waits for a searching player, then taps through to
    # Worldwide > VS and joins that player's room. Without -Lobby it serves the lobby (UDP 7200)
    # and counts the window's search there; with -Lobby it serves a private lobby only to count the
    # trigger the script sends once the window searches, and searches at the server.
    $environment = @{ MKW100_NETPLAY_WFC_TEST = '1'; MKW100_NETPLAY_WFC_TEST_WAIT = '1' }
    if ($Lobby) {
        $environment.MKW100_NETPLAY_LOBBY_SERVE = "$triggerPort"
        $environment.MKW100_NETPLAY_ROOM_PORT = '7400'
    } else {
        $environment.MKW100_NETPLAY_LOBBY_SERVE = '7200'
    }
    Start-Bot 'bot' @('--headless', '--boot-menu', '--race-auto', '--netplay-name=bot') $environment
} elseif ($Bot -eq 'worldwide-late') {
    # Two bots search at once and race together; the first serves the lobby (without -Lobby).
    $first = @{ MKW100_NETPLAY_WFC_TEST = '1' }
    if (!$Lobby) { $first.MKW100_NETPLAY_LOBBY_SERVE = '7200' }
    Start-Bot 'bot1' @('--headless', '--boot-menu', '--race-auto', '--netplay-name=bot1') $first
    Start-Sleep -Seconds 5
    Start-Bot 'bot2' @('--headless', '--boot-menu', '--race-auto', '--netplay-name=bot2') @{ MKW100_NETPLAY_WFC_TEST = '1' }
} elseif ($friendBot) {
    # Started below, once the window is online (it needs the window's friend code).
} elseif ($Bot -ne 'none') {
    # A player of its own: the main menu (--boot-menu), then the room the way the panel plays it.
    $arguments = @('--race-auto', '--headless', '--lockstep', '--boot-menu', '--netplay-name=bot', '--netplay-auto-races=0')
    if ($Bot -eq 'join') {
        $arguments += "--netplay-auto-join=127.0.0.1:$Port"
    } else {
        $arguments += @("--netplay-auto-host=$Port", '--netplay-auto-start=2', "--netplay-auto-race=${Course}:$Players")
    }
    Start-Bot 'bot' $arguments @{}
}
Write-Host "Logs: $out\<w0|w1|bot...>\stderr.txt (netplay lines) and stdout.txt (race results)"

$windowLog = Join-Path $out 'w0/stderr.txt'
if ($Bot -eq 'worldwide-late' -and $Windows -gt 0) {
    Write-Host 'The bots find each other and start racing (about 2 minutes). In the window: Nintendo WFC > Worldwide, and wait there; do not press VS before the beep.' -ForegroundColor Yellow
    if (Wait-LogLine (Join-Path $out 'bot1/stderr.txt') 'race 1 starts from the menu' 480) {
        Write-Host 'The bots are racing now: press VS. You come in mid-race and watch it, then join their next race.' -ForegroundColor Green
        [Console]::Beep(880, 300)
        Start-Sleep -Milliseconds 150
        [Console]::Beep(1175, 400)
    } else {
        Write-Host 'The bots did not start racing (see bot1\stderr.txt); no window opened.' -ForegroundColor Red
        foreach ($process in $helpers) { if (!$process.HasExited) { $process.Kill() } }
        Write-Host 'Stopped the bots.'
    }
}
if ($worldwide -and $windowProcs.Count -gt 0 -and (($Lobby -and $Bot -eq 'worldwide') -or $FakePlayers -gt 0)) {
    if ($Bot -eq 'worldwide') { Write-Host 'In the window: Nintendo WFC > Worldwide > VS.' -ForegroundColor Yellow }
    # The first window that searches (with -Windows 2 the other may search later, or Battle: a room of its own).
    $searchDeadline = (Get-Date).AddSeconds(900)
    $searched = $null
    while ($null -eq $searched -and (Get-Date) -lt $searchDeadline -and @($windowProcs | Where-Object { !$_.HasExited }).Count -gt 0) {
        $searched = 0..($windowProcs.Count - 1) | Where-Object { Test-LogLine (Join-Path $out "w$_/stderr.txt") 'lobby: searching' } |
            Select-Object -First 1
        if ($null -eq $searched) { Start-Sleep -Seconds 1 }
    }
    if ($null -ne $searched) {
        if ($windowProcs.Count -gt 1) { Write-Host "Window $($searched + 1) searches first." }
        if ($Lobby -and $Bot -eq 'worldwide') {
            if (Send-LobbyTrigger $triggerPort (Join-Path $out 'bot/stderr.txt')) {
                Write-Host 'Your game searches: the bot goes online and joins you.'
            } else {
                Write-Host 'The bot did not go online (see bot\stderr.txt).' -ForegroundColor Red
            }
        }
        if ($FakePlayers -gt 0) {
            $lobbyAddress = if ($Lobby) { $Lobby } else { '127.0.0.1:7200' }
            $script:helpers += Start-Process python -WorkingDirectory $repo -WindowStyle Hidden -PassThru `
                -ArgumentList (@('-I', 'scripts/mkw100/netplay_hub.py', '--lobby', $lobbyAddress, '--players', "$FakePlayers", '--idle-exit', '120') + $hubShow) `
                -RedirectStandardOutput (Join-Path $out 'hub.stdout.txt') -RedirectStandardError (Join-Path $out 'hub.stderr.txt')
            Write-Host "$FakePlayers fake players join your room (hub.stdout.txt)."
        }
    } else {
        Write-Host 'The window did not search.' -ForegroundColor Red
    }
}
if ($friendBot -and $windowProcs.Count -gt 0) {
    # The window's profile id (its friend code) once it is online; the bot gets it registered.
    Write-Host 'In the window: Nintendo WFC (connect). The bot starts once your game is online.' -ForegroundColor Yellow
    $profilePattern = 'profile id (?:is )?(\d+), friend code ([0-9-]+)'
    $yourProfile = $null
    $deadline = (Get-Date).AddSeconds(900)
    while (!$yourProfile -and (Get-Date) -lt $deadline -and @($windowProcs | Where-Object { !$_.HasExited }).Count -gt 0) {
        Start-Sleep -Seconds 1
        try {
            $stream = [IO.File]::Open($windowLog, 'Open', 'Read', 'ReadWrite')
            try { $text = ([IO.StreamReader]::new($stream)).ReadToEnd() } finally { $stream.Dispose() }
            $m = [regex]::Match($text, $profilePattern)
            if ($m.Success) { $yourProfile = $m.Groups[1].Value; $yourCode = $m.Groups[2].Value }
        } catch {}
    }
    if ($yourProfile) {
        Write-Host "Your friend code: $yourCode (profile $yourProfile)"
        $environment = @{ MKW100_NETPLAY_WFC_TEST = '1'; MKW100_NETPLAY_WFC_TEST_FRIEND = $yourProfile;
            MKW100_NETPLAY_WFC_TEST_FRIENDS = $(if ($friendHost) { 'host' } else { 'join' }) }
        if ($friendHost) {
            $environment.MKW100_NETPLAY_WFC_TEST_START_PLAYERS = "$StartPlayers"
            $environment.MKW100_NETPLAY_WFC_TEST_START_MODE = "$Mode"
        }
        if (!$Lobby) { $environment.MKW100_NETPLAY_LOBBY_SERVE = '7200' }
        # The puppets copy the second bot's packets, whenever it joins (the lobby finds it by name).
        if ($secondBot) { $environment.MKW100_NETPLAY_LOBBY_TEST_TEMPLATE = 'bot2' }
        # The bot can crash while it boots (09.12.2026: an access violation in the GPU driver, Dawn on
        # D3D12, with the window rendering too): then it starts again, up to 3 times.
        $botCode = $null
        for ($attempt = 1; $attempt -le 3 -and !$botCode; ++$attempt) {
            $botName = if ($attempt -eq 1) { 'bot' } else { "bot-$attempt" }
            Start-Bot $botName @('--headless', '--boot-menu', '--race-auto', '--netplay-name=bot') $environment (Join-Path $friendSaves 'bot')
            $botProcess = $script:helpers[-1]
            $botLog = Join-Path $out "$botName/stderr.txt"
            $crashed = $false
            for ($i = 0; $i -lt 300 -and !$botCode -and !$crashed; ++$i) {
                Start-Sleep -Seconds 1
                try {
                    $stream = [IO.File]::Open($botLog, 'Open', 'Read', 'ReadWrite')
                    try { $text = ([IO.StreamReader]::new($stream)).ReadToEnd() } finally { $stream.Dispose() }
                    $m = [regex]::Match($text, $profilePattern)
                    if ($m.Success) { $botCode = $m.Groups[2].Value; $botProfile = $m.Groups[1].Value }
                    elseif ($text -match 'crash artifacts written|Structured exception|OS::Panic') { $crashed = $true }
                } catch {}
                if ($botProcess.HasExited -and !$botCode) { $crashed = $true }
            }
            if ($crashed) {
                if (!$botProcess.HasExited) { $botProcess.Kill(); $botProcess.WaitForExit(5000) | Out-Null }
                Write-Host "The bot crashed while starting ($botLog)." -ForegroundColor Red
                if ($attempt -lt 3) { Write-Host 'Starting it again.' -ForegroundColor Yellow; Start-Sleep -Seconds 2 }
            }
        }
        if ($botCode) {
            Write-Host "The bot's friend code: $botCode" -ForegroundColor Green
            Write-Host '  Add it once: Friends > Register Friend Code (it stays in your kept save).'
            if ($Bot -eq 'friend-late') {
                Write-Host '  The bot opens a room, a second bot joins it, and they race (a few minutes). Wait for the beep.' -ForegroundColor Yellow
            } elseif ($Bot -eq 'friend-host' -and !$secondBot) {
                Write-Host '  The bot opens a room: Friends > your friend list > the bot > Join.' -ForegroundColor Green
            } elseif ($Bot -eq 'friend-host') {
                Write-Host '  The bot opens a room. Wait: a second bot and the fake players join it first.' -ForegroundColor Yellow
            } elseif ($Bot -eq 'friend-join-late') {
                Write-Host '  Then Friends > Create Room: the bot joins it. Start from the room page; a second bot joins 5 s into your first race.' -ForegroundColor Green
            } else {
                Write-Host '  Then Friends > Create Room: the bot joins it. Start from the room page.' -ForegroundColor Green
            }
            [Console]::Beep(880, 300)
            if ($secondBot -and !$Lobby) {
                # The second bot starts now (a new save's first start takes a few minutes) and joins
                # the bot's room once it is open.
                $environment2 = @{ MKW100_NETPLAY_WFC_TEST = '1'; MKW100_NETPLAY_WFC_TEST_FRIEND = $botProfile;
                    MKW100_NETPLAY_WFC_TEST_FRIENDS = 'join' }
                Start-Bot 'bot2' @('--headless', '--boot-menu', '--race-auto', '--netplay-name=bot2') $environment2 (Join-Path $friendSaves 'bot2')
                $bot2Process = $script:helpers[-1]
            }
            if ($Bot -eq 'friend-join-late') {
                # The second bot starts now and waits on its friend list (you, and the bot from
                # friend-late runs: both lead to your room) until the script makes $joinFlag.
                $environment2 = @{ MKW100_NETPLAY_WFC_TEST = '1'; MKW100_NETPLAY_WFC_TEST_FRIEND = $yourProfile;
                    MKW100_NETPLAY_WFC_TEST_FRIENDS = 'join'; MKW100_NETPLAY_WFC_TEST_JOIN_FILE = $joinFlag }
                Start-Bot 'bot2' @('--headless', '--boot-menu', '--race-auto', '--netplay-name=bot2') $environment2 (Join-Path $friendSaves 'bot2')
            }
            if ($FakePlayers -gt 0 -and !$Lobby) {
                # The fake players join the room your game opens, or the bot's (the bot's lobby names
                # it: the room's first member).
                $roomId = $null
                $deadline = (Get-Date).AddSeconds(900)
                while (!$roomId -and (Get-Date) -lt $deadline -and @($windowProcs | Where-Object { !$_.HasExited }).Count -gt 0) {
                    Start-Sleep -Seconds 1
                    try {
                        $stream = [IO.File]::Open($botLog, 'Open', 'Read', 'ReadWrite')
                        try { $text = ([IO.StreamReader]::new($stream)).ReadToEnd() } finally { $stream.Dispose() }
                        $m = [regex]::Match($text, 'joins group (\d+) \(friend room\) as member 0')
                        if ($m.Success) { $roomId = $m.Groups[1].Value }
                    } catch {}
                }
                if ($roomId -and $secondBot) {
                    # Wait for the second bot in the room (the lobby logs it by its name).
                    $joined = $false
                    for ($i = 0; $i -lt 300 -and !$joined -and !$bot2Process.HasExited; ++$i) {
                        Start-Sleep -Seconds 1
                        try {
                            $stream = [IO.File]::Open($botLog, 'Open', 'Read', 'ReadWrite')
                            try { $text = ([IO.StreamReader]::new($stream)).ReadToEnd() } finally { $stream.Dispose() }
                            $joined = $text -match "bot2 \([^)]*\) joins group $roomId "
                        } catch {}
                    }
                    if ($joined) { Write-Host 'The second bot is in the room.' }
                    else { Write-Host 'The second bot did not join (see bot2\stderr.txt); the fakes still join.' -ForegroundColor Red }
                }
                if ($roomId) {
                    $script:helpers += Start-Process python -WorkingDirectory $repo -WindowStyle Hidden -PassThru `
                        -ArgumentList (@('-I', 'scripts/mkw100/netplay_hub.py', '--lobby', '127.0.0.1:7200', '--friend-room', $roomId,
                            '--players', "$FakePlayers", '--idle-exit', '120') + $hubShow) `
                        -RedirectStandardOutput (Join-Path $out 'hub.stdout.txt') -RedirectStandardError (Join-Path $out 'hub.stderr.txt')
                    if ($secondBot) {
                        Write-Host "$FakePlayers fake players join the bot's room (hub.stdout.txt)."
                        Write-Host "  Now join it: Friends > your friend list > the bot > Join. It starts at $StartPlayers players." -ForegroundColor Green
                        [Console]::Beep(880, 300)
                    } else {
                        Write-Host "$FakePlayers fake players join your friend room (hub.stdout.txt)."
                    }
                } else {
                    Write-Host 'No friend room was opened; no fake players.' -ForegroundColor Red
                }
            } elseif ($FakePlayers -gt 0 -and $Lobby) {
                Write-Host 'Fake players in a friend room need the bot''s lobby (no -Lobby).' -ForegroundColor Red
            }
            if ($Bot -eq 'friend-late') {
                if (Wait-LogLine $botLog 'race 1 starts from the menu' 900) {
                    Write-Host 'The bots are racing now: Friends > your friend list > the bot > Join. You come in mid-race and watch it, then join their next race.' -ForegroundColor Green
                    [Console]::Beep(880, 300)
                    Start-Sleep -Milliseconds 150
                    [Console]::Beep(1175, 400)
                } else {
                    Write-Host "The bots did not start racing (see $botLog and bot2\stderr.txt)." -ForegroundColor Red
                }
            }
            if ($Bot -eq 'friend-join-late') {
                if (Wait-LogLine $windowLog 'race 1 starts from the menu' 1800) {
                    Start-Sleep -Seconds 5
                    Set-Content -Path $joinFlag -Value 'join' -Encoding ascii
                    Write-Host 'The second bot joins your race now: keep racing. It watches, and after the results it picks its racer and joins your next race.' -ForegroundColor Green
                    Write-Host '  Watch your own screen: the results, then the vote as always (it waits for the newcomer), no room page, no Start.' -ForegroundColor Green
                    [Console]::Beep(880, 300)
                    Start-Sleep -Milliseconds 150
                    [Console]::Beep(1175, 400)
                } else {
                    Write-Host 'Your room''s race did not start; the second bot did not join.' -ForegroundColor Red
                }
            }
        } else {
            Write-Host 'The bot did not get online (see bot\stderr.txt).' -ForegroundColor Red
        }
    } else {
        Write-Host 'Your window did not get online; no bot.' -ForegroundColor Red
    }
}
if ($OnlinePages) { Remove-Item Env:MKW100_NETPLAY_WFC -ErrorAction SilentlyContinue }
if ($Lobby) { Remove-Item Env:MKW100_NETPLAY_LOBBY -ErrorAction SilentlyContinue }
Remove-Item Env:MKW100_TEST_TRACE_EVERY -ErrorAction SilentlyContinue
Remove-Item Env:MKW100_NETPLAY_TEST_RACE_SECONDS -ErrorAction SilentlyContinue

# The bots and fake players go with the windows.
if ($helpers.Count -gt 0 -and $windowProcs.Count -gt 0) {
    Write-Host 'Close the game window(s) to end; the bots stop with them.'
    foreach ($process in $windowProcs) { $process.WaitForExit() }
    foreach ($process in $helpers) { if (!$process.HasExited) { $process.Kill() } }
    Write-Host 'Stopped the bots.'
}
