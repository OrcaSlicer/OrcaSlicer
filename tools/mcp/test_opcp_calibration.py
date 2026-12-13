"""Checks the OPCP 1T6's calibrations and firmware update: the Calibration dialog's steps as print.calibration's
option bits and the system job followed to its end; the pressure-advance history table's add, edit and delete; the
Calibration tab's automatic pressure-advance and flow-ratio calibrations followed to their results, keyed by the
slot, each offered as the manifest's flag says; the saved entry picked for a slot in its settings, then the default
again; a firmware update offered, confirmed and followed to success, then one that fails; and, on the 5T, a
pressure-advance entry made by hand for a tool past T2, edited and deleted, each request naming that tool and its
own nozzle. Its design is the test_opcp_calibration entry of tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6, then the 5T, of the
simulator at ORCA_OPCP_SIM as a person does, after checking that no one else uses either. It leaves on the 1T6
firmware 1.2.0-sim with 1.3.0-sim still offered, the automatic pressure-advance result in its table, slot A1 on the
default entry and the time scale 4, and on the 5T tool 4 on the rack's spare nozzle 5; the next OPCP test's reset
takes both back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_calibration.py [--bin PATH] [--datadir PATH].
"""
import itertools
import json
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks, until  # noqa: E402
from orca_mcp import McpError  # noqa: E402
from opcp_sim import (P1T6, P5T, before, check_deployed, close_dialogs, connect, device_page, dialogs, event,  # noqa: E402
                      main_lines, mark, other_windows, printer_status, run, sent, start_calibration, status, summary,
                      ticks, wait_check, window_lines)

TOKEN = "opcp-calibration-test-token"
CALIBRATION = "Calibration"
HEATBED = "High-temperature Heatbed Calibration"
STAGES = [13, 12, 1, 3, 25, 40]
STAGE_NAMES = ["Homing toolhead", "Calibrating Micro Lidar", "Auto bed leveling", "Vibration compensation",
               "Motor noise cancellation", "High temperature auto bed leveling"]
HISTORY = "Flow Dynamics Calibration Result"
NEW = "New Flow Dynamic Calibration"
EDIT = "Edit Flow Dynamics Calibration"
# The 5T's tool past T2 that gets an entry by hand, its high-flow nozzle from the rack, and the app's nozzle_id
# forms for a 0.4 nozzle of high and of standard flow (T0's).
TOOL, SPARE = 4, 5
HIGH_FLOW_ID, STANDARD_ID = "HH00-0.4", "HS00-0.4"
# The tools as the Device tab labels them, "T5" for tool id 4: the New dialog's Extruder choice lists them, and the
# result window shows one button per tool, listing only the chosen tool's entries.
TOOL_LABEL = f"T{TOOL + 1}"
# The slot dialog of A1, its pressure-advance choice, and the filament A1 holds as deployed.
SETTING = "AMS Materials Setting"
PA_PROFILE = {"label": "PA Profile", "class": "ComboBox", "within": SETTING}
A1_PLA = "OFDSrzZ8"
# T1 of the 5T, which the Device tab labels "T2", the rack's 0.6 spare, and its holder's Generic TPU: a filament the
# tool changer's presets offer, so the holder's dialog lists the entry made for it.
T1, T1_LABEL, SPARE_06, T1_ENTRY, STANDARD_06 = 1, "T2", 6, "opcp_t1_06", "HS00-0.6"
T1_TPU = "OFgbpcy9"
t = Checks()
check = t.check
place = {}  # the Mark of the saved automatic pressure-advance result


def one_request(name, since, command, payload, reply=None):
    """opcp_sim.one_request() in this test's checks."""
    return sim.one_request(t, name, since, command, payload, reply)


def dialog(orca, title):
    return next((d for d in dialogs(orca) if d.get("title") == title), None)


def rows(orca):
    """The calibration dialog's stage list, each (name, note)."""
    return [(m.group(1), m.group(2)) for m in (re.search(r'row "(.*?)"(?: \[(.*)\])?$', line.strip())
                                               for line in window_lines(orca, "dialog")) if m]


def calibration_dialog(orca):
    event(P1T6, "speed", value="10")
    device_page(orca, "Status")
    # The Control header's Calibration: the second button of that name, after the main window's Calibration tab.
    orca.call("widget_click", target={"label": CALIBRATION, "class": "Button", "index": 1})
    shown = checks.reached(lambda: dialog(orca, CALIBRATION), "the calibration dialog opens")
    want = {"Micro lidar calibration": True, "Bed leveling": True, "Vibration compensation": True,
            "Motor noise cancellation": True, HEATBED: False}
    t.equal("dialog: its steps, and no Nozzle offset calibration or Nozzle clumping detection Calibration",
            ticks(dialog(orca, CALIBRATION)["message"]) if shown else None, want)
    if not shown:
        return
    # The step switches are the dialog's CheckBox toggles, in the order its message lists them.
    orca.call("widget_set_value", target={"class": "CheckBox", "index": list(want).index(HEATBED), "within": CALIBRATION},
              value=True)
    t.equal("dialog: the heatbed step ticked", ticks(dialog(orca, CALIBRATION)["message"]).get(HEATBED), True)
    since = mark(P1T6)
    start_calibration(orca)
    one_request("calibration", since, "print.calibration", {"option": 47})
    want = {"stg": STAGES, "print_type": "system", "subtask_name": "auto_cali_for_user"}
    wait_check(t, f"calibration: /status {want}", lambda: {k: status(P1T6).get(k) for k in want} == want,
               seen=lambda: {k: status(P1T6).get(k) for k in want})
    codes, names, end = [], [], time.monotonic() + 120
    while time.monotonic() < end and printer_status(orca)["state"] != "FINISH":
        codes.append(printer_status(orca).get("stage_code"))
        names.append(tuple(name for name, _ in rows(orca)))
        time.sleep(0.5)
    sampled = [c for c, _ in itertools.groupby(c for c in codes if c in STAGES)]
    check("calibration: sampled every 0.5 s, stage_code reads a subsequence of the six stages in order",
          sampled == [c for c in STAGES if c in sampled], sampled)
    t.equal("calibration: the dialog lists the six stages while it runs",
            next((n for n in reversed(names) if n), ()), tuple(STAGE_NAMES))
    wait_check(t, "calibration: state FINISH within 120 s", lambda: printer_status(orca)["state"] == "FINISH",
               timeout_s=5, seen=lambda: printer_status(orca)["state"])
    wait_check(t, "calibration: the dialog's button reads \"Completed\"",
               lambda: any('button "Completed"' in line for line in window_lines(orca, "dialog")),
               seen=lambda: [line.strip() for line in window_lines(orca, "dialog") if "button" in line])
    close_dialogs(orca)


