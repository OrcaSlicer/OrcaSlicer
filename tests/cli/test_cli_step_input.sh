#!/usr/bin/env bash
# A STEP model slices from the command line like an STL does, under either extension and any case.
# The CLI meshes it with the GUI's default STEP import settings.
#
# usage: test_cli_step_input.sh <orca-slicer binary> <python3> <resources/profiles/BBL> <tests/data>
set -u

BIN="${1:-}"
# $2 is the python3 every CLI test is given; this one does not need it.
PROFILES="${3:-}"
DATA="${4:-}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }
[ -d "$PROFILES" ] || { echo "FAIL: profiles directory not found: $PROFILES"; exit 1; }
[ -f "$DATA/named_single_body.step" ] || { echo "FAIL: STEP fixture not found in: $DATA"; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-step-input.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# A 10 mm tetrahedron, under each extension the GUI accepts.
mkdir -p "$WORK/in"
for ext in step stp STEP; do cp "$DATA/named_single_body.step" "$WORK/in/body.$ext"; done

# slice <tag> <input> -> $WORK/<tag>/{rc,stdout,stderr,plate_1.gcode}
slice() {
    local out="$WORK/$1" input="$2"
    mkdir -p "$out"
    timeout 300 "$BIN" --datadir "$out/datadir" \
        --load-settings "$PROFILES/machine/Bambu Lab X1 Carbon 0.4 nozzle.json;$PROFILES/process/0.20mm Standard @BBL X1C.json" \
        --slice 0 --outputdir "$out" "$input" \
        > "$out/stdout" 2> "$out/stderr"
    echo "$?" > "$out/rc"
}

fail() { echo "FAIL: $*"; exit 1; }

for ext in step stp STEP; do
    slice "$ext" "$WORK/in/body.$ext"
    [ "$(cat "$WORK/$ext/rc")" = "0" ] || fail "body.$ext: exit code $(cat "$WORK/$ext/rc"); $(tail -n 5 "$WORK/$ext/stdout")"
    [ -s "$WORK/$ext/plate_1.gcode" ] || fail "body.$ext: no g-code written"
done

echo "PASS: STEP models slice from the command line"
