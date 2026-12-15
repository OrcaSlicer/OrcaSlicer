#!/usr/bin/env bash
# End-to-end check of the CLI --enable-plugins option against the real orca-slicer binary.
#
# A test plugin in <datadir>/orca_plugins provides two slicing pipeline capabilities. "CLI test
# stamp" counts the layers it sees at Step.posSlice and appends that count to the G-code at
# Step.psGCodePostProcess. "CLI test failure" returns a fatal error at Step.posSlice. A second
# plugin asks for a permission it was never granted, so it cannot load without a prompt.
#
# Without --enable-plugins no plugin runs, and each named capability gets a warning. With it, the
# named capability runs at both kinds of step, a plugin error fails the run, and a named capability
# that the slice cannot dispatch fails the run before slicing. The plugin that cannot load gets a
# warning, and its saved enable state does not change. The flag needs --datadir, so it never loads
# plugins from the working folder, and it refuses cached slicing data, which skips the object steps.
#
# usage: test_cli_enable_plugins.sh <orca-slicer binary> <python3>
set -u

BIN="${1:-}"
PY="${2:-python3}"
# 77 is the test's SKIP_RETURN_CODE.
[ -x "$BIN" ] || { echo "SKIP: orca-slicer binary not found: $BIN"; exit 77; }
BIN="$(realpath "$BIN")"

# From src/libslic3r/Utils.hpp. main() returns them, so the shell sees them modulo 256.
CLI_SUCCESS=0
CLI_INVALID_PARAMS=-2
CLI_SLICING_ERROR=-100

WORK="$(mktemp -d "${TMPDIR:-/tmp}/orca-cli-plugins.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/datadir/orca_plugins/cli_test_plugin"

# An installed, enabled local plugin: the entry file and the sidecar the Plugins dialog writes.
cat > "$WORK/datadir/orca_plugins/cli_test_plugin/cli_test_plugin.py" <<'EOF'
# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "CLI test plugin"
# description = "Fixture for tests/cli/test_cli_enable_plugins.sh."
# author = "OrcaSlicer tests"
# version = "1.0.0"
# ///
import orca

_layers = 0


class Stamp(orca.slicing.SlicingPipelineCapabilityBase):
    def get_name(self):
        return "CLI test stamp"

    def execute(self, ctx):
        global _layers
        if ctx.step == orca.slicing.Step.posSlice and ctx.object is not None:
            _layers += len(ctx.object.layers())
        elif ctx.step == orca.slicing.Step.psGCodePostProcess:
            with open(ctx.gcode_path, "a") as f:
                f.write("; CLI test stamp: %d layers\n" % _layers)
        return orca.ExecutionResult.success()


class Failure(orca.slicing.SlicingPipelineCapabilityBase):
    def get_name(self):
        return "CLI test failure"

    def execute(self, ctx):
        if ctx.step == orca.slicing.Step.posSlice:
            return orca.ExecutionResult.failure(orca.PluginResult.FatalError, "CLI test failure at posSlice")
        return orca.ExecutionResult.success()


@orca.plugin
class CliTestPlugin(orca.base):
    def register_capabilities(self):
        orca.register_capability(Stamp)
        orca.register_capability(Failure)
EOF
cat > "$WORK/datadir/orca_plugins/cli_test_plugin/.install_state.json" <<'EOF'
{
    "installed_from": "local",
    "enabled": true
}
EOF

# An enabled plugin whose permission request needs a prompt.
mkdir -p "$WORK/datadir/orca_plugins/cli_test_ungranted"
cat > "$WORK/datadir/orca_plugins/cli_test_ungranted/cli_test_ungranted.py" <<'EOF'
# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "CLI test ungranted"
# description = "Fixture for tests/cli/test_cli_enable_plugins.sh."
# author = "OrcaSlicer tests"
# version = "1.0.0"
# ///
import orca


class Unused(orca.slicing.SlicingPipelineCapabilityBase):
    def get_name(self):
        return "CLI test ungranted"

    def execute(self, ctx):
        return orca.ExecutionResult.success()


@orca.plugin
class CliTestUngranted(orca.base):
    def register_capabilities(self):
        orca.request_permissions(tools=True)
        orca.register_capability(Unused)
EOF
cp "$WORK/datadir/orca_plugins/cli_test_plugin/.install_state.json" "$WORK/datadir/orca_plugins/cli_test_ungranted/"

# Standalone presets: without "inherits" the CLI loads them as-is, with no preset bundle.
cat > "$WORK/machine.json" <<'EOF'
{
    "type": "machine",
    "from": "User",
    "name": "CLI plugin test printer",
    "printable_area": ["0x0", "200x0", "200x200", "0x200"],
    "printable_height": "100",
    "layer_change_gcode": "G92 E0"
}
EOF
# process <file> <slicing_pipeline_plugin value> [extra JSON member]
process() {
    cat > "$1" <<EOF
{
    "type": "process",
    "from": "User",
    "name": "CLI plugin test process",
    "layer_height": "0.2",
    "initial_layer_print_height": "0.2",
    ${3:+$3,}
    "slicing_pipeline_plugin": "$2"
}
EOF
}
process "$WORK/stamp.json" "CLI test stamp"
process "$WORK/failure.json" "CLI test failure"
process "$WORK/missing.json" "CLI test missing"
# The plugins manifest names the capability's package by a key no installed plugin has, as a 3MF
# saved where the plugin came from another source does. The slice dispatches through that key.
process "$WORK/other_package.json" "CLI test stamp" '"plugins": ["CLI test plugin;other-package-id;CLI test stamp"]'

# A 20x20x4 mm box: 20 layers of 0.2 mm.
"$PY" - "$WORK/box.stl" <<'EOF'
import sys

