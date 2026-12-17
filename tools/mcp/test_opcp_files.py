"""Checks the Storage tab on the OPCP 1T6: the stored projects and G-code with their metadata and thumbnails, the
plate number a project sent for one plate keeps, a print of a stored project by its plate and its stage text after it
finishes, the plate picker for a project with several, a plain G-code started the legacy way, a project whose plates
cannot be read or that holds none, a .3mf offered no print, the timelapse the print records, downloads that equal the
printer's files, a listing read newest first and page by page, delete, a new folder, moving a file into it and out,
browsing into it and printing from it, and removing it.
Its design is the test_opcp_files entry of tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and adds the 1T6 of the simulator at
ORCA_OPCP_SIM as a person does, after checking that no one else uses it and resetting it with its stored files. It
leaves on the printer opcp_files_a_plate_2.gcode.3mf, opcp_files_c.gcode and a finished job, which the next OPCP
test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_files.py [--bin PATH] [--datadir PATH].
"""
import io
import json
import os
import re
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
import opcp_sim as sim  # noqa: E402
from checks import Checks  # noqa: E402
from orca_mcp import McpError  # noqa: E402
from opcp_sim import (P1T6, before, check_deployed, close_dialogs, connect, d_notice, device_page, dialogs,  # noqa: E402
                      download, event, files, http, main_lines, mark, none_sent, other_windows, printer_status,
                      quiet_window, run, sent, shaped, status, told, upload, wait_check, window_lines)

TOKEN = "opcp-files-test-token"
CUBE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tests", "data", "20mm_cube.obj")
# The stored files: plate 2 of project a, sent alone, which the send dialog names after its plate; project b, both
# plates sent; plate 1's G-code, stored by the file API as another client would; an unsliced project, stored as a
# project and as a .3mf.
A, B, C = "opcp_files_a_plate_2.gcode.3mf", "opcp_files_b.gcode.3mf", "opcp_files_c.gcode"
D_PROJECT, D_MODEL = "opcp_files_d.gcode.3mf", "opcp_files_d.3mf"
FILES = sorted([A, B, C])
VIDEO = re.compile(r"\d{4}-\d\d-\d\d_\d\d-\d\d-\d\d_opcp_files_a_plate_2\.mp4")
REFUSAL = "the bed is not clear"
NOT_STARTED = f"The printer did not start the print: {REFUSAL}"
# A start of a stored file and its timelapse storage check.
STARTS = ("camera.ipcam_get_media_info", "print.project_file", "print.gcode_file")
PURIFYING = "Purifying the chamber air"
# What every listing asks for: the newest entries first.
NEWEST_FIRST = {"sort": "modified", "order": "desc"}
t = Checks()
check = t.check
place = {}  # the download folder and the timelapse video's name


def one_request(name, since, command, payload, reply=None):
    """opcp_sim.one_request() in this test's checks."""
    return sim.one_request(t, name, since, command, payload, reply)


def rows(orca):
    """The Storage tab's cards, each (name, note): a row of its card list."""
    return [(m.group(1), m.group(2)) for m in (re.search(r'row "(.*?)" \[(.*)\]', line) for line in main_lines(orca, "row"))
            if m]


def names(orca):
    return [name for name, _ in rows(orca)]


def gcodes():
    return sorted(f["path"] for f in files(P1T6, "gcodes"))


def view(orca, label):
    """Presses the Storage tab's view button `label` (Model, Timelapse), returning the Mark taken before."""
    since = mark(P1T6)
    orca.call("widget_click", target={"label": label, "class": "Button"})
    return since


def card(orca, row, column=None):
    """Presses a card's action `column`, or the card itself."""
    orca.call("widget_click", target={"row": row, **({"column": column} if column else {})})


def answer_dialog(orca, title, button):
    """Waits for the modal dialog `title`, returns its message and answers it `button`; None when it does not open."""
    try:
        dialog = checks.until(lambda: next((d for d in dialogs(orca) if d.get("title") == title), None),
                              f"\"{title}\" opens")
    except TimeoutError:
        return None
    orca.call("dialog_answer", dialog={"title": title}, button=button)
    return dialog.get("message", "")


