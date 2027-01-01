# Does build-logs\build_failure.txt say why a step failed? Runs small programs that fail on purpose; builds nothing.
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\mkw100\test-build-errors.ps1
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'stage-files.ps1')
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$work = Join-Path ([IO.Path]::GetTempPath()) ('mkw100-build-errors-' + $PID)
New-Item -ItemType Directory -Path $work | Out-Null
$script:failed = 0
function Check([string]$What, [bool]$Right) {
    Write-Host ($(if ($Right) { 'ok    ' } else { 'WRONG ' }) + $What)
    if (!$Right) { $script:failed++ }
}
function Failure { [IO.File]::ReadAllText((Join-Path $work 'build_failure.txt')) }
try {
    $python = Find-Python
    if (!$python) { throw "This test needs Python. $PythonHelp" }
    $program = Join-Path $work 'step.py'

    # Python in a folder with letters that no code page, or only some, have: python.org's installer puts it below C:\Users\<name>.
    $before = $env:PATH
    try {
        foreach ($name in @(('J' + [char]0xF6 + 'rg'), ('Jos' + [char]0xE9), ([string][char]0x418 + [char]0x432 + [char]0x430 + [char]0x43D), 'Jane Doe')) {
            $own = Join-Path $work $name
            & $python -I -m venv --without-pip $own
            $env:PATH = (Join-Path $own 'Scripts') + ';' + $before
            Check "Python is found in the folder of a user named $name" ((Find-Python) -ieq (Join-Path $own 'Scripts\python.exe'))
        }
    } finally { $env:PATH = $before }

    # A typed folder with a backslash at its end reaches the program as one argument, and the next one stays its own.
    [IO.File]::WriteAllText($program, "import sys`nprint('|'.join(sys.argv[1:]))`n")
    foreach ($typed in @(($work + '\My Packs\RetroRewind6\'), ('"' + $work + '\My Packs\RetroRewind6\" '), ($work.Replace('\', '/') + '/My Packs/RetroRewind6/'))) {
        $lines = @(Invoke-Kept $python @('-I', $program, '--rr-pack', (Get-TypedPath $typed), '--if-pack', 'x'))
        Check "a folder typed as $typed" ($lines[0] -ceq ('--rr-pack|' + $work + '\My Packs\RetroRewind6|--if-pack|x'))
    }
    Check 'a drive stays a drive' ((Get-TypedPath 'D:\') -ceq 'D:\')

    # A step that prints to both outputs, with an empty line, and fails.
    [IO.File]::WriteAllText($program, "import sys, os`nprint('first line', flush=True)`nprint('the real reason', file=sys.stderr)`nprint('', file=sys.stderr)`nprint('second line of it in ' + os.path.expanduser('~') + '\\Downloads', file=sys.stderr)`nsys.exit(3)`n")
    $lines = @(Invoke-Kept $python @('-I', $program))
    Check 'the script goes on after error output, and the exit code is the program''s' ($LASTEXITCODE -eq 3)
    Check 'all four lines are passed on' ($lines.Count -eq 4 -and $lines -contains 'the real reason' -and $lines -contains '')
    Save-BuildFailure $work 'step.py failed' (Get-BuildTitle $repo 'Retro Rewind')
    $text = Failure
    Check 'the failure file has message, version and reason' ($text -match 'BUILD_FAILED: step\.py failed' -and $text -match 'MKW100 \d+\.\d+\.\d+.*, with Retro Rewind' -and $text -match 'the real reason')
    Check 'it does not name the user''s folder' ($text -match '%USERPROFILE%' -and $text -notmatch [regex]::Escape($env:USERPROFILE))

    # The user's own folder, in the spellings the tools use. The name is made up; the last ones must stay as they are.
    $profileFolder = $env:USERPROFILE
    try {
        $env:USERPROFILE = 'C:\Users\Jane Doe'
        $accent = 'C:/Users/J' + [char]0xC3 + [char]0xB6 + 'rg/mkw100/x.cpp:1:1: error: no'
        foreach ($case in @(
            @('C:\Users\Jane Doe\mkw100\a.cpp(3): error', '%USERPROFILE%\mkw100\a.cpp(3): error'),
            @('C:/Users/Jane Doe/mkw100/x.cpp:12:3: error: no', '%USERPROFILE%/mkw100/x.cpp:12:3: error: no'),
            @('c:/users/jane doe/mkw100', '%USERPROFILE%/mkw100'),
            @('-IC:/Users/Jane Doe/mkw100/include', '-I%USERPROFILE%/mkw100/include'),
            @('build C$:/Users/Jane Doe/mkw100/x.obj', 'build %USERPROFILE%/mkw100/x.obj'),
            @("No such file: 'C:\\Users\\Jane Doe\\pack\\Code.pul'", "No such file: '%USERPROFILE%\\pack\\Code.pul'"),
            @('in "C:\Users\Jane Doe"', 'in "%USERPROFILE%"'),
            @('C:\Users\JANEDO~1\AppData\Local\Temp\x', 'C:\Users\(you)\AppData\Local\Temp\x'),
            @('/c/Users/Jane Doe/mkw100', '/c/Users/(you)/mkw100'),
            @($accent, 'C:/Users/(you)/mkw100/x.cpp:1:1: error: no'),
            @('C:\Users\Jane Doerr\x', 'C:\Users\(you)\x'),
            @('C:\Users\Public\Documents\x', 'C:\Users\Public\Documents\x'),
            @('D:\Games\mkw100\users.txt: error', 'D:\Games\mkw100\users.txt: error'),
            @('', ''))) {
            $got = Hide-UserFolder $case[0]
            Check ('user folder: ' + $case[1]) ($got -ceq $case[1])
            if ($got -cne $case[1]) { Write-Host ('      got ' + $got) }
        }
    } finally { $env:USERPROFILE = $profileFolder }

    # A step that works leaves nothing behind for a later failure.
    [IO.File]::WriteAllText($program, "import sys`nprint('only a note', file=sys.stderr)`n")
    $lines = @(Invoke-Kept $python @('-I', $program))
    Save-BuildFailure $work 'something else failed' 'MKW100'
    Check 'the lines of a step that worked are not given as the reason' ($LASTEXITCODE -eq 0 -and $lines[0] -eq 'only a note' -and (Failure) -notmatch 'only a note')

    # A program that is not there must stop the build, not count as a success.
    $stopped = $false
    try { Invoke-Kept (Join-Path $work 'nothing.exe') @('x') | Out-Null } catch { $stopped = $true }
    Check 'a missing program stops the script, and the exit code is not 0' ($stopped -and $LASTEXITCODE -ne 0 -and $KeptOutput.Count -gt 0)

    # git, with a patch that cannot fit.
    $git = Get-Command git.exe -ErrorAction SilentlyContinue
    if ($git) {
        [IO.File]::WriteAllText((Join-Path $work 'bad.patch'), "--- a/nothing.txt`n+++ b/nothing.txt`n@@ -1 +1 @@`n-old`n+new`n")
        Invoke-Kept $git.Source @('-C', $repo, 'apply', '--check', (Join-Path $work 'bad.patch')) | Out-Null
        Check 'git''s own reason is kept' ($LASTEXITCODE -ne 0 -and ($KeptOutput -join "`n") -match 'nothing\.txt')
    }

    # The build script's own way of running the long steps, taken from it as it is.
    $syntax = [Management.Automation.Language.Parser]::ParseFile((Join-Path $repo 'Build-MKW100.ps1'), [ref]$null, [ref]$null)
    $tools = @($syntax.FindAll({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -in 'InvokeTool', 'Record' }, $true))
    foreach ($tool in $tools) { . ([scriptblock]::Create($tool.Extent.Text)) }
    $BuildLog = Join-Path $work 'build_steps.txt'
    Record ('Incremental fork cache: ' + $env:USERPROFILE + '\mkw100\native-build-win') 6>$null
    Check 'build_steps.txt does not name the user''s folder either' ($tools.Count -eq 2 -and ([IO.File]::ReadAllText($BuildLog)).Trim() -ceq '[mkw100] Incremental fork cache: %USERPROFILE%\mkw100\native-build-win')
    $Repo = $repo; $Logs = $work
    [IO.File]::WriteAllText($program, "print('x.cpp:1:1: error: the first mistake')`nfor i in range(200): print('[%d/200] Building y.cpp' % i)`nprint('z' * 5000)`nraise SystemExit(1)`n")
    $message = ''
    try { InvokeTool $python @('-I', $program) '07_compile' 6>$null } catch { $message = $_.Exception.Message }
    Save-BuildFailure $work $message 'MKW100'
    $text = Failure
    Check 'a compiler error far above the end is in the file' ($message -match '07_compile failed with exit 1' -and $text -match 'the first mistake' -and $text -match '\[199/200\]')
    # The PC is busy and the script comes late: the step is over already, and Windows has no exit code for it any more.
    $script:late = 0
    function Start-Process { param($FilePath, $ArgumentList, [switch]$NoNewWindow, [switch]$PassThru, $WorkingDirectory, $RedirectStandardOutput, $RedirectStandardError)
        $one = Microsoft.PowerShell.Management\Start-Process @PSBoundParameters
        if ($script:late-- -gt 0) { Start-Sleep -Milliseconds 700 }
        $one
    }
    foreach ($times in 2, 99) {
        $script:late = $times; $message = ''
        [IO.File]::WriteAllText($program, "raise SystemExit(7)`n")
        try { InvokeTool $python @('-I', $program) '08_at_once' 6>$null } catch { $message = $_.Exception.Message }
        Check ("a step that fails at once is no success when the script comes late ($times times)") ($message -match "08_at_once failed with exit $(if ($times -eq 2) { '7' } else { '-1' })")
    }
    Remove-Item function:Start-Process
    Check 'very long lines are cut' ((@($text -split "`r?`n") | Measure-Object -Property Length -Maximum).Maximum -le 402)
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
if ($script:failed) { Write-Host "$script:failed WRONG"; exit 1 }
Write-Host 'ALL RIGHT'