def auto_offered(orca, page):
    """Whether the Calibration tab's `page` (Flow Dynamics, Flow ratio) offers Auto-Calibration."""
    orca.call("view_set", tab="calibration")
    orca.call("widget_click", target={"label": page, "class": "TabButton"})
    return checks.reached(lambda: any('"Auto-Calibration" (CaliPageButton)' in line for line in main_lines(orca, "Auto")),
                          f"{page} offers Auto-Calibration", 10)


def grid_value(orca, label):
    """The value of the result page's field `label` ("Factor K", "Flow Ratio"), and the slot title over the grid."""
    lines = main_lines(orca)
    value = next((m.group(1) for m in (re.search(rf'text "{label}" = "([^"]*)" \(GridTextInput\)', line) for line in lines)
                  if m), None)
    title = next((m.group(1) for m in (re.search(r'label "([A-Z]\d+)" \(Label\)', line) for line in lines) if m), None)
    return title, value


def automatic(orca, page, command, payload, stages, subtask, result_command, field, value_key, low, high):
    """Runs the Calibration tab's `page` Auto-Calibration on A1 to its result page and checks each exchange; returns
    the result's value for A1, or None."""
    offered = auto_offered(orca, page)
    check(f"{page}: the Calibration tab offers Auto-Calibration", offered,
          [line.strip() for line in main_lines(orca, "CaliPageButton")])
    if not offered:
        return None
    orca.call("widget_click", target={"label": "Auto-Calibration", "class": "CaliPageButton"})
    # The slots are radio buttons in lane order, A1 first; Calibrate is pressed once the page offers it enabled.
    wait_check(t, f"{page}: the slots and an enabled Calibrate show",
               lambda: any("(wxRadioButton)" in line for line in main_lines(orca, "radio")) and
               any('"Calibrate" (CaliPageButton)' in line and "[disabled]" not in line
                   for line in main_lines(orca, "Calibrate")))
    orca.call("widget_set_value", target={"class": "wxRadioButton", "index": 0}, value=True)
    wait_check(t, f"{page}: A1's radio is ticked",
               lambda: "[checked]" in next(line for line in main_lines(orca, "radio") if "(wxRadioButton)" in line))
    since = mark(P1T6)
    # Pressed by the ref of the one the page shows: each wizard has its own Calibrate, the other page's hidden.
    shown = next(re.search(r"\[(w\d+)\]", line).group(1) for line in main_lines(orca, "Calibrate")
                 if '"Calibrate" (CaliPageButton)' in line)
    orca.call("widget_click", target=shown)
    check(f"{page}: Calibrate sends {command} within 10 s",
          checks.reached(lambda: sent(since, command), f"{command} is sent", 10),
          [(d.get("title"), d.get("message")) for d in dialogs(orca)])
    request = one_request(f"{page}: Calibrate on A1", since, command, payload)
    entries = (request or {}).get("filaments") or []
    want = {"ams_id": 0, "slot_id": 0, "extruder_id": 0, "filament_id": "OFDSrzZ8"}
    t.equal(f"{page}: one filaments entry", [sim.shaped(e, want) for e in entries], [want])
    want = {"stg": stages, "subtask_name": subtask}
    wait_check(t, f"{page}: /status {want}", lambda: {k: status(P1T6).get(k) for k in want} == want,
               seen=lambda: {k: status(P1T6).get(k) for k in want})
    wait_check(t, f"{page}: state FINISH", lambda: printer_status(orca)["state"] == "FINISH", timeout_s=120,
               seen=lambda: printer_status(orca)["state"])
    got = one_request(f"{page}: the result read", since, result_command, {"nozzle_diameter": "0.4"})
    results = [e for e in ((sim.answer(got) or {}).get("filaments") or []) if (e.get("ams_id"), e.get("slot_id")) == (0, 0)] \
        if got else []
    value = float(results[0][value_key]) if len(results) == 1 else None
    check(f"{page}: one result for (0, 0), {value_key} {low} to {high}", value is not None and low <= value <= high,
          results)
    wait_check(t, f"{page}: Next is enabled", lambda: any('"Next" (CaliPageButton)' in line and "[disabled]" not in line
                                                       for line in main_lines(orca, "Next")))
    orca.call("widget_click", target={"label": "Next", "class": "CaliPageButton"})
    wait_check(t, f"{page}: the result page shows {value} for A1",
               lambda: grid_value(orca, field)[0] == "A1" and value is not None and
               abs(float(grid_value(orca, field)[1] or "nan") - value) < 1e-6, seen=lambda: grid_value(orca, field))
    return value


