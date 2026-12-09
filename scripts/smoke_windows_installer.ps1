<#
.SYNOPSIS
    Install the built Windows installer silently, check what it registered, then
    uninstall it again.

.DESCRIPTION
    A fresh install is per-user: the tree, the Apps & features entry in HKCU and
    the shortcuts in the user's own profile. This runs the installer the way a
    user would, reads the entry back, and undoes it. It needs a machine with no
    OrcaSlicer installed, and no administrator rights: the installer asks for
    none when it installs per-user.
    No signature is checked here, so an unsigned CI build can run it.

.PARAMETER Installer
    Path to the built OrcaSlicer_Windows_Installer_*.exe.

.PARAMETER Tree
    Install directory, default %LOCALAPPDATA%\Programs\OrcaSlicer. A tree outside the
    user's profile is an all-users install and registers in HKLM instead, which
    this check does not cover.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Installer,
    [string]$Tree = (Join-Path $env:LOCALAPPDATA 'Programs\OrcaSlicer')
)

$ErrorActionPreference = 'Stop'

$key = 'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\OrcaSlicer'
# The machine entry of an all-users install, which a per-user run must never
# write and must never remove.
$keyMachine64 = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\OrcaSlicer'
$keyMachine32 = 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\OrcaSlicer'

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
if (Test-Path -LiteralPath $key) { throw "$key exists already; this check needs a machine without OrcaSlicer" }
foreach ($machine in $keyMachine64, $keyMachine32) {
    if (Test-Path -LiteralPath $machine) { throw "$machine exists already; this check needs a machine without OrcaSlicer" }
}

# /D= names the tree, and --tree-named says a caller chose it: NSIS strips /D=
# from its own command line, and the installer treats a tree it was not told
# about as its own default. /D= must come last and unquoted.
$arguments = @('/S', '--tree-named', "/D=$Tree")

