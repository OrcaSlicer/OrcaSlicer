#!/usr/bin/env bash
# Write the update metadata for a macOS DMG: the EdDSA signature Sparkle
# verifies, and the build number it compares against.
#
# The worker that serves the Sparkle feed (orcaslicer_updater) reads this file
# from the GitHub release and builds appcast.xml from it. Nothing here writes
# the feed. The signature covers the DMG's exact bytes, so it is made here,
# where the DMG and the private key are.
#
# The Sparkle release that deps/deps-macos.cmake pins also ships
# bin/sign_update, so the tool is the same version as the framework and is
# checked against the same SHA256. The version and hash are read from that file
# instead of being repeated here.
#
# Runs on macOS: it mounts the DMG with hdiutil to read the bundle version.
#
# Usage:
#   release_metadata.sh <dmg-dir> <output.json> <ed-key-file>

set -euo pipefail

die() {
    echo "release_metadata: $*" >&2
    exit 1
}

usage() {
    echo "usage: release_metadata.sh <dmg-dir> <output.json> <ed-key-file>"
}

[[ $# -eq 3 ]] || { usage >&2; exit 2; }

dmg_dir=$1
output=$2
key_file=$3

[[ -d $dmg_dir ]] || die "not a directory: $dmg_dir"
[[ -s $key_file ]] || die "private key file is missing or empty: $key_file"

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
deps_file="$repo_root/deps/deps-macos.cmake"
[[ -f $deps_file ]] || die "not found: $deps_file"

sparkle_version=$(sed -n 's/^set(SPARKLE_VERSION "\([^"]*\)".*/\1/p' "$deps_file")
sparkle_sha256=$(sed -n 's/^set(SPARKLE_SHA256 "\([^"]*\)".*/\1/p' "$deps_file")
[[ -n $sparkle_version && -n $sparkle_sha256 ]] \
    || die "could not read SPARKLE_VERSION and SPARKLE_SHA256 from $deps_file"

work_dir=$(mktemp -d "${TMPDIR:-/tmp}/release-metadata.XXXXXX")
mount_dir=
cleanup() {
    if [[ -n $mount_dir ]]; then
        hdiutil detach "$mount_dir" -quiet >/dev/null 2>&1 || true
        rm -rf -- "${mount_dir:?}"
    fi
    rm -rf -- "${work_dir:?}"
}
trap cleanup EXIT

sha256_of() {
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}'
    else
        sha256sum "$1" | awk '{print $1}'
    fi
}

tool_dir="${SPARKLE_APPCAST_CACHE:-${TMPDIR:-/tmp}/sparkle-appcast-${sparkle_version}}"
tool="$tool_dir/bin/sign_update"
# The cached tool runs with the signing key, so the directory must be this user's alone:
# a shared one could hold another user's program under the same name.
if [[ -e $tool_dir && ! -O $tool_dir ]]; then
    die "$tool_dir is not owned by this user; remove it or set SPARKLE_APPCAST_CACHE"
fi
if [[ ! -x $tool ]]; then
    archive="$work_dir/Sparkle-${sparkle_version}.tar.xz"
    url="https://github.com/sparkle-project/Sparkle/releases/download/${sparkle_version}/Sparkle-${sparkle_version}.tar.xz"
    echo "Fetching $url"
    curl -fsSL --retry 3 --retry-all-errors -o "$archive" "$url" \
        || die "could not download $url"

    actual=$(sha256_of "$archive")
    [[ $actual == "$sparkle_sha256" ]] \
        || die "Sparkle archive SHA256 is $actual, expected $sparkle_sha256"

    mkdir -p "$tool_dir"
    chmod 700 "$tool_dir"
    tar -xf "$archive" -C "$tool_dir" ./bin/sign_update \
        || die "could not extract bin/sign_update"
fi
[[ -x $tool ]] || die "Sparkle archive did not provide bin/sign_update"

shopt -s nullglob
dmgs=("$dmg_dir"/*.dmg)
shopt -u nullglob
[[ ${#dmgs[@]} -eq 1 ]] || die "expected one .dmg in $dmg_dir, found ${#dmgs[@]}"
dmg=${dmgs[0]}
dmg_name=$(basename "$dmg")

# plutil rather than defaults: defaults reads the live user's domain, not the
# plist inside a mounted image.
mount_dir=$(mktemp -d "${TMPDIR:-/tmp}/update-mount.XXXXXX")
hdiutil attach -nobrowse -readonly -mountpoint "$mount_dir" "$dmg" >/dev/null \
    || die "could not mount $dmg_name"

shopt -s nullglob
apps=("$mount_dir"/*.app)
shopt -u nullglob
[[ ${#apps[@]} -eq 1 ]] \
    || die "$dmg_name: expected one .app at the image root, found ${#apps[@]}"
plist="${apps[0]}/Contents/Info.plist"
[[ -f $plist ]] || die "$dmg_name: the app has no Contents/Info.plist"

if ! bundle_version=$(plutil -extract CFBundleVersion raw -o - "$plist" 2>/dev/null); then
    die "$dmg_name: Info.plist has no CFBundleVersion"
fi
[[ $bundle_version =~ ^[0-9]+$ ]] \
    || die "$dmg_name: CFBundleVersion is not an integer: $bundle_version"

hdiutil detach "$mount_dir" -quiet >/dev/null
rm -rf -- "${mount_dir:?}"
mount_dir=

# The key is read by sign_update, never echoed. set -x would print the command
# line but not the key's contents; still, do not enable it here.
signed=$("$tool" "$dmg" -f "$key_file") \
    || die "sign_update failed for $dmg_name"

ed_signature=$(sed -n 's/.*sparkle:edSignature="\([^"]*\)".*/\1/p' <<<"$signed")
length=$(sed -n 's/.*length="\([^"]*\)".*/\1/p' <<<"$signed")
[[ -n $ed_signature ]] || die "sign_update printed no sparkle:edSignature: $signed"
[[ $length =~ ^[0-9]+$ ]] || die "sign_update printed no numeric length: $signed"

# One release carries one macOS DMG, so the names are [A-Za-z0-9_.-] and the
# values below are safe to put in JSON verbatim.
mkdir -p "$(dirname "$output")"
cat > "$output" <<JSON
{
  "schema": 1,
  "platforms": {
    "macos": {
      "asset": "$dmg_name",
      "bundleVersion": "$bundle_version",
      "length": $length,
      "edSignature": "$ed_signature"
    }
  }
}
JSON

echo "Wrote $output"
