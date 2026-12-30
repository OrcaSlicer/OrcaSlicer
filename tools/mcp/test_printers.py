#!/usr/bin/env python3
"""printer_status and the job commands with no printer connected, and a printer's extruders as settings_set and
plate_set_settings set them, as the test_printers entry of tools/mcp/test-entries/windows_web.md designs them.

    tools/mcp/orca_mcp.py launch
    tools/mcp/test_printers.py

It selects printer presets only and sends nothing to any printer. Exits 0 when every check passes.
"""

import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import orca_mcp  # noqa: E402
from checks import BAMBU_PLA, X1C, X1C_STD, Checks, dialogs, objects, refusal, run, sliced_flags, start, until  # noqa: E402

H2D, H2D_06 = "Bambu Lab H2D 0.4 nozzle", "Bambu Lab H2D 0.6 nozzle"
H2D_STD, H2D_PLA = "0.20mm Standard @BBL H2D", "Bambu PLA Basic @BBL H2D"
H2C, H2C_STD, H2C_PLA = "Bambu Lab H2C 0.4 nozzle", "0.20mm Standard @BBL H2C", "Bambu PLA Basic @BBL H2C"
A1_MINI = "Bambu Lab A1 mini 0.4 nozzle"
U1, U1_STD, U1_PLA = "Snapmaker U1 (0.4 nozzle)", "0.20 Standard @Snapmaker U1 (0.4 nozzle)", "Snapmaker PLA SnapSpeed @U1"
ER20, ER20_STD, GENERIC_PLA = "Eryone ER20 0.4 nozzle", "0.20mm Standard @Eryone ER20", "Generic PLA @System"
# What printer_install installs each printer from.
MODELS = {H2D: {"vendor": "BBL", "model": "Bambu Lab H2D", "nozzles": ["0.4"]},
          H2C: {"vendor": "BBL", "model": "Bambu Lab H2C", "nozzles": ["0.4"]},
          U1: {"vendor": "Snapmaker", "model": "Snapmaker U1", "nozzles": ["0.4"]},
          X1C: {"vendor": "BBL", "model": "Bambu Lab X1 Carbon", "nozzles": ["0.4"]},
          ER20: {"vendor": "Eryone", "model": "Eryone ER20", "nozzles": ["0.4"]}}
NO_PRINTER = {"connected": False}
H2D_HF = "MCP H2D High Flow"  # a user preset based on the H2D's
H2D_ALONE = "MCP H2D Detached"  # the same saved with Detach, so it is its own base
H2D_IN_PROJECT = "MCP H2D In Project"  # the same kept inside the project, so a new project drops it
H2D_NEXT = "A MCP H2D High Flow"  # the same, first in the list, so it is selected when the H2D is uninstalled
H2D_CREATED = "Bambu Lab H2D 0.3 nozzle"  # the name the Create Printer dialog gives a 0.3 nozzle for the H2D
DEVELOPER_MODE = "orca_command:toggle_developer_mode:orca"
H2C_HYBRID = "MCP H2C Hybrid"  # a user preset based on the H2C's
U1_IN_PROJECT = "MCP U1 In Project"  # a preset based on the U1's, inside the project
H2D_START = (H2D, "Standard,Standard")  # the printer preset and its extruders' nozzle flow types


def start_on(client, printer, process, filaments, colours=None):
    """start() on a printer checks.PRINTERS does not list, installed first with printer_install where the folder
    lacks it."""
    run(client, "project_new", discard_changes=True, preset_changes="discard")
    listed = client.call("preset_list", type="printer", include_uninstalled=True, query=printer, limit=500)["items"]
    if not any(i["name"] == printer and i.get("installed", True) for i in listed):
        run(client, "printer_install", models=[MODELS[printer]], preset_changes="discard")
    return start(client, printer=printer, process=process, filaments=filaments, colours=colours)


def setting(client, key):
    """settings_get's item for one printer setting."""
    return client.call("settings_get", type="printer", keys=[key])["items"][0]


def plate_setting(client, key):
    return client.call("plate_get_settings", keys=[key])["items"][0]


def printer_state(client):
    """The printer preset selected, and the nozzle flow type of each extruder, joined by commas."""
    return client.call("app_state")["presets"]["printer"], setting(client, "nozzle_volume_type")["value"]


def modified(client):
    """Whether the selected printer preset has unsaved changes."""
    return any(item.get("modified") for item in client.call("preset_list", type="printer")["items"] if item.get("selected"))


def refused_with(t, name, client, tool, words, **args):
    """Checks that `tool` is refused with text that holds each of `words`."""
    try:
        reply = client.call(tool, **args)
    except orca_mcp.McpError as e:
        text, _details = refusal(e)
        missing = [w for w in words if w not in text]
        return t.check(name, not missing, f"the text does not hold {missing}: {text}")
    return t.check(name, False, f"not refused: {reply}")


def printer_commands(client, t):
    t.equal("start: the X1 Carbon with its default process and filament", start(client, printer=X1C),
            {"printer": X1C, "process": X1C_STD, "filaments": [BAMBU_PLA]})
    # The guard: no job command is called while a printer is connected.
    status = client.call("printer_status")
    if not t.equal("no printer is connected", status, NO_PRINTER):
        print(f"printer_status found {status.get('name')!r} ({status.get('model')!r}); no job command is called", flush=True)
        return
    for command in ("print_pause", "print_resume", "print_stop"):
        t.refused(f"{command}: refused", lambda: client.call(command), code="no_printer_connected")
        t.equal(f"{command}: printer_status still reads no printer", client.call("printer_status"), NO_PRINTER)
        t.equal(f"{command}: no dialog", dialogs(client), [])


def checked_before_changed(client, t):
    """settings_set checks the whole call before it picks a variant or a flow type in the sidebar."""
    refused_with(t, "a value that does not parse is refused naming it", client, "settings_set",
                 ["Invalid value for printable_height"], type="printer",
                 values={"nozzle_volume_type": {"index": 1, "value": "High Flow"}, "printable_height": "not a height"})
    t.equal("the unparsed call changed nothing", printer_state(client), H2D_START)
    refused_with(t, "another key beside a variant switch is refused, to be set in a second call", client, "settings_set",
                 ["Set printable_height in a second call"], type="printer",
                 values={"nozzle_diameter": "0.6,0.6", "printable_height": 300})
    t.equal("the call with another key changed nothing", printer_state(client), H2D_START)
    refused_with(t, "a flow type the 0.2 nozzle preset does not offer is refused before the switch", client, "settings_set",
                 ["extruder 2 with the printer preset Bambu Lab H2D 0.2 nozzle", "not High Flow"], type="printer",
                 values={"nozzle_diameter": "0.2,0.2", "nozzle_volume_type": {"index": 1, "value": "High Flow"}})
    t.equal("the refused switch changed nothing", printer_state(client), H2D_START)
    applied = client.call("settings_set", type="printer",
                          values={"nozzle_diameter": "0.6,0.6", "nozzle_volume_type": {"index": 1, "value": "High Flow"}})
    t.equal("a variant switch with a flow type its preset offers applies both", applied["applied"],
            {"nozzle_diameter": "0.6,0.6", "nozzle_volume_type": "Standard,High Flow"})
    t.equal("the 0.6 nozzle preset is selected with the second extruder High Flow", printer_state(client),
            (H2D_06, "Standard,High Flow"))
    client.call("settings_set", type="printer", values={"nozzle_diameter": "0.4,0.4"})
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,Standard"})
    t.equal("the 0.4 nozzle preset and its flow types are back", printer_state(client), H2D_START)


def unsaved_changes(client, t):
    """A variant switch asks about the printer's unsaved changes, as the sidebar's does; reset_all discards them first."""
    client.call("settings_set", type="printer", values={"printable_height": 300})
    reply = client.call("settings_set", type="printer", values={"nozzle_diameter": "0.6,0.6"})
    t.equal("a variant switch with unsaved printer changes asks about them", reply.get("status"), "blocked_by_dialog")
    if reply.get("status") == "blocked_by_dialog":
        client.call("dialog_answer", button="Discard")
        client.await_job(reply)
    state = client.call("app_state")
    t.equal("discarded, the 0.6 nozzle preset is selected with no unsaved change and nothing asks",
            (state["presets"]["printer"], state["dialogs"], modified(client)), (H2D_06, [], False))
    client.call("settings_set", type="printer", values={"nozzle_diameter": "0.4,0.4"})
    client.call("settings_set", type="printer", values={"printable_height": 300})
    reply = client.call("settings_set", type="printer", reset_all=True, values={"nozzle_diameter": "0.6,0.6"})
    state = client.call("app_state")
    t.equal("with reset_all the switch asks nothing",
            (reply.get("status"), state["presets"]["printer"], state["dialogs"], modified(client)), (None, H2D_06, [], False))
    client.call("settings_set", type="printer", values={"nozzle_diameter": "0.4,0.4"})


def two_extruders(client, t):
    """The Bambu Lab H2D: settings_set's checks and the variant switch, a plate's filament grouping, and the second
    extruder's nozzle flow type."""
    # From black to white, High Flow flushes other volumes than Standard; the default colours flush the same.
    t.equal("start: the H2D with two filaments", start_on(client, H2D, H2D_STD, [H2D_PLA, H2D_PLA], ["#000000", "#FFFFFF"]),
            {"printer": H2D, "process": H2D_STD, "filaments": [H2D_PLA, H2D_PLA]})
    # The conf remembers each printer preset's flow types (nozzle_volume_types), which a variant switch restores, so a
    # run before on the folder may have left High Flow on the second extruder of the 0.4 and 0.6 presets, as this one
    # does: both are set to Standard first.
    for diameter in ("0.6,0.6", "0.4,0.4"):
        client.call("settings_set", type="printer", values={"nozzle_diameter": diameter, "nozzle_volume_type": "Standard,Standard"})
    t.equal("start: both extruders' nozzle flow type is Standard", printer_state(client), H2D_START)
    checked_before_changed(client, t)
    unsaved_changes(client, t)

    mode = plate_setting(client, "filament_map_mode")
    t.check("a new plate groups its filaments Auto For Flush, and its dialog offers the manual grouping",
            mode["value"] == "Auto For Flush" and "Manual" in mode["meta"]["offered"], mode)
    applied = client.call("plate_set_settings", values={"filament_map_mode": "Manual"})["applied"]
    t.equal("plate_set_settings sets the grouping Manual", applied, {"filament_map_mode": "Manual"})
    mode = plate_setting(client, "filament_map_mode")
    t.equal("plate_get_settings reads the Manual grouping back", (mode["value"], mode["effective"]), ("Manual", "Manual"))
    applied = client.call("plate_set_settings", values={"filament_map": [2, 1]})["applied"]
    t.equal("plate_set_settings sets the filament map", applied, {"filament_map": [2, 1]})
    fmap = plate_setting(client, "filament_map")
    t.equal("plate_get_settings reads the filament map back", (fmap["value"], fmap["effective"]), ([2, 1], [2, 1]))
    refused_with(t, "a filament map naming an extruder the printer lacks is refused", client, "plate_set_settings",
                 ["extruder 3"], values={"filament_map": [1, 3]})
    t.equal("the refused map left the plate's as it was", plate_setting(client, "filament_map")["value"], [2, 1])
    client.call("plate_set_settings", values={"filament_map_mode": None})
    t.equal("null takes the plate back to the project's grouping", plate_setting(client, "filament_map_mode")["value"], None)

    volume = setting(client, "nozzle_volume_type")
    t.equal("the printer reads a nozzle flow type per extruder", (volume["meta"].get("variants"), volume["value"]),
            (["extruder 1", "extruder 2"], "Standard,Standard"))
    applied = client.call("settings_set", type="printer", values={"nozzle_volume_type": {"index": 1, "value": "High Flow"}})
    t.equal("settings_set sets the second extruder's nozzle flow type", applied["applied"],
            {"nozzle_volume_type": "Standard,High Flow"})
    t.equal("settings_get reads the second extruder's nozzle flow type back", setting(client, "nozzle_volume_type")["value"],
            "Standard,High Flow")
    refused_with(t, "a nozzle flow type the extruder's card does not offer is refused", client, "settings_set",
                 ["extruder 1 offers", "not TPU High Flow"], type="printer",
                 values={"nozzle_volume_type": {"index": 0, "value": "TPU High Flow"}})
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    t.equal("a preset saved from the H2D's has the flow types in use", printer_state(client), (H2D_HF, "Standard,High Flow"))
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,Standard"})
    t.equal("the H2D's own preset is set back to Standard", printer_state(client), H2D_START)
    run(client, "preset_select", type="printer", name=H2D_HF, preset_changes="discard")
    t.equal("the saved preset still has its own flow types", printer_state(client), (H2D_HF, "Standard,High Flow"))
    run(client, "preset_delete", type="printer", name=H2D_HF)
    t.equal("deleting it selects the H2D's own preset, with that preset's flow types", printer_state(client), H2D_START)
    flushing_after_switch(client, t)
    own_flushing_volumes(client, t)
    flushing_after_a_transfer(client, t)
    flushing_after_a_project(client, t)
    undo_after_switch(client, t)
    undo_keeps_other_slices(client, t)
    detached_preset(client, t)
    flushing_with_fewer_extruders(client, t)
    refused_with(t, "the extruder count is refused while single extruder multi-material is on", client, "settings_set",
                 ["single extruder multimaterial"], type="printer", values={"extruders_count": 3})
    client.call("settings_set", type="printer", reset_all=True)
    flushing_after_a_preview(client, t)
    flushing_after_uninstall(client, t)
    created_printer(client, t)


