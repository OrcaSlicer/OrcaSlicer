#!/usr/bin/env bash
# End-to-end check that a prime tower saved on the front left of a bed whose origin is its centre is printed
# there. The tower position is in the printer's frame, which runs from -110 to 110 on the Adventurer 5M, so a
# clamp that assumes the bed starts at 0 moves a valid tower and can push it off the bed.
#
# usage: test_cli_prime_tower_offset_bed.sh <orca-slicer binary> <python3> <resources/profiles/Flashforge>
set -u

BIN="${1:-}"
PY="${2:-python3}"
PROFILES="${3:-}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }
[ -d "$PROFILES" ] || { echo "FAIL: profiles directory not found: $PROFILES"; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-prime-tower-offset-bed.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

fail() { echo "FAIL: $*"; exit 1; }

"$PY" - "$WORK/cube.stl" <<'EOF'
import sys

v = [(x, y, z) for z in (0, 2) for y in (0, 10) for x in (0, 10)]
with open(sys.argv[1], "w") as f:
    f.write("solid cube\n")
    for a, b, c, d in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
        for tri in ((v[a], v[b], v[c]), (v[a], v[c], v[d])):
            f.write("facet normal 0 0 0\nouter loop\n")
            for p in tri:
                f.write("vertex %g %g %g\n" % p)
            f.write("endloop\nendfacet\n")
    f.write("endsolid cube\n")
EOF

# run <tag> [option...] -> $WORK/<tag>/log, failing on a non-zero exit
run() {
    local out="$WORK/$1" rc; shift
    mkdir -p "$out"
    timeout 300 "$BIN" --datadir "$out/datadir" "$@" --outputdir "$out" > "$out/log" 2>&1
    rc=$?
    [ "$rc" = 0 ] || { echo "FAIL: $(basename "$out"): orca-slicer exited $rc"; tail -n 40 "$out/log"; exit 1; }
}

# Two plates, each with two cubes of different filaments behind and right of the bed's centre, so each needs a
# tower. Plate 1 sits at the scene's origin; plate 2 does not, so it also checks that the plate's offset is
# taken out of the bed's corner.
"$PY" - "$WORK/cube.stl" "$WORK/assemble.json" <<'EOF'
import json, sys

stl, out = sys.argv[1], sys.argv[2]
objects = [{"path": stl, "count": 1, "filaments": [filament], "pos_x": [x], "pos_y": [30.0]}
           for filament, x in ((1, 30.0), (2, 60.0))]
plates = [{"plate_name": "p%d" % plate, "need_arrange": False, "objects": objects} for plate in (1, 2)]
json.dump({"plates": plates}, open(out, "w"))
EOF
run project --load-settings "$PROFILES/machine/Flashforge Adventurer 5M 0.4 Nozzle.json;$PROFILES/process/0.20mm Standard @Flashforge AD5M 0.4 Nozzle.json" \
    --load-filaments "$PROFILES/filament/Generic PLA @Flashforge.json;$PROFILES/filament/Generic PLA @Flashforge.json" \
    --load-assemble-list "$WORK/assemble.json" --export-3mf project.3mf

# Both towers at (-90, -90), inside the bed's front left quarter.
"$PY" - "$WORK/project/project.3mf" "$WORK/tower.3mf" <<'EOF'
import json, sys, zipfile

src, dst = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(src) as zin, zipfile.ZipFile(dst, "w", zipfile.ZIP_DEFLATED) as zout:
    for item in zin.infolist():
        data = zin.read(item.filename)
        if item.filename == "Metadata/project_settings.config":
            config = json.loads(data)
            config["enable_prime_tower"] = "1"
            config["wipe_tower_x"] = ["-90", "-90"]
            config["wipe_tower_y"] = ["-90", "-90"]
            data = json.dumps(config, indent=4).encode()
        zout.writestr(item, data)
EOF
run slice --slice 0 "$WORK/tower.3mf"

for plate in 1 2; do
    GCODE="$WORK/slice/plate_$plate.gcode"
    [ -s "$GCODE" ] || fail "no G-code for plate $plate"

    # Every prime tower extrusion is in the front left quarter, where the tower was saved.
    "$PY" - "$GCODE" "$plate" <<'EOF' || exit 1
import re, sys

role, pos, points = None, {"X": 0.0, "Y": 0.0}, []
for line in open(sys.argv[1]):
    tag = re.match(r";\s*(?:FEATURE:|TYPE:)\s*(.*)", line)
    if tag:
        role = tag.group(1).strip()
        continue
    if not re.match(r"G[0-3] ", line):
        continue
    words = dict((w[0], float(w[1:])) for w in line.split(";")[0].split()[1:] if w[0] in "XYE")
    moves = "X" in words or "Y" in words
    pos.update({k: v for k, v in words.items() if k in "XY"})
    # An unretract after the travel back to the object still carries the tower's role.
    if role == "Prime tower" and moves and words.get("E", 0) > 0:
        points.append((pos["X"], pos["Y"]))

plate = sys.argv[2]
if not points:
    sys.exit("FAIL: plate %s: no prime tower extrusions in the G-code" % plate)
max_x, max_y = max(p[0] for p in points), max(p[1] for p in points)
if max_x >= 0 or max_y >= 0:
    sys.exit("FAIL: plate %s: the prime tower reaches (%g, %g), outside the front left quarter it was saved in"
             % (plate, max_x, max_y))
EOF
done

echo "PASS: a prime tower saved on the front left of a centred bed is printed there, on the first plate and the second"
