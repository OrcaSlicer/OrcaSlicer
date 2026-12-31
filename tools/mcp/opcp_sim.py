"""What the OPCP printer tests share, as the intro of tools/mcp/test-entries/opcp_printers.md describes it: the
simulator's admin API (its printers' summaries, status, manifest, log and stored files, and the events that change a
printer), the three checks before anything changes, connect(), which adds a printer as a person does, the state a
printer is deployed in, and the readers of what the printer got: mark(), sent(), answer(), http() and download().

The simulator's address is ORCA_OPCP_SIM. Every printer is reached through the address and access code its summary
gives, never through one written here."""

import datetime
import json
import os
import re
import shutil
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

import checks
import orca_mcp
from checks import until

SIM_VARIABLE = "ORCA_OPCP_SIM"
P1T6, P5T, P5TA = "opcp-sim-1t6", "opcp-sim-5t", "opcp-sim-5t4"
# The add dialog the machine selector's Bind with Access Code opens.
ADD_TITLE = "Connect the printer using IP and access code"
# What the add dialog reads once its probe has found the printer at the address and the app has added it, a moment
# before it closes itself.
ADDED_TEXT = "Connecting to printer... The dialog will close later"
# The access code field's name, under which widget_list masks its value.
ACCESS_CODE_FIELD = {"name": "OrcaSecretForMcp", "within": ADD_TITLE}
IP_FIELD = {"class": "TextInput", "index": 0, "within": ADD_TITLE}
# The machine selector at the top of the Device tab's left column, and its "Bind with Access Code" row (the second of
# its two bind rows). Both are drawn, so each is clicked at a point inside it.
SELECTOR = {"class": "SideToolsPanel"}
BIND_WITH_ACCESS_CODE = {"class": "PinCodePanel", "index": 1}
# The log cuts a payload at 8192 bytes and marks the cut with this character.
LOG_CUT = "\u2026"


class SimError(RuntimeError):
    """The admin API refused a request or could not be reached."""


def address():
    """The simulator's admin address, ORCA_OPCP_SIM without a trailing slash."""
    return os.environ[SIM_VARIABLE].rstrip("/")


def api(path, body=None, timeout=10):
    """The admin API's JSON reply to a GET of `path`, or to a POST of `body` (JSON) when it is given. Raises SimError
    with the reply's text when it is not 200, or when the simulator does not answer."""
    data = None if body is None else json.dumps(body).encode()
    request = urllib.request.Request(address() + path, data=data, method="GET" if body is None else "POST",
                                     headers={"Content-Type": "application/json"} if body is not None else {})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as reply:
            return json.loads(reply.read().decode())
    except urllib.error.HTTPError as e:
        raise SimError(f"{request.method} {path}: {e.code} {e.read().decode(errors='replace').strip()}") from None
    except (urllib.error.URLError, OSError, ValueError) as e:
        raise SimError(f"{request.method} {address()}{path}: {e}") from None


def printers():
    """Every printer's summary (GET /api/opcp/printers): device_id, name, ip, port, access_code, clients,
    client_addrs and the rest of what the simulator's page shows."""
    return api("/api/opcp/printers")


def summary(device_id):
    """The summary of the printer `device_id`; SimError when the simulator lists no such printer."""
    for p in printers():
        if p["device_id"] == device_id:
            return p
    raise SimError(f"the simulator at {address()} lists no printer {device_id}")


def status(device_id):
    """The printer's last full push_status, its `print` object (GET .../status)."""
    return api(f"/api/opcp/printers/{device_id}/status")["print"]


def manifest(device_id):
    """The manifest the printer pushes (GET .../manifest)."""
    return api(f"/api/opcp/printers/{device_id}/manifest")


def log(device_id):
    """The printer's log, oldest first (GET .../log): its last 500 MQTT messages and HTTP requests, each {time, dir,
    command, payload}, dir being "in" (a request), "out" (a reply or report) or "http"."""
    return api(f"/api/opcp/printers/{device_id}/log")


def files(device_id, root="gcodes"):
    """The files the printer stores under `root` ("gcodes" or "timelapse") (GET .../files?root=)."""
    return api(f"/api/opcp/printers/{device_id}/files?root={urllib.parse.quote(root)}")


def event(device_id, name, /, **args):
    """Runs the event `name` on the printer, as its hardware or its user would, with `args`, each sent as a string
    (POST .../event). Both are positional-only, so an event's own argument may be called `name`, as `flag`'s is.
    Returns the reply; SimError when the simulator refuses it."""
    return api(f"/api/opcp/printers/{device_id}/event", {"name": name, "args": {k: str(v) for k, v in args.items()}})


