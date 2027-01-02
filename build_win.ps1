<#
.SYNOPSIS
    Build OrcaSlicer on Windows.
.DESCRIPTION
    Run with -Help for a one-page reference of every option.
#>

param(
    [ValidateSet("x64-clang", "x64-clang-cache", "x64-clang-debug")]
    [string]$Preset,
    [string]$Config = "Release",
    [Alias("SlicerTarget")]
    [string]$Target,
    [switch]$Clean,
    [switch]$CleanDeps,
    [switch]$NoMetrics,
    [Alias("Pack")]
    [switch]$PackDeps,
    [switch]$SkipDeps,
    [ValidateRange(1, 10)]
    [int]$MetricsInterval = 15,
    [Alias("Jobs")]
    [ValidateRange(0, 64)]
    [int]$MaxJobs = 0,
    [Alias("h")]
    [switch]$Help,
    [switch]$Deps = $true,
    [switch]$Slicer = $true,
    [switch]$Tests = $true,
    [switch]$ClangCl = $true,
    [switch]$Ninja = $true,
    [switch]$Msvc,
    [switch]$Msbuild,
    [string]$ClangPath,
    [string]$Cache,
    [switch]$NoPch,
    [switch]$NoConfigure,
    [Alias("Install")]
    [switch]$InstallSlicer,
    [switch]$Launch,
    [switch]$LaunchWait,
    [string]$DepsDir,
    [Alias("BuildDir")]
    [string]$SlicerDir,
    [string]$Arch,

    # Prerequisites and actions that do not build anything.
    [ValidateSet("2019", "2022", "2026")]
    [string]$Vs,
    [ValidateSet("buildtools", "ide")]
    [string]$InstallVs,
    [switch]$InstallDeps,
    [switch]$KillJobs,
    [switch]$RunTests,
    [switch]$Installer,

    # What the build itself does.
    [switch]$Asan,
    [switch]$Gettext,
    [string]$DepsTarget,
    [string[]]$DepsArgs,
    [string[]]$SlicerArgs,
    [switch]$DryRun,
    [switch]$Verbose,
    [switch]$Test,
    [switch]$Quick
)