def flushing_after_switch(client, t):
    """The flushing volumes follow the flow types a preset switch or a new project brings. An object in the second
    filament makes the switch keep the project's filaments, and with them its flushing volumes."""
    def volumes():
        return client.call("filament_list")["flush_volumes_matrix"]

    def picked(flow_types):
        client.call("settings_set", type="printer", values={"nozzle_volume_type": flow_types})
        return volumes()

    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "settings_set", target="object", object=0, values={"extruder": 2})
    high_flow, standard = picked("Standard,High Flow"), picked("Standard,Standard")
    t.check("High Flow flushes other volumes than Standard", high_flow != standard, (high_flow, standard))
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    picked("Standard,High Flow")
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    t.equal("selecting the Standard preset sets its flushing volumes", volumes(), standard)
    run(client, "preset_select", type="printer", name=H2D_HF, preset_changes="discard")
    t.equal("selecting the High Flow preset sets its flushing volumes", volumes(), high_flow)
    run(client, "preset_delete", type="printer", name=H2D_HF)
    t.equal("deleting it sets the Standard ones again", volumes(), standard)
    run(client, "preset_save", type="printer", name=H2D_IN_PROJECT, inside_project=True, overwrite=True)
    t.equal("a preset inside the project flushes High Flow's volumes", picked("Standard,High Flow"), high_flow)
    run(client, "project_new", discard_changes=True, preset_changes="discard")
    t.equal("a new project has the H2D's own preset, with that preset's flow types", printer_state(client), H2D_START)
    t.equal("and the Standard flushing volumes", volumes(), standard)


def own_flushing_volumes(client, t):
    """A flushing volume set by hand on a printer preset is back when that preset is selected again from one with other
    flow types. The plate is empty, so a switch loads the filaments and the volumes remembered for the printer."""
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    own = client.call("filament_list")["flush_volumes_matrix"]
    own[5] = 333  # from the first filament to the second on extruder 2, whose flow type differs
    run(client, "filament_set_flushing", flush_volumes_matrix=own)
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    t.check("the H2D's own preset has other flushing volumes", client.call("filament_list")["flush_volumes_matrix"] != own, own)
    run(client, "preset_select", type="printer", name=H2D_HF, preset_changes="discard")
    t.equal("a flushing volume set by hand is back with its preset", client.call("filament_list")["flush_volumes_matrix"], own)
    run(client, "preset_delete", type="printer", name=H2D_HF)


def flushing_after_a_transfer(client, t):
    """A printer preset that Compare presets transfers another one's setting to keeps its own flushing volumes. The
    plate is empty, so the switch loads the ones remembered for the printer."""
    client.call("settings_set", type="printer", values={"printable_height": 300})
    standard = client.call("filament_list")["flush_volumes_matrix"]
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    transfer_to(client, H2D)
    t.equal("Compare presets transfers a setting to the H2D's own preset",
            (printer_state(client), setting(client, "printable_height")["value"]), (H2D_START, "300"))
    t.equal("which keeps its own flushing volumes", client.call("filament_list")["flush_volumes_matrix"], standard)
    run(client, "preset_select", type="printer", name=H2D_HF, preset_changes="discard")
    run(client, "preset_delete", type="printer", name=H2D_HF)


def transfer_to(client, preset):
    """Transfers the settings the selected printer preset does not share with `preset`, with the Compare presets dialog."""
    client.call("widget_click", target={"label": "Compare presets"})
    _, tree = client.call_with_text("widget_list", include_web=False, include_menus=False)
    combos = re.findall(r"\[(\w+)\] combo", "\n".join(tree).split("(DiffPresetDialog)", 1)[1])
    client.call("widget_set_value", target={"ref": combos[1]}, value=preset)  # the right one of the printer row
    client.call("widget_set_value", target={"label": "Transfer values from left to right", "within": "Compare presets"}, value=True)
    client.call("widget_click", target={"label": "Transfer", "within": "Compare presets"})


