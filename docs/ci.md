# Continuous integration

The Build workflow (`.github/workflows/build.yml`) runs in one of two lanes. `scripts/ci-plan.py`
decides the lane from the event, and holds the sharded jobs' matrices as data.

| Lane | Runs on | What it runs |
| --- | --- | --- |
| **quick** | every pull request push, every merge group, every master push | the five checks the ruleset requires, on fewer shards, each running the quick share of its suite; clang-format, the vendor and guest checks |
| **full** | nightly (01:23 UTC), a dispatch, a pull request labelled `ci:full`, a merge group with any pull request so labelled | every job, every test, every architecture |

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

CodeQL runs on master pushes and weekly, not on pull requests. The arm64 benchmark keeps its own
trigger: it is a merge bar for changes to the compiler (docs/performance.md).

The Project status workflow builds and tests nothing: it keeps the Status of the project board's issues
current (docs/project-board.md).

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
the badges, the cache refresh, the report.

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
  head with no pull request): a failure to look never lets a `ci:full` change merge on the quick lane. A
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
- **Caches.** The compile caches are saved by the nightly run alone. The plain `actions/cache` steps (the
  pinned tools' archives, `llvm-mc`, the sysroot, the crates, the guest tools) save on a miss, and a queue
  entry's ref is its own, so what one saves there is never read again: quota spent for nothing. Their keys
  hash `scripts/tools.lock` or the sysroot's script, so only a group that changes one of those misses.
- **A train by hand** merges its members after its own green run, when their own required checks may be stale
  or cancelled; the ruleset then refuses `gh pr merge`, and the train's green run on the identical tree is what
  licenses `--admin`. The check that `master`'s tree is the train's is mandatory after it
  ([Merge flow](../CONTRIBUTING.md#merge-flow), step 5).

A semantic conflict between two pull requests merged outside a train shows on the master push's quick run,
or on the nightly run.

## The compile cache

The jobs of the quick lane, and their full-lane rows, compile through
[Pace](https://github.com/LASTRADA-Software/pace) 0.8.0 (`.github/actions/pace`).

**How a run uses it.** The action works in three steps:
1. It installs `pace-cc` and `pace-kv`, each archive checked against its pinned SHA-256.
2. It restores the job's store from the GitHub Actions cache.
3. It starts `pace-kv` on that store.

The configure's `cmake/portable/CompileCache.cmake` then finds the daemon answering and compiles
through `pace-cc` (docs/compile-cache.md).

**Which run writes a store.** There is one store per build variant: the matrix row's `pace` column,
for example `clang-asan-x64` or `gcc-debug`.
- **The nightly run** saves each store once, from the variant's first shard, under a new key. The
  `pace-prune` job then deletes the earlier nights' entries.
- **A pull request's run** reads the store its base branch's nightly run saved. It never writes one.

So a pull request's compiles hit on every translation unit it shares with master as of that night.
Hits need the same checkout path, which GitHub's runners give every run of the repository.

**Size.** A store is capped at 1 GB on disk, after compression. One build's objects compress to about
0.5 to 0.6 GB. The six stores fit the repository's 10 GB of caches beside the others.

**Builds without a cache.**
- The C++ modules, coverage and C++26 contracts lanes: Pace 0.8.0 caches none of them.
  [LASTRADA-Software/pace#1796](https://github.com/LASTRADA-Software/pace/issues/1796) asks for modules
  and coverage.
- Windows ARM64: Pace ships no build for it.

**Failure handling.** A store `pace-kv` will not open is dropped, and the run starts with an empty
store. A daemon that does not start leaves the build compiling uncached. Neither fails the run. Each
job's summary shows the cache's statistics.
