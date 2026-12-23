#!/usr/bin/env python3
"""Checks ordinary print-job error delivery through the real Send print job dialog and PrintJob worker.
Its design is the test_printer_job_error entry of tools/mcp/test-entries/windows_web.md.

Launches its own private OrcaSlicer on an isolated data folder seeded with the Bambu Lab X1 Carbon 0.4
nozzle, the side-loaded permission-free fake printer-agent plugin mcp_printer_agent_fixture, and a fake
LAN machine of that agent. No real printer or network is used. The fake agent supplies version and full
status, accepts the verify_job pre-flight, then its real start_local_print reports PrintingStageERROR
with code -7033 and marker fixture-worker-error and returns -7033. The test checks the real PrintJob
failure lifecycle event in the plugin's log, clicks Check the reason in the dialog, checks the displayed
code and marker, closes the dialog separately and awaits the blocked print_start job.
Run it as python tools/mcp/test_printer_job_error.py [--bin PATH] [--datadir PATH].
`--selfcheck-safety` runs focused negative guard checks in private temporary folders and starts no app.
"""
import json
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from checks import BAMBU_PLA, X1C, X1C_STD, Checks, dialogs, launched, read_conf, run, until, wait  # noqa: E402
from orca_mcp import (McpError, default_datadir, find_binary, seed_datadir, vendor_printer,  # noqa: E402
                      write_conf)

TOKEN = "printer-job-error-test-token"
PLUGIN_KEY = "mcp_printer_agent_fixture"
PLUGIN_NAME = "MCP Printer Agent Fixture"
CAPABILITY = "MCP printer agent fixture"
FIXTURE = os.path.join(HERE, "tests", "plugins", PLUGIN_KEY, PLUGIN_KEY + ".py")
CUBE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tests", "data", "20mm_cube.obj")
AGENT_ID = "mcp-job-error-agent"
DEVICE_ID = "MCPFIXTURE01"
DEVICE_NAME = "MCP Test LAN Printer"
DEVICE_IP = "192.0.2.1"
ACCESS_CODE = "fixture-access-code"
PRINTER_TYPE = "BL-P001"
ERROR_CODE = -7033
MARKER = "fixture-worker-error"
LOG_NAME = "calls.jsonl"
DIALOG = "Send print job"
PERMISSION_PROMPTS = ("Plugin permissions", "Plugin permission request")
EXPECTED_EVENTS = {
    "connect", "disconnect", "start_discovery", "send_message_to_printer",
    "get_version_response", "push_status", "start_send_gcode_to_sdcard",
    "start_local_print", "lifecycle",
}

t = Checks()
check = t.check
_active_checks = t


class GuardFailure(RuntimeError):
    pass


def require(name, ok, detail=""):
    _active_checks.check(name, ok, detail)
    if not ok:
        raise GuardFailure(name)


def canonical(path):
    return os.path.normcase(os.path.realpath(os.path.abspath(path)))


def same_path(a, b):
    return canonical(a) == canonical(b)


def path_overlaps(a, b):
    a, b = canonical(a), canonical(b)
    try:
        common = os.path.commonpath([a, b])
    except ValueError:
        return False
    return common in (a, b)


def portable_data_dir(exe):
    """The portable data_dir beside `exe`, whether or not it exists, as orca_mcp.default_datadir() locates it."""
    if sys.platform in ("win32", "darwin"):
        exe = os.path.abspath(exe)
    else:
        exe = os.path.realpath(exe)
    folder = os.path.dirname(exe)
    if sys.platform == "darwin":  # <folder>/OrcaSlicer.app/Contents/MacOS/<exe>
        for _ in range(3):
            folder = os.path.dirname(folder)
    return os.path.join(folder, "data_dir")


def resolve_binary(explicit, finder=find_binary):
    """The actual executable to launch, whether `--bin` is explicit or auto-discovered; fails closed."""
    try:
        path = finder(explicit)
    except SystemExit as e:
        raise GuardFailure(f"the OrcaSlicer binary could not be resolved: {e}")
    if not path or not os.path.isfile(path):
        raise GuardFailure(f"the OrcaSlicer binary could not be resolved: {path!r}")
    if sys.platform in ("win32", "darwin"):
        return os.path.abspath(path)
    return os.path.realpath(path)


