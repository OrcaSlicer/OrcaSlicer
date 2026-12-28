"""Checks a LAN print on the OPCP 1T6 from the Prepare page: the send with its free-space and timelapse-storage
checks, the upload of the plate's sliced project, its start by plate with a filament mapping, the start of a second
plate by its own number, progress and layers following the printer, pause and resume,
the speed control, an error that pauses the job and one that fails it, stop with no error raised, a print that needs
the oldest timelapse deleted, a start the printer refuses, the print history, and the print's own options: the
dialog's rows as the printer's flags offer them, the options the start carries, the steps they run as stages, and a
timelapse recorded or not as the print says. Its design is the test_opcp_print entry of
tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on and the mixed-temperature restriction
removed, so that PLA and ABS slice on one plate, and adds the 1T6 of the simulator at ORCA_OPCP_SIM as a person
does, after checking that no one else uses it and resetting it with its stored files. It leaves on the printer
opcp_print.gcode.3mf, opcp_print_plate_2.gcode.3mf and opcp_print_plate_1.gcode.3mf stored, the failed print's
timelapse video, the last print stopped and the time scale raised, which the next OPCP test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_print.py [--bin PATH] [--datadir PATH].
"""
import io
import math
import os
import re
import time
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks, until  # noqa: E402
from opcp_sim import (INFO_TITLE, P1T6, answer, before, check_deployed, close_dialogs, connect, device_page,  # noqa: E402
                      dialogs, download, error_window, error_windows, event, files, main_lines, mark, option_switch,
                      other_windows, popup_lines, press_option, printer_status, run, sent, shaped, stages, status, steps, told,
                      wait_check, window_lines)

TOKEN = "opcp-print-test-token"
CUBE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tests", "data", "20mm_cube.obj")
PLA, ABS = "Generic PLA @System", "Generic ABS @System"
SEND_DIALOG = "Send print job"
# The options' switches, named by their keys: Timelapse, Auto Bed Leveling, Flow Dynamics Calibration and Nozzle Offset
# Calibration.
TIMELAPSE, LEVELING, FLOW, OFFSET = "timelapse", "bed_leveling", "flow_cali", "nozzle_offset_cali"
# The options Send picks, which the dialog keeps per printer model, so every later send carries them too.
SEND_OPTIONS = {"timelapse": True, "auto_bed_leveling": 2, "extrude_cali_flag": 1}
# The plate: filament 1, red PLA, matches A1; filament 2, ABS, matches only the spool holder.
PLATE = ([PLA, ABS], ["#F72323", "#E0E0E0"],
         [{"filament_index": 0, "ams_id": 0, "slot_id": 0, "extruder_id": 0},
          {"filament_index": 1, "ams_id": 255, "slot_id": 0, "extruder_id": 0}])
ROOMY_KB = 1 << 20  # the simulator's timelapse storage as it starts
# The plate's sliced project as the printer stores it, and the second plate's, which the send dialog names after
# its plate in a project with several.
STORED, STORED_PLATE_2 = "opcp_print.gcode.3mf", "opcp_print_plate_2.gcode.3mf"
# The first plate's job once the project has two plates.
STORED_PLATE_1 = "opcp_print_plate_1.gcode.3mf"
t = Checks()
check = t.check
job = {}  # the plate printed: its G-code, layer count and expected mapping


def one_request(name, since, command, payload, reply=None):
    """opcp_sim.one_request() in this test's checks."""
    return sim.one_request(t, name, since, command, payload, reply)


