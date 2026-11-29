#!/usr/bin/env bash
# End-to-end check that `--slice` embeds the G-code thumbnails a non-BBL printer asks for in its
# `thumbnails` setting. They are rendered through a hidden GLFW window, so:
#   - with a display, the G-code must carry a valid PNG block of each requested size;
#   - with no display (or an empty `thumbnails` setting) slicing must still succeed, without thumbnails.
#
# usage: test_cli_gcode_thumbnails.sh <orca-slicer binary> <python3>
set -u

BIN="${1:-}"
PY="${2:-python3}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-gcode-thumbnails.XXXXXX")"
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

echo '{"type":"process","name":"Thumbnail Test Process","from":"system","instantiation":"true"}' > "$WORK/process.json"
echo '{"type":"filament","name":"Thumbnail Test Filament","from":"system","instantiation":"true"}' > "$WORK/filament.json"

# slice <name> <thumbnails setting> [command prefix...]: G-code lands in $WORK/<name>/plate_1.gcode
slice() {
    local name="$1" thumbnails="$2"
    shift 2
    echo "{\"type\":\"machine\",\"name\":\"Thumbnail Test Printer\",\"from\":\"system\",\"instantiation\":\"true\",\"printer_technology\":\"FFF\",\"thumbnails\":\"$thumbnails\",\"layer_change_gcode\":\"G92 E0\"}" > "$WORK/machine-$name.json"
    timeout 300 "$@" "$BIN" --datadir "$WORK/datadir" --outputdir "$WORK/$name" --slice 0 \
        --load-settings "$WORK/machine-$name.json;$WORK/process.json" --load-filaments "$WORK/filament.json" \
        "$WORK/cube.stl" > "$WORK/$name.log" 2>&1 \
        || { echo "FAIL ($name): orca-slicer exited $?"; tail -n 40 "$WORK/$name.log"; exit 1; }
}

# thumbnail_sizes <gcode>: the WxH of every thumbnail block holding a decodable PNG of that size.
thumbnail_sizes() {
    "$PY" - "$1" <<'EOF2'
import base64, re, struct, sys

gcode = open(sys.argv[1]).read()
for size, body in re.findall(r"; thumbnail begin (\d+x\d+) \d+\n(.*?); thumbnail end", gcode, re.S):
    png = base64.b64decode("".join(line[1:].strip() for line in body.splitlines()))
    w, h = struct.unpack(">II", png[16:24])
    if png[:8] == b"\x89PNG\r\n\x1a\n" and "%dx%d" % (w, h) == size:
        print(size)
EOF2
}

slice none ""
[ -z "$(thumbnail_sizes "$WORK/none/plate_1.gcode")" ] || { echo "FAIL: thumbnails written although the setting is empty"; exit 1; }

slice nodisplay "48x48/PNG, 300x300/PNG" env -u DISPLAY -u WAYLAND_DISPLAY
[ -z "$(thumbnail_sizes "$WORK/nodisplay/plate_1.gcode")" ] || { echo "FAIL: thumbnails written without a display"; exit 1; }

if [ -z "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    echo "SKIP: no display to render thumbnails on"
    exit 77
fi
slice display "48x48/PNG, 300x300/PNG"
SIZES="$(thumbnail_sizes "$WORK/display/plate_1.gcode" | tr '\n' ' ')"
[ "$SIZES" = "48x48 300x300 " ] || { echo "FAIL: thumbnails in G-code: '$SIZES', want '48x48 300x300 '"; tail -n 40 "$WORK/display.log"; exit 1; }
echo "PASS"
