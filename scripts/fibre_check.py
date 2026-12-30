#!/usr/bin/env python3
"""Check G-code with continuous fiber for the FibreSeeker 3 before it goes near a printer.

    fibre_check.py [--rules orca|vendor] [--max-listed N] FILE...

The checker only reads the file. It works out from the moves alone where the fiber ends up and reports every
broken rule with its line number. It shares no code with the slicer, so both would have to be wrong in the same
way for a mistake to pass.

    R1  no extrusion below the current layer
    R2  every strand restarts with 55 mm of fiber, fed well above the layer
    R3  every strand is cut exactly once, and no fiber is fed after the cut
    R4  the tail left in the head at the cut is laid along the path: 55 to 57.5 mm without fiber feed
    R5  fiber is never pulled back
    R6  the nozzle leads the fiber: undoing the lead gives a path without gaps
    R7  the nozzle swings slowly around sharp corners
    R8  enough fiber is laid before the cut to anchor the strand
    R9  the path does not bend too tightly
    R10 M1001 announces the length of the strand
    R11 matrix feed is the fiber feed times the P word
    R12 fiber is fed by T0 only, the head is lifted for tool changes, SET_EXTRUDER_MODE is not used
    R13 no fiber is fed while the nozzle stands still, except for the restart

A strand with the comment "; Smooth fiber curves" is laid without swinging the nozzle at each joint of a curve. There the
fiber is followed like a rope behind the nozzle. All rules hold for the fiber itself, and R6 becomes: the fiber fed in each
move is as long as what it lays, and the nozzle swings only at sharp corners, without dragging the fiber along.

Rule set "orca" is for our own output. "vendor" is for files of the vendor's slicer: shorter strands pass, tight
bends are only counted, and up to 3 % of the joints, swings and strands (at least one) may miss R6, R7 and R10.

Exit code: 0 all files pass, 1 a rule is broken, 2 a file cannot be read.
"""

import argparse
import json
import math
import re
import sys
from collections import Counter, namedtuple

RULES = ["R%d" % i for i in range(1, 14)]

RESTART_LENGTH = 55.0
MIN_RESTART_HEIGHT = 0.8
TAIL_LENGTH = (55.0, 57.5)
JOINT_TOLERANCE = 0.05
SHARP_TURN = math.radians(15)
MAX_SWING_SPEED = 8.0
MIN_RADIUS = 2.5
MAX_LONE_CORNER = math.radians(100.5)
STRAIGHT_BESIDE_CORNER = 5.0
MIN_TOOL_CHANGE_LIFT = 1.0
# Smooth strands: how the fiber is followed, what may go wrong at a swing, and how well the feed has to match.
SMOOTH_TAG = "; Smooth fiber curves"
FOLLOW_STEP = 0.05
MAX_DRAG = 0.02
MIN_SWING_TURN = math.radians(10)
MAX_FEED_ERROR = (0.01, 0.02)
MAX_FEED_DRIFT = (0.05, 0.0005)
# G-code coordinates have three decimals.
ROUNDING = 0.001

RuleSet = namedtuple("RuleSet", "min_length_before_cut allowed_share report_only")
RULE_SETS = {
    "orca": RuleSet(20.0, {}, set()),
    "vendor": RuleSet(13.0, {"R6": 0.03, "R7": 0.03, "R10": 0.03}, {"R9"}),
}

# How far the nozzle leads the fiber before and after the cut, and the cut distance setting. Files of the
# vendor's slicer carry their own values.
Head = namedtuple("Head", "lead lead_after_cut cut_distance")
DEFAULT_HEAD = Head(1.2, 1.8, 58.0)

Violation = namedtuple("Violation", "rule line text")

WORD = re.compile(r"([A-Z])\s*([-+]?(?:\d+\.?\d*|\.\d+))")
LAYER = re.compile(r"; LAYER:\d+ \[([\d.]+)\]")


class Move:
    __slots__ = ("line", "x0", "y0", "x", "y", "z", "u", "v", "p", "speed", "after_cut", "length")

    def __init__(self, line, x0, y0, x, y, z, words, speed, after_cut):
        self.line = line
        self.x0, self.y0, self.x, self.y, self.z = x0, y0, x, y, z
        self.u, self.v, self.p = words.get("U", 0.0), words.get("V", 0.0), words.get("P")
        self.speed = speed
        self.after_cut = after_cut
        self.length = math.hypot(x - x0, y - y0)

    def feeds(self):
        return self.u > 0 or self.v > 0

    def direction(self):
        return ((self.x - self.x0) / self.length, (self.y - self.y0) / self.length)


