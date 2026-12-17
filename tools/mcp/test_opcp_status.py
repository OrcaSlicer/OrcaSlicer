"""Checks what the Device tab shows from the OPCP 1T6's own reports, each changed by an event of the simulator: an
error raised while idle, with its window and the system.uiop its closing sends, the cancel code that opens none, HMS
alerts, the firmware versions and a newer one offered, the storage and timelapse flags; the Print Options dialog's
switches with what each sends, among them nozzle clumping detection and the purification at print end with its
choice of inside or outside; and its door option and clumping switch, offered as the manifest says. Its design is the
test_opcp_status entry of tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6 of the simulator at
ORCA_OPCP_SIM as a person does, after checking that no one else uses it. It leaves the printer's prompt sound,
step-loss recovery, tangle detection, first-layer inspection, AI monitoring, clumping detection and purification off,
sent files stored, the print status snapshot on and the door detection off, which the next OPCP test's reset takes
back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_status.py [--bin PATH] [--datadir PATH].
"""
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
from checks import Checks, reached, until  # noqa: E402
from opcp_sim import (DEPLOYED, P1T6, before, check_deployed, connect, d_notice, device_page, dialogs,  # noqa: E402
                      error_windows, escape, event, main_lines, mark, one_request, printer_status, quiet_window,
                      reported, run, sent, shaped, status, summary, told, toggles, wait_check, window_lines)
from opcp_sim import answer as reply_to  # noqa: E402

TOKEN = "opcp-status-test-token"
OPTIONS = "Print Options"
SNAPSHOT_QUESTION = "Confirm Enable Print Status Snapshot"
# The switches of the Print Options dialog as the deployed printer reports them.
DEPLOYED_SWITCHES = {"Auto-recover from step loss": True, "Allow Prompt Sound": True, "Filament Tangle Detection": True,
                     "First Layer Inspection": True, "Enable AI monitoring of printing": True,
                     "Nozzle Clumping Detection": True, "Purify Air at Print End": True,
                     "Store Sent Files on External Storage": False, "Print Status Snapshot": False}
CLUMPING, PURIFY, PURIFY_MODE = "Nozzle Clumping Detection", "Purify Air at Print End", "purify_air_mode"
# The purification selector's halves: "Internal Circulation" sends air_purification 1, "Exhaust" 2.
INSIDE, OUTSIDE = (75, 13), (225, 13)
D_HOT, D_HOT_CODE = "The chamber is too hot for the selected filament.", 50384897
D_CHAMBER, D_CHAMBER_CODE = "Chamber temperature cannot be set while low-temperature filament is loaded.", 50384898
t = Checks()
check = t.check


def field(name):
    """A reader of printer_status's field `name`."""
    return lambda orca: printer_status(orca).get(name)


def idle_error(orca):
    event(P1T6, "idle_error", kind="humidity")
    wait_check(t, "idle error: /status print_error 117473393", lambda: status(P1T6).get("print_error") == 117473393)
    wait_check(t, "idle error: printer_status error_code 117473393", lambda: field("error_code")(orca) == 117473393)
    shown = []
    wait_check(t, "idle error: window_list lists an error window", lambda: shown.extend(error_windows(orca)) or shown)
    shown = error_windows(orca)
    check("idle error: exactly one error window", len(shown) == 1, shown)
    if not shown:
        return
    ref, lines = shown[0]
    text = "\n".join(lines)
    check("idle error: its text holds \"Unknown error: 07008071\"", "Unknown error: 07008071" in text, text)
    check("idle error: it has no action button", not any(re.search(r"\] button ", line) for line in lines), text)

    since = mark(P1T6)
    orca.call("keyboard_press", target={"ref": ref}, keys="Escape")
    wait_check(t, "idle error closed: the printer got a system.uiop", lambda: sent(since, "system.uiop"))
    uiops = sent(since, "system.uiop")
    want = {"name": "print_error", "action": "close", "source": 1, "type": "dialog", "err": "07008071"}
    check("idle error closed: it is one system.uiop with " + str(want),
          len(uiops) == 1 and shaped(uiops[0], want) == want, [dict(u) for u in uiops])
    if uiops:
        wait_check(t, "idle error closed: the system.uiop is answered 0",
                   lambda: (reply_to(uiops[0]) or {}).get("result") == 0)
    wait_check(t, "idle error closed: /status print_error 0", lambda: status(P1T6).get("print_error") == 0)
    wait_check(t, "idle error closed: printer_status error_code 0", lambda: field("error_code")(orca) == 0)
    wait_check(t, "idle error closed: no error window", lambda: error_windows(orca) == [])


