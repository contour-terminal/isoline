# Gate #89 (P5b-b, exception handling): closing evidence

Refreshed 2026-12-15 against master f31bb0fd (first draft 2026-12-14) from GitHub (issues, PR bodies and comments, run logs), origin/master f31bb0fd, and the merged campaign records (#345). Nothing was pushed or posted.

**Counts: 22 done, 6 open, 3 unclear** (of 31 rows).

Status key: done = concrete evidence cited; open = no evidence, or evidence shows it unmet; unclear = partial evidence, or evidence that depends on an unmerged record. Hosted CI on master is red in its build jobs (LLVM install step), so no row relies on hosted CI for a pass.

## 1. Checklist

| # | Section | Item | Status | Evidence | Note |
|---|---|---|---|---|---|
| 1 | Task | Step 1: P8 rows (sites, handlers, catches, pads, stack maps, slots, spill ranges; ObjectFormatVersion +1; D19 loader validation) | **done** | commit 638e1012 in [#254](https://github.com/contour-terminal/isoline/pull/254); #89 handoff comment | Object format v4 (master's 3 + 1); five structure rules replace the interim `exception-records` refusal; docs/cache.md and conformance.md updated. |
| 2 | Task | Step 1 tests: StackMapValidation.everySafepointInARange, .slotOutsideSpillRangeRefused, SiteValidation.landingPadOutsideFunctionRefused, HandlerValidation.parentNotBeforeIndexRefused, SiteValidation.indexOutOfBoundsRefused, CacheRoundTrip.exceptionModuleRunsFromArtifact | **done** | `git grep` on origin/master 57197ce9: Structure_test.cpp:1946/1983/2017/2051/2068, CacheRoundTrip_test.cpp:46 | All six exist. Red/green is stated in the commit message of 638e1012 (red against the interim rule), not in the #254 body. |
| 3 | Task | Step 1 mutation: drop `parent < index`; parentNotBeforeIndexRefused fails | **done** | commit 638e1012 message | Both rows refused with IndexOutOfRange instead of ParentNotBeforeIndex. Commit message only. |
| 4 | Task | Step 2: performance, x86-64 timing on the reference machine (eh-deep-throw, eh-no-throw, C++ exnref guest) | **open** | #89 comments: timing verdict on b139c613 (unchanged since the first draft; no newer x86 timing comment) | Floor met, guard parity 0.840, guard capped 0.920, Wasmtime bar 18 of 19; memmove 0.987 + 0.0131 A/A = 1.0001 in the full run, 0.984 in the 30-run rerun (evidence, not the gate tool's verdict). The comment never lists the 19 cells, so it does not prove the three eh-* cells are among them. Master has moved (#346 and others) since b139c613. |
| 5 | Task | Step 2: eh-no-throw shows the normal-path cost | **done** | #89 comment (callgrind table, master ec53a2b6); arm64 counts below | x86 instructions: compiled 2'460'072 vs guard-parity 2'460'095 (no cost over a throw-free build), Wasmtime 2'803'597 (0.88x). arm64: 0.878. |
| 6 | Task | Step 3: fuzzing, campaign run and recorded in p5b-b.json | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345) (merged 2026-12-15): tests/fuzz/campaigns/p5b-b.json on master, 83 run records, exception coverage filled | See the fuzz rows below. |
| 7 | Task | Step 4: docs/compiler.md (edges, pads, unwinder, frames, Discarded sites, spill slots as root cells, stack maps, inliner and P20b obligations) | **done** | origin/master docs/compiler.md:704 `## Exception handling (P5b-b)`, :729, :756, :810 | Sections exist; `Discarded`, `inliner` and `P20b` all appear. |
| 8 | Task | Step 4: embedding.md | **unclear** | docs/embedding.md:120 (exnref compile memory) | Only a compile-memory remark found; the issue does not say what embedding.md must state. Owner/macOS session to confirm. |
| 9 | Task | Step 4: raise the coverage ratchet; new files enter it | **open** | coverage-baseline.txt and coverage-baseline-arm64.txt untouched on master since 2026-12-11 (cbe3ae36); branches test/coverage-shared and test/arm64-coverage in flight | No `isoline_coverage_check` result and no raise on master. |
| 10 | Task | Step 4: Mull on Unwinder.cpp and StackMaps.cpp | **done** | commit 57addb0b in #254; docs/mutation-testing.md:86 | 127 of 150 mutants killed; 7 test gaps closed, 16 equivalent or contract-only. |
| 11 | Task | Step 4: simplification pass and self-review | **done** | [#254](https://github.com/contour-terminal/isoline/pull/254) body ('Self-review: Verdict: approve'); handoff comment | Stated by the author; independent reviews are in the #196/#206 bodies. |
| 12 | Task | Step 5: PR opened | **done** | [#254](https://github.com/contour-terminal/isoline/pull/254) | Merged 2026-12-12 as 'feat: Isoline P5b-b — exception handling in compiled code' (the issue asks for '... and stack maps in compiled code'); local-first merge by the owner's decision. |
| 13 | Gate | Flip: ExceptionHandling -> Compiled; shrink compiled-skips.txt and conformance.md; delete exception derivations | **done** | [#254](https://github.com/contour-terminal/isoline/pull/254); origin/master CompilerFeatureTable.hpp:105 = Compiled; compiled-skips.txt has 0 rows; tests/spec/derived/files.txt lists none | Derivations dropped in #219 and #254. |
| 14 | Gate | Cells x86-64: Wasmtime bar (D20) | **open** | see Step 2 timing row | 18/19 met; memmove misses by 0.0001 in the full run. Needs the gate tool's official verdict. |
| 15 | Gate | Cells arm64: eh-deep-throw, eh-no-throw, C++ exnref guest | **done** | [run 49479772793](https://github.com/contour-terminal/isoline/actions/runs/49479772793) (master 57197ce9), [run 49374304291](https://github.com/contour-terminal/isoline/actions/runs/49374304291) (f93cec9b), [run 49440993860](https://github.com/contour-terminal/isoline/actions/runs/49440993860) (9452f832): `Benchmark arm64`, callgrind; [#350](https://github.com/contour-terminal/isoline/pull/350) added the p5b-b CellGate; ruling docs/design/rulings/p5b/2026-12-14-arm64-cells-counted-by-instructions.md | Instruction ratios vs Wasmtime, all met. Latest run: eh-deep-throw 0.462, eh-no-throw 0.878, eh-cxx-expressions 0.687 (earlier 0.461/0.878/0.724 and 0.700). Floors met (0.481, 0.151, 0.316). Wall clock published beside: 0.488, 0.583, 0.648. The runs' overall failure is P5b-a cells (#81, #343). |
| 16 | Gate | Floor: each feature guest compiled no slower than on the fast interpreter | **done** | #89 timing comment (b139c613, x86-64 geomean 0.167); arm64 floor rows in runs 49374304291 and 49440993860 | Met on both targets. |
| 17 | Gate | No regression on existing cells (baseline-instructions.json, 1% tolerance) | **unclear** | `instructions --compare` not reported for the final head; [#237](https://github.com/contour-terminal/isoline/issues/237) still open | Needs `instructions --compare` on final master and #237 resolved, or the baseline re-pinned with the owner's agreement. |
| 18 | Gate | Fuzz: >= 100 CPU-h x86-64 lane 1 (deterministic) | **done** | p5b-b.json on master: lane1-x86-64 counted 275 h (80 h on the fixed tree) + 40 h local desktop, clean | Pre-fix hours count: every finding is fixed and replays clean (owner ruling 2026-12-14). |
| 19 | Gate | Fuzz: >= 100 CPU-h x86-64 lane 2 (production) | **done** | p5b-b.json: lane2-x86-64 counted 250 h (60 h on the fixed tree); the AVX-512 finding fixed by [#341](https://github.com/contour-terminal/isoline/pull/341); #104 comment: 50.6 CPU-h on the fixed tree (`3701b52d`), no divergence, no crash | The earlier open finding is closed. |
| 20 | Gate | Fuzz: >= 100 CPU-h arm64 lane 1 on native runners | **done** | p5b-b.json: lane1-arm64 counted 245 h (40 h on the fixed tree) + 40 h local Mac | The wave-1 arm64 crashes are #264's, the refusals #284/#335. |
| 21 | Gate | Fuzz: 10 CPU-h isoline_compile_fuzzer | **done** | p5b-b.json: compile counted 30 h (CI, x86-64) + 18.2 h local arm64 | The 4 wave-1 compile crashes were #264's, fixed. |
| 22 | Gate | Fuzz: findings committed under tests/differential/regressions with a unit test each | **done** | [#264](https://github.com/contour-terminal/isoline/pull/264) (exceptions/root-copied-into-its-cell.wat + LinearScan test); [#284](https://github.com/contour-terminal/isoline/pull/284) (regressions/4.*); [#335](https://github.com/contour-terminal/isoline/pull/335) (773094113281.* + StackMaps_test); [#322](https://github.com/contour-terminal/isoline/pull/322) (6.*); [#325](https://github.com/contour-terminal/isoline/pull/325); [#341](https://github.com/contour-terminal/isoline/pull/341) (regressions 8 and 9) | Every finding in p5b-b.json has its regression; the harness false positives (#326, #328) are harness fixes. |
| 23 | Gate | Campaign recorded in tests/fuzz/campaigns/p5b-b.json | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345); exception coverage from the #89 comment (15,000 sampled inputs from corpora of 41,501, 50,770 and 30,373 inputs) | About a fifth of generated modules contain try_table, over a quarter throw, 3-4% throw_ref and reference-catching clauses. |
| 24 | Gate | PR has `ci:full` label and the full lane is green | **open** | [#254](https://github.com/contour-terminal/isoline/pull/254) labels: none; latest full lane [run 49527124654](https://github.com/contour-terminal/isoline/actions/runs/49527124654) on 9f40e028: 24 failed jobs, all triaged; [#64](https://github.com/contour-terminal/isoline/issues/64) open | Fixed and merged today: #357/#362 (lane-2 NaN harness), #364/#365/#367/#369 (GCC 14, GCC release, s390x). Still open: #371 (arm64 quadratic encode check, timeout factor table incl. MSVC Debug, Store test, component pins), the desktop's Windows CET/ci-plan PR (fix/windows-ci-fiber-cet), the desktop's winhostile (Windows 50k-locals hostile tests). Green in that run: GCC 16, SDE tiers, differential corpus replay (x86-64 and arm64), qemu cortex-a53. Needs one green dispatch on master after those land (CI is paused while the owner games), or an owner waiver. |
| 25 | Gate | PR body carries spec counts per mode and target, fuzz hours, benchmark tables, coverage, risk, performance impact | **open** | [#254](https://github.com/contour-terminal/isoline/pull/254) body is a status note | The closing comment below builds it; its remaining TODOs are the x86-64 spec count, the final x86 timing, `instructions --compare`, coverage, the green full lane. |
| 26 | Accept | Each named test shown failing before and passing after (both runs in the PR description) | **unclear** | commit 638e1012 says 'each red against the interim rule'; #254 body has no runs | Cite the commit, or rerun the six tests on the pre-638e1012 tree. |
| 27 | Accept | Mutation reported: drop `parent < index` | **done** | commit 638e1012 message | See above. |
| 28 | Accept | clang-asan suite, -L lint, zero warnings, clang-tidy, no NOLINT, clang-format 22 | **done** | Build quick lane run 49468445941 on master 57197ce9: ASan+UBSan, clang-tidy, clang-format, gcc-debug, macOS all success; local spec 2385/2385 | Quick lane only; the full lane's extra jobs are the open row below. |
| 29 | Accept | scripts/arm64-cross.sh --cpu max green on the task's areas | **done** | #89 comment (desktop) on master 57197ce9: cortex-a53 5,765/5,771, max 5,762/5,771; full lane 49527124654: arm64 cross (qemu, cortex-a53) success | No failure is in P5's compiler: two P12 component-model compiled spec cases (filed separately), three cache-CLI tests under emulation, lint checks, and on max P12's component_test.2. |
| 30 | Accept | Extended gate: gcc-debug, both qemu CPUs (-L unit -LE oracle), coverage ratchet not lowered and raised | **open** | gcc-debug green (quick lane 49468445941); both qemu CPUs run by the desktop (5,765/5,771 and 5,762/5,771); coverage: x86-64 shards green in full run 49527124654, arm64 shards 1/4 and 4/4 failed (#371); baselines untouched since 2026-12-11 | Open: arm64 coverage (#371) and the ratchet raise; 'ratchet not lowered' needs a green coverage job. |
| 31 | Extra | Windows gate on P5b-b | **done** | #89 comment: msvc-wine-debug on master 4489a790, 5,010/5,014 (the 4 are the known-under-wine set); [#255](https://github.com/contour-terminal/isoline/pull/255); [#256](https://github.com/contour-terminal/isoline/issues/256) CLOSED | Covers P5b-b and P5b-c. |

## 2. What is still open

| Open | Owner | What closes it |
|---|---|---|
| x86-64 timing verdict (memmove 1.0001 in the full run) | desktop | A full `benchmark.py run ... && gate` on an idle machine with a clean verdict on current master; post the cell list so the three eh-* cells are visibly included. |
| No-regression check | desktop | `benchmark.py instructions --compare` on final master, with #237 resolved or the baseline re-pinned. |
| Coverage ratchet raise | desktop (Linux clang-coverage) | `isoline_coverage_check` on master, commit the raised baselines (coverage-baseline.txt, coverage-baseline-arm64.txt). |
| Green full lane (ci:full) and arm64 coverage | macOS session (#371) + desktop (Windows CET/ci-plan PR, winhostile) | Merge #371, fix/windows-ci-fiber-cet and winhostile, then dispatch the full lane on master and quote the green run id (it covers the arm64 coverage shards); or an owner waiver. The dispatch waits for CI to resume. |
| Red/green evidence for the six Step 1 tests; embedding.md | macOS session | One rerun on the tree before 638e1012; confirm what embedding.md must say. |
| Closing comment TODOs | macOS session | x86-64 spec count (desktop), final timing, `instructions --compare`, coverage; then post. |

## 3. Draft closing comment

````markdown
**P5b-b gate record (#89), master TODO-SHA (57197ce9 at the time of writing)**

Code and flip: #196, #206, #211, #219, #254 (flip), with the fixes found by the campaign and the benchmark: #255, #264, #284, #322, #325, #326, #328, #335, #341, #300, and #350 (the p5b-b cell gate). `ExceptionHandling` is `Compiled` on every target; `compiled-skips.txt` holds no row; the exception spec derivations are gone.

**Step 1 (object rows, D19):** `638e1012`, object format v4. Red, then green: `StackMapValidation.everySafepointInARange`, `.slotOutsideSpillRangeRefused`, `SiteValidation.landingPadOutsideFunctionRefused`, `HandlerValidation.parentNotBeforeIndexRefused`, `SiteValidation.indexOutOfBoundsRefused`, `CacheRoundTrip.exceptionModuleRunsFromArtifact`. Mutation: dropping `parent < index` fails `parentNotBeforeIndexRefused`. Mull on `Unwinder.cpp` and `StackMaps.cpp`: 127 of 150 killed, 16 survivors equivalent or contract-only (`57addb0b`).

**Spec counts (both modes, both targets):**
- arm64 native (Mac, tree of master 57197ce9): `ctest -R '^spec\.compiled'` 2385/2385, 265 spec files in each of 9 lanes (deterministic: compiled, guard parity, guard capped; production: compiled, guard parity, guard capped, object, object guard parity, object guard capped).
- x86-64: TODO (desktop) `ctest --preset clang-asan -R '^spec\.compiled'`.
- arm64 under qemu-user (`scripts/arm64-cross.sh`, desktop, master 57197ce9): whole suite cortex-a53 5,765/5,771, max 5,762/5,771; no failure is in P5's compiler (two P12 component spec cases, three cache-CLI tests under emulation, lint checks).
- Exceptions on native arm64 at the flip: tag 5, throw 13, throw_ref 15, try_table 62 passed, 0 failed (#254).

**Fuzz (D21; `tests/fuzz/campaigns/p5b-b.json` on master, #345; 83 run records):**

| lane | budget | counted | on the fixed tree | local extra |
|---|---:|---:|---:|---|
| x86-64 lane 1 | 100 h | 275 h | 80 h | 40 h desktop, clean |
| x86-64 lane 2 | 100 h | 250 h | 60 h | 50.6 h AVX-512 on the #341 fix, clean (53 h first campaign found #341) |
| arm64 lane 1 | 100 h | 245 h | 40 h | 40 h Mac |
| `isoline_compile_fuzzer` | 10 h | 30 h | 0 | 18.2 h Mac arm64 |

Corpus coverage (5,000 sampled inputs from each of corpora of 41,501, 50,770 and 30,373 inputs): about 20-23% of modules contain `try_table`, 27-30% `throw`, 3-4% `throw_ref`, 3-4% reference-catching clauses. Findings, each fixed with its regression and test: #264 (double root store), #284 and #335 (refused to lower), #322 (arm64 v128/f64 swap), #325 (UBSan entry signature), #341 (landing pads into loops, regressions 8 and 9); #326 and #328 were harness false positives. No finding is open. Pre-fix hours count because every finding is fixed and replays green (owner ruling 2026-12-14).

**Performance (D20).** x86-64, reference machine (Ryzen 9 9950X3D), master b139c613: floor met (geomean 0.167), guard parity 0.840, guard capped 0.920, Wasmtime bar 18 of 19 cells (memmove 0.987 + 0.0131 A/A = 1.0001; the 30-run rerun gives 0.984). TODO final gate-tool verdict.
arm64 (Linux CI, callgrind counts per the 2026-12-14 ruling; run 49479772793 on master 57197ce9, earlier runs 49374304291 and 49440993860): all met.

| cell | x86-64 instr. vs Wasmtime | arm64 instr. ratio | arm64 floor | arm64 wall clock (published) |
|---|---:|---:|---:|---:|
| eh-deep-throw | 0.45 (2'628'447 vs 5'866'721) | 0.462 | 0.481 | 0.488 |
| eh-no-throw | 0.88 (2'460'072 vs 2'803'597) | 0.878 | 0.151 | 0.583 |
| eh-cxx-expressions | 0.69 (1'481'117 vs 2'158'311) | 0.687 | 0.316 | 0.648 |

`eh-no-throw` costs nothing over a throw-free build (compiled 2'460'072, guard-parity 2'460'095 instructions). Existing cells (`instructions --compare`): TODO.

**Coverage:** TODO baseline before/after (`isoline_coverage_check`).
**Extended gate:** quick lane on master 57197ce9 green (run 49468445941: ASan+UBSan, clang-tidy, clang-format, gcc-debug, macOS). Windows gate (msvc-wine-debug) on master 4489a790: 5,010/5,014 (the 4 are the known-under-wine set); #256 closed. Full lane: qemu-user: see above. TODO green full-lane run id (run 49527124654 on 9f40e028 had 24 failures, all triaged; #371, the Windows CET and winhostile PRs pending); GCC 16, the SDE tiers and the differential corpus replay were green in that run.

**Risk assessment:** the unwinder reads loader-validated site tables (D19), so a corrupted artifact is refused, not walked; the object format moved to v4, so older artifacts are rejected and rebuilt; both targets share the exception-edge and stack-map design; the fuzz campaign covered AVX-512 only through the desktop's local hours, and the Rosetta replays cover no AVX-512 tier. TODO owner's review of this paragraph.
**Performance impact:** none measurable on throw-free code; throwing code runs at 0.45x to 0.69x of Wasmtime's instruction counts.
````