def pressure_advance(orca):
    value = automatic(orca, "Flow Dynamics", "print.extrusion_cali", {"nozzle_diameter": "0.4"}, [13, 7, 8],
                      "auto_filament_cali", "print.extrusion_cali_get_result", "Factor K", "k_value", 0.012, 0.028)
    if value is None:
        return
    since = mark(P1T6)
    place["saved"] = since
    orca.call("widget_click", target={"label": "Finish", "class": "CaliPageButton"})
    request = one_request("Flow Dynamics: saved", since, "print.extrusion_cali_set", {})
    entries = (request or {}).get("filaments") or []
    t.equal("Flow Dynamics: the saved entry, the result's k for (0, 0), new",
            [(e.get("ams_id"), e.get("slot_id"), k(e), e.get("cali_idx")) for e in entries], [(0, 0, value, -1)])
    sim.told(t, orca, "Flow Dynamics: the app tells the result is saved",
             "Flow Dynamics Calibration result has been saved to the printer.", title="Orca Slicer info")


def page_buttons(orca):
    """The CaliPageButtons the Calibration tab shows, by label."""
    return sorted({m.group(1) for line in main_lines(orca, "CaliPageButton")
                   for m in [re.search(r'"(.*?)" \(CaliPageButton\)', line)] if m})


def offered_by_manifest(orca):
    since = mark(P1T6)
    for page, flag, kept in (("Flow Dynamics", "support_pa_calibration", ["Manage Result", "Manual Calibration"]),
                             ("Flow ratio", "support_flow_ratio_calibration", ["Manual Calibration"])):
        orca.call("view_set", tab="calibration")
        orca.call("widget_click", target={"label": page, "class": "TabButton"})
        offered = sorted(kept + ["Auto-Calibration"])
        wait_check(t, f"{page}: the page shows {offered}", lambda: page_buttons(orca) == offered,
                   seen=lambda: page_buttons(orca))
        event(P1T6, "flag", name=flag, value="false")
        wait_check(t, f"{page}, {flag} off: the page shows {kept}", lambda: page_buttons(orca) == kept,
                   seen=lambda: page_buttons(orca))
        event(P1T6, "flag", name=flag, value="true")
        wait_check(t, f"{page}, {flag} on: the page shows {offered}", lambda: page_buttons(orca) == offered,
                   seen=lambda: page_buttons(orca))
    sim.none_sent(t, "offered by the manifest: the app follows the pushed manifest without asking", since,
                  "pushing.pushall", "info.get_capabilities", "print.extrusion_cali", "print.flowrate_cali")


def a1():
    """A1 as /status reports it."""
    units = status(P1T6).get("ams", {}).get("ams", [])
    unit = next((u for u in units if str(u.get("id")) == "0"), {})
    return next((tray for tray in unit.get("tray", []) if str(tray.get("id")) == "0"), {})


def a1_cali_idx():
    return a1().get("cali_idx")


def a1_filament():
    return a1().get("tray_type"), a1().get("tray_color")


def open_a1(orca):
    """Opens A1's slot dialog with its edit strip; returns whether it opened."""
    device_page(orca, "Status")
    orca.call("widget_click", target={"label": "A1", "class": "AMSLib"})
    orca.call("widget_click", target={"label": "A1", "class": "AMSLib"}, x=26, y=62)
    return checks.reached(lambda: dialog(orca, SETTING), "the slot dialog opens")


def close_a1(orca):
    orca.call("dialog_answer", dialog={"title": SETTING}, button="close")
    until(lambda: dialog(orca, SETTING) is None, "the slot dialog closes")


def pa_choices(orca):
    """The PA Profile choice's options: the app lists them when asked for one it does not have."""
    try:
        orca.call("widget_set_value", target=PA_PROFILE, value="(no such entry)")
    except McpError as e:
        blob = json.dumps(e.payload) if e.payload else str(e)
        found = re.search(r'options\\?":\s*(\[.*?\])', blob)
        if found:
            return json.loads(found.group(1).replace('\\"', '"'))
        return str(e)
    return None


def pa_selected(orca):
    """The text the PA Profile choice shows: its widget_list line is `combo "PA Profile" = "<value>" (ComboBox)`."""
    for line in window_lines(orca, "dialog"):
        found = re.search(r'combo "PA Profile" = "(.*?)" \(ComboBox\)', line)
        if found:
            return found.group(1)
    return None


def pick_entry(orca, name, cali_idx, label):
    since = mark(P1T6)
    orca.call("widget_set_value", target=PA_PROFILE, value=label)
    orca.call("dialog_answer", dialog={"title": SETTING}, button="Confirm")
    one_request(f"{name}: the slot's filament", since, "print.ams_filament_setting",
                {"ams_id": 0, "slot_id": 0, "tray_type": "PLA"})
    one_request(f"{name}: the entry picked", since, "print.extrusion_cali_sel",
                {"ams_id": 0, "slot_id": 0, "cali_idx": cali_idx, "filament_id": A1_PLA, "nozzle_diameter": "0.4"})
    wait_check(t, f"{name}: /status A1's cali_idx {cali_idx}", lambda: a1_cali_idx() == cali_idx, seen=a1_cali_idx)
    t.equal(f"{name}: A1 still PLA F72323FF", a1_filament(), ("PLA", "F72323FF"))
    # The slot keeps what the dialog set for the printer's next 3 reports, so the dialog is opened again until it
    # shows the printer's choice.
    def shows():
        if dialog(orca, SETTING):
            close_a1(orca)
        return open_a1(orca) and pa_selected(orca) == label
    wait_check(t, f"{name}: the dialog, opened again, reads \"{label}\"", shows, interval_s=2,
               seen=lambda: pa_selected(orca))