def prepare(orca, folder, plate):
    """Two 20 mm cubes, the second on filament 2, on the filaments and colours `plate` gives, saved as opcp_print.3mf
    in `folder` and sliced; the G-code is exported beside it, and the printer's time scale set from the slice's
    estimate. Fills `job`."""
    filaments, colours, mapping = plate
    checks.start(orca, filaments=filaments, colours=colours)
    checks.run(orca, "project_import", paths=[CUBE, CUBE])
    checks.run(orca, "settings_set", target="object", object=1, values={"extruder": 2})
    # Set apart by hand: an arrange puts filaments of different temperatures on plates of their own.
    checks.run(orca, "object_transform", object=0, position=[100, 128, 0], mode="absolute")
    checks.run(orca, "object_transform", object=1, position=[150, 128, 0], mode="absolute")
    checks.run(orca, "project_save", path=os.path.join(folder, "opcp_print.3mf"), overwrite=True)
    plate_result = checks.run(orca, "plate_slice")["plates"][0]
    gcode_path = os.path.join(folder, "opcp_print.gcode")
    checks.run(orca, "project_export", format="gcode", path=gcode_path, overwrite=True)
    with open(gcode_path, "rb") as f:
        gcode = f.read()
    layers = re.search(rb"; total layer number: (\d+)", gcode)
    job.update(gcode=gcode, layers=int(layers.group(1)) if layers else None, mapping=mapping)
    # The time scale that makes the print last about two minutes.
    scale = max(1, plate_result.get("time_s", 0) // 120)
    # Below 100 a 20 s step before a print spans several of the printer's 200 ms ticks, so each stage is reported.
    if scale >= 100:
        raise RuntimeError(f"the slice's estimate gives a time scale of {scale}, too fast for the steps' stages to be reported")
    event(P1T6, "speed", value=str(scale))


def plate_gcodes(archive):
    """The plate G-code entries of a stored project's bytes, Metadata/plate_<N>.gcode, by name; None when it is no
    ZIP archive."""
    try:
        with zipfile.ZipFile(io.BytesIO(archive)) as z:
            return {n: z.read(n) for n in z.namelist() if re.fullmatch(r"Metadata/plate_\d+\.gcode", n)}
    except zipfile.BadZipFile:
        return None


def send_dialog(orca, **args):
    """Opens the print dialog with print_start (`args` its arguments) and returns it as app_state lists it, or None
    when it does not open."""
    orca.call("view_set", tab="preview")
    orca.call("print_start", **args)
    try:
        return checks.until(lambda: next((d for d in dialogs(orca) if d.get("title") == SEND_DIALOG), None),
                            "the print dialog opens")
    except TimeoutError:
        return None


def send_enabled(dialog):
    return any(b.get("label") == "Send" and b.get("enabled", True) for b in dialog.get("buttons", []))


def send(orca):
    """Presses the open print dialog's Send."""
    orca.call("dialog_answer", dialog={"title": SEND_DIALOG}, button="Send")


def exchange(since):
    """What the printer got after the Mark `since`, in order: each request's name, and each upload request
    as "METHOD path status" with the upload's id written <id>. The app's other HTTP requests (its identity check, the
    job's picture) are left out."""
    out = []
    for entry in since.after():
        if entry["dir"] == "in":
            out.append(entry["command"])
        elif entry["dir"] == "http" and "/files/uploads" in entry["command"]:
            status_code = entry["payload"].split(",")[0]
            out.append(re.sub(r"/files/uploads/[^/ ]+", "/files/uploads/<id>", entry["command"]) + " " + status_code)
    return out


UPLOAD = ["POST /files/uploads 200", "PUT /files/uploads/<id> 204", "POST /files/uploads/<id>/commit 201"]


def check_start(name, since, layers, storage_reply=None, deleted=False, options=None, records=True, stored=STORED):
    """Checks the exchange of a send after the Mark `since` to the start: the app's own checks, then the upload and
    the start of OPCP 07's "A LAN print job". A print that records no timelapse has its storage left unchecked.
    `options` are the start's job options, which it carries exactly when given."""
    want = (["camera.ipcam_get_media_info"] if records else []) + \
        (["camera.ipcam_delete_oldest_timelapse"] if deleted else []) + UPLOAD + ["files.space"] + UPLOAD + \
        ["print.project_file"]
    wait_check(t, f"{name}: the printer got print.project_file", lambda: sent(since, "print.project_file"), timeout_s=60)
    t.equal(f"{name}: the requests in order", exchange(since), want)
    if records:
        one_request(f"{name}: the timelapse storage check", since, "camera.ipcam_get_media_info",
                    {"sub_command": "is_timelapse_storage_enough", "total_layer": layers},
                    storage_reply or {"result": 0, "is_enough": True})
    space = one_request(f"{name}: the free space", since, "files.space", {})
    free = (answer(space) or {}).get("free_bytes", 0) if space else 0
    size = {f["path"]: f["size"] for f in files(P1T6, "gcodes")}.get(stored, 0)
    check(f"{name}: free_bytes is above the stored project's {size} bytes", free > size > 0, free)
    start = {"param": "Metadata/plate_1.gcode", "file": stored, "filament_mapping": job["mapping"]}
    got = one_request(f"{name}: the start", since, "print.project_file", start)
    if options is not None:
        t.equal(f"{name}: the start carries exactly its job options {options}",
                {k: v for k, v in dict(got or {}).items() if k not in start and k not in ("command", "sequence_id")}, options)
    t.equal(f"{name}: no print.gcode_file", [dict(r) for r in sent(since, "print.gcode_file")], [])


def job_button(orca, label):
    """Whether the job panel's `label` button (Pause, Resume, Stop) is shown and enabled."""
    return any(f'"{label}" (ScalableButton)' in line and "[disabled]" not in line for line in main_lines(orca, label))


def press_job(orca, label):
    wait_check(t, f"the job panel's {label} is enabled", lambda: job_button(orca, label))
    orca.call("widget_click", target={"label": label, "class": "ScalableButton"})


def state(orca):
    return printer_status(orca)["state"]


def error_code(orca):
    return printer_status(orca)["error_code"]


def videos(device_id):
    return [f["path"] for f in files(device_id, "timelapse") if f["path"].endswith(".mp4")]


def recording():
    """The printer's timelapse setting, /status ipcam.timelapse."""
    return status(P1T6).get("ipcam", {}).get("timelapse")


def close_send_dialog(orca):
    orca.call("dialog_answer", dialog={"title": SEND_DIALOG}, button="close")
    until(lambda: not any(d.get("title") == SEND_DIALOG for d in dialogs(orca)), "the print dialog closes")


def reopen_send_dialog(orca):
    """Closes the print dialog and opens it again; returns it, or None when it does not open."""
    close_send_dialog(orca)
    return send_dialog(orca)


def extra_segments(orca):
    """How many segments wider than Timelapse's the leveling and flow calibration switches are: Timelapse's has two,
    On and Off, so a switch one wider offers Auto too. None for a switch the dialog does not show."""
    timelapse = option_switch(orca, TIMELAPSE)
    if timelapse is None:
        return None
    each = (timelapse[1] - 8) / 2

    def extra(label):
        found = option_switch(orca, label)
        return None if found is None else round((found[1] - timelapse[1]) / each)
    return extra(LEVELING), extra(FLOW)


def job_options(orca):
    dialog = send_dialog(orca)
    check("options: print_start opens \"Send print job\"", dialog is not None, dialogs(orca))
    if dialog is None:
        return
    shown = {label: option_switch(orca, label) is not None for label in (TIMELAPSE, LEVELING, FLOW, OFFSET)}
    t.equal("options: Timelapse, Auto Bed Leveling and Flow Dynamics Calibration shown, no Nozzle Offset Calibration",
            shown, {TIMELAPSE: True, LEVELING: True, FLOW: True, OFFSET: False})
    t.equal("options: at level 2 each calibration's switch is one segment wider than Timelapse's: Auto, On, Off",
            extra_segments(orca), (1, 1))

    for level, extra in (("1", 0), ("2", 1)):
        flagged = mark(P1T6)
        event(P1T6, "flag", name="support_bed_leveling", value=level)
        event(P1T6, "flag", name="support_pa_calibration", value=level)
        wait_check(t, f"level {level}: the printer pushes its manifest", lambda: manifest_pushed(flagged))
        reopen_send_dialog(orca)
        t.equal(f"level {level}: opened again, each calibration's switch is {extra} segment wider than Timelapse's",
                extra_segments(orca), (extra, extra))

    for value, want in (("false", False), ("true", True)):
        flagged = mark(P1T6)
        event(P1T6, "flag", name="support_timelapse", value=value)
        wait_check(t, f"timelapse flag {value}: the printer pushes its manifest", lambda: manifest_pushed(flagged))
        reopen_send_dialog(orca)
        t.equal(f"timelapse flag {value}: opened again, the dialog {'shows' if want else 'shows no'} Timelapse option",
                option_switch(orca, TIMELAPSE) is not None, want)
    close_send_dialog(orca)


def manifest_pushed(since):
    """Whether the printer has sent a manifest after the Mark `since` (info.get_capabilities in its log)."""
    return any(e["dir"] == "out" and e["command"].startswith("info.get_capabilities") for e in since.after())


def first_send(orca, folder):
    dialog = send_dialog(orca)
    check("send: print_start opens \"Send print job\"", dialog is not None, dialogs(orca))
    if dialog is None:
        return False
    press_option(orca, TIMELAPSE, "On", segments=2)
    press_option(orca, LEVELING, "Auto")
    press_option(orca, FLOW, "On")
    if not check("send: the ABS maps to the spool holder, so Send is enabled", send_enabled(dialog),
                 dialog.get("message")):
        return False
    since = mark(P1T6)
    send(orca)
    check_start("send", since, job["layers"], options=SEND_OPTIONS)
    wait_check(t, "send: before RUNNING the reports set stg_cur 1 (bed leveling), then 8 (flow dynamics calibration)",
               lambda: stages(since)[-1:] == [0] and steps(since) == [1, 8], timeout_s=120,
               seen=lambda: stages(since))
    gcodes = {f["path"]: f["size"] for f in files(P1T6, "gcodes")}
    t.equal(f"send: /files?root=gcodes lists verify_job.gcode of 16 bytes and {STORED}",
            sorted(gcodes), sorted(["verify_job.gcode", STORED]))
    t.equal("send: verify_job.gcode is 16 bytes", gcodes.get("verify_job.gcode"), 16)
    got = download(P1T6, "gcodes", STORED)
    check(f"send: the stored {STORED} has the listed size", got[0] == 200 and len(got[2]) == gcodes.get(STORED),
          (got[0], len(got[2]), gcodes.get(STORED)))
    entries = plate_gcodes(got[2])
    t.equal(f"send: {STORED} is a ZIP archive whose only plate G-code is Metadata/plate_1.gcode",
            sorted(entries) if entries is not None else None, ["Metadata/plate_1.gcode"])
    check("send: its Metadata/plate_1.gcode equals the exported G-code byte for byte",
          (entries or {}).get("Metadata/plate_1.gcode") == job["gcode"],
          len((entries or {}).get("Metadata/plate_1.gcode") or b""))
    want = {"state": "RUNNING", "file": STORED, "print_type": "local", "total_layers": job["layers"]}
    wait_check(t, f"send: printer_status reads {want}", lambda: shaped(printer_status(orca), want) == want, timeout_s=60,
               seen=lambda: shaped(printer_status(orca), want))
    wait_check(t, "send: /status plate_idx reads 1", lambda: str(status(P1T6).get("plate_idx")) == "1",
               seen=lambda: status(P1T6).get("plate_idx"))
    return True


def pause_resume(orca):
    wait_check(t, "pause: percent reaches 2", lambda: printer_status(orca)["percent"] >= 2, timeout_s=120)
    device_page(orca, "Status")
    since = mark(P1T6)
    press_job(orca, "Pause")
    one_request("pause", since, "print.pause", {"param": ""})
    wait_check(t, "pause: state PAUSE", lambda: state(orca) == "PAUSE")

    def progress():
        s, p = status(P1T6), printer_status(orca)
        return ((p["percent"], p["remaining_seconds"], p["layer"]),
                (s.get("print_percent"), (s.get("print_remain_time") or 0) * 60, s.get("layer_num")))
    wait_check(t, "pause: percent, remaining_seconds and layer equal print_percent, print_remain_time × 60 and "
               "layer_num", lambda: progress()[0] == progress()[1], seen=progress)

    since = mark(P1T6)
    press_job(orca, "Resume")
    one_request("resume", since, "print.resume", {"param": ""})
    wait_check(t, "resume: state RUNNING", lambda: state(orca) == "RUNNING")

    # The speed control opens a popup with a step bar, Silent to Ludicrous, each a quarter of its width; a press on
    # the bar beside the thumb moves it one step that way, here from Standard to Sport.
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "100%", "class": "ImageSwitchButton"})
    opened = checks.reached(lambda: popup_lines(orca), "the speed popup opens")
    check("speed: the speed control opens its popup", opened, popup_lines(orca))
    if opened:
        orca.call("widget_click", target={"class": "StepCtrl"}, x=247, y=44)
        one_request("speed Sport", since, "print.print_speed", {"param": "3"})
        ref = re.search(r"\[(w\d+)\]", popup_lines(orca)[0]) if popup_lines(orca) else None
        if ref:
            orca.call("keyboard_press", target={"ref": ref.group(1)}, keys="Escape")
    wait_check(t, "speed Sport: spd_lvl 3, spd_mag 124",
               lambda: (status(P1T6).get("spd_lvl"), status(P1T6).get("spd_mag")) == (3, 124))
    wait_check(t, "speed Sport: printer_status speed {level: 3, percent: 124}",
               lambda: printer_status(orca).get("speed") == {"level": 3, "percent": 124},
               seen=lambda: printer_status(orca).get("speed"))


