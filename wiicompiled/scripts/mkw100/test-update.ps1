# Tests Update-MKW100.ps1 and previous-version.ps1 with made-up repositories in a new, empty folder:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\mkw100\test-update.ps1 -Work G:\tmp\update-test
# No game, no build, no network. The folder must not exist yet; delete it afterwards.
param([Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Source = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if (Test-Path -LiteralPath $Work) { throw "Choose a folder that does not exist yet: $Work" }
New-Item -ItemType Directory $Work | Out-Null
$script:failed = 0
function Check([bool]$Good, [string]$What) {
    if ($Good) { Write-Host "ok    $What" } else { Write-Host "FAIL  $What" -ForegroundColor Red; $script:failed++ }
}
function Git-In([string]$Folder, [string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    $text = & git -C $Folder -c user.name=test -c user.email=test@example.invalid -c commit.gpgsign=false @Arguments 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "git $($Arguments -join ' '): $text" }
    return $text.Trim()
}
function Put([string]$Path, [string]$Text) {
    New-Item -ItemType Directory -Force (Split-Path -Parent $Path) | Out-Null
    [IO.File]::WriteAllText($Path, $Text)
}
function Run([string]$Script, [string[]]$Arguments = @()) {
    $ErrorActionPreference = 'Continue'
    $script:text = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $Script @Arguments 2>&1 | Out-String
    $script:status = $LASTEXITCODE
}

# The remote: racers-10k is contained in main, as on GitHub. The installer is a stand-in that stages a
# made-up exe with the real functions.
$seed = Join-Path $Work 'seed'
$remote = Join-Path $Work 'remote.git'
New-Item -ItemType Directory $seed | Out-Null
Git-In $seed @('init', '-q', '-b', 'main') | Out-Null
foreach ($file in @('Update-MKW100.ps1', 'scripts\mkw100\stage-files.ps1', 'scripts\mkw100\previous-version.ps1')) {
    New-Item -ItemType Directory -Force (Split-Path -Parent (Join-Path $seed $file)) | Out-Null
    Copy-Item -LiteralPath (Join-Path $Source $file) -Destination (Join-Path $seed $file)
}
Put (Join-Path $seed '.gitignore') "/play/`n/play-*/`n/fail`n"
Put (Join-Path $seed 'Install-MKW100.ps1') @'
param([int]$Jobs = 0)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'scripts\mkw100\stage-files.ps1')
if (Test-Path (Join-Path $PSScriptRoot 'fail')) { throw 'build failed on purpose' }
$play = Join-Path $PSScriptRoot 'play'
$new = Join-Path $PSScriptRoot '..\new.exe'
[IO.File]::WriteAllText($new, [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'game.txt')))
New-Item -ItemType Directory -Force $play | Out-Null
Save-PreviousVersion $play 'WiiCompiled.exe' $new
Copy-Item $new (Join-Path $play 'WiiCompiled.exe') -Force
Copy-Item (Join-Path $PSScriptRoot 'game.txt') (Join-Path $play 'initial_pipeline_cache.db') -Force
[IO.File]::WriteAllText((Join-Path $play 'portable.txt'), '')
# As Build-MKW100.ps1 names it.
$number = Join-Path $PSScriptRoot 'VERSION.txt'
$number = if (Test-Path $number) { [IO.File]::ReadAllText($number).Trim() + '+' } else { '' }
[IO.File]::WriteAllText((Join-Path $play 'version.txt'), $number + (& git -C $PSScriptRoot log -1 --abbrev=7 --format=%cs-%h))
Get-RetiredNotes $PSScriptRoot | ForEach-Object { Write-Host $_ }
'@
Put (Join-Path $seed 'game.txt') 'one'
Git-In $seed @('add', '-A') | Out-Null
Git-In $seed @('commit', '-q', '-m', 'one') | Out-Null
Git-In $seed @('branch', 'racers-10k') | Out-Null
Git-In $Work @('clone', '-q', '--bare', $seed, $remote) | Out-Null
Git-In $seed @('remote', 'add', 'origin', $remote) | Out-Null
$url = $remote

