# Unit: Configure and build
# Extracts the configure+build+install sequence from build_win.ps1 into a reusable function.

function Invoke-ConfigureAndBuild {
    param(
        [string] $Cmake,
        [string] $BuildDir,
        [string] $Config,
        [string] $Target,
        [int]    $MaxJobs,
        [string] $Generator,
        [string] $Compiler,
        [string[]] $CMakeArgs,
        [switch] $NoConfigure,
        [switch] $VerboseBuild,
        [switch] $InstallSlicer
    )

    $timing = Configure-Build -Cmake $Cmake -BuildDir $BuildDir -Config $Config -Target $Target `
        -NoConfigure:$NoConfigure -MaxJobs $MaxJobs -VerboseBuild:$VerboseBuild `
        -Generator $Generator -Compiler $Compiler -CMakeArgs $CMakeArgs

    $installTime = [TimeSpan]::Zero
    if ($InstallSlicer) {
        $installTime = Install-Build -Cmake $Cmake -BuildDir $BuildDir -Config $Config
    }

    return [pscustomobject]@{
        Timing      = $timing
        InstallTime = $installTime
    }
}

function Get-BaseCmakeArgs {
    param(
        [switch] $NoPch,
        [switch] $Asan,
        [switch] $Tests,
        [switch] $Msbuild,
        [switch] $Ninja,
        [switch] $ClangCl,
        [string] $Arch
    )

    $cmakeArgs = @()
    if ($NoPch) { $cmakeArgs += "-DSLIC3R_PCH=OFF" }
    if ($Asan) { $cmakeArgs += "-DSLIC3R_ASAN=ON" }
    if ($Tests) { $cmakeArgs += "-DBUILD_TESTS=ON" }
    $cmakeArgs += "-DORCA_TOOLS=ON"
    if ($Msbuild) { $cmakeArgs += "-A", $Arch }
    if (-not $Ninja -and $ClangCl) { $cmakeArgs += "-T", "ClangCL" }

    return $cmakeArgs
}

