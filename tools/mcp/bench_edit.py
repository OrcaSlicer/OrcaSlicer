#!/usr/bin/env python3
"""The benchmark of changing one feature: "make the hole of this part 8 mm instead of 6", three ways, on the five-feature
part of test_cad_edit_in_place.py (plate sketch and extrude, circle sketch, cut, fillet).

    tools/mcp/orca_mcp.py launch --xvfb --cad
    tools/mcp/bench_edit.py [--runs 3] [--out result.json]

Arms, each the shortest honest path of an agent that follows it:
  edit-unbound   design_describe, feature_describe of the circle sketch, feature_edit {dim:I: 8}, body_mass_properties
  edit-variable  the hole's diameter bound to the variable hole_d beforehand; design_describe, design_set_variable
                 hole_d 8, body_mass_properties
  recreate       design_new {discard_changes}, the whole part built again with a hole of 8, body_mass_properties
Per arm and run: tool calls, summed reply bytes (the final reply of each call, as the client parsed it), summed wall time
of the calls in ms (the recompute time as a client sees it: the app's own per-feature times are not in a reply), the
volume against the closed form (relative error; the part must be within 1e-6), and the undo steps the change cost, as the
undo_depth it left less the one before (a recreate clears the history: its undo_depth is the build's, and nothing takes
the change back). The medians are printed as a table and written to --out. Setup is not counted. Not a shipped feature:
it drives a launched app through the MCP and changes nothing in it.
"""

import argparse
import json
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import checks  # noqa: E402
import orca_mcp  # noqa: E402
import test_cad_edit_in_place as part_of  # noqa: E402


class Counted:
    """The calls of one arm: how many, the bytes of their replies and their wall time."""

    def __init__(self, client):
        self.client, self.calls, self.bytes, self.ms = client, 0, 0, 0.0

    def cad(self, tool, **args):
        t0 = time.monotonic()
        reply = part_of.cad(self.client, tool, **args)
        self.ms += (time.monotonic() - t0) * 1000.0
        self.calls += 1
        self.bytes += len(json.dumps(reply))
        return reply


def undo_depth(client):
    return part_of.cad(client, "design_describe")["undo_depth"]


def edit_unbound(client):
    dim = part_of.part(client)
    base = undo_depth(client)
    c = Counted(client)
    c.cad("design_describe")
    c.cad("feature_describe", feature=2)
    c.cad("feature_edit", feature=2, fields={f"dim:{dim}": 8})
    volume = c.cad("body_mass_properties", body=0)["volume"]
    return c, volume, undo_depth(client) - base


def edit_variable(client):
    dim = part_of.part(client)
    part_of.cad(client, "design_set_variable", name="hole_d", expr="6")
    part_of.cad(client, "feature_set_expression", feature=2, field=f"dim:{dim}", expr="hole_d")
    base = undo_depth(client)
    c = Counted(client)
    c.cad("design_describe")
    c.cad("design_set_variable", name="hole_d", expr="8")
    volume = c.cad("body_mass_properties", body=0)["volume"]
    return c, volume, undo_depth(client) - base


def recreate(client):
    part_of.part(client)
    c = Counted(client)
    c.cad("design_new", discard_changes=True)
    c.cad("sketch_create", plane="XY")
    c.cad("sketch_draw", type="rectangle_2_point", p0=[0, 0], p1=[40, 20])
    plate = c.cad("sketch_finish")["sketch_index"]
    c.cad("solid_extrude", sketch=plate, distance=10)
    c.cad("sketch_create", plane="XY")
    c.cad("sketch_draw", type="circle_center", center=[20, 10], radius=4)
    c.cad("sketch_dimension", type="diameter", entities=[0], value=8)
    circle = c.cad("sketch_finish")["sketch_index"]
    c.cad("solid_extrude", sketch=circle, distance=10, operation="cut", body=0)
    edges = c.cad("body_describe", body=0, edge_kinds=["line"], direction=[0, 0, 1])
    corners = part_of.plate_corners(edges["edges"])
    c.cad("solid_fillet", edges=corners, radius=part_of.FILLET, body=0, generation=edges["generation"])
    volume = c.cad("body_mass_properties", body=0)["volume"]
    return c, volume, undo_depth(client)


ARMS = {"edit-unbound": edit_unbound, "edit-variable": edit_variable, "recreate": recreate}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--out")
    args = ap.parse_args()
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    want = part_of.closed_form(8)
    table = {}
    for name, arm in ARMS.items():
        runs = []
        for _ in range(args.runs):
            c, volume, undo = arm(client)
            runs.append({"calls": c.calls, "bytes": c.bytes, "ms": round(c.ms), "rel_error": abs(volume - want) / want,
                         "undo_steps": undo})
        table[name] = {k: statistics.median(r[k] for r in runs) for k in runs[0]} | {"runs": runs}
    print(f"{'arm':14} {'calls':>6} {'bytes':>8} {'ms':>7} {'rel error':>10} {'undo':>5}")
    for name, row in table.items():
        print(f"{name:14} {row['calls']:6.0f} {row['bytes']:8.0f} {row['ms']:7.0f} {row['rel_error']:10.2e} {row['undo_steps']:5.0f}")
    ok = all(r["rel_error"] <= 1e-6 for row in table.values() for r in row["runs"])
    print("every volume within 1e-6 of the closed form:", ok)
    if args.out:
        with open(args.out, "w") as f:
            json.dump(table, f, indent=1)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
