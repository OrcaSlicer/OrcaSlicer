"""Checks the OPCP 5T, a printer with five tools and no unit: their nozzles and spool holders, tool select, unloads and
loads from a tool's own spool holder, a holder's filament set on a tool past T1, the fans a printer without an aux fan
offers, a print on two tools with its own nozzle offset calibration, the calibration steps only a multi-tool printer
has, the nozzle rack's spares and a swap, and the purification at print end of a printer that purifies only inside;
then, on the 5T AMS, whose unit feeds T0, the same print mapped to a lane and a holder. Its design is the
test_opcp_multitool entry of tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, installs the Generic ToolChanger Printer
0.4, and adds the 5T, then the 5T AMS, of the simulator at ORCA_OPCP_SIM as a person does, after checking that no one
else uses either. It leaves on the 5T the calibration finished, T3's holder PETG, T3 on the rack's 0.6 nozzle and the
time scale 10, and on the 5T AMS its print stopped, which the next OPCP test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_multitool.py [--bin PATH] [--datadir PATH].
"""
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks  # noqa: E402
from opcp_sim import (DEPLOYED, P5T, P5TA, before, button_state, check_deployed, close_dialogs, connect, device_page,  # noqa: E402
                      dialogs, error_windows, event, main_lines, mark, other_windows, printer_status, run,
                      option_switch, press_option, sent, start_calibration, steps, status, summary, ticks,
                      toggles, wait_check, window_lines)

TOKEN = "opcp-multitool-test-token"
OPTIONS, PURIFY = "Print Options", "Purify Air at Print End"
OFFSET = "nozzle_offset_cali"  # the Nozzle Offset Calibration switch's name
SETTING = "AMS Materials Setting"
TOOLCHANGER = {"vendor": "Custom", "model": "Generic ToolChanger Printer", "nozzles": ["0.4"]}
PRINTER, PROCESS, PLA = "MyToolChanger 0.4 nozzle", "0.20mm Standard @MyToolChanger", "Generic PLA @MyToolChanger"
CUBE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tests", "data", "20mm_cube.obj")
CHANGE = "print.ams_change_filament"
# A load's temperature hints, both taken from its holder: the middle of the holder's range, T2's PLA 190 to 230 °C
# and T4's ASA 240 to 270 °C.
LOAD_TEMP = {2: 210, 4: 255}
DEPLOYED_TOOLS = DEPLOYED[P5T]["tools"]
t = Checks()
check = t.check


def one_request(name, since, command, payload):
    """opcp_sim.one_request() in this test's checks, for an answer of 0."""
    return sim.one_request(t, name, since, command, payload)


def tools(orca):
    """printer_status's tools as {id, filament, slot}, in id order."""
    return [{"id": x["id"], "filament": x["filament"], "slot": x["slot"]} for x in printer_status(orca)["tools"]]


def tools_as(changed):
    """The five tools as deployed, each as {id, filament, slot}, but those `changed` gives ({id: (filament, slot)})."""
    out = []
    for x in DEPLOYED_TOOLS:
        filament, held = changed.get(x["id"], (x["filament"], x["slot"]))
        out.append({"id": x["id"], "filament": filament, "slot": held})
    return out


def pick_holder(orca, tool):
    """Picks tool `tool`'s spool holder, as a person does: its pane's button, which the tab numbers from 1 ("T3" for
    T2), then the holder, named "Ext T<tool>"."""
    orca.call("widget_click", target={"label": f"T{tool + 1}", "class": "Button"})
    orca.call("widget_click", target={"label": f"Ext T{tool}", "class": "AMSLib"})


