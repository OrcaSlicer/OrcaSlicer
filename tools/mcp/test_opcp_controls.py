"""Checks the Device tab's controls on the idle OPCP 1T6: extrude refused cold, the nozzle, bed and chamber targets
(the chamber's refused below 40 °C), jog with the home-first prompt, home, a jog the printer refuses with its reason
shown, extrude and retract, the fans the manifest offers, the lamp, motors off, a command refused while the
printer's firmware restarts, emergency stop and the G-code console. Its design is the test_opcp_controls entry of
tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6 of the simulator at
ORCA_OPCP_SIM as a person does, after checking that no one else uses it. The steps run in order, each reading what
the printer got from a mark of its own. It leaves the printer's heaters off, no axis homed and the aux and exhaust
fans at 10 %, which the next OPCP test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_controls.py [--bin PATH] [--datadir PATH].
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
from opcp_sim import (P1T6, before, check_deployed, close_dialogs, connect, device_page, dialogs, escape,  # noqa: E402
                      event, main_lines, mark, other_windows, printer_status, run, sent, shaped, status, summary, told,
                      wait_check, window_lines)
from opcp_sim import answer as reply_to  # noqa: E402

TOKEN = "opcp-controls-test-token"
# The jog ring (AxisCtrlButton, 258 px square): its outer left is X −10, its outer top Y +10, its centre Home.
RING = {"class": "AxisCtrlButton"}
RING_X_MINUS_10, RING_Y_PLUS_10, RING_HOME = (48, 129), (129, 48), (129, 129)
# The bed's Z buttons, each labelled with its distance: the first "10" raises the bed, the second lowers it.
BED_UP_10 = {"label": "10", "class": "Button", "index": 0}
BED_DOWN_10 = {"label": "10", "class": "Button", "index": 1}
COLD = "Please heat the nozzle to above 170℃ before loading or unloading filament."
CHAMBER_OFF = ("When you set the chamber temperature below 40℃, the chamber temperature control will not be activated, "
               "and the target chamber temperature will automatically be set to 0℃.")
HEATING_MODE = "If the chamber temperature exceeds 40℃"
CONSOLE = "G-code Console"
t = Checks()
check = t.check


def temp_fields(orca):
    """The refs of the target fields of the nozzle, the bed and the chamber, the text fields of the Status page's
    temperature column from top to bottom."""
    fields = []
    for line in main_lines(orca):
        m = re.search(r"\[(\w+)\] text = \"[^\"]*\" \(wxTextCtrl\) @(\d+),(\d+)", line)
        if m:
            fields.append((int(m.group(3)), m.group(1)))
    return [ref for _, ref in sorted(fields)][:3]


def extruder_buttons(orca):
    """(Retract, Extrude): the extruder column's up and down arrows, the unlabelled buttons above its "Extruder"
    label."""
    lines = main_lines(orca)
    label = next(re.search(r"@(\d+),", line) for line in lines if 'label "Extruder"' in line)
    x = int(label.group(1))
    arrows = sorted((int(m.group(3)), m.group(1)) for m in (re.search(r"\[(\w+)\] button \(Button\) @(\d+),(\d+)", line)
                                                            for line in lines) if m and abs(int(m.group(2)) - x) < 30)
    return arrows[0][1], arrows[-1][1]


def set_target(orca, field, value):
    """Types `value` into a temperature field and presses Enter, as a person sets a target."""
    orca.call("widget_set_value", target=field, value=str(value), submit=False)
    orca.call("keyboard_press", target=field, keys="Return")


def press(orca, target, **at):
    """widget_click on `target`, at x/y when given; a dialog it opens is left for the caller."""
    return orca.call("widget_click", target=target, **at)


def ring(orca, point):
    """Clicks the jog ring at `point`."""
    return press(orca, RING, x=point[0], y=point[1])


def one_request(name, since, command, payload, result=0, reason=None):
    """opcp_sim.one_request() for an answer of `result`, with `reason` when given."""
    return sim.one_request(t, name, since, command, payload, {"result": result, **({"reason": reason} if reason else {})})


def none_sent(name, since, *commands):
    """opcp_sim.none_sent() in this test's checks."""
    sim.none_sent(t, name, since, *commands)


def no_dialog_left(name, orca):
    """Checks that no dialog is open, closing any that is so the next step can run."""
    left = close_dialogs(orca)
    check(f"{name}: no dialog opens", left == [], left)