def flushing_after_a_project(client, t):
    """A project opened on a printer preset leaves its own flushing volumes remembered for that preset. They are
    recalculated when the preset is selected again with flow types other than the project's."""
    path = os.path.join(tempfile.mkdtemp(prefix="flow_types_"), "standard.3mf")
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "project_save", path=path)
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    high_flow = client.call("filament_list")["flush_volumes_matrix"]
    run(client, "project_open", path=path, discard_changes=True)
    t.equal("the opened project has the flow types it was saved with", printer_state(client), (H2D_HF, "Standard,Standard"))
    run(client, "project_new", discard_changes=True, preset_changes="discard")
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    run(client, "preset_select", type="printer", name=H2D_HF, preset_changes="discard")
    t.equal("the preset has its own flow types again", printer_state(client), (H2D_HF, "Standard,High Flow"))
    t.equal("and flushing volumes that fit them", client.call("filament_list")["flush_volumes_matrix"], high_flow)
    run(client, "preset_delete", type="printer", name=H2D_HF)


def flushing_with_fewer_extruders(client, t):
    """A flushing volume set by hand stays when a project that keeps its filaments is switched to a printer with fewer
    extruders and the same flow type."""
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "settings_set", target="object", object=0, values={"extruder": 2})
    before = client.call("filament_list")["flush_volumes_matrix"]
    own = before[:1] + [333] + before[2:]  # from the first filament to the second on extruder 1
    run(client, "filament_set_flushing", flush_volumes_matrix=own)
    run(client, "preset_select", type="printer", name=X1C, preset_changes="discard")
    t.equal("the X1 Carbon keeps the volumes of the H2D's first extruder",
            (printer_state(client), client.call("filament_list")["flush_volumes_matrix"]), ((X1C, "Standard"), own[:4]))
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    run(client, "filament_set_flushing", flush_volumes_matrix=before)
    run(client, "project_new", discard_changes=True, preset_changes="discard")


def flushing_after_a_preview(client, t):
    """A flushing volume set by hand on a printer preset is kept when another printer is uninstalled while a G-code file
    with other flow types is previewed, which selects that preset again."""
    path = os.path.join(tempfile.mkdtemp(prefix="flow_types_"), "standard.gcode")
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "plate_slice")
    run(client, "project_export", path=path)
    run(client, "project_new", discard_changes=True, preset_changes="discard")
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    own = client.call("filament_list")["flush_volumes_matrix"]
    own[5] = 333  # from the first filament to the second on extruder 2, whose flow type differs
    run(client, "filament_set_flushing", flush_volumes_matrix=own)
    run(client, "project_open", path=path, discard_changes=True)
    t.equal("the previewed G-code has the flow types it was sliced with", printer_state(client), H2D_START)
    run(client, "printer_uninstall", models=[MODELS[X1C]], preset_changes="discard")
    t.equal("uninstalling the X1 Carbon selects the preset used before the preview", printer_state(client),
            (H2D_HF, "Standard,High Flow"))
    t.equal("with the flushing volume set by hand", client.call("filament_list")["flush_volumes_matrix"], own)
    run(client, "project_new", discard_changes=True, preset_changes="discard")
    run(client, "preset_delete", type="printer", name=H2D_HF)
    run(client, "printer_install", models=[MODELS[X1C]], preset_changes="discard")
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")


def flushing_after_uninstall(client, t):
    """Uninstalling the H2D selects a user preset based on it, which gets the flushing volumes of its own flow types and a
    plate with the manual grouping that slices with them."""
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "settings_set", target="object", object=0, values={"extruder": 2})
    client.call("plate_set_settings", values={"filament_map_mode": "Manual", "filament_map": [1, 2]})
    run(client, "preset_save", type="printer", name=H2D_NEXT, overwrite=True)
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    high_flow = client.call("filament_list")["flush_volumes_matrix"]
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    t.check("the H2D has other flushing volumes", client.call("filament_list")["flush_volumes_matrix"] != high_flow, high_flow)
    run(client, "printer_uninstall", models=[MODELS[H2D]], preset_changes="discard")
    t.equal("uninstalling the H2D selects the preset based on it, with that preset's flow types", printer_state(client),
            (H2D_NEXT, "Standard,High Flow"))
    t.equal("and flushing volumes that fit them", client.call("filament_list")["flush_volumes_matrix"], high_flow)
    reply = run(client, "plate_slice")
    t.check("the plate slices after the uninstall", sliced_flags(client) == [True], reply)
    run(client, "printer_install", models=[MODELS[H2D]], preset_changes="discard")
    run(client, "preset_select", type="printer", name=H2D_NEXT, preset_changes="discard")
    run(client, "preset_delete", type="printer", name=H2D_NEXT)
    run(client, "project_new", discard_changes=True, preset_changes="discard")


