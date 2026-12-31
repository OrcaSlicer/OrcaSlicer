#!/usr/bin/env python3
"""Read unit test times from OrcaSlicer's GitHub Actions runs.

  ci_test_times.py tests [--run ID] [--top N] [--out DIR]
      Per-test times from every "Unit Tests" job of a run (default: the latest
      successful push run of build_all.yml on main), ranked by the slowest
      platform. Writes one TSV per job to --out when given.

  ci_test_times.py steps --pr N [--main-runs K]
      The ctest step of each "Unit Tests" job on the PR's latest runs, against
      the average of the last K successful push runs of build_all.yml on main.

Needs a recent GitHub CLI (gh), logged in: it uses `gh api --slurp` and
`--allow-escape-sequences`. Standard library only.
"""

import argparse
import json
import os
import re
import subprocess
import sys
from datetime import datetime

REPO = "OrcaSlicer/OrcaSlicer"
# "  12/5720 Test  #34: name ........   Passed    0.01 sec", or "***Failed", "***Exception: SegFault" etc.
TEST_LINE = re.compile(r"Test +#\d+: (.+?) \.{2,}.*?([\d.]+) sec")
STEP_NAME = re.compile(r"run unit tests", re.IGNORECASE)


def gh(*args):
    try:
        out = subprocess.run(["gh", *args], check=True, capture_output=True, text=True, encoding="utf-8",
                             errors="replace")
    except FileNotFoundError:
        sys.exit("gh not found: install the GitHub CLI and run gh auth login")
    except subprocess.CalledProcessError as e:
        sys.exit(f"gh {' '.join(args)}: {e.stderr.strip()}")
    return out.stdout


def gh_json(path):
    return json.loads(gh("api", "--paginate", "--slurp", path))


def jobs_of(run_id):
    jobs = []
    for page in gh_json(f"repos/{REPO}/actions/runs/{run_id}/jobs?per_page=100"):
        jobs.extend(page["jobs"])
    return [j for j in jobs if j["name"].endswith("Unit Tests") and j.get("conclusion") in ("success", "failure")]


def main_runs(count, before=None):
    """The newest successful push runs of build_all.yml on main, optionally only those created before `before`."""
    out = gh("run", "list", "--repo", REPO, "--workflow", "build_all.yml", "--branch", "main", "--event", "push",
             "--status", "success", "--limit", str(count + 50 if before else count), "--json", "databaseId,createdAt")
    runs = [r["databaseId"] for r in json.loads(out) if before is None or r["createdAt"] < before][:count]
    if not runs:
        sys.exit("no successful push run of build_all.yml on main")
    return runs


def seconds(start, end):
    parse = lambda s: datetime.strptime(s, "%Y-%m-%dT%H:%M:%SZ")
    return (parse(end) - parse(start)).total_seconds()


def test_step_seconds(job):
    for step in job.get("steps", []):
        if STEP_NAME.search(step["name"]) and step.get("started_at") and step.get("completed_at"):
            return seconds(step["started_at"], step["completed_at"])
    return None


def platform(job_name):
    return job_name.rsplit(" / ", 1)[0] if " / " in job_name else job_name


def cmd_tests(args):
    run_id = args.run or main_runs(1)[0]
    print(f"run {run_id}", file=sys.stderr)
    times = {}  # test -> {platform: seconds}
    platforms = []
    jobs = jobs_of(run_id)
    if not jobs:
        sys.exit(f"no finished Unit Tests jobs in run {run_id}")
    for job in jobs:
        name = platform(job["name"])
        log = gh("api", "--allow-escape-sequences", f"repos/{REPO}/actions/jobs/{job['id']}/logs")
        rows = [(m.group(1).strip(), float(m.group(2))) for m in TEST_LINE.finditer(log)]
        if not rows:
            print(f"{name}: no ctest lines found", file=sys.stderr)
            continue
        platforms.append(name)
        total = sum(t for _, t in rows)
        print(f"{name}: {len(rows)} tests, {total:.0f} s of test time, step {test_step_seconds(job) or 0:.0f} s",
              file=sys.stderr)
        for test, t in rows:
            per = times.setdefault(test, {})
            per[name] = max(t, per.get(name, 0.0))  # two tests can share a name
        if args.out:
            os.makedirs(args.out, exist_ok=True)
            safe = re.sub(r"[^\w.-]+", "_", name)
            with open(os.path.join(args.out, f"{safe}.tsv"), "w", encoding="utf-8") as f:
                for test, t in sorted(rows, key=lambda r: -r[1]):
                    f.write(f"{t:.2f}\t{test}\n")
    ranked = sorted(times.items(), key=lambda kv: -max(kv[1].values()))
    print("max_s\t" + "\t".join(platforms) + "\ttest")
    for test, per in ranked[: args.top]:
        cells = "\t".join(f"{per[p]:.1f}" if p in per else "-" for p in platforms)
        print(f"{max(per.values()):.1f}\t{cells}\t{test}")


def cmd_steps(args):
    pr = json.loads(gh("pr", "view", str(args.pr), "--repo", REPO, "--json", "headRefOid"))
    head = pr["headRefOid"]
    runs = json.loads(gh("run", "list", "--repo", REPO, "--commit", head, "--limit", "50", "--json",
                         "databaseId,createdAt"))
    pr_steps = {}
    # Newest run first, so a leg that ran again keeps its latest time.
    for run in sorted(runs, key=lambda r: r["createdAt"], reverse=True):
        for job in jobs_of(run["databaseId"]):
            if (t := test_step_seconds(job)) is not None:
                pr_steps.setdefault(platform(job["name"]), t)
    if not pr_steps:
        sys.exit(f"no finished Unit Tests jobs on the head commit of PR #{args.pr}")
    # Only main runs from before the PR's CI, so a merged PR is not compared with itself.
    first_pr_run = min(r["createdAt"] for r in runs)
    main_steps = {}
    for run_id in main_runs(args.main_runs, before=first_pr_run):
        for job in jobs_of(run_id):
            if (t := test_step_seconds(job)) is not None:
                main_steps.setdefault(platform(job["name"]), []).append(t)
    print(f"| Leg | main, avg of {args.main_runs} (s) | PR #{args.pr} (s) | Change |")
    print("|---|---|---|---|")
    total_main = total_pr = 0.0
    for name in sorted(set(pr_steps) & set(main_steps)):
        before = sum(main_steps[name]) / len(main_steps[name])
        after = pr_steps[name]
        total_main += before
        total_pr += after
        spread = f"{min(main_steps[name]):.0f}-{max(main_steps[name]):.0f}"
        print(f"| {name} | {before:.0f} ({spread}) | {after:.0f} | {100 * (after - before) / before:+.0f}% |")
    if total_main:
        print(f"| Total | {total_main:.0f} | {total_pr:.0f} | {100 * (total_pr - total_main) / total_main:+.0f}% |")
    for name in sorted(set(pr_steps) ^ set(main_steps)):
        print(f"{name}: ran only on {'the PR' if name in pr_steps else 'main'}", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("tests")
    t.add_argument("--run", type=int)
    t.add_argument("--top", type=int, default=40)
    t.add_argument("--out")
    s = sub.add_parser("steps")
    s.add_argument("--pr", type=int, required=True)
    s.add_argument("--main-runs", type=int, default=4)
    args = parser.parse_args()
    cmd_tests(args) if args.cmd == "tests" else cmd_steps(args)


if __name__ == "__main__":
    main()
