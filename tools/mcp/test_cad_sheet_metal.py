#!/usr/bin/env python3
"""Checks the seven sheet-metal commands and the sheet rule against the closed forms the entry writes out.
Its design is the test_cad_sheet_metal entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_sheet_metal.py

The default rule is a thickness of 2.5, a bend radius of that thickness, a K factor of 0.44 and a hem gap of 0.01, and
the setback of a bend is (R + t) tan(angle / 2), 5 at 90° on it. Every part makes its own project and design, and O is
the design's modeling_origin: every position of the entry is written from it, and every position a reply gives is read
back through it. Each body is held to the volume, area, centre of mass and bbox the entry computes for it, each command
that succeeds to an undo_depth one step deeper, and each refusal to the design it left as it was. The last part's design
is left unsaved, and the saved sheet.3mf stays in this run's temporary folder. Exits 0 when every check passes.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

# The tolerances the entry decides by: volumes and areas to 1e-3, positions to 1e-4, and the hem's bbox top, which the
# entry writes to two decimals, to 1e-3.
VOL_T = AREA_T = 1e-3
POS_T = 1e-4
HEM_Z_T = 1e-3


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def at(origin, point):
    """A point a reply gives in world coordinates, written from O, the design's modeling_origin."""
    return [p - o for p, o in zip(point, origin)]


def box_at(origin, bbox):
    """A bbox as its (min, max), each written from O."""
    return at(origin, bbox["min"]), at(origin, bbox["max"])


def near(a, b, tolerance=POS_T):
    """Whether two points are within `tolerance` at each of their coordinates."""
    return len(a) == len(b) and all(abs(x - y) <= tolerance for x, y in zip(a, b))


def flat(box):
    """A (min, max) as its six numbers, the min first, for one Checks.near."""
    return [*box[0], *box[1]]


def state(client):
    """The design as the entry's "State": the feature types, the body count and the undo_depth, and with a body its
    volume, area and bbox written from O. volume is None when the design holds no body."""
    scene = cad(client, "design_describe")
    out = {"types": [f["type"] for f in scene["features"]], "bodies": len(scene["bodies"]),
           "undo_depth": scene["undo_depth"], "volume": None, "area": None, "bbox": None}
    if out["bodies"]:
        origin = scene["modeling_origin"]
        mass = cad(client, "body_mass_properties", body=0)
        out.update(volume=mass["volume"], area=mass["surface_area"],
                   bbox=flat(box_at(origin, scene["bodies"][0]["bbox"])))
    return out


def unchanged(test, label, before, after):
    """Checks that a refused call left the design as it was: the same features, the same body count, the same
    undo_depth, and the same body."""
    test.equal(f"{label}: the feature types are as they were", after["types"], before["types"])
    test.equal(f"{label}: the body count is as it was", after["bodies"], before["bodies"])
    test.equal(f"{label}: the undo_depth is as it was", after["undo_depth"], before["undo_depth"])
    if before["volume"] is None:
        test.equal(f"{label}: the design holds no body, and still holds none", after["volume"], None)
        return
    test.near(f"{label}: the volume is as it was", after["volume"], before["volume"], VOL_T)
    test.near(f"{label}: the area is as it was", after["area"], before["area"], AREA_T)
    test.near(f"{label}: the body's bbox is as it was", after["bbox"], before["bbox"], POS_T)


def sheet(client, test, label, tool, undo_before, **args):
    """A sheet command as a person's: with no other argument it takes silent, since with none it opens its card.
    Checks that undo_depth rose by exactly 1, a command that succeeding taking one undo step, and gives its reply."""
    reply = cad(client, tool, silent=True) if not args else cad(client, tool, **args)
    test.equal(f"{label}: undo_depth rose by exactly 1",
               cad(client, "design_describe")["undo_depth"], undo_before + 1)
    return reply


