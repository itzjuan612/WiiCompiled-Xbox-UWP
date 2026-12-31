[CmdletBinding()]
param(
    # Only say whether there is a newer version; change nothing.
    [switch]$CheckOnly,
    # Don't ask before updating.
    [switch]$Yes,
    # Get the new source but don't build it (Install-MKW100.cmd does that later).
    [switch]$NoBuild,
    # Passed on to Install-MKW100.ps1: how many things to compile at the same time (0: its default).
    [ValidateRange(0,16)][int]$Jobs = 0
)
# Gets the newest MKW100 (the main branch on GitHub), then builds and installs it with the choices made
# before. It asks first. Settings and saves are copied to <play folder>\backups, and the game that was
# there stays as <play folder>\previous (Previous-Version.cmd). Folders on the old racers-10k branch move
# to main, which has everything racers-10k had. A folder on a beta (branch 1.2.0-beta) gets the newest beta,
# and moves to main once main has that version or a newer one. It never throws away changes: a folder with changed files
# or commits of its own is left alone, with the reason.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Repo = $PSScriptRoot
. (Join-Path $Repo 'scripts\mkw100\stage-files.ps1')

function Stop-Update([string]$Text) {
    Write-Host ''
    Write-Host $Text -ForegroundColor Yellow
    exit 1
}

$gitTool = Get-Command git.exe -ErrorAction SilentlyContinue
if (!$gitTool) { Stop-Update 'git.exe is needed for updates. Install it (winget install Git.Git), open a new window and try again.' }

# git's text and whether it worked. git writes progress to stderr, which must not stop this script.
$script:gitOk = $false
function Invoke-Git([string[]]$Arguments, [switch]$Show) {
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        if ($Show) {
            & $gitTool.Source -C $Repo @Arguments 2>&1 | ForEach-Object { Write-Host "  $_" }
            $script:gitOk = $LASTEXITCODE -eq 0
            return
        }
        $text = (& $gitTool.Source -C $Repo @Arguments 2>$null | Out-String).Trim()
        $script:gitOk = $LASTEXITCODE -eq 0
        return $text
    } finally { $ErrorActionPreference = $saved }
}
function Test-Ancestor([string]$Old, [string]$New) {
    Invoke-Git @('merge-base', '--is-ancestor', $Old, $New) | Out-Null
    return $script:gitOk
}
function Get-VersionName([string]$Commit) { return Invoke-Git @('log', '-1', '--abbrev=7', '--format=%cs-%h', $Commit) }
# As F10 has it: the number in that commit's VERSION.txt in front (1.2.0+2026-12-30-1a2b3c4). Older ones have none.
function Get-FullVersion([string]$Commit) {
    $number = Invoke-Git @('show', "${Commit}:VERSION.txt")
    $name = Get-VersionName $Commit
    if ($number -match '^\d+\.\d+\.\d+(-beta\d+)?$') { return "$number+$name" }
    return $name
}

# --- can this folder be updated at all? -------------------------------------------------------------

