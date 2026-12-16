#!/usr/bin/env python3
"""Checks that a feature is changed in place and that what repeats it is said: feature_edit on the dimension of a drawn
sketch, its reply's recomputed, restored and body_changes, the recreate warning of the create commands and the wipe
guard of feature_delete and design_new. Its design is the test_cad_edit_in_place entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_edit_in_place.py

The part is a 40 x 20 x 10 plate (features 0 and 1) with a hole of diameter D at (20, 10) cut from a circle sketch
dimensioned by a diameter (2, 3) and its four upright edges rounded by 2 (4). Its volume is
40 * 20 * 10 - 10 * pi * D^2 / 4 - 4 * 10 * 2^2 * (1 - pi / 4), which the checks use as the closed form. Exits 0 when
every check passes.
"""

import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

# The tolerance the entry decides by: volumes to 1e-6 of their value.
REL = 1e-6
FILLET = 2.0


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def closed_form(d):
    """The volume of the part with a hole of diameter `d`."""
    return 40 * 20 * 10 - 10 * math.pi * d * d / 4 - 4 * 10 * FILLET ** 2 * (1 - math.pi / 4)


def plate_corners(edges):
    """The ids of the plate's four upright corner edges among the upright lines of its body: those at the extremes of x
    and y, which the hole's seam, inside the plate, is not. The body stands at the modeling origin, so the extremes are
    read, not assumed to be 0 and 40."""
    xs = [e["p0"][0] for e in edges]
    ys = [e["p0"][1] for e in edges]
    return [e["id"] for e in edges if e["p0"][0] in (min(xs), max(xs)) and e["p0"][1] in (min(ys), max(ys))]


def part(client, hole=6.0):
    """The five-feature part: a new design, the plate, the circle sketch with its diameter, the cut and the fillet.
    Returns the index of the circle's diameter among the sketch's constraints."""
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="rectangle_2_point", p0=[0, 0], p1=[40, 20])
    plate = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=plate, distance=10)
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="circle_center", center=[20, 10], radius=hole / 2)
    cad(client, "sketch_dimension", type="diameter", entities=[0], value=hole)
    circle = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=circle, distance=10, operation="cut", body=0)
    edges = cad(client, "body_describe", body=0, edge_kinds=["line"], direction=[0, 0, 1])
    corners = plate_corners(edges["edges"])
    cad(client, "solid_fillet", edges=corners, radius=FILLET, body=0, generation=edges["generation"])
    items = cad(client, "sketch_list_constraints", sketch=circle)["items"]
    return next(i for i, item in enumerate(items) if item["type"] == "diameter")


def volume(client):
    return cad(client, "body_mass_properties", body=0)["volume"]


def state(client):
    """The feature types, the undo_depth and the redo_depth, as a call must leave them."""
    scene = cad(client, "design_describe")
    return {"types": [f["type"] for f in scene["features"]], "undo": scene["undo_depth"], "redo": scene["redo_depth"]}


def scenario_edit(client, test):
    dim = part(client)
    before = state(client)
    test.equal("the part has five features", len(before["types"]), 5)
    test.near("the part holds the closed form of a hole of 6", volume(client), closed_form(6), closed_form(6) * REL)

    listed = cad(client, "design_describe")["features"]
    test.equal("design_describe shows the circle sketch's editable field", listed[2].get("editable"), [f"dim:{dim}"])
    test.check("design_describe shows no editable field for the plate's sketch", "editable" not in listed[0], listed[0])
    card = cad(client, "feature_describe", feature=2)
    test.equal("the circle sketch's card lists the diameter as its editable field", card["editable"], [f"dim:{dim}"])
    test.equal("the card shows the diameter", card["params"][f"dim:{dim}"], 6)

    reply = cad(client, "feature_edit", feature=2, fields={f"dim:{dim}": 8})
    test.equal("the reply names the change", reply["changed"], {f"dim:{dim}": [6, 8]})
    test.check("the reply counts the features it recomputed and restored",
               reply["recomputed"] >= 1 and reply["restored"] >= 1, reply)
    test.equal("the reply gives one body change", [c["body"] for c in reply["body_changes"]], [0])
    test.near("the reply's volumes are the closed forms", reply["body_changes"][0]["volume"],
              [closed_form(6), closed_form(8)], closed_form(6) * REL)
    after = state(client)
    test.equal("the edit recreated nothing: the same five features", after["types"], before["types"])
    test.equal("the edit is one undo step", after["undo"], before["undo"] + 1)
    test.near("the part holds the closed form of a hole of 8", volume(client), closed_form(8), closed_form(8) * REL)

    client.call_command("undo", history="design")
    test.near("undo gives the hole of 6 back", volume(client), closed_form(6), closed_form(6) * REL)

    # a name from sketch_name_dimension reaches the same dimension
    cad(client, "sketch_name_dimension", sketch=2, index=dim, name="hole_d")
    cad(client, "feature_edit", feature=2, fields={"dim:hole_d": 10})
    test.near("dim:hole_d of 10 gives the closed form of a hole of 10", volume(client), closed_form(10), closed_form(10) * REL)


