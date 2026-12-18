# Gate #81 (P5b-a, typed function references, tail calls and wide arithmetic): closing evidence

Written 2026-12-17 against master 5c42c013, from GitHub (the issue, PR bodies and comments, run logs) and local runs. Nothing was posted.

**Counts: 26 done, 1 open, 0 unclear** (of 27 rows).

Status key: done = concrete evidence cited; open = no evidence, or evidence shows it unmet; unclear = partial evidence.

## 1. Checklist

| # | Section | Item | Status | Evidence | Note |
|---|---|---|---|---|---|
| 1 | Task | Step 1: P8 rows (features through the identity, `wideValues`, `contextReload`, ObjectFormatVersion +1) | **done** | `0d628a49` in [#242](https://github.com/contour-terminal/isoline/pull/242) | Format 4 then; 7 now, after P5b-b, P5b-c and the tail code offsets (#387). |
| 2 | Task | Step 1 tests: flippingFeaturesChangesKey, wideValuesAndContextReloadRoundTrip, refusesThePreviousFormatVersion | **done** | CacheKey_test.cpp:236, Payload_test.cpp:361, Envelope_test.cpp:559 | The round trip is named `Payload.…`, not `ObjectPayload.…`. |
| 3 | Task | Step 1 mutation: drop `contextReload`; the cross-instance module fails | **done** | local, native arm64, at `5c42c013`: `Payload.cpp` resets `contextReload` after decoding | `Precompiled.crossInstanceRestoresContext` fails (the load is refused), and so does the round trip (14 of 121 assertions). |
| 4 | Task | Step 2: performance on the four cells, both targets | **done** | x86-64 [#81 comment](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7790289614); arm64 [run 49934520863](https://github.com/contour-terminal/isoline/actions/runs/49934520863), [#81 comment](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7794235844) | By count: x86-64 0.9916, 0.8390, 0.9690, 0.8375; arm64 0.9709, 0.8147, 0.9202, 0.8164 (threaded, mutual, callref, bignum). |
| 5 | Task | Step 2: keep the shootout cells within noise | **done** | [#89 comment](https://github.com/contour-terminal/isoline/issues/89#issuecomment-7790288792); [#81 comment](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7786787176) | x86-64: the shootout bar is met 19 of 19 on `f56cc48b`, and compiled code counts 0.965 of the recorded baseline. arm64 has no recorded per-guest baseline to compare with; its shootout bar by time is #42. |
| 6 | Task | Step 3: the D21 campaign, recorded in p5b-a.json | **done** | tests/fuzz/campaigns/p5b-a.json, PR of `docs/p5-gate-records` | 22 runs on `f56cc48b`. The 16 runs of 2026-12-11 on `232f39df` are not counted: the three features were still `Staged` there. |
| 7 | Task | Step 4: compiler.md (nulls as bottoms, the wide rule, callee-pop and shuffle, the context slot, tail-call order) | **done** | docs/compiler.md:68, :101, :492 to :527, :558 |  |
| 8 | Task | Step 4: conformance.md | **done** | docs/conformance.md:362, :364, :371, :396 |  |
| 9 | Task | Step 4: embedding.md (the wide grant, a null funcref reads back as nofunc) | **done** | docs/embedding.md:373, :1937 to :1944 |  |
| 10 | Task | Step 4: raise the coverage ratchet | **done** | [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): no uncovered line in a P5 file on either architecture; [#379](https://github.com/contour-terminal/isoline/pull/379) | P12's `component/` and `fiber/` are not P5's (the owner, 2026-12-15). #379 lists each entry it lowers with its reason. |
| 11 | Task | Step 4: simplification pass and self-review | **done** | [#242](https://github.com/contour-terminal/isoline/pull/242): self-reviewed; #387 reviewed at `bb3ca1285` by another session | The issue asks for a simplification pass; no separate record of one was found beyond the review. |
| 12 | Task | Step 5: the PR | **done** | [#242](https://github.com/contour-terminal/isoline/pull/242), merged 2026-12-12 | Its body lacks the fuzz hours, coverage and cells, which came later: the closing record carries them. |
| 13 | Gate | Flip the three features; shrink compiled-skips.txt and conformance.md; delete the derivations | **done** | CompilerFeatureTable.hpp:88, :96, :121; compiled-skips.txt has no row; seven derivations deleted in `bd25f938` |  |
| 14 | Gate | Wasmtime bar, four cells, x86-64 and arm64 | **done** | as step 2 | Decided by count. By time three lag on x86-64 (1.102, 1.002, 1.058) and two on arm64 (mutual 1.027, callref 1.137): [#396](https://github.com/contour-terminal/isoline/issues/396). |
| 15 | Gate | Floor: compiled no slower than the fast interpreter | **done** | [run 49934520863](https://github.com/contour-terminal/isoline/actions/runs/49934520863): 0.1212, 0.0789, 0.0985, 0.1149 | arm64. On x86-64 the cells were not posted over the interpreter on `f56cc48b`. |
| 16 | Gate | No regression on existing cells (1 %) | **done** | [#406](https://github.com/contour-terminal/isoline/pull/406) (merged `f7dca180`): the baseline recounted on master `9eb7ac45c`, after [#404](https://github.com/contour-terminal/isoline/pull/404) won back the switch interpreter's rows; compiled code at 0.965 of the old baseline | Closed as the owner decided on 2026-12-17: the rows won back first (#404), then the baseline recorded again (#406, #237 closed). Each row still worse by more than 1 % is attributed in #406: `host-to-guest-call` 1.069 (#173, #390; the call takes 42 ns instead of 97), switch `heapsort` 1.022 (#63), the MSVC row (the compiler, 14.51 to 14.52), threaded GCC 14 `micro-float` 1.012 (#63), reference `random` 1.046 (#395). |
| 17 | Gate | Fuzz: x86-64 lane 1, 100 CPU-hours | **done** | p5b-a.json | 112.0, 6.3 M executions, no finding. |
| 18 | Gate | Fuzz: x86-64 lane 2, 100 CPU-hours | **done** | p5b-a.json | 112.0, 5.2 M executions, no finding. |
| 19 | Gate | Fuzz: arm64 lane 1 on native runners, 100 CPU-hours | **done** | p5b-a.json | 112.0, 7.6 M executions, no finding. |
| 20 | Gate | Fuzz: 10 CPU-hours of isoline_compile_fuzzer | **done** | p5b-a.json | 10.0, 0.6 M executions, no finding. |
| 21 | Gate | Findings committed with a unit test each | **done** | p5b-a.json | There were none. |
| 22 | Gate | `ci:full` and a green full lane | **done** | [run 49897742945](https://github.com/contour-terminal/isoline/actions/runs/49897742945) on `f56cc48b` (111 pass) and the nightly [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642) on `5c42c013` (114 pass) | The pair of runs, accepted by the owner on 2026-12-17, with the shadow-stack job they lacked green on master `1015243d`: [run 50150322852](https://github.com/contour-terminal/isoline/actions/runs/50150322852), 73 minutes under the cap of #402. |
| 23 | Gate | The record: spec counts, fuzz hours, tables, coverage, risk, performance impact | **open** | the closing comment below | Posting it closes the row. |
| 24 | Accept | Each named test red before, green after | **done** | local, native arm64, at `5c42c013`, one mutation a build | Each is green as committed and red under its own mutation alone: the features left out of the compiled identity (6 of 6 assertions fail), `contextReload` dropped (14 of 121), format 6 again (5 of 8). Mutations, not the state before `0d628a49`. |
| 25 | Accept | clang-asan, lint, warnings, clang-tidy, NOLINT, clang-format | **done** | [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): ASan + UBSan (x86-64 and arm64), clang-tidy; the push run 49963447955 on `5c42c013`, clang-format among it |  |
| 26 | Accept | arm64-cross.sh --cpu max on the task's areas | **done** | [#387](https://github.com/contour-terminal/isoline/pull/387): `Differential.crossInstance*` at 2,000 seeds on `max` and `cortex-a53`; 413 of 414 selected tests, the other fixed by #381 | Run on `538cdd9d`, the same commits before the rebase. |
| 27 | Accept | Extended gate: gcc-debug, both qemu CPUs, coverage | **done** | [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642): gcc-debug, qemu cortex-a53; `max` as the row above; coverage as step 4 | The whole suite on `max` last ran on `57197ce9`, before #387. |

## 2. What is still open

| Open | Who | What closes it |
|---|---|---|
| Row 23, the closing record | macOS session | Post section 3. |

## 3. Draft closing comment

````markdown
**P5b-a gate record (#81): typed function references, tail calls and wide arithmetic in compiled code.** Evidence on master `f56cc48b`, whose compiler, execution and object sources are those of `5c42c013`.

**Code:** #118, #241, #242 (the flip); the dispatch work in #339, #342, #343, #344, #346, #351, #378, #382 and #387. The three features are `Compiled` on every target, no compiled skip is left, and seven typed-reference derivations are gone.

**Step 1, the object rows** (`0d628a49`): `CacheKey.flippingFeaturesChangesKey`, `Payload.wideValuesAndContextReloadRoundTrip` and `Envelope.refusesThePreviousFormatVersion` are green, and each is red under its own mutation: the features left out of the compiled identity, `contextReload` dropped from the payload, the format version put back. With `contextReload` dropped, `Precompiled.crossInstanceRestoresContext` fails too.

**Spec:** x86-64: 2,385 of 2,385 `spec.compiled*` entries in the ASan shards of [run 50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642), 265 files in each of 9 lanes; native arm64 2,385 of 2,385 (M1 Max, `macos-clang`, `5c42c013`).

**Performance, over Wasmtime 50.0.3** (the count decides):

| cell | x86-64 count | x86-64 time | arm64 count | arm64 time |
|---|---:|---:|---:|---:|
| `tailcall-threaded-interpreter` | 0.992 | 1.102 | 0.971 | 0.966 |
| `tailcall-mutual` | 0.839 | 1.002 | 0.815 | 1.027 |
| `callref-dispatch` | 0.969 | 1.058 | 0.920 | 1.137 |
| `wide-bignum-mul` | 0.838 | 0.976 | 0.816 | 0.873 |

All are met by count. Three are behind by time on x86-64 and two on arm64; #396 follows that up. The floor over the fast interpreter is met on x86-64: geomean 0.162 on `f56cc48b`, every A/A spread within 2 % ([the reference machine](https://github.com/contour-terminal/isoline/issues/81#issuecomment-7822686241)).

**Fuzz** (`tests/fuzz/campaigns/p5b-a.json`, 22 runs on `f56cc48b`): x86-64 lane 1 112 CPU-hours, lane 2 112, arm64 lane 1 112, the compile fuzzer 10; 19.7 million executions, no finding. The generator makes no cross-instance tail call: `Differential.crossInstanceTailCallsAgree` stands in (2,000 pairs), and #370 is the follow-up.

**Coverage:** no uncovered line in a P5 file on either architecture. **Full lane:** green over two runs, as the owner accepted on 2026-12-17: [49897742945](https://github.com/contour-terminal/isoline/actions/runs/49897742945) and [50000386642](https://github.com/contour-terminal/isoline/actions/runs/50000386642), with the shadow-stack job in [50150322852](https://github.com/contour-terminal/isoline/actions/runs/50150322852); the two coverage verdicts are red for P12's files alone. **Existing cells:** the baseline is recounted on master `9eb7ac45c` ([#406](https://github.com/contour-terminal/isoline/pull/406)), as the owner decided on 2026-12-17, after [#404](https://github.com/contour-terminal/isoline/pull/404) won back the switch interpreter's rows: compiled code at 0.965 of the old baseline, and every row still worse by more than 1 % attributed there (`host-to-guest-call` 1.069 for #173 and #390, which took the call from 97 ns to 42; switch `heapsort` 1.022 and threaded GCC 14 `micro-float` 1.012 for #63; the MSVC row for its compiler, 14.51 to 14.52; reference `random` 1.046 for #395).

**Risk:** a dispatch row's `tailCode` is entered by an indirect branch, so the loader holds each offset to a frame's start inside its function. Cross-instance tail calls are covered by a property test, not by the campaign. arm64's Spectre clamp is `csel` alone by default, as ruled on 2026-12-12.
**Performance impact:** calls through a table got cheaper for every guest (`micro-call_indirect` 34 to 38 % fewer instructions on x86-64); no other compiled row rose but `host-to-guest-call` (#406).
````
