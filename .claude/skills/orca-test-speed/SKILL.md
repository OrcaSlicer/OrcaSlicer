---
name: orca-test-speed
description: Use when finding OrcaSlicer's slowest unit tests and making them faster without weakening them: reading per-test times from CI logs, telling an environment stall or a waited-out timeout from a test that is just big, shrinking a test, sharing its setup, injecting a timeout or deleting it, proving a faster test still fails on its bug, splitting the work between worker and reviewer agents, and measuring the CI time a speed-up PR saves. Also use for requests like "the tests are slow", "speed up the unit tests", "which tests take the longest", "CI takes too long", "why is the Linux test job so slow" or "cut the test time", when one platform's tests take much longer than the others', and when reviewing a PR that makes tests faster. Not for a test that hangs or deadlocks, which is a bug rather than a speed problem.
---

# Making OrcaSlicer's unit tests faster

Every unit test runs on every PR on Linux (x86_64 and aarch64), Windows x64 and macOS arm64, and on some
PRs also on Windows arm64 and Flatpak. A slow test costs CI time many times a day, but a fast test that no
longer catches its bug is worse than a slow one. This skill finds the slowest tests, finds out why they are
slow, and makes them faster while it proves that each one still fails on the bug it exists for.

[references/criteria.md](references/criteria.md) is the contract: what a test must keep, when a test may be
deleted, and what gets measured. Read it before you change a test, and give it to every worker and reviewer.

## 1. Measure on CI

Local times mislead. CI runners are slower, and some stalls happen only in CI's environment. Rank the tests
from the latest green run of `build_all.yml` on main:

```
python3 .claude/skills/orca-test-speed/scripts/ci_test_times.py tests --top 60 --out <dir>
```

It reads the ctest lines from each `Unit Tests` job log (CI deletes the JUnit artifacts once it has
published them), prints each test's seconds on every leg, ranked by its slowest leg, and writes one TSV per
leg to `<dir>`. It also prints each leg's test-step time and its summed per-test time. `--run <id>` reads
another run. It needs a recent, logged-in `gh`, and on Windows `py -3` runs it.

Before you start, search the open PRs for one that already changes the tests you picked
(`gh pr list --repo OrcaSlicer/OrcaSlicer --search "<file or test name>"`), as CONTRIBUTING.md asks.

## 2. Find out why each slow test is slow

The pattern of times across the legs usually tells you the cause before you open the test:

| Pattern | Likely cause | What fixes it |
|---|---|---|
| The same constant floor (say 25 s) on one platform only, on tests that do unrelated things | The environment, not the tests: a stall in a library's startup, such as a D-Bus call waiting for its timeout | Find the call with a debugger attached while it waits (`gdb -p <pid>`, `lldb -p <pid>`, Visual Studio), then change the test environment in `scripts/run_unit_tests.sh` or the harness. The test code stays as it is |
| Nearly the same time on every platform, regardless of CPU speed | The test waits out a real timeout, sleep or production deadline | A test-only seam: production reads the timeout from a struct whose default stays the same, and the test passes a short one |
| Scales with CPU speed, and the slowest leg is several times the fastest | The input is big: slicing, meshing, a sweep over many combinations | A smaller input, fewer combinations, or setup built once and shared |
| A test that loads every profile or thousands of cases | An audit | Sample it or narrow its scope, and check that it can fail at all (below) |

Before you speed up an audit or any test that "checks everything", plant an error it should catch and
confirm that it fails. A gate that never runs its real input passes in any amount of time.

Use `git grep -l -F '"<test name>"' -- tests` to find a test's file. For a test ctest lists as
`Scenario: <name>`, search for `<name>` alone. Then find the PR that added the test
(`git log -S`, blame) and read what it was for. That is the behavior the faster test has to keep.

## 3. Split the work

Group the slow tests into batches that never touch the same file, so the branches combine without
conflicts. Batch by file first and by cause second. An environment fix and a timeout seam are each their
own batch, even when they affect tests in many files. Leave out tests that are slow only because of a cause
another batch removes.

For each batch, write down: the tests, their file, their CI seconds on each leg, what you already know
about why they are slow, and the levers to try first.

## 4. Run a worker and a reviewer for each batch

Each batch gets a worker that makes the change, and then a reviewer that checks it independently. Use a
cheaper, faster model for the workers (Sonnet) and the strongest model for the reviewers (Opus), since the
review is where a weakened test gets caught.

- **Worker:** started with [references/worker-brief.md](references/worker-brief.md), with its
  placeholders filled in. It makes its own worktree and branch from OrcaSlicer's main (`upstream/main` here
  and below; use `origin/main` if your `origin` is OrcaSlicer/OrcaSlicer). It commits locally and never
  pushes.