def slot_entry(orca):
    if "saved" not in place:
        check("slot entry: the automatic result was saved", False)
        return
    def saved_entry():
        return next((e for e in table(place["saved"]) if e.get("filament_id") == A1_PLA), None)
    device_page(orca, "Status")
    wait_check(t, "slot entry: the app reads the table again after the save, and its answer holds the entry for A1's "
               "PLA", saved_entry, seen=lambda: table(place["saved"]))
    saved = saved_entry()
    reads = whole_reads(place["saved"])
    check("slot entry: from the save on, every read is of the whole table, {filament_id: \"\"} alone",
          bool(reads) and all(r == {"filament_id": ""} for r in reads), reads)
    t.equal("slot entry: each entry of its answer has its own nozzle_diameter 0.4",
            sorted({e.get("nozzle_diameter") for e in table(place["saved"])}), ["0.4"])
    if saved is None:
        return
    name, cali_idx = saved.get("name"), saved.get("cali_idx")
    check("slot entry: A1's edit strip opens \"AMS Materials Setting\"", open_a1(orca), dialogs(orca))
    t.equal("slot entry: the PA Profile choice lists exactly Default and the entry", pa_choices(orca), ["Default", name])
    t.equal("slot entry: the choice reads Default", pa_selected(orca), "Default")
    t.equal("slot entry: /status A1's cali_idx -1", a1_cali_idx(), -1)
    pick_entry(orca, "slot entry", cali_idx, name)
    pick_entry(orca, "slot entry, Default", -1, "Default")
    close_a1(orca)


def flow_ratio(orca):
    automatic(orca, "Flow ratio", "print.flowrate_cali", {}, [13, 7, 19], "abs_flowcalib_cali",
              "print.flowrate_get_result", "Flow Ratio", "flow_ratio", 0.5, 1.5)


def history_rows(orca, name="opcp_pa"):
    """The history table's rows named `name`, each (name, factor K) as its labels read."""
    lines = [line.strip() for line in window_lines(orca, "dialog")]
    names = [i for i, line in enumerate(lines) if f'label "{name}"' in line]
    out = []
    for i in names:
        k = next((re.search(r'label "(0\.\d+)"', line).group(1) for line in lines[i:i + 6]
                  if re.search(r'label "0\.\d+"', line)), None)
        out.append((name, k))
    return out


def history(orca):
    orca.call("view_set", tab="calibration")
    orca.call("widget_click", target={"label": "Flow Dynamics", "class": "TabButton"})
    version = summary_version()
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Manage Result"})
    shown = checks.reached(lambda: dialog(orca, HISTORY), f"\"{HISTORY}\" opens")
    check(f"history: Manage Result opens \"{HISTORY}\"", shown, dialogs(orca))
    request = one_request("history: read of the whole table", since, "print.extrusion_cali_get", {"filament_id": ""},
                          {"result": 0, "filaments": []})
    t.equal("history: the read names nothing but filament_id", fields(request) if request else None, {"filament_id": ""})
    if not shown:
        return
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "New", "within": HISTORY})
    opened = checks.reached(lambda: dialog(orca, NEW), f"\"{NEW}\" opens")
    check(f"history: New opens \"{NEW}\"", opened, dialogs(orca))
    if not opened:
        return
    orca.call("widget_set_value", target={"label": "Name", "class": "TextInput", "within": NEW}, value="opcp_pa",
              submit=False)
    orca.call("widget_set_value", target={"label": "Filament", "class": "ComboBox", "within": NEW}, value="Generic PLA")
    # The nozzle's flow must be picked: the dialog refuses OK without it ("The nozzle must be selected.").
    orca.call("widget_set_value", target={"label": "Nozzle", "class": "ComboBox", "within": NEW}, value="Standard")
    orca.call("widget_set_value", target={"label": "Factor K", "class": "TextInput", "within": NEW}, value="0.025",
              submit=False)
    orca.call("dialog_answer", dialog={"title": NEW}, button="OK")
    request = one_request("history: New saved (fix in progress, C3)", since, "print.extrusion_cali_set", {})
    entries = (request or {}).get("filaments") or []
    t.equal("history: the set's one entry (fix in progress, C3)",
            [(e.get("name"), e.get("filament_id"), k(e), e.get("cali_idx")) for e in entries],
            [("opcp_pa", "OFDSrzZ8", 0.025, -1)])
    wait_check(t, "history: the app reads the table again (fix in progress, C4)",
               lambda: len(sent(since, "print.extrusion_cali_get")) >= 1)
    wait_check(t, "history: the table lists opcp_pa with 0.025", lambda: history_rows(orca) == [("opcp_pa", "0.025")],
               seen=lambda: history_rows(orca))
    wait_check(t, "history: cali_version rose by one", lambda: summary_version() == version + 1,
               seen=summary_version)
    # Edit and delete act on the row's buttons; the row and its cali_idx come from the printer's table.
    row = next(iter(table(since)), None)
    check("history: the printer's table holds one entry", row is not None, table(since))
    if row is None:
        return
    wait_check(t, "history: the row's Edit is enabled",
               lambda: any('button "Edit" (Button)' in line and "[disabled]" not in line
                           for line in window_lines(orca, "dialog")))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Edit", "within": HISTORY})
    edited = checks.reached(lambda: dialog(orca, EDIT), f"\"{EDIT}\" opens")
    check(f"history: the row's Edit opens \"{EDIT}\"", edited, dialogs(orca))
    if not edited:
        return
    orca.call("widget_set_value", target={"label": "Factor K", "class": "TextInput", "within": EDIT}, value="0.030",
              submit=False)
    orca.call("dialog_answer", dialog={"title": EDIT}, button="Save")
    request = one_request("history: edited", since, "print.extrusion_cali_set", {})
    entries = (request or {}).get("filaments") or []
    t.equal("history: the edit's entry has the row's cali_idx and k 0.030",
            [(e.get("cali_idx"), k(e)) for e in entries], [(row.get("cali_idx"), 0.03)])
    wait_check(t, "history: the row reads 0.030", lambda: history_rows(orca) == [("opcp_pa", "0.030")],
               seen=lambda: history_rows(orca))
    # The table's buttons are disabled while the window reads the table again after a change.
    wait_check(t, "history: the row's Delete is enabled",
               lambda: any('button "Delete" (Button)' in line and "[disabled]" not in line
                           for line in window_lines(orca, "dialog")))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Delete", "within": HISTORY})
    one_request("history: deleted", since, "print.extrusion_cali_del", {"cali_idx": row.get("cali_idx")})
    wait_check(t, "history: no row", lambda: history_rows(orca) == [], seen=lambda: history_rows(orca))
    wait_check(t, "history: cali_version rose by one more", lambda: summary_version() == version + 3,
               seen=summary_version)
    close_dialogs(orca)


