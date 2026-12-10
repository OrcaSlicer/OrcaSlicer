# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "Flow Ratio Cube Example"
# description = "Contributes a small, closed flow-ratio calibration cube to the host (demo)."
# author = "OrcaSlicer"
# version = "0.1.0"
# ///
"""Flow Ratio Cube -- a minimal calibration capability.

The host discovers this capability, reads its stable identity once, shows the
JSON defaults in its parameter editor, validates the user's parameters and then
applies the declarative plan returned by ``prepare()``. The plugin never mutates
the project, presets or UI, and it has no slicing or print-time hook. ``get_ui()``
is deliberately left at its default empty value, so the host presents the JSON
parameter editor instead of plugin HTML.

The plan contains one closed, triangulated 10 mm cube whose base is at Z=0 and
whose instance is placed at X=Y=100 mm. The host refuses objects that dip below
Z=0 or would be rescaled by the model-import path, so the geometry is kept small
and non-negative.
"""
import math

import orca

# Mirrors the host's bounds in src/slic3r/GUI/PluginCalibrationPlan.hpp.
_MIN_FLOW_RATIO = 0.01
_MAX_FLOW_RATIO = 10.0
_DEFAULT_FLOW_RATIO = 1.0

_CUBE_HALF_MM = 5.0
_CUBE_HEIGHT_MM = 10.0
_BED_X_MM = 100.0
_BED_Y_MM = 100.0


def _flow_ratio_from(parameters):
    if not isinstance(parameters, dict):
        raise ValueError("parameters must be a JSON object")
    value = parameters.get("flow_ratio", _DEFAULT_FLOW_RATIO)
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError("flow_ratio must be a number")
    try:
        ratio = float(value)
    except (OverflowError, ValueError):
        raise ValueError("flow_ratio must be a finite number") from None
    if not math.isfinite(ratio):
        raise ValueError("flow_ratio must be a finite number")
    if not _MIN_FLOW_RATIO <= ratio <= _MAX_FLOW_RATIO:
        raise ValueError(
            "flow_ratio must be between %s and %s" % (_MIN_FLOW_RATIO, _MAX_FLOW_RATIO)
        )
    return ratio


def _cube_object(flow_ratio):
    half = _CUBE_HALF_MM
    top = _CUBE_HEIGHT_MM
    vertices = [
        [-half, -half, 0.0],
        [half, -half, 0.0],
        [half, half, 0.0],
        [-half, half, 0.0],
        [-half, -half, top],
        [half, -half, top],
        [half, half, top],
        [-half, half, top],
    ]
    # Outward-facing winding; every edge is shared by exactly two triangles.
    triangles = [
        [0, 2, 1], [0, 3, 2],  # bottom, -Z
        [4, 5, 6], [4, 6, 7],  # top, +Z
        [0, 1, 5], [0, 5, 4],  # front, -Y
        [1, 2, 6], [1, 6, 5],  # right, +X
        [2, 3, 7], [2, 7, 6],  # back, +Y
        [3, 0, 4], [3, 4, 7],  # left, -X
    ]
    return {
        "role": "flow_specimen",
        "name": "Flow ratio cube",
        "vertices": vertices,
        "triangles": triangles,
        "translation": [_BED_X_MM, _BED_Y_MM, 0.0],
        "print_flow_ratio": flow_ratio,
    }


# The host's calibration dialog edits get_defaults() as JSON because this class
# does not override get_ui(). There is deliberately no execute() or other
# slicing/print-time hook: the object-level flow ratio is applied by the host
# when it stages the declarative plan.
class FlowRatioCube(orca.calibration.CalibrationCapabilityBase):
    # The provider UUID is the plugin's own stable identifier; the local id names
    # this test within it. Renaming either breaks recipes that reference the test.
    def get_name(self):
        return "2f1c9a80-7b4e-4c2d-9f6a-3e5d1b8c7a40/flow_ratio_cube"

    def get_label(self):
        return "Flow Ratio Cube (example)"

    def get_defaults(self):
        return {"flow_ratio": _DEFAULT_FLOW_RATIO}

    def validate(self, parameters, context):
        try:
            _flow_ratio_from(parameters)
        except ValueError as error:
            return {"ok": False, "errors": [str(error)], "warnings": []}
        return {"ok": True, "errors": [], "warnings": []}

    def prepare(self, parameters, context):
        # The host calls validate() first; re-read here so a direct caller cannot
        # make prepare() emit a plan outside the same flow-ratio bounds.
        flow_ratio = _flow_ratio_from(parameters)
        return {"objects": [_cube_object(flow_ratio)]}


@orca.plugin
class FlowRatioCubePackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(FlowRatioCube)