def extrude_cold(orca):
    retract, extrude = extruder_buttons(orca)
    since = mark(P1T6)
    press(orca, extrude)
    shown = checks.reached(lambda: any(d.get("message") == COLD for d in dialogs(orca)), "the warning opens")
    check(f"extrude cold: \"Warning\" reads {COLD!r}",
          shown and any(d.get("title") == "Warning" and d.get("message") == COLD for d in dialogs(orca)), dialogs(orca))
    if shown:
        orca.call("dialog_answer", dialog={"title": "Warning"}, button="OK")
    none_sent("extrude cold", since, "print.set_extrusion_length")


def nozzle(orca):
    field = temp_fields(orca)[0]
    since = mark(P1T6)
    set_target(orca, field, 200)
    one_request("nozzle 200", since, "print.set_nozzle_temp", {"extruder_index": 0, "target_temp": 200})

    def targets():
        s = printer_status(orca)
        return s["tools"][0]["temperature"]["target"], s["temperatures"]["nozzles"][0]["target"]

    wait_check(t, "nozzle 200: tools[0] and temperatures.nozzles[0] read target 200", lambda: targets() == (200, 200),
               seen=targets)
    wait_check(t, "nozzle 200: the current reaches 198 or more on the printer and in printer_status",
               lambda: status(P1T6)["nozzle_temper"] >= 198 and printer_status(orca)["tools"][0]["temperature"]["current"] >= 198
               and printer_status(orca)["temperatures"]["nozzles"][0]["current"] >= 198,
               seen=lambda: (status(P1T6)["nozzle_temper"], printer_status(orca)["temperatures"]["nozzles"]))


def bed(orca):
    field = temp_fields(orca)[1]
    since = mark(P1T6)
    set_target(orca, field, 60)
    one_request("bed 60", since, "print.set_bed_temp", {"temp": 60})
    wait_check(t, "bed 60: printer_status bed target 60", lambda: printer_status(orca)["temperatures"]["bed"]["target"] == 60)
    wait_check(t, "bed 60: the current reaches 58 or more on both sides",
               lambda: status(P1T6)["bed_temper"] >= 58 and printer_status(orca)["temperatures"]["bed"]["current"] >= 58,
               seen=lambda: (status(P1T6)["bed_temper"], printer_status(orca)["temperatures"]["bed"]))


def chamber(orca):
    field = temp_fields(orca)[2]
    since = mark(P1T6)
    set_target(orca, field, 35)
    one_request("chamber 35", since, "print.set_ctt", {"ctt_val": 35}, -4, "targets below 40 °C turn chamber control off")
    told(t, orca, "chamber 35: the app tells that control below 40 ℃ is off", CHAMBER_OFF)
    wait_check(t, "chamber 35: /status ctt 0", lambda: status(P1T6)["ctt"] == 0)
    wait_check(t, "chamber 35: printer_status chamber target 0",
               lambda: printer_status(orca)["temperatures"]["chamber"]["target"] == 0)

    since = mark(P1T6)
    set_target(orca, field, 45)
    asks = next((d for d in dialogs(orca) if HEATING_MODE in (d.get("message") or "")), None)
    if asks:
        orca.call("dialog_answer", dialog={"title": asks.get("title", "")}, button="OK")
    one_request("chamber 45", since, "print.set_ctt", {"ctt_val": 45})
    wait_check(t, "chamber 45: /status ctt 45", lambda: status(P1T6)["ctt"] == 45)
    wait_check(t, "chamber 45: printer_status chamber target 45",
               lambda: printer_status(orca)["temperatures"]["chamber"]["target"] == 45)
    wait_check(t, "chamber 45: within 60 s the current is above 24 (fix in progress, S10)",
               lambda: (printer_status(orca)["temperatures"]["chamber"]["current"] or 0) > 24, timeout_s=60,
               seen=lambda: printer_status(orca)["temperatures"]["chamber"])


