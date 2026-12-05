<#
.SYNOPSIS
    Install the built Windows installer silently, check what it registered, then
    uninstall it again.

.DESCRIPTION
    The Apps & features entry is one key in one registry view, and a second entry
    is invisible until a user opens Control Panel. This runs the installer the way
    a user would, reads the key back, and undoes it. It needs a machine with no
    OrcaSlicer installed, and an elevated shell, because the installer writes HKLM.
    No signature is checked here, so an unsigned CI build can run it.

.PARAMETER Installer
    Path to the built OrcaSlicer_Windows_Installer_*.exe.

.PARAMETER Tree
    Install directory, default %ProgramFiles%\OrcaSlicer.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Installer,
    [string]$Tree = (Join-Path $env:ProgramFiles 'OrcaSlicer')
)

$ErrorActionPreference = 'Stop'

$key64 = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\OrcaSlicer'
$key32 = 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\OrcaSlicer'

$failures = 0
function Fail($message) {
    Write-Host "FAIL: $message" -ForegroundColor Red
    $script:failures++
}
function Ok($message) {
    Write-Host "ok: $message"
}

if (-not (Test-Path -LiteralPath $Installer)) { throw "not found: $Installer" }
$Installer = (Resolve-Path -LiteralPath $Installer).Path
if (Test-Path -LiteralPath $Tree) { throw "$Tree is already installed; this check needs a machine without OrcaSlicer" }
if (Test-Path -LiteralPath $key64) { throw "$key64 exists already; this check needs a machine without OrcaSlicer" }
if (Test-Path -LiteralPath $key32) { throw "$key32 exists already; this check needs a machine without OrcaSlicer" }

try {
    Write-Host "installing $Installer into $Tree"
    $install = Start-Process -FilePath $Installer -ArgumentList '/S' -Wait -PassThru
    # 0 is a finished install. 5 is one that finished and left the previous tree
    # behind, which cannot happen on a clean machine but is still a success.
    if ($install.ExitCode -notin 0, 5) {
        throw "the installer exited $($install.ExitCode); 2 means nothing was written, 3 means the tree is half replaced, 4 means it handed off to an elevated copy"
    }
    Ok "the installer exited $($install.ExitCode)"

    foreach ($name in 'orca-slicer.exe', 'uninstall.exe') {
        if (Test-Path -LiteralPath (Join-Path $Tree $name)) { Ok "$name is in place" }
        else { Fail "$Tree\$name is missing" }
    }

    # One entry, in the 32-bit view: the key name is the product, and that is the
    # view every installer so far has written it in.
    $has64 = Test-Path -LiteralPath $key64
    $has32 = Test-Path -LiteralPath $key32
    if ($has64) { Fail "$key64 exists; the entry belongs in the 32-bit view only" }
    if (-not $has32) { Fail "$key32 is missing; the installer registered nothing" }
    if ($has32 -and -not $has64) { Ok "the entry is in the 32-bit view alone" }

    if ($has32) {
        $entry = Get-ItemProperty -LiteralPath $key32
        if ($entry.InstallLocation -eq $Tree) { Ok 'InstallLocation names the tree' }
        else { Fail "InstallLocation is '$($entry.InstallLocation)', expected '$Tree'" }
        if ($entry.DisplayVersion) { Ok "DisplayVersion is $($entry.DisplayVersion)" }
        else { Fail 'DisplayVersion is empty' }
        if ($entry.UninstallString -match 'uninstall\.exe') { Ok 'UninstallString names the uninstaller' }
        else { Fail "UninstallString is '$($entry.UninstallString)'" }
    }
}
finally {
    # Whatever happened above, do not leave an install behind for the next job.
    $uninstaller = Join-Path $Tree 'uninstall.exe'
    if (Test-Path -LiteralPath $uninstaller) {
        Write-Host "uninstalling from $Tree"
        # An NSIS uninstaller copies itself to %TEMP% and hands the work to that copy,
        # so this process exits at once and -Wait would return before anything is
        # removed. Wait for the result, not for the process.
        $removal = Start-Process -FilePath $uninstaller -ArgumentList '/S' -PassThru
        # The tree is a full OrcaSlicer install, so removing it takes minutes on a busy
        # machine. A short wait would report a removal that was still working as a
        # failure, and leave the install behind for the steps that follow this one.
        $minutes = 10
        $deadline = (Get-Date).AddMinutes($minutes)
        while ((Get-Date) -lt $deadline) {
            $gone = -not (Test-Path -LiteralPath $Tree) -and
                    -not (Test-Path -LiteralPath $key64) -and
                    -not (Test-Path -LiteralPath $key32)
            if ($gone) { break }
            Start-Sleep -Seconds 2
        }
        # A process started without -Wait can report no exit code at all, and $null is
        # not 0: only an exit code that is there and is not 0 is a failed uninstall.
        if ($removal.HasExited -and $null -ne $removal.ExitCode -and $removal.ExitCode -ne 0) {
            Fail "the uninstaller exited $($removal.ExitCode)"
        }

        $left = @()
        if (Test-Path -LiteralPath $Tree) { $left += $Tree }
        foreach ($key in $key64, $key32) {
            if (Test-Path -LiteralPath $key) { $left += $key }
        }
        if ($left.Count -eq 0) {
            Ok 'the tree and both entries are gone after the uninstall'
        }
        else {
            # The wait ran out with something still in place. That is not the same as a
            # removal that finished and left files: say which is left, and that this
            # machine now keeps an install the next step will meet.
            Fail "the uninstall had not finished after $minutes minutes; still there: $($left -join ', ')"
        }
    }
    else {
        Write-Host 'nothing to uninstall'
    }
}

if ($failures -ne 0) {
    Write-Host "$failures check(s) failed" -ForegroundColor Red
    exit 1
}
Write-Host 'the installer registers one entry and removes it again'
