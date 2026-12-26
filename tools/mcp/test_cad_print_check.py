#!/usr/bin/env python3
"""Checks body_print_check against the closed forms the entry writes out.
Its design is the test_cad_print_check entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_print_check.py

The command reads the display mesh and changes nothing, so every part is built once, measured as it stands, and then
measured again with an angle or with a trial rotation; the design is read back after each of them to show that none of
them moved anything. Every part makes its own project and design, and O is the design's modeling_origin: every position
of the entry is written from it, and every position a reply gives is read back through it. Both parts are planar
fixtures, so every figure is a closed form, held to 1e-3 on a length and to 1e-2 on an area or a percentage. The solid
count above 1 and its warning, the curved overhangs, whose area follows the tessellation, and the levels beyond the
sixth are not checked. The last design is left unsaved. Exits 0 when every check passes.
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

# The tolerances the entry decides by: lengths to 1e-3, and areas and with them the percentages to 1e-2, all of them
# measured on the display mesh.
LEN_T = 1e-3
AREA_T = 0.01


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def at(origin, point):
    """A point a reply gives in world coordinates, written from O, the design's modeling_origin."""
    return [p - o for p, o in zip(point, origin)]


def near(a, b, tolerance=LEN_T):
    """Whether two points are within `tolerance` at each of their coordinates."""
    return len(a) == len(b) and all(abs(x - y) <= tolerance for x, y in zip(a, b))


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
    test.near(f"{label}: the volume is as it was", after["volume"], before["volume"], AREA_T)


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


def face_rectangle(client, face, half):
    """A finished sketch on `face`, a face id body_describe gives, holding the square of half `half` about the face's own
    (0, 0); its index, as sketch_finish replies with it."""
    cad(client, "sketch_create", plane={"body": 0, "face": face})
    cad(client, "sketch_draw", type="rectangle_2_point", p0=[-half, -half], p1=[half, half])
    return cad(client, "sketch_finish")["sketch_index"]


def top_face(client):
    """The top face of a body, picked by the normal it points and never by a written id: the one face body_describe
    lists pointing straight up. Returns its id, and raises when the body holds no one such face."""
    found = [f["id"] for f in cad(client, "body_describe", body=0)["faces"]
             if f.get("normal", [0, 0, 1])[2] > 0.5]
    if len(found) != 1:
        raise RuntimeError(f"the body holds {len(found)} faces pointing up, not one: {found}")
    return found[0]


def tee_part(client):
    """The tee of the entry: a new design, the 10 x 10 stem on XY centred on the sketch's (0, 0) extruded 10, and the
    30 x 30 cap sketched on the stem's top face and centred on the stem, extruded 5 and joined to it. Returns O."""
    origin = design_start(client)
    cad(client, "solid_extrude", sketch=rectangle(client, "XY", (-5, -5), (5, 5)), distance=10)
    cap = face_rectangle(client, top_face(client), 15)
    cad(client, "solid_extrude", sketch=cap, distance=5, operation="join")
    return origin


def slant_sketch(client):
    """The slant's sketch: the closed trapezoid the entry draws on XZ through (-5, 0), (5, 0), (16.917536, -10) and
    (-16.917536, 10). Sketch +y on XZ is world +Z, so the part stands on O with its 10 wide face on the bed, and
    its two side faces lean 50° from vertical, 10 tan 50° out on each side. Returns the sketch's index."""
    points = [(-5, 0), (5, 0), (16.917536, 10), (-16.917536, 10)]
    cad(client, "sketch_create", plane="XZ")
    cad(client, "sketch_draw", entities=[{"type": "line", "p0": list(p), "p1": list(q)}
                                         for p, q in zip(points, points[1:] + points[:1])])
    return cad(client, "sketch_finish")["sketch_index"]


def slant_part(client):
    """The slant of the entry: a new design, the trapezoid on XZ extruded 20. Returns O."""
    origin = design_start(client)
    cad(client, "solid_extrude", sketch=slant_sketch(client), distance=20)
    return origin


