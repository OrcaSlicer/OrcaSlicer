"""Checks the OPCP 1T6's unit on the Device tab: slots shown as the printer reports them filled, empty, unknown and
unconfigured; a slot edited through the slot dialog; a load and an unload; a tag read and re-read; the filament
backup and air-printing detection switches; drying refused outside the unit's range, started, stopped, and cooling after it runs out; and a
stalled change retried, then another aborted. Its design is the test_opcp_filament entry of
tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6 of the simulator at
ORCA_OPCP_SIM as a person does, after checking that no one else uses it. A slot is picked by its name on the tab, A1
to A6. It leaves on the printer A6 PETG 00AE42FF, A4 a tagged PLA 0000FFFF, no filament in T0 and filament backup
and air-printing detection off, which the next OPCP test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_filament.py [--bin PATH] [--datadir PATH].
"""
import itertools
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks  # noqa: E402
from orca_mcp import McpError  # noqa: E402
from opcp_sim import (DEPLOYED, P1T6, before, button_state, check_deployed, close_dialogs, connect, device_page, dialogs,  # noqa: E402
                      empty_slot, error_window, event, main_lines, mark, other_windows, printer_status,
                      reported, run, sent, shaped, slot, status, summary, wait_check, window_lines)
from opcp_sim import answer as reply_to  # noqa: E402

AIR_PRINT = "Air Printing Detection"
TOKEN = "opcp-filament-test-token"
SETTING = "AMS Materials Setting"
DRYING = "AMS Dryness Control"
CHANGE = "print.ams_change_filament"
# The unit's settings icon, the first of the Device tab's unlabelled pictures, which opens the AMS settings window.
UNIT_SETTINGS = {"class": "wxStaticBitmap", "index": 0}
t = Checks()
check = t.check


def lane(slot_id):
    """The name the tab gives unit A's slot `slot_id`: A1 for slot 0."""
    return f"A{slot_id + 1}"


def pick(orca, slot_id):
    """Picks unit A's slot `slot_id` by its name, as a person clicks it."""
    orca.call("widget_click", target={"label": lane(slot_id), "class": "AMSLib"})


def edit_strip(orca, slot_id):
    """Clicks the edit strip at the foot of the slot `slot_id` (AMSLib, 52 × 77), which opens its slot dialog."""
    orca.call("widget_click", target={"label": lane(slot_id), "class": "AMSLib"}, x=26, y=62)


def slots(orca):
    """Unit 0's slots as printer_status gives them; None when it lists no unit 0."""
    unit = next((u for u in printer_status(orca)["units"] if u["id"] == 0), None)
    return None if unit is None else unit["slots"]


def slots_read(name, orca, want):
    """A check that unit 0's whole slot list comes to `want`, on the fields each slot of `want` writes."""
    wait_check(t, name, lambda: shaped(slots(orca), want) == want, seen=lambda: shaped(slots(orca), want))


def tool0(orca):
    """printer_status's T0 as {filament, slot}."""
    tool = printer_status(orca)["tools"][0]
    return {"filament": tool["filament"], "slot": tool["slot"]}


def one_request(name, since, command, payload):
    """opcp_sim.one_request() in this test's checks, for an answer of 0."""
    return sim.one_request(t, name, since, command, payload)


def none_sent(name, since, command):
    """opcp_sim.none_sent() in this test's checks."""
    sim.none_sent(t, name, since, command)


