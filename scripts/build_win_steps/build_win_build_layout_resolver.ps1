# Unit: Build layout resolution
# Decides build directory, target, display preset and cleans if requested.

function Resolve-BuildTree {
    param(
        [string]$Config,
        [string]$Arch,
        [switch]$ClangCl
    )

    $configDirs = @{
        "release"         = "build"
        "debug"           = "build-dbg"
        "relwithdebinfo"  = "build-dbginfo"
        "minsizerel"      = "build-minsize"
    }
    $configLower = $Config.ToLower()
    if (-not $configDirs.ContainsKey($configLower)) {
        throw "Unknown configuration '$Config'. Known configurations: release, debug, relwithdebinfo, minsizerel."
    }
    $treeName = $configDirs[$configLower]

    # A tree is only good for the configuration, compiler and architecture it
    # was made with. MSVC x64 keeps the historical name, because that is the
    # tree the docs, the IDE and the tools that look for a build already use.
    if ($ClangCl) { $treeName += "-clang" }
    if ($Arch -eq "ARM64") { $treeName += "-arm64" }

    return $treeName
}

function Resolve-DepsTree {
    param(
        [string]$Config,
        [string]$Arch,
        [switch]$ClangCl
    )

    # Release, RelWithDebInfo and MinSizeRel all link the /MD dependencies, so
    # they share one tree rather than each paying for its own. Debug needs /MDd
    # and cannot. deps/CMakeLists.txt makes the same split.
    $configTrees = @{
        "release"        = "build"
        "debug"          = "build-dbg"
        "relwithdebinfo" = "build"
        "minsizerel"     = "build"
    }
    $configLower = $Config.ToLower()
    if (-not $configTrees.ContainsKey($configLower)) {
        throw "Unknown configuration '$Config'. Known configurations: release, debug, relwithdebinfo, minsizerel."
    }
    $treeName = $configTrees[$configLower]

    if ($ClangCl) { $treeName += "-clang" }
    if ($Arch -eq "ARM64") { $treeName += "-arm64" }

    return "deps/$treeName"
}

function Resolve-BuildPreset {
    param(
        [string]$Preset,
        [switch]$ClangCl,
        [switch]$Ninja,
        [switch]$Msvc,
        [switch]$Msbuild,
        [string]$Cache
    )

    if ($Preset) { return $Preset }
    elseif ($ClangCl -and $Ninja -and $Cache -eq "ccache") { return "x64-clang-cache" }
    elseif ($ClangCl -and $Ninja) { return "x64-clang" }
    elseif ($Msvc -and $Ninja) { return "x64-msvc" }
    elseif ($Msvc -and $Msbuild) { return "x64-msbuild" }
    else { return "custom" }
}

function Resolve-BuildDir {
    param(
        [string]$TreeName,
        [string]$SlicerDir
    )
    if ($SlicerDir) { return $SlicerDir }
    return $TreeName
}

function Resolve-BuildLayout {
    param(
        [Parameter(Mandatory)] [string] $Config,
        [Parameter(Mandatory)] [string] $Arch,
        [switch] $ClangCl,
        [switch] $Ninja,
        [switch] $Msvc,
        [switch] $Msbuild,
        [string] $Preset,
        [string] $Cache,
        [string] $CacheExe,
        [string] $SlicerDir,
        [string] $Target,
        [string] $DepsDir,
        [switch] $CleanDeps,
        [switch] $Clean,
        [int] $MaxJobs
    )

    $treeName = Resolve-BuildTree -Config $Config -Arch $Arch -ClangCl:$ClangCl
    $displayPreset = Resolve-BuildPreset -Preset $Preset -ClangCl:$ClangCl -Ninja:$Ninja -Msvc:$Msvc -Msbuild:$Msbuild -Cache:$Cache
    $buildDir = Resolve-BuildDir -TreeName $treeName -SlicerDir:$SlicerDir

    if (-not $Target) { $Target = "all" }
    if (-not $DepsDir) { $DepsDir = Resolve-DepsTree -Config $Config -Arch $Arch -ClangCl:$ClangCl }

    if ($Cache -and $Cache -ne "off" -and -not $CacheExe) {
        throw "$Cache is required for cache builds. Install it, add it to PATH, or set ORCA_$($Cache.ToUpperInvariant())."
    }

    Write-Status "preset"  "$displayPreset ($buildDir)"
    Write-Status "target"  "$Target ($Config)"
    Write-Status "arch"    $Arch
    Write-Status "compiler" $(if ($ClangCl) { "clang-cl" } else { "cl" })
    Write-Status "generator" $(if ($Ninja) { "Ninja" } else { "MSBuild" })
    Write-Status "deps"    $DepsDir
    Write-Status "jobs"    $(if ($MaxJobs -gt 0) { "$MaxJobs" } else { "auto" })

    Clean-Build -BuildDir $buildDir -Clean:$Clean
    Clean-Dependencies -DepsDir $DepsDir -CleanDeps:$CleanDeps

    return [pscustomobject]@{
        BuildDir       = $buildDir
        Target         = $Target
        DisplayPreset  = $displayPreset
        TreeName       = $treeName
        DepsDir        = $DepsDir
    }
}

function Clean-Build {
    param(
        [string]$BuildDir,
        [switch]$Clean
    )
    if ($Clean -and (Test-Path $BuildDir)) {
        Write-Status "clean" "Removing $BuildDir"
        if (-not $global:DryRun) { Remove-Item $BuildDir -Recurse -Force }
    }
}

function Clean-Dependencies {
    param(
        [string]$DepsDir,
        [switch]$CleanDeps
    )
    if ($CleanDeps -and (Test-Path $DepsDir)) {
        Write-Status "clean" "Removing $DepsDir"
        if (-not $global:DryRun) { Remove-Item $DepsDir -Recurse -Force }
    }
}