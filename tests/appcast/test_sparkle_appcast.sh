#!/usr/bin/env bash
# Contract test for scripts/sparkle_appcast.sh.
#
# Sparkle reads one file to decide whether an update exists, so a feed that names
# the wrong bytes, drops an entry or carries no channel is an update nobody is
# offered, or the wrong one. This builds throwaway images, runs the generator over
# them, and reads the feed back. It uses a test key pair generated here: the feed
# is signed, but with a key that signs nothing else.
#
# macOS only: the generator mounts images with hdiutil and reads plists with plutil.
# When those, the network, or the Keychain are unavailable the test says so and
# skips; a broken generator still fails.

set -uo pipefail

repo_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
generator="$repo_root/scripts/sparkle_appcast.sh"
deps_file="$repo_root/deps/deps-macos.cmake"

failures=0
fail() { echo "FAIL: $*" >&2; failures=$((failures + 1)); }
pass() { echo "ok: $*"; }
# A skip is for a developer machine without the macOS tools. In CI it would hide the
# check, so a run that says a skip is not allowed fails instead.
skip() {
    if [[ ${ORCA_APPCAST_REQUIRED:-0} == 1 ]]; then
        echo "FAIL: $* (this run may not skip)" >&2
        exit 1
    fi
    echo "SKIP: $*"
    exit 77
}

for tool in hdiutil plutil codesign curl tar shasum; do
    command -v "$tool" >/dev/null 2>&1 || skip "$tool is not here; this test needs macOS"
done
[[ -f $generator ]] || skip "not found: $generator"
[[ -f $deps_file ]] || skip "not found: $deps_file"

work=$(mktemp -d "${TMPDIR:-/tmp}/appcast-test.XXXXXX")
# A test account of its own: a developer's real signing key is the default account,
# and this must never read or replace it. Only this one is removed at the end.
test_account=orca-appcast-test
cleanup() {
    security delete-generic-password -s https://sparkle-project.org -a "$test_account" >/dev/null 2>&1 || true
    rm -rf -- "$work"
}
trap cleanup EXIT

# The version and the hash come from the file the generator reads, so the test
# cannot drift from the framework the release ships.
sparkle_version=$(sed -n 's/^set(SPARKLE_VERSION "\([^"]*\)".*/\1/p' "$deps_file")
sparkle_sha256=$(sed -n 's/^set(SPARKLE_SHA256 "\([^"]*\)".*/\1/p' "$deps_file")
[[ -n $sparkle_version && -n $sparkle_sha256 ]] || skip "could not read the Sparkle pin from $deps_file"

# The same cache the generator uses, so a run downloads the archive once. The generator
# unpacks bin/generate_appcast; this test needs bin/generate_keys beside it.
tool_dir="${SPARKLE_APPCAST_CACHE:-${TMPDIR:-/tmp}/sparkle-appcast-${sparkle_version}}"
generate_appcast="$tool_dir/bin/generate_appcast"
generate_keys="$tool_dir/bin/generate_keys"

# One download, one pin check, one extraction: whichever of the two tools the cache
# lacks, the bytes that run here are the pinned ones. A second path that unpacked a
# tool without checking the pin would execute whatever the download returned.
if [[ ! -x $generate_appcast || ! -x $generate_keys ]]; then
    archive="$work/Sparkle-$sparkle_version.tar.xz"
    url="https://github.com/sparkle-project/Sparkle/releases/download/$sparkle_version/Sparkle-$sparkle_version.tar.xz"
    curl -fsSL --retry 3 --retry-all-errors -o "$archive" "$url" \
        || skip "could not download $url"
    actual=$(shasum -a 256 "$archive" | awk '{print $1}')
    if [[ $actual != "$sparkle_sha256" ]]; then
        # Nothing from an archive that failed its pin is executed.
        fail "Sparkle archive SHA256 is $actual, expected $sparkle_sha256"
        exit 1
    fi
    mkdir -p "$tool_dir/bin"
    tar -xf "$archive" -C "$tool_dir" ./bin/generate_appcast ./bin/generate_keys \
        || skip "the Sparkle archive has no bin/generate_appcast and bin/generate_keys"
