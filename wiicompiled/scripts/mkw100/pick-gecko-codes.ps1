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
# The player's own names, and which text list names which .gct. Not a code list: the installer doesn't read it.
$NamesFile = Join-Path $Repo 'GeckoCodes\picked\names.json'
. (Join-Path $PSScriptRoot 'stage-files.ps1')   # Find-Python
$python = Find-Python
if (!$python) { Write-Host "Python is needed for Gecko codes. $PythonHelp"; exit 1 }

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
        $script:pickerText = (& $python -I (Join-Path $PSScriptRoot 'gecko_pick.py') @Arguments 2>&1 | Out-String).Trim()
        return $LASTEXITCODE
    } finally { $ErrorActionPreference = $saved }
}
# The codes ticked before this list was read: last time's, or a moment ago (Use-Names).
$script:Before = $Picked
$own = @{ names = @{}; lists = @{} }
if (Test-Path -LiteralPath $NamesFile) {
    try {
        $read = Get-Content -LiteralPath $NamesFile -Raw -Encoding UTF8 | ConvertFrom-Json
        foreach ($part in @('names', 'lists')) {
            if ($read.PSObject.Properties[$part]) { foreach ($p in $read.$part.PSObject.Properties) { $own[$part][$p.Name] = [string]$p.Value } }
        }
    } catch { Write-Host "Your own names can't be read: $NamesFile" }
}
function Save-Names {
    New-Item -ItemType Directory -Force (Split-Path -Parent $NamesFile) | Out-Null
    [IO.File]::WriteAllText($NamesFile, ($own | ConvertTo-Json -Depth 4), (New-Object Text.UTF8Encoding $false))
}
function Get-ListArguments([string]$Path) {
    $arguments = @('--codes', $Path, '--picked', $script:Before, '--own-names', $NamesFile)
    if ($own.lists.ContainsKey($Path) -and (Test-Path -LiteralPath $own.lists[$Path])) { $arguments += @('--names', $own.lists[$Path]) }
    return $arguments
}
function Read-List([string]$Path) {
    $out = Join-Path $temp 'list.json'
    $code = Invoke-Picker (@('list', '--out', $out) + (Get-ListArguments $Path) + $gameArgs)
    if ($code -ne 0) { throw "This list can't be read: $pickerText" }
    return Get-Content -LiteralPath $out -Raw -Encoding UTF8 | ConvertFrom-Json
}

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
# Ticked: code id -> true. The rows on screen are only a part of the list (search, filters).
$state = @{ Path = ''; Build = $false; List = $null; Ticked = @{}; Filling = $false; DoubleClick = $false }

$form = New-Object Windows.Forms.Form
$form.StartPosition = 'CenterScreen'
$form.ClientSize = New-Object Drawing.Size 900, 600
$form.MinimumSize = New-Object Drawing.Size 760, 460
$form.Font = New-Object Drawing.Font 'Segoe UI', 9.5

function Add-Control([string]$Type, [int]$X, [int]$Y, [int]$Width, [int]$Height, [string]$Anchor, [string]$Text = '') {
    $control = New-Object "Windows.Forms.$Type"
    $control.SetBounds($X, $Y, $Width, $Height)
    $control.Anchor = $Anchor
    $control.Text = $Text
    $form.Controls.Add($control)
    return $control
}
$intro = Add-Control Label 12 10 876 22 'Top, Left, Right' 'Open a code list you downloaded for the European game (RMCP01) and tick the codes you want.'
# Only for a .gct: what it lacks, and where the names are.
$gctText = Add-Control Label 12 36 690 40 'Top, Left, Right'
$gctText.BackColor = [Drawing.SystemColors]::Info
$gctText.ForeColor = [Drawing.SystemColors]::InfoText
$gctText.Padding = New-Object Windows.Forms.Padding 6, 2, 6, 2
$gctText.TextAlign = 'MiddleLeft'
$namesButton = Add-Control Button 708 36 180 40 'Top, Right' 'Get names from a list...'

