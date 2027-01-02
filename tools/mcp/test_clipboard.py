#!/usr/bin/env python3
"""Exercise same-process object and parameter-table paste through their shortcuts."""

from pathlib import Path
import tempfile

import checks as t
import orca_mcp


CANVAS = {"name": "OrcaSceneCanvas"}
GRID = {"class": "ObjectGrid"}
TABLE = "Object/Part Settings"
WALLS = "Wall loops"


def main():
    client, _ = orca_mcp.session_client()
    checks = t.Checks()

    def run(tool, **args):
        return t.run(client, tool, **args)

    def baseline():
        t.start(client)
        checks.equal("one unnamed active plate", t.plates(client), [{"name": "", "current": True, "locked": False, "objects": 0}])
        checks.equal("empty scene", t.scene(client), [])
        checks.equal("no dialogs", t.dialogs(client), [])

    def key(chord, target=CANVAS):
        client.call("keyboard_press", keys=chord, target=target)

    def cube(index, name, walls):
        run("object_add_primitive", shape="cube", name=name, size=[12, 14, 18], position=[55 + 60 * index, 65, 0])
        run("settings_set", object=index, target="object", values={"wall_loops": walls})

    def check_scene(label, names, walls):
        t.wait(client, "idle")
        objects = t.scene(client)
        checks.equal(f"{label} names", [obj["name"] for obj in objects], names)
        checks.equal(f"{label} distinct IDs", len({obj["id"] for obj in objects}), len(names))
        counts = [client.call("settings_get", target="object", object=obj["index"], keys=["wall_loops"],
                              include_meta=False)["items"][0]["effective"] for obj in objects]
        checks.equal(f"{label} wall counts", counts, [str(value) for value in walls])
        checks.equal(f"{label} no dialogs", t.dialogs(client), [])

    def check_steps(label, want):
        checks.equal(label, len(t.undo_steps(client)), want)

    def round_trip(path):
        t.save_and_reopen(client, str(path))

    with tempfile.TemporaryDirectory(prefix="orca-clipboard-sweep-") as scratch:
        baseline()
        cube(0, "Source", 7)
        check_scene("before copy", ["Source"], [7])
        run("object_select", objects=[0])
        checks.equal("source selected", t.selection(client)["objects"], [0])
        t.undo_steps(client)
        key("Ctrl+c")
        t.wait(client, "idle")
        check_steps("copy adds no undo step", 0)
        run("object_rename", object=0, name="Edited")
        run("settings_set", object=0, target="object", values={"wall_loops": 4})
        check_scene("source edited", ["Edited"], [4])
        for copies in (1, 2):
            t.undo_steps(client)
            key("Ctrl+v")
            check_scene(f"after paste {copies}", ["Edited"] + ["Source"] * copies, [4] + [7] * copies)
            check_steps(f"paste {copies} adds one undo step", 1)
        run("undo", history="project")
        check_scene("undo second paste", ["Edited", "Source"], [4, 7])
        run("redo", history="project")
        check_scene("redo second paste", ["Edited", "Source", "Source"], [4, 7, 7])
        round_trip(Path(scratch) / "clipboard-repeated-paste.3mf")
        check_scene("reopen repeated paste", ["Edited", "Source", "Source"], [4, 7, 7])

        baseline()
        names = ["Source", "Target A", "Target B"]
        for index, (name, count) in enumerate(zip(names, (7, 4, 3))):
            cube(index, name, count)
        check_scene("before table", names, [7, 4, 3])
        run("object_select", objects=[0])
        _, widgets = client.call_with_text("widget_list", max_nodes=3000)
        if "[object 0" not in "\n".join(widgets):
            run("widget_set_value", target={"class": "SwitchButton", "label": "Process"}, value=True)
        job = client.call("widget_click", target={"row": "Plate 1>Source"}, button="right",
                          popup_item="Edit in Parameter Table")
        try:
            checks.equal("parameter table is open", [d["title"] for d in t.dialogs(client)], [TABLE])

            def select_cell(row):
                client.call("widget_click", target={"row": row, "within": TABLE, "column": WALLS})
                # Clicking moves the cursor. Clear the previous grid selection with the arrow keys.
                key("Right", GRID)
                key("Left", GRID)

            def check_grid(label, counts):
                message = t.dialogs(client)[-1]["message"]
                rows = [line.removesuffix(" (selected)").split(" | ") for line in message.splitlines()
                        if line.startswith("- ")]
                checks.equal(label, [(r[3], r[6]) for r in rows], list(zip(names, map(str, counts))))

            check_grid("original table rows", [7, 4, 3])
            select_cell("Source")
            key("Ctrl+c", GRID)
            select_cell("Target A")
            key("Shift+Down", GRID)
            t.undo_steps(client)
            key("Ctrl+v", GRID)
            check_grid("one cell pasted into two rows", [7, 7, 7])
            check_steps("cell paste adds one undo step", 1)
            key("Ctrl+v", GRID)
            check_grid("identical paste leaves rows unchanged", [7, 7, 7])
            check_steps("identical cell paste adds no undo step", 0)
        finally:
            client.call("dialog_answer", dialog={"title": TABLE}, button="close")
            client.await_job(job, timeout=30)
        check_scene("table values applied", names, [7, 7, 7])
        run("undo", history="project")
        check_scene("undo table paste", names, [7, 4, 3])
        run("redo", history="project")
        check_scene("redo table paste", names, [7, 7, 7])
        round_trip(Path(scratch) / "clipboard-parameter-table.3mf")
        check_scene("reopen table paste", names, [7, 7, 7])
        baseline()

    return checks.exit_code()


if __name__ == "__main__":
    raise SystemExit(main())