def path_dialog(orca, title, value):
    """Fills the New folder or Move file dialog's path field and presses OK; False when it does not open."""
    try:
        checks.until(lambda: any(d.get("title") == title for d in dialogs(orca)), f"\"{title}\" opens")
    except TimeoutError:
        return False
    orca.call("widget_set_value", target={"name": "printer_path"}, value=value, submit=False)
    orca.call("dialog_answer", dialog={"title": title}, button="OK")
    return True


def store(orca, folder, project, plates, stored):
    """Saves the sliced project as `project`.3mf and sends `plates` of it to the printer's storage with the send
    dialog's Send, which stores it as `stored`."""
    checks.run(orca, "project_save", path=os.path.join(folder, project + ".3mf"), overwrite=True)
    orca.call("printer_send", plates=plates)
    checks.until(lambda: any(d.get("title") == "Send to Printer storage" for d in dialogs(orca)), "the send dialog opens")
    orca.call("dialog_answer", dialog={"title": "Send to Printer storage"}, button="Send")
    checks.until(lambda: stored in gcodes(), f"{stored} is stored", 60)
    notice = f"The file {stored} has been sent to the printer's storage space"
    wait_check(t, f"stored: the app's notice names {stored}, the file as stored",
               lambda: any(notice in (n.get("text") or "") for n in orca.call("app_state").get("notifications") or []),
               seen=lambda: [n.get("text") for n in orca.call("app_state").get("notifications") or []])


def plate_gcodes(name):
    """The Metadata/plate_<N>.gcode entries of the stored project `name`, sorted; None when it is no ZIP archive."""
    got = download(P1T6, "gcodes", name)
    try:
        with zipfile.ZipFile(io.BytesIO(got[2])) as z:
            return sorted(n for n in z.namelist() if re.fullmatch(r"Metadata/plate_\d+\.gcode", n))
    except zipfile.BadZipFile:
        return None


def metadata_after(since, path):
    """The files.metadata requests for `path` after the Mark `since`."""
    return [r for r in sent(since, "files.metadata") if r.get("path") == path]


def plates_read(name, since, path, plates):
    """Checks that the printer got one files.metadata for `path` after `since`, answered 0 with `plates`."""
    wait_check(t, f"{name}: the printer got files.metadata for {path}", lambda: metadata_after(since, path))
    t.equal(f"{name}: one files.metadata for {path}, answered 0 with plates {plates}",
            [((sim.answer(r) or {}).get("result"), (sim.answer(r) or {}).get("plates")) for r in metadata_after(since, path)],
            [(0, plates)])


def model_view(orca):
    t.equal("stored: /files?root=gcodes lists exactly the three files and verify_job.gcode", gcodes(),
            sorted(FILES + ["verify_job.gcode"]))
    t.equal(f"stored: {A} holds Metadata/plate_2.gcode alone, the plate's own number", plate_gcodes(A),
            ["Metadata/plate_2.gcode"])
    t.equal(f"stored: {B} holds both plates", plate_gcodes(B), ["Metadata/plate_1.gcode", "Metadata/plate_2.gcode"])
    device_page(orca, "Storage")
    since = view(orca, "Model")
    one_request("Model view", since, "files.list", {"root": "gcodes", "path": "", **NEWEST_FIRST})
    request = sent(since, "files.list")
    check("Model view: the request has no offset", bool(request) and "offset" not in request[0],
          [dict(r) for r in request])
    reply = (sim.answer(request[0]) or {}) if request else {}
    entries = reply.get("entries", [])
    t.equal("Model view: the answer's entries", sorted(e.get("name") for e in entries), FILES)
    times = [e.get("modified", 0) for e in entries]
    check("Model view: newest first, each modified no later than the one before it",
          all(a >= b for a, b in zip(times, times[1:])), [(e.get("name"), e.get("modified")) for e in entries])
    t.equal("Model view: total 3", reply.get("total"), 3)
    wait_check(t, "Model view: the tab's cards are the three files (verify_job.gcode hidden)",
               lambda: sorted(names(orca)) == FILES, seen=lambda: rows(orca))
    for name, plates in ((A, [2]), (B, [1, 2]), (C, None)):
        def asked():
            return metadata_after(since, name)
        wait_check(t, f"Model view: the printer got files.metadata for {name}", asked)
        t.equal(f"Model view: one files.metadata for {name}, root gcodes, answered 0, plates {plates}",
                [(r.get("root"), (sim.answer(r) or {}).get("result"), (sim.answer(r) or {}).get("plates")) for r in asked()],
                [("gcodes", 0, plates)])
        thumbnail = f"/files/download?root=gcodes&path={name}&part=thumbnail"
        wait_check(t, f"Model view: GET {thumbnail} answered 200",
                   lambda: any(h["method"] == "GET" and h["path"] == thumbnail and h["status"] == 200 for h in http(since)),
                   seen=lambda: [h for h in http(since) if "thumbnail" in h["path"]])


