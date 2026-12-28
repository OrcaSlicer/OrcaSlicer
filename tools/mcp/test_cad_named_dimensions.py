#!/usr/bin/env python3
"""Checks sketch_name_dimension, and the name and the bound expression a dimension carries, against the geometry they
drive. Its design is the test_cad_named_dimensions entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_named_dimensions.py

Every part makes its own project and design and starts from the same committed XY sketch: the 20 x 10 rectangle at the
sketch's (0, 0), the 20 distance on its first line and the 5 extrusion of it. I is the index the distance item takes in
sketch_list_constraints {sketch: 0}, so it is the index sketch_name_dimension names, the number of the dim:<index>
field feature_set_expression binds, and the index the dim:<name> field stands for. Naming a dimension and binding it to
a variable or to a number are shown to drive the geometry by the extrusion's volume, to 1e-3, while the name and the
bound expr are read back through sketch_list_constraints. The file check saves its part to dims.3mf in a temporary
folder; the last design is left unsaved. Angle, radius and diameter dimensions, and the naming of a dimension of the
open sketch, are left alone. Exits 0 when every check passes.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

# The tolerance the entry decides by: the volumes to 1e-3.
VOL_T = 1e-3

# The constraint types sketch_dimension adds, so that any other type a sketch lists is not a dimension.
DIMENSIONS = ("distance", "distance_x", "distance_y", "angle", "radius", "diameter")


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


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
    """A part of its own, as every one of the entry's is: a new project and then a new design."""
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)


def rectangle(client):
    """The 20 x 10 rectangle at the sketch's (0, 0), drawn by its two opposite corners."""
    return cad(client, "sketch_draw", type="rectangle_2_point", p0=[0, 0], p1=[20, 10])


def part(client, second=False):
    """The part every scenario of the entry starts from: a new design holding the committed XY sketch of the 20 x 10
    rectangle at the sketch's (0, 0), its 20 distance on the first line and the 5 extrusion of it. Returns the sketch's
    feature index, 0, which sketch_name_dimension and feature_set_expression both take."""
    design_start(client)
    cad(client, "sketch_create", plane="XY")
    rectangle(client)
    cad(client, "sketch_dimension", type="distance",
        refs=[{"entity": 0, "role": "p0"}, {"entity": 0, "role": "p1"}], value=20)
    if second:   # a 10 on the second line, for the refusal of a name already taken
        cad(client, "sketch_dimension", type="distance",
            refs=[{"entity": 1, "role": "p0"}, {"entity": 1, "role": "p1"}], value=10)
    sketch = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=sketch, distance=5)
    return sketch


def listed(client, sketch):
    """What sketch_list_constraints {sketch} lists: its items, each paired with the index it takes there, which is the
    index sketch_name_dimension names and the entry's I is."""
    return list(enumerate(cad(client, "sketch_list_constraints", sketch=sketch)["items"]))


def index_of(client, sketch, kind):
    """The index the first constraint of `kind` takes in sketch_list_constraints {sketch}: the entry's I, the sketch's
    distance of 20 on its first line."""
    return next(i for i, item in listed(client, sketch) if item["type"] == kind)


def plain_index(client, sketch):
    """An index of a constraint of the rectangle the sketch lists that is not a dimension, or None when it lists none;
    the entry refuses to name it."""
    for i, item in listed(client, sketch):
        if item["type"] not in DIMENSIONS:
            return i
    return None


def item_of(client, sketch, index):
    """The constraint sketch_list_constraints {sketch} lists at `index`, whose name, expr and value the entry reads
    back."""
    return listed(client, sketch)[index][1]


def scenario_name(client, test):
    """The distance of 20 named "width", read back by sketch_list_constraints, and the one step the naming takes."""
    sketch = part(client)
    index = index_of(client, sketch, "distance")
    before = state(client)
    test.near("the part before the naming is the 20 x 10 x 5 of 1000", before["volume"], 1000, VOL_T)

    reply = cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="width")
    test.equal("the naming replies the sketch it named on", reply["sketch"], sketch)
    test.equal("the naming replies the index it named", reply["index"], index)
    test.equal("the naming replies the name", reply["name"], "width")

    item = item_of(client, sketch, index)
    test.equal("the listed dimension carries the name", item["name"], "width")
    test.equal("the listed dimension carries no expression yet", item.get("expr", ""), "")

    after = state(client)
    test.equal("the naming leaves the feature types as they were", after["types"], before["types"])
    test.equal("the naming leaves the body count as it was", after["bodies"], before["bodies"])
    test.near("the named part is still the 20 x 10 x 5 of 1000", after["volume"], 1000, VOL_T)
    test.equal("the naming is one step to undo", after["undo_depth"], before["undo_depth"] + 1)


