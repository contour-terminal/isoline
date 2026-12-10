# Continuous integration

The Build workflow (`.github/workflows/build.yml`) runs in one of three lanes, and runs the job groups
the lane, the pull request's labels and its changed files enable. `scripts/ci-plan.py` decides both from the
event, and holds the groups and the sharded jobs' matrices as data.

<!-- The tables between these markers are generated: python3 -I scripts/ci-plan.py --print-groups-table.
     scripts/ci-plan_test.py fails when they differ from the script's. -->
<!-- groups-table:begin -->
| Lane | Runs on | What it runs | Groups |
| --- | --- | --- | --- |
| **quick** | every pull request push, every merge group, every master push | the five checks the ruleset requires, on fewer shards, each running the quick share of its suite; clang-format, the vendor and guest checks | none, unless labelled or matched |
| **full** | a dispatch, a pull request labelled `ci:full`, a merge group with any pull request so labelled | every job, every test, every architecture | `freebsd-x86`, `coverage`, `fuzz-smoke`, `tsan`, `modules`, `cxx26`, `qemu`, `hardening`, `linux-arm64`, `macos`, `windows-arm64` |
| **nightly** | the schedule (Build 01:23 UTC, Benchmark arm64 03:07 UTC), a dispatch choosing it | the full lane | `freebsd-x86`, `freebsd-arm64`, `bench-arm64`, `coverage`, `fuzz-smoke`, `tsan`, `modules`, `cxx26`, `qemu`, `hardening`, `linux-arm64`, `macos`, `windows-arm64` |

| Group | Jobs | Measured | Tier | Label | Path rules |
| --- | --- | --- | --- | --- | --- |
| `freebsd-x86` | FreeBSD x86_64 Clang, in a VM | 10–22 min | full | `ci:freebsd` | `*FreeBSD*`, `*FreeBsd*`, `.github/actions/freebsd/*` |
| `freebsd-arm64` | FreeBSD aarch64 Clang, in an emulated VM | 222–300 min (its cap) | nightly | `ci:freebsd-arm64` | none |
| `bench-arm64` | Floor and Wasmtime bars (arm64), nightly at 03:07 UTC (`benchmark-arm64.yml`) | 71–211 min | nightly | `ci:bench` | none |
| `coverage` | Linux Clang coverage, x86-64 and arm64, four shards each, and the ratchet | 56–86 min | full | `ci:coverage` | `coverage-baseline*.txt`, `scripts/coverage-check.py`, `scripts/coverage-test-times.txt` |
| `fuzz-smoke` | fuzz smoke, x86-64 and arm64 | 41–60 min | full | `ci:fuzz` | `tests/fuzz/*`, `.github/workflows/fuzz.yml` |
| `tsan` | Linux Clang TSan, eight shards | 70–96 min | full | `ci:tsan` | none |
| `modules` | C++ modules: Clang (four rows), GCC (two shards), MSVC | 39–95 min | full | `ci:modules` | none |
| `cxx26` | GCC 16 C++26 reflection and contracts, six shards | 56–92 min | full | `ci:cxx26` | none |
| `qemu` | arm64 cross under qemu (cortex-a53), s390x big-endian under qemu | 46–82 min | full | `ci:qemu` | none |
| `hardening` | CET shadow stacks, hardened libc++, Windows /guard:cf /CETCOMPAT | 11–80 min | full | `ci:hardening` | none |
| `linux-arm64` | Linux arm64 Clang, release interrupt latency (arm64) | 34–59 min | full | `ci:linux-arm64` | none |
| `macos` | macOS hardened runtime (arm64, and x86-64 on macos-15-intel), macOS x86-64 compile | 5–89 min | full | `ci:macos` | none |
| `windows-arm64` | Windows arm64 MSVC compile and unwind, on windows-11-arm | 7–14 min | full | `ci:windows-arm64` | none |
<!-- groups-table:end -->

The quick lane aims for a verdict in about 20 minutes. That keeps a fleet of agents landing changes
on master at the rate they make them. Each agent waits only for the checks that catch most breaks,
and the runners stay free for the other pull requests' runs.

## What the quick lane leaves out

