#!/usr/bin/env bash
# End-to-end check that the CLI slices with a self-contained preset for a multi-nozzle printer. A preset
# whose `inherits` chain has been merged into one file is never resolved against the preset bundle, so
# nothing sizes its per-extruder options to the nozzle count, and extruder_type can be absent, or shorter
# than the nozzle count. The unlisted_variant case covers an extruder_type the printer lists no variant
# for, which leaves a nozzle with no variant column of its own.
#
# Each case reads the resolved type back out of the flush matrix, since the fixture gives nozzle 1's
# variant columns flush dataset 1 and every other nozzle's columns dataset 2.
#
# usage: test_cli_standalone_multi_nozzle.sh <orca-slicer binary> <python3> <resources/profiles>
set -u

BIN="${1:-}"
PY="${2:-python3}"
PROFILES="${3:-}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }
[ -d "$PROFILES" ] || { echo "FAIL: profiles directory not found: $PROFILES"; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-standalone-multi-nozzle.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

"$PY" - "$WORK/cube.stl" <<'EOF2'
import sys

v = [(x, y, z) for z in (0, 10) for y in (0, 10) for x in (0, 10)]
with open(sys.argv[1], "w") as f:
    f.write("solid cube\n")
    for a, b, c, d in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
        for tri in ((v[a], v[b], v[c]), (v[a], v[c], v[d])):
            f.write("facet normal 0 0 0\nouter loop\n")
            for p in tri:
                f.write("vertex %g %g %g\n" % p)
            f.write("endloop\nendfacet\n")
    f.write("endsolid cube\n")
EOF2

# flatten.py <profiles> <out dir> <extruder_type or "-">: merge each preset's inherits chain into one file
# with no inherits left, and write the printer's extruder_type as the comma-separated list given ("-"
# leaves it exactly as the chain had it). Prints the nozzle count and the extruder_type length it wrote.
cat > "$WORK/flatten.py" <<'EOF2'
import json, os, sys

profiles, out_dir, extruder_type = sys.argv[1], sys.argv[2], sys.argv[3]
VENDOR, LIBRARY = "Snapmaker", "OrcaFilamentLibrary"

by_name = {}
for vendor in (LIBRARY, VENDOR):
    for root, _, files in os.walk(os.path.join(profiles, vendor)):
        for file_name in files:
            if not file_name.endswith(".json"):
                continue
            path = os.path.join(root, file_name)
            with open(path, encoding="utf-8") as f:
                preset = json.load(f)
            if "name" in preset:
                by_name[preset["name"]] = preset

def flatten(name):
    preset = by_name[name]
    merged = flatten(preset["inherits"]) if preset.get("inherits") else {}
    merged.update(preset)
    merged.pop("inherits", None)
    return merged

os.makedirs(out_dir, exist_ok=True)
wanted = {
    "machine": "Snapmaker U1 (0.4 nozzle)",
    "process": "0.20 Standard @Snapmaker U1 (0.4 nozzle)",
    "filament": "Generic PLA @U1 0.4 nozzle",
}
for kind, name in wanted.items():
    merged = flatten(name)
    if kind == "machine" and extruder_type != "-":
        merged["extruder_type"] = extruder_type.split(",")
    if kind == "machine":
        # Dataset 0 stays unused because a read just before the list usually finds a 0 on Linux, which
        # would pass for a real column.
        ids = merged["printer_extruder_id"]
        if str(ids[0]) != "1":
            raise SystemExit("machine: the variant columns start at nozzle %s, not nozzle 1" % ids[0])
        merged["nozzle_flush_dataset"] = ["1" if extruder_id == ids[0] else "2" for extruder_id in ids]
        if len(set(merged["nozzle_flush_dataset"])) != 2:
            raise SystemExit("machine: the variant columns do not split by nozzle")
    # A preset that still inherits is resolved against the bundle, which sizes extruder_type and hides
    # the bug from every case.
    if "inherits" in merged:
        raise SystemExit("%s still inherits %s" % (kind, merged["inherits"]))
    with open(os.path.join(out_dir, kind + ".json"), "w", encoding="utf-8") as f:
        json.dump(merged, f, indent=4)
    if kind == "machine":
        print(len(merged["nozzle_diameter"]), len(merged.get("extruder_type", [])))
EOF2

# blocks.py <tag> <3mf> <pattern> <reference 3mf>: with "own_columns", nozzles 2 and up share one set of
# flush volumes and nozzle 1 has another. With "column_zero", every nozzle has the volumes nozzle 1 has in
# the reference export, where it matches column 0.
cat > "$WORK/blocks.py" <<'EOF2'
import json, sys, zipfile

tag, path, pattern, reference = sys.argv[1:5]

def read_blocks(path):
    with zipfile.ZipFile(path) as z:
        config = json.loads(z.read("Metadata/project_settings.config"))
    matrix = config["flush_volumes_matrix"]
    nozzles = len(config["nozzle_diameter"])
    width = len(matrix) // nozzles
    if width == 0 or width * nozzles != len(matrix):
        print("FAIL: %s: %d flush volumes do not divide into %d nozzles" % (tag, len(matrix), nozzles))
        sys.exit(1)
    return [matrix[n * width:(n + 1) * width] for n in range(nozzles)]

blocks = read_blocks(path)
rest = blocks[1:]
if not rest:
    print("FAIL: %s: the export has one nozzle, so no two nozzles can be compared" % tag)
    sys.exit(1)
errors = []
if any(block != rest[0] for block in rest):
    errors.append("nozzles 2 and up do not agree, so one of them resolved a different type")
if pattern == "own_columns" and blocks[0] == rest[0]:
    errors.append("every nozzle read nozzle 1's flush dataset instead of a column of its own")
if pattern == "column_zero":
    column_zero = read_blocks(reference)[0]
    if any(block != column_zero for block in blocks):
        errors.append("a nozzle whose variant the printer does not list did not read column 0, %s" % column_zero)
for error in errors:
    print("FAIL: %s: %s: %s" % (tag, error, blocks))
sys.exit(1 if errors else 0)
EOF2

failed=0

# case_run <tag> <extruder_type or "-"> <expected extruder_type length> <flush pattern>: flatten the
# presets, confirm the printer still has four nozzles and the extruder_type length the case covers, then
# slice and check which variant column each nozzle resolves to.
case_run() {
    local tag="$1" types="$2" expected="$3" pattern="$4" dir="$WORK/$1"
    local counts nozzles written status
    mkdir -p "$dir"
    counts="$("$PY" "$WORK/flatten.py" "$PROFILES" "$dir" "$types")" || { echo "FAIL: $tag: flattening failed"; failed=1; return; }
    nozzles="${counts%% *}"
    written="${counts##* }"
    if [ "$nozzles" != 4 ]; then
        echo "FAIL: $tag: the flattened printer has $nozzles nozzles, expected the four-nozzle U1"
        failed=1
        return
    fi
    if [ "$written" != "$expected" ]; then
        echo "FAIL: $tag: the flattened printer declares $written extruder_type entries, expected $expected"
        failed=1
        return
    fi
    # White to black is far enough apart for the flush dataset to change the volume it predicts.
    timeout 300 "$BIN" --datadir "$dir/datadir" \
        --load-settings "$dir/machine.json;$dir/process.json" \
        --load-filaments "$dir/filament.json;$dir/filament.json" \
        --filament-colour "#FFFFFF;#000000" \
        --slice 0 --outputdir "$dir" --export-3mf out.3mf "$WORK/cube.stl" > "$dir/log" 2>&1
    status=$?
    if [ "$status" != 0 ]; then
        echo "FAIL: $tag: orca-slicer exited $status"
        tail -n 40 "$dir/log"
        failed=1
        return
    fi
    # A read past the end does not always crash, so check for get_extruder_variant_string's error too.
    if grep -q "unsupported ExtruderType" "$dir/log"; then
        echo "FAIL: $tag: the slice read an extruder type that is not one of the two"
        grep -m 3 "unsupported ExtruderType" "$dir/log"
        failed=1
        return
    fi
    [ -f "$dir/out.3mf" ] || { echo "FAIL: $tag: no 3mf was exported"; failed=1; return; }
    "$PY" "$WORK/blocks.py" "$tag" "$dir/out.3mf" "$pattern" "$WORK/full_extruder_type/out.3mf" || failed=1
}

# The Snapmaker U1 chain sets no extruder_type at all, so the flattened U1 has none for its four nozzles.
case_run no_extruder_type - 0 own_columns

# A hand-written extruder_type can also be shorter than the nozzle count.
case_run short_extruder_type "Direct Drive" 1 own_columns

# The two cases above have to resolve to this, one direct drive type per nozzle. It is also the reference
# export for column 0, so it runs before unlisted_variant.
case_run full_extruder_type "Direct Drive,Direct Drive,Direct Drive,Direct Drive" 4 own_columns

# The U1 lists only direct drive variants, so a full-length Bowden list matches no column for any nozzle.
case_run unlisted_variant "Bowden,Bowden,Bowden,Bowden" 4 column_zero

[ "$failed" = 0 ] || exit 1
echo "PASS"