def step(client, test, label, tool):
    """The app's undo or redo, waited for until the app is idle: a background job still running is refused, and a design
    job can end just after its reply, so the wait comes first. A refusal is a failed check and not the end of the
    scenario, and gives None."""
    checks.wait(client, "idle", 50)  # app_wait takes no timeout past 50 s
    try:
        return client.call_command(tool, history="design")
    except orca_mcp.McpError as e:
        test.check(f"{label}: the {tool} goes through", False, str(e))
        return None


def body(client, test, label, origin, volume, area=None, centre=None, box=None):
    """The design's body against the closed form the entry gives: one body and its volume, and its area, its centre of
    mass and its bbox as (min, max) when they are given, each written from O."""
    scene = cad(client, "design_describe")
    test.equal(f"{label}: the design holds one body", len(scene["bodies"]), 1)
    mass = cad(client, "body_mass_properties", body=0)
    test.near(f"{label}: the volume", mass["volume"], volume, VOL_T)
    if area is not None:
        test.near(f"{label}: the area", mass["surface_area"], area, AREA_T)
    if centre is not None:
        test.near(f"{label}: the centre of mass", at(origin, mass["center_of_mass"]), centre, POS_T)
    if box is not None:
        got = box_at(origin, scene["bodies"][0]["bbox"])
        test.near(f"{label}: the bbox min", got[0], box[0], POS_T)
        test.near(f"{label}: the bbox max", got[1], box[1], POS_T)


def design_start(client):
    """A part of its own, as every one of the entry's is: a new project and then a new design. Returns O, the new
    design's modeling_origin."""
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)
    return cad(client, "design_describe")["modeling_origin"]


def rectangle(client, plane, p0, p1):
    """A finished sketch on `plane` holding a rectangle from p0 to p1 in the plane's own coordinates; its index, as
    sketch_finish replies with it."""
    cad(client, "sketch_create", plane=plane)
    cad(client, "sketch_draw", type="rectangle_2_point", p0=list(p0), p1=list(p1))
    return cad(client, "sketch_finish")["sketch_index"]


def lines(client, plane, points):
    """A finished sketch on `plane` holding the polyline through `points`, drawn as lines; its index."""
    cad(client, "sketch_create", plane=plane)
    cad(client, "sketch_draw", entities=[{"type": "line", "p0": list(p), "p1": list(q)}
                                         for p, q in zip(points, points[1:])])
    return cad(client, "sketch_finish")["sketch_index"]


def base(client, test, label, origin, width, depth, **args):
    """B(a, b) of the entry on the design it is given: a rectangle from (0, 0) to (width, depth) on XY, then
    solid_sheet_base on it, which holds no sketch of its own and so needs `sketch`; any more arguments go to that
    call."""
    sketch = rectangle(client, "XY", (0, 0), (width, depth))
    undo_before = cad(client, "design_describe")["undo_depth"]
    return sheet(client, test, f"{label}: the base {width} x {depth}", "solid_sheet_base", undo_before,
                 sketch=sketch, **args)


def edge(client, origin, y, z, width):
    """E(y, z) of the entry, picked by its ends and never by a written id: the line body_describe lists between the
    world points O + (0, y, z) and O + (width, y, z), whichever way round its ends come, since an edge's p0 and p1 are
    world coordinates while the entry writes them from O. Returns its id, and raises when the body holds none or more
    than one such edge."""
    ends = [[o + v for o, v in zip(origin, p)] for p in ((0, y, z), (width, y, z))]
    found = [e["id"] for e in cad(client, "body_describe", body=0)["edges"] if e["kind"] == "line" and
             ((near(e["p0"], ends[0]) and near(e["p1"], ends[1])) or
              (near(e["p1"], ends[0]) and near(e["p0"], ends[1])))]
    if len(found) != 1:
        raise RuntimeError(f"E({y}, {z}) is {len(found)} edges of the body, not one: {found}")
    return found[0]