# ---- The three checks before anything changes ----


def answers(t, device_ids):
    """Check 1: the simulator answers GET /api/opcp/printers within 10 s, listing each printer of `device_ids`. True
    when it does; otherwise one failed check naming the address."""
    def listed():
        try:
            return {p["device_id"] for p in printers()}
        except SimError:
            return None

    found = None
    try:
        found = until(listed, "the simulator answers", timeout_s=10)
    except TimeoutError:
        pass
    missing = sorted(set(device_ids) - (found or set()))
    return t.check(f"the simulator at {address()} answers, listing {', '.join(device_ids)}", found is not None and not missing,
                   "it does not answer" if found is None else f"it does not list {', '.join(missing)}")


def alone(t, device_ids):
    """Check 2: no client uses any printer of `device_ids`: each one's `clients` is empty, waited for up to 30 s,
    since a test that just ended may still be closing its session. True when they are; otherwise one failed check
    naming the clients and their client_addrs."""
    def used():
        return {i: (s["clients"], s.get("client_addrs")) for i, s in ((i, summary(i)) for i in device_ids) if s["clients"]}

    try:
        until(lambda: not used(), "the printers are free", timeout_s=30)
        return t.check(f"no other client uses {', '.join(device_ids)}", True)
    except TimeoutError:
        return t.check(f"no other client uses {', '.join(device_ids)}", False,
                       f"someone else is using the printers, so they are left as they are: {used()}")


def reset(t, device_ids, files=False):
    """Check 3: each printer of `device_ids` is reset (with its stored files when `files`), and its status then reads
    gcode_state IDLE and print_error 0, waited for up to 30 s. True when every one does."""
    ok = True
    for device_id in device_ids:
        event(device_id, "reset", **({"files": "true"} if files else {}))

        def idle():
            s = status(device_id)
            return (s.get("gcode_state"), s.get("print_error")) == ("IDLE", 0)

        ok &= t.check(f"{device_id} is reset: its status reads IDLE with no error",
                      checks.reached(idle, f"{device_id} reads IDLE"),
                      {k: status(device_id).get(k) for k in ("gcode_state", "print_error")})
    return ok


def before(t, device_ids, files=False):
    """The three checks, in their order, each run only when the one before it passed: the simulator answers, no
    other client uses the printers, and each printer is reset. True when all three passed; a test that gets False
    runs nothing else."""
    return answers(t, device_ids) and alone(t, device_ids) and reset(t, device_ids, files)


def wait_check(t, name, fn, timeout_s=30, interval_s=0.5, seen=None):
    """A check named `name` that fn() comes true within `timeout_s`, asked every `interval_s` s with until(). Its
    failure shows seen(), what the state is, when `seen` is given, else fn()'s last return. Returns whether it
    passed."""
    try:
        until(fn, name, timeout_s, interval_s)
        return t.check(name, True)
    except TimeoutError as e:
        return t.check(name, False, f"not within {timeout_s} s; it reads {seen()!r}" if seen else str(e)[len(name) + 2:])


# ---- The deployed state ----

TEMPERATURE = {"current": 24, "target": 0}
NOZZLE = {"diameter": 0.4, "type": "hardened_steel"}
UNIT_ENVIRONMENT = {"humidity_percent": 35, "temperature": 24, "dry_status": 0, "dry_minutes_left": 0}


def slot(ams_id, slot_id, type, color):
    """A slot holding a spool, as printer_status gives it."""
    return {"ams_id": ams_id, "slot_id": slot_id, "empty": False, "type": type, "color": color, "rfid_state": None}


def empty_slot(ams_id, slot_id):
    """An empty slot, as printer_status gives it, on the fields the deployed state fixes."""
    return {"ams_id": ams_id, "slot_id": slot_id, "empty": True, "type": "", "color": "00000000"}


def _deployed(name, model, printer_type, tools, units, holders):
    firmware = [{"module": "ota", "version": "1.1.0-sim"}, {"module": "mcu", "version": "v0.12.0-sim"}] + \
               [{"module": f"ams/{u['id']}", "version": "00.01.06.00"} for u in units]
    return {"connected": True, "online": True, "state": "IDLE", "stage_code": 255, "percent": 0, "remaining_seconds": 0,
            "layer": 0, "total_layers": 0, "file": "", "error_code": 0, "print_type": "idle", "current_tool": 0,
            "temperatures": {"nozzles": [TEMPERATURE] * len(tools), "bed": TEMPERATURE, "chamber": TEMPERATURE},
            "fans": {"part": 0, "aux": 0, "chamber": 0}, "light": False, "speed": {"level": 2, "percent": 100},
            "homed_axes": "", "home_state": "idle", "hms": [], "storage": True, "timelapse": True,
            "firmware": sorted(firmware, key=lambda m: m["module"]),
            "name": name, "model": model, "printer_type": printer_type, "tools": tools, "units": units,
            "spool_holders": holders}