def created_printer(client, t):
    """A printer created with the Create Printer dialog has Standard flow types, which the flushing volumes and a plate with
    the manual grouping follow."""
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "settings_set", target="object", object=0, values={"extruder": 2})
    client.call("plate_set_settings", values={"filament_map_mode": "Manual", "filament_map": [1, 2]})
    standard = client.call("filament_list")["flush_volumes_matrix"]
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    t.check("the H2D on High Flow has other flushing volumes", client.call("filament_list")["flush_volumes_matrix"] != standard,
            standard)
    create_nozzle(client, "Bambu Lab H2D", "0.3 mm", "BBL", [H2D_PLA, H2D_STD])
    t.equal("the created printer is selected with Standard flow types", printer_state(client), (H2D_CREATED, "Standard,Standard"))
    t.equal("and flushing volumes that fit them", client.call("filament_list")["flush_volumes_matrix"], standard)
    reply = run(client, "plate_slice")
    t.check("the plate slices on the created printer", sliced_flags(client) == [True], reply)
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,Standard"})
    for kind, name in (("filament", f"Bambu PLA Basic @{H2D_CREATED}"), ("process", f"0.20mm Standard @{H2D_CREATED}")):
        run(client, "preset_delete", type=kind, name=name)
    run(client, "preset_select", type="printer", name=H2D_CREATED, preset_changes="discard")
    run(client, "preset_delete", type="printer", name=H2D_CREATED)
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    run(client, "project_new", discard_changes=True, preset_changes="discard")


def create_nozzle(client, printer, diameter, vendor, templates):
    """Creates a `diameter` nozzle for `printer` with the Create Printer dialog, based on the first printer it lists for
    `vendor` and with copies of the presets named in `templates`."""
    dialog = "Create Printer/Nozzle"

    def widgets(pattern, within=None):
        _, tree = client.call_with_text("widget_list", include_web=False, include_menus=False)
        text = "\n".join(tree)
        return re.findall(pattern, text.split(within, 1)[1] if within else text)

    client.call("widget_click", target={"ref": widgets(r"\[(\w+)\] combo .*\(PlaterPresetComboBox\)")[0]})
    client.call("widget_click", target={"ref": widgets(r'\[(\w+)\] row "[^"]*Create printer')[0]})
    client.call("widget_click", target={"label": "Create Nozzle for Existing Printer", "within": dialog})
    for combo, value in enumerate((printer, diameter)):
        client.call("widget_set_value", target={"ref": widgets(r"\[(\w+)\] combo", dialog)[combo]}, value=value)
    client.call("widget_click", target={"label": "OK", "within": dialog})
    # Loads the vendor's profiles, which can outlast the call.
    run(client, "widget_set_value", target={"ref": widgets(r"\[(\w+)\] combo", dialog)[0]}, value=vendor)
    for name in templates:
        box = widgets(rf"\[(\w+)\] toggle .*name={re.escape(name)} \[", dialog)[0]
        client.call("widget_set_value", target={"ref": box}, value=True)
    client.call("widget_click", target={"label": "Create", "within": dialog})

    def created():
        try:
            return any(d["title"] == "Printer Created Successfully" for d in dialogs(client))
        except orca_mcp.McpError:  # refused while the app loads the created presets
            return False

    until(created, "the dialog says the printer was created", timeout_s=60)
    client.call("dialog_answer", button="Cancel")


def undo_after_switch(client, t):
    """Undo keeps the flow types a preset switch brought, and a plate with the manual grouping still slices with them."""
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "settings_set", target="object", object=0, values={"extruder": 2})
    client.call("plate_set_settings", values={"filament_map_mode": "Manual", "filament_map": [1, 2]})
    run(client, "preset_save", type="printer", name=H2D_HF, overwrite=True)
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    run(client, "object_add_primitive", shape="cube", size=[10, 10, 10], name="undone")
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    client.call_command("undo", history="project")
    t.equal("undo takes back the last cube", objects(client), ([(0, "cube")], []))
    t.equal("undo keeps the flow types of the preset selected since", printer_state(client), H2D_START)
    try:
        reply = run(client, "plate_slice")
    except orca_mcp.McpError as e:
        reply = str(e)
    t.check("the plate slices after the undo", sliced_flags(client) == [True], reply)
    run(client, "preset_select", type="printer", name=H2D_HF, preset_changes="discard")
    run(client, "preset_delete", type="printer", name=H2D_HF)
    run(client, "project_new", discard_changes=True, preset_changes="discard")