def holder_load(name, orca, tool):
    """Loads tool `tool` from its spool holder and presses Done at the printer's confirm step. Returns the mark."""
    pick_holder(orca, tool)
    check(f"{name}: Load is enabled", checks.reached(lambda: button_state(orca, "Load") is True, "Load is enabled"),
          button_state(orca, "Load"))
    since = mark(P5T)
    orca.call("widget_click", target={"label": "Load"})
    one_request(name, since, CHANGE, {"ams_id": 255 - tool, "slot_id": 0, "extruder_id": tool, "curr_temp": LOAD_TEMP[tool],
                                      "tar_temp": LOAD_TEMP[tool]})
    # The confirm step: the printer waits 20 s at ams_status 262 for the person to see the filament come out. The step
    # panel shows its title a moment after, and opening it shows its buttons.
    at_confirm = checks.reached(lambda: status(P5T).get("ams_status") == 262, "the confirm step", 60)
    check(f"{name}: the printer waits at its confirm step (ams_status 262)", at_confirm, status(P5T).get("ams_status"))
    if not at_confirm:
        return since
    title = checks.reached(lambda: any('label "Filament loading..."' in line for line in main_lines(orca, "loading")),
                           "the step panel's title shows", 10)
    if title:
        orca.call("widget_click", target={"label": "Filament loading..."})
    offered = checks.reached(lambda: button_state(orca, "Done") is not None and button_state(orca, "Retry") is not None,
                             "the step panel's buttons show", 10)
    check(f"{name}: at ams_status 262 the step panel offers Done and Retry (fix in progress: OPCP's confirm step)",
          offered, main_lines(orca, "Done"))
    if offered:
        done = mark(P5T)
        orca.call("widget_click", target={"label": "Done", "class": "Button"})
        one_request(f"{name}: Done", done, "print.ams_control", {"param": "done"})
    return since


def tool_select(orca):
    since = mark(P5T)
    orca.call("widget_set_value", target={"class": "wxChoice"}, value="Toolhead 3")
    one_request("tool select Toolhead 3", since, "print.select_extruder", {"extruder_index": 2})
    wait_check(t, "tool select: current_tool 2", lambda: printer_status(orca)["current_tool"] == 2)


def holder_cycle(orca, tool):
    """Unloads tool `tool`, which starts loaded from its own spool holder, then loads it from the holder again."""
    name = f"T{tool}'s holder"
    pick_holder(orca, tool)
    check(f"{name} unload: Unload is enabled", checks.reached(lambda: button_state(orca, "Unload") is True, "Unload"),
          button_state(orca, "Unload"))
    since = mark(P5T)
    orca.call("widget_click", target={"label": "Unload"})
    one_request(f"{name} unload", since, CHANGE,
                {"ams_id": 255 - tool, "slot_id": 255, "extruder_id": tool, "curr_temp": 210, "tar_temp": 210})
    wait_check(t, f"{name} unload: tools[{tool}] holds nothing",
               lambda: tools(orca)[tool] == {"id": tool, "filament": False, "slot": None}, timeout_s=60,
               seen=lambda: tools(orca)[tool])
    pick_holder(orca, tool)
    check(f"{name}, its tool empty: Unload is disabled",
          checks.reached(lambda: button_state(orca, "Unload") is False, "Unload is disabled"), button_state(orca, "Unload"))
    holder_load(f"{name} load", orca, tool)
    wait_check(t, f"{name} load: every tool as deployed", lambda: tools(orca) == tools_as({}), timeout_s=60,
               seen=lambda: tools(orca))


def holder_edit(orca):
    """T3's holder set to PETG, a tool past T1 that a check for Bambu's two nozzles once refused."""
    device_page(orca, "Status")
    pick_holder(orca, 3)
    orca.call("widget_click", target={"label": "Ext T3", "class": "AMSLib"}, x=26, y=62)
    opened = checks.reached(lambda: any(d.get("title") == SETTING for d in dialogs(orca)), "the slot dialog opens")
    if not check(f"holder edit: T3's holder's edit strip opens \"{SETTING}\"", opened, dialogs(orca)):
        return
    orca.call("widget_set_value", target={"class": "ComboBox", "label": "Filament", "within": SETTING}, value="Generic PETG")
    since = mark(P5T)
    answer = orca.call("dialog_answer", dialog={"title": SETTING}, button="Confirm")
    check("holder edit: Confirm is not held by a dialog it opens", "blocked_by_dialog" not in json.dumps(answer), answer)
    closed = checks.reached(lambda: not any(d.get("title") == SETTING for d in dialogs(orca)), "the slot dialog closes")
    check(f"holder edit: \"{SETTING}\" closes", closed, dialogs(orca))
    close_dialogs(orca)
    one_request("holder edit", since, "print.ams_filament_setting", {"ams_id": 252, "slot_id": 0, "tray_type": "PETG",
                                                                           "tray_info_idx": "OFYPdQJh"})

    def holder_type():
        return next((s.get("tray_type") for s in status(P5T).get("vir_slot", []) if str(s.get("id")) == "252"), None)
    wait_check(t, "holder edit: /status vir_slot 252 reads PETG", lambda: holder_type() == "PETG", seen=holder_type)