def jog_unhomed(orca):
    since = mark(P1T6)
    ring(orca, RING_X_MINUS_10)
    asked = checks.reached(lambda: any(d.get("title") == "Confirm" for d in dialogs(orca)), "the home question opens")
    buttons = next((sorted(b.get("label") for b in d.get("buttons", [])) for d in dialogs(orca) if d.get("title") == "Confirm"), None)
    check("jog unhomed: X −10 on the ring opens \"Confirm\" with Go Home and Close", asked and buttons == ["Close", "Go Home"],
          dialogs(orca))
    if asked:
        orca.call("dialog_answer", dialog={"title": "Confirm"}, button="Close")
    none_sent("jog unhomed, Close", since, "print.xyz_ctrl", "print.home")

    since = mark(P1T6)
    ring(orca, RING_X_MINUS_10)
    asked = checks.reached(lambda: any(d.get("title") == "Confirm" for d in dialogs(orca)), "the home question opens")
    check("jog unhomed again: \"Confirm\" opens", asked, dialogs(orca))
    if not asked:
        return
    orca.call("dialog_answer", dialog={"title": "Confirm"}, button="Go Home")
    states, end = [], time.monotonic() + 30
    while time.monotonic() < end:
        states.append(status(P1T6).get("home_state"))
        if states[-1] == "idle" and "homing" in states:
            break
        time.sleep(0.1)
    check("Go Home: /status home_state reads \"homing\" and then \"idle\", sampled every 0.1 s",
          [k for k, _ in itertools.groupby(states)][-2:] == ["homing", "idle"], [k for k, _ in itertools.groupby(states)])
    one_request("Go Home", since, "print.home", {"axes": "xyz"})
    wait_check(t, "Go Home: printer_status homed_axes \"xyz\" and home_state \"idle\"",
               lambda: (printer_status(orca)["homed_axes"], printer_status(orca)["home_state"]) == ("xyz", "idle"))
    t.equal("Go Home: the printer's position is [150, 150, 0]", summary(P1T6)["position"], [150, 150, 0])


def jog(orca):
    def position(axis):
        return summary(P1T6)["position"]["XYZ".index(axis)]

    for name, target, at, payload, result, reason, axis, where in (
            ("jog X −10", RING, RING_X_MINUS_10, {"axis": "X", "dir": -1, "distance": 10}, 0, None, "X", 140),
            ("jog Y +10 (fix in progress: no Y/Z flip)", RING, RING_Y_PLUS_10, {"axis": "Y", "dir": 1, "distance": 10}, 0,
             None, "Y", 160),
            ("bed up 10", BED_UP_10, None, {"axis": "Z", "dir": -1, "distance": 10}, -19,
             "move to -10.0 mm is past the axis's range", "Z", 0),
            ("bed down 10", BED_DOWN_10, None, {"axis": "Z", "dir": 1, "distance": 10}, 0, None, "Z", 10)):
        since = mark(P1T6)
        press(orca, target, **({"x": at[0], "y": at[1]} if at else {}))
        one_request(name, since, "print.xyz_ctrl", payload, result, reason)
        if result != 0:
            told(t, orca, f"{name}: the app tells the refusal", f"The printer refused the command: {reason}")
        wait_check(t, f"{name}: the printer's {axis} is {where}", lambda: position(axis) == where,
                   seen=lambda: summary(P1T6)["position"])
        no_dialog_left(name, orca)


def extrude_hot(orca):
    retract, extrude = extruder_buttons(orca)
    since = mark(P1T6)
    press(orca, extrude)
    one_request("extrude hot", since, "print.set_extrusion_length", {"extruder_index": 0, "length": 10})
    no_dialog_left("extrude hot", orca)
    since = mark(P1T6)
    press(orca, retract)
    one_request("retract", since, "print.set_extrusion_length", {"extruder_index": 0, "length": -10})
    no_dialog_left("retract", orca)
    event(P1T6, "refuse_next", command="print.set_extrusion_length", result="-19", reason="the extruder is busy")
    since = mark(P1T6)
    press(orca, extrude)
    one_request("extrude refused", since, "print.set_extrusion_length", {"extruder_index": 0, "length": 10}, -19,
                "the extruder is busy")
    told(t, orca, "extrude refused: the app tells the refusal", "The printer refused the command: the extruder is busy")