if ($Help) {
    @'
build_win.ps1 - Build OrcaSlicer on Windows

USAGE
  .\build_win.ps1 [options]
  .\build_win.ps1 -Help

  A bare run builds the dependencies, the slicer and the tests with the
  fastest toolchain on this machine: clang-cl, Ninja and ccache when ccache
  is on PATH. Options shape that build; any action other than the default
  says what to do instead.

ACTIONS
  -Deps                 Build the dependencies and stop; the dep tree is the only output.
  -Slicer               Build OrcaSlicer. (default: on)
  -Tests                Build the unit tests. (default: on)
  -RunTests             Build the tests and run them. Implies -Tests -Slicer.
  -PackDeps             Check and build the dependencies, write deps/OrcaSlicer_dep.zip, then exit.
  -InstallSlicer        Run the install target, which fills <build>/OrcaSlicer with a runnable tree.
  -Installer            Package the build into an NSIS installer. Needs NSIS.
  -InstallDeps          Install or update CMake, Ninja, Perl and Git with WinGet, then exit.
  -InstallVs <edition>  Also install Visual Studio: buildtools or ide. Implies -InstallDeps.
  -KillJobs             Stop running MSBuild, ninja, cl and clang-cl processes, then exit.
  -Test                 Run the build-script suites, including the clean build and
                        rebuild that verify the compiler cache, then exit.
  -Quick                With -Test, skip the two builds and run the fast suites only.
  -Help                 Print this page and exit.

BUILD CONFIGURATION
  -Config <name>        release, debug, relwithdebinfo or minsizerel. (default: release)
  -Arch <name>          x64 or arm64. (default: the host architecture)
  -Target <name>        Build one target instead of everything, for example libslic3r.
  -DepsTarget <name>    Build one dependency, for example dep_Boost. (default: deps)
  -Asan                 Configure with SLIC3R_ASAN=ON.
  -NoPch                Configure with SLIC3R_PCH=OFF.
  -Gettext              Regenerate the translation catalogs after the build.

TOOLCHAIN
  -Preset <name>        x64-clang, x64-clang-cache or x64-clang-debug.
  -ClangCl              Use clang-cl. (default: on)
  -Msvc                 Use cl.exe instead.
  -Ninja                Use the Ninja Multi-Config generator. (default: on)
  -Msbuild              Use the Visual Studio generator instead.
  -Vs <release>         Visual Studio release to build with: 2019, 2022 or 2026.
                        (default: the newest one installed)
  -ClangPath <path>     Path to clang-cl.exe. Implies -ClangCl and needs Ninja.
  -Cache <name>         Compiler cache: ccache, sccache or off.
                        (default: ccache when it is on PATH and Ninja is used)

HOW MUCH GETS REBUILT
  -Clean                Delete the build tree before configuring. With -Deps and
                        no slicer build, the dependency tree instead.
  -CleanDeps            Delete the dependency tree before building it.
  -SkipDeps             Trust whatever is already in the dependency tree.
  -NoConfigure          Build the existing tree without re-running CMake configure.
  -DepsDir <path>       Dependency tree to build in or use.
                        (default: deps/build, or deps/build-dbg for Debug, with
                        -clang and -arm64 added for those toolchains)
  -SlicerDir <path>     Slicer build directory. (default: build, named as above)
  -DepsArgs <args>      Extra arguments for the deps configure.
  -SlicerArgs <args>    Extra arguments for the slicer configure, applied last.

RUN AND REPORT
  -Launch               Launch OrcaSlicer after a successful build. Implies -InstallSlicer.
  -LaunchWait           Wait for OrcaSlicer to exit. Implies -Launch.
  -MaxJobs <n>          Cap parallel compile jobs (0-64). Default: 0, meaning auto.
  -MetricsInterval <n>  Seconds between resource samples (1-10). Default: 15.
  -NoMetrics            Skip the CPU / RAM sampler and the resource chart.
  -Verbose              Show the compiler command lines.
  -DryRun               Print the commands instead of running them.

ENVIRONMENT
  ORCA_CLANG_CL   Path to clang-cl.exe (otherwise PATH or the VS LLVM bundle).
  ORCA_CMAKE      Path to cmake.exe (otherwise PATH).
  ORCA_NINJA      Path to ninja.exe (otherwise PATH).
  ORCA_CCACHE     Path to ccache.exe (otherwise PATH).
  ORCA_SCCACHE    Path to sccache.exe (otherwise PATH).
  ORCA_UPDATER_SIG_KEY      Updater signature key, passed to the configure.
  ORCA_UPDATER_PUBLISHER    Signer the updater requires of a download.
  ORCA_BUILD_TIMESTAMP      Build id, as CI stamps it (not required on Windows).
  ORCA_RELEASE_BUILD        Set to ON to refuse a build without those pins.

EXAMPLES
  .\build_win.ps1
      Build everything with the fastest preset available on this machine.

  .\build_win.ps1 -Preset x64-clang-cache -Target libslic3r
      Rebuild only the slicing library through ccache.

  .\build_win.ps1 -Msvc -Msbuild -Config Debug -RunTests
      The Visual Studio tree, debug, built and tested.

  .\build_win.ps1 -CleanDeps -PackDeps
      Rebuild the dependencies from scratch and pack them into a zip.

  .\build_win.ps1 -Installer
      Build the slicer and package it into an installer.
'@ | Write-Host
    exit 0
}

if ($Preset) { switch ($Preset) { "x64-clang"       { $ClangCl = $true; $Ninja = $true; $Arch = "x64" } "x64-clang-cache" { $ClangCl = $true; $Ninja = $true; $Cache = "ccache"; $Arch = "x64" } "x64-clang-debug" { $ClangCl = $true; $Ninja = $true; $Config = "Debug"; $Arch = "x64" } } }

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$UnitsDir = Join-Path $RepoRoot "scripts\build_win_steps"

