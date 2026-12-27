#!/usr/bin/env bash
# Run the ASAN instrumented OrcaSlicer build for heap-corruption root-cause hunting.
# No manette stub here on purpose: ASAN catches the bad write/free at the source,
# not via the gamepad-enumeration detector. Separate MCP port so the normal
# instance can stay up; stop it first if you hit the datadir lockfile.
set -u
BIN="$HOME/dev/orca/snap-build/build-asan/src/Release/orca-slicer"
export ASAN_OPTIONS="detect_leaks=0:malloc_context_size=40:log_path=/tmp/opencode/asan_reports:halt_on_error=1:print_stacktrace=1:symbolize=1:detect_odr_violation=0"
mkdir -p /tmp/opencode/asan_reports
exec "$BIN" --datadir "$HOME/.config/OrcaSlicer" --mcp --mcp-port "${ORCA_ASAN_PORT:-13620}" "$@"