def default_user_folders(binary_path=None):
    folders = [default_datadir()]
    if binary_path:
        folders.extend([default_datadir(binary_path), portable_data_dir(binary_path)])
    return {canonical(p) for p in folders if p}


def prepare_private_datadir(supplied, binary_path=None):
    """Returns a new private data folder, refusing user or existing nonempty supplied folders before any write."""
    protected = default_user_folders(binary_path)
    if supplied is None:
        path = tempfile.mkdtemp(prefix="pje-")
        if any(path_overlaps(path, user) for user in protected):
            raise GuardFailure(f"private folder {path!r} overlaps the default user data folder")
        return path
    path = os.path.abspath(supplied)
    if any(path_overlaps(path, user) for user in protected):
        raise GuardFailure(f"--datadir {path!r} overlaps the default user data folder")
    if os.path.lexists(path):
        if os.path.islink(path) or not os.path.isdir(path):
            raise GuardFailure(f"--datadir {path!r} is not a directory")
        if os.listdir(path):
            raise GuardFailure(f"--datadir {path!r} is not empty")
        return path
    try:
        os.mkdir(path, 0o700)
    except FileExistsError:
        raise GuardFailure(f"--datadir {path!r} appeared while creating it")
    except OSError as e:
        raise GuardFailure(f"--datadir {path!r} could not be created: {e}")
    return path


def read_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def log_entries(path):
    entries = []
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                try:
                    entry = json.loads(line)
                except ValueError:
                    continue
                if isinstance(entry, dict):
                    entries.append(entry)
    except OSError:
        pass
    return entries


def side_load(datadir):
    dest = os.path.join(datadir, "orca_plugins", PLUGIN_KEY)
    os.makedirs(dest, exist_ok=True)
    shutil.copy(FIXTURE, dest)
    with open(os.path.join(dest, ".install_state.json"), "w", encoding="utf-8") as f:
        json.dump({
            "installed_from": "local",
            "installed_version": "1.0.0",
            "plugin_name": PLUGIN_NAME,
            "enabled": True,
            "capabilities": [{CAPABILITY: True}],
        }, f, indent=2)
    return os.path.join(datadir, "orca_plugins", "plugin_data", PLUGIN_KEY, LOG_NAME)


def prepare_folder(datadir):
    seed_datadir(datadir, vendor_printer("BBL", "Bambu Lab X1 Carbon", "0.4", BAMBU_PLA))
    conf = os.path.join(datadir, "OrcaSlicer.conf")
    data = read_json(conf)
    data.setdefault("app", {})["use_printer_agents"] = True
    data.setdefault("local_machines", {})[DEVICE_ID] = {
        "dev_name": DEVICE_NAME,
        "dev_ip": DEVICE_IP,
        "printer_type": PRINTER_TYPE,
        "printer_agent_id": AGENT_ID,
        "access_code": ACCESS_CODE,
    }
    write_conf(conf, data)


def becomes(fn, what, timeout_s=30):
    try:
        until(fn, what, timeout_s, interval_s=0.2)
        return True
    except TimeoutError as e:
        print(e, flush=True)
        return False


def widget_lines(orca):
    try:
        _, texts = orca.call_with_text("widget_list", target="dialog", max_nodes=2000)
    except McpError:
        return []
    return "\n".join(texts).splitlines()


def labels_of(lines):
    out = []
    for line in lines:
        m = re.search(r'\] label "([^"]*)"', line)
        if m:
            out.append(m.group(1))
    return out


def send_enabled(lines):
    for line in lines:
        if re.search(r'\] (?:button|control) "Send"', line):
            return "[disabled]" not in line
    return False


def check_isolated_folder(orca, datadir):
    config_folder = orca.call("app_state").get("config_folder") or ""
    require("the app runs in the test's isolated folder", same_path(config_folder, datadir),
            (config_folder, datadir))
    return config_folder