- **Reviewer:** started on each branch as soon as the worker reports, with
  [references/reviewer-brief.md](references/reviewer-brief.md), the branch, the worktree and the worker's
  report. Give it the code and the report, not your conclusion about them. It redoes the mutation check
  with its own mutation, and it may fix small problems as new commits on the branch.

In Claude Code, start each one with the Agent tool: `model: sonnet` for a worker, `model: opus` for a
reviewer, and `run_in_background: true` so they run in parallel. Don't pass `isolation: worktree`, because
the brief has the worker make its own worktree from main. You are notified when each one finishes. In the
desktop app, you can start each one as its own session instead, which the user can open and follow.

When a reviewer rejects a test, send its findings to the worker (SendMessage) and ask for a fix, then
have the fix reviewed again. If the test is still rejected, take it out of the batch, put it back as it was
on main, and say so in the PR.

If several workers build on one machine, they have to take turns. Two builds at once can run it out of
memory and fail with errors that look like compile errors. The worker brief tells each worker to check for a
running build first and wait for it to finish, and to reuse the main checkout's dependencies, so no worker
spends an hour building them.

Read every report yourself before you accept a branch. Problems this process has caught:

- A shortened timeout that opened a reconnect race the old timing hid. The reviewer's run failed 3 of 3.
- A "before" timing taken while another build ran, which made the speed-up look bigger than it was.
- A profile gate that passed with four planted errors, because it never selected a real printer.
- A fake tool call that, once made faster, returned as soon as it was stopped, so it no longer modeled a
  call that ignores the cancel it was written for.
- A stricter check that counted a renamed printer's old name as a printer it could not select. Run a
  narrowed audit on a few other inputs too (for a profile check, other vendors), not only the ones it keeps.

## 5. Combine, verify, open one PR

1. Check that the branches don't overlap:
   `for b in <branches>; do git diff --name-only upstream/main...$b; done | sort | uniq -d` prints nothing.
2. Make one branch from current upstream main and `git cherry-pick -x` each branch's commits onto it.
3. Build with tests and run every suite the way CI does, then repeat to catch flaky tests. The test
   directory is `build/tests` on Linux, `build/arm64/tests` on macOS (`build/x86_64/tests` on an Intel
   Mac), and `build-clang/tests` for a `build_win.ps1 -ClangCl -Ninja` build on Windows. CI runs
   `scripts/run_unit_tests.sh <test dir> Release`, which also sets up the display and session bus on
   Linux; use it there.
   ```
   ctest --test-dir <test dir> -C Release -LE "NotWorking|RequiresApp" -j <cores>
   ctest --test-dir <test dir> -C Release -LE "NotWorking|RequiresApp" -j <cores> --repeat until-fail:3
   ```
4. Run clang-tidy on the changed files (`scripts/run_clang_tidy.sh`, or `scripts\run_clang_tidy.ps1` on
   Windows). It checks that a shared test header includes what it uses. A header that uses Catch2's `WARN`
   needs both `catch2/catch_message.hpp` and `catch2/catch_test_macros.hpp`, or it doesn't compile.
5. Review the combined diff once more, as a whole, since a fix in one batch can change what a test in
   another batch relies on. Read every comment the branches added, and keep only the ones that state
   something a reader can't see in the code.
6. Update any doc under `docs/HLSD/` that the change makes wrong, as `AGENTS.md` requires. A test whose
   scope changed is often described there.
7. Squash, and open one PR with the `test` label. Read CONTRIBUTING.md first. Also give the PR the
   `build-flatpak` and `build-windows-arm64` labels (or comment
   `/bot add-label build-flatpak, build-windows-arm64`), because a PR that changes only `tests/` skips
   those legs, and section 6 needs them. Write the description in `.github/pull_request_template.md`. Give
   each batch a short paragraph: what was slow, why, and what changed. Add a table of before and after times.
   For an environment fix, say how you confirmed the cause. If a platform's fix can only be confirmed on
   CI, say so.

## 6. Measure what CI saved

After the PR's CI finishes, compare its unit test steps with recent main runs:

```
python3 .claude/skills/orca-test-speed/scripts/ci_test_times.py steps --pr <number> --main-runs 4
```

It prints a markdown table per leg: main's average and range, the PR's time and the change. It compares
with the main runs from before the PR's first CI run, so it still works after the PR merges. It reads every
workflow run on the PR's head commit, including the separate `Optional builds` run that holds the Flatpak
and Windows arm64 legs, and keeps the newest time when a leg ran more than once. A leg the PR skipped is
listed as run only on main. It is one PR run against several main runs, so when a leg's change is inside
main's range, call it noise. Add the table to the PR description.