def pause_error(orca):
    event(P1T6, "pause_error", kind="runout")
    wait_check(t, "pause error: state PAUSE, error_code 117456897",
               lambda: (state(orca), error_code(orca)) == ("PAUSE", 117456897),
               seen=lambda: (state(orca), error_code(orca)))
    if error_window(t, orca, P1T6, "pause error", "07004001"):
        since = mark(P1T6)
        wait_check(t, "pause error: the printer's clock ran 5 s past the window", lambda: sim.reported(since, 5))
        t.equal("pause error: the code stays while the job is paused", (state(orca), error_code(orca)),
                ("PAUSE", 117456897))
    since = mark(P1T6)
    press_job(orca, "Resume")
    one_request("pause error: resume", since, "print.resume", {"param": ""})
    wait_check(t, "pause error resumed: RUNNING, error_code 0", lambda: (state(orca), error_code(orca)) == ("RUNNING", 0),
               seen=lambda: (state(orca), error_code(orca)))


def stop(orca):
    since = mark(P1T6)
    press_job(orca, "Stop")
    def question():
        return next((w for w in other_windows(orca) if w.get("title") == "Cancel print"), None)
    asked = checks.reached(question, "the stop question opens") and question()
    text = "\n".join(window_lines(orca, asked["ref"])) if asked else ""
    check("stop: \"Are you sure you want to stop this print?\" asks", "Are you sure you want to stop this print?" in text,
          other_windows(orca))
    if asked:
        orca.call("widget_click", target={"label": "Yes", "within": "Cancel print"})
    one_request("stop", since, "print.stop", {})
    wait_check(t, "stop: state FAILED, error_code 50348044", lambda: (state(orca), error_code(orca)) == ("FAILED", 50348044),
               seen=lambda: (state(orca), error_code(orca)))
    wait_check(t, "stop: the printer's clock ran 5 s past it", lambda: sim.reported(since, 5))
    t.equal("stop: no error window", error_windows(orca), [])
    t.equal("stop: no system.uiop since the stop", [dict(r) for r in sent(since, "system.uiop")], [])
    wait_check(t, "stop: /files?root=timelapse lists one video of the stopped print",
               lambda: len(videos(P1T6)) == 1 and videos(P1T6)[0].endswith("_opcp_print.mp4"), timeout_s=60,
               seen=lambda: videos(P1T6))


