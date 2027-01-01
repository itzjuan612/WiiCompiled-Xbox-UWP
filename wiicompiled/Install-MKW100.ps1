[CmdletBinding()]
param(
    # The WiiCompiled installation folder (holds Base, Toolkit, BuildWorkspace, GameAssets).
    [string]$InstallRoot,
    [ValidateRange(1,16)][int]$Jobs = 4,
    # Also build Retro Rewind and stage it into play-rr\. A RetroRewind6 folder (the one holding
    # Binaries\Code.pul, or the folder above it), or 'auto' for the one the WiiCompiled installer
    # recorded. Remembered for later runs of this checkout; -NoRetroRewind turns it off again.
    [string]$RetroRewind,
    [switch]$NoRetroRewind,
    # Or build Item Fever and stage it into play-if\: the unzipped Item Fever download (the folder
    # holding ItemFever\ and riivolution\) or its ItemFever folder. One checkout builds one mod
    # (both use the mod executable); remembered like -RetroRewind, -NoItemFever turns it off.
    [string]$ItemFever,
    [switch]$NoItemFever,
    # Experimental, with -RetroRewind: an Item Fever download (as for -ItemFever) whose items join
    # Retro Rewind (docs/mkw100/rr-item-fever.md). Builds the Retro Rewind product from both packs
    # and stages it into play-rr-if\ instead of play-rr\. Remembered; -NoItemFeverItems turns it off.
    [string]$ItemFeverItems,
    [switch]$NoItemFeverItems,
    # Asks for the folders -RetroRewind and -ItemFeverItems need (Play-RetroRewindItemFever.cmd does this).
    [switch]$AskItemFeverItems,
    # Or build MKWii 8P Splitscreen (5-8 local players, with CPUs past 12) and stage it into play-ss8\:
    # the unzipped release (mkwii-8p-splitscreen-1.2.0, holding payload\mkw\Code.pul). Needs python
    # (the build makes the character pages' controls from your disc, scripts/mkw100/ss8_stage_pack.py).
    # Remembered like -ItemFever; -NoSplitScreen8 turns it off.
    [string]$SplitScreen8,
    [switch]$NoSplitScreen8,
    # Or build the base game with your own PAL Gecko codes and stage it into play-gecko\: a .txt, .ini or
    # .gct code list, or a folder of them (docs/mkw100/gecko-codes.md). Needs python. Run the installer
    # again after changing a list. Remembered like -ItemFever; -NoGeckoCodes turns it off.
    [string]$GeckoCodes,
    [switch]$NoGeckoCodes,
    [switch]$AllowSourceDependencies,
    [switch]$PreflightOnly
)
# Builds MKW100 from this checkout and stages it into play\ (base game) and, optionally, play-rr\
# (Retro Rewind), play-if\ (Item Fever), play-ss8\ (MKWii 8P Splitscreen) or play-gecko\ (your own Gecko codes).
# Rerun after every git pull;
# settings and saves in the play folders are kept.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Repo = $PSScriptRoot
# Keeping the version that was there before, and version.txt (also used by Update-MKW100.ps1).
. (Join-Path $Repo 'scripts\mkw100\stage-files.ps1')
# Per-checkout choices (gitignored), so a double-click after git pull rebuilds the same products.
$OptionsFile = Join-Path $Repo 'install-options.json'
$saved = $null
if (Test-Path -LiteralPath $OptionsFile) { $saved = Get-Content -LiteralPath $OptionsFile -Raw | ConvertFrom-Json }
$interactive = $false

if (!$InstallRoot -and $saved -and $saved.InstallRoot) { $InstallRoot = $saved.InstallRoot }
if (!$InstallRoot) {
    $InstallRoot = Read-Host 'WiiCompiled installation folder (contains Base, Toolkit, BuildWorkspace, GameAssets)'
    $interactive = $true
}
$InstallRoot = (Resolve-Path -LiteralPath $InstallRoot.Trim('"')).Path
$dvd = Join-Path $InstallRoot 'GameAssets\DATA'
if (!(Test-Path -LiteralPath $dvd)) { throw "Missing game data: $dvd (is this the WiiCompiled installation folder?)" }
# Another region is known from the disc's header, before any question or build step.
. (Join-Path $Repo 'Launcher\NativeBuildFlags.ps1')
$disc = Get-MkwDiscHeader $dvd
if ($null -ne $disc -and $disc.GameId -cmatch '^RMC[A-Z]' -and $disc.GameId -cnotmatch '^RMCP') {
    throw ("The game in this WiiCompiled folder is $(Get-MkwVersionName $disc.GameId). MKW100 only works with $(Get-MkwVersionName 'RMCP01'). " +
        'Run the WiiCompiled installer again with an unmodified PAL disc image, then this one.')
}

