# Goes on with a race that was saved to disk (docs/mkw100/save-states.md), also after a crash.
#
#   Continue-Race.cmd                              the newest one
#   Continue-Race.cmd -File "G:\States\2026-12-25 20-15-00 Toad's Factory 10240 racers.mkwstate"
param([string]$File = '', [string]$Game = '')
$ErrorActionPreference = 'Stop'
trap { Write-Host $_.Exception.Message; exit 1 }  # a sentence, not a script error
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path))
if (!$Game) { $Game = Join-Path $repo 'play\WiiCompiled.exe' }
if (!(Test-Path -LiteralPath $Game)) { Write-Host "The game is not there: $Game`nRun Install-MKW100.cmd first."; exit 1 }
$option = '--continue-race'
if ($File) {
    if (!(Test-Path -LiteralPath $File)) { Write-Host "The saved race is not there: $File"; exit 1 }
    $option = "`"--continue-race=$((Resolve-Path -LiteralPath $File).ProviderPath)`""
}
[void](Start-Process $Game -WorkingDirectory (Split-Path -Parent (Resolve-Path -LiteralPath $Game)) -ArgumentList $option)