def low_storage(orca):
    event(P1T6, "clear_job")
    wait_check(t, "low storage: the job is cleared (IDLE)", lambda: state(orca) == "IDLE")
    used = sum(f["size"] for f in files(P1T6, "timelapse"))
    # Room for a video of one layer fewer than the plate's next to what is stored: it fits only once that goes.
    event(P1T6, "timelapse_storage", total_kb=str(math.ceil(used / 1024) + job["layers"] - 1))
    dialog = send_dialog(orca)
    check("low storage: print_start opens \"Send print job\"", dialog is not None, dialogs(orca))
    if dialog is None:
        return
    since = mark(P1T6)
    send(orca)
    asked = checks.reached(lambda: next((d for d in dialogs(orca) if d.get("title") == "Storage Space Not Enough"), None),
                           "Storage Space Not Enough opens")
    check("low storage: \"Storage Space Not Enough\" opens", asked, dialogs(orca))
    if asked:
        orca.call("dialog_answer", dialog={"title": "Storage Space Not Enough"}, button="Delete and Print")
    check_start("low storage", since, job["layers"], {"result": 0, "is_enough": False, "file_count": 1}, deleted=True,
                options=SEND_OPTIONS)
    one_request("low storage: the oldest timelapse deleted", since, "camera.ipcam_delete_oldest_timelapse",
                {"total_layer": job["layers"]})
    t.equal("low storage: /files?root=timelapse is empty", files(P1T6, "timelapse"), [])
    wait_check(t, "low storage: state RUNNING", lambda: state(orca) == "RUNNING", timeout_s=60)
    event(P1T6, "timelapse_storage", total_kb=str(ROOMY_KB))


