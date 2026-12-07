#!/usr/bin/env python3
"""Checks construct_curve_3d, and the sweep a curve carries, against the closed forms the entry writes out.
Its design is the test_cad_curve_sweep entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_curve_sweep.py

Every part makes its own project and design, and O is the design's modeling_origin, (125, 125, 0). The curve's points
are written from O, as every position a reply gives is read back through it. The path
is the straight 30 from O up, so the tube the circle of radius 2 sweeps along it is a closed form, pi 4 30, held to
1e-2 on its volume and to 1e-2 on the corners of its bounding box (the display mesh). A second path turns a corner, and its tube
is held to its volume within 5% and to reaching the curve's end. `smooth` and `closed` are left alone. The file check saves its part to curve.3mf in a temporary folder; the last design is left
unsaved. Exits 0 when every check passes.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

# The tolerances the entry decides by: volumes to 1e-2, and the lengths of a bounding box to 1e-3.
VOL_T = 0.01
MESH_T = 1e-2   # the bbox is of the display mesh, whose circle is tessellated
LEN_T = 1e-3


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def at(origin, point):
    """A point a reply gives in world coordinates, written from O, the design's modeling_origin."""
    return [p - o for p, o in zip(point, origin)]


def undo(client, **args):
    """One step back in the design history."""
    return client.call_command("undo", history="design", **args)


def redo(client):
    """One step forward in the design history."""
    return client.call_command("redo", history="design")


def state(client):
    """The design as the entry's "State": the feature types, the body count, the undo_depth and the redo_depth, and with
    a body its volume. volume is None when the design holds no body."""
    scene = cad(client, "design_describe")
    out = {"types": [f["type"] for f in scene["features"]], "bodies": len(scene["bodies"]),
           "undo_depth": scene["undo_depth"], "redo_depth": scene["redo_depth"], "volume": None}
    if out["bodies"]:
        out["volume"] = cad(client, "body_mass_properties", body=0)["volume"]
    return out


def unchanged(test, label, before, after):
    """Checks that a call left the design as it was: the same features, the same body count, the same undo_depth and the
    same redo_depth, and the same body volume."""
    test.equal(f"{label}: the feature types are as they were", after["types"], before["types"])
    test.equal(f"{label}: the body count is as it was", after["bodies"], before["bodies"])
    test.equal(f"{label}: the undo_depth is as it was", after["undo_depth"], before["undo_depth"])
    test.equal(f"{label}: the redo_depth is as it was", after["redo_depth"], before["redo_depth"])
    if before["volume"] is None:
        test.equal(f"{label}: the design holds no body, and still holds none", after["volume"], None)
        return
    test.near(f"{label}: the volume is as it was", after["volume"], before["volume"], VOL_T)


def design_start(client):
    """A part of its own, as every one of the entry's is: a new project and then a new design. Returns O, the new
    design's modeling_origin."""
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)
    return cad(client, "design_describe")["modeling_origin"]


def straight_curve(client, origin):
    """The entry's curve and nothing else: the straight 30 from O up, written from O. Returns the curve's feature
    index, which solid_sweep takes as path."""
    points = [[0, 0, 0], [0, 0, 30]]
    return cad(client, "construct_curve_3d", points=points)["feature_index"]


def circle_sketch(client, plane, center, radius):
    """A finished sketch on `plane` holding the circle of `radius` about `center` in the plane's own coordinates; its
    index, as sketch_finish replies with it."""
    cad(client, "sketch_create", plane=plane)
    cad(client, "sketch_draw", entities=[{"type": "circle_center", "center": list(center), "radius": radius}])
    return cad(client, "sketch_finish")["sketch_index"]


def tube(client, path):
    """The sweep the entry makes: the circle of radius 2 on XY about the sketch's (0, 0) swept along the curve `path`.
    Returns the reply solid_sweep gives."""
    return cad(client, "solid_sweep", sketch=circle_sketch(client, "XY", (0, 0), 2), path=path)


def bbox(client, body=0):
    """A body's bounding box in world coordinates as design_describe gives it: its lower and its upper corner."""
    got = cad(client, "design_describe")["bodies"][body]["bbox"]
    return got["min"], got["max"]


def scenario_straight(client, test):
    """The straight curve on its own, and the circle of radius 2 swept along it."""
    origin = design_start(client)
    test.near("the new design's modeling_origin", origin, [125, 125, 0], LEN_T)

    path = straight_curve(client, origin)
    after = state(client)
    test.equal("the curve leaves the design one feature", len(after["types"]), 1)
    test.equal("the curve leaves no body", after["bodies"], 0)
    test.equal("the curve is one step to undo", after["undo_depth"], 1)
    test.equal("the curve leaves nothing to redo", after["redo_depth"], 0)

    reply = tube(client, path)
    test.equal("the sweep makes a body of its own", reply["operation"], "new_body")
    test.equal("the sweep leaves one body", reply["bodies"], 1)

    after = state(client)
    test.equal("the sweep leaves the design one body", after["bodies"], 1)
    test.near("the tube's volume", after["volume"], 376.9911, VOL_T)
    lo, hi = bbox(client)
    test.near("the tube's lower corner is 2 below and 2 back of O, at z 0", at(origin, lo), [-2, -2, 0], MESH_T)
    test.near("the tube's upper corner is 2 above and 2 forward of O, at z 30", at(origin, hi), [2, 2, 30], MESH_T)