SIX_LANES = [slot(0, 0, "PLA", "F72323FF"), slot(0, 1, "PLA", "FFFFFFFF"), slot(0, 2, "PETG", "161616FF"),
             slot(0, 3, "PLA", "2850E0FF"), empty_slot(0, 4), empty_slot(0, 5)]
FOUR_LANES = SIX_LANES[:4]
FIVE_HOLDERS = [("ABS", "E0E0E0FF"), ("TPU", "28A745FF"), ("PLA", "FFC107FF"), ("PLA", "8E44ADFF"), ("ASA", "FF6F00FF")]
# printer_status of each printer as deployed, on the fields the area's intro fixes; a reset puts it back.
DEPLOYED = {
    P1T6: _deployed("OPCP Sim 1T 6-slot", "Generic Klipper Printer", "custom-generic-klipper-printer",
                    [{"id": 0, "temperature": TEMPERATURE, "nozzle": NOZZLE, "filament": True,
                      "slot": {"ams_id": 0, "slot_id": 0}}],
                    [{"id": 0, "tools": [0], **UNIT_ENVIRONMENT, "slots": SIX_LANES}],
                    [slot(255, 0, "ABS", "E0E0E0FF")]),
    P5T: _deployed("OPCP Sim 5T", "Generic ToolChanger Printer", "custom-generic-toolchanger-printer",
                   [{"id": n, "temperature": TEMPERATURE, "nozzle": NOZZLE, "filament": True,
                     "slot": {"ams_id": 255 - n, "slot_id": 0}} for n in range(5)],
                   [],
                   [slot(255 - n, 0, type, color) for n, (type, color) in enumerate(FIVE_HOLDERS)]),
    P5TA: _deployed("OPCP Sim 5T AMS", "Generic ToolChanger Printer", "custom-generic-toolchanger-printer",
                    [{"id": n, "temperature": TEMPERATURE, "nozzle": NOZZLE, "filament": n == 0,
                      "slot": {"ams_id": 0, "slot_id": 0} if n == 0 else None} for n in range(5)],
                    [{"id": 0, "tools": [0], **UNIT_ENVIRONMENT, "slots": FOUR_LANES}],
                    [slot(255 - n, 0, type, color) for n, (type, color) in
                     enumerate(FIVE_HOLDERS[:3] + [("PETG", "8E44ADFF")] + FIVE_HOLDERS[4:])]),
}


class _Missing:
    """A field the app's reply lacks, where the expected state has one."""

    def __repr__(self):
        return "<missing>"


MISSING = _Missing()


def shaped(got, want):
    """`got` cut to the fields of `want`, at every depth: a dict keeps only want's keys (MISSING for one got lacks),
    a list of want's length is cut item by item, and anything else is kept whole, so that `shaped(got, want) ==
    want` compares exactly the fields the expected state writes. printer_status's firmware list is put in module
    order first, since its order is not fixed."""
    if isinstance(got, dict) and isinstance(got.get("firmware"), list):
        got = dict(got, firmware=sorted(got["firmware"], key=lambda m: str(m.get("module"))))
    if isinstance(want, dict):
        if not isinstance(got, dict):
            return got
        return {k: shaped(got[k], w) if k in got else MISSING for k, w in want.items()}
    if isinstance(want, list) and isinstance(got, list) and len(got) == len(want):
        return [shaped(g, w) for g, w in zip(got, want)]
    return got


def printer_status(orca):
    """printer_status of the app's connected printer."""
    return orca.call("printer_status")


def is_deployed(orca, device_id):
    """Whether printer_status equals `device_id`'s deployed state on the fields DEPLOYED fixes."""
    return shaped(printer_status(orca), DEPLOYED[device_id]) == DEPLOYED[device_id]


def check_deployed(t, orca, device_id, name="printer_status equals the deployed state"):
    """A check that printer_status equals `device_id`'s deployed state, its failure showing the fields that differ."""
    got = shaped(printer_status(orca), DEPLOYED[device_id])
    want = DEPLOYED[device_id]
    differ = {k: (got.get(k), w) for k, w in want.items() if got.get(k) != w} if isinstance(got, dict) else got
    return t.check(name, got == want, f"(got, expected) of each field that differs: {differ}")


# ---- The test's own app ----