def fail_error(orca):
    wait_check(t, "fail error: percent reaches 2", lambda: printer_status(orca)["percent"] >= 2, timeout_s=120)
    event(P1T6, "fail_error", kind="thermal")
    wait_check(t, "fail error: state FAILED, error_code 50348097",
               lambda: (state(orca), error_code(orca)) == ("FAILED", 50348097),
               seen=lambda: (state(orca), error_code(orca)))
    if error_window(t, orca, P1T6, "fail error", "03004041"):
        since = mark(P1T6)
        wait_check(t, "fail error: the printer's clock ran 5 s past the window", lambda: sim.reported(since, 5))
        t.equal("fail error: the code stays on the failed job", (state(orca), error_code(orca)), ("FAILED", 50348097))
    event(P1T6, "clear_job")
    wait_check(t, "clear_job: IDLE, error_code still 50348097",
               lambda: (state(orca), error_code(orca)) == ("IDLE", 50348097), seen=lambda: (state(orca), error_code(orca)))
    since = mark(P1T6)
    event(P1T6, "clear_error")
    wait_check(t, "clear_error: error_code 0", lambda: error_code(orca) == 0)
    wait_check(t, "clear_error: the printer's clock ran 5 s past it", lambda: sim.reported(since, 5))
    t.equal("clear_error: no error window opens", error_windows(orca), [])


