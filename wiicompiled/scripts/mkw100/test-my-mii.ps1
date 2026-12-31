# Tests my-mii.ps1 and MiiFiles.cs with made-up Miis in a new, empty folder:
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\mkw100\test-my-mii.ps1 -Work G:\tmp\mii-test
# -Database <file>: also takes a Mii from a real RFL_DB.dat, which is only read.
param([Parameter(Mandatory)][string]$Work, [string]$Database)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if (Test-Path -LiteralPath $Work) { throw "Choose a folder that does not exist yet: $Work" }
New-Item -ItemType Directory $Work | Out-Null
Add-Type -Path (Join-Path $PSScriptRoot 'MiiFiles.cs')
$script:failed = 0
function Check([bool]$Good, [string]$What) {
    if ($Good) { Write-Host "ok    $What" } else { Write-Host "FAIL  $What" -ForegroundColor Red; $script:failed++ }
}
function Run([string[]]$Arguments) {
    $ErrorActionPreference = 'Continue'
    $script:text = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'my-mii.ps1') @Arguments 2>&1 | Out-String
    $script:status = $LASTEXITCODE
}
function New-Mii([string]$Name, [int]$Id) {
    $d = New-Object byte[] 74
    $d[1] = 5 -shl 1                                   # blue
    for ($i = 0; $i -lt $Name.Length; ++$i) { $d[2 + 2 * $i] = [int]$Name[$i] -shr 8; $d[3 + 2 * $i] = [int]$Name[$i] -band 255 }
    $d[0x16] = 64; $d[0x17] = 64
    $d[0x18] = 0x80; $d[0x1A] = $Id -shr 8; $d[0x1B] = $Id -band 255; $d[0x1C] = 7
    $d[0x21] = 4                                       # does not mingle
    $d[0x27] = 0xA2; $d[0x26] = 0x08                   # eyebrows at a place that is allowed
    return ,$d
}
function Throws([scriptblock]$Do, [string]$Like) { try { & $Do; return $false } catch { return "$_" -like $Like } }

$play = Join-Path $Work 'play'
$nand = Join-Path $play 'UserData\NAND'
New-Item -ItemType Directory $nand | Out-Null
$db = Join-Path $nand 'shared2\menu\FaceLib\RFL_DB.dat'
$one = Join-Path $Work 'one.mii'
[IO.File]::WriteAllBytes($one, (New-Mii ([string][char]0xC4 + 'nna') 1))
$common = @('-NoSearch', '-Stage', $play)

Run ($common + @('-File', $one, '-Import', '1'))
$got = @([Mkw100.MiiFiles]::Read($db))
Check ($status -eq 0 -and $got.Count -eq 1 -and $got[0].Name -ceq ([string][char]0xC4 + 'nna') -and $got[0].Colour -eq 5) 'a Mii goes into a new database'
Check ((Get-Item $db).Length -eq 779968) 'the database has the right size'
Run ($common + @('-File', $one, '-Import', '1'))
Check ($status -eq 0 -and @([Mkw100.MiiFiles]::Read($db)).Count -eq 1) 'the same Mii again does not come twice'
$changed = New-Mii 'Anna2' 1
[IO.File]::WriteAllBytes($one, $changed)
Run ($common + @('-File', $one, '-Import', '1'))
$got = @([Mkw100.MiiFiles]::Read($db))
Check ($got.Count -eq 1 -and $got[0].Name -eq 'Anna2' -and (Test-Path "$db.bak")) 'a changed Mii replaces its old self, with a copy of the old file'

