#!/usr/bin/env python3
"""Tests for scripts/profile_library.py (stdlib unittest, no external deps).

Run from the repo root:  python3 -m unittest discover -s scripts/tests -t scripts
"""

import contextlib
import copy
import gzip
import io
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.abspath(os.path.join(os.path.dirname(__file__), "..")))

import profile_library as pl  # noqa: E402

FIXTURE = os.path.join(os.path.dirname(__file__), "profile_library_fixture.json")
COMMIT = "0123456789abcdef0123456789abcdef01234567"


def raw_export():
    """Two models: M1 with a nozzle-limited product, M2 with two presets on one nozzle that accept
    different products and that both leave out one generic."""
    return {
        "bundles": {"V": "1.0.0.0", "OrcaFilamentLibrary": "2.0.0.0"},
        "filaments": {
            "OFgenAAA": {"vendor": "Generic", "name": "Generic PLA", "type": "PLA"},
            "OFgenBBB": {"vendor": "Generic", "name": "Generic PETG", "type": "PETG"},
            "OFvnd111": {"vendor": "V", "name": "V PLA", "type": "PLA"},
            "OFvnd222": {"vendor": "V", "name": "V PETG", "type": "PETG"},
            "OFvndCCC": {"vendor": "V", "name": "V PLA-CF", "type": "PLA-CF"},
        },
        "everywhere": ["OFgenBBB", "OFgenAAA"],
        "models": {
            "M1": {"vendor": "V", "model_id": "v-m1", "nozzles": ["0.4", "0.6"]},
            "M2": {"vendor": "V", "model_id": "v-m2", "nozzles": ["0.4"]},
        },
        "printers": [
            {"preset": "M1 0.4", "model": "M1", "nozzle": "0.4", "filaments": ["OFgenAAA", "OFgenBBB", "OFvnd111"]},
            {"preset": "M1 0.6", "model": "M1", "nozzle": "0.6", "filaments": ["OFgenAAA", "OFgenBBB", "OFvnd111", "OFvndCCC"]},
            {"preset": "M2 0.4", "model": "M2", "nozzle": "0.4", "filaments": ["OFgenAAA", "OFvnd222"]},
            {"preset": "M2 0.4 mirror", "model": "M2", "nozzle": "0.4", "filaments": ["OFgenAAA", "OFvnd111"]},
        ],
    }


def fold(raw=None, channel="nightly", tag=None):
    return pl.fold(raw or raw_export(), channel, "2.6.0-dev", COMMIT, tag)


class FoldTest(unittest.TestCase):
    def test_own_products_nozzle_limits_and_hidden_generics(self):
        models = fold()["printer_models"]
        self.assertEqual(models["M1"]["filaments"], ["OFvnd111", "OFvndCCC"])
        self.assertEqual(models["M1"]["nozzle_limits"], {"OFvndCCC": ["0.6"]})
        self.assertEqual(models["M1"]["hidden"], [])
        self.assertEqual(models["M2"]["hidden"], ["OFgenBBB"])

    def test_presets_on_one_model_and_nozzle_are_united(self):
        m2 = fold()["printer_models"]["M2"]
        self.assertEqual(m2["filaments"], ["OFvnd111", "OFvnd222"])
        self.assertEqual(m2["nozzle_limits"], {})

    def test_the_folded_file_decodes_to_every_answer(self):
        doc = fold()
        lib = pl.Library(doc)
        self.assertEqual(lib.fits_model("M1", "0.4"), {"OFgenAAA", "OFgenBBB", "OFvnd111"})
        self.assertEqual(lib.fits_model("M1", "0.6"), {"OFgenAAA", "OFgenBBB", "OFvnd111", "OFvndCCC"})
        self.assertEqual(lib.fits_model("M2", "0.4"), {"OFgenAAA", "OFvnd111", "OFvnd222"})
        self.assertIsNone(lib.fits_model("M2", "0.6"))

    def test_the_round_trip_catches_a_wrong_fold(self):
        doc = fold()
        doc["printer_models"]["M1"]["nozzle_limits"] = {}
        with self.assertRaisesRegex(pl.LibraryError, "round trip failed for M1 at 0.4"):
            pl.check_round_trip(doc, pl.answers_by_model(raw_export()))

    def test_source_and_contents(self):
        doc = fold(channel="release", tag="v2.5.3")
        self.assertEqual(doc["schema"], pl.SCHEMA)
        self.assertNotIn("version", doc)
        self.assertEqual(doc["source"]["tag"], "v2.5.3")
        self.assertEqual(doc["source"]["commit"], COMMIT)
        self.assertEqual(doc["everywhere"], ["OFgenAAA", "OFgenBBB"])
        self.assertNotIn("tag", fold()["source"])

    def test_a_release_file_needs_a_tag_and_nightly_takes_none(self):
        with self.assertRaises(pl.LibraryError):
            fold(channel="release")
        with self.assertRaises(pl.LibraryError):
            fold(tag="v2.5.3")

    def test_an_export_naming_an_unknown_filament_is_refused(self):
        raw = raw_export()
        raw["printers"][0]["filaments"].append("OFmissing")
        with self.assertRaisesRegex(pl.LibraryError, "OFmissing"):
            fold(raw)


