<#
.SYNOPSIS
    End-to-end cache verification: two clean build-tree builds, checking ccache
    auto-detection and reuse.

.DESCRIPTION
    Runs ./build_win.ps1 twice with -Clean and no -Cache option:
      1. Clean tree, cold or warm ccache - the build must succeed, auto-enable
         ccache when it finds it, and compile objects through ccache
      2. Clean tree again, now warmed by build 1 - hits must dominate and
         misses stay near zero

    Verifies orca-slicer.exe exists after both builds. Exits 0 on pass, 1 on
    fail, and skips (0) when ccache is not installed because there is then no
    cache to verify.
#>
[CmdletBinding()]
param(
    [string]$Config = "Release",
    [string]$Arch,
    [ValidateRange(0, 64)]
    [int]$MaxJobs = 4
)

$ErrorActionPreference = 'Stop'
$here = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
$repoRoot = Split-Path -Parent (Split-Path -Parent $here)
. (Join-Path $here '..\build_win_steps\build_win_console_output.ps1')
. (Join-Path $here '..\build_win_steps\build_win_orchestrator.ps1')
. (Join-Path $here '..\build_win_steps\build_win_prerequisites.ps1')
. (Join-Path $here '..\build_win_steps\build_win_build_layout_resolver.ps1')
. (Join-Path $here '..\build_win_steps\build_win_dependency_tasks.ps1')
. (Join-Path $here '..\build_win_steps\build_win_toolchain_resolver.ps1')

# The same lookup build_win.ps1's auto-detection uses when -Cache is omitted.
$ccache = Get-CompilerCachePath -Ninja
if (-not $ccache) {
    Write-Host 'ccache not found, so there is no cache to verify. Install ccache and run this again.' -ForegroundColor Yellow
    exit 0
}

if (-not $Arch) {
    $Arch = if ($env:PROCESSOR_ARCHITECTURE -eq "ARM64" -or $env:PROCESSOR_ARCHITEW6432 -eq "ARM64") { "ARM64" } else { "x64" }
}

$buildDir = Resolve-BuildTree -Config $Config -Arch $Arch -ClangCl
$exePath = Join-Path $repoRoot (Join-Path $buildDir "src\$Config\orca-slicer.exe")
$buildScript = Join-Path $repoRoot 'build_win.ps1'

$failures = New-Object System.Collections.Generic.List[string]

function Get-CcacheStats {
    $out = & $ccache -s 2>&1 | Out-String
    $stats = @{
        hits   = 0
        misses = 0
        sizeGB = 0.0
    }
    foreach ($line in ($out -split "`n")) {
        if ($line -match '^\s*Hits:\s*(\d+)\s*/\s*(\d+)') { $stats['hits'] = [int]$Matches[1] }
        if ($line -match '^\s*Misses:\s*(\d+)\s*/\s*(\d+)') { $stats['misses'] = [int]$Matches[1] }
        if ($line -match '^\s*Cache size \(GB\):\s*([\d.]+)\s*/') { $stats['sizeGB'] = [double]$Matches[1] }
    }
    return $stats
}

function Invoke-CleanBuild {
    param([string]$Title)

    Write-Host $Title -ForegroundColor Cyan
    $elapsed = [Diagnostics.Stopwatch]::StartNew()
    $buildOutput = $null
    # No -Cache: build_win.ps1 must find ccache itself.
    & powershell -NoProfile -ExecutionPolicy Bypass -File $buildScript -Clean -ClangCl -Ninja -Config $Config -Arch $Arch -MaxJobs $MaxJobs 2>&1 |
        Tee-Object -Variable buildOutput |
        ForEach-Object { Write-Host $_ }
    $exitCode = $LASTEXITCODE
    $elapsed.Stop()
    return [pscustomobject]@{
        ExitCode = $exitCode
        Elapsed  = $elapsed.Elapsed
        Output   = ($buildOutput -join "`n")
    }
}

Write-Host "Verifying $buildDir with $ccache." -ForegroundColor Cyan
Write-Host 'Both builds use -Clean, so the tree is rebuilt from scratch twice.' -ForegroundColor Yellow