def k(entry):
    """An entry's k_value as a number: the app sends it as text ("0.025000")."""
    try:
        return round(float(entry.get("k_value")), 6)
    except (TypeError, ValueError):
        return entry.get("k_value")


def summary_version():
    return status(P1T6).get("cali_version")


def fields(request):
    """A request's own fields, without its command and sequence_id."""
    return {k: v for k, v in dict(request).items() if k not in ("command", "sequence_id")}


def whole_reads(since):
    """Whether every print.extrusion_cali_get after `since` reads the whole table: {filament_id: ""} and nothing else."""
    return [fields(r) for r in sent(since, "print.extrusion_cali_get")]


def table(since):
    """The pressure-advance table as the printer last answered the app's print.extrusion_cali_get after `since`."""
    requests = sent(since, "print.extrusion_cali_get")
    return ((sim.answer(requests[-1]) or {}).get("filaments") or []) if requests else []


def update(orca):
    event(P1T6, "speed", value="4")
    event(P1T6, "firmware_offer", version="1.2.0-sim")
    device_page(orca, "Update")
    wait_check(t, "update: the Update tab offers it, Update firmware enabled",
               lambda: any('button "Update firmware" (Button)' in line and "[disabled]" not in line
                           for line in main_lines(orca, "Update firmware")))
    follow(orca, "update", ["DOWNLOADING", "FLASHING", "UPGRADE_SUCCESS", "IDLE"], "Update successful")
    wait_check(t, "update: firmware's ota reads 1.2.0-sim", lambda: ota(orca) == "1.2.0-sim",
               seen=lambda: printer_status(orca).get("firmware"))


def failed_update(orca):
    event(P1T6, "firmware_offer", version="1.3.0-sim", fail="true")
    wait_check(t, "failed update: Update firmware enabled",
               lambda: any('button "Update firmware" (Button)' in line and "[disabled]" not in line
                           for line in main_lines(orca, "Update firmware")))
    follow(orca, "failed update", ["UPGRADE_FAIL", "IDLE"], "Update failed", err_code=83935248)
    t.equal("failed update: ota still 1.2.0-sim", ota(orca), "1.2.0-sim")


def ota(orca):
    """printer_status's firmware version of the module ota."""
    return next((m.get("version") for m in printer_status(orca).get("firmware", []) if m.get("module") == "ota"), None)


def follow(orca, name, statuses, text, err_code=None):
    """Presses Update firmware and confirms, then samples the upgrade status every 0.5 s and the tab's texts."""
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Update firmware", "class": "Button"})
    question = checks.reached(lambda: next((w for w in other_windows(orca) if w.get("title") == "Update firmware"), None),
                              "the update question opens")
    check(f"{name}: Update firmware asks to confirm", question, other_windows(orca))
    if question:
        orca.call("widget_click", target={"label": "Confirm", "within": "Update firmware"})
    one_request(f"{name}: confirmed", since, "upgrade.upgrade_confirm", {"src_id": 1})
    seen, texts, codes, end = [], set(), set(), time.monotonic() + 120
    while time.monotonic() < end:
        state = status(P1T6).get("upgrade_state") or {}
        seen.append(state.get("status"))
        codes.add(state.get("err_code"))
        texts.update(m.group(1) for m in (re.search(r'label "(Updat[^"]*)"', line) for line in main_lines(orca, "Updat"))
                     if m)
        if seen[-1] == "IDLE" and len(set(seen)) > 1:
            break
        time.sleep(0.5)
    order = [s for s, _ in itertools.groupby(seen) if s in statuses]
    check(f"{name}: upgrade_state.status reads {', '.join(statuses)} in that order", order == statuses,
          [s for s, _ in itertools.groupby(seen)])
    check(f"{name}: the tab reads \"{text}\"", text in texts, sorted(texts))
    if err_code is not None:
        check(f"{name}: err_code {err_code}", err_code in codes, sorted(c for c in codes if c is not None))
    else:
        check(f"{name}: the tab read \"Updating\" while it ran", "Updating" in texts, sorted(texts))
        wait_check(t, f"{name}: the app then asked info.get_version", lambda: sent(since, "info.get_version"))


def field(message, label):
    """A dialog message's value for the line "label | [value ▾]", or "" when it is empty or absent."""
    m = re.search(rf"^{re.escape(label)} \| \[([^\]▾]*?)\s*▾?\]$", message, re.M)
    return m.group(1).strip() if m else ""


def entry_of(request):
    """A print.extrusion_cali_set request's one filaments entry; {} when it has none or several."""
    entries = (request or {}).get("filaments") or []
    return entries[0] if len(entries) == 1 else {}