def top_edges(client, origin, thickness):
    """The four top edges of a base body under the rule's `thickness`: the lines both of whose ends stand `thickness`
    above O, picked by their ends. Returns their ids."""
    level = origin[2] + thickness
    found = [e["id"] for e in cad(client, "body_describe", body=0)["edges"]
             if e["kind"] == "line" and abs(e["p0"][2] - level) <= POS_T and abs(e["p1"][2] - level) <= POS_T]
    if len(found) != 4:
        raise RuntimeError(f"the base holds {len(found)} edges at z {level}, not four: {found}")
    return found


def feature_index(client, kind):
    """The index of the first feature of `kind` in design_describe's list, or None when the design holds none."""
    return next((f["index"] for f in cad(client, "design_describe")["features"] if f["type"] == kind), None)


def flange_part(client, test, label):
    """The part the entry works on again and again: a new design, a base of 100 x 60, and a flange of 20 at 90° on
    E(0, 2.5). Returns O."""
    origin = design_start(client)
    base(client, test, f"{label}'s base", origin, 100, 60)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, f"{label}'s flange of 20 at 90° on E(0, 2.5)", "solid_sheet_flange", undo_before,
          edges=[edge(client, origin, 0, 2.5, 100)], height=20, angle=90)
    return origin


def rule_part(client, test, label):
    """The rule part of the entry: a new design, a rule of t 1.5, R 3 and K 0.33, a base of 80 x 50 and two flanges of
    20 on E(0, 1.5) and E(50, 1.5) in one call. Returns O."""
    origin = design_start(client)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, f"{label}'s rule of t 1.5, R 3 and K 0.33", "design_sheet_rule", undo_before,
          thickness=1.5, bend_radius=3, k_factor=0.33)
    base(client, test, f"{label}'s base", origin, 80, 50)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, f"{label}'s two flanges of 20 in one call", "solid_sheet_flange", undo_before,
          edges=[edge(client, origin, 0, 1.5, 80), edge(client, origin, 50, 1.5, 80)], height=20)
    return origin


def scenario_base(client, test):
    """The default rule's base, B(100, 60), and the same base flipped."""
    origin = design_start(client)
    base(client, test, "B(100, 60)", origin, 100, 60)
    body(client, test, "B(100, 60)", origin, 15000, 12800, (50, 30, 1.25), ((0, 0, 0), (100, 60, 2.5)))

    origin = design_start(client)
    base(client, test, "B(100, 60) with flip", origin, 100, 60, flip=True)
    body(client, test, "B(100, 60) with flip", origin, 15000, box=((0, 0, -2.5), (100, 60, 0)))


def scenario_flange(client, test):
    """The flange on one edge, its undo and redo, the four top edges in one call, and the flange's two refusals."""
    origin = flange_part(client, test, "the flange part")
    body(client, test, "the flange part", origin, 18972.6216, 16057.5497, (50, 23.9967, 3.5725),
         ((0, 0, 0), (100, 60, 20)))
    before = state(client)
    step(client, test, "the undo of the flange", "undo")
    test.equal("the undo of the flange: the flange is out of the feature list",
               [f["type"] for f in cad(client, "design_describe")["features"]], before["types"][:-1])
    test.near("the undo of the flange: the base's volume is back",
              cad(client, "body_mass_properties", body=0)["volume"], 15000, VOL_T)
    step(client, test, "the redo of the flange", "redo")
    test.near("the redo of the flange: the flange's volume is back",
              cad(client, "body_mass_properties", body=0)["volume"], 18972.6216, VOL_T)

    origin = design_start(client)
    base(client, test, "the 45° part's base", origin, 100, 60)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the flange of 15 at 45° on E(0, 2.5)", "solid_sheet_flange", undo_before,
          edges=[edge(client, origin, 0, 2.5, 100)], height=15, angle=45)
    body(client, test, "the flange of 15 at 45° on E(0, 2.5)", origin, 18450.7769, 15629.6370)

    origin = design_start(client)
    base(client, test, "the flipped flange's base", origin, 100, 60)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the flipped flange of 20 at 90° on E(0, 2.5)", "solid_sheet_flange", undo_before,
          edges=[edge(client, origin, 0, 2.5, 100)], height=20, angle=90, flip=True)
    body(client, test, "the flipped flange of 20 at 90° on E(0, 2.5)", origin, 18972.6216,
         box=((0, 0, -17.5), (100, 60, 2.5)))

    origin = design_start(client)
    base(client, test, "the four-flange part's base", origin, 100, 60)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the four top edges in one call at height 25", "solid_sheet_flange", undo_before,
          edges=top_edges(client, origin, 2.5), height=25)
    body(client, test, "the four top edges in one call at height 25", origin, 29666.2336, 24980.0859,
         box=((0, 0, 0), (100, 60, 25)))

    # A wall too short for its setback, and an angle the rule cannot bend to, on one fresh base.
    origin = design_start(client)
    base(client, test, "the refused flange's base", origin, 100, 60)
    before = state(client)
    test.refused("a flange of height 4 is refused as a rebuild that failed",
                 lambda: cad(client, "solid_sheet_flange", edges=[edge(client, origin, 0, 2.5, 100)],
                             height=4, angle=90), code="rebuild_failed",
                 words="the flange height must be more than the bend setback")
    unchanged(test, "the refused flange of height 4", before, state(client))
    test.refused("a flange at 171° is refused as an invalid argument",
                 lambda: cad(client, "solid_sheet_flange", edges=[edge(client, origin, 0, 2.5, 100)],
                             height=20, angle=171), code="invalid_argument")
    unchanged(test, "the refused flange at 171°", before, state(client))


