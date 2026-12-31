# Starts MKW100 with the game's own online pages (Nintendo WFC -> Worldwide / Regional), finding
# players through an online server: Host-OnlineServer.cmd on the host's PC, or one on a cloud server
# (docs/mkw100/netplay-server.md). Play-Online.cmd starts it. It asks for the server's address once
# and remembers it (in the stage's UserData\online-server.txt); press Enter to keep it next time.
# Each run's log goes to the stage's UserData\logs (online-<time>.stderr.txt: what the online code
# did; .stdout.txt: race results). The newest 20 runs stay; send the one of a test that went wrong.
param(
    [string]$Server,       # HOST or HOST:PORT (default port 7200); asks when left out
    [string]$Stage = 'play'
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$stageDir = Join-Path $Repo $Stage
$game = Join-Path $stageDir 'WiiCompiled.exe'
if (!(Test-Path -LiteralPath $game)) {
    Write-Host 'Run Install-MKW100.cmd first.'
    exit 1
}
$saved = Join-Path $stageDir 'UserData\online-server.txt'
$last = ''
if (Test-Path -LiteralPath $saved) { $last = ([string](Get-Content -LiteralPath $saved -TotalCount 1)).Trim() }
if (!$Server) {
    Write-Host 'The online server: the host''s address (127.0.0.1 on the PC that runs Host-OnlineServer.cmd).'
    $prompt = if ($last) { "Server address [Enter: $last]" } else { 'Server address' }
    $Server = Read-Host $prompt
    if (!$Server) { $Server = $last }
}
$Server = $Server.Trim()
if (!$Server) {
    Write-Host 'No server address given.'
    exit 1
}
if ($Server -notmatch ':\d+$') { $Server += ':7200' }
New-Item -ItemType Directory -Force (Split-Path $saved) | Out-Null
Set-Content -LiteralPath $saved -Value $Server -Encoding ascii

$env:MKW100_NETPLAY_WFC = '1'          # the WFC button leads to the game's online pages
$env:MKW100_NETPLAY_LOBBY = $Server    # where those pages find other players
$logs = Join-Path $stageDir 'UserData\logs'
New-Item -ItemType Directory -Force $logs | Out-Null
# Older runs' logs past the newest 20 go (only this script's own online-*.txt files).
$runs = @(Get-ChildItem -LiteralPath $logs -Filter 'online-*.stderr.txt' | Sort-Object LastWriteTime -Descending)
foreach ($old in ($runs | Select-Object -Skip 19)) {
    $base = $old.FullName -replace '\.stderr\.txt$', ''
    Remove-Item -LiteralPath $old.FullName, "$base.stdout.txt" -ErrorAction SilentlyContinue
}
$log = Join-Path $logs ('online-' + (Get-Date -Format 'yyyy-MM-dd_HH-mm-ss'))
Start-Process -FilePath $game -WorkingDirectory $stageDir `
    -RedirectStandardError "$log.stderr.txt" -RedirectStandardOutput "$log.stdout.txt"
Write-Host "MKW100 started. In the main menu: Nintendo WFC, then Worldwide (server $Server)."
Write-Host "This run's log: $log.stderr.txt"
