[CmdletBinding()]
param(
    # A Mii file (.mii, .miigx, .mae, .rsd; 74 or 76 bytes) or an RFL_DB.dat. Its Miis are listed first.
    [string]$File,
    # Without the window: list the Miis found, or put the one with this number into the play folders.
    [switch]$List,
    [int]$Import = 0,
    # For tests: only this play folder, and no search in Dolphin's and WheelWizard's places.
    [string]$Stage,
    [switch]$NoSearch
)
# Your own Mii for MKW100. Shows the Miis of a file you pick and those Dolphin has, and copies the one you
# choose into MKW100's own Mii database (<play folder>\UserData\NAND\shared2\menu\FaceLib\RFL_DB.dat).
# You then choose it in the game: licence settings, Change Mii. Dolphin's and WheelWizard's files are only
# read; a play folder that is set up to use another program's saves is left alone.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
. (Join-Path $PSScriptRoot 'stage-files.ps1')
Add-Type -Path (Join-Path $PSScriptRoot 'MiiFiles.cs')
$DatabaseInNand = 'shared2\menu\FaceLib\RFL_DB.dat'

function Get-MiiSources {
    if ($NoSearch) { return @() }
    $users = @()
    if ($env:APPDATA) { $users += Join-Path $env:APPDATA 'Dolphin Emulator' }
    $documents = [Environment]::GetFolderPath('MyDocuments')
    if ($documents) { $users += Join-Path $documents 'Dolphin Emulator' }
    # WheelWizard keeps no Miis itself; it names the Dolphin user folder it works with.
    $wheel = if ($env:APPDATA) { Join-Path $env:APPDATA 'CT-MKWII\config.json' } else { '' }
    if ($wheel -and (Test-Path -LiteralPath $wheel)) {
        try {
            $json = Get-Content -LiteralPath $wheel -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($json.PSObject.Properties['UserFolderPath'] -and $json.UserFolderPath) { $users += [string]$json.UserFolderPath }
        } catch { Write-Verbose "WheelWizard's config can't be read: $($_.Exception.Message)" }
    }
    $found = @()
    foreach ($user in $users) {
        $nands = @(Join-Path $user 'Wii')
        $ini = Join-Path $user 'Config\Dolphin.ini'
        if (Test-Path -LiteralPath $ini) {
            $line = Select-String -LiteralPath $ini -Pattern '^\s*NANDRootPath\s*=\s*(.+?)\s*$' | Select-Object -First 1
            if ($line) { $nands += $line.Matches[0].Groups[1].Value }
        }
        foreach ($nand in $nands) {
            try { $path = [IO.Path]::GetFullPath((Join-Path $nand $DatabaseInNand)) } catch { continue }
            if ((Test-Path -LiteralPath $path) -and $found -notcontains $path) { $found += $path }
        }
    }
    return $found
}

# The Miis to choose from. $Problems gets a line for each file that can't be used.
function Get-Miis([string[]]$Paths, [Collections.Generic.List[string]]$Problems) {
    $seen = @{}
    foreach ($path in $Paths) {
        try {
            foreach ($mii in [Mkw100.MiiFiles]::Read($path)) {
                $key = [Convert]::ToBase64String($mii.Raw)
                if (!$seen.ContainsKey($key)) { $seen[$key] = $true; $mii }
            }
        } catch {
            $why = $_.Exception
            while ($why.InnerException) { $why = $why.InnerException }
            $Problems.Add("$(Split-Path -Leaf $path): $($why.Message)")
        }
    }
}