def undo_keeps_other_slices(client, t):
    """An undo on one plate keeps the slice of another, whose Custom grouping stores Standard for the filament it does not
    use though both extruders are High Flow."""
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "High Flow,High Flow"})
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="first")
    run(client, "plate_add")
    run(client, "plate_select", plate=1)
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="second")
    client.call("widget_click", target={"plate_icon": "filament_map", "plate": 1})
    client.call("widget_click", target={"label": "Custom", "within": "Filament grouping"})
    client.call("dialog_answer", button="OK")
    grouping = client.call("plate_get_settings", plate=1, keys=["filament_map_mode"])["items"][0]["value"]
    t.equal("the filament grouping dialog sets the plate's grouping Manual", grouping, "Manual")
    run(client, "plate_slice", plates="all")
    t.equal("both plates are sliced", sliced_flags(client), [True, True])
    run(client, "plate_select", plate=0)
    run(client, "object_add_primitive", shape="cube", size=[10, 10, 10], name="undone")
    client.call_command("undo", history="project")
    run(client, "plate_select", plate=1)
    t.equal("the undo on the first plate keeps the second one's slice", sliced_flags(client), [False, True])
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,Standard"})
    run(client, "project_new", discard_changes=True, preset_changes="discard")


def detached_preset(client, t):
    """A preset saved with Detach, a Developer mode option, has the flow types in use though its base is new."""
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,High Flow"})
    run(client, "action_run", id=DEVELOPER_MODE)
    run(client, "preset_save", type="printer", name=H2D_ALONE, detach=True, overwrite=True)
    run(client, "action_run", id=DEVELOPER_MODE)
    t.equal("a preset saved with Detach has the flow types in use", printer_state(client), (H2D_ALONE, "Standard,High Flow"))
    run(client, "preset_delete", type="printer", name=H2D_ALONE)
    run(client, "preset_select", type="printer", name=H2D, preset_changes="discard")
    client.call("settings_set", type="printer", values={"nozzle_volume_type": "Standard,Standard"})


def hybrid_extruder(client, t):
    """The Bambu Lab H2C, whose second extruder holds several nozzles and can be Hybrid. Picked after High Flow, Hybrid
    keeps High Flow's flushing volumes, and a Standard preset selected after it gets its own."""
    def volumes(flow_types=None):
        if flow_types:
            client.call("settings_set", type="printer", values={"nozzle_volume_type": flow_types})
        return client.call("filament_list")["flush_volumes_matrix"]

    t.equal("start: the H2C with two filaments", start_on(client, H2C, H2C_STD, [H2C_PLA, H2C_PLA], ["#000000", "#FFFFFF"]),
            {"printer": H2C, "process": H2C_STD, "filaments": [H2C_PLA, H2C_PLA]})
    standard = volumes("Standard,Standard")
    run(client, "preset_save", type="printer", name=H2C_HYBRID, overwrite=True)
    high_flow = volumes("Standard,High Flow")
    t.check("the H2C's High Flow flushes other volumes than Standard", high_flow != standard, (high_flow, standard))
    t.equal("Hybrid picked after High Flow keeps its volumes", volumes("Standard,Hybrid"), high_flow)
    confirm_nozzle_counts(client)
    t.equal("the nozzle count dialog confirmed as it opened keeps them too", volumes(), high_flow)
    run(client, "object_add_primitive", shape="cube", size=[20, 20, 20], name="cube")
    run(client, "settings_set", target="object", object=0, values={"extruder": 2})
    run(client, "preset_select", type="printer", name=H2C, preset_changes="discard")
    t.equal("the Standard preset gets its own volumes", (printer_state(client), volumes()), ((H2C, "Standard,Standard"), standard))
    run(client, "preset_select", type="printer", name=H2C_HYBRID, preset_changes="discard")
    t.equal("and the Hybrid one gets its own", (printer_state(client), volumes()), ((H2C_HYBRID, "Standard,Hybrid"), high_flow))
    run(client, "preset_delete", type="printer", name=H2C_HYBRID)
    run(client, "project_new", discard_changes=True, preset_changes="discard")


