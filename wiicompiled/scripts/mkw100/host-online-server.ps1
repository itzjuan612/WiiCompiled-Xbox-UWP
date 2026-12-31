# Runs MKW100's online server (runtime/netplay-server) on this PC, so players on other PCs meet in the
# game's own online pages (Nintendo WFC -> Worldwide / Regional). Host-OnlineServer.cmd starts it;
# docs/mkw100/netplay-server.md ("Hosting on your own PC") explains the router and firewall steps.
# Builds the server first when it is missing or older than its sources (with the WiiCompiled
# toolkit that Install-MKW100.cmd remembers), then runs it in this window: close it to stop.
param(
    [int]$Port = 7200,
    [string]$Rooms = '7110-7125',
    # Drop a player whose game alone holds a race under PERCENT of full speed for SECONDS, e.g. '50:30'.
    # Lockstep runs every racer at the slowest game's speed. '0' (the default): off.
    [string]$SlowKick = '0',
    # The most race frames a race's input delay is raised to for players far from the server (their
    # round trips, measured in the room). 0: always the host game's own delay (4).
    [ValidateRange(0, 60)][int]$MaxDelay = 12,
    # Newcomers wait for the next race instead of watching the one that runs.
    [switch]$NoWatching,
    [string]$InstallRoot
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$exe = Join-Path $Repo 'build-server\mkw100-server.exe'

$running = @(Get-Process mkw100-server -ErrorAction SilentlyContinue)
if ($running.Count -gt 0) {
    Write-Host "An MKW100 server is already running (process $(($running | ForEach-Object Id) -join ', '))."
    Write-Host 'Close its window, or end it in Task Manager, then start this again.'
    exit 1
}

# ---- build ----
$sources = @(
    'runtime\netplay-server\main.cpp', 'runtime\netplay-server\include\runtime_log.h',
    'runtime\src\hle\netplay_lobby.cpp', 'runtime\src\hle\netplay_lobby.h',
    'runtime\src\hle\netplay_relay.cpp', 'runtime\src\hle\netplay_relay.h', 'runtime\src\hle\netplay_protocol.h'
) | ForEach-Object { Join-Path $Repo $_ }
$newest = ($sources | ForEach-Object { (Get-Item -LiteralPath $_).LastWriteTimeUtc } | Measure-Object -Maximum).Maximum
if (!(Test-Path -LiteralPath $exe) -or (Get-Item -LiteralPath $exe).LastWriteTimeUtc -lt $newest) {
    if (!$InstallRoot) {
        $options = Join-Path $Repo 'install-options.json'
        if (Test-Path -LiteralPath $options) { $InstallRoot = (Get-Content -LiteralPath $options -Raw | ConvertFrom-Json).InstallRoot }
    }
    if (!$InstallRoot) { throw 'Run Install-MKW100.cmd first (or pass -InstallRoot, the WiiCompiled installation folder).' }
    $cxx = Join-Path $InstallRoot 'Toolkit\llvm-mingw\bin\x86_64-w64-mingw32-clang++.exe'
    if (!(Test-Path -LiteralPath $cxx)) { throw "The WiiCompiled toolkit's compiler is missing: $cxx" }
    Write-Host 'Building the online server...'
    New-Item -ItemType Directory -Force (Split-Path $exe) | Out-Null
    $hle = Join-Path $Repo 'runtime\src\hle'
    $server = Join-Path $Repo 'runtime\netplay-server'
    & $cxx -std=c++17 -O2 "-I$server\include" "-I$hle" "$server\main.cpp" "$hle\netplay_lobby.cpp" "$hle\netplay_relay.cpp" -o $exe -static -lws2_32
    if ($LASTEXITCODE -ne 0) { throw 'The online server did not build.' }
}

# ---- what to tell the players ----
$lan = @(Get-NetIPConfiguration -ErrorAction SilentlyContinue |
    Where-Object { $_.IPv4DefaultGateway -and $_.NetAdapter.Status -eq 'Up' } |
    ForEach-Object { $_.IPv4Address.IPAddress })
$lanText = if ($lan.Count -gt 0) { $lan -join ', ' } else { "(this PC's address on your network)" }
$allowed = @(Get-NetFirewallApplicationFilter -Program $exe -ErrorAction SilentlyContinue |
    Get-NetFirewallRule -ErrorAction SilentlyContinue |
    Where-Object { $_.Enabled -eq 'True' -and $_.Direction -eq 'Inbound' -and $_.Action -eq 'Allow' })
$logs = Join-Path $Repo 'build-server\logs'
New-Item -ItemType Directory -Force $logs | Out-Null
$log = Join-Path $logs ('server-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.txt')

Write-Host ''
Write-Host 'MKW100 online server' -ForegroundColor Cyan
Write-Host "  Lobby: UDP $Port    race rooms: UDP $Rooms (one per group playing)"
Write-Host "  This PC on your network: $lanText"
Write-Host ''
Write-Host 'Players on other networks need, once:'
Write-Host "  1. Your router forwards UDP $Port and UDP $Rooms to $lanText"
Write-Host '     (router settings: port forwarding / virtual server).'
if ($allowed.Count -eq 0) {
    Write-Host '  2. Windows lets the server in: when Windows asks about mkw100-server, allow it. If it does'
    Write-Host '     not ask, run this once in PowerShell as administrator:'
    Write-Host "     New-NetFirewallRule -DisplayName 'MKW100 online server' -Direction Inbound -Protocol UDP -LocalPort $Port,'$Rooms' -Action Allow -Program '$exe'" -ForegroundColor Yellow
} else {
    Write-Host '  2. Windows lets the server in (a firewall rule allows it).'
}
Write-Host '  3. Your public address: on your router''s status page, or search "what is my IP" in a browser.'
Write-Host '     If it differs from the router''s own internet address, your provider shares addresses'
Write-Host '     (CGNAT) and forwarding cannot work: use Tailscale instead (players use your 100.x address).'
Write-Host ''
Write-Host 'Then every player, you included, starts Play-Online.cmd:'
Write-Host '  - on this PC: 127.0.0.1'
Write-Host '  - everyone else: your public (or Tailscale) address'
Write-Host '  - in the game: Nintendo WFC, then Worldwide. Everyone needs the same MKW100 version.'
Write-Host ''
if ($SlowKick -and $SlowKick -ne '0') {
    $parts = $SlowKick -split ':'
    Write-Host "Slow players: one whose game alone holds a race under $($parts[0])% speed for $(if ($parts.Count -gt 1) { $parts[1] } else { 30 }) s is dropped."
} else {
    Write-Host 'Slow players: never dropped (-SlowKick 50:30 drops one holding a race under 50% for 30 s).'
}
if ($MaxDelay -gt 0) {
    Write-Host "Input delay: raised for far-away players, up to $MaxDelay race frames ($([int]($MaxDelay * 1000 / 60)) ms; -MaxDelay changes it)."
} else {
    Write-Host 'Input delay: always 4 race frames (-MaxDelay 0).'
}
if ($NoWatching) {
    Write-Host 'Newcomers: wait for the next race (-NoWatching).'
} else {
    Write-Host 'Newcomers: watch the race that runs, then join the next (-NoWatching: they wait instead).'
}
Write-Host "Log: $log"
Write-Host 'Close this window to stop the server.' -ForegroundColor Cyan
Write-Host ''
$serverArgs = @('--port', $Port, '--rooms', $Rooms, '--log', $log, '--friends', (Join-Path (Split-Path $log -Parent) 'mkw100-friends.txt'))
if ($SlowKick -and $SlowKick -ne '0') { $serverArgs += @('--slow-kick', $SlowKick) }
$serverArgs += @('--max-delay', $MaxDelay)
if ($NoWatching) { $serverArgs += '--no-watching' }
& $exe @serverArgs
exit $LASTEXITCODE
