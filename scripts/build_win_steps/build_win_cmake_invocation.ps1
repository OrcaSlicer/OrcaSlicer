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

function Get-SoftFeverVersion {
    param([string] $RepoRoot)

    $versionFile = Join-Path $RepoRoot "version.inc"
    if (-not (Test-Path -LiteralPath $versionFile)) {
        throw "Could not read SoftFever_VERSION from version.inc."
    }
    $line = Get-Content -LiteralPath $versionFile |
        Where-Object { $_ -match 'SoftFever_VERSION' } |
        Select-Object -First 1
    $match = [regex]::Match([string]$line, 'set\(\s*SoftFever_VERSION\s+"([^"]+)"\s*\)')
    if (-not $match.Success) {
        throw "Could not read SoftFever_VERSION from version.inc."
    }
    return $match.Groups[1].Value
}

function Get-InstallerName {
    param([string] $Version, [string] $Arch)

    $installerArch = if ($Arch -ieq "ARM64") { "_arm64" } else { "_x64" }
    return "OrcaSlicer_Windows_Installer_V$Version$installerArch.exe"
}

function Get-InstallerOutputPath {
    param([string] $BuildDir, [string] $Arch, [string] $RepoRoot)

    $repo = if ($RepoRoot) { $RepoRoot } else { (Get-Location).Path }
    $buildFull = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repo $BuildDir }
    $version = Get-SoftFeverVersion -RepoRoot $repo
    return Join-Path $buildFull (Get-InstallerName -Version $version -Arch $Arch)
}

# makensis packages the tree "cmake --install" stages, rebuilt from scratch so
# an old file cannot ship. Release builds sign the payload and installer;
# scripts\sign_windows.ps1 says which variables carry what.
function Invoke-PackageStep {
    param(
        [string] $Cmake,
        [string] $BuildDir,
        [string] $Config,
        [string] $Arch = "x64",
        [string] $NsisExe,
        [string] $RepoRoot
    )

    Write-Host ""
    $started = Get-Date
    $repo = if ($RepoRoot) { $RepoRoot } else { (Get-Location).Path }
    $buildFull = if ([IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $repo $BuildDir }
    $stage = Join-Path $buildFull "installer-stage"
    $version = Get-SoftFeverVersion -RepoRoot $repo
    $installerOut = Get-InstallerOutputPath -BuildDir $buildFull -Arch $Arch -RepoRoot $repo

    if (Test-Path -LiteralPath $stage) {
        if ($global:DryRun) {
            Write-Host "  [dry-run] Remove-Item -Recurse -Force $stage" -ForegroundColor DarkGray
        } else {
            Remove-Item -Recurse -Force -LiteralPath $stage
        }
    }

    $stageArgs = @("--install", $buildFull, "--prefix", $stage, "--config", $Config)
    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $Cmake`n$(Format-CommandLine $stageArgs)"
    Invoke-BuildStep -Label "Installer stage" -LogPath (New-BuildLogPath "installer-stage") `
                     -Command $Cmake -Arguments $stageArgs -MaxRetries 0

    $updaterHelper = Join-Path $stage "updater\OrcaSlicerUpdater.exe"
    if (-not $global:DryRun -and -not (Test-Path -LiteralPath $updaterHelper)) {
        throw "The installer stage has no updater helper; reconfigure the tree."
    }

    if (-not $NsisExe) { $NsisExe = "makensis" }
    $nsisArgs = @("/V3", "-DSTAGE=$stage", "-DOUTFILE=$installerOut", "-DAPP_VERSION=$version")
    if ($env:ORCA_SIGN_CERTFILE -and $env:ORCA_SIGN_KMS_KEY -and $env:ORCA_SIGN_JSIGN) {
        $signShell = if (Get-Command pwsh -ErrorAction SilentlyContinue) { "pwsh" } else { "powershell" }
        $nsisArgs += "-DORCA_SIGN_SHELL=$signShell"
        $nsisArgs += "-DORCA_SIGN_SCRIPT=$(Join-Path $repo 'scripts\sign_windows.ps1')"
    }
    $nsisArgs += (Join-Path $repo "packaging\windows\orca-slicer.nsi")

    $ts = Get-TimeStamp
    Write-Host "[$ts] >>> $NsisExe`n$(Format-CommandLine $nsisArgs)"
    Invoke-BuildStep -Label "Installer" -LogPath (New-BuildLogPath "installer") `
                     -Command $NsisExe -Arguments $nsisArgs -MaxRetries 0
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