def full_status_carries(since, code):
    """Whether a full push_status after `since` carries print_error `code`. The simulator truncates a log payload at
    8192 characters and a full snapshot is cut, so the early print_error field is read from the raw payload."""
    return any(e["dir"] == "out" and e["command"] == "push_status (full)"
               and re.search(rf'"print_error"\s*:\s*{code}\b', e["payload"]) for e in since.after())


def zero_codes_for_report_period(orca, name, since):
    """Checks that both error codes are 0 throughout one report period after `since`."""
    seen = []

    def held():
        seen.append((status(P1T6).get("print_error"), field("error_code")(orca)))
        return reported(since, 5)

    wait_check(t, f"{name}: the cleared state held for one report period", held)
    check(f"{name}: both error codes are 0 throughout", seen and all(s == (0, 0) for s in seen), seen)


def d_status(orca):
    since = mark(P1T6)
    event(P1T6, "idle_error", code="0x0300D001")
    wait_check(t, "D status: /status print_error 50384897",
               lambda: status(P1T6).get("print_error") == D_HOT_CODE)
    wait_check(t, "D status: printer_status error_code 50384897",
               lambda: field("error_code")(orca) == D_HOT_CODE)
    d_notice(t, orca, "D status: the notice", D_HOT)

    report_since = mark(P1T6)
    event(P1T6, "firmware", value="true")
    wait_check(t, "D status: firmware back sends a full report carrying print_error 50384897",
               lambda: full_status_carries(report_since, D_HOT_CODE),
               seen=lambda: [e["command"] for e in report_since.after() if e["dir"] == "out"])
    quiet_window(t, orca, "D status", since)

    clear_since = mark(P1T6)
    event(P1T6, "clear_error")
    wait_check(t, "D status cleared: /status print_error 0", lambda: status(P1T6).get("print_error") == 0)
    wait_check(t, "D status cleared: printer_status error_code 0", lambda: field("error_code")(orca) == 0)
    zero_codes_for_report_period(orca, "D status cleared", clear_since)

    again_since = mark(P1T6)
    event(P1T6, "idle_error", code="0x0300D001")
    wait_check(t, "D status raised again: /status print_error 50384897",
               lambda: status(P1T6).get("print_error") == D_HOT_CODE)
    wait_check(t, "D status raised again: printer_status error_code 50384897",
               lambda: field("error_code")(orca) == D_HOT_CODE)
    d_notice(t, orca, "D status raised again: one fresh notice", D_HOT)
    quiet_window(t, orca, "D status raised again", again_since)
    event(P1T6, "clear_error")
    wait_check(t, "D status cleared again: /status print_error 0", lambda: status(P1T6).get("print_error") == 0)
    wait_check(t, "D status cleared again: printer_status error_code 0", lambda: field("error_code")(orca) == 0)


def cancel_code(orca):
    since = mark(P1T6)
    event(P1T6, "idle_error", code="0300400C")
    wait_check(t, "cancel code: printer_status error_code 50348044", lambda: field("error_code")(orca) == 50348044)
    # A window the app must not open, and a request it must not send, are looked for once the printer has reported
    # for 5 s after the event.
    wait_check(t, "cancel code: the printer reported 5 s after it", lambda: reported(since, 5))
    t.equal("cancel code: window_list lists no error window", error_windows(orca), [])
    t.equal("cancel code: the printer got no system.uiop", [dict(u) for u in sent(since, "system.uiop")], [])
    event(P1T6, "clear_error")
    wait_check(t, "cancel code cleared: printer_status error_code 0", lambda: field("error_code")(orca) == 0)