$searchText = Add-Control Label 12 85 56 24 'Top, Left' 'Search:'
$search = Add-Control TextBox 68 82 230 26 'Top, Left'
$onlyGood = Add-Control CheckBox 312 83 190 24 'Top, Left' 'Only codes that work'
$advanced = Add-Control CheckBox 506 83 190 24 'Top, Left' 'Advanced: single parts'
$all = Add-Control Button 708 81 86 28 'Top, Right' 'Tick all'
$none = Add-Control Button 802 81 86 28 'Top, Right' 'Tick none'

$view = Add-Control ListView 12 114 876 346 'Top, Bottom, Left, Right'
$view.View = 'Details'
$view.CheckBoxes = $true
$view.FullRowSelect = $true
$view.MultiSelect = $false
$view.HideSelection = $false
$view.ShowItemToolTips = $true
foreach ($column in @(@('Code', 330), @('Works', 100), @('Good to know', 300), @('List', 120))) { [void]$view.Columns.Add($column[0], $column[1]) }

$details = Add-Control TextBox 12 468 876 84 'Bottom, Left, Right'
$details.Multiline = $true
$details.ReadOnly = $true
$details.ScrollBars = 'Vertical'

$openFile = Add-Control Button 12 560 150 30 'Bottom, Left' 'Open a list...'
$hint = Add-Control Label 172 566 330 22 'Bottom, Left' 'Double-click a code to give it your own name.'
$hint.ForeColor = [Drawing.SystemColors]::GrayText
$build = Add-Control Button 552 560 220 30 'Bottom, Right' $(if ($NoBuild) { 'Save the ticked codes' } else { 'Build with the ticked codes' })
$close = Add-Control Button 782 560 106 30 'Bottom, Right' 'Close'
$close.DialogResult = 'Cancel'
$form.CancelButton = $close