def fans(orca):
    device_page(orca, "Status")
    orca.call("widget_click", target={"class": "FanSwitchButton"})
    opened = checks.reached(lambda: any("FanControlPopupNew" in (d.get("class") or "") for d in dialogs(orca)),
                            "the fan panel opens")
    lines = window_lines(orca, "dialog") if opened else []
    names = [m.group(1) for m in (re.search(r'label "(.*)" \(wxStaticText\)', line) for line in lines) if m]
    check("fans: the fan panel's fans are exactly Parts and Exhaust", opened and names == ["Parts", "Exhaust"],
          names or dialogs(orca))
    since = mark(P5T)
    # The first fan row's "+" (FanOperate, 154 × 28): the right end of the row.
    orca.call("widget_click", target={"class": "FanOperate", "index": 0}, x=145, y=14)
    one_request("Parts raised", since, "print.set_fan", {"fan_index": 1, "speed": 10})
    wait_check(t, "Parts raised: fans.part 10", lambda: printer_status(orca)["fans"]["part"] == 10)
    if opened:
        orca.call("dialog_answer", button="close")


def two_tools(orca, folder):
    orca.call("view_set", tab="prepare")
    checks.run(orca, "project_import", paths=[CUBE, CUBE])
    checks.run(orca, "settings_set", target="object", object=1, values={"extruder": 3})
    checks.run(orca, "object_arrange")
    checks.run(orca, "project_save", path=os.path.join(folder, "opcp_multitool.3mf"), overwrite=True)
    checks.run(orca, "plate_slice")
    since = mark(P5T)
    orca.call("print_start")
    opened = checks.reached(lambda: any(d.get("title") == "Send print job" for d in dialogs(orca)), "the print dialog opens")
    check("print: print_start opens \"Send print job\"", opened, dialogs(orca))
    if not opened:
        return
    # The 5T offers nozzle offset calibration at level 2, so the dialog shows it with its automatic mode.
    check("print: the dialog shows Nozzle Offset Calibration", option_switch(orca, OFFSET) is not None,
          window_lines(orca, "dialog"))
    timelapse, offset = option_switch(orca, "timelapse"), option_switch(orca, OFFSET)
    check("print: its switch is one segment wider than Timelapse's: Auto, On and Off",
          timelapse is not None and offset is not None and offset[1] - timelapse[1] == (timelapse[1] - 8) // 2,
          (timelapse, offset))
    press_option(orca, "timelapse", "Off", segments=2)
    press_option(orca, "bed_leveling", "Off")
    press_option(orca, "flow_cali", "Off")
    press_option(orca, OFFSET, "On")
    orca.call("dialog_answer", dialog={"title": "Send print job"}, button="Send")
    wait_check(t, "print: the printer got print.project_file", lambda: sent(since, "print.project_file"), timeout_s=120)
    # With no unit nothing is mapped: each filament prints on the tool its G-code names, from that tool's own holder.
    start = {"param": "Metadata/plate_1.gcode", "file": "opcp_multitool.gcode.3mf",
             "timelapse": False, "auto_bed_leveling": 0, "extrude_cali_flag": 0, "nozzle_offset_cali": 1}
    got = one_request("print on two tools: an unmapped start with its job options", since, "print.project_file", start)
    t.equal("print on two tools: the start carries exactly those fields",
            {k: v for k, v in dict(got or {}).items() if k not in ("command", "sequence_id")}, start)
    orca.call("view_set", tab="device")
    device_page(orca, "Status")
    wait_check(t, "print: state reaches RUNNING", lambda: printer_status(orca)["state"] == "RUNNING", timeout_s=60)
    t.equal("print: before RUNNING the reports set stg_cur 39 (nozzle offset calibration) and neither 1 nor 8",
            steps(since), [39])
    stop_job(orca, P5T, "stop")