def require_pre_send_state(orca, datadir, log_path, wait_s=30):
    state_path = os.path.join(datadir, "orca_plugins", PLUGIN_KEY, ".install_state.json")
    state = read_json(state_path)
    permissions = state.get("permissions", {}) if isinstance(state, dict) else None
    require("the fixture's .install_state.json grants no permissions",
            isinstance(permissions, dict) and not any(permissions.values()), state)

    row = next((r for r in orca.call("plugin_list").get("plugins", []) if r.get("key") == PLUGIN_KEY), None)
    require("plugin_list lists the fixture enabled and activated",
            row is not None and row.get("enabled") is True and row.get("status") == "Activated", row)

    shown_dialogs = orca.call("app_state").get("dialogs", [])
    require("no plugin permission prompt is open",
            not any(d.get("title") in PERMISSION_PROMPTS for d in shown_dialogs), shown_dialogs)

    prefs = orca.call("preferences_get", keys=["use_printer_agents"]).get("items", [])
    require("use_printer_agents is on",
            len(prefs) == 1 and prefs[0].get("key") == "use_printer_agents" and prefs[0].get("value") is True,
            prefs)

    selected = orca.call("app_state").get("presets") or {}
    require("the selected preset is the X1 Carbon preset, process and filament",
            selected.get("printer") == X1C and selected.get("process") == X1C_STD
            and selected.get("filaments") == [BAMBU_PLA], selected)

    try:
        conf = read_conf(datadir)
    except (OSError, ValueError):
        conf = {}
    machines = conf.get("local_machines") if isinstance(conf, dict) else None
    machine = machines.get(DEVICE_ID) if isinstance(machines, dict) else None
    require("the isolated config holds the fake LAN machine record",
            isinstance(machine, dict) and machine.get("dev_name") == DEVICE_NAME
            and machine.get("dev_ip") == DEVICE_IP and machine.get("printer_type") == PRINTER_TYPE
            and machine.get("printer_agent_id") == AGENT_ID and bool(machine.get("access_code")), machine)

    orca.call("settings_set", type="printer",
              values={"print_host": DEVICE_IP, "printhost_apikey": ACCESS_CODE})
    orca.call("settings_set", type="printer", values={"printer_agent": AGENT_ID})
    items = orca.call("settings_get", type="printer", keys=["printer_agent"], include_meta=False).get("items", [])
    item = next((i for i in items if i.get("key") == "printer_agent"), None)
    require("settings_get reads printer_agent mcp-job-error-agent",
            item is not None and item.get("value") == AGENT_ID, item)

    def ready_records():
        entries = log_entries(log_path)
        connected = any(e.get("event") == "connect" and e.get("dev_id") == DEVICE_ID
                        and e.get("host") == DEVICE_IP for e in entries)
        version = any(e.get("event") == "get_version_response"
                      and e.get("module") == [{"name": "ota", "sw_ver": "01.00.00.00"}] for e in entries)
        status = any(e.get("event") == "push_status" and e.get("msg") == 0
                     and e.get("printer_type") == PRINTER_TYPE and e.get("device_type") == 1
                     and e.get("gcode_state") == "IDLE" and e.get("sdcard") is True for e in entries)
        return connected and version and status

    becomes(ready_records, "the fake transport records connect, version and full status", wait_s)
    entries = log_entries(log_path)
    require("the fake transport records connect",
            any(e.get("event") == "connect" and e.get("dev_id") == DEVICE_ID
                and e.get("host") == DEVICE_IP for e in entries), entries)
    require("the fake transport records the get_version response",
            any(e.get("event") == "get_version_response"
                and e.get("module") == [{"name": "ota", "sw_ver": "01.00.00.00"}] for e in entries), entries)
    require("the fake transport records the full push_status",
            any(e.get("event") == "push_status" and e.get("msg") == 0
                and e.get("printer_type") == PRINTER_TYPE and e.get("device_type") == 1
                and e.get("gcode_state") == "IDLE" and e.get("sdcard") is True for e in entries), entries)

    expected_status = {
        "connected": True,
        "name": DEVICE_NAME,
        "model": "Bambu Lab X1 Carbon",
        "printer_type": PRINTER_TYPE,
        "online": True,
        "state": "IDLE",
        "error_code": 0,
    }

    def status_ready():
        status = orca.call("printer_status")
        return status if {k: status.get(k) for k in expected_status} == expected_status else None

    becomes(status_ready, "printer_status reads the connected fake LAN machine", wait_s)
    status = orca.call("printer_status")
    require("printer_status reads the connected fake LAN machine",
            {k: status.get(k) for k in expected_status} == expected_status, status)


