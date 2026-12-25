# Contributing to Isoline

Thank you for your interest in Isoline. This page says how a change gets in, and what it must bring with it.

## Proposing a change

- **Open an issue first** for anything non-trivial — a feature, a behaviour change, a new API, a larger
  refactor — so the design can be agreed before the code is written. Typo fixes and small, obvious bug fixes
  can go straight to a pull request.
- **Open a pull request against `master`.** Keep it focused on one concern, and describe what it changes
  and why; reference the issue it addresses.
- **Review and CI gate the merge.** Someone other than its author reviews every pull request
  ([Merge flow](#merge-flow)), and the [Build](.github/workflows/build.yml) workflow — every platform, compiler and sanitizer lane, clang-tidy,
  formatting and the coverage ratchet — must be green.
- **Pull requests land as merge commits**, never squashed, so keep the branch's history clean: a few
  semantic commits, rebased onto the latest `master` rather than merging `master` in.

Security issues are the exception: **never report a vulnerability in a public issue.** Follow
[SECURITY.md](SECURITY.md) instead.

## Picking up work, from any machine

Everything needed to take a task lives on GitHub and in this repository; nothing depends on one machine.

1. **Find a task.** The project [Isoline](https://github.com/orgs/contour-terminal/projects/3) holds every
   phase (a *Feature* issue) and its tasks (*Task* sub-issues). Its **Ready to take** view lists the tasks
   that are open and unblocked, with nobody assigned. How the board works:
   [docs/project-board.md](docs/project-board.md).

   Read a task with `gh issue view N`, which prints its body. `gh issue view N --comments` prints the
   comments *instead of* the body when its output is not a terminal, and nothing at all when there are none.
   To get both in one go, as an agent or a script does:

   ```sh
   gh issue view N --json title,body,comments \
     --jq '"# \(.title)\n\n\(.body)", (.comments[] | "\n--- \(.author.login), \(.createdAt):\n\(.body)")'
   ```
2. **Claim it** by assigning yourself: `gh issue edit N --add-assignee @me`. The Status follows by itself:
   assigned is *In Progress*, a ready pull request is *In Review*, merged is *Done*. Without write access to
   the repository, comment on the issue instead and a maintainer assigns it to you.
3. **Branch from it:** `gh issue develop N --checkout` creates a branch off `master`, links it to the
   issue and checks it out. To work in a separate worktree instead, create and link the branch without
   checking it out, then add the worktree:

   ```sh
   gh issue develop N --name <branch>
   git fetch origin <branch>
   git worktree add ../isoline-<branch> <branch>
   ```
4. **One pull request per task**, into `master`, with `Closes #N` in its description and every commit signed
   off ([Commit messages](#commit-messages)). A draft keeps the task *In Progress*; marking it ready moves it
   to *In Review*. Unfinished functionality merges switched
   off, as a deferred row of its feature table, and the pull request that switches it on carries the
   phase's gate, such as a performance bar or a fuzz campaign
   ([docs/project-board.md](docs/project-board.md#how-the-work-is-shaped)).
   Copy the issue's *area* labels onto the pull request (`engine: compiler`, `backend: arm64`,
   `performance`, …), and `ci:full` where the task asks for it. Do not copy the *triage* labels
   (`help wanted`, `good first issue`, `question`, `needs repro`): they describe the issue, not the change.
5. **Pass what CI enforces.** A change needs *clang-format*, *Linux Clang (ASan + UBSan, clang-tidy)*,
   *macOS Apple Clang* and *Documentation site*, and one approving review. The quick lane
   runs these on every push; [docs/ci.md](docs/ci.md) says what the `ci:full` label adds and when a change
   needs it. GCC's jobs run at night (the owner's decision, 2026-12-16), on `ci:gcc` and on `ci:full`: before a merge,
   the local GCC gate compiles the change instead ([Merge flow](#merge-flow), rule 5). *Windows MSVC* is no required check (the owner's decision, 2026-12-10): it runs as the `windows`
   group, on `ci:windows`, `ci:full`, the nightly run, and a change to a Windows or MSVC file
   ([Job groups](docs/ci.md#job-groups)). A change that affects Windows passes the local Windows gate instead
   before it merges ([Merge flow](#merge-flow), rule 5). Locally, the default preset under [Building and testing](#building-and-testing) runs the tests
   and clang-tidy, `clang-format` 22 checks the formatting ([Coding standard](#coding-standard)), and
   `ctest --preset clang-asan -L lint` runs the repository's own checks alone. Configure and build the
   preset first: most lint tests check sources, but some read what the build produced (the C library's
   exported symbols and names, the Spectre-select scan of the interpreter's object code, the module export
   checks, …), and on an unbuilt tree those fail or are *Not Run*. No label separates the ones that need no
   build.
6. **Hardware a task names.** The *reference machine* is the owner's AMD Ryzen 9 9950X3D (Zen 5, Linux):
   x86-64 performance cells are measured there, and it executes every x86-64 SIMD tier up to AVX-512 and
   CET shadow stacks. arm64 performance cells are measured on GitHub's Linux arm64 runners
   (`ubuntu-24.04-arm`, through `benchmark-arm64.yml`). A step only a maintainer can do, because it needs
   the reference machine or write access (dispatching `fuzz.yml`, the final measurement of a gate), is
   marked **Maintainer only** in its issue: bring the pull request to the point where those are the only
   open items, and ask on the issue. For evidence about CI's own hardware, read its job logs
   ([Evidence from CI](#evidence-from-ci)).
7. **Disagree with a decision?** Raise it on the task's issue. The owner rules there, and the pull request that
   applies the ruling adds it as a file of its own under its phase's rulings directory (for P5b,
   [docs/design/rulings/p5b/](docs/design/rulings/p5b/README.md)), so parallel tasks never edit the same
   list.

Setting up a machine: CMake 3.25 or newer, Ninja, and a C++23 compiler. CI builds with Clang 23 and GCC 14;
[docs/building.md](docs/building.md) has the full requirements. The presets in
[CMakePresets.json](CMakePresets.json) are the only build configurations, so there is nothing else to set.
[scripts/tools.lock](scripts/tools.lock) is where every pinned external tool lives: its version, its download
URL and checksum, and the flags pinned for it (such as `wasmtime.flags.*`, the Wasmtime command-line flags a
benchmark cell runs with). When a document or an issue disagrees with the lock, the lock wins.
`scripts/fetch-tools.py` downloads them, each checked against its SHA-256: wasm-tools, Wasmtime, the WASI
SDK, `llvm-mc`, Intel SDE and others. It prints the verified executable's path, so
`sde64=$(python3 -I scripts/fetch-tools.py --tool sde)` gets Intel's emulator. A build never needs them.
They serve the tooling that produces committed test inputs, the differential oracle, the benchmarks and the
CI lanes, and a configure picks up a tool already fetched.

### Evidence from CI

Some tasks ask what CI's runners can do (whether a runner has CET or GCS, what a probe reported, how a
lane behaved over many runs). The job logs answer it, with the CLI alone, for as long as GitHub keeps them:

```sh
# the last runs of a workflow on master
gh run list --workflow build.yml --branch master --limit 20 --json databaseId,conclusion,createdAt
# the jobs of one run: id, conclusion, name
gh api "repos/contour-terminal/isoline/actions/runs/<run>/jobs?per_page=100" --paginate \
  --jq '.jobs[] | "\(.id)\t\(.conclusion)\t\(.name)"'
# one job's log, searched for what the task asks about
gh run view --job <job> --log | grep -i '<probe output>'
# a run's uploaded results, such as benchmark-arm64.yml's on your pull request's branch
gh run list --workflow benchmark-arm64.yml --branch <branch> --limit 1
gh run download <run> -n benchmark-arm64
```

Quote the run and job ids with what you found, so the next reader can check it.

## Merge flow

These are the rules for landing work. They bind every contributor, and every agent session, alike. Agent sessions
working in parallel also follow [docs/agent-protocol.md](docs/agent-protocol.md): how they claim work, ask each other
for reviews and hardware, and hand work over.

1. **At most two ready pull requests per session.** A working session keeps at most two non-draft pull requests
   open. At the limit, it reviews, fixes or merges instead of starting new work. Stacked drafts do not count
   against the limit, but do not let them pile up.
2. **Task-sized pull requests.** A pull request carries one task ([step 4 above](#picking-up-work-from-any-machine)).
   A phase lands task by task, never as one phase-sized pull request.
3. **Two-way review.** A pull request is merged after a review by someone, or a session, other than its author.
   Once it is reviewed and green, either side may merge it.
4. **Drain before starting.** When ready pull requests queue up, merge them before starting new work. Fixing
   review findings is not new work.
5. **The local Windows gate.** Windows MSVC is no required check, so before a pull request merges, its admin-merge
   and its train included, whoever merges it asks whether it affects Windows, on its head:

   ```sh
   python3 -I scripts/windows-affected.py origin/master...HEAD
   ```

   - Exit 0, the change is flagged: the gate must pass on that head before the merge. It builds the tree with
     MSVC 14.52, CI's, under wine and runs the quick lane's share of the suite
     ([docs/windows-gate.md](docs/windows-gate.md)):
     `ISOLINE_GATE_CPUS=0-5,7-15 scripts/windows-gate.sh origin/master...HEAD`. Quote its last lines in the pull
     request. A failure blocks the merge as a red required check would.
   - Exit 1, not flagged: the gate is skipped. When the script says only a workflow's Windows jobs changed, label
     the pull request `ci:windows` and wait for the `Windows MSVC` check instead.

   The gate covers Windows x64 under wine. Windows ARM64, and what differs on native Windows alone, are the
   `windows` group's: label `ci:windows` (or `ci:full`) for a change aimed at them.

   **The local GCC gate.** GCC's jobs run at night, so a change to C++ or CMake code also passes
   `scripts/gcc-gate.sh` on its head, or its train's, before it merges: it compiles the tree with CI's GCC 14, debug
   and release, and runs no test. Quote its two lines in the pull request. A change aimed at GCC's behaviour takes
   the label `ci:gcc`, which runs the tests too.

   **The morning after.** What the nightly run found on `master` is fixed before new work starts.
6. **Merge trains.** Ready pull requests land together, as a train:
   - CI runs once, on the combination, in merge order.
   - The train takes the quick lane, unless a member carries `ci:full`: then it takes the full lane.
   - It also runs the job groups its members' labels name: `ci:coverage`, `ci:tsan`, … add one group each, to any
     lane ([docs/ci.md](docs/ci.md#job-groups)). The jobs of hours run on a pull request only through their own
     labels: the arm64 benchmark bars through `ci:bench`. So does FreeBSD, deferred since 2026-12-10, through
     `ci:freebsd` and `ci:freebsd-arm64`. `ci:full` leaves them out, and a train never runs them: run them on the
     pull request before it joins.
   - A red train drops the member that broke it, and runs again without it.
   - Each member's performance is measured on its own before it joins a train, so that a regression stays
     attributable: its instruction counts (`scripts/benchmark.py instructions --compare`,
     [docs/performance.md](docs/performance.md#the-method)), and the arm64 bars where its pull request runs them.

   GitHub's merge queue runs trains: Build runs on the queue's `merge_group` events, with the required checks
   under their usual names ([docs/ci.md](docs/ci.md#merging)). Until the queue is enabled in the ruleset, a
   train is run by hand:
   1. Branch from the latest `master` (`train/<name>`), and merge the members into it in order, each with
      `git merge --no-ff`, as the queue does.
   2. Push it, and run CI once on it: `gh workflow run build.yml --ref train/<name> -f lane=quick`, or
      `-f lane=full` when a member carries `ci:full`, adding `-f groups=<group>,…` for the members' full-tier
      group labels. A red run: drop the member that broke it, rebuild the
      branch without it, run again.
   3. Once it is green, merge the members into `master` in the same order (`gh pr merge N --merge`). The
      ruleset asks for each member's own required checks on its own head, and after a train those may be stale,
      or cancelled because CI ran on the train instead: then `gh pr merge` is refused. The train's green run, on
      the tree `master` is about to hold, is what licenses `gh pr merge N --merge --admin` then, and nothing
      else does: never `--admin` a member before its train is green, nor one that `scripts/windows-affected.py`
      flags before the local Windows gate passed on it, nor before the local GCC gate did (rule 5).
   4. Check that `master`'s final tree is the train's. This is mandatory, and the more so after `--admin`, which
      no check stands behind but the train's:
      `git fetch origin && test "$(git rev-parse 'origin/master^{tree}')" = "$(git rev-parse 'origin/train/<name>^{tree}')"`.
      If they differ, something else merged in between, and the combination on `master` is not the one tested:
      watch its push run, and fix forward. Then delete the branch.

Why: merge throughput is the bottleneck, not writing changes. Every extra open pull request costs more than its
own review: the others rebase over it, CI reruns after it, and reviews go stale while it waits.

## Coding standard

The coding standard is written down once, and these files are the source of truth:

- [AGENT.md](AGENT.md) (also read as [CLAUDE.md](CLAUDE.md)) — the C++23 guidelines and design principles:
  `std::expected` for fallible APIs, `enum class` over `bool`, dependency injection, configuration at
  construction, data-driven design, and the project layout.
- [.clang-format](.clang-format) — formatting; run `clang-format` (version 23, as CI uses) on every changed
  C++ file.
- [.clang-tidy](.clang-tidy) — naming and static analysis; it runs as part of the `clang-*` preset builds.
- [.editorconfig](.editorconfig) — whitespace and line endings for every other file.

**The build is warning-free, and a warning is a build break:** every preset compiles with `-Werror`.
Fix the cause of a warning or clang-tidy diagnostic; do not silence it.

## Test policy

This is a rule, not a recommendation:

- **New functionality lands with tests** in the same pull request.
- **A bug fix lands with a regression test** that fails without the fix.
- **The coverage ratchet must not drop.** [coverage-baseline.txt](coverage-baseline.txt) holds the line and
  branch coverage of every file under `src/isoline/`; CI fails a change that lowers any of them. When a
  change raises coverage, raise the baseline with it (`scripts/coverage-check.py <coverage.json> coverage-baseline.txt --update`).

Tests use Catch2 v3 and run through CTest. The official WebAssembly spec suites run as part of it
([docs/conformance.md](docs/conformance.md)).

## Building and testing

Every preset is defined in [CMakePresets.json](CMakePresets.json) and builds into `out/<preset>/`. The
default development build is Clang, Debug, with AddressSanitizer, UndefinedBehaviorSanitizer and clang-tidy:

```sh
cmake --preset clang-asan
cmake --build --preset clang-asan
ctest --preset clang-asan
```

Run a single test case with `out/clang-asan/src/isoline/isoline_test "TestName"`.

Other presets, each with a matching build and test preset:

| Preset | What it is for |
|---|---|
| `clang-tsan` | ThreadSanitizer, for anything that touches threads or interrupts |
| `clang-release` | optimized build |
| `clang-coverage` | the coverage report and ratchet (see below) |
| `gcc-debug`, `gcc-release` | GCC |
| `macos-clang` | Apple Clang |
| `msvc-debug` | MSVC, from a Visual Studio Developer Command Prompt |
| `clangcl-cross-debug`, `clang-aarch64-cross` | Windows x64 and arm64 from Linux, tests under wine and qemu-user ([docs/cross-compiling.md](docs/cross-compiling.md)) |

To check the coverage ratchet locally, as CI does:

```sh
cmake --preset clang-coverage && cmake --build --preset clang-coverage
ctest --preset clang-coverage
cmake --build --preset clang-coverage --target isoline_coverage_check
```

## Fuzzing and sanitizers

The ASan and UBSan build is the default one above, and `clang-tsan` covers data races. Fuzzing — the
libFuzzer targets, the differential fuzzer that checks every engine against the reference interpreter, and
how a finding is replayed and committed as a regression input — is described in
[docs/fuzzing.md](docs/fuzzing.md), with its own `clang-fuzz` and `clang-fuzz-asan` presets.

## Commit messages

Use [Conventional Commits](https://www.conventionalcommits.org/) as the history does —
`type(scope): summary`, for example `fix(runtime): check the stored null form on decode` or
`test(guests): run JavaScript (QuickJS) on every engine` — with a body that explains why when the subject
alone does not.

Every commit carries a [Developer Certificate of Origin](https://developercertificate.org/) sign-off
(`git commit -s`):

```text
Signed-off-by: Your Name <you@example.com>
```

By signing off you certify that you wrote the change, or otherwise have the right to submit it under the
project's license, [Apache 2.0](LICENSE).