def seed(datadir, app=None):
    """Seeds `datadir` as every test of the area runs on it: the default printer (orca_mcp.seed_datadir()) and
    use_printer_agents true in its conf, so that the app finds and connects OPCP printers, with the preferences `app`
    gives ({key: value}) besides."""
    orca_mcp.seed_datadir(datadir, orca_mcp.DEFAULT_PRINTER)
    conf = checks.read_conf(datadir)
    conf.setdefault("app", {}).update({"use_printer_agents": True, **(app or {})})
    orca_mcp.write_conf(os.path.join(datadir, "OrcaSlicer.conf"), conf)


def run(t, token, body, argv=None, app=None):
    """Runs a test of the area: reads --bin PATH and --datadir PATH from `argv` (default sys.argv), seeds a data
    folder of the test's own (under --datadir, else in a new temporary folder, removed at the end) with the
    preferences `app` gives, starts the app on it with checks.launched(), which stops it on every path out, and
    calls body(orca, datadir). Returns the test's exit code."""
    argv = sys.argv[1:] if argv is None else argv
    binary = ["--bin", argv[argv.index("--bin") + 1]] if "--bin" in argv else []
    given = "--datadir" in argv
    root = os.path.abspath(argv[argv.index("--datadir") + 1]) if given else tempfile.mkdtemp(prefix="opcp-")
    datadir = os.path.join(root, "opcp")
    try:
        seed(datadir, app)
        with checks.launched(datadir, binary, token) as orca:
            if t.check("the app starts", orca is not None):
                body(orca, datadir)
    finally:
        if not given:
            shutil.rmtree(root, ignore_errors=True)
    return t.exit_code()


# ---- Adding a printer as a person does ----


def dialogs(orca):
    """app_state's open dialogs, topmost last."""
    return orca.call("app_state").get("dialogs") or []


def add_dialog(orca):
    """The add dialog as app_state lists it ({title, message, buttons, ...}), or None while it is not open."""
    return next((d for d in dialogs(orca) if d.get("title") == ADD_TITLE), None)


def popup_lines(orca):
    """The lines widget_list gives of the shown popups; [] when none is shown."""
    _, text = orca.call_with_text("widget_list", target="popup", include_web=False, include_imgui=False,
                                  include_menus=False, max_nodes=400)
    return [line for line in "\n".join(text).splitlines() if line.strip() and line.strip() != "(nothing shown)"]


def open_selector(orca):
    """Opens the Device tab's machine selector, as a person clicks it, unless its list is shown already, and returns
    the list's widget_list lines."""
    def shown():
        lines = popup_lines(orca)
        return lines if any("(SelectMachinePopup)" in line for line in lines) else None

    if not shown():
        orca.call("view_set", tab="device")
        orca.call("widget_click", target=SELECTOR, x=100, y=25)
    return until(shown, "the machine selector's list shows")


def other_devices(orca):
    """The names of the rows the machine selector's Other Device section lists, read from widget_list: the quoted
    text of each line after the "Other Device" heading, up to the "Can't find devices?" link. Opens the selector
    when its list is not shown."""
    lines = open_selector(orca)
    names, inside = [], False
    for line in lines:
        text = re.search(r'"(.*)"', line)
        if text and text.group(1) == "Other Device":
            inside = True
        elif text and text.group(1) == "Can't find devices?":
            inside = False
        elif inside and text:
            names.append(text.group(1))
    return names


def open_add_dialog(orca):
    """Opens the add dialog as a person does: the Device tab, the machine selector, its "Bind with Access Code".
    Returns once the dialog is open."""
    open_selector(orca)
    orca.call("widget_click", target=BIND_WITH_ACCESS_CODE, x=60, y=10)
    return until(lambda: add_dialog(orca), f"the dialog {ADD_TITLE!r} opens")


def submit(orca, ip, access_code):
    """Types `ip` and `access_code` into the open add dialog and presses its Connect. Connect acts on the mouse
    press, so widget_click presses it at a point inside it, which delivers the press, rather than as a button's
    command."""
    orca.call("widget_set_value", target=IP_FIELD, value=ip)
    orca.call("widget_set_value", target=ACCESS_CODE_FIELD, value=access_code)
    orca.call("widget_click", target={"label": "Connect", "within": ADD_TITLE}, x=50, y=2)