def scenario_contour(client, test):
    """The contour swept along a polyline on XZ, and one whose line is too short for its bends."""
    origin = design_start(client)
    # The entry writes the rise as -30, reading a sketch's -y as the world +Z; the app's sketch on XZ takes its +y to the
    # world +Z, so the rise the entry's body stands at (its bbox reaches z 32.5) is drawn with +30.
    sketch = lines(client, "XZ", [(0, 0), (40, 0), (40, 30), (70, 30)])
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the contour of width 50", "solid_sheet_contour", undo_before, sketch=sketch, width=50)
    body(client, test, "the contour of width 50", origin, 12097.6216, 10412.0021,
         box=((0, 0, 0), (70, 50, 32.5)))

    design_start(client)
    sketch = lines(client, "XZ", [(0, 0), (2, 0), (2, -30)])
    before = state(client)
    test.refused("a contour whose line is 2 is refused",
                 lambda: cad(client, "solid_sheet_contour", sketch=sketch, width=50),
                 words="a contour line is too short for its bends")
    unchanged(test, "the refused contour", before, state(client))
    test.equal("the refused contour: the design holds the sketch and no body",
               [f["type"] for f in cad(client, "design_describe")["features"]], ["Sketch"])


def scenario_hem(client, test):
    """The hem on the flange part's wall, and one too short for its fold."""
    origin = flange_part(client, test, "the hem part")
    before = state(client)
    test.refused("a hem of length 2 is refused",
                 lambda: cad(client, "solid_sheet_hem", edges=[edge(client, origin, 0, 20, 100)], length=2),
                 words="the hem is too short for its fold")
    unchanged(test, "the refused hem of length 2", before, state(client))

    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the hem of length 8 on E(0, 20)", "solid_sheet_hem", undo_before,
          edges=[edge(client, origin, 0, 20, 100)], length=8)
    scene = cad(client, "design_describe")
    test.equal("the hem of length 8: the design holds one body", len(scene["bodies"]), 1)
    mass = cad(client, "body_mass_properties", body=0)
    test.near("the hem of length 8: the volume", mass["volume"], 21334.7233, VOL_T)
    test.near("the hem of length 8: the area", mass["surface_area"], 17994.4731, AREA_T)
    test.near("the hem of length 8: the centre of mass", at(origin, mass["center_of_mass"]),
              (50, 21.6988, 5.2641), POS_T)
    # The bend's outer surface, of radius R + t about an axis R below the wall's top edge, tops the part at 20 + t = 22.5.
    # The entry's 22.51 carries the hem gap outward of it; the app's bbox of that curved surface holds 22.5 to 1e-3.
    test.near("the hem of length 8: the bbox top z", at(origin, scene["bodies"][0]["bbox"]["max"])[2], 22.5, HEM_Z_T)