fi

private_key="$work/sparkle-test.key"

# The tool prints where it stored the key as well, so take the base64 token alone.
# An Ed25519 public key is 32 bytes, which is 44 characters of base64.
public_key=$("$generate_keys" --account "$test_account" 2>/dev/null | grep -oE '[A-Za-z0-9+/]{40,}={0,2}' | tail -n 1) || true
[[ -n $public_key ]] || skip "generate_keys printed no public key"
"$generate_keys" --account "$test_account" -x "$private_key" >/dev/null 2>&1 \
    || skip "generate_keys could not export the key"
[[ -s $private_key ]] || skip "the exported key file is empty"

# A minimal bundle, signed ad hoc: the generator only needs an app whose plist
# carries the three keys the script insists on.
make_dmg() {
    local name=$1 version=$2 feed=$3 key=$4
    local stage="$work/stage-$name"
    mkdir -p "$stage/OrcaSlicer.app/Contents/MacOS"
    printf 'binary\n' >"$stage/OrcaSlicer.app/Contents/MacOS/OrcaSlicer"
    cat >"$stage/OrcaSlicer.app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleIdentifier</key><string>com.orcaslicer.OrcaSlicer</string>
    <key>CFBundleExecutable</key><string>OrcaSlicer</string>
    <key>CFBundleName</key><string>OrcaSlicer</string>
    <key>CFBundlePackageType</key><string>APPL</string>
    <key>CFBundleShortVersionString</key><string>$version</string>
    <key>CFBundleVersion</key><string>$version</string>
    <key>SUFeedURL</key><string>$feed</string>
    <key>SUPublicEDKey</key><string>$key</string>
</dict>
</plist>
PLIST
    codesign --force --sign - "$stage/OrcaSlicer.app" >/dev/null 2>&1 \
        || fail "could not ad-hoc sign the fixture bundle"
    hdiutil create -quiet -volname "$name" -srcfolder "$stage" -ov -format UDZO \
        "$work/$name.dmg" >/dev/null || fail "could not create $name.dmg"
}

feed_url="https://example.invalid/OrcaSlicer/appcast.xml"
download_prefix="https://example.invalid/downloads"

mkdir -p "$work/older" "$work/newer"
make_dmg OrcaSlicer_A 20260101000000 "$feed_url" "$public_key"
make_dmg OrcaSlicer_B 20260102000000 "$feed_url" "$public_key"
cp "$work/OrcaSlicer_A.dmg" "$work/older/"
cp "$work/OrcaSlicer_A.dmg" "$work/OrcaSlicer_B.dmg" "$work/newer/"

# generate_appcast reads the notes of an archive from a file named after it:
# OrcaSlicer_B.dmg takes OrcaSlicer_B.html. A fragment without DOCTYPE or body
# tags is embedded in the item, which is what Sparkle shows in its window.
notes_marker="appcast-notes-marker"
printf '<p>%s</p>\n' "$notes_marker" >"$work/newer/OrcaSlicer_B.html"

feed="$work/appcast.xml"
if "$BASH" "$generator" "$work/newer" "$download_prefix" "$feed" "$private_key" >"$work/gen.log" 2>&1; then
    pass "the generator writes a feed"
else
    fail "the generator failed:"
    sed 's/^/    /' "$work/gen.log" | tail -20
    echo "failures: $failures" >&2
    exit 1
fi

items=$({ grep -o '<item>' "$feed" || true; } | wc -l | tr -d '[:space:]')
if [[ $items == 2 ]]; then
    pass "one item per image"
else
    fail "expected 2 items, found $items"
fi