$store = New-Object byte[] 76
(New-Mii 'Store' 2).CopyTo($store, 0)
$crc = [Mkw100.MiiFiles]::Checksum($store, 74)
$store[74] = $crc -shr 8; $store[75] = $crc -band 255
$two = Join-Path $Work 'two.rsd'
[IO.File]::WriteAllBytes($two, $store)
Run ($common + @('-File', $two, '-Import', '1'))
Check ($status -eq 0 -and @([Mkw100.MiiFiles]::Read($db)).Count -eq 2) 'a file with a checksum works, the other Mii stays'
$store[5] = $store[5] -bxor 1
[IO.File]::WriteAllBytes($two, $store)
Check (Throws { [Mkw100.MiiFiles]::Read($two) } '*damaged*') 'a wrong checksum is refused'
$bad = New-Mii 'Bad' 3; $bad[0x22] = 0xFE
[IO.File]::WriteAllBytes($two, $bad)
Check (Throws { [Mkw100.MiiFiles]::Read($two) } '*hair*') 'values out of range are refused'
[IO.File]::WriteAllBytes($two, (New-Object byte[] 96))
Check (Throws { [Mkw100.MiiFiles]::Read($two) } '*3DS*') 'a 3DS Mii is named as one'

$full = [Mkw100.MiiFiles]::NewDatabase()
for ($i = 1; $i -le 100; ++$i) { [IO.File]::WriteAllBytes($two, (New-Mii "M$i" $i)); $full = [Mkw100.MiiFiles]::With($full, @([Mkw100.MiiFiles]::Read($two))[0]) }
[IO.File]::WriteAllBytes($two, (New-Mii 'Extra' 101))
$extra = @([Mkw100.MiiFiles]::Read($two))[0]
Check (Throws { [Mkw100.MiiFiles]::With($full, $extra) } '*100 Miis*') 'a full database is left alone'
$before = [IO.File]::ReadAllBytes($db); $broken = $before.Clone(); $broken[100] = $broken[100] -bxor 1
[IO.File]::WriteAllBytes($db, $broken)
Run ($common + @('-File', $two, '-Import', '1'))
Check ($status -eq 1 -and $text -match 'damaged' -and [IO.File]::ReadAllBytes($db)[100] -eq $broken[100]) 'a damaged database is left alone'
[IO.File]::WriteAllBytes($db, $before)

$other = Join-Path $Work 'dolphin\Wii'
New-Item -ItemType Directory $other | Out-Null
[IO.File]::WriteAllText((Join-Path $play 'UserData\Config.toml'), "[paths]`nnand_root = `"$($other.Replace('\','/'))`"`n")
Run ($common + @('-File', $two, '-Import', '1'))
Check ($status -eq 1 -and $text -match 'left alone' -and @(Get-ChildItem $other).Count -eq 0) "another program's saves are left alone"
# The same behind a link: the settings name the game's own folder, which leads to Dolphin's.
$linked = Join-Path $Work 'play-linked'
New-Item -ItemType Directory (Join-Path $linked 'UserData') | Out-Null
New-Item -ItemType Junction -Path (Join-Path $linked 'UserData\NAND') -Target $other | Out-Null
[IO.File]::WriteAllText((Join-Path $linked 'portable.txt'), '')
Run @('-NoSearch', '-Stage', $linked, '-File', $two, '-Import', '1')
Check ($status -eq 1 -and $text -match 'left alone' -and @(Get-ChildItem $other).Count -eq 0) "another program's saves behind a link are left alone"

if ($Database) {
    $hash = (Get-FileHash -LiteralPath $Database).Hash
    $real = @([Mkw100.MiiFiles]::Read($Database))
    Check ($real.Count -gt 0) "the real database is read ($($real.Count) Mii(s))"
    $copy = [Mkw100.MiiFiles]::NewDatabase()
    foreach ($mii in $real) { $copy = [Mkw100.MiiFiles]::With($copy, $mii) }
    $whole = [IO.File]::ReadAllBytes($Database)
    Check ([Linq.Enumerable]::SequenceEqual([byte[]]$copy, [byte[]]$whole)) 'a database made here from its Miis is the same, byte for byte'
    Check ((Get-FileHash -LiteralPath $Database).Hash -eq $hash) 'the real database is unchanged'
}
if ($failed) { Write-Host "$failed test(s) failed"; Write-Host $text; exit 1 }
Write-Host 'All Mii tests passed.'
