"""Selective process transfer on a printer change. See test-entries/presets.md."""
import argparse
from pathlib import Path
import tempfile

from checks import launched, read_conf, until
from orca_mcp import seed_datadir, vendor_printer, write_conf
from test_gui_tools import GuiToolsTest


TITLE = "Transfer settings"
LAYER = "Unsaved changes>Quality>Layer height>Layer height"
WALLS = "Unsaved changes>Strength>Walls>Wall loops"
TOWER = "Differences from target profile>Multimaterial>Prime tower>"
SHOW = {"label": "Show differences from target profile", "within": TITLE}


def check_transfer(client, folder, source, target):
    gui = GuiToolsTest(client, folder)

    def rows():
        return {r["path"]: (r["value"], r["checked"]) for r in gui.rows("dialog")}

    def values(keys):
        return {r["key"]: float(r["value"]) for r in client.call("settings_get", type="process", keys=keys)["items"]}

    def open_transfer():
        client.call("preset_select", type="printer", name=target)
        until(lambda: [d["title"] for d in client.call("app_state")["dialogs"]] == [TITLE], TITLE)

    def answer(button, printer):
        client.call("dialog_answer", button=button)
        until(lambda: not client.call("app_state")["dialogs"] and client.call("app_state")["presets"]["printer"] == printer,
              f"{button} returns to {printer}")
        client.call("app_wait", **{"for": "idle"})

    def set_value(widget, value):
        client.call("widget_set_value", target=widget, value=value)

    def set_row(path, checked):
        set_value({"row": path, "within": TITLE}, checked)

    def choose(index, name):
        set_value({"class": "wxChoice", "index": index, "within": TITLE}, name)

    edits = {"layer_height": 0.18, "wall_loops": 5}
    assert client.call("app_state")["presets"]["printer"] == source
    client.await_job(client.call("settings_set", type="process", values=edits))
    open_transfer()
    initial = rows()
    assert initial[LAYER] == ("0.18 | 0.2", True) and initial[WALLS] == ("5 | 2", True), initial
    assert {path.split(">")[0] for path in initial} == {"Unsaved changes"}
    client.call("widget_click", target={"label": "Change source", "within": TITLE})
    choose(0, "0.12mm Fine @BBL X1C (System)")
    assert LAYER not in rows() and WALLS not in rows()
    choose(0, "* 0.20mm Standard @BBL X1C (System)")
    assert rows()[LAYER] == ("0.18 | 0.2", True)
    set_row(LAYER, False)
    choose(1, "0.12mm Fine @BBL H2D (System)")
    assert rows()[LAYER] == ("0.18 | 0.12", True)
    answer("Cancel", source)
    assert values(list(edits)) == edits

    open_transfer()
    set_row(LAYER, False)
    set_value(SHOW, True)
    for name in ("Width", "Brim width"):
        assert rows()[TOWER + name][1] is False
        set_row(TOWER + name, True)
    set_value(SHOW, False)
    assert "2 hidden settings selected" in gui.listing() and TOWER + "Width" not in rows()
    set_value(SHOW, True)
    restored = rows()
    assert restored[TOWER + "Width"][1] and restored[TOWER + "Brim width"][1] and not restored[LAYER][1]
    set_value(SHOW, False)
    answer("Transfer", target)
    expected = {"layer_height": 0.2, "wall_loops": 5, "prime_tower_width": 35, "prime_tower_brim_width": 3}
    assert values(list(expected)) == expected

    client.await_job(client.call("preset_select", type="printer", name=source, preset_changes="discard"))
    client.await_job(client.call("settings_set", type="process", values={"outer_wall_speed": 173}))
    open_transfer()
    assert "Switching to a printer with different extruder types" in " ".join(gui.listing().split())
    assert not rows(), rows()
    answer("Cancel", source)
    speeds = client.call("settings_get", type="process", keys=["outer_wall_speed"])["items"]
    assert speeds[0]["value"] == "173,350", speeds


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin")
    args = parser.parse_args()
    source = vendor_printer("BBL", "Bambu Lab X1 Carbon", "0.4")
    target = vendor_printer("BBL", "Bambu Lab H2D", "0.4")
    with tempfile.TemporaryDirectory(prefix="orca-process-transfer-") as folder:
        seed_datadir(folder, source)
        conf = read_conf(folder)
        conf["models"].append({"vendor": "BBL", "model": target.model, "nozzle_diameter": "0.4"})
        conf["app"]["language"] = "en_US"
        write_conf(str(Path(folder) / "OrcaSlicer.conf"), conf)
        with launched(folder, ["--bin", args.bin] if args.bin else [], "process-transfer-test") as client:
            assert client is not None, "launch failed"
            check_transfer(client, folder, source.preset, target.preset)


if __name__ == "__main__":
    main()