try {
    Write-Host "installing $Installer into $Tree"
    $install = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    # 0 is a finished install. 5 is one that finished and left the previous tree
    # behind, which cannot happen on a clean machine but is still a success.
    if ($install.ExitCode -notin 0, 5) {
        throw "the installer exited $($install.ExitCode); 2 means nothing was written, 3 means the tree is half replaced, 4 means the elevated copy did not report"
    }
    Ok "the installer exited $($install.ExitCode)"

    foreach ($name in 'orca-slicer.exe', 'uninstall.exe') {
        if (Test-Path -LiteralPath (Join-Path $Tree $name)) { Ok "$name is in place" }
        else { Fail "$Tree\$name is missing" }
    }

    # One entry, in the user's own hive: a per-user install writes nothing that
    # needs an administrator, and a machine entry here would be a second
    # OrcaSlicer for a user who already had one.
    if (-not (Test-Path -LiteralPath $key)) { Fail "$key is missing; the installer registered nothing" }
    else { Ok 'the entry is in the user hive' }
    foreach ($machine in $keyMachine64, $keyMachine32) {
        if (Test-Path -LiteralPath $machine) { Fail "$machine exists; a per-user install must not write the machine hive" }
    }

    if (Test-Path -LiteralPath $key) {
        $entry = Get-ItemProperty -LiteralPath $key
        if ($entry.InstallLocation -eq $Tree) { Ok 'InstallLocation names the tree' }
        else { Fail "InstallLocation is '$($entry.InstallLocation)', expected '$Tree'" }
        if ($entry.DisplayVersion) { Ok "DisplayVersion is $($entry.DisplayVersion)" }
        else { Fail 'DisplayVersion is empty' }
        if ($entry.UninstallString -match 'uninstall\.exe') { Ok 'UninstallString names the uninstaller' }
        else { Fail "UninstallString is '$($entry.UninstallString)'" }
    }

    # A second run over the same tree is an upgrade, the path every user takes:
    # a payload file is replaced, and files the payload does not carry survive
    # the swap and the uninstall.
    Write-Host 'upgrading over the same tree'
    $exe = Join-Path $Tree 'orca-slicer.exe'
    $original = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    $kept = @('user-note.txt', 'data_dir\user-preset.ini')
    Set-Content -LiteralPath (Join-Path $Tree 'user-note.txt') -Value 'keep me'
    New-Item -ItemType Directory -Force -Path (Join-Path $Tree 'data_dir') | Out-Null
    Set-Content -LiteralPath (Join-Path $Tree 'data_dir\user-preset.ini') -Value 'keep me'

    # A file the swap cannot move makes it fail halfway: it must roll back, keep
    # data_dir out of .stage, and report 2 (nothing was written).
    Write-Host 'upgrading with a file the swap cannot move'
    $hold = [System.IO.File]::Open((Join-Path $Tree 'uninstall.exe'), 'Open', 'Read', 'None')
    try {
        $rolled_back = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    }
    finally {
        $hold.Dispose()
    }
    if ($rolled_back.ExitCode -eq 2) { Ok 'the blocked swap rolled back and exited 2' }
    else { Fail "the blocked swap exited $($rolled_back.ExitCode), expected 2" }
    foreach ($name in $kept) {
        if (Test-Path -LiteralPath (Join-Path $Tree $name)) { Ok "$name survived the rollback" }
        else { Fail "the rollback moved $name away" }
    }
    if (Test-Path -LiteralPath (Join-Path $Tree '.stage\data_dir')) { Fail 'the rollback left data_dir in .stage' }
    else { Ok 'the rollback left nothing of data_dir in .stage' }
    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -eq $original) { Ok 'the tree still holds the installed executable' }
    else { Fail 'the rolled back tree does not hold the installed executable' }

    # Then a real upgrade: a payload file is replaced and the kept files stay.
    Set-Content -LiteralPath $exe -Value 'replaced by the upgrade' -NoNewline
    $upgrade = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    if ($upgrade.ExitCode -notin 0, 5) {
        # Say what the swap left, so a rolled back upgrade can be told from a half one.
        Write-Host ('tree: ' + ((Get-ChildItem -LiteralPath $Tree -Force | ForEach-Object Name) -join ', '))
        throw "the upgrade exited $($upgrade.ExitCode); 2 means nothing was written, 3 means the tree is half replaced, 4 means the elevated copy did not report"
    }
    Ok "the upgrade exited $($upgrade.ExitCode)"

    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -eq $original) { Ok 'the upgrade replaced the executable' }
    else { Fail 'the executable still holds what the upgrade should have replaced' }
    foreach ($name in $kept) {
        if (Test-Path -LiteralPath (Join-Path $Tree $name)) { Ok "$name survived the upgrade" }
        else { Fail "$name was deleted by the upgrade" }
    }
    Remove-Item -LiteralPath (Join-Path $Tree 'user-note.txt') -Force
}
finally {
    # Whatever happened above, do not leave an install behind for the next job.
    $uninstaller = Join-Path $Tree 'uninstall.exe'
    if (Test-Path -LiteralPath $uninstaller) {
        Write-Host "uninstalling from $Tree"
        # A data_dir folder is the user's, and the uninstaller must keep it: it
        # is only checked when one is there.
        $kept_dir = Join-Path $Tree 'data_dir'
        $expect_kept = Test-Path -LiteralPath $kept_dir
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
            # The kept folder makes the tree stay on purpose, so it is not waited for.
            $gone = -not (Test-Path -LiteralPath (Join-Path $Tree 'orca-slicer.exe')) -and
                    -not (Test-Path -LiteralPath $key)
            if ($gone) { break }
            Start-Sleep -Seconds 2
        }
        # A process started without -Wait can report no exit code at all, and $null is
        # not 0: only an exit code that is there and is not 0 is a failed uninstall.
        if ($removal.HasExited -and $null -ne $removal.ExitCode -and $removal.ExitCode -ne 0) {
            Fail "the uninstaller exited $($removal.ExitCode)"
        }

        if ($expect_kept) {
            if (Test-Path -LiteralPath (Join-Path $kept_dir 'user-preset.ini')) { Ok 'the uninstall kept data_dir' }
            else { Fail 'the uninstall removed data_dir' }
            Remove-Item -LiteralPath $kept_dir -Recurse -Force -ErrorAction SilentlyContinue
        }

        $left = @()
        if (Test-Path -LiteralPath (Join-Path $Tree 'orca-slicer.exe')) { $left += (Join-Path $Tree 'orca-slicer.exe') }
        if (Test-Path -LiteralPath $key) { $left += $key }
        if ($left.Count -eq 0) {
            Ok 'the payload and the entry are gone after the uninstall'
        }
        else {
            # The wait ran out with something still in place. That is not the same as a
            # removal that finished and left files: say which is left, and that this
            # machine now keeps an install the next step will meet.
            Fail "the uninstall had not finished after $minutes minutes; still there: $($left -join ', ')"
        }
        if (Test-Path -LiteralPath $Tree) {
            Remove-Item -LiteralPath $Tree -Recurse -Force -ErrorAction SilentlyContinue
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
