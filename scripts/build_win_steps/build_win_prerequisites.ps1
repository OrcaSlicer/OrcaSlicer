# Unit: Prerequisites, stale processes and installer tooling
# The decisions and side effects that happen before the script knows how the
# build will run: installing WinGet packages, stopping a stuck build, and
# finding the tools the installer needs.

function Get-VsVersionRange {
    param([Parameter(Mandatory)][string] $Version)
    # vswhere matches on the product version, which is the release's major.
    $ranges = @{ "2019" = "[16.0,17.0)"; "2022" = "[17.0,18.0)"; "2026" = "[18.0,19.0)" }
    return $ranges[$Version]
}

function Get-VsGenerator {
    param([Parameter(Mandatory)][string] $Version)
    $generators = @{ "2019" = "Visual Studio 16 2019"; "2022" = "Visual Studio 17 2022"; "2026" = "Visual Studio 18 2026" }
    return $generators[$Version]
}

function Get-VsReleaseFromInstall {
    param([string] $VsInstall)
    # 2019 and 2022 install under their year, 2026 under its major version.
    if ($VsInstall -match '\\Microsoft Visual Studio\\(?<folder>2019|2022|18)\\') {
        switch ($Matches.folder) {
            "2019" { return "2019" }
            "2022" { return "2022" }
            "18" { return "2026" }
        }
    }
    return $null
}

function Get-VsInstallPackages {
    param(
        [Parameter(Mandatory)][ValidateSet("buildtools", "ide")][string] $Edition,
        [Parameter(Mandatory)][string] $Release,
        [switch] $ClangCl,
        [string] $Arch
    )

    # Only 2019 and 2022 put the year in the WinGet id; 2026 is the unversioned one.
    $suffix = switch ($Release) { "2019" { ".2019" } "2022" { ".2022" } default { "" } }
    $editionName = if ($Edition -eq "ide") { "Community" } else { "BuildTools" }

    $components = @(
        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
        "Microsoft.VisualStudio.Component.VC.CMake.Project"
        "Microsoft.VisualStudio.Component.Windows11SDK.22621"
    )
    if ($Edition -eq "ide") { $components = @("Microsoft.VisualStudio.Component.VC.CoreIde") + $components }
    if ($ClangCl) { $components += @("Microsoft.VisualStudio.Component.VC.Llvm.Clang", "Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset") }
    # The x64 tools build the host tooling whatever the target is; ARM64 needs
    # its own toolset on top of them.
    if ($Arch -eq "ARM64") { $components += "Microsoft.VisualStudio.Component.VC.Tools.ARM64" }

    return [pscustomobject]@{
        Id         = "Microsoft.VisualStudio$suffix.$editionName"
        Components = $components
    }
}

function Install-Prerequisites {
    param(
        [string] $Release,
        # Empty unless -InstallVs was asked for, so it carries no ValidateSet.
        [string] $Edition,
        [switch] $ClangCl,
        [string] $Arch,
        [switch] $DryRun
    )

    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        throw "WinGet was not found. Install App Installer from the Microsoft Store, then run this again."
    }

    $packages = @()
    if ($Edition) {
        $vs = Get-VsInstallPackages -Edition $Edition -Release $Release -ClangCl:$ClangCl -Arch $Arch
        $packages += [pscustomobject]@{
            Name = "Visual Studio"
            Args = @("install", "-e", "--source=winget", "--id=$($vs.Id)", "--force", "--custom", "--add $($vs.Components -join ' ')")
        }
    }
    $packages += @(
        [pscustomobject]@{ Name = "CMake"; Args = @("install", "-e", "--source=winget", "--id=Kitware.CMake") }
        [pscustomobject]@{ Name = "Ninja"; Args = @("install", "-e", "--source=winget", "--id=Ninja-build.Ninja") }
        [pscustomobject]@{ Name = "Perl"; Args = @("install", "-e", "--source=winget", "--id=StrawberryPerl.StrawberryPerl") }
        [pscustomobject]@{ Name = "Git"; Args = @("install", "-e", "--source=winget", "--id=Git.Git") }
    )

    # Install what can be installed, then name what could not, rather than
    # stopping at the first failure and claiming nothing worked.
    $failed = @()
    foreach ($package in $packages) {
        Write-Host "  installing $($package.Name)..."
        if ($DryRun) {
            Write-Host ("  [dry-run] winget " + ($package.Args -join " ")) -ForegroundColor DarkGray
            continue
        }
        & winget @($package.Args)
        # WinGet reports "a version is already there" (-1978335135) and "already
        # the newest version" (-1978335189) as failures; installing over what is
        # in place is the point of this action, so neither counts.
        if ($LASTEXITCODE -notin @(0, -1978335135, -1978335189)) { $failed += $package.Name }
    }

    if ($DryRun) { Write-Host "  [dry-run] nothing was installed." -ForegroundColor DarkGray; return }
    if ($failed.Count -gt 0) { throw "Failed to install: $($failed -join ', ')." }

    # The new PATH cannot reach this shell, so the build has to be a new one.
    Write-Host ""
    Write-Host "Installed the prerequisites. Restart this shell so the new PATH takes effect, then run the build again."
}

function Stop-BuildProcesses {
    $stopped = 0
    foreach ($name in @("MSBuild", "ninja", "cl", "clang-cl")) {
        if ($global:DryRun) {
            Write-Host "  [dry-run] Stop-Process -Name $name" -ForegroundColor DarkGray
            continue
        }
        foreach ($process in @(Get-Process -Name $name -ErrorAction SilentlyContinue)) {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
            $stopped++
        }
    }
    if (-not $global:DryRun) { Write-Status "kill" "$stopped build process(es) stopped" }
}

function Resolve-NsisExe {
    $command = Get-Command makensis -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }
    # The NSIS installer writes its directory to the default value of this key.
    # A 32-bit NSIS lands in the WOW6432Node view, so look in both.
    foreach ($path in @("HKLM:\SOFTWARE\NSIS", "HKLM:\SOFTWARE\WOW6432Node\NSIS")) {
        $value = $null
        try { $value = (Get-ItemProperty -Path $path -ErrorAction Stop).'(default)' } catch { continue }
        if ($value) {
            $exe = Join-Path $value "makensis.exe"
            if (Test-Path $exe) { return $exe }
        }
    }
    return $null
}

function Test-NsisAvailable {
    return [bool](Resolve-NsisExe)
}