def scenario_rule(client, test):
    """The rule that sets the sheet before the features it drives, a base and flanges under it, the editing of it, and
    its refusals."""
    origin = design_start(client)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the rule of t 1.5, R 3 and K 0.33", "design_sheet_rule", undo_before,
          thickness=1.5, bend_radius=3, k_factor=0.33)
    scene = cad(client, "design_describe")
    test.equal("the rule of t 1.5, R 3 and K 0.33: the design holds one rule feature and no body",
               [f["type"] for f in scene["features"]], ["SheetRule"])
    test.equal("the rule of t 1.5, R 3 and K 0.33: the design holds no body", len(scene["bodies"]), 0)

    base(client, test, "the rule part's base", origin, 80, 50)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the rule part's two flanges of 20 in one call", "solid_sheet_flange", undo_before,
          edges=[edge(client, origin, 0, 1.5, 80), edge(client, origin, 50, 1.5, 80)], height=20)
    body(client, test, "the rule part's two flanges of 20 in one call", origin, 10053.7167, 13896.2985,
         box=((0, 0, 0), (80, 50, 20)))

    # A rule drives only the features after it.
    origin = design_start(client)
    base(client, test, "the base 100 x 60 made before the rule", origin, 100, 60)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the rule of thickness 1 made after the base", "design_sheet_rule", undo_before, thickness=1)
    test.near("the rule of thickness 1 after the base: the base keeps the volume it was made with",
              cad(client, "body_mass_properties", body=0)["volume"], 15000, VOL_T)
    base(client, test, "the second base 100 x 60", origin, 100, 60)
    scene = cad(client, "design_describe")
    test.equal("the second base after the rule: the design holds two bodies", len(scene["bodies"]), 2)
    volumes = [cad(client, "body_mass_properties", body=i)["volume"] for i in range(2)]
    test.near("the second base after the rule: the first base keeps its thickness", volumes[0], 15000, VOL_T)
    test.near("the second base after the rule: the second base takes the rule's thickness of 1", volumes[1], 6000, VOL_T)

    # The rule's own thickness, edited, rebuilds what follows it.
    origin = design_start(client)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the rule of thickness 2.5", "design_sheet_rule", undo_before, thickness=2.5)
    base(client, test, "the edited part's base", origin, 100, 60)
    test.near("the rule of thickness 2.5: the base is 15000",
              cad(client, "body_mass_properties", body=0)["volume"], 15000, VOL_T)
    cad(client, "feature_edit", feature=feature_index(client, "SheetRule"), fields={"sm_thickness": 3})
    test.near("the rule edited to thickness 3 rebuilds the base to 18000",
              cad(client, "body_mass_properties", body=0)["volume"], 18000, VOL_T)

    before = state(client)
    test.refused("a rule of thickness 0 is refused as an invalid argument",
                 lambda: cad(client, "design_sheet_rule", thickness=0), code="invalid_argument")
    unchanged(test, "the refused rule of thickness 0", before, state(client))
    test.refused("a rule of k_factor 1.5 is refused as an invalid argument",
                 lambda: cad(client, "design_sheet_rule", k_factor=1.5), code="invalid_argument")
    unchanged(test, "the refused rule of k_factor 1.5", before, state(client))


def scenario_unfold(client, test):
    """The flat pattern of the flange part, and an unfold of a body that holds no bends."""
    origin = flange_part(client, test, "the unfolded part")
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the unfold of the flange part", "solid_sheet_unfold", undo_before)
    body(client, test, "the unfold of the flange part", origin, 18913.7167, 16009.2477,
         box=((0, -15.654867, 0), (100, 60, 2.5)))

    origin = design_start(client)
    base(client, test, "the refused unfold's base", origin, 100, 60)
    before = state(client)
    test.refused("the unfold of a body with no bends is refused",
                 lambda: cad(client, "solid_sheet_unfold", silent=True), words="the body has no bends")
    unchanged(test, "the refused unfold", before, state(client))