def scenario_binding(client, test):
    """The dimension bound to the variable w and then bound to a number, each of which moves the rectangle by volume."""
    sketch = part(client)
    index = index_of(client, sketch, "distance")
    cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="width")

    cad(client, "design_set_variable", name="w", expr="30")
    cad(client, "feature_set_expression", feature=sketch, field="dim:width", expr="w")
    item = item_of(client, sketch, index)
    test.near("the dimension bound to w takes w's 30", item["value"], 30, VOL_T)
    test.equal("the listed dimension carries the expression", item.get("expr", ""), "w")
    test.near("w of 30 puts the rectangle at 30 x 10 and the volume at 1500", state(client)["volume"], 1500, VOL_T)

    cad(client, "design_set_variable", name="w", expr="40")
    test.near("w of 40 puts the rectangle at 40 x 10 and the volume at 2000", state(client)["volume"], 2000, VOL_T)

    cad(client, "feature_set_expression", feature=sketch, field=f"dim:{index}", expr="25")
    test.near("dim:{index} bound to 25 puts the rectangle at 25 x 10 and the volume at 1250",
              state(client)["volume"], 1250, VOL_T)


def scenario_unnamed(client, test):
    """The empty name off the bound dimension, which leaves the expression and the geometry alone."""
    sketch = part(client)
    index = index_of(client, sketch, "distance")
    cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="width")
    cad(client, "feature_set_expression", feature=sketch, field=f"dim:{index}", expr="25")
    before = state(client)
    test.near("the part before the empty name is the 25 x 10 x 5 of 1250", before["volume"], 1250, VOL_T)

    reply = cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="")
    test.equal("the empty name replies the sketch it named on", reply["sketch"], sketch)
    test.equal("the empty name replies the index it named", reply["index"], index)
    test.equal("the empty name replies no name", reply["name"], "")

    test.equal("the listed dimension carries no name", item_of(client, sketch, index).get("name", ""), "")
    after = state(client)
    test.equal("the empty name leaves the feature types as they were", after["types"], before["types"])
    test.near("the empty name leaves the volume at 1250", after["volume"], 1250, VOL_T)


def scenario_file(client, test):
    """The part saved to dims.3mf and read back out of it: the same features, the same volume and the dimension named
    "width" again."""
    sketch = part(client)
    index = index_of(client, sketch, "distance")
    cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="width")
    cad(client, "feature_set_expression", feature=sketch, field=f"dim:{index}", expr="25")
    cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="")
    before = state(client)
    test.near("the volume before the file", before["volume"], 1250, VOL_T)
    cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="width")

    path = os.path.join(tempfile.mkdtemp(prefix="orca-mcp-named-dimensions-"), "dims.3mf")
    client.call("project_save", path=path, overwrite=True)
    client.call("project_new", discard_changes=True)
    client.call("project_open", path=path, discard_changes=True)

    after = state(client)
    test.equal("the file holds the same features", after["types"], before["types"])
    test.equal("the file holds the same body count", after["bodies"], before["bodies"])
    test.near("the file holds the same volume", after["volume"], 1250, VOL_T)
    test.equal('the file holds the dimension named "width"', item_of(client, sketch, index)["name"], "width")