$player = Join-Path $Work 'player with space'
Git-In $Work @('clone', '-q', '-b', 'racers-10k', '--single-branch', $url, $player) | Out-Null
$update = Join-Path $player 'Update-MKW100.ps1'
$play = Join-Path $player 'play'
# What an old installation looks like: no version.txt.
Put (Join-Path $play 'WiiCompiled.exe') 'zero'
Put (Join-Path $play 'portable.txt') ''
Put (Join-Path $play 'old.dll') 'dll'
Put (Join-Path $play 'initial_pipeline_cache.db') 'zero'
Put (Join-Path $play 'UserData\Config.toml') "[paths]`nnand_root = `"$($play.Replace('\','/'))/UserData/NAND`"`n"
Put (Join-Path $play 'UserData\NAND\title\rksys.dat') 'save'
Put (Join-Path $play 'riivolution\save\rr.dat') 'rrsave'
Put (Join-Path $play 'UserData\SaveStates\race.mkwstate') 'race'
# A game MKW100 no longer builds, with its own save and a link to the player's download.
$retired = Join-Path $player 'play-ikw'
$download = Join-Path $Work 'download'
Put (Join-Path $download 'track.szs') 'track'
Put (Join-Path $retired 'OldMod.exe') 'mod'
Put (Join-Path $retired 'portable.txt') ''
Put (Join-Path $retired 'UserData\NAND\title\rksys.dat') 'modsave'
New-Item -ItemType Directory (Join-Path $retired 'pack') | Out-Null
New-Item -ItemType Junction -Path (Join-Path $retired 'pack\Tracks') -Target $download | Out-Null
function Get-Sums([string]$Folder) { return (@(Get-ChildItem -LiteralPath $Folder -Recurse -File | Sort-Object FullName | ForEach-Object { $_.FullName + (Get-FileHash -LiteralPath $_.FullName).Hash + $_.LastWriteTimeUtc.Ticks }) -join ';') }
$retiredBefore = Get-Sums $retired

Put (Join-Path $seed 'game.txt') 'two'
Put (Join-Path $seed 'VERSION.txt') "1.2.0`n"
Git-In $seed @('add', 'VERSION.txt') | Out-Null
Git-In $seed @('commit', '-q', '-am', 'Two is better') | Out-Null
Git-In $seed @('push', '-q', 'origin', 'main') | Out-Null

Run $update @('-CheckOnly')
Check ($status -eq 0 -and $text -match 'Two is better' -and $text -match 'racers-10k is finished' -and $text -match 'Newest version: 1\.2\.0\+\d') 'check only: says what is new'
Check ($text -match 'race saved to disk') 'check only: warns about a saved race'
Check ((Git-In $player @('branch', '--show-current')) -eq 'racers-10k' -and !(Test-Path (Join-Path $play 'backups'))) 'check only: changes nothing'

Put (Join-Path $player 'game.txt') 'mine'
Run $update @('-Yes')
Check ($status -eq 1 -and $text -match 'changed by hand' -and [IO.File]::ReadAllText((Join-Path $player 'game.txt')) -eq 'mine') 'changed file: stops and keeps it'
Git-In $player @('checkout', '-q', '--', 'game.txt') | Out-Null

Put (Join-Path $player 'fail') ''
Run $update @('-Yes')
Check ($status -eq 1 -and $text -match 'could not be built' -and [IO.File]::ReadAllText((Join-Path $play 'WiiCompiled.exe')) -eq 'zero') 'failed build: the old game stays'
Remove-Item (Join-Path $player 'fail')
Check ((Git-In $player @('branch', '--show-current')) -eq 'main') 'moved to main'
Run $update @('-Yes')
Check ($status -eq 0 -and [IO.File]::ReadAllText((Join-Path $play 'WiiCompiled.exe')) -eq 'two') 'second try after a failed build works'
Check (($text -replace '\s+', ' ') -match 'The game in play-ikw was not updated' -and $text -match 'OldMod\.exe') 'a game no longer built: one line says so'
Check ([IO.File]::ReadAllText((Join-Path $play 'previous\WiiCompiled.exe')) -eq 'zero' -and (Test-Path (Join-Path $play 'previous\old.dll'))) 'the old version is kept'
$backup = @(Get-ChildItem (Join-Path $play 'backups') -Directory | Sort-Object Name)[-1].FullName
Check ([IO.File]::ReadAllText((Join-Path $backup 'UserData\NAND\title\rksys.dat')) -eq 'save' -and [IO.File]::ReadAllText((Join-Path $backup 'riivolution\save\rr.dat')) -eq 'rrsave' -and (Test-Path (Join-Path $backup 'UserData\Config.toml'))) 'saves and settings are copied'
Check ([IO.File]::ReadAllText((Join-Path $play 'UserData\NAND\title\rksys.dat')) -eq 'save') 'the saves in use are untouched'
Run $update @('-Yes')
Check ($status -eq 0 -and $text -match 'You have the newest version') 'nothing new: says so'

$swap = Join-Path $player 'scripts\mkw100\previous-version.ps1'
Run $swap @('-Yes')
Check ($status -eq 0 -and [IO.File]::ReadAllText((Join-Path $play 'WiiCompiled.exe')) -eq 'zero' -and !(Test-Path (Join-Path $play 'version.txt'))) 'back to the earlier version'
Check ([IO.File]::ReadAllText((Join-Path $play 'initial_pipeline_cache.db')) -eq 'zero') 'and its own shader list'
Run $swap @('-Yes')
Check ($status -eq 0 -and [IO.File]::ReadAllText((Join-Path $play 'WiiCompiled.exe')) -eq 'two' -and (Test-Path (Join-Path $play 'version.txt')) -and [IO.File]::ReadAllText((Join-Path $play 'previous\WiiCompiled.exe')) -eq 'zero') 'and forward again'
Check ([IO.File]::ReadAllText((Join-Path $play 'initial_pipeline_cache.db')) -eq 'two') 'the shader list goes along'

for ($i = 3; $i -le 6; ++$i) {
    Put (Join-Path $seed 'game.txt') "$i"
    Git-In $seed @('commit', '-q', '-am', "Version $i") | Out-Null
    Git-In $seed @('push', '-q', 'origin', 'main') | Out-Null
    Run $update @('-Yes')
    Start-Sleep -Milliseconds 1100
}
Check ($status -eq 0 -and [IO.File]::ReadAllText((Join-Path $play 'WiiCompiled.exe')) -eq '6' -and [IO.File]::ReadAllText((Join-Path $play 'previous\WiiCompiled.exe')) -eq '5') 'several updates on main'
Check (@(Get-ChildItem (Join-Path $play 'backups') -Directory).Count -eq 3) 'three copies of the saves are kept'
Check ((Get-Sums $retired) -eq $retiredBefore -and [IO.File]::ReadAllText((Join-Path $download 'track.szs')) -eq 'track') 'a game no longer built: nothing in its folder changed'

Put (Join-Path $player 'own.txt') 'own'
Git-In $player @('add', 'own.txt') | Out-Null
Git-In $player @('commit', '-q', '-m', 'own') | Out-Null
$head = Git-In $player @('rev-parse', 'HEAD')
Run $update @('-Yes')
Check ($status -eq 1 -and $text -match 'not on GitHub' -and (Git-In $player @('rev-parse', 'HEAD')) -eq $head) 'own commits: stops and keeps them'
Git-In $player @('switch', '-q', '-c', 'mine') | Out-Null
Run $update @('-Yes')
Check ($status -eq 1 -and $text -match "branch 'mine'") 'another branch: stops'

# A beta: branch 1.3.0-beta, two betas, then the finished version on main without the beta's own commits, and the branch gone.
Git-In $seed @('switch', '-q', '-c', '1.3.0-beta') | Out-Null
foreach ($n in 1, 2) {
    Put (Join-Path $seed 'game.txt') "beta$n"
    Put (Join-Path $seed 'VERSION.txt') "1.3.0-beta$n`n"
    Git-In $seed @('commit', '-q', '-am', "Beta $n") | Out-Null
    Git-In $seed @('push', '-q', 'origin', '1.3.0-beta') | Out-Null
    if ($n -eq 1) {
        $betaDir = Join-Path $Work 'beta player'
        Git-In $Work @('clone', '-q', '-b', '1.3.0-beta', $url, $betaDir) | Out-Null
        $betaUpdate = Join-Path $betaDir 'Update-MKW100.ps1'
        $betaPlay = Join-Path $betaDir 'play'
        Run (Join-Path $betaDir 'Install-MKW100.ps1') @()
        Put (Join-Path $betaPlay 'UserData\NAND\title\rksys.dat') 'betasave'
        Run $betaUpdate @('-Yes')
        Check ($status -eq 0 -and $text -match 'You have the newest beta' -and $text -match 'not out yet' -and [IO.File]::ReadAllText((Join-Path $betaPlay 'WiiCompiled.exe')) -eq 'beta1') 'beta, main older: stays, says how to go on'
    }
}
Run $betaUpdate @('-Yes')
Check ($status -eq 0 -and $text -match 'Newest version: 1\.3\.0-beta2\+' -and [IO.File]::ReadAllText((Join-Path $betaPlay 'WiiCompiled.exe')) -eq 'beta2' -and (Git-In $betaDir @('branch', '--show-current')) -eq '1.3.0-beta') 'beta: gets the next beta'
Git-In $seed @('switch', '-q', 'main') | Out-Null
Put (Join-Path $seed 'game.txt') 'final'
Put (Join-Path $seed 'VERSION.txt') "1.3.0`n"
Git-In $seed @('commit', '-q', '-am', 'Finished') | Out-Null
Git-In $seed @('push', '-q', 'origin', 'main') | Out-Null
Git-In $seed @('push', '-q', 'origin', '--delete', '1.3.0-beta') | Out-Null
Run $betaUpdate @('-Yes')
Check ($status -eq 0 -and $text -match 'the finished version is out' -and [IO.File]::ReadAllText((Join-Path $betaPlay 'WiiCompiled.exe')) -eq 'final' -and (Git-In $betaDir @('branch', '--show-current')) -eq 'main') 'beta: goes on to the finished version'
Check ([IO.File]::ReadAllText((Join-Path $betaPlay 'UserData\NAND\title\rksys.dat')) -eq 'betasave') 'beta: the saves are untouched'

# A folder from a ZIP, inside another git folder: must not touch the outer one.
$zip = Join-Path $player 'zip'
New-Item -ItemType Directory (Join-Path $zip 'scripts\mkw100') -Force | Out-Null
Copy-Item $update $zip
Copy-Item (Join-Path $player 'scripts\mkw100\stage-files.ps1') (Join-Path $zip 'scripts\mkw100')
Run (Join-Path $zip 'Update-MKW100.ps1') @('-Yes')
Check ($status -eq 1 -and $text -match 'not made with git') 'ZIP folder: says how to get a real one'

# A folder that another program is using, as a virus scanner or OneDrive does with new files.
. (Join-Path $Source 'scripts\mkw100\stage-files.ps1')
$busy = Join-Path $Work 'busy'
function Hold([string]$File) { return [IO.File]::Open($File, 'Open', 'Read', 'ReadWrite') }
Put (Join-Path $busy 'a.partial\in\x.bin') 'x'
$held = Hold (Join-Path $busy 'a.partial\in\x.bin')
$refused = $false
try { Rename-Item -LiteralPath (Join-Path $busy 'a.partial') -NewName 'a' -ErrorAction Stop } catch { $refused = $_.FullyQualifiedErrorId -like 'RenameItemIOError*' }
Check $refused 'folder in use: Windows refuses a plain rename'
# Let go after a second, from another thread.
$free = [PowerShell]::Create().AddScript('param($h) Start-Sleep -Milliseconds 1000; $h.Dispose()').AddArgument($held)
$wait = $free.BeginInvoke()
Rename-StageFolder (Join-Path $busy 'a.partial') 'a'
$free.EndInvoke($wait) | Out-Null
Check ((Test-Path (Join-Path $busy 'a\in\x.bin')) -and !(Test-Path (Join-Path $busy 'a.partial'))) 'folder in use for a moment: renamed'
$FolderWaitSeconds = 1
Put (Join-Path $busy 'b.partial\in\x.bin') 'x'
Put (Join-Path $busy 'b.partial\y.bin') 'y'
$held = Hold (Join-Path $busy 'b.partial\in\x.bin')
try { Rename-StageFolder (Join-Path $busy 'b.partial') 'b' } finally { $held.Dispose() }
Check ([IO.File]::ReadAllText((Join-Path $busy 'b\in\x.bin')) -eq 'x' -and [IO.File]::ReadAllText((Join-Path $busy 'b\y.bin')) -eq 'y') 'folder that stays in use: copied'
Put (Join-Path $busy 'c.partial\in\x.bin') 'x'
$held = [IO.File]::Open((Join-Path $busy 'c.partial\in\x.bin'), 'Open', 'ReadWrite', 'None')
$said = ''
try { Rename-StageFolder (Join-Path $busy 'c.partial') 'c' } catch { $said = $_.Exception.Message } finally { $held.Dispose() }
Check ($said -match 'Another program is using' -and !(Test-Path (Join-Path $busy 'c')) -and (Test-Path (Join-Path $busy 'c.partial\in\x.bin'))) 'folder nobody may read: says so, no half copy'
# The game itself, held for a moment while it is copied.
Put (Join-Path $busy 'from\WiiCompiled.exe') 'new'
Put (Join-Path $busy 'to\WiiCompiled.exe') 'old'
$FolderWaitSeconds = 10
$held = Hold (Join-Path $busy 'to\WiiCompiled.exe')
$free = [PowerShell]::Create().AddScript('param($h) Start-Sleep -Milliseconds 1000; $h.Dispose()').AddArgument($held)
$wait = $free.BeginInvoke()
Copy-Version (Join-Path $busy 'from') (Join-Path $busy 'to')
$free.EndInvoke($wait) | Out-Null
Check ([IO.File]::ReadAllText((Join-Path $busy 'to\WiiCompiled.exe')) -eq 'new') 'old game in use for a moment: replaced'
$FolderWaitSeconds = 1
# A leftover in use, as after the error in beta1, must not stop the next backup.
$stage = Join-Path $busy 'play'
Put (Join-Path $stage 'UserData\Config.toml') 'config'
Put (Join-Path $stage 'UserData\NAND\title\rksys.dat') 'save'
Put (Join-Path $stage 'backups\2026-01-01_00-00-00.partial\UserData\Config.toml') 'config'
$held = Hold (Join-Path $stage 'backups\2026-01-01_00-00-00.partial\UserData\Config.toml')
try { $copy = Backup-Stage $stage } finally { $held.Dispose() }
Check ([IO.File]::ReadAllText((Join-Path $copy 'UserData\NAND\title\rksys.dat')) -eq 'save' -and [IO.File]::ReadAllText((Join-Path $copy 'UserData\Config.toml')) -eq 'config') 'leftover in use: the saves are copied all the same'
Start-Sleep -Milliseconds 1100
Backup-Stage $stage | Out-Null
Check (@(Get-ChildItem (Join-Path $stage 'backups') -Filter '*.partial').Count -eq 0) 'and it is gone after the next one'

if ($failed) { Write-Host "$failed test(s) failed"; Write-Host $text; exit 1 }
Write-Host 'All update tests passed.'