Push-Location $repoRoot
try {
    $statsBefore1 = Get-CcacheStats
    Write-Host ("ccache before build 1: {0} hits / {1} misses, {2:N1} GB" -f $statsBefore1['hits'], $statsBefore1['misses'], $statsBefore1['sizeGB'])

    $build1 = Invoke-CleanBuild '=== Build 1: clean tree ==='
    if ($build1.ExitCode -ne 0) { $failures.Add("build 1 failed with exit $($build1.ExitCode)") }
    $statsAfter1 = Get-CcacheStats
    Write-Host ("ccache after build 1:  {0} hits / {1} misses, {2:N1} GB" -f $statsAfter1['hits'], $statsAfter1['misses'], $statsAfter1['sizeGB'])
    Write-Host ("build 1 took {0:N1} min" -f $build1.Elapsed.TotalMinutes)

    if (-not $build1.Output.Contains("Auto-enabled (found at $ccache)")) {
        $failures.Add("build 1 did not auto-enable ccache; expected 'Auto-enabled (found at $ccache)'")
    }
    $calls1 = ($statsAfter1['hits'] + $statsAfter1['misses']) - ($statsBefore1['hits'] + $statsBefore1['misses'])
    if ($calls1 -le 0) { $failures.Add('build 1 made no ccache calls') }

    if (-not (Test-Path -LiteralPath $exePath)) { $failures.Add("orca-slicer.exe missing after build 1 at $exePath") } else { Write-Host 'orca-slicer.exe exists after build 1' }

    Write-Host ''
    $build2 = Invoke-CleanBuild '=== Build 2: clean tree with warm ccache ==='
    if ($build2.ExitCode -ne 0) { $failures.Add("build 2 failed with exit $($build2.ExitCode)") }
    $statsAfter2 = Get-CcacheStats
    Write-Host ("ccache after build 2:  {0} hits / {1} misses, {2:N1} GB" -f $statsAfter2['hits'], $statsAfter2['misses'], $statsAfter2['sizeGB'])
    Write-Host ("build 2 took {0:N1} min" -f $build2.Elapsed.TotalMinutes)

    if (-not (Test-Path -LiteralPath $exePath)) { $failures.Add("orca-slicer.exe missing after build 2 at $exePath") } else { Write-Host 'orca-slicer.exe exists after build 2' }

    $newHits = $statsAfter2['hits'] - $statsAfter1['hits']
    $newMisses = $statsAfter2['misses'] - $statsAfter1['misses']
    $calls2 = $newHits + $newMisses
    Write-Host ''
    Write-Host ("build 2 delta: {0} new hits, {1} new misses" -f $newHits, $newMisses)
    if ($calls2 -le 0) {
        $failures.Add('warm build made no ccache calls')
    } elseif ($newHits -le 0) {
        $failures.Add('warm build produced zero ccache hits - cache is not being used')
    } else {
        $hitRate = $newHits / $calls2
        if ($hitRate -lt 0.95 -or $newMisses -gt 10) {
            $failures.Add(("warm build hit rate too low: {0} hits / {1} misses ({2:P1}); expected at least 95% hits and at most 10 misses" -f $newHits, $newMisses, $hitRate))
        }
    }

    if ($build1.ExitCode -eq 0 -and $build2.ExitCode -eq 0) {
        if ($build2.Elapsed.TotalMinutes -ge $build1.Elapsed.TotalMinutes * 0.9) {
            Write-Warning ("warm build ({0:N1} min) not much faster than cold build ({1:N1} min)" -f $build2.Elapsed.TotalMinutes, $build1.Elapsed.TotalMinutes)
        } else {
            Write-Host ("warm build was faster ({0:N1} vs {1:N1} min) - ccache is working" -f $build2.Elapsed.TotalMinutes, $build1.Elapsed.TotalMinutes)
        }
    }
} finally {
    Pop-Location
}

if ($failures.Count -gt 0) {
    Write-Host ''
    Write-Host "$($failures.Count) failure(s):" -ForegroundColor Red
    foreach ($failure in $failures) { Write-Host "  - $failure" -ForegroundColor Red }
    exit 1
}
Write-Host ''
Write-Host 'Cache verification passed.' -ForegroundColor Green
exit 0