def confirm_nozzle_counts(client):
    """Opens the nozzle count dialog of the second extruder with the edit button on its card, and presses Confirm."""
    _, tree = client.call_with_text("widget_list", target="main", include_web=False, include_menus=False)
    card = "\n".join(tree).split("Right Nozzle", 1)[1]
    client.call("widget_click", target={"ref": re.search(r"\[(\w+)\] button", card).group(1)})
    client.call("widget_click", target={"label": "Confirm", "within": "Set nozzle count"})


def project_preset_with_fewer_extruders(client, t):
    """The Snapmaker U1, whose four extruders can be High Flow: a new project drops a printer preset with three extruders
    kept inside the project, and the U1's own preset is back with its flow types."""
    high_flow = ",".join(["High Flow"] * 4)
    t.equal("start: the U1 with its default process and filament", start_on(client, U1, U1_STD, [U1_PLA]),
            {"printer": U1, "process": U1_STD, "filaments": [U1_PLA]})
    client.call("settings_set", type="printer", values={"nozzle_volume_type": high_flow})
    run(client, "preset_save", type="printer", name=U1_IN_PROJECT, inside_project=True, overwrite=True)
    client.call("settings_set", type="printer", values={"extruders_count": 3})
    run(client, "preset_save", type="printer", name=U1_IN_PROJECT, inside_project=True, overwrite=True)
    t.equal("the preset inside the project has three extruders",
            (printer_state(client)[0], setting(client, "nozzle_diameter")["value"]), (U1_IN_PROJECT, "0.4,0.4,0.4"))
    run(client, "project_new", discard_changes=True, preset_changes="discard")
    t.equal("a new project has the U1's own preset, with that preset's flow types", printer_state(client), (U1, high_flow))


def no_flow_type_to_pick(client, t):
    """The Bambu Lab A1 mini, whose nozzle card offers no flow type to pick: a variant switch with a flow type the
    new preset's extruder does not have is refused before the switch."""
    run(client, "preset_select", type="printer", name=A1_MINI, preset_changes="discard")
    t.equal("the printer is the Bambu Lab A1 mini 0.4 nozzle, its extruder Standard", printer_state(client),
            (A1_MINI, "Standard"))
    refused_with(t, "a flow type the 0.2 nozzle preset's card offers none of is refused before the switch", client,
                 "settings_set", ["extruder 1", "no nozzle flow type to pick"], type="printer",
                 values={"nozzle_diameter": "0.2", "nozzle_volume_type": "High Flow"})
    t.equal("the refused switch changed nothing", printer_state(client), (A1_MINI, "Standard"))


def extruder_count(client, t):
    """The Eryone ER20: two extruders in place of one."""
    t.equal("start: the Eryone ER20 with its default process and filament", start_on(client, ER20, ER20_STD, [GENERIC_PLA]),
            {"printer": ER20, "process": ER20_STD, "filaments": [GENERIC_PLA]})
    t.equal("the printer has one extruder", setting(client, "nozzle_diameter")["value"], "0.4")
    applied = client.call("settings_set", type="printer", values={"extruders_count": 2})
    t.equal("settings_set sets the extruder count", applied["applied"], {"extruders_count": 2})
    diameter = setting(client, "nozzle_diameter")
    t.equal("settings_get reads two extruders back", (diameter["value"], diameter["meta"].get("variants")),
            ("0.4,0.4", ["extruder 1", "extruder 2"]))
    client.call("settings_set", type="printer", reset_all=True)
    t.equal("reset_all takes the printer back to one extruder", setting(client, "nozzle_diameter")["value"], "0.4")


def main():
    client, _session = orca_mcp.session_client()
    t = Checks()
    t.scenario("printer commands", lambda: printer_commands(client, t))
    t.scenario("two extruders", lambda: two_extruders(client, t))
    t.scenario("a Hybrid extruder", lambda: hybrid_extruder(client, t))
    t.scenario("a project preset with fewer extruders", lambda: project_preset_with_fewer_extruders(client, t))
    t.scenario("no flow type to pick", lambda: no_flow_type_to_pick(client, t))
    t.scenario("extruder count", lambda: extruder_count(client, t))
    return t.exit_code()


if __name__ == "__main__":
    sys.exit(main())
