[CmdletBinding()]
param(
    # A play folder (play, play-rr, ...); without it the script asks when there is more than one.
    [string]$Stage,
    [switch]$Yes
)
# Swaps the game in a play folder with the version that was there before the last installation. Start it
# again to swap back. Settings and saves stay as they are; <play folder>\backups has the copies the
# updater made. The source in this folder doesn't change, so the next Install-MKW100.cmd builds the new
# version again.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
. (Join-Path $PSScriptRoot 'stage-files.ps1')

$stages = @(Get-PlayStages $Repo | Where-Object { @(Get-ChildItem -LiteralPath (Join-Path $_ 'previous') -Filter '*.exe' -File -ErrorAction SilentlyContinue).Count -gt 0 })
if ($Stage) { $stages = @($stages | Where-Object { (Split-Path -Leaf $_) -ieq (Split-Path -Leaf $Stage) }) }
if ($stages.Count -eq 0) { Write-Host 'There is no earlier version here. One is kept from the next update on.'; exit 1 }
function Show-Version([string]$Folder) { $v = Get-StageVersion $Folder; if ($v) { return $v } else { return 'version unknown' } }
if ($stages.Count -gt 1) {
    for ($i = 0; $i -lt $stages.Count; ++$i) { Write-Host "  $($i + 1)  $(Split-Path -Leaf $stages[$i])" }
    $answer = Read-Host 'Which game? (number, or Enter to stop)'
    if ($answer -notmatch '^\d{1,2}$' -or [int]$answer -lt 1 -or [int]$answer -gt $stages.Count) { exit 0 }
    $stages = @($stages[[int]$answer - 1])
}
$target = $stages[0]
$name = Split-Path -Leaf $target
Write-Host "$name now:    $(Show-Version $target)"
Write-Host "$name before: $(Show-Version (Join-Path $target 'previous'))"
Write-Host 'Save states (F5, F8) only load in the version that made them. Normal saves work in both.'
if (!$Yes -and (Read-Host 'Swap them? [y/N]') -notmatch '^(y|yes)$') { exit 0 }
$running = @(Get-RunningGames @($target))
if ($running.Count -gt 0) { Write-Host "The game is still running ($($running[0].Path)). Close it first."; exit 1 }
Switch-Version $target
Write-Host "$name is now $(Show-Version $target). Start this again to swap back."
