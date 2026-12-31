#!/usr/bin/env python3
"""What a wheel over the Preview's moves slider costs in frames, as app_state.frames counts them, with mouse_gesture's
natural_frames and without, and what a refused or disturbed natural_frames gesture does, as the test_canvas_frames entry
of tools/mcp/test-entries/gizmos.md designs it.

    tools/mcp/orca_mcp.py launch
    tools/mcp/test_canvas_frames.py

Exits 0 when every check passes.
"""

import ctypes
import os
import re
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import orca_mcp  # noqa: E402
from checks import GENERIC_PLA, KLIPPER, KLIPPER_STD, WINDOW_SIZE, Checks, run, start, until, wait  # noqa: E402

ADD_CUBE = "orca_command:add_primitive_cube:orca"
START = {"printer": KLIPPER, "process": KLIPPER_STD, "filaments": [GENERIC_PLA]}
LAYERS = 125  # the Add Cube action's 25 mm cube at 0.2 mm layers
NOTCHES = 10
# The legend rows of the top layer's extrusions, which an earlier test can leave hidden.
TOP_ROWS = {"Outer wall": True, "Inner wall": True, "Top surface": True}
# The baseline's preferences the counts depend on.
PREFERENCES = {"opengl_scene_cache": True, "opengl_skip_identical_frames": True, "opengl_show_fps_overlay": False,
               "opengl_show_render_timings": False, "opengl_fps_cap": 0, "preview_reduced_detail_mode": "off"}
# Window messages as (message, wParam, lParam).
FOCUS_LOST, CAPTURE_LOST = (0x0008, None, None), (0x0215, None, None)
SHIFT_DOWN, SHIFT_UP = (0x0100, 0x10, 0x002A0001), (0x0101, 0x10, 0xC02A0001)
RIGHT_DOWN, RIGHT_UP = (0x0100, 0x27, 0x014D0001), (0x0101, 0x27, 0xC14D0001)
COUNTS = ("presented", "scene", "reused", "unchanged")

# One widget_list line: [ref] kind "label" = "value" (class) name=... [flags] @x,y wxh
LINE = re.compile(r'^ *\[(?P<ref>[^\]]*)\] (?P<kind>\w+)(?: "(?P<label>.*?)")?(?: = "(?P<value>.*?)")?'
                  r'(?: \((?P<cls>[^()]*)\))?(?: name=(?P<name>.*?))?(?: option=\S+)?(?: in ".*?")?'
                  r'(?P<flags>(?: \[[^\]]*\])*)(?: @(?P<x>-?\d+),(?P<y>-?\d+) (?P<w>\d+)x(?P<h>\d+))?$')


class _GuiThreadInfo(ctypes.Structure):
    _fields_ = [("cbSize", ctypes.c_uint32), ("flags", ctypes.c_uint32), ("hwndActive", ctypes.c_void_p),
                ("hwndFocus", ctypes.c_void_p), ("hwndCapture", ctypes.c_void_p), ("hwndMenuOwner", ctypes.c_void_p),
                ("hwndMoveSize", ctypes.c_void_p), ("hwndCaret", ctypes.c_void_p), ("rcCaret", ctypes.c_int32 * 4)]


