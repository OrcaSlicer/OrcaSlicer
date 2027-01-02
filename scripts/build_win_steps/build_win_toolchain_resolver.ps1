# Unit: Toolchain resolution
# Resolves Visual Studio, clang-cl, CMake, Ninja and ccache.

function Resolve-Tool {
    param([string]$Name, [string]$EnvVar, [string]$Hint)
    $override = [Environment]::GetEnvironmentVariable($EnvVar)
    if ($override) {
        if (Test-Path $override) { return (Resolve-Path $override).Path }
        throw "$EnvVar points at '$override', which does not exist."
    }
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($cmd) { return $cmd.Source }
    throw "No $Name found. $Hint"
}

function Find-VsInstall {
    param([string] $Version)

    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vswhereArgs = @("-latest", "-products", "*",
            "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
            "-property", "installationPath")
        if ($Version) { $vswhereArgs += @("-version", (Get-VsVersionRange $Version)) }
        $found = & $vswhere @vswhereArgs 2>$null
        if ($found) {
            # vswhere can return an 8.3 path; ccache's CreateProcess cannot
            # spawn cl.exe through it, so resolve the long form here.
            return (Get-Item -LiteralPath $found.Trim()).FullName
        }
    }

    # The installer directory is named after the year for 2019 and 2022, and
    # after the major version for 2026.
    $folders = if ($Version) { @($(if ($Version -eq "2026") { "18" } else { $Version })) } else { @("2022", "18", "2019") }
    foreach ($folder in $folders) {
        foreach ($root in @("$env:ProgramFiles\Microsoft Visual Studio\$folder", "${env:ProgramFiles(x86)}\Microsoft Visual Studio\$folder")) {
            if (-not (Test-Path $root)) { continue }
            $edition = Get-ChildItem $root -Directory -ErrorAction SilentlyContinue |
                Where-Object { Test-Path (Join-Path $_.FullName "VC\Auxiliary\Build\vcvarsall.bat") } |
                Select-Object -First 1
            if ($edition) { return $edition.FullName }
        }
    }
    return $null
}

function Resolve-Compiler {
    param(
        [Parameter(Mandatory)] [string] $VsInstall,
        [switch] $ClangCl,
        [switch] $Msvc,
        [string] $Arch
    )
    $clangClExe = $null
    $clExe = $null

    if ($ClangCl) {
        if ($env:ORCA_CLANG_CL) {
            if (-not (Test-Path $env:ORCA_CLANG_CL)) { throw "ORCA_CLANG_CL points at '$env:ORCA_CLANG_CL', which does not exist." }
            $clangClExe = (Resolve-Path $env:ORCA_CLANG_CL).Path
        } else {
            $clangCmd = Get-Command clang-cl -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($clangCmd) { $clangClExe = (Get-Item -LiteralPath $clangCmd.Source).FullName }
            else {
                $vsClang = Join-Path $VsInstall "VC\Tools\Llvm\x64\bin\clang-cl.exe"
                if (Test-Path $vsClang) { $clangClExe = $vsClang }
            }
        }
        if (-not $clangClExe) { throw "clang-cl was not found. Install LLVM and add it to PATH, set ORCA_CLANG_CL, or install the C++ Clang tools for Windows component in Visual Studio." }
    }

    if ($Msvc) {
        $hostArch = if ($env:PROCESSOR_ARCHITECTURE -eq "ARM64") { "arm64" } else { "x64" }
        $targetArch = if ($Arch -eq "ARM64") { "arm64" } else { "x64" }
        $vsCl = Get-ChildItem -Path (Join-Path $VsInstall "VC\Tools\MSVC\*\\bin\\Host$hostArch\$targetArch\cl.exe") -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
        if ($vsCl) { $clExe = (Get-Item -LiteralPath $vsCl.FullName).FullName }
        else {
            $clCmd = Get-Command cl -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($clCmd) { $clExe = (Get-Item -LiteralPath $clCmd.Source).FullName }
        }
        if (-not $clExe) { throw "cl.exe was not found. Install Visual Studio with the C++ workload, or point -ClangPath/ORCA_CLANG_CL at clang-cl.exe." }
    }

    [pscustomobject]@{ ClangClExe = $clangClExe; ClExe = $clExe }
}

function Download-CmakeFromGitHub {
    # Official CMake not on PATH after stripping Strawberry's bin dirs.
    # Strawberry's cmake has a broken FindIconv.cmake that fails slicer configure.
    Write-Warning "Official CMake not found on PATH. Downloading CMake from GitHub releases..."
    $cmakeVersion = "3.29.3"
    $cmakeDir = Join-Path $(if ($env:RUNNER_TEMP) { $env:RUNNER_TEMP } else { $env:TEMP }) "CMake-$cmakeVersion"
    $cmakeZip = Join-Path $env:TEMP "cmake-$cmakeVersion-windows-x86_64.zip"
    $cmakeUrl = "https://github.com/Kitware/CMake/releases/download/v$cmakeVersion/cmake-$cmakeVersion-windows-x86_64.zip"
    if (-not (Test-Path $cmakeDir)) {
        Invoke-WebRequest -Uri $cmakeUrl -OutFile $cmakeZip -TimeoutSec 300
        Expand-Archive -Path $cmakeZip -DestinationPath $env:TEMP -Force
        Rename-Item -Path (Join-Path $env:TEMP "cmake-$cmakeVersion-windows-x86_64") -NewName $cmakeDir -Force
    }
    $cmake = Join-Path $cmakeDir "bin\cmake.exe"
    if (-not (Test-Path $cmake)) { throw "Downloaded CMake not found at $cmake" }
    Write-Status "cmake" "$cmake (downloaded from GitHub releases)"
    return $cmake
}

