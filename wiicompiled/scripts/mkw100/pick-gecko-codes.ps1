[CmdletBinding()]
param(
    # Your code list (.txt, .ini, .gct) or a folder of them. Default: the GeckoCodes folder of this checkout.
    [string]$Codes,
    # Only write the picked list; don't start the installer.
    [switch]$NoBuild
)
# Shows the codes of a list you downloaded, says which ones MKW100 can use, and builds the game with the
# ones you tick (Install-MKW100.ps1 -GeckoCodes, docs/mkw100/gecko-codes.md). MKW100 downloads no codes.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$Picked = Join-Path $Repo 'GeckoCodes\picked\my-codes.txt'
$python = Get-Command python.exe -ErrorAction SilentlyContinue
if (!$python) { Write-Host 'Python is needed for Gecko codes. Install it (winget install Python.Python.3.13), open a new window and try again.'; exit 1 }

# With the player's own game files a code can be compared with the game; without them it is still checked.
$gameArgs = @('--map', (Join-Path $Repo 'projects\mkwii\MAP.txt'), '--natives', (Join-Path $Repo 'runtime\src'),
    '--sites', (Join-Path $Repo 'projects\mkwii\mkw100\array-sites.txt'), '--sites', (Join-Path $Repo 'projects\mkwii\mkw100\player-slot-sites.txt'))
$options = Join-Path $Repo 'install-options.json'
$saved = $null
if (Test-Path -LiteralPath $options) {
    $saved = Get-Content -LiteralPath $options -Raw | ConvertFrom-Json
    if ($saved.PSObject.Properties['InstallRoot'] -and $saved.InstallRoot) {
        $assets = Join-Path $saved.InstallRoot 'BuildWorkspace\Assets'
        $dol = Join-Path $assets 'main.dol'; $rel = Join-Path $assets 'StaticR.rel'
        if ((Test-Path -LiteralPath $dol) -and (Test-Path -LiteralPath $rel)) { $gameArgs += @('--dol', $dol, '--rel', $rel) }
    }
}
$temp = Join-Path ([IO.Path]::GetTempPath()) ('mkw100-gecko-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $temp | Out-Null

function Invoke-Picker([string[]]$Arguments) {
    $saved = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $script:pickerText = (& $python.Source -I (Join-Path $PSScriptRoot 'gecko_pick.py') @Arguments 2>&1 | Out-String).Trim()
        return $LASTEXITCODE
    } finally { $ErrorActionPreference = $saved }
}
function Read-List([string]$Path) {
    $out = Join-Path $temp 'list.json'
    $code = Invoke-Picker (@('list', '--codes', $Path, '--out', $out, '--picked', $Picked) + $gameArgs)
    if ($code -ne 0) { throw "This list can't be read: $pickerText" }
    return Get-Content -LiteralPath $out -Raw -Encoding UTF8 | ConvertFrom-Json
}

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$state = @{ Path = ''; Build = $false }

$form = New-Object Windows.Forms.Form
$form.Text = 'MKW100: Gecko codes'
$form.StartPosition = 'CenterScreen'
$form.ClientSize = New-Object Drawing.Size 760, 520
$form.MinimumSize = New-Object Drawing.Size 620, 420
$form.Font = New-Object Drawing.Font 'Segoe UI', 9.5

$intro = New-Object Windows.Forms.Label
$intro.SetBounds(12, 10, 736, 40)
$intro.Anchor = 'Top, Left, Right'
$intro.Text = 'Open a code list you downloaded for the European game (RMCP01) and tick the codes you want. Grey codes can''t be used; click one to see why.'

$view = New-Object Windows.Forms.ListView
$view.SetBounds(12, 54, 736, 330)
$view.Anchor = 'Top, Bottom, Left, Right'
$view.View = 'Details'
$view.CheckBoxes = $true
$view.FullRowSelect = $true
$view.MultiSelect = $false
$view.HideSelection = $false
foreach ($column in @(@('Code', 420), @('Works', 130), @('List', 160))) { [void]$view.Columns.Add($column[0], $column[1]) }

$details = New-Object Windows.Forms.TextBox
$details.SetBounds(12, 390, 736, 84)
$details.Anchor = 'Bottom, Left, Right'
$details.Multiline = $true
$details.ReadOnly = $true
$details.ScrollBars = 'Vertical'

