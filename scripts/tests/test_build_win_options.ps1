<#
.SYNOPSIS
    Tests the decisions build_win.ps1 makes before it builds anything.

.DESCRIPTION
    The batch file this replaced had its own option parser and a suite for it.
    PowerShell parses this script's options, so what is left to get wrong is the
    naming and the commands: which tree a configuration and toolchain get, which
    Visual Studio release a path or a pin means, what WinGet is asked for, how
    ccache is selected (preset, -Cache, ORCA_CCACHE, PATH, fallback locations),
    and that -DryRun prints instead of running.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$here = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
. (Join-Path $here '..\build_win_steps\build_win_console_output.ps1')
. (Join-Path $here '..\build_win_steps\build_win_orchestrator.ps1')
. (Join-Path $here '..\build_win_steps\build_win_prerequisites.ps1')
. (Join-Path $here '..\build_win_steps\build_win_build_layout_resolver.ps1')
. (Join-Path $here '..\build_win_steps\build_win_dependency_tasks.ps1')
. (Join-Path $here '..\build_win_steps\build_win_toolchain_resolver.ps1')
. (Join-Path $here '..\build_win_steps\build_win_cmake_invocation.ps1')
. (Join-Path $here '..\build_win_steps\build_win_slicer_arg_builder.ps1')

$failures = New-Object System.Collections.Generic.List[string]
function Assert-Equal {
    param($Expected, $Actual, [string]$Message)
    if ($Expected -ne $Actual) {
        $failures.Add("$Message`n    expected: [$Expected]`n    actual:   [$Actual]")
    }
}
function Assert-Throws {
    param([scriptblock]$Body, [string]$Message)
    try { & $Body } catch { return }
    $failures.Add("$Message (nothing was thrown)")
}

Write-Host 'build tree names'
Assert-Equal 'build' (Resolve-BuildTree -Config Release -Arch x64) 'MSVC x64 release keeps the historical name'
Assert-Equal 'build-clang' (Resolve-BuildTree -Config Release -Arch x64 -ClangCl) 'clang-cl is in the name'
Assert-Equal 'build-dbg-clang' (Resolve-BuildTree -Config Debug -Arch x64 -ClangCl) 'debug and clang-cl combine'
Assert-Equal 'build-minsize-clang-arm64' (Resolve-BuildTree -Config MinSizeRel -Arch ARM64 -ClangCl) 'config, compiler and architecture all appear'
Assert-Equal 'build-arm64' (Resolve-BuildTree -Config Release -Arch ARM64) 'ARM64 without clang-cl'
Assert-Throws { Resolve-BuildTree -Config 'profile' -Arch x64 } 'an unknown configuration is refused'

Write-Host 'dependency tree names'
Assert-Equal 'deps/build' (Resolve-DepsTree -Config Release -Arch x64) 'release deps keep the historical name'
Assert-Equal 'deps/build-dbg' (Resolve-DepsTree -Config Debug -Arch x64) 'debug needs its own /MDd tree'
Assert-Equal 'deps/build' (Resolve-DepsTree -Config RelWithDebInfo -Arch x64) 'RelWithDebInfo links the release dependencies'
Assert-Equal 'deps/build' (Resolve-DepsTree -Config MinSizeRel -Arch x64) 'MinSizeRel links the release dependencies'
Assert-Equal 'deps/build-clang' (Resolve-DepsTree -Config Release -Arch x64 -ClangCl) 'clang-cl deps are separate'
Assert-Equal 'deps/build-dbg-clang-arm64' (Resolve-DepsTree -Config Debug -Arch ARM64 -ClangCl) 'every part of the tree name'
Assert-Throws { Resolve-DepsTree -Config 'profile' -Arch x64 } 'an unknown configuration is refused'