# Puts the Mii into every play folder; returns one line for each.
function Import-Mii($Mii) {
    $stages = @(Get-PlayStages $Repo)
    if ($Stage) { $stages = @([IO.Path]::GetFullPath($Stage)) }
    if ($stages.Count -eq 0) { throw 'There is no installed game here yet. Run Install-MKW100.cmd first.' }
    $running = @(Get-RunningGames $stages)
    if ($running.Count -gt 0) { throw "Close the game first ($($running[0].Path))." }
    foreach ($folder in $stages) {
        $name = Split-Path -Leaf $folder
        $nand = Get-StageNand $folder
        if (!(Test-ReallyInside (Join-Path $nand $DatabaseInNand) $folder)) { "${name}: left alone, its saves are in another program's folder ($nand)"; continue }
        try {
            [Mkw100.MiiFiles]::Import((Join-Path $nand $DatabaseInNand), $Mii)
            "${name}: done"
        } catch {
            $why = $_.Exception
            while ($why.InnerException) { $why = $why.InnerException }
            "${name}: NOT done. $($why.Message)"
        }
    }
}

function Describe-Body($Mii) {
    $tall = if ($Mii.Height -lt 43) { 'small' } elseif ($Mii.Height -lt 86) { 'medium' } else { 'tall' }
    $wide = if ($Mii.Weight -lt 43) { 'thin' } elseif ($Mii.Weight -lt 86) { 'medium' } else { 'wide' }
    return "$tall, $wide"
}

$problems = New-Object 'Collections.Generic.List[string]'
$paths = @()
if ($File) { $paths += [IO.Path]::GetFullPath($File.Trim('"')) }
$paths += @(Get-MiiSources)
$miis = @(Get-Miis $paths $problems)

if ($List -or $Import) {
    foreach ($problem in $problems) { Write-Warning $problem }
    if ($Import) {
        if ($Import -lt 1 -or $Import -gt $miis.Count) { Write-Host "There is no Mii number $Import."; exit 1 }
        $lines = @(Import-Mii $miis[$Import - 1])
        $lines | ForEach-Object { Write-Host $_ }
        if (@($lines | Where-Object { $_ -match ': done$' }).Count -eq 0) { exit 1 }
        Write-Host 'In the game: licence settings, Change Mii.'
        exit 0
    }
    for ($i = 0; $i -lt $miis.Count; ++$i) {
        $mii = $miis[$i]
        Write-Host ('{0,3}  {1,-10}  {2,-11}  {3,-15}  {4}' -f ($i + 1), $mii.Name, [Mkw100.MiiFiles]::Colours[$mii.Colour], (Describe-Body $mii), $mii.Source)
    }
    if ($miis.Count -eq 0) { Write-Host 'No Miis found.' }
    exit 0
}

# --- the window -------------------------------------------------------------------------------------

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$swatches = @('#D21E14', '#FF6E19', '#FFD820', '#78D220', '#007830', '#0A48B4', '#3CAADE', '#F55A7D', '#7328AD', '#483818', '#E0E0E0', '#181814')

$form = New-Object Windows.Forms.Form
$form.Text = 'MKW100: my Mii'
$form.StartPosition = 'CenterScreen'
$form.ClientSize = New-Object Drawing.Size 640, 430
$form.MinimumSize = New-Object Drawing.Size 520, 360
$form.Font = New-Object Drawing.Font 'Segoe UI', 9.5

$intro = New-Object Windows.Forms.Label
$intro.SetBounds(12, 10, 616, 40)
$intro.Anchor = 'Top, Left, Right'
$intro.Text = "Choose your Mii. It is copied into MKW100; Dolphin's and WheelWizard's files are only read."

$view = New-Object Windows.Forms.ListView
$view.SetBounds(12, 54, 616, 286)
$view.Anchor = 'Top, Bottom, Left, Right'
$view.View = 'Details'
$view.FullRowSelect = $true
$view.MultiSelect = $false
$view.HideSelection = $false
foreach ($column in @(@('Name', 140), @('Favourite colour', 130), @('Body', 130), @('From', 190))) { [void]$view.Columns.Add($column[0], $column[1]) }
$images = New-Object Windows.Forms.ImageList
foreach ($hex in $swatches) {
    $bitmap = New-Object Drawing.Bitmap 16, 16
    $canvas = [Drawing.Graphics]::FromImage($bitmap)
    $canvas.Clear([Drawing.ColorTranslator]::FromHtml($hex))
    $canvas.DrawRectangle([Drawing.Pens]::Gray, 0, 0, 15, 15)
    $canvas.Dispose()
    $images.Images.Add($bitmap)
}
$view.SmallImageList = $images

