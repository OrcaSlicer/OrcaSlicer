<#
.SYNOPSIS
    Tests the native process helper that build_win.ps1 runs CMake and Ninja through.

.DESCRIPTION
    Three regressions are covered. An argument containing a space must reach
    the child as one argument, or CMake reads C:\Program as the compiler. A
    blank first output line must not stop the reader; the reader used
    Task.Factory.StartNew, which faults in Windows PowerShell for lack of a
    runspace, so the log stayed empty and a full pipe could block the child.
    A step that exits 0 must return instead of falling through to the failure
    path. The resource monitor must record samples under the category names the
    summary prints.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$here = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
. (Join-Path $here '..\build_win_steps\build_win_console_output.ps1')
. (Join-Path $here '..\build_win_steps\build_win_orchestrator.ps1')

$failures = New-Object System.Collections.Generic.List[string]
function Assert-Equal {
    param($Expected, $Actual, [string]$Message)
    if ($Expected -ne $Actual) {
        $failures.Add("$Message`n    expected: [$Expected]`n    actual:   [$Actual]")
    }
}

Write-Host 'argument quoting'
Assert-Equal 'plain' (ConvertTo-ProcessArgument 'plain') 'a plain argument is unchanged'
Assert-Equal '"Ninja Multi-Config"' (ConvertTo-ProcessArgument 'Ninja Multi-Config') 'an argument with a space is quoted'
Assert-Equal '"-DCMAKE_C_COMPILER=C:\Program Files\LLVM\bin\clang-cl.exe"' (ConvertTo-ProcessArgument '-DCMAKE_C_COMPILER=C:\Program Files\LLVM\bin\clang-cl.exe') 'a compiler path with spaces stays one argument'
Assert-Equal '"a\"b"' (ConvertTo-ProcessArgument 'a"b') 'an embedded quote is escaped'
Assert-Equal '"C:\Program Files\\"' (ConvertTo-ProcessArgument 'C:\Program Files\') 'a trailing backslash is doubled inside the quotes'
Assert-Equal '"a\\\"b"' (ConvertTo-ProcessArgument 'a\"b') 'a backslash before a quote is doubled and the quote escaped'

Write-Host 'streaming and exit code'
$child = Join-Path $env:TEMP ("orca-buildstep-child-{0}.ps1" -f [guid]::NewGuid())
$logPath = Join-Path $env:TEMP ("orca-buildstep-{0}.log" -f [guid]::NewGuid())
Set-Content -LiteralPath $child -Encoding ascii -Value @'
Write-Output ''
[Console]::Error.WriteLine('STDERR-LINE')
foreach ($a in $args) { Write-Output ('ARG[' + $a + ']') }
exit 1
'@
$global:BuildStarted = Get-Date
$threw = $false
try {
    Invoke-BuildStep -Label 'test' -LogPath $logPath -Command 'powershell.exe' `
        -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $child, 'Ninja Multi-Config', '-DCMAKE_C_COMPILER=C:\Program Files\LLVM\bin\clang-cl.exe') `
        -MaxRetries 0
} catch {
    $threw = $true
}
$logged = if (Test-Path $logPath) { @(Get-Content -LiteralPath $logPath) } else { @() }
if (-not $threw) { $failures.Add('a non-zero exit must throw') }
if ($logged.Count -eq 0) { $failures.Add('the blank first line must not stop the reader; the log is empty') }
foreach ($expected in @('ARG[Ninja Multi-Config]', 'ARG[-DCMAKE_C_COMPILER=C:\Program Files\LLVM\bin\clang-cl.exe]')) {
    if (-not ($logged -match [regex]::Escape($expected))) { $failures.Add("the log is missing: $expected") }
}
if (-not ($logged -match 'STDERR-LINE')) { $failures.Add('the log is missing stderr; the error pipe may still block the child') }
Remove-Item $child, $logPath -Force -ErrorAction SilentlyContinue

Write-Host 'success path'
$okChild = Join-Path $env:TEMP ("orca-buildstep-ok-{0}.ps1" -f [guid]::NewGuid())
$okLog = Join-Path $env:TEMP ("orca-buildstep-ok-{0}.log" -f [guid]::NewGuid())
Set-Content -LiteralPath $okChild -Encoding ascii -Value @'
Write-Output 'configure done'
exit 0
'@
try {
    Invoke-BuildStep -Label 'ok' -LogPath $okLog -Command 'powershell.exe' `
        -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $okChild) `
        -MaxRetries 0
} catch {
    $failures.Add("a zero exit must not throw: $_")
}
$okLogged = if (Test-Path $okLog) { @(Get-Content -LiteralPath $okLog) } else { @() }
if (-not ($okLogged -match [regex]::Escape('configure done'))) { $failures.Add('the success log is missing its output line') }
Remove-Item $okChild, $okLog -Force -ErrorAction SilentlyContinue

Write-Host 'resource samples'
Start-ResourceMonitor -IntervalSeconds 1
# A background job can take several seconds to start its PowerShell child
# when the machine is busy; wait for a sample instead of a fixed sleep.
$deadline = (Get-Date).AddSeconds(20)
do {
    Start-Sleep -Milliseconds 500
    $pending = @(Receive-Job -Job $global:ResourceMonitorJob -Keep -ErrorAction SilentlyContinue)
} while ($pending.Count -eq 0 -and (Get-Date) -lt $deadline)
Stop-ResourceMonitor
if (-not $global:ResourceCategories -or $global:ResourceCategories.Count -ne 4) {
    $failures.Add('the resource summary has no tool categories to print')
}
if (-not $global:ResourceSamples -or @($global:ResourceSamples).Count -eq 0) {
    $failures.Add('the resource sampler emitted no samples')
} elseif (@($global:ResourceSamples[0].Cores).Count -ne 4) {
    $failures.Add('a resource sample does not have one core count per category')
}

if ($failures.Count -gt 0) {
    Write-Host ''
    foreach ($f in $failures) { Write-Host "FAIL: $f" -ForegroundColor Red }
    exit 1
}
Write-Host ''
Write-Host 'All native process helper tests passed.' -ForegroundColor Green
exit 0