Write-Host 'Visual Studio releases'
Assert-Equal 'Visual Studio 16 2019' (Get-VsGenerator -Version 2019) '2019 generator'
Assert-Equal 'Visual Studio 17 2022' (Get-VsGenerator -Version 2022) '2022 generator'
Assert-Equal 'Visual Studio 18 2026' (Get-VsGenerator -Version 2026) '2026 generator'
Assert-Equal '[16.0,17.0)' (Get-VsVersionRange -Version 2019) '2019 version range'
Assert-Equal '[17.0,18.0)' (Get-VsVersionRange -Version 2022) '2022 version range'
Assert-Equal '[18.0,19.0)' (Get-VsVersionRange -Version 2026) '2026 version range'
Assert-Equal '2022' (Get-VsReleaseFromInstall -VsInstall 'C:\Program Files\Microsoft Visual Studio\2022\Community') 'a year-named install directory'
Assert-Equal '2019' (Get-VsReleaseFromInstall -VsInstall 'C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools') '2019 install directory'
Assert-Equal '2026' (Get-VsReleaseFromInstall -VsInstall 'C:\Program Files\Microsoft Visual Studio\18\Community') '2026 is named for its major version'
Assert-Equal $null (Get-VsReleaseFromInstall -VsInstall 'C:\Somewhere\Else') 'an unrelated path names no release'