def stop_job(orca, printer, name):
    """Stops `printer`'s running job from the job panel's Stop and checks its end: the question, print.stop, FAILED with
    the cancel error and, once the printer has reported for 5 s, no error window."""
    # The job panel's Stop is enabled once the tab has taken in the running job.
    wait_check(t, f"{name}: the job panel's Stop is enabled",
               lambda: any('"Stop" (ScalableButton)' in line and "[disabled]" not in line for line in main_lines(orca, "Stop")))
    since = mark(printer)
    orca.call("widget_click", target={"label": "Stop", "class": "ScalableButton"})
    question = checks.reached(lambda: next((w for w in other_windows(orca) if w.get("title") == "Cancel print"), None),
                              "the stop question opens")
    text = "\n".join(window_lines(orca, next(w["ref"] for w in other_windows(orca) if w.get("title") == "Cancel print"))) \
        if question else ""
    check(f"{name}: \"Are you sure you want to stop this print?\" asks", "Are you sure you want to stop this print?" in text,
          other_windows(orca))
    if question:
        orca.call("widget_click", target={"label": "Yes", "within": "Cancel print"})
    one_request(name, since, "print.stop", {})
    wait_check(t, f"{name}: state FAILED, error_code 50348044",
               lambda: (printer_status(orca)["state"], printer_status(orca)["error_code"]) == ("FAILED", 50348044),
               seen=lambda: (printer_status(orca)["state"], printer_status(orca)["error_code"]))
    wait_check(t, f"{name}: the printer's clock ran 5 s past it", lambda: sim.reported(since, 5))
    t.equal(f"{name}: no error window", error_windows(orca), [])


def mapped_print(orca):
    """The two-tool project on the 5T AMS, whose unit feeds T0: a lane for filament 0, T2's holder for filament 2."""
    if not connect(t, orca, P5TA):
        return
    check_deployed(t, orca, P5TA)
    orca.call("view_set", tab="prepare")
    # Selecting another printer clears the slice.
    checks.run(orca, "plate_slice")
    since = mark(P5TA)
    orca.call("print_start")
    opened = checks.reached(lambda: any(d.get("title") == "Send print job" for d in dialogs(orca)), "the print dialog opens")
    check("mapped: print_start opens \"Send print job\"", opened, dialogs(orca))
    if not opened:
        return
    press_option(orca, "timelapse", "Off", segments=2)
    press_option(orca, "bed_leveling", "Off")
    press_option(orca, "flow_cali", "Off")
    press_option(orca, OFFSET, "On")
    orca.call("dialog_answer", dialog={"title": "Send print job"}, button="Send")
    wait_check(t, "mapped: the printer got print.project_file", lambda: sent(since, "print.project_file"), timeout_s=120)
    mapping = [{"filament_index": 0, "ams_id": 0, "slot_id": 0, "extruder_id": 0},
               {"filament_index": 2, "ams_id": 253, "slot_id": 0, "extruder_id": 2}]
    start = {"param": "Metadata/plate_1.gcode", "file": "opcp_multitool.gcode.3mf", "filament_mapping": mapping,
             "timelapse": False, "auto_bed_leveling": 0, "extrude_cali_flag": 0, "nozzle_offset_cali": 1}
    got = one_request("mapped: lane A1 and T2's holder, filament 1, unused, left out and nothing renumbered", since,
                      "print.project_file", start)
    t.equal("mapped: the start carries exactly those fields",
            {k: v for k, v in dict(got or {}).items() if k not in ("command", "sequence_id")}, start)
    orca.call("view_set", tab="device")
    device_page(orca, "Status")
    wait_check(t, "mapped: state reaches RUNNING", lambda: printer_status(orca)["state"] == "RUNNING", timeout_s=90)
    stop_job(orca, P5TA, "mapped stop")