- **Tests.** `scripts/ctest-shards.py shard --lane quick` leaves out three kinds of entries:
  - The stress, differential, fuzz, benchmark, timing and memory-cap executables
    (`QUICK_SKIP_EXECUTABLES`).
  - The threads lanes' T1 parts, a differential run inside an executable that is otherwise not one
    (`QUICK_SKIP_ENTRIES`).
  - Any other entry its build's table measured above 90 seconds (`QUICK_MAX_SECONDS`), except the threads
    lanes' rest and their race-free case, which the quick lane keeps whatever they cost
    (`QUICK_KEEP_ENTRIES`).

  What remains takes about an eighth of the ASan suite's serial time: 46 minutes of 365.
- **clang-tidy on unchanged code.** The quick lane builds, with clang-tidy, only the translation units
  the change can give a finding (`scripts/tidy-selection.py`): a changed source, or one including a
  changed file at any depth. A change to `.clang-tidy`, the presets or the warning flags checks every
  unit.
- **Jobs.** The quick lane skips these jobs entirely:
  - arm64 ASan, TSan, GCC release, MSVC ARM64
  - the C++26 and C++ modules lanes, coverage
  - CET shadow stacks, hardened libc++, the macOS hardened runtime and x86-64 builds
  - Linux arm64, the arm64 qemu smoke test, s390x, FreeBSD
  - the AVX-512 kernel tiers under Intel SDE
  - the guest suites, the differential corpus, the fuzz smoke runs, the encoding oracles
  - Windows CFG/CET and arm64

CodeQL runs on master pushes and weekly, not on pull requests. The arm64 benchmark is a workflow of its own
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
(macOS Intel, Windows arm64), measured on the full runs above. Each is a row of `GROUPS` in
`scripts/ci-plan.py`, with:
- **a tier.** The full lane runs every full-tier group, the nightly lane every group. A nightly-tier group runs on
  a pull request only through its own label: neither `ci:full` nor a path rule ever enables it. The nightly-tier
  groups are the jobs of hours: FreeBSD aarch64, emulated for five hours and more, and the arm64 benchmark bars.
  FreeBSD aarch64's build outgrew a 300-minute cap (cancelled at 300 still compiling, 2026-12-09), so its job
  takes 355 minutes, just under the hosted runners' 360. The fix, cross-compiling on the host and emulating only
  the tests, is tracked in #153.
- **a label**, which adds the group to any lane, the quick one included: `ci:freebsd` alone runs FreeBSD x86-64
  beside the quick lane's checks, and nothing else. Labels combine freely. A `ci:` label that names no group is
  ignored, with a warning in the plan job.
- **path rules**, optionally. A pull request that changes a matching file runs the group, as one changing a
  FreeBSD source runs FreeBSD x86-64. Only a full-tier group has them.

The plan job lists the enabled groups in its `groups` output, and each group's jobs run when their group is in
it: `if: contains(fromJSON(needs.plan.outputs.groups), '<group>')`. The five required checks are in no group, so
they run in every lane. A group's job is never a required check: a skipped one reports "skipped".

**When a label takes effect.** Build reads a pull request's labels when it runs, so adding a group's label takes
effect on the next push. To run a group now, dispatch Build on the branch:
`gh workflow run build.yml --ref <branch> -f lane=quick -f groups=freebsd-x86`. A merge group runs its lane's
groups and the full-tier groups of its members' labels. It drops a nightly-tier label (`LABEL_TIERS`), and the plan
log says so: the member ran that group on its own pull request, and the queue waits for the required checks
alone, so it would merge the group while an hours-long job kept a runner busy, again for every group it re-forms.

## A change to documentation alone

A pull request or a merge group whose changed files are all documentation runs no build or test job. Documentation
means the files matching `DOC_PATHS` in `scripts/ci-plan.py`: `*.md`, `docs/*`, `LICENSE*`, `NOTICE` and images.
The plan's `docs_only` output says so, and then:
- **The build, shard and clang-tidy jobs are skipped,** and so are the guest checks.
- **The four verdicts are skipped too.** The ruleset counts a skipped required check as passed, as it does a
  draft's. clang-format and the vendor check still run.
- **The Documentation checks job runs** the suite's checks that read documents and nothing but the source tree
  (`DOC_CHECKS`): `docs/ci.md`'s tables (`ci-plan_test.py`), the README's badges, `docs/conformance.md` and
  `docs/c-api.md`'s Errors section. In any other run they are part of the shards' ctest (label `lint`).