def hms(orca):
    seen = []

    def reads(want):
        seen.extend(ref for ref, _ in error_windows(orca))
        return field("hms")(orca) == want

    first, second = {"attr": "0x07000300", "code": "0x00020001"}, {"attr": "0x03000100", "code": "0x00010002"}
    event(P1T6, "hms_add", **first)
    wait_check(t, "HMS: one alert, hms [\"0700030000020001\"]", lambda: reads(["0700030000020001"]))
    event(P1T6, "hms_add", **second)
    wait_check(t, "HMS: a second alert, hms [\"0700030000020001\", \"0300010000010002\"]",
               lambda: reads(["0700030000020001", "0300010000010002"]))
    event(P1T6, "hms_remove", **first)
    wait_check(t, "HMS: the first removed, hms [\"0300010000010002\"]", lambda: reads(["0300010000010002"]))
    event(P1T6, "hms_clear")
    wait_check(t, "HMS: cleared, hms []", lambda: reads([]))
    t.equal("HMS: no error window opened throughout", sorted(set(seen)), [])


def update_tab(orca):
    """The Update tab's firmware version label and whether its Update firmware button is enabled: the label after
    the first "Version:" label, the printer's own firmware."""
    lines = main_lines(orca)
    version, enabled = None, None
    for i, line in enumerate(lines):
        if version is None and re.search(r'label "Version:"', line):
            following = next((m for m in (re.search(r'label "(.*)"', l) for l in lines[i + 1:]) if m), None)
            version = following.group(1) if following else None
        if re.search(r'button "Update firmware"', line):
            enabled = "[disabled]" not in line
    return version, enabled


def firmware(orca):
    deployed = DEPLOYED[P1T6]["firmware"]
    event(P1T6, "firmware_offer", version="1.2.0-sim")
    wait_check(t, "firmware offered: /status upgrade_state.new_version_state 1",
               lambda: status(P1T6).get("upgrade_state", {}).get("new_version_state") == 1)
    device_page(orca, "Update")
    wait_check(t, "firmware offered: the Update tab reads the version \"1.1.0-sim->1.2.0-sim\" with Update firmware enabled",
               lambda: update_tab(orca) == ("1.1.0-sim->1.2.0-sim", True))
    got = shaped(printer_status(orca), {"firmware": deployed})
    t.equal("firmware offered: printer_status firmware is still the deployed list", got, {"firmware": deployed})
    event(P1T6, "firmware_offer", version="")
    wait_check(t, "offer withdrawn: /status upgrade_state.new_version_state 0",
               lambda: status(P1T6).get("upgrade_state", {}).get("new_version_state") == 0)
    wait_check(t, "offer withdrawn: the Update tab reads \"1.1.0-sim(Latest version)\" with Update firmware disabled",
               lambda: update_tab(orca) == ("1.1.0-sim(Latest version)", False))
    device_page(orca, "Status")


def storage_and_timelapse(orca):
    event(P1T6, "sdcard", value="false")
    wait_check(t, "storage removed: printer_status storage false", lambda: field("storage")(orca) is False)
    event(P1T6, "sdcard", value="true")
    wait_check(t, "storage back: printer_status storage true", lambda: field("storage")(orca) is True)
    event(P1T6, "timelapse", value="false")
    wait_check(t, "timelapse off: /status ipcam.timelapse \"disable\"",
               lambda: status(P1T6).get("ipcam", {}).get("timelapse") == "disable")
    wait_check(t, "timelapse off: printer_status timelapse false", lambda: field("timelapse")(orca) is False)
    event(P1T6, "timelapse", value="true")
    wait_check(t, "timelapse on: /status ipcam.timelapse \"enable\"",
               lambda: status(P1T6).get("ipcam", {}).get("timelapse") == "enable")
    wait_check(t, "timelapse on: printer_status timelapse true", lambda: field("timelapse")(orca) is True)


def switches(orca):
    """The Print Options dialog's switches as {label: (ref, checked)}: each toggle widget_list gives, named by the
    label on the line after it."""
    return toggles(option_lines(orca))


def states(orca):
    """switches() without the refs: {label: checked}."""
    return {label: checked for label, (_, checked) in switches(orca).items()}


def open_options(orca):
    """Opens the Print Options dialog with the Status page's button and waits until it shows."""
    device_page(orca, "Status")
    orca.call("widget_click", target={"label": OPTIONS})
    until(lambda: any(d.get("title") == OPTIONS for d in dialogs(orca)), "the Print Options dialog opens")


def close_options(orca):
    """Closes the Print Options dialog with Escape and waits until it has gone."""
    escape(orca, OPTIONS)
    until(lambda: not any(d.get("title") == OPTIONS for d in dialogs(orca)), "the Print Options dialog closes")