if grep -q '<sparkle:version>20260102000000</sparkle:version>' "$feed"; then
    pass "the item carries the bundle version"
else
    fail "no item carries sparkle:version 20260102000000"
fi

if grep -q "url=\"$download_prefix/OrcaSlicer_B.dmg\"" "$feed"; then
    pass "the enclosure joins the prefix and the image name"
else
    fail "no enclosure at $download_prefix/OrcaSlicer_B.dmg"
fi

# The changelog is the reason the notes file is written beside the DMG: an item
# without it leaves Sparkle's window empty.
if grep -q "$notes_marker" "$feed"; then
    pass "the notes beside the image are in the item"
else
    fail "no item carries the release notes of OrcaSlicer_B.html"
fi

# --channel tags a new entry, which is how Pre-Release finds its builds in the
# stable feed.
channel_feed="$work/appcast-prerelease.xml"
if "$BASH" "$generator" --channel prerelease "$work/newer" "$download_prefix" "$channel_feed" "$private_key" \
        >"$work/channel.log" 2>&1; then
    if grep -qF '<sparkle:channel>prerelease</sparkle:channel>' "$channel_feed"; then
        pass "--channel tags the entry"
    else
        fail "--channel wrote no sparkle:channel"
    fi
else
    fail "the generator refused --channel:"
    sed 's/^/    /' "$work/channel.log" | tail -20
fi

# generate_appcast merges into an output that already holds entries: the item a
# first run wrote must survive a second one.
merged="$work/appcast-merged.xml"
"$BASH" "$generator" "$work/older" "$download_prefix" "$merged" "$private_key" >"$work/merge1.log" 2>&1 \
    || fail "the generator failed on the first feed"
if "$BASH" "$generator" "$work/newer" "$download_prefix" "$merged" "$private_key" >"$work/merge2.log" 2>&1; then
    merged_items=$({ grep -o '<item>' "$merged" || true; } | wc -l | tr -d '[:space:]')
    if [[ $merged_items == 2 ]] && grep -q '<sparkle:version>20260101000000</sparkle:version>' "$merged"; then
        pass "a second run keeps the entry of the first"
    else
        fail "the merged feed lost an entry: $merged_items items"
    fi
else
    fail "the generator refused the merge:"
    sed 's/^/    /' "$work/merge2.log" | tail -20
fi

# A build that was configured without the feed keys cannot ship: the script reads
# them out of the image and stops, naming the key it did not find.
make_dmg OrcaSlicer_C 20260103000000 "$feed_url" ""
if "$BASH" "$generator" "$work" "$download_prefix" "$work/rejected.xml" "$private_key" >"$work/reject.log" 2>&1; then
    fail "an image without SUPublicEDKey was accepted"
elif ! grep -q 'SUPublicEDKey' "$work/reject.log"; then
    # Any other failure would make this case pass for the wrong reason.
    fail "the run was refused, but not for the missing key:"
    sed 's/^/    /' "$work/reject.log" | tail -20
else
    pass "an image without SUPublicEDKey is refused"
fi

# The feed URL is read the same way, and an image without it must be refused by name.
mkdir -p "$work/no-feed"
make_dmg OrcaSlicer_D 20260104000000 "" "$public_key"
cp "$work/OrcaSlicer_D.dmg" "$work/no-feed/"
if "$BASH" "$generator" "$work/no-feed" "$download_prefix" "$work/rejected-feed.xml" "$private_key" \
        >"$work/reject-feed.log" 2>&1; then
    fail "an image without SUFeedURL was accepted"
elif ! grep -q 'SUFeedURL' "$work/reject-feed.log"; then
    fail "the run was refused, but not for the missing feed URL:"
    sed 's/^/    /' "$work/reject-feed.log" | tail -20
else
    pass "an image without SUFeedURL is refused"
fi

if [[ $failures -ne 0 ]]; then
    echo "failures: $failures" >&2
    exit 1
fi
echo "all appcast checks passed"