class HashAndOutputTest(unittest.TestCase):
    def test_the_same_data_gives_the_same_hash_and_bytes(self):
        reordered = raw_export()
        reordered["filaments"] = dict(reversed(list(reordered["filaments"].items())))
        reordered["printers"].reverse()
        a, b = fold(), fold(reordered)
        self.assertEqual(a["source"]["data_hash"], b["source"]["data_hash"])
        self.assertEqual(pl.dumps(a), pl.dumps(b))
        self.assertEqual(pl.gzip_bytes(pl.dumps(a)), pl.gzip_bytes(pl.dumps(b)))

    def test_the_hash_leaves_out_version_and_source(self):
        doc = fold()
        other = copy.deepcopy(doc)
        other["version"] = "9.9.9_209901010000"
        other["source"]["commit"] = "f" * 40
        self.assertEqual(pl.data_hash(doc), pl.data_hash(other))
        other["filaments"]["OFvnd111"]["name"] = "Renamed"
        self.assertNotEqual(pl.data_hash(doc), pl.data_hash(other))

    def test_output_is_sorted_with_one_entry_per_line(self):
        text = pl.dumps(fold())
        self.assertEqual(json.loads(text), fold())
        self.assertIn('    "OFgenAAA": {"name": "Generic PLA", "type": "PLA", "vendor": "Generic"},\n', text)
        self.assertLess(text.index('"channel"'), text.index('"everywhere"'))

    def test_gzip_has_a_fixed_header(self):
        data = pl.gzip_bytes("{}\n")
        self.assertEqual(data[4:8], b"\0\0\0\0")  # mtime 0
        self.assertEqual(gzip.decompress(data), b"{}\n")


class ChangedTest(unittest.TestCase):
    def test_no_current_file_is_a_change(self):
        self.assertTrue(pl.changed(fold(), None))

    def test_identical_data_is_no_change(self):
        self.assertFalse(pl.changed(fold(), fold()))

    def test_other_data_is_a_change(self):
        raw = raw_export()
        raw["filaments"]["OFvnd111"]["name"] = "V PLA+"
        self.assertTrue(pl.changed(fold(raw), fold()))

    def test_a_new_stable_tag_is_a_change_with_the_same_data(self):
        old, new = fold(channel="release", tag="v2.5.3"), fold(channel="release", tag="v2.5.4")
        self.assertEqual(old["source"]["data_hash"], new["source"]["data_hash"])
        self.assertTrue(pl.changed(new, old))
        self.assertFalse(pl.changed(new, new))


class StampTest(unittest.TestCase):
    def test_the_version_is_the_current_minute(self):
        self.assertEqual(pl.next_version("2.6.0-dev", "", "202612041506"), "2.6.0_202612041506")
        self.assertEqual(pl.next_version("2.6.0-dev", "2.6.0_202612041400", "202612041506"), "2.6.0_202612041506")

    def test_a_same_minute_recorded_stamp_moves_the_version_one_minute_on(self):
        self.assertEqual(pl.next_version("2.6.0-dev", "2.6.0_202612041506", "202612041506"), "2.6.0_202612041507")

    def test_a_recorded_stamp_ahead_of_the_clock_still_moves_the_version_on(self):
        self.assertEqual(pl.next_version("2.6.0", "2.5.3_202612312359", "202612041506"), "2.6.0_202701010000")

    def test_stamping_changes_only_the_version(self):
        doc = fold()
        stamped = pl.stamp(doc, "", "202612041506")
        self.assertEqual(stamped["version"], "2.6.0_202612041506")
        self.assertEqual({k: v for k, v in stamped.items() if k != "version"}, doc)
        self.assertEqual(pl.data_hash(stamped), doc["source"]["data_hash"])

    def test_stamping_refuses_a_stale_hash(self):
        doc = fold()
        doc["filaments"]["OFvnd111"]["name"] = "edited after folding"
        with self.assertRaises(pl.LibraryError):
            pl.stamp(doc, "", "202612041506")

    def test_a_bad_recorded_version_is_refused(self):
        with self.assertRaises(pl.LibraryError):
            pl.next_version("2.6.0", "2.6.0-202612041506", "202612041506")