# The Retro Rewind folder the WiiCompiled installer recorded, if any.
function Get-RecordedRetroRewind {
    $state = Join-Path $InstallRoot 'install-state.json'
    if (!(Test-Path -LiteralPath $state)) { return $null }
    $json = Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
    if ($json.PSObject.Properties['RetroRewindRoot'] -and $json.RetroRewindRoot) { return [string]$json.RetroRewindRoot }
    return $null
}
# Accepts the RetroRewind6 folder itself or the folder holding it; returns the RetroRewind6 path.
function Resolve-RetroRewindPack([string]$Path) {
    $Path = Get-TypedPath $Path
    foreach ($candidate in @($Path, (Join-Path $Path 'RetroRewind6'))) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'Binaries\Code.pul')) { return $candidate }
    }
    throw "Not a Retro Rewind folder (no Binaries\Code.pul): $Path"
}
# Asks for a folder until $Resolve accepts it. Enter alone gives nothing.
function Read-Folder([string]$Question, [scriptblock]$Resolve) {
    while ($true) {
        $answer = Read-Host "$Question. Drag it into this window or type its path; Enter alone skips"
        if (!$answer -or !$answer.Trim().Trim('"')) { return '' }
        try { return (& $Resolve $answer.Trim()) } catch { Write-Host $_.Exception.Message }
    }
}

if ($AskItemFeverItems) {
    Write-Host ''
    Write-Host 'Retro Rewind with Item Fever''s items (experimental, offline only).'
    Write-Host 'You need Retro Rewind 6 and the unzipped Item Fever download. MKW100 contains neither of them.'
    Write-Host 'This folder then builds that version instead of plain Retro Rewind or another mod. What is installed now stays, but gets no more updates.'
    $NoRetroRewind = $NoItemFeverItems = $false
    if (!$RetroRewind -and $saved -and $saved.PSObject.Properties['RetroRewind']) { $RetroRewind = $saved.RetroRewind }
    if (!$RetroRewind) { $RetroRewind = Get-RecordedRetroRewind }
    if ($RetroRewind -and $RetroRewind -ne 'auto') {
        try { $RetroRewind = Resolve-RetroRewindPack $RetroRewind; Write-Host "Retro Rewind: $RetroRewind" } catch { $RetroRewind = '' }
    }
    if (!$RetroRewind) { $RetroRewind = Read-Folder 'Your RetroRewind6 folder' { param($p) Resolve-RetroRewindPack $p } }
    if (!$RetroRewind) { Write-Host 'Nothing was changed.'; return }
}
if ($NoRetroRewind) {
    $RetroRewind = ''
} elseif (!$RetroRewind -and !$ItemFever -and !$SplitScreen8 -and !$GeckoCodes -and $saved -and $saved.PSObject.Properties['RetroRewind'] -and $saved.RetroRewind) {
    $RetroRewind = $saved.RetroRewind
} elseif (!$RetroRewind -and !$SplitScreen8 -and !$GeckoCodes -and $interactive) {
    $recorded = Get-RecordedRetroRewind
    if ($recorded) {
        $answer = Read-Host "Also build Retro Rewind from $recorded ? [y/N]"
        if ($answer -match '^(y|yes)$') { $RetroRewind = $recorded }
    } else {
        $RetroRewind = Read-Host 'Retro Rewind folder (RetroRewind6) to also build it, or Enter to skip'
    }
}
# Item Fever: the folder holding ItemFever\ and riivolution\, or ItemFever\ itself; returns ItemFever\.
# A ZIP is often unpacked into a folder of its own, so one folder further down is looked at too.
function Resolve-ItemFeverPack([string]$Path) {
    $Path = Get-TypedPath $Path
    $below = @(Get-ChildItem -LiteralPath $Path -Directory -ErrorAction SilentlyContinue | ForEach-Object { Join-Path $_.FullName 'ItemFever' })
    foreach ($candidate in @((Join-Path $Path 'ItemFever'), $Path) + $below) {
        $xml = Join-Path (Split-Path -Parent $candidate) 'riivolution\ItemFever.xml'
        if ((Test-Path -LiteralPath (Join-Path $candidate 'Binaries\Code.pul')) -and (Test-Path -LiteralPath $xml)) {
            return $candidate
        }
    }
    throw "Not an Item Fever download (needs ItemFever\Binaries\Code.pul and riivolution\ItemFever.xml beside it): $Path"
}

