#!/usr/bin/env python3
"""The 3D views' own round buttons, sliders and menus, which ImGui draws, driven by the refs widget_list gives them,
and the Preview's view state app_state and view_set give, as the test_canvas_toolbar entry of
tools/mcp/test-entries/gui_tools.md designs them.

    tools/mcp/orca_mcp.py launch
    tools/mcp/test_canvas_toolbar.py

Exits 0 when every check passes.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import orca_mcp  # noqa: E402
from checks import GENERIC_PLA, KLIPPER, KLIPPER_STD, WINDOW_SIZE, Checks, run, start, until, wait  # noqa: E402

ADD_CUBE = "orca_command:add_primitive_cube:orca"
START = {"printer": KLIPPER, "process": KLIPPER_STD, "filaments": [GENERIC_PLA]}
CANVAS_MENU = ["3D Navigator", "Zoom button", "Axes", "Gridlines", "Overhangs", "Outline", "Wireframe", "X-Ray",
               "Realistic View", "Perspective", "Focus mode", "Center of mass", "Labels"]
FIXED = {"3D Navigator": True, "Axes": True, "Gridlines": True, "Perspective": True,
         "Overhangs": False, "Outline": False, "Wireframe": False, "Labels": False}
PREVIEW_MENU = ["Solid model while dragging", "Shell only while dragging", "Dim lower layers", "G-code window"]
PREVIEW_DISABLED = ["Overhangs", "Outline", "Wireframe", "X-Ray", "Focus mode", "Labels"]
BASELINE_VIEW = {"gridlines": True, "axes": True, "navigator": True, "gcode_window": True, "labels": False,
                 "overhangs": False, "outline": False, "wireframe": False, "projection": "perspective",
                 "one_layer": False, "idex_toolhead": True}
LAYERS = 125  # the Add Cube action's 25 mm cube at 0.2 mm layers
NOTICE = "Canvas toolbar test notice"
SPACED = NOTICE.replace(" ", "  ", 1)

# One widget_list line: [ref] kind "label" = "value" (class) name=... [flags] @x,y wxh
LINE = re.compile(r'^ *\[(?P<ref>[^\]]*)\] (?P<kind>\w+)(?: "(?P<label>.*?)")?(?: = "(?P<value>.*?)")?'
                  r'(?: \((?P<cls>[^()]*)\))?(?: name=(?P<name>.*?))?(?: option=\S+)?(?: in ".*?")?'
                  r'(?P<flags>(?: \[[^\]]*\])*)(?: @(?P<x>-?\d+),(?P<y>-?\d+) (?P<w>\d+)x(?P<h>\d+))?$')


def main():
    client, _session = orca_mcp.session_client()
    t = Checks()

    def windows():
        """The ImGui windows widget_list lists, in order: {label: {"items": [item], "texts": [text], "rect"}}, an item
        as {key: its name, else its label; cls, value, checked: True, False or None, disabled, ref, rect}."""
        _, texts = client.call_with_text("widget_list", target="main", include_menus=False, include_web=False,
                                         max_nodes=3000)
        out, current = {}, None
        for line in (texts[0] if texts else "").splitlines():
            m = LINE.match(line)
            if not m:
                current = None
                continue
            n = m.groupdict()
            rect = None if n["x"] is None else (int(n["x"]), int(n["y"]), int(n["w"]), int(n["h"]))
            if n["kind"] == "imgui_window":
                current = out.setdefault(n["label"] or "", {"items": [], "texts": [], "rect": rect})
            elif current is not None and n["kind"] == "text":
                current["texts"].append(n["label"] or "")
            elif current is not None and n["kind"] == "imgui":
                flags = n["flags"] or ""
                current["items"].append({
                    "key": n["name"] or n["label"] or "", "cls": n["cls"], "value": n["value"],
                    "checked": True if "[checked]" in flags else False if "[unchecked]" in flags else None,
                    "disabled": "[disabled]" in flags, "ref": n["ref"], "rect": rect})
            else:
                current = None
        return out

    def items(window):
        found = windows().get(window)
        return None if found is None else found["items"]

    def item(window, key):
        for i in items(window) or []:
            if i["key"] == key:
                return i
        return None

    def view():
        return client.call("app_state")["view"]

    def preview():
        return client.call("app_state").get("preview") or {}

    def notices():
        return [{"text": n["text"], "level": n["level"]} for n in client.call("app_state")["notifications"]
                if n["text"] == NOTICE]

    def click(target):
        return client.call("widget_click", target=target)

    def ref(window, key):
        found = item(window, key)
        if found is None:
            raise RuntimeError(f"{window!r} lists no {key!r}: {items(window)}")
        return {"ref": found["ref"]}

    def close_menus():
        client.call("mouse_gesture", action="click", x=800, y=150)

    def states(window, keys):
        listed = {i["key"]: i["checked"] for i in items(window) or []}
        return {k: listed.get(k) for k in keys}

    def inside(a, b):
        """Whether rectangle a's centre lies in rectangle b."""
        if a is None or b is None:
            return False
        x, y = a[0] + a[2] / 2, a[1] + a[3] / 2
        return b[0] <= x < b[0] + b[2] and b[1] <= y < b[1] + b[3]

    def panel():
        return any(i["key"] == "Follow camera" for w in windows().values() for i in w["items"])

    def detail_mode():
        return client.call("preferences_get", keys=["preview_reduced_detail_mode"])["items"][0]["value"]

    def dim_layers():
        return client.call("preferences_get", keys=["preview_dim_previous_layers"])["items"][0]["value"]

    def started(name):
        t.equal(f"{name}: the start's presets", start(client), START)
        t.equal(f"{name}: the window", client.call("app_state")["window"].get("size"), WINDOW_SIZE)
        now = view()
        t.equal(f"{name}: the baseline's view", {k: now.get(k) for k in BASELINE_VIEW}, BASELINE_VIEW)
        prefs = {i["key"]: i["value"] for i in client.call(
            "preferences_get", keys=["preview_reduced_detail_mode", "preview_dim_previous_layers"])["items"]}
        t.equal(f"{name}: the Preview menu's preferences", prefs,
                {"preview_reduced_detail_mode": "off", "preview_dim_previous_layers": False})

    def prepare():
        s = "prepare"
        started(s)
        # 1
        toolbar = items("Canvas Toolbar") or []
        keys = [i["key"] for i in toolbar]
        zoom = "Zoom to fit" in keys
        t.equal(f"{s} 1: the canvas toolbar's buttons", [k for k in keys if k != "Zoom to fit"], ["Section view", "Canvas menu"])
        t.check(f"{s} 1: Zoom to fit, when shown, is between them", not zoom or keys.index("Zoom to fit") == 1, keys)
        t.equal(f"{s} 1: Section view is an unchecked button",
                {k: item("Canvas Toolbar", "Section view")[k] for k in ("cls", "checked")}, {"cls": "button", "checked": False})
        t.equal(f"{s} 1: no canvas menu", items("Canvas menu"), None)
        # 2
        click(ref("Canvas Toolbar", "Canvas menu"))
        menu = items("Canvas menu") or []
        t.equal(f"{s} 2: the canvas menu's items", [i["key"] for i in menu], CANVAS_MENU)
        t.equal(f"{s} 2: each a checkbox, none disabled", {(i["cls"], i["disabled"]) for i in menu}, {("checkbox", False)})
        t.equal(f"{s} 2: the baseline's states", states("Canvas menu", FIXED), FIXED)
        t.equal(f"{s} 2: Zoom button follows the toolbar", item("Canvas menu", "Zoom button")["checked"], zoom)
        # 3
        click(ref("Canvas menu", "Gridlines"))
        t.equal(f"{s} 3: gridlines off", view()["gridlines"], False)
        t.equal(f"{s} 3: the menu still open, Gridlines unchecked", states("Canvas menu", FIXED), dict(FIXED, Gridlines=False))
        # 4
        reply = client.call("widget_set_value", target=ref("Canvas menu", "Gridlines"), value=True)
        t.equal(f"{s} 4: the reply", reply.get("checked"), True)
        t.equal(f"{s} 4: gridlines on", view()["gridlines"], True)
        t.equal(f"{s} 4: Gridlines checked", item("Canvas menu", "Gridlines")["checked"], True)
        # 5, 6
        axes = {"imgui": "Axes", "window": "Canvas menu"}
        click(axes)
        t.equal(f"{s} 5: axes off", view()["axes"], False)
        t.equal(f"{s} 5: Axes unchecked", item("Canvas menu", "Axes")["checked"], False)
        reply = client.call("widget_set_value", target=axes, value=True)
        t.equal(f"{s} 6: the reply", reply.get("checked"), True)
        t.equal(f"{s} 6: axes on", view()["axes"], True)
        t.equal(f"{s} 6: the baseline's states", states("Canvas menu", FIXED), FIXED)
        # 7
        close_menus()
        t.equal(f"{s} 7: the menu closed", items("Canvas menu"), None)
        # 8 to 12
        section = ref("Canvas Toolbar", "Section view")
        for step, call, button, cut in ((8, ("widget_set_value", True), True, True), (9, ("view_set", False), True, False),
                                        (10, ("view_set", True), True, True), (11, ("widget_set_value", False), False, True),
                                        (12, ("view_set", False), False, False)):
            tool, value = call
            if tool == "widget_set_value":
                reply = client.call(tool, target=section, value=value)
                t.equal(f"{s} {step}: the reply", reply.get("checked"), value)
            else:
                run(client, tool, section={"on": value})
            t.equal(f"{s} {step}: Section view's state", item("Canvas Toolbar", "Section view")["checked"], button)
            t.equal(f"{s} {step}: the panel", panel(), button)
            t.equal(f"{s} {step}: the section view", view()["section"]["on"], cut)
        # 13, 14
        for step, on in ((13, False), (14, True)):
            reply = run(client, "view_set", idex_toolhead=on)
            t.equal(f"{s} {step}: the reply", reply.get("idex_toolhead"), on)
            t.equal(f"{s} {step}: app_state", view()["idex_toolhead"], on)
        # 15
        t.refused(f"{s} 15: belt_raw_gcode without a belt printer's G-code",
                  lambda: client.call("view_set", tab="prepare", belt_raw_gcode=True), words="for a belt printer's G-code")
        t.equal(f"{s} 15: belt_raw_gcode", view()["belt_raw_gcode"], None)
        t.equal(f"{s} 15: the tab", client.call("app_state")["tab"], "prepare")
        # 16
        t.refused(f"{s} 16: one_layer with nothing sliced",
                  lambda: client.call("view_set", tab="prepare", one_layer=True), words="need the Preview's toolpaths")
        t.equal(f"{s} 16: one_layer", view()["one_layer"], False)

    def preview_scenario():
        s = "preview"
        started(s)
        run(client, "dialog_auto_answer", rules=[{"match": "Uniform scale", "button": "ok"}])
        client.await_job(client.call("action_run", id=ADD_CUBE), timeout=60)
        wait(client, "idle")
        # A selected object's info notification stays as long as it is selected.
        run(client, "object_select", none=True)
        run(client, "plate_slice")
        # A new slice can keep the layer range an earlier one showed.
        run(client, "view_set", tab="preview")
        wait(client, "idle")
        run(client, "view_set", layer_range=[1, LAYERS])
        p = preview()
        t.equal(f"{s}: the start's layers", {k: p.get(k) for k in ("layer_count", "layers")},
                {"layer_count": LAYERS, "layers": [1, LAYERS]})
        t.equal(f"{s}: one layer mode off", view()["one_layer"], False)
        # 1
        t.equal(f"{s} 1: the preview toolbar", [(i["key"], i["cls"], i["checked"]) for i in items("Preview Toolbar") or []],
                [("One layer mode", "button", False), ("Preview menu", "button", None)])
        t.equal(f"{s} 1: the layers slider", [(i["key"], i["cls"], i["value"]) for i in items("Layers slider") or []],
                [("Layers", "slider", f"1-{LAYERS}")])
        moves, p = items("Moves slider") or [], preview()
        shown = p.get("moves") or [None, None]
        t.equal(f"{s} 1: the moves slider", [(i["key"], i["cls"], i["value"]) for i in moves],
                [("Moves", "slider", str(shown[0]))])
        t.check(f"{s} 1: at the top layer's last move", isinstance(shown[1], int) and shown[1] > 1 and shown[0] == shown[1] - 1,
                shown)
        # 2
        run(client, "view_set", layer=100)
        click(ref("Preview Toolbar", "One layer mode"))
        t.equal(f"{s} 2: one layer mode on", view()["one_layer"], True)
        t.equal(f"{s} 2: the layers", preview()["layers"], [100, 100])
        t.equal(f"{s} 2: the button checked", item("Preview Toolbar", "One layer mode")["checked"], True)
        t.equal(f"{s} 2: the slider", item("Layers slider", "Layers")["value"], "100-100")
        # 3
        reply = run(client, "view_set", one_layer=False)
        t.equal(f"{s} 3: the reply", reply.get("one_layer"), False)
        t.equal(f"{s} 3: one layer mode off", view()["one_layer"], False)
        t.equal(f"{s} 3: the layers", preview()["layers"], [1, LAYERS])
        t.equal(f"{s} 3: the button unchecked", item("Preview Toolbar", "One layer mode")["checked"], False)
        t.equal(f"{s} 3: the slider", item("Layers slider", "Layers")["value"], f"1-{LAYERS}")
        # 4
        reply = run(client, "view_set", moves=0)
        count = (reply.get("moves") or [None, None])[1]
        t.equal(f"{s} 4: the reply", reply.get("moves"), [0, preview()["moves"][1]])
        t.equal(f"{s} 4: app_state", preview()["moves"], [0, count])
        t.equal(f"{s} 4: the slider", item("Moves slider", "Moves")["value"], "0")
        # 5
        t.refused(f"{s} 5: moves past the last", lambda: client.call("view_set", moves=count),
                  words="past the top layer's last move")
        t.refused(f"{s} 5: moves with the layers", lambda: client.call("view_set", layer=60, moves=0),
                  words="Give moves in a call without layer")
        t.refused(f"{s} 5: moves with belt_raw_gcode", lambda: client.call("view_set", belt_raw_gcode=False, moves=0),
                  words="Give moves in a call without belt_raw_gcode")
        t.equal(f"{s} 5: the layers", preview()["layers"], [1, LAYERS])
        t.equal(f"{s} 5: app_state", preview()["moves"], [0, count])
        # 6
        run(client, "view_set", layer=60)
        slider = item("Moves slider", "Moves")
        p = preview()
        t.equal(f"{s} 6: the layers", p["layers"], [1, 60])
        t.check(f"{s} 6: at the new top layer's last move", p["moves"][0] == p["moves"][1] - 1, p["moves"])
        t.equal(f"{s} 6: the slider", slider and slider["value"], str(p["moves"][0]))
        # 7
        click(ref("Preview Toolbar", "Preview menu"))
        menu = items("Preview menu") or []
        t.equal(f"{s} 7: the preview menu's items", [i["key"] for i in menu], PREVIEW_MENU)
        t.equal(f"{s} 7: each a checkbox, none disabled", {(i["cls"], i["disabled"]) for i in menu}, {("checkbox", False)})
        t.equal(f"{s} 7: the states", states("Preview menu", PREVIEW_MENU),
                {"Solid model while dragging": False, "Shell only while dragging": False, "Dim lower layers": False,
                 "G-code window": True})
        # 8, 9
        click(ref("Preview menu", "G-code window"))
        t.equal(f"{s} 8: the G-code window off", view()["gcode_window"], False)
        t.equal(f"{s} 8: the menu still open, unchecked", item("Preview menu", "G-code window")["checked"], False)
        reply = client.call("widget_set_value", target=ref("Preview menu", "G-code window"), value=True)
        t.equal(f"{s} 9: the reply", reply.get("checked"), True)
        t.equal(f"{s} 9: the G-code window on", view()["gcode_window"], True)
        # 10
        close_menus()
        t.equal(f"{s} 10: the preview menu closed", items("Preview menu"), None)
        click(ref("Canvas Toolbar", "Canvas menu"))
        menu = items("Canvas menu") or []
        t.equal(f"{s} 10: the canvas menu's items", [i["key"] for i in menu], CANVAS_MENU)
        t.equal(f"{s} 10: the disabled ones", [i["key"] for i in menu if i["disabled"]], PREVIEW_DISABLED)
        t.equal(f"{s} 10: the baseline's states", states("Canvas menu", FIXED), FIXED)
        # 11
        t.refused(f"{s} 11: a disabled item", lambda: click(ref("Canvas menu", "Overhangs")), words="is disabled")
        t.equal(f"{s} 11: overhangs", view()["overhangs"], False)
        # 12
        t.refused(f"{s} 12: belt_raw_gcode without a belt printer's G-code",
                  lambda: client.call("view_set", belt_raw_gcode=True), words="for a belt printer's G-code")
        t.equal(f"{s} 12: belt_raw_gcode", view()["belt_raw_gcode"], None)
        # 13
        close_menus()
        t.equal(f"{s} 13: the canvas menu closed", items("Canvas menu"), None)
        # 14
        # Waits in the listing, which also lists the notifications without text that app_state leaves out.
        try:
            until(lambda: not [w for w in windows() if w.startswith("!!Ntfctn")], "no notification is shown")
        except TimeoutError as e:
            t.check(f"{s} 14: the earlier notifications go", False, str(e))
        reply = run(client, "app_notify", text=NOTICE, level="warning")
        t.equal(f"{s} 14: the reply", reply, {"shown": NOTICE, "level": "warning"})
        t.equal(f"{s} 14: app_state", notices(), [{"text": NOTICE, "level": "warning"}])
        listed = {label: w for label, w in windows().items() if label.startswith("!!Ntfctn") and NOTICE in w["texts"]}
        t.equal(f"{s} 14: one notification window holds it", len(listed), 1)
        label, note = next(iter(listed.items()), (None, {"items": [], "rect": None}))
        t.check(f"{s} 14: with its Close button", any(i["key"] == "Close" and i["cls"] == "button" for i in note["items"]),
                note["items"])
        # 15, 16, 17
        click(ref("Preview Toolbar", "Preview menu"))
        t.equal(f"{s} 15: the preview menu's items", [i["key"] for i in items("Preview menu") or []], PREVIEW_MENU)
        dim = item("Preview menu", "Dim lower layers")
        t.check(f"{s} 15: Dim lower layers' centre is over the notification", inside(dim and dim["rect"], note["rect"]),
                (dim, note["rect"]))
        try:
            click({"ref": dim["ref"]})
            t.check(f"{s} 16: nothing covers the item", True)
        except orca_mcp.McpError as e:
            t.check(f"{s} 16: nothing covers the item", False, str(e))
        t.equal(f"{s} 16: the preference", dim_layers(), True)
        t.equal(f"{s} 16: Dim lower layers checked", item("Preview menu", "Dim lower layers")["checked"], True)
        reply = client.call("widget_set_value", target=ref("Preview menu", "Dim lower layers"), value=False)
        t.equal(f"{s} 17: the reply", reply.get("checked"), False)
        t.equal(f"{s} 17: the preference", dim_layers(), False)
        # 18, 19
        for step, on, mode in ((18, True, "solid"), (19, False, "off")):
            reply = client.call("widget_set_value", target=ref("Preview menu", "Solid model while dragging"), value=on)
            t.equal(f"{s} {step}: the reply", reply.get("checked"), on)
            t.equal(f"{s} {step}: the preference", detail_mode(), mode)
            t.equal(f"{s} {step}: the item's state", item("Preview menu", "Solid model while dragging")["checked"], on)
        close_menus()
        t.equal(f"{s} 19: the preview menu closed", items("Preview menu"), None)
        # 20
        click({"imgui_name": "Close", "window": label})
        try:
            until(lambda: notices() == [], "the notice is closed")
            t.check(f"{s} 20: the notice is closed", True)
        except TimeoutError as e:
            t.check(f"{s} 20: the notice is closed", False, str(e))
        # 21
        for text in (" ", "\t\r\n"):
            t.refused(f"{s} 21: text {text!r}", lambda: client.call("app_notify", text=text), words="text is empty")
        t.equal(f"{s} 21: no notice", notices(), [])
        # 22
        for field, words in (({"legend": {"No such feature": False}}, "Unknown legend item"),
                             ({"layer_range": [1]}, "layer_range must be [first, last]"),
                             ({"layer_z": 1000}, "is above the top layer")):
            t.refused(f"{s} 22: one_layer with {field}", lambda: client.call("view_set", one_layer=True, **field), words=words)
            t.equal(f"{s} 22: one layer mode after {field}", view()["one_layer"], False)
            t.equal(f"{s} 22: the layers after {field}", preview()["layers"], [1, 60])
        # 23
        run(client, "app_notify", text=NOTICE, level="warning")
        reply = run(client, "app_notify", text=SPACED, level="error")
        t.equal(f"{s} 23: the reply", reply, {"shown": NOTICE, "level": "warning"})
        t.equal(f"{s} 23: app_state", notices(), [{"text": NOTICE, "level": "warning"}])
        t.equal(f"{s} 23: no notice with the spaced text",
                [n for n in client.call("app_state")["notifications"] if n["text"] == SPACED], [])
        # The notification draws the text shown last.
        label = next((w for w, n in windows().items() if w.startswith("!!Ntfctn") and SPACED in n["texts"]), None)
        t.check(f"{s} 23: its window", label is not None)
        click({"imgui_name": "Close", "window": label})
        try:
            until(lambda: notices() == [], "the notice is closed")
            t.check(f"{s} 23: the notice is closed", True)
        except TimeoutError as e:
            t.check(f"{s} 23: the notice is closed", False, str(e))
        def at_last_move(name):
            moves = preview().get("moves") or [None, None]
            t.check(name, isinstance(moves[1], int) and moves[0] == moves[1] - 1, moves)

        # 24
        t.refused(f"{s} 24: moves past an int", lambda: client.call("view_set", moves=4294967296),
                  words="past the top layer's last move")
        at_last_move(f"{s} 24: the moves")
        # 25
        run(client, "view_set", tab="prepare")
        run(client, "plate_add")
        t.equal(f"{s} 25: the new plate selected", client.call("app_state")["plates"], {"count": 2, "current": 1})
        # On the Prepare tab, so the Preview keeps plate 0's toolpaths.
        for field in ({"moves": 0}, {"one_layer": True}):
            t.refused(f"{s} 25: {field} on an unsliced plate", lambda: client.call("view_set", tab="prepare", **field),
                      code="no_layers")
        t.equal(f"{s} 25: no preview", client.call("app_state").get("preview"), None)
        run(client, "plate_select", plate=0)
        run(client, "plate_delete", plate=1)
        t.equal(f"{s} 25: the one plate", client.call("app_state")["plates"], {"count": 1, "current": 0})
        t.equal(f"{s} 25: plate 0's layers", preview().get("layers"), [1, 60])
        at_last_move(f"{s} 25: plate 0's moves")
        t.equal(f"{s} 25: one layer mode off", view()["one_layer"], False)

    wait(client, "ready", 50)
    t.scenario("Prepare's toolbar and menu", prepare)
    t.scenario("the Preview's toolbar, sliders and menus", preview_scenario)
    return t.exit_code()


if __name__ == "__main__":
    sys.exit(main())