def scenario_edit_refused(client, test):
    dim = part(client)
    before, vol = state(client), volume(client)

    def unchanged(label):
        test.equal(f"{label}: the features and the undo steps are as they were", state(client), before)
        test.near(f"{label}: the volume is as it was", volume(client), vol, vol * REL)

    test.refused("a diameter of 0 is refused",
                 lambda: cad(client, "feature_edit", feature=2, fields={f"dim:{dim}": 0}),
                 code="invalid_argument", words="must be between")
    unchanged("the diameter of 0")
    test.refused("a dimension the sketch has not is refused",
                 lambda: cad(client, "feature_edit", feature=2, fields={"dim:9": 8}),
                 code="invalid_argument", words="is not an editable field")
    unchanged("dim:9")
    test.refused("the plate's sketch has no dimension, so no field",
                 lambda: cad(client, "feature_edit", feature=0, fields={"dim:0": 8}),
                 code="invalid_argument", words="no field feature_edit can change")
    unchanged("the plate's sketch")
    # bound to a variable the dimension is changed through the variable
    cad(client, "design_set_variable", name="hole_d", expr="6")
    cad(client, "feature_set_expression", feature=2, field=f"dim:{dim}", expr="hole_d")
    bound = state(client)
    test.refused("a dimension a variable drives is refused",
                 lambda: cad(client, "feature_edit", feature=2, fields={f"dim:{dim}": 8}),
                 code="invalid_argument", words="driven by the expression 'hole_d'")
    test.equal("the bound dimension's refusal changes nothing", state(client), bound)
    reply = cad(client, "design_set_variable", name="hole_d", expr="8")
    test.near("the variable's reply gives the volumes of the closed form", reply["body_changes"][0]["volume"],
              [closed_form(6), closed_form(8)], closed_form(6) * REL)
    test.check("the variable's reply counts what it recomputed", reply["recomputed"] >= 1, reply)
    test.near("the variable of 8 gives the closed form of a hole of 8", volume(client), closed_form(8), closed_form(8) * REL)


def scenario_recreate(client, test):
    part(client)
    before = state(client)
    # a second hole where the sketch's hole is: the same plane and centre, another diameter
    first = cad(client, "solid_hole", diameter=5, x=10, y=10, through=True, plane="XY")
    test.check("the first hole at (10, 10) warns of nothing", "warnings" not in first, first)
    again = cad(client, "solid_hole", diameter=8, x=10, y=10, through=True, plane="XY")
    warnings = again.get("warnings", [])
    test.equal("a hole at the same place warns once", len(warnings), 1)
    if warnings:
        test.equal("the warning says recreate", warnings[0]["code"], "recreate")
        test.equal("the warning names the hole it repeats", warnings[0]["of_feature"], first["hole_index"])
        test.check("the warning says which command changes it", "feature_edit" in warnings[0]["use"], warnings[0])
    other = cad(client, "solid_hole", diameter=5, x=30, y=10, through=True, plane="XY")
    test.check("a hole at another centre warns of nothing", "warnings" not in other, other)
    after = state(client)
    test.equal("a warning refuses nothing: three features were made", len(after["types"]), len(before["types"]) + 3)

    # a circle sketch drawn again about the sketch's centre
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="circle_center", center=[20, 10], radius=2)
    drawn = cad(client, "sketch_finish")
    test.equal("a circle sketch about the hole sketch's centre warns of it",
               [w["of_feature"] for w in drawn.get("warnings", [])], [2])
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="circle_center", center=[5, 5], radius=2)
    apart = cad(client, "sketch_finish")
    test.check("a circle sketch elsewhere warns of nothing", "warnings" not in apart, apart)