def other_tool(orca):
    if not connect(t, orca, P5T):
        return
    event(P5T, "nozzle_swap", tool=str(TOOL), nozzle=str(SPARE))
    wait_check(t, f"5T: the summary's T{TOOL} hnow {SPARE}, T0's still 0",
               lambda: (summary(P5T)["tools"][TOOL]["hnow"], summary(P5T)["tools"][0]["hnow"]) == (SPARE, 0),
               seen=lambda: [x.get("hnow") for x in summary(P5T)["tools"]])
    version = status(P5T).get("cali_version")
    start = mark(P5T)
    orca.call("view_set", tab="calibration")
    orca.call("widget_click", target={"label": "Flow Dynamics", "class": "TabButton"})
    wait_check(t, "5T: the Flow Dynamics page offers Manage Result",
               lambda: any('"Manage Result" (CaliPageButton)' in line for line in main_lines(orca, "Manage")))
    orca.call("widget_click", target={"label": "Manage Result"})
    shown = checks.reached(lambda: dialog(orca, HISTORY), f"\"{HISTORY}\" opens")
    check(f"5T: Manage Result opens \"{HISTORY}\"", shown, dialogs(orca))
    # The window reads the table as it opens and again as it shows its first tool.
    wait_check(t, "5T: the window reads the table", lambda: sent(start, "print.extrusion_cali_get"))
    t.equal("5T: each read is of the whole table, {filament_id: \"\"} alone, and is answered with no entry",
            sorted({(tuple(sorted(fields(r).items())), (sim.answer(r) or {}).get("result"),
                     len((sim.answer(r) or {}).get("filaments") or [])) for r in sent(start, "print.extrusion_cali_get")}),
            [((("filament_id", ""),), 0, 0)])
    if not shown:
        return

    since = mark(P5T)
    orca.call("widget_click", target={"label": "New", "within": HISTORY})
    opened = checks.reached(lambda: dialog(orca, NEW), f"\"{NEW}\" opens")
    check(f"5T: New opens \"{NEW}\"", opened, dialogs(orca))
    if not opened:
        return
    orca.call("widget_set_value", target={"label": "Name", "class": "TextInput", "within": NEW}, value="opcp_t4",
              submit=False)
    orca.call("widget_set_value", target={"label": "Filament", "class": "ComboBox", "within": NEW}, value="Generic PLA")
    orca.call("widget_set_value", target={"label": "Extruder", "class": "ComboBox", "within": NEW}, value=TOOL_LABEL)
    # Picking the tool fills the nozzle's flow and diameter from the tool's own nozzle.
    wait_check(t, f"5T: picking {TOOL_LABEL} fills Nozzle \"High Flow\" and Nozzle Diameter 0.4",
               lambda: (field(dialog(orca, NEW)["message"], "Nozzle"),
                        field(dialog(orca, NEW)["message"], "Nozzle Diameter")) == ("High Flow", "0.4 mm"),
               seen=lambda: dialog(orca, NEW)["message"])
    orca.call("widget_set_value", target={"label": "Factor K", "class": "TextInput", "within": NEW}, value="0.025",
              submit=False)
    orca.call("dialog_answer", dialog={"title": NEW}, button="OK")
    created = entry_of(one_request("5T: New saved", since, "print.extrusion_cali_set", {}))
    t.equal("5T: the set's entry names the tool and its high-flow nozzle",
            (created.get("name"), created.get("extruder_id"), created.get("nozzle_id"), k(created) if created else None),
            ("opcp_t4", TOOL, HIGH_FLOW_ID, 0.025))
    wait_check(t, "5T: the app reads the table again", lambda: len(sent(since, "print.extrusion_cali_get")) >= 1)
    row = next((e for e in table(since) if e.get("name") == "opcp_t4"), None)
    t.equal("5T: the printer's table holds the entry under the tool and its nozzle",
            (row or {}).get("extruder_id"), TOOL)
    check("5T: the table's entry has the set's nozzle_id", row is not None and row.get("nozzle_id") == HIGH_FLOW_ID, row)
    if row is None:
        return
    orca.call("widget_click", target={"label": TOOL_LABEL, "class": "Button", "within": HISTORY})
    wait_check(t, f"5T: the window set to {TOOL_LABEL} lists opcp_t4 with 0.025",
               lambda: history_rows(orca, "opcp_t4") == [("opcp_t4", "0.025")],
               seen=lambda: history_rows(orca, "opcp_t4"))

    wait_check(t, "5T: the row's Edit is enabled",
               lambda: any('button "Edit" (Button)' in line and "[disabled]" not in line
                           for line in window_lines(orca, "dialog")))
    since = mark(P5T)
    orca.call("widget_click", target={"label": "Edit", "within": HISTORY})
    edited = checks.reached(lambda: dialog(orca, EDIT), f"\"{EDIT}\" opens")
    check(f"5T: the row's Edit opens \"{EDIT}\"", edited, dialogs(orca))
    if not edited:
        return
    orca.call("widget_set_value", target={"label": "Factor K", "class": "TextInput", "within": EDIT}, value="0.030",
              submit=False)
    orca.call("dialog_answer", dialog={"title": EDIT}, button="Save")
    changed = entry_of(one_request("5T: edited", since, "print.extrusion_cali_set", {}))
    t.equal("5T: the edit names the entry's cali_idx, tool and nozzle",
            (changed.get("cali_idx"), changed.get("extruder_id"), changed.get("nozzle_id"), k(changed) if changed else None),
            (row.get("cali_idx"), TOOL, HIGH_FLOW_ID, 0.03))
    wait_check(t, "5T: the row reads 0.030", lambda: history_rows(orca, "opcp_t4") == [("opcp_t4", "0.030")],
               seen=lambda: history_rows(orca, "opcp_t4"))

    wait_check(t, "5T: the row's Delete is enabled",
               lambda: any('button "Delete" (Button)' in line and "[disabled]" not in line
                           for line in window_lines(orca, "dialog")))
    since = mark(P5T)
    orca.call("widget_click", target={"label": "Delete", "within": HISTORY})
    one_request("5T: deleted", since, "print.extrusion_cali_del",
                {"cali_idx": row.get("cali_idx"), "extruder_id": TOOL, "nozzle_id": HIGH_FLOW_ID})
    wait_check(t, f"5T: the window, still on {TOOL_LABEL}, lists no opcp_t4", lambda: history_rows(orca, "opcp_t4") == [],
               seen=lambda: history_rows(orca, "opcp_t4"))
    wait_check(t, "5T: the app reads the table after the delete", lambda: sent(since, "print.extrusion_cali_get"))
    t.equal("5T: read back, the table has no entry of that cali_idx or name",
            [e for e in table(since) if e.get("cali_idx") == row.get("cali_idx") or e.get("name") == "opcp_t4"], [])

    named_t0 = [dict(r) for command in ("print.extrusion_cali_set", "print.extrusion_cali_del")
                for r in sent(start, command)
                if r.get("extruder_id") == 0 or r.get("nozzle_id") == STANDARD_ID
                or any(e.get("extruder_id") == 0 or e.get("nozzle_id") == STANDARD_ID for e in r.get("filaments") or [])]
    t.equal("5T: nothing in the step names extruder_id 0 or T0's standard-flow nozzle", named_t0, [])
    wait_check(t, "5T: cali_version rose by three", lambda: status(P5T).get("cali_version") == version + 3,
               seen=lambda: status(P5T).get("cali_version"))
    close_dialogs(orca)