CUT_SHORT = "The printer sent only part of its file list, so some files are not shown."


def cut_short_told(orca):
    """Whether a dialog or a notification says the list is cut short."""
    state = orca.call("app_state")
    texts = [d.get("message") or "" for d in state.get("dialogs") or []] + \
            [n.get("text") or "" for n in state.get("notifications") or []]
    return [text for text in texts if CUT_SHORT in " ".join(text.split())]


def pages(orca):
    event(P1T6, "files_list_limit", n="2")
    since = view(orca, "Refresh")
    wait_check(t, "pages: the printer got two files.list requests", lambda: len(sent(since, "files.list")) >= 2,
               seen=lambda: [dict(r) for r in sent(since, "files.list")])
    requests = sent(since, "files.list")
    t.equal("pages: two requests, newest first, the first without an offset and the second from offset 2",
            [(shaped(r, NEWEST_FIRST) == NEWEST_FIRST, r.get("offset")) for r in requests], [(True, None), (True, 2)])
    replies = [sim.answer(r) or {} for r in requests]
    t.equal("pages: answered with two entries, then one, total 3, the first truncated and the second not",
            [(len(r.get("entries", [])), r.get("total"), r.get("truncated")) for r in replies],
            [(2, 3, True), (1, 3, False)])
    t.equal("pages: the two pages hold the three files",
            sorted(e.get("name") for r in replies for e in r.get("entries", [])), FILES)
    wait_check(t, "pages: the tab's cards are the three files", lambda: sorted(names(orca)) == FILES,
               seen=lambda: rows(orca))
    orca.call("app_wait", **{"for": "idle"})
    t.equal("pages: no dialog or notification says the list is cut short", cut_short_told(orca), [])

    event(P1T6, "files_list_limit", n="0")
    since = view(orca, "Refresh")
    one_request("pages, limit lifted", since, "files.list", {"root": "gcodes", **NEWEST_FIRST},
                {"result": 0, "total": 3, "truncated": False})
    request = sent(since, "files.list")
    t.equal("pages, limit lifted: the answer holds the three files",
            sorted(e.get("name") for e in (sim.answer(request[0]) or {}).get("entries", [])) if request else None, FILES)
    wait_check(t, "pages, limit lifted: three cards", lambda: sorted(names(orca)) == FILES, seen=lambda: rows(orca))


def print_from_storage(orca):
    since = mark(P1T6)
    card(orca, A, "Print")
    plates_read("print from storage", since, A, [2])
    message = answer_dialog(orca, "Print file", "Yes")
    t.equal("print from storage: the question", message, f"Do you want to print the file '{A}' from printer?")
    one_request("print from storage: the timelapse storage check, the layer count not known", since,
                "camera.ipcam_get_media_info", {"sub_command": "is_timelapse_storage_enough", "total_layer": 0})
    request = one_request("print from storage: the plate the project holds", since, "print.project_file",
                          {"param": "Metadata/plate_2.gcode", "file": A})
    check("print from storage: no filament_mapping", request is not None and "filament_mapping" not in request,
          dict(request) if request else None)
    wait_check(t, "print from storage: state RUNNING", lambda: printer_status(orca)["state"] == "RUNNING", timeout_s=60)
    wait_check(t, "print from storage: /status plate_idx reads 2", lambda: str(status(P1T6).get("plate_idx")) == "2",
               seen=lambda: status(P1T6).get("plate_idx"))
    wait_check(t, "print from storage: percent reaches 5", lambda: printer_status(orca)["percent"] >= 5, timeout_s=120)
    # Real time again, so the 180 simulated seconds of purification after the print last long enough to read.
    event(P1T6, "speed", value="1")
    event(P1T6, "finish")
    wait_check(t, "print from storage: state FINISH", lambda: printer_status(orca)["state"] == "FINISH")