$openFile = New-Object Windows.Forms.Button
$openFile.SetBounds(12, 480, 150, 30)
$openFile.Anchor = 'Bottom, Left'
$openFile.Text = 'Open a list...'
$build = New-Object Windows.Forms.Button
$build.SetBounds(412, 480, 220, 30)
$build.Anchor = 'Bottom, Right'
$build.Text = if ($NoBuild) { 'Save the ticked codes' } else { 'Build with the ticked codes' }
$close = New-Object Windows.Forms.Button
$close.SetBounds(642, 480, 106, 30)
$close.Anchor = 'Bottom, Right'
$close.Text = 'Close'
$close.DialogResult = 'Cancel'
$form.CancelButton = $close
$form.Controls.AddRange(@($intro, $view, $details, $openFile, $build, $close))

function Show-Count {
    $count = @($view.CheckedItems).Count
    $build.Enabled = $count -gt 0
    $form.Text = "MKW100: Gecko codes ($count ticked)"
}
function Open-List([string]$Path) {
    $form.UseWaitCursor = $true
    try { $list = Read-List $Path } catch { $details.Text = $_.Exception.Message; return } finally { $form.UseWaitCursor = $false }
    $state.Path = $Path
    $view.BeginUpdate()
    $view.Items.Clear()
    foreach ($code in @($list.codes)) {
        $row = New-Object Windows.Forms.ListViewItem ([string]$code.name)
        $row.Tag = $code
        $works = if (!$code.works) { 'no' } elseif ($code.other_region) { 'other region?' } elseif ($code.clash) { 'not with all' } else { 'yes' }
        [void]$row.SubItems.Add($works)
        [void]$row.SubItems.Add([string]$code.source)
        if (!$code.works) { $row.ForeColor = [Drawing.SystemColors]::GrayText }
        [void]$view.Items.Add($row)
        if ($code.picked) { $row.Checked = $true }
    }
    $view.EndUpdate()
    $good = @($list.codes | Where-Object { $_.works }).Count
    $text = @("$good of $(@($list.codes).Count) codes in $Path can be used.") + @($list.messages)
    $details.Text = $text -join "`r`n"
    Show-Count
}

$view.Add_ItemCheck({
    param($sender, $e)
    if (!$view.Items[$e.Index].Tag.works) { $e.NewValue = 'Unchecked' }
})
$view.Add_ItemChecked({ Show-Count })
$view.Add_SelectedIndexChanged({
    if ($view.SelectedItems.Count -eq 0) { return }
    $code = $view.SelectedItems[0].Tag
    $text = @([string]$code.name)
    if (!$code.works) { $text += "Can't be used: $($code.why)" }
    if ($code.other_region) { $text += 'This looks like a code for another region. It would change the wrong places; get the one for RMCP01.' }
    if ($code.clash) { $text += "It $($code.clash)." }
    foreach ($note in @($code.notes)) { $text += "Note: $note" }
    $details.Text = $text -join "`r`n"
})
$openFile.Add_Click({
    $dialog = New-Object Windows.Forms.OpenFileDialog
    $dialog.Filter = 'Code lists|*.txt;*.ini;*.gct|All files|*.*'
    if ($dialog.ShowDialog($form) -eq 'OK') { Open-List $dialog.FileName }
    $dialog.Dispose()
})
$build.Add_Click({
    $other = @()
    foreach ($name in @('RetroRewind', 'ItemFever', 'SplitScreen8')) {
        if ($saved -and $saved.PSObject.Properties[$name] -and $saved.$name) { $other += $name }
    }
    if ($other.Count -gt 0 -and !$NoBuild) {
        $question = "This folder builds one mod at a time, now $($other -join ', '). With Gecko codes it builds the game with codes instead. " +
            'The mod you have stays playable, but gets no more updates until you choose it again. Go on?'
        if ([Windows.Forms.MessageBox]::Show($form, $question, 'MKW100', 'YesNo', 'Question') -ne 'Yes') { return }
    }
    $ids = Join-Path $temp 'ids.txt'
    [IO.File]::WriteAllLines($ids, [string[]]@($view.CheckedItems | ForEach-Object { $_.Tag.id }))
    if ((Invoke-Picker @('write', '--codes', $state.Path, '--pick', $ids, '--out', $Picked)) -ne 0) { $details.Text = $pickerText; return }
    $state.Build = $true
    $form.Close()
})

if (!$Codes) { $Codes = Join-Path $Repo 'GeckoCodes'; if (!(Test-Path -LiteralPath $Codes)) { $Codes = '' } }
Show-Count
if ($Codes) { Open-List ([IO.Path]::GetFullPath($Codes.Trim('"'))) }
[void]$form.ShowDialog()
$form.Dispose()
Remove-Item -LiteralPath $temp -Recurse -Force
if (!$state.Build) { exit 0 }
Write-Host "Picked codes: $Picked"
if ($NoBuild) { exit 0 }
& (Join-Path $PSHOME 'powershell.exe') -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo 'Install-MKW100.ps1') -GeckoCodes $Picked
exit $LASTEXITCODE
