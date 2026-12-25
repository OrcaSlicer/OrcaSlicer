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

.PARAMETER LegacyInstaller
    Path to the 2.5.x installer (the CPack one). When given, it is installed
    silently first, for all users, and the built installer is run over it the way a
    2.5.x user's first upgrade runs. That install is in Program Files and needs an
    elevated shell, which the GitHub Windows runners are. The check is one Apps &
    features entry and one Start menu shortcut afterwards, and no per-user copy.

.PARAMETER Tree
    Install directory, default %LOCALAPPDATA%\Programs\OrcaSlicer. A tree outside the
    user's profile is an all-users install and registers in HKLM instead, which
    this check does not cover.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Installer,
    [string]$Tree = (Join-Path $env:LOCALAPPDATA 'Programs\OrcaSlicer'),
    [string]$LegacyInstaller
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

function Assert-Clean {
    if (Test-Path -LiteralPath $Tree) { throw "$Tree is already installed; this check needs a machine without OrcaSlicer" }
    if (Test-Path -LiteralPath $key) { throw "$key exists already; this check needs a machine without OrcaSlicer" }
    foreach ($machine in $keyMachine64, $keyMachine32) {
        if (Test-Path -LiteralPath $machine) { throw "$machine exists already; this check needs a machine without OrcaSlicer" }
    }
}
Assert-Clean

# Every Apps & features entry named OrcaSlicer, in all three places one can be
# written: a second one beside the first is what an upgrade must never leave.
function Get-AppEntries {
    $roots = @(
        'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall',
        'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall',
        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall'
    )
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        foreach ($item in Get-ChildItem -LiteralPath $root) {
            $name = (Get-ItemProperty -LiteralPath $item.PSPath).DisplayName
            if ($name -like 'OrcaSlicer*') { $item.PSPath }
        }
    }
}

# The OrcaSlicer Start menu folder, the user's and the all-users one.
function Get-StartFolders {
    foreach ($root in $env:APPDATA, $env:ProgramData) {
        $folder = Join-Path $root 'Microsoft\Windows\Start Menu\Programs\OrcaSlicer'
        if (Test-Path -LiteralPath $folder) { $folder }
    }
}