if ($NoItemFever) {
    $ItemFever = ''
} elseif (!$ItemFever -and !$RetroRewind -and !$SplitScreen8 -and !$GeckoCodes -and $saved -and $saved.PSObject.Properties['ItemFever'] -and $saved.ItemFever) {
    $ItemFever = $saved.ItemFever
} elseif (!$ItemFever -and !$RetroRewind -and !$SplitScreen8 -and !$GeckoCodes -and $interactive) {
    $ItemFever = Read-Host 'Item Fever folder (the unzipped download) to build it instead, or Enter to skip'
}
if ($ItemFever -and $RetroRewind) {
    throw 'One checkout builds one mod: pass -RetroRewind or -ItemFever (use a second clone for the other, or -NoRetroRewind / -NoItemFever).'
}
if ($ItemFever) { $ItemFever = Resolve-ItemFeverPack $ItemFever }

# MKWii 8P Splitscreen: the unzipped release folder (holding payload\mkw\Code.pul), or the folder above it.
function Resolve-SplitScreen8Release([string]$Path) {
    $Path = Get-TypedPath $Path
    $candidates = @($Path) + @(Get-ChildItem -LiteralPath $Path -Directory -Filter 'mkwii-8p-splitscreen-*' -ErrorAction SilentlyContinue |
        ForEach-Object { $_.FullName })
    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath (Join-Path $candidate 'payload\mkw\Code.pul')) { return $candidate }
    }
    throw "Not an MKWii 8P Splitscreen release (needs payload\mkw\Code.pul): $Path"
}

if ($NoSplitScreen8) {
    $SplitScreen8 = ''
} elseif (!$SplitScreen8 -and !$RetroRewind -and !$ItemFever -and !$GeckoCodes -and $saved -and $saved.PSObject.Properties['SplitScreen8'] -and $saved.SplitScreen8) {
    $SplitScreen8 = $saved.SplitScreen8
} elseif (!$SplitScreen8 -and !$RetroRewind -and !$ItemFever -and !$GeckoCodes -and $interactive) {
    $SplitScreen8 = Read-Host 'MKWii 8P Splitscreen release folder (the unzipped mkwii-8p-splitscreen-1.2.0) to build it instead, or Enter to skip'
}
if ($SplitScreen8 -and ($RetroRewind -or $ItemFever)) {
    throw 'One checkout builds one mod: pass only one of -RetroRewind, -ItemFever, -SplitScreen8 (use a second clone for another, or -NoRetroRewind / -NoItemFever / -NoSplitScreen8).'
}
if ($SplitScreen8) { $SplitScreen8 = Resolve-SplitScreen8Release $SplitScreen8 }

if ($NoGeckoCodes) {
    $GeckoCodes = ''
} elseif (!$GeckoCodes -and !$RetroRewind -and !$ItemFever -and !$SplitScreen8 -and $saved -and $saved.PSObject.Properties['GeckoCodes'] -and $saved.GeckoCodes) {
    $GeckoCodes = $saved.GeckoCodes
}
if ($GeckoCodes -and ($RetroRewind -or $ItemFever -or $SplitScreen8)) {
    throw 'One checkout builds one mod: -GeckoCodes goes with none of -RetroRewind, -ItemFever, -SplitScreen8 (use a second clone, or -NoRetroRewind and the like).'
}
if ($GeckoCodes) {
    $GeckoCodes = Get-TypedPath $GeckoCodes
    if (!(Test-Path -LiteralPath $GeckoCodes)) { throw "No such code list or folder: $GeckoCodes" }
}

if ($RetroRewind -eq 'auto') {
    $RetroRewind = Get-RecordedRetroRewind
    if (!$RetroRewind) { throw 'No Retro Rewind folder recorded in install-state.json; pass -RetroRewind <RetroRewind6 folder>.' }
}
if ($RetroRewind) { $RetroRewind = Resolve-RetroRewindPack $RetroRewind }

