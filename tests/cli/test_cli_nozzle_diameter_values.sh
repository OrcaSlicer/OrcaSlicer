#!/usr/bin/env bash
# End-to-end check that a filament given with --load-filaments prints with its pressure advance and max volumetric
# speed at the diameter of each nozzle it is used with, and that the exported project keeps its values per diameter.
#
# usage: test_cli_nozzle_diameter_values.sh <orca-slicer binary> <python3> <resources/profiles>
set -u

BIN="${1:-}"
PY="${2:-python3}"
PROFILES="${3:-}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }
[ -d "$PROFILES" ] || { echo "FAIL: profiles directory not found: $PROFILES"; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-nozzle-diameter-values.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# In a copy of the bundle, as the CLI resolves a preset file in the bundle around it: a printer whose first two heads
# have a 0.6 mm and a 0.4 mm nozzle, and a filament with values at both diameters.
for bundle in Snapmaker OrcaFilamentLibrary; do
    mkdir -p "$WORK/profiles/$bundle"
    cp "$PROFILES/$bundle.json" "$WORK/profiles/" && (cd "$PROFILES/$bundle" && find . -name '*.json' -print0 | tar cf - --null -T -) \
        | tar xf - -C "$WORK/profiles/$bundle" || { echo "FAIL: cannot copy the $bundle profiles"; exit 1; }
done
"$PY" - "$WORK" > "$WORK/presets" <<'EOF2' || exit 1
import glob, json, os, sys

work = sys.argv[1]

def preset(kind, name, changes):
    for path in glob.glob(os.path.join(work, "profiles", "Snapmaker", kind, "**", "*.json"), recursive=True):
        with open(path, encoding="utf-8-sig") as f:
            data = json.load(f)
        if data.get("name") == name:
            data.update(changes)
            with open(path, "w", encoding="utf-8") as f:
                json.dump(data, f)
            print(path)
            return
    sys.exit("FAIL: no %s preset %s" % (kind, name))

preset("machine", "Snapmaker U1 (0.4 nozzle)", {"nozzle_diameter": ["0.6", "0.4", "0.4", "0.4"]})
preset("process", "0.20 Standard @Snapmaker U1 (0.4 nozzle)", {"bridge_line_width": "0.4"})
preset("filament", "Snapmaker PLA Lite @U1", {
    "filament_nozzle_variant": ["0.4", "0.6"], "enable_pressure_advance": ["1", "1"],
    "pressure_advance": ["0.02", "0.05", "0.02", "0.05"], "filament_max_volumetric_speed": ["10", "20", "10", "20"],
    "filament_start_gcode": ["; filament start"]})

v = [(x, y, z) for z in (0, 10) for y in (0, 10) for x in (0, 10)]
with open(os.path.join(work, "cube.stl"), "w") as f:
    f.write("solid cube\n")
    for a, b, c, d in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
        for tri in ((v[a], v[b], v[c]), (v[a], v[c], v[d])):
            f.write("facet normal 0 0 0\nouter loop\n")
            for p in tri:
                f.write("vertex %g %g %g\n" % p)
            f.write("endloop\nendfacet\n")
    f.write("endsolid cube\n")
EOF2

# slice <tag> <option...>: slice into $WORK/<tag>/out.3mf with a fresh data directory.
slice() {
    local tag="$1" out="$WORK/$1"; shift
    mkdir -p "$out"
    timeout 300 "$BIN" --datadir "$out/datadir" --slice 0 --outputdir "$out" --export-3mf out.3mf "$@" \
        > "$out/log" 2>&1 || { echo "FAIL: $tag: orca-slicer exited $?"; tail -n 40 "$out/log"; exit 1; }
}

failed=0
check() {
    "$PY" - "$1" "$WORK/$1" <<'EOF2' || failed=1
import glob, json, os, re, sys, zipfile

tag, out = sys.argv[1:]
with open(glob.glob(os.path.join(out, "*.gcode"))[0], encoding="utf-8", errors="replace") as f:
    gcode = f.read()
tool, advance = None, {}
for line in gcode.splitlines():
    if re.match(r"T\d+\b", line):
        tool = line.split()[0]
    found = re.match(r"SET_PRESSURE_ADVANCE ADVANCE=([\d.]+); Override", line)
    if found:
        advance.setdefault(tool, set()).add(float(found.group(1)))
speed = re.search(r"^; filament_max_volumetric_speed = (.*)$", gcode, re.M).group(1)
with zipfile.ZipFile(os.path.join(out, "out.3mf")) as z:
    project = json.loads(z.read("Metadata/project_settings.config"))
errors = []
if advance != {"T0": {0.05}, "T1": {0.02}}:
    errors.append("pressure advance per tool is %s" % advance)
if speed != "20,10":
    errors.append("max volumetric speed is %s" % speed)
if project.get("filament_nozzle_variant") != ["0.4", "0.6", "0.4", "0.6"]:
    errors.append("the project lists the nozzle diameters %s" % project.get("filament_nozzle_variant"))
for e in errors:
    print("FAIL: %s: %s" % (tag, e))
sys.exit(1 if errors else 0)
EOF2
}

{ read -r machine; read -r process; read -r filament; } < "$WORK/presets"
slice loaded --load-settings "$machine;$process" --load-filaments "$filament;$filament" \
    --load-filament-ids "1,2" --arrange 1 "$WORK/cube.stl" "$WORK/cube.stl"
check loaded

slice reopened "$WORK/loaded/out.3mf"
check reopened

[ "$failed" = 0 ] || exit 1
echo "PASS"