. (Join-Path $UnitsDir "build_win_prerequisites.ps1")
. (Join-Path $UnitsDir "build_win_orchestrator.ps1")
. (Join-Path $UnitsDir "build_win_toolchain_resolver.ps1")
. (Join-Path $UnitsDir "build_win_build_layout_resolver.ps1")
. (Join-Path $UnitsDir "build_win_vs_environment_capture.ps1")
. (Join-Path $UnitsDir "build_win_dependency_tasks.ps1")
. (Join-Path $UnitsDir "build_win_launch.ps1")
. (Join-Path $UnitsDir "build_win_cmake_invocation.ps1")
. (Join-Path $UnitsDir "build_win_console_output.ps1")
. (Join-Path $UnitsDir "build_win_slicer_arg_builder.ps1")

# -Test runs the build-script suites instead of building. The cache suite
# compiles twice, so -Quick keeps to the suites that never compile.
if ($Test) {
    $suites = @(
        'scripts/tests/test_build_win_options.ps1'
        'scripts/tests/test_build_win_orchestrator.ps1'
    )
    if (-not $Quick) { $suites += 'scripts/tests/test_build_win_cache.ps1' }
    $failed = 0
    Push-Location $RepoRoot
    try {
        foreach ($suite in $suites) {
            & powershell -NoProfile -ExecutionPolicy Bypass -File $suite
            if ($LASTEXITCODE -ne 0) { $failed++ }
        }
    } finally { Pop-Location }
    if ($failed -gt 0) { Write-Host "$failed test suite(s) failed." -ForegroundColor Red; exit 1 }
    Write-Host 'All test suites passed.' -ForegroundColor Green
    exit 0
}

# Actions that need no toolchain, and must not pay for resolving one.
$global:DryRun = [bool]$DryRun
$global:BuildStarted = Get-Date

# The architecture decides the tree names and which ARM64 tools WinGet needs,
# so it is settled before any action reads it.
if (-not $Arch) {
    $Arch = if ($env:PROCESSOR_ARCHITECTURE -eq "ARM64" -or $env:PROCESSOR_ARCHITEW6432 -eq "ARM64") { "ARM64" } else { "x64" }
}
if ($Arch -notin @("x64", "ARM64")) { throw "Unknown architecture '$Arch'. Expected x64 or arm64." }

if ($KillJobs) { Stop-BuildProcesses; exit 0 }

if ($InstallDeps -or $InstallVs) {
    $release = if ($Vs) { $Vs } else { "2026" }
    Write-Step "[1/1] Installing prerequisites..."
    Install-Prerequisites -Release $release -Edition $InstallVs -ClangCl:$ClangCl -Arch $Arch -DryRun:$DryRun
    exit 0
}

$configNames = @{ "release" = "Release"; "debug" = "Debug"; "relwithdebinfo" = "RelWithDebInfo"; "minsizerel" = "MinSizeRel" }
if (-not $configNames.ContainsKey($Config.ToLower())) {
    throw "Unknown configuration '$Config'. Known configurations: release, debug, relwithdebinfo, minsizerel."
}
$Config = $configNames[$Config.ToLower()]

if (-not $DepsTarget) { $DepsTarget = "deps" }