# Each switch: its label, the value it is set to, the request it sends with the fields the entry writes, and what the
# printer then reports.
SWITCHES = [
    ("Allow Prompt Sound", False, "print.print_option", {"sound_enable": False},
     "print_options.sound_enable false", lambda: status(P1T6).get("print_options", {}).get("sound_enable") is False),
    ("Auto-recover from step loss", False, "print.print_option", {"auto_recovery": False},
     "print_options.auto_recovery false", lambda: status(P1T6).get("print_options", {}).get("auto_recovery") is False),
    ("Filament Tangle Detection", False, "print.print_option", {"filament_tangle_detect": False},
     "print_options.filament_tangle_detect false",
     lambda: status(P1T6).get("print_options", {}).get("filament_tangle_detect") is False),
    ("First Layer Inspection", False, "xcam.xcam_control_set", {"module_name": "first_layer_inspector", "control": False},
     "xcam.first_layer_inspector false", lambda: status(P1T6).get("xcam", {}).get("first_layer_inspector") is False),
    ("Enable AI monitoring of printing", False, "xcam.xcam_control_set",
     {"module_name": "printing_monitor", "control": False},
     "xcam.printing_monitor false", lambda: status(P1T6).get("xcam", {}).get("printing_monitor") is False),
    ("Store Sent Files on External Storage", True, "system.print_cache_set", {"config": True},
     "the summary's print_cache true", lambda: summary(P1T6).get("print_cache") is True),
    ("Print Status Snapshot", True, "camera.ipcam_cap_pic_set", {"control": "enable"},
     "ipcam.cap_pic \"enable\"", lambda: status(P1T6).get("ipcam", {}).get("cap_pic") == "enable"),
    (CLUMPING, False, "print.print_option", {"nozzle_blob_detect": False},
     "print_options.nozzle_blob_detect false",
     lambda: status(P1T6).get("print_options", {}).get("nozzle_blob_detect") is False),
]


def option_lines(orca):
    return window_lines(orca, "dialog")


def air_purification():
    return status(P1T6).get("print_options", {}).get("air_purification")


def print_options(orca):
    open_options(orca)
    got = {label: states(orca).get(label) for label in DEPLOYED_SWITCHES}
    t.equal("Print Options: the switches read as the printer is deployed", got, DEPLOYED_SWITCHES)
    t.equal("Print Options: the dialog lists no MultiSwitchButton, so no smart clumping mode",
            [line for line in option_lines(orca) if "(MultiSwitchButton)" in line], [])
    check(f"Print Options: the purification selector {PURIFY_MODE} is listed",
          any(f"name={PURIFY_MODE}" in line for line in option_lines(orca)), option_lines(orca))
    for label, value, command, payload, effect, effect_holds in SWITCHES:
        set_switch(orca, label, value, command, payload, effect, effect_holds)
    purification(orca)
    close_options(orca)


def purification(orca):
    for name, point, level in (("Exhaust", OUTSIDE, 2), ("Internal Circulation", INSIDE, 1)):
        since = mark(P1T6)
        orca.call("widget_click", target={"name": PURIFY_MODE, "within": OPTIONS}, x=point[0], y=point[1])
        one_request(t, f"purification {name}", since, "print.print_option", {"air_purification": level})
        wait_check(t, f"purification {name}: print_options.air_purification {level}",
                   lambda: air_purification() == level, seen=air_purification)
        t.equal(f"purification {name}: \"{PURIFY}\" still checked", states(orca).get(PURIFY), True)
    set_switch(orca, PURIFY, False, "print.print_option", {"air_purification": 0},
               "print_options.air_purification 0", lambda: air_purification() == 0)
    # A selector lists itself enabled whether or not it takes presses, so a press decides it.
    since = mark(P1T6)
    orca.call("widget_click", target={"name": PURIFY_MODE, "within": OPTIONS}, x=OUTSIDE[0], y=OUTSIDE[1])
    wait_check(t, "purification off, Exhaust pressed: the printer's clock ran 5 s past it", lambda: reported(since, 5))
    t.equal("purification off, Exhaust pressed: no print.print_option", [dict(r) for r in sent(since, "print.print_option")], [])
    t.equal("purification off, Exhaust pressed: print_options.air_purification still 0", air_purification(), 0)