if ($NoItemFeverItems -or !$RetroRewind) {
    if ($ItemFeverItems -and !$RetroRewind) { throw '-ItemFeverItems goes with -RetroRewind (Item Fever''s items join Retro Rewind).' }
    $ItemFeverItems = ''
} elseif (!$ItemFeverItems -and $saved -and $saved.PSObject.Properties['ItemFeverItems'] -and $saved.ItemFeverItems -and
    !($AskItemFeverItems -and !(Test-Path -LiteralPath $saved.ItemFeverItems))) {
    $ItemFeverItems = $saved.ItemFeverItems
} elseif (!$ItemFeverItems -and ($interactive -or $AskItemFeverItems)) {
    if (!$AskItemFeverItems) {
        Write-Host 'Item Fever''s items can join Retro Rewind (experimental, offline only). You then get that version instead of plain Retro Rewind.'
    }
    $ItemFeverItems = Read-Folder 'Your Item Fever folder (the unzipped download)' { param($p) Resolve-ItemFeverPack $p }
    if (!$ItemFeverItems -and $AskItemFeverItems) { Write-Host 'Nothing was changed.'; return }
}
if ($ItemFeverItems) {
    $ItemFeverItems = Resolve-ItemFeverPack $ItemFeverItems
    # Said now, not after the first minutes of the build. Nothing has been saved or built yet.
    $python = Find-Python
    if (!$python) { throw "Python is needed for Item Fever's items in Retro Rewind. $PythonHelp" }
    Invoke-Kept $python @('-I',(Join-Path $Repo 'scripts\mkw100\combine_pul.py'),'--check','--rr',(Join-Path $RetroRewind 'Binaries\Code.pul'),
        '--if',(Join-Path $ItemFeverItems 'Binaries\Code.pul'),'--plan',(Join-Path $Repo 'projects\mkwii\mkw100\rr-item-fever.txt')) | Out-Host
    if ($LASTEXITCODE -ne 0) {
        $reason = 'These versions of Retro Rewind and Item Fever cannot be combined.'
        Save-BuildFailure (Join-Path $Repo 'build-logs') $reason (Get-BuildTitle $Repo 'Retro Rewind and Item Fever''s items')
        throw $reason
    }
}

[pscustomobject]@{ InstallRoot = $InstallRoot; RetroRewind = $RetroRewind; ItemFever = $ItemFever; ItemFeverItems = $ItemFeverItems; SplitScreen8 = $SplitScreen8; GeckoCodes = $GeckoCodes } |
    ConvertTo-Json | Set-Content -LiteralPath $OptionsFile -Encoding UTF8

$buildArgs = @{ InstallRoot = $InstallRoot; Jobs = $Jobs; AllowSourceDependencies = $AllowSourceDependencies; PreflightOnly = $PreflightOnly }
if ($RetroRewind) { $buildArgs.RetroRewind = $RetroRewind }
if ($ItemFever) { $buildArgs.ItemFever = $ItemFever }
if ($ItemFeverItems) { $buildArgs.ItemFeverItems = $ItemFeverItems }
if ($SplitScreen8) { $buildArgs.SplitScreen8 = $SplitScreen8 }
if ($GeckoCodes) { $buildArgs.GeckoCodes = $GeckoCodes }
& (Join-Path $Repo 'Build-MKW100.ps1') @buildArgs
if ($LASTEXITCODE -ne 0) { throw 'Build failed; build_failure.txt in the folder build-logs has the reason. Send it, and build_steps.txt, to whoever helps you.' }
if ($PreflightOnly) { return }

$native = Join-Path $Repo 'native-build-win'

function Assert-NotRunning([string]$Stage, [string]$ExeName) {
    $exe = [IO.Path]::GetFullPath((Join-Path $Stage $ExeName))
    $running = @(Get-Process ([IO.Path]::GetFileNameWithoutExtension($ExeName)) -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and ([IO.Path]::GetFullPath($_.Path) -ieq $exe) })
    if ($running.Count -gt 0) { throw "Close $exe, then rerun the installer to finish staging." }
}

