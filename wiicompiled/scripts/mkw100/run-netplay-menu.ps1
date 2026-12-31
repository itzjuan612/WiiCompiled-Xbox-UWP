# mkw100 netplay test of the in-game room, the way players use it: every game starts in its main menu
# (--boot-menu, headless), one hosts a room and the others join it (--netplay-auto-*, the panel's own
# actions), the host starts -Races races, each race starts from the main menu, its results pages time
# out or get tapped through, and everyone comes back to the room for the next one. Then it checks that
# every game saw the same races: the race oracle's result lines of each race must match.
#
# Each game gets its own portable stage (hard links to the exe and DLLs, a copy of the stage's save,
# which needs a license 0) under build-logs/netplay/<Name>/g<n>.
#
#   .\scripts\mkw100\run-netplay-menu.ps1 -Name roomtest-a
#   .\scripts\mkw100\run-netplay-menu.ps1 -Name roomtest-b -Games 3 -Races 3 -Players 24
#
# It refuses to start while any game is running (the user may be playing).
param(
    [Parameter(Mandatory)][string]$Name,
    [ValidateRange(2, 4)][int]$Games = 2,
    [ValidateRange(1, 20)][int]$Races = 2,
    [ValidateRange(2, 255)][int]$Players = 12,
    [string]$Course = '0x08',
    [ValidateRange(1, 60)][int]$Delay = 3,
    [int]$Port = 7300,
    [ValidateRange(0, 99)][int]$Laps = 1,
    [string]$Exe = '',
    [string]$Stage = '',
    [int]$TimeoutMinutes = 20,
    # Each game holds accelerate in the countdown in its own pattern (MKW100_NETPLAY_COUNTDOWN_INPUT).
    [switch]$CountdownInput,
    [switch]$RaceOnly
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$root = Split-Path $repo -Parent
if (!$Exe) { $Exe = Join-Path $repo 'native-build-win/WiiCompiled.exe' }
if (!$Stage) { $Stage = Join-Path $root 'MKW100-094/play-094' }
$configPath = Join-Path $Stage 'UserData/Config.toml'
foreach ($path in @($Exe, $Stage, $configPath)) {
    if (!(Test-Path -LiteralPath $path)) { throw "Missing: $path" }
}
if ($Players -lt $Games) { throw '-Players must be at least -Games' }
$busy = Get-Process | Where-Object { $_.ProcessName -match '^(WiiCompiled|RetroRewind|ItemFever|SplitScreen8|MKW100(?!-server))' }
if ($busy) { throw ('A game is running (' + (($busy | ForEach-Object ProcessName) -join ', ') + '); not starting a test.') }

function Set-LocalVs([string]$Text, [string]$Key, [string]$Value) {
    if ($Text -match "(?m)^$Key\s*=") { return [regex]::Replace($Text, "(?m)^$Key\s*=.*$", "$Key = $Value") }
    return [regex]::Replace($Text, '(?m)^\[local_vs\]\s*$', "[local_vs]`n$Key = $Value")
}

$configText = [IO.File]::ReadAllText($configPath)
$save = if ($configText -match '(?m)^nand_root\s*=\s*"([^"]+)"') { $Matches[1] } else { Join-Path $Stage 'UserData/NAND' }
if (!(Test-Path -LiteralPath $save)) { throw "Missing the stage's save: $save" }
$out = Join-Path $repo "build-logs/netplay/$Name"
if (Test-Path $out) { throw "Use a new -Name; $out exists" }
New-Item -ItemType Directory -Force $out | Out-Null

$env:MKW100_NETPLAY_COUNTDOWN_INPUT = if ($CountdownInput) { '1' } else { $null }
$env:MKW100_NETPLAY_RACE_ONLY = if ($RaceOnly) { '1' } else { $null }
$env:MKW100_TEST_HEARTBEAT = '1200'  # the race stage every 1200 updates: a stuck race shows where
$processes = @()
for ($n = 0; $n -lt $Games; ++$n) {
    $dir = Join-Path $out "g$n"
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
    $cache = Join-Path $Stage 'UserData/Cache'
    if (Test-Path $cache) { Copy-Item -LiteralPath $cache -Destination (Join-Path $dir 'UserData/Cache') -Recurse }
    $nand = Join-Path $dir 'UserData/NAND'
    Copy-Item -LiteralPath $save -Destination $nand -Recurse
    $text = [regex]::Replace($configText, '(?m)^nand_root\s*=.*$', ('nand_root = "' + $nand.Replace('\', '/') + '"'))
    if ($Laps -gt 0) { $text = Set-LocalVs $text 'laps' "$Laps" }
    $text = Set-LocalVs $text 'half_pictures_from' '13'
    [IO.File]::WriteAllText((Join-Path $dir 'UserData/Config.toml'), $text, [Text.UTF8Encoding]::new($false))

    $arguments = @('--race-auto', '--headless', '--lockstep', '--boot-menu', "--netplay-name=game$n", "--netplay-auto-races=$Races")
    if ($n -eq 0) {
        $arguments += @("--netplay-auto-host=$Port", "--netplay-auto-start=$Games", "--netplay-auto-race=${Course}:$Players", "--netplay-delay=$Delay")
    } else {
        $arguments += "--netplay-auto-join=127.0.0.1:$Port"
    }
    Set-Content -LiteralPath (Join-Path $out "g$n.args.txt") -Value ($arguments -join ' ')
    $processes += Start-Process (Join-Path $dir 'WiiCompiled.exe') -WorkingDirectory $dir -WindowStyle Hidden -ArgumentList $arguments `
        -RedirectStandardOutput (Join-Path $out "g$n.stdout.txt") -RedirectStandardError (Join-Path $out "g$n.stderr.txt") -PassThru
}
$env:MKW100_NETPLAY_COUNTDOWN_INPUT = $null
$env:MKW100_NETPLAY_RACE_ONLY = $null
$env:MKW100_TEST_HEARTBEAT = $null

$deadline = [DateTime]::Now.AddMinutes($TimeoutMinutes)
foreach ($p in $processes) { $null = $p.Handle }
foreach ($p in $processes) {
    $left = [int][Math]::Max(1, ($deadline - [DateTime]::Now).TotalMilliseconds)
    if (!$p.WaitForExit($left)) {
        $processes | Where-Object { !$_.HasExited } | ForEach-Object { $_.Kill() }
        throw "Timed out after $TimeoutMinutes min; logs in $out"
    }
}

$results = @()
$failed = @()
for ($n = 0; $n -lt $Games; ++$n) {
    $log = [IO.File]::ReadAllText((Join-Path $out "g$n.stdout.txt")) + "`n" + [IO.File]::ReadAllText((Join-Path $out "g$n.stderr.txt"))
    $code = $processes[$n].ExitCode
    $oracle = @($log -split "`n" | ForEach-Object {
        if ($_ -match '\[race-oracle\] (frame \d+ trajectory [0-9a-f]+)') { "[race-oracle] $($Matches[1])" }
        elseif ($_ -match '\[race-oracle\] (result|racer|finished)') { $_.Trim() }
    })
    Set-Content -LiteralPath (Join-Path $out "g$n.oracle.txt") -Value $oracle
    $raced = @($oracle | Where-Object { $_ -match '\] result' }).Count
    Write-Host "game $n exit $code, $raced race(s)"
    $log -split "`n" | Where-Object { $_ -match '\[netplay\] (auto|race \d+|race frame \d+: (every|30 s|5:00))' } | Select-Object -Last 8 |
        ForEach-Object { Write-Host "  $($_.Trim())" }
    if ($code -ne 0 -or $log -match 'unmapped|\[race-oracle\] FAIL') { $failed += "game $n failed (exit $code)" }
    if ($log -match '\] DESYNC') { $failed += "game $n reported a desync at run time" }
    if ($raced -ne $Races) { $failed += "game $n raced $raced of $Races races" }
    $results += ,$oracle
}
$reference = $results[0] -join "`n"
for ($n = 1; $n -lt $Games; ++$n) {
    if (($results[$n] -join "`n") -ne $reference) { $failed += "game $n's races differ from game 0's (compare g0.oracle.txt and g$n.oracle.txt)" }
}
if ($failed) { throw (($failed -join '; ') + "; logs in $out") }
Write-Host "SAME RACES on all $Games games ($Races races, each started from the main menu):"
$results[0] | Where-Object { $_ -match '\] result' } | ForEach-Object { Write-Host "  $_" }