$top = Invoke-Git @('rev-parse', '--show-toplevel')
if (!$gitOk -or !$top -or [IO.Path]::GetFullPath($top).TrimEnd('\') -ine [IO.Path]::GetFullPath($Repo).TrimEnd('\')) {
    Stop-Update ("This folder was not made with git (a ZIP download?), so it can't be updated. Nothing was changed.`n" +
        "Get MKW100 once more, in another folder:`n  git clone --recurse-submodules https://github.com/vinichenzo279-wq/mkw100`n" +
        'Install it there, then copy the folder play\UserData\NAND from here to the same place there to keep your saves.')
}
$branch = Invoke-Git @('symbolic-ref', '--short', '-q', 'HEAD')
# A beta's branch is its version and -beta.
$beta = if ($branch -match '^(\d+\.\d+\.\d+)-beta$') { $Matches[1] } else { '' }
if ($branch -notin @('main', 'racers-10k') -and !$beta) {
    Stop-Update "This folder is on $(if ($branch) { "the branch '$branch'" } else { 'no branch' }). Only main, racers-10k and betas are updated. Nothing was changed."
}
$changed = Invoke-Git @('status', '--porcelain', '--untracked-files=no', '--ignore-submodules=all')
if (!$gitOk) { Stop-Update "git can't read this folder. Nothing was changed." }
if ($changed) {
    Stop-Update "These files of MKW100 were changed by hand, so nothing was updated. Undo the changes, then try again:`n$changed"
}

Write-Host 'Looking for a newer version...'
Invoke-Git @('fetch', '--no-tags', 'origin', '+refs/heads/main:refs/remotes/origin/main') -Show
if (!$gitOk) { Stop-Update 'GitHub could not be reached. Nothing was changed. Check that you are online, then try again.' }

# Commits of one's own would be left behind: stop. racers-10k's own commits are on GitHub too.
$new = Invoke-Git @('rev-parse', 'refs/remotes/origin/main')
$old = Invoke-Git @('rev-parse', 'HEAD')
$toMain = $branch -eq 'racers-10k'
if ($beta) {
    # The beta's branch may be gone from GitHub once the version is out: then what was last seen of it counts.
    $betaRef = "refs/remotes/origin/$branch"
    Invoke-Git @('fetch', '--no-tags', 'origin', "+refs/heads/${branch}:$betaRef") | Out-Null
    $betaTip = Invoke-Git @('rev-parse', '--verify', '-q', $betaRef)
    if (!(Test-Ancestor $old $new) -and !($betaTip -and (Test-Ancestor $old $betaTip))) { Stop-Update 'This folder has commits of its own. Nothing was changed.' }
    $onMain = Invoke-Git @('show', "${new}:VERSION.txt")
    $toMain = $onMain -match '^\d+\.\d+\.\d+$' -and [version]$onMain -ge [version]$beta
    if (!$toMain) { $new = if ($betaTip) { $betaTip } else { $old } }
}
if ($toMain) {
    $kept = [bool]$beta -or (Test-Ancestor $old $new)
    if (!$kept) {
        Invoke-Git @('fetch', '--no-tags', 'origin', '+refs/heads/racers-10k:refs/remotes/origin/racers-10k') | Out-Null
        $kept = $gitOk -and (Test-Ancestor $old 'refs/remotes/origin/racers-10k')
    }
    if (!$kept) { Stop-Update 'This folder has commits of its own. Nothing was changed.' }
    Invoke-Git @('rev-parse', '--verify', '-q', 'refs/heads/main') | Out-Null
    $hasMain = $gitOk
    if ($hasMain -and !(Test-Ancestor 'refs/heads/main' $new)) { Stop-Update 'The main branch in this folder has commits of its own. Nothing was changed.' }
} elseif (!$beta -and !(Test-Ancestor $old $new)) {
    Stop-Update 'This folder has commits that are not on GitHub. Nothing was changed.'
}

# --- what is new ------------------------------------------------------------------------------------

$oldName = Get-FullVersion $old
$newName = Get-FullVersion $new
$stages = @(Get-PlayStages $Repo | Where-Object { !(Test-Retired $_) })
$installed = @($stages | ForEach-Object { Get-StageVersion $_ })
$sourceNew = $old -ne $new
# Same source, but the game was not built from it (an update that was cut short, say).
$buildOld = !$sourceNew -and ($stages.Count -eq 0 -or @($installed | Where-Object { $_ -eq $newName }).Count -eq 0)

Write-Host ''
Write-Host "Your version:   $oldName$(if ($branch -ne 'main') { " (branch $branch)" })"
Write-Host "Newest version: $newName"
if (!$sourceNew -and !$buildOld -and $branch -eq 'main') { Write-Host 'You have the newest version.'; exit 0 }
if ($beta -and !$toMain) {
    Write-Host ''
    Write-Host "This folder has the beta of $beta. The finished $beta is not out yet."
    Write-Host 'When it is, start Update-MKW100.cmd here again: it gets the finished version, and your settings and saves stay.'
    if (!$sourceNew -and !$buildOld) { Write-Host 'You have the newest beta.'; exit 0 }
}
if ($beta -and $toMain) {
    Write-Host ''
    Write-Host "The beta of $beta is over: the finished version is out. The update gets it. Your settings and saves stay."
}
if ($branch -eq 'racers-10k') {
    Write-Host ''
    Write-Host 'racers-10k is finished: everything in it is now in main, and only main gets new things.'
    Write-Host 'The update moves this folder to main. Your settings and saves stay.'
}
if ($sourceNew) {
    # The title of each change; for a merge the title of its pull request.
    $log = Invoke-Git @('log', '--first-parent', '--format=%x1e%cs%x1f%s%x1f%b', "$old..$new")
    $entries = @($log -split [string][char]0x1E | Where-Object { $_.Trim() })
    Write-Host ''
    Write-Host "What is new ($($entries.Count)):"
    foreach ($entry in ($entries | Select-Object -First 25)) {
        $parts = $entry -split [string][char]0x1F
        $title = $parts[1]
        if ($title -like 'Merge pull request *' -and $parts.Count -gt 2) {
            $first = @($parts[2] -split "`n" | Where-Object { $_.Trim() })
            if ($first.Count -gt 0) { $title = $first[0].Trim() }
        }
        Write-Host ("  {0}  {1}" -f $parts[0].Trim(), ($title -replace '[\x00-\x1f\x7f-\x9f]', ''))
    }
    if ($entries.Count -gt 25) { Write-Host "  ... and $($entries.Count - 25) more" }
} elseif ($buildOld) {
    Write-Host 'The newest source is here, but the game in the play folder was not built from it.'
}
$races = @($stages | Where-Object { @(Get-ChildItem -LiteralPath (Join-Path $_ 'UserData\SaveStates') -Filter '*.mkwstate' -File -ErrorAction SilentlyContinue).Count -gt 0 })
if ($races.Count -gt 0) {
    Write-Host ''
    Write-Host 'You have a race saved to disk (F6). Only the version that saved it can go on with it: finish it before you update.' -ForegroundColor Yellow
}
if ($CheckOnly) { exit 0 }

if (!$Yes) {
    Write-Host ''
    Write-Host 'The update builds the game again on this PC. A big one takes as long as the first installation.'
    if ((Read-Host 'Update now? [y/N]') -notmatch '^(y|yes)$') { Write-Host 'Nothing was changed.'; exit 0 }
}

$running = @(Get-RunningGames $stages)
if ($running.Count -gt 0) { Stop-Update "The game is still running ($($running[0].Path)). Close it, then try again. Nothing was changed." }

# --- save, then update ------------------------------------------------------------------------------

foreach ($stage in $stages) {
    $copy = Backup-Stage $stage
    if ($copy) { Write-Host "Settings and saves copied to $copy" }
}

if ($toMain) {
    # git refuses by itself when a file of yours is in the way; then nothing has changed.
    if ($hasMain) { Invoke-Git @('switch', 'main') -Show }
    else { Invoke-Git @('switch', '--no-track', '-c', 'main', 'refs/remotes/origin/main') -Show }
    if (!$gitOk) { Stop-Update 'Moving to main did not work; the reason is above. The game you have still works.' }
    # So that a plain "git pull" works on main too, also in a clone made of one branch only.
    Invoke-Git @('config', 'branch.main.remote', 'origin') | Out-Null
    Invoke-Git @('config', 'branch.main.merge', 'refs/heads/main') | Out-Null
}
if ((Invoke-Git @('rev-parse', 'HEAD')) -ne $new) {
    Invoke-Git @('merge', '--ff-only', $new) -Show
    if (!$gitOk) { Stop-Update 'Getting the new version did not work; the reason is above. The game you have still works.' }
}
Invoke-Git @('submodule', 'update', '--init') -Show
if (!$gitOk) { Stop-Update 'The graphics library could not be downloaded. The game you have still works. Start Update-MKW100.cmd again later.' }
if ($NoBuild) { Write-Host 'The new source is here. Run Install-MKW100.cmd to build it.'; exit 0 }

# The new version's installer, in its own process: this script is still the old one.
$arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Repo 'Install-MKW100.ps1'))
if ($Jobs -gt 0) { $arguments += @('-Jobs', "$Jobs") }
$ErrorActionPreference = 'Continue'
& (Join-Path $PSHOME 'powershell.exe') @arguments
$status = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
if ($status -ne 0) {
    $broken = @($stages | Where-Object { !(Test-Path -LiteralPath (Join-Path $_ 'version.txt')) -and (Test-Path -Path (Join-Path $_ 'previous\*.exe')) })
    if ($broken.Count -gt 0) {
        Stop-Update "The new game was built but not copied completely. Run Install-MKW100.cmd again, or Previous-Version.cmd for the version you had. Your saves are untouched."
    }
    Stop-Update 'The new version could not be built; the reason is above. The game you have still works, and so do your saves. Start Update-MKW100.cmd again to retry.'
}
Write-Host ''
Write-Host "Updated to $newName. Previous-Version.cmd brings back the version you had." -ForegroundColor Green