def scenario_refused(client, test):
    """The names and the expressions the entry refuses, each of which leaves the part named "width", bound to 25 and
    one step further to undo as it was."""
    sketch = part(client, second=True)
    index = index_of(client, sketch, "distance")
    cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="width")
    cad(client, "feature_set_expression", feature=sketch, field=f"dim:{index}", expr="25")
    before = state(client)
    test.near("the part before the refusals is the 25 x 10 x 5 of 1250", before["volume"], 1250, VOL_T)

    test.refused('the name "12" is refused as an invalid argument',
                 lambda: cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="12"),
                 code="invalid_argument", words="only digits")
    unchanged(test, 'the refused name "12"', before, state(client))

    test.refused('the name "a b" is refused as an invalid argument',
                 lambda: cad(client, "sketch_name_dimension", sketch=sketch, index=index, name="a b"),
                 code="invalid_argument", words="letters, digits and _")
    unchanged(test, 'the refused name "a b"', before, state(client))

    test.refused("the index 99 of no dimension is refused as an invalid argument",
                 lambda: cad(client, "sketch_name_dimension", sketch=sketch, index=99, name="width"),
                 code="invalid_argument", words="no dimension 99")
    unchanged(test, "the refused index 99", before, state(client))

    plain = plain_index(client, sketch)
    if plain is not None:
        test.refused(f"the index {plain} of a constraint that is not a dimension is refused as an invalid argument",
                     lambda: cad(client, "sketch_name_dimension", sketch=sketch, index=plain, name="width"),
                     code="invalid_argument", words="is not a dimension")
        unchanged(test, f"the refused index {plain}", before, state(client))

    test.refused('the expression of "dim:nope" is refused',
                 lambda: cad(client, "feature_set_expression", feature=sketch, field="dim:nope", expr="30"),
                 code="invalid_argument", words="no dimension named 'nope'")
    unchanged(test, 'the refused expression of "dim:nope"', before, state(client))

    # The second distance, of 10 on the rectangle's second line, drawn with the part.
    added = [i for i, item in listed(client, sketch) if item["type"] == "distance"][-1]
    second = state(client)
    test.refused('naming the second dimension "width" is refused as an invalid argument',
                 lambda: cad(client, "sketch_name_dimension", sketch=sketch, index=added, name="width"),
                 code="invalid_argument", words="already on dimension")
    unchanged(test, "the refused naming of the second dimension", second, state(client))
    test.near("the refused naming leaves the volume at 1250", state(client)["volume"], 1250, VOL_T)
    test.equal('the refused naming leaves the name "width" on the first dimension',
               item_of(client, sketch, index)["name"], "width")


def scenario_edit(client, test):
    """The height named and bound to h, then the top line split: both stay on the height."""
    sketch = part(client, second=True)
    height = [i for i, item in listed(client, sketch) if item["type"] == "distance"][1]
    cad(client, "sketch_name_dimension", sketch=sketch, index=height, name="height")
    cad(client, "design_set_variable", name="h", expr="12")
    cad(client, "feature_set_expression", feature=sketch, field="dim:height", expr="h")
    test.near("h of 12 puts the volume at 1200", state(client)["volume"], 1200, VOL_T)

    cad(client, "sketch_edit", sketch=sketch)
    # the top line, wherever the open sketch's solve left it
    top = max((e for e in cad(client, "sketch_describe")["entities"] if abs(e["p0"][1] - e["p1"][1]) < 1e-6),
              key=lambda e: e["p0"][1])
    cad(client, "sketch_split", at=[top["p0"][k] + 0.35 * (top["p1"][k] - top["p0"][k]) for k in (0, 1)])
    cad(client, "sketch_finish")
    test.near("the split leaves the volume at 1200", state(client)["volume"], 1200, VOL_T)
    named = [item for _, item in listed(client, sketch) if item.get("name")]
    test.equal("one dimension is still named height and bound to h",
               [(item["name"], item.get("expr"), item["type"]) for item in named], [("height", "h", "distance")])
    test.near("and it is the 12", named[0]["value"] if named else 0, 12, VOL_T)


def scenario_warnings(client, test):
    """A join that touches nothing keeps its shape as a body of its own, and design_describe says so."""
    design_start(client)
    cad(client, "solid_extrude", width=20, height=20, distance=10)
    test.equal("nothing to report yet", "feature_warnings" in cad(client, "design_describe"), False)
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="rectangle_2_point", p0=[30, 30], p1=[40, 40])
    sketch = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=sketch, distance=10, operation="join")
    after = cad(client, "design_describe")
    got = after.get("feature_warnings", [])
    test.equal("the join, the last feature, is reported", [w["feature"] for w in got], [len(after["features"]) - 1])
    test.equal("with a reason", [bool(w["reason"]) for w in got], [True])


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    # scenario() runs its scenario with no argument, so each one's client and Checks are bound here.
    test.scenario("the distance of 20 named width", lambda: scenario_name(client, test))
    test.scenario("the dimension bound to w and then to 25", lambda: scenario_binding(client, test))
    test.scenario("the name and binding through a split", lambda: scenario_edit(client, test))
    test.scenario("a join that touches nothing is reported", lambda: scenario_warnings(client, test))
    test.scenario("the name removed and the geometry left", lambda: scenario_unnamed(client, test))
    test.scenario("the part read back out of dims.3mf", lambda: scenario_file(client, test))
    test.scenario("the named dimension's refusals", lambda: scenario_refused(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
