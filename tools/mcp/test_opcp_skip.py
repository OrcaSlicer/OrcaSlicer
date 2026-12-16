"""Checks skipping objects of a print on the OPCP 1T6: the job panel's skip button for a sliced project the printer
runs while its manifest says it can skip, the dialog listing the job's plate's objects from the project it reads off
the printer, its retry after a failed read, a skip of one object by its identify_id and the printer's list of skipped
objects shown back, a refused skip of two, the button gone with the flag, skipping every object, which stops the
print, a plate that labels no objects, whose objects the dialog lists but does not skip, no button for a plain
G-code job, and a project without a pick picture, whose objects the dialog still lists. Its design is the test_opcp_skip entry of tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6 of the simulator at
ORCA_OPCP_SIM as a person does, after checking that no one else uses it and resetting it with its stored files. It
leaves on the printer opcp_skip_plate_2.gcode.3mf, opcp_skip_plain.gcode and opcp_skip_nopick.gcode.3mf stored, the
stopped prints' timelapse videos, a stopped job and the time scale raised, which the next OPCP test's reset takes
back. It needs the simulator at 1cbbed6 or later, for http_fail_next.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_skip.py [--bin PATH] [--datadir PATH].
"""
import io
import os
import re
import sys
import xml.etree.ElementTree as ElementTree
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks  # noqa: E402
from opcp_sim import (P1T6, before, check_deployed, close_dialogs, connect, device_page, dialogs, download,  # noqa: E402
                      event, http, main_lines, manifest, mark, none_sent, other_windows, printer_status, run, sent,
                      status, told, upload, wait_check, window_lines)

TOKEN = "opcp-skip-test-token"
CUBE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tests", "data", "20mm_cube.obj")
STORED, PLAIN, NO_PICK = "opcp_skip_plate_2.gcode.3mf", "opcp_skip_plain.gcode", "opcp_skip_nopick.gcode.3mf"
DIALOG = "Skip Objects"
SKIP_BUTTON = {"name": "part_skip", "class": "Button"}
FAILED_READ = "Load skipping objects information failed. Please try again."
t = Checks()
check = t.check
job = {}  # the plate's objects, [(identify_id, name)], and where the test keeps its files


def one_request(name, since, command, payload, reply=None):
    """opcp_sim.one_request() in this test's checks."""
    return sim.one_request(t, name, since, command, payload, reply)


def project_plate(name, plate=2):
    """What the stored project `name` says of `plate` in its slice_info.config: (label_object_enabled, the objects as
    [(identify_id, name)] by id), or None when it cannot be read."""
    got = download(P1T6, "gcodes", name)
    try:
        with zipfile.ZipFile(io.BytesIO(got[2])) as z:
            root = ElementTree.fromstring(z.read("Metadata/slice_info.config"))
    except (zipfile.BadZipFile, KeyError, ElementTree.ParseError):
        return None
    for element in root.iter("plate"):
        meta = {m.get("key"): m.get("value") for m in element.findall("metadata")}
        if meta.get("index") == str(plate):
            objects = sorted((int(o.get("identify_id")), o.get("name")) for o in element.findall("object"))
            return meta.get("label_object_enabled"), objects
    return None


def skip_button(orca):
    """The skip button as (name it is listed by, enabled), or None when it is not shown."""
    for line in main_lines(orca, "part_skip"):
        found = re.search(r'button "(.*?)" \(Button\) name=part_skip', line)
        if found:
            return found.group(1), "[disabled]" not in line
    return None


def dialog_open(orca):
    return sum(1 for d in dialogs(orca) if d.get("title") == DIALOG)