x0, y0, z0, x1, y1, z1 = 10, 10, 0, 30, 30, 4
v = [(x, y, z) for z in (z0, z1) for y in (y0, y1) for x in (x0, x1)]
with open(sys.argv[1], "w") as f:
    f.write("solid box\n")
    # Faces wound counter-clockwise seen from outside: -z, +z, -y, +y, -x, +x.
    for a, b, c, d in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
        for tri in ((v[a], v[b], v[c]), (v[a], v[c], v[d])):
            f.write("facet normal 0 0 0\nouter loop\n")
            for p in tri:
                f.write("vertex %g %g %g\n" % p)
            f.write("endloop\nendfacet\n")
    f.write("endsolid box\n")
EOF

fails=0
fail() { echo "FAIL: $*"; fails=$((fails + 1)); }

# run <tag> <process file> [option...]: slice into $WORK/<tag>, keeping the log and the shell status there.
run() {
    local out="$WORK/$1" process_file="$2"; shift 2
    mkdir -p "$out"
    timeout 300 "$BIN" --datadir "$WORK/datadir" --load-settings "$WORK/machine.json;$process_file" \
        "$@" --slice 0 --outputdir "$out" "$WORK/box.stl" > "$out/log" 2>&1
    echo $? > "$out/status"
}

# expect_status <tag> <cli code>
expect_status() {
    local got; got="$(cat "$WORK/$1/status")"
    [ "$got" -eq $(( $2 & 255 )) ] || fail "$1: shell status $got, want $(( $2 & 255 )) (code $2)"
}

# expect_log <tag> <fixed string>
expect_log() {
    grep -qF -- "$2" "$WORK/$1/log" || fail "$1: log lacks \"$2\""
}

# expect_stamp <tag> <stamp line|none>
expect_stamp() {
    local gcode="$WORK/$1/plate_1.gcode"
    if [ "$2" = none ]; then
        [ ! -f "$gcode" ] || ! grep -q "; CLI test stamp" "$gcode" || fail "$1: G-code has a stamp"
    else
        [ -f "$gcode" ] || { fail "$1: no G-code was exported"; return; }
        grep -qxF -- "$2" "$gcode" || fail "$1: G-code lacks \"$2\""
    fi
}

echo "== without --enable-plugins the named plugin does not run, and a warning says so"
run off "$WORK/stamp.json"
expect_status off $CLI_SUCCESS
expect_stamp off none
expect_log off "warning: slicing pipeline plugin 'CLI test stamp' does not run without --enable-plugins"
"$PY" - "$WORK/off/result.json" <<'EOF' || fail "off: result.json"
import json, sys

with open(sys.argv[1]) as f:
    warnings = json.load(f).get("warnings")
want = {"class": "slicing_pipeline_plugin_not_run", "capability": "CLI test stamp"}
sys.exit(0 if isinstance(warnings, list) and want in warnings else "warnings %r lack %r" % (warnings, want))
EOF

echo "== with --enable-plugins the named plugin runs at posSlice and at psGCodePostProcess"
run on "$WORK/stamp.json" --enable-plugins
expect_status on $CLI_SUCCESS
expect_stamp on "; CLI test stamp: 20 layers"
expect_log on "did not load"
"$PY" - "$WORK/datadir/orca_plugins/cli_test_ungranted/.install_state.json" <<'EOF' || fail "on: the plugin that did not load was disabled"
import json, sys

with open(sys.argv[1]) as f:
    enabled = json.load(f).get("enabled")
sys.exit(0 if enabled is True else "enabled is %r, want True" % (enabled,))
EOF

echo "== a plugin error fails the run"
run failure "$WORK/failure.json" --enable-plugins
expect_status failure $CLI_SLICING_ERROR
expect_log failure "CLI test failure at posSlice"
expect_stamp failure none

echo "== a named capability that no loaded plugin provides fails the run before slicing"
run missing "$WORK/missing.json" --enable-plugins
expect_status missing $CLI_SLICING_ERROR
expect_log missing "slicing pipeline plugin 'CLI test missing' is not loaded"
expect_stamp missing none

echo "== a capability whose manifest names a package that is not loaded fails the run before slicing"
run other_package "$WORK/other_package.json" --enable-plugins
expect_status other_package $CLI_SLICING_ERROR
expect_log other_package "slicing pipeline plugin 'CLI test stamp' is not loaded"
expect_stamp other_package none

echo "== --enable-plugins without --datadir is refused, even where ./orca_plugins holds a plugin"
mkdir -p "$WORK/no_datadir"
(cd "$WORK/datadir" && timeout 300 "$BIN" --load-settings "$WORK/machine.json;$WORK/stamp.json" --enable-plugins \
    --slice 0 --outputdir "$WORK/no_datadir" "$WORK/box.stl" > "$WORK/no_datadir/log" 2>&1; echo $? > "$WORK/no_datadir/status")
expect_status no_datadir $CLI_INVALID_PARAMS
expect_log no_datadir "--enable-plugins needs --datadir"
expect_stamp no_datadir none

echo "== --enable-plugins with --load-slicedata is refused"
mkdir -p "$WORK/cache"
run cached "$WORK/stamp.json" --enable-plugins --load-slicedata "$WORK/cache"
expect_status cached $CLI_INVALID_PARAMS
expect_log cached "--enable-plugins cannot be combined with --load-slicedata"
expect_stamp cached none

if [ "$fails" -ne 0 ]; then
    for tag in off on failure missing other_package no_datadir cached; do
        echo "--- $tag log"
        tail -n 20 "$WORK/$tag/log"
    done
    echo "$fails check(s) failed"
    exit 1
fi
echo "all checks passed"