$message = New-Object Windows.Forms.Label
$message.SetBounds(12, 346, 616, 40)
$message.Anchor = 'Bottom, Left, Right'

$open = New-Object Windows.Forms.Button
$open.SetBounds(12, 390, 170, 30)
$open.Anchor = 'Bottom, Left'
$open.Text = 'Open a Mii file...'
$use = New-Object Windows.Forms.Button
$use.SetBounds(342, 390, 170, 30)
$use.Anchor = 'Bottom, Right'
$use.Text = 'Use this Mii'
$use.Enabled = $false
$close = New-Object Windows.Forms.Button
$close.SetBounds(522, 390, 106, 30)
$close.Anchor = 'Bottom, Right'
$close.Text = 'Close'
$close.DialogResult = 'Cancel'
$form.CancelButton = $close
$form.Controls.AddRange(@($intro, $view, $message, $open, $use, $close))

function Add-Rows([object[]]$New, [bool]$Select) {
    foreach ($mii in $New) {
        $row = New-Object Windows.Forms.ListViewItem $mii.Name, $mii.Colour
        [void]$row.SubItems.Add([Mkw100.MiiFiles]::Colours[$mii.Colour])
        [void]$row.SubItems.Add((Describe-Body $mii))
        $from = if ($mii.Source -like "*\$DatabaseInNand") { 'Dolphin' } else { Split-Path -Leaf $mii.Source }
        [void]$row.SubItems.Add($from)
        $row.ToolTipText = $mii.Source
        $row.Tag = $mii
        [void]$view.Items.Add($row)
        if ($Select) { $view.SelectedItems.Clear(); $row.Selected = $true; $row.EnsureVisible(); $Select = $false }
    }
}
$view.ShowItemToolTips = $true
Add-Rows $miis ($miis.Count -eq 1 -or [bool]$File)
$message.Text = if ($problems.Count -gt 0) { $problems[0] } elseif ($miis.Count -eq 0) { 'No Miis were found on this PC. Open a Mii file you have (.mii, .miigx, .mae, .rsd or RFL_DB.dat).' } else { '' }
$use.Enabled = $view.SelectedItems.Count -gt 0

$view.Add_SelectedIndexChanged({ $use.Enabled = $view.SelectedItems.Count -gt 0 })
$open.Add_Click({
    $dialog = New-Object Windows.Forms.OpenFileDialog
    $dialog.Filter = 'Wii Miis|*.mii;*.miigx;*.mae;*.rsd;*.rcd;RFL_DB.dat|All files|*.*'
    if ($dialog.ShowDialog($form) -eq 'OK') {
        $why = New-Object 'Collections.Generic.List[string]'
        $more = @(Get-Miis @($dialog.FileName) $why)
        Add-Rows $more $true
        $message.Text = if ($why.Count -gt 0) { $why[0] } elseif ($more.Count -eq 0) { 'There is no usable Mii in this file.' } else { '' }
    }
    $dialog.Dispose()
})
$use.Add_Click({
    if ($view.SelectedItems.Count -eq 0) { return }
    $mii = $view.SelectedItems[0].Tag
    try {
        $lines = @(Import-Mii $mii)
        $good = @($lines | Where-Object { $_ -match ': done$' }).Count -gt 0
        $text = ($lines -join "`n") + $(if ($good) { "`n`nNow start the game and choose $($mii.Name): licence settings, Change Mii." } else { '' })
        [void][Windows.Forms.MessageBox]::Show($form, $text, 'MKW100', 'OK', $(if ($good) { 'Information' } else { 'Warning' }))
    } catch {
        [void][Windows.Forms.MessageBox]::Show($form, $_.Exception.Message, 'MKW100', 'OK', 'Warning')
    }
})
[void]$form.ShowDialog()
$form.Dispose()
