# Unit: Native process invocation
# Shared helper so every CMake/Ninja call streams its output, keeps a log and
# turns a non-zero exit code into a terminating error with a visible tail.

function Format-StepOutputLine {
    param([string]$Text, [ref]$LastLine)

    if (-not $Text.Trim()) { return }
    if ($Text.Trim() -match '^System\.Management\.Automation\.\w+Exception$') { return }
    $span = if ($global:BuildStarted) { (Get-Date) - $global:BuildStarted } else { [TimeSpan]::Zero }
    $ts = "[{0}:{1:00}:{2:00}]" -f [math]::Floor($span.TotalHours), ([math]::Floor($span.TotalMinutes) % 60), [math]::Round($span.Seconds)
    $raw = "$ts $Text"
    if ($raw -eq $LastLine.Value) { return }
    $LastLine.Value = $raw
    return $raw
}

# ProcessStartInfo takes one command-line string, so an argument holding a
# space has to be quoted here or the child sees several arguments. A run of
# backslashes before a quote becomes 2n+1 and the quote is escaped; a trailing
# run before the closing quote is doubled.
function ConvertTo-ProcessArgument {
    param([string]$Argument)

    if ($Argument -notmatch '[\s"]') { return $Argument }
    $escaped = [regex]::Replace($Argument, '(\\*)"', '$1$1\"')
    $escaped = [regex]::Replace($escaped, '(\\+)$', '$1$1')
    return '"' + $escaped + '"'
}

function Show-StepLogTail {
    param([string]$LogPath)

    if (-not $LogPath -or -not (Test-Path $LogPath)) { return }
    Write-Host "--- Last 30 lines of $LogPath ---" -ForegroundColor DarkGray
    Get-Content $LogPath | Select-Object -Last 30 | ForEach-Object { Write-Host $_ -ForegroundColor DarkGray }
}

function New-BuildLogPath {
    param([string]$Name)
    $logDir = Join-Path $env:TEMP "orca-build-logs"
    New-Item -ItemType Directory -Path $logDir -Force | Out-Null
    return (Join-Path $logDir ("{0}-{1}.log" -f (Get-Date -Format "yyyyMMdd-HHmmss"), $Name))
}

