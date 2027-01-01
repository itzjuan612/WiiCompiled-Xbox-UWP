[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$InstallRoot,
    [int]$Jobs = 6,
    [switch]$PreflightOnly,
    [switch]$AllowSourceDependencies,
    # A Retro Rewind release folder (RetroRewind6, holding Binaries\Code.pul): also builds the
    # RetroRewind product, offline (no Retro-WFC payload), as scripts/mkw100/build_rr.sh does on
    # macOS. Both executables come from one set of shards, but mod-aware shards differ from
    # base-only ones: switching -RetroRewind/-ItemFever on or off recompiles everything, so keep
    # passing it for a checkout once you use it (Install-MKW100.ps1 remembers it).
    [string]$RetroRewind,
    # An Item Fever pack folder (ItemFever, holding Binaries\Code.pul and riivolution\ItemFever.xml):
    # builds the mod product from it instead of Retro Rewind. Both build the RetroRewind target
    # (the mod product), so one checkout holds the base game plus one of them.
    [string]$ItemFever,
    # Experimental (docs/mkw100/rr-item-fever.md), with -RetroRewind: an Item Fever pack folder whose
    # items join Retro Rewind. Builds the RetroRewind product from one combined Kamek module
    # (scripts/mkw100/combine_pul.py, plan projects/mkwii/mkw100/rr-item-fever.txt).
    [string]$ItemFeverItems,
    # An unzipped MKWii 8P Splitscreen release (mkwii-8p-splitscreen-1.2.0, holding payload\mkw\Code.pul):
    # builds the mod product from its "Mario Kart Wii" module (5-8 local players). The character pages'
    # menu controls are generated from the install's disc files (scripts/mkw100/ss8_stage_pack.py, needs python).
    [string]$SplitScreen8,
    # Your own PAL Gecko codes (docs/mkw100/gecko-codes.md): a .txt, .ini or .gct code list, or a folder
    # of them. Builds the mod product as the base game with those codes (scripts/mkw100/gecko_to_kamek.py,
    # needs python on PATH). A code MKW100 can't run is left out, with the reason in the log.
    [string]$GeckoCodes
)
# Standalone, isolated Windows fork build. Never calls LocalBuild.ps1, never
# modifies original Install\Base or the older R13/R23 build cache.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'scripts\mkw100\stage-files.ps1')   # Wait-FolderFree, Rename-StageFolder
Set-StrictMode -Version Latest
if (@($RetroRewind, $ItemFever, $SplitScreen8, $GeckoCodes | Where-Object { $_ }).Count -gt 1) { throw 'Pass only one of -RetroRewind, -ItemFever, -SplitScreen8, -GeckoCodes.' }
if ($ItemFeverItems -and -not $RetroRewind) { throw '-ItemFeverItems goes with -RetroRewind.' }
# The mod product's pack, its recomp.yml profile, where that profile reads Code.pul, and its output.
$ModPack = $null
if ($RetroRewind) {
    $ModPack = $RetroRewind; $ModProfile = 'retro-rewind'; $ModName = 'Retro Rewind'
    $ModStagedPul = 'PulsarPacks\completed\RetroRewind\RetroRewind6\Binaries'; $ModOut = 'build\mods\retro_rewind_full_cpp'
} elseif ($ItemFever) {
    $ModPack = $ItemFever; $ModProfile = 'item-fever'; $ModName = 'Item Fever'
    $ModStagedPul = 'PulsarPacks\completed\ItemFever\ItemFever\Binaries'; $ModOut = 'build\mods\item_fever_full_cpp'
} elseif ($SplitScreen8) {
    # The pack is made inside the checkout (Code.pul plus menu archives generated from the disc).
    $ModPack = 'PulsarPacks\completed\SplitScreen8\SplitScreen8'; $ModProfile = 'splitscreen8'; $ModName = 'MKWii 8P Splitscreen'
    $ModStagedPul = 'PulsarPacks\completed\SplitScreen8\SplitScreen8\Binaries'; $ModOut = 'build\mods\splitscreen8_full_cpp'
} elseif ($GeckoCodes) {
    # The pack is only the module made from the code lists.
    $ModPack = 'PulsarPacks\completed\GeckoCodes\GeckoCodes'; $ModProfile = 'gecko-codes'; $ModName = 'Gecko codes'
    $ModStagedPul = 'PulsarPacks\completed\GeckoCodes\GeckoCodes\Binaries'; $ModOut = 'build\mods\gecko_codes_full_cpp'
}
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Repo = $Here
$Logs = Join-Path $Here 'build-logs'
$Toolkit = Join-Path $InstallRoot 'Toolkit'
$OriginalWorkspace = Join-Path $InstallRoot 'BuildWorkspace'
$NativeBuild = Join-Path $Repo 'native-build-win'
$BuildMarker = Join-Path $Logs 'build_success.txt'
$BuildLog = Join-Path $Logs 'build_steps.txt'
$RunStartedAt = Get-Date
$BuildTitle = Get-BuildTitle $Repo $(if ($ItemFeverItems) { 'Retro Rewind and Item Fever''s items' } elseif ($ModPack) { $ModName } else { '' })
New-Item -ItemType Directory -Force -Path $Logs | Out-Null
function Record([string]$Text) {
    $line = '[mkw100] ' + $Text
    Write-Host $line
    Add-Content -LiteralPath $BuildLog -Value (Hide-UserFolder $line) -Encoding UTF8
}
function Require([string]$File, [string]$Description) {
    if (-not (Test-Path -LiteralPath $File)) { throw ('Missing ' + $Description + ': ' + $File) }
}
function InvokeTool([string]$Executable, [string[]]$Arguments, [string]$Name) {
    Record ('Starting ' + $Name)
    $stdout = Join-Path $Logs ($Name + '.stdout.txt')
    $stderr = Join-Path $Logs ($Name + '.stderr.txt')
    # Windows PowerShell 5.1 compatible: Start-Process returns the process
    # object; WaitForExit waits only for THIS process, not its entire process
    # tree. Unlike native direct invocation, the process ExitCode is explicit.
    # Keep original Windows argument quoting (verified in the prior build).
    $quoted = @($Arguments | ForEach-Object {
        if ($_.Contains('"')) { throw ('Unsupported quote in native argument: ' + $_) }
        '"' + ($_ -replace '(\\+)$', '$1$1') + '"'
    })
    # A program that is over before its handle is taken here leaves no exit code, and none would count as 0, a success.
    # Only one that fails at once is that quick: it runs again.
    $code = $null
    for ($try = 0; $null -eq $code -and $try -lt 5; $try++) {
        $child = Start-Process -FilePath $Executable -ArgumentList $quoted `
            -NoNewWindow -PassThru -WorkingDirectory $Repo `
            -RedirectStandardOutput $stdout -RedirectStandardError $stderr -ErrorAction Stop
        try {
            $handle = $child.Handle
            $child.WaitForExit()
            $code = $child.ExitCode
        } finally {
            $child.Dispose()
        }
    }
    if ($null -eq $code) { $code = -1 }
    $tail = @(Get-Content -LiteralPath $stdout -Tail 12 -ErrorAction SilentlyContinue)
    if ($code -ne 0) {
        $tail += @(Get-Content -LiteralPath $stderr -Tail 35 -ErrorAction SilentlyContinue)
        # The compiler goes on with other files after an error, so the reason can be far above the last lines.
        $KeptOutput.Clear()
        foreach ($match in @(Select-String -LiteralPath $stdout,$stderr -Pattern '\berror\b|\bfatal\b|\bFAILED\b' | Select-Object -First 12)) { $KeptOutput.Add($match.Line) }
        foreach ($line in $tail) { if (-not $KeptOutput.Contains($line)) { $KeptOutput.Add($line) } }
    }
    foreach ($line in $tail) { Write-Host $line }
    if ($code -ne 0) { throw ($Name + ' failed with exit ' + $code + ' (see ' + $Logs + ')') }
    Record ('Completed ' + $Name)
}
function MakeJunction([string]$Target, [string]$Link) {
    Require $Target 'shared dependency directory'
    if (Test-Path -LiteralPath $Link) {
        $item = Get-Item -LiteralPath $Link -Force
        if ($item.LinkType -eq 'Junction') {
            $got = @($item.Target)[0]
            if ([IO.Path]::GetFullPath($got).TrimEnd('\') -ine [IO.Path]::GetFullPath($Target).TrimEnd('\')) {
                throw ('Junction points to unexpected directory: ' + $Link + ' -> ' + $got)
            }
            return
        }
        if (($item -is [IO.DirectoryInfo]) -and @([IO.Directory]::EnumerateFileSystemEntries($Link)).Count -eq 0) {
            Remove-Item -LiteralPath $Link -Force
        } else { throw ('Refusing to replace nonempty directory: ' + $Link) }
    }
    New-Item -ItemType Junction -Path $Link -Target $Target -ErrorAction Stop | Out-Null
}
function SyncPatchedAurora([string]$Shared, [string]$Private, [object[]]$Patches) {
    # mkw100 needs aurora changes (larger per-frame GPU buffers for 128 racers), but aurora-main is
    # a junction to a shared workspace other builds use. Mirror it into a private gitignored copy,
    # apply patches\aurora\*.patch there, and redo that copy only when either side changes.
    $stamp = Join-Path $Private '.mkw100-patch-stamp'
    $want = (Get-MkwAuroraSourceFingerprint $Shared) + ';' + (($Patches | ForEach-Object { (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash }) -join ',')
    if ((Test-Path -LiteralPath $stamp) -and ((Get-Content -LiteralPath $stamp -Raw).Trim() -eq $want)) {
        Record ('Patched aurora up to date: ' + $Private)
        return
    }
    Invoke-Kept 'robocopy.exe' @($Shared,$Private,'/MIR','/XD','.git','/XF','.git','/NFL','/NDL','/NJH','/NJS','/NP') | Out-Null
    if ($LASTEXITCODE -ge 8) { throw ('robocopy of shared aurora failed with exit ' + $LASTEXITCODE) }
    $KeptOutput.Clear()   # 1 to 7 mean that it copied something
    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    if (-not $git) { throw 'git.exe is needed to apply patches\aurora\*.patch' }
    $rel = [IO.Path]::GetFileName($Private)
    foreach ($patch in $Patches) {
        Invoke-Kept $git.Source @('-C',$Repo,'apply','--whitespace=nowarn',('--directory=' + $rel),$patch.FullName) | ForEach-Object { Record $_ }
        if ($LASTEXITCODE -ne 0) { throw ('Aurora patch did not apply: ' + $patch.Name) }
        Record ('Applied aurora patch ' + $patch.Name)
    }
    $want | Set-Content -LiteralPath $stamp -Encoding ASCII
}
# aurora at the commit this MKW100 is made for (the aurora-main submodule's), for a checkout without the
# submodule (a zip download) whose WiiCompiled install has a newer aurora the patches don't fit.
$AuroraCommit = 'd07b6c45a512601c0aab5712a08e4abbff10d8fb'
function GetPinnedAurora([string]$Pinned) {
    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    if (-not $git) { throw 'git.exe is needed to download aurora' }
    $temp = $Pinned + '.download'
    if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp -Recurse -Force }
    # LF files, whatever this PC's git setting: the patches are LF too. git checks the commit's hash.
    foreach ($step in @(@('init','--quiet',$temp), @('-C',$temp,'config','core.autocrlf','false'),
            @('-C',$temp,'fetch','--quiet','--depth','1','https://github.com/patchzyy/aurora-wiicompiled.git',$AuroraCommit),
            @('-C',$temp,'-c','advice.detachedHead=false','checkout','--quiet','FETCH_HEAD'))) {
        Invoke-Kept $git.Source $step | ForEach-Object { Record $_ }
        if ($LASTEXITCODE -ne 0) { break }
    }
    if ($LASTEXITCODE -ne 0) { throw 'Could not download the aurora graphics library from GitHub. Check the internet connection, then run Install-MKW100.cmd again.' }
    # A virus scanner may still be looking at the new files.
    foreach ($folder in @((Join-Path $temp '.git'), $Pinned)) {
        Wait-FolderFree { if (Test-Path -LiteralPath $folder) { Remove-Item -LiteralPath $folder -Recurse -Force -ErrorAction Stop } }
    }
    Rename-StageFolder $temp (Split-Path -Leaf $Pinned)
}
# The install's SDL source must be the version aurora is made for: aurora patches it during configure and
# stops with "SDL3 patch ... does not apply" on another one. WiiCompiled 0.2.x shipped an older SDL.
function CheckSdlVersion([string]$Dependencies, [string]$Aurora) {
    $header = Join-Path $Dependencies 'SDL\include\SDL3\SDL_version.h'
    $versions = Join-Path $Aurora 'cmake\AuroraDependencyVersions.cmake'
    if (-not (Test-Path -LiteralPath $header) -or -not (Test-Path -LiteralPath $versions)) { return }
    if ((Get-Content -LiteralPath $versions -Raw) -notmatch 'AURORA_SDL3_VERSION\s+"([\d.]+)"') { return }
    $want = $Matches[1]
    $text = Get-Content -LiteralPath $header -Raw
    $have = (@('MAJOR','MINOR','MICRO') | ForEach-Object { if ($text -match "#define\s+SDL_${_}_VERSION\s+(\d+)") { $Matches[1] } }) -join '.'
    if ($have -and $have -ne $want) {
        throw ("Your WiiCompiled install does not fit this MKW100: it has SDL $have, and MKW100 needs SDL $want. " +
            'Update WiiCompiled with its full build kit (the newest release from https://github.com/patchzyy/Wiicompiled/releases), then run Install-MKW100.cmd again.')
    }
}
function PackageBuildEvidence { Write-Host ("Build logs: " + $Logs) }
try {
    ('MKW100 BUILD ATTEMPT: ' + (Get-Date -Format o)) | Set-Content -LiteralPath $BuildLog -Encoding UTF8
    Record $BuildTitle
    if (Test-Path $BuildMarker) { Remove-Item $BuildMarker -Force }
    if (Test-Path (Join-Path $Logs 'build_failure.txt')) { Remove-Item (Join-Path $Logs 'build_failure.txt') -Force }
    # Aurora: the repo's aurora-main submodule (git clone --recurse-submodules) when it is checked
    # out, else a junction to the WiiCompiled install's BuildWorkspace\aurora-main (older checkouts).
    $repoAurora = Join-Path $Repo 'aurora-main'
    $repoAuroraItem = Get-Item -LiteralPath $repoAurora -Force -ErrorAction SilentlyContinue
    $useSubmodule = ($null -ne $repoAuroraItem) -and ($repoAuroraItem.LinkType -ne 'Junction') -and
        (Test-Path -LiteralPath (Join-Path $repoAurora 'CMakeLists.txt'))
    if (-not $useSubmodule) {
        Require (Join-Path $OriginalWorkspace 'aurora-main\CMakeLists.txt') 'Aurora source (run "git submodule update --init" in the repo, or keep the install''s BuildWorkspace)'
    }
    # The checkout keeps its own copies in Assets\ (copied below on the first build, hash-checked);
    # only a checkout without them needs the install's.
    if (-not (Test-Path (Join-Path $Repo 'Assets\main.dol'))) { Require (Join-Path $OriginalWorkspace 'Assets\main.dol') 'user-owned main.dol' }
    if (-not (Test-Path (Join-Path $Repo 'Assets\StaticR.rel'))) { Require (Join-Path $OriginalWorkspace 'Assets\StaticR.rel') 'user-owned StaticR.rel' }
    Require (Join-Path $OriginalWorkspace 'Dependencies') 'original cached dependencies'
    CheckSdlVersion (Join-Path $OriginalWorkspace 'Dependencies') $(if ($useSubmodule) { $repoAurora } else { Join-Path $OriginalWorkspace 'aurora-main' })
    foreach ($f in @('CMake\bin\cmake.exe','Ninja\ninja.exe','llvm-mingw\bin\x86_64-w64-mingw32-clang.exe','llvm-mingw\bin\x86_64-w64-mingw32-clang++.exe','llvm-mingw\bin\x86_64-w64-mingw32-windres.exe')) {
        Require (Join-Path $Toolkit $f) 'bundled native toolchain'
    }
    $dotnet = Get-Command dotnet.exe -ErrorAction SilentlyContinue
    if (-not $dotnet) { throw 'dotnet.exe not on PATH: fork needs a .NET SDK to compile its modified translator (the old bundled Translator.Cli.exe is incompatible).' }
    $sdkList = & $dotnet.Source --list-sdks
    if (-not $sdkList) { throw 'dotnet is present but no SDK installed. Install a .NET 8+ SDK, then rerun.' }
    Record ('dotnet SDKs: ' + (($sdkList | Select-Object -Last 3) -join '; '))
    Require (Join-Path $Repo 'projects\mkwii\mkw100\player-slot-sites.txt') 'mkw100 translation rewrite table'
    Require (Join-Path $Repo 'runtime\src\hle\boot_race.cpp') 'mkw100 race harness'
    $assets = Join-Path $Repo 'Assets'
    New-Item -ItemType Directory -Path $assets -Force | Out-Null
    $dol = Join-Path $assets 'main.dol'
    $rel = Join-Path $assets 'StaticR.rel'
    if (-not (Test-Path $dol)) { Copy-Item -LiteralPath (Join-Path $OriginalWorkspace 'Assets\main.dol') -Destination $dol }
    if (-not (Test-Path $rel)) { Copy-Item -LiteralPath (Join-Path $OriginalWorkspace 'Assets\StaticR.rel') -Destination $rel }
    . (Join-Path $Repo 'Launcher\NativeBuildFlags.ps1')
    $discData = Join-Path $InstallRoot 'GameAssets\DATA'
    $problem = Get-MkwGameFilesProblem $Repo $assets $discData 'RMCP01'
    $installAssets = Join-Path $OriginalWorkspace 'Assets'
    if ($problem -and (Test-Path -LiteralPath (Join-Path $installAssets 'main.dol')) -and (Test-Path -LiteralPath (Join-Path $installAssets 'StaticR.rel'))) {
        # The checkout's copies are from its first build. The install may have the right disc by now.
        $installProblem = Get-MkwGameFilesProblem $Repo $installAssets $discData 'RMCP01'
        if (-not $installProblem) {
            Copy-Item -LiteralPath (Join-Path $installAssets 'main.dol') -Destination $dol -Force
            Copy-Item -LiteralPath (Join-Path $installAssets 'StaticR.rel') -Destination $rel -Force
            Record 'Assets: the old copies were not from a clean PAL disc; replaced with the WiiCompiled install''s, which are.'
        }
        $problem = $installProblem
    }
    if ($problem) {
        throw ($problem + "`nMKW100 only works with the European (PAL) version, also where WiiCompiled itself accepts others. Run the WiiCompiled installer again with an unmodified PAL disc image, then this one.")
    }
    if ($useSubmodule) {
        Record 'Aurora: the repo''s aurora-main submodule'
    } else {
        MakeJunction (Join-Path $OriginalWorkspace 'aurora-main') $repoAurora
        Record 'Aurora: junction to the install''s BuildWorkspace aurora-main'
    }
    MakeJunction (Join-Path $OriginalWorkspace 'Dependencies') (Join-Path $Repo 'Dependencies')
    Record 'Clean PAL inputs validated; shared Dependencies are a junction (not copied).'
    if ($ModPack) {
        if ($SplitScreen8 -or $GeckoCodes) { $ModPack = Join-Path $Repo $ModPack }
        $ModPack = [IO.Path]::GetFullPath($ModPack)
        # The project's profile reads the pul from this workspace path, and the base
        # leg blocks leaf inlining at every address it patches, so it must be staged first.
        $stagedPulDir = Join-Path $Repo $ModStagedPul
        New-Item -ItemType Directory -Path $stagedPulDir -Force | Out-Null
        $stagedPul = Join-Path $stagedPulDir 'Code.pul'
        if ($SplitScreen8) {
            $discUi = Join-Path $InstallRoot 'GameAssets\DATA\files\Scene\UI'
            Require (Join-Path $discUi 'MenuMulti.szs') 'disc menu archive (the WiiCompiled install''s GameAssets)'
            $python = Find-Python
            if (-not $python) { throw "Python is needed for MKWii 8P Splitscreen (scripts/mkw100/ss8_stage_pack.py). $PythonHelp" }
            Invoke-Kept $python @('-I',(Join-Path $Repo 'scripts\mkw100\ss8_stage_pack.py'),'--release',[IO.Path]::GetFullPath($SplitScreen8),
                '--disc-ui',$discUi,'--out',$ModPack) | ForEach-Object { Record $_ }
            if ($LASTEXITCODE -ne 0) { throw 'ss8_stage_pack.py failed' }
            $retroPul = [IO.Path]::GetFullPath($stagedPul)
        } elseif ($GeckoCodes) {
            Require $GeckoCodes 'Gecko code list (a .txt, .ini or .gct file, or a folder of them)'
            $python = Find-Python
            if (-not $python) { throw "Python is needed for Gecko codes (scripts/mkw100/gecko_to_kamek.py). $PythonHelp" }
            $sites = Join-Path $Repo 'projects\mkwii\mkw100'
            Invoke-Kept $python @('-I',(Join-Path $Repo 'scripts\mkw100\gecko_to_kamek.py'),'--codes',[IO.Path]::GetFullPath($GeckoCodes),
                '--dol',$dol,'--rel',$rel,'--map',(Join-Path $Repo 'projects\mkwii\MAP.txt'),'--natives',(Join-Path $Repo 'runtime\src'),
                '--sites',(Join-Path $sites 'array-sites.txt'),'--sites',(Join-Path $sites 'player-slot-sites.txt'),
                '--out',$stagedPul,'--report',(Join-Path $Logs 'gecko_codes.json')) |
                ForEach-Object { Record $_ }
            if ($LASTEXITCODE -eq 2) { throw 'None of the Gecko codes can be used.' }
            if ($LASTEXITCODE -ne 0) { throw 'gecko_to_kamek.py failed' }
            $retroPul = [IO.Path]::GetFullPath($stagedPul)
        } else {
            $retroPul = Join-Path $ModPack 'Binaries\Code.pul'
            Require $retroPul ($ModName + ' Code.pul')
            if ([IO.Path]::GetFullPath($stagedPul) -ne $retroPul) { Copy-Item -LiteralPath $retroPul -Destination $stagedPul -Force }
        }
        if ($ItemFeverItems) {
            # Both packs' own Code.pul are staged too, so the base translation knows every address
            # either of them can patch; the combined module only ever patches a subset of those.
            $ItemFeverItems = [IO.Path]::GetFullPath($ItemFeverItems)
            $ifPul = Join-Path $ItemFeverItems 'Binaries\Code.pul'
            Require $ifPul 'Item Fever Code.pul'
            $ifStaged = Join-Path $Repo 'PulsarPacks\completed\ItemFever\ItemFever\Binaries'
            New-Item -ItemType Directory -Path $ifStaged -Force | Out-Null
            if ([IO.Path]::GetFullPath((Join-Path $ifStaged 'Code.pul')) -ne $ifPul) { Copy-Item -LiteralPath $ifPul -Destination (Join-Path $ifStaged 'Code.pul') -Force }
            $combinedDir = Join-Path $Repo 'PulsarPacks\combined\rr-item-fever'
            New-Item -ItemType Directory -Path $combinedDir -Force | Out-Null
            $python = Find-Python
            if (-not $python) { throw "Python is needed for Item Fever's items in Retro Rewind (scripts/mkw100/combine_pul.py). $PythonHelp" }
            # Only whether these two versions fit; the module is made before the translation, see below.
            $combineArgs = @('-I', (Join-Path $Repo 'scripts\mkw100\combine_pul.py'), '--rr', $stagedPul, '--if', $ifPul,
                '--plan', (Join-Path $Repo 'projects\mkwii\mkw100\rr-item-fever.txt'))
            Invoke-Kept $python ($combineArgs + '--check') | ForEach-Object { Record $_ }
            if ($LASTEXITCODE -ne 0) { throw 'These versions of Retro Rewind and Item Fever cannot be combined.' }
        }
        $pulSha = (Get-FileHash -LiteralPath $retroPul -Algorithm SHA256).Hash.ToLowerInvariant()
        Record ($ModName + ' Code.pul staged, SHA256 ' + $pulSha)
        # The 12-racer fixes for a pack are measured on one Code.pul; another build still runs, without them.
        # Retro Rewind: 6.13.5, 6.14.0 and 6.14.3 (runtime guest_abi/rr_versions.inc); the exe is made for the one staged.
        $knownPul = @{ 'retro-rewind' = @(
            'd68778e9e126ebd80d45fd4ad57882e269a4b99d121b066910ef04e0a9a4360d',   # 6.13.5
            '880e5286fc84338c56a72629857ee8b0ae417cb3c610422087dee88bb6818ebf',   # 6.14.0
            '3a0549ddd042f7004c188d6a1c9919f2ed02a89832bf146d13910f544a0924ba') } # 6.14.3
        if ($knownPul.ContainsKey($ModProfile) -and $knownPul[$ModProfile] -notcontains $pulSha) {
            Write-Warning ($ModName + ' Code.pul is not a build MKW100 was measured on (' +
                (($knownPul[$ModProfile] | ForEach-Object { $_.Substring(0, 8) }) -join '..., ') +
                '...). Its racer fixes past 12 are switched off at run time, and translate-mod may stop on its array sites.')
        }
        if ($ItemFeverItems) {
            $ModProfile = 'rr-item-fever'; $ModName = 'Retro Rewind + Item Fever items'; $ModOut = 'build\mods\rr_item_fever_full_cpp'
            $retroPul = Join-Path $combinedDir 'Code.pul'
        }
    }
    Record ('Incremental fork cache: ' + $NativeBuild)
    if ($PreflightOnly) {
        Record 'PREFLIGHT PASSED — no translator, CMake or native compilation run.'
        PackageBuildEvidence
        exit 0
    }
    $bin = Join-Path $Toolkit 'llvm-mingw\bin'
    $auroraDir = Join-Path $Repo 'aurora-main'
    $auroraPatches = @(Get-ChildItem -LiteralPath (Join-Path $Repo 'patches\aurora') -Filter '*.patch' -File -ErrorAction SilentlyContinue | Sort-Object Name)
    if ($auroraPatches.Count -gt 0) {
        $auroraDir = Join-Path $Repo 'aurora-mkw100'
        $pinnedAurora = Join-Path $Repo ('aurora-pinned-' + $AuroraCommit.Substring(0, 8))
        $havePinned = Test-Path -LiteralPath (Join-Path $pinnedAurora 'CMakeLists.txt')
        if ($useSubmodule) {
            SyncPatchedAurora $repoAurora $auroraDir $auroraPatches
        } else {
            if (-not $havePinned) {
                try {
                    SyncPatchedAurora $repoAurora $auroraDir $auroraPatches
                } catch {
                    Record ($_.Exception.Message + '. The WiiCompiled install has another aurora version; downloading the one MKW100 is made for.')
                    GetPinnedAurora $pinnedAurora
                    $havePinned = $true
                }
            }
            if ($havePinned) {
                Record ('Aurora: downloaded copy ' + $pinnedAurora)
                SyncPatchedAurora $pinnedAurora $auroraDir $auroraPatches
            }
        }
    }
    $prebuilt = Resolve-MkwNativePrebuiltDirectory (Join-Path $Repo 'Dependencies') $bin `
        $auroraDir (Join-Path $Repo 'runtime\third_party')
    # The shipped package is harvested from unpatched aurora; patching makes a source build expected.
    if (-not $prebuilt -and $auroraPatches.Count -gt 0) { $AllowSourceDependencies = $true }
    if (-not $prebuilt -and -not $AllowSourceDependencies) {
        throw 'Existing native_prebuilt does not match the fork source/toolchain. Refusing surprise multi-GB source dependency build; rerun with -AllowSourceDependencies only if disk space permits.'
    }
    Record ('Native prebuilt: ' + $(if($prebuilt){$prebuilt}else{'unavailable; opted into source compilation'}))
    $cmdPath = Join-Path $env:SystemRoot 'System32\cmd.exe'
    Require $cmdPath 'Windows cmd.exe for process-exitcode smoke test'
    $translatorOut = Join-Path $Repo 'build-translator-win'
    InvokeTool $dotnet.Source @('build',(Join-Path $Repo 'translator\src\Translator.Cli\Translator.Cli.csproj'),'-c','Release','-o',$translatorOut,'-v','minimal','-nologo') '01_translator'
    $translatorDll = Join-Path $translatorOut 'Translator.Cli.dll'
    Require $translatorDll 'new fork translator CLI'
    Record 'Translator targets .NET 8; Major roll-forward allows the installed .NET 10 runtime.'
    InvokeTool $dotnet.Source @('--roll-forward','Major',$translatorDll,'--help') '01b_translator_hostcheck'
    $project = Join-Path $Repo 'projects\mkwii\recomp.yml'
    $metadata = Join-Path $Repo 'generated\base_translation_output.json'
    $functions = Join-Path $Repo 'generated\functions'
    $shards = Join-Path $Repo 'generated\build_shards'
    $baseMan = Join-Path $Repo 'build\base'
    $generated = Join-Path $Repo 'generated'
    New-Item -ItemType Directory -Path $generated,$baseMan -Force | Out-Null
    $threads = [Math]::Max(1,[Math]::Min(16,$Jobs))
    $translateArgs = @('--roll-forward','Major',$translatorDll,'translate-recursive','0x800060A4','--project',$project,
        '--outdir',$functions,'--output-metadata',$metadata,'--production-source-bundle',
        (Join-Path $generated 'base_translation_sources.bin'),'--no-function-files','--prune-stale',
        '--threads',"$threads")
    $manifestArgs = @('--roll-forward','Major',$translatorDll,'emit-base-manifest','--project',$project,'--out',$baseMan,
        '--functions-dir',$functions,'--translation-output-metadata',$metadata,'--region','P')
    if ($ItemFeverItems) {
        # The translation must know the combined module, and combining needs the game's functions from a translation's
        # manifest. Any earlier build has one; the first build of a new folder translates the game once more for it.
        $manifest = Join-Path $baseMan 'mkwii_base_manifest.json'
        if (!(Test-Path -LiteralPath $manifest)) {
            InvokeTool $dotnet.Source $translateArgs '02a_translate_first'
            InvokeTool $dotnet.Source $manifestArgs '03a_manifest_first'
        }
        Invoke-Kept $python ($combineArgs + @('--out',$retroPul,'--manifest',$manifest)) | ForEach-Object { Record ('combine_pul: ' + $_) }
        if ($LASTEXITCODE -ne 0) { throw 'combine_pul.py failed' }
        Record ($ModName + ' Code.pul made, SHA256 ' + (Get-FileHash -LiteralPath $retroPul -Algorithm SHA256).Hash.ToLowerInvariant())
    }
    InvokeTool $dotnet.Source $translateArgs '02_translate'
    InvokeTool $dotnet.Source $manifestArgs '03_manifest'
    if ($ModPack) {
        $retroOut = Join-Path $Repo $ModOut
        New-Item -ItemType Directory -Path $retroOut -Force | Out-Null
        $modArgs = @('--roll-forward','Major',$translatorDll,'translate-mod','--project',$project,'--profile',$ModProfile,
            '--base-manifest',(Join-Path $baseMan 'mkwii_base_manifest.json'),'--base-translation-output-metadata',$metadata,
            '--code-pul',$retroPul,'--mod-root',$ModPack,'--mod-name',$ModName,
            '--region','P','--out',$retroOut,'--prefer-cached-inputs','--emit-cpp','--threads',"$threads")
        if ($RetroRewind) { $modArgs += '--skip-retro-wfc' }
        InvokeTool $dotnet.Source $modArgs '03b_translate_mod'
    }
    InvokeTool $dotnet.Source @('--roll-forward','Major',$translatorDll,'generate-data-init','--project',$project) '04_data_init'
    $shardArgs = @('--roll-forward','Major',$translatorDll,'emit-build-shards','--project',$project,'--base-metadata',$metadata,
        '--base-functions-dir',$functions,'--native-source-dir',(Join-Path $Repo 'runtime\src'),'--out',$shards)
    if ($ModPack) {
        $shardArgs += @('--resolved-profile',(Join-Path $retroOut 'resolved_dispatch_profile.json'),'--retro-cpp-dir',(Join-Path $retroOut 'cpp'))
    }
    InvokeTool $dotnet.Source $shardArgs '05_shards'
    $cmake = Join-Path $Toolkit 'CMake\bin\cmake.exe'
    # Netplay matches games by the source they were built from (each PC builds its own exe, so the
    # exe files differ): git's ids of the folders that make the exe, so a docs-only commit keeps it.
    # A checkout with changes there (line endings aside) gets no id: netplay then compares the exe.
    $sourceId = ''
    # The version shown in the log and F10, and kept beside the staged game (play\version.txt): the number in VERSION.txt (a plain VERSION would be found as the C++ header <version>), and what git knows of the checkout.
    $versionName = [IO.File]::ReadAllText((Join-Path $Repo 'VERSION.txt')).Trim()
    if ($versionName -notmatch '^\d+\.\d+\.\d+(-beta\d+)?$') { throw "VERSION.txt must hold a number like 1.2.3 or 1.2.3-beta1, not '$versionName'." }
    $codePaths = @('Build-MKW100.ps1','aurora-main','patches','projects','runtime','translator')
    $gitTool = Get-Command git.exe -ErrorAction SilentlyContinue
    if ($gitTool) {
        # git warns about line endings on stderr; that must not stop the build.
        $savedPreference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        $trees = (& $gitTool.Source -C $Repo ls-tree HEAD -- @codePaths 2>$null | Out-String).Trim()
        & $gitTool.Source -C $Repo diff --quiet --ignore-cr-at-eol --ignore-submodules=dirty HEAD -- @codePaths 2>&1 | Out-Null
        $clean = $LASTEXITCODE -eq 0
        $checkout = (& $gitTool.Source -C $Repo log -1 --abbrev=7 '--format=%cs-%h' 2>$null | Out-String).Trim()
        if ($checkout -match '^\d{4}-\d\d-\d\d-[0-9a-f]+$') { $versionName += '+' + $checkout + $(if ($clean) { '' } else { '-changed' }) }
        $ErrorActionPreference = $savedPreference
        if ($clean -and $trees) {
            $bytes = [Text.Encoding]::UTF8.GetBytes(($trees -replace "`r", ''))
            $sha = [Security.Cryptography.SHA256]::Create()
            $sourceId = ([BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '').Substring(0, 16).ToLowerInvariant()
        }
    }
    Record ('Netplay build id: ' + $(if ($sourceId) { $sourceId } else { '(changed checkout: the exe hash)' }))
    $configure = Get-MkwNativeConfigureArguments `
        -SourceDirectory (Join-Path $Repo 'runtime') -BuildDirectory $NativeBuild `
        -Ninja (Join-Path $Toolkit 'Ninja\ninja.exe') `
        -CCompiler (Join-Path $bin 'x86_64-w64-mingw32-clang.exe') `
        -CxxCompiler (Join-Path $bin 'x86_64-w64-mingw32-clang++.exe') `
        -ResourceCompiler (Join-Path $bin 'x86_64-w64-mingw32-windres.exe') `
        -DependenciesDirectory (Join-Path $Repo 'Dependencies') -NativePrebuiltDirectory $prebuilt `
        -AdditionalArguments @('-DMKW_TRANSLATED_COMPILE_JOBS=4','-DMKW_X86_CPU_PROFILE=v3',('-DMKW_AURORA_DIR=' + $auroraDir.Replace('\','/')),('-DMKW100_SOURCE_ID=' + $sourceId),('-DMKW100_VERSION=' + $versionName))
    InvokeTool $cmake $configure '06_configure'
    $targets = @('WiiCompiled') + $(if ($ModPack) { @('RetroRewind') } else { @() })
    InvokeTool $cmake (@('--build',$NativeBuild,'--target') + $targets + @('--parallel',"$threads")) '07_compile'
    $builtExe = Join-Path $NativeBuild 'WiiCompiled.exe'
    Require $builtExe 'new mkw100 Windows executable'
    $sha = (Get-FileHash -LiteralPath $builtExe -Algorithm SHA256).Hash.ToLowerInvariant()
    @('BUILD_SUCCESS',('Executable: '+$builtExe),('SHA256: '+$sha),'Build cache is retained for all future changes') |
        Set-Content -LiteralPath $BuildMarker -Encoding UTF8
    [IO.File]::WriteAllText((Join-Path $NativeBuild 'version.txt'), $versionName)
    Record ('BUILD SUCCESS. New executable SHA256 ' + $sha)
    PackageBuildEvidence
    # The installer reads the exit code. Without this it would get the one left by the git check above,
    # which is not 0 in a folder downloaded as a zip (no git history) or with changed files.
    exit 0
} catch {
    $errorText = $_.Exception.Message
    Write-Host ('[mkw100] BUILD/PREFLIGHT FAILED: ' + $errorText) -ForegroundColor Red
    Save-BuildFailure $Logs $errorText $BuildTitle
    PackageBuildEvidence
    exit 1
}
