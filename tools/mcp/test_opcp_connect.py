"""Checks finding and keeping an OPCP printer: SSDP discovery of both printers of the shared simulator, adding the 1T6
by address with a wrong access code and then the right one, the connection lost and regained by itself when the
printer goes offline and back, and the units following the manifest the printer pushes when a unit is unplugged,
plugged back and changes its lane count. Its design is the test_opcp_connect entry of
tools/mcp/test-entries/opcp_printers.md.

It starts its own app on a data folder of its own, with printer agents on, and drives the printers of the simulator at
ORCA_OPCP_SIM through its admin API, after checking that no one else uses them. It leaves the 1T6's unit 0 with 8
lanes, which the next OPCP test's reset takes back.
Run it as ORCA_OPCP_SIM=http://<simulator> python tools/mcp/test_opcp_connect.py [--bin PATH] [--datadir PATH].
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import checks  # noqa: E402
from checks import Checks, read_conf, reached, until  # noqa: E402
from opcp_sim import (ADD_TITLE, DEPLOYED, INFO_TITLE, P1T6, P5T, SIX_LANES, before, connect, device_page, dialogs,  # noqa: E402
                      empty_slot, escape, event, main_lines, mark, open_add_dialog, other_devices, printer_status, run,
                      sent, shaped, submit, summary, wait_check)

TOKEN = "opcp-connect-test-token"
NAME = DEPLOYED[P1T6]["name"]
# The client id the app's LAN session takes: the printer's id and a suffix of its own for each app run.
CLIENT_ID = re.compile(r"orcaslicer-lan-opcp-sim-1t6-[0-9a-f]{8}")
# The modal dialog in which the app says the printer refused the session's access code (CONNACK 5).
REFUSED = {"title": INFO_TITLE, "message": "Incorrect password"}
# The machine the app stores for the 1T6 once it is added with the right access code, but for dev_ip: the address
# typed, which the simulator's summary gives, with the printer's port, which its probe reads.
STORED = {"dev_name": NAME, "printer_type": "custom-generic-klipper-printer", "printer_agent_id": "orca",
          "access_code": "12345678"}
t = Checks()
check = t.check


def discovery(orca):
    # The app's search backs off to a round a minute, so the rows may take that long to come. A row is labelled with
    # the printer's name and the address and port it answered from, which the simulator's summary gives.
    names = [f"{DEPLOYED[p]['name']} ({summary(p)['ip']}:{summary(p)['port']})" for p in (P1T6, P5T)]
    wait_check(t, f"discovery: within 90 s the machine selector's Other Device lists rows named {names}",
               lambda: set(names) <= set(other_devices(orca)), timeout_s=90, interval_s=2, seen=lambda: other_devices(orca))


def wrong_code(orca):
    printer = summary(P1T6)
    open_add_dialog(orca)
    submit(orca, printer["ip"], "00000000")
    # The probe reads the printer's identity, not the code, so the app adds the printer and opens its session, which
    # the printer refuses: the app's question opens over the add dialog while that still reads that it adds it.
    shown = until(lambda: next(({"title": d.get("title"), "message": d.get("message")} for d in dialogs(orca)
                                if d.get("title") != ADD_TITLE), None), "the session's refusal shows", 30)
    check("wrong access code: the session is refused with a modal dialog reading \"Incorrect password\"",
          shown == REFUSED, f"got {shown}, expected {REFUSED}")
    orca.call("dialog_answer", dialog={"title": shown["title"]}, button="OK")
    escape(orca, ADD_TITLE)
    check("wrong access code: its question answered OK and the add dialog closed, no dialog is open",
          reached(lambda: dialogs(orca) == [], "no dialog is open"), dialogs(orca))
    t.equal("wrong access code: printer_status replies exactly {connected: false}", printer_status(orca),
            {"connected": False})
    t.equal("wrong access code: the 1T6 has no client", summary(P1T6)["clients"], [])


def right_code(orca, datadir, session):
    printer = summary(P1T6)
    since = mark(P1T6)
    connect(t, orca, P1T6)
    clients = summary(P1T6)["clients"]
    check("right access code: the 1T6's clients is exactly one id orcaslicer-lan-opcp-sim-1t6-<8 hex digits>",
          len(clients) == 1 and CLIENT_ID.fullmatch(clients[0]) is not None, clients)
    session["client"] = clients[0] if len(clients) == 1 else None
    got = {c: len(sent(since, c)) for c in ("pushing.pushall", "info.get_version", "info.get_capabilities")}
    check("right access code: the printer got pushing.pushall, info.get_version and info.get_capabilities",
          all(got.values()), got)

    want = dict(STORED, dev_ip=f"{printer['ip']}:{printer['port']}")

    def stored():
        try:
            machine = read_conf(datadir).get("local_machines", {}).get(P1T6)
        except (OSError, ValueError):  # the app is writing the file
            return None
        return shaped(machine, want) if isinstance(machine, dict) else machine

    wait_check(t, f"right access code: within 60 s the conf's local_machines.{P1T6} holds {want}",
               lambda: stored() == want, timeout_s=60, seen=stored)


def offline(orca, session):
    # Every read of printer_status in both waits is also a sample of what the app shows meanwhile.
    samples = []

    def status():
        reply, shown = printer_status(orca), dialogs(orca)
        samples.append((reply.get("connected"), [d.get("title") for d in shown]))
        return reply

    def caption():
        status()
        return [re.search(r'label "(.*)"', line).group(1) for line in main_lines(orca, NAME)
                if re.search(r'label "' + re.escape(NAME), line)]

    event(P1T6, "online", value="false")
    wait_check(t, "offline: within 30 s printer_status reads connected true and online false",
               lambda: (lambda s: s.get("connected") is True and s.get("online") is False)(status()), interval_s=1)
    device_page(orca, "Update")
    wait_check(t, f"offline: the Update tab's caption reads \"{NAME}(Offline)\" (fix in progress, S6)",
               lambda: caption() == [f"{NAME}(Offline)"], interval_s=1, seen=caption)
    t.equal("offline: the 1T6 has no client", summary(P1T6)["clients"], [])

    since = mark(P1T6)
    event(P1T6, "online", value="true")
    back = reached(lambda: shaped(status(), DEPLOYED[P1T6]) == DEPLOYED[P1T6]
                   and summary(P1T6)["clients"] == [session.get("client")], "the printer is back", 120)
    check("online again: within 120 s printer_status equals the deployed state and the same app's session is back",
          back, (shaped(printer_status(orca), DEPLOYED[P1T6]), summary(P1T6)["clients"], session.get("client")))
    t.equal("online again: the 1T6's clients is the one id read after the add", summary(P1T6)["clients"],
            [session.get("client")])
    check("online again: the regained session ran the handshake (pushing.pushall)", sent(since, "pushing.pushall") != [],
          [e["command"] for e in since.after() if e["dir"] == "in"])
    check("offline and back: printer_status never read connected false, sampled every second",
          all(connected is True for connected, _ in samples), [c for c, _ in samples])
    check("offline and back: app_state.dialogs stayed empty", all(not shown for _, shown in samples),
          [s for _, s in samples if s])


def units(orca, session):
    samples = []

    def status():
        reply = printer_status(orca)
        samples.append((summary(P1T6)["clients"], [d.get("title") for d in dialogs(orca)]))
        return reply

    def follows(name, want):
        ok = reached(lambda: shaped(status(), want) == want, name)
        check(name, ok, f"got {shaped(printer_status(orca), want)}, expected {want}")

    deployed = DEPLOYED[P1T6]
    event(P1T6, "unit_plug", ams_id="0", present="false")
    follows("unit 0 unplugged: units [], the spool holder as deployed, T0 keeps its filament from slot (0, 0)",
            {"units": [], "spool_holders": deployed["spool_holders"],
             "tools": [{"filament": True, "slot": {"ams_id": 0, "slot_id": 0}}]})
    event(P1T6, "unit_plug", ams_id="0", present="true")
    follows("unit 0 plugged back: units is the deployed unit 0", {"units": deployed["units"]})
    event(P1T6, "unit_lanes", ams_id="0", lanes="4")
    follows("unit 0 with 4 lanes: its slots are slots 0 to 3 as deployed", {"units": [{"id": 0, "slots": SIX_LANES[:4]}]})
    event(P1T6, "unit_lanes", ams_id="0", lanes="8")
    follows("unit 0 with 8 lanes: slots 0 to 3 as deployed, 4 to 7 empty",
            {"units": [{"id": 0, "slots": SIX_LANES[:4] + [empty_slot(0, n) for n in range(4, 8)]}]})
    check("units: the 1T6's clients stayed that one id, no restart",
          all(clients == [session.get("client")] for clients, _ in samples), [c for c, _ in samples])
    check("units: app_state.dialogs stayed empty, no question", all(not shown for _, shown in samples),
          [s for _, s in samples if s])


def body(orca, datadir):
    checks.start(orca)
    if not before(t, [P1T6, P5T]):
        return
    orca.call("view_set", tab="device")
    session = {}
    t.scenario("Discovery", lambda: discovery(orca))
    t.scenario("Wrong access code", lambda: wrong_code(orca))
    t.scenario("Right access code", lambda: right_code(orca, datadir, session))
    t.scenario("Offline and back", lambda: offline(orca, session))
    t.scenario("Units follow the manifest", lambda: units(orca, session))


if __name__ == "__main__":
    sys.exit(run(t, TOKEN, body))