def run_test(orca, datadir, log_path, wait_s=30):
    check_isolated_folder(orca, datadir)
    require_pre_send_state(orca, datadir, log_path, wait_s)

    run(orca, "project_import", paths=[CUBE])
    slice_reply = run(orca, "plate_slice", plates=0)
    plate = next((p for p in slice_reply.get("plates", []) if p.get("index") == 0), {})
    require("plate_slice on plate 0 reports outcome ok", plate.get("outcome") == "ok", slice_reply)
    listing = orca.call("plate_list", limit=500).get("items", [])
    require("plate_list reads one cube on current plate 0, sliced",
            len(listing) == 1 and listing[0].get("index") == 0 and listing[0].get("current") is True
            and listing[0].get("objects") == 1 and listing[0].get("sliced") is True, listing)

    opened = orca.call("print_start", plates=0)
    require("print_start opens the Send print job dialog",
            opened.get("status") == "blocked_by_dialog" and bool(opened.get("job")), opened)
    becomes(lambda: any(d.get("title") == DIALOG for d in dialogs(orca)), "the Send print job dialog is listed")
    require("app_state.dialogs lists Send print job",
            any(d.get("title") == DIALOG for d in dialogs(orca)), dialogs(orca))

    enabled = becomes(lambda: send_enabled(widget_lines(orca)), "the Send print job dialog's Send control is enabled")
    require("the Send print job dialog's Send control is enabled", enabled, widget_lines(orca))

    orca.call("widget_click", target={"label": "Send", "within": DIALOG})

    def worker_records():
        rows = log_entries(log_path)
        pre = [e for e in rows if e.get("event") == "start_send_gcode_to_sdcard"]
        local = [e for e in rows if e.get("event") == "start_local_print"]
        life = [e for e in rows if e.get("event") == "lifecycle" and e.get("event_name") == "PrintJobFinished"]
        return pre, local, life

    becomes(lambda: all(worker_records()), "the fake agent records precheck, start_local_print and PrintJobFinished")
    pre, local, life = worker_records()
    check("the fake agent's log shows verify_job accepted with 0",
          any(e.get("project_name") == "verify_job" and e.get("result") == 0 for e in pre), pre)
    check("start_local_print ran on the worker and reported PrintingStageERROR -7033 fixture-worker-error, returning -7033",
          len(local) == 1 and local[0].get("main_thread") is False and local[0].get("stage") == 7
          and local[0].get("stage_name") == "PrintingStageERROR" and local[0].get("code") == ERROR_CODE
          and local[0].get("marker") == MARKER and local[0].get("result") == ERROR_CODE, local)
    check("the capability recorded PrintJobFinished with device_id, source print_job, Error and failed",
          len(life) == 1 and life[0].get("device_id") == DEVICE_ID
          and life[0].get("source") == "print_job" and life[0].get("code") == "Error"
          and life[0].get("msg") == "failed", life)

    becomes(lambda: "Check the reason" in "\n".join(widget_lines(orca)), "the Check the reason control is listed")
    before_lines = widget_lines(orca)
    before_text = "\n".join(before_lines)
    check("before the click the dialog lists Check the reason and no error code or marker",
          "Check the reason" in before_text and str(ERROR_CODE) not in before_text and MARKER not in before_text,
          before_text)
    notifications = orca.call("app_state").get("notifications", [])
    check("before the click there is no Send complete page or success notice",
          "Send complete" not in before_text and "successfully sent" not in before_text.lower()
          and not any("successfully sent" in json.dumps(n).lower() or "send complete" in json.dumps(n).lower()
                      for n in notifications),
          (before_text, notifications))

    orca.call("widget_click", target={"label": "Check the reason", "within": DIALOG})
    becomes(lambda: {"Error code", "Extra info", str(ERROR_CODE), MARKER} <= set(labels_of(widget_lines(orca))),
            "the error panel lists the exact code and marker")
    after_lines = widget_lines(orca)
    after_labels = labels_of(after_lines)
    check("the error panel lists the Error code and Extra info rows",
          "Error code" in after_labels and "Extra info" in after_labels, after_labels)
    check("the error panel displays the exact code -7033", str(ERROR_CODE) in after_labels, after_labels)
    check("the error panel displays the exact marker fixture-worker-error", MARKER in after_labels, after_labels)

    orca.call("dialog_answer", button="close", dialog={"title": DIALOG})
    becomes(lambda: not any(d.get("title") == DIALOG for d in dialogs(orca)), "the Send print job dialog closes")
    check("app_state.dialogs is empty after the separate close", dialogs(orca) == [], dialogs(orca))
    try:
        job_result = wait(orca, "job", 30, job=opened["job"])
        ended = isinstance(job_result, dict) and job_result.get("status") not in ("running", "blocked_by_dialog")
        check("the blocked print_start job ends without error", ended, job_result)
    except (TimeoutError, McpError) as e:
        check("the blocked print_start job ends without error", False, str(e))

    entries = log_entries(log_path)
    unexpected = [e for e in entries if e.get("event") not in EXPECTED_EVENTS]
    check("the fake transport log records only expected local calls", unexpected == [], unexpected[:5])
    commands = [e.get("command") for e in entries if e.get("event") == "send_message_to_printer"]
    check("the fake transport handled only get_version and pushall",
          set(commands) <= {"get_version", "pushall"}, commands)