class Strand:
    def __init__(self, line, budget):
        self.line = line
        self.budget = budget
        self.moves = []
        self.cut_lines = []
        self.smooth = False


class Report:
    def __init__(self):
        self.violations = []
        # How often each rule was looked at, to judge the share that may fail.
        self.checked = Counter()
        self.strands = 0

    def check(self, rule, good, line, text):
        self.checked[rule] += 1
        if not good:
            self.violations.append(Violation(rule, line, text))

    def broken_rules(self, rules):
        counts = Counter(v.rule for v in self.violations)

        def allowed(rule):
            share = rules.allowed_share.get(rule, 0)
            return max(1, share * self.checked[rule]) if share else 0

        return [r for r in RULES if counts[r] > allowed(r) and r not in rules.report_only]


def turn_between(a, b):
    return abs(math.atan2(a[0] * b[1] - a[1] * b[0], a[0] * b[0] + a[1] * b[1]))


def head_from_session(text):
    """The vendor's slicer stores its settings in a comment."""
    try:
        extruder = json.loads(text)["CurrentSessionCSEMs"][0]["ExtruderC"]
        return Head(float(extruder["NozzleContactRadius"]), float(extruder["NozzleContactRadiusExtended"]), float(extruder["CutDistance"]))
    except (ValueError, KeyError, IndexError, TypeError):
        return None


def read(lines, report):
    """Follow the machine state, check what needs no strand, and collect the strands and the head geometry."""
    strands = []
    head = DEFAULT_HEAD
    strand = None
    x = y = z = feedrate = 0.0
    layer = None
    tool = None
    last_extruded_z = None
    relative = False
    for number, raw in enumerate(lines, 1):
        raw = raw.strip()
        if raw.startswith(";"):
            match = LAYER.match(raw)
            if match:
                layer = float(match.group(1))
            elif raw == SMOOTH_TAG and strand is not None:
                strand.smooth = True
            elif raw.startswith("; SESSION: "):
                head = head_from_session(raw[len("; SESSION: "):]) or head
            continue
        code = raw.split(";", 1)[0].strip()
        if not code:
            continue
        command = code.split()[0]
        if command in ("G0", "G1", "G2", "G3"):
            words = {letter: float(value) for letter, value in WORD.findall(code[2:])}
            x0, y0 = x, y
            if relative:
                x, y, z = x + words.get("X", 0), y + words.get("Y", 0), z + words.get("Z", 0)
            else:
                x, y, z = words.get("X", x), words.get("Y", y), words.get("Z", z)
            feedrate = words.get("F", feedrate)
            move = Move(number, x0, y0, x, y, z, words, feedrate / 60, strand is not None and bool(strand.cut_lines))
            in_plane = "X" in words or "Y" in words
            if in_plane and (move.feeds() or words.get("E", 0) > 0):
                report.check("R1", z > 0 and (layer is None or z > layer - 2 * ROUNDING), number,
                             "extrusion at Z %.3f on layer %s" % (z, "%.3f" % layer if layer is not None else "unknown"))
                last_extruded_z = z
            if "U" in words:
                report.check("R5", move.u >= 0, number, "fiber pulled back by %.3f mm" % -move.u)
                report.check("R12", tool in (None, 0), number, "fiber fed while T%s is active" % tool)
                if strand is None:
                    report.check("R2", False, number, "fiber fed outside of a strand (M1001 to M1002)")
                if move.u > 0 and in_plane:
                    expected = move.u * (move.p or 0)
                    report.check("R11", abs(move.v - expected) <= move.u * 0.0006 + 1e-4, number,
                                 "V %.5f, but U x P is %.5f" % (move.v, expected))
            if strand is not None:
                strand.moves.append(move)
        elif command == "M1001":
            match = re.search(r"L\s*([\d.]+)", code)
            if strand is not None:
                report.check("R3", False, number, "strand of line %d is not closed" % strand.line)
            strand = Strand(number, float(match.group(1)) if match else None)
            strands.append(strand)
        elif command == "M1002":
            strand = None
        elif command == "M2800":
            if strand is not None:
                strand.cut_lines.append(number)
        elif command == "G90":
            relative = False
        elif command == "G91":
            relative = True
        elif command == "SET_EXTRUDER_MODE":
            report.check("R12", False, number, "SET_EXTRUDER_MODE selects the left extruder in both of its modes")
        elif re.fullmatch(r"T\d+", command):
            new_tool = int(command[1:])
            if new_tool != tool and last_extruded_z is not None:
                lift = z - last_extruded_z
                report.check("R12", lift >= MIN_TOOL_CHANGE_LIFT, number, "tool change %.2f mm above the last extrusion" % lift)
            tool = new_tool
    if strand is not None:
        report.check("R3", False, strand.line, "strand is not closed")
    return strands, head


def laid_points(path, head):
    """Undo the nozzle lead. Returns (move, start, end) of the fiber for each feeding move."""
    extra = head.lead_after_cut - head.lead

    def lead(move, left):
        # Near the end the nozzle gives up its longer reach, or it would run past the end of the path.
        return head.lead_after_cut if move.after_cut and left > head.lead_after_cut - JOINT_TOLERANCE else head.lead

    laid = []
    remaining = 0.0
    for move in reversed(path):
        lead_end = lead(move, remaining)
        # The move that gives up the reach is shorter than the fiber it lays.
        if lead_end == head.lead and lead(move, remaining + move.length + extra) == head.lead_after_cut:
            remaining += extra
        remaining += move.length
        lead_begin = lead(move, remaining)
        dx, dy = move.direction()
        laid.append((move, (move.x0 - lead_begin * dx, move.y0 - lead_begin * dy), (move.x - lead_end * dx, move.y - lead_end * dy)))
    laid.reverse()
    return laid


def check_joints(laid, moves, report, head):
    swing_speeds = {}
    previous = None
    for move in moves:
        if move.feeds():
            previous = move
        elif previous is not None and move.length > 0:
            swing_speeds.setdefault(previous.line, move.speed)
    for (a, _, a_end), (b, b_start, _) in zip(laid, laid[1:]):
        turn = turn_between(a.direction(), b.direction())
        # Rounded coordinates leave the direction of a short move, and so the lead, uncertain.
        tolerance = JOINT_TOLERANCE + head.lead_after_cut * ROUNDING * (1 / a.length + 1 / b.length)
        gap = math.dist(b_start, a_end)
        report.check("R6", gap <= tolerance, b.line, "fiber path jumps by %.3f mm at a turn of %.0f degrees" % (gap, math.degrees(turn)))
        if turn > SHARP_TURN and a.line in swing_speeds:
            report.check("R7", swing_speeds[a.line] <= MAX_SWING_SPEED + 0.01, a.line,
                         "swing through %.0f degrees at %.1f mm/s" % (math.degrees(turn), swing_speeds[a.line]))


def check_bends(laid, report):
    """R9 looks at how far the fiber turns within 2 mm, so that it does not depend on how a curve is split."""
    points = []
    lines = []
    for move, start, end in laid:
        for point in (start, end):
            if not points or math.dist(points[-1], point) > 0.1:
                points.append(point)
                lines.append(move.line)
    check_corners(points, lines, report)


def check_corners(points, lines, report):
    # Position along the path, turn and line of each corner.
    corners = []
    total = 0.0
    for i in range(1, len(points)):
        a = (points[i][0] - points[i - 1][0], points[i][1] - points[i - 1][1])
        total += math.hypot(*a)
        if i + 1 < len(points):
            b = (points[i + 1][0] - points[i][0], points[i + 1][1] - points[i][1])
            corners.append((total, turn_between(a, b), lines[i]))
    first = 0
    for i, (at, turn, line) in enumerate(corners):
        while corners[first][0] < at - STRAIGHT_BESIDE_CORNER:
            first += 1
        near = beside = 0.0
        for j in range(first, len(corners)):
            if corners[j][0] > at + STRAIGHT_BESIDE_CORNER:
                break
            if abs(corners[j][0] - at) <= 1.0:
                near += corners[j][1]
            if j != i:
                beside += corners[j][1]
        radius = 2.0 / near if near > 0 else math.inf
        alone = (turn <= MAX_LONE_CORNER and beside < math.radians(5)
                 and at >= STRAIGHT_BESIDE_CORNER and total - at >= STRAIGHT_BESIDE_CORNER)
        report.check("R9", radius >= MIN_RADIUS or alone or turn < math.radians(1), line,
                     "fiber turns %.0f degrees within 2 mm, a radius of %.1f mm" % (math.degrees(near), radius))


