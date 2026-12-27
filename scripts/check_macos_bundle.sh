#!/usr/bin/env bash
# Check the Info.plist of a built macOS bundle against what the updater needs.
#
# Sparkle orders updates by CFBundleVersion, reads its feed from SUFeedURL, and
# refuses a feed entry the bundle cannot verify, so a plist that lost one of these
# values is an update path that never works. The bundle exists only in the build
# job: the unit-test runner receives build/tests alone, so this runs there.
#
# Usage: check_macos_bundle.sh [options] <path to OrcaSlicer.app>
#   --require-public-key   SUPublicEDKey must be set, for a build that ships
#   --deployment-target V  LSMinimumSystemVersion must be V
#   --repo-root DIR        where to read version.inc from, default: this script's parent

set -uo pipefail

app=
require_key=0
deployment_target=
repo_root=

while [[ $# -gt 0 ]]; do
    case $1 in
        --require-public-key) require_key=1; shift ;;
        --deployment-target)
            [[ $# -ge 2 ]] || { echo "--deployment-target needs a value" >&2; exit 2; }
            deployment_target=$2
            shift 2 ;;
        --repo-root)
            [[ $# -ge 2 ]] || { echo "--repo-root needs a value" >&2; exit 2; }
            repo_root=$2
            shift 2 ;;
        -h|--help)            sed -n '2,12p' "$0"; exit 0 ;;
        -*)                   echo "unknown option: $1" >&2; exit 2 ;;
        *)                    app=$1; shift ;;
    esac
done

[[ -n $app ]] || { echo "usage: check_macos_bundle.sh [options] <path to OrcaSlicer.app>" >&2; exit 2; }
[[ -d $app ]] || { echo "not a bundle: $app" >&2; exit 2; }

script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
[[ -n $repo_root ]] || repo_root=$(cd "$script_dir/.." && pwd)
plist="$app/Contents/Info.plist"
[[ -f $plist ]] || { echo "not found: $plist" >&2; exit 2; }

failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }

value_of() {
    plutil -extract "$1" raw -o - "$plist" 2>/dev/null || true
}

expect() {
    local key=$1 want=$2 got
    got=$(value_of "$key")
    [[ $got == "$want" ]] || fail "$plist: $key is '$got', expected '$want'"
}

# Sparkle compares CFBundleVersion as a number, so it must be digits and must grow
# between builds. The number packs the version ahead of the timestamp (a later build
# of an older version still sorts lower), and a build without a timestamp writes 0,
# which every release outranks.
version=$(value_of CFBundleVersion)
if [[ -z $version ]]; then
    fail "$plist: CFBundleVersion is missing"
elif [[ ! $version =~ ^[0-9]+$ ]]; then
    fail "$plist: CFBundleVersion is '$version', expected digits"
elif [[ $version =~ ^0+$ ]]; then
    fail "$plist: CFBundleVersion is $version; the build carried no ORCA_BUILD_TIMESTAMP"
fi

feed=$(sed -n 's/^set(ORCA_SPARKLE_FEED_URL "\([^"]*\)".*/\1/p' "$repo_root/version.inc")
[[ -n $feed ]] || fail "$repo_root/version.inc has no ORCA_SPARKLE_FEED_URL"
[[ -z $feed ]] || expect SUFeedURL "$feed"

if [[ $require_key -eq 1 ]]; then
    key=$(value_of SUPublicEDKey)
    [[ -n $key ]] || fail "$plist: SUPublicEDKey is empty; the feed could not be verified"
fi

expect SUEnableAutomaticChecks true
expect SUAutomaticallyUpdate false
expect SUScheduledCheckInterval 86400

if [[ -n $deployment_target ]]; then
    expect LSMinimumSystemVersion "$deployment_target"
fi

if [[ $failures -ne 0 ]]; then
    echo "$failures check(s) failed" >&2
    exit 1
fi
echo "ok: $plist"