function Get-Codes { if ($state.List) { @($state.List.codes) } else { @() } }
function Show-Count {
    $count = $state.Ticked.Count  # asked for every row, so no walk over the codes
    $build.Enabled = $count -gt 0
    $form.Text = "MKW100: Gecko codes ($count ticked)"
}
function Get-Parts([int]$Count) { if ($Count -eq 1) { '1 part' } else { "$Count parts" } }
function Set-GroupText($Row) {
    $parts = @($Row.Tag.parts)
    $on = @($parts | Where-Object { $state.Ticked[$_.id] }).Count
    $Row.SubItems[2].Text = if ($on -gt 0 -and $on -lt $parts.Count) { "$on of $(Get-Parts $parts.Count) ticked (see Advanced)" }
        elseif ($Row.Tag.bad -gt 0) { "$(Get-Parts $parts.Count) of $($parts.Count + $Row.Tag.bad); the others can't be used" } else { Get-Parts $parts.Count }
    return $parts.Count -gt 0 -and $on -eq $parts.Count
}
# One row for a code; Tag is the code, or for all nameless parts of a .gct together its parts.
function Add-Row($Tag, [string]$Name, [string]$Works, [string]$About, [string]$Source, [bool]$Usable, [bool]$Checked) {
    $row = New-Object Windows.Forms.ListViewItem $Name
    $row.Tag = $Tag
    foreach ($text in @($Works, $About, $Source)) { [void]$row.SubItems.Add($text) }
    if (!$Usable) { $row.ForeColor = [Drawing.SystemColors]::GrayText }
    if ($About) { $row.ToolTipText = $About }
    $row.Checked = $Checked
    [void]$view.Items.Add($row)
    return $row
}
function Show-Rows {
    $words = @($search.Text.ToLowerInvariant().Split(' ') | Where-Object { $_ })
    $state.Filling = $true
    $view.BeginUpdate()
    try {
        $view.Items.Clear()
        foreach ($code in @(Get-Codes)) {
            if ($code.nameless -and !$advanced.Checked) { continue }
            if ($onlyGood.Checked -and (!$code.works -or $code.other_region)) { continue }
            $hay = "$($code.name) $($code.listed_name) $($code.source) $($code.does)".ToLowerInvariant()
            if (@($words | Where-Object { !$hay.Contains($_) }).Count) { continue }
            $works = if (!$code.works) { 'no' } elseif ($code.other_region) { 'other region?' } elseif ($code.clash) { 'not with all' } else { 'yes' }
            $about = if (!$code.works) { $code.plain } elseif ($code.other_region) { 'looks like a code for another region' }
                elseif ($code.clash) { 'clashes with another code in the list' } elseif ($code.does) { $code.does_short } else { '' }
            [void](Add-Row $code $code.name $works $about $code.source $code.works ([bool]$state.Ticked[$code.id]))
        }
        foreach ($file in @($(if ($state.List) { $state.List.gct }))) {
            if ($advanced.Checked) { continue }
            $mine = @(Get-Codes | Where-Object { $_.nameless -and $_.source -eq $file })
            if ($mine.Count -eq 0) { continue }
            $named = @(Get-Codes | Where-Object { !$_.nameless -and $_.source -eq $file }).Count
            $parts = @($mine | Where-Object { $_.works })
            $name = if ($named) { "Everything without a name in $file" } else { "Everything that works in $file" }
            $hay = $name.ToLowerInvariant()
            if (@($words | Where-Object { !$hay.Contains($_) }).Count) { continue }
            if ($onlyGood.Checked -and $parts.Count -eq 0) { continue }
            $tag = [pscustomobject]@{ parts = $parts; bad = $mine.Count - $parts.Count; name = $name }
            $row = Add-Row $tag $name $(if ($parts.Count) { 'yes' } else { 'no' }) ' ' $file ($parts.Count -gt 0) $false
            $row.Checked = Set-GroupText $row
        }
    } finally { $view.EndUpdate(); $state.Filling = $false }
    Show-Count
}
function Show-GctText {
    $files = @($(if ($state.List) { $state.List.gct }))
    $gctText.Visible = $namesButton.Visible = $advanced.Visible = $files.Count -gt 0
    # Without a .gct the rows below move up into its place.
    $move = $(if ($files.Count) { 114 } else { 68 }) - $view.Top
    foreach ($control in @($searchText, $search, $onlyGood, $advanced, $all, $none)) { $control.Top += $move }
    $view.SetBounds($view.Left, $view.Top + $move, $view.Width, $view.Height - $move)
    if ($files.Count -eq 0) { return }
    $mine = @(Get-Codes | Where-Object { $files -contains $_.source })
    $nameless = @($mine | Where-Object { $_.nameless }).Count
    $what = $files -join ', '
    $gctText.Text = if ($nameless -eq 0) { "$what holds no names; all $($mine.Count) codes in it got theirs from your text list." }
        elseif ($nameless -lt $mine.Count) { "$what holds no names. $($mine.Count - $nameless) codes got theirs from your text list; $(Get-Parts $nameless) still without one." }
        else { "$what holds no names; the .txt or Dolphin .ini of the same list shows them." }
    $advanced.Visible = $nameless -gt 0
}
function Open-List([string]$Path) {
    $form.UseWaitCursor = $true
    $details.Text = "Reading $Path ..."
    $form.Refresh()
    try { $list = Read-List $Path } catch { $details.Text = $_.Exception.Message; return $false } finally { $form.UseWaitCursor = $false }
    $state.List = $list
    $state.Path = $Path
    $state.Ticked = @{}
    foreach ($code in @($list.codes)) { if ($code.picked) { $state.Ticked[$code.id] = $true } }
    # Only some parts of a .gct were ticked: show them, or it would look as if nothing was.
    $parts = @($list.codes | Where-Object { $_.nameless -and $_.works })
    $on = @($parts | Where-Object { $state.Ticked[$_.id] }).Count
    $advanced.Checked = $on -gt 0 -and $on -lt $parts.Count
    if ($view.Columns.Count -gt 3) { $view.Columns[3].Width = if (@($list.codes | ForEach-Object { $_.source } | Select-Object -Unique).Count -gt 1) { 120 } else { 0 } }
    $view.Columns[2].Width = $view.ClientSize.Width - $view.Columns[0].Width - $view.Columns[1].Width - $view.Columns[3].Width -
        [Windows.Forms.SystemInformation]::VerticalScrollBarWidth - 4
    Show-GctText
    $good = @($list.codes | Where-Object { $_.works }).Count
    $kind = if (@($list.codes | Where-Object { $_.nameless }).Count) { 'codes and parts of codes' } else { 'codes' }
    $details.Text = (@("$good of $(@($list.codes).Count) $kind in $Path can be used.") + @($list.messages)) -join "`r`n"
    Show-Rows
    return $true
}
function Set-Name($Code, [string]$Name) {
    $Name = $Name.Trim()
    if (!$Name -or $Name -eq $Code.listed_name) { $own.names.Remove($Code.id); $Code.name = $Code.listed_name }
    else { $own.names[$Code.id] = $Name; $Code.name = $Name }
    $Code.nameless = $Code.piece -and $Code.name -eq $Code.listed_name
    Save-Names
}