def calibration(orca):
    event(P5T, "speed", value="10")
    device_page(orca, "Status")
    # The Control header's Calibration, the second button of that name after the main window's Calibration tab.
    orca.call("widget_click", target={"label": "Calibration", "class": "Button", "index": 1})
    shown = checks.reached(lambda: next((d for d in dialogs(orca) if d.get("title") == "Calibration"), None),
                           "the calibration dialog opens")
    message = next((d.get("message", "") for d in dialogs(orca) if d.get("title") == "Calibration"), "")
    want = {"Bed leveling": True, "Vibration compensation": True, "Motor noise cancellation": True,
            "Nozzle offset calibration": True, "High-temperature Heatbed Calibration": False,
            "Nozzle clumping detection Calibration": True}
    t.equal("calibration: the dialog's steps, and no Micro lidar calibration", ticks(message) if shown else None, want)
    if not shown:
        return
    since = mark(P5T)
    start_calibration(orca)
    one_request("calibration", since, "print.calibration", {"option": 94})
    wait_check(t, "calibration: /status stg [13, 1, 3, 25, 39, 65]", lambda: status(P5T).get("stg") == [13, 1, 3, 25, 39, 65],
               seen=lambda: status(P5T).get("stg"))
    wait_check(t, "calibration: state FINISH within 120 s", lambda: printer_status(orca)["state"] == "FINISH",
               timeout_s=120, seen=lambda: printer_status(orca)["state"])
    close_dialogs(orca)


def parts(orca):
    """The Printer Parts dialog's rows, each (name, diameter) from its message ("Tool 1 | Hardened Steel | 0.4mm |
    Standard"), the dialog then closed."""
    orca.call("widget_click", target={"label": "Printer Parts"})
    checks.reached(lambda: any(d.get("title") == "Printer Parts" for d in dialogs(orca)), "Printer Parts opens")
    message = next((d.get("message", "") for d in dialogs(orca) if d.get("title") == "Printer Parts"), "")
    rows = [tuple(cell.strip() for cell in line.split("|")) for line in message.splitlines()]
    return [(r[0], r[2]) for r in rows if len(r) == 4 and (r[0].startswith("Tool ") or r[0].startswith("Spare"))]


def rack(orca):
    device_page(orca, "Status")
    want = [(f"Tool {n}", "0.4mm") for n in range(1, 6)] + \
           [("Spare nozzle 1", "0.4mm"), ("Spare nozzle 2", "0.6mm"), ("Spare nozzle 3", "0.2mm")]
    t.equal("rack: Printer Parts lists the five tools' 0.4 nozzles and the spares 5 (0.4), 6 (0.6) and 7 (0.2) in id "
            "order (fix in progress, F18 and F19)", parts(orca), want)
    close_dialogs(orca)
    event(P5T, "nozzle_swap", tool="3", nozzle="6")
    wait_check(t, "swap: the summary's T3 hnow 6 and spare_nozzles ids 5, 3 and 7",
               lambda: summary(P5T)["tools"][3]["hnow"] == 6 and [n["id"] for n in summary(P5T)["spare_nozzles"]] == [5, 3, 7],
               seen=lambda: (summary(P5T)["tools"][3]["hnow"], summary(P5T)["spare_nozzles"]))
    nozzles = [{"diameter": 0.6 if n == 3 else 0.4, "type": "hardened_steel"} for n in range(5)]
    wait_check(t, "swap: tools[3].nozzle 0.6 hardened steel, the other four tools' 0.4",
               lambda: [x["nozzle"] for x in printer_status(orca)["tools"]] == nozzles,
               seen=lambda: [x["nozzle"] for x in printer_status(orca)["tools"]])
    want = [(f"Tool {n}", "0.6mm" if n == 4 else "0.4mm") for n in range(1, 6)] + \
           [("Spare nozzle 1", "0.4mm"), ("Spare nozzle 2", "0.4mm"), ("Spare nozzle 3", "0.2mm")]
    t.equal("swap: Printer Parts shows T3's 0.6 and the spare 3 (0.4) in id order", parts(orca), want)
    since = mark(P5T)
    orca.call("widget_click", target={"label": "Refresh", "within": "Printer Parts"})
    one_request("Refresh", since, "print.refresh_nozzle", {})
    wait_check(t, "Refresh: the printer's next report is a full snapshot",
               lambda: next((e["command"] for e in since.after() if e["dir"] == "out" and e["command"].startswith("push_status")),
                            None) == "push_status (full)",
               seen=lambda: [e["command"] for e in since.after() if e["dir"] == "out"][:3])
    t.equal("Refresh: tools[3].nozzle still 0.6 hardened steel", printer_status(orca)["tools"][3]["nozzle"],
            {"diameter": 0.6, "type": "hardened_steel"})
    close_dialogs(orca)


