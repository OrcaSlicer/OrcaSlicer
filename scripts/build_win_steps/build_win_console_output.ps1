# Unit: Console rendering. Native PowerShell only: no Spectre, no Python, no CSV.
# Sparklines turn the samples collected by native.ps1 into a readable shape.

try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }

function Get-TimeStamp {
    # Untyped on purpose: a null default would fail to bind to [datetime], and
    # actions that run before the build starts have no $global:BuildStarted.
    param($Since = $global:BuildStarted)
    if (-not $Since) { $Since = Get-Date }
    $span = (Get-Date) - $Since
    return "{0}:{1:00}:{2:00}" -f [math]::Floor($span.TotalHours), ([math]::Floor($span.TotalMinutes) % 60), [math]::Round($span.Seconds)
}

function Write-Step {
    param([string]$Text)
    Write-Host "[$(Get-TimeStamp)] $Text"
}

function Write-Status {
    param(
        [string]$Tag,
        [string]$Text,
        [string]$Color = "DarkGray"
    )
    Write-Host ("  {0,-10} {1}" -f "[$Tag]", $Text) -ForegroundColor $Color
}

function Format-Duration {
    param([TimeSpan]$Span)
    if ($Span.TotalHours -ge 1) { return "{0}:{1:00}:{2:00}" -f [math]::Floor($Span.TotalHours), $Span.Minutes, $Span.Seconds }
    if ($Span.TotalMinutes -ge 1) { return "{0}m {1:00}s" -f [math]::Floor($Span.TotalMinutes), $Span.Seconds }
    return "{0}s" -f [math]::Round($Span.TotalSeconds)
}

function Format-Sparkline {
    param(
        [double[]]$Values,
        [double]$Min = 0,
        [double]$Max,
        [int]$Width = 56
    )
    if (-not $Values -or $Values.Count -eq 0) { return "" }
    if (-not $Max -or $Max -le $Min) {
        $Max = ($Values | Measure-Object -Maximum).Maximum
        if ($Max -le $Min) { $Max = $Min + 1 }
    }
    $ramp = [char[]](0x2581..0x2588)
    $cols = [math]::Min($Width, $Values.Count)
    $sb = New-Object System.Text.StringBuilder
    for ($col = 0; $col -lt $cols; $col++) {
        $start = [int][math]::Floor($col * $Values.Count / $cols)
        $end   = [int][math]::Max($start, [math]::Floor(($col + 1) * $Values.Count / $cols) - 1)
        $avg = ($Values[$start..$end] | Measure-Object -Average).Average
        $idx = [int][math]::Round((($avg - $Min) / ($Max - $Min)) * 7)
        if ($idx -lt 0) { $idx = 0 } elseif ($idx -gt 7) { $idx = 7 }
        [void]$sb.Append($ramp[$idx])
    }
    return $sb.ToString()
}

function Show-CcacheStats {
    param([string]$CcachePath)
    if (-not $CcachePath) { return }
    try {
        $stats = & $CcachePath --print-stats
        $hits = 0
        $misses = 0
        $cacheKiB = 0
        $maxCacheKiB = 0
        foreach ($line in $stats) {
            if ($line -match '^(\w+)\t(\d+)$') {
                $value = [int]$matches[2]
                switch ($matches[1]) {
                    'direct_cache_hit' { $hits += $value }
                    'local_storage_hit' { $hits += $value }
                    'cache_miss' { $misses = $value }
                    'direct_cache_miss' { $misses += $value }
                    'local_storage_miss' { $misses += $value }
                    'cache_size_kibibyte' { $cacheKiB = $value }
                    'max_cache_size_kibibyte' { $maxCacheKiB = $value }
                }
            }
        }
        $calls = $hits + $misses
        if ($calls -gt 0) {
            $hitRate = [math]::Round(100 * $hits / $calls, 1)
            $cacheGB = "{0:N1}" -f ($cacheKiB / 1024 / 1024)
            $maxGB = "{0:N1}" -f ($maxCacheKiB / 1024 / 1024)
            $pct = if ($maxCacheKiB -gt 0) { [math]::Round(100 * $cacheKiB / $maxCacheKiB, 2) } else { 0 }
            Write-Host ("  ccache: {0}% hit rate ({1}/{2}), {3} / {4} ({5}%)" -f $hitRate, $hits, $calls, $cacheGB, $maxGB, $pct)
        }
    } catch { }
}

function Show-BuildSummary {
    param(
        $Timing,
        [TimeSpan]$InstallTime,
        [TimeSpan]$TestTime,
        [string]$InstallerPath,
        [string]$CcachePath
    )
    Write-Host ""
    Write-Host ""
    Write-Step "[7/7] Build finished"

    Show-CcacheStats -CcachePath $CcachePath

    Stop-ResourceMonitor
    Show-ResourceSummary

    $total = $timing.ConfigureTime + $timing.BuildTime + $installTime + $TestTime
    $configureStr = Format-Duration $timing.ConfigureTime
    $buildStr     = Format-Duration $timing.BuildTime
    $totalStr     = Format-Duration $total

    Write-Host ("  Total:     {0}" -f $totalStr)
    Write-Host ("  Configure: {0}" -f $configureStr)
    Write-Host ("  Build:     {0}" -f $buildStr)
    if ($installTime.TotalSeconds -ge 1) {
        Write-Host ("  Install:   {0}" -f (Format-Duration $installTime))
    }
    if ($TestTime.TotalSeconds -ge 1) {
        Write-Host ("  Tests:     {0}" -f (Format-Duration $TestTime))
    }
    if ($InstallerPath) {
        Write-Host ("  Installer: {0}" -f $InstallerPath)
    }
}

