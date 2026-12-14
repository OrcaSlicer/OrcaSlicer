# Unit: Configure, build and install
# Native output streaming, logging and failure reporting live in native.ps1.

# Render an argument list for the log, one flag per line:
#   -S src
#   -DNAME=VALUE      (-DNAME=VALUE is a single argument, not a pair)
#   -- -j 12          (everything after -- is a passthrough tail)
function Format-CommandLine {
    param([string[]] $Arguments)

    $lines = @()
    for ($i = 0; $i -lt $Arguments.Count; $i++) {
        $arg = $Arguments[$i]
        if ($arg -eq "--") {
            $lines += "  -- " + ($Arguments[($i + 1)..($Arguments.Count - 1)] -join " ")
            break
        }
        if ($arg -like "-D*=*") {
            $lines += "  $arg"
        } elseif ($i + 1 -lt $Arguments.Count -and $Arguments[$i + 1] -notlike "-D*=*") {
            $lines += "  $arg $($Arguments[$i + 1])"
            $i++
        } else {
            $lines += "  $arg"
        }
    }
    return ($lines -join "`n")
}

function Get-ConfigureArgs {
    param([string]$BuildDir, [string]$Config, [string]$Generator, [string]$Compiler, [string[]]$CMakeArgs)

    $configureArgs = @("-S", (Get-Location).Path, "-B", $BuildDir, "-G", $Generator)
    if ($Compiler) {
        $configureArgs += "-DCMAKE_C_COMPILER=$Compiler"
        $configureArgs += "-DCMAKE_CXX_COMPILER=$Compiler"
    }
    if ($CMakeArgs) { $configureArgs += $CMakeArgs }
    $configureArgs += "-DCMAKE_BUILD_TYPE=$Config"
    return $configureArgs
}

