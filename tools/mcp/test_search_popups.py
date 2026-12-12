#!/usr/bin/env python3
"""Checks that a click opens the sidebar's two search popups, the settings search and the object list's, and that they
stay open while calls list them, capture the main window and type into their fields, until Escape sent to the popup
closes them. Its design is the test_search_popups entry of tools/mcp/test-entries/gui_tools.md.

    tools/mcp/orca_mcp.py launch
    tools/mcp/test_search_popups.py [--out DIR]

On Windows each popup closes itself as it opens unless the pointer is over its field or the panel it opened from, so
the test parks the system pointer at (0, 0), away from the sidebar, before it clicks.
The pictures go to --out, else to a new temporary folder. Exits 0 when every check passes.
"""

import argparse
import os
import re
import struct
import sys
import tempfile
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import orca_mcp  # noqa: E402
from checks import GENERIC_PLA, KLIPPER, KLIPPER_STD, Checks, objects, park_pointer, start, until  # noqa: E402

SETTINGS = "Search in preset"
OBJECTS = "Search plate, object and part."
# GTK puts each search's field inside its popup (the __WXGTK__ branches of Search.cpp); elsewhere it is the sidebar's.
FIELD_IN_POPUP = sys.platform.startswith("linux")
# A widget_list line: ref, kind, label, value, class, the flags, then the box.
LINE = re.compile(r'^\s*\[(?P<ref>\w+)\] (?P<kind>\w+)(?: "(?P<label>(?:[^"\\]|\\.)*)")?(?: = "(?P<value>(?:[^"\\]|\\.)*)")?'
                  r'(?: \((?P<cls>[^)]*)\))?(?P<flags>.*?)(?: @(?P<x>-?\d+),(?P<y>-?\d+) (?P<w>\d+)x(?P<h>\d+))?$')


