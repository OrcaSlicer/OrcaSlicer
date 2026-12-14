# Ensures Strawberry Perl is available on PATH for Windows builds.
#
# Strawberry Perl backs OpenSSL's Configure, and Git's cygwin perl would
# otherwise win on PATH. GitHub-hosted images preinstall Strawberry Perl;
# the self-hosted runner gets a cached portable copy that this script adds
# to PATH when perl is not already found.
#
# Exits 0 when perl is available (or not needed), 1 otherwise.

param(
    [switch]$Required
)

$perl = Get-Command perl -ErrorAction SilentlyContinue
if ($perl) {
    Write-Host "Strawberry Perl found at $($perl.Source)"
    exit 0
}

Write-Host "Strawberry Perl not found on PATH."

# GitHub-hosted runners preinstall Strawberry Perl; if it's missing there,
# something is wrong with the image.
if (-not $env:SELF_HOSTED) {
    if ($Required) {
        Write-Error "Strawberry Perl is required on a GitHub-hosted runner but was not found."
        exit 1
    }
    Write-Warning "Strawberry Perl not found; OpenSSL configure may fall back to system tools."
    exit 0
}

# Self-hosted runner: look for a cached portable Strawberry Perl.
$candidatePaths = @(
    "C:\Strawberry\perl\bin"
    "C:\tools\strawberry-perl\perl\bin"
    Join-Path $env:PROGRAMFILES 'Strawberry\perl\bin'
    Join-Path $env:LOCALAPPDATA 'Programs\Strawberry\perl\bin'
)

foreach ($path in $candidatePaths) {
    if (Test-Path -Path "$path\perl.exe") {
        Write-Host "Adding Strawberry Perl to PATH: $path"
        $env:PATH = "$path;$env:PATH"
        echo "PATH=$env:PATH" >> $env:GITHUB_PATH
        exit 0
    }
}

Write-Warning "No cached Strawberry Perl found on the self-hosted runner."
if ($Required) {
    Write-Error "Strawberry Perl is required but was not found."
    exit 1
}
exit 0