def fans(orca):
    press(orca, {"class": "FanSwitchButton"})
    opened = checks.reached(lambda: any("FanControlPopupNew" in (d.get("class") or "") for d in dialogs(orca)),
                            "the fan panel opens")
    lines = window_lines(orca, "dialog") if opened else []
    names = [m.group(1) for m in (re.search(r'label "(.*)" \(wxStaticText\)', line) for line in lines) if m]
    check("fans: the fan panel's fans are exactly Parts, Aux and Exhaust (fix in progress, C6)",
          opened and names == ["Parts", "Aux", "Exhaust"], names or dialogs(orca))
    for index, (fan, gear, fans_want) in enumerate(((1, 26, {"part": 10, "aux": 0, "chamber": 0}),
                                                    (2, 6682, {"part": 10, "aux": 10, "chamber": 0}),
                                                    (3, 1710618, {"part": 10, "aux": 10, "chamber": 10}))):
        name = f"fan {fan} raised from off"
        since = mark(P1T6)
        # A fan's row is drawn: its "+" is the right end of the row (FanOperate, 154 × 28).
        press(orca, {"class": "FanOperate", "index": index}, x=145, y=14)
        one_request(name, since, "print.set_fan", {"fan_index": fan, "speed": 10})
        wait_check(t, f"{name}: /status fan_gear {gear}", lambda: status(P1T6)["fan_gear"] == gear,
                   seen=lambda: status(P1T6)["fan_gear"])
        wait_check(t, f"{name}: printer_status fans {fans_want}", lambda: printer_status(orca)["fans"] == fans_want,
                   seen=lambda: printer_status(orca)["fans"])
    if opened:
        orca.call("dialog_answer", button="close")


def lamp(orca):
    for mode, light in (("on", True), ("off", False)):
        name = f"lamp {mode}"
        since = mark(P1T6)
        press(orca, {"class": "ImageSwitchButton", "label": "Lamp"})
        wait_check(t, f"{name}: the printer got system.ledctrl for both chamber lights",
                   lambda: len(sent(since, "system.ledctrl")) >= 2)
        requests = sent(since, "system.ledctrl")
        got = sorted((r.get("led_node"), r.get("led_mode")) for r in requests)
        t.equal(f"{name}: system.ledctrl sets chamber_light and chamber_light2 {mode}", got,
                [("chamber_light", mode), ("chamber_light2", mode)])
        for r in requests:
            wait_check(t, f"{name}: {r.get('led_node')} answered 0", lambda r=r: (reply_to(r) or {}).get("result") == 0)
        want = [{"node": "chamber_light", "mode": mode}, {"node": "chamber_light2", "mode": mode},
                {"node": "work_light", "mode": "off"}]
        wait_check(t, f"{name}: lights_report {want}", lambda: status(P1T6)["lights_report"] == want,
                   seen=lambda: status(P1T6)["lights_report"])
        wait_check(t, f"{name}: printer_status light {light}", lambda: printer_status(orca)["light"] is light)


def motors_off(orca):
    since = mark(P1T6)
    press(orca, {"label": "Motors off"})
    one_request("motors off (feature in progress)", since, "print.motors_off", {})
    wait_check(t, "motors off: homed_axes \"\" on the printer and in printer_status",
               lambda: status(P1T6)["homed_axes"] == "" and printer_status(orca)["homed_axes"] == "")
    since = mark(P1T6)
    ring(orca, RING_HOME)
    one_request("home from the ring's centre", since, "print.home", {"axes": "xyz"})
    wait_check(t, "home: printer_status homed_axes \"xyz\"", lambda: printer_status(orca)["homed_axes"] == "xyz")
    close_dialogs(orca)


def firmware_restarting(orca):
    before_event = printer_status(orca)
    event(P1T6, "firmware", value="false")
    wait_check(t, "firmware away: the summary's firmware false", lambda: summary(P1T6)["firmware"] is False)
    since = mark(P1T6)
    ring(orca, RING_HOME)
    one_request("home while the firmware is away", since, "print.home", {"axes": "xyz"}, -6020,
                "printer firmware is not connected")
    told(t, orca, "home while the firmware is away: the app tells the refusal",
         "The printer refused to home: printer firmware is not connected")
    close_dialogs(orca)
    event(P1T6, "firmware", value="true")
    wait_check(t, "firmware back: the summary's firmware true", lambda: summary(P1T6)["firmware"] is True)
    want = {"online": True, "state": "IDLE", "tools": before_event["tools"],
            "temperatures": {"nozzles": before_event["temperatures"]["nozzles"]}}
    wait_check(t, "firmware back: printer_status online, IDLE, and tools and nozzles as before the event",
               lambda: shaped(printer_status(orca), want) == want, seen=lambda: shaped(printer_status(orca), want))


