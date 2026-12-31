# mkw100 netplay prototype test: runs 2-4 headless clients on this PC that race each other over
# localhost UDP (input lockstep, runtime/src/hle/netplay.cpp), then checks that every client saw
# the same race: the race oracle's result and trajectory lines must be identical on all of them.
#
# Each client gets its own portable stage (hard links to the exe and DLLs, its own UserData with a
# fresh copy of the oracle seed NAND) under build-logs/netplay/<Name>/c<slot>.
#
#   .\scripts\mkw100\run-netplay.ps1 -Name np2-12
#   .\scripts\mkw100\run-netplay.ps1 -Name np2-24 -Players 24 -Clients 2 -Delay 3
#
# It refuses to start while any game is running (the user may be playing).
param(
    [Parameter(Mandatory)][string]$Name,
    [ValidateRange(2, 4)][int]$Clients = 2,
    [ValidateRange(2, 255)][int]$Players = 12,
    [string]$Course = '0x08',
    [ValidateRange(0, 60)][int]$Delay = 3,
    [int]$BasePort = 7100,
    [string]$Exe = '',
    # A play folder with the runtime DLLs and a Config.toml whose dvd_root points at the game files.
    [string]$Stage = '',
    [string]$SeedNand = '',
    [int]$TimeoutMinutes = 15,
    # Logs every pad read and every racer's state for the first N race frames (desync hunting).
    [int]$TraceFrames = 0,
    # Lighter runs for 3-4 clients on one PC: fewer laps, and 30 fps rendering (neither changes the
    # race logic; all clients get the same settings).
    [int]$Laps = 0,
    [switch]$Render30,
    # End the race at this race frame (MKW100_TEST_FINISH), for when a scripted driver gets stuck.
    [int]$FinishAt = 0,
    # own: each client shows only its own racer (1-player screen); split: every human's screen.
    [ValidateSet('own')][string]$View = 'own',
    # Client 0 is you: a normal window, your controller (the stage's bindings), wall-clock speed.
    # The other clients stay headless scripted drivers.
    [switch]$Human,
    # Racer choices, the same on every client: 'N:CHAR:VEHICLE' game ids, e.g. '0:0x16:0x17' (Funky Kong
    # on the Flame Runner for racer 0, the -Human player).
    [string[]]$Racer = @(),
    # Fake humans in slots Clients..Clients+Fakes-1, served by scripts/mkw100/netplay_hub.py (no game).
    [ValidateRange(0, 250)][int]$Fakes = 0,
    # Test probe (netplay.cpp NetplayProbe): log item flags, held items and kart speeds every 300 race
    # frames; -GiveItem <ItemId> also hands every empty-handed racer that item and the fakes tap item.
    [switch]$Probe,
    # The fakes copy the last client's input (a scripted driver) instead of weaving: they drive the course.
    [switch]$Mirror,
    [int]$GiveItem = -1,
    # With -GiveItem: only racers 0..GiveRacers-1 get it (e.g. -GiveItem 15 -GiveRacers 1: bullets for
    # client 0's racer, to put a human in the lead). 0: every racer.
    [int]$GiveRacers = 0,
    # Extra game arguments for every client (e.g. --race-very-hard).
    [string[]]$Extra = @(),
    # Through a host, as across PCs: client 0 hosts (--netplay-host on -BasePort, its own game slot 0),
    # the others and the hub join it (--netplay-join). Without it every client lists every other.
    [switch]$Relay,
    # With -Relay: the host's relay delays every datagram to and from the other clients by -Lag ms
    # each way and drops -Loss percent, like an internet link (MKW100_NETPLAY_RELAY_LAG / _LOSS).
    [ValidateRange(0, 1000)][int]$Lag = 0,
    [ValidateRange(0, 50)][int]$Loss = 0,
    # Each scripted driver holds accelerate in the countdown in its own pattern (players do; the
    # countdown decides the start boost), so a countdown input lockstep misses desyncs the test.
    [switch]$CountdownInput,
    # Lockstep from the race stage only, as before 02.12.2026 (with -CountdownInput: must desync).
    [switch]$RaceOnly,
    # Stall recovery: client -HangClient stops at race frame -HangAt for -HangSeconds, sending nothing
    # (MKW100_NETPLAY_TEST_HANG); through a host (-Relay) the relay drops it after 5 s and every client
    # must still run the same race.
    [int]$HangClient = -1,
    [int]$HangAt = 1200,
    [int]$HangSeconds = 20,
    # With -Relay and -Fakes: the fakes take slots 1..Fakes and the other clients come after them, so
    # a game's own racer is past 12 (racer 12 with -Fakes 11), as for the 13th human of a room.
    [switch]$HighSlot
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root = Split-Path $repo -Parent
if (!$Exe) { $Exe = Join-Path $repo 'native-build-win/WiiCompiled.exe' }
if (!$Stage) { $Stage = Join-Path $root 'MKW100-094/play-094' }
if (!$SeedNand) { $SeedNand = Join-Path $root 'Work/OracleSeedNAND' }
foreach ($path in @($Exe, $Stage, $SeedNand, (Join-Path $Stage 'UserData/Config.toml'))) {
    if (!(Test-Path -LiteralPath $path)) { throw "Missing: $path" }
}
if ($Players -lt $Clients + $Fakes) { throw '-Players must be at least -Clients + -Fakes' }
$hubPort = $BasePort + 200
$busy = Get-Process | Where-Object { $_.ProcessName -match '^(WiiCompiled|RetroRewind|ItemFever|SplitScreen8|MKW100(?!-server))' }
if ($busy) { throw ('A game is running (' + (($busy | ForEach-Object ProcessName) -join ', ') + '); not starting a test.') }

# Sets key = value in [local_vs], replacing it if present.
function Set-LocalVs([string]$Text, [string]$Key, [string]$Value) {
    if ($Text -match "(?m)^$Key\s*=") { return [regex]::Replace($Text, "(?m)^$Key\s*=.*$", "$Key = $Value") }
    return [regex]::Replace($Text, '(?m)^\[local_vs\]\s*$', "[local_vs]`n$Key = $Value")
}

$out = Join-Path $repo "build-logs/netplay/$Name"
if (Test-Path $out) { throw "Use a new -Name; $out exists" }
New-Item -ItemType Directory -Force $out | Out-Null
$configText = [IO.File]::ReadAllText((Join-Path $Stage 'UserData/Config.toml'))

$env:MKW100_NETPLAY_TRACE = if ($TraceFrames -gt 0) { '1' } else { $null }
$env:MKW100_TEST_TRACE_FRAMES = if ($TraceFrames -gt 0) { "$TraceFrames" } else { $null }
$env:MKW100_TEST_FINISH = if ($FinishAt -gt 0) { "$FinishAt" } else { $null }
$env:MKW100_NETPLAY_PROBE = if ($Probe) { '1' } else { $null }
$env:MKW100_NETPLAY_GIVE_ITEM = if ($GiveItem -ge 0) { "$GiveItem" } else { $null }
$env:MKW100_NETPLAY_GIVE_RACERS = if ($GiveRacers -gt 0) { "$GiveRacers" } else { $null }
$env:MKW100_NETPLAY_COUNTDOWN_INPUT = if ($CountdownInput) { '1' } else { $null }
$env:MKW100_NETPLAY_RACE_ONLY = if ($RaceOnly) { '1' } else { $null }
$processes = @()
$hub = $null
if (($Lag -gt 0 -or $Loss -gt 0) -and !$Relay) { throw '-Lag and -Loss need -Relay' }
if ($HighSlot -and (!$Relay -or $Fakes -lt 1)) { throw '-HighSlot needs -Relay and -Fakes' }
if ($Fakes -gt 0) {
    $hubSlots = if ($HighSlot) { "1-$Fakes" } else { "$Clients-$($Clients + $Fakes - 1)" }
    $hubArgs = @('-I', (Join-Path $PSScriptRoot 'netplay_hub.py'), '--slots', $hubSlots)
    if ($Relay) {
        $hubArgs += @('--join', "127.0.0.1:$BasePort")
    } else {
        $hubArgs += @('--port', "$hubPort")
        for ($slot = 0; $slot -lt $Clients; ++$slot) { $hubArgs += @('--peer', "127.0.0.1:$($BasePort + $slot)") }
    }
    if ($GiveItem -ge 0) { $hubArgs += '--press-item' }
    if ($Mirror) { $hubArgs += @('--mirror', "$($Clients - 1)") }
    $hub = Start-Process python -ArgumentList $hubArgs -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput (Join-Path $out 'hub.stdout.txt') -RedirectStandardError (Join-Path $out 'hub.stderr.txt')
}
for ($slot = 0; $slot -lt $Clients; ++$slot) {
    $dir = Join-Path $out "c$slot"
    New-Item -ItemType Directory -Force (Join-Path $dir 'UserData') | Out-Null
    New-Item -ItemType HardLink -Path (Join-Path $dir 'WiiCompiled.exe') -Target (Resolve-Path $Exe).Path | Out-Null
    Get-ChildItem -LiteralPath $Stage -File | Where-Object { $_.Extension -in '.dll', '.bin', '.db' } | ForEach-Object {
        New-Item -ItemType HardLink -Path (Join-Path $dir $_.Name) -Target $_.FullName | Out-Null
    }
    foreach ($folder in @('mkw100_assets', 'rank_icons')) {
        # The build's own position icons (the 0.9.4 stage's rank030..032.tpl are damaged).
        $built = Join-Path (Split-Path (Resolve-Path $Exe).Path) $folder
        $source = if ($folder -eq 'rank_icons' -and (Test-Path $built)) { $built } else { Join-Path $Stage $folder }
        if (Test-Path $source) { New-Item -ItemType Junction -Path (Join-Path $dir $folder) -Target $source | Out-Null }
    }
    Set-Content -LiteralPath (Join-Path $dir 'portable.txt') -Value '1' -Encoding ascii
    # The stage's shader cache: a cold cache stalls a client for seconds, which stalls every client.
    $cache = Join-Path $Stage 'UserData/Cache'
    if (Test-Path $cache) { Copy-Item -LiteralPath $cache -Destination (Join-Path $dir 'UserData/Cache') -Recurse }
    $nand = Join-Path $dir 'UserData/NAND'
    Copy-Item -LiteralPath $SeedNand -Destination $nand -Recurse
    $text = [regex]::Replace($configText, '(?m)^nand_root\s*=.*$', ('nand_root = "' + $nand.Replace('\', '/') + '"'))
    if ($Laps -gt 0) { $text = Set-LocalVs $text 'laps' "$Laps" }
    if ($Render30) { $text = Set-LocalVs $text 'half_pictures_from' '13' }
    [IO.File]::WriteAllText((Join-Path $dir 'UserData/Config.toml'), $text, [Text.UTF8Encoding]::new($false))

    $human = $Human -and $slot -eq 0
    if ($human) {
        # Your controller and key bindings from the stage.
        Get-ChildItem -LiteralPath (Join-Path $Stage 'UserData') -File | Where-Object { $_.Name -ne 'Config.toml' } |
            ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $dir 'UserData') }
        $arguments = @("--netplay-view=$View")
    } else {
        $arguments = @('--race-auto', '--headless', '--lockstep', "--netplay-view=$View")
    }
    # The race: every client's own in direct play; through a host only the host's, which it sends to
    # the others at the start (a joiner passes no race options, only its own racer).
    if (!$Relay -or $slot -eq 0) {
        $arguments += @("--race-players=$Players", "--race=$Course")
        foreach ($choice in $Racer) { $arguments += "--race-player=$choice" }
        $arguments += $Extra
    }
    if ($Relay -and $slot -eq 0) {
        $arguments += @("--netplay-host=127.0.0.1:$BasePort", "--netplay-humans=$($Clients + $Fakes)", '--netplay-slot=0',
            "--netplay-delay=$Delay", '--netplay-name=host')
    } elseif ($Relay) {
        # The slot asked for (the scripted driver's input depends on it); the delay comes from the host.
        $wireSlot = if ($HighSlot) { $Fakes + $slot } else { $slot }
        $arguments += @("--netplay-join=127.0.0.1:$BasePort", "--netplay-slot=$wireSlot", "--netplay-name=client$slot")
        foreach ($choice in $Racer) {
            if ($choice -match "^$slot`:(.+)$") { $arguments += "--netplay-racer=$($Matches[1])" }
        }
    } else {
        $arguments += @("--netplay-slot=$slot", "--netplay-port=$($BasePort + $slot)", "--netplay-delay=$Delay")
        if ($Fakes -gt 0) { $arguments += "--netplay-peer=$Clients-$($Clients + $Fakes - 1)@127.0.0.1:$hubPort" }
        for ($peer = 0; $peer -lt $Clients; ++$peer) {
            if ($peer -ne $slot) { $arguments += "--netplay-peer=$peer@127.0.0.1:$($BasePort + $peer)" }
        }
    }
    Set-Content -LiteralPath (Join-Path $out "c$slot.args.txt") -Value ($arguments -join ' ')
    # The test link applies in the host's relay, so only client 0 gets it.
    $env:MKW100_NETPLAY_RELAY_LAG = if ($slot -eq 0 -and $Lag -gt 0) { "$Lag" } else { $null }
    $env:MKW100_NETPLAY_RELAY_LOSS = if ($slot -eq 0 -and $Loss -gt 0) { "$Loss" } else { $null }
    $env:MKW100_NETPLAY_TEST_HANG = if ($slot -eq $HangClient) { "${HangAt}:$HangSeconds" } else { $null }
    $processes += Start-Process (Join-Path $dir 'WiiCompiled.exe') -WorkingDirectory $dir -WindowStyle $(if ($human) { 'Normal' } else { 'Hidden' }) -ArgumentList $arguments `
        -RedirectStandardOutput (Join-Path $out "c$slot.stdout.txt") -RedirectStandardError (Join-Path $out "c$slot.stderr.txt") -PassThru
}
$env:MKW100_NETPLAY_RELAY_LAG = $null
$env:MKW100_NETPLAY_RELAY_LOSS = $null
$env:MKW100_NETPLAY_TEST_HANG = $null

$deadline = [DateTime]::Now.AddMinutes($TimeoutMinutes)
foreach ($p in $processes) { $null = $p.Handle }
foreach ($p in $processes) {
    $left = [int][Math]::Max(1, ($deadline - [DateTime]::Now).TotalMilliseconds)
    if (!$p.WaitForExit($left)) {
        $processes | Where-Object { !$_.HasExited } | ForEach-Object { $_.Kill() }
        if ($hub -and !$hub.HasExited) { $hub.Kill() }
        throw "Timed out after $TimeoutMinutes min; logs in $out"
    }
}

if ($hub -and !$hub.HasExited) { $hub.Kill() }
$results = @()
for ($slot = 0; $slot -lt $Clients; ++$slot) {
    $log = [IO.File]::ReadAllText((Join-Path $out "c$slot.stdout.txt")) + "`n" + [IO.File]::ReadAllText((Join-Path $out "c$slot.stderr.txt"))
    $code = $processes[$slot].ExitCode
    # Lag counts differ per client (wall clock); the race itself must not.
    $oracle = @($log -split "`n" | ForEach-Object {
        if ($_ -match '\[race-oracle\] (frame \d+ trajectory [0-9a-f]+)') { "[race-oracle] $($Matches[1])" }
        elseif ($_ -match '\[race-oracle\] (result|racer|finished)') { $_.Trim() }
        elseif ($_ -match '\[netplay-probe\]') { $_.Trim() }
    })
    $netplay = @($log -split "`n" | Where-Object { $_ -match '\[netplay\]' } | ForEach-Object { $_.Trim() })
    Set-Content -LiteralPath (Join-Path $out "c$slot.oracle.txt") -Value $oracle
    Write-Host "client $slot exit $code, $($oracle.Count) oracle lines"
    $netplay | Select-Object -Last 3 | ForEach-Object { Write-Host "  $_" }
    if ($slot -eq 0 -and $Relay) {
        $log -split "`n" | Where-Object { $_ -match '\[netplay-relay\] (in |race frame|DESYNC|refused)' } | Select-Object -Last 4 |
            ForEach-Object { Write-Host "  $($_.Trim())" }
    }
    if ($code -ne 0 -or $log -match 'unmapped|\[race-oracle\] FAIL') { throw "Client $slot failed (exit $code); logs in $out" }
    if ($log -match 'timed out at race frame') { throw "Client $slot lost a peer; logs in $out" }
    if ($log -match '\] DESYNC') { throw "Client $slot reported a desync at run time; logs in $out" }
    $results += ,$oracle
}
$reference = $results[0] -join "`n"
if (!($results[0] | Where-Object { $_ -match '\] result' })) { throw "No race result on client 0; logs in $out" }
for ($slot = 1; $slot -lt $Clients; ++$slot) {
    if (($results[$slot] -join "`n") -ne $reference) {
        throw "DESYNC: client $slot's race differs from client 0 (compare $out\c0.oracle.txt and c$slot.oracle.txt)"
    }
}
Write-Host "SAME RACE on all $Clients clients:"
$results[0] | Where-Object { $_ -match '\] (result|finished)' } | ForEach-Object { Write-Host "  $_" }