def clumping_flag(orca):
    open_options(orca)
    event(P1T6, "flag", name="support_nozzle_blob_detect", value="false")
    wait_check(t, f"clumping flag off: the dialog shows no \"{CLUMPING}\"", lambda: CLUMPING not in states(orca),
               seen=lambda: states(orca))
    event(P1T6, "flag", name="support_nozzle_blob_detect", value="true")
    wait_check(t, f"clumping flag on: \"{CLUMPING}\" shows again, unchecked", lambda: states(orca).get(CLUMPING) is False,
               seen=lambda: states(orca))
    close_options(orca)


def set_switch(orca, label, value, command, payload, effect, effect_holds):
    """Sets the open dialog's switch `label` to `value` and checks its request, its effect on the printer and that the
    switch holds the value, then closes the dialog and opens it again."""
    name = f"{label} {'on' if value else 'off'}"
    ref = switches(orca).get(label, (None, None))[0]
    if check(f"{name}: the dialog has the switch", ref is not None, states(orca)):
        since = mark(P1T6)
        orca.call("widget_click", target=ref)
        if label == "Print Status Snapshot":
            asked = reached(lambda: any(d.get("title") == SNAPSHOT_QUESTION for d in dialogs(orca)), "the question opens")
            check(f"{name}: \"{SNAPSHOT_QUESTION}\" asks", asked, dialogs(orca))
            if asked:
                orca.call("dialog_answer", dialog={"title": SNAPSHOT_QUESTION}, button="Confirm")
        wait_check(t, f"{name}: the printer got {command}", lambda: sent(since, command))
        requests = sent(since, command)
        check(f"{name}: it is one {command} with {payload}", len(requests) == 1 and shaped(requests[0], payload) == payload,
              [dict(r) for r in requests])
        if requests:
            wait_check(t, f"{name}: answered 0", lambda: (reply_to(requests[0]) or {}).get("result") == 0)
        wait_check(t, f"{name}: {effect}", effect_holds)
        # The switch holds its new value for 3 s against reports sent before the printer took it, so it is sampled
        # through 5 s.
        samples, end = [], time.monotonic() + 5
        while time.monotonic() < end:
            samples.append(states(orca).get(label))
            time.sleep(0.5)
        check(f"{name}: the switch reads {value} throughout 5 s, sampled every 0.5 s",
              samples and all(s is value for s in samples), samples)
        close_options(orca)
        open_options(orca)
        t.equal(f"{name}: the switch reads {value} when the dialog is opened again", states(orca).get(label), value)


DOOR = "Open Door Detection"
# The door selector's halves, pressed at a point inside each: "Notification" sends config 1, "Pause printing" 2.
NOTIFICATION, PAUSE_PRINTING = (50, 13), (150, 13)


def door_config():
    return summary(P1T6).get("door", {}).get("config")


def door_toggle(orca):
    """The door option's toggle as (ref, checked), or (None, None) when the dialog does not show it."""
    return switches(orca).get(DOOR, (None, None))


def door_option(orca):
    open_options(orca)
    check("door: \"Print Options\" shows \"Open Door Detection\", unchecked", door_toggle(orca)[1] is False,
          states(orca))
    t.equal("door: the summary's door.config reads the deployed 1", door_config(), 1)
    ref = door_toggle(orca)[0]
    if ref is None:
        close_options(orca)
        return
    since = mark(P1T6)
    orca.call("widget_click", target=ref)
    one_request(t, "door on", since, "system.set_door_stat", {"config": 1})
    t.equal("door on: door.config still 1", door_config(), 1)
    wait_check(t, "door on: the toggle checked", lambda: door_toggle(orca)[1] is True)
    # Opened again, the dialog enables the selector as it shows, so it takes the presses below.
    close_options(orca)
    open_options(orca)

    for name, point, config in (("Pause printing", PAUSE_PRINTING, 2), ("Notification", NOTIFICATION, 1)):
        since = mark(P1T6)
        orca.call("widget_click", target={"name": "open_door_mode", "within": OPTIONS}, x=point[0], y=point[1])
        one_request(t, f"door {name}", since, "system.set_door_stat", {"config": config})
        wait_check(t, f"door {name}: door.config {config}", lambda: door_config() == config, seen=door_config)

    event(P1T6, "refuse_next", command="system.set_door_stat", result="-19", reason="door sensor not ready")
    since = mark(P1T6)
    orca.call("widget_click", target={"name": "open_door_mode", "within": OPTIONS}, x=PAUSE_PRINTING[0], y=PAUSE_PRINTING[1])
    one_request(t, "door refused", since, "system.set_door_stat", {"config": 2},
                {"result": -19, "reason": "door sensor not ready"})
    told(t, orca, "door refused: the app tells the reason", "The printer refused the command: door sensor not ready")
    t.equal("door refused: door.config still 1", door_config(), 1)
    t.equal("door refused: the toggle still checked", door_toggle(orca)[1], True)

    since = mark(P1T6)
    orca.call("widget_click", target=door_toggle(orca)[0])
    one_request(t, "door off", since, "system.set_door_stat", {"config": 0})
    wait_check(t, "door off: door.config 0", lambda: door_config() == 0, seen=door_config)
    wait_check(t, "door off: the toggle unchecked", lambda: door_toggle(orca)[1] is False)

    # The open dialog refreshes itself every second, so it follows the manifest the printer pushes.
    event(P1T6, "flag", name="support_door_check", value="false")
    wait_check(t, "door flag off: the dialog shows no \"Open Door Detection\"", lambda: DOOR not in states(orca),
               seen=lambda: states(orca))
    event(P1T6, "flag", name="support_door_check", value="true")
    wait_check(t, "door flag on: \"Open Door Detection\" shows again, unchecked",
               lambda: door_toggle(orca)[1] is False, seen=lambda: states(orca))
    close_options(orca)