def stage_text(orca):
    wait_check(t, "stage: /status stg [66], stage_code 66",
               lambda: (status(P1T6).get("stg"), printer_status(orca).get("stage_code")) == ([66], 66),
               seen=lambda: (status(P1T6).get("stg"), printer_status(orca).get("stage_code")))
    device_page(orca, "Status")
    wait_check(t, f"stage: the job panel's stage text reads \"{PURIFYING}\"",
               lambda: any(f'label "{PURIFYING}" (wxStaticText)' in line for line in main_lines(orca, PURIFYING)))
    since = mark(P1T6)
    orca.call("widget_click", target={"label": PURIFYING, "class": "wxStaticText"})
    message = answer_dialog(orca, PURIFYING, "OK")
    t.equal("stage: pressed, it asks",
            message, "The printer is purifying the chamber air after the print. Stop the purification now?")
    one_request("stage: the purification stopped", since, "print.close_air_filt", {})
    wait_check(t, "stage: stg [], stage_code 255",
               lambda: (status(P1T6).get("stg"), printer_status(orca).get("stage_code")) == ([], 255),
               seen=lambda: (status(P1T6).get("stg"), printer_status(orca).get("stage_code")))
    wait_check(t, "stage: the stage text is empty",
               lambda: not any(f'label "{PURIFYING}"' in line for line in main_lines(orca, PURIFYING)))


def picker_shown(orca):
    """The plate picker's question, its message up to the choice app_state appends ("[Plate 1 ▾]"), or None when it
    does not open."""
    try:
        message = checks.until(lambda: next((d.get("message") for d in dialogs(orca) if d.get("title") == "Print file"),
                                            None), "the plate picker opens")
    except TimeoutError:
        return None
    return " ".join(message.split("\n[")[0].split())


def plate_options(orca):
    """The plate choice's options: the app lists them when asked for one it does not have."""
    try:
        orca.call("widget_set_value", target={"name": "plate"}, value="Plate 3")
    except McpError as e:
        found = re.search(r'options\\?":\s*(\[.*?\])', json.dumps(e.payload) if e.payload else str(e))
        return json.loads(found.group(1).replace('\\"', '"')) if found else str(e)
    return None


def plate_selected(orca):
    """The plate the choice shows: its widget_list line is `combo = "<value>" (ComboBox) name=plate`."""
    for line in window_lines(orca, "dialog"):
        found = re.search(r'combo(?: ".*?")? = "(.*?)" \(ComboBox\) name=plate', line)
        if found:
            return found.group(1)
    return None


def pick_plate(orca, name, plate):
    """Prints project b's `plate` through the picker with the start refused, and checks the start and the refusal."""
    event(P1T6, "refuse_next", command="print.project_file", result="-19", reason=REFUSAL)
    since = mark(P1T6)
    card(orca, B, "Print")
    plates_read(name, since, B, [1, 2])
    question = picker_shown(orca)
    t.equal(f"{name}: \"Print file\" asks which plate", question, f"Which plate of '{B}' do you want to print?")
    if question is None:
        return
    t.equal(f"{name}: Plate 1 is selected", plate_selected(orca), "Plate 1")
    t.equal(f"{name}: the plate choice offers exactly Plate 1 and Plate 2", plate_options(orca), ["Plate 1", "Plate 2"])
    orca.call("widget_set_value", target={"name": "plate"}, value=f"Plate {plate}")
    orca.call("dialog_answer", dialog={"title": "Print file"}, button="OK")
    one_request(f"{name}: the timelapse storage check", since, "camera.ipcam_get_media_info",
                {"sub_command": "is_timelapse_storage_enough", "total_layer": 0})
    one_request(f"{name}: the start of plate {plate}", since, "print.project_file",
                {"param": f"Metadata/plate_{plate}.gcode", "file": B}, {"result": -19, "reason": REFUSAL})
    told(t, orca, f"{name}: the app tells \"{NOT_STARTED}\"", NOT_STARTED)
    t.equal(f"{name}: state stays FINISH", printer_status(orca)["state"], "FINISH")


