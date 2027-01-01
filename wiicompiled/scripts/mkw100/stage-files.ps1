# Shared by Install-MKW100.ps1, Update-MKW100.ps1 and previous-version.ps1: what belongs to the program
# in a play folder (a "stage"), and what is the player's. Dot-source it; it does nothing by itself.
# Saves, settings and recordings are never part of a version: they stay in UserData when versions change.

# The play folders of this checkout that hold a game.
function Get-PlayStages([string]$Repo) {
    return @(Get-ChildItem -LiteralPath $Repo -Directory -Filter 'play*' -ErrorAction SilentlyContinue |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'portable.txt') } | ForEach-Object { $_.FullName })
}

# Play folders of games that MKW100 no longer builds. Installing and updating never change, copy or
# delete anything in them.
$RetiredStages = @('play-ikw', 'play-fkw')
function Test-Retired([string]$Stage) { return (Split-Path -Leaf $Stage) -in $RetiredStages }

# One line for each of them that is there, for the end of an installation.
function Get-RetiredNotes([string]$Repo) {
    foreach ($stage in @(Get-PlayStages $Repo | Where-Object { Test-Retired $_ })) {
        $exe = @(Get-ChildItem -LiteralPath $stage -Filter '*.exe' -File)
        if ($exe.Count -eq 0) { continue }
        $name = Split-Path -Leaf $stage
        "The game in $name was not updated: MKW100 no longer builds it. It stays as it is, with its saves; start it with $name\$($exe[0].Name)."
    }
}