def follow(moves, head):
    """The fiber of a smooth strand, pulled along like a rope as long as the lead.

    Returns [(move, length laid)] for every move in the plane up to the last one that feeds, and [(point, line)]."""
    feeding = [i for i, m in enumerate(moves) if m.feeds() and m.length > 0]
    if not feeding:
        return [], []
    left = sum(moves[i].length for i in feeding if moves[i].after_cut)
    start = moves[feeding[0]]
    fx, fy = start.x0, start.y0
    steps, points = [], [((fx, fy), start.line)]
    for move in moves[feeding[0]:feeding[-1] + 1]:
        if move.length == 0:
            continue
        laid = 0.0
        count = max(1, math.ceil(move.length / FOLLOW_STEP))
        for step in range(1, count + 1):
            reach = head.lead
            if move.after_cut:
                if move.feeds():
                    left = max(0.0, left - move.length / count)
                # Near the end the nozzle gives up its longer reach.
                reach += (head.lead_after_cut - head.lead) * min(1.0, left / head.lead)
            share = step / count
            nx, ny = move.x0 + (move.x - move.x0) * share, move.y0 + (move.y - move.y0) * share
            away = math.hypot(nx - fx, ny - fy)
            if away <= reach:
                continue
            pull = (away - reach) / away
            fx, fy = fx + (nx - fx) * pull, fy + (ny - fy) * pull
            laid += away - reach
            if math.dist(points[-1][0], (fx, fy)) > 0.1:
                points.append(((fx, fy), move.line))
        # A sharp corner is where the nozzle swings.
        if not move.feeds() and laid <= MAX_DRAG:
            if len(points) > 1 and math.dist(points[-1][0], (fx, fy)) <= 0.1:
                points[-1] = ((fx, fy), points[-1][1])
            elif math.dist(points[-1][0], (fx, fy)) > 0.1:
                points.append(((fx, fy), move.line))
        steps.append((move, laid))
    if math.dist(points[-1][0], (fx, fy)) > 1e-6:
        points.append(((fx, fy), moves[feeding[-1]].line))
    return steps, points


def check_smooth_strand(strand, head, rules, report):
    steps, points = follow(strand.moves, head)
    before = tail = fed = 0.0
    reached = False
    for i, (move, laid) in enumerate(steps):
        if not move.feeds():
            # The only moves without feed are the swing at a sharp corner and the longer reach after the cut.
            earlier = next(m for m, _ in reversed(steps[:i]) if m.feeds())
            later = next(m for m, _ in steps[i + 1:] if m.feeds())
            turn = turn_between(earlier.direction(), later.direction())
            reach = move.after_cut and not reached
            reached = reached or move.after_cut
            report.check("R6", laid <= MAX_DRAG, move.line, "the nozzle drags the fiber by %.3f mm without feeding it" % laid)
            report.check("R6", reach or turn >= MIN_SWING_TURN, move.line,
                         "the nozzle swings at a turn of only %.1f degrees on a smooth curve" % math.degrees(turn))
            report.check("R7", reach or move.speed <= MAX_SWING_SPEED + 0.01, move.line,
                         "swing through %.0f degrees at %.1f mm/s" % (math.degrees(turn), move.speed))
        elif move.after_cut:
            tail += laid
        else:
            before += laid
            fed += move.u
            # The first move only brings the nozzle ahead of the start point.
            report.check("R6", i == 0 or abs(move.u - laid) <= MAX_FEED_ERROR[0] + MAX_FEED_ERROR[1] * laid, move.line,
                         "%.3f mm of fiber fed for %.3f mm of path" % (move.u, laid))
            report.check("R6", abs(fed - before - head.lead) <= MAX_FEED_DRIFT[0] + MAX_FEED_DRIFT[1] * before, move.line,
                         "%.3f mm of fiber fed for %.3f mm of path since the start" % (fed - head.lead, before))
    check_lengths(strand, before, tail, head, rules, report)
    check_corners([p for p, _ in points], [l for _, l in points], report)


