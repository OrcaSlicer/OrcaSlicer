#!/usr/bin/env python3
"""Checks sketch_split, a Split click in the open sketch. Its design is the test_cad_sketch_split entry of
tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_sketch_split.py

One sketch on XY holds a line from (-10, 0) to (10, 0), held horizontal, and an arc about (0, 30) of radius 5 from 0 to
180 degrees. A Split on the line and one on the arc cut them in two; the halves share the cut and the line's halves
are both horizontal. Refused picks leave the sketch as it was. Points are held to 1e-6. Exits 0 when every check passes.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

TOL = 1e-6


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def design_start(client):
    """A part of its own: a new project and then a new design."""
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)


def fixture(client):
    """The entry's sketch: the horizontal line and the arc."""
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", entities=[
        {"type": "line", "p0": [-10, 0], "p1": [10, 0]},
        {"type": "arc_center", "center": [0, 30], "radius": 5, "start_angle_deg": 0, "end_angle_deg": 180}])
    cad(client, "sketch_constrain", type="horizontal", entities=[0])


def entities(client):
    return cad(client, "sketch_describe")["entities"]


def state(client):
    """The open sketch as the refusals must leave it: its entities' ends and the number of constraints."""
    ents = entities(client)
    cons = cad(client, "sketch_list_constraints")
    return [(e["type"], e.get("p0"), e.get("p1")) for e in ents], cons["items"]


def scenario_split(client, test):
    design_start(client)
    fixture(client)

    h0 = sum(1 for c in cad(client, "sketch_list_constraints")["items"] if c["type"] == "horizontal")
    test.check("the line holds a horizontal relation to start with", h0 >= 1, h0)
    reply = cad(client, "sketch_split", at=[4, 0])
    test.equal("the line is entity 0", reply["entity"], 0)
    test.equal("the second half is the third entity", reply["second"], 2)
    test.equal("the reply gives both halves", len(reply["geometry"]), 2)
    ents = entities(client)
    test.equal("the sketch holds three entities", len(ents), 3)
    test.near("the first half starts where the line did", ents[0]["p0"][0], -10, TOL)
    test.near("the first half ends at the cut", ents[0]["p1"][0], 4, TOL)
    test.near("the second half starts at the cut", ents[2]["p0"][0], 4, TOL)
    test.near("the second half ends where the line did", ents[2]["p1"][0], 10, TOL)
    cons = cad(client, "sketch_list_constraints")["items"]
    test.check("the halves share the cut, as one coincident constraint",
               sum(1 for c in cons if c["type"] == "coincident") >= 1, str(cons))
    test.equal("each half keeps the direction", sum(1 for c in cons if c["type"] == "horizontal"), 2 * h0)

    reply = cad(client, "sketch_split", at=[0, 35])
    test.equal("the arc is entity 1", reply["entity"], 1)
    ents = entities(client)
    second = reply["second"]
    test.near("the arc's first half ends at the cut, x", ents[1]["p1"][0], 0, TOL)
    test.near("the arc's first half ends at the cut, y", ents[1]["p1"][1], 35, TOL)
    test.near("the arc's second half starts at the cut, y", ents[second]["p0"][1], 35, TOL)
    cad(client, "sketch_finish")   # a sketch left open would put a Discard question in front of the next design_new


def scenario_refused(client, test):
    design_start(client)
    test.refused("with no sketch open the call is refused as a precondition",
                 lambda: cad(client, "sketch_split", at=[4, 0]), code="precondition")
    fixture(client)
    before = state(client)
    for name, args, code, words in [
            ("a point away from every entity", {"at": [100, 100]}, "invalid_argument", "no sketch entity within"),
            ("a point at an end of the line", {"at": [-10, 0]}, "invalid_argument", "at an end of"),
            ("a tolerance of 0", {"at": [1, 0], "tolerance": 0}, "invalid_argument", "tolerance must be > 0"),
            ("an at that is not [x, y]", {"at": 1}, "invalid_argument", "at must be [x, y]")]:
        test.refused(f"{name} is refused", lambda a=args: cad(client, "sketch_split", **a), code=code, words=words)
        test.equal(f"{name} leaves the sketch as it was", state(client), before)


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    test.scenario("a line and an arc split", lambda: scenario_split(client, test))
    test.scenario("the refused picks", lambda: scenario_refused(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