def check_boxes(orca):
    """The skip dialog's check boxes in order, each (name, checked, enabled, ref): widget_list lists each as an
    unnamed `toggle (CheckBox)` followed by the label beside it."""
    out, box = [], None
    for line in window_lines(orca, "dialog"):
        toggle = re.search(r'\[(\w+)\] toggle \(CheckBox\)(.*)$', line)
        label = re.search(r'label "(.*?)" \(Label\)', line)
        if toggle:
            box = (toggle.group(1), "[checked]" in toggle.group(2), "[disabled]" not in toggle.group(2))
        elif label and box:
            out.append((label.group(1), box[1], box[2], box[0]))
            box = None
    return out


def boxes(orca):
    """The skip dialog's check boxes in order, each (name, checked, enabled)."""
    return [b[:3] for b in check_boxes(orca)]


def dialog_text(orca):
    return " ".join(" ".join(window_lines(orca, "dialog")).split())


def open_dialog(orca):
    """Presses the skip button and waits for "Skip Objects"; False when it does not open. The button acts on
    mouse-down, so it is clicked at a point inside it rather than pressed."""
    orca.call("widget_click", target=SKIP_BUTTON, x=6, y=6)
    try:
        checks.until(lambda: dialog_open(orca) == 1, f"\"{DIALOG}\" opens")
        return True
    except TimeoutError:
        return False


def listed(orca):
    """Waits until the dialog lists the objects, and returns its check boxes besides Select All."""
    names = [n for _, n in job["objects"]]
    try:
        checks.until(lambda: [b[0] for b in boxes(orca)][1:] == names, "the dialog lists the objects")
    except TimeoutError:
        pass
    return boxes(orca)[1:]


def close_dialog(orca):
    orca.call("dialog_answer", dialog={"title": DIALOG}, button="close")
    try:
        checks.until(lambda: dialog_open(orca) == 0, f"\"{DIALOG}\" closes")
    except TimeoutError:
        pass


# The dialog's read of the running job: plate 2's slice info, then its pick picture.
JOB_FILES = ["/files/project_file?file_rel_path=Metadata%2Fslice_info.config",
             "/files/project_file?file_rel_path=Metadata%2Fpick_2.png"]


def read_again(name, since):
    """Checks the dialog's read of the job after `since`: the two files of the running project, each answered 200."""
    wait_check(t, f"{name}: the two files of the running project read, each answered 200",
               lambda: project_reads(since) == [("GET", path, 200) for path in JOB_FILES],
               seen=lambda: project_reads(since))


def tick(orca, names):
    refs = {b[0]: b[3] for b in check_boxes(orca)}
    for name in names:
        orca.call("widget_click", target={"ref": refs.get(name, name)})


def skip(orca, name, message, tip, closes=True):
    """Presses Skip and checks the confirmation's `message` and `tip`, then presses Continue; with `closes`, checks
    that both windows close."""
    orca.call("widget_click", target={"label": "Skip", "class": "Button", "within": DIALOG})
    try:
        checks.until(lambda: dialog_open(orca) == 2, "the confirmation opens")
    except TimeoutError:
        check(f"{name}: the confirmation opens", False, dialogs(orca))
        return
    text = " ".join(dialogs(orca)[-1].get("message", "").split())
    check(f"{name}: the confirmation says \"{message}\" and \"{tip}\"", message in text and tip in text, text)
    orca.call("dialog_answer", button="Continue")
    if closes:
        both_closed(orca, name)


def both_closed(orca, name):
    wait_check(t, f"{name}: both windows close", lambda: dialog_open(orca) == 0, seen=lambda: dialogs(orca))


def s_obj():
    return status(P1T6).get("s_obj")