def plate_picker(orca):
    device_page(orca, "Storage")
    view(orca, "Model")
    wait_check(t, "plate picker: the Model view's three cards", lambda: sorted(names(orca)) == FILES,
               seen=lambda: rows(orca))
    pick_plate(orca, "plate picker, Plate 2", 2)
    pick_plate(orca, "plate picker, Plate 1", 1)
    since = mark(P1T6)
    card(orca, B, "Print")
    plates_read("plate picker, cancelled", since, B, [1, 2])
    if picker_shown(orca) is not None:
        orca.call("dialog_answer", dialog={"title": "Print file"}, button="Cancel")
    none_sent(t, "plate picker, cancelled", since, *STARTS)


def plain_gcode(orca):
    event(P1T6, "refuse_next", command="print.gcode_file", result="-19", reason=REFUSAL)
    since = mark(P1T6)
    card(orca, C, "Print")
    message = answer_dialog(orca, "Print file", "Yes")
    t.equal("plain G-code: the question", message, f"Do you want to print the file '{C}' from printer?")
    one_request("plain G-code: the timelapse storage check", since, "camera.ipcam_get_media_info",
                {"sub_command": "is_timelapse_storage_enough", "total_layer": 0})
    request = one_request("plain G-code: the legacy start", since, "print.gcode_file", {"param": C},
                          {"result": -19, "reason": REFUSAL})
    check("plain G-code: no file field", request is not None and "file" not in request, dict(request) if request else None)
    t.equal("plain G-code: no files.metadata of it", [dict(r) for r in metadata_after(since, C)], [])
    told(t, orca, f"plain G-code: the app tells \"{NOT_STARTED}\"", NOT_STARTED)
    t.equal("plain G-code: state stays FINISH", printer_status(orca)["state"], "FINISH")


def unreadable_plates(orca):
    event(P1T6, "refuse_next", command="files.metadata", result="-19", reason="busy")
    since = mark(P1T6)
    card(orca, B, "Print")
    wait_check(t, f"unreadable plates: the printer got files.metadata for {B}", lambda: metadata_after(since, B))
    asked = metadata_after(since, B)
    t.equal("unreadable plates: answered -19", [(sim.answer(r) or {}).get("result") for r in asked], [-19])
    message = answer_dialog(orca, "Print file", "OK")
    t.equal("unreadable plates: \"Print file\" says so", message, "Failed to fetch model information from printer.")
    none_sent(t, "unreadable plates", since, *STARTS)


def no_plate(orca, folder):
    model = os.path.join(folder, "opcp_files_d.3mf")
    checks.run(orca, "project_export", format="3mf", path=model, overwrite=True)
    with open(model, "rb") as f:
        data = f.read()
    t.equal("no plate: the unsliced project stored as a project and as a .3mf",
            [upload(P1T6, D_PROJECT, data), upload(P1T6, D_MODEL, data)], [201, 201])
    view(orca, "Refresh")
    wait_check(t, "no plate: both cards", lambda: {D_PROJECT, D_MODEL} <= set(names(orca)), seen=lambda: rows(orca))
    t.equal(f"no plate: {D_MODEL} offers no Print", dict(rows(orca)).get(D_MODEL), "actions: Delete | Download | Move")
    since = mark(P1T6)
    card(orca, D_PROJECT, "Print")
    plates_read("no plate", since, D_PROJECT, [])
    message = answer_dialog(orca, "Print file", "OK")
    t.equal("no plate: \"Print file\" says so", message, "This project holds no sliced plate to print.")
    none_sent(t, "no plate", since, *STARTS)
    for name in (D_PROJECT, D_MODEL):
        since = mark(P1T6)
        card(orca, name, "Delete")
        answer_dialog(orca, "Delete file", "Yes")
        one_request(f"no plate: {name} deleted", since, "files.delete", {"root": "gcodes", "path": name})
    wait_check(t, "no plate: the cards are the three files again", lambda: sorted(names(orca)) == FILES,
               seen=lambda: rows(orca))