def change_steps(name, orca, want_steps, timeout_s=60):
    """Samples /status ams_status every 0.2 s until it reads 0 after a step, and checks that the steps it read are
    `want_steps` in that order, some perhaps missed, none out of order, then 0. Also samples the step panel's title
    ("Filament loading..." or "Filament unloading...") and checks it showed while the steps ran and is gone after."""
    seen, panel, end = [], [], time.monotonic() + timeout_s
    while time.monotonic() < end:
        value = status(P1T6).get("ams_status")
        seen.append(value)
        panel.append(any(re.search(r'label "Filament (un)?loading\.\.\."', line) for line in main_lines(orca, "loading")))
        if value == 0 and any(v != 0 for v in seen):
            break
        time.sleep(0.2)
    steps = [k for k, _ in itertools.groupby(v for v in seen if v != 0)]
    in_order = all(s in want_steps for s in steps) and [want_steps.index(s) for s in steps] == sorted(
        want_steps.index(s) for s in steps)
    check(f"{name}: /status ams_status reads the steps {want_steps} in that order, then 0",
          steps != [] and in_order and seen[-1] == 0, [k for k, _ in itertools.groupby(seen)])
    check(f"{name}: the step panel shows while they run", any(panel[:-1]), panel)
    wait_check(t, f"{name}: the step panel is hidden after",
               lambda: not any("loading..." in line for line in main_lines(orca, "loading")))


def wait_enabled(orca, label):
    """Waits until the Status page's button `label` is enabled, as it is a moment after a slot is picked."""
    return checks.reached(lambda: button_state(orca, label) is True, f"{label} is enabled")


def slot_display(orca):
    deployed = DEPLOYED[P1T6]["units"][0]["slots"]
    want = list(deployed)
    event(P1T6, "slot_set", ams_id="0", slot_id="4", type="PETG", idx="OFYPdQJh", color="00AE42", tmin="220", tmax="260")
    want[4] = slot(0, 4, "PETG", "00AE42FF")
    slots_read("slot display: A5 set to PETG 00AE42FF", orca, want)
    event(P1T6, "slot_empty", ams_id="0", slot_id="1")
    want[1] = empty_slot(0, 1)
    slots_read("slot display: A2 emptied", orca, want)
    event(P1T6, "slot_unknown", ams_id="0", slot_id="2")
    want[2] = {"ams_id": 0, "slot_id": 2, "empty": False, "type": ""}
    slots_read("slot display: A3 unknown, {empty: false, type: \"\"}", orca, want)
    event(P1T6, "slot_configured", ams_id="0", slot_id="5", value="false")
    wait_check(t, "slot display: A6 unconfigured, the slot ids are exactly 0 to 4",
               lambda: [s["slot_id"] for s in slots(orca) or []] == [0, 1, 2, 3, 4],
               seen=lambda: [s["slot_id"] for s in slots(orca) or []])
    clients = summary(P1T6)["clients"]
    event(P1T6, "reset")
    slots_read("slot display: after a reset, the deployed slots", orca, deployed)
    t.equal("slot display: the session stays through the reset", summary(P1T6)["clients"], clients)


def empty_slot_load(orca):
    since = mark(P1T6)
    pick(orca, 4)
    wait_check(t, "empty slot: the printer reported 5 s after A5 is picked", lambda: reported(since, 5))
    t.equal("empty slot: with A5 picked, Load is disabled (fix in progress: empty slots take no load)",
            button_state(orca, "Load"), False)
    t.equal(f"empty slot: the printer got no {CHANGE}", [dict(r) for r in sent(since, CHANGE)], [])


def popup_lines(orca):
    _, text = orca.call_with_text("widget_list", target="popup", include_web=False, include_imgui=False,
                                  include_menus=False, max_nodes=300)
    return "\n".join(text).splitlines()