class FixtureTest(unittest.TestCase):
    """The shared fixture's cases, read by this script's reader."""

    @classmethod
    def setUpClass(cls):
        with open(FIXTURE, encoding="utf-8") as f:
            cls.fixture = json.load(f)
        cls.libs = {name: pl.Library(doc) for name, doc in cls.fixture["libraries"].items()}

    def test_the_fixture_hashes_are_the_data_hashes(self):
        for name, doc in self.fixture["libraries"].items():
            self.assertEqual(doc["source"]["data_hash"], pl.data_hash(doc), name)

    def test_filament_lookups(self):
        for case in self.fixture["cases"]["filament"]:
            self.assertEqual(pl.lookup_filament(self.libs, case["order"], case["id"]), case["expect"], case)

    def test_model_lookups(self):
        for case in self.fixture["cases"]["model"]:
            self.assertEqual(pl.lookup_model(self.libs, case["order"], case["model_id"]), case["expect"], case)

    def test_fits(self):
        for case in self.fixture["cases"]["fits"]:
            got = pl.lookup_fits(self.libs, case["order"], case["model_id"], case["nozzle"])
            want = case["expect"]
            self.assertEqual({k: v for k, v in got.items() if k != "filaments"},
                             {k: v for k, v in want.items() if k != "filaments"}, case)
            self.assertEqual(set(got.get("filaments", [])), set(want.get("filaments", [])), case)

    def test_the_model_list(self):
        got = pl.model_list(self.libs["nightly"], self.libs["release"])
        self.assertEqual(sorted(map(tuple, got)), sorted(map(tuple, self.fixture["cases"]["models"]["expect"])))

    def test_refusals(self):
        for case in self.fixture["cases"]["refuse"]:
            with self.assertRaises(pl.LibraryError, msg=case["why"]):
                pl.Library(case["library"])


class CommandLineTest(unittest.TestCase):
    def run_main(self, argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            code = pl.main(argv)
        return code, dict(line.split("=", 1) for line in out.getvalue().splitlines() if "=" in line)

    def test_fold_then_stamp(self):
        with tempfile.TemporaryDirectory() as tmp:
            raw, folded, gz = (os.path.join(tmp, n) for n in ("raw.json", "folded.json", "lib.json.gz"))
            with open(raw, "w", encoding="utf-8") as f:
                json.dump(raw_export(), f)
            code, out = self.run_main(["fold", "--raw", raw, "--channel", "nightly", "--orca-version", "2.6.0-dev",
                                       "--commit", COMMIT, "--out", folded])
            self.assertEqual((code, out["changed"]), (0, "true"))

            code, out = self.run_main(["stamp", "--in", folded, "--recorded", "2.6.0_202612041506", "--now",
                                       "202612041506", "--out", gz])
            self.assertEqual((code, out["version"]), (0, "2.6.0_202612041507"))
            published = pl.read_document(gz)
            self.assertEqual(published["version"], "2.6.0_202612041507")

            code, out = self.run_main(["fold", "--raw", raw, "--channel", "nightly", "--orca-version", "2.6.0-dev",
                                       "--commit", COMMIT, "--current", gz, "--out", folded])
            self.assertEqual((code, out["changed"]), (0, "false"))

    def test_an_error_exits_non_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            raw = os.path.join(tmp, "raw.json")
            with open(raw, "w", encoding="utf-8") as f:
                json.dump(raw_export(), f)
            code, _ = self.run_main(["fold", "--raw", raw, "--channel", "release", "--orca-version", "2.5.3",
                                     "--commit", COMMIT, "--out", os.path.join(tmp, "x.json")])
            self.assertEqual(code, 1)


if __name__ == "__main__":
    unittest.main()