# Executable, runtime DLLs, DSP coefficients, position icons and the portable marker. $ExeName is
# the built file in native-build-win; $StageName is its name in the stage (default: the same).
function Copy-Runtime([string]$Stage, [string]$ExeName, [string]$StageName = '') {
    if (!$StageName) { $StageName = $ExeName }
    Assert-NotRunning $Stage $StageName
    New-Item -ItemType Directory -Force $Stage | Out-Null
    # The version that is there now goes to <Stage>\previous (Previous-Version.cmd brings it back).
    # version.txt is missing while files are being replaced, so a half-done install shows.
    Save-PreviousVersion $Stage $StageName (Join-Path $native $ExeName)
    $versionFile = Join-Path $Stage 'version.txt'
    # A virus scanner may be looking at the new game, or still at the old one: every step here waits for it.
    Wait-FolderFree { if (Test-Path -LiteralPath $versionFile) { Remove-Item -LiteralPath $versionFile -Force -ErrorAction Stop } }
    # The install's Base DLLs (MSVC runtime and friends), then the DLLs this build linked against.
    Wait-FolderFree { Get-ChildItem -LiteralPath (Join-Path $InstallRoot 'Base') -Filter '*.dll' -File | Copy-Item -Destination $Stage -Force -ErrorAction Stop }
    Wait-FolderFree { Get-ChildItem -LiteralPath $native -Filter '*.dll' -File | Copy-Item -Destination $Stage -Force -ErrorAction Stop }
    Wait-FolderFree { Copy-Item -LiteralPath (Join-Path $native $ExeName) -Destination (Join-Path $Stage $StageName) -Force -ErrorAction Stop }
    if ($StageName -ne $ExeName) {
        # An earlier install named it after the build target; drop that copy so only the current one is left.
        $old = Join-Path $Stage $ExeName
        if (Test-Path -LiteralPath $old) { Assert-NotRunning $Stage $ExeName; Remove-Item -LiteralPath $old -Force }
    }
    $dsp = Join-Path $InstallRoot 'Base\dsp_coef.bin'
    if (Test-Path -LiteralPath $dsp) { Copy-Item -LiteralPath $dsp -Destination $Stage -Force }
    # The shaders the game prepares at start. Without it a new install leaves out karts and drivers whose shader is not ready.
    Wait-FolderFree { Copy-Item -LiteralPath (Join-Path $native 'initial_pipeline_cache.db') -Destination $Stage -Force -ErrorAction Stop }
    $icons = Join-Path $native 'rank_icons'
    if (Test-Path -LiteralPath $icons) {
        New-Item -ItemType Directory -Force (Join-Path $Stage 'rank_icons') | Out-Null
        Get-ChildItem -LiteralPath $icons -File | Copy-Item -Destination (Join-Path $Stage 'rank_icons') -Force
    }
    # What a new, empty NAND is filled with; without it the game stops at start with "Could not write
    # to/read from Wii System Memory".
    $bootstrap = Join-Path $native 'wii_bootstrap'
    if (Test-Path -LiteralPath $bootstrap) { Copy-Item -LiteralPath $bootstrap -Destination $Stage -Recurse -Force }
    # Runtime assets (the HUD speedometer's layout), mounted over the disc from mkw100_assets\.
    $assets = Join-Path $Repo 'runtime\assets\mkw100\MKW100'
    if (Test-Path -LiteralPath $assets) {
        $dest = Join-Path $Stage 'mkw100_assets\MKW100'
        New-Item -ItemType Directory -Force $dest | Out-Null
        Get-ChildItem -LiteralPath $assets -File | Copy-Item -Destination $dest -Force
    }
    Set-Content -LiteralPath (Join-Path $Stage 'portable.txt') -Value ''
    $builtVersion = Join-Path $native 'version.txt'
    if (Test-Path -LiteralPath $builtVersion) { Copy-Item -LiteralPath $builtVersion -Destination $versionFile -Force }
}

