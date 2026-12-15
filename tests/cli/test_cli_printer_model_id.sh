#!/usr/bin/env bash
# End-to-end check that the CLI names the printer model in the sliced 3MF as the GUI does.
#
# slice_info.config carries printer_model_id, the model_id the printer's vendor lists for its model. The
# CLI looked for it in a folder no package ships and left it empty. A 10 mm cube is sliced with a shipped
# Bambu Lab preset and with one of another vendor, and the first export is sliced again as a project
# with its id removed; each result must carry the model_id of the vendor's machine model file.
#
# usage: test_cli_printer_model_id.sh <orca-slicer binary> <python3> <resources/profiles>
set -u

BIN="${1:-}"
PY="${2:-python3}"
PROFILES="${3:-}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }
[ -d "$PROFILES" ] || { echo "FAIL: profiles directory not found: $PROFILES"; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-printer-model-id.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

"$PY" - "$WORK/cube.stl" <<'EOF'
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
EOF

# model_id.py expect <tag> <3mf> <machine model file>: the 3MF names the model_id of the model file.
# model_id.py strip <src> <dst>: copy the 3MF with its printer_model_id emptied.
cat > "$WORK/model_id.py" <<'EOF'
import json, re, sys, zipfile

ID = re.compile(r'(<metadata key="printer_model_id" value=")([^"]*)(")')

if sys.argv[1] == "strip":
    with zipfile.ZipFile(sys.argv[2]) as zin, zipfile.ZipFile(sys.argv[3], "w", zipfile.ZIP_DEFLATED) as zout:
        for item in zin.infolist():
            data = zin.read(item.filename)
            if item.filename == "Metadata/slice_info.config":
                data = ID.sub(r"\1\3", data.decode()).encode()
            zout.writestr(item, data)
    sys.exit(0)

tag, exported, model_file = sys.argv[2:5]
with open(model_file, encoding="utf-8") as f:
    want = json.load(f).get("model_id", "")
if not want:
    print("SKIP: %s lists no model_id, so the test has nothing to expect" % model_file)
    sys.exit(77)
with zipfile.ZipFile(exported) as z:
    got = [m.group(2) for m in ID.finditer(z.read("Metadata/slice_info.config").decode())]
if got != [want]:
    print("FAIL: %s: printer_model_id is %s, want [%r]" % (tag, got, want))
    sys.exit(1)
EOF

# slice <tag> <input> [option...]: slice into $WORK/<tag>/out.3mf with a fresh data directory.
slice() {
    local out="$WORK/$1" input="$2"; shift 2
    mkdir -p "$out"
    timeout 300 "$BIN" --datadir "$out/datadir" "$@" --slice 0 --outputdir "$out" --export-3mf out.3mf "$input" \
        > "$out/log" 2>&1 || { echo "FAIL: $1: orca-slicer exited $?"; tail -n 40 "$out/log"; exit 1; }
}

# expect <tag> <machine model file>
expect() {
    "$PY" "$WORK/model_id.py" expect "$1" "$WORK/$1/out.3mf" "$2" || { code=$?; tail -n 40 "$WORK/$1/log"; exit $code; }
}

BBL="$PROFILES/BBL"
slice bbl "$WORK/cube.stl" \
    --load-settings "$BBL/machine/Bambu Lab P1S 0.4 nozzle.json;$BBL/process/0.20mm Standard @BBL X1C.json" \
    --load-filaments "$BBL/filament/Bambu PLA Basic @BBL P1S 0.4 nozzle.json"
expect bbl "$BBL/machine/Bambu Lab P1S.json"

CREALITY="$PROFILES/Creality"
slice creality "$WORK/cube.stl" \
    --load-settings "$CREALITY/machine/Creality K1 (0.4 nozzle).json;$CREALITY/process/0.20mm Standard @Creality K1 (0.4 nozzle).json" \
    --load-filaments "$CREALITY/filament/Generic PLA @Creality.json"
expect creality "$CREALITY/machine/Creality K1.json"

# A project names its printer itself; without its old id, the new one can only come from the vendor.
"$PY" "$WORK/model_id.py" strip "$WORK/bbl/out.3mf" "$WORK/project.3mf" || exit $?
slice project "$WORK/project.3mf"
expect project "$BBL/machine/Bambu Lab P1S.json"

echo "PASS"