def refused(orca):
    # A second plate, with a third cube on filament 1.
    checks.run(orca, "plate_add")
    checks.run(orca, "project_import", paths=[CUBE])
    checks.run(orca, "object_transform", object=2, plate=1)
    checks.run(orca, "plate_slice", plates=1)
    event(P1T6, "refuse_next", command="print.project_file", result="-19", reason="the bed is not clear")
    dialog = send_dialog(orca, plates=1)
    check("refused: print_start {plates: 1} opens \"Send print job\"", dialog is not None, dialogs(orca))
    if dialog is None:
        return
    since = mark(P1T6)
    send(orca)
    wait_check(t, "refused: the printer got print.project_file", lambda: sent(since, "print.project_file"), timeout_s=60)
    one_request("refused: plate 2 by its own number, stored under the plate's name", since, "print.project_file",
                {"param": "Metadata/plate_2.gcode", "file": STORED_PLATE_2, **SEND_OPTIONS},
                {"result": -19, "reason": "the bed is not clear"})
    got = download(P1T6, "gcodes", STORED_PLATE_2)
    entries = plate_gcodes(got[2]) if got[0] == 200 else None
    t.equal(f"refused: {STORED_PLATE_2}'s only plate G-code is Metadata/plate_2.gcode",
            sorted(entries) if entries is not None else (got[0], None), ["Metadata/plate_2.gcode"])
    told(t, orca, f"refused: the app tells \"The printer did not start the print: the bed is not clear\" in its "
         f"{INFO_TITLE!r} dialog (fix in progress, I)", "The printer did not start the print: the bed is not clear")
    t.equal("refused: state IDLE", state(orca), "IDLE")