# A game running from one of these folders, or nothing.
function Get-RunningGames([string[]]$Stages) {
    $roots = @($Stages | ForEach-Object { [IO.Path]::GetFullPath($_).TrimEnd('\') + '\' })
    return @(Get-Process -ErrorAction SilentlyContinue | Where-Object {
        $path = $null
        try { $path = $_.Path } catch { }
        $path -and @($roots | Where-Object { $path.StartsWith($_, [StringComparison]::OrdinalIgnoreCase) }).Count -gt 0
    })
}

# A Python that runs, or nothing. Windows 11 comes with a python.exe on PATH that only opens the Microsoft Store,
# and python.org's installer leaves the py launcher even where its own folder is not on PATH.
$PythonHelp = 'Install Python from python.org with "Add python.exe to PATH" ticked (or run: winget install Python.Python.3.13), close this window and start again.'
function Find-Python {
    $preference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    # The Store's py.exe would otherwise download a Python by itself when it is only asked for one.
    $automatic = $env:PYTHON_MANAGER_AUTOMATIC_INSTALL
    $env:PYTHON_MANAGER_AUTOMATIC_INSTALL = 'false'
    try {
        foreach ($name in @('python.exe', 'py.exe')) {
            foreach ($tool in @(Get-Command $name -CommandType Application -All -ErrorAction SilentlyContinue)) {
                try {
                    # In hex: Python prints in Windows' code page and PowerShell reads in the console's, and the two
                    # have different numbers for the accent in C:\Users\J(o-umlaut)rg.
                    $hex = [string](@(& $tool.Source -I -c "import sys; print(sys.executable.encode('utf-8').hex() if sys.version_info >= (3, 8) else '')" 2>$null) | Select-Object -Last 1)
                    if ($LASTEXITCODE -ne 0 -or $hex -notmatch '^([0-9a-f]{2})+$') { continue }
                    $path = [Text.Encoding]::UTF8.GetString([byte[]]@([regex]::Matches($hex, '..') | ForEach-Object { [Convert]::ToByte($_.Value, 16) }))
                    if (Test-Path -LiteralPath $path) { return $path }
                } catch { }
            }
        }
    } finally {
        $ErrorActionPreference = $preference
        $env:PYTHON_MANAGER_AUTOMATIC_INSTALL = $automatic
    }
    return $null
}

# A folder as the player typed or dragged it, as a full path without a backslash at the end: Windows PowerShell 5.1
# hands "D:\My Packs\RetroRewind6\" to a program in a way that joins it with the next argument.
function Get-TypedPath([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path.Trim().Trim('"'))
    if ($full -eq [IO.Path]::GetPathRoot($full)) { return $full }
    return $full.TrimEnd('\')
}

# What a step of the installation printed, kept until the next step, so that build-logs\build_failure.txt can say why
# one failed: players send that file, and the window it was printed in is gone by then.
$KeptOutput = New-Object 'System.Collections.Generic.List[string]'

# Runs a program and passes its lines on, errors included; the caller asks $LASTEXITCODE. Windows PowerShell 5.1 makes
# an error record of each line of a program's error output, and 'Stop' would end the script at the first one.
function Invoke-Kept([string]$Executable, [string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    $KeptOutput.Clear()
    $global:LASTEXITCODE = 9009   # a program that is not there leaves the code of the one before it
    try {
        & $Executable @Arguments 2>&1 | ForEach-Object {
            $line = if ($_ -is [Management.Automation.ErrorRecord]) { [string]$_.TargetObject } else { [string]$_ }
            $KeptOutput.Add($line)
            $line
        }
    } catch { $KeptOutput.Add($_.Exception.Message); throw }
    if ($LASTEXITCODE -eq 0) { $KeptOutput.Clear() }
}

# A line for the files that are meant to be sent to others: without the name of the user's own folder, which is often a
# person's name. The tools write it in several ways: C:\Users\Jane, C:/Users/Jane, C$:/Users/Jane (ninja), C:\\Users\\Jane
# (Python), C:\Users\JANEDO~1, /c/Users/Jane (git), and with the letters of another code page.
function Hide-UserFolder([string]$Text) {
    if ($env:USERPROFILE) {
        $own = (($env:USERPROFILE.TrimEnd('\').Split('\') | ForEach-Object { [regex]::Escape($_) }) -join '[\\/]+') -replace '^([A-Za-z]):', '$1\$?:'
        $Text = $Text -replace ($own + '(?=$|[\\/:;,"''\s)\]])'), '%USERPROFILE%'
    }
    return $Text -replace '(?i)((?:[a-z]\$?:|/[a-z])[\\/]+Users[\\/]+)(?!Public[\\/])[^\\/:;,"'']+', '$1(you)'
}

# The failure file: the message, which version and what was being built, and the last lines of the step that failed.
function Save-BuildFailure([string]$Logs, [string]$Message, [string]$What) {
    $text = @(('BUILD_FAILED: ' + $Message), $What)
    $text = @($text | ForEach-Object { Hide-UserFolder $_ })
    $kept = @($KeptOutput | Where-Object { $_.Trim() } | Select-Object -Last 60 | ForEach-Object { Hide-UserFolder $_ } |
        ForEach-Object { '  ' + $_.Substring(0, [Math]::Min(400, $_.Length)) })
    if ($kept.Count -gt 0) { $text += @('What that step printed last:') + $kept }
    New-Item -ItemType Directory -Force -Path $Logs | Out-Null
    $text | Set-Content -LiteralPath (Join-Path $Logs 'build_failure.txt') -Encoding UTF8
}

# "MKW100 1.2.1, with Retro Rewind", for the logs.
function Get-BuildTitle([string]$Repo, [string]$ModName) {
    $file = Join-Path $Repo 'VERSION.txt'
    $version = if (Test-Path -LiteralPath $file) { ([string](Get-Content -LiteralPath $file -TotalCount 1)).Trim() } else { '(no VERSION.txt)' }
    return 'MKW100 ' + $version + $(if ($ModName) { ', with ' + $ModName } else { ', without a mod' })
}

$VersionFolders = @('rank_icons', 'mkw100_assets', 'wii_bootstrap')

function Get-VersionFiles([string]$Folder) {
    return @(Get-ChildItem -LiteralPath $Folder -File -Force | Where-Object {
        $_.Extension -in @('.exe', '.dll') -or $_.Name -in @('dsp_coef.bin', 'initial_pipeline_cache.db', 'version.txt') })
}

function Copy-Version([string]$From, [string]$To) {
    New-Item -ItemType Directory -Force $To | Out-Null
    # The exe last: a copy that was cut short has none and is not offered.
    $files = Get-VersionFiles $From
    foreach ($file in @($files | Where-Object { $_.Extension -ne '.exe' }) + @($files | Where-Object { $_.Extension -eq '.exe' })) {
        if ($file.Extension -eq '.exe') {
            foreach ($name in $VersionFolders) {
                $folder = Join-Path $From $name
                Wait-FolderFree { if (Test-Path -LiteralPath $folder) { Copy-Item -LiteralPath $folder -Destination $To -Recurse -Force -ErrorAction Stop } }
            }
        }
        Wait-FolderFree { Copy-Item -LiteralPath $file.FullName -Destination $To -Force -ErrorAction Stop }
    }
}

# Windows refuses to rename or delete a folder while any program has a file in it open: a virus scanner or
# OneDrive looking at the new files, or an Explorer window. That is mostly over in a moment, so try for a while.
$FolderWaitSeconds = 10
function Wait-FolderFree([scriptblock]$Do) {
    $until = [DateTime]::UtcNow.AddSeconds($FolderWaitSeconds)
    while ($true) {
        try { & $Do; return }
        catch {
            if ([DateTime]::UtcNow -ge $until) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
}

# Gives a folder inside a stage its final name. When it stays in use, its files are copied to that name instead.
function Rename-StageFolder([string]$Folder, [string]$NewName) {
    $target = Join-Path (Split-Path -Parent $Folder) $NewName
    if (Test-Path -LiteralPath $target) { throw "$target is there already." }
    try { Wait-FolderFree { Rename-Item -LiteralPath $Folder -NewName $NewName -ErrorAction Stop }; return } catch { }
    try { Copy-Item -LiteralPath $Folder -Destination $target -Recurse -Force -ErrorAction Stop }
    catch {
        Remove-Item -LiteralPath $target -Recurse -Force -ErrorAction SilentlyContinue
        throw "Another program is using the files in $Folder (a virus scanner, OneDrive or an open window?). Close it or wait a little, then try again. $($_.Exception.Message)"
    }
    # What can't be deleted now is deleted the next time.
    Remove-Item -LiteralPath $Folder -Recurse -Force -ErrorAction SilentlyContinue
}

# Deletes one of our own folders inside a stage; refuses anything else.
function Remove-StageFolder([string]$Stage, [string]$Name) {
    if ($Name -notmatch '^(previous|previous\.new|previous\.old)$') { throw "Not a version folder: $Name" }
    $path = Join-Path $Stage $Name
    if (!(Test-Path -LiteralPath $path)) { return }
    if ((Get-Item -LiteralPath $path -Force).LinkType) { throw "$path is a link; not touching it." }
    Wait-FolderFree { if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force -ErrorAction Stop } }
}

# Copies the game in $Stage to $Stage\previous before $NewExe replaces it. Installing the same exe
# again keeps the older one that is there.
function Save-PreviousVersion([string]$Stage, [string]$ExeName, [string]$NewExe) {
    $current = Join-Path $Stage $ExeName
    if (!(Test-Path -LiteralPath $current)) { return }
    if ((Get-FileHash -LiteralPath $current).Hash -eq (Get-FileHash -LiteralPath $NewExe).Hash) { return }
    Remove-StageFolder $Stage 'previous.new'
    Copy-Version $Stage (Join-Path $Stage 'previous.new')
    Remove-StageFolder $Stage 'previous'
    Rename-StageFolder (Join-Path $Stage 'previous.new') 'previous'
}

# Swaps the game in $Stage with the one in $Stage\previous, so doing it twice changes nothing.
function Switch-Version([string]$Stage) {
    $previous = Join-Path $Stage 'previous'
    if (!@(Get-ChildItem -LiteralPath $previous -Filter '*.exe' -File -ErrorAction SilentlyContinue)) { throw "No earlier version in $Stage." }
    Remove-StageFolder $Stage 'previous.new'
    Copy-Version $Stage (Join-Path $Stage 'previous.new')
    # A version.txt or exe the earlier version does not have must not stay behind.
    foreach ($file in Get-VersionFiles $Stage) {
        if ($file.Extension -ne '.dll') { Wait-FolderFree { if (Test-Path -LiteralPath $file.FullName) { Remove-Item -LiteralPath $file.FullName -Force -ErrorAction Stop } } }
    }
    Copy-Version $previous $Stage
    Remove-StageFolder $Stage 'previous.old'
    # Its files are in the stage now.
    Remove-StageFolder $Stage 'previous'
    Rename-StageFolder (Join-Path $Stage 'previous.new') 'previous'
}

function Get-StageVersion([string]$Folder) {
    $file = Join-Path $Folder 'version.txt'
    if (!(Test-Path -LiteralPath $file)) { return '' }
    $text = ([IO.File]::ReadAllText($file)).Trim()
    if ($text -match '^[0-9A-Za-z.+\-]{1,60}$') { return $text }
    return ''
}

# The NAND folder (saves) a stage uses, from its Config.toml; the installer's default without one.
function Get-StageNand([string]$Stage) {
    $default = Join-Path $Stage 'UserData\NAND'
    $config = Join-Path $Stage 'UserData\Config.toml'
    if (!(Test-Path -LiteralPath $config)) { return $default }
    $match = [regex]::Match([IO.File]::ReadAllText($config), '(?m)^\s*nand_root\s*=\s*(?:"((?:[^"\\]|\\.)*)"|''([^'']*)'')')
    if (!$match.Success) { return $default }
    $value = if ($match.Groups[1].Success) { $match.Groups[1].Value -replace '\\(.)', '$1' } else { $match.Groups[2].Value }
    if (!$value) { return $default }
    if (![IO.Path]::IsPathRooted($value)) { $value = Join-Path (Split-Path -Parent $config) $value }
    return [IO.Path]::GetFullPath($value)
}

function Test-Inside([string]$Path, [string]$Folder) {
    $root = [IO.Path]::GetFullPath($Folder).TrimEnd('\') + '\'
    return ([IO.Path]::GetFullPath($Path).TrimEnd('\') + '\').StartsWith($root, [StringComparison]::OrdinalIgnoreCase)
}

# Whether a file inside $Folder is really there: not by a link that leads to another program's files.
function Test-ReallyInside([string]$Path, [string]$Folder) {
    if (!(Test-Inside $Path $Folder)) { return $false }
    $root = [IO.Path]::GetFullPath($Folder).TrimEnd('\')
    for ($at = [IO.Path]::GetFullPath($Path).TrimEnd('\'); $at.Length -gt $root.Length; $at = Split-Path -Parent $at) {
        $item = Get-Item -LiteralPath $at -Force -ErrorAction SilentlyContinue
        if ($item -and ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return $false }
    }
    return $true
}

# Copies settings and saves of a stage to <Stage>\backups\<time> and keeps the newest $Keep of them.
# Returns the folder, or $null when there is nothing to copy.
function Backup-Stage([string]$Stage, [int]$Keep = 3) {
    $items = @('UserData\Config.toml', 'UserData\Miis', 'riivolution\save')
    $nand = Get-StageNand $Stage
    if (Test-Inside $nand $Stage) { $items += $nand.Substring([IO.Path]::GetFullPath($Stage).TrimEnd('\').Length + 1) }
    else { Write-Warning "The saves of $(Split-Path -Leaf $Stage) are in another folder and are not copied: $nand" }
    $items = @($items | Where-Object { Test-Path -LiteralPath (Join-Path $Stage $_) })
    if ($items.Count -eq 0) { return $null }
    $root = Join-Path $Stage 'backups'
    # What a copy that was cut short left behind. A leftover that is in use is no reason to stop: next time.
    foreach ($rest in @(Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d\.partial$' -and !$_.LinkType })) {
        Remove-Item -LiteralPath $rest.FullName -Recurse -Force -ErrorAction SilentlyContinue
    }
    $name = Get-Date -Format 'yyyy-MM-dd_HH-mm-ss'
    $partial = Join-Path $root "$name.partial"
    foreach ($item in $items) {
        $target = Join-Path $partial $item
        New-Item -ItemType Directory -Force (Split-Path -Parent $target) | Out-Null
        Copy-Item -LiteralPath (Join-Path $Stage $item) -Destination $target -Recurse -Force
    }
    Rename-StageFolder $partial $name
    # Only folders with our own kind of name are ever deleted.
    $all = @(Get-ChildItem -LiteralPath $root -Directory | Where-Object { $_.Name -match '^\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d$' -and !$_.LinkType } | Sort-Object Name -Descending)
    foreach ($old in @($all | Select-Object -Skip $Keep)) { Remove-Item -LiteralPath $old.FullName -Recurse -Force -ErrorAction SilentlyContinue }
    return (Join-Path $root $name)
}