def check_lengths(strand, before, tail, head, rules, report):
    """Lengths of fiber laid before and after the cut."""
    report.check("R8", before >= rules.min_length_before_cut - JOINT_TOLERANCE, strand.line,
                 "only %.1f mm laid before the cut" % max(0.0, before))
    if strand.cut_lines:
        report.check("R4", TAIL_LENGTH[0] <= tail <= TAIL_LENGTH[1], strand.cut_lines[0], "tail of %.1f mm laid after the cut" % tail)
    announced = before + head.cut_distance - head.lead_after_cut
    # Along a curve the rope is not exactly as long as the path it was planned on.
    tolerance = JOINT_TOLERANCE + (MAX_FEED_DRIFT[1] * before if strand.smooth else 0)
    good = strand.budget is not None and math.floor(announced - tolerance) <= strand.budget <= math.floor(announced + tolerance)
    report.check("R10", good, strand.line, "M1001 announces %s mm for a strand of %.2f mm" % (strand.budget, announced))


def check_strand(strand, head, rules, report):
    moves = strand.moves
    path = [m for m in moves if m.feeds() and m.length > 0]
    before = [m for m in path if not m.after_cut]
    after = [m for m in path if m.after_cut]

    standing = [m for m in moves if m.u > 0 and m.length == 0]
    restarts = [m for m in standing if not path or m.line < path[0].line]
    fed = sum(m.u for m in restarts)
    line = restarts[0].line if restarts else strand.line
    report.check("R2", abs(fed - RESTART_LENGTH) <= 0.5, line, "restart feeds %.2f mm of fiber" % fed)
    if restarts and before:
        height = min(m.z for m in restarts) - before[0].z
        report.check("R2", height >= MIN_RESTART_HEIGHT - ROUNDING, line, "restart %.2f mm above the layer" % height)
    stuck = standing[len(restarts):]
    report.check("R13", not stuck, stuck[0].line if stuck else strand.line, "%d moves feed fiber without moving the nozzle" % len(stuck))

    report.check("R3", len(strand.cut_lines) == 1, strand.line, "strand has %d cuts" % len(strand.cut_lines))
    late = [m for m in moves if m.after_cut and m.u > 0]
    report.check("R3", not late, late[0].line if late else strand.line, "fiber fed after the cut")

    if strand.smooth:
        check_smooth_strand(strand, head, rules, report)
        return

    # Up to the cut the fiber laid trails the nozzle by the lead.
    length_before = sum(m.length for m in before)
    check_lengths(strand, length_before - head.lead, sum(m.length for m in after), head, rules, report)

    laid = laid_points(path, head)
    # The first move only brings the nozzle ahead of the start point.
    if len(laid) > 1 and abs(path[0].length - head.lead) < JOINT_TOLERANCE:
        laid = laid[1:]
    check_joints(laid, moves, report, head)
    check_bends(laid, report)


def check_lines(lines, rules):
    report = Report()
    strands, head = read(lines, report)
    report.strands = len(strands)
    for strand in strands:
        check_strand(strand, head, rules, report)
    report.violations.sort(key=lambda v: (v.line, RULES.index(v.rule)))
    return report


def print_report(name, report, rules, max_listed):
    broken = report.broken_rules(rules)
    counts = Counter(v.rule for v in report.violations)
    print("%s: %s, %d strands" % (name, "FAIL " + " ".join(broken) if broken else "pass", report.strands))
    for rule in RULES:
        if counts[rule]:
            print("  %s: %d of %d checks%s" % (rule, counts[rule], report.checked[rule], "" if rule in broken else " (tolerated)"))
            for violation in [v for v in report.violations if v.rule == rule][:max_listed]:
                print("    line %d: %s" % (violation.line, violation.text))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("files", nargs="+", metavar="FILE")
    parser.add_argument("--rules", choices=sorted(RULE_SETS), default="orca")
    parser.add_argument("--max-listed", type=int, default=5, help="violations to list for each rule")
    args = parser.parse_args(argv)
    rules = RULE_SETS[args.rules]
    result = 0
    for name in args.files:
        try:
            with open(name, encoding="utf-8", errors="replace") as file:
                report = check_lines(file, rules)
        except OSError as error:
            print("%s: %s" % (name, error), file=sys.stderr)
            result = 2
            continue
        print_report(name, report, rules, args.max_listed)
        if report.broken_rules(rules):
            result = max(result, 1)
    return result


if __name__ == "__main__":
    sys.exit(main())
