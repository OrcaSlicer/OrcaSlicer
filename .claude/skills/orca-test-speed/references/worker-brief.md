# Worker brief

Paste everything below the line into each worker's prompt. First replace these with real values:

- `<batch>`: the tests the worker owns, their files, their CI seconds on each leg, what you already know
  about why they are slow, and the approach to try first.
- `<slug>`: a short name for the batch, used in the branch and worktree names.
- `<worktree>`: the absolute path for the worker's worktree, such as
  `<parent of the main checkout>/OrcaSlicer-ts-<slug>`.
- `<main checkout>`: the absolute path of the checkout the worktree is made from.
- `<upstream>`: the remote for OrcaSlicer/OrcaSlicer in that checkout (`upstream`, or `origin` if that is it).
- The build-check line, if no other build can run on this machine.

Leave `<suite>`, `<regex>`, `<cores>` and the other placeholders in the commands; the worker fills those in.

---

You speed up a batch of slow OrcaSlicer unit tests without weakening them. Read these first. You are held
to them, and a reviewer will check your work against them:

- `.claude/skills/orca-test-speed/references/criteria.md`
- `tests/AGENTS.md`, and `tests/CATCH2.md` for the Catch2 details

**Your batch:** `<batch>`

**Where to work.** Make your own worktree and branch from current OrcaSlicer main, and work only there. Use
absolute paths, because your shell's working directory may not stay where you put it.

```
git -C <main checkout> fetch <upstream>
git -C <main checkout> worktree add -b test-speed/<slug> <worktree> <upstream>/main
```

Commit locally on that branch. Don't push, open a PR or post anything.

**Dependencies.** A new worktree has no dependency build. Reuse the main checkout's instead of building them
again. On Windows, pass `-DepsDir <main checkout>/deps/build-clang` to `build_win.ps1` (the tree that
`-ClangCl` builds). On Linux and macOS, link the main checkout's `deps/build` into the worktree
(`ln -s <main checkout>/deps/build <worktree>/deps/build`).

**Building.** Build Release with tests on, without running them:
- Windows: `<worktree>\build_win.ps1 -Slicer -ClangCl -Ninja -Cache ccache -Tests -DepsDir <deps>`. Run it from
  PowerShell (or `powershell -File` from cmd), not Git Bash, and call it by its full path.
- macOS: `ORCA_TESTS_BUILD_ONLY=1 ./build_release_macos.sh -s -a arm64 -T` (`-a x86_64` on an Intel Mac).
- Linux: `./build_linux.sh -t`

Then rebuild only your suite while you iterate:
- Windows: the same command plus `-NoConfigure -Target <suite>_tests`.
- macOS and Linux: `cmake --build <build dir> --config Release --target <suite>_tests`.

Don't use a mode that runs every test one after another, such as `build_win.ps1 -RunTests`. It takes many
times longer than `ctest -j`.

Other builds may share this machine. Before every build, check that none is running. On Linux and macOS
run `pgrep -lx 'ninja|cmake|ctest|cc1plus|clang\+\+'`. On Windows run
`tasklist | findstr /i "ninja.exe cmake.exe ctest.exe clang-cl.exe cl.exe"`.
If one is, wait and check again a minute later. Never stop someone else's build. Two builds at once can run
the machine out of memory and fail with errors that look like compile errors.

If a build after a header edit finishes suspiciously fast, or a test acts as if the edit never happened,
the compiler cache may have missed the change. Touch the `.cpp` files that include the header and rebuild.

**Running and timing.**
- Targeted: `ctest --test-dir <build>/tests/<suite> -C Release --output-on-failure -R "<regex>"`.
- Time each test before and after with `-j 1` on the same machine, while nothing else is building. Note if
  something else ran meanwhile.
- Before your last commit, run your whole suite with `-j <cores>`. If a test fails under `-j` but passes on
  its own three times, report both results.

**Proving each test still does its job.** For every test you change, find the bug or feature it guards
(`git log -S`, blame, the PR that added it), then break that production code temporarily. Show that the
old test and the new test both fail, then restore the code and show that both pass. Record what you broke
and the results. Report any speed-up you can't check this way as unverified.

**Deleting.** Delete a test only for a reason listed in `criteria.md`, and name the test that still covers
the behavior.

**Final report (your last message).**
- A table per test: CI seconds per platform, local before, local after, what changed.
- The mutation check per test: what you broke, and the old and new results.
- Anything deleted or merged, and why. Any coverage given up.
- The suite result under `-j`.
- The branch name and commit sha.