class SearchPopupsTest:
    def __init__(self, client, session, out):
        self.c = client
        self.session = session
        self.out = out
        self.t = Checks()
        self.scale = None  # SCALE: the first picture's pixels per unit of widget_list's boxes

    # ---- Reads ----

    def listing(self, **args):
        """The nodes widget_list gives for `args`, each a dict of LINE's fields, the box as ints."""
        _, texts = self.c.call_with_text("widget_list", **args)
        nodes = []
        for line in "\n".join(texts).splitlines():
            m = LINE.match(line)
            if m:
                n = m.groupdict()
                for k in ("x", "y", "w", "h"):
                    n[k] = int(n[k]) if n[k] is not None else None
                n["value"] = n["value"] or ""
                nodes.append(n)
        return nodes

    def popups(self):
        """The popups widget_list lists, as (class, box): its nodes of kind popup, not what each holds."""
        return [(n["cls"], (n["x"], n["y"], n["w"], n["h"])) for n in self.listing(target="popup") if n["kind"] == "popup"]

    def popup_fields(self):
        return [n for n in self.listing(target="popup") if n["cls"] == "TextInput"]

    def node(self, label, kind):
        """The one shown node of the main window with that kind and label, or None."""
        found = [n for n in self.listing(target="main", query=label) if n["kind"] == kind and n["label"] == label]
        if len(found) > 1:
            raise AssertionError(f"{len(found)} {kind} nodes named {label!r}")
        return found[0] if found else None

    def by_class(self, cls):
        found = [n for n in self.listing(target="main", query=cls) if n["cls"] == cls]
        return found[0] if found else None

    def combo(self):
        """The process preset row's TabPresetComboBox, or None."""
        return self.by_class("TabPresetComboBox")

    def canvas(self):
        """The 3D view shown, OrcaSceneCanvas, or None."""
        found = [n for n in self.listing(target="main", query="OrcaSceneCanvas") if n["cls"] == "wxGLCanvas"]
        return found[0] if found else None

    def field(self, label):
        """FIELD_S or FIELD_O: the sidebar's field by its hint, or under GTK the one text field of the popup."""
        if not FIELD_IN_POPUP:
            return {"label": label}
        fields = self.popup_fields()
        if len(fields) != 1:
            raise AssertionError(f"the popup lists {len(fields)} text fields")
        return fields[0]["ref"]

    def field_value(self, label):
        """The value of the field `field()` names, or None when it is not listed."""
        if FIELD_IN_POPUP:
            fields = self.popup_fields()
            return fields[0]["value"] if len(fields) == 1 else None
        n = self.node(label, "text")
        return None if n is None else n["value"]

    def shot(self, name):
        """The main window's screenshot, saved as OUT/<name>.png, decoded to (width, height, channels, rows)."""
        path = os.path.join(self.out, name + ".png")
        self.c.call("window_screenshot", target="main", include_image=False, save_path=path, overwrite=True)
        picture = png_pixels(path)
        if self.scale is None:
            # 1 on Windows, where wx's units are the screen's pixels; the display's scale where they are logical.
            self.scale = round(picture[0] / self.main_window()["width"] * 4) / 4
            print(f"pictures at {self.scale} px a unit", flush=True)
        return picture

    def main_window(self):
        return next(w for w in self.c.call("window_list")["items"] if w["kind"] == "main")

    def px(self, b):
        """A widget_list box (x, y, w, h) in the picture's pixels."""
        return tuple(round(v * self.scale) for v in b)

    def crop(self, popup):
        """CROP's right edge in pixels: the 3D view's left edge or the popup's right one, whichever is further right."""
        window_x = self.main_window()["x"]
        canvas = self.canvas()
        return round(max(canvas["x"] if canvas else 0, popup[0] + popup[2] - window_x) * self.scale)

    def drawn(self, popup, changed, top):
        """Whether `changed`, a box(), covers the popup's size and starts no higher than `top` less 2 px."""
        w, h = self.px(popup[2:])
        return changed is not None and changed[2] >= w - 2 and changed[3] >= h - 2 and changed[1] >= round(top * self.scale) - 2

    def wait_popup(self, cls):
        """Waits for a popup, then for the app to be idle, checks that one `cls` popup is open then, and returns its
        box, or None."""
        until(lambda: self.popups(), "a popup is listed")
        self.c.call("app_wait", **{"for": "idle"})
        shown = self.popups()
        self.t.equal(f"one {cls} stays open once the app is idle", [p[0] for p in shown], [cls])
        return shown[0][1] if len(shown) == 1 else None

    # ---- Scenarios ----

    def settings_search(self):
        t = self.t
        t.check("1: the search icon is listed", self.node(SETTINGS, "button") is not None)
        t.check("1: no search field is listed", self.node(SETTINGS, "text") is None)
        row = self.combo()
        t.equal("1: the process preset row", row and row["value"], KLIPPER_STD)
        t.equal("1: no popup", self.popups(), [])
        closed = self.shot("closed")

        t.equal("2: the reply", self.c.call("widget_click", target={"label": SETTINGS}), {"clicked": SETTINGS})
        popup = self.wait_popup("SearchDialog")
        t.check("2: no preset row", self.combo() is None)
        t.check("2: no search icon", self.node(SETTINGS, "button") is None)
        if FIELD_IN_POPUP:
            t.equal("2: the popup's field, empty", [f["value"] for f in self.popup_fields()], [""])
        else:
            field = self.node(SETTINGS, "text")
            t.check("2: the field, empty, takes the preset row",
                    field is not None and field["value"] == "" and row is not None and row["y"] <= field["y"] < row["y"] + row["h"],
                    f"field {field}, row {row}")
        if popup is None or row is None:
            raise AssertionError("no popup or no preset row to measure the pictures by")
        right = self.crop(popup)
        opened = self.shot("open")
        drawn = box(closed, opened, right)
        t.check("3: the popup is drawn from the row down", self.drawn(popup, drawn, row["y"]),
                f"changed {drawn}, popup {self.px(popup)}, row top {row['y']}")

        reply = self.c.call("widget_set_value", target=self.field(SETTINGS), value="brim", submit=False)
        t.equal("4: the reply", reply.get("value"), "brim")
        t.equal("4: the field reads it", self.field_value(SETTINGS), "brim")
        t.equal("4: the popup stays", [p[0] for p in self.popups()], ["SearchDialog"])
        typed = box(opened, self.shot("typed"), right)
        t.check("4: the list changes inside the popup's box", typed is not None and drawn is not None and inside(typed, drawn),
                f"changed {typed}, step 3's box {drawn}")

        reply = self.c.call("keyboard_press", target={"class": "SearchDialog"}, keys="Escape")
        t.equal("5: the reply", reply.get("to"), "SearchDialog")
        t.check("5: the popup closes", reached(lambda: self.popups() == [], "the popup closes"))
        icon = self.node(SETTINGS, "button")
        t.check("5: the search icon is back", icon is not None)
        back = self.combo()
        t.equal("5: the preset row is back", back and back["value"], KLIPPER_STD)
        t.check("5: no search field", self.node(SETTINGS, "text") is None)
        after = box(closed, self.shot("after"), right)
        band = self.px((0, row["y"], right, row["h"]))
        band = (0, band[1], right, band[3])
        t.check("5: the picture is as before outside the preset row", after is None or inside(after, band),
                f"changed {after}, the row's band {band}")
        state = self.c.call("app_state")
        t.equal("5: the process", state["presets"]["process"], KLIPPER_STD)
        t.equal("5: no dialog", state["dialogs"], [])
        modified = [i["name"] for i in self.c.call("preset_list", type="process", limit=500)["items"] if i.get("modified")]
        t.equal("5: no process preset modified", modified, [])

    def object_search(self):
        t = self.t
        for cls, _ in self.popups():
            self.c.call("keyboard_press", target={"class": cls}, keys="Escape")
        until(lambda: self.popups() == [], "the popups left open close")
        self.c.call("object_add_handy_model", model="orca_cube")
        until(lambda: not [j for j in self.c.call("app_state")["jobs"] if j.get("state") == "running"], "the jobs end")
        self.c.call("widget_set_value", target={"class": "SwitchButton", "label": "Process"}, value=True)
        self.c.call("app_wait", **{"for": "idle"})
        start_objects = ([(0, "OrcaCube_v2.drc"), (0, "OrcaPlug_v2.drc")], [])
        t.equal("start: the objects", objects(self.c), start_objects)

        bar = self.node(OBJECTS, "text")
        t.check("6: the search field is listed, enabled and empty",
                bar is not None and bar["value"] == "" and "[disabled]" not in bar["flags"], bar)
        t.equal("6: no popup", self.popups(), [])
        closed = self.shot("closed_o")

        t.equal("7: the reply", self.c.call("widget_click", target={"label": OBJECTS}), {"clicked": OBJECTS})
        popup = self.wait_popup("SearchObjectDialog")
        if FIELD_IN_POPUP:
            side = self.node(OBJECTS, "text")
            t.check("7: the sidebar's field is disabled", side is not None and "[disabled]" in side["flags"], side)
            t.equal("7: the popup's field, empty", [f["value"] for f in self.popup_fields()], [""])
        if popup is None or bar is None:
            raise AssertionError("no popup or no search field to measure the pictures by")

        right = self.crop(popup)
        opened = self.shot("open_o")
        drawn = box(closed, opened, right)
        t.check("8: the popup is drawn from the field down", self.drawn(popup, drawn, bar["y"]),
                f"changed {drawn}, popup {self.px(popup)}, field top {bar['y']}")

        reply = self.c.call("widget_set_value", target=self.field(OBJECTS), value="plug", submit=False)
        t.equal("9: the reply", reply.get("value"), "plug")
        t.equal("9: the field reads it", self.field_value(OBJECTS), "plug")
        t.equal("9: the popup stays", [p[0] for p in self.popups()], ["SearchObjectDialog"])
        typed = box(opened, self.shot("typed_o"), right)
        t.check("9: the list changes inside the popup's box", typed is not None and drawn is not None and inside(typed, drawn),
                f"changed {typed}, step 8's box {drawn}")

        reply = self.c.call("keyboard_press", target={"class": "SearchObjectDialog"}, keys="Escape")
        t.equal("10: the reply", reply.get("to"), "SearchObjectDialog")
        t.check("10: the popup closes", reached(lambda: self.popups() == [], "the popup closes"))
        bar = self.node(OBJECTS, "text")
        t.check("10: the field is listed, enabled and emptied",
                bar is not None and bar["value"] == "" and "[disabled]" not in bar["flags"], bar)
        t.equal("10: the objects", objects(self.c), start_objects)
        t.equal("10: no dialog", self.c.call("app_state")["dialogs"], [])

    def run(self):
        t = self.t
        started = start(self.c)
        t.equal("start: the Klipper printer with its default process and filament", started,
                {"printer": KLIPPER, "process": KLIPPER_STD, "filaments": [GENERIC_PLA]})
        state = self.c.call("app_state")
        primary = next(d for d in state["displays"] if d.get("primary"))
        if state.get("display_backend") == "wayland":
            print("SKIP  the window's place and the pointer: on a native Wayland display an app neither places a window "
                  "nor moves or reads the pointer", flush=True)
        else:
            self.c.call("window_set", position=[primary["x"], primary["y"]])
            parked = park_pointer(self.session.get("display") or os.environ.get("DISPLAY"))
            t.equal("start: the pointer reads back at (0, 0)", parked, (0, 0))
        t.scenario("the settings search", self.settings_search)
        t.scenario("the object list's search", self.object_search)
        return t.exit_code()