def emergency_stop(orca):
    got = {k: status(P1T6)[k] for k in ("nozzle_target_temper", "bed_target_temper", "ctt", "fan_gear")}
    t.equal("emergency stop: the nozzle at 200, the bed at 60, the chamber at 45 and the three fans at 10 % before it", got,
            {"nozzle_target_temper": 200, "bed_target_temper": 60, "ctt": 45, "fan_gear": 1710618})
    since = mark(P1T6)
    press(orca, {"label": "Emergency stop"})
    close_dialogs(orca)
    one_request("emergency stop (feature in progress)", since, "print.emergency_stop", {})
    seen, end = [], time.monotonic() + 30
    while time.monotonic() < end and not (False in seen and seen[-1] is True):
        seen.append(summary(P1T6)["firmware"])
        time.sleep(0.25)
    check("emergency stop: the printer restarts its firmware (the summary's firmware false, then true)",
          False in seen and seen[-1] is True, [k for k, _ in itertools.groupby(seen)])
    want = {"nozzle_target_temper": 0, "bed_target_temper": 0, "ctt": 0, "fan_gear": 1710592, "homed_axes": ""}
    wait_check(t, f"emergency stop: /status {want}", lambda: shaped(status(P1T6), want) == want,
               seen=lambda: shaped(status(P1T6), want))
    want = {"temperatures": {"nozzles": [{"target": 0}], "bed": {"target": 0}, "chamber": {"target": 0}},
            "fans": {"part": 0, "aux": 10, "chamber": 10}, "homed_axes": "", "state": "IDLE"}
    wait_check(t, f"emergency stop: printer_status {want}", lambda: shaped(printer_status(orca), want) == want,
               seen=lambda: shaped(printer_status(orca), want))


def console_text(orca):
    """The G-code Console's log, its console_output field, as the window shows it; None while it is not open."""
    ref = next((w["ref"] for w in other_windows(orca) if w.get("title") == CONSOLE), None)
    for line in window_lines(orca, ref) if ref else []:
        m = re.search(r'text = "(.*)" \(wxTextCtrl\) name=console_output', line)
        if m:
            return m.group(1).replace("\\n", "\n")
        if "name=console_output" in line:
            return ""
    return None


def console(orca):
    press(orca, {"label": "Console"})
    check("console (feature in progress): Console opens \"G-code Console\"",
          checks.reached(lambda: console_text(orca) is not None, "the console opens"), other_windows(orca))
    for line, payload, result, reason, output, shown in (
            ("M115", {"param": "M115\n"}, 0, None, ["FIRMWARE_NAME:Klipper FIRMWARE_VERSION:v0.12.0-sim"],
             "FIRMWARE_NAME:Klipper FIRMWARE_VERSION:v0.12.0-sim"),
            ("M999", {"param": "M999\n"}, 0, None, ["// Unknown command:\"M999\""], "// Unknown command:\"M999\""),
            ("G1 X10", {"param": "G1 X10\n"}, -4, "Must home axis first", None, "Must home axis first")):
        name = f"console {line}"
        since = mark(P1T6)
        orca.call("widget_set_value", target={"name": "console_input"}, value=line, submit=False)
        orca.call("widget_click", target={"label": "Send", "within": CONSOLE})
        request = one_request(name, since, "print.gcode_line", payload, result, reason)
        if request is not None and output is not None:
            t.equal(f"{name}: answered with output {output}", (reply_to(request) or {}).get("output"), output)
        wait_check(t, f"{name}: the console shows \"> {line}\" and then {shown!r}",
                   lambda: f"> {line}\n" in (console_text(orca) or "")
                   and shown in (console_text(orca) or "").split(f"> {line}\n", 1)[-1],
                   seen=lambda: console_text(orca))
    escape(orca, CONSOLE)


def body(orca, datadir):
    checks.start(orca)
    if not before(t, [P1T6]):
        return
    if not connect(t, orca, P1T6):
        return
    device_page(orca, "Status")
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Extrude cold", lambda: extrude_cold(orca)),
                       ("Nozzle 200", lambda: nozzle(orca)),
                       ("Bed 60", lambda: bed(orca)),
                       ("Chamber", lambda: chamber(orca)),
                       ("Jog unhomed", lambda: jog_unhomed(orca)),
                       ("Jog", lambda: jog(orca)),
                       ("Extrude hot", lambda: extrude_hot(orca)),
                       ("Fans", lambda: fans(orca)),
                       ("Lamp", lambda: lamp(orca)),
                       ("Motors off", lambda: motors_off(orca)),
                       ("Firmware restarting", lambda: firmware_restarting(orca)),
                       ("Emergency stop", lambda: emergency_stop(orca)),
                       ("Console", lambda: console(orca))):
        t.scenario(name, step)
        # A step that failed may leave a question open; the next starts without it.
        close_dialogs(orca)


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
