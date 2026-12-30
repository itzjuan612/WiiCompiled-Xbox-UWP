# Build the UWP (MSVC) WiiCompiled product. Sets the same UWP environment as
# configure-uwp-msvc.ps1 (the partial SDK needs INCLUDE/LIB/LIBPATH/PATH), then
# runs Ninja. Optional -Target to build a specific target (default: WiiCompiled).
[CmdletBinding()]
param(
    [string]$Workspace = 'C:\MKWii\wiicompiled',
    [string]$Toolchain = 'C:\MKWii\wiicompiled\Launcher\artifacts\portable-tools',
    [string]$BuildDir  = 'C:\MKWii\wiicompiled\native-build-uwp',
    [string]$Target    = 'WiiCompiled'
)
# NB: no $ErrorActionPreference='Stop' (CMake/MSVC write benign warnings to
# stderr that PowerShell would promote to terminating NativeCommandError).

function to-slash([string]$p) { return $p.Replace('\', '/') }

# --- MSVC + SDK roots (from UWPToolchainMSVC.cmake) -------------------------
function Get-MsvcRoot {
    if ($env:MKW_MSVC_ROOT) { return (to-slash ([IO.Path]::GetFullPath($env:MKW_MSVC_ROOT))) }
    $candidates = @(Get-ChildItem 'E:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*', 'C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*' -Directory -ErrorAction SilentlyContinue |
        ForEach-Object { $_.FullName } |
        Sort-Object { Split-Path $_ -Leaf } -Descending)
    if ($candidates.Count -eq 0) { throw 'No MSVC toolset found' }
    return (to-slash $candidates[0])
}
function Get-SdkRoot {
    if ($env:MKW_SDK_ROOT) { return (to-slash $env:MKW_SDK_ROOT) }
    foreach ($candidate in @('D:\WindowsSDK', 'C:\WindowsSDK')) {
        if (Test-Path (Join-Path $candidate 'Include')) { return (to-slash $candidate) }
    }
    throw 'Windows SDK root not found; set MKW_SDK_ROOT'
}
$msvcRoot = Get-MsvcRoot
$msvcWin  = $msvcRoot.Replace('/', '\')
$msvcBin  = "$msvcWin\bin\Hostx64\x64"
$msvcInc  = "$msvcWin\include"
$msvcLib  = "$msvcWin\lib\x64"
$sdkRoot  = Get-SdkRoot
$sdkWin   = $sdkRoot.Replace('/', '\')
$sdkVer   = if ($env:MKW_SDK_VER) { $env:MKW_SDK_VER } else { (Get-ChildItem (Join-Path $sdkWin 'Include') -Directory | Sort-Object Name -Descending | Select-Object -First 1).Name }
if (-not $sdkVer) { throw 'Windows SDK version not found; set MKW_SDK_VER' }
$sdkInc   = "$sdkWin\Include\$sdkVer"
$sdkLib   = "$sdkWin\Lib\$sdkVer"
$sdkBin   = "$sdkWin\bin\$sdkVer\x64"
$unimeta  = "$sdkWin\UnionMetadata\$sdkVer"

$env:MKW_MSVC_ROOT = $msvcRoot
$env:MKW_SDK_ROOT  = $sdkRoot
$env:MKW_SDK_VER   = $sdkVer
$env:MKW_MSCVINC   = 'C:/MKWii/msvc-junctions/inc'
$env:MKW_MSCVLIB   = 'C:/MKWii/msvc-junctions/lib'
$env:INCLUDE = @($msvcInc, "$sdkInc\ucrt", "$sdkInc\um", "$sdkInc\winrt", "$sdkInc\shared") -join ';'
$env:LIB     = @($msvcLib, "$sdkLib\ucrt\x64", "$sdkLib\um\x64") -join ';'
$env:LIBPATH = "$unimeta;$msvcLib;$sdkLib\ucrt\x64;$sdkLib\um\x64"
$env:WindowsSDKDir     = "$sdkWin\"
$env:WindowsSdkVersion = $sdkVer
$env:PATH  = "$msvcBin;$sdkBin;$env:PATH"

$cmake = Join-Path $Toolchain 'CMake\bin\cmake.exe'
$build = to-slash $BuildDir

Write-Host "Building $Target (UWP/MSVC)..."
& $cmake --build $build --config Release --target $Target
$exit = $LASTEXITCODE
Write-Host "Build exit code: $exit"
exit $exit