def t1_diameter(orca):
    """T1's nozzle diameter as the app shows it."""
    tools = printer_status(orca).get("tools") or []
    return ((tools[T1] if len(tools) > T1 else {}).get("nozzle") or {}).get("diameter")


def swap_t5(orca, name, nozzle, diameter):
    """Swaps T1's nozzle for the rack's `nozzle` with the Status page showing, and checks that no read follows."""
    device_page(orca, "Status")
    version = status(P5T).get("cali_version")
    event(P5T, "nozzle_swap", tool=str(T1), nozzle=str(nozzle))
    wait_check(t, f"{name}: the app shows T1's nozzle {diameter}", lambda: t1_diameter(orca) == diameter,
               seen=lambda: t1_diameter(orca))
    since = mark(P5T)
    sim.none_sent(t, name, since, "print.extrusion_cali_get")
    t.equal(f"{name}: cali_version stays {version}", status(P5T).get("cali_version"), version)


def holder_choices(orca, name):
    """The PA Profile options of T1's spool holder's slot dialog, opened as a person does and closed again."""
    device_page(orca, "Status")
    orca.call("widget_click", target={"label": T1_LABEL, "class": "Button"})
    orca.call("widget_click", target={"label": f"Ext T{T1}", "class": "AMSLib"})
    orca.call("widget_click", target={"label": f"Ext T{T1}", "class": "AMSLib"}, x=26, y=62)
    opened = checks.reached(lambda: dialog(orca, SETTING), "the holder's slot dialog opens")
    if not check(f"{name}: Ext T{T1}'s edit strip opens \"{SETTING}\"", opened, dialogs(orca)):
        return None
    choices = pa_choices(orca)
    close_a1(orca)
    return choices


def show_diameter(orca, value):
    """Sets the history window's Nozzle Diameter: its only ComboBox, whose label is above it rather than beside it."""
    orca.call("widget_set_value", target={"class": "ComboBox", "within": HISTORY}, value=value)


def open_history(orca):
    orca.call("view_set", tab="calibration")
    orca.call("widget_click", target={"label": "Flow Dynamics", "class": "TabButton"})
    orca.call("widget_click", target={"label": "Manage Result"})
    return checks.reached(lambda: dialog(orca, HISTORY), f"\"{HISTORY}\" opens")


def swapped_nozzle(orca):
    swap_t5(orca, "swap to 0.6", SPARE_06, 0.6)
    if not check(f"T1 entry: Manage Result opens \"{HISTORY}\"", open_history(orca), dialogs(orca)):
        return
    orca.call("widget_click", target={"label": "New", "within": HISTORY})
    if not check(f"T1 entry: New opens \"{NEW}\"", checks.reached(lambda: dialog(orca, NEW), f"\"{NEW}\" opens"),
                 dialogs(orca)):
        return
    orca.call("widget_set_value", target={"label": "Name", "class": "TextInput", "within": NEW}, value=T1_ENTRY,
              submit=False)
    orca.call("widget_set_value", target={"label": "Filament", "class": "ComboBox", "within": NEW}, value="Generic TPU")
    orca.call("widget_set_value", target={"label": "Extruder", "class": "ComboBox", "within": NEW}, value=T1_LABEL)
    wait_check(t, f"T1 entry: picking {T1_LABEL} fills Nozzle Diameter 0.6",
               lambda: field(dialog(orca, NEW)["message"], "Nozzle Diameter") == "0.6 mm",
               seen=lambda: dialog(orca, NEW)["message"])
    orca.call("widget_set_value", target={"label": "Factor K", "class": "TextInput", "within": NEW}, value="0.025",
              submit=False)
    since = mark(P5T)
    orca.call("dialog_answer", dialog={"title": NEW}, button="OK")
    created = entry_of(one_request("T1 entry: New saved", since, "print.extrusion_cali_set", {}))
    t.equal("T1 entry: the set's entry names T1 and its 0.6 nozzle", (created.get("extruder_id"), created.get("nozzle_id")),
            (T1, STANDARD_06))
    wait_check(t, "T1 entry: the app reads the table", lambda: sent(since, "print.extrusion_cali_get"))
    reads = sent(since, "print.extrusion_cali_get")
    t.equal("T1 entry: every read is of the whole table", [fields(r) for r in reads], [{"filament_id": ""}] * len(reads))
    want = [(T1_ENTRY, T1, "0.6", STANDARD_06, T1_TPU)]
    wait_check(t, "T1 entry: each read answered with exactly the T1 entry and its own diameter",
               lambda: [[(e.get("name"), e.get("extruder_id"), e.get("nozzle_diameter"), e.get("nozzle_id"),
                          e.get("filament_id")) for e in (sim.answer(r) or {}).get("filaments") or []]
                        for r in sent(since, "print.extrusion_cali_get")] == [want] * len(sent(since, "print.extrusion_cali_get")),
               seen=lambda: [sim.answer(r) for r in sent(since, "print.extrusion_cali_get")])
    orca.call("widget_click", target={"label": T1_LABEL, "class": "Button", "within": HISTORY})
    # The press empties the list and reads the table; the tip says when the list is filtered again.
    wait_check(t, f"T1 entry: the window on {T1_LABEL} at 0.4 mm reads \"No History Result\"",
               lambda: any('"No History Result"' in line for line in window_lines(orca, "dialog")),
               seen=lambda: [line for line in window_lines(orca, "dialog") if "label" in line][:12])
    t.equal(f"T1 entry: and lists no row", history_rows(orca, T1_ENTRY), [])
    show_diameter(orca, "0.6 mm")
    wait_check(t, f"T1 entry: at 0.6 mm it lists exactly {T1_ENTRY} with 0.025",
               lambda: history_rows(orca, T1_ENTRY) == [(T1_ENTRY, "0.025")], seen=lambda: history_rows(orca, T1_ENTRY))
    close_dialogs(orca)
    t.equal("T1 on 0.6: the holder's PA Profile lists Default and the entry", holder_choices(orca, "T1 on 0.6"),
            ["Default", T1_ENTRY])
    reads = sent(since, "print.extrusion_cali_get")
    t.equal("T1 entry: every read from OK to here is of the whole table", [fields(r) for r in reads],
            [{"filament_id": ""}] * len(reads))
    wait_check(t, "T1 entry: each of them answered with exactly the T1 entry",
               lambda: [[(e.get("name"), e.get("extruder_id"), e.get("nozzle_diameter"), e.get("nozzle_id"),
                          e.get("filament_id")) for e in (sim.answer(r) or {}).get("filaments") or []]
                        for r in reads] == [want] * len(reads),
               seen=lambda: [sim.answer(r) for r in reads])
    swap_t5(orca, "swap back to 0.4", T1, 0.4)
    t.equal("T1 on 0.4: the holder's PA Profile lists Default alone", holder_choices(orca, "T1 on 0.4"), ["Default"])
    swap_t5(orca, "swap to 0.6 again", SPARE_06, 0.6)
    t.equal("T1 on 0.6 again: the holder's PA Profile lists the entry again", holder_choices(orca, "T1 on 0.6 again"),
            ["Default", T1_ENTRY])