def purification(orca):
    """The Print Options dialog of a printer that purifies only inside: the switch, without the inside/outside choice."""
    device_page(orca, "Status")
    orca.call("widget_click", target={"label": OPTIONS})
    opened = checks.reached(lambda: any(d.get("title") == OPTIONS for d in dialogs(orca)), "the Print Options dialog opens")
    if not check(f"purification: \"{OPTIONS}\" opens", opened, dialogs(orca)):
        return
    def switch():
        return toggles(window_lines(orca, "dialog")).get(PURIFY, (None, None))

    def level():
        return status(P5T).get("print_options", {}).get("air_purification")
    t.equal(f"purification: \"{PURIFY}\" reads checked, as print_options.air_purification is 1", (switch()[1], level()),
            (True, 1))
    t.equal("purification: the dialog lists no purify_air_mode",
            [line for line in window_lines(orca, "dialog") if "name=purify_air_mode" in line], [])
    for value, want in ((False, 0), (True, 1)):
        since = mark(P5T)
        orca.call("widget_click", target=switch()[0])
        name = f"purification {'on' if value else 'off'}"
        one_request(name, since, "print.print_option", {"air_purification": want})
        wait_check(t, f"{name}: print_options.air_purification {want}", lambda: level() == want, seen=level)
    orca.call("dialog_answer", dialog={"title": OPTIONS}, button="close")


def body(orca, datadir):
    checks.run(orca, "printer_install", models=[TOOLCHANGER], preset_changes="discard")
    checks.start(orca, printer=PRINTER, process=PROCESS, filaments=[PLA] * 3, colours=["#F72323", "#26A69A", "#FFC107"])
    if not before(t, [P5T, P5TA]):
        return
    if not connect(t, orca, P5T):
        return
    device_page(orca, "Status")
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P5T)),
                       ("Tool select", lambda: tool_select(orca)),
                       ("Holder T2", lambda: holder_cycle(orca, 2)),
                       ("Holder T4", lambda: holder_cycle(orca, 4)),
                       ("Fans", lambda: fans(orca)),
                       ("Holder edit", lambda: holder_edit(orca)),
                       ("A print on two tools", lambda: two_tools(orca, datadir)),
                       ("Calibration steps", lambda: calibration(orca)),
                       ("Nozzle rack", lambda: rack(orca)),
                       ("Purification inside only", lambda: purification(orca)),
                       ("A mapped print, on the 5T AMS", lambda: mapped_print(orca))):
        t.scenario(name, step)
        # A step that failed may leave a question or a window open; the next starts without it.
        close_dialogs(orca)
        for w in other_windows(orca):
            orca.call("keyboard_press", target={"ref": w["ref"]}, keys="Escape")


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