function Resolve-Cmake {
    try {
        $cmake = Resolve-Tool "cmake" "ORCA_CMAKE" "Install CMake 3.21 or newer and add it to PATH, or set ORCA_CMAKE."
    } catch {
        $cmake = Download-CmakeFromGitHub
    }

    $cmakeVersion = (& $cmake --version | Select-Object -First 1)
    if ($cmakeVersion -match "cmake version (\d+)\.(\d+)") {
        if ([int]$Matches[1] -lt 3 -or ([int]$Matches[1] -eq 3 -and [int]$Matches[2] -lt 21)) {
            throw "CMake 3.21 or newer is required, found: $cmakeVersion"
        }
    }
    $cmake
}

function Get-CompilerCachePath {
    # Probed before build_win.ps1 strips Strawberry from PATH, and answered even
    # when -Cache is unset: that is the run that has to find the cache itself,
    # and a ccache only Strawberry ships is still on PATH at this point.
    param(
        [string] $Cache,
        [switch] $Ninja
    )

    $name = if ($Cache) { $Cache } elseif ($Ninja) { "ccache" } else { return $null }
    if ($name -eq "off") { return $null }

    $overrideVar = "ORCA_" + $name.ToUpperInvariant()
    $override = [Environment]::GetEnvironmentVariable($overrideVar)
    if ($override) {
        if (-not (Test-Path $override)) { throw "$overrideVar points at '$override', which does not exist." }
        return (Resolve-Path $override).Path
    }
    $command = Get-Command $name -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }

    # ccache is often installed without touching PATH: winget drops it in
    # %LOCALAPPDATA%\Microsoft\WinGet\Links, and Strawberry Perl ships one in
    # c\bin. Try those before giving up.
    $known = @(
        Join-Path $env:LOCALAPPDATA "Microsoft\WinGet\Links\ccache.exe",
        Join-Path $env:ProgramFiles "Strawberry\perl\bin\ccache.exe",
        "C:\Strawberry\c\bin\ccache.exe",
        "C:\Strawberry\perl\bin\ccache.exe"
    )
    foreach ($candidate in $known) {
        if (Test-Path $candidate -PathType Leaf) { return (Resolve-Path $candidate).Path }
    }
    return $null
}

function Resolve-Toolchain {
    param(
        [switch] $ClangCl,
        [switch] $Msvc,
        [switch] $Ninja,
        [string] $Cache,
        [string] $Arch,
        [string] $CcachePath,
        [string] $Vs
    )

    $vsInstall = Find-VsInstall -Version $Vs
    if (-not $vsInstall) {
        $wanted = if ($Vs) { "Visual Studio $Vs" } else { "Visual Studio 2022 or newer" }
        throw "$wanted with the C++ toolset was not found. Install the 'Desktop development with C++' workload."
    }
    $vsRelease = if ($Vs) { $Vs } else { Get-VsReleaseFromInstall -VsInstall $vsInstall }
    if (-not $vsRelease) { $vsRelease = "2022" }

    $compiler = Resolve-Compiler -VsInstall $vsInstall -ClangCl:$ClangCl -Msvc:$Msvc -Arch $Arch
    $cmake = Resolve-Cmake

    $ninjaExe = $null
    if ($Ninja) {
        $ninjaExe = Resolve-Tool "ninja" "ORCA_NINJA" "Install Ninja and add it to PATH, or set ORCA_NINJA."
    }

    $cacheExe = $null
    if ($Cache -and $Cache -ne "off") {
        # One override per tool, so -Cache sccache does not read ORCA_CCACHE.
        $overrideVar = "ORCA_" + $Cache.ToUpperInvariant()
        $override = [Environment]::GetEnvironmentVariable($overrideVar)
        if ($override) {
            if (-not (Test-Path $override)) { throw "$overrideVar points at '$override', which does not exist." }
            $cacheExe = (Resolve-Path $override).Path
        } elseif ($CcachePath -and $Cache -eq "ccache") {
            $cacheExe = $CcachePath
        } else {
            $cacheCmd = Get-Command $Cache -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($cacheCmd) { $cacheExe = (Get-Item -LiteralPath $cacheCmd.Source).FullName }
        }
        if (-not $cacheExe) { throw "$Cache was not found. Install it, add it to PATH, or set $overrideVar." }
    }

    # The caller reports these; one place decides the order the build log reads in.

    [pscustomobject]@{
        VsInstall   = $vsInstall
        VsRelease   = $vsRelease
        Generator   = (Get-VsGenerator -Version $vsRelease)
        ClangClExe  = $compiler.ClangClExe
        ClExe       = $compiler.ClExe
        Cmake       = $cmake
        NinjaExe    = $ninjaExe
        CacheExe    = $cacheExe
    }
}