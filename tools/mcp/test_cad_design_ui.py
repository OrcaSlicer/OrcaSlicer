#!/usr/bin/env python3
"""Checks the Design tab's Feature tree and cards as a person drives them: a row dragged onto another, a rename left with
Esc, several rows hidden and deleted at once, the history bar, and a card verb while another card edits a feature.
Its design is the test_cad_design_ui entry of tools/mcp/test-entries/design.md.

    tools/mcp/orca_mcp.py launch --cad
    tools/mcp/test_cad_design_ui.py
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cad_gui  # noqa: E402
import checks  # noqa: E402
import orca_mcp  # noqa: E402
from cad_gui import until  # noqa: E402


def design(gui):
    return gui.cad("design_describe")


def names(gui):
    return [f["name"] for f in design(gui)["features"]]


def fresh(gui, sketches=0):
    """A new design with `sketches` small squares, each a Sketch feature of its own. Returns the feature names."""
    gui.client.call("project_new", discard_changes=True)
    gui.cad("design_new", discard_changes=True)
    for i in range(sketches):
        gui.cad("sketch_create", plane="XY")
        gui.cad("sketch_draw", type="rectangle_2_point", p0=[30 * i, 0], p1=[30 * i + 10, 10])
        gui.cad("sketch_finish")
    gui.show_design()
    return names(gui)


def item(gui, name):
    return next((w for w in gui.widgets() if w.kind in ("imgui", "text") and name in (w.label, w.name) and w.rect), None)


def middle(gui, name):
    """The canvas point on the left part of the ImGui item `name`, where a row's text is."""
    x, y, w, h = until(lambda: item(gui, name)).rect
    return round(x + min(w / 2, 60)), round(y + h / 2)


def drag(gui, source, onto):
    (x, y), (u, v) = middle(gui, source), middle(gui, onto)
    gui.gesture(action="drag", x=x, y=y, to=[u, v], steps=8)
    gui.settle()


def float_tree(gui, on):
    """The Feature tree drawn on the canvas (the only one that drags rows and selects several), or back in the sidebar."""
    if on and not item(gui, "Dock"):
        gui.row_menu(names(gui)[0], "Draw the tree on the canvas")
        until(lambda: item(gui, "Dock"))
    elif not on:
        gui._imgui_click("Dock")
        until(lambda: not item(gui, "Dock"))
    gui.settle()


def scenario_reorder(gui, test):
    a, b = fresh(gui, sketches=2)
    before = design(gui)["undo_depth"]
    drag(gui, b, a)
    test.equal("a row dragged onto the first one moves there", names(gui), [b, a])
    test.equal("the move is one undo step", design(gui)["undo_depth"], before + 1)


def scenario_rename_escape(gui, test):
    a, = fresh(gui, sketches=1)
    before = design(gui)["undo_depth"]
    gui._imgui_click(a)
    gui.canvas_keys("F2")
    test.check("Rename opens the row's field", until(lambda: item(gui, "rename")) is not None)
    gui.keys("x")
    gui.keys("Escape")
    test.check("Esc closes the field", until(lambda: item(gui, "rename") is None))
    test.equal("the name is as it was", names(gui), [a])
    test.equal("nothing was added to the history", design(gui)["undo_depth"], before)


def scenario_batch(gui, test):
    a, b, c = fresh(gui, sketches=3)
    before = design(gui)["undo_depth"]
    gui._imgui_click(a)
    gui._imgui_click(b, modifiers=["ctrl"])
    gui._imgui_click(b, button="right")
    until(lambda: item(gui, "Delete"))
    gui._imgui_click("Delete")
    gui.settle()
    test.equal("Delete from the menu of one of two selected rows deletes both", names(gui), [c])
    test.equal("the two deletions are one undo step", design(gui)["undo_depth"], before + 1)
    gui.client.call_command("undo", history="design")
    test.equal("one undo brings both back", names(gui), [a, b, c])


def scenario_history_bar(gui, test):
    a, b = fresh(gui, sketches=2)
    before = design(gui)["undo_depth"]
    drag(gui, "bar", b)
    test.equal("the bar dragged above the last row rolls back to the first", design(gui)["rollback_index"], 0)
    test.equal("the roll back is one undo step", design(gui)["undo_depth"], before + 1)
    gui.client.call_command("undo", history="design")
    test.equal("undo puts the bar back at the end", design(gui)["rollback_index"], -1)


def scenario_verb_while_editing(gui, test):
    a, = fresh(gui, sketches=1)
    gui.cad("solid_extrude", sketch=0, distance=10)
    extrude = names(gui)[-1]
    volume = gui.cad("body_mass_properties", body=0)["volume"]
    gui.row_action(extrude, "Edit")
    gui.settle()
    gui.canvas_keys("Shift+K")   # Shell, while the Extrude's card is open
    gui.settle()
    gui.confirm()
    feats = design(gui)["features"]
    test.equal("Confirm adds a Shell after the edited Extrude, which stays one",
               [f["type"] for f in feats], ["Sketch", "Extrude", "Shell"])
    test.check("the body was hollowed", gui.cad("body_mass_properties", body=0)["volume"] < volume)


def on_the_canvas_tree(gui, scenario, test):
    fresh(gui, sketches=1)
    float_tree(gui, True)
    try:
        scenario(gui, test)
    finally:
        float_tree(gui, False)


def main():
    client, _ = orca_mcp.session_client()
    checks.start(client)
    cad_gui.reset_switches(client)
    gui = cad_gui.CadGui(client)
    test = checks.Checks()
    test.scenario("a Feature tree row dragged onto another", lambda: on_the_canvas_tree(gui, scenario_reorder, test))
    test.scenario("a rename left with Esc", lambda: scenario_rename_escape(gui, test))
    test.scenario("two rows deleted at once", lambda: on_the_canvas_tree(gui, scenario_batch, test))
    test.scenario("the history bar dragged", lambda: on_the_canvas_tree(gui, scenario_history_bar, test))
    test.scenario("a card verb while a card edits a feature", lambda: scenario_verb_while_editing(gui, test))
    return test.exit_code()


if __name__ == "__main__":
    sys.exit(main())