def slot_edit(orca):
    pick(orca, 5)
    edit_strip(orca, 5)
    opened = checks.reached(lambda: any(d.get("title") == SETTING for d in dialogs(orca)), "the slot dialog opens")
    check(f"slot edit: A6's edit strip opens \"{SETTING}\"", opened, dialogs(orca))
    if not opened:
        return
    orca.call("widget_set_value", target={"class": "ComboBox", "label": "Filament", "within": SETTING}, value="Generic PETG")
    # The colour is set in the dialog's colour picker: 00AE42 is none of its swatches, so it is typed into the custom
    # colour's "Color Picker" dialog, a web page with a hex field.
    orca.call("widget_click", target={"class": "ColorPicker", "within": SETTING}, x=10, y=10)
    custom = checks.reached(lambda: any('"Custom color picker"' in line for line in popup_lines(orca)),
                            "the colour picker shows its custom colour")
    check("slot edit: the colour picker lists its custom colour, to give 00AE42", custom, popup_lines(orca))
    if custom:
        orca.call("widget_click", target={"name": "Custom color picker"})
        picker = checks.reached(lambda: any(d.get("title") == "Color Picker" for d in dialogs(orca)),
                                "the Color Picker dialog opens")
        check("slot edit: the custom colour opens \"Color Picker\"", picker, dialogs(orca))
        if picker:
            orca.call("widget_set_value", target={"css": "#hexInput"}, value="00AE42FF")
            orca.call("widget_click", target={"css": "#confirmBtn"})
    since = mark(P1T6)
    orca.call("dialog_answer", dialog={"title": SETTING}, button="Confirm")
    left = close_dialogs(orca)
    check("slot edit: Confirm closes the dialog with no question", left == [], left)
    payload = {"ams_id": 0, "slot_id": 5, "tray_id": 5, "tray_type": "PETG", "tray_info_idx": "OFYPdQJh",
               "tray_color": "00AE42FF", "nozzle_temp_min": 220, "nozzle_temp_max": 260}
    same = {k: v for k, v in payload.items() if k not in ("ams_id", "slot_id", "tray_id")}
    one_request("slot edit", since, "print.ams_filament_setting", payload)
    requests = sent(since, "print.ams_filament_setting")
    if requests:
        got = reply_to(requests[0]) or {}
        check("slot edit: the answer holds the same values", shaped(got, same) == same, got)
    want = list(DEPLOYED[P1T6]["units"][0]["slots"])
    want[5] = slot(0, 5, "PETG", "00AE42FF")
    slots_read("slot edit: A6 reads PETG 00AE42FF", orca, want)


def load(orca):
    pick(orca, 2)
    check("load: with A3 picked, Load is enabled", wait_enabled(orca, "Load"), button_state(orca, "Load"))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Load"})
    change_steps("load A3", orca, [264, 258, 259, 260, 261, 263])
    one_request("load A3", since, CHANGE, {"ams_id": 0, "slot_id": 2, "extruder_id": 0, "curr_temp": 210, "tar_temp": 245})
    wait_check(t, "load A3: T0 holds slot (0, 2)", lambda: tool0(orca) == {"filament": True, "slot": {"ams_id": 0, "slot_id": 2}},
               seen=lambda: tool0(orca))


def unload(orca):
    pick(orca, 2)
    check("unload: Unload is enabled", wait_enabled(orca, "Unload"), button_state(orca, "Unload"))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Unload"})
    change_steps("unload", orca, [258, 259, 260, 264])
    one_request("unload", since, CHANGE, {"ams_id": 0, "slot_id": 255, "extruder_id": 0, "curr_temp": 210, "tar_temp": 210})
    wait_check(t, "unload: T0 holds nothing", lambda: tool0(orca) == {"filament": False, "slot": None}, seen=lambda: tool0(orca))


def a4(orca):
    return next((s for s in slots(orca) or [] if s["slot_id"] == 3), None)