def d_reply_status(orca):
    open_options(orca)
    check("D door: \"Print Options\" shows \"Open Door Detection\", unchecked", door_toggle(orca)[1] is False,
          states(orca))
    t.equal("D door: the summary's door.config 0", door_config(), 0)
    t.equal("D door: /status print_error 0", status(P1T6).get("print_error"), 0)
    t.equal("D door: printer_status error_code 0", field("error_code")(orca), 0)
    ref = door_toggle(orca)[0]
    if ref is None:
        close_options(orca)
        return

    event(P1T6, "reply_next", command="system.set_door_stat", result="0", err_code="0x0300D002")
    since = mark(P1T6)
    orca.call("widget_click", target=ref)
    one_request(t, "D door", since, "system.set_door_stat", {"config": 1},
                {"result": 0, "err_code": D_CHAMBER_CODE})
    t.equal("D door: simulator door.config remains 0", door_config(), 0)
    t.equal("D door: /status print_error remains 0", status(P1T6).get("print_error"), 0)
    t.equal("D door: printer_status error_code remains 0", field("error_code")(orca), 0)
    d_notice(t, orca, "D door: the notice", D_CHAMBER)

    close_options(orca)
    event(P1T6, "idle_error", code="0x0300D002")
    wait_check(t, "D door: /status print_error 50384898",
               lambda: status(P1T6).get("print_error") == D_CHAMBER_CODE)
    wait_check(t, "D door: printer_status error_code 50384898",
               lambda: field("error_code")(orca) == D_CHAMBER_CODE)
    quiet_window(t, orca, "D door", since)

    event(P1T6, "clear_error")
    wait_check(t, "D door cleared: /status print_error 0", lambda: status(P1T6).get("print_error") == 0)
    wait_check(t, "D door cleared: printer_status error_code 0", lambda: field("error_code")(orca) == 0)
    open_options(orca)
    t.equal("D door: the toggle reads checked", door_toggle(orca)[1], True)
    t.equal("D door: simulator door.config remains 0", door_config(), 0)
    close_options(orca)


def body(orca, datadir):
    checks.start(orca)
    if not before(t, [P1T6]):
        return
    if not connect(t, orca, P1T6):
        return
    t.scenario("The deployed state", lambda: check_deployed(t, orca, P1T6))
    t.scenario("Idle error", lambda: idle_error(orca))
    t.scenario("D status", lambda: d_status(orca))
    t.scenario("Cancel code", lambda: cancel_code(orca))
    t.scenario("HMS", lambda: hms(orca))
    t.scenario("Firmware", lambda: firmware(orca))
    t.scenario("Storage and timelapse", lambda: storage_and_timelapse(orca))
    t.scenario("Print options", lambda: print_options(orca))
    t.scenario("Clumping flag", lambda: clumping_flag(orca))
    t.scenario("Door option", lambda: door_option(orca))
    t.scenario("D reply followed by matching status", lambda: d_reply_status(orca))


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
