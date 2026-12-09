# Contributing to Isoline

Thank you for your interest in Isoline. This page says how a change gets in, and what it must bring with it.

## Proposing a change

- **Open an issue first** for anything non-trivial — a feature, a behaviour change, a new API, a larger
  refactor — so the design can be agreed before the code is written. Typo fixes and small, obvious bug fixes
  can go straight to a pull request.
- **Open a pull request against `master`.** Keep it focused on one concern, and describe what it changes
  and why; reference the issue it addresses.
- **Review and CI gate the merge.** A maintainer reviews every pull request, and the
  [Build](.github/workflows/build.yml) workflow — every platform, compiler and sanitizer lane, clang-tidy,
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
5. **Pass what CI enforces.** The ruleset requires *clang-format*, *Linux Clang (ASan + UBSan, clang-tidy)*,
   *Linux GCC (gcc-debug)*, *Windows MSVC* and *macOS Apple Clang*, and one approving review. The quick lane
   runs these on every push; [docs/ci.md](docs/ci.md) says what the `ci:full` label adds and when a change
   needs it. Locally, the default preset under [Building and testing](#building-and-testing) runs the tests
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

Setting up a machine: CMake 3.25 or newer, Ninja, and a C++23 compiler. CI builds with Clang 22 and GCC 14;
README.md's [Building](README.md#building) has the full requirements. The presets in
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

## Coding standard

The coding standard is written down once, and these files are the source of truth:

- [AGENT.md](AGENT.md) (also read as [CLAUDE.md](CLAUDE.md)) — the C++23 guidelines and design principles:
  `std::expected` for fallible APIs, `enum class` over `bool`, dependency injection, configuration at
  construction, data-driven design, and the project layout.
- [.clang-format](.clang-format) — formatting; run `clang-format` (version 22, as CI uses) on every changed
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