def write_guard_fixture(datadir):
    plugin_dir = os.path.join(datadir, "orca_plugins", PLUGIN_KEY)
    os.makedirs(plugin_dir, exist_ok=True)
    with open(os.path.join(plugin_dir, ".install_state.json"), "w", encoding="utf-8") as f:
        json.dump({"permissions": {}}, f)
    write_conf(os.path.join(datadir, "OrcaSlicer.conf"), {
        "local_machines": {
            DEVICE_ID: {
                "dev_name": DEVICE_NAME,
                "dev_ip": DEVICE_IP,
                "printer_type": PRINTER_TYPE,
                "printer_agent_id": AGENT_ID,
                "access_code": ACCESS_CODE,
            }
        }
    })
    log_path = os.path.join(datadir, "orca_plugins", "plugin_data", PLUGIN_KEY, LOG_NAME)
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    entries = [
        {"event": "connect", "dev_id": DEVICE_ID, "host": DEVICE_IP},
        {"event": "get_version_response", "module": [{"name": "ota", "sw_ver": "01.00.00.00"}]},
        {"event": "push_status", "msg": 0, "printer_type": PRINTER_TYPE, "device_type": 1,
         "gcode_state": "IDLE", "sdcard": True},
    ]
    with open(log_path, "w", encoding="utf-8") as f:
        for entry in entries:
            f.write(json.dumps(entry) + "\n")
    return log_path


class MockOrca:
    def __init__(self, datadir, config_folder=None, plugin_enabled=True, printer_status=None):
        self.datadir = datadir
        self.config_folder = config_folder if config_folder is not None else datadir
        self.plugin_enabled = plugin_enabled
        self.printer_status = printer_status or {
            "connected": True, "name": DEVICE_NAME, "model": "Bambu Lab X1 Carbon",
            "printer_type": PRINTER_TYPE, "online": True, "state": "IDLE", "error_code": 0,
        }
        self.calls = []

    def call(self, tool, **args):
        self.calls.append((tool, args))
        if tool == "app_state":
            return {
                "config_folder": self.config_folder,
                "dialogs": [],
                "presets": {"printer": X1C, "process": X1C_STD, "filaments": [BAMBU_PLA]},
                "notifications": [],
            }
        if tool == "plugin_list":
            return {"plugins": [{"key": PLUGIN_KEY, "enabled": self.plugin_enabled,
                                 "status": "Activated" if self.plugin_enabled else "Inactive"}]}
        if tool == "preferences_get":
            return {"items": [{"key": "use_printer_agents", "value": True}]}
        if tool == "settings_set":
            return {"applied": dict(args.get("values") or {})}
        if tool == "settings_get":
            return {"items": [{"key": "printer_agent", "value": AGENT_ID}]}
        if tool == "printer_status":
            return self.printer_status
        raise AssertionError(f"unexpected call before Send guard: {tool}")