def scenario_refold(client, test):
    """The fold back of an unfolded part, of a part with a cut made while flat, and a refold that names no unfold."""
    origin = flange_part(client, test, "the refold part")
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the unfold of the refold part", "solid_sheet_unfold", undo_before)
    unfold = feature_index(client, "SheetUnfold")
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, f"the refold of unfold {unfold}", "solid_sheet_refold", undo_before, unfold=unfold)
    body(client, test, f"the refold of unfold {unfold}", origin, 18972.6216, 16057.5497,
         box=((0, 0, 0), (100, 60, 20)))

    # A cut made while the part is flat, carried back into the folded part by the refold.
    origin = design_start(client)
    base(client, test, "the cut part's base", origin, 80, 50)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the cut part's two flanges of 20 in one call", "solid_sheet_flange", undo_before,
          edges=[edge(client, origin, 0, 2.5, 80), edge(client, origin, 50, 2.5, 80)], height=20)
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, "the cut part's unfold", "solid_sheet_unfold", undo_before)
    unfold = feature_index(client, "SheetUnfold")
    cad(client, "solid_extrude", sketch=rectangle(client, "XY", (35, -12), (45, 10)),
        operation="cut", end="through_all")
    undo_before = cad(client, "design_describe")["undo_depth"]
    sheet(client, test, f"the refold of the cut part's unfold {unfold}", "solid_sheet_refold", undo_before,
          unfold=unfold)
    body(client, test, f"the refold of the cut part's unfold {unfold}", origin, 15800.3040, 13610.3262,
         (40, 25.7743, 5.5311), box=((0, 0, 0), (80, 50, 20)))

    before = state(client)
    test.refused("a refold that names a Sketch feature is refused",
                 lambda: cad(client, "solid_sheet_refold", unfold=0), code="invalid_argument",
                 words="needs 'unfold': the index of an Unfold feature")
    unchanged(test, "the refused refold", before, state(client))


def scenario_file(client, test, path):
    """The rule part saved as sheet.3mf, then a new project and that file opened again."""
    origin = rule_part(client, test, "the saved part")
    body(client, test, "the saved part before it is saved", origin, 10053.7167)
    before = state(client)
    client.call("project_save", path=path, overwrite=True)
    test.check("the saved sheet.3mf is written to the temporary folder", os.path.exists(path), path)
    client.call("project_new", discard_changes=True)
    client.call("project_open", path=path, discard_changes=True)
    test.equal("the reopened sheet.3mf holds the same feature types", state(client)["types"], before["types"])
    test.near("the reopened sheet.3mf holds the same volume",
              cad(client, "body_mass_properties", body=0)["volume"], 10053.7167, VOL_T)


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    out_dir = tempfile.mkdtemp(prefix="orca-mcp-cad-sheet-metal-")
    test = checks.Checks()
    # scenario() runs its scenario with no argument, so each one's client and Checks are bound here.
    test.scenario("the default rule and the base", lambda: scenario_base(client, test))
    test.scenario("the flange on one edge, on four edges, and its refusals", lambda: scenario_flange(client, test))
    test.scenario("the contour and its refusal", lambda: scenario_contour(client, test))
    test.scenario("the hem and its refusal", lambda: scenario_hem(client, test))
    test.scenario("the sheet rule, its edit and its refusals", lambda: scenario_rule(client, test))
    test.scenario("the unfold and its refusal", lambda: scenario_unfold(client, test))
    test.scenario("the refold, with a cut, and its refusal", lambda: scenario_refold(client, test))
    test.scenario("the saved sheet.3mf opened again",
                  lambda: scenario_file(client, test, os.path.join(out_dir, "sheet.3mf")))
    print(f"the saved part is in {out_dir}")
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
