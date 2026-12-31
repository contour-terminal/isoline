# Continuous integration

The Build workflow (`.github/workflows/build.yml`) runs in one of three lanes, and runs the job groups
the lane, the pull request's labels and its changed files enable. `scripts/ci-plan.py` decides both from the
event, and holds the groups and the sharded jobs' matrices as data.

<!-- The tables between these markers are generated: python3 -I scripts/ci-plan.py --print-groups-table.
     scripts/ci-plan_test.py fails when they differ from the script's. -->
<!-- groups-table:begin -->
| Lane | Runs on | What it runs | Groups |
| --- | --- | --- | --- |
| **quick** | every pull request push, every merge group, every master push | the required checks: ASan and macOS, on fewer shards, each running the quick share of its suite, clang-format and the documentation site; the vendor and guest checks | none, unless labelled or matched |
| **full** | a dispatch, a pull request labelled `ci:full`, a merge group with any pull request so labelled | every job, every test, every architecture | `coverage`, `fuzz-smoke`, `tsan`, `gcc`, `modules`, `cxx26`, `qemu`, `hardening`, `simd-sde`, `linux-arm64`, `macos`, `windows`, `windows-arm64`, `emscripten`, `system-core-cpp` |
| **nightly** | a timer of ours by a dispatch, at night (the schedule, Build 01:23 UTC and Benchmark arm64 03:07 UTC, where it did not) | the full lane | `bench-arm64`, `coverage`, `fuzz-smoke`, `tsan`, `gcc`, `modules`, `cxx26`, `qemu`, `hardening`, `simd-sde`, `linux-arm64`, `macos`, `windows`, `windows-arm64`, `emscripten`, `system-core-cpp` |

| Group | Jobs | Measured | Tier | Label | Path rules |
| --- | --- | --- | --- | --- | --- |
| `freebsd-x86` | FreeBSD x86_64 Clang, in a VM | 10–22 min | deferred | `ci:freebsd` | none |
| `freebsd-arm64` | FreeBSD aarch64 Clang, in an emulated VM | 222–300 min (its cap) | deferred | `ci:freebsd-arm64` | none |
| `bench-arm64` | Floor and Wasmtime bars (arm64), nightly at 03:07 UTC (`benchmark-arm64.yml`) | 71–211 min | nightly | `ci:bench` | none |
| `coverage` | Linux Clang coverage, x86-64 and arm64: one build each, six shards each, and the ratchet | over 120 min | full | `ci:coverage` | `coverage-baseline*.txt`, `scripts/coverage-check.py`, `scripts/coverage-test-times.txt` |
| `fuzz-smoke` | fuzz smoke, x86-64 and arm64; the OSS-Fuzz build and its fuzzers, x86-64 (40 min for address, 42 for undefined) | 41–60 min | full | `ci:fuzz` | `tests/fuzz/*`, `.github/workflows/fuzz.yml`, `scripts/fuzz-tables.py`, `scripts/build-kinds.txt`, `scripts/oss-fuzz*`, `cmake/IsolineOssFuzz.cmake` |
| `tsan` | Linux Clang TSan, twelve shards | over 180 min | full | `ci:tsan` | none |
| `gcc` | Linux GCC 14: debug (quick lane: three shards of the quick share), and release in the full lane | 15–48 min | full | `ci:gcc` | none |
| `modules` | C++ modules: Clang (four rows), GCC (three shards), MSVC | 39 to over 180 min | full | `ci:modules` | none |
| `cxx26` | GCC 16 C++26 reflection and contracts, six shards | 56–92 min | full | `ci:cxx26` | none |
| `qemu` | arm64 cross under qemu (cortex-a53), s390x big-endian under qemu | over 120 min | full | `ci:qemu` | none |
| `hardening` | CET shadow stacks, hardened libc++, Windows /guard:cf /CETCOMPAT | 11 to over 180 min | full | `ci:hardening` | none |
| `simd-sde` | x86-64 SIMD tiers under Intel SDE (`-hsw`, `-icx`): the `[simd]` cases, and the SIMD spec directories once x86-64 compiles them | not yet measured | full | `ci:simd-sde` | none |
| `linux-arm64` | Linux arm64 Clang, release interrupt latency (arm64) | 34 to over 120 min | full | `ci:linux-arm64` | none |
| `macos` | macOS hardened runtime (arm64, and x86-64 on macos-15-intel), macOS x86-64 compile | 5–89 min | full | `ci:macos` | none |
| `windows` | Windows MSVC: x64 (quick lane: three shards of the quick share), and ARM64's unit label in the full lane | 25 to over 120 min | full | `ci:windows` | `src/*Windows*`, `src/*windows*`, `src/*Win32*`, `src/*win32*`, `src/*Msvc*`, `src/*msvc*`, `src/*MSVC*`, `tests/*Windows*`, `tests/*windows*`, `tests/*Win32*`, `tests/*win32*`, `tests/*Msvc*`, `tests/*msvc*`, `tests/*MSVC*`, `cmake/*Windows*`, `cmake/*windows*`, `cmake/*Win32*`, `cmake/*win32*`, `cmake/*Msvc*`, `cmake/*msvc*`, `cmake/*MSVC*`, `scripts/msvc-*`, `cmake/IsolineCoreCppPin.cmake` |
| `windows-arm64` | Windows arm64 MSVC compile and unwind, on windows-11-arm | 7–14 min | full | `ci:windows-arm64` | `*WindowsArm64*`, `*Arm64Windows*`, `*arm64-windows*` |
| `emscripten` | the module model alone (`ISOLINE_BINARY_ONLY`), built with Emscripten and tested in node | not yet measured | full | `ci:emscripten` | `src/isoline/binary/*`, `cmake/Isoline*`, `CMakePresets.json` |
| `system-core-cpp` | Isoline built offline against an installed core-cpp, and consumed from C++ and C | not yet measured | full | `ci:system-core-cpp` | `cmake/IsolineCoreCpp*`, `cmake/core-cpp-probe/*`, `cmake/IsolineDependencies.cmake`, `cmake/IsolineInstall.cmake`, `cmake/IsolinePicTwins.cmake`, `src/isoline/c/CMakeLists.txt`, `tests/c/CheckInstall.cmake`, `tests/cmake/check-install.cmake`, `scripts/system-core-cpp.sh` |
<!-- groups-table:end -->

The quick lane aims for a verdict in about 20 minutes. That keeps a fleet of agents landing changes
on master at the rate they make them. Each agent waits only for the checks that catch most breaks,
and the runners stay free for the other pull requests' runs.

## What the quick lane leaves out

- **Tests.** `scripts/ctest-shards.py shard --lane quick` leaves out three kinds of entries:
  - The stress, differential, fuzz, benchmark, timing and memory-cap executables
    (`QUICK_SKIP_EXECUTABLES`).
  - The threads lanes' T1 parts, a differential run inside an executable that is otherwise not one
    (`QUICK_SKIP_ENTRIES`); and the spec suite on debug code with its state compared at every instruction
    (`spec.debug-compare*`, `spec.debug-step-stress*`), of which it keeps a sample on one dispatch
    (`spec.debug-sample.*`). Every stop of the whole suite runs in the nightly differential run
    (`spec.debug-nightly-*`). And two scans that compile the sources for minutes, `enum-tables-current` and
    `c-api-require-reach`.
  - Any other entry its build's table measured above 90 seconds (`QUICK_MAX_SECONDS`), except those the quick
    lane keeps whatever they cost (`QUICK_KEEP_ENTRIES`): the threads lanes' rest and their race-free case, the
    default goldens (`isoline_crosshost_test` and `isoline_crosshost_x64_test`, their corpus parts included, but not
    `isoline_crosshost_test.linux`), and `install-core-cpp` and `install-examples`. Tests that share a fixture are
    left out together, so either of those two would take every install test with it. The shard's log names each entry
    left out for its cost.

  What remains takes about an eighth of the ASan suite's serial time: 46 minutes of 365.
- **clang-tidy on unchanged code.** The quick lane builds, with clang-tidy, only the translation units
  the change can give a finding (`scripts/tidy-selection.py`): a changed source, or one including a
  changed file at any depth. A change to `.clang-tidy`, the presets or the warning flags checks every
  unit.
  - A whole tree is more than one hosted runner checks in a job. There the full lane, and a quick run whose change
    selects as much, split the units over eight shards; a smaller selection takes a shard for each 190 of its sources
    (`TIDY_SHARDS`, `TIDY_SOURCES_PER_SHARD` in `scripts/ci-plan.py`). Our own runners take the whole in one job, as an
    ordinary build.
  - A hosted runner checks a selection, split or not, through `scripts/hosted-build.sh` and three units at a time: four
    at once all but filled its memory (run 52095919758).
  - The plan counts the sources from their include graph. Each shard then takes its share of the objects the build
    builds, by the same rule (`tidy-selection.py --shard`), and what those need first: the `isoline` tool, some 600 units,
    where one needs a file the tool generates. An object of the build that no compile command makes fails the shard, so
    that no unit is left to none.
  - A run shows every finding, not the first alone. Shard 1 runs the C headers' check.