def too_large(orca):
    event(P5T, "pa_table_too_large", value="true")
    if not check(f"too large: Manage Result opens \"{HISTORY}\"", open_history(orca), dialogs(orca)):
        return
    orca.call("widget_click", target={"label": T1_LABEL, "class": "Button", "within": HISTORY})
    show_diameter(orca, "0.6 mm")
    wait_check(t, f"too large: the window on {T1_LABEL} at 0.6 mm lists {T1_ENTRY}",
               lambda: [n for n, _ in history_rows(orca, T1_ENTRY)] == [T1_ENTRY], seen=lambda: history_rows(orca, T1_ENTRY))
    orca.call("widget_click", target={"label": "Edit", "within": HISTORY})
    if not check(f"too large: the row's Edit opens \"{EDIT}\"", checks.reached(lambda: dialog(orca, EDIT), f"\"{EDIT}\" opens"),
                 dialogs(orca)):
        return
    orca.call("widget_set_value", target={"label": "Factor K", "class": "TextInput", "within": EDIT}, value="0.026",
              submit=False)
    since = mark(P5T)
    orca.call("dialog_answer", dialog={"title": EDIT}, button="Save")
    one_request("too large: edited", since, "print.extrusion_cali_set", {})

    def reads():
        return [(fields(r), (sim.answer(r) or {}).get("result")) for r in sent(since, "print.extrusion_cali_get")]

    def narrowed_after_first_whole():
        got = reads()
        first = next((i for i, (f, _) in enumerate(got) if f == {"filament_id": ""}), None)
        return sorted({f.get("nozzle_diameter") for f, _ in got[first + 1:] if "nozzle_diameter" in f}) if first is not None else []
    wait_check(t, "too large: after the first whole read, reads narrowed to exactly 0.2, 0.4 and 0.6",
               lambda: narrowed_after_first_whole() == ["0.2", "0.4", "0.6"], seen=reads)
    settled = {}

    def all_answered():
        settled["reads"] = reads()
        return all(res is not None for _, res in settled["reads"])
    wait_check(t, "too large: every read so far is answered", all_answered, seen=reads)
    got = settled["reads"]
    check("too large: every whole read answered -1", any(f == {"filament_id": ""} for f, _ in got) and
          all(res == -1 for f, res in got if f == {"filament_id": ""}), got)
    narrowed = [(f, res) for f, res in got if f != {"filament_id": ""}]
    check("too large: each narrowed read is {filament_id: \"\", nozzle_diameter} alone and answered 0",
          all(set(f) == {"filament_id", "nozzle_diameter"} and f["filament_id"] == "" and res == 0 for f, res in narrowed),
          narrowed)
    close_dialogs(orca)
    t.equal("too large: the holder's PA Profile still lists the entry", holder_choices(orca, "too large"),
            ["Default", T1_ENTRY])
    event(P5T, "pa_table_too_large", value="false")


def body(orca, datadir):
    checks.start(orca)
    if not before(t, [P1T6, P5T]):
        return
    if not connect(t, orca, P1T6):
        return
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Calibration dialog", lambda: calibration_dialog(orca)),
                       ("History", lambda: history(orca)),
                       ("Offered by the manifest", lambda: offered_by_manifest(orca)),
                       ("Pressure advance", lambda: pressure_advance(orca)),
                       ("A slot's entry", lambda: slot_entry(orca)),
                       ("Flow ratio", lambda: flow_ratio(orca)),
                       ("Update", lambda: update(orca)),
                       ("Failed update", lambda: failed_update(orca)),
                       ("Another tool's entry, on the 5T", lambda: other_tool(orca)),
                       ("A swapped nozzle, on the 5T", lambda: swapped_nozzle(orca)),
                       ("A table too large, on the 5T", lambda: too_large(orca))):
        t.scenario(name, step)
        close_dialogs(orca)
        for w in other_windows(orca):
            orca.call("keyboard_press", target={"ref": w["ref"]}, keys="Escape")


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