# Start menu shortcuts named OrcaSlicer.lnk, the user's and the all-users ones.
function Get-StartShortcuts {
    $roots = @(
        (Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs'),
        (Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs')
    )
    foreach ($root in $roots) {
        if (Test-Path -LiteralPath $root) {
            Get-ChildItem -LiteralPath $root -Recurse -Filter 'OrcaSlicer.lnk' -ErrorAction SilentlyContinue |
                ForEach-Object FullName
        }
    }
}

# Desktop links named OrcaSlicer.lnk, the user's and the all-users ones.
function Get-DesktopShortcuts {
    foreach ($desktop in [Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('CommonDesktopDirectory')) {
        $link = Join-Path $desktop 'OrcaSlicer.lnk'
        if (Test-Path -LiteralPath $link) { $link }
    }
}

# The first upgrade of every 2.5.x user: the CPack installer put the tree in
# Program Files and its entry in the machine hive, and this installer has to
# remove that copy with its own uninstaller and leave one copy behind.
if ($LegacyInstaller) {
    if (-not (Test-Path -LiteralPath $LegacyInstaller)) { throw "not found: $LegacyInstaller" }
    $LegacyInstaller = (Resolve-Path -LiteralPath $LegacyInstaller).Path
    $principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'the 2.5.x upgrade check installs into Program Files and needs an elevated shell'
    }
    $machineTree = Join-Path $env:ProgramFiles 'OrcaSlicer'
    if (Test-Path -LiteralPath $machineTree) { throw "$machineTree is already installed; this check needs a machine without OrcaSlicer" }

    try {
        Write-Host "installing the 2.5.x release into $machineTree"
        $legacy = Start-Process -FilePath $LegacyInstaller -ArgumentList '/S' -Wait -PassThru
        if ($legacy.ExitCode -ne 0) { throw "the 2.5.x installer exited $($legacy.ExitCode)" }
        if (-not (Test-Path -LiteralPath (Join-Path $machineTree 'orca-slicer.exe'))) { throw "the 2.5.x installer left no $machineTree\orca-slicer.exe" }
        $legacyHash = (Get-FileHash -LiteralPath (Join-Path $machineTree 'orca-slicer.exe') -Algorithm SHA256).Hash
        if (@(Get-AppEntries).Count -eq 1) { Ok 'the 2.5.x install has one Apps & features entry' }
        else { throw "the 2.5.x install has $(@(Get-AppEntries).Count) Apps & features entries, expected 1" }

        # No /D= and no switch: the installer has to find the copy from the record.
        Write-Host 'upgrading over the 2.5.x install'
        $first = Start-Process -FilePath $Installer -ArgumentList '/S' -Wait -PassThru
        if ($first.ExitCode -ne 0) {
            Write-Host ('tree: ' + ((Get-ChildItem -LiteralPath $machineTree -Force -ErrorAction SilentlyContinue | ForEach-Object Name) -join ', '))
            throw "the upgrade over 2.5.x exited $($first.ExitCode); 2 means this run changed nothing, 3 means the new version is not in place, 4 means the elevated copy could not be followed"
        }
        Ok "the upgrade over 2.5.x exited $($first.ExitCode)"

        $exeNow = Join-Path $machineTree 'orca-slicer.exe'
        if (-not (Test-Path -LiteralPath $exeNow)) { Fail 'the upgrade over 2.5.x left no executable' }
        elseif ((Get-FileHash -LiteralPath $exeNow -Algorithm SHA256).Hash -ne $legacyHash) { Ok 'the upgrade replaced the 2.5.x executable' }
        else { Fail 'the executable is still the 2.5.x one' }
        if (Test-Path -LiteralPath (Join-Path $machineTree 'uninstall.exe')) { Ok 'the upgraded tree has its uninstaller' }
        else { Fail 'the upgraded tree has no uninstall.exe' }
        if (Test-Path -LiteralPath $Tree) { Fail "the upgrade made a second copy in $Tree" }

        $entries = @(Get-AppEntries)
        if ($entries.Count -eq 1) { Ok 'one Apps & features entry after the upgrade' }
        else { Fail "$($entries.Count) Apps & features entries after the upgrade, expected 1: $($entries -join ', ')" }

        $shortcuts = @(Get-StartShortcuts)
        if ($shortcuts.Count -eq 1) { Ok 'one Start menu shortcut after the upgrade' }
        else { Fail "$($shortcuts.Count) Start menu shortcuts after the upgrade, expected 1: $($shortcuts -join ', ')" }
        $oldUninstall = @(Get-StartFolders | ForEach-Object {
            Get-ChildItem -LiteralPath $_ -Filter 'Uninstall*.lnk' -ErrorAction SilentlyContinue })
        if ($oldUninstall.Count -eq 0) { Ok 'the 2.5.x uninstall shortcut is gone' }
        else { Fail "the 2.5.x uninstall shortcut is still there: $($oldUninstall.FullName -join ', ')" }
    }
    finally {
        # _?= keeps the uninstaller in place, so -Wait waits for the removal itself.
        $uninstaller = Join-Path $machineTree 'uninstall.exe'
        if (Test-Path -LiteralPath $uninstaller) {
            Write-Host "uninstalling from $machineTree"
            $removal = Start-Process -FilePath $uninstaller -ArgumentList "/S _?=$machineTree" -Wait -PassThru
            if ($removal.ExitCode -ne 0) { Fail "the uninstaller exited $($removal.ExitCode)" }
            # What the uninstaller did, read before the forced cleanup below hides it.
            $leftEntries = @(Get-AppEntries)
            if ($leftEntries.Count -eq 0) { Ok 'the uninstall removed the Apps & features entry' }
            else { Fail "the uninstall left $($leftEntries.Count) Apps & features entries: $($leftEntries -join ', ')" }
            $leftLinks = @(Get-StartShortcuts) + @(Get-DesktopShortcuts)
            if ($leftLinks.Count -eq 0) { Ok 'the uninstall removed the shortcuts' }
            else { Fail "the uninstall left shortcuts: $($leftLinks -join ', ')" }
            # The uninstaller cannot delete itself while it runs with _?=.
            $leftFiles = @(Get-ChildItem -LiteralPath $machineTree -Force -ErrorAction SilentlyContinue |
                Where-Object Name -ne 'uninstall.exe')
            if ($leftFiles.Count -eq 0) { Ok 'the uninstall removed the payload' }
            else { Fail "the uninstall left: $($leftFiles.Name -join ', ')" }
        }
        # Forced cleanup so the per-user check below starts clean whatever happened.
        if (Test-Path -LiteralPath $machineTree) { Remove-Item -LiteralPath $machineTree -Recurse -Force -ErrorAction SilentlyContinue }
        foreach ($machine in $keyMachine64, $keyMachine32) {
            if (Test-Path -LiteralPath $machine) { Remove-Item -LiteralPath $machine -Recurse -Force -ErrorAction SilentlyContinue }
        }
        foreach ($link in @(Get-StartShortcuts) + @(Get-DesktopShortcuts)) { Remove-Item -LiteralPath $link -Force -ErrorAction SilentlyContinue }
    }
    Assert-Clean
}

# /D= names the tree, and --tree-named says a caller chose it: NSIS strips /D=
# from its own command line, and the installer treats a tree it was not told
# about as its own default. /D= must come last and unquoted.
$arguments = @('/S', '--tree-named', "/D=$Tree")

try {
    Write-Host "installing $Installer into $Tree"
    $install = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    # 0 is a finished install.
    if ($install.ExitCode -ne 0) {
        throw "the installer exited $($install.ExitCode); 2 means this run changed nothing, 3 means the new version is not in place, 4 means the elevated copy could not be followed"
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
    # the upgrade.
    Write-Host 'upgrading over the same tree'
    $exe = Join-Path $Tree 'orca-slicer.exe'
    $original = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    $kept = @('user-note.txt', 'data_dir\user-preset.ini')
    Set-Content -LiteralPath (Join-Path $Tree 'user-note.txt') -Value 'keep me'
    New-Item -ItemType Directory -Force -Path (Join-Path $Tree 'data_dir') | Out-Null
    Set-Content -LiteralPath (Join-Path $Tree 'data_dir\user-preset.ini') -Value 'keep me'

    # A file the uninstaller needs makes the old copy impossible to remove: the
    # install must stop before writing, leave the tree intact, and report 2
    # (nothing was changed).
    Write-Host 'upgrading with a file the uninstaller cannot open'
    $hold = [System.IO.File]::Open((Join-Path $Tree 'uninstall.exe'), 'Open', 'Read', 'None')
    try {
        $blocked = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    }
    finally {
        $hold.Dispose()
    }
    if ($blocked.ExitCode -eq 2) { Ok 'the blocked uninstall left the tree intact and exited 2' }
    else { Fail "the blocked uninstall exited $($blocked.ExitCode), expected 2" }
    foreach ($name in $kept) {
        if (Test-Path -LiteralPath (Join-Path $Tree $name)) { Ok "$name survived the failed uninstall" }
        else { Fail "the failed uninstall moved $name away" }
    }
    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -eq $original) { Ok 'the tree still holds the installed executable' }
    else { Fail 'the failed uninstall did not keep the installed executable' }

    # Sharing reads and deletion, as a mapped image does, this hold lets the
    # executable be renamed but refuses a write-open, so only the installer's
    # append-open probe exits 2 here, with the tree left intact.
    Write-Host 'upgrading with the executable held open, as a running copy holds it'
    $hold = [System.IO.File]::Open($exe, 'Open', 'Read', [System.IO.FileShare]::Read -bor [System.IO.FileShare]::Delete)
    try {
        $running = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    }
    finally {
        $hold.Dispose()
    }
    if ($running.ExitCode -eq 2) { Ok 'the running copy left the tree intact and exited 2' }
    else { Fail "the running copy exited $($running.ExitCode), expected 2" }
    if ((Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash -eq $original) { Ok 'the tree still holds the installed executable' }
    else { Fail 'the running copy did not keep the installed executable' }

    # Then a real upgrade: a payload file is replaced and the kept files stay.
    Set-Content -LiteralPath $exe -Value 'replaced by the upgrade' -NoNewline
    $upgrade = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
    if ($upgrade.ExitCode -ne 0) {
        # Say what the upgrade left, so a failed one can be told from a half one.
        Write-Host ('tree: ' + ((Get-ChildItem -LiteralPath $Tree -Force | ForEach-Object Name) -join ', '))
        throw "the upgrade exited $($upgrade.ExitCode); 2 means this run changed nothing, 3 means the new version is not in place, 4 means the elevated copy could not be followed"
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