- **Jobs.** The quick lane skips these jobs entirely:
  - Windows MSVC, x64 and ARM64 (the `windows` group, below), unless a label or a path rule enables it
  - GCC 14, debug and release (the `gcc` group, below), unless its label enables it
  - arm64 ASan, TSan
  - the C++26 and C++ modules lanes, coverage
  - CET shadow stacks, hardened libc++, the macOS hardened runtime and x86-64 builds
  - Linux arm64, the arm64 qemu smoke test, s390x
  - the module model alone with Emscripten (the `emscripten` group), unless a label or a path rule enables it
  - the AVX-512 kernel tiers under Intel SDE
  - the guest suites, the differential corpus, the fuzz smoke runs, the encoding oracles
  - Windows CFG/CET and arm64

CodeQL runs on master pushes and weekly, not on pull requests. It scans a build without tests
(`-DISOLINE_TESTING=OFF`), not the test binaries: with them the build has 3265 steps, and runs cut at 180
minutes had made 1165 and 1337. The arm64 benchmark is a workflow of its own
(`benchmark-arm64.yml`): the compiled engine's bars on arm64 (docs/performance.md). It takes hours, so on a pull
request it is the nightly-tier `bench-arm64` group, run only when the pull request carries `ci:bench`; neither
`ci:full` nor a change to the compiler runs it. A tag `bench-arm64/<name>` or a dispatch runs it on any commit, and
its own schedule (03:07 UTC, after Build's nightly run has released its arm64 runners) runs the nightly lane, which
measures master every night.

**Where performance is checked per pull request instead.** Each member of a train measures its instruction counts
on its own before joining (`scripts/benchmark.py instructions --compare`, CONTRIBUTING.md's
[Merge flow](../CONTRIBUTING.md#merge-flow)), so a regression stays attributable. A CI gate on the instruction
counts is tracked in #149. A change aimed at the arm64 bars asks for them with `ci:bench`.

The Project status workflow builds and tests nothing: it keeps the Status of the project board's issues
current (docs/project-board.md).

## Job groups

A **job group** is jobs that run together or not at all: those of about 45 minutes or more, or on scarce runners
(macOS Intel, Windows arm64), measured on the full runs above, and `emscripten`, a short one for its path rules. Each is a row of `GROUPS` in
`scripts/ci-plan.py`, with:
- **a tier.** The full lane runs every full-tier group, the nightly lane every full- and nightly-tier group. A
  nightly-tier group runs on a pull request only through its own label: neither `ci:full` nor a path rule ever
  enables it. The nightly-tier group is the job of hours: the arm64 benchmark bars. A deferred-tier group runs in
  no lane at all (below).
- **a label**, which adds the group to any lane, the quick one included: `ci:tsan` alone runs TSan beside the
  quick lane's checks, and nothing else. Labels combine freely. A `ci:` label that names no group is ignored, with
  a warning in the plan job.
- **path rules**, optionally. A pull request that changes a matching file runs the group, as one changing a
  fuzz target runs the fuzz smoke runs. Only a full-tier group has them.

**FreeBSD is deferred.** The owner deferred FreeBSD as a supported platform on 2026-12-10, to focus on features
first. Its code, its presets and `.github/actions/freebsd` are kept, but CI spends nothing on it: its two groups,
`freebsd-x86` and `freebsd-arm64`, are the deferred tier (`DEFERRED_TIER` in `scripts/ci-plan.py`). No lane runs
them, neither `ci:full` nor the nightly run, and they have no path rules, so a change to a FreeBSD source runs
nothing. They still run when asked for: a pull request labelled `ci:freebsd` (x86-64, 10 to 22 minutes) or
`ci:freebsd-arm64` (aarch64, emulated, five hours and more), or a dispatch naming them
(`-f groups=freebsd-x86,freebsd-arm64`). A merge group drops those labels, as it drops nightly-tier ones. Reviving
FreeBSD moves `freebsd-x86` back to the full tier with its path rules (`*FreeBSD*`, `*FreeBsd*`,
`.github/actions/freebsd/*`) and `freebsd-arm64` to the nightly tier. FreeBSD aarch64's build had outgrown a
300-minute cap (cancelled at 300 still compiling, 2026-12-09), so its job takes 355 minutes, just under the hosted
runners' 360; the fix, cross-compiling on the host and emulating only the tests, is tracked in #153.

The plan job lists the enabled groups in its `groups` output, and each group's jobs run when their group is in
it: `if: contains(fromJSON(needs.plan.outputs.groups), '<group>')`. The required checks are in no group, so
they run in every lane. A group's job is never a required check: a skipped one reports "skipped".

**GCC runs at night.** The owner took GCC's jobs out of the quick lane on 2026-12-16: their build and tests kept a
merge waiting for two hours and more on hosted runners, through the hours in which the developers' machines may work.
They are the `gcc` group (`linux-gcc-build`, the `linux-gcc` shards and the `Linux GCC (gcc-debug)`
verdict), which runs in the nightly run and the full lane, and on a pull request labelled `ci:gcc`, in the quick
lane's shape. Two things stand in for it:
- **Before a merge,** `scripts/gcc-gate.sh` compiles the change with GCC 14, debug and release, on the developer's
  machine, and runs no test (CONTRIBUTING.md's [Merge flow](../CONTRIBUTING.md#merge-flow), rule 5). Most of what
  broke under GCC alone were warnings of its own.
- **Every morning,** what the nightly run found is fixed before new work starts. A failure of GCC's alone may so be
  on master for a day. A release asks for a green full lane.

The ruleset still names the check `Linux GCC (gcc-debug)`. A run without the group reports it as skipped, which
GitHub counts as passed; a labelled pull request's failure still blocks its merge.

**Windows MSVC is a group, not a required check.** The owner took it off the ruleset's required checks on
2026-12-10: a required Windows check held every other change up behind Windows runners and MSVC's own breaks. Its
three jobs (`windows-msvc-build`, the `windows-msvc` shards, and the `Windows MSVC` verdict) are the `windows` group
(`BuildJobs.group` in `scripts/ci-plan.py`), which runs:
- on a pull request labelled `ci:windows`, in the quick lane's shape (x64, three shards of the quick share);
- on a pull request that changes a file of `src/`, `tests/` or `cmake/` whose path names Windows or MSVC
  (`Windows`, `windows`, `Win32`, `win32`, `Msvc`, `msvc`, `MSVC`), or an MSVC timing table (`scripts/msvc-*`): the
  Windows sources and the toolchain files among them. So does another core-cpp (`cmake/IsolineCoreCppPin.cmake`),
  whose Windows backends change with it. A document or a
  script about Windows is not Windows code, and runs nothing;
- in the full lane (`ci:full`, a dispatch) and the nightly run, x64's whole suite and ARM64's unit label.

A master push runs the quick lane, so it no longer builds Windows: a Windows break that the path rules miss shows
on the nightly run, whose report names it. The MSVC compile-cache store is then refreshed by the nightly run alone.

What stands in for the required check is local: before a change merges, `scripts/windows-affected.py` decides from
its paths and its changed lines whether it affects Windows, and when it does, `scripts/windows-gate.sh` builds it
with CI's MSVC under wine and runs the quick lane's Windows share (CONTRIBUTING.md's
[Merge flow](../CONTRIBUTING.md#merge-flow), rule 5; [docs/windows-gate.md](windows-gate.md)). The group's path
rules are the script's too, so a change CI runs Windows for is one the gate checks.

**When a label takes effect.** Build reads a pull request's labels when it runs, so adding a group's label takes
effect on the next push. To run a group now, dispatch Build on the branch:
`gh workflow run build.yml --ref <branch> -f lane=quick -f groups=tsan`. A merge group runs its lane's
groups and the full-tier groups of its members' labels. It drops a nightly-tier label (`LABEL_TIERS`), and a
deferred-tier one, and the plan log says so: the member ran that group on its own pull request, and the queue
waits for the required checks alone, so it would merge the group while an hours-long job kept a runner busy, again
for every group it re-forms.

## The SIMD tiers under Intel SDE

The `simd-sde` group's job, `x86-simd-tiers-sde` (P5b D27), runs x86-64's SIMD tiers under Intel SDE on a hosted
`ubuntu-24.04` runner, from a Release build: under `sde64 -hsw` (Haswell), whose chip check aborts on any EVEX
instruction, which proves by execution that the AVX2 tier holds none even where the host has AVX-512; and under
`sde64 -icx` (Ice Lake server), which runs the AVX-512 tiers on a runner without AVX-512. Under each it runs the
`[simd]` cases of `isoline_test`, and the imported suite's `simd/` and `relaxed-simd/` directories on the compiled
engine in both modes. Under `-hsw` the AVX-512 tiers skip, naming what Haswell lacks; under `-icx` no `[simd]` case
may skip. `scripts/simd-tiers-sde.py` holds the rows (`CHIPS`, `SPEC_DIRECTORIES`) and runs them, locally too:
`python3 -I scripts/simd-tiers-sde.py --sde "$(python3 -I scripts/fetch-tools.py --tool sde)"` over
`out/clang-release`. A spec directory joins once `tests/spec/compiled-skips.txt` skips none of it on x86-64, with
no edit here: until then its modules are skipped, and would execute no SIMD. SDE is pinned in `scripts/tools.lock`
(`sde.*`), downloaded and cached, never committed.

It is full-tier without path rules, so the schedule and a dispatch run it, and a pull request only through
`ci:simd-sde` or `ci:full` (D29: not on every pull request). A red night blocks the next merge that touches
`src/isoline/compiler/x86_64/` until it is green again. The other SDE job, `linux-avx512-sde`, covers the shared
bulk kernels' AVX-512 tiers and is in no group.

## A change to documentation alone

A pull request or a merge group whose changed files are all documentation runs no build or test job. Documentation
means the files matching `DOC_PATHS` in `scripts/ci-plan.py`: `*.md`, `docs/*`, `LICENSE*`, `NOTICE` and images.
The plan's `docs_only` output says so, and then:
- **The build, shard and clang-tidy jobs are skipped,** and so are the guest checks.
- **The verdicts are skipped too.** The ruleset counts a skipped required check as passed, as it does a
  draft's. clang-format and the vendor check still run.
- **The Documentation checks job runs** the suite's checks that read documents and nothing but the source tree
  (`DOC_CHECKS`): `docs/ci.md`'s tables (`ci-plan_test.py`), the README's badges, `docs/conformance.md`,
  `docs/c-api.md`'s Errors section and the website's pages. In any other run they are part of the shards' ctest (label `lint`).

Three things keep a documentation change on the build:
- **A document a test reads.** Some documents are read by a compiled test, a script the suite runs, or the
  configure: the README's example, `docs/cli.md`'s exit codes, `docs/embedding.md`'s limits, `docs/cache.md` and more. A
  change to one of these (`DOCS_READ_BY_TESTS`) is checked by the build alone, so it is never docs-only. The
  list is kept honest by a selftest: `ci-plan_test.py` scans the sources for every document they name outside a
  comment or a docstring, and fails until the document is listed there or in `DOCS_NAMED_NOT_READ`.
- **A label or a group.** A `ci:full` label or any enabled group asks for the build.
- **Another event.** A master push, a dispatch and the nightly run always build.

## The website

`website/` holds the pages of <https://contour-terminal.github.io/isoline/>, built by MkDocs Material
(`mkdocs.yml`). **A page holds no code of its own.** It includes marked regions of the programs and terminal
transcripts in `examples/website/`, so what a reader copies is what was tested:

- every example build compiles the programs, with the project's warnings and clang-tidy, and CTest holds each to
  its `<name>.expected.txt`, run in an empty directory with only the data it declares
  (`isoline_add_doc_example()`, `examples/cmake/IsolineDocExamples.cmake`; `ctest -L docs-examples`). The build tree's
  `docs-examples-manifest.txt` lists every file a page may show, with the CTest that checks it;
- the transcripts (`cli/*.console`) run against the `isoline` tool, and must print what they show;
- the lint `docs-examples-lint` (`scripts/check-site-pages.py`, its rules tested by `check-site-pages-selftest`) holds
  every code block of a page to including a file a CTest checks, in a language that fits it: an example's source or
  golden output, a transcript, or a command file under `examples/website/commands/`, whose presets, scripts, options and
  labels must exist. The README's blocks name what they show (`<!-- example: <path>#<sections> -->`) and must equal it.
  It also refuses a missing, empty or unterminated section, an example section no page shows, and an example that
  includes a header outside the module's public surface;
- `scripts/generated-blocks.txt` registers the generated blocks of the documentation; `generated-blocks-current`
  holds each to its page and, where a row names a generator, to what it prints. A code block inside one is exempt;
- `docs-requirements-hashed` holds `scripts/site-requirements.txt` to pinning every package by version and hash, which
  is installed with `pip install --require-hashes --no-deps`;
- the MkDocs hook (`website/hooks/isoline.py`, tested by `docs-hook-selftest`) stamps every page's footer with the
  project version, puts it on the home page, and writes `site/version.json` (`{"version", "commit"}`);
- given a Python with the pinned toolchain as `ISOLINE_DOCS_PYTHON`, `docs-snippets-options` proves the two snippet
  options the pages rely on, and `docs-site-strict` builds the site strict. `ctest -L docs` runs every docs check.

- `scripts/check-site.py` then reads the built site: every link and fragment must resolve, links under the site's own
  URL included, and every page must be reached from `index.html`, but for the rows of `scripts/site-unreachable.txt`,
  each with its reason (a row that matches nothing is a finding). `docs-site-check` runs it on the site
  `docs-site-strict` built; the workflow's weekly `links` job also asks every external link (`--external`), and
  `--live <url> --expect-version <v>` checks that the published site serves a version.

- the API reference (`/api/`) is Doxygen, pinned in `scripts/tools.lock`, over `docs/Doxyfile`, whose input is
  `docs/doxygen-surface.cfg`: the headers that declare the module's public names and the headers of what it
  re-exports, with every other internal name excluded. `scripts/docs-surface.py` writes the cfg and the API names page
  from the export lint's own walk of the header set (`walkSurface()`), and `docs-surface-current` holds both to it;
  `docs-doxygen` (given `ISOLINE_DOXYGEN`) writes the reference into the built site, fails on any Doxygen warning,
  and checks that it documents exactly that surface.

- every declaration of that surface carries a doc comment, on some declaration of its redeclaration chain, and so
  does every public or protected member of a class it defines and every enumerator: `docs-coverage-<module>`
  (`scripts/check-docs-coverage.py`, its member-kind table failing closed on a kind it does not know).

`scripts/site-gate.sh` is the local gate. It does all of that, runs the build commands *Get started* gives, builds the
`CMakeLists.txt` the embedding guide gives as a project of its own, and builds the site, where a missing region, file
or page is an error. The *Website* workflow (`.github/workflows/pages.yml`) runs the same script on a pull request that
touches the pages, the examples, or the API and tool they show. `scripts/site-gate.sh --pages-only` is the quick form
for work on the text. When the tool's output changes on purpose, `examples/website/check-transcript.py --isoline
<isoline> --update <transcript>` rewrites a transcript.

From `master` the workflow publishes the site, on a push or a dispatch only (never on a schedule), once the repository variable `ISOLINE_PAGES` is `on` and Settings >
Pages deploys from GitHub Actions. Both are a maintainer's to set.

## Build once, test in shards

The jobs behind the sharded checks (ASan, GCC and macOS, which the ruleset requires, MSVC, the `windows` group, and
coverage, the `coverage` group) compile each configuration once and test it in shards. Each configuration has two
jobs (`BUILD_JOBS` in `scripts/ci-plan.py`):
- **The build job** (`linux-clang-asan-build`, `linux-gcc-build`, `windows-msvc-build`, `macos-clang-build`,
  `linux-clang-coverage-build`) builds the tree, with the compile cache where its configuration has one (coverage has
  none). It uploads the tree as one artifact of the run, `build-tree-<build>` (`.github/actions/build-tree`).
- **The shard jobs** download that tree into the same path and run their share of its tests
  (`.github/actions/ctest-shard`). They compile nothing and start no compile cache of their own.

Coverage's verdict is its report job (`linux-clang-coverage`, one per architecture): it restores the same tree, for the
instrumented binaries llvm-cov reads, merges the shards' profiles into the report and the ratchet, and then checks the
build and the shards.
- **A failed test does not hide the report.** Its shard still uploads its profile, and the report is written and uploaded
  over the profiles there are. The verdict is red all the same, and a warning says that the report may be partial. A shard
  cancelled at its limit has no profile.
- **Two scans are left out** by the `clang-coverage` test preset: `enum-tables-current` and `c-api-require-reach` compile
  the sources for minutes and run no binary of the build, so they cover no line. The full lane's ASan and
  `linux-arm64-clang` jobs run both.
  - The modules lane's `clang-22-libc++-install` row leaves them out too (`testExclude`); its `clang-22-asan` row runs
    both. In the nightly run 52394609269 (2026-12-29) the row was cancelled at its 350 minutes, after 215 of build and
    134 of tests, with 9238 of 9402 tests done and none failed. Its runner was about 1.4 times slower than the one of
    run 52310837691 (145 and 98 minutes), where the two scans took 61 of the 98. GitHub ends a hosted job at 360, so
    the limit cannot follow.

Each sharded row of `MATRICES` names its configuration in `build`. The build jobs' matrix is derived from the shards'
rows, one row per configuration (`buildRows`). In the full lane, ASan and MSVC have an x86-64 and an arm64
configuration, and GCC has a debug and a release one. Coverage has an x86-64 and an arm64 configuration in either lane.

**A hung transfer is cut, and a download repeated.**
- **A save** has `timeout-minutes: 30`. It takes about 8; without the bound, a hung upload once held a Windows build job
  for over an hour, and could have held it until the 6-hour job limit.
- **A restore** downloads through `scripts/fetch-artifact.py`, in up to three attempts. Each ends after ten minutes, or
  after one without a byte, and the next goes on from what has arrived. The whole is held to the digest GitHub recorded.
  `actions/download-artifact` has no such limit: twice on 2026-12-27 it hung until the step's 30 minutes were over
  (jobs 161038902086 and 161164530000). The step has 45 now, for three attempts and the unpacking, and on a hosted Linux runner
  the removal of the SDKs before them, up to 2 minutes ("Room for a hosted build").
- **No tree at all**, after a failed build, fails the shard at once, and so does a token without the right. A rate limit
  of the API is a failed attempt, told in GitHub's words. The next waits as long as GitHub asks, within the ten minutes.
- The script asks GitHub's API with the job's token, so a job that restores a tree names `actions: read` in its
  `permissions`. A fork's pull request may have it.

**What the artifact holds.** The artifact is the whole build tree, packed as a tar and compressed with zstd. The tests
use more of the tree than their executables:
- they build targets through it (`cmake --build --target`: the C headers' checks, the compile-fail cases);
- they install from it (the install and consumer tests);
- they read its objects (`interpreter-spectre-select`), its `compile_commands.json` and its generated files.

A tar keeps the executable bits and the modification times, which a zip would lose. The shard dates the checkout's
files before the tree's outputs, so a test that builds a target builds that target alone. Without that, the fresh
checkout is newer than the tree, and Ninja would rerun the configure and rebuild everything the target depends on.
The tests name every path absolutely. A runner image gives each of its jobs the same workspace: the build records
it, and the shard checks it.

**What a shard installs.** It installs the build's toolchain: the tests compile with it and run Ninja. It starts
`pace-kv` on an empty store, without restoring one: the tree compiles through `pace-cc`, so the few targets a test
builds do too.

The MSVC build and its shards also install one exact Python (`WINDOWS_PYTHON_VERSION` in `build.yml`). The tree names
its interpreter by a path that holds the whole version (`…/Python/3.15.3/x64/python3.exe`), and while GitHub rolls out
a runner image, two jobs of one run can get images with different ones: every test run by Python then ends as
*Not Run* in the shard.

**Room for a hosted build.** A GitHub-hosted Linux runner has 4 processors, 16 GB of memory and about 85 GB of free
disk. One that runs out of memory or disk is shut down in the middle of a step: the job ends with exit 143 and "The runner
has received a shutdown signal", or with "lost communication", and none of its later steps runs. Until 2026-12-26 this
ended most of the full lane's builds. The test executables come up for linking together, at the build's end; the largest
links take 7 to 8.4 GB each under ASan and in a GCC debug build, and Ninja ran four at once. These keep a build inside
its runner:
- **One link at a time.** `cmake/IsolineLinkPool.cmake` puts every link of a Linux build into a Ninja pool, sized by the
  memory the build may use (`ISOLINE_LINK_MEMORY_MIB` a link): the machine's, or the cgroup's limit where that is
  smaller. A hosted runner so links one executable at a time, and a job needs no setting of its own.
- **One heavy compile at a time.** `cmake/IsolineCompilePool.cmake` does the same for the two files whose compiles take
  several times any other's memory, `compiler/x86_64/StepInterpreter.cpp` and `compiler/arm64/StepInterpreter.cpp`: as
  many at once as half the build's memory holds, one on a hosted runner. Every other compile keeps a processor each.
  - Measured (hosted runners, uncached x86-64 ASan builds that passed): 0.6 GiB of 15.6 were available at 05:24:23 in
    job 163786674043 (run 52903658957), and 0.9 at 05:46:23 in job 163053986660 (run 52686781985). In both builds, the
    two times the available memory fell below 1.5 GiB ended as these two files did, once in `isoline_core` and once in
    `isoline_core_pic`.
  - Estimated (on Windows, clang++ 22 with the ASan build's `-O0 -g` and sanitizers, 2026-12-31): peak working sets of
    4.5 GiB (x86-64's) and 4.2 (arm64's). The next largest of `isoline_core`'s 208 compiles took 1.7, the interpreter's
    dispatch files up to 1.0, and the median 0.6.
  - Likely, not proven: that this memory is what lost the ASan build's runner twice in a row (run 52884505010,
    attempts 1 and 2, "lost communication with the server"). Its log was lost with it.
  - A pool for single files needs CMake 4.2. The runner images have 3.31. There each of the files' objects depends on
    the one before it instead, those of `isoline_core_pic` after those of `isoline_core`. That chain has costs a pool
    has not: an edit of the first file recompiles the second, and if the first fails, the second's errors stay unseen,
    even with the `-k 0` below. A build that may run two of these compiles or more, from about 18.4 GiB of memory, has
    no limit at all before CMake 4.2.
- **The compile cache's daemon keeps 512 MiB** (`--max-memory`, `.github/actions/pace`). By default `pace-kv` keeps up
  to a quarter of the machine's memory, and reads a build's whole store into it at the first hit. The hosted jobs with
  the ASan store had 9.5 to 10.1 GiB available before their builds began, and the coverage builds, which have no store,
  14.3 (runs 52903658957 and 52686781985). The GCC debug build, whose store is as large, began with 14.4 (job
  163786673978): presumably nothing had hit its store yet. `pace-kv` 0.8.0, on Windows and with a store of synthetic
  entries, held 4.0 GiB after plain GETs of 5.5 GiB with the default a hosted runner gets, and 0.5 with this one, and
  answered them as fast (2026-12-31).
- **`scripts/hosted-build.sh`** runs the build command of every job of `build.yml` whose Build step builds a whole Linux
  tree, and the builds of a milestone's fuzz campaign (`fuzz-campaign.yml`). The exception is `codeql.yml`, whose tool cache the script would delete. On a hosted runner it passes
  `cmake --build` `-- -k 0`, so that a failing build reports every error in one run and not the first alone. There it also
  adds 8 GB of swap (not in a container, which may not), and deletes about 18 GB of preinstalled SDKs beside the build. A
  container job mounts those under `/host`. The largest tree, clang-asan's, took 77.0 GB on x86-64 and 84.2 GB on arm64
  on 2026-12-28 (below), and a shard's tests write more. Elsewhere it only runs the command.
- **The build yields to the runner.** On a hosted runner the script runs the build at `nice` 10 and as the kernel's
  first choice to kill (`oom_score_adj` 1000). It also puts it in a cgroup of its own, whose memory limit is 2 GiB
  below what is available as the build begins, and 4 GiB at least. Until 2026-12-31 it was 2 GiB below the machine's
  memory, 13.6 GiB. With 9.5 available, a build could not reach that before the machine ran out, so the limit
  protected nothing, and hardly any of the build's memory went to the swap (0.2 GiB at the low point above). A build
  that outgrows its memory and the swap then loses a compiler or a linker, not its runner: the log has the failed
  step, and an error that counts the processes killed. A container may not make a cgroup, so the C++26 and GCC modules
  jobs have the priority and the kernel's choice alone.
- **The hosted debug GCC builds link without debug information** (`-Wl,--strip-debug`, the workflow's
  `HOSTED_GCC_LINK_FLAGS`): `linux-gcc-build`, `linux-gcc-cxx26` and `linux-gcc-modules`. GNU ld then leaves out the
  objects' debug sections and skips their relocations. The objects keep theirs, so the compile cache's entries stay the
  same, but a debugger or a backtrace finds no line numbers in these trees' executables.
- **The hosted ASan builds link with lld** (`CMAKE_LINKER_TYPE=LLD`): `linux-clang-asan-build` and the ASan row of
  `linux-clang-modules`. Their executables keep the debug information, for the line numbers of ASan's reports. With the
  protection above in place, the x86-64 build still lost its runner after 89 minutes (run 52068090359, 2026-12-27). On
  arm64, whose build passed, 4.9 GiB went to swap within a minute around the GNU ld link of `libisoline_c.so`, beside
  three compiles. That memory was the cause on x86-64 is likely, not proven, and what lld saves is not measured yet. Our
  runners keep their linker.
- **Those lld links compress their debug information** (`-Wl,--compress-debug-sections=zstd`, the workflow's
  `HOSTED_LLD_LINK_FLAGS`), since 2026-12-28. Since #563 the clang-asan tree takes 77.0 GB on x86-64 and 84.2 GB on
  arm64 (run 52186388481), where it took 53.2 and 55.6 (run 52146417035). The build left 16 and 18 GB of the disk, of
  which packing the tree takes 14.0 and 15.7. With more tests the arm64 job's disk filled while it packed ("No space left
  on device", run 52203383830), and its log was lost with the runner. Of the 77 GB, 59 are 247 linked executables, 11 the
  objects and 6 the archives. Debug sections are 589 MB of the `isoline` executable's 1234, which zstd reduces to about
  87 (zlib to 167), and 185 of `isoline_memory_test`'s 510, reduced to 37. Those figures come from compressing the
  sections offline. Run 52231752920 (2026-12-28), with more tests than master has, measured the compressed tree at
  59.95 GB on x86-64 and 66.41 on arm64. Its archives stay about the same, 14.06 and 15.84 GB, and 32.8 and 39.2 GiB of
  the disk were free at the least during those builds. The line numbers of ASan's reports stay.
- **A shard makes room before it downloads its tree.** It has the archive and the unpacked tree on disk at once, and an
  x86-64 shard starts with about 85 GB free and has about 103 after `--make-room`. On a hosted Linux runner, `restore` of
  `.github/actions/build-tree` therefore first runs `scripts/hosted-build.sh --make-room`, which deletes the SDKs the
  build jobs delete and does nothing else. It waits for the removal, about two minutes. No job that restores a tree uses
  them.

The points on yielding and on the GCC links are from 2026-12-27, as the one on lld is. With the link pool and the swap
in place, the `gcc-debug` build still lost its runner after 82 minutes ("lost communication", run 52049296094), and its
log with it. That three compiles beside an 8.4 GB link starved the runner of memory is the likely cause, not a proven one.

The script logs the memory, swap and disk left every 30 seconds, and `free` and `df` after the build, failed or not. It
does so in the build's own step, because a runner that is shut down runs no other: read the last `[room]` lines first.

**Room for the tests.** The two GCC container lanes, C++26 and modules, test in the tree they built, beside its objects.
The modules lane's shard 2 filled its runner's disk that way, 34 minutes into its tests (run 52049296094, 2026-12-27).
- **Their Test step runs through `scripts/hosted-build.sh --tests`.** It logs the same `[room]` lines, and changes nothing
  about how the tests run. A runner whose disk is full is lost with its log, so the script stops the tests, as a failure,
  when less than 2 GiB is left. After them it lists the largest directories of `out/`.
- **An install test removes what it made** once it passed or skipped (`tests/cmake/check-install.cmake`). Each mode had
  left its installed prefix, a copy of that and its consumer's build: 2 to 8 GB a mode in an MSVC debug build. A failed
  one leaves them, to look at. `ISOLINE_KEEP_INSTALL_PREFIXES=1` in the environment keeps the installed prefixes.

**A failed build.** The shard jobs run whenever the plan did (`!cancelled()`), never skipped by a failed build. Each
finds no tree to download and fails. The verdict job, which needs the build job and the shards, fails with them, under
the check name the ruleset requires. A shard needs its job's whole build matrix, so in the full lane the x86-64 shards
wait for the arm64 build too.

**Shard counts.** The quick lane's counts aim at about 20 minutes of tests a shard. On master's quick run of
2026-12-10, the quick share took 49 minutes of tests under ASan, 41 under GCC debug, 54 under MSVC and 52 under Apple
Clang. That makes three shards each. The full lane's counts are unchanged.

**Four hours for the tests.** The shard jobs of ASan, GCC, macOS, MSVC and coverage have 240 minutes, and so have the jobs
that build and test the same entries in one: `linux-arm64-clang`, `macos-hardened-jit` and `windows-cfg-cet`. Until
2026-12-27 they had 120, which slow hosted runners reach:
- 8 of 10 MSVC shards were cancelled with 10 to 40 entries left, all in the crosshost matrix (run 52049296094), and all 10
  the night before.
- `linux-arm64-clang` built for 112 minutes on a slow runner and was then cut (run 52065848169). An ordinary one took 63,
  and 51 for its tests.

The shard counts are still sized for 120 minutes: the limit is room for a slow runner, not for more tests.

**Twice the slowest.** Hosted runners differ by a factor of about two in speed, so every other long job's limit is at least
twice its slowest successful run, rounded up to a half hour, and at most 350 minutes, ten below GitHub's own. The times
are those of five runs of 2026-12-26 and 27. `linux-clang-tidy` had no full run that passed: it was cancelled at 120
minutes, and is split into shards. The slowest of six took 170 minutes (job 161089088968), the slowest of
eight, three units at a time, 167 (run 52146417035), so the job has the 350. The Documentation site was cancelled at 75,
its tests passing until then. The Website workflow's job runs the same gate: it took up to 56 minutes and was cancelled
at 60, so it has 120. A job that nears its limit gets a new one by the same rule.

## Draft pull requests

Build, CI full and the arm64 benchmark run nothing on a draft. The plan job is skipped there, and with it every
job that needs it; the few jobs that need no plan (clang-format and the vendor check) carry the same
condition, `github.event.pull_request.draft != true` (`DRAFT_SKIP`). A draft's checks report as skipped: it cannot
be merged or queued anyway. Marking it ready for review (`ready_for_review`) starts the run that counts, in the
lane and groups its labels give.

## The nightly runs

Three workflows test master every night: Build's nightly lane, the whole differential corpus
(`differential-nightly.yml`) and the arm64 benchmark bars (`benchmark-arm64.yml`). `NIGHT` in
`scripts/nightly-run.py` holds them.

- **A timer of ours starts them** at 23:00, 23:54 and 00:44, local time, by a dispatch on master: GitHub starts a
  scheduled run when it has room, which for ours was 10 to 19 hours late on every day of December 2026 looked at. They
  came in the afternoon then, and took the hosted runners the day's merges waited for. The timers are systemd user
  units on one machine that is on at night: `scripts/nightly-run.py install` puts them there, `uninstall` removes them,
  and `systemctl --user list-timers 'isoline-nightly-*'` shows them. The machine only sends the request.
- **They leave our machines alone.** The nightly lane's jobs run on hosted runners whatever the switches say
  (`HOSTED_LANES` in `scripts/ci-plan.py`): the machines stand beside people who sleep then.
- **The schedules stay, as the fallback.** A scheduled run looks for the night's run first (the job
  `yield-to-the-night`), and cancels itself when there is one. A night without one, the machine off or its login
  expired, gets the late scheduled run in full. So does one whose check fails. A cancelled run was no run.
- **The report covers both.** A failed nightly lane opens the issue *Nightly full CI fails on master*, or comments on
  it, and the next green one closes it, whoever started it.

A milestone's fuzz campaign (`fuzz-campaign.yml`, [fuzzing.md](fuzzing.md#a-milestones-campaign)) is no
nightly run of these: GitHub's own schedule starts it, late or not, while a row of the milestone is not done, and its
`custody-check` job reads back every log and artifact of the run before it is green.

## The full lane

A break that only the full lane catches lands on master and is fixed forward. The nightly run's
`nightly-report` job opens the issue **"Nightly full CI fails on master"** listing the failed jobs. On a
later failed night it comments on that issue, and the next green night closes it.

A pull request that may break what the quick lane does not run should carry the **`ci:full`** label:
- a change to a platform layer, the memory model, threading, the modules build, or contracts
- a toolchain or CMake change

Adding the label starts the full lane at once (`.github/workflows/ci-full.yml`; its checks are named
`CI full / …`), and every later push runs it in Build itself. Before merging such a pull request, wait for
the full lane, rather than auto-merging on the quick lane's checks.

A dispatch of Build chooses its lane. On master, the full lane also publishes, as the nightly run does:
the badges, the cache refresh, the report. `lane=nightly` runs the nightly-tier groups too, and `groups` adds
single ones to any lane.

## Merging

How work lands is CONTRIBUTING.md's [Merge flow](../CONTRIBUTING.md#merge-flow): at most two ready pull
requests per session, two-way review, and ready pull requests landing together as merge trains. This is
CI's side of it.

The ruleset does not require a branch to be up to date with master: a train tests the combination instead.
Build also runs on the merge queue's `merge_group` events, so enabling the queue in the ruleset is a settings
change alone:
- **The same checks.** A merge group runs the jobs a pull request runs, under the same names, so the four
  required checks report for it. Build has no path filter, which `merge_group` would not honour anyway.
- **The lane.** A `merge_group` event carries no labels. The queue merges each pull request of a group as a
  merge commit onto the one before, so `scripts/ci-plan.py` walks the group's first-parent chain from its base
  to its head: one merge per pull request, whose second parent is that pull request's head. The API names the
  pull request of each head, with its labels. The group takes the full lane when any of them carries
  `ci:full`, and also when any of this cannot be read (a failed request, a commit that is not such a merge, a
  head with no pull request): a failure to look never lets a `ci:full` change merge on the quick lane. The
  group runs its lane's job groups, and the full-tier ones of its members' labels; a nightly-tier label is left
  to its pull request ([Job groups](#job-groups)). A failure to read them runs the full-tier groups, which the
  full lane does anyway. A
  transient failure of a request (a 5xx, a 429, a timeout, a dropped connection) is retried first, twice, after
  2 and 4 seconds or the response's Retry-After up to 10, so that one blip does not cost a group of 20 minutes
  the full lane's hours; a 401, 403 or 404, or a malformed answer, is not retried.
- **clang-tidy** checks what the whole group changes, diffing its head against its base: a group's run that
  passes merges every pull request queued ahead of it too.
- **Concurrency.** Each queue entry runs on its own ref (`gh-readonly-queue/master/pr-<number>-<sha>`), so it
  cancels neither its pull request's run nor another entry's.
- **Not in the queue.** The arm64 benchmark, CodeQL and the Scorecard have no `merge_group` trigger. A
  member's performance is measured on its own pull request, before it joins a train, so that a regression
  stays attributable.
- **Caches.** A queue entry, like a pull request, saves no cache: [The compile cache](#the-compile-cache) says
  which runs do.
- **A train by hand** merges its members after its own green run, when their own required checks may be stale
  or cancelled; the ruleset then refuses `gh pr merge`, and the train's green run on the identical tree is what
  licenses `--admin`. The check that `master`'s tree is the train's is mandatory after it
  ([Merge flow](../CONTRIBUTING.md#merge-flow), rule 6).

A semantic conflict between two pull requests merged outside a train shows on the master push's quick run,
or on the nightly run.

## The compile cache

The jobs of the quick lane, and their full-lane rows, compile through
[Pace](https://github.com/LASTRADA-Software/pace) 0.8.0 (`.github/actions/pace`).

**How a run uses it.** The action works in four steps:
1. It installs `pace-cc` and `pace-kv`, each archive checked against its pinned SHA-256.
2. It restores the job's store from the GitHub Actions cache.
3. It starts `pace-kv` on that store.
4. It compiles a probe through `pace-cc` until `pace-kv` answered three in a row, a hit or a miss, for up to two
   minutes, and logs the wait (`scripts/wait-for-pace.sh`). One answer is not enough: at the first hit `pace-kv`
   answers, then reads the rest of the store into memory, and serves nothing until that is done. The configure's
   single probe (a 2-second exchange, capped at 10 seconds) then finds no cache, and the build compiles uncached. That
   this is the cause is likely, not proven: of twelve jobs with a restored store (runs 52686781985 and 52903658957),
   the nine whose step 4, then content with one answer, had it after 0 s all failed the configure's probe 5 to 8
   seconds later ("fetch exchange failed"), as the builds 163053986660 and 163786674043 did. The three that waited 2
   seconds or longer passed it. The probe uses the system's C compiler, or `cl` on Windows, so a Windows job enters
   the MSVC developer environment first.

The configure's `cmake/portable/CompileCache.cmake` then finds the daemon answering and compiles
through `pace-cc` (docs/compile-cache.md).

**Which run writes a store.** There is one store per build variant: the matrix row's `pace` column,
for example `clang-asan-x64` or `gcc-debug`.
- **Master's runs** save each store from the variant's build job, right after the build and before the shards
  test, under a new key. The same step then deletes the store's earlier entries. The nightly run and a dispatch on
  master always save. A master push saves only when the store's newest entry is two hours old or more
  (`STORE_SAVES` in `scripts/ci-plan.py`, the plan's `store_save`).
- **An ASan build that does not finish** on master saves its store too, under the same two-hour rule, so that the
  next build starts from what it compiled:
  - The Build step has a limit of its own, 270 of the job's 300 minutes. A build that reaches it fails, and the job
    goes on to the save. With few cache hits, a hosted runner's four CPUs made 1645 of 3100 steps in 100 minutes
    (2026-12-26), so the whole build takes some three hours there.
  - The save runs in a cancelled job as well (`if: always()`), as when a newer push replaces the run. GitHub gives
    such steps five minutes.
  - A runner that GitHub shuts down (exit 143), as when its memory runs out, saves nothing: see "Room for a hosted
    build" above.

  Before this, no ASan build of master saved its store from 2026-12-23 to 26: each was cancelled, ran into the job's
  limit or lost its runner, and the next one started from the same old store.
- **A pull request's run** reads the store master saved last. It never writes one.

So a pull request's compiles hit on every translation unit it shares with master as of that save. Before master
pushes saved, the stores were refreshed only by a nightly run that started hours late. After a merge that changed a
widely included header (#107), every pull request compiled cold until the next night: GCC went from 1.3 to 24–32
minutes, MSVC from 2.6 to 32–46 (#154).
Hits need the same checkout path, which GitHub's runners give every run of the repository.

**What else is cached, and where from.** The repository's caches share 10 GB, and GitHub evicts the least
recently used entry first. A store that has just been saved, and not yet read, is the first to go. Two rules keep
the stores in:
- **Only master saves.** The other caches (the pinned tools' archives, `llvm-mc`, SDE, the sysroot, the crates,
  the differential corpus) restore everywhere and save only on a run of `refs/heads/master`
  (`actions/cache/restore`, then `actions/cache/save` under `if: github.ref == 'refs/heads/master'`).
  A pull request's or a queue entry's entry would be read by no other run: on 2026-12-10, before this rule,
  6 of the 10 GB were such entries, and the ASan store had been evicted. Their keys hash `scripts/tools.lock`
  or the sysroot's script, so a pull request that changes one of those downloads the tools anew.
  FreeBSD's VM images are cached by `vmactions/freebsd-vm` itself, outside this rule.
- **One generation per store.** The job that saves a store deletes its earlier entries right after the save.

**Size.** A store is capped at 1.5 GB on disk, after compression (the action's `max-disk`). By 2026-12-10 the
GCC, MSVC and ASan stores had reached the former 1 GB cap. Past its cap, a build's later objects evict its earlier
ones, so the next build in the same order hits almost nothing, and the hits do not tail off first. `finish` prints
each saved store's share of the cap, and warns at 90 %. Six stores of one generation each, about 4 GB on
2026-12-10, fit the repository's 10 GB of caches beside the tools' archives.

**Builds without a cache.**
- The C++ modules, coverage and C++26 contracts lanes: Pace 0.8.0 caches none of them.
  [LASTRADA-Software/pace#1796](https://github.com/LASTRADA-Software/pace/issues/1796) asks for modules
  and coverage.
- Windows ARM64: Pace ships no build for it.

**Failure handling.** A store `pace-kv` will not open is dropped, and the run starts with an empty
store. A daemon that does not start, or does not answer the probe within two minutes, leaves the build
compiling uncached. Neither fails the run, but neither is silent:
- A daemon that does not answer the probe is a warning, with `pace-kv`'s log.
- So is a configure that chose no `pace-cc` launcher while a store was at hand: `finish` reads the build tree's
  `ISOLINE_CXX_COMPILER_LAUNCHER`.
- Either way, the job saves no store: a store the build did not use is the one it restored, and saving it would
  pass off old objects as the night's.

`cmake/portable/CompileCache.cmake` is a verbatim copy of Pace's, so its probe's single attempt is changed
there, not here. The action's probe in step 4 is what makes it reliable.

**Statistics.** Each build job's `finish` prints `pace-cc --show-stats` to its log and to its summary, and one line
to search for across runs, also shown as a notice:

```
pace-stats store=gcc-debug compiles=1621 hits=1598 misses=23 hit-rate=98.6%
```

`gh api repos/<owner>/<repo>/actions/jobs/<id>/logs | grep pace-stats` reads it; the job summary is not in the
API. A build that compiled nothing through `pace-cc` did not use its store, which is then not saved.

## The pinned core-cpp

Every job builds the core-cpp release `cmake/IsolineCoreCppPin.cmake` names, whatever its machine has installed: the
presets set `ISOLINE_CORE_CPP=fetch`, and a job that configures without one passes it. `.github/actions/unicode-data`,
which every job that configures runs first, fetches the release's archive into the workspace's
`.cache/isoline-core-cpp`, where the configure finds it (`ISOLINE_CORE_CPP_ARCHIVE_DIR`), and `actions/cache` keeps it
under a key of the pin. A new pin is a change to a file that `scripts/ci-plan.py` (the `windows` group),
`scripts/windows-affected.py` and `scripts/tidy-selection.py` treat as a change to core-cpp's sources.

The exception is the `system-core-cpp` group's job, which builds as a distribution does. `scripts/system-core-cpp.sh`
installs core-cpp, configures Isoline with `ISOLINE_CORE_CPP=system` and no network, runs the tests of the cache and of
the C API, and consumes the installed package from C++ and C. It runs on any Linux machine; `--core-cpp <tree>` takes a
core-cpp that is not released yet.

## libunicode's Unicode data

core-cpp's `core::text` links libunicode, which CPM fetches, and libunicode's configure generates its tables from
the Unicode data: `UCD.zip`, `IdnaMappingTable.txt` and `IdnaTestV2.txt`. By default it downloads them from
www.unicode.org, which times out on, or refuses, GitHub's runners: on 2026-12-22 that failed every pull request.
So no CI configure downloads them. The three are pinned in `scripts/tools.lock` (the `unicode-*` rows, platform
`any`), and every job that configures runs `.github/actions/unicode-data` first. That action fetches them through
`scripts/fetch-tools.py`, which retries and verifies them, into the workspace's `.cache/isoline-unicode-data`, and
`actions/cache` keeps them under a key of those rows. `cmake/IsolineUnicodeData.cmake` hands them to libunicode
(`LIBUNICODE_UCD_DIR`, `LIBUNICODE_IDNA_DIR`). Every workflow sets `ISOLINE_REQUIRE_UNICODE_DATA`, so a configure
that would still download them fails instead, naming the fetch. A new job that configures Isoline needs the action.
Outside CI, Isoline's own configure fetches the data into `fetch-tools.py`'s cache (`~/.cache/isoline-tools`), once
for every tree and worktree.

## Self-hosted runners

Trusted runs build and test their Linux x86-64 required checks on our own machines (`self-hosted, linux, x64,
isoline`), where the compile cache persists between runs and a configuration's tests run eight at a time. Everything
else, and every run that is not trusted, stays on GitHub's hosted runners.

**Which jobs.** `RUNNER_JOBS` and `SELF_HOSTED_MATRICES` in `scripts/ci-plan.py` are the whole list:
- `linux-clang-asan-build` (x86-64) and `linux-gcc-build`, each building and then testing its configuration in the
  one job, eight tests at a time (`ctest --parallel`). A shard job would download the tree the build uploads, 2.7 GB
  for ASan, and our uplink carries about 6 MB/s. The shard matrix leaves those rows out, and the plan's `sharded`
  output tells the verdict jobs that no shard job ran for a configuration whose every build tested itself.
- `linux-clang-tidy` and the documentation site (`docs`), which wait for the plan, seconds, for their runner.

**The light jobs stay hosted** (`HOSTED_JOBS` in `scripts/ci-plan.py`, issue #214), in every run, trusted or not:
the plan itself, the vendor check, clang-format, the four verdict jobs, the documentation checks and the guests'
checks (`extension-guests`, `benchmark-guests`). Each takes seconds to minutes and needs neither our compile cache
nor our toolchains: the guests' checks fetch their pinned tools through the Actions cache, and clang-format is
apt.llvm.org's build of the release our image runs. On our runners they queued behind the hour-long ASan builds of
the one desktop runner, and with the plan every job of the run waited, for hours on 2026-12-22 and 23. Their
`runs-on` names `ubuntu-24.04` itself, and the plan's `runners` output leaves them out; the jobs that need no plan
(`PLANLESS_JOBS`: the plan, the vendor check and clang-format) start with the run. The price is the hosted queue: a
hosted job waits for a hosted runner like any other, which under the organization's cap of concurrent jobs took more
than 20 minutes on 2026-12-10, the day GitHub's hosted runners twice stopped starting jobs for hours. A trusted quick
run's builds still need no hosted Linux runner; should the hosted queue prove the worse wait, a light slot of our own
with a label of its own is the other way out the issue names. `ci-plan_test.py` holds the workflow to the table.

Not routed, and why: TSan lowers a kernel sysctl, which no container may; the arm64 cross lane needs binfmt and
podman; the hardware proofs (CET shadow stacks, AVX-512 under SDE, arm64 PAC) need the hosted kernels and CPUs; the
jobs with a `container:` of their own would need nested containers. Coverage, modules and s390x wait for capacity
to be measured. The publishing jobs hold write tokens.

**The trust rule.** Our runners take a run only when `TRUST_RULES` trusts it:

| Event | Trusted when |
| --- | --- |
| `workflow_dispatch` | always (write access) |
| `schedule` | always |
| `merge_group` | always (pull requests already let in) |
| `push` | to `master` or a `train/*` branch |
| `pull_request` | its head is a branch of this repository; a fork's never |

Any other event (`pull_request_target`, `issue_comment`, ...) is not trusted. The routing in `ci-plan.py` is not the
boundary, though: a fork's pull request runs the fork's own workflow file, which could name our labels itself. The
boundary is the runner image's job-started hook (`.github/runner/image/job-started.sh`). It applies the same rule
before a job's first step, and a refusal **ends the runner**: it sends SIGKILL to every process of the runner's user,
the Listener and the Worker among them, which ends the container. Failing the hook would not be enough. The runner
runs it as an ordinary pre-job step, so a failed hook only fails the job, and every later step with `if: always()` or
`failure()`, and every action's `pre:`, would still run. The hook's environment starts empty, with `GITHUB_*` from the
job's `github` context, so a workflow can neither forge the event nor change what the hook does. `ci-plan_test.py`
runs the hook's rule against the plan's, and checks that a refusal stops. Only the installed hook kills: the
repository's copy, run by hand, exits. Besides the hook:
- The runners are registered to this repository alone.
- Every outside contributor's pull request waits for a maintainer's approval before any workflow runs
  (`approval_policy: all_external_contributors`). A maintainer approving a fork's change to `.github/` reads it
  first.
- **No gate on GitHub's side, by choice (the owner, 2026-12-10).** An organization runner group would refuse a
  fork's edited workflow before any runner saw it. The group would hold our runners, limited to this repository and to
  `.github/workflows/build.yml` on its branches ("selected workflows"). GitHub cannot tell a fork's pull request from
  ours, though: both run at `refs/pull/<n>/merge`. So limiting the group to branches would send every pull request,
  ours too, back to hosted runners. Pull requests stay on our runners instead, defended by the hook's SIGKILL, which
  a regression probe verifies on every machine, and by the approval of every outside contributor's run. The group is
  the escalation path. Should the hook ever prove insufficient, an organization owner creates it with
  `.github/workflows/build.yml@refs/heads/*`. `TRUST_RULES` then sends `pull_request` to hosted runners, and the
  supervisors register at the organization with a token holding its "Self-hosted runners" permission instead.

**The kill switches.** Each kind of runner of ours has a repository variable of its own (`PLATFORMS` in
`scripts/ci-plan.py`), `on` or `off`; absent means off.
- **`ISOLINE_SELF_HOSTED`, the Linux machines.** Their jobs, and those of `RUNNER_JOBS`.
- **`ISOLINE_SELF_HOSTED_MACOS`, the Mac.** The macOS build and its tests.

Off, that kind's jobs run hosted and nothing else changes, so a dead machine never strands a run:
`gh variable set ISOLINE_SELF_HOSTED --body off`, then re-run the runs that wait. The plan logs which it chose
(`runners ours` or `runners hosted`). A run that saves a compile-cache store (master's) keeps the sharded jobs hosted
even when the switch is on. Hosted runs compile from those stores, and
our runners save none.

With every machine of a kind off, a trusted run's jobs of that kind would wait in the queue up to GitHub's 24 hours.
So a watchdog checks every 10 minutes (`.github/workflows/runner-watchdog.yml`, `scripts/runner-watchdog.py`, on a
hosted runner). It judges each kind apart, so a Mac that is off sends the macOS rows back to hosted runners and nothing
else.
- **What it checks.** For each kind whose switch is on, it looks for an online runner carrying every label of the kind,
  and counts the checks in a row that found none (`<switch>_MISSES`).
- **What it does.** At two misses it turns that kind's switch off and opens an issue, or comments on the open one.
- **What it never does.** It never turns the switch on. Someone does that once the machines are back, then re-runs
  what waited.
- **Its token.** It reads the runners and writes the variables with the project's App, which holds
  Administration: read and Variables: read and write for this.

**How a machine runs them** (`.github/runner/host`). One `isoline-runner@<slot>.service` per slot, as many as the
machine's row in `install.sh` names, each running one of the images below (the desktop one Fedora slot, which keeps
its memory for its owner's work; the laptop a Fedora slot and a GCC 14 slot):
1. Running as root only to read the credential, it mints a just-in-time runner registration through the API.
2. It starts a fresh container of the runner image as the unprivileged `gh-runner` user (rootless podman, no host
   mounts, no host network namespace, 2 GB of `/dev/shm`). The registration goes to the container's stdin, never to a
   disk or an argument list. The Listener removes it from its own environment. `run.sh` and `run-helper.sh` keep it,
   where the job's user could read it, but it is good for this one job alone. The runner takes one job and exits, and
   the container is deleted with everything the job left. A container left behind (a power loss, an OOM kill) is
   replaced by the next (`--replace`), so it cannot wedge the slot.
3. It does it again for the next job.

**The images: the developers' own compilers** (`.github/runner/image`). CI and local builds share one compile cache
(below), and a cache entry is keyed by the compiler's fingerprint, which matches byte-identical toolchains alone. So
our runners run the compilers the developers' machines run:
- **`Containerfile.fedora`: the clang lanes** (ASan, clang-tidy) and the documentation site. It is Fedora 44,
  with the host's exact clang 22.1.8, LLVM, GCC 16 and CMake builds. `install.sh` passes their Koji URLs
  (`TOOLCHAIN_PACKAGES`), and the image checks each RPM against Fedora's signing keys. Runners carry the label
  `isoline-fedora`.
- **`Containerfile.gcc14`: the minimum GCC's lane.** It is built `FROM` the image the developers check GCC 14 with
  locally (`GCC14_CHECK_IMAGE`: Ubuntu 24.04's `g++-14` 14.2.0), plus the runner and runtime packages only. Runners
  carry the label `isoline-gcc14`.
- **Checked after every build.** `install.sh` compares the fingerprints: the Fedora image's `clang++` and `g++` must
  be the host's, and the GCC 14 image's `g++-14` the check image's, or the install stops.
- **The jobs install nothing.** `install-llvm` and the GCC job's install step run on hosted runners alone; on ours,
  `install-llvm` checks that the tools are there.

The workspace is `/home/runner/work`, the hosted path, so a tree built on one kind of runner tests on the other.

**What differs from the hosted lanes** (a fork's pull request, the switch off, master's store-saving runs):
- **The same versions, other builds.** Hosted runners install clang 22.1.8 from apt.llvm.org onto Ubuntu, ours run
  Fedora's 22.1.8 (clang-tidy; clang-format runs hosted in every run). GCC 14 is 14.2.0 from noble on both. A finding
  that one build of 22.1.8 reports and the other does not is a finding, not noise.
- **CMake.** Ours is Fedora's 4.3, the hosted lanes' 3.31.6.
- **The kernel and the CPU.**

The CPU matters most. The desktop is a Zen 5 with AVX-512, and the engine picks its code by CPUID: the shared
bulk kernels' tiers, and the compiler's target features. So on our runners, a trusted pull request's required checks
run the AVX-512 paths, where hosted runners (mostly without AVX-512) ran the AVX2 ones. Master's pushes still test on
hosted runners, so a broken AVX2 path is caught after the merge, not before. A test build has the cap that closes the
gap: `ISOLINE_CPU_FEATURE_CAP` names a row of `CpuFeatureCapTable` (`baseline`, `ssse3`, `sse4.1`, `sse4.2`, `avx2`, `avx512`, `avx512-full`;
`src/isoline/execution/CpuFeatureCap.hpp`), and the probe every selection reads, the compiler's target features and
the shared bulk kernels' tier included, reports the CPU within it. `avx2` is the hosted baseline: psABI x86-64-v3,
without AVX-512 and AVX-VNNI. An unknown name ends the process, naming the caps. The cap is compiled in only with
`ISOLINE_TEST_CPU_FEATURE_CAP`, which is on where `ISOLINE_TESTING` is and refused without it; a library built
without the tests reads no environment. Our Linux runners' rows set it to `avx2` (the `cpuFeatureCap` column of
`PLATFORMS` in `scripts/ci-plan.py`, which `ours()` gives each row of that kind as `cpuFeatureCap`); their build and
shard jobs pass it on to every step, the tests included. So a trusted run's required checks test the hosted runners'
AVX2 tiers again, before the merge. The Mac's rows carry no cap, since it is arm64 and the caps are x86 tiers; hosted
rows stay uncapped, and the AVX-512 tiers have their own jobs under Intel SDE, `linux-avx512-sde` in the full lane
and `x86-simd-tiers-sde` ([above](#the-simd-tiers-under-intel-sde)). `ci-plan_test.py`
checks that every Linux row of ours carries the cap, and that no other row carries it and no other job sets it, but
one: a dispatched fuzz campaign (`fuzz.yml`) sets it from its `cap` input, whose choices are the table's rows, to
fuzz a forced tier, and checks the cap against the runner's CPU before it fuzzes
([fuzzing.md](fuzzing.md#a-campaign)).

The runner, `actions/runner` 2.339.0, is pinned in the image. When GitHub's minimum runner version passes it, each job
first updates the runner, or is no longer assigned. So bump `RUNNER_VERSION` and its SHA-256 with each runner
release, then rerun `install.sh`.

Each machine's `isoline-runner.slice` bounds all of its slots together. Its row in `install.sh` holds the CPUs and
each slot's memory, with no swap. The desktop leaves threads 6 and 22 free, on every run of the script, not only when an
argument says so. Each slot gets 14 GB on either machine, and the slice's cap is the slots' sum, so no slot takes
another's memory.

**CPU and I/O: CI and local work share equally.** Weights only compare sibling cgroups, so the split is set at the top:
`isoline.slice`, the parent of the runners' slice, has `CPUWeight=100` and `IOWeight=100`, the same
as `user.slice`, where local development lives. Under contention each gets about half of the machine, and either takes
all of it when the other is idle. A nice value only orders processes within a cgroup, so the runners carry none.
`pace.slice`, the fleet node that compiles the developers' dispatched work, is a third top-level slice at 100. The
laptop's fleet node stays at weight 20, on the terms agreed with the session working there; the GCC 14 node runs in
`pace.slice` beside it, as fleet work rather than CI's.

`CMAKE_BUILD_PARALLEL_LEVEL` is 6. A GCC debug build ends linking its test executables, a GNU `ld` of up to 8.4 GB
each. Ten at a time in 12 GB held a slot at its cap for 40 minutes. The link pool (["Room for a hosted
build"](#build-once-test-in-shards)) now holds a 14 GB slot to one link at a time. A slot's container runs in its unit's
cgroup (`--cgroups=disabled`), where the cgroup's file need not show the slot's limit, so the supervisor passes it as
`ISOLINE_MEMORY_LIMIT_BYTES`. There is no `MemoryHigh`, so a job that outgrows its slot is killed at once rather than
throttled. The image builds on the slice's CPUs too.

Tests run eight at a time. Those that measure time are kept out of that: the timing suite is `RUN_SERIAL`, and the
`perf` label, which asserts wall-clock latency, runs in no preset.

**The compile cache: one fleet, one cache, CI and local builds alike.**
- **Through the host's own node.** Our jobs compile through their machine's own node of the developers' Pace fleet
  (`ISOLINE_PACE_NODE`, `host.containers.internal:6674`), with `pace-cc` built from the commit the fleet runs
  (`ISOLINE_PACE_BIN`). The release the workflow pins for hosted runs writes a value generation the fleet's nodes
  refuse.
- **One shared tier.** Every node of the fleet reads through to and stores to the desktop node's shared tier
  (`pace-node --cluster-set shared-cache=<the desktop node's id>`). An entry a local build stores is a CI job's hit,
  and the other way round, whichever machine either ran on.
- **An outage is a miss.** An unreachable shared cache is a miss and never an error: every build compiles either way.
- **Misses spread across the fleet.** A miss is compiled on another machine's worker that serves the job's
  fingerprint: the hosts' own nodes for the Fedora toolchain.
- **The GCC 14 node.** `isoline-pace-node.service`, port 6690, runs on each Linux machine in `pace.slice`. It is a
  `pace-node` in a container of the GCC 14 image, serving `g++-14` to the fleet; no host node has that toolchain. The
  fleet admits it once: on a member, `pace-node --enroll-list`, then `--enroll-approve`. Or, for a node pinned to the
  fleet's id, `--cluster-admit-learner=<id>=<machine>:6691@<key>`, with the id and key it prints under
  `--print-identity`. Its identity and cache tier persist in `/var/lib/gh-runner/pace-node`.
- **Local GCC 14 checks.** To share CI's entries, run the check in the GCC 14 runner image (it carries `pace-cc`)
  with `PACE_ADDR=host.containers.internal:6674`.
- **Who may reach it.** The fleet admits nodes by their keys, and a CI job reaches its own host's node only.
  `pace-cc` sends a worker preprocessed text and the arguments it may run: every worker refuses code-loading and
  path-valued arguments (`-fplugin`, `-specs`, `-Xclang`, `-load`, `-wrapper`, `-Wa,`/`-Wl,`/`-Wp,`, `-mllvm`, ...),
  by a table no operator flag can re-admit.

**The Mac** (`self-hosted, macos, arm64, isoline`, one slot on the M1 Max) runs the same ephemeral, trust-checked
runner without a container. A root LaunchDaemon gives each job a wiped home and a fresh runner tree, as the
`runner` user in a group of its own, at `nice 10` with throttled I/O.

It takes the macOS Apple Clang build and its tests, four at a time, in one job (`SELF_HOSTED_MATRICES["macos"]`), when
`ISOLINE_SELF_HOSTED_MACOS` is on. The macOS hardened-runtime and x86-64 jobs stay hosted. The Mac's install details:
- **Ninja.** The runner user may not write the owner's Homebrew, so `.github/actions/macos-ninja` takes the Ninja on
  its PATH, or the pinned release.
- **The compile cache.** Its jobs compile through the Mac's own fleet node with the fleet's `pace-cc`, which
  `install.sh` names to the runner (`PACE_BIN`, `PACE_NODE`). A runner installed without them compiles uncached: the
  cache's port is the node's, so the job's own `pace-kv` cannot bind it.

**Its compiler differs from the hosted lane's: Xcode 26.5** (Apple clang from Xcode 26), where the hosted `macos-15`
image defaults to Xcode 16.4. So on our Mac, a trusted pull request's macOS check is a check under the newer
toolchain. The hosted 16.4 build still runs on master's pushes, which keep the sharded jobs hosted, and on every
fork's pull request. #136's `isoline-exports-main-only` failed under 26.5's linker until #156 exported
`__mh_execute_header` explicitly. Any test that passes under one Xcode and fails under the other is a finding to
report, not to skip. To match the hosted lane instead, install Xcode 16.4 beside 26.5 and point the runner at it
(`XCODE=` in `.github/runner/macos/install.sh`).

**Adding a machine** (Linux x86-64, systemd, podman). As root, from `.github/runner/host`:

```
sudo MACHINE=<a row of install.sh> ./install.sh < <the credential's file>
```

The credential is a fine-grained personal access token for this repository alone, with Administration: read & write
and no other permission. Never use `gh auth token`: that is the CLI's OAuth token, for every repository its account
can reach. The script stores the token as `/etc/isoline-runner/github-auth`, `root:root 0600`, and never prints it.
An empty stdin keeps the stored one.

`install.sh` creates the user, builds the images as that user, writes `/etc/isoline-runner/config` and the units, and
starts the slots. A new machine needs a row first. `gh api repos/contour-terminal/isoline/actions/runners` shows the
slots online. Running the script again updates a machine without restarting a slot that may be running a job: each
slot reads the config and runs the image anew for every job. A changed supervisor (`isoline-runner-supervise`) takes
effect at the slot's next start: `systemctl restart isoline-runner@<slot>` while the API shows it idle.
`IMAGES_ONLY=1` builds and checks the images and switches nothing, so a machine can have them ready ahead of a change
of labels that the workflow on master does not name yet.