def connect(t, orca, device_id, timeout_s=60):
    """Adds the printer `device_id` as a person does, since the data folder stores none: the add dialog with the
    address and access code its summary gives, Connect, the dialog reading ADDED_TEXT (30 s) and closing; then waits
    up to `timeout_s` until printer_status equals its deployed state. Each of the three is a check; returns True
    when all passed."""
    printer = summary(device_id)
    open_add_dialog(orca)
    submit(orca, printer["ip"], printer["access_code"])
    read = checks.reached(lambda: ADDED_TEXT in ((add_dialog(orca) or {}).get("message") or ""),
                          "the add dialog reads that it adds the printer")
    ok = t.check(f"connect {device_id}: the add dialog reads {ADDED_TEXT!r}", read,
                 (add_dialog(orca) or {}).get("message"))
    ok &= t.check(f"connect {device_id}: the add dialog closes", checks.reached(lambda: add_dialog(orca) is None,
                                                                                "the add dialog closes"), dialogs(orca))
    ok &= t.check(f"connect {device_id}: within {timeout_s} s printer_status equals the deployed state",
                  checks.reached(lambda: is_deployed(orca, device_id), "the printer is connected", timeout_s),
                  shaped(printer_status(orca), DEPLOYED[device_id]))
    return ok


# ---- What the Device tab shows ----


def device_page(orca, page):
    """Shows the Device tab's page `page` ("Status", "Storage", "Update", "Assistant(HMS)"), as its button in the left
    column does."""
    orca.call("view_set", tab="device")
    orca.call("widget_click", target={"label": page, "class": "TabButton"})


def main_lines(orca, query=None):
    """The main window's widget_list lines, without menus, web pages or ImGui items; only those that match `query`
    when it is given."""
    args = {"target": "main", "include_web": False, "include_imgui": False, "include_menus": False, "max_nodes": 3000}
    _, text = orca.call_with_text("widget_list", **args, **({"query": query} if query else {}))
    return "\n".join(text).splitlines()


def button_state(orca, label):
    """Whether the main window's button `label` is enabled; None when it is not shown."""
    line = next((line for line in main_lines(orca, label) if re.search(r'button "' + re.escape(label) + r'" \(Button\)', line)),
                None)
    return None if line is None else "[disabled]" not in line


def start_calibration(orca):
    """Presses the Calibration dialog's Start Calibration: the button acts on mouse-down, so it is clicked at a point
    inside it rather than answered."""
    orca.call("widget_click", target={"label": "Start Calibration", "class": "Button"}, x=60, y=16)


def ticks(message):
    """The switches a dialog's app_state message lists, "[x] Label" or "[ ] Label" lines, as {label: checked}."""
    return {m.group(2): m.group(1) == "x" for m in (re.match(r"^\[(x| )\] (.*)$", line) for line in message.splitlines()) if m}


def other_windows(orca):
    """The windows window_list lists besides the main one, each as window_list gives it."""
    return [w for w in orca.call("window_list")["items"] if w.get("kind") != "main"]


def window_lines(orca, ref):
    """widget_list's lines of the window `ref`; [] when it has gone."""
    try:
        _, text = orca.call_with_text("widget_list", target=ref, include_web=False, include_imgui=False,
                                      include_menus=False, max_nodes=400)
    except orca_mcp.McpError:
        return []
    return "\n".join(text).splitlines()


# The send dialog's option switches: segments of one width drawn from x 4, the switch as wide as its segments plus 8;
# Auto, On and Off for a calibration offered at level 2, On and Off otherwise (OPCP 07, Job options).
SEGMENTS = {3: ("Auto", "On", "Off"), 2: ("On", "Off")}


def option_switch(orca, key):
    """The send dialog's switch for the option `key` ("timelapse", "bed_leveling", "flow_cali", "nozzle_offset_cali") as
    (ref, width): the PrintOptionItem named by the key, or None when the dialog does not show the option."""
    for line in window_lines(orca, "dialog"):
        found = re.search(rf"\[(\w+)\][^\n]*\(PrintOptionItem\) name={key}\b.* (\d+)x\d+$", line)
        if found:
            return found.group(1), int(found.group(2))
    return None


def press_option(orca, key, segment, segments=3):
    """Presses the segment ("Auto", "On" or "Off") of the send dialog's option `key`, whose switch has `segments`
    segments, at that segment's centre."""
    found = option_switch(orca, key)
    if found is None:
        raise RuntimeError(f"the send dialog shows no {key} option")
    ref, width = found
    each = (width - 8) / segments
    x = round(4 + (SEGMENTS[segments].index(segment) + 0.5) * each)
    orca.call("widget_click", target={"ref": ref}, x=x, y=14)


