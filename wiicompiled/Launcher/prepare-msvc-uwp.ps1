# Prepare the MSVC UWP build environment (idempotent).
#
# The MSVC toolchain lives under "E:\Program Files\Microsoft Visual Studio\...".
# Its include and lib\x64 dirs contain spaces, which CMake's Ninja FLAGS string
# cannot carry (Ninja word-splits on whitespace, shredding the path into bogus
# source-file tokens). UWPToolchainMSVC.cmake therefore references the MSVC
# include/lib via *space-free junctions*:
#     C:\MKWii\msvc-junctions\inc  ->  <MSVC>\include
#     C:\MKWii\msvc-junctions\lib  ->  <MSVC>\lib\x64
# This script creates those junctions (idempotent) and can also be used to
# repoint them when a newer MSVC toolset is installed.
$ErrorActionPreference = 'Stop'

function Get-MsvcRoot {
    if ($env:MKW_MSVC_ROOT) { return $env:MKW_MSVC_ROOT }
    $candidates = @(Get-ChildItem 'E:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*' -Directory -ErrorAction SilentlyContinue |
        ForEach-Object { $_.FullName } |
        Sort-Object { Split-Path $_ -Leaf } -Descending)
    if ($candidates.Count -eq 0) { throw 'No MSVC toolset found under E:\Program Files\Microsoft Visual Studio' }
    return $candidates[0]
}

$msvcRoot = Get-MsvcRoot
$inc = Join-Path $msvcRoot 'include'
$lib = Join-Path $msvcRoot 'lib\x64'

if (-not (Test-Path $inc)) { throw "MSVC include dir missing: $inc" }
if (-not (Test-Path $lib)) { throw "MSVC lib dir missing: $lib" }

function ensure-junction([string]$link, [string]$target) {
    if (Test-Path $link) {
        $item = Get-Item $link -Force
        if ($item.LinkType -eq 'Junction' -or $item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            $current = @($item.Target)[0]
            if ($current -eq $target) {
                Write-Host "Junction exists: $link -> $current"
                return
            }
            [IO.Directory]::Delete($link)
        } else {
            throw "$link exists but is not a junction; remove it first"
        }
    }
    New-Item -ItemType Junction -Path $link -Target $target | Out-Null
    Write-Host "Created junction: $link -> $target"
}

New-Item -ItemType Directory -Force -Path 'C:\MKWii\msvc-junctions' | Out-Null
ensure-junction 'C:\MKWii\msvc-junctions\inc' $inc
ensure-junction 'C:\MKWii\msvc-junctions\lib' $lib

# Sanity-check the key files the toolchain relies on through the junctions.
$checks = @(
    'C:\MKWii\msvc-junctions\inc\vcruntime.h',
    'C:\MKWii\msvc-junctions\inc\optional',
    'C:\MKWii\msvc-junctions\inc\excpt.h',
    'C:\MKWii\msvc-junctions\inc\vccorlib.h',
    'C:\MKWii\msvc-junctions\lib\libvcruntime.lib',
    'C:\MKWii\msvc-junctions\lib\libcmt.lib'
)
$fail = 0
foreach ($c in $checks) {
    if (Test-Path $c) { Write-Host "OK   $c" } else { Write-Host "MISS $c"; $fail = 1 }
}
if ($fail) { throw "MSVC junction verification failed" }
Write-Host "prepare-msvc-uwp: MSVC junctions ready"