function Invoke-BuildStep {
    param(
        [string]$Label,
        [string]$LogPath,
        [string]$Command,
        [string[]]$Arguments,
        [int]$TimeoutMinutes = 120,
        [int]$MaxRetries = 2
    )

    # Nothing to log, retry or time out when no process is started.
    if ($global:DryRun) {
        $rendered = if ($Arguments) { ($Arguments | ForEach-Object { ConvertTo-ProcessArgument $_ }) -join ' ' } else { "" }
        Write-Host ("  [dry-run] $Command $rendered").TrimEnd() -ForegroundColor DarkGray
        return
    }

    $previousPreference = $ErrorActionPreference
    $exceptionCaught = $null
    $exitCode = $null

    $logWriter = $null
    if ($LogPath) {
        $logWriter = New-Object System.IO.StreamWriter($LogPath, $false, (New-Object System.Text.UTF8Encoding($false)))
        $logWriter.AutoFlush = $true
    }

    $ErrorActionPreference = "Continue"

    $timeoutMs = $TimeoutMinutes * 60 * 1000

    try {
        $lastLine = ""
        $retryCount = 0
        while ($true) {
            $processStartInfo = New-Object System.Diagnostics.ProcessStartInfo
            $processStartInfo.FileName = $Command
            if ($Arguments) {
                $processStartInfo.Arguments = ($Arguments | ForEach-Object { ConvertTo-ProcessArgument $_ }) -join ' '
            }
            $processStartInfo.UseShellExecute = $false
            $processStartInfo.RedirectStandardOutput = $true
            $processStartInfo.RedirectStandardError = $true
            $processStartInfo.CreateNoWindow = $true

            $process = New-Object System.Diagnostics.Process
            $process.StartInfo = $processStartInfo
            $process.Start() | Out-Null

            # Task.Factory.StartNew has no runspace in Windows PowerShell, so it
            # faulted and left the pipes unread; read them with plain .NET tasks.
            $stdoutReader = $process.StandardOutput
            $stderrReader = $process.StandardError
            $stdoutTask = $stdoutReader.ReadLineAsync()
            $stderrTask = $stderrReader.ReadLineAsync()
            $deadline = [DateTime]::UtcNow.AddMilliseconds($timeoutMs)
            $attemptException = $null

            while ($stdoutTask -or $stderrTask) {
                $pending = @()
                if ($stdoutTask) { $pending += $stdoutTask }
                if ($stderrTask) { $pending += $stderrTask }
                $remaining = [int][Math]::Max(0, ($deadline - [DateTime]::UtcNow).TotalMilliseconds)
                $index = [System.Threading.Tasks.Task]::WaitAny([System.Threading.Tasks.Task[]]$pending, $remaining)
                if ($index -lt 0) {
                    $attemptException = "timeout after $TimeoutMinutes minutes"
                    try { $process.Kill() } catch {}
                    break
                }
                $completed = $pending[$index]
                $line = $completed.Result
                if ($null -eq $line) {
                    if ([object]::ReferenceEquals($completed, $stdoutTask)) { $stdoutTask = $null }
                    else { $stderrTask = $null }
                    continue
                }
                $raw = Format-StepOutputLine -Text $line -LastLine ([ref]$lastLine)
                if ($raw) {
                    if ($raw -match '(?i)(error:|fatal:|FAILED:|^error\s|^fatal\s|^\s*error\s)') {
                        Write-Host $raw -ForegroundColor Red
                    } else {
                        Write-Host $raw -ForegroundColor DarkGray
                    }
                    if ($logWriter) { $logWriter.WriteLine($raw) }
                }
                if ([object]::ReferenceEquals($completed, $stdoutTask)) { $stdoutTask = $stdoutReader.ReadLineAsync() }
                else { $stderrTask = $stderrReader.ReadLineAsync() }
            }

            # A child that closes its pipes but keeps running would otherwise
            # hang here; keep the deadline until it actually exits.
            if ($attemptException) {
                $process.WaitForExit() | Out-Null
            } elseif (-not $process.WaitForExit([int][Math]::Max(0, ($deadline - [DateTime]::UtcNow).TotalMilliseconds))) {
                $attemptException = "timeout after $TimeoutMinutes minutes"
                try { $process.Kill() } catch {}
                $process.WaitForExit() | Out-Null
            }
            $exitCode = if ($attemptException) { -1 } else { $process.ExitCode }

            $process.Dispose()

            if (-not $attemptException -and $exitCode -eq 0) {
                break
            }

            $retryCount++
            if ($retryCount -gt $MaxRetries) {
                break
            }

            $reason = if ($attemptException) { $attemptException } else { "exit $exitCode" }
            Write-Host ""
            Write-Host "--- $Label attempt $retryCount of $MaxRetries failed ($reason), retrying in 10s ---" -ForegroundColor Yellow
            Start-Sleep -Seconds 10
        }
    } catch {
        $exceptionCaught = $_
        $exitCode = 1
    } finally {
        $ErrorActionPreference = $previousPreference
        if ($logWriter) { $logWriter.Dispose() }
    }

    # A zero exit leaves the retry loop through its success break, so return
    # before the failure path.
    if (-not $exceptionCaught -and $exitCode -eq 0) {
        return
    }

    $attempts = $retryCount
    $attemptWord = if ($attempts -eq 1) { 'attempt' } else { 'attempts' }
    $reason = if ($exceptionCaught) { $exceptionCaught.Exception.Message } else { "exit $exitCode" }
    Write-Host "--- $Label failed after $attempts $attemptWord ($reason) ---" -ForegroundColor Red
    Show-StepLogTail -LogPath $LogPath
    throw "$Label failed after $attempts $attemptWord ($reason)"
}