def stages(since):
    """The stg_cur values the printer's reports after the Mark `since` set, in its log's order, up to the report that
    sets gcode_state RUNNING: the steps the job ran before printing, 0 included."""
    out = []
    for entry in since.after():
        if entry["dir"] != "out" or not entry["command"].startswith("push_status"):
            continue
        _, body = _body(entry)
        if "stg_cur" in body and (not out or out[-1] != body["stg_cur"]):
            out.append(body["stg_cur"])
        if body.get("gcode_state") == "RUNNING":
            break
    return out


def steps(since):
    """The steps a job ran before printing: stages() without 0 and the idle values 255 and -1 (OPCP 04, Stage
    fields)."""
    return [s for s in stages(since) if s not in (0, 255, -1)]


def toggles(lines):
    """The switches among widget_list `lines` as {label: (ref, checked)}: each CheckBox toggle, named by the label on
    the line after it, as the Print Options and AMS settings windows lay them out."""
    found = {}
    for line, after in zip(lines, lines[1:]):
        toggle = re.search(r"\[(\w+)\] toggle \(CheckBox\) \[(checked|unchecked)\]", line)
        label = re.search(r'label "(.*)"', after)
        if toggle and label:
            found[label.group(1)] = (toggle.group(1), toggle.group(2) == "checked")
    return found


def error_windows(orca):
    """The error windows (DeviceErrorDialog) open, each as (ref, widget_list lines)."""
    found = []
    for w in other_windows(orca):
        lines = window_lines(orca, w["ref"])
        if lines and "(DeviceErrorDialog)" in lines[0]:
            found.append((w["ref"], lines))
    return found


def error_window(t, orca, device_id, name, err):
    """Checks that an error window opens holding the printer's error `err` ("07004061") as the window writes it
    ("0700-4061"), closes it with Escape as a person does, and checks that the printer then got one system.uiop with
    that `err`, answered 0. Returns whether the window opened."""
    shown = checks.reached(lambda: error_windows(orca), "an error window opens") and error_windows(orca)
    dashed = f"{err[:4]}-{err[4:]}"
    t.check(f"{name}: an error window holds \"{dashed}\"",
            bool(shown) and any(dashed in "\n".join(lines) for _, lines in shown), shown)
    if not shown:
        return False
    since = mark(device_id)
    orca.call("keyboard_press", target={"ref": shown[0][0]}, keys="Escape")
    one_request(t, f"{name}: the error window closed", since, "system.uiop", {"err": err})
    return True


# The title of the modal dialog in which the app tells a person what the printer said: a refusal's reason, or that
# its session's access code was refused.
INFO_TITLE = "Orca Slicer information"


def told(t, orca, name, text, timeout_s=30, title=INFO_TITLE):
    """A check named `name` that the app tells `text` in its information dialog (INFO_TITLE, or `title` for one the
    app titles otherwise) within `timeout_s`, compared with the dialog's whitespace normalised, since it wraps long
    lines; the dialog is then answered OK. Returns whether it passed."""
    def shown():
        return next((d for d in dialogs(orca) if d.get("title") == title), None)

    dialog = None
    try:
        dialog = until(shown, f"the app's {title!r} dialog opens", timeout_s)
    except TimeoutError:
        pass
    message = " ".join((dialog or {}).get("message", "").split())
    if dialog:
        orca.call("dialog_answer", dialog={"title": title}, button="OK")
    return t.check(name, message == text, f"the dialog reads {message!r}" if dialog else f"no dialog; {dialogs(orca)}")


def d_notice(t, orca, name, text, timeout_s=30):
    """A check named `name` that the app shows the D notice `text` in INFO_TITLE within `timeout_s`: exactly one
    matching dialog, topmost, its complete message compared after whitespace normalisation, and no error window open;
    the dialog is then answered OK once. Returns whether it passed."""
    def matching():
        return [d for d in dialogs(orca) if d.get("title") == INFO_TITLE]

    try:
        until(matching, f"the app's {INFO_TITLE!r} dialog opens", timeout_s)
    except TimeoutError:
        pass
    shown = dialogs(orca)
    found = [d for d in shown if d.get("title") == INFO_TITLE]
    topmost = bool(found) and shown[-1] is found[-1]
    message = " ".join((found[-1].get("message") or "").split()) if found else ""
    ok = len(found) == 1 and topmost and message == text
    t.check(name, ok, f"the dialog reads {message!r}; dialogs {[d.get('title') for d in shown]}" if found
            else f"no dialog; {[d.get('title') for d in shown]}")
    errors = error_windows(orca)
    quiet = errors == []
    t.check(f"{name}: no error window is open", quiet, errors)
    if topmost:
        orca.call("dialog_answer", dialog={"title": INFO_TITLE}, button="OK")
    return ok and quiet