def main():
    client, session = orca_mcp.session_client()
    t = Checks()

    def frames(name="preview"):
        return client.call("app_state")["frames"][name]

    def settled(name="preview"):
        until(lambda: not frames(name)["pending"], f"the {name} view owes no frame", interval_s=0.1)
        return frames(name)

    def quiet():
        """Moves the pointer off the notifications, since one under it stays, and waits for them to go, since the one a
        slice leaves draws a frame each time an active app wakes. In an app that is not active they stay but draw none,
        so the test goes on after 15 s."""
        def gone():
            return (not client.call("app_state")["notifications"]
                    and client.call("widget_list", query="Slice complete", include_menus=False).get("nodes") == 0)
        client.call("mouse_gesture", action="move", x=300, y=400)
        try:
            until(gone, "no notification is shown", timeout_s=15, interval_s=0.25)
        except TimeoutError:
            pass

    def delta(a, b):
        return {k: b[k] - a[k] for k in COUNTS}

    def identity(name, d):
        t.equal(f"{name}: presented = scene + reused - unchanged", d["presented"], d["scene"] + d["reused"] - d["unchanged"])

    def preview():
        return client.call("app_state").get("preview") or {}

    def slider(label):
        """The rectangle of a slider's item, "Moves" or "Layers", in canvas pixels."""
        _, texts = client.call_with_text("widget_list", target="main", include_menus=False, include_web=False,
                                         max_nodes=3000)
        window = None
        for line in (texts[0] if texts else "").splitlines():
            m = LINE.match(line)
            if not m:
                window = None
                continue
            n = m.groupdict()
            if n["kind"] == "imgui_window":
                window = n["label"]
            elif window == f"{label} slider" and n["kind"] == "imgui" and (n["name"] or n["label"]) == label and n["x"]:
                return [int(n[k]) for k in "xywh"]
        raise RuntimeError(f"widget_list lists no {label} item in the {label} slider window")

    def wheel(x, y, natural):
        args = {"action": "wheel", "x": x, "y": y, "delta": -1}
        if natural:
            args["natural_frames"] = True
        return client.call("mouse_gesture", **args)

    def offset():
        return client.call("object_list", detail=True)["plates"][0]["objects"][0]["instances"][0]["offset"]

    def main_thread():
        """The thread of the app's windows."""
        user32 = ctypes.WinDLL("user32")
        user32.GetWindowThreadProcessId.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        found = []

        @ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)
        def visit(window, _):
            pid = ctypes.c_uint32()
            thread = user32.GetWindowThreadProcessId(window, ctypes.byref(pid))
            if pid.value == session["pid"] and user32.IsWindowVisible(ctypes.c_void_p(window)):
                found.append(thread)
            return 1
        user32.EnumWindows(visit, None)
        return found[0]

    def post_to(thread, member, messages):
        """Posts the messages to the window the thread's _GuiThreadInfo names, and returns whether there was one."""
        user32 = ctypes.WinDLL("user32")
        user32.PostMessageW.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_void_p]
        info = _GuiThreadInfo(cbSize=ctypes.sizeof(_GuiThreadInfo))
        window = getattr(info, member) if user32.GetGUIThreadInfo(thread, ctypes.byref(info)) else None
        return bool(window) and all([user32.PostMessageW(window, *m) for m in messages])

    def disturbed(messages, **gesture):
        """The gesture's reply, and how many times the messages were posted to the window that had the capture."""
        thread, posted, done = main_thread(), [], threading.Event()

        def post():
            # Messages that come faster than the app takes them would keep it from going idle, where it draws.
            while not done.wait(0.1 if posted else 0.01):
                if post_to(thread, "hwndCapture", messages):
                    posted.append(True)
        poster = threading.Thread(target=post)
        poster.start()
        try:
            reply = client.call("mouse_gesture", **gesture)
        finally:
            done.set()
            poster.join()
        return reply, len(posted)

    def scenario():
        s = "wheel"
        t.equal(f"{s}: the start's presets", start(client), START)
        t.equal(f"{s}: the window", client.call("app_state")["window"].get("size"), WINDOW_SIZE)
        prefs = {i["key"]: i["value"] for i in client.call("preferences_get", keys=list(PREFERENCES))["items"]}
        t.equal(f"{s}: the baseline's preferences", prefs, PREFERENCES)
        run(client, "dialog_auto_answer", rules=[{"match": "Uniform scale", "button": "ok"}])
        client.await_job(client.call("action_run", id=ADD_CUBE), timeout=60)
        wait(client, "idle")
        # A selected object's info notification stays as long as it is selected.
        run(client, "object_select", none=True)
        run(client, "plate_slice")
        run(client, "view_set", tab="preview")
        wait(client, "idle")
        # 0
        run(client, "view_set", layer_range=[1, LAYERS], legend=TOP_ROWS)
        left, top, width, height = slider("Moves")
        x, y = left + width // 2, top + height // 2
        quiet()
        f0 = settled()
        p = preview()
        t.equal(f"{s} 0: the layers", p.get("layers"), [1, LAYERS])
        shown = p.get("moves") or [None, None]
        n = shown[1]
        t.check(f"{s} 0: at the top layer's last move, with room for {2 * NOTCHES} notches",
                isinstance(n, int) and n > 3 * NOTCHES and shown[0] == n - 1, shown)
        every = client.call("app_state")["frames"]
        for name in ("3d", "preview", "assemble"):
            entry = every.get(name) or {}
            t.check(f"{s} 0: the {name} view's frames",
                    all(isinstance(entry.get(k), int) and entry[k] >= 0 for k in COUNTS) and isinstance(entry.get("pending"), bool),
                    entry)
        # 1
        reply = client.call("mouse_gesture", action="move", x=x, y=y, natural_frames=True)
        t.equal(f"{s} 1: settled", reply.get("settled"), True)
        f1 = settled()
        identity(f"{s} 1", delta(f0, f1))
        # 2
        a, b = frames(), frames()
        t.equal(f"{s} 2: reading draws nothing", b, a)
        t.equal(f"{s} 2: nothing owed", b["pending"], False)
        f2, hidden = b, frames("3d")
        # 3
        replies = [wheel(x, y, True) for _ in range(NOTCHES)]
        t.equal(f"{s} 3: every notch settled", [r.get("settled") for r in replies], [True] * NOTCHES)
        f3 = settled()
        t.equal(f"{s} 3: the moves", preview().get("moves"), [n - 1 - NOTCHES, n])
        d3 = delta(f2, f3)
        print(f"     natural_frames, {NOTCHES} notches: {d3}", flush=True)
        identity(f"{s} 3", d3)
        t.check(f"{s} 3: a scene frame for each notch, fewer than the forced ones",
                NOTCHES <= d3["scene"] < 3 * NOTCHES, d3)
        t.check(f"{s} 3: some frames reused", d3["reused"] >= 1, d3)
        t.equal(f"{s} 3: the hidden 3D view drew nothing", frames("3d"), hidden)
        # 4
        for _ in range(NOTCHES):
            wheel(x, y, False)
        f4 = settled()
        t.equal(f"{s} 4: the moves", preview().get("moves"), [n - 1 - 2 * NOTCHES, n])
        d4 = delta(f3, f4)
        print(f"     forced frames, {NOTCHES} notches: {d4}", flush=True)
        identity(f"{s} 4", d4)
        t.check(f"{s} 4: three forced scene frames or more for each notch", d4["scene"] >= 3 * NOTCHES, d4)
        # 5
        run(client, "view_set", tab="prepare")

        def aim():
            return client.call("mouse_gesture", action="move", at={"object": 0, "spot": "top"}, natural_frames=True)
        aim()
        f5 = settled("3d")
        replies = [aim() for _ in range(NOTCHES)]
        t.equal(f"{s} 5: every move settled", [r.get("settled") for r in replies], [True] * NOTCHES)
        d5 = delta(f5, settled("3d"))
        print(f"     natural_frames, {NOTCHES} moves to a model point: {d5}", flush=True)
        identity(f"{s} 5", d5)
        t.check(f"{s} 5: no scene frame for aiming each move", d5["scene"] < NOTCHES, d5)
        if sys.platform == "win32":
            # 6
            run(client, "object_select", none=True)
            run(client, "view_set", camera="top")
            settled("3d")
            cx, cy = client.call("mouse_gesture", action="move", at={"object": 0, "spot": "top"})["pixels"][0]
            rectangle = {"action": "drag", "x": cx - 170, "y": cy - 170, "to": [cx + 170, cy + 170], "modifiers": ["shift"],
                         "steps": 20, "natural_frames": True}
            reply = client.call("mouse_gesture", **rectangle)
            t.equal(f"{s} 6: settled", reply.get("settled"), True)
            t.equal(f"{s} 6: the rectangle selects the cube", client.call("app_state")["selection"].get("objects"), [0])
            run(client, "object_select", none=True)
            reply, posted = disturbed([FOCUS_LOST], **rectangle)
            t.equal(f"{s} 6: settled with the focus lost", reply.get("settled"), True)
            t.check(f"{s} 6: the focus was lost during the drag", posted >= 1, posted)
            t.equal(f"{s} 6: the rectangle selects the cube with the focus lost",
                    client.call("app_state")["selection"].get("objects"), [0])
            run(client, "object_select", none=True)
            reply, posted = disturbed([SHIFT_DOWN, SHIFT_UP], **rectangle)
            t.equal(f"{s} 6: settled with Shift tapped", reply.get("settled"), True)
            t.check(f"{s} 6: Shift was tapped during the drag", posted >= 1, posted)
            t.equal(f"{s} 6: the rectangle selects the cube with Shift tapped",
                    client.call("app_state")["selection"].get("objects"), [0])
            # 7
            run(client, "view_set", tab="preview")
            run(client, "view_set", layer_range=[1, LAYERS])
            settled()
            left, top, width, _ = slider("Layers")
            x, y = left + width // 2, top + 28
            pull = {"action": "drag", "x": x, "y": y, "to": [x, y + 250], "steps": 20, "natural_frames": True}
            reply = client.call("mouse_gesture", **pull)
            t.equal(f"{s} 7: settled", reply.get("settled"), True)
            layers = preview().get("layers") or [None, None]
            t.check(f"{s} 7: the drag takes the top layer down", layers[0] == 1 and layers[1] < LAYERS, layers)
            run(client, "view_set", layer_range=[1, LAYERS])
            settled()
            reply, posted = disturbed([CAPTURE_LOST], **pull)
            t.equal(f"{s} 7: settled with the capture lost", reply.get("settled"), True)
            t.check(f"{s} 7: the capture was lost during the drag", posted >= 1, posted)
            t.equal(f"{s} 7: the layers with the capture lost", preview().get("layers"), layers)
            run(client, "view_set", layer_range=[1, LAYERS])
            # 8
            run(client, "view_set", tab="prepare")
            run(client, "object_select", objects=[0])
            settled("3d")
            turn = {"action": "drag", "button": "right", "x": cx + 250, "y": cy, "to": [cx + 290, cy], "steps": 20,
                    "natural_frames": True}
            for name, messages, held in (("the key let go", [RIGHT_UP], []), ("the key let go and Ctrl held", [RIGHT_UP], ["ctrl"]),
                                         ("the focus lost and back", [FOCUS_LOST], [])):
                # The update a move of a sliced plate starts undoes a move whose key is still down.
                wait(client, "idle")
                at, drawn = offset(), settled("3d")["scene"]
                t.check(f"{s} 8: the Right key goes down before {name}", post_to(main_thread(), "hwndFocus", [RIGHT_DOWN]))
                until(lambda: settled("3d")["scene"] > drawn, "the view draws the key's move", timeout_s=5, interval_s=0.1)
                reply, posted = disturbed(messages, modifiers=held, **turn)
                t.equal(f"{s} 8: settled with {name}", reply.get("settled"), True)
                t.check(f"{s} 8: {name}: during the drag", posted >= 1, posted)
                try:
                    until(lambda: offset() != at, "the cube's move is kept", timeout_s=5, interval_s=0.1)
                except TimeoutError:
                    pass
                t.equal(f"{s} 8: the key moved the cube 10 mm along X with {name}",
                        [round(b - a, 2) for a, b in zip(at, offset())][:2], [10, 0])
        else:
            print("SKIP steps 6 to 8: only Windows lets a test post the view a key or a lost focus or capture", flush=True)
        # 9
        run(client, "view_set", tab="prepare")
        began = time.monotonic()
        run(client, "mouse_gesture", action="down", button="right", at={"object": 0, "spot": "top"})
        try:
            refusal = f"no error: {client.call('mouse_gesture', action='wheel', at={'object': 99}, natural_frames=True)}"
        except orca_mcp.McpError as e:
            refusal = str(e)
        t.check(f"{s} 9: a point on no object is refused", "object 99" in refusal, refusal)

        def closed():
            age = time.monotonic() - began
            return [m for m in client.call("app_state")["closed_menus"] if m["tool"] == "mouse_gesture" and m["ago_s"] <= age]
        try:
            until(closed, "the held button's menu is closed", timeout_s=5, interval_s=0.1)
        except TimeoutError:
            pass
        t.check(f"{s} 9: the menu of the button let go is closed unseen", bool(closed()),
                client.call("app_state")["closed_menus"])

    wait(client, "ready", 50)
    t.scenario("the wheel over the moves slider", scenario)
    return t.exit_code()


if __name__ == "__main__":
    sys.exit(main())
