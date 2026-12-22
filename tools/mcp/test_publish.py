#!/usr/bin/env python3
"""Project > Export's publish argument, as the test_publish entry of tools/mcp/test-entries/files.md designs it.

    tools/mcp/orca_mcp.py launch
    tools/mcp/test_publish.py

It runs on the default printer and its one Generic PLA slot, plus a second slot it adds, and writes into a folder of
its own, kept when a check fails. Exits 0 when every check passes.
"""

import json
import os
import shutil
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import orca_mcp  # noqa: E402
from checks import (GENERIC_PLA, KLIPPER, KLIPPER_STD, Checks, dialogs, meshes, normal, plates, published,  # noqa: E402
                    run, slot_colours, slots, start, values, wait)

PETG = "Generic PETG @System"
PUBLISH_DIALOG = "Publish 3MF..."
# One plate, current, named "", with the cube on it.
PLATE = [{"name": "", "current": True, "locked": False, "objects": 1}]


class PublishTest:
    def __init__(self, client, session, folder):
        self.c = client
        self.session = session
        self.t = Checks()
        self.folder = folder

    # ---- Calls ----

    def run(self, tool, **args):
        return run(self.c, tool, **args)

    def w(self, name):
        return os.path.join(self.folder, name)

    def begin(self, name):
        """The entry's start of a scenario: a new project with one 20 mm cube `box` at (128, 128) and wall_loops 5."""
        self.run("project_new", discard_changes=True, preset_changes="discard")
        self.run("view_set", tab="prepare")
        self.run("object_add_primitive", shape="cube", size=[20, 20, 20], name="box", position=[128, 128, 0])
        self.run("settings_set", values={"wall_loops": 5})
        self.t.equal(f"{name}: the objects", [m["name"] for m in meshes(self.c)], ["box"])
        self.t.equal(f"{name}: the plates", plates(self.c), PLATE)
        self.t.equal(f"{name}: wall_loops", values(self.c, ["wall_loops"]), {"wall_loops": "5"})

    # ---- Reads ----

    def no_file(self, name, file):
        self.t.check(f"{name}: no file {file}", not os.path.exists(self.w(file)), self.w(file))

    def unchanged(self, name):
        """The project's own setting, unsaved, as the start left it: a refused call changed nothing."""
        self.t.equal(f"{name}: the project's wall_loops", values(self.c, ["wall_loops"]), {"wall_loops": "5"})

    def listing(self, target="dialog", **args):
        """widget_list's tree under `target` as text."""
        _, texts = self.c.call_with_text("widget_list", target=target, max_nodes=2000, **args)
        return "\n".join(texts)

    def part_line(self, name, part, label):
        """The one line of widget_list that draws the part `part`, checked to be the only one."""
        lines = [line for line in self.listing().splitlines() if f"name={part}" in line]
        self.t.equal(f"{label}: one control draws the part {part}", len(lines), 1)
        return lines[0] if lines else ""

    def job_text(self, job):
        """The job's result as text, or the error it ended with."""
        try:
            return json.dumps(self.follow(job))
        except orca_mcp.McpError as e:
            return str(e)

    def follow(self, job):
        """The job's result once it ends: app_wait takes at most 50 s, so a long one is waited for again."""
        reply = wait(self.c, "job", job=job, timeout_s=50)
        while isinstance(reply, dict) and reply.get("status") == "running":
            reply = wait(self.c, "job", job=job, timeout_s=50)
        return reply

    # ---- Scenarios ----

    def starts_from(self):
        s = "the start"
        self.t.equal(f"{s}: the presets", start(self.c),
                     {"printer": KLIPPER, "process": KLIPPER_STD, "filaments": [GENERIC_PLA]})
        self.run("filament_add")
        self.run("preset_select", type="filament", name=PETG, filament_slot=2, preset_changes="discard")
        self.t.equal(f"{s}: the slots", slots(self.c), "0,0")

    def arguments_scenario(self):
        s = "writing from arguments"
        self.begin(s)
        publish = {"keys": ["wall_loops"], "filaments": [{"slot": 1, "keys": ["filament_cost"]}]}

        reply = self.run("project_export", publish=publish, path=self.w("arg.3mf"), silent=True)
        pub = published(self.w("arg.3mf"))
        self.t.equal(f"{s} 1: the reply's path", normal(reply.get("path", "")), normal(self.w("arg.3mf")))
        self.t.equal(f"{s} 1: the flag", pub["flag"], "1")
        self.t.equal(f"{s} 1: the published keys", pub["keys"], ["wall_loops"])
        self.t.equal(f"{s} 1: the payload's wall_loops", pub["config"].get("wall_loops"), "5")
        self.t.equal(f"{s} 1: the material slots", [m["slot"] for m in pub["materials"]], [0])
        self.t.check(f"{s} 1: no plate G-code, the plate was not sliced",
                     not any(e.startswith("Metadata/plate_") and e.endswith(".gcode") for e in pub["entries"]),
                     pub["entries"])

        self.t.refused(f"{s} 2: no silent", lambda: self.c.call("project_export", publish=publish,
                                                               path=self.w("unsilent.3mf")),
                       words="add silent: true")
        self.no_file(f"{s} 2", "unsilent.3mf")
        self.unchanged(f"{s} 2")

        self.run("project_export", publish={"keys": ["wall_loops"],
                                            "filaments": [{"slot": 1, "keys": ["filament_cost"]}, {"slot": 2, "full": True}]},
                 path=self.w("slots.3mf"), silent=True)
        pub = published(self.w("slots.3mf"))
        self.t.equal(f"{s} 3: the material slots", [m["slot"] for m in pub["materials"]], [0, 1])
        full = pub["materials"][1]
        self.t.equal(f"{s} 3: the full entry", full["full"], True)
        # Every non-structural key of the filament preset, and not the key that would rewrite the preset's identity.
        self.t.check(f"{s} 3: the full entry's keys are the preset's",
                     "filament_settings_id" not in full["full_keys"] and "nozzle_temperature" in full["full_keys"]
                     and "filament_colour" in full["full_keys"], sorted(full["full_keys"]))
        self.t.equal(f"{s} 3: the second slot's colour", full["color"], slot_colours(self.c).split(";")[1])

        self.t.refused(f"{s} 4: full and keys", lambda: self.c.call(
            "project_export", publish={"keys": ["wall_loops"],
                                       "filaments": [{"slot": 2, "full": True, "keys": ["filament_cost"]}]},
            path=self.w("both.3mf"), silent=True), words="not both and not neither")
        self.no_file(f"{s} 4", "both.3mf")
        self.unchanged(f"{s} 4")

        self.t.refused(f"{s} 5: an unknown key", lambda: self.c.call(
            "project_export", publish={"keys": ["not_a_key"]}, path=self.w("missing.3mf"), silent=True),
            words="not_a_key")
        self.no_file(f"{s} 5", "missing.3mf")

        self.t.refused(f"{s} 6: no such slot", lambda: self.c.call(
            "project_export", publish={"keys": ["wall_loops"], "filaments": [{"slot": 3, "full": True}]},
            path=self.w("slot3.3mf"), silent=True), words="filament slot 3")
        self.no_file(f"{s} 6", "slot3.3mf")

        self.t.refused(f"{s} 7: format too", lambda: self.c.call(
            "project_export", publish={"keys": ["wall_loops"]}, format="3mf", path=self.w("both_forms.3mf"),
            silent=True), words="format")
        self.no_file(f"{s} 7", "both_forms.3mf")

        # An index past the preset's variants: the key addresses no element the project has.
        self.t.refused(f"{s} 8: an index past the preset", lambda: self.c.call(
            "project_export", publish={"keys": ["filament_retraction_length#9999"]}, path=self.w("past.3mf"),
            silent=True), words="filament_retraction_length#9999")
        self.no_file(f"{s} 8", "past.3mf")

    def dialog_scenario(self):
        s = "the dialog"
        self.begin(s)

        reply = self.c.call("project_export", publish=True, path=self.w("dialog.3mf"))
        self.t.equal(f"{s} 1: the reply", reply.get("status"), "blocked_by_dialog")
        self.t.equal(f"{s} 1: the dialogs open", [d["title"] for d in dialogs(self.c)], [PUBLISH_DIALOG])
        job = reply["job"]

        # A process row is on the Process tab, which the dialog shows only when its button is picked.
        self.run("widget_click", target={"label": "Process", "within": PUBLISH_DIALOG})
        line = self.part_line("seam_position", "seam_position", f"{s} 2")
        self.t.check(f"{s} 2: the part starts unchecked", "[unchecked]" in line, line)
        self.run("widget_set_value", target={"part": "seam_position"}, value=True)
        line = self.part_line("seam_position", "seam_position", f"{s} 2 after")
        self.t.check(f"{s} 2: the part is checked", "[checked]" in line, line)

        self.run("dialog_answer", dialog={"title": PUBLISH_DIALOG}, button="OK")
        done = self.follow(job)
        self.t.equal(f"{s} 3: the reply's path", normal(done.get("path", "")), normal(self.w("dialog.3mf")))
        # The dialog pre-checks what the project has changed and not saved: wall_loops, set by the start, and
        # seam_position, checked here.
        self.t.equal(f"{s} 3: the published keys", sorted(published(self.w("dialog.3mf"))["keys"]),
                     ["seam_position", "wall_loops"])
        self.t.equal(f"{s} 3: no save dialog", dialogs(self.c), [])

        reply = self.c.call("project_export", publish=True, path=self.w("closed.3mf"))
        self.t.equal(f"{s} 4: the reply", reply.get("status"), "blocked_by_dialog")
        self.run("dialog_answer", dialog={"title": PUBLISH_DIALOG}, button="Close")
        text = self.job_text(reply["job"])
        self.t.check(f"{s} 4: nothing was published", "Nothing was published" in text, text)
        self.no_file(f"{s} 4", "closed.3mf")
        # The dialog's edits are the project's, so Close keeps them.
        self.unchanged(f"{s} 4")

    def run_all(self):
        for name, scenario in [("the start", self.starts_from),
                               ("writing from arguments", self.arguments_scenario),
                               ("the dialog", self.dialog_scenario)]:
            self.t.scenario(name, scenario)
        return self.t.exit_code()


def main():
    client, session = orca_mcp.session_client()
    folder = tempfile.mkdtemp(prefix="orca-publish-")
    code = PublishTest(client, session, folder).run_all()
    if code == 0:
        shutil.rmtree(folder, ignore_errors=True)
    else:
        print(f"the files written are kept in {folder}")
    return code


if __name__ == "__main__":
    sys.exit(main())
