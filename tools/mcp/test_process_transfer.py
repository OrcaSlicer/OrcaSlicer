"""Selective process transfer on a printer change. See test-entries/presets.md."""
import argparse
from pathlib import Path
import tempfile

from checks import launched, read_conf, until
from orca_mcp import seed_datadir, vendor_printer, write_conf
from test_gui_tools import GuiToolsTest


TITLE = "Transfer or discard changes"
PROJECT_VALUES = {"enable_support": "1", "support_type": "tree(manual)", "support_interface_spacing": "0.37", "wall_loops": "5"}


def check_transfer(client, folder, source, target):
    gui = GuiToolsTest(client, folder)
    path = str(Path(folder) / "support-project.3mf")

    def values(keys):
        return {r["key"]: r["value"] for r in client.call("settings_get", type="process", keys=list(keys))["items"]}

    def open_transfer():
        client.call("preset_select", type="printer", name=target)
        until(lambda: [d["title"] for d in client.call("app_state")["dialogs"]] == [TITLE], TITLE)

    def answer(button, printer):
        client.call("dialog_answer", button=button)
        until(lambda: not client.call("app_state")["dialogs"] and client.call("app_state")["presets"]["printer"] == printer,
              f"{button} returns to {printer}")
        gui.idle()

    def set_value(widget, value):
        client.call("widget_set_value", target=widget, value=value)

    def toggle_project_settings():
        client.call("widget_click", target={"name": "show_project_settings", "within": TITLE})

    def tick(key):
        set_value({"name": key, "within": TITLE}, True)

    def checked(key):
        lines = gui.listing(query=key, max_nodes=5000).splitlines()
        return next(("[checked]" in line for line in lines if f"name={key} " in line), None)

    def reopen():
        gui.run("project_new", discard_changes=True, preset_changes="discard")
        gui.run("project_open", path=path)
        gui.idle()
        assert client.call("app_state")["presets"]["printer"] == source

    # Measure the target through the ordinary stock-printer switch.
    gui.run("preset_select", type="printer", name=target)
    target_values = values([*PROJECT_VALUES, "layer_height", "outer_wall_speed"])
    gui.run("preset_select", type="printer", name=source)
    gui.run("project_import", paths=[str(Path(__file__).resolve().parents[2] / "tests/data/20mm_cube.obj")])
    gui.run("settings_set", type="process", values=PROJECT_VALUES)
    gui.run("project_save", path=path, overwrite=True)
    reopen()
    open_transfer()
    assert "support-project.3mf" in gui.listing() and "Change source" not in gui.listing()
    assert checked("wall_loops") is None
    toggle_project_settings()
    for key in PROJECT_VALUES:
        assert checked(key) is False, key
        tick(key)
    answer("Transfer (4)", target)
    expected = dict(target_values, **PROJECT_VALUES)
    assert values(expected) == expected

    reopen()
    gui.run("settings_set", type="process", values={"layer_height": 0.18})
    open_transfer()
    assert checked("layer_height") and checked("wall_loops") is None
    toggle_project_settings()
    tick("wall_loops")
    toggle_project_settings()
    assert checked("wall_loops") is None
    assert "Project settings (1/" in gui.listing() and "Transfer (2)" in gui.listing()
    toggle_project_settings()
    assert checked("wall_loops")
    set_value({"name": "target_process", "within": TITLE}, "0.12 Fine @Snapmaker U1 (0.4 nozzle)")
    assert checked("layer_height") and checked("wall_loops") is None
    toggle_project_settings()
    assert checked("wall_loops") is False
    answer("Cancel", source)
    assert values(["layer_height"]) == {"layer_height": "0.18"}
    open_transfer()
    answer("Use target profile", target)
    assert values(target_values) == target_values

    reopen()
    gui.run("settings_set", type="printer", values={"printable_height": 242})
    gui.run("settings_set", type="process", values={"layer_height": 0.18})
    open_transfer()
    assert "Printer settings" in gui.listing() and "target_process" not in gui.listing(), gui.listing()[:1500]
    client.call("dialog_answer", button="Discard")
    until(lambda: "target_process" in gui.listing(), "process dialog after the printer edit")
    assert checked("layer_height")
    client.call("dialog_answer", button="Save")
    until(lambda: any(d["title"] == "Save preset" for d in client.call("app_state")["dialogs"]), "source preset save dialog")
    client.call("dialog_answer", button="Cancel")
    until(lambda: not client.call("app_state")["dialogs"], "return to source")
    assert client.call("app_state")["presets"]["printer"] == source
    assert values(["layer_height"]) == {"layer_height": "0.18"}

    # The canceled switch kept the printer edit as well.
    open_transfer()
    assert "Printer settings" in gui.listing()
    client.call("dialog_answer", button="Discard")
    until(lambda: "target_process" in gui.listing(), "process dialog after the printer edit")
    client.call("dialog_answer", button="Save")
    until(lambda: any(d["title"] == "Save preset" for d in client.call("app_state")["dialogs"]), "source preset save dialog")
    name = "H2D transfer test"
    set_value({"class": "TextInput", "within": "Save preset"}, name)
    answer("OK", target)
    saved = client.call("settings_get", type="process", preset=name, keys=["layer_height"])["items"]
    assert saved[0]["value"] == "0.18" and values(target_values) == target_values

    reopen()
    open_transfer()
    fine = "0.12 Fine @Snapmaker U1 (0.4 nozzle)"
    set_value({"name": "target_process", "within": TITLE}, fine)
    assert checked("wall_loops") is None
    toggle_project_settings()
    tick("wall_loops")
    answer("Transfer (1)", target)
    assert client.call("app_state")["presets"]["process"] == fine
    assert values(["wall_loops", "layer_height"]) == {"wall_loops": "5", "layer_height": "0.12"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin")
    args = parser.parse_args()
    source = vendor_printer("BBL", "Bambu Lab H2D", "0.4")
    target = vendor_printer("Snapmaker", "Snapmaker U1", "0.4")
    with tempfile.TemporaryDirectory(prefix="orca-process-transfer-") as folder:
        seed_datadir(folder, source)
        conf = read_conf(folder)
        conf["models"].append({"vendor": "Snapmaker", "model": target.model, "nozzle_diameter": "0.4"})
        conf["app"]["language"] = "en_US"
        write_conf(str(Path(folder) / "OrcaSlicer.conf"), conf)
        with launched(folder, ["--bin", args.bin] if args.bin else [], "process-transfer-test") as client:
            assert client is not None, "launch failed"
            check_transfer(client, folder, source.preset, target.preset)


if __name__ == "__main__":
    main()