def scenario_bent(client, test):
    """A curve that turns 45 degrees: the tube has to arrive at its end, which no extrude of the circle reaches."""
    origin = design_start(client)
    path = cad(client, "construct_curve_3d", points=[[0, 0, 0], [0, 0, 30], [20, 0, 50]])["feature_index"]
    test.equal("the sweep along the bent curve leaves one body", tube(client, path)["bodies"], 1)
    test.near("the bent tube's volume, both legs", state(client)["volume"], 732.4, 0.05 * 732.4)
    lo, hi = bbox(client)
    hi = at(origin, hi)
    test.equal("the bent tube reaches the curve's end in x and z", (hi[0] >= 20, hi[2] >= 50), (True, True))
    test.near("and starts at z 0", at(origin, lo)[2], 0, MESH_T)


def scenario_undo(client, test):
    """The three steps the design takes back and the three it puts on again."""
    origin = design_start(client)
    path = straight_curve(client, origin)
    tube(client, path)

    undo(client)
    after = state(client)
    test.equal("the first undo takes the sweep away", after["bodies"], 0)
    test.equal("the first undo leaves the curve and the sketch", len(after["types"]), 2)
    test.equal("the first undo leaves two steps to undo", after["undo_depth"], 2)

    undo(client)
    after = state(client)
    test.equal("the second undo takes the sketch away", len(after["types"]), 1)
    test.equal("the second undo leaves one step to undo", after["undo_depth"], 1)

    undo(client, discard_changes=True)  # the third in a row
    after = state(client)
    test.equal("the third undo takes the curve away", after["types"], [])
    test.equal("the third undo leaves nothing to undo", after["undo_depth"], 0)

    redo(client)
    redo(client)
    redo(client)
    after = state(client)
    test.equal("the three redos bring the tube back", after["bodies"], 1)
    test.near("the three redos bring its volume back", after["volume"], 376.9911, VOL_T)


def scenario_file(client, test):
    """The part saved to curve.3mf and read back out of it: the same features and the same tube."""
    origin = design_start(client)
    tube(client, straight_curve(client, origin))
    before = state(client)
    test.near("the tube before the file", before["volume"], 376.9911, VOL_T)

    path = os.path.join(tempfile.mkdtemp(prefix="orca-mcp-curve-"), "curve.3mf")
    client.call("project_save", path=path, overwrite=True)
    client.call("project_new", discard_changes=True)
    client.call("project_open", path=path, discard_changes=True)

    after = state(client)
    test.equal("the file holds the same features", after["types"], before["types"])
    test.equal("the file holds the same body count", after["bodies"], before["bodies"])
    test.near("the file holds the same volume", after["volume"], 376.9911, VOL_T)


def scenario_refused(client, test):
    """The three curves the entry refuses, each of which leaves the new design as it was."""
    design_start(client)
    before = state(client)
    test.refused("a curve of one point is refused as an invalid argument",
                 lambda: cad(client, "construct_curve_3d", points=[[125, 125, 0]]), code="invalid_argument")
    unchanged(test, "the refused curve of one point", before, state(client))
    test.refused("a curve of two equal points is refused as an invalid argument",
                 lambda: cad(client, "construct_curve_3d", points=[[125, 125, 0], [125, 125, 0]]),
                 code="invalid_argument", words="at least two distinct points")
    unchanged(test, "the refused curve of two equal points", before, state(client))
    test.refused("a curve of points of two numbers is refused as an invalid argument",
                 lambda: cad(client, "construct_curve_3d", points=[[125, 125], [155, 125]]),
                 code="invalid_argument", words="[x, y, z]")
    unchanged(test, "the refused curve of two numbers", before, state(client))


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    # scenario() runs its scenario with no argument, so each one's client and Checks are bound here.
    test.scenario("the straight curve and the tube swept along it", lambda: scenario_straight(client, test))
    test.scenario("a bent curve carries the tube to its end", lambda: scenario_bent(client, test))
    test.scenario("the three steps back and the three redos", lambda: scenario_undo(client, test))
    test.scenario("the part read back out of curve.3mf", lambda: scenario_file(client, test))
    test.scenario("the curve's three refusals", lambda: scenario_refused(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