Three things keep a documentation change on the build:
- **A document a test reads.** Some documents are read by a compiled test, a script the suite runs, or the
  configure: the README's example and exit codes, `docs/embedding.md`'s limits, `docs/cache.md` and more. A
  change to one of these (`DOCS_READ_BY_TESTS`) is checked by the build alone, so it is never docs-only. The
  list is kept honest by a selftest: `ci-plan_test.py` scans the sources for every document they name outside a
  comment or a docstring, and fails until the document is listed there or in `DOCS_NAMED_NOT_READ`.
- **A label or a group.** A `ci:full` label or any enabled group asks for the build.
- **Another event.** A master push, a dispatch and the nightly run always build.

## Build once, test in shards

The four jobs behind the required checks (ASan, GCC, MSVC, macOS) compile each configuration once and test it in
shards. Each configuration has two jobs (`BUILD_JOBS` in `scripts/ci-plan.py`):
- **The build job** (`linux-clang-asan-build`, `linux-gcc-build`, `windows-msvc-build`, `macos-clang-build`) builds
  the tree, with the compile cache. It uploads the tree as one artifact of the run, `build-tree-<build>`
  (`.github/actions/build-tree`).
- **The shard jobs** download that tree into the same path and run their share of its tests
  (`.github/actions/ctest-shard`). They compile nothing and start no compile cache of their own.

Each sharded row of `MATRICES` names its configuration in `build`. The build jobs' matrix is derived from the shards'
rows, one row per configuration (`buildRows`). In the full lane, ASan and MSVC have an x86-64 and an arm64
configuration, and GCC has a debug and a release one.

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

**A failed build.** The shard jobs run whenever the plan did (`!cancelled()`), never skipped by a failed build. Each
finds no tree to download and fails. The verdict job, which needs the build job and the shards, fails with them, under
the check name the ruleset requires. A shard needs its job's whole build matrix, so in the full lane the x86-64 shards
wait for the arm64 build too.

**Shard counts.** The quick lane's counts aim at about 20 minutes of tests a shard. On master's quick run of
2026-12-10, the quick share took 49 minutes of tests under ASan, 41 under GCC debug, 54 under MSVC and 52 under Apple
Clang. That makes three shards each. The full lane's counts are unchanged.

## Draft pull requests

Build, CI full and the arm64 benchmark run nothing on a draft. The plan job is skipped there, and with it every
job that needs it; the few jobs that need no plan (clang-format, the vendor and guest checks) carry the same
condition, `github.event.pull_request.draft != true` (`DRAFT_SKIP`). A draft's checks report as skipped: it cannot
be merged or queued anyway. Marking it ready for review (`ready_for_review`) starts the run that counts, in the
lane and groups its labels give.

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
- **The same checks.** A merge group runs the jobs a pull request runs, under the same names, so the five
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
  ([Merge flow](../CONTRIBUTING.md#merge-flow), step 5).

A semantic conflict between two pull requests merged outside a train shows on the master push's quick run,
or on the nightly run.

## The compile cache

The jobs of the quick lane, and their full-lane rows, compile through
[Pace](https://github.com/LASTRADA-Software/pace) 0.8.0 (`.github/actions/pace`).

**How a run uses it.** The action works in four steps:
1. It installs `pace-cc` and `pace-kv`, each archive checked against its pinned SHA-256.
2. It restores the job's store from the GitHub Actions cache.
3. It starts `pace-kv` on that store.
4. It compiles a probe through `pace-cc` until `pace-kv` reports a hit or a miss, for up to two minutes, and logs
   the wait. A daemon that accepts a connection may not yet serve a fetch from a store it has just opened. On
   macOS, the configure's single probe (a 2-second exchange, capped at 10 seconds) failed that way in 14 of 15
   jobs, and those builds compiled uncached without a warning (#154). The probe uses the system's C compiler, or
   `cl` on Windows, so a Windows job enters the MSVC developer environment first.

The configure's `cmake/portable/CompileCache.cmake` then finds the daemon answering and compiles
through `pace-cc` (docs/compile-cache.md).

**Which run writes a store.** There is one store per build variant: the matrix row's `pace` column,
for example `clang-asan-x64` or `gcc-debug`.
- **Master's runs** save each store from the variant's build job, right after the build and before the shards
  test, under a new key. The same step then deletes the store's earlier entries. The nightly run and a dispatch on
  master always save. A master push saves only when the store's newest entry is two hours old or more
  (`STORE_SAVES` in `scripts/ci-plan.py`, the plan's `store_save`).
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