function TomlPath([string]$Path) { return $Path.Replace('\', '/').Replace('"', '\"') }

# A first-run Config.toml; an existing one (your settings) is never overwritten.
function Write-DefaultConfig([string]$Stage, [int]$Players, [string]$ExtraPaths) {
    $userData = Join-Path $Stage 'UserData'
    New-Item -ItemType Directory -Force $userData | Out-Null
    $config = Join-Path $userData 'Config.toml'
    $nand = Join-Path $userData 'NAND'
    # The runtime stops with a "NAND root" error when the folder is missing; a new one starts empty.
    New-Item -ItemType Directory -Force $nand | Out-Null
    if (Test-Path -LiteralPath $config) { return }
    $text = @"
[paths]
dvd_root = "$(TomlPath $dvd)"
nand_root = "$(TomlPath $nand)"
$ExtraPaths
[network]
enabled = false
[discord]
enabled = false
[local_vs]
players = $Players
unlock_all = true
instant_boxes = true
"@
    # UTF-8 without a BOM (Windows PowerShell's Set-Content -Encoding UTF8 would add one).
    [IO.File]::WriteAllText($config, $text, (New-Object Text.UTF8Encoding $false))
}

# <Stage>\<pack name>: a real folder whose subfolders are junctions to your pack (files copied).
# The runtime treats the folder above the pack as the virtual SD card, so the mod's Riivolution
# save lands in <Stage>\riivolution\save instead of beside your Dolphin/WheelWizard copy.
function Mirror-Pack([string]$Pack, [string]$Stage) {
    $dest = Join-Path $Stage (Split-Path -Leaf $Pack)
    New-Item -ItemType Directory -Force $dest | Out-Null
    foreach ($child in Get-ChildItem -LiteralPath $Pack -Force) {
        $target = Join-Path $dest $child.Name
        if ($child.PSIsContainer) {
            $existing = Get-Item -LiteralPath $target -Force -ErrorAction SilentlyContinue
            if ($existing -and $existing.LinkType) {
                [IO.Directory]::Delete($target, $false)   # removes the link only, never the pack's files
            } elseif ($existing) {
                Write-Warning "Keeping real folder $target (not linking it to $($child.FullName))"
                continue
            }
            New-Item -ItemType Junction -Path $target -Target $child.FullName | Out-Null
        } else {
            Copy-Item -LiteralPath $child.FullName -Destination $target -Force
        }
    }
    return $dest
}

# A mod product: native-build-win\RetroRewind.exe (the mod target, whatever the pack) plus its
# pack. One checkout builds at most one mod product, so another needs its own clone. In the stage
# the exe is named after the mod ($ExeName) and the window shows $Name (UserData\window-title.txt,
# read by runtime/src/main.cpp); the runtime only uses the exe's folder, never its name.
function Install-ModProduct([string]$Name, [string]$Stage, [string]$Pack, [int]$Players, [string]$ConfigKey, [string]$ExeName, [string]$ExtraPaths = '') {
    Copy-Runtime $Stage 'RetroRewind.exe' $ExeName
    $mirror = if ($Pack) { Mirror-Pack $Pack $Stage } else { '' }
    $extra = if ($ConfigKey) { "$ConfigKey = `"$(TomlPath $mirror)`"" } else { '' }
    if ($ExtraPaths) { $extra = ($extra + "`n" + $ExtraPaths).Trim() }
    Write-DefaultConfig $Stage $Players $extra
    [IO.File]::WriteAllText((Join-Path $Stage 'UserData\window-title.txt'), "MKW100 $Name", (New-Object Text.UTF8Encoding $false))
    Write-Host "$Name staged in $Stage$(if ($Pack) { " (pack: $Pack)" })."
}

$play = Join-Path $Repo 'play'
Copy-Runtime $play 'WiiCompiled.exe'
Write-DefaultConfig $play 100 ''
Write-Host "MKW100 staged in $play."

if ($RetroRewind -and $ItemFeverItems) {
    # The mod product is Retro Rewind with Item Fever's items: its own folder, so play-rr\ keeps the
    # plain Retro Rewind of an earlier install. Item Fever's files are added as a second Riivolution
    # root (scripts/mkw100/stage_rr_item_fever.py), named in the first-run Config.toml.
    $stageRrIf = Join-Path $Repo 'play-rr-if'
    $ifRoot = Join-Path $stageRrIf 'ItemFeverItems'
    Install-ModProduct -Name 'Retro Rewind + Item Fever items' -Stage $stageRrIf -Pack $RetroRewind -Players 100 -ExeName 'RetroRewindItemFever.exe' `
        -ConfigKey 'retro_rewind_root' -ExtraPaths "overlay_roots = [`"$(TomlPath $ifRoot)`"]"
    Invoke-Kept $python @('-I',(Join-Path $Repo 'scripts\mkw100\stage_rr_item_fever.py'),'--stage',$stageRrIf,
        '--rr-pack',$RetroRewind,'--if-pack',$ItemFeverItems) | Out-Host
    if ($LASTEXITCODE -ne 0) {
        Save-BuildFailure (Join-Path $Repo 'build-logs') 'Staging Item Fever''s files failed.' (Get-BuildTitle $Repo 'Retro Rewind and Item Fever''s items')
        throw 'Staging Item Fever''s files failed.'
    }
    $config = Join-Path $stageRrIf 'UserData\Config.toml'
    if (!(Select-String -LiteralPath $config -Pattern '^\s*overlay_roots\s*=' -Quiet)) {
        Write-Warning "$config has no overlay_roots line: add  overlay_roots = [`"$(TomlPath $ifRoot)`"]  under [paths]."
    }
} elseif ($RetroRewind) {
    # Retro Rewind is capped at 100 racers (runtime/src/hle/local_vs.cpp MaxRacers).
    Install-ModProduct -Name 'Retro Rewind' -Stage (Join-Path $Repo 'play-rr') -Pack $RetroRewind -Players 100 -ConfigKey 'retro_rewind_root' -ExeName 'RetroRewind.exe'
}

if ($ItemFever) {
    $stageIf = Join-Path $Repo 'play-if'
    Install-ModProduct -Name 'Item Fever' -Stage $stageIf -Pack $ItemFever -Players 100 -ConfigKey '' -ExeName 'ItemFever.exe'
    # The pack's XML sits beside the pack, as in the download (recomp.yml: ../riivolution/ItemFever.xml).
    New-Item -ItemType Directory -Force (Join-Path $stageIf 'riivolution') | Out-Null
    Copy-Item -LiteralPath (Join-Path (Split-Path -Parent $ItemFever) 'riivolution\ItemFever.xml') `
        -Destination (Join-Path $stageIf 'riivolution') -Force
}

if ($SplitScreen8) {
    # The pack the build made in the checkout (Code.pul, the menu archives generated from your disc,
    # the XML), mirrored like a pack: the overlay root is "SplitScreen8" beside the exe.
    $stageSs8 = Join-Path $Repo 'play-ss8'
    Install-ModProduct -Name 'MKWii 8P Splitscreen' -Stage $stageSs8 -Pack (Join-Path $Repo 'PulsarPacks\completed\SplitScreen8\SplitScreen8') -Players 12 -ConfigKey '' -ExeName 'SplitScreen8.exe'
}

if ($GeckoCodes) {
    # No pack: the codes are in the executable. 12 racers to start with, as the codes were made for.
    $stageGecko = Join-Path $Repo 'play-gecko'
    Install-ModProduct -Name 'Gecko codes' -Stage $stageGecko -Pack '' -Players 12 -ConfigKey '' -ExeName 'GeckoCodes.exe'
    $report = Join-Path $Repo 'build-logs\gecko_codes.json'
    if (Test-Path -LiteralPath $report) {
        $result = Get-Content -LiteralPath $report -Raw -Encoding UTF8 | ConvertFrom-Json
        Write-Host "Gecko codes built in: $(@($result.accepted).Count)"
        foreach ($code in @($result.refused)) { Write-Warning "Left out: $($code.name): $($code.reason)" }
        foreach ($code in @($result.accepted | Where-Object { $_.other_region })) { Write-Warning "Maybe for another region, not PAL: $($code.name)" }
        foreach ($list in @($result.doubtful_lists)) { Write-Warning "The whole list $list looks like one for another region; MKW100 needs PAL (RMCP01) codes." }
    }
}

$launchers = if ($RetroRewind -and $ItemFeverItems) { 'Play-MKW100.cmd or Play-RetroRewindItemFever.cmd' }
             elseif ($RetroRewind) { 'Play-MKW100.cmd or Play-RetroRewind.cmd' }
             elseif ($ItemFever) { 'Play-MKW100.cmd or Play-ItemFever.cmd' }
             elseif ($SplitScreen8) { 'Play-MKW100.cmd or Play-SplitScreen8.cmd' }
             elseif ($GeckoCodes) { 'Play-MKW100.cmd or Play-GeckoCodes.cmd' } else { 'Play-MKW100.cmd' }
Write-Host "Installed. Run $launchers. Settings and saves are kept on updates (Update-MKW100.cmd). Your own Mii: My-Mii.cmd."
Get-RetiredNotes $Repo | ForEach-Object { Write-Host $_ }