def scenario_wipe(client, test):
    part(client)
    cad(client, "design_new", discard_changes=True)
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="rectangle_2_point", p0=[0, 0], p1=[10, 10])
    sketch = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=sketch, distance=5)
    cad(client, "solid_extrude", sketch=sketch, distance=8, operation="join", body=0)
    before, vol = state(client), volume(client)
    test.equal("three features: a sketch and two extrudes", len(before["types"]), 3)

    text = test.refused("deleting the sketch, which takes all three, is refused",
                        lambda: cad(client, "feature_delete", feature=sketch),
                        code="invalid_argument", words="to change a value use feature_edit")
    test.check("the refusal says how to go on", text is not None and "discard_changes" in text, text)
    test.equal("the refused delete changes nothing", state(client), before)
    test.near("the refused delete leaves the volume", volume(client), vol, vol * REL)
    test.refused("design_new on a design is refused with the same rule",
                 lambda: cad(client, "design_new"), code="invalid_argument", words="use feature_edit")
    test.equal("the refused design_new changes nothing", state(client), before)
    one = cad(client, "feature_delete", feature=2)
    test.equal("deleting one extrude of three is an ordinary delete", one["removed"], 1)
    gone = cad(client, "feature_delete", feature=sketch, discard_changes=True)
    test.equal("with discard_changes the sketch goes with what is built on it", gone["removed"], 2)


def scenario_undo_row(client, test):
    def undo():
        return client.call_command("undo", history="design")["result"]

    def redo():
        return client.call_command("redo", history="design")

    def said(reply):
        return [w["code"] for w in reply.get("warnings", [])]

    part(client)
    full = state(client)
    test.equal("the first undo says nothing", said(undo()), [])
    test.equal("the second undo says nothing", said(undo()), [])
    left = state(client)
    test.equal("two undos in a row go through", left["undo"], full["undo"] - 2)
    third = undo()
    test.equal("the third undo in a row warns once", said(third), ["undo_row"])
    if third.get("warnings"):
        warning = third["warnings"][0]
        test.equal("the warning counts the undos", warning["steps"], 3)
        test.check("the warning says how to go on", "feature_edit" in warning["use"] and "redo 3 times" in warning["use"], warning)
    test.equal("the third undo is not refused: it runs", state(client)["undo"], full["undo"] - 3)
    test.equal("the fourth says so again", said(undo()), ["undo_row"])
    test.equal("and runs", state(client)["undo"], full["undo"] - 4)
    for _ in range(4):
        redo()
    test.equal("four redos give the part back", state(client), full)

    test.equal("after the redos the count starts again", said(undo()), [])
    undo()
    test.equal("after the redos two undos go through again", state(client)["undo"], full["undo"] - 2)
    cad(client, "solid_hole", diameter=2, x=5, y=5, through=True, plane="XY")
    before = state(client)["undo"]
    test.equal("after a new change the first undo says nothing", said(undo()), [])
    test.equal("after a new change the second undo says nothing", said(undo()), [])
    test.equal("after a new change two undos go through again", state(client)["undo"], before - 2)
    redo()
    redo()

    undo()
    undo()
    before = state(client)["undo"]
    client.call("view_set", tab="design")
    client.call("keyboard_press", keys="Ctrl+Z", target=cad_gui.CANVAS)
    test.equal("the user's own Ctrl+Z undoes one step", state(client)["undo"], before - 1)
    test.equal("after the user's own undo the count starts again", said(undo()), [])
    test.equal("and the undo ran", state(client)["undo"], before - 2)

    cad(client, "design_new", discard_changes=True)
    for turn in range(3):
        test.refused(f"with nothing to undo, call {turn + 1} says so", undo, code="precondition", words="Nothing to undo")


def scenario_box_again(client, test):
    """'make the box 30 wide' twice: the second joins the first, from a sketch of its own, and says so."""
    cad(client, "design_new", discard_changes=True)
    first = cad(client, "solid_extrude", width=30, height=20, distance=10)
    test.check("the first box warns of nothing", "warnings" not in first, first)
    again = cad(client, "solid_extrude", width=30, height=20, distance=10)
    warnings = again.get("warnings", [])
    test.equal("the same box made again warns once", [w["code"] for w in warnings], ["recreate"])
    if warnings:
        test.equal("the warning names the extrude it repeats", warnings[0]["of_feature"], first["extrude_index"])


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    test.scenario("a hole's diameter edited in place", lambda: scenario_edit(client, test))
    test.scenario("the edits that are refused", lambda: scenario_edit_refused(client, test))
    test.scenario("a create that repeats a feature warns", lambda: scenario_recreate(client, test))
    test.scenario("a delete that wipes the design needs discard_changes", lambda: scenario_wipe(client, test))
    test.scenario("the third undo in a row warns, and runs", lambda: scenario_undo_row(client, test))
    test.scenario("a box made again in one call warns", lambda: scenario_box_again(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