function Stop-ResourceMonitor {
    if (-not $global:ResourceMonitorJob) { return }
    $global:ResourceSamples = @(Receive-Job -Job $global:ResourceMonitorJob -ErrorAction SilentlyContinue)
    Stop-Job $global:ResourceMonitorJob -ErrorAction SilentlyContinue
    Remove-Job $global:ResourceMonitorJob -Force -ErrorAction SilentlyContinue
    $global:ResourceMonitorJob = $null
}

function Show-ResourceSummary {
    $samples = @($global:ResourceSamples | Where-Object { $null -ne $_ })
    if ($samples.Count -eq 0) { return }

    $last = $samples[-1]
    $logical = [math]::Max(1.0, [double]$last.Logical)
    $totalGb = [double]$last.TotalGb

    $header = if ($samples.Count -gt 1) {
        "  Resource use ({0} samples, {1:N0}s apart)" -f $samples.Count, (($last.Elapsed - $samples[0].Elapsed) / ($samples.Count - 1))
    } else {
        "  Resource use (1 sample)"
    }

    $cores = @($samples | ForEach-Object { ($_.Cores | Measure-Object -Sum).Sum })
    $rss = @($samples | ForEach-Object { [double]$_.RssGb })

    Write-Host ""
    Write-Host $header -ForegroundColor Cyan

    Write-Host ("  CPU    avg {0:N1}  peak {1:N1} of {2:N0} cores" -f `
        ($cores | Measure-Object -Average).Average, ($cores | Measure-Object -Maximum).Maximum, $logical)
    Write-Host ("    total    " + (Format-Sparkline -Values $cores -Min 0 -Max $logical)) -ForegroundColor Cyan

    $coreSum = ($cores | Measure-Object -Sum).Sum
    for ($i = 0; $i -lt $global:ResourceCategories.Count; $i++) {
        $values = @($samples | ForEach-Object { [double]$_.Cores[$i] })
        $peak = ($values | Measure-Object -Maximum).Maximum
        if ($peak -lt 0.05) { continue }
        $share = if ($coreSum -gt 0) { 100 * ($values | Measure-Object -Sum).Sum / $coreSum } else { 0 }
        Write-Host ("    {0,-8} {1,4:N1} cores {2,3:N0}%  {3}" -f $global:ResourceCategories[$i], $peak, $share, (Format-Sparkline -Values $values -Min 0 -Max $logical)) -ForegroundColor DarkGray
    }

    Write-Host ("  RAM    peak {0:N1} of {1:N1} GB" -f ($rss | Measure-Object -Maximum).Maximum, $totalGb)
    Write-Host ("    total    " + (Format-Sparkline -Values $rss -Min 0 -Max $totalGb)) -ForegroundColor Cyan

    $rssSum = ($rss | Measure-Object -Sum).Sum
    for ($i = 0; $i -lt $global:ResourceCategories.Count; $i++) {
        $values = @($samples | ForEach-Object { [double]$_.RssBy[$i] })
        $peak = ($values | Measure-Object -Maximum).Maximum
        if ($peak -lt 0.05) { continue }
        $share = if ($rssSum -gt 0) { 100 * ($values | Measure-Object -Sum).Sum / $rssSum } else { 0 }
        Write-Host ("    {0,-8} {1,4:N1} GB   {2,3:N0}%  {3}" -f $global:ResourceCategories[$i], $peak, $share, (Format-Sparkline -Values $values -Min 0 -Max $totalGb)) -ForegroundColor DarkGray
    }
}

function Start-ResourceMonitor {
    param([int]$IntervalSeconds = 15)
    $global:ResourceSamples = @()
    $global:ResourceCategories = @('compiler', 'linker', 'build', 'ccache')
    $global:ResourceMonitorStarted = $true
    $global:ResourceMonitorJob = Start-Job -FilePath (Join-Path $PSScriptRoot "build_win_resource_sampler.ps1") `
        -ArgumentList $IntervalSeconds
    Write-Status "sampler" "build-tree CPU and RAM every ${IntervalSeconds}s"
}