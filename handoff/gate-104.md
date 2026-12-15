# Gate #104 (P5b-c, SIMD): closing evidence

Refreshed 2026-12-15 against master f31bb0fd (first draft 2026-12-14) from GitHub (issues, PR bodies and comments, run logs), origin/master f31bb0fd, and the merged campaign records (#345). Nothing was pushed or posted.

**Counts: 26 done, 7 open, 3 unclear** (of 36 rows).

Status key as in gate-89.md. #104 was reopened after #312's 'Closes #104' closed it on merge.

## 1. Checklist

| # | Section | Item | Status | Evidence | Note |
|---|---|---|---|---|---|
| 1 | Task | Step 1: P8 rows (constant pools inside data ranges, CpuFeatures in the key, ObjectFormatVersion +1) | **done** | commit 60657182 in [#312](https://github.com/contour-terminal/isoline/pull/312) | ObjectFormatVersion 6 (master's 5 + 1); `constant-pool` structure rule. |
| 2 | Task | Step 1 tests: CacheRoundTrip.simdModuleRunsFromArtifact, PoolValidation.poolOutsideDataRangeRefused, CacheKey.cpuFeaturesChangeTheKey | **done** | `git grep` on origin/master 57197ce9: CacheRoundTrip_test.cpp:106, Structure_test.cpp:1904, CacheKey_test.cpp:388 | All three exist. |
| 3 | Task | Step 1 mutation: drop the pool-range check; poolOutsideDataRangeRefused fails | **done** | commit 60657182 message | 'fails 40 of its 65 assertions'. Commit message only. |
| 4 | Task | Step 2: meet the bar on every SIMD cell, x86-64 AVX-512 tier (SDE -icount) | **done** | #104 comment, master b139c613; ruling #315 | 13/13 met; worst simd-mandelbrot 0.904, simd-relaxed-madd 0.918. Master moved since (#346 etc.); a recount on the final head is cheap insurance. |
| 5 | Task | Step 2: x86-64 AVX2 tier (callgrind) | **done** | #104 comment, master b139c613 | 13/13 met; worst sightglass-blake3-simd 0.949 (under the 0.95 narrow-win line). |
| 6 | Task | Step 2: arm64 cells, 13 of 13 | **done** | [run 49479772793](https://github.com/contour-terminal/isoline/actions/runs/49479772793) (master 57197ce9, callgrind counts, the decider per the 2026-12-14 ruling); committed in [#366](https://github.com/contour-terminal/isoline/pull/366): benchmarks/results/2026-12-15/ | All met by count: convert-unsigned 0.783, fir 0.809, i64-arith 0.821, i8-shift 0.753, mandelbrot 0.722, matmul-f32 0.651, memchr 0.738, popcount 0.795, relaxed-dot 0.901 (worst), relaxed-madd 0.770, transpose-shuffle 0.903, blake3 0.813, intgemm 0.891. Floors all met; wall clock published beside, all below 1. intgemm's count is pre-#361 (Isoline 8.83 M to 8.20 M instructions); the record keeps a re-measure note for a head at or after 1010df5a. |
| 7 | Task | Step 2: arm64 simd-transpose-shuffle | **done** | [run 49479772793](https://github.com/contour-terminal/isoline/actions/runs/49479772793): 0.9031 (1.099 and 1.035 before [#348](https://github.com/contour-terminal/isoline/pull/348)) | Met after #348. Floor 0.014. |
| 8 | Task | Step 2: micro-simd, the 14th committed SIMD guest | **unclear** | benchmarks/guests has 14 SIMD guests (incl. micro-simd); CELL_GATES p5b-c lists 13 | The 2026-12-12 ruling asks for all 14. Measure it or record why it is not a cell. |
| 9 | Task | Step 2: scalar cells re-measured beside SIMD; scalar cells within noise | **open** | arm64 run 49479772793: P5b-a tailcall-mutual 0.815 and wide-bignum 0.921 met, tailcall-threaded 1.410 and callref 1.258 missed (#81; #343/#344/#351 merged on x86 today); P5b-b 3/3 met; no x86-64 scalar re-measurement posted for #104 | Desktop: P5b-a/P5b-b guests plus `instructions --compare` on final master. #237 bears on 'no regression'. |
| 10 | Task | Step 2: AVX-512 and AVX2 ratios side by side; spill counts at both tiers (D26) | **open** | ratios: #104 comment; spill counts: none found (no 'spill' in docs/performance.md) | Desktop: spill counts per SIMD guest per tier, beside the ratios. |
| 11 | Task | Step 2: per-cell tables in docs/performance.md | **done** | [#366](https://github.com/contour-terminal/isoline/pull/366): P5b-c block in docs/performance.md (arm64 counts and wall clock, x86-64 AVX2 and AVX-512 ratios) | The p5b-a and p5b-b blocks still read 'Not measured on master yet' (not a #104 requirement). The x86-64 wall clock with A/A is `TODO` in the block, tracked in the scoreboard row. |
| 12 | Task | Step 2 (2026-12-12 ruling): dated scoreboard under benchmarks/results/; wall clock beside the counts; instruction comparison and a named follow-up issue per cell that misses or is > 0.95 | **open** | scoreboard: benchmarks/results/2026-12-15/ ([#366](https://github.com/contour-terminal/isoline/pull/366)); [#359](https://github.com/contour-terminal/isoline/issues/359) (intgemm follow-up, open); arm64 wall clock published | No arm64 cell is above 0.95 any more (worst 0.901), so #359 stays a follow-up. Still owed: x86-64 wall clock with A/A, both tiers (desktop). |
| 13 | Task | Step 3: fuzzing, campaign recorded in p5b-c.json, hours per tier | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345), [#357](https://github.com/contour-terminal/isoline/pull/357) (merged): tests/fuzz/campaigns/p5b-c.json on master | See the fuzz rows. |
| 14 | Task | Step 4: docs/compiler.md (V128, VEX/EVEX, tiers, xmm16-31, k-registers, shuffles, pools, relaxed profile) | **done** | [#321](https://github.com/contour-terminal/isoline/pull/321); origin/master docs/compiler.md:601 | The section said xmm16-31 was 'allocated once Task 23d lands'; #329 landed it: re-read for staleness. |
| 15 | Task | Step 4: conformance.md (only GC and threads still deviate) | **done** | [#312](https://github.com/contour-terminal/isoline/pull/312), [#321](https://github.com/contour-terminal/isoline/pull/321); docs/conformance.md ~397 | Master says only GC is cut (threads compiled since P21b). |
| 16 | Task | Step 4: compiled v128 GC field accesses if P20b merged first | **unclear** | n/a | Depends on P20b's state; not checked. |
| 17 | Task | Step 4: raise the coverage ratchet; simplification pass and self-review | **open** | [#321](https://github.com/contour-terminal/isoline/pull/321): self-review done (49de2f46); coverage baselines untouched on master since 2026-12-11 | Simplification and self-review: done. Ratchet: needs Linux clang-coverage + `isoline_coverage_check` and a raise. |
| 18 | Task | Step 5: PR opened | **done** | [#312](https://github.com/contour-terminal/isoline/pull/312) | Merged 2026-12-13 as a train; its 'Closes #104' closed the issue early, reopened. |
| 19 | Gate | Flip: Simd and RelaxedSimd -> Compiled; skip count 0; conformance lists only GC (and threads) | **done** | [#312](https://github.com/contour-terminal/isoline/pull/312); origin/master CompilerFeatureTable.hpp:82-86; compiled-skips.txt has 0 rows | Spec results in the closing comment. |
| 20 | Gate | Open question: AVX-512 measurement method | **done** | [#315](https://github.com/contour-terminal/isoline/pull/315); docs/design/rulings/p5b/2026-12-13-avx512-cells-counted-by-sde.md | Owner ruling 2026-12-13: SDE -icount on both sides. Arm64: the 2026-12-14 ruling, callgrind counts. |
| 21 | Gate | Fuzz lane 1 x86-64: 40 h AVX-512, 30 h AVX2, 15 h SSE4.1, 15 h SSE2 | **done** | p5b-c.json on master: 40 / 40 / 20 / 20 h counted; AVX-512 40 h local desktop 2026-12-14 10:46-17:26, clean at avx512 and avx512-full | Tier forcing by `ISOLINE_CPU_FEATURE_CAP` (#336); CPU evidence per process from `isoline-fuzz-cpu` (archived on the desktop). |
| 22 | Gate | Fuzz lane 2 x86-64: 50 h AVX-512, 50 h AVX2 | **done** | p5b-c.json: AVX-512 50.6 h on the fixed tree `3701b52d` (#341), clean; AVX2 60 h; first campaign's 53 h found #341 | 10 processes stopped on libFuzzer timeouts under CPU contention were replayed alone (0.2-3.0 s, no divergence) and replaced. |
| 23 | Gate | Fuzz: >= 100 CPU-h arm64 lane 1 on native runners | **done** | p5b-c.json: 245 h counted (40 h on the fixed tree) + 40 h local Mac | Pre-fix hours count: all findings fixed. |
| 24 | Gate | Fuzz: 10 CPU-h isoline_compile_fuzzer | **done** | p5b-c.json: 30 h CI + 18.2 h local arm64 |  |
| 25 | Gate | Findings committed under tests/differential/regressions with a unit test each | **done** | [#322](https://github.com/contour-terminal/isoline/pull/322) (6.*), [#325](https://github.com/contour-terminal/isoline/pull/325), [#284](https://github.com/contour-terminal/isoline/pull/284), [#264](https://github.com/contour-terminal/isoline/pull/264), [#335](https://github.com/contour-terminal/isoline/pull/335), [#341](https://github.com/contour-terminal/isoline/pull/341) (8 and 9) | The 2026-12-15 corpus-replay divergence (corpora 1456, 2328) is a harness false positive on signalling NaNs (macOS session's correction), not a compiler finding: no regression owed. |
| 26 | Gate | Campaign recorded in tests/fuzz/campaigns/p5b-c.json | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345) and [#357](https://github.com/contour-terminal/isoline/pull/357) merged | #357 records the 2026-12-15 harness false positive as closed. |
| 27 | Gate | PR has `ci:full` label and the full lane is green | **open** | [#312](https://github.com/contour-terminal/isoline/pull/312) labels: none; latest full lane [run 49527124654](https://github.com/contour-terminal/isoline/actions/runs/49527124654) on 9f40e028: 24 failed jobs, all triaged (same row as gate-89) | Open fixes: #371, the desktop's Windows CET/ci-plan PR, winhostile. One green dispatch on master after them, or an owner waiver. |
| 28 | Gate | PR body carries spec counts, fuzz hours, benchmark tables, coverage, risk, performance impact | **open** | [#312](https://github.com/contour-terminal/isoline/pull/312) body is a status note | Closing comment carries it; TODOs: x86-64 spec count, spill counts, x86 wall clock, coverage, green full lane. |
| 29 | Accept | Three named tests shown failing before and passing after | **unclear** | commit 60657182 states only the mutation | Rerun on the tree before 60657182 and quote it. |
| 30 | Accept | Mutation reported | **done** | commit 60657182 message | 40 of 65 assertions fail. |
| 31 | Accept | clang-asan suite, lint, zero warnings, clang-tidy, no NOLINT, format | **done** | Build quick lane run 49468445941 on master 57197ce9 (ASan+UBSan, clang-tidy, clang-format, gcc-debug, macOS success); local spec 2385/2385 | Quick lane only. |
| 32 | Accept | scripts/arm64-cross.sh --cpu max green on the task's areas | **done** | #104 comment (desktop) on master 57197ce9: cortex-a53 5,765/5,771, max 5,762/5,771; full lane 49527124654 cortex-a53 job success | No failure in P5's compiler (see gate-89). |
| 33 | Accept | Extended gate: gcc-debug, both qemu CPUs, coverage ratchet | **open** | gcc-debug green (quick lane); qemu both CPUs run (desktop comment); coverage: arm64 shards 1/4 and 4/4 failed in full run 49527124654 (#371); baselines untouched | Open: arm64 coverage and the ratchet raise. |
| 34 | Extra | Windows gate on the P5b-c train | **done** | #104 comment: msvc-wine-debug on master 4489a790, 5,010/5,014 (known-under-wine set) |  |
| 35 | Extra | GCC 16 on the train (promised in the 2026-12-13 comment) | **done** | full lane run 49527124654: GCC 16.2.0 gcc-cxx26 and gcc-cxx26-modules, shards 1-3 each, success |  |
| 36 | Extra | Corpus-replay lane 2 NaN false positive (arm64 and x86-64, corpora 1456 and 2328) | **done** | [#357](https://github.com/contour-terminal/isoline/pull/357) (record) and [#362](https://github.com/contour-terminal/isoline/pull/362) (harness: lane 2 replays each module's canonical twin) merged; full run 49527124654: differential corpus replay, x86-64 and arm64, success |  |

## 2. What is still open

| Open | Owner | What closes it |
|---|---|---|
| Spill counts at both tiers (D26); x86-64 wall clock with A/A for both tiers; micro-simd | desktop (numbers) + macOS session (docs PR) | Add spill counts per guest and tier and the x86 wall clock (the `TODO` in docs/performance.md's P5b-c block); decide micro-simd (measure it or document it as no cell). Optionally re-measure intgemm at or after 1010df5a (#361). |
| Scalar cells beside SIMD, no regression | desktop | P5b-a and P5b-b guests plus `instructions --compare` on final master; #237. arm64 P5b-a misses are #81/#343. |
| Coverage ratchet raise | desktop (Linux clang-coverage) | As in #89. |
| Green full lane (ci:full) and arm64 coverage | macOS session (#371) + desktop (Windows CET/ci-plan PR, winhostile) | As in #89. |
| Red/green evidence for the three Step 1 tests; P20b check | macOS session | Rerun on the tree before 60657182; confirm P20b has not merged. |
| Closing comment TODOs | macOS session | x86-64 spec count, spill counts, x86 wall clock, coverage. |

## 3. Draft closing comment

````markdown
**P5b-c gate record (#104), master TODO-SHA (57197ce9 at the time of writing)**

Code and flip: #267, #271, #279, #281, #282, #297, #302, #306, #307, #310, #312 (flip), #317, #321, with #322, #325, #326, #328, #329, #330, #331, #333, #334, #335, #336, #338, #341, #348, #350. `Simd` and `RelaxedSimd` are `Compiled` on every target; `compiled-skips.txt` holds no row; conformance deviates only in GC.

**Step 1 (object rows):** `60657182`, object format v6. `CacheRoundTrip.simdModuleRunsFromArtifact`, `PoolValidation.poolOutsideDataRangeRefused`, `CacheKey.cpuFeaturesChangeTheKey`: red before TODO (rerun on `60657182~1`), green after. Mutation: with the pool-range test dropped, `poolOutsideDataRangeRefused` fails 40 of 65 assertions.

**Spec counts:**
- arm64 native (Mac, tree of master 57197ce9): `ctest -R '^spec\.compiled'` 2385/2385 in 9 lanes (deterministic: compiled, guard parity, guard capped; production: those three plus object, object guard parity, object guard capped), SIMD and relaxed SIMD included (630 of the tests are simd/exceptions files).
- x86-64: TODO (desktop).
- arm64 under qemu-user (desktop, master 57197ce9): whole suite cortex-a53 5,765/5,771, max 5,762/5,771, no failure in P5's compiler.
- Earlier: arm64 SIMD scripts 594 tests, 26'067 commands per lane, 0 failed, 0 skipped (#271).

**Performance (D20, D28).** x86-64: Isoline compiled / Wasmtime 50.0.3, instruction counts on master b139c613 (callgrind at AVX2, SDE -icount at AVX-512, ruling 2026-12-13). arm64: callgrind counts on Linux CI (ruling 2026-12-14), run 49479772793 on master 57197ce9 (committed in benchmarks/results/2026-12-15/), wall clock published beside.

| cell | AVX2 | AVX-512 | arm64 count | arm64 wall | spills AVX2 / AVX-512 |
|---|---:|---:|---:|---:|---|
| simd-convert-unsigned | 0.884 | 0.597 | 0.783 | 0.854 | TODO |
| simd-fir | 0.773 | 0.773 | 0.809 | 0.699 | TODO |
| simd-i64-arith | 0.822 | 0.688 | 0.821 | 0.790 | TODO |
| simd-i8-shift | 0.848 | 0.712 | 0.753 | 0.930 | TODO |
| simd-mandelbrot | 0.905 | 0.904 | 0.722 | 0.842 | TODO |
| simd-matmul-f32 | 0.754 | 0.754 | 0.651 | 0.626 | TODO |
| simd-memchr | 0.724 | 0.724 | 0.738 | 0.804 | TODO |
| simd-popcount | 0.784 | 0.742 | 0.795 | 0.822 | TODO |
| simd-relaxed-dot | 0.773 | 0.773 | 0.901 | 0.855 | TODO |
| simd-relaxed-madd | 0.930 | 0.918 | 0.770 | 0.803 | TODO |
| simd-transpose-shuffle | 0.915 | 0.916 | 0.903 (1.035 before #348) | 0.788 | TODO |
| sightglass-blake3-simd | 0.949 | 0.701 | 0.813 | 0.822 | TODO |
| sightglass-intgemm-simd | 0.861 | 0.866 | 0.891 (pre-#361) | 0.893 | TODO |

All 26 x86-64 cells and all 13 arm64 cells met (worst: x86-64 AVX2 blake3 0.949, AVX-512 mandelbrot 0.904; arm64 relaxed-dot 0.901), so no cell is above 0.95 and #359 (intgemm) stays a follow-up. All arm64 floors met. micro-simd (14th guest): TODO. x86-64 wall clock with A/A: TODO (desktop). Scalar cells re-measured: arm64 P5b-b 3/3 met; P5b-a mutual 0.815 and bignum 0.921 met, threaded 1.410 and callref 1.258 missed (#81); x86-64 TODO. Scoreboard: `benchmarks/results/2026-12-15/`; tables in `docs/performance.md` (#366).

**Fuzz (D21, D27; `tests/fuzz/campaigns/p5b-c.json` on master, #345; 83 run records):**

| lane / tier | budget | counted | note |
|---|---:|---:|---|
| x86-64 lane 1, AVX-512 | 40 h | 40 h | local desktop, clean at avx512 and avx512-full |
| x86-64 lane 1, AVX2 | 30 h | 40 h | |
| x86-64 lane 1, SSE4.1 | 15 h | 20 h | |
| x86-64 lane 1, SSE2 | 15 h | 20 h | |
| x86-64 lane 2, AVX-512 | 50 h | 50.6 h | on the #341 fix (`3701b52d`), clean; the first campaign's 53 h found #341 |
| x86-64 lane 2, AVX2 | 50 h | 60 h | |
| arm64 lane 1 | 100 h | 245 h | 40 h on the fixed tree, plus 40 h local |
| `isoline_compile_fuzzer` | 10 h | 30 h | plus 18.2 h local arm64 |

Findings, each with regression and test: #322, #325, #335, #264, #284, #341 (regressions 8 and 9); #326 and #328 were harness fixes. The corpus-replay divergence of 2026-12-15 (corpora 1456 and 2328, signalling NaNs leaking into integers) is a harness false positive, recorded closed in #357, harness fixed in #362. No compiler finding is open.

**Coverage:** TODO. **Extended gate:** quick lane green on master 57197ce9 (run 49468445941); Windows gate (msvc-wine-debug) on master 4489a790 5,010/5,014; qemu-user: see above; full lane TODO green run id (run 49527124654 on 9f40e028 had 24 failures, all triaged; #371, the Windows CET and winhostile PRs pending); GCC 16, both SDE jobs and the differential corpus replay were green in that run.

**Risk assessment:** SIMD sequence rows reserve measured compile memory (#310), so a hostile module is refused rather than aborting; landing pads into loops no longer grow code multiplicatively (#341); the AVX-512 tier is covered by SDE (three CPU generations) and the desktop's local fuzz hours; the object format is v6 and CPU features are part of the cache key, so an artifact selected for another CPU is not loaded. TODO owner's review.
**Performance impact:** SIMD guests run at 0.60 to 0.95 of Wasmtime's instructions on x86-64 (both tiers) and 0.65 to 0.90 on arm64 by count; scalar cells TODO.
````