def tag(orca):
    states = []

    def tagged():
        s = a4(orca) or {}
        states.append(s.get("rfid_state"))
        return shaped(s, {"type": "PLA", "color": "0000FFFF", "rfid_state": "done"}) == {
            "type": "PLA", "color": "0000FFFF", "rfid_state": "done"}

    event(P1T6, "rfid_insert", ams_id="0", slot_id="3", type="PLA", idx="OFDSrzZ8", color="0000FF", tmin="190", tmax="230")
    wait_check(t, "tag: A4 reads {type: PLA, color: 0000FFFF, rfid_state: done}", tagged, interval_s=0.2, seen=lambda: a4(orca))
    check("tag: A4 read rfid_state \"reading\" before \"done\"", "reading" in states, states)

    since = mark(P1T6)
    states.clear()
    # A4's re-read control: unit A's lanes each have one, in lane order (AMSrefresh). It ignores a press while it
    # still plays the reading animation, which the tab stops at its own refresh a moment after printer_status reads
    # "done", and nothing shows that state: a press that sent nothing within 3 s is made again.
    def pressed():
        orca.call("widget_click", target={"class": "AMSrefresh", "index": 3})
        # A4's state is sampled from the press on, so that its short "reading" is seen.
        return checks.reached(lambda: (tagged(), sent(since, "print.ams_get_rfid"))[1], "the re-read reaches the printer", 3)

    checks.reached(pressed, "a press of the re-read control reaches the printer", 30)
    wait_check(t, "tag re-read: A4 reads \"reading\", then \"done\" again", lambda: tagged() and "reading" in states,
               interval_s=0.2, seen=lambda: states)
    one_request("tag re-read", since, "print.ams_get_rfid", {"ams_id": 0, "slot_id": 3})
    try:
        orca.call("widget_click", target={"class": "AMSrefresh", "index": 6})
        holder = "a seventh re-read control was pressed"
    except McpError as e:  # the refusal says how many there are
        holder = str(e)
    check("tag: the spool holder offers no re-read control, only unit A's six lanes do (fix in progress: re-read only "
          "on units with a tag reader)", "past the 6 matches" in holder, holder)

    since = mark(P1T6)
    edit_strip(orca, 3)
    opened = checks.reached(lambda: any(d.get("title") == SETTING for d in dialogs(orca)), "the slot dialog opens")
    check(f"tag: A4's edit strip opens \"{SETTING}\"", opened, dialogs(orca))
    if opened:
        orca.call("dialog_answer", dialog={"title": SETTING}, button="Confirm")
    none_sent("tag: the tagged slot's dialog confirmed", since, "print.ams_filament_setting")


def settings_switches(orca, ref):
    """The AMS settings window's switches as {label: (ref, checked)}, each toggle named by the label after it."""
    return sim.toggles(window_lines(orca, ref))


def backup(orca):
    orca.call("widget_click", target=UNIT_SETTINGS)

    def window():
        return next((w["ref"] for w in other_windows(orca) if any("(AMSSetting)" in line for line in window_lines(orca, w["ref"])[:1])),
                    None)

    ref = checks.reached(window, "the AMS settings window opens") and window()
    check("filament backup: the unit's settings icon opens the AMS settings window", bool(ref), other_windows(orca))
    if not ref:
        return
    switch = settings_switches(orca, ref).get("AMS filament backup")
    check("filament backup: \"AMS filament backup\" reads checked", switch is not None and switch[1] is True, switch)
    if switch is None:
        return
    since = mark(P1T6)
    orca.call("widget_click", target=switch[0])
    one_request("filament backup off", since, "print.print_option", {"auto_switch_filament": False})
    wait_check(t, "filament backup off: print_options.auto_switch_filament false",
               lambda: status(P1T6)["print_options"].get("auto_switch_filament") is False)
    samples, end = [], time.monotonic() + 5
    while time.monotonic() < end:
        samples.append((settings_switches(orca, window() or ref).get("AMS filament backup") or (None, None))[1])
        time.sleep(0.5)
    check("filament backup off: it reads unchecked throughout 5 s, sampled every 0.5 s",
          samples and all(s is False for s in samples), samples)
    air_printing(orca, window() or ref)
    orca.call("keyboard_press", target={"ref": window() or ref}, keys="Escape")