# A double-click renames a row; Windows would also turn its tick over.
$view.Add_MouseDown({ param($sender, $e) $state.DoubleClick = $e.Clicks -gt 1 })
$view.Add_MouseUp({ $state.DoubleClick = $false })
$view.Add_ItemCheck({
    param($sender, $e)
    if ($state.Filling) { return }
    if ($state.DoubleClick) { $e.NewValue = $e.CurrentValue; return }
    $tag = $view.Items[$e.Index].Tag
    if ($tag.PSObject.Properties['parts']) { if (@($tag.parts).Count -eq 0) { $e.NewValue = 'Unchecked' } }
    elseif (!$tag.works) { $e.NewValue = 'Unchecked' }
})
$view.Add_ItemChecked({
    param($sender, $e)
    if ($state.Filling) { return }
    $tag = $e.Item.Tag
    $codes = if ($tag.PSObject.Properties['parts']) { @($tag.parts) } else { @($tag) }
    foreach ($code in $codes) { if ($e.Item.Checked -and $code.works) { $state.Ticked[$code.id] = $true } else { $state.Ticked.Remove($code.id) } }
    if ($tag.PSObject.Properties['parts']) { [void](Set-GroupText $e.Item) }
    Show-Count
})
$view.Add_DoubleClick({
    if ($view.SelectedItems.Count -eq 0) { return }
    $tag = $view.SelectedItems[0].Tag
    if ($tag.PSObject.Properties['parts'] -or !$tag.works) { return }
    $view.LabelEdit = $true
    $view.SelectedItems[0].BeginEdit()
})
$view.Add_AfterLabelEdit({
    param($sender, $e)
    $view.LabelEdit = $false
    if ($null -eq $e.Label) { return }
    $code = $view.Items[$e.Item].Tag
    Set-Name $code $e.Label
    if ($code.name -ne $e.Label) { $e.CancelEdit = $true; $view.Items[$e.Item].Text = $code.name }
})
$view.Add_SelectedIndexChanged({
    if ($view.SelectedItems.Count -eq 0) { return }
    $code = $view.SelectedItems[0].Tag
    if ($code.PSObject.Properties['parts']) {
        $text = @($code.name, 'This takes every part of the file that MKW100 can use. Without names nobody can tell which parts belong together.')
        if ($code.bad) { $text += "Left out because MKW100 can't use it: $(Get-Parts $code.bad). A code that needs such a part won't work properly." }
        $details.Text = $text -join "`r`n"
        return
    }
    $text = @([string]$code.name)
    if ($code.name -ne $code.listed_name) { $text += "Your own name. In the list: $($code.listed_name)" }
    if ($code.nameless) { $text += 'A part of a file without names. It can be half of a code: ticked alone it may do nothing, or harm.' }
    if ($code.does) { $text += "As far as its lines tell, it $($code.does)." }
    if (!$code.works) {
        $text += "Can't be used: it $($code.plain)."
        if (@($code.blanks).Count) { $text += 'The list says about it:'; $text += @($code.blanks | ForEach-Object { "    $_" }) }
        elseif ($code.plain -like '*blanks*') { $text += "The list doesn't say what belongs there." }
        $text += "For people who write codes: $($code.why)"
    }
    if ($code.other_region) { $text += 'This looks like a code for another region. It would change the wrong places; get the one for RMCP01.' }
    if ($code.clash) { $text += "It $($code.clash)." }
    foreach ($note in @($code.notes)) { $text += "Note: $note" }
    $details.Text = $text -join "`r`n"
})
$search.Add_TextChanged({ Show-Rows })
$onlyGood.Add_CheckedChanged({ Show-Rows })
$advanced.Add_CheckedChanged({ if ($state.List) { $details.Text = ''; Show-Rows } })
# Both go over the rows on screen, so "Tick all" after a search takes only what was found.
$all.Add_Click({ foreach ($row in @($view.Items)) { $row.Checked = $true } })
$none.Add_Click({
    foreach ($row in @($view.Items)) {
        $row.Checked = $false
        $tag = $row.Tag
        if ($tag.PSObject.Properties['parts']) { foreach ($part in @($tag.parts)) { $state.Ticked.Remove($part.id) }; [void](Set-GroupText $row) }
    }
    Show-Count
})
function Get-ListFile([string]$Filter) {
    $dialog = New-Object Windows.Forms.OpenFileDialog
    $dialog.Filter = $Filter
    $file = if ($dialog.ShowDialog($form) -eq 'OK') { $dialog.FileName } else { '' }
    $dialog.Dispose()
    return $file
}
function Write-Ticked([string]$File) {
    $ids = Join-Path $temp 'ids.txt'
    [IO.File]::WriteAllLines($ids, [string[]]@(Get-Codes | Where-Object { $state.Ticked[$_.id] } | ForEach-Object { $_.id }))
    return Invoke-Picker (@('write', '--pick', $ids, '--out', $File) + (Get-ListArguments $state.Path))
}
function Use-Names([string]$File) {
    $previous = if ($own.lists.ContainsKey($state.Path)) { $own.lists[$state.Path] } else { $null }
    $nameless = @(Get-Codes | Where-Object { $_.nameless }).Count
    # A part ticked a moment ago ticks the code it turns out to belong to.
    $now = Join-Path $temp 'ticked-now.txt'
    [void](Write-Ticked $now)
    $own.lists[$state.Path] = $File
    $script:Before = $now
    if (!(Open-List $state.Path)) { return }
    if (@(Get-Codes | Where-Object { $_.nameless }).Count -lt $nameless) { Save-Names; return }
    if ($previous) { $own.lists[$state.Path] = $previous } else { $own.lists.Remove($state.Path) }
    [void](Open-List $state.Path)  # the rows as the earlier list has them again: their ids are what gets written
    $details.Text = "No code of $File is in $($state.Path). Is it the same list, for the same game?`r`n" + $details.Text
}
$openFile.Add_Click({
    $file = Get-ListFile 'Code lists|*.txt;*.ini;*.gct|All files|*.*'
    if ($file) { $search.Text = ''; $script:Before = $Picked; [void](Open-List $file) }
})
$namesButton.Add_Click({
    $file = Get-ListFile 'Code lists with names|*.txt;*.ini|All files|*.*'
    if ($file) { Use-Names $file }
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
    if ((Write-Ticked $Picked) -ne 0) { $details.Text = $pickerText; return }
    $state.Build = $true
    $form.Close()
})

if (!$Codes) { $Codes = Join-Path $Repo 'GeckoCodes'; if (!(Test-Path -LiteralPath $Codes)) { $Codes = '' } }
Show-GctText
Show-Count
if ($Codes) { [void](Open-List ([IO.Path]::GetFullPath($Codes.Trim('"')))) }
[void]$form.ShowDialog()
$form.Dispose()
Remove-Item -LiteralPath $temp -Recurse -Force
if (!$state.Build) { exit 0 }
Write-Host "Picked codes: $Picked"
if ($NoBuild) { exit 0 }
& (Join-Path $PSHOME 'powershell.exe') -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo 'Install-MKW100.ps1') -GeckoCodes $Picked
exit $LASTEXITCODE
