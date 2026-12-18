# Gate #104 (P5b-c, SIMD): closing evidence

Refreshed 2026-12-17 against master 5c42c013, from GitHub (issues, PR bodies and comments, run logs). Nothing was posted.

**Counts: 35 done, 1 open, 0 unclear** (of 36 rows).

Status key as in gate-89.md. #104 was reopened after #312's 'Closes #104' closed it on merge.

## 1. Checklist

| # | Section | Item | Status | Evidence | Note |
|---|---|---|---|---|---|
| 1 | Task | Step 1: P8 rows (constant pools inside data ranges, CpuFeatures in the key, ObjectFormatVersion +1) | **done** | commit 60657182 in [#312](https://github.com/contour-terminal/isoline/pull/312) | ObjectFormatVersion 6 (master's 5 + 1); `constant-pool` structure rule. |
| 2 | Task | Step 1 tests: CacheRoundTrip.simdModuleRunsFromArtifact, PoolValidation.poolOutsideDataRangeRefused, CacheKey.cpuFeaturesChangeTheKey | **done** | CacheRoundTrip_test.cpp, Structure_test.cpp, CacheKey_test.cpp; [#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7783299096) | All three exist, each shown failing. |
| 3 | Task | Step 1 mutation: drop the pool-range check; poolOutsideDataRangeRefused fails | **done** | commit 60657182 message | 'fails 40 of its 65 assertions'. Commit message only. |
| 4 | Task | Step 2: meet the bar on every SIMD cell, x86-64 AVX-512 tier (SDE -icount) | **done** | #104 comment, master b139c613; ruling #315 | 13/13 met; worst simd-mandelbrot 0.904, simd-relaxed-madd 0.918. Master moved since (#346 etc.); a recount on the final head is cheap insurance. |
| 5 | Task | Step 2: x86-64 AVX2 tier (callgrind) | **done** | [#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7790289127) | 13 of 13 on `f56cc48b`; worst `sightglass-blake3-simd` 0.946. |
| 6 | Task | Step 2: arm64 cells, 13 of 13 | **done** | [run 49934520863](https://github.com/contour-terminal/isoline/actions/runs/49934520863) on `176afc48`; benchmarks/results/2026-12-17/ | 13 of 13 by count and by time; worst `sightglass-intgemm-simd` 0.8687. |
| 7 | Task | Step 2: arm64 simd-transpose-shuffle | **done** | [run 49934520863](https://github.com/contour-terminal/isoline/actions/runs/49934520863): 0.8318 | 1.099 and 1.035 before #348. |
| 8 | Task | Step 2: micro-simd, the 14th committed SIMD guest | **done** | [#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7819809165): over Wasmtime 50.0.3 on master `5c42c013d`, 0.7646 by count (487,552 against 637,636 instructions, callgrind, AVX2 tier) and 0.5105 by time; spill counts at both tiers ([#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7781445901)) | Measured on the reference machine, as the owner asked on 2026-12-17: all 14 SIMD guests are ahead on x86-64. |
| 9 | Task | Step 2: scalar cells re-measured beside SIMD; scalar cells within noise | **done** | x86-64: [#81 comment](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7790289614), [#89 comment](https://github.com/contour-terminal/isoline/issues/89#issuecomment-7790288792); arm64: [#81 comment](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7794235844) | P5b-a 4 of 4 and P5b-b 3 of 3 by count on both architectures, at the same head as the SIMD cells. The baseline question is row 17 of #89. |
| 10 | Task | Step 2: AVX-512 and AVX2 ratios side by side; spill counts at both tiers (D26) | **done** | [#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7781445901); docs/performance.md, P5b-c | Counts and spills side by side in the table. |
| 11 | Task | Step 2: per-cell tables in docs/performance.md | **done** | docs/performance.md: P5b-a, P5b-b and P5b-c blocks of 2026-12-17 | In the PR of branch `docs/p5-gate-records`. |
| 12 | Task | Step 2 (2026-12-12 ruling): dated scoreboard under benchmarks/results/; wall clock beside the counts; instruction comparison and a named follow-up issue per cell that misses or is > 0.95 | **done** | [#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7790289127); benchmarks/results/2026-12-17/ | x86-64 time with A/A for the AVX-512 tier, which this CPU runs; the AVX2 tier has counts only. No cell is above 0.95 (worst 0.946), and #359 is now at 0.8687. |
| 13 | Task | Step 3: fuzzing, campaign recorded in p5b-c.json, hours per tier | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345), [#357](https://github.com/contour-terminal/isoline/pull/357) (merged): tests/fuzz/campaigns/p5b-c.json on master | See the fuzz rows. |
| 14 | Task | Step 4: docs/compiler.md (V128, VEX/EVEX, tiers, xmm16-31, k-registers, shuffles, pools, relaxed profile) | **done** | [#321](https://github.com/contour-terminal/isoline/pull/321); origin/master docs/compiler.md:601 | The section said xmm16-31 was 'allocated once Task 23d lands'; #329 landed it: re-read for staleness. |
| 15 | Task | Step 4: conformance.md (only GC and threads still deviate) | **done** | [#312](https://github.com/contour-terminal/isoline/pull/312), [#321](https://github.com/contour-terminal/isoline/pull/321); docs/conformance.md ~397 | Master says only GC is cut (threads compiled since P21b). |
| 16 | Task | Step 4: compiled v128 GC field accesses if P20b merged first | **done** | CompilerFeatureTable.hpp: GC is not compiled; docs/conformance.md: GC is the one feature cut | P20b has not merged, so there is no GC field access to compile. |
| 17 | Task | Step 4: raise the coverage ratchet; simplification pass and self-review | **done** | #321 (self-review, `49de2f46`); [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): every uncovered line is in `component/` (284 x86-64, 205 arm64) or `fiber/` (40 each), none in a P5 file; baselines raised by #354, #355, #358, #368 and [#379](https://github.com/contour-terminal/isoline/pull/379) | The owner's ruling of 2026-12-15: P12's lines are not P5's. #379 raises the P5 files and lists each entry it lowers with its reason. |
| 18 | Task | Step 5: PR opened | **done** | [#312](https://github.com/contour-terminal/isoline/pull/312) | Merged 2026-12-13 as a train; its 'Closes #104' closed the issue early, reopened. |
| 19 | Gate | Flip: Simd and RelaxedSimd -> Compiled; skip count 0; conformance lists only GC (and threads) | **done** | [#312](https://github.com/contour-terminal/isoline/pull/312); origin/master CompilerFeatureTable.hpp:82-86; compiled-skips.txt has 0 rows | Spec results in the closing comment. |
| 20 | Gate | Open question: AVX-512 measurement method | **done** | [#315](https://github.com/contour-terminal/isoline/pull/315); docs/design/rulings/p5b/2026-12-13-avx512-cells-counted-by-sde.md | Owner ruling 2026-12-13: SDE -icount on both sides. Arm64: the 2026-12-14 ruling, callgrind counts. |
| 21 | Gate | Fuzz lane 1 x86-64: 40 h AVX-512, 30 h AVX2, 15 h SSE4.1, 15 h SSE2 | **done** | p5b-c.json on master: 40 / 40 / 20 / 20 h counted; AVX-512 40 h local desktop 2026-12-14 10:46-17:26, clean at avx512 and avx512-full | Tier forcing by `ISOLINE_CPU_FEATURE_CAP` (#336); CPU evidence per process from `isoline-fuzz-cpu` (archived on the desktop). |
| 22 | Gate | Fuzz lane 2 x86-64: 50 h AVX-512, 50 h AVX2 | **done** | p5b-c.json: AVX-512 50.6 h on the fixed tree `3701b52d` (#341), clean; AVX2 60 h; first campaign's 53 h found #341 | 10 processes stopped on libFuzzer timeouts under CPU contention were replayed alone (0.2-3.0 s, no divergence) and replaced. |
| 23 | Gate | Fuzz: >= 100 CPU-h arm64 lane 1 on native runners | **done** | p5b-c.json: 245 h counted (40 h on the fixed tree) + 40 h local Mac | Pre-fix hours count: all findings fixed. |
| 24 | Gate | Fuzz: 10 CPU-h isoline_compile_fuzzer | **done** | p5b-c.json: 30 h CI + 18.2 h local arm64 |  |
| 25 | Gate | Findings committed under tests/differential/regressions with a unit test each | **done** | [#322](https://github.com/contour-terminal/isoline/pull/322) (6.*), [#325](https://github.com/contour-terminal/isoline/pull/325), [#284](https://github.com/contour-terminal/isoline/pull/284), [#264](https://github.com/contour-terminal/isoline/pull/264), [#335](https://github.com/contour-terminal/isoline/pull/335), [#341](https://github.com/contour-terminal/isoline/pull/341) (8 and 9) | The 2026-12-15 corpus-replay divergence (corpora 1456, 2328) is a harness false positive on signalling NaNs (macOS session's correction), not a compiler finding: no regression owed. |
| 26 | Gate | Campaign recorded in tests/fuzz/campaigns/p5b-c.json | **done** | [#345](https://github.com/contour-terminal/isoline/pull/345) and [#357](https://github.com/contour-terminal/isoline/pull/357) merged | #357 records the 2026-12-15 harness false positive as closed. |
| 27 | Gate | PR has `ci:full` label and the full lane is green | **done** | [run 49897742945](https://github.com/contour-terminal/isoline/actions/runs/49897742945) on `f56cc48b` (111 pass after its rerun) and the nightly [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642) on `5c42c013` (114 pass) | The pair of runs, accepted by the owner on 2026-12-17, with the shadow-stack job they lacked green on master `1015243d`: [run 50150322852](https://github.com/contour-terminal/isoline/actions/runs/50150322852), 73 minutes under the cap of #402. |
| 28 | Gate | PR body carries spec counts, fuzz hours, benchmark tables, coverage, risk, performance impact | **open** | the closing comment below | Posting it closes the row. |
| 29 | Accept | Three named tests shown failing before and passing after | **done** | [#104 comment](https://github.com/contour-terminal/isoline/issues/104#issuecomment-7783299096) | `cpuFeaturesChangeTheKey` pins earlier behaviour, so its red is a mutation. |
| 30 | Accept | Mutation reported | **done** | commit 60657182 message | 40 of 65 assertions fail. |
| 31 | Accept | clang-asan suite, lint, zero warnings, clang-tidy, no NOLINT, format | **done** | Build quick lane run 49468445941 on master 57197ce9 (ASan+UBSan, clang-tidy, clang-format, gcc-debug, macOS success); local spec 2385/2385 | Quick lane only. |
| 32 | Accept | scripts/arm64-cross.sh --cpu max green on the task's areas | **done** | #104 comment (desktop) on master 57197ce9: cortex-a53 5,765/5,771, max 5,762/5,771; full lane 49527124654 cortex-a53 job success | No failure in P5's compiler (see gate-89). |
| 33 | Accept | Extended gate: gcc-debug, both qemu CPUs, coverage ratchet | **done** | [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): gcc-debug and qemu cortex-a53 green; both qemu CPUs on `57197ce9` by the desktop; [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): every uncovered line is in `component/` (284 x86-64, 205 arm64) or `fiber/` (40 each), none in a P5 file; baselines raised by #354, #355, #358, #368 and [#379](https://github.com/contour-terminal/isoline/pull/379) | The owner's ruling of 2026-12-15: P12's lines are not P5's. #379 raises the P5 files and lists each entry it lowers with its reason. |
| 34 | Extra | Windows gate on the P5b-c train | **done** | #104 comment: msvc-wine-debug on master 4489a790, 5,010/5,014 (known-under-wine set) |  |
| 35 | Extra | GCC 16 on the train (promised in the 2026-12-13 comment) | **done** | full lane run 49527124654: GCC 16.2.0 gcc-cxx26 and gcc-cxx26-modules, shards 1-3 each, success |  |
| 36 | Extra | Corpus-replay lane 2 NaN false positive (arm64 and x86-64, corpora 1456 and 2328) | **done** | [#357](https://github.com/contour-terminal/isoline/pull/357) (record) and [#362](https://github.com/contour-terminal/isoline/pull/362) (harness: lane 2 replays each module's canonical twin) merged; full run 49527124654: differential corpus replay, x86-64 and arm64, success |  |

## 2. What is still open

| Open | Who | What closes it |
|---|---|---|
| Row 28, the closing record | macOS session | Post section 3. |

## 3. Draft closing comment

````markdown
**P5b-c gate record (#104): SIMD and relaxed SIMD in compiled code.** Evidence on master `f56cc48b`, whose compiler, execution and object sources are those of `5c42c013`.

**Code:** #267, #271, #279, #281, #282, #297, #302, #306, #307, #310, #312 (the flip), #317, #321, then #322, #325, #326, #328 to #331, #333 to #336, #338, #341, #348, #361. `Simd` and `RelaxedSimd` are `Compiled` on every target; GC is the one feature the compiler leaves out.

**Step 1, the object rows** (`60657182`): three tests, each shown red and green. Without the pool-range rule, 40 of 65 assertions of `poolOutsideDataRangeRefused` fail.

**Spec:** x86-64: 2,385 of 2,385 `spec.compiled*` entries in the ASan shards of [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642), 265 files in each of 9 lanes; native arm64 2,385 of 2,385 (M1 Max, `macos-clang`, `5c42c013`).

**Performance, over Wasmtime 50.0.3.** All 26 x86-64 cells and all 13 arm64 cells are met by count, and the 13 timed on each architecture by time too.

| cell | AVX2 count | AVX-512 count (SDE, `b139c613`) | x86-64 time (AVX-512) | arm64 count |
|---|---:|---:|---:|---:|
| `simd-convert-unsigned` | 0.876 | 0.597 | 0.476 | 0.746 |
| `simd-fir` | 0.672 | 0.773 | 0.377 | 0.682 |
| `simd-i64-arith` | 0.831 | 0.688 | 0.255 | 0.782 |
| `simd-i8-shift` | 0.855 | 0.712 | 0.537 | 0.742 |
| `simd-mandelbrot` | 0.905 | 0.904 | 0.597 | 0.697 |
| `simd-matmul-f32` | 0.522 | 0.754 | 0.376 | 0.616 |
| `simd-memchr` | 0.729 | 0.724 | 0.534 | 0.715 |
| `simd-popcount` | 0.788 | 0.742 | 0.376 | 0.789 |
| `simd-relaxed-dot` | 0.729 | 0.773 | 0.475 | 0.858 |
| `simd-relaxed-madd` | 0.859 | 0.918 | 0.784 | 0.757 |
| `simd-transpose-shuffle` | 0.825 | 0.916 | 0.575 | 0.832 |
| `sightglass-blake3-simd` | 0.946 | 0.701 | 0.761 | 0.814 |
| `sightglass-intgemm-simd` | 0.847 | 0.866 | 0.845 | 0.869 |

Spill counts at both tiers are in `docs/performance.md`: `blake3` is the one guest the 32 registers help (173 vector reloads to 87). `micro-simd`, the 14th guest, runs at 0.7646 of Wasmtime by count and 0.5105 by time on the reference machine: all 14 SIMD guests are ahead on x86-64.

**Fuzz** (`tests/fuzz/campaigns/p5b-c.json`): lane 1 on x86-64 40 CPU-hours at AVX-512, 40 at AVX2, 20 at SSE4.1, 20 at SSE2; lane 2 50.6 at AVX-512 and 60 at AVX2; arm64 lane 1 245; the compile fuzzer 30. No finding is open.

**Coverage:** no uncovered line in a P5 file on either architecture. **Full lane:** green over two runs, as the owner accepted on 2026-12-17: [49897742945](https://github.com/contour-terminal/isoline/actions/runs/49897742945) and [50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642), with the shadow-stack job in [50150322852](https://github.com/contour-terminal/isoline/actions/runs/50150322852); the two coverage verdicts are red for P12's files alone; the SDE tiers, the differential replay, GCC 16, TSan and Windows are green.

**Risk:** a SIMD sequence reserves its compile memory before it emits (#310), so a hostile module is refused. The CPU features are part of the cache key, so code for another CPU is not loaded.
**Performance impact:** none on scalar code by count: P5b-a's and P5b-b's cells are met at the same head.
````