def timelapse(orca):
    def video():
        return next((f["path"] for f in files(P1T6, "timelapse") if VIDEO.fullmatch(f["path"])), None)
    wait_check(t, "timelapse: /files?root=timelapse lists the print's video", video, timeout_s=60,
               seen=lambda: files(P1T6, "timelapse"))
    name = video()
    if not name:
        return
    place["video"] = name
    device_page(orca, "Storage")
    since = view(orca, "Timelapse")

    # Showing the Storage tab lists the view it shows (Model) as well, so only the timelapse root's listings count.
    def listed():
        return [r for r in sent(since, "files.list") if r.get("root") == "timelapse"]
    wait_check(t, "Timelapse view: the printer got files.list of the timelapse root", listed)
    t.equal("Timelapse view: one files.list {root: timelapse, path: \"\"}, newest first, answered 0",
            [(r.get("path"), shaped(r, NEWEST_FIRST) == NEWEST_FIRST, (sim.answer(r) or {}).get("result")) for r in listed()],
            [("", True, 0)])
    wait_check(t, "Timelapse view: its one card is the video", lambda: names(orca) == [name], seen=lambda: rows(orca))
    since = mark(P1T6)
    card(orca, name, "Download")
    path = f"/files/download?root=timelapse&path={name}"
    wait_check(t, f"Timelapse view, Download: GET {path} answered 206 (a range request)",
               lambda: any(h["method"] == "GET" and h["path"] == path and h["status"] == 206 for h in http(since)),
               seen=lambda: http(since))
    landed = os.path.join(place["folder"], name)
    wait_check(t, "Timelapse view, Download: the file lands in the download folder", lambda: os.path.exists(landed))
    got = download(P1T6, "timelapse", name)
    with open(landed, "rb") if os.path.exists(landed) else open(os.devnull, "rb") as f:
        check("Timelapse view, Download: the file equals the printer's", got[0] == 200 and f.read() == got[2],
              (got[0], len(got[2])))


def model_download(orca):
    view(orca, "Model")
    wait_check(t, "Model view again: the three cards", lambda: sorted(names(orca)) == FILES, seen=lambda: rows(orca))
    card(orca, A, "Download")
    landed = os.path.join(place["folder"], A)
    wait_check(t, f"Download {A}: the file lands in the download folder", lambda: os.path.exists(landed))
    got = download(P1T6, "gcodes", A)
    with open(landed, "rb") if os.path.exists(landed) else open(os.devnull, "rb") as f:
        check(f"Download {A}: the file equals the printer's", got[0] == 200 and f.read() == got[2], (got[0], len(got[2])))


def refused_delete(orca):
    event(P1T6, "reply_next", command="files.delete", result="-19", err_code="0x0300D001")
    since = mark(P1T6)
    card(orca, B, "Delete")
    message = answer_dialog(orca, "Delete file", "Yes")
    t.equal("refused delete: the question", message, f"Do you want to delete the file '{B}' from printer?")
    request = one_request("refused delete", since, "files.delete", {"root": "gcodes", "path": B},
                          {"result": -19, "err_code": 50384897})
    d_notice(t, orca, "refused delete: the notice",
             "The chamber is too hot for the selected filament. Command failed: -19")
    quiet_window(t, orca, "refused delete", since)
    t.equal("refused delete: /status print_error remains 0", status(P1T6).get("print_error"), 0)
    t.equal("refused delete: printer_status error_code remains 0", printer_status(orca).get("error_code"), 0)

    def outbound_reply():
        if request is None:
            return None
        for entry in since.after():
            if entry["dir"] == "out" and entry["command"] == "files.delete":
                if json.loads(entry["payload"]).get("files", {}).get("sequence_id") == request.sequence_id:
                    return entry
        return None

    reply_entry = outbound_reply()
    check("refused delete: the delete's outbound reply is logged", reply_entry is not None,
          [e["command"] for e in since.after() if e["dir"] == "out"])
    if reply_entry is None:
        return
    refresh_since = sim.Mark(P1T6, reply_entry)

    def refreshed():
        for r in sent(refresh_since, "files.list"):
            if r.get("root") != "gcodes":
                continue
            reply = sim.answer(r) or {}
            if reply.get("result") == 0 and sorted(e.get("name") for e in reply.get("entries", [])) == FILES:
                return r
        return None

    wait_check(t, "refused delete: a subsequent files.list for gcodes is answered 0 with the three entries",
               refreshed, seen=lambda: [dict(r) for r in sent(refresh_since, "files.list")])
    t.equal("refused delete: /files?root=gcodes still lists the three files and verify_job.gcode", gcodes(),
            sorted(FILES + ["verify_job.gcode"]))
    wait_check(t, "refused delete: the Model view's cards are the three files",
               lambda: sorted(names(orca)) == FILES, seen=lambda: rows(orca))


