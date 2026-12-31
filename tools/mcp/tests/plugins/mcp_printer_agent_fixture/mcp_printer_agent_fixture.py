# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "MCP Printer Agent Fixture"
# description = "Fake LAN printer agent for test_printer_job_error.py."
# author = "OrcaSlicer contributors"
# version = "1.0.0"
# ///
"""The fake printer agent tools/mcp/test_printer_job_error.py drives.

It declares no permissions and opens no socket. Its local transport reports the configured machine
connected, answers the app's version request, and emits a full status push. Its LAN pre-flight
check succeeds, then start_local_print reports PrintingStageERROR with code -7033 and marker
fixture-worker-error from the PrintJob worker and returns -7033. The same capability records the
real PrintJobFinished lifecycle event in its storage folder as calls.jsonl.
"""
import json
import os
import threading

import orca

AGENT_ID = "mcp-job-error-agent"
DEVICE_ID = "MCPFIXTURE01"
DEVICE_NAME = "MCP Test LAN Printer"
PRINTER_TYPE = "BL-P001"
ERROR_CODE = -7033
MARKER = "fixture-worker-error"
LOG_NAME = "calls.jsonl"

_LOG_LOCK = threading.Lock()


class FixturePrinterAgent(orca.printer_agent.PrinterAgentBase):
    _on_ssdp_msg_fn = None
    _on_printer_connected_fn = None
    _on_subscribe_failure_fn = None
    _on_message_fn = None
    _on_user_message_fn = None
    _on_local_connect_fn = None
    _on_local_message_fn = None
    _queue_on_main_fn = None
    _server_callback_fn = None
    _user_selected_machine = ""

    def get_name(self):
        return "MCP printer agent fixture"

    def get_agent_info(self):
        return orca.printer_agent.AgentInfo(
            AGENT_ID,
            "MCP Job Error Agent",
            "1.0.0",
            "Fake printer agent for test_printer_job_error.",
        )

    def _log(self, entry):
        record = {"main_thread": threading.get_ident() == threading.main_thread().ident}
        record.update(entry)
        path = os.path.join(orca.host.plugin.storage(), LOG_NAME)
        line = json.dumps(record, sort_keys=True) + "\n"
        with _LOG_LOCK:
            with open(path, "a", encoding="utf-8") as f:
                f.write(line)

    def _unexpected(self, method, **fields):
        self._log(dict({"event": "unexpected_call", "method": method}, **fields))
        return -1

    def connect_printer(self, params):
        self._log({
            "event": "connect",
            "dev_id": params.dev_id,
            "host": params.host,
            "port": params.port,
            "has_password": bool(params.password),
        })
        callback = self._on_local_connect_fn
        if callback is not None:
            callback(0, params.dev_id, "connected")
        return 0

    def disconnect_printer(self):
        self._log({"event": "disconnect", "dev_id": self._user_selected_machine})
        return 0

    def send_message(self, dev_id, json_str, qos, flag):
        return self._unexpected("send_message", dev_id=dev_id)

    def send_message_to_printer(self, dev_id, json_str, qos, flag):
        try:
            message = json.loads(json_str)
        except (TypeError, ValueError):
            return self._unexpected("send_message_to_printer", dev_id=dev_id, payload=json_str)
        callback = self._on_local_message_fn
        if isinstance(message.get("pushing"), dict) and message["pushing"].get("command") == "pushall":
            self._log({"event": "send_message_to_printer", "dev_id": dev_id, "command": "pushall"})
            self._log({
                "event": "push_status",
                "dev_id": dev_id,
                "msg": 0,
                "printer_type": PRINTER_TYPE,
                "device_type": 1,
                "gcode_state": "IDLE",
                "sdcard": True,
            })
            if callback is not None:
                callback(dev_id, json.dumps({
                    "print": {
                        "command": "push_status",
                        "msg": 0,
                        "printer_type": PRINTER_TYPE,
                        "gcode_state": "IDLE",
                        "sdcard": True,
                        "device": {"type": 1},
                        "vir_slot": [{"id": "255"}],
                    }
                }))
            return 0
        if isinstance(message.get("info"), dict) and message["info"].get("command") == "get_version":
            self._log({"event": "send_message_to_printer", "dev_id": dev_id, "command": "get_version"})
            modules = [{"name": "ota", "sw_ver": "01.00.00.00"}]
            self._log({"event": "get_version_response", "dev_id": dev_id, "module": modules})
            if callback is not None:
                callback(dev_id, json.dumps({"info": {"command": "get_version", "module": modules}}))
            return 0
        return self._unexpected("send_message_to_printer", dev_id=dev_id, payload=json_str)

    def start_discovery(self, start, sending):
        self._log({"event": "start_discovery", "start": start, "sending": sending})
        return True

    def bind_detect(self, dev_ip, sec_link, detect):
        return self._unexpected("bind_detect", dev_ip=dev_ip)

    def get_user_selected_machine(self):
        return self._user_selected_machine

    def set_user_selected_machine(self, dev_id):
        self._user_selected_machine = dev_id
        return 0

    def start_send_gcode_to_sdcard(self, params, update_fn, cancel_fn, wait_fn):
        if params.project_name == "verify_job":
            self._log({
                "event": "start_send_gcode_to_sdcard",
                "dev_id": params.dev_id,
                "project_name": params.project_name,
                "result": 0,
            })
            return 0
        return self._unexpected("start_send_gcode_to_sdcard", dev_id=params.dev_id, project_name=params.project_name)

    def start_local_print(self, params, update_fn, cancel_fn):
        if update_fn is not None:
            update_fn(7, ERROR_CODE, MARKER)
        self._log({
            "event": "start_local_print",
            "dev_id": params.dev_id,
            "project_name": params.project_name,
            "stage": 7,
            "stage_name": "PrintingStageERROR",
            "code": ERROR_CODE,
            "marker": MARKER,
            "result": ERROR_CODE,
        })
        return ERROR_CODE

    def start_print(self, params, update_fn, cancel_fn, wait_fn):
        return self._unexpected("start_print", dev_id=params.dev_id, project_name=params.project_name)

    def start_local_print_with_record(self, params, update_fn, cancel_fn, wait_fn):
        return self._unexpected("start_local_print_with_record", dev_id=params.dev_id, project_name=params.project_name)

    def start_sdcard_print(self, params, update_fn, cancel_fn):
        return self._unexpected("start_sdcard_print", dev_id=params.dev_id, project_name=params.project_name)

    def set_server_callback(self, fn):
        self._server_callback_fn = fn
        return 0

    def set_on_ssdp_msg_fn(self, fn):
        self._on_ssdp_msg_fn = fn
        return 0

    def set_on_printer_connected_fn(self, fn):
        self._on_printer_connected_fn = fn
        return 0

    def set_on_subscribe_failure_fn(self, fn):
        self._on_subscribe_failure_fn = fn
        return 0

    def set_on_message_fn(self, fn):
        self._on_message_fn = fn
        return 0

    def set_on_user_message_fn(self, fn):
        self._on_user_message_fn = fn
        return 0

    def set_on_local_connect_fn(self, fn):
        self._on_local_connect_fn = fn
        return 0

    def set_on_local_message_fn(self, fn):
        self._on_local_message_fn = fn
        return 0

    def set_queue_on_main_fn(self, fn):
        self._queue_on_main_fn = fn
        return 0

    def ping_bind(self, ping_code):
        return self._unexpected("ping_bind")

    def bind(self, dev_ip, dev_id, dev_model, sec_link, timezone, improved, update_fn):
        return self._unexpected("bind", dev_id=dev_id, dev_ip=dev_ip)

    def unbind(self, dev_id):
        return self._unexpected("unbind", dev_id=dev_id)

    def on_lifecycle_event(self, event, ctx):
        if event != orca.LifecycleEvent.PrintJobFinished:
            return
        if ctx.code == orca.LifecycleEvtCode.Error:
            code = "Error"
        elif ctx.code == orca.LifecycleEvtCode.Warn:
            code = "Warn"
        else:
            code = "Ok"
        self._log({
            "event": "lifecycle",
            "event_name": "PrintJobFinished",
            "device_id": ctx.device_id,
            "source": ctx.source,
            "code": code,
            "msg": ctx.msg,
            "name": ctx.name,
            "job_id": ctx.job_id,
        })


@orca.plugin
class FixturePackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(FixturePrinterAgent)