# A named clang-cl is naming clang-cl, and a path that does not hold one is
# worth catching before CMake tries to compile with a directory.
if ($ClangPath) {
    if (-not (Test-Path $ClangPath)) { throw "No clang-cl at '$ClangPath'." }
    if (Test-Path "$ClangPath\") { throw "'$ClangPath' is a directory. Name clang-cl.exe itself." }
    $env:ORCA_CLANG_CL = $ClangPath
    if (-not $PSBoundParameters.ContainsKey('ClangCl')) { $ClangCl = $true; $Msvc = $false }
}

# Naming one side of a pair picks it; naming both is a contradiction. The
# defaults are switches, so only an explicit binding counts as naming one.
if ($ClangCl -and $Msvc) {
    if ($PSBoundParameters.ContainsKey('Msvc') -and -not $PSBoundParameters.ContainsKey('ClangCl')) { $ClangCl = $false }
    elseif ($PSBoundParameters.ContainsKey('ClangCl') -and -not $PSBoundParameters.ContainsKey('Msvc')) { $Msvc = $false }
    else { throw "-ClangCl and -Msvc select different compilers." }
}
if ($Ninja -and $Msbuild) {
    if ($PSBoundParameters.ContainsKey('Msbuild') -and -not $PSBoundParameters.ContainsKey('Ninja')) { $Ninja = $false }
    elseif ($PSBoundParameters.ContainsKey('Ninja') -and -not $PSBoundParameters.ContainsKey('Msbuild')) { $Msbuild = $false }
    else { throw "-Ninja and -Msbuild select different generators." }
}
if (-not $Ninja -and -not $Msbuild) {
    if ($PSBoundParameters.ContainsKey('Ninja')) { $Msbuild = $true } else { $Ninja = $true }
}
if (-not $ClangCl -and -not $Msvc) {
    if ($PSBoundParameters.ContainsKey('ClangCl') -or $PSBoundParameters.ContainsKey('Msvc')) { $ClangCl = -not $Msvc }
    elseif ($Ninja) { $ClangCl = $true }
    else { $Msvc = $true }
}
if ($ClangPath -and -not $Ninja) { throw "-ClangPath needs the Ninja generator; the Visual Studio generator builds clang-cl through its own ClangCL toolset." }

# The cache is a compiler launcher, and only the Ninja generator runs one.
if ($Cache -and $Cache -ne "off" -and $Cache -notin @("ccache", "sccache")) {
    throw "Unknown -Cache '$Cache'. Expected ccache, sccache or off."
}

if (-not $DepsDir) { $DepsDir = Resolve-DepsTree -Config $Config -Arch $Arch -ClangCl:$ClangCl }
$DepsDir = $DepsDir.Replace('\', '/')

$otherAction = $PSBoundParameters.ContainsKey('Slicer') -or $PSBoundParameters.ContainsKey('Tests') -or $PSBoundParameters.ContainsKey('PackDeps')
if ($PSBoundParameters.ContainsKey('Deps') -and -not $otherAction) { $Slicer = $false; $Tests = $false }
if ($RunTests -or $Installer) { $Slicer = $true }
if ($RunTests) { $Tests = $true }

if (-not ($Deps -or $Slicer -or $PackDeps)) { Write-Host "Nothing to do. Pick an action: -Deps, -Slicer or -PackDeps. Run -Help for the full list." -ForegroundColor Yellow; exit 1 }

# install(TARGETS OrcaSlicer) carries no OPTIONAL, so installing or packaging a
# tree whose executable was never built fails. Say so before the build starts.
if (($InstallSlicer -or $Installer) -and $Target -and $Target -ine "OrcaSlicer") {
    throw "-InstallSlicer and -Installer need the executable, but -Target names '$Target'."
}

if ($LaunchWait) { $Launch = $true }
if ($Launch) { if (-not $InstallSlicer) { Write-Status "auto" "InstallSlicer enabled (required by -Launch/-LaunchWait)"; $InstallSlicer = $true } }

# Strip Strawberry Perl's c\bin from PATH: its cmake.exe shadows the real CMake
# and has a broken FindIconv.cmake.
# Probe the cache first: Strawberry's c\bin is where a locally installed ccache
# lives, and stripping the directory before asking would hide it.
$cachePath = Get-CompilerCachePath -Cache $Cache -Ninja:$Ninja

# try_compile's nested configure takes CMAKE_*_COMPILER_LAUNCHER from the
# environment, not from the -D we pass. With Strawberry stripped below, a bare
# "ccache" cannot be found and Ninja fails with "CreateProcess failed".
$env:CMAKE_C_COMPILER_LAUNCHER = ""
$env:CMAKE_CXX_COMPILER_LAUNCHER = ""

$env:PATH = ($env:PATH -split ';' | Where-Object { $_ -notlike '*Strawberry\c\bin' }) -join ';'

# The Visual Studio generator never runs a launcher, so it has no cache to enable.
if (-not $Cache -and $Ninja) {
    if ($cachePath) {
        $Cache = "ccache"
        Write-Status "ccache" "Auto-enabled (found at $cachePath)"
    } else {
        Write-Warning "ccache not found in PATH - incremental builds will not be cached. Install with 'winget install ccache' for faster rebuilds."
    }
}

if ($Cache -and $Cache -ne "off") {
    if (-not $Ninja) { throw "-Cache needs the Ninja generator; the Visual Studio generator records a launcher that CMake never runs." }
    if ($Cache -eq "ccache") {
        $ccacheDir = if ($env:CCACHE_DIR) { $env:CCACHE_DIR } else { Join-Path $env:USERPROFILE ".ccache" }
        if (-not $global:DryRun -and -not (Test-Path $ccacheDir)) { New-Item -ItemType Directory -Force -Path $ccacheDir | Out-Null }
        $env:CCACHE_DIR = $ccacheDir
        Write-Status "ccache" "Cache directory: $ccacheDir"
    }
}

$started = Get-Date; $global:BuildStarted = $started; $buildSucceeded = $false

Push-Location $RepoRoot
try {
    Write-Step "[1/7] Locating Visual Studio and tools..."
    $tools = Resolve-Toolchain -ClangCl:$ClangCl -Msvc:$Msvc -Ninja:$Ninja -Cache $Cache -Arch $Arch -CcachePath $cachePath -Vs $Vs
    $vsInstall = $tools.VsInstall; $vsRelease = $tools.VsRelease; $clangClExe = $tools.ClangClExe; $clExe = $tools.ClExe
    $cmake = $tools.Cmake; $ninjaExe = $tools.NinjaExe; $cacheExe = $tools.CacheExe
    Write-Status "vs"      "$vsInstall (Visual Studio $vsRelease)"
    if ($clangClExe) { Write-Status "clang-cl" $clangClExe }
    if ($clExe) { Write-Status "cl" $clExe }
    Write-Status "cmake"   $cmake
    Write-Status "ninja"   $ninjaExe
    if ($cacheExe) { Write-Status $Cache $cacheExe }

    $nsisExe = $null
    if ($Installer) {
        $nsisExe = Resolve-NsisExe
        if (-not $DryRun -and -not $nsisExe) {
            throw 'NSIS was not found, and -Installer needs it. Install it with "winget install NSIS.NSIS", then run this again.'
        }
        if ($DryRun -and -not $nsisExe) { $nsisExe = "makensis" }
    }

    Write-Step "[2/7] Determining build configuration..."
    # -Clean discards the slicer tree, or the dependency tree when this run
    # builds only dependencies, as -c did in the batch file.
    $cleanDeps = ($CleanDeps -or ($Clean -and -not $Slicer)) -and $Deps
    $layout = Resolve-BuildLayout -Config $Config -Arch $Arch -ClangCl:$ClangCl -Ninja:$Ninja -Msvc:$Msvc -Msbuild:$Msbuild -Preset $Preset -Cache $Cache -CacheExe $cacheExe -SlicerDir $SlicerDir -Target $Target -DepsDir $DepsDir -CleanDeps:$cleanDeps -Clean:($Clean -and $Slicer) -MaxJobs $MaxJobs
    $buildDir = $layout.BuildDir; $Target = $layout.Target

    Write-Step "[3/7] Setting up the Visual Studio environment..."
    Capture-VsEnvironment -VsInstall $vsInstall -Arch $Arch
    @($clangClExe, $clExe, $cmake, $ninjaExe, $cacheExe) | Where-Object { $_ } | ForEach-Object { Split-Path -Parent $_ } | Select-Object -Unique | ForEach-Object { $env:PATH = $_ + ";" + $env:PATH }
    Write-Status "env" "VS $Arch environment captured, tool dirs prepended to PATH"

    if (-not $NoMetrics -and -not $DryRun) { Write-Step "[4/7] Starting build-process resource monitor..."; Start-ResourceMonitor -IntervalSeconds $MetricsInterval } else { Write-Step "[4/7] Resource monitoring disabled" }

    if ($SkipDeps) { Write-Step "[5/7] Skipping dependencies (-SkipDeps)" } else {
        Write-Step "[5/7] Checking dependencies..."
        $depsBuildDir = $DepsDir; $depsCompiler = if ($ClangCl) { $clangClExe.Replace('/', '\') } else { $clExe }
        Check-Dependencies -Cmake $cmake -Compiler $depsCompiler -Config $Config -DepsBuildDir $depsBuildDir -MaxJobs $MaxJobs -DepsTarget $DepsTarget -DepsArgs $DepsArgs
        if ($PackDeps) { Write-Step "[5.1/7] Packing dependencies..."; if ($DryRun) { Write-Host "  [dry-run] would pack $depsBuildDir into deps\OrcaSlicer_dep.zip" -ForegroundColor DarkGray } else { $zipPath = Pack-Dependencies -DepsBuildDir $depsBuildDir -OutputPath (Join-Path $RepoRoot "deps\OrcaSlicer_dep.zip"); Write-Host ""; Write-Host "  Dependencies packed successfully!" -ForegroundColor Green; Write-Host "  Archive: $zipPath" }; return }
    }

    if (-not $Slicer) { Stop-ResourceMonitor; Write-Step "Dependencies ready in $DepsDir"; return }

    Write-Step "[6/7] Configuring and building..."
    $cmakeArgs = Get-SlicerConfigureArgs -BuildDir $buildDir -Config $Config -Target $Target -NoPch:$NoPch -Asan:$Asan -Tests:$Tests -Msbuild:$Msbuild -Ninja:$Ninja -ClangCl:$ClangCl -Arch $Arch -DepsDir $DepsDir -ccacheExe $cacheExe -DepsCompiler $depsCompiler -IncludeEnv $env:INCLUDE -RunnerTemp $env:RUNNER_TEMP -ExtraArgs $SlicerArgs

    $generator = if ($Msbuild) { Get-VsGenerator -Version $vsRelease } else { "Ninja Multi-Config" }
    Write-Status "generator" $generator

    $configureCompiler = if ($Msbuild) { $null } elseif ($ClangCl) { $clangClExe.Replace('/', '\') } else { $clExe }
    # Strip Strawberry one final time: VS env capture may have added it back
    $env:PATH = ($env:PATH -split ';' | Where-Object { $_ -notlike '*Strawberry\c\bin' }) -join ';'
    $result = Invoke-ConfigureAndBuild -Cmake $cmake -BuildDir $buildDir -Config $Config -Target $Target -MaxJobs $MaxJobs -Generator $generator -Compiler $configureCompiler -CMakeArgs $cmakeArgs -NoConfigure:$NoConfigure -InstallSlicer:$InstallSlicer -VerboseBuild:$Verbose
    $timing = $result.Timing; $installTime = $result.InstallTime

    $testTime = [TimeSpan]::Zero
    if ($RunTests) { $testTime = Invoke-TestStep -Cmake $cmake -BuildDir $buildDir -Config $Config }
    if ($Gettext) { $null = Invoke-GettextStep }
    $installerPath = $null
    if ($Installer) {
        $null = Invoke-PackageStep -Cmake $cmake -BuildDir $buildDir -Config $Config -Arch $Arch -NsisExe $nsisExe -RepoRoot $RepoRoot
        if (-not $DryRun) { $installerPath = Get-InstallerOutputPath -BuildDir $buildDir -Arch $Arch -RepoRoot $RepoRoot }
    }

    Show-BuildSummary -Timing $timing -InstallTime $installTime -TestTime $testTime -InstallerPath $installerPath -CcachePath $(if ($Cache -eq "ccache") { $cacheExe } else { $null })
    $buildSucceeded = $true
    if ($Launch -and $buildSucceeded -and -not $DryRun) { Launch-Application -BuildDir $buildDir -Config $Config -Wait:$LaunchWait }
} catch {
    Stop-ResourceMonitor; Show-ResourceSummary; Write-Host ""; Write-Host "BUILD FAILED: $($_.Exception.Message)" -ForegroundColor Red
    if ($_.InvocationInfo) { Write-Host ("COMMAND: " + $_.InvocationInfo.MyCommand) -ForegroundColor DarkRed; Write-Host ("INVOKED AS: " + $_.InvocationInfo.InvocationName) -ForegroundColor DarkRed; Write-Host ("AT LINE: " + $_.InvocationInfo.ScriptLineNumber + " -> " + "$($_.InvocationInfo.Line)".Trim()) -ForegroundColor DarkRed; Write-Host ("EXCEPTION: " + $_.Exception.GetType().FullName) -ForegroundColor DarkRed }
    if ($_.ScriptStackTrace) { Write-Host $_.ScriptStackTrace -ForegroundColor DarkRed }
    exit 1
} finally { Stop-ResourceMonitor; Pop-Location }

exit 0