def delete(orca):
    since = mark(P1T6)
    card(orca, B, "Delete")
    message = answer_dialog(orca, "Delete file", "Yes")
    t.equal("delete: the question", message, f"Do you want to delete the file '{B}' from printer?")
    one_request("delete", since, "files.delete", {"root": "gcodes", "path": B})
    wait_check(t, f"delete: /files?root=gcodes no longer lists {B}", lambda: B not in gcodes(), seen=gcodes)
    wait_check(t, f"delete: the tab's cards are {A} and {C}", lambda: sorted(names(orca)) == sorted([A, C]),
               seen=lambda: rows(orca))


def folders(orca):
    since = mark(P1T6)
    orca.call("widget_click", target={"label": "New folder", "class": "Button"})
    check("folders: New folder opens its dialog", path_dialog(orca, "New folder", "opcp_dir"), dialogs(orca))
    one_request("folders: mkdir", since, "files.mkdir", {"root": "gcodes", "path": "opcp_dir"})
    wait_check(t, "folders: the folder's card, noted a folder", lambda: ("opcp_dir", "folder, actions: Open | Delete folder")
               in rows(orca), seen=lambda: rows(orca))

    since = mark(P1T6)
    card(orca, A, "Move")
    check("folders: Move opens its dialog", path_dialog(orca, "Move file", "opcp_dir/" + A), dialogs(orca))
    one_request("folders: move in", since, "files.move", {"root": "gcodes", "path": A, "to": "opcp_dir/" + A})
    wait_check(t, "folders: /files lists opcp_dir as a folder holding the file",
               lambda: {(f["path"], f["is_dir"]) for f in files(P1T6, "gcodes")} >=
               {("opcp_dir", True), ("opcp_dir/" + A, False)}, seen=lambda: files(P1T6, "gcodes"))

    since = mark(P1T6)
    card(orca, "opcp_dir", "Open")
    request = one_request("folders: opened", since, "files.list", {"root": "gcodes", "path": "opcp_dir"})
    entries = (sim.answer(request) or {}).get("entries", []) if request else []
    t.equal("folders: opened, the answer's entries", [e.get("path") for e in entries], ["opcp_dir/" + A])
    wait_check(t, "folders: opened, the tab's one card is the file and its path bar reads /opcp_dir",
               lambda: names(orca) == [A] and any('label "/opcp_dir"' in line for line in main_lines(orca, "/opcp_dir")),
               seen=lambda: rows(orca))

    event(P1T6, "refuse_next", command="print.project_file", result="-19", reason=REFUSAL)
    since = mark(P1T6)
    card(orca, A, "Print")
    plates_read("folders: print from the folder", since, "opcp_dir/" + A, [2])
    answer_dialog(orca, "Print file", "Yes")
    one_request("folders: the start names the project by its path", since, "print.project_file",
                {"param": "Metadata/plate_2.gcode", "file": "opcp_dir/" + A}, {"result": -19, "reason": REFUSAL})
    told(t, orca, f"folders: the app tells \"{NOT_STARTED}\"", NOT_STARTED)

    since = mark(P1T6)
    card(orca, A, "Move")
    check("folders: Move opens its dialog again", path_dialog(orca, "Move file", A), dialogs(orca))
    one_request("folders: moved back", since, "files.move", {"root": "gcodes", "path": "opcp_dir/" + A, "to": A})
    orca.call("widget_click", target={"label": "Up", "class": "Button"})
    wait_check(t, "folders: Up shows the top level, the folder and the two files",
               lambda: sorted(names(orca)) == sorted(["opcp_dir", A, C]), seen=lambda: rows(orca))
    since = mark(P1T6)
    card(orca, "opcp_dir", "Delete folder")
    message = answer_dialog(orca, "Delete folder", "Yes")
    t.equal("folders: the delete question", message,
            "Do you want to delete the folder 'opcp_dir' from the printer? Only an empty folder can be deleted.")
    one_request("folders: rmdir", since, "files.rmdir", {"root": "gcodes", "path": "opcp_dir"})
    wait_check(t, "folders: /files lists the two files and verify_job.gcode and no folder",
               lambda: sorted((f["path"], f["is_dir"]) for f in files(P1T6, "gcodes")) ==
               sorted([(A, False), (C, False), ("verify_job.gcode", False)]), seen=lambda: files(P1T6, "gcodes"))