function Pin-JpegToDeps {
    param(
        [string[]] $CmakeArgs,
        [string] $DepsDir
    )

    $cmakeArgs = $CmakeArgs

    # find_package would otherwise pick a libjpeg without JCS_EXT_RGBA.
    $depsInstallRoot = $DepsDir
    $depsInstallDir = Join-Path $depsInstallRoot "OrcaSlicer_dep/usr/local"
    if (Test-Path $depsInstallDir -PathType Container) {
        $depsRootFull = (Resolve-Path -LiteralPath $depsInstallRoot).Path
        $depsInstallDir = Join-Path $depsRootFull "OrcaSlicer_dep/usr/local"
        $depsInstallDir = $depsInstallDir.Replace('\', '/')
        $cmakeArgs += "-DDEP_BUILD_DIR=$($depsRootFull.Replace('\', '/'))"
        $cmakeArgs += "-DCMAKE_PREFIX_PATH=$depsInstallDir"
        $cmakeArgs += "-DJPEG_INCLUDE_DIR=$depsInstallDir/include"
        $jpegLib = Join-Path $depsInstallDir "lib/jpeg.lib"
        if (Test-Path $jpegLib -PathType Leaf) {
            $cmakeArgs += "-DJPEG_LIBRARY=$jpegLib"
        }
    }

    return $cmakeArgs
}

function Add-CcacheLaunchers {
    param(
        [string[]] $CmakeArgs,
        [string] $ccacheExe
    )

    $cmakeArgs = $CmakeArgs

    # CMake routes compiles through cache only when named as launcher
    if ($ccacheExe) {
        $cmakeArgs += "-DCMAKE_C_COMPILER_LAUNCHER=$ccacheExe"
        $cmakeArgs += "-DCMAKE_CXX_COMPILER_LAUNCHER=$ccacheExe"
    }

    return $cmakeArgs
}

function Strip-StrawberryIncludeFromIncludeEnv {
    param(
        [string] $IncludeEnv
    )

    # Strip Strawberry Perl's MinGW include dir so it can't shadow deps' libjpeg-turbo
    if ($IncludeEnv) {
        $env:INCLUDE = ($IncludeEnv -split ';' | Where-Object { $_ -notlike '*Strawberry*' }) -join ';'
    }
}

function Remove-StrawberryJpegInclude {
    param([string]$RunnerTemp)

    # Strawberry's c\include has stale jpeglib.h; delete only c\include, keep perl for cmake.exe
    if ($RunnerTemp) {
        $strawberryInclude = Join-Path $RunnerTemp 'Strawberry\c\include'
        if (Test-Path $strawberryInclude -PathType Container) {
            Remove-Item $strawberryInclude -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

function Apply-JpegPinAndEnv {
    param(
        [string[]] $CmakeArgs,
        [string] $DepsDir,
        [string] $ccacheExe,
        [string] $IncludeEnv,
        [string] $RunnerTemp
    )

    $cmakeArgs = $CmakeArgs
    $cmakeArgs = Pin-JpegToDeps -CmakeArgs $cmakeArgs -DepsDir $DepsDir
    $cmakeArgs = Add-CcacheLaunchers -CmakeArgs $cmakeArgs -ccacheExe $ccacheExe
    Strip-StrawberryIncludeFromIncludeEnv -IncludeEnv $IncludeEnv
    Remove-StrawberryJpegInclude -RunnerTemp $RunnerTemp

    return $cmakeArgs
}

function Get-SlicerConfigureArgs {
    param(
        [string] $BuildDir,
        [string] $Config,
        [string] $Target,
        [switch] $NoPch,
        [switch] $Asan,
        [switch] $Tests,
        [switch] $Msbuild,
        [switch] $Ninja,
        [switch] $ClangCl,
        [string] $Arch,
        [string] $DepsDir,
        [string] $ccacheExe,
        [string] $DepsCompiler,
        [string] $IncludeEnv,
        [string] $RunnerTemp,
        [string[]] $ExtraArgs
    )

    $baseArgs = @(Get-BaseCmakeArgs -NoPch:$NoPch -Asan:$Asan -Tests:$Tests -Msbuild:$Msbuild -Ninja:$Ninja -ClangCl:$ClangCl -Arch $Arch)
    if ($env:ORCA_UPDATER_SIG_KEY) { $baseArgs += "-DORCA_UPDATER_SIG_KEY=$env:ORCA_UPDATER_SIG_KEY" }
    if ($env:ORCA_UPDATER_PUBLISHER) { $baseArgs += "-DORCA_UPDATER_PUBLISHER=$env:ORCA_UPDATER_PUBLISHER" }
    if ($env:ORCA_BUILD_TIMESTAMP) { $baseArgs += "-DORCA_BUILD_TIMESTAMP=$env:ORCA_BUILD_TIMESTAMP" }
    # ON or 1 means release, so ORCA_RELEASE_BUILD=OFF stays a developer build.
    if ($env:ORCA_RELEASE_BUILD -eq "ON" -or $env:ORCA_RELEASE_BUILD -eq "1") { $baseArgs += "-DORCA_RELEASE_BUILD=ON" }
    # ccache 4.9 cannot cache a compile with /Zi, which SLIC3R_MSVC_PDB adds by
    # default. Embed the symbols in the objects instead (/Z7) and let the linker
    # write the PDB, so the cache works and the PDB artifact still ships.
    if ($ccacheExe -and -not $ClangCl -and -not $Msbuild) {
        $baseArgs += "-DSLIC3R_MSVC_PDB=OFF"
        $baseArgs += "-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded"
        # MSVC writes a timestamp into the .pch, so every clean build produced a
        # different PCH and no /Yu compile could ever hit. /Brepro makes the
        # compiler output deterministic, which also makes the PCH stable. Passing
        # CMAKE_*_FLAGS replaces CMake's MSVC defaults instead of appending, so
        # restate them: without /EHsc the warning-as-error targets fail on C4530.
        $baseArgs += "-DCMAKE_C_FLAGS=/DWIN32 /D_WINDOWS /Brepro"
        $baseArgs += "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /GR /EHsc /Brepro"
        $baseArgs += "-DCMAKE_EXE_LINKER_FLAGS_RELEASE=/INCREMENTAL:NO /DEBUG /OPT:REF /OPT:ICF"
        $baseArgs += "-DCMAKE_SHARED_LINKER_FLAGS_RELEASE=/INCREMENTAL:NO /DEBUG /OPT:REF /OPT:ICF"
    }
    # Last, because CMake takes the last definition of a variable on the
    # command line, so -SlicerArgs can override anything above.
    if ($ExtraArgs) { $baseArgs += $ExtraArgs }
    return Apply-JpegPinAndEnv -CmakeArgs $baseArgs -DepsDir $DepsDir -ccacheExe $ccacheExe -IncludeEnv $IncludeEnv -RunnerTemp $RunnerTemp
}