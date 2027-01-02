#!/usr/bin/env python3
"""Checks feature_rollback, the history bar over a design's features, on the plate the entry builds.
Its design is the test_cad_rollback entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_rollback.py

Every part makes its own project and design: the 20 x 20 rectangle on XY extruded 10, and the hole of diameter 5
through the middle of it, so the plate holds 4000 - pi 6.25 10. The features after the bar are left unbuilt while all
three stay listed, the rollback is one undo step the history takes back and puts on again, and the bar survives a save.
The plate's volume is held to 1e-3. The file check saves its part to rollback.3mf in a temporary folder; the last
design is left unsaved. Exits 0 when every check passes.
"""

import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402

# The tolerance the entry decides by: volumes to 1e-3.
VOL_T = 1e-3


def cad(client, tool, **args):
    """A Design command: the call with its job followed to its end, which is the reply the entry reads."""
    return client.await_job(client.call("tool_call", _timeout=600, tool=tool, args=args))


def undo(client):
    """One step back in the design history."""
    return client.call_command("undo", history="design")


def redo(client):
    """One step forward in the design history."""
    return client.call_command("redo", history="design")


def state(client):
    """The design as the entry's "State": the feature types, the body count, the undo_depth and the redo_depth, the
    rollback_index the history bar stands at, and with a body its volume. volume is None when the design holds no
    body."""
    scene = cad(client, "design_describe")
    out = {"types": [f["type"] for f in scene["features"]], "bodies": len(scene["bodies"]),
           "undo_depth": scene["undo_depth"], "redo_depth": scene["redo_depth"],
           "rollback_index": scene["rollback_index"], "volume": None}
    if out["bodies"]:
        out["volume"] = cad(client, "body_mass_properties", body=0)["volume"]
    return out


def unchanged(test, label, before, after):
    """Checks that a call left the design as it was: the same features, the same body count, the same undo_depth and
    the same redo_depth, the bar where it was, and the same body volume."""
    test.equal(f"{label}: the feature types are as they were", after["types"], before["types"])
    test.equal(f"{label}: the body count is as it was", after["bodies"], before["bodies"])
    test.equal(f"{label}: the undo_depth is as it was", after["undo_depth"], before["undo_depth"])
    test.equal(f"{label}: the redo_depth is as it was", after["redo_depth"], before["redo_depth"])
    test.equal(f"{label}: the rollback_index is as it was", after["rollback_index"], before["rollback_index"])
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


def plate(client):
    """The entry's plate and nothing else: the 20 x 20 rectangle centred at sketch (0, 0) on XY extruded 10, and the
    hole of diameter 5 through the middle of it. Returns the hole's feature index."""
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="rectangle_2_point", p0=[-10, -10], p1=[10, 10])
    sketch = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=sketch, distance=10)
    return cad(client, "solid_hole", diameter=5, through=True)["hole_index"]


def rollback(client, index):
    """The history bar drawn back to `index`, so the features after it are not built. Returns the reply
    feature_rollback gives."""
    return cad(client, "feature_rollback", feature=index)


def scenario_bar(client, test):
    """The plate as built and the bar drawn back over its own history, in the entry's one turn: the fixture, `feature: 1`
    twice and `feature: 0`, then the undos and the redos they answer to, and the bar's own ends."""
    design_start(client)
    plate(client)

    after = state(client)
    test.equal("the plate is three features", len(after["types"]), 3)
    test.equal("the plate leaves one body", after["bodies"], 1)
    test.near("the plate with its hole holds 4000 - pi 6.25 10", after["volume"], 3803.6505, VOL_T)
    test.equal("the bar starts at -1, nothing rolled back", after["rollback_index"], -1)

    before = state(client)
    reply = rollback(client, 1)
    test.equal("rolling back to index 1 reports the bar at 1", reply["rollback_index"], 1)
    test.equal("rolling back to index 1 changes the design", reply["changed"], True)
    after = state(client)
    test.equal("the bar at 1 leaves the three features still listed", len(after["types"]), 3)
    test.near("the bar at 1 holds the plate without its hole", after["volume"], 4000, VOL_T)
    test.equal("rolling back to index 1 is one step to undo", after["undo_depth"], before["undo_depth"] + 1)

    reply = rollback(client, 1)
    test.equal("rolling back to index 1 again changes nothing", reply["changed"], False)
    after = state(client)
    test.equal("rolling back to index 1 again is no step to undo", after["undo_depth"], before["undo_depth"] + 1)

    rollback(client, 0)
    after = state(client)
    test.equal("the bar at 0 leaves the three features still listed", len(after["types"]), 3)
    test.equal("the bar at 0 leaves no body", after["bodies"], 0)
    test.equal("the design at 0 holds no volume", after["volume"], None)

    undo(client)
    after = state(client)
    test.equal("the first undo puts the bar back at 1", after["rollback_index"], 1)
    test.near("the bar at 1 holds the plate without its hole", after["volume"], 4000, VOL_T)

    undo(client)
    after = state(client)
    test.equal("the second undo puts the bar back at -1", after["rollback_index"], -1)
    test.near("the bar at -1 holds the whole plate", after["volume"], 3803.6505, VOL_T)

    redo(client)
    after = state(client)
    test.equal("the first redo puts the bar forward to 1", after["rollback_index"], 1)
    test.near("the bar at 1 holds the plate without its hole", after["volume"], 4000, VOL_T)

    redo(client)
    after = state(client)
    test.equal("the second redo puts the bar forward to 0", after["rollback_index"], 0)
    test.equal("the bar at 0 leaves no body", after["bodies"], 0)

    rollback(client, -1)
    after = state(client)
    test.near("the bar back at -1 holds the whole plate", after["volume"], 3803.6505, VOL_T)

    reply = rollback(client, 2)
    test.equal("rolling back to the last feature leaves the bar at -1", reply["rollback_index"], -1)


def scenario_file(client, test):
    """The part saved to rollback.3mf and read back out of it: the bar where the file left it."""
    design_start(client)
    plate(client)
    rollback(client, 1)
    before = state(client)
    test.near("the bar before the file", before["volume"], 4000, VOL_T)

    path = os.path.join(tempfile.mkdtemp(prefix="orca-mcp-rollback-"), "rollback.3mf")
    client.call("project_save", path=path, overwrite=True)
    client.call("project_new", discard_changes=True)
    client.call("project_open", path=path, discard_changes=True)

    after = state(client)
    test.equal("the file holds the same features", after["types"], before["types"])
    test.equal("the file holds the same body count", after["bodies"], before["bodies"])
    test.near("the file holds the same volume", after["volume"], 4000, VOL_T)
    test.equal("the file holds the bar at 1", after["rollback_index"], 1)

    rollback(client, -1)
    after = state(client)
    test.near("the bar opened back at -1 holds the whole plate", after["volume"], 3803.6505, VOL_T)


def scenario_refused(client, test):
    """The two indices the entry refuses, each of which leaves the plate as it was."""
    design_start(client)
    plate(client)
    before = state(client)
    test.refused("the index past the last feature is refused as an invalid argument",
                 lambda: cad(client, "feature_rollback", feature=3), code="invalid_argument",
                 words="feature out of range")
    unchanged(test, "the refused index 3", before, state(client))
    test.refused("the index below the schema's minimum is refused as an invalid argument",
                 lambda: cad(client, "feature_rollback", feature=-2), code="invalid_argument")
    unchanged(test, "the refused index -2", before, state(client))


def scenario_rebuild_fails(client, test):
    """A bar position whose history cannot be built: the plate's hole after a cut that took the material it drills. The
    call is refused and leaves the bar, the undo history and the redo branch as they were."""
    design_start(client)
    plate(client)
    rollback(client, 1)
    cad(client, "sketch_create", plane="XY")
    cad(client, "sketch_draw", type="rectangle_2_point", p0=[-8, -8], p1=[8, 8])
    sketch = cad(client, "sketch_finish")["sketch_index"]
    cad(client, "solid_extrude", sketch=sketch, distance=10, operation="cut")
    rollback(client, 1)
    undo(client)   # leaves one step to redo: a refused rollback must not drop it
    before = state(client)
    test.equal("the bar stands before the hole", before["rollback_index"], 3)
    test.equal("there is a step to redo", before["redo_depth"], 1)
    test.refused("a bar position that cannot be rebuilt is refused", lambda: rollback(client, -1),
                 code="invalid_argument", words="hole removed no material")
    after = state(client)
    unchanged(test, "the refused rollback", before, after)
    test.equal("the refused rollback leaves the bar", after["rollback_index"], 3)
    test.equal("the refused rollback keeps the redo branch", after["redo_depth"], 1)


def main():
    client, _ = orca_mcp.session_client()
    client.exact_numbers = True
    checks.start(client)
    cad_gui.reset_switches(client)
    test = checks.Checks()
    # scenario() runs its scenario with no argument, so each one's client and Checks are bound here.
    test.scenario("the plate and the bar drawn back over it", lambda: scenario_bar(client, test))
    test.scenario("the bar read back out of rollback.3mf", lambda: scenario_file(client, test))
    test.scenario("the bar's two refusals", lambda: scenario_refused(client, test))
    test.scenario("a bar position that cannot be rebuilt", lambda: scenario_rebuild_fails(client, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
