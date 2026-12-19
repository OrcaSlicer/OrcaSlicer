#!/usr/bin/env python3
"""Checks the notes of body_print_check, and design_show_print_check, in the running app.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_print_notes.py

One part, a 20 mm cube with a bore of radius 4 through it, built standing and then laid on its side with body_place:
the standing bore raises no note, the lying one asks for a teardrop, on the bore of the part where it now is. Then the
view command pins the notes on the body and closes them, and none of it moves the design. What the pins look like is not
checked here. The last design is left unsaved. Exits 0 when every
check passes.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def kinds(reply):
    return [note["kind"] for note in reply["notes"]]


def bored_cube(client):
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)
    cad(client, "solid_extrude", width=20, height=20, distance=20)
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", entities=[{"type": "circle_center", "center": [0, 0], "radius": 4}])
    cad(client, "solid_extrude", sketch=cad(client, "sketch_finish")["sketch_index"], distance=20, operation="cut")


def scenario(client, test):
    bored_cube(client)
    standing = cad(client, "body_print_check")
    test.equal("the standing bore raises no teardrop note", "horizontal_hole" in kinds(standing), False)

    cad(client, "body_place", body=0, rotate={"axis": "x", "angle": 90})
    before = cad(client, "design_describe")
    lying = cad(client, "body_print_check")
    holes = [note for note in lying["notes"] if note["kind"] == "horizontal_hole"]
    test.equal("the lying bore raises one teardrop note", len(holes), 1)
    test.equal("and it is a warning", holes[0]["severity"], "warning")

    test.equal("show pins the notes and says so", cad(client, "design_show_print_check", body=0)["shown"], True)
    test.equal("show false closes it", cad(client, "design_show_print_check", show=False)["shown"], False)
    test.refused("a show that is no boolean is refused", lambda: cad(client, "design_show_print_check", show="yes"),
                 code="invalid_argument")
    test.refused("a body that is not there is refused", lambda: cad(client, "design_show_print_check", body=7),
                 code="precondition")

    after = cad(client, "design_describe")
    test.equal("the features are as they were", [f["type"] for f in after["features"]],
               [f["type"] for f in before["features"]])
    test.equal("the undo depth is as it was", after["undo_depth"], before["undo_depth"])


def main():
    client, _ = orca_mcp.session_client()
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    test.scenario("a lying bore, its note, shown and closed", lambda: scenario(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