def timelapse_delete(orca):
    name = place.get("video")
    check("timelapse delete: the video is known", name is not None)
    if not name:
        return
    view(orca, "Timelapse")
    wait_check(t, "timelapse delete: the video's card", lambda: names(orca) == [name], seen=lambda: rows(orca))
    since = mark(P1T6)
    card(orca, name, "Delete")
    answer_dialog(orca, "Delete file", "Yes")
    one_request("timelapse delete", since, "files.delete", {"root": "timelapse", "path": name})
    wait_check(t, "timelapse delete: /files?root=timelapse is empty", lambda: files(P1T6, "timelapse") == [],
               seen=lambda: files(P1T6, "timelapse"))
    wait_check(t, "timelapse delete: so is the view", lambda: names(orca) == [], seen=lambda: rows(orca))


def body(orca, datadir):
    checks.start(orca)
    folder = os.path.join(os.path.dirname(datadir), "downloads")
    os.makedirs(folder, exist_ok=True)
    place["folder"] = folder
    checks.run(orca, "preferences_set", values={"download_path": folder})
    if not before(t, [P1T6], files=True):
        return
    if not connect(t, orca, P1T6):
        return
    # A cube on plate 0 and another on plate 1, both sliced.
    checks.run(orca, "project_import", paths=[CUBE])
    checks.run(orca, "plate_add")
    checks.run(orca, "project_import", paths=[CUBE])
    checks.run(orca, "object_transform", object=1, plate=1)
    # One plate at a time: after Slice all the preview shows every plate, which offers no one-plate send.
    seconds = checks.run(orca, "plate_slice", plates=0)["plates"][0].get("time_s", 0)
    checks.run(orca, "plate_slice", plates=1)
    project = os.path.dirname(datadir)
    store(orca, project, "opcp_files_a", 1, A)
    store(orca, project, "opcp_files_b", "all", B)
    plain = os.path.join(project, "opcp_files_c.gcode")
    checks.run(orca, "project_export", format="gcode", plates=0, path=plain, overwrite=True)
    with open(plain, "rb") as f:
        t.equal(f"stored: {C} through the file API", upload(P1T6, C, f.read()), 201)
    # The time scale that makes the print from storage last about two minutes.
    event(P1T6, "speed", value=str(max(1, seconds // 120)))
    for name, step in (("The deployed state", lambda: check_deployed(t, orca, P1T6)),
                       ("Model view", lambda: model_view(orca)),
                       ("Pages", lambda: pages(orca)),
                       ("Print from storage", lambda: print_from_storage(orca)),
                       ("Stage text", lambda: stage_text(orca)),
                       ("Plate picker", lambda: plate_picker(orca)),
                       ("Plain G-code", lambda: plain_gcode(orca)),
                       ("Unreadable plates", lambda: unreadable_plates(orca)),
                       ("No plate", lambda: no_plate(orca, project)),
                       ("Timelapse view", lambda: timelapse(orca)),
                       ("Download from the Model view", lambda: model_download(orca)),
                       ("Refused delete with a D notice", lambda: refused_delete(orca)),
                       ("Delete", lambda: delete(orca)),
                       ("Folders", lambda: folders(orca)),
                       ("Timelapse delete", lambda: timelapse_delete(orca))):
        t.scenario(name, step)
        close_dialogs(orca)
        for w in other_windows(orca):
            orca.call("keyboard_press", target={"ref": w["ref"]}, keys="Escape")


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