def prepare(orca):
    checks.start(orca)
    checks.run(orca, "project_import", paths=[CUBE])
    checks.run(orca, "plate_add")
    checks.run(orca, "project_import", paths=[CUBE, CUBE, CUBE, CUBE])
    for index in range(1, 5):
        checks.run(orca, "object_transform", object=index, plate=1)
    checks.run(orca, "object_arrange", plates=1)
    checks.run(orca, "project_save", path=os.path.join(job["folder"], "opcp_skip.3mf"), overwrite=True)
    seconds = checks.run(orca, "plate_slice", plates=1)["plates"][0].get("time_s", 0)
    # The time scale that makes a print last about ten minutes.
    event(P1T6, "speed", value=str(max(1, seconds // 600)))


def send(orca):
    """Prints plate 2 from the Prepare page, returning the Mark taken before Send."""
    orca.call("view_set", tab="preview")
    orca.call("print_start", plates=1)
    checks.until(lambda: any(d.get("title") == "Send print job" for d in dialogs(orca)), "the print dialog opens")
    since = mark(P1T6)
    orca.call("dialog_answer", dialog={"title": "Send print job"}, button="Send")
    return since


def first_print(orca):
    since = send(orca)
    wait_check(t, "print: the printer got print.project_file", lambda: sent(since, "print.project_file"), timeout_s=120)
    one_request("print: plate 2 of the project", since, "print.project_file",
                {"param": "Metadata/plate_2.gcode", "file": STORED})
    wait_check(t, "print: state RUNNING", lambda: printer_status(orca)["state"] == "RUNNING", timeout_s=60)
    wait_check(t, "print: /status plate_idx 2 and s_obj []",
               lambda: (str(status(P1T6).get("plate_idx")), s_obj()) == ("2", []),
               seen=lambda: (status(P1T6).get("plate_idx"), s_obj()))
    plate = project_plate(STORED)
    check("print: the project's plate 2 labels its objects and holds four", plate is not None and plate[0] == "true"
          and len(plate[1]) == 4, plate)
    job["objects"] = plate[1] if plate else []
    return bool(plate and len(plate[1]) == 4)


def button(orca):
    device_page(orca, "Status")
    wait_check(t, "button: the skip button shows, enabled, named \"Parts Skip\"",
               lambda: skip_button(orca) == ("Parts Skip", True), seen=lambda: skip_button(orca))


def dialog(orca):
    since = mark(P1T6)
    if not check("dialog: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    read_again("dialog", since)
    shown = listed(orca)
    t.equal("dialog: besides Select All, the check boxes are the four objects, none ticked",
            shown, [(n, False, True) for _, n in job["objects"]])
    t.equal("dialog: Select All, unticked", [b[:2] for b in boxes(orca)[:1]], [("Select All", False)])
    close_dialog(orca)


def project_reads(since):
    return [(h["method"], h["path"], h["status"]) for h in http(since) if h["path"].startswith("/files/project_file")]


def retry(orca):
    name = "retry"
    event(P1T6, "http_fail_next", route="/files/project_file", status="503")
    since = mark(P1T6)
    if not check(f"{name}: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    wait_check(t, f"{name}: the dialog says \"{FAILED_READ}\"", lambda: FAILED_READ in dialog_text(orca),
               seen=lambda: dialog_text(orca))
    t.equal(f"{name}: the slice info read answered 503, and no read of the pick picture", project_reads(since),
            [("GET", JOB_FILES[0], 503)])
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "Retry", "class": "Button", "within": DIALOG})
    read_again(name, since)
    t.equal(f"{name}: the four objects listed", [b[0] for b in listed(orca)], [n for _, n in job["objects"]])
    close_dialog(orca)


def skip_one(orca):
    since = mark(P1T6)
    if not check("skip one: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    read_again("skip one: read again, nothing kept", since)
    listed(orca)
    second_id, second = job["objects"][1]
    since = mark(P1T6)
    tick(orca, [second])
    skip(orca, "skip one", "Skipping 1 object.", "This action cannot be undone. Continue?")
    one_request("skip one", since, "print.skip_objects", {"obj_list": [second_id]})
    wait_check(t, f"skip one: /status s_obj [{second_id}]", lambda: s_obj() == [second_id], seen=s_obj)
    wait_check(t, "skip one: the button is named \"(1)\"", lambda: (skip_button(orca) or ("",))[0] == "(1)",
               seen=lambda: skip_button(orca))
    if not check("skip one: the dialog opens again", open_dialog(orca), dialogs(orca)):
        return
    names = [n for _, n in job["objects"]]
    wait_check(t, "skip one: the skipped object ticked and disabled, the others neither",
               lambda: boxes(orca)[1:] == [(n, n == second, n != second) for n in names], seen=lambda: boxes(orca))
    close_dialog(orca)


def refused(orca):
    first_id = job["objects"][1][0]
    event(P1T6, "refuse_next", command="print.skip_objects", result="-19", reason="the object is printing")
    if not check("refused: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    listed(orca)
    since = mark(P1T6)
    tick(orca, [job["objects"][2][1], job["objects"][3][1]])
    skip(orca, "refused", "Skipping 2 objects.", "This action cannot be undone. Continue?", closes=False)
    one_request("refused", since, "print.skip_objects", {"obj_list": [job["objects"][2][0], job["objects"][3][0]]},
                {"result": -19, "reason": "the object is printing"})
    # The refusal can come back before the skip dialog's modal loop has returned, and its notice then opens inside
    # that loop, which holds the hidden dialog listed until the notice is answered.
    told(t, orca, "refused: the app tells \"The printer refused the command: the object is printing\"",
         "The printer refused the command: the object is printing")
    both_closed(orca, "refused")
    t.equal(f"refused: s_obj stays [{first_id}]", s_obj(), [first_id])
    wait_check(t, "refused: the button is named \"(1)\" again", lambda: (skip_button(orca) or ("",))[0] == "(1)",
               seen=lambda: skip_button(orca))


def flag(orca):
    event(P1T6, "flag", name="support_skip_objects", value="false")
    wait_check(t, "flag off: /manifest has support_skip_objects false",
               lambda: (manifest(P1T6).get("capabilities") or manifest(P1T6)).get("flags", {}).get("support_skip_objects")
               is False, seen=lambda: manifest(P1T6))
    wait_check(t, "flag off: the button is hidden on the Status page, which lists Pause",
               lambda: skip_button(orca) is None and any('"Pause" (ScalableButton)' in line for line in main_lines(orca, "Pause")),
               seen=lambda: skip_button(orca))
    event(P1T6, "flag", name="support_skip_objects", value="true")
    wait_check(t, "flag on: the button shows again", lambda: skip_button(orca) is not None,
               seen=lambda: skip_button(orca))


def skip_all(orca):
    if not check("skip all: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    listed(orca)
    since = mark(P1T6)
    tick(orca, [job["objects"][i][1] for i in (0, 2, 3)])
    skip(orca, "skip all", "Skipping all objects.", "The printing job will be stopped. Continue?")
    one_request("skip all: the print stopped", since, "print.stop", {})
    none_sent(t, "skip all", since, "print.skip_objects")
    wait_check(t, "skip all: state FAILED", lambda: printer_status(orca)["state"] == "FAILED")


def stop_job(orca, name):
    """Stops the running job with the job panel's Stop and its question's Yes."""
    since = mark(P1T6)
    wait_check(t, f"{name}: the job panel's Stop is enabled",
               lambda: any('"Stop" (ScalableButton)' in line and "[disabled]" not in line for line in main_lines(orca, "Stop")))
    orca.call("widget_click", target={"label": "Stop", "class": "ScalableButton"})
    try:
        checks.until(lambda: any(w.get("title") == "Cancel print" for w in other_windows(orca)), "the stop question opens")
        orca.call("widget_click", target={"label": "Yes", "within": "Cancel print"})
    except TimeoutError:
        pass
    one_request(f"{name}: stopped", since, "print.stop", {})


def clear(orca, name):
    event(P1T6, "clear_job")
    wait_check(t, f"{name}: the job is cleared (IDLE)", lambda: printer_status(orca)["state"] == "IDLE")


def no_labels(orca):
    clear(orca, "no labels")
    wait_check(t, "no labels: the button is hidden, the printer naming no job file", lambda: skip_button(orca) is None,
               seen=lambda: skip_button(orca))
    checks.run(orca, "settings_set", type="process", values={"exclude_object": False})
    checks.run(orca, "plate_slice", plates=1)
    since = send(orca)
    one_request("no labels: the start", since, "print.project_file", {"param": "Metadata/plate_2.gcode", "file": STORED})
    wait_check(t, "no labels: state RUNNING", lambda: printer_status(orca)["state"] == "RUNNING", timeout_s=60)
    plate = project_plate(STORED)
    t.equal("no labels: the project's plate 2 labels no objects and holds the same four",
            (plate[0], [n for _, n in plate[1]]) if plate else None, ("false", [n for _, n in job["objects"]]))
    device_page(orca, "Status")
    wait_check(t, "no labels: the button shows", lambda: skip_button(orca) is not None, seen=lambda: skip_button(orca))
    if not check("no labels: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    t.equal("no labels: the dialog lists the four objects", [b[0] for b in listed(orca)], [n for _, n in job["objects"]])
    since = mark(P1T6)
    tick(orca, [job["objects"][0][1]])
    pressed = orca.call("widget_click", target={"label": "Skip", "class": "Button", "within": DIALOG})
    check("no labels: Skip does not reply blocked_by_dialog", "blocked_by_dialog" not in str(pressed), pressed)
    seen = []
    while not sim.reported(since, 5):
        seen.append(dialog_open(orca))
    t.equal("no labels: one \"Skip Objects\" at every reading through 5 s of reports", sorted(set(seen)), [1])
    none_sent(t, "no labels", since, "print.skip_objects")
    close_dialog(orca)
    stop_job(orca, "no labels")


def plain_gcode(orca):
    clear(orca, "plain G-code")
    path = os.path.join(job["folder"], PLAIN)
    checks.run(orca, "project_export", format="gcode", plates=1, path=path, overwrite=True)
    with open(path, "rb") as f:
        t.equal(f"plain G-code: {PLAIN} stored through the file API", upload(P1T6, PLAIN, f.read()), 201)
    device_page(orca, "Storage")
    orca.call("widget_click", target={"label": "Model", "class": "Button"})
    wait_check(t, f"plain G-code: the Model view shows {PLAIN}",
               lambda: any(f'row "{PLAIN}"' in line for line in main_lines(orca, "row")))
    since = mark(P1T6)
    orca.call("widget_click", target={"row": PLAIN, "column": "Print"})
    try:
        checks.until(lambda: any(d.get("title") == "Print file" for d in dialogs(orca)), "\"Print file\" opens")
        orca.call("dialog_answer", dialog={"title": "Print file"}, button="Yes")
    except TimeoutError:
        check("plain G-code: \"Print file\" opens", False, dialogs(orca))
        return
    one_request("plain G-code: the legacy start", since, "print.gcode_file", {"param": PLAIN})
    wait_check(t, f"plain G-code: RUNNING with file {PLAIN}",
               lambda: (printer_status(orca)["state"], printer_status(orca)["file"]) == ("RUNNING", PLAIN), timeout_s=60,
               seen=lambda: (printer_status(orca)["state"], printer_status(orca)["file"]))
    device_page(orca, "Status")
    wait_check(t, "plain G-code: the job panel's Pause is enabled",
               lambda: any('"Pause" (ScalableButton)' in line and "[disabled]" not in line
                           for line in main_lines(orca, "Pause")))
    since = mark(P1T6)
    seen = []
    while not sim.reported(since, 5):
        seen.append(skip_button(orca))
    t.equal("plain G-code: through 5 s of reports the skip button never shows", [s for s in seen if s is not None], [])
    stop_job(orca, "plain G-code")


def print_stored(orca, name):
    """Prints the stored file `name` from the Storage tab's Model view, answering "Print file" Yes. Returns the Mark
    taken just before its Print is pressed, after the view's own listing, or None when "Print file" does not open."""
    device_page(orca, "Storage")
    orca.call("widget_click", target={"label": "Model", "class": "Button"})
    wait_check(t, f"the Model view shows {name}", lambda: any(f'row "{name}"' in line for line in main_lines(orca, "row")))
    since = mark(P1T6)
    orca.call("widget_click", target={"row": name, "column": "Print"})
    try:
        checks.until(lambda: any(d.get("title") == "Print file" for d in dialogs(orca)), "\"Print file\" opens")
    except TimeoutError:
        check(f"{name}: \"Print file\" opens", False, dialogs(orca))
        return None
    orca.call("dialog_answer", dialog={"title": "Print file"}, button="Yes")
    return since


def no_picture(orca):
    clear(orca, "no picture")
    got = download(P1T6, "gcodes", STORED)
    out = io.BytesIO()
    with zipfile.ZipFile(io.BytesIO(got[2])) as src, zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as dst:
        for item in src.infolist():
            if item.filename != "Metadata/pick_2.png":
                dst.writestr(item, src.read(item.filename))
    t.equal(f"no picture: {NO_PICK}, the project without Metadata/pick_2.png, stored", upload(P1T6, NO_PICK, out.getvalue()),
            201)
    since = print_stored(orca, NO_PICK)
    if since is None:
        return
    plates = [((sim.answer(r) or {}).get("plates")) for r in sent(since, "files.metadata") if r.get("path") == NO_PICK]
    t.equal("no picture: its files.metadata answered with plates [2]", plates, [[2]])
    one_request("no picture: the start", since, "print.project_file", {"param": "Metadata/plate_2.gcode", "file": NO_PICK})
    wait_check(t, "no picture: state RUNNING", lambda: printer_status(orca)["state"] == "RUNNING", timeout_s=60)
    device_page(orca, "Status")
    wait_check(t, "no picture: the button shows", lambda: skip_button(orca) is not None, seen=lambda: skip_button(orca))
    since = mark(P1T6)
    if not check("no picture: \"Skip Objects\" opens", open_dialog(orca), dialogs(orca)):
        return
    wait_check(t, "no picture: the slice info read answered 200 and the pick picture's 404",
               lambda: project_reads(since) == [("GET", JOB_FILES[0], 200), ("GET", JOB_FILES[1], 404)],
               seen=lambda: project_reads(since))
    t.equal("no picture: the four objects listed", [b[0] for b in listed(orca)], [n for _, n in job["objects"]])
    t.equal("no picture: Select All, unticked", [b[:2] for b in boxes(orca)[:1]], [("Select All", False)])
    close_dialog(orca)
    stop_job(orca, "no picture")


def body(orca, datadir):
    job["folder"] = os.path.dirname(datadir)
    if not before(t, [P1T6], files=True):
        return
    if not connect(t, orca, P1T6):
        return
    prepare(orca)
    started = []
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Print", lambda: started.append(first_print(orca))),
                       ("Button", lambda: button(orca)),
                       ("Dialog", lambda: dialog(orca)),
                       ("Retry", lambda: retry(orca)),
                       ("Skip one", lambda: skip_one(orca)),
                       ("Refused", lambda: refused(orca)),
                       ("Flag", lambda: flag(orca)),
                       ("Skip all", lambda: skip_all(orca)),
                       ("No labels", lambda: no_labels(orca)),
                       ("Plain G-code", lambda: plain_gcode(orca)),
                       ("No picture", lambda: no_picture(orca))):
        t.scenario(name, step)
        if name == "Print" and not (started and started[0]):
            break  # every later step needs the job this one starts
        close_dialogs(orca)
        for w in other_windows(orca):
            orca.call("keyboard_press", target={"ref": w["ref"]}, keys="Escape")


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