def air_printing(orca, ref):
    """The AMS settings window's air-printing switch, which the manifest's support_air_print_detect offers."""
    air = settings_switches(orca, ref).get(AIR_PRINT)
    check(f"air printing: \"{AIR_PRINT}\" reads checked, as print_options.air_print_detect is",
          air is not None and air[1] is True and status(P1T6)["print_options"].get("air_print_detect") is True,
          (air, status(P1T6)["print_options"].get("air_print_detect")))
    if air is None:
        return
    since = mark(P1T6)
    orca.call("widget_click", target=air[0])
    one_request("air printing off", since, "print.print_option", {"air_print_detect": False})
    wait_check(t, "air printing off: print_options.air_print_detect false",
               lambda: status(P1T6)["print_options"].get("air_print_detect") is False)
    samples, end = [], time.monotonic() + 5
    while time.monotonic() < end:
        samples.append((settings_switches(orca, ref).get(AIR_PRINT) or (None, None))[1])
        time.sleep(0.5)
    check("air printing off: it reads unchecked throughout 5 s, sampled every 0.5 s",
          samples and all(s is False for s in samples), samples)
    # The open window follows the manifest the printer pushes.
    event(P1T6, "flag", name="support_air_print_detect", value="false")
    wait_check(t, f"air printing flag off: the window shows no \"{AIR_PRINT}\"",
               lambda: AIR_PRINT not in settings_switches(orca, ref), seen=lambda: settings_switches(orca, ref))
    event(P1T6, "flag", name="support_air_print_detect", value="true")
    wait_check(t, f"air printing flag on: \"{AIR_PRINT}\" shows again, unchecked",
               lambda: (settings_switches(orca, ref).get(AIR_PRINT) or (None, None))[1] is False,
               seen=lambda: settings_switches(orca, ref))


def drying_lines(orca):
    """The drying window's widget_list lines; [] while it is not open."""
    return window_lines(orca, "dialog") if any(d.get("title") == DRYING for d in dialogs(orca)) else []


def open_drying(orca):
    """Opens the drying window with unit A's humidity icon unless it is open, and waits until it shows the unit's
    humidity, which it fills in a moment after it opens."""
    if not drying_lines(orca):
        orca.call("widget_click", target={"label": "A humidity"})
    return checks.reached(lambda: any(re.search(r'label "\d+%"', line) for line in drying_lines(orca)),
                          f"\"{DRYING}\" shows the unit")