def reached(fn, what):
    """Whether fn() comes true within 30 s, the wait printed when it does not."""
    try:
        return bool(until(fn, what))
    except TimeoutError as e:
        print(e, flush=True)
        return False


def png_pixels(path):
    """(width, height, channels, rows) of an 8-bit RGB or RGBA PNG, its rows defiltered."""
    with open(path, "rb") as f:
        data = f.read()
    pos, idat, width, height, channels = 8, b"", 0, 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
            if depth != 8 or colour not in (2, 6):
                raise ValueError(f"{path}: a PNG of depth {depth} and colour type {colour}")
            channels = 3 if colour == 2 else 4
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * channels
    rows, prev = [], bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if kind == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 255
        elif kind == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif kind == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 255
        elif kind == 4:
            for i in range(stride):
                a = line[i - channels] if i >= channels else 0
                b = prev[i]
                c = prev[i - channels] if i >= channels else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    return width, height, channels, rows


def box(a, b, right):
    """The bounding box (x, y, w, h) of the pixels left of column `right` that differ between two decoded
    screenshots, or None."""
    if a[:3] != b[:3]:
        raise AssertionError(f"screenshots of sizes {a[:2]} and {b[:2]}")
    width, height, ch = a[:3]
    right = min(right, width)
    xs, ys = [], []
    for y in range(height):
        la, lb = a[3][y][:right * ch], b[3][y][:right * ch]
        if la == lb:
            continue
        cols = [x for x in range(right) if la[x * ch:x * ch + 3] != lb[x * ch:x * ch + 3]]
        if cols:
            ys.append(y)
            xs += [cols[0], cols[-1]]
    if not xs:
        return None
    return (min(xs), min(ys), max(xs) - min(xs) + 1, max(ys) - min(ys) + 1)


def inside(inner, outer):
    return (inner[0] >= outer[0] and inner[1] >= outer[1] and inner[0] + inner[2] <= outer[0] + outer[2]
            and inner[1] + inner[3] <= outer[1] + outer[3])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", help="folder for the pictures (default: a new temporary folder)")
    args = ap.parse_args()
    folder = args.out or tempfile.mkdtemp(prefix="orca-search-popups-")
    os.makedirs(folder, exist_ok=True)
    print(f"output folder: {folder}", flush=True)
    client, session = orca_mcp.session_client()
    return SearchPopupsTest(client, session, folder).run()


if __name__ == "__main__":
    sys.exit(main())