function Invoke-ConfigureStep {
    param(
        [string]   $Cmake,
        [string]   $BuildDir,
        [string]   $Config,
        [switch]   $NoConfigure,
        [string]   $Generator = "Ninja Multi-Config",
        [string]   $Compiler,
        [string[]] $CMakeArgs
    )

    # -NoConfigure only skips when the tree can actually be built: a missing
    # build dir or CMakeCache means configure has to run regardless.
    $cmakeCache = Join-Path $BuildDir "CMakeCache.txt"
    if ($NoConfigure -and (Test-Path $cmakeCache)) {
        Write-Status "configure" "Skipped (-NoConfigure)"
        return [TimeSpan]::Zero
    }
    if ($NoConfigure) {
        Write-Status "configure" "Build dir missing or no CMakeCache - running configure anyway"
    }

    $started = Get-Date
    # Back up the cache before replacing it: a failed configure must not
    # destroy the last known-good configuration. A dry run must leave both
    # the cache and any backup untouched.
    $cmakeCacheBak = "$cmakeCache.bak"
    $movedCacheBackup = $false
    if (-not $global:DryRun -and (Test-Path $cmakeCache)) {
        Move-Item $cmakeCache $cmakeCacheBak -Force -ErrorAction SilentlyContinue
        $movedCacheBackup = $true
    }
    $configureArgs = Get-ConfigureArgs -BuildDir $BuildDir -Config $Config -Generator $Generator `
        -Compiler $Compiler -CMakeArgs $CMakeArgs

    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $Cmake`n$(Format-CommandLine $configureArgs)"
    try {
        Invoke-BuildStep -Label "CMake configure" -LogPath (New-BuildLogPath "configure") `
                         -Command $Cmake -Arguments $configureArgs
    } catch {
        # Restore the backup so the tree is still usable after the failure.
        if ($movedCacheBackup -and (Test-Path $cmakeCacheBak)) {
            Move-Item $cmakeCacheBak $cmakeCache -Force -ErrorAction SilentlyContinue
        }
        throw
    }
    # Configure succeeded: drop the backup.
    if ($movedCacheBackup) {
        Remove-Item $cmakeCacheBak -Force -ErrorAction SilentlyContinue
    }
    return (Get-Date) - $started
}

function Invoke-BuildTarget {
    param([string]$Cmake, [string]$BuildDir, [string]$Config, [string]$Target, [int]$MaxJobs, [switch]$VerboseBuild)

    $started = Get-Date
    $buildArgs = @("--build", $BuildDir, "--config", $Config, "--target", $Target)
    if ($VerboseBuild) { $buildArgs += "--verbose" }
    if ($MaxJobs -gt 0) { $buildArgs += @("--", "-j", "$MaxJobs") }

    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $Cmake`n$(Format-CommandLine $buildArgs)"
    # One attempt: matches the workflow's 180-minute step; a retry after a
    # timeout would outlast it, so fail here with the log tail instead.
    Invoke-BuildStep -Label "Build" -LogPath (New-BuildLogPath "build") `
                     -Command $Cmake -Arguments $buildArgs -TimeoutMinutes 180 -MaxRetries 0
    return (Get-Date) - $started
}

function Configure-Build {
    param(
        [string]   $Cmake,
        [string]   $BuildDir,
        [string]   $Config,
        [string]   $Target,
        [int]      $MaxJobs,
        [switch]   $NoConfigure,
        [switch]   $VerboseBuild,
        [string]   $Generator = "Ninja Multi-Config",
        [string]   $Compiler,
        [string[]] $CMakeArgs
    )
    Write-Host ""

    $configureTime = Invoke-ConfigureStep -Cmake $Cmake -BuildDir $BuildDir -Config $Config `
        -NoConfigure:$NoConfigure -Generator $Generator -Compiler $Compiler -CMakeArgs $CMakeArgs

    Write-Host ""
    $buildTime = Invoke-BuildTarget -Cmake $Cmake -BuildDir $BuildDir -Config $Config `
        -Target $Target -MaxJobs $MaxJobs -VerboseBuild:$VerboseBuild

    return @{
        ConfigureTime = $configureTime
        BuildTime     = $buildTime
    }
}

# CMakeLists installs into <build dir>/OrcaSlicer, which is the tree CI packages.
function Install-Build {
    param(
        [string] $Cmake,
        [string] $BuildDir,
        [string] $Config
    )
    Write-Host ""
    $started = Get-Date
    $installArgs = @("--build", $BuildDir, "--config", $Config, "--target", "install")

    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $Cmake`n$(Format-CommandLine $installArgs)"
    Invoke-BuildStep -Label "Install" -LogPath (New-BuildLogPath "install") `
                     -Command $Cmake -Arguments $installArgs
    return (Get-Date) - $started
}

# The tools ship next to cmake.exe, so a stripped PATH cannot hide them.
function Get-CMakeTool {
    param([string] $Cmake, [string] $Name)
    $sibling = Join-Path (Split-Path -Parent $Cmake) "$Name.exe"
    if (Test-Path $sibling) { return $sibling }
    return $Name
}

function Invoke-TestStep {
    param([string] $Cmake, [string] $BuildDir, [string] $Config)

    Write-Host ""
    $started = Get-Date
    $testArgs = @("--test-dir", (Join-Path $BuildDir "tests"), "-C", $Config, "--output-on-failure")

    $ctest = Get-CMakeTool -Cmake $Cmake -Name "ctest"
    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $ctest`n$(Format-CommandLine $testArgs)"
    Invoke-BuildStep -Label "Tests" -LogPath (New-BuildLogPath "ctest") `
                     -Command $ctest -Arguments $testArgs -MaxRetries 0
    return (Get-Date) - $started
}

# cpack installs into its own staging tree, so it does not need -InstallSlicer.
function Invoke-PackageStep {
    param([string] $Cmake, [string] $BuildDir, [string] $Config)

    Write-Host ""
    $started = Get-Date
    $packageArgs = @("-G", "NSIS", "-C", $Config, "--config", (Join-Path $BuildDir "CPackConfig.cmake"), "-B", $BuildDir)

    $cpack = Get-CMakeTool -Cmake $Cmake -Name "cpack"
    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $cpack`n$(Format-CommandLine $packageArgs)"
    Invoke-BuildStep -Label "Installer" -LogPath (New-BuildLogPath "cpack") `
                     -Command $cpack -Arguments $packageArgs -MaxRetries 0
    return (Get-Date) - $started
}

# CMake does not build the translation catalogs, so this is a step of its own.
function Invoke-GettextStep {
    Write-Host ""
    $started = Get-Date
    $script = Join-Path (Get-Location).Path "scripts\run_gettext.bat"
    if (-not (Test-Path $script)) { throw "No translation script at $script." }

    $arguments = @("/c", $script)
    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> cmd.exe`n$(Format-CommandLine $arguments)"
    Invoke-BuildStep -Label "Translations" -LogPath (New-BuildLogPath "gettext") `
                     -Command "cmd.exe" -Arguments $arguments -MaxRetries 0
    return (Get-Date) - $started
}
