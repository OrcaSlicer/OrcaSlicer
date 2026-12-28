# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "FibreSeek Paint Emulator"
# description = "Rewrites E moves on the configured fiber tool into the FibreSeek U/V/P dialect at post-process time, so any printer flavor can lay down continuous fiber where a filament slot is assigned."
# author = "wdunn001"
# version = "0.1.0"
# type = "slicing-pipeline"
# ///
"""FibreSeek Paint Emulator -- Route 3 of the region-level fiber painting plan.

Why this exists
---------------
OrcaSlicer's native answer to "paint fiber here" does not exist yet (paint stack ->
U/V mapping is a C++ backlog item). This plugin gets you there today through a
different door: per-object filament slot assignment (Route 1) plus a gcode rewrite
that turns E extrusion on the designated fiber tool into the FibreSeek U/V/P words.
Any printer flavor benefits; it is not tied to gcode_flavor=FibreSeek.

What it rewrites
----------------
- G1 moves whose current tool equals ``fiber_tool_index``: ``E<val>`` becomes
  ``V<v> U<u> P<p>`` where u = path distance * fiber_per_mm and v = u * matrix_ratio.
- M104/M109 temperature targets are split between the fiber tool (hot) and plastic
  tools (cool) using the configured temperatures.
- M106 fan commands without an explicit port are moved to ``part_fan_port``.

What it deliberately does NOT do (v1 scope)
--------------------------------------------
- No cut-tail / restart contract (M2800/M1001/M1002): those are FibreSeek firmware
  specifics; use gcode_flavor=FibreSeek for real hardware.
- No sub-part paint regions: painted-region metadata is not exposed to plugins yet.
  Granularity today is per-object (which filament slot the object got). When the
  host exposes paint tags this plugin is the natural place to consume them.
- No preview reflection: post-process edits are invisible in the G-code viewer by
  design (the viewer maps the pre-post-process file).

Permissions
-----------
Follows the G-code Stamp sandbox pattern: reads and writes ctx.gcode_path directly.
If the audit hook denies, approve the runtime prompt once; Orca exports land in a
stable folder so the stored grant usually covers later slices.
"""
import json
import math

import orca

_DEFAULTS = {
    "fiber_tool_index": 2,      # 0-based extruder index treated as the CFC head
    "fiber_per_mm": 0.8,        # mm of tow deposited per mm of path
    "matrix_ratio": 0.5,        # resin fraction relative to tow (P word)
    "fiber_temperature": 270,   # hotend temp for the fiber tool
    "plastic_temperature": 240, # hotend temp for plastic tools
    "part_fan_port": 1,         # M106 port remap target
    "verbose": False,
}


def _cfg(self):
    try:
        stored = json.loads(self.get_config())
    except (TypeError, ValueError):
        stored = {}
    return {**_DEFAULTS, **stored}


class FibreSeekPaintEmulator(orca.slicing.SlicingPipelineCapabilityBase):
    def get_name(self):
        return "FibreSeek Paint Emulator"

    def get_default_config(self):
        return dict(_DEFAULTS)

    def execute(self, ctx):
        if ctx.step != orca.slicing.Step.psGCodePostProcess:
            return orca.ExecutionResult.success()
        if not ctx.gcode_path:
            return orca.ExecutionResult.success("FibreSeek emulator: no gcode_path")

        cfg = _cfg(self)
        fiber_idx = int(cfg["fiber_tool_index"])
        per_mm = float(cfg["fiber_per_mm"])
        ratio = float(cfg["matrix_ratio"])
        t_fiber = int(cfg["fiber_temperature"])
        t_plastic = int(cfg["plastic_temperature"])
        fan_port = int(cfg["part_fan_port"])
        verbose = bool(cfg["verbose"])

        tool = -1
        x = y = 0.0
        out = []
        rewritten = 0
        temps_split = 0

        with open(ctx.gcode_path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                if ctx.cancelled():
                    break
                stripped = line.strip()
                head = stripped.split(None, 1)[0] if stripped else ""

                # Tool tracking: T<n> selects the extruder for subsequent moves.
                if head.startswith("T") and head[1:].isdigit():
                    tool = int(head[1:])
                    out.append(line)
                    continue

                words = {}
                for tok in stripped.split()[1:]:
                    letter, _, val = tok.partition("=")
                    try:
                        words[letter] = float(val)
                    except ValueError:
                        pass

                if head == "G1" and "E" in words:
                    nx = words.get("X", x)
                    ny = words.get("Y", y)
                    dist = math.hypot(nx - x, ny - y)
                    x, y = nx, ny
                    if tool == fiber_idx and dist > 1e-6:
                        u = dist * per_mm
                        v = u * ratio
                        rebuilt = [head]
                        for k in ("X", "Y", "Z", "F"):
                            if k in words:
                                rebuilt.append(k + _fmt(words[k]))
                        rebuilt.append("V" + _fmt(v))
                        rebuilt.append("U" + _fmt(u))
                        rebuilt.append("P" + _fmt(ratio))
                        out.append(" ".join(rebuilt) + "\n")
                        rewritten += 1
                        continue
                    out.append(line)
                    continue

                if head in ("M104", "M109") and "S" in words:
                    s = int(words["S"])
                    new_s = t_fiber if tool == fiber_idx else t_plastic
                    if abs(new_s - s) > 1:
                        line = line.replace("S%d" % s, "S%d" % new_s, 1)
                        temps_split += 1
                    out.append(line)
                    continue

                if head == "M106" and "P" not in words and "S" in words:
                    out.append(head + " P%d S%d\n" % (fan_port, int(words["S"])))
                    continue

                out.append(line)

        with open(ctx.gcode_path, "w", encoding="utf-8") as f:
            f.writelines(out)

        msg = "FibreSeek emulator: rewrote %d E moves to U/V/P on tool %d" % (rewritten, fiber_idx)
        if verbose:
            msg += ", split %d temperature targets, fan port %d" % (temps_split, fan_port)
        return orca.ExecutionResult.success(msg)


def _fmt(v):
    s = "%.5f" % v
    return s.rstrip("0").rstrip(".")


@orca.plugin
class FibreSeekPaintEmulatorPackage(orca.base):
    def register_capabilities(self):
        # If the audit hook denies the gcode write, uncomment this and approve once.
        # orca.request_permissions(fs_readwrite=[ctx_gcode_dir_placeholder])
        orca.register_capability(FibreSeekPaintEmulator)