def safety_selfcheck():
    class Probe:
        def check(self, name, ok, detail=""):
            return ok

    def expect_abort(fn):
        global _active_checks
        saved = _active_checks
        _active_checks = Probe()
        aborted = False
        try:
            fn()
        except GuardFailure:
            aborted = True
        finally:
            _active_checks = saved
        return aborted

    root = tempfile.mkdtemp(prefix="pje-safety-")
    try:
        supplied = os.path.join(root, "sentinel")
        os.mkdir(supplied)
        sentinel = os.path.join(supplied, "sentinel.txt")
        with open(sentinel, "w", encoding="utf-8") as f:
            f.write("do not touch\n")
        before_files = sorted(os.listdir(supplied))
        with open(sentinel, "rb") as f:
            before_data = f.read()
        refused = expect_abort(lambda: prepare_private_datadir(supplied))
        after_files = sorted(os.listdir(supplied))
        with open(sentinel, "rb") as f:
            after_data = f.read()
        check("safety: a nonempty supplied --datadir is refused without changing it",
              refused and after_files == before_files and after_data == before_data
              and not os.path.exists(os.path.join(supplied, "orca_plugins"))
              and not os.path.exists(os.path.join(supplied, "OrcaSlicer.conf")),
              (refused, before_files, after_files))

        def fake_executable(name):
            folder = os.path.join(root, name)
            os.makedirs(folder)
            marker = os.path.join(folder, "launched")
            if sys.platform == "darwin":
                exe = os.path.join(folder, "OrcaSlicer.app", "Contents", "MacOS", "OrcaSlicer")
                os.makedirs(os.path.dirname(exe), exist_ok=True)
            else:
                exe = os.path.join(folder, "orca-slicer")
            with open(exe, "w", encoding="utf-8") as f:
                f.write(f"#!/bin/sh\ntouch {marker}\n")
            os.chmod(exe, 0o700)
            return exe, marker, os.path.join(folder, "data_dir")

        default_exe, default_marker, default_portable = fake_executable("default-bin")
        resolved_default = resolve_binary(default_exe)
        fake_default = portable_data_dir(resolved_default)
        os.mkdir(fake_default)
        refused_default = expect_abort(lambda: prepare_private_datadir(fake_default, resolved_default))
        check("safety: a folder overlapping the default user data folder is refused",
              refused_default and same_path(fake_default, default_portable)
              and os.listdir(fake_default) == [] and not os.path.exists(default_marker),
              (resolved_default, fake_default, os.listdir(fake_default)))

        explicit_exe, explicit_marker, explicit_expected = fake_executable("explicit-bin")
        resolved_explicit = resolve_binary(explicit_exe)
        explicit_portable = portable_data_dir(resolved_explicit)
        explicit_nested = os.path.join(explicit_portable, "nested")
        refused_explicit = expect_abort(
            lambda: prepare_private_datadir(explicit_portable, resolved_explicit))
        refused_nested = expect_abort(
            lambda: prepare_private_datadir(explicit_nested, resolved_explicit))
        check("safety: a nonexistent portable folder or path inside it beside an explicit binary is refused and stays absent",
              same_path(explicit_portable, explicit_expected)
              and refused_explicit and refused_nested and not os.path.exists(explicit_portable)
              and not os.path.exists(explicit_nested) and not os.path.exists(explicit_marker),
              (resolved_explicit, explicit_portable, explicit_expected))

        auto_exe, auto_marker, auto_expected = fake_executable("auto-bin")
        resolved_auto = resolve_binary(None, finder=lambda explicit: auto_exe)
        auto_portable = portable_data_dir(resolved_auto)
        refused_auto = expect_abort(lambda: prepare_private_datadir(auto_portable, resolved_auto))
        check("safety: a nonexistent portable folder beside an auto-discovered binary is refused and stays absent",
              same_path(auto_portable, auto_expected)
              and refused_auto and not os.path.exists(auto_portable) and not os.path.exists(auto_marker),
              (resolved_auto, auto_portable, auto_expected))

        unresolved = expect_abort(lambda: resolve_binary(None, finder=lambda explicit: None))
        check("safety: an unresolvable binary fails closed", unresolved, "no GuardFailure")

        expected = os.path.join(root, "expected")
        os.mkdir(expected)
        mock = MockOrca(expected, config_folder=os.path.join(root, "other"))
        aborted = expect_abort(lambda: run_test(mock, expected, os.path.join(root, "unused.jsonl"), wait_s=0))
        check("safety: a config_folder mismatch aborts before preferences, printer settings or Send",
              aborted and mock.calls == [("app_state", {})], mock.calls)

        fixture = os.path.join(root, "fixture")
        os.mkdir(fixture)
        log_path = write_guard_fixture(fixture)
        mock = MockOrca(fixture, plugin_enabled=False)
        aborted = expect_abort(lambda: run_test(mock, fixture, log_path, wait_s=0))
        forbidden = ("settings_set", "settings_get", "project_import", "plate_slice",
                     "plate_list", "print_start", "widget_click")
        check("safety: a disabled plugin aborts setup before printer settings or Send",
              aborted and not any(c[0] in forbidden for c in mock.calls), mock.calls)

        bad_machine = os.path.join(root, "bad_machine")
        os.mkdir(bad_machine)
        bad_log = write_guard_fixture(bad_machine)
        conf_path = os.path.join(bad_machine, "OrcaSlicer.conf")
        conf = read_json(conf_path)
        conf["local_machines"][DEVICE_ID]["dev_ip"] = "192.0.2.99"
        write_conf(conf_path, conf)
        mock = MockOrca(bad_machine)
        aborted = expect_abort(lambda: run_test(mock, bad_machine, bad_log, wait_s=0))
        check("safety: a mismatched fake machine record aborts before settings or Send",
              aborted and not any(c[0] in forbidden for c in mock.calls), mock.calls)

        mock = MockOrca(fixture, printer_status={
            "connected": True, "name": "Other Printer", "model": "Bambu Lab X1 Carbon",
            "printer_type": PRINTER_TYPE, "online": True, "state": "IDLE", "error_code": 0,
        })
        aborted = expect_abort(lambda: run_test(mock, fixture, log_path, wait_s=0))
        forbidden = ("project_import", "plate_slice", "plate_list", "print_start", "widget_click")
        check("safety: mismatched printer identity aborts before print_start or Send",
              aborted and not any(c[0] in forbidden for c in mock.calls), mock.calls)
    finally:
        shutil.rmtree(root, ignore_errors=True)
    return t.exit_code()