def no_timelapse(orca):
    t.equal("no timelapse: /status ipcam.timelapse reads \"enable\", the printer's setting", recording(), "enable")
    before_files = sorted(f["path"] for f in files(P1T6, "timelapse"))
    # Adding the second plate cleared the first plate's slice.
    checks.run(orca, "plate_slice", plates=0)
    dialog = send_dialog(orca, plates=0)
    check("no timelapse: print_start opens \"Send print job\"", dialog is not None, dialogs(orca))
    if dialog is None:
        return
    press_option(orca, TIMELAPSE, "Off", segments=2)
    press_option(orca, LEVELING, "Off")
    press_option(orca, FLOW, "Off")
    since = mark(P1T6)
    send(orca)
    check_start("no timelapse", since, job["layers"], options={"timelapse": False, "auto_bed_leveling": 0,
                                                                "extrude_cali_flag": 0}, records=False,
                stored=STORED_PLATE_1)
    wait_check(t, "no timelapse: state RUNNING", lambda: state(orca) == "RUNNING", timeout_s=60)
    t.equal("no timelapse: before RUNNING the reports set no stg_cur 1 or 8",
            [s for s in steps(since) if s in (1, 8)], [])
    stopped = mark(P1T6)
    press_job(orca, "Stop")
    asked = checks.reached(lambda: any(w.get("title") == "Cancel print" for w in other_windows(orca)), "the stop question opens")
    if asked:
        orca.call("widget_click", target={"label": "Yes", "within": "Cancel print"})
    one_request("no timelapse: stop", stopped, "print.stop", {})
    wait_check(t, "no timelapse: state FAILED", lambda: state(orca) == "FAILED")
    time.sleep(60)  # the time Stop allows a recording print's video
    t.equal("no timelapse: 60 s after the stop, /files?root=timelapse lists the same files as before the print",
            sorted(f["path"] for f in files(P1T6, "timelapse")), before_files)


def history(orca):
    device_page(orca, "Storage")
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "History", "class": "Button"})
    request = one_request("history", since, "info.get_print_history", {})
    reply = (answer(request) or {}) if request else {}
    t.equal("history: the reply's jobs, newest first",
            [{"file_name": j.get("file_name"), "status": j.get("status")} for j in reply.get("jobs", [])],
            [{"file_name": STORED, "status": "failed"}, {"file_name": STORED, "status": "cancelled"}])
    want = {"total_prints": 2, "completed": 0, "cancelled": 1, "failed": 1}
    t.equal("history: the reply's stats", shaped(reply.get("stats") or {}, want), want)

    def rows():
        return [(m.group(1), m.group(2).split(" | ")[0]) for m in
                (re.search(r'row "(.*)" = "(.*)"', line) for line in main_lines(orca, "opcp_print")) if m]
    wait_check(t, "history: the view lists the two jobs with their results",
               lambda: rows() == [(STORED, "Failed"), (STORED, "Canceled")], seen=rows)

    # A filter is sent with the request and the matching jobs stay listed.
    orca.call("widget_set_value", target={"name": "history_filter"}, value="opcp_print", submit=False)
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Apply", "class": "Button"})
    request = one_request("history filter", since, "info.get_print_history", {"filter": "opcp_print"})
    requests = sent(since, "info.get_print_history")
    t.equal("history filter: one request with limit 50 and no offset",
            [(r.get("limit"), "offset" in r) for r in requests], [(50, False)])
    reply = (answer(request) or {}) if request else {}
    t.equal("history filter: the reply's jobs, newest first",
            [{"file_name": j.get("file_name"), "status": j.get("status")} for j in reply.get("jobs", [])],
            [{"file_name": STORED, "status": "failed"}, {"file_name": STORED, "status": "cancelled"}])
    wait_check(t, "history filter: the view still lists the two jobs with their results",
               lambda: rows() == [(STORED, "Failed"), (STORED, "Canceled")], seen=rows)


def body(orca, datadir):
    if not before(t, [P1T6], files=True):
        return
    if not connect(t, orca, P1T6):
        return
    folder = os.path.dirname(datadir)
    prepare(orca, folder, PLATE)
    started = []
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Job options", lambda: job_options(orca)),
                       ("Send", lambda: started.append(first_send(orca, folder))),
                       ("Pause and resume", lambda: pause_resume(orca)),
                       ("Pause error", lambda: pause_error(orca)),
                       ("Stop", lambda: stop(orca)),
                       ("Low timelapse storage", lambda: low_storage(orca)),
                       ("Fail error", lambda: fail_error(orca)),
                       ("Refused start", lambda: refused(orca)),
                       ("History", lambda: history(orca)),
                       ("No timelapse", lambda: no_timelapse(orca))):
        t.scenario(name, step)
        if name == "Send" and not (started and started[0]):
            break  # every later step needs the job this one starts
        close_dialogs(orca)
        for w in other_windows(orca):
            orca.call("keyboard_press", target={"ref": w["ref"]}, keys="Escape")


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body, app={"enable_high_low_temp_mixed_printing": True}))
