"""Tests for the continuous fiber G-code checker: one broken file per rule, which must fail that rule only."""

import contextlib
import io
import math
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import fibre_check

# Written by the slicer's strand emitter. tests/libslic3r/test_fiber_strand_emitter.cpp keeps it up to date.
REFERENCE = Path(__file__).resolve().parents[2] / "tests" / "data" / "fibreseek_strands.gcode"
SMOOTH_REFERENCE = REFERENCE.with_name("fibreseek_smooth_strands.gcode")
# A folder with G-code from the vendor's slicer, which is not part of the repository.
VENDOR_DIR = os.environ.get("ORCA_FIBRESEEK_VENDOR_GCODE")

LEAD = 1.2
LEAD_AFTER_CUT = 1.8
TAIL = 56.2
MATRIX = 0.05


def broken(gcode, rules="orca"):
    rule_set = fibre_check.RULE_SETS[rules]
    return fibre_check.check_lines(gcode.splitlines(), rule_set).broken_rules(rule_set)


def strand(points):
    """A correct strand along the points. The last segment has to be longer than the tail."""
    def ahead(point, direction, distance):
        return "X%.3f Y%.3f" % (point[0] + direction[0] * distance, point[1] + direction[1] * distance)

    segments = []
    for a, b in zip(points, points[1:]):
        length = math.dist(a, b)
        segments.append((a, ((b[0] - a[0]) / length, (b[1] - a[1]) / length), length))
    start, direction, last_length = segments[-1]
    lines = ["; LAYER:0 [0.200]", "T0", "G0 Z1.2", "M1001 L%d" % (sum(s[2] for s in segments) + 1e-6), "G1 U55 F1500",
             "G0 X%.3f Y%.3f Z0.2 F3000" % points[0],
             "G1 %s U1.2 V0.06 P0.05 F180" % ahead(points[0], segments[0][1], LEAD)]
    for i, (point, along, length) in enumerate(segments):
        if i:
            lines.append("G0 " + ahead(point, along, LEAD))
        laid = length if i + 1 < len(segments) else length - TAIL
        lines.append("G1 %s U%.5f V%.5f P%.5f" % (ahead(point, along, laid + LEAD), laid, laid * MATRIX, MATRIX))
    lines += ["M2800",
              "G0 " + ahead(start, direction, last_length - TAIL + LEAD_AFTER_CUT),
              "G1 %s V%.5f" % (ahead(start, direction, last_length + LEAD), TAIL * MATRIX),
              "M1002"]
    return "\n".join(lines) + "\n"


def smooth_strand(radius, step=3):
    """A strand along a line, a half circle and a line back, around which the nozzle goes without swinging."""
    reach = math.hypot(radius, LEAD)
    ahead = math.atan2(LEAD, radius)
    lines = ["; LAYER:0 [0.200]", "T0", "G0 Z1.2", "M1001 L%d" % (60 + math.pi * radius + 100 + 1e-6), "; Smooth fiber curves",
             "G1 U55 F1500", "G0 X-60 Y0 Z0.2 F3000", "G1 X%.3f Y0 U1.2 V0.06 P0.05 F180" % (LEAD - 60)]

    def feed(x, y, length):
        lines.append("G1 X%.3f Y%.3f U%.5f V%.5f P%.5f" % (x, y, length, length * MATRIX, MATRIX))

    feed(-0.5 + LEAD, 0, 59.5)
    count = 180 // step
    arc = math.radians(step) * radius
    # The nozzle takes up the curve within half a millimetre.
    feed(LEAD, 0, 0.5)
    for i in range(1, count + 1):
        angle = math.radians(i * step) + ahead * min(1, i * arc / 0.5)
        reach_now = reach if i * arc >= 0.5 else math.hypot(radius, LEAD)
        feed(reach_now * math.sin(angle), radius - reach_now * math.cos(angle), arc)
    feed(-0.5 - LEAD, 2 * radius, 0.5)
    feed(-(100 - TAIL) - LEAD, 2 * radius, 100 - TAIL - 0.5)
    lines += ["M2800", "G0 X%.3f Y%.3f" % (-(100 - TAIL) - LEAD_AFTER_CUT, 2 * radius),
              "G1 X%.3f Y%.3f V%.5f" % (-100 - LEAD, 2 * radius, TAIL * MATRIX), "M1002"]
    return "\n".join(lines) + "\n"


class SmoothTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.reference = SMOOTH_REFERENCE.read_text(encoding="utf-8")

    def change(self, old, new):
        self.assertIn(old, self.reference)
        return self.reference.replace(old, new, 1)

    def test_emitted_strands_pass_every_rule(self):
        rules = fibre_check.RULE_SETS["orca"]
        report = fibre_check.check_lines(self.reference.splitlines(), rules)
        self.assertEqual(report.violations, [])
        self.assertEqual(report.strands, 2)
        for rule in fibre_check.RULES:
            self.assertGreater(report.checked[rule], 0, rule)

    def test_wrong_feed_on_a_curve(self):
        self.assertEqual(broken(self.change("V0.03031 U0.63806", "V0.03325 U0.7")), ["R6"])

    def test_fiber_dragged_along_a_curve(self):
        # The strand is then also longer than announced.
        self.assertEqual(broken(self.change("G1 X56.537 Y12.348 V0.03031 U0.63806 P0.0475", "G0 X56.537 Y12.348")), ["R6", "R10"])

    def test_swings_along_a_curve(self):
        swinging = REFERENCE.read_text(encoding="utf-8").replace("M1001 L111\n", "M1001 L111\n; Smooth fiber curves\n")
        self.assertEqual(broken(swinging), ["R6"])

    def test_corner_without_a_swing(self):
        self.assertIn("R6", broken(self.change("G0 X60 Y1.2 F180\n", "")))

    def test_fast_swing(self):
        self.assertEqual(broken(self.change("G0 X60 Y1.2 F180", "G0 X60 Y1.2 F1800")), ["R7"])

    def test_tail_not_laid(self):
        self.assertEqual(broken(self.change("G1 X8.8 Y30 V1.16375 F900\n", "")), ["R4"])

    def test_wrong_announced_length(self):
        self.assertEqual(broken(self.change("M1001 L111", "M1001 L105")), ["R10"])

    def test_curve_too_tight(self):
        self.assertNotIn("R9", broken(smooth_strand(5)))
        self.assertIn("R9", broken(smooth_strand(2)))


class ReferenceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.reference = REFERENCE.read_text(encoding="utf-8")

    def change(self, old, new):
        """The reference with the first occurrence of a text replaced."""
        self.assertIn(old, self.reference)
        return self.reference.replace(old, new, 1)

    def test_emitted_strands_pass_every_rule(self):
        rules = fibre_check.RULE_SETS["orca"]
        report = fibre_check.check_lines(self.reference.splitlines(), rules)
        self.assertEqual(report.violations, [])
        self.assertEqual(report.strands, 2)
        for rule in fibre_check.RULES:
            self.assertGreater(report.checked[rule], 0, rule)

    def test_extrusion_below_the_layer(self):
        self.assertEqual(broken(self.change("G0 Z1 F600\nG1 X25", "G0 Z0 F600\nG1 X25")), ["R1"])

    def test_restart_too_short(self):
        self.assertEqual(broken(self.change("U55 ;", "U50 ;")), ["R2"])

    def test_restart_too_close_to_the_layer(self):
        self.assertEqual(broken(self.change("G0 Z2 F600", "G0 Z1.5 F600")), ["R2"])

    def test_two_cuts(self):
        self.assertEqual(broken(self.change("M2800\n", "M2800\nM2800\n")), ["R3"])

    def test_fiber_fed_after_the_cut(self):
        self.assertEqual(broken(self.change("G1 X0 Y19.4 V0.16625", "G1 X0 Y19.4 V0.16625 U5 P0.03325")), ["R3"])

    def test_missing_cut(self):
        self.assertIn("R3", broken(self.change("M2800\n", "")))

    def test_tail_not_laid(self):
        self.assertEqual(broken(self.change("G1 X6.8 Y0 V0.16625\nG1 X31.2 Y0 V0.83125 F900\n", "")), ["R4"])

    def test_fiber_pulled_back(self):
        self.assertEqual(broken(self.change("M2800\n", "G1 U-1 F600\nM2800\n")), ["R5"])

    def test_nozzle_off_the_lead_at_a_corner(self):
        self.assertEqual(broken(self.change("G0 X60 Y1.2 F180", "G0 X60 Y1.12 F180")), ["R6"])

    def test_corner_without_a_swing(self):
        self.assertIn("R6", broken(self.change("G0 X60 Y1.2 F180\n", "")))

    def test_fast_swing(self):
        self.assertEqual(broken(self.change("G0 X60 Y1.2 F180", "G0 X60 Y1.2 F1800")), ["R7"])

    def test_wrong_announced_length(self):
        self.assertEqual(broken(self.change("M1001 L200", "M1001 L190")), ["R10"])

    def test_wrong_matrix_feed(self):
        self.assertEqual(broken(self.change("V0.2375 U5", "V0.3 U5")), ["R11"])

    def test_tool_change_without_lift(self):
        self.assertEqual(broken(self.change("G0 Z6 F600\nT1", "T1")), ["R12"])

    def test_fiber_fed_by_the_plastic_tool(self):
        self.assertEqual(broken(self.change("T0\n", "T1\n")), ["R12"])

    def test_extruder_mode_command(self):
        self.assertEqual(broken(self.change("T0\n", "T0\nSET_EXTRUDER_MODE MODE=1\n")), ["R12"])

    def test_fiber_fed_while_standing(self):
        swing = "G0 X60 Y1.2 F180\n"
        self.assertEqual(broken(self.change(swing, swing + "G1 X60 Y1.2 V0.02375 U0.5 P0.0475\n")), ["R13"])

    def test_violations_name_the_line(self):
        gcode = self.change("M1001 L200", "M1001 L190")
        report = fibre_check.check_lines(gcode.splitlines(), fibre_check.RULE_SETS["orca"])
        self.assertEqual([v.line for v in report.violations], [gcode.splitlines().index("M1001 L190") + 1])

    def test_exit_codes(self):
        with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()) as out, \
                contextlib.redirect_stderr(io.StringIO()):
            bad = Path(folder) / "bad.gcode"
            bad.write_text(self.change("M1001 L200", "M1001 L190"), encoding="utf-8")
            self.assertEqual(fibre_check.main([str(REFERENCE)]), 0)
            self.assertEqual(fibre_check.main([str(REFERENCE), str(bad)]), 1)
            self.assertEqual(fibre_check.main([str(Path(folder) / "missing.gcode")]), 2)
        self.assertIn("R10", out.getvalue())


class StrandShapeTests(unittest.TestCase):
    def test_lone_right_angle_passes(self):
        self.assertEqual(broken(strand([(0, 0), (30, 0), (30, 80)])), [])

    def test_little_fiber_before_the_cut(self):
        gcode = strand([(0, 0), (TAIL + 15, 0)])
        self.assertEqual(broken(gcode), ["R8"])
        self.assertEqual(broken(gcode, "vendor"), [])

    def test_tight_turn_back(self):
        gcode = strand([(0, 0), (30, 0), (30, 1), (-40, 1)])
        self.assertEqual(broken(gcode), ["R9"])
        self.assertEqual(broken(gcode, "vendor"), [])

    def test_sharp_lone_corner(self):
        self.assertEqual(broken(strand([(0, 0), (30, 0), (-30, 40)])), ["R9"])


@unittest.skipUnless(VENDOR_DIR, "ORCA_FIBRESEEK_VENDOR_GCODE does not name a folder with vendor files")
class VendorFileTests(unittest.TestCase):
    def test_vendor_files_pass(self):
        files = sorted(Path(VENDOR_DIR).rglob("*.gcode"))
        self.assertTrue(files)
        rules = fibre_check.RULE_SETS["vendor"]
        for path in files:
            with self.subTest(path.name), open(path, encoding="utf-8", errors="replace") as lines:
                self.assertEqual(fibre_check.check_lines(lines, rules).broken_rules(rules), [])


if __name__ == "__main__":
    unittest.main()