def quiet_window(t, orca, name, action_mark, seconds=5, interval_s=0.5):
    """Samples information dialogs and error windows every `interval_s` s for `seconds` s after the final report or
    reply under test, failing on any occurrence even if it disappears, and checks that no system.uiop was sent after
    `action_mark`."""
    seen = []
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        info = [d.get("message") or "" for d in dialogs(orca) if d.get("title") == INFO_TITLE]
        errors = error_windows(orca)
        if info or errors:
            seen.append({"information dialogs": info, "error windows": [ref for ref, _ in errors]})
        time.sleep(interval_s)
    t.check(f"{name}: no information dialog or error window in the {seconds} s window, sampled every {interval_s} s",
            not seen, seen)
    uiops = [dict(r) for r in sent(action_mark, "system.uiop")]
    t.check(f"{name}: the printer got no system.uiop since the action", not uiops, uiops)


def close_dialogs(orca):
    """Closes the modal dialogs open, topmost first, each with Close, Cancel or OK as it offers, and returns their
    titles: what a step that opens none leaves for the next."""
    closed = []
    for _ in range(5):
        shown = dialogs(orca)
        if not shown:
            break
        top = shown[-1]
        labels = {b.get("label", "").lower() for b in top.get("buttons", [])}
        orca.call("dialog_answer", button=next((b for b in ("close", "cancel", "ok") if b in labels), "close"))
        closed.append(top.get("title"))
    return closed


def escape(orca, title):
    """Presses Escape on the window titled `title`, as a person closes a dialog that has no close button of its own;
    False when no such window is open."""
    ref = next((w["ref"] for w in other_windows(orca) if w.get("title") == title), None)
    if ref is None:
        return False
    orca.call("keyboard_press", target={"ref": ref}, keys="Escape")
    return True


# ---- What the printer got ----


def _time(text):
    """A log entry's time, as seconds since the epoch: the simulator writes RFC 3339 with up to nine digits of the
    second, which datetime reads only to six."""
    m = re.match(r"^(.*T\d\d:\d\d:\d\d)(?:\.(\d+))?(Z|[+-]\d\d:\d\d)$", text)
    if not m:
        raise ValueError(f"not a log time: {text!r}")
    zone = "+00:00" if m.group(3) == "Z" else m.group(3)
    return datetime.datetime.fromisoformat(m.group(1) + zone).timestamp() + float("0." + (m.group(2) or "0"))


class Mark:
    """A point in a printer's log: the entries after it are those logged after mark() made it."""

    def __init__(self, device_id, last):
        self.device_id, self.last = device_id, last

    def after(self):
        """The printer's log entries after the mark, oldest first. Where the mark's entry has left the log's last 500,
        every entry is after it."""
        entries = log(self.device_id)
        for i in range(len(entries) - 1, -1, -1):
            if entries[i] == self.last:
                return entries[i + 1:]
        return entries


def mark(device_id):
    """Notes the printer's last log entry, for sent(), http() and reported() to read what comes after it."""
    entries = log(device_id)
    return Mark(device_id, entries[-1] if entries else None)


class Request(dict):
    """A request the printer got: its payload's command object without sequence_id, as a dict, with the printer, the
    command's full name ("print.print_option"), its sequence_id and its log entry as attributes."""

    def __init__(self, device_id, namespace, body, entry):
        super().__init__({k: v for k, v in body.items() if k != "sequence_id"})
        self.device_id, self.sequence_id, self.entry = device_id, body.get("sequence_id"), entry
        self.command = f"{namespace}.{body.get('command')}"


def _body(entry):
    """A log entry's payload as (namespace, command object). Raises naming the entry when the log cut it."""
    if entry["payload"].endswith(LOG_CUT) and len(entry["payload"]) > 8192:
        raise RuntimeError(f"the log cut the payload of {entry['dir']} {entry['command']} at {entry['time']} at 8192 "
                           "characters")
    payload = json.loads(entry["payload"])
    namespace = next(iter(payload))
    return namespace, payload[namespace]


def sent(since, command):
    """The requests named `command` ("print.print_option") the printer got after the Mark `since`, oldest first, each
    a Request: its payload's command object without sequence_id."""
    out = []
    for entry in since.after():
        if entry["dir"] == "in" and entry["command"] == command:
            namespace, body = _body(entry)
            out.append(Request(since.device_id, namespace, body, entry))
    return out


def answer(request):
    """The printer's reply to a Request: its command object without command and sequence_id (result, reason and its
    data), from the out entry of the same command and sequence_id; None while the log holds none. Raises naming the
    entry when the log cut its payload."""
    for entry in reversed(log(request.device_id)):
        if entry["dir"] == "out" and entry["command"] == request.command:
            _, body = _body(entry)
            if body.get("sequence_id") == request.sequence_id:
                return {k: v for k, v in body.items() if k not in ("command", "sequence_id")}
    return None


