"""Plugin contract checks with a fake host; no printer or socket is used.

Run with: python3 -m unittest discover -s tests/plugins -p 'test_tmt_planner.py'
"""
import importlib.util
import json
from pathlib import Path
import sys
import types
import unittest
from unittest.mock import Mock, patch


class PlannerTest(unittest.TestCase):
    def setUp(self):
        self.network = patch("socket.socket", side_effect=AssertionError("Network is forbidden in this test"))
        self.network.start()
        self.addCleanup(self.network.stop)
        self.host = types.SimpleNamespace(
            production_snapshot=Mock(return_value={"production": {"parts": []}}),
            production_color_options=Mock(return_value=True),
            production_rescan=Mock(), production_cancel_rescan=Mock(),
            production_update=Mock(), production_plan=Mock(), production_arrange=Mock(),
            production_open_step=Mock(), production_unlock_plates=Mock(),
            ui=types.SimpleNamespace(create_dock_panel=Mock()))
        orca = types.SimpleNamespace(host=self.host, base=object, plugin=lambda cls: cls,
                                    pages=types.SimpleNamespace(PagesPluginCapabilityBase=object),
                                    ExecutionResult=types.SimpleNamespace(success=lambda text: text, skipped=lambda text: text))
        path = Path(__file__).resolve().parents[2] / "plugins" / "tmt_planner.py"
        spec = importlib.util.spec_from_file_location("tmt_planner_test", path)
        self.module = importlib.util.module_from_spec(spec)
        with patch.dict(sys.modules, {"orca": orca}):
            spec.loader.exec_module(self.module)
        self.plugin = self.module.TMTPlanner()
        self.plugin.post_message = Mock()
        self.expected = {"model_id": 7, "project_id": "tmt", "revision": 8,
                         "context_token": "project-settings", "fleet_token": "loaded-filaments"}

    def test_refresh_never_opens_a_connection_or_changes_progress(self):
        self.plugin.on_message({"command": "refresh"})
        self.host.production_rescan.assert_not_called()
        self.host.production_update.assert_not_called()
        self.host.production_plan.assert_not_called()
        self.assertIn("snapshot", self.plugin.post_message.call_args.args[0])

    def test_rescan_and_unload_are_explicit(self):
        self.plugin.on_message({"command": "rescan"})
        self.host.production_rescan.assert_called_once_with()
        self.plugin.on_unload()
        self.host.production_cancel_rescan.assert_called_once_with()

    def test_unlock_uses_the_open_project_guard_and_refreshes_the_planner(self):
        self.plugin.on_message({"command": "unlock", "expected": self.expected})
        self.host.production_unlock_plates.assert_called_once_with("project-settings", 7)
        self.host.production_arrange.assert_not_called()
        self.host.production_rescan.assert_not_called()
        reply = self.plugin.post_message.call_args.args[0]
        self.assertTrue(reply["snapshot"]["can_unlock_plates"])
        self.assertEqual(reply["notice"], "Plates unlocked.")

    def test_result_correction_keeps_the_original_guard_and_quantities(self):
        self.plugin.on_message({"command": "review", "run_id": "attempt-1",
                                "quantities": {"wheel": 1, "pin": 0}, "expected": self.expected})
        request = json.loads(self.host.production_update.call_args.args[0])
        self.assertEqual(request, {**self.expected, "command": "review", "run_id": "attempt-1",
                                   "quantities": {"wheel": 1, "pin": 0}})

    def test_plan_forwards_only_the_approved_colors_and_overrides(self):
        approvals = [{"material": "PLA", "wanted": "#FF0000", "loaded": "#F00000"}]
        self.plugin.on_message({"command": "plan", "expected": self.expected,
                                "approvals": approvals, "overrides": {"wheel": "printer-b"}})
        request = json.loads(self.host.production_plan.call_args.args[0])
        self.assertEqual(request, {**self.expected, "approvals": approvals, "overrides": {"wheel": "printer-b"}})
        self.host.production_update.assert_not_called()

    def test_stale_result_error_is_shown_without_retrying(self):
        self.host.production_update.side_effect = RuntimeError("The project or its progress changed.")
        self.plugin.on_message({"command": "target", "part_key": "wheel", "quantity": 2,
                                "expected": self.expected})
        self.host.production_update.assert_called_once()
        self.assertIn("progress changed", self.plugin.post_message.call_args.args[0]["error"])

    def test_old_hosts_receive_a_compatibility_message(self):
        del self.host.production_snapshot
        self.plugin.on_message({"command": "refresh"})
        self.assertIn("updated Porca", self.plugin.post_message.call_args.args[0]["error"])

    def test_invalid_message_cannot_change_progress(self):
        for message in (None, [], {"command": "print"}, {"command": "target"}):
            self.plugin.on_message(message)
            self.assertIn("error", self.plugin.post_message.call_args.args[0])
        self.host.production_update.assert_not_called()

    def test_page_loading_does_not_read_printers_or_start_work(self):
        self.assertEqual(self.plugin.get_name(), "TMT Planner")
        self.assertIn("TMT planner", self.plugin.get_ui())
        self.host.production_snapshot.assert_not_called()
        self.host.production_rescan.assert_not_called()
        self.host.ui.create_dock_panel.assert_not_called()

    def test_page_refresh_reads_the_current_project(self):
        self.host.production_snapshot.side_effect = [
            {"production": {"model_id": 7, "parts": []}},
            {"production": {"model_id": 8, "parts": []}}]
        self.plugin.on_message({"command": "refresh"})
        self.plugin.on_message({"command": "refresh"})
        messages = [call.args[0]["snapshot"] for call in self.plugin.post_message.call_args_list]
        self.assertEqual([m["production"]["model_id"] for m in messages], [7, 8])
        self.host.production_update.assert_not_called()

    def test_guidance_follows_real_progress_without_starting_work(self):
        part = {"key": "wheel", "required": 2, "usable": 0, "outstanding": 0, "remaining": 2}
        snapshot = {"production": {"parts": []}, "objects": []}
        guide = lambda: self.module.next_step(snapshot)
        self.assertEqual(guide()["action"], "open")
        snapshot["objects"] = [{"printable": True, "instances": [
            {"printable": True, "production_id": "wheel"}]}]
        self.assertEqual(guide()["action"], "save")
        snapshot["production"]["saved"] = True
        self.assertEqual(guide()["action"], "devices")
        snapshot["production"].update(project_id="tmt", parts=[part])
        self.assertEqual(guide()["action"], "devices")
        snapshot["printers"] = [{"connected": True, "destination": "printer", "state": "rescan", "filaments": []}]
        self.assertEqual(guide()["action"], "arrange")
        snapshot["scanning"] = True
        self.assertEqual(guide()["action"], "cancel")
        snapshot["scanning"] = False
        snapshot["printers"][0].update(state="reported", filaments=[{"material": "PLA"}])
        self.assertEqual(guide()["action"], "arrange")
        part.update(outstanding=2, remaining=0)
        self.assertEqual(guide()["action"], "history")
        self.assertIn("when they finish", guide()["title"])
        part.update(outstanding=0, usable=2)
        self.assertEqual(guide()["action"], "save")
        # A rejected piece returns directly to planning, without resetting progress.
        part.update(usable=1, remaining=1)
        self.assertEqual(guide()["action"], "arrange")
        self.host.production_rescan.assert_not_called()
        self.host.production_update.assert_not_called()

    def test_unsupported_or_unsaved_printers_do_not_offer_a_pointless_rescan(self):
        snapshot = {"production": {"saved": True, "project_id": "tmt", "parts": [
            {"key": "wheel", "required": 1, "remaining": 1}]}, "printers": [
            {"connected": True, "state": "unavailable", "destination": "printer"}, {"connected": True, "state": "reported"},
            {"connected": False, "state": "reported", "destination": "old", "filaments": [{"material": "PLA"}]}]}
        self.assertEqual(self.module.next_step(snapshot)["action"], "devices")

    def test_existing_shared_project_can_arrange_and_enable_its_plates_in_one_action(self):
        snapshot = {"production": {"saved": True, "project_id": "tmt", "independent_setups": False,
                                    "parts": [{"key": "wheel", "required": 1, "remaining": 1}]}}
        snapshot["printers"] = [{"connected": True, "destination": "one", "state": "reported",
                                 "filaments": [{"material": "PLA"}]}]
        guide = self.module.next_step(snapshot)
        self.assertEqual(guide["action"], "arrange")
        self.plugin.on_message({"command": guide["action"], "expected": self.expected})
        self.assertEqual(json.loads(self.host.production_arrange.call_args.args[0])["revision"], 8)
        self.host.production_plan.assert_not_called()

    def test_increasing_target_keeps_original_on_its_pending_plate(self):
        part = {"key": "wheel", "required": 2, "outstanding": 1, "remaining": 1}
        snapshot = {"production": {"saved": True, "project_id": "tmt", "parts": [part]}}
        self.assertEqual(self.module.next_step(snapshot)["action"], "history")
        part.update(outstanding=0, remaining=2)
        self.assertEqual(self.module.next_step(snapshot)["action"], "devices")

    def test_arrangement_includes_new_parts_without_an_extra_count_button(self):
        snapshot = {"production": {"saved": True, "project_id": "tmt", "parts": [
            {"key": "wheel", "required": 1, "remaining": 1}]}, "objects": [
            {"printable": True, "instances": [{"printable": True, "production_id": "new"}]}]}
        snapshot["printers"] = [{"connected": True, "destination": "one", "state": "rescan"}]
        self.assertEqual(self.module.next_step(snapshot)["action"], "arrange")
        snapshot["objects"][0]["instances"] = [{"printable": True, "production_id": "wheel"}] * 2
        self.assertEqual(self.module.next_step(snapshot)["action"], "arrange")

    def test_zero_targets_do_not_claim_the_project_was_completed(self):
        snapshot = {"production": {"saved": True, "project_id": "tmt", "parts": [
            {"key": "wheel", "required": 0, "remaining": 0}]}}
        self.assertEqual(self.module.next_step(snapshot)["action"], "parts")

    def test_navigation_uses_the_originating_project_and_does_not_print(self):
        self.plugin.on_message({"command": "navigate", "destination": "prepare",
                                "expected": self.expected, "request_id": 12})
        self.host.production_open_step.assert_called_once_with("prepare", 7)
        self.host.production_plan.assert_not_called()
        self.host.production_update.assert_not_called()
        self.assertEqual(self.plugin.post_message.call_args.args[0]["request_id"], 12)

    def test_action_responses_identify_success_and_errors_for_the_waiting_page(self):
        message = {"command": "review", "run_id": "attempt", "quantities": {"wheel": 1},
                   "expected": self.expected, "request_id": 4}
        self.plugin.on_message(message)
        self.assertEqual(self.plugin.post_message.call_args.args[0]["command"], "review")
        self.assertNotIn("request_id", json.loads(self.host.production_update.call_args.args[0]))
        self.host.production_update.side_effect = RuntimeError("Progress changed")
        self.plugin.on_message(message)
        self.assertEqual(self.plugin.post_message.call_args.args[0],
                         {"command": "review", "request_id": 4, "error": "Progress changed"})

    def test_color_choices_exclude_completed_parts_and_unreported_printers(self):
        filament = {"used": True, "type": "PLA", "colour": "#FF0000"}
        printer = {"name": "One", "destination": "one", "connected": True, "state": "reported",
                   "filaments": [{"material": "PLA", "color": "#F00000"},
                                 {"material": "PETG", "color": "#F00000"}]}
        snapshot = {"production": {"parts": [{"key": "wheel", "remaining": 1}]},
                    "objects": [{"printable": True, "instances": [
                        {"printable": True, "production_id": "wheel", "plate": 1}]}],
                    "plates": [{"plate": 1, "filaments": [filament, filament]},
                               {"plate": 2, "filaments": [{**filament, "colour": "#00FF00"}]}],
                    "printers": [printer, {**printer, "name": "Two"},
                                 {**printer, "name": "Stale", "state": "stale"},
                                 {**printer, "name": "Unsaved", "destination": ""}]}
        requirements, choices = self.module.filament_choices(snapshot, lambda *_: True)
        self.assertEqual(requirements, [{"material": "PLA", "color": "#FF0000", "exact": []}])
        self.assertEqual(choices, [{"material": "PLA", "wanted": "#FF0000", "loaded": "#F00000",
                                    "printers": ["One", "Two"], "nearby": True}])
        snapshot["production"]["parts"][0]["outstanding"] = 1
        self.assertEqual(self.module.filament_choices(snapshot, lambda *_: True), ([], []))

    def test_required_colors_show_exact_spools_and_explicit_same_material_alternatives(self):
        snapshot = {
            "production": {"parts": [{"key": "wheel", "remaining": 1}]},
            "objects": [{"printable": True, "instances": [
                {"plate": 1, "printable": True, "production_id": "wheel"}]}],
            "plates": [{"plate": 1, "filaments": [
                {"used": True, "type": "PETG", "colour": "#5e43b7"},
                {"used": True, "type": "TPU", "colour": "#F55A74"}]}],
            "printers": [{"name": "One", "connected": True, "state": "reported", "destination": "one", "filaments": [
                {"material": "PETG", "color": "5e43b7ff"},
                {"material": "PETG", "color": "#A03CF7"},
                {"material": "TPU", "color": "F55A7400"}]}],
        }
        requirements, choices = self.module.filament_choices(snapshot, lambda *_: False)
        self.assertEqual(requirements, [{"material": "PETG", "color": "#5E43B7", "exact": ["One"]},
                                        {"material": "TPU", "color": "#F55A74", "exact": []}])
        self.assertEqual(choices, [{"material": "PETG", "wanted": "#5E43B7", "loaded": "#A03CF7",
                                    "printers": ["One"], "nearby": False}])


if __name__ == "__main__":
    unittest.main()
