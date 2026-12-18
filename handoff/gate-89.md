# Gate #89 (P5b-b, exception handling): closing evidence

Refreshed 2026-12-17 against master 5c42c013, from GitHub (issues, PR bodies and comments, run logs). Nothing was posted.

**Counts: 30 done, 1 open, 0 unclear** (of 31 rows).

Status key: done = concrete evidence cited; open = no evidence, or evidence shows it unmet; unclear = partial evidence, or evidence that depends on an unmerged record. 

## 1. Checklist

| # | Section | Item | Status | Evidence | Note |
|---|---|---|---|---|---|
| 1 | Task | Step 1: P8 rows (sites, handlers, catches, pads, stack maps, slots, spill ranges; ObjectFormatVersion +1; D19 loader validation) | **done** | commit 638e1012 in [#254](https://github.com/contour-terminal/isoline/pull/254); #89 handoff comment | Object format v4 (master's 3 + 1); five structure rules replace the interim `exception-records` refusal; docs/cache.md and conformance.md updated. |
| 2 | Task | Step 1 tests: StackMapValidation.everySafepointInARange, .slotOutsideSpillRangeRefused, SiteValidation.landingPadOutsideFunctionRefused, HandlerValidation.parentNotBeforeIndexRefused, SiteValidation.indexOutOfBoundsRefused, CacheRoundTrip.exceptionModuleRunsFromArtifact | **done** | Structure_test.cpp, CacheRoundTrip_test.cpp; [#89 comment](https://github.com/contour-terminal/isoline/issues/89#issuecomment-7783298520) | All six fail with the interim rule restored and pass at `638e1012`. |
| 3 | Task | Step 1 mutation: drop `parent < index`; parentNotBeforeIndexRefused fails | **done** | commit 638e1012 message | Both rows refused with IndexOutOfRange instead of ParentNotBeforeIndex. Commit message only. |
| 4 | Task | Step 2: performance, x86-64 timing on the reference machine (eh-deep-throw, eh-no-throw, C++ exnref guest) | **done** | [#89 comment](https://github.com/contour-terminal/isoline/issues/89#issuecomment-7790288792) | Master `f56cc48b`, idle machine, 12 runs. Instructions (time) over Wasmtime: `eh-deep-throw` 0.440 (0.447), `eh-no-throw` 0.850 (0.734), `eh-cxx-expressions` 0.659 (0.551). |
| 5 | Task | Step 2: eh-no-throw shows the normal-path cost | **done** | #89 comment (callgrind table, master ec53a2b6); arm64 counts below | x86 instructions: compiled 2'460'072 vs guard-parity 2'460'095 (no cost over a throw-free build), Wasmtime 2'803'597 (0.88x). arm64: 0.878. |
| 6 | Task | Step 3: fuzzing, campaign run and recorded in p5b-b.json | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345) (merged 2026-12-15): tests/fuzz/campaigns/p5b-b.json on master, 83 run records, exception coverage filled | See the fuzz rows below. |
| 7 | Task | Step 4: docs/compiler.md (edges, pads, unwinder, frames, Discarded sites, spill slots as root cells, stack maps, inliner and P20b obligations) | **done** | origin/master docs/compiler.md:704 `## Exception handling (P5b-b)`, :729, :756, :810 | Sections exist; `Discarded`, `inliner` and `P20b` all appear. |
| 8 | Task | Step 4: embedding.md | **done** | docs/embedding.md: the null rule (line 373 on), escaped exnrefs (369), `Thrown` (550), exnref compile memory (120) | The issue names no content for embedding.md; these are the exception statements an embedder needs. Judged by this session. |
| 9 | Task | Step 4: raise the coverage ratchet; new files enter it | **done** | [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): every uncovered line is in `component/` (284 x86-64, 205 arm64) or `fiber/` (40 each), none in a P5 file; baselines raised by #354, #355, #358, #368 and [#379](https://github.com/contour-terminal/isoline/pull/379) | The owner's ruling of 2026-12-15: P12's lines are not P5's. #379 raises the P5 files and lists each entry it lowers with its reason. |
| 10 | Task | Step 4: Mull on Unwinder.cpp and StackMaps.cpp | **done** | commit 57addb0b in #254; docs/mutation-testing.md:86 | 127 of 150 mutants killed; 7 test gaps closed, 16 equivalent or contract-only. |
| 11 | Task | Step 4: simplification pass and self-review | **done** | [#254](https://github.com/contour-terminal/isoline/pull/254) body ('Self-review: Verdict: approve'); handoff comment | Stated by the author; independent reviews are in the #196/#206 bodies. |
| 12 | Task | Step 5: PR opened | **done** | [#254](https://github.com/contour-terminal/isoline/pull/254) | Merged 2026-12-12 as 'feat: Isoline P5b-b — exception handling in compiled code' (the issue asks for '... and stack maps in compiled code'); local-first merge by the owner's decision. |
| 13 | Gate | Flip: ExceptionHandling -> Compiled; shrink compiled-skips.txt and conformance.md; delete exception derivations | **done** | [#254](https://github.com/contour-terminal/isoline/pull/254); origin/master CompilerFeatureTable.hpp:105 = Compiled; compiled-skips.txt has 0 rows; tests/spec/derived/files.txt lists none | Derivations dropped in #219 and #254. |
| 14 | Gate | Cells x86-64: Wasmtime bar (D20) | **done** | [#89 comment](https://github.com/contour-terminal/isoline/issues/89#issuecomment-7790288792) | 19 of 19, geomean 0.844; `memmove` 0.991. The floor is unmeasured in that run (the interpreter's A/A 3.5 %); see row 16. |
| 15 | Gate | Cells arm64: eh-deep-throw, eh-no-throw, C++ exnref guest | **done** | [#81 comment](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7794235844): [run 49934520863](https://github.com/contour-terminal/isoline/actions/runs/49934520863) on `176afc48` | 0.4619, 0.8493, 0.6672 by count; committed in benchmarks/results/2026-12-17/. |
| 16 | Gate | Floor: each feature guest compiled no slower than on the fast interpreter | **done** | #89 timing comment (b139c613, x86-64 geomean 0.167); arm64 floor rows in runs 49374304291 and 49440993860 | Met on both targets. |
| 17 | Gate | No regression on existing cells (baseline-instructions.json, 1% tolerance) | **done** | [#406](https://github.com/contour-terminal/isoline/pull/406) (merged `f7dca180`): the baseline recounted on master `9eb7ac45c`, after [#404](https://github.com/contour-terminal/isoline/pull/404) won back the switch interpreter's rows; compiled code at 0.965 of the old baseline | Closed as the owner decided on 2026-12-17: the rows won back first (#404), then the baseline recorded again (#406, #237 closed). Each row still worse by more than 1 % is attributed in #406: `host-to-guest-call` 1.069 (#173, #390; the call takes 42 ns instead of 97), switch `heapsort` 1.022 (#63), the MSVC row (the compiler, 14.51 to 14.52), threaded GCC 14 `micro-float` 1.012 (#63), reference `random` 1.046 (#395). |
| 18 | Gate | Fuzz: >= 100 CPU-h x86-64 lane 1 (deterministic) | **done** | p5b-b.json on master: lane1-x86-64 counted 275 h (80 h on the fixed tree) + 40 h local desktop, clean | Pre-fix hours count: every finding is fixed and replays clean (owner ruling 2026-12-14). |
| 19 | Gate | Fuzz: >= 100 CPU-h x86-64 lane 2 (production) | **done** | p5b-b.json: lane2-x86-64 counted 250 h (60 h on the fixed tree); the AVX-512 finding fixed by [#341](https://github.com/contour-terminal/isoline/pull/341); #104 comment: 50.6 CPU-h on the fixed tree (`3701b52d`), no divergence, no crash | The earlier open finding is closed. |
| 20 | Gate | Fuzz: >= 100 CPU-h arm64 lane 1 on native runners | **done** | p5b-b.json: lane1-arm64 counted 245 h (40 h on the fixed tree) + 40 h local Mac | The wave-1 arm64 crashes are #264's, the refusals #284/#335. |
| 21 | Gate | Fuzz: 10 CPU-h isoline_compile_fuzzer | **done** | p5b-b.json: compile counted 30 h (CI, x86-64) + 18.2 h local arm64 | The 4 wave-1 compile crashes were #264's, fixed. |
| 22 | Gate | Fuzz: findings committed under tests/differential/regressions with a unit test each | **done** | [#264](https://github.com/contour-terminal/isoline/pull/264) (exceptions/root-copied-into-its-cell.wat + LinearScan test); [#284](https://github.com/contour-terminal/isoline/pull/284) (regressions/4.*); [#335](https://github.com/contour-terminal/isoline/pull/335) (773094113281.* + StackMaps_test); [#322](https://github.com/contour-terminal/isoline/pull/322) (6.*); [#325](https://github.com/contour-terminal/isoline/pull/325); [#341](https://github.com/contour-terminal/isoline/pull/341) (regressions 8 and 9) | Every finding in p5b-b.json has its regression; the harness false positives (#326, #328) are harness fixes. |
| 23 | Gate | Campaign recorded in tests/fuzz/campaigns/p5b-b.json | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345); exception coverage from the #89 comment (15,000 sampled inputs from corpora of 41,501, 50,770 and 30,373 inputs) | About a fifth of generated modules contain try_table, over a quarter throw, 3-4% throw_ref and reference-catching clauses. |
| 24 | Gate | PR has `ci:full` label and the full lane is green | **done** | [run 49897742945](https://github.com/contour-terminal/isoline/actions/runs/49897742945) on `f56cc48b` (111 pass after its rerun) and the nightly [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642) on `5c42c013` (114 pass) | The pair of runs, accepted by the owner on 2026-12-17, with the shadow-stack job they lacked green on master `1015243d`: [run 50150322852](https://github.com/contour-terminal/isoline/actions/runs/50150322852), 73 minutes under the cap of #402. |
| 25 | Gate | PR body carries spec counts per mode and target, fuzz hours, benchmark tables, coverage, risk, performance impact | **open** | the closing comment below | Posting it closes the row. |
| 26 | Accept | Each named test shown failing before and passing after (both runs in the PR description) | **done** | [#89 comment](https://github.com/contour-terminal/isoline/issues/89#issuecomment-7783298520) | Red: the interim rule restored at `638e1012`, since the tests do not compile on its parent. |
| 27 | Accept | Mutation reported: drop `parent < index` | **done** | commit 638e1012 message | See above. |
| 28 | Accept | clang-asan suite, -L lint, zero warnings, clang-tidy, no NOLINT, clang-format 22 | **done** | Build quick lane run 49468445941 on master 57197ce9: ASan+UBSan, clang-tidy, clang-format, gcc-debug, macOS all success; local spec 2385/2385 | Quick lane only; the full lane's extra jobs are the open row below. |
| 29 | Accept | scripts/arm64-cross.sh --cpu max green on the task's areas | **done** | #89 comment (desktop) on master 57197ce9: cortex-a53 5,765/5,771, max 5,762/5,771; full lane 49527124654: arm64 cross (qemu, cortex-a53) success | No failure is in P5's compiler: two P12 component-model compiled spec cases (filed separately), three cache-CLI tests under emulation, lint checks, and on max P12's component_test.2. |
| 30 | Accept | Extended gate: gcc-debug, both qemu CPUs (-L unit -LE oracle), coverage ratchet not lowered and raised | **done** | [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): gcc-debug and qemu cortex-a53 green; both qemu CPUs on `57197ce9` by the desktop; [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): every uncovered line is in `component/` (284 x86-64, 205 arm64) or `fiber/` (40 each), none in a P5 file; baselines raised by #354, #355, #358, #368 and [#379](https://github.com/contour-terminal/isoline/pull/379) | The owner's ruling of 2026-12-15: P12's lines are not P5's. #379 raises the P5 files and lists each entry it lowers with its reason. |
| 31 | Extra | Windows gate on P5b-b | **done** | #89 comment: msvc-wine-debug on master 4489a790, 5,010/5,014 (the 4 are the known-under-wine set); [#255](https://github.com/contour-terminal/isoline/pull/255); [#256](https://github.com/contour-terminal/isoline/issues/256) CLOSED | Covers P5b-b and P5b-c. |

## 2. What is still open

| Open | Who | What closes it |
|---|---|---|
| Row 25, the closing record | macOS session | Post section 3. |

## 3. Draft closing comment

````markdown
**P5b-b gate record (#89): exception handling in compiled code.** Evidence on master `f56cc48b`, whose compiler, execution and object sources are those of `5c42c013`.

**Code:** #196, #206, #211, #219, #254 (the flip), then #255, #264, #284, #322, #325, #326, #328, #335, #341, #300. `ExceptionHandling` is `Compiled` on every target and no compiled skip is left.

**Step 1, the object rows** (`638e1012`, object format 4 then, 7 now): six tests, each red with the old rule and green with the new ones. Dropping `parent < index` fails `parentNotBeforeIndexRefused`. Mull on `Unwinder.cpp` and `StackMaps.cpp` kills 127 of 150 mutants; the rest are equivalent or contract-only.

**Spec:** x86-64: 2,385 of 2,385 `spec.compiled*` entries in the ASan shards of [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642), 265 files in each of 9 lanes; native arm64 2,385 of 2,385 (M1 Max, `macos-clang`, `5c42c013`).

**Fuzz** (`tests/fuzz/campaigns/p5b-b.json`): x86-64 lane 1 275 CPU-hours, lane 2 250, arm64 lane 1 245, the compile fuzzer 30. Every finding is fixed, with a regression and a test; none is open.

**Performance, over Wasmtime 50.0.3** (the count decides):

| cell | x86-64 count | x86-64 time | arm64 count | arm64 time |
|---|---:|---:|---:|---:|
| `eh-deep-throw` | 0.440 | 0.447 | 0.462 | 0.490 |
| `eh-no-throw` | 0.850 | 0.734 | 0.849 | 0.577 |
| `eh-cxx-expressions` | 0.659 | 0.551 | 0.667 | 0.621 |

The x86-64 shootout bar is met, 19 of 19, geomean 0.844. A `try_table` that never catches costs nothing over a throw-free build. The floor over the fast interpreter is met on x86-64: geomean 0.162 on `f56cc48b`, every A/A spread within 2 % ([measured on the reference machine](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7822686241)).

**Existing cells:** the baseline is recounted on master `9eb7ac45c` ([#406](https://github.com/contour-terminal/isoline/pull/406)), as the owner decided on 2026-12-17, after [#404](https://github.com/contour-terminal/isoline/pull/404) won back the switch interpreter's rows: compiled code at 0.965 of the old baseline, and every row still worse by more than 1 % attributed there (`host-to-guest-call` 1.069 for #173 and #390, which took the call from 97 ns to 42; switch `heapsort` 1.022 and threaded GCC 14 `micro-float` 1.012 for #63; the MSVC row for its compiler, 14.51 to 14.52; reference `random` 1.046 for #395).

**Coverage:** no uncovered line in a P5 file on either architecture. **Full lane:** green over two runs, as the owner accepted on 2026-12-17: [49897742945](https://github.com/contour-terminal/isoline/actions/runs/49897742945) and [50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642), with the shadow-stack job in [50150322852](https://github.com/contour-terminal/isoline/actions/runs/50150322852); the two coverage verdicts are red for P12's files alone.

**Risk:** the unwinder reads only site tables the loader has checked, so a corrupted artifact is refused, not walked. Object format changes refuse older artifacts. x86-64 code at the AVX-512 tier was fuzzed on one machine.
**Performance impact:** none measurable on code that does not throw.
````