def main():
    extra = sys.argv[1:]
    if "--selfcheck-safety" in extra:
        return safety_selfcheck()
    explicit_bin = extra[extra.index("--bin") + 1] if "--bin" in extra else None
    try:
        resolved_binary = resolve_binary(explicit_bin)
    except GuardFailure as e:
        print(f"FAIL the OrcaSlicer binary: {e}", flush=True)
        return 1
    binary = ["--bin", resolved_binary]
    given = "--datadir" in extra
    supplied = os.path.abspath(extra[extra.index("--datadir") + 1]) if given else None
    datadir = None
    try:
        try:
            datadir = prepare_private_datadir(supplied, resolved_binary)
        except GuardFailure as e:
            print(f"FAIL the test's private data folder: {e}", flush=True)
            return 1
        log_path = side_load(datadir)
        prepare_folder(datadir)
        with launched(datadir, binary, TOKEN) as orca:
            check("the app starts", orca is not None)
            if orca is not None:
                try:
                    run_test(orca, datadir, log_path)
                finally:
                    try:
                        if any(d.get("title") == DIALOG for d in dialogs(orca)):
                            orca.call("dialog_answer", button="close", dialog={"title": DIALOG})
                    except Exception:
                        pass
    finally:
        if datadir is not None and not given:
            shutil.rmtree(datadir, ignore_errors=True)

    return t.exit_code()


if __name__ == "__main__":
    sys.exit(main())
