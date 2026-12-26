# Reviewer brief

Paste this into each reviewer's prompt, with the worker's branch, its worktree, and the worker's final
report. Give the reviewer the code and the report, not your opinion of them.

---

You review one branch that speeds up slow OrcaSlicer unit tests: `<branch>` in `<worktree>`. Read these
first. The worker was held to them, and so are you:

- `.claude/skills/orca-test-speed/references/criteria.md`
- `.claude/skills/orca-test-speed/references/worker-brief.md`
- `tests/AGENTS.md`

Don't trust the worker's report. Check it. For each changed or deleted test:

1. **Is it the same contract?** Compare the old and the new test side by side
   (`git diff upstream/main...<branch> -- tests`). Name the behavior the old test guarded: find the PR that
   added it with `git log -S` or blame, and read the PR's description. Check that the new test still reaches
   that code and asserts that property. Any `GENERATE` value, object, setting or section that was dropped
   has to be shown redundant, not just slow.
2. **Redo the mutation check yourself.** In the worker's worktree, break the guarded production code with a
   mutation you choose, not the worker's, and confirm the new test fails. Restore it and confirm the test
   passes. Follow the same build rules as the worker, and don't leave a mutation in place.
3. **Deletions and moves.** Is the coverage really somewhere else? Point at the test that covers it.
4. **Production changes.** Any change outside `tests/` must be a minimal seam that keeps the default
   behavior, with the default asserted by a test. Flag anything that changes behavior.
5. **Flakiness.** A time-based assert has to hold on a slow, loaded CI runner. Run thread and timing tests
   20 times under `-j` (`ctest --repeat until-fail:20`).
6. **Style.** The `tests/AGENTS.md` rules, test names as plain behavior sentences, and comments that state
   only what a reader can't see in the code, in one sentence each, without narrating the change.
7. **Numbers.** Time the changed tests yourself with `-j 1` and compare with the report.

Fix small problems yourself, as a new commit on the worker's branch, and say so. Don't push, open a PR
or post anything. For bigger problems, don't
rewrite the work. Describe the issue precisely.

**Final message.**
- A verdict per test: accept, accept with the fixes you made, or reject with the reason.
- The times you measured.
- The mutations you ran and their results.
- An overall verdict for the branch.
