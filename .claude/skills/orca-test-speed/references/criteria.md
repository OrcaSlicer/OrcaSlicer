# What a test must keep when it gets faster

Every test runs on every PR on four to seven CI legs, so a slow test is paid for many times a day. A
faster test is only worth having if it still does its job. These rules are the contract the worker is held
to and the reviewer checks against. They add to [tests/AGENTS.md](../../../../tests/AGENTS.md), which
still applies.

## A good test

1. **Guards one named behavior that can realistically break.** Its name says the behavior. When it fails,
   the name and the message say what broke.
2. **Fails on the bug it exists for.** Put the bug back (revert the fix, or break the guarded line) and the
   test goes red. A faster test that no longer does this has lost its reason to exist.
3. **Uses the smallest input that still reaches the behavior.** Smallest mesh, fewest layers (a tall
   `layer_height`, a short object), fewest objects, instances and filaments, coarsest resolution, fewest
   iterations. When "several objects" is the point, the point is a count above one, not the count.
4. **Builds expensive setup once.** A slice or a profile load that several sections or cases only read is
   built once and checked many times, and the test stays green under `--order rand`.
5. **Waits on conditions, never on wall-clock time.** No real sleeps and no full-length production timeouts.
   Inject the deadline, clock or interval, so a "gives up after 10 s" test runs with 50 ms and still proves
   the give-up path.
6. **Asserts the defining property**, derived from the config keys it sets. Exact coordinates, byte counts
   and golden dumps are brittle and often force big inputs.
7. **Is not a duplicate.** If another test pins the same property through the same code path, one of them
   goes. Two tests that differ by one step pin different points, so rename them and keep both.
8. **Is deterministic and parallel-safe.** Green under `ctest -j` and `--order rand`, with no assert that
   depends on how fast the machine is.

## Shrinking a parameter sweep

A test that crosses every value of several settings (`GENERATE` × `GENERATE` × ...) can usually drop to a
covering array: keep every row the test was written for, then add rows until every pair of values of the
other settings appears at least once. Name in a comment which rows are the ones the test exists for, so a
later edit keeps them.

## When the answer is to delete or move a test

- It re-tests what another test already covers at the same or a stronger level. Point at that test.
- It asserts an implementation detail or a characterization nobody relies on.
- It tests a third-party library or the test harness rather than Orca code.
- It is an exhaustive audit (every shipped profile, thousands of random cases) whose bugs are data bugs.
  Prefer a fast representative test, and if the audit still matters, sample it or move it to where the
  data is checked, such as the profile-check CI job.
- Hidden `[.]` tests do not run in CI, so hiding a test is deleting its coverage. Say so plainly if you
  propose it.
- Never tag a slow test `[NotWorking]`. That label means broken.

## Production code

Out of scope, except for a test-only seam. That is a timeout, interval or budget that production reads
from a struct whose default is today's value, so the test can pass a short one. The default must not
change, and a test should assert it, so a seam can't drift.

## What gets measured

- Time each changed test before and after on the same machine, with `-j 1`, so other tests don't skew it.
  Report CI's per-platform numbers next to the local ones.
- For each changed test, break the production code it guards, and show that the old and the new test both
  fail. Then restore it and show both pass. Record what you broke. A speed-up that can't be checked this
  way is reported as unverified.
- Keep the coverage, or say exactly what is lost and why that is acceptable.
