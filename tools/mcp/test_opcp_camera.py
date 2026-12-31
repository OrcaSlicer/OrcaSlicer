"""Checks the OPCP 1T6's camera on the Device tab: the stream playing, a camera mounted turned and shown upright, and
the camera settings' recording, withdrawn when the printer has no storage, and resolution. Its design is the
test_opcp_camera entry of tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6 of the simulator at
ORCA_OPCP_SIM as a person does, after checking that no one else uses it. It leaves on the printer recording off,
1080p and the camera mounted turned 180°, which the next OPCP test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_camera.py [--bin PATH] [--datadir PATH].
"""
import os
import re
import struct
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks  # noqa: E402
from opcp_sim import (P1T6, before, check_deployed, close_dialogs, connect, device_page, event, main_lines, mark,  # noqa: E402
                      popup_lines, run, status, wait_check)

TOKEN = "opcp-camera-test-token"
VIEW = {"class": "wxMediaCtrl3"}  # the camera view, which window_screenshot captures
RECORDING = "Auto-record Monitoring"
t = Checks()
check = t.check
shots = {}  # the folder captures are saved in, and a running count


def pixels(path):
    """An 8-bit RGB or RGBA PNG's pixels: (width, height, rows), each row a bytes of its pixels' channels."""
    with open(path, "rb") as f:
        data = f.read()
    pos, idat, width, height, channels = 8, b"", 0, 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            width, height, depth, colour = struct.unpack(">IIBB", body[:10])
            if depth != 8 or colour not in (2, 6):
                raise AssertionError(f"{path} is not an 8-bit RGB or RGBA PNG")
            channels = 3 if colour == 2 else 4
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    raw, stride, rows, prev = zlib.decompress(idat), width * channels, [], bytearray(width * channels)
    for y in range(height):
        kind, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            left = line[x - channels] if x >= channels else 0
            up, corner = prev[x], prev[x - channels] if x >= channels else 0
            if kind == 1:
                line[x] = (line[x] + left) & 0xFF
            elif kind == 2:
                line[x] = (line[x] + up) & 0xFF
            elif kind == 3:
                line[x] = (line[x] + (left + up) // 2) & 0xFF
            elif kind == 4:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                line[x] = (line[x] + (left if pa <= pb and pa <= pc else up if pb <= pc else corner)) & 0xFF
        rows.append(bytes(line))
        prev = line
    return width, height, channels, rows


def gray(path):
    """The capture as one gray value per pixel, row by row."""
    width, height, channels, rows = pixels(path)
    return [[sum(row[x * channels:x * channels + 3]) // 3 for x in range(width)] for row in rows]


def difference(a, b):
    """The mean absolute difference of two captures' gray values; None when their sizes differ."""
    if len(a) != len(b) or any(len(r) != len(s) for r, s in zip(a, b)):
        return None
    total = sum(abs(p - q) for r, s in zip(a, b) for p, q in zip(r, s))
    return total / max(1, sum(len(r) for r in a))


def turned(a):
    """The capture turned 180°."""
    return [list(reversed(r)) for r in reversed(a)]


def capture(orca):
    shots["n"] = shots.get("n", 0) + 1
    path = os.path.join(shots["folder"], f"view{shots['n']}.png")
    orca.call("window_screenshot", target=VIEW, save_path=path, overwrite=True, include_image=False)
    return gray(path)


def play_button(orca):
    """The camera panel's play button: the unlabelled button that follows its "Camera" title in the page's list."""
    lines = main_lines(orca)
    start = next(i for i, line in enumerate(lines) if 'label "Camera" (Label)' in line)
    return next(re.search(r"\[(w\d+)\]", line).group(1) for line in lines[start:] if re.search(r"\] button \(Button\)", line))


def stream(orca):
    device_page(orca, "Status")
    before_play = capture(orca)
    orca.call("widget_click", target=play_button(orca))
    wait_check(t, "stream: the view's status reads \"Playing...\"",
               lambda: any('label "Playing..."' in line for line in main_lines(orca, "Playing")))
    wait_check(t, "stream: a capture of the view differs from one taken before play",
               lambda: (difference(capture(orca), before_play) or 0) > 1)


def orientation(orca):
    upright = capture(orca)
    flipped = difference(upright, turned(upright))
    event(P1T6, "camera_orientation", rotation="180")
    wait_check(t, "orientation: /status ipcam.rotation 180", lambda: status(P1T6)["ipcam"].get("rotation") == 180)
    # The frames now come turned; the app turns them back, so the view stays close to the upright capture.
    seen = []

    def close_to_upright():
        seen.append(difference(capture(orca), upright))
        return seen[-1] is not None and seen[-1] < flipped / 10
    wait_check(t, "orientation: a capture differs from the upright one by less than a tenth of the upright capture's "
               "difference from itself turned 180°", close_to_upright,
               seen=lambda: {"last": seen[-1] if seen else None, "a tenth of turned": flipped / 10})


def open_settings(orca):
    """Opens the camera settings popup with its icon ("Camera Setting"), unless it is shown; returns its lines. A press
    that comes as the popup closes can go unanswered, so the icon is pressed up to three times."""
    for _ in range(3):
        if any("(CameraPopup)" in line for line in popup_lines(orca)):
            break
        device_page(orca, "Status")
        orca.call("widget_click", target={"class": "CameraItem"}, x=19, y=12)
        checks.reached(lambda: any("(CameraPopup)" in line for line in popup_lines(orca)), "the camera settings open", 3)
    return popup_lines(orca)


def close_settings(orca):
    """Closes the camera settings popup with Escape and waits until it has gone."""
    for _ in range(3):
        lines = popup_lines(orca)
        ref = re.search(r"\[(w\d+)\]", lines[0]) if lines else None
        if not ref:
            return
        orca.call("keyboard_press", target={"ref": ref.group(1)}, keys="Escape")
        checks.reached(lambda: not popup_lines(orca), "the camera settings close", 3)


def fresh_settings(orca):
    """The camera settings' lines as the popup shows them when opened anew: it fills them in as it opens."""
    close_settings(orca)
    return open_settings(orca)


def switch(lines):
    """The recording switch's line, or None when the settings do not offer it."""
    return next((line for line in lines if f'toggle "{RECORDING}" (SwitchButton)' in line), None)


def recording(orca):
    line = switch(fresh_settings(orca))
    check(f"recording: the camera settings offer \"{RECORDING}\", unchecked", line is not None and "[unchecked]" in line,
          popup_lines(orca))
    event(P1T6, "sdcard", value="false")
    wait_check(t, "recording, no storage: the switch is not offered",
               lambda: switch(fresh_settings(orca)) is None, seen=lambda: switch(popup_lines(orca)))
    event(P1T6, "sdcard", value="true")
    wait_check(t, "recording, storage back: the switch is offered again",
               lambda: switch(fresh_settings(orca)) is not None, seen=lambda: popup_lines(orca))

    for value, control in ((True, "enable"), (False, "disable")):
        open_settings(orca)
        since = mark(P1T6)
        orca.call("widget_click", target={"label": RECORDING, "class": "SwitchButton"})
        sim.one_request(t, f"recording {control}", since, "camera.ipcam_record_set", {"control": control})
        wait_check(t, f"recording {control}: ipcam.ipcam_record \"{control}\"",
                   lambda: status(P1T6)["ipcam"].get("ipcam_record") == control)
        if value:
            want = "[checked]"
            samples, end = [], time.monotonic() + 5
            while time.monotonic() < end:
                samples.append(switch(popup_lines(orca)))
                time.sleep(0.5)
            check("recording enable: sampled every 0.5 s for 5 s, the switch reads checked throughout",
                  all(s is not None and want in s for s in samples), samples)
            line = switch(fresh_settings(orca))
            check("recording enable: reopened, it reads checked", line is not None and want in line, line)


def resolution(orca):
    lines = fresh_settings(orca)
    radios = [line for line in lines if "(RadioBox)" in line]
    labels = [re.search(r'label "(\w+)"', line).group(1) for line in lines if re.search(r'label "\d+p"', line)]
    check("resolution: \"720p\" reads checked", labels[:1] == ["720p"] and radios and "[checked]" in radios[0],
          lines)
    since = mark(P1T6)
    # Its label is pressed: the radio itself acts on mouse-down, which widget_click does not send.
    orca.call("widget_click", target={"label": "1080p", "class": "wxStaticText"})
    sim.one_request(t, "resolution 1080p", since, "camera.ipcam_resolution_set", {"resolution": "1080p"})
    wait_check(t, "resolution 1080p: ipcam.resolution \"1080p\"", lambda: status(P1T6)["ipcam"].get("resolution") == "1080p")
    # Six reports at the idle report period, 5 s: the log keeps no keep-alive report to count, so its clock is read.
    since = mark(P1T6)
    wait_check(t, "resolution 1080p: the printer's clock ran 30 s past it, six reports",
               lambda: sim.reported(since, 30), timeout_s=60)
    lines = fresh_settings(orca)
    radios = [line for line in lines if "(RadioBox)" in line]
    check("resolution 1080p: the settings still read 1080p", len(radios) == 2 and "[checked]" in radios[1], lines)
    close_settings(orca)


def body(orca, datadir):
    shots["folder"] = os.path.dirname(datadir)
    checks.start(orca)
    if not before(t, [P1T6]):
        return
    if not connect(t, orca, P1T6):
        return
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Stream", lambda: stream(orca)),
                       ("Orientation", lambda: orientation(orca)),
                       ("Recording", lambda: recording(orca)),
                       ("Resolution", lambda: resolution(orca))):
        t.scenario(name, step)
        close_dialogs(orca)


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