def drying(orca):
    check(f"drying: unit A's humidity icon opens \"{DRYING}\"", open_drying(orca), dialogs(orca))
    field = {"class": "wxTextCtrl", "index": 0, "within": DRYING}
    hours = {"class": "wxTextCtrl", "index": 1, "within": DRYING}
    since = mark(P1T6)
    orca.call("widget_set_value", target=field, value="70")
    wait_check(t, "drying at 70 ℃: the window reads \"Sim Box 6 maximum drying temperature is 65℃.\"",
               lambda: "Sim Box 6 maximum drying temperature is 65℃." in " ".join(drying_lines(orca)),
               seen=lambda: [line.strip() for line in drying_lines(orca) if "label" in line])
    check("drying at 70 ℃: Start is disabled", any(re.search(r'button "Start" \(Button\) \[disabled\]', line)
                                                   for line in drying_lines(orca)), drying_lines(orca))
    none_sent("drying at 70 ℃", since, "print.ams_filament_drying")

    # 45 ℃ is within both the unit's range (45 to 65 ℃) and Generic PLA's limit, its softening temperature (45 ℃).
    orca.call("widget_set_value", target=field, value="45")
    orca.call("widget_set_value", target=hours, value="2")
    # Typing disables Start; the window checks the values again when the unit next reports, and enables it then.
    start = checks.reached(lambda: any(re.search(r'button "Start" \(Button\)', line) and "[disabled]" not in line
                                       for line in drying_lines(orca)), "Start is enabled")
    check("drying 45 ℃ for 2 h: within 30 s Start is enabled", start, drying_lines(orca))
    if not start:
        return
    # The main page's Start shows the guide page, whose own Start sends the drying.
    orca.call("widget_click", target={"label": "Start", "within": DRYING})
    guide = checks.reached(lambda: any('tab "Guide Page" [checked]' in line for line in drying_lines(orca)),
                           "the guide page shows")
    check("drying 45 ℃ for 2 h: Start shows the guide page", guide, drying_lines(orca))
    if not guide:
        return
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Start", "within": DRYING})
    one_request("drying started", since, "print.ams_filament_drying", {"ams_id": 0, "mode": 1, "temp": 45, "duration": 2})
    wait_check(t, "drying started: dry_status 2 on the printer and in printer_status",
               lambda: summary(P1T6)["units"][0]["dry_status"] == 2 and printer_status(orca)["units"][0]["dry_status"] == 2)
    left = printer_status(orca)["units"][0]["dry_minutes_left"]
    check("drying started: dry_minutes_left 119 or 120", left in (119, 120), left)
    since = mark(P1T6)
    open_drying(orca)
    # The status names the drying and its phase: "Drying-Heating" while the unit heats up.
    wait_check(t, "drying started: the window's status reads \"Drying\", with its phase",
               lambda: any(re.search(r'label "Drying(-[^"]+)?" \(Label\)', line) for line in drying_lines(orca)),
               seen=lambda: [line.strip() for line in drying_lines(orca) if "label" in line])
    orca.call("widget_click", target={"label": "Stop", "within": DRYING})
    one_request("drying stopped", since, "print.ams_filament_drying", {"ams_id": 0, "mode": 0})
    wait_check(t, "drying stopped: dry_status 0", lambda: printer_status(orca)["units"][0]["dry_status"] == 0)


def drying_runs_out(orca):
    event(P1T6, "speed", value="20")
    try:
        event(P1T6, "unit_dry", ams_id="0", minutes="5")
        wait_check(t, "drying runs out: dry_status 2", lambda: printer_status(orca)["units"][0]["dry_status"] == 2)
        open_drying(orca)
        seen, end = [], time.monotonic() + 120
        while time.monotonic() < end:
            state = printer_status(orca)["units"][0]["dry_status"]
            stop = any(re.search(r'button "Stop" \(Button\)', line) for line in drying_lines(orca))
            seen.append((state, stop))
            if state == 0 and any(s == 3 for s, _ in seen):
                break
            time.sleep(0.5)
        states = [k for k, _ in itertools.groupby(s for s, _ in seen)]
        check("drying runs out: dry_status 2, then 3 while it cools, then 0, within 120 s", states[-3:] == [2, 3, 0], states)
        cooling = [stop for s, stop in seen if s == 3]
        # The window follows the printer at its own refresh, so it may still offer Stop for a moment after the printer
        # reads 3; once it has dropped it, it must not offer it again while the unit cools.
        dropped = cooling.index(False) if False in cooling else None
        check("drying runs out: while it reads 3, the window comes to offer no Stop and does not offer it again "
              "(fix in progress, F15)", dropped is not None and not any(cooling[dropped:]),
              [k for k, _ in itertools.groupby(seen)])
    finally:
        event(P1T6, "speed", value="1")
    close_dialogs(orca)


def expand_steps(orca):
    """Opens the step panel by its title, as a person does to reach its Retry and Stop."""
    title = next((m.group(1) for m in (re.search(r'label "(Filament (?:un)?loading\.\.\.)"', line)
                                       for line in main_lines(orca, "loading")) if m), None)
    if title:
        orca.call("widget_click", target={"label": title})
    return checks.reached(lambda: button_state(orca, "Retry") is not None, "the step panel's buttons show")


