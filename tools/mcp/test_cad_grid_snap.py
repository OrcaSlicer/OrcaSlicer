#!/usr/bin/env python3
"""Checks sketch_set_grid_snap, the sketch's snap to grid. Its design is the test_cad_grid_snap entry of
tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_grid_snap.py

With the snap on at 5 mm, a Point click off the grid lands on the nearest grid point; with it off, a click lands where
it was made (to the click's pixel). The clicks go through the real canvas, as test_cad_sketching's do. The replies and
the refusals are checked on the way. Exits 0 when every check passes.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import checks  # noqa: E402
import orca_mcp  # noqa: E402
from cad_gui import CadGui, near  # noqa: E402

gui = None  # the CadGui main() starts


def points():
    # not the origin reference a person's sketch holds, a construction point at (0, 0)
    return [x["p"] for x in gui.sketch()["entities"] if x["type"] == "point" and not x.get("construction")]


def rung_snap():
    reply = gui.cad("sketch_set_grid_snap", enabled=False)
    gui.check("the snap starts off", reply["grid_snap"] is False, reply)
    gui.enter_sketch("p")

    reply = gui.cad("sketch_set_grid_snap", enabled=True, step=5)
    gui.check("on at 5: the reply says so", reply["grid_snap"] is True and reply["step"] == 5 and reply["changed"] is True, reply)
    reply = gui.cad("sketch_set_grid_snap", enabled=True, step=5)
    gui.check("the same call again changes nothing", reply["changed"] is False, reply)

    gui.click_mm(12.2, 7.9)
    gui.click_mm(31.1, 18.6)
    got = points()
    gui.check("a click off the grid lands on it (10, 10) and (30, 20)",
              len(got) == 2 and near(got[0][0], 10, 1e-6) and near(got[0][1], 10, 1e-6)
              and near(got[1][0], 30, 1e-6) and near(got[1][1], 20, 1e-6), f"points {got}")

    reply = gui.cad("sketch_set_grid_snap", enabled=False)
    gui.check("off with no step keeps the step 5", reply["grid_snap"] is False and reply["step"] == 5, reply)
    gui.click_mm(-17.3, -12.4)
    got = points()
    gui.check("with the snap off a click lands where it was made (0.6 mm), off the grid",
              len(got) == 3 and near(got[2][0], -17.3, 0.6) and near(got[2][1], -12.4, 0.6)
              and not (near(got[2][0] % 5, 0, 1e-6) and near(got[2][1] % 5, 0, 1e-6)), f"points {got}")
    gui.cancel()


def rung_refused():
    before = gui.cad("sketch_set_grid_snap", enabled=True, step=2)
    test = checks.Checks()
    for name, args, words in [
            # silent: a call with no argument at all opens the menu item, which is the sketch's, not an argument check
            ("no enabled", {"silent": True}, "needs 'enabled'"),
            ("enabled given as text", {"enabled": "yes"}, "needs 'enabled'"),
            ("a step of 0", {"enabled": True, "step": 0}, "step"),
            ("a negative step", {"enabled": True, "step": -1}, "step")]:
        test.refused(f"{name} is refused as an invalid argument", lambda a=args: gui.cad("sketch_set_grid_snap", **a),
                     code="invalid_argument")
    after = gui.cad("sketch_set_grid_snap", enabled=True, step=2)
    gui.check("the refusals left the snap and its step as they were", after["changed"] is False and after["step"] == before["step"], after)
    gui.failures += len(test.failed)
    gui.cad("sketch_set_grid_snap", enabled=False)


RUNGS = {"snap": rung_snap, "refused": rung_refused}


def main():
    global gui
    gui = CadGui(orca_mcp.session_client()[0])
    gui.start()
    return gui.run(RUNGS, sys.argv[1:] or list(RUNGS))


if __name__ == "__main__":
    sys.exit(main())