def report(test, label, reply, height=None, footprint=None, bed=None, overhang=None, pct=None, angle=None):
    """The figures body_print_check gives for a body against the closed forms the entry writes out: the height, the
    footprint, the bed contact, the overhang area and its share of the surface, and the angle it measured at, each of
    them when it is given, and always the solid count and the warnings."""
    if height is not None:
        test.near(f"{label}: the height", reply["height_mm"], height, LEN_T)
    if footprint is not None:
        test.near(f"{label}: the footprint", reply["footprint_mm"], footprint, LEN_T)
    if bed is not None:
        test.near(f"{label}: the bed contact", reply["bed_contact_mm2"], bed, AREA_T)
    if overhang is not None:
        test.near(f"{label}: the overhang area", reply["overhang_mm2"], overhang, AREA_T)
    if pct is not None:
        test.near(f"{label}: the overhang share", reply["overhang_pct"], pct, AREA_T)
    if angle is not None:
        test.near(f"{label}: the angle it measured at", reply["overhang_angle"], angle, LEN_T)
    test.equal(f"{label}: the design holds one solid", reply["solids"], 1)
    test.equal(f"{label}: it raises no warning", reply["warnings"], [])


def level(test, label, reply, origin, z, area, span):
    """The overhang levels of a reply against the one the entry gives: a single level standing at `z`, of `area`, over
    the square of half `span` about O, each of whose corners is written from O."""
    test.equal(f"{label}: the overhang holds one level", len(reply["overhang_levels"]), 1)
    got = reply["overhang_levels"][0]
    test.near(f"{label}: the level stands at z", got["z"], z, LEN_T)
    test.near(f"{label}: the level's area", got["area_mm2"], area, AREA_T)
    test.near(f"{label}: the level's min", at(origin, got["min"]), (-span, -span), LEN_T)
    test.near(f"{label}: the level's max", at(origin, got["max"]), (span, span), LEN_T)


def scenario_tee(client, test):
    """The tee at the default angle, the same tee turned end for end as a trial rotation, and the reading of the design
    after both of them."""
    origin = tee_part(client)
    before = state(client)
    test.near("the tee's volume", before["volume"], 5500, AREA_T)

    reply = cad(client, "body_print_check", overhang_angle=45)
    report(test, "the tee at the default angle", reply, 15, [30, 30], 100, 800, 28.5714, 45)
    level(test, "the tee at the default angle", reply, origin, 10, 800, 15)

    reply = cad(client, "body_print_check", overhang_angle=45, rotate=[180, 0, 0])
    report(test, "the tee turned 180° about x", reply, 15, None, 900, 0, 0)
    test.equal("the tee turned 180° about x: no level is left", reply["overhang_levels"], [])

    unchanged(test, "the tee and its trial rotation", before, state(client))


def scenario_slant(client, test):
    """The slant at 45°, the same slant at 60°, and the command's two refusals."""
    slant_part(client)
    reply = cad(client, "body_print_check", overhang_angle=45)
    report(test, "the slant at 45°", reply, None, None, 200, 622.29, 32.12)
    reply = cad(client, "body_print_check", overhang_angle=60)
    report(test, "the slant at 60°", reply, None, None, 200, 0, 0)

    before = state(client)
    report(test, "the slant at 90°, which nothing leans past", cad(client, "body_print_check", overhang_angle=90),
           None, None, 200, 0, 0)
    test.refused("an overhang angle of 91 is refused as an invalid argument",
                 lambda: cad(client, "body_print_check", overhang_angle=91), code="invalid_argument")
    unchanged(test, "the refused angle of 91", before, state(client))
    test.refused("body 7 is refused as an invalid argument",
                 lambda: cad(client, "body_print_check", body=7), code="invalid_argument", words="no body 7")
    unchanged(test, "the refused body 7", before, state(client))


def scenario_placed(client, test):
    """A 40 x 20 x 5 plate stood on its long edge with body_place: the check reads it where it is placed."""
    client.call("project_new", discard_changes=True)
    cad(client, "design_new", discard_changes=True)
    cad(client, "solid_extrude", width=40, height=20, distance=5)
    cad(client, "body_place", body=0, rotate={"axis": "x", "angle": 90})
    reply = cad(client, "body_print_check", overhang_angle=45)
    report(test, "the plate on its edge", reply, 20, [40, 5], 200, 0, 0)


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    # scenario() runs its scenario with no argument, so each one's client and Checks are bound here.
    test.scenario("the tee, turned end for end, and nothing moved", lambda: scenario_tee(client, test))
    test.scenario("the slant at two angles and the command's refusals", lambda: scenario_slant(client, test))
    test.scenario("a body read where body_place put it", lambda: scenario_placed(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
