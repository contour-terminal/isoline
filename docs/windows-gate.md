# The local Windows gate

Windows MSVC is no required check since 2026-12-10 (the owner's decision): a required Windows check held every other
change up behind Windows runners and MSVC's own breaks. CI runs it as the `windows` job group
([docs/ci.md](ci.md#job-groups)), on `ci:windows`, `ci:full`, the nightly run and a change to a Windows or MSVC file.
What stands in for it before a merge is local, and runs only when the change affects Windows:

```sh
python3 -I scripts/windows-affected.py origin/master...HEAD          # exit 0: affected; 1: not
ISOLINE_GATE_CPUS=0-5,7-15 scripts/windows-gate.sh origin/master...HEAD
```

`windows-gate.sh` asks `windows-affected.py` first and skips when the change is not flagged; `--force` runs it
anyway. CONTRIBUTING.md's [Merge flow](../CONTRIBUTING.md#merge-flow), rule 5, makes it a condition of the merge.

## What the gate runs

- **The build.** The `msvc-wine-debug` preset: msvc-wine's `cl.exe`, `link.exe` and `lib.exe` under wine
  ([docs/cross-compiling.md](cross-compiling.md#windows-x64-msvc-under-wine)), Debug, `/W4 /WX`, the static CRT.
  It is CI's compiler: MSVC 14.52.37025 and the Windows SDK 10.0.26100, as the `windows-2025-vs2026` image has them
  (Build run 48527915217).
- **The tests.** The quick lane's share of the suite on Windows x64, picked as CI's `windows-msvc` shards pick it
  (`scripts/ctest-shards.py shard --lane quick` over `scripts/msvc-x64-test-times.txt`), in one shard, under wine,
  `--jobs` at a time. A failed entry runs once more, alone, since a timing test can fail under the load of a parallel
  run under wine and pass alone. The gate passes only when ctest ran to its end and its JUnit report
  (`gate-junit.xml`, `gate-junit-rerun.xml` for the second run) holds every selected entry
  (`scripts/windows-gate-report.py`); an entry ctest could not start fails it, listed below or not. What fails then
  fails the gate, but for two lists, each a measured row with its reason in the script:
  - entries CI's Windows job never runs (`notCi`), left out: the export lint, `module-exports-*`, which needs a
    `clang++-22` that CI's Windows runner has under no such name;
  - entries that fail under wine on master and pass on Windows (`knownUnderWine`), run and reported but failing no
    gate: `isoline_test.ThreadCpuTime` (wine's `GetThreadTimes` reports no CPU time), and `isoline_cli_test`,
    `cache.tamperedEntryNeverExecutes` and `cache.concurrentRuns` (the CLI's user directory under wine is not
    absolute, a precondition of the key custody, so the CLI runs without its cache). One that passes is named for
    removal from the list.
- **The tree.** One persistent worktree, `~/.cache/isoline-windows-gate/tree` (`ISOLINE_GATE_HOME`), checked out at
  the change's head commit each run, and built in its `out/msvc-wine-debug`. The checkout rewrites only the files
  that differ, so a run recompiles what the change touched since the last one. The gate configures only when the
  tree has no build yet, or the presets, the msvc-wine toolchain files, `MSVC_WINE_ROOT` or the launcher changed: a
  configure takes about a minute under wine, its compiler checks each a `cl.exe` start. Uncommitted changes are
  not gated. A second run waits for the first (a lock). It links with `/INCREMENTAL:NO`, not CMake's Debug
  `/INCREMENTAL`: after a checkout far from the last one, `link.exe` under wine failed on the `.ilk` an earlier
  build left (LNK1235/LNK1236, "corrupt or invalid COFF") for inputs a full link takes, and the gate never relinks
  one binary twice for a change.
- **The compile cache.** sccache (`cargo install sccache --version 0.15.0 --locked`), with a cache and a server of
  the gate's own (`~/.cache/isoline-windows-gate/sccache`, port 4229). pace-cc, which `CompileCache.cmake` picks
  where a Pace daemon answers, caches nothing for `cl.exe` under wine: every compile of the proof run was a miss,
  "no worker serves this toolchain". sccache caches MSVC by the preprocessed text: on `api/Engine.cpp` a miss took
  8.9 s and a hit 0.9 s, the hit's `/EP` under wine being most of it. Its MSVC hazard, a hit's `/showIncludes`
  replayed with the paths of the checkout that stored it (`cmake/portable/CompileCache.cmake`), needs two
  checkouts sharing one cache: this tree, at one path, is the only one that reads and writes it.
  `ISOLINE_GATE_CACHE=off` builds without it.
- **The machine.** At nice 10, pinned to `ISOLINE_GATE_CPUS` when set, after waiting for `ISOLINE_GATE_MIN_GB`
  (default 20) GB of available memory. `--build-only` builds and runs no test, which is no pass of the gate.

**Installing MSVC.** `scripts/install-msvc-wine.sh` installs the pinned msvc-wine commit's download of MSVC 14.52
and the SDK into `~/.local/share/msvc-wine` (about 1.1 GB down, 4 GB on disk, no root), which the gate finds by
itself; elsewhere, set `MSVC_WINE_ROOT`. It accepts Microsoft's Visual Studio license, so read that first.

**Measured on master** (a95447d60, 2026-12-10; the desktop's Zen 5, 8 jobs on 15 threads at nice 10, beside other
work at a load of about 35):

| Run | Configure | Build | Tests | Entries passed |
| --- | --- | --- | --- | --- |
| First, a new tree, the cache filling (1'285 compiles, all misses) | 40 s | 13 min 8 s | 11 min 53 s | 3'875 of 3'881 |
| After a one-line change to `src/isoline/api/Engine.cpp` | none | 47 s (2 compiles, 68 steps) | 13 min 3 s | 3'876 of 3'880 |
| A new tree from a warm cache (1'259 compiles, all hits), built only | about 50 s | 7 min 42 s | none | |

The first run's six failures are the two lists above and the timing test, which passed alone; the second's four,
after the rerun, are `knownUnderWine`'s, and the gate passed. The cache's hits make a whole build 1.7 times faster,
not more: a hit still preprocesses under wine (`/EP`), and the links are not cached. It pays where a run rebuilds
much of what an earlier one built, as on a switch between two changes far apart. An object under wine takes about
1.3 times a native compile: median 8.2 s and p90 18.5 s over the uncached run's 1'000 objects, against 6–6.5 s and
19 s for Clang with ASan natively on the same machine. So a typical change's gate is mostly its tests' 12 to 13
minutes: the quick share's 3'880 entries, 8 at a time under wine. A first proof run in the working checkout, through
pace-cc and so uncached, built 1'050 of 1'362 steps in 20.9 minutes before a `cl.exe` failed with no diagnostic
after 44 s and passed three times alone: the build now runs once more after a failure.

**What it does not cover.** Windows ARM64, and what differs between wine and native Windows: a single-step trap
wine does not deliver, page protections wine is lenient about (94c99f8f5), Control Flow Guard. Those are the
`windows` and `windows-arm64` groups' and `hardening`'s: label the pull request `ci:windows` (or `ci:full`) when a
change is aimed at them.

## When a change affects Windows

`scripts/windows-affected.py` reads the change from the merge base to its head, and names every rule that matched.
The rules are tables in the script:

- **Paths** (`PATH_RULES`): the `windows` group's path rules, read from `scripts/ci-plan.py`, so CI and the gate
  agree (a file of `src/`, `tests/` or `cmake/` whose path names Windows or MSVC, and the MSVC timing
  tables), and the files every build reads: the
  top-level `CMakeLists.txt`, `cmake/`, `CMakePresets.json` (the core-cpp pin, whose release carries Windows backends, is in `cmake/`), and
  the C API's headers and export lists.
- **Content** (`CONTENT_RULES`), on the added and removed lines of a C, C++, assembly or CMake file, never a hunk's
  context:
  - the platform: `_WIN32`, `_MSC_VER` and MSVC's other macros, `_M_X64`/`_M_ARM64`, Windows headers, `NOMINMAX`,
    `__declspec` and MSVC's keywords, MSVC's pragmas, SEH (`__try`), MSVC's and clang-cl's flags (`/W4`, `/guard:cf`,
    ...), the Windows toolchains, x86 intrinsics;
  - what MSVC and Windows lack: GCC and Clang extensions (`__attribute__`, `__builtin_*`, inline `asm`,
    `#pragma GCC`), POSIX interfaces (`mmap`, `pthread_*`, `<unistd.h>`, ...);
  - the constructs MSVC alone refused here, each from a fix commit: `consteval` (C7595, 9c61540f3 and 7372f0566),
    `alignas` (C4324, 37e5a0e03 and fd45e8e39), a `std::variant` or its `std::visit` (C2672, c60cd4535), a deduced
    `operator<=>` (C3889, 268cd9f3d), a raw string inside a Catch2 macro (C4129, 080ab4831), a plain `if` on a
    constant expression (C4127, dc32e4e53).
- **Workflows**: a hunk of `.github/workflows/` or `.github/actions/` whose lines, context included, name Windows or
  MSVC. The gate runs no workflow, so a change of that alone is not the gate's: the script says to label the pull
  request `ci:windows`, and exits 1.
- **Broad**: 1'000 or more changed lines of C++ outside the tests, insurance against a break no rule names.

## Choosing the rules

The rules were chosen against the repository's history, by what they would have caught and what they cost. Measured
with the script's own `reasons()` on 2026-12-10:

- **What they must catch.** The MSVC- and Windows-only fixes on master, found by `git log --grep` for MSVC, `cl.exe`
  and warning numbers, 28 of them, each blamed back (`git blame` of the lines it removed) to the commits that
  introduced what it fixed. Leaving out the breaks only ARM64 could show, which an x64 gate cannot catch, 30
  introducing commits remain. The rules flag 27; the three they miss are a struct's members whose padding MSVC warned
  of (f56870505), a span into a vector MSVC's growth policy reallocated (8167624d0) and a protection native Windows
  enforces and wine does not (6dc9f82b7), runtime differences no line names.
- **What they cost.** Of the 79 pull requests merged from 2026-11-20 to 2026-12-10 (the first-parent merges of
  `master`, before this gate), the rules send 36 (46 %) to the gate and 8, whose only Windows lines were a
  workflow's, to the `ci:windows` label; 35 need neither. The required check ran Windows on all 79.
- **What each kind of rule earns.** The constructs MSVC alone refused cost one pull request of 79 and catch three
  introducing commits nothing else flags (`consteval` in 82b8c744e, `std::variant` in c381dae5b and b2c9e01a2). The
  extension and POSIX rules catch none the platform rules miss, at no measured cost: Windows-relevant code here
  lives in files the path rules name. They stay for the portable file that grows its first POSIX call.
- **Rejected: a module's `CMakeLists.txt`.** 47 of the 79 pull requests changed one, and it would have flagged 12 of
  them that nothing else does, for none of the 30 introducing commits: those it flags, other rules flag too. A
  module's MSVC lines (`/W4`, `MSVC`, `WIN32`) are the content rules'.
- **The broad threshold.** At 1'000 lines it flags one pull request in 79 that no other rule does (400 lines: three,
  200: four), and of the 30 introducing commits it catches none the others miss: the MSVC-only breaks with no
  telling construct (C4456 shadowing in 496d4ab0e and c04580000, C2440 in 4373be72e) came from commits flagged by
  other rules anyway. It stays as cheap insurance for a large refactor.
- **What no rule can see.** C4456, a local shadowing an outer one, has no textual signature, and is among the most
  frequent MSVC-only compile breaks here (496d4ab0e, c04580000). The C API's sources already
  compile with `-Wshadow`; giving the C++ targets GCC's `-Wshadow=local` or Clang's `-Wshadow` would move it into
  the required checks.