Write-Host 'prerequisite packages'
$vs = Get-VsInstallPackages -Edition buildtools -Release 2022 -ClangCl -Arch x64
Assert-Equal 'Microsoft.VisualStudio.2022.BuildTools' $vs.Id 'the 2022 build tools id'
if (-not ($vs.Components -contains 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64')) { $failures.Add('the C++ toolset is missing from the components') }
if (-not ($vs.Components -contains 'Microsoft.VisualStudio.Component.VC.Llvm.Clang')) { $failures.Add('clang-cl is missing from a -ClangCl install') }
if ($vs.Components -contains 'Microsoft.VisualStudio.Component.VC.Tools.ARM64') { $failures.Add('ARM64 tools must not be installed for an x64 build') }
if ($vs.Components -contains 'Microsoft.VisualStudio.Component.VC.CoreIde') { $failures.Add('the IDE component must not be installed for build tools') }

$vs = Get-VsInstallPackages -Edition ide -Release 2026 -Arch ARM64
Assert-Equal 'Microsoft.VisualStudio.Community' $vs.Id '2026 has no year in its WinGet id'
Assert-Equal 'Microsoft.VisualStudio.Component.VC.CoreIde' $vs.Components[0] 'the IDE component comes first for an IDE install'
if (-not ($vs.Components -contains 'Microsoft.VisualStudio.Component.VC.Tools.ARM64')) { $failures.Add('an ARM64 build needs the ARM64 tools') }
if ($vs.Components -contains 'Microsoft.VisualStudio.Component.VC.Llvm.Clang') { $failures.Add('clang-cl must not be installed unless it is used') }

Write-Host 'installer detection'
if ((Test-NsisAvailable) -isnot [bool]) { $failures.Add('NSIS detection must answer with a boolean') }

Write-Host 'installer name and version'
Assert-Equal 'OrcaSlicer_Windows_Installer_V2.6.0-dev_x64.exe' (Get-InstallerName -Version '2.6.0-dev' -Arch 'x64') 'x64 installer name carries the version'
Assert-Equal 'OrcaSlicer_Windows_Installer_V2.6.0-dev_arm64.exe' (Get-InstallerName -Version '2.6.0-dev' -Arch 'ARM64') 'ARM64 installer name carries the architecture'
$repoRootForTests = (Resolve-Path (Join-Path $here '..\..')).Path
Assert-Equal '2.6.0-dev' (Get-SoftFeverVersion -RepoRoot $repoRootForTests) 'the version comes from version.inc'
Assert-Throws { Get-SoftFeverVersion -RepoRoot (Join-Path ([IO.Path]::GetTempPath()) 'orca-no-such-version-tree') } 'a missing version.inc is reported'

Write-Host 'updater configure flags'
$savedSigKey = $env:ORCA_UPDATER_SIG_KEY
$savedPublisher = $env:ORCA_UPDATER_PUBLISHER
$savedTimestamp = $env:ORCA_BUILD_TIMESTAMP
$savedRelease = $env:ORCA_RELEASE_BUILD
try {
    Remove-Item Env:\ORCA_UPDATER_SIG_KEY, Env:\ORCA_UPDATER_PUBLISHER, Env:\ORCA_BUILD_TIMESTAMP, Env:\ORCA_RELEASE_BUILD -ErrorAction SilentlyContinue
    $argsPlain = Get-SlicerConfigureArgs -BuildDir 'build' -Config Release -Target OrcaSlicer -Arch x64 -DepsDir 'deps\build'
    if ($argsPlain -match '-DORCA_(UPDATER_|BUILD_TIMESTAMP|RELEASE_BUILD)') { $failures.Add('unset updater variables must not add configure flags') }

    $env:ORCA_UPDATER_SIG_KEY = 'sig-key'
    $env:ORCA_UPDATER_PUBLISHER = 'Publisher Co'
    $env:ORCA_BUILD_TIMESTAMP = '2026-01-01T00:00:00Z'
    $env:ORCA_RELEASE_BUILD = 'ON'
    $argsSet = Get-SlicerConfigureArgs -BuildDir 'build' -Config Release -Target OrcaSlicer -Arch x64 -DepsDir 'deps\build'
    foreach ($flag in @('-DORCA_UPDATER_SIG_KEY=sig-key', '-DORCA_UPDATER_PUBLISHER=Publisher Co', '-DORCA_BUILD_TIMESTAMP=2026-01-01T00:00:00Z', '-DORCA_RELEASE_BUILD=ON')) {
        if ($argsSet -notcontains $flag) { $failures.Add("configure args must carry $flag") }
    }

    $env:ORCA_RELEASE_BUILD = '1'
    $argsOne = Get-SlicerConfigureArgs -BuildDir 'build' -Config Release -Target OrcaSlicer -Arch x64 -DepsDir 'deps\build'
    if ($argsOne -notcontains '-DORCA_RELEASE_BUILD=ON') { $failures.Add('ORCA_RELEASE_BUILD=1 must also request a release build') }

    $env:ORCA_RELEASE_BUILD = 'OFF'
    $argsOff = Get-SlicerConfigureArgs -BuildDir 'build' -Config Release -Target OrcaSlicer -Arch x64 -DepsDir 'deps\build'
    if ($argsOff -contains '-DORCA_RELEASE_BUILD=ON') { $failures.Add('ORCA_RELEASE_BUILD=OFF must stay a developer build') }
} finally {
    if ($null -eq $savedSigKey) { Remove-Item Env:\ORCA_UPDATER_SIG_KEY -ErrorAction SilentlyContinue } else { $env:ORCA_UPDATER_SIG_KEY = $savedSigKey }
    if ($null -eq $savedPublisher) { Remove-Item Env:\ORCA_UPDATER_PUBLISHER -ErrorAction SilentlyContinue } else { $env:ORCA_UPDATER_PUBLISHER = $savedPublisher }
    if ($null -eq $savedTimestamp) { Remove-Item Env:\ORCA_BUILD_TIMESTAMP -ErrorAction SilentlyContinue } else { $env:ORCA_BUILD_TIMESTAMP = $savedTimestamp }
    if ($null -eq $savedRelease) { Remove-Item Env:\ORCA_RELEASE_BUILD -ErrorAction SilentlyContinue } else { $env:ORCA_RELEASE_BUILD = $savedRelease }
}

Write-Host 'compiler cache detection'
$fakeDir = Join-Path ([IO.Path]::GetTempPath()) 'orca-fake-ccache'
Remove-Item $fakeDir -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $fakeDir | Out-Null
$fakeCcache = Join-Path $fakeDir 'ccache.cmd'
Set-Content -LiteralPath $fakeCcache -Value '@echo off' -Encoding ASCII
$savedPath = $env:PATH
$savedOverride = $env:ORCA_CCACHE
try {
    $env:PATH = "$fakeDir;$savedPath"
    # The default run names no cache, and it is the one that has to find it.
    Assert-Equal $fakeCcache (Get-CompilerCachePath -Ninja) 'an unset -Cache finds ccache on PATH when Ninja is used'
    Assert-Equal $fakeCcache (Get-CompilerCachePath -Cache 'ccache') 'an explicit ccache is found the same way'
    Assert-Equal $null (Get-CompilerCachePath -Cache 'off') '-Cache off looks for nothing'
    Assert-Equal $null (Get-CompilerCachePath) 'the Visual Studio generator runs no launcher'
    $env:ORCA_CCACHE = $fakeCcache
    Assert-Equal $fakeCcache (Get-CompilerCachePath -Ninja) 'ORCA_CCACHE is used before PATH'
    $env:ORCA_CCACHE = Join-Path $fakeDir 'missing.exe'
    Assert-Throws { Get-CompilerCachePath -Ninja } 'a broken ORCA_CCACHE is reported, not ignored'
} finally {
    if ($null -eq $savedOverride) { Remove-Item Env:\ORCA_CCACHE -ErrorAction SilentlyContinue } else { $env:ORCA_CCACHE = $savedOverride }
    $env:PATH = $savedPath
    Remove-Item $fakeDir -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host 'dry run'
$global:DryRun = $true
$threw = $false
try {
    Invoke-BuildStep -Label 'dry' -Command 'definitely-not-a-real-command' -Arguments @('--build', 'build') -MaxRetries 0
} catch {
    $threw = $true
}
if ($threw) { $failures.Add('-DryRun must not start the command') }

# What -DryRun must not touch: the trees it was asked to clean, and the record
# of a dependency build it did not perform.
$probe = Join-Path ([IO.Path]::GetTempPath()) 'orca-clean-probe'
Remove-Item $probe -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $probe | Out-Null
Clean-Build -BuildDir $probe -Clean
Clean-Dependencies -DepsDir $probe -CleanDeps
if (-not (Test-Path $probe)) { $failures.Add('-DryRun must not delete a tree it was told to clean') }
Remove-Item $probe -Recurse -Force -ErrorAction SilentlyContinue

$configureTree = Join-Path ([IO.Path]::GetTempPath()) 'orca-configure-probe'
Remove-Item $configureTree -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $configureTree | Out-Null
$probeCache = Join-Path $configureTree 'CMakeCache.txt'
Set-Content -LiteralPath $probeCache -Value 'probe' -Encoding ASCII
$null = Invoke-ConfigureStep -Cmake 'definitely-not-a-real-command' -BuildDir $configureTree -Config Release
if (-not (Test-Path $probeCache)) { $failures.Add('-DryRun must not remove an existing CMakeCache.txt') }
if (Test-Path "$probeCache.bak") { $failures.Add('-DryRun must not leave a CMakeCache.txt backup behind') }
Remove-Item $configureTree -Recurse -Force -ErrorAction SilentlyContinue

$root = Join-Path ([IO.Path]::GetTempPath()) 'orca-deps-probe'
Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
$source = Join-Path $root 'deps_src\dep_Probe'
New-Item -ItemType Directory -Force -Path $source | Out-Null
Set-Content -LiteralPath (Join-Path $source 'CMakeLists.txt') -Value 'project(probe)' -Encoding ASCII
$prefix = Join-Path $root 'deps\build\OrcaSlicer_dep\usr\local'
New-Item -ItemType Directory -Force -Path $prefix | Out-Null
$manifest = Join-Path $root 'deps\build\OrcaSlicer_dep\.deps-manifest'
$global:RepoRoot = $root
$null = Test-DepsTree -DepsPrefix $prefix -DepsManifest $manifest
if (Test-Path $manifest) { $failures.Add('-DryRun must not record a dependency build it did not perform') }
Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue

# The installer stage is rebuilt from scratch, so a dry run must leave the old
# stage in place and print both commands instead of running them.
$pkgRepo = Join-Path ([IO.Path]::GetTempPath()) 'orca-package-repo-probe'
$pkgBuild = Join-Path ([IO.Path]::GetTempPath()) 'orca-package-build-probe'
Remove-Item $pkgRepo, $pkgBuild -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $pkgRepo | Out-Null
Set-Content -LiteralPath (Join-Path $pkgRepo 'version.inc') -Value 'set(SoftFever_VERSION "9.9.9")' -Encoding ASCII
$oldStage = Join-Path $pkgBuild 'installer-stage'
New-Item -ItemType Directory -Force -Path $oldStage | Out-Null
$stageMarker = Join-Path $oldStage 'old-file.txt'
Set-Content -LiteralPath $stageMarker -Value 'keep' -Encoding ASCII
$threw = $false
try {
    $null = Invoke-PackageStep -Cmake 'definitely-not-a-real-command' -BuildDir $pkgBuild -Config Release -Arch x64 -NsisExe 'makensis' -RepoRoot $pkgRepo
} catch {
    $threw = $true
    $failures.Add("-DryRun must print the installer steps without running them: $($_.Exception.Message)")
}
if (-not (Test-Path $stageMarker)) { $failures.Add('-DryRun must not delete an existing installer stage') }
Remove-Item $pkgRepo, $pkgBuild -Recurse -Force -ErrorAction SilentlyContinue
$global:DryRun = $false

Write-Host 'cache preset selection'
Assert-Equal 'x64-clang-cache' (Resolve-BuildPreset -Preset $null -ClangCl -Ninja -Cache 'ccache') 'clang+ninja+ccache names the cache preset'
Assert-Equal 'x64-clang' (Resolve-BuildPreset -Preset $null -ClangCl -Ninja) 'clang+ninja without cache'
Assert-Equal 'x64-msvc' (Resolve-BuildPreset -Preset $null -Msvc -Ninja) 'msvc+ninja'
Assert-Equal 'x64-msbuild' (Resolve-BuildPreset -Preset $null -Msvc -Msbuild) 'msvc+msbuild'
Assert-Equal 'custom' (Resolve-BuildPreset -Preset $null) 'nothing set is custom'
Assert-Equal 'my-preset' (Resolve-BuildPreset -Preset 'my-preset') 'an explicit preset is returned as-is'

Write-Host 'cache guard: cache requested but no cache exe'
$threw = $false
try { Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'ccache' -CacheExe $null } catch { $threw = $true }
if (-not $threw) { $failures.Add('a cache build without a cache exe must throw') }

Write-Host 'cache guard: -Cache off needs no exe'
$threw = $false
try { Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'off' -CacheExe $null } catch { $threw = $true }
if ($threw) { $failures.Add('-Cache off must not throw without a cache exe') }

Write-Host 'cache guard: cache exe present is fine'
$threw = $false
try { Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'ccache' -CacheExe 'C:\Tools\ccache\ccache.exe' } catch { $threw = $true }
if ($threw) { $failures.Add('a cache build with a cache exe must not throw') }

Write-Host 'cache guard: build dir defaults to the tree name'
$layout = Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'off'
Assert-Equal 'build-clang' $layout.BuildDir 'no -SlicerDir means the tree name'

Write-Host 'cache guard: -SlicerDir overrides the build dir'
$layout = Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'off' -SlicerDir 'custom-build'
Assert-Equal 'custom-build' $layout.BuildDir '-SlicerDir wins over the tree name'

Write-Host 'cache guard: deps dir defaults to the deps tree name'
$layout = Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'off'
Assert-Equal 'deps/build-clang' $layout.DepsDir 'no -DepsDir means the deps tree name'

Write-Host 'cache guard: -DepsDir overrides the deps tree name'
$layout = Resolve-BuildLayout -Config Release -Arch x64 -ClangCl -Ninja -Cache 'off' -DepsDir 'custom-deps'
Assert-Equal 'custom-deps' $layout.DepsDir '-DepsDir wins over the deps tree name'

if ($failures.Count -gt 0) {
    Write-Host ''
    Write-Host "$($failures.Count) failure(s):" -ForegroundColor Red
    foreach ($failure in $failures) { Write-Host "  - $failure" -ForegroundColor Red }
    exit 1
}
Write-Host ''
Write-Host 'All build script option tests passed.' -ForegroundColor Green