def one_request(t, name, since, command, payload, reply=None):
    """Checks that the printer got exactly one `command` after the Mark `since`, with the fields of `payload`, and
    that its answer holds the fields of `reply` (default: result 0). Returns the Request, or None when none came."""
    reply = {"result": 0} if reply is None else reply
    wait_check(t, f"{name}: the printer got {command}", lambda: sent(since, command))
    requests = sent(since, command)
    t.check(f"{name}: it is one {command} with {payload}", len(requests) == 1 and shaped(requests[0], payload) == payload,
            [dict(r) for r in requests])
    if not requests:
        return None
    wait_check(t, f"{name}: answered {reply}", lambda: shaped(answer(requests[0]) or {}, reply) == reply,
               seen=lambda: answer(requests[0]))
    return requests[0]


def none_sent(t, name, since, *commands):
    """Checks, once the printer's clock has run 5 s past the action after the Mark `since` (reported()), that it got
    none of `commands`."""
    wait_check(t, f"{name}: the printer's clock ran 5 s past it", lambda: reported(since, 5))
    got = {c: [dict(r) for r in sent(since, c)] for c in commands}
    t.check(f"{name}: the printer got no {' and no '.join(commands)}", not any(got.values()), got)


def http(since):
    """The HTTP requests the printer served after the Mark `since`, oldest first, each {method, path, status, size},
    path with its query."""
    out = []
    for entry in since.after():
        if entry["dir"] == "http":
            method, _, path = entry["command"].partition(" ")
            m = re.match(r"(\d+), (\d+) bytes", entry["payload"])
            out.append({"method": method, "path": path, "status": int(m.group(1)) if m else None,
                        "size": int(m.group(2)) if m else None})
    return out


def reported(since, seconds=5):
    """Whether the printer's clock has run `seconds` s past the first entry of its log after the Mark `since`, the
    action that entry follows: a check that the app sends nothing waits for this, the printer's report period while
    idle. The printer logs only the reports that change something, never a keep-alive, so a quiet printer may log
    nothing for a long while: each call also asks the printer's own HTTP for its identity (GET /), which the log
    records with the printer's time, so http() after such a wait lists those requests too."""
    printer = summary(since.device_id)
    try:
        urllib.request.urlopen(f"http://{printer['ip']}:{printer['port']}/", timeout=10).close()
    except OSError:  # the printer is offline: its log still moves on with what it does
        pass
    entries = since.after()
    if not entries:
        return False
    start = _time(entries[0]["time"])
    return any(_time(e["time"]) >= start + seconds for e in entries)


def upload(device_id, path, data, timeout=60):
    """Stores `data` as `path` in the printer's gcodes root by the three requests of OPCP 07's "Uploading a file",
    with the access code as X-Api-Key, as another client would. Returns the commit's status (201 when stored)."""
    printer = summary(device_id)
    base = f"http://{printer['ip']}:{printer['port']}"
    key = {"X-Api-Key": printer["access_code"]}

    def send(method, url, body, headers):
        request = urllib.request.Request(url, data=body, method=method, headers={**key, **headers})
        try:
            with urllib.request.urlopen(request, timeout=timeout) as reply:
                return reply.status, reply.read()
        except urllib.error.HTTPError as e:
            return e.code, e.read()

    status, body = send("POST", base + "/files/uploads",
                        json.dumps({"root": "gcodes", "path": path, "size": len(data)}).encode(),
                        {"Content-Type": "application/json"})
    if status // 100 != 2:
        return status
    created = json.loads(body)
    status, _ = send("PUT", created["upload_url"], data, {"Content-Type": "application/octet-stream"})
    if status // 100 != 2:
        return status
    return send("POST", f"{base}/files/uploads/{created['upload_id']}/commit", b"", {})[0]


def download(device_id, root, path, part=None, timeout=30):
    """A GET of a stored file over the printer's own HTTP, with its access code as X-Api-Key, as the app downloads:
    (status, headers, body). `part` "thumbnail" asks for the file's thumbnail."""
    printer = summary(device_id)
    query = {"root": root, "path": path, **({"part": part} if part else {})}
    url = f"http://{printer['ip']}:{printer['port']}/files/download?{urllib.parse.urlencode(query)}"
    request = urllib.request.Request(url, headers={"X-Api-Key": printer["access_code"]})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as reply:
            return reply.status, dict(reply.headers), reply.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()