def stall(orca, name, slot_id, payload, code, err):
    """Loads unit A's slot `slot_id`, stalls the change while it runs and closes the error window it raises: the
    checks common to both stall scenarios."""
    pick(orca, slot_id)
    wait_enabled(orca, "Load")
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Load"})
    one_request(name, since, CHANGE, payload)
    event(P1T6, "change_stall")
    wait_check(t, f"{name} stalled: /status print_error {code}", lambda: status(P1T6)["print_error"] == code)
    wait_check(t, f"{name} stalled: printer_status error_code {code}", lambda: printer_status(orca)["error_code"] == code)
    if error_window(t, orca, P1T6, f"{name} stalled", err):
        wait_check(t, f"{name}: printer_status error_code 0", lambda: printer_status(orca)["error_code"] == 0)


def stall_retried(orca):
    # T0 is empty, so the app holds no record of the current tool's slot and sends both hints as -1, OPCP 06's
    # "no hint".
    stall(orca, "load A2 into the empty T0", 1,
          {"ams_id": 0, "slot_id": 1, "extruder_id": 0, "curr_temp": -1, "tar_temp": -1}, 117456993, "07004061")
    check("stall retried: the step panel offers Retry", expand_steps(orca), main_lines(orca, "Retry"))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Retry"})
    one_request("stall retried", since, "print.ams_control", {"param": "resume"})
    wait_check(t, "stall retried: the change ends with T0 holding slot (0, 1)",
               lambda: status(P1T6)["ams_status"] == 0 and tool0(orca) == {"filament": True, "slot": {"ams_id": 0, "slot_id": 1}},
               timeout_s=60, seen=lambda: (status(P1T6)["ams_status"], tool0(orca)))
    pick(orca, 1)
    wait_enabled(orca, "Unload")
    orca.call("widget_click", target={"label": "Unload"})
    wait_check(t, "stall retried, unloaded: T0 holds nothing",
               lambda: status(P1T6)["ams_status"] == 0 and tool0(orca) == {"filament": False, "slot": None},
               timeout_s=60, seen=lambda: (status(P1T6)["ams_status"], tool0(orca)))


def stall_aborted(orca):
    stall(orca, "load A3", 2, {"ams_id": 0, "slot_id": 2, "extruder_id": 0}, 117456994, "07004062")
    check("stall aborted: the step panel offers Stop (fix in progress, F8)", expand_steps(orca), main_lines(orca, "Stop"))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Stop", "class": "Button"})
    one_request("stall aborted", since, "print.ams_control", {"param": "abort"})
    wait_check(t, "stall aborted: ams_status 0", lambda: status(P1T6)["ams_status"] == 0)
    wait_check(t, "stall aborted: T0 holds nothing", lambda: tool0(orca) == {"filament": False, "slot": None},
               seen=lambda: tool0(orca))
    wait_check(t, "stall aborted: the step panel is hidden",
               lambda: not any("loading..." in line for line in main_lines(orca, "loading")))


def body(orca, datadir):
    checks.start(orca)
    if not before(t, [P1T6]):
        return
    if not connect(t, orca, P1T6):
        return
    device_page(orca, "Status")
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Slot display", lambda: slot_display(orca)),
                       ("Empty slot", lambda: empty_slot_load(orca)),
                       ("Slot edit", lambda: slot_edit(orca)),
                       ("Load", lambda: load(orca)),
                       ("Unload", lambda: unload(orca)),
                       ("Tag", lambda: tag(orca)),
                       ("Filament backup", lambda: backup(orca)),
                       ("Drying", lambda: drying(orca)),
                       ("Drying runs out", lambda: drying_runs_out(orca)),
                       ("Stall retried", lambda: stall_retried(orca)),
                       ("Stall aborted", lambda: stall_aborted(orca))):
        t.scenario(name, step)
        # A step that failed may leave a question or a window open; the next starts without it.
        close_dialogs(orca)
        for w in other_windows(orca):
            orca.call("keyboard_press", target={"ref": w["ref"]}, keys="Escape")


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
