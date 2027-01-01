# Differential testing

The differential harness runs one module on every engine of the build: the reference interpreter, the
interpreter under each compiled dispatch, and, on a host that runs compiled code, the compiled engine in the
lane's mode, on a thread of the stack its grant needs (`compiledParticipant()`). It compares everything each
engine observes, exactly, but where a lane's rule tolerates the NaN values of results, globals and memory
words (`LaneRules`: lane 2 on a module whose NaNs are not canonicalized). The first participant is the expected one. A run's
verdict is `Agree`, `NanPayload`, `Inconclusive` (the compiled engine refused a feature it defers) or a
`Finding`, a `Divergence`.

For each call it compares the following, in this order (`Comparison.hpp`'s `ObservationFields`):

- the exception the call threw, and the call's outcome, with NaN bits compared;
- the steps charged, the polls of each site, and the collections completed;
- a digest of every memory (a divergence names the first differing offset), then every global and every
  table element;
- the refused grows;
- every live exception, with its tag and payload;
- which data and element segments are dropped;
- the stack values still charged;
- the calls into the recording host.

The instantiation is compared the same way. Each participant runs twice: once unobserved, through the
engines' fast paths, and once with a poll observer, on the runs an `ObserverPlan` observes (every run, but in the
fuzzer, which observes one in eight by the seed). An `InterruptionPlan` adds one more call to the
observed run, after every complete one: an export the seed picks, interrupted at its k-th poll. The
interrupt is never lowered, so that call is the last, and every call before it keeps its polls.

The recording host (`RecordingHost.hpp`) binds every import alike in each store. Its functions derive
their results from their arguments, fail one call in 64, re-enter the guest through an export of the
caller one call in 16, and write a byte of the caller's memory one call in 4. Imports named `reenter`
and `reenterDeep` re-enter at every call, so that the edge modules reach the nested-invocation limit
and the call depth across nested invocations.

`Reach.hpp` counts what a run reached: traps by code, refused grows, thrown exceptions, host failures,
bulk granules, unwinds, sweeps, re-entries and host writes. `Differential.reachesTheEdges` asserts that
the edge modules reach each of them, and the corpus replay prints what the generated modules reached.

Wasmtime is the oracle of results and traps for import-free modules whose exports take numbers
(`WasmtimeOracle.hpp`, its traps mapped by `TrapMapping.hpp`).

## Inputs

| Input | Where | Run by |
|---|---|---|
| Every committed spec binary | `tests/spec/**/*.wasm` | `Differential.agreesOnTheSpecSelftests` (unit) |
| The hard edges, by hand | `edges/*.wat` | `Differential.agreesOnTheEdges`, `Differential.reachesTheEdges` (unit) |
| P5b-a's features, by hand: tail calls, typed function references, wide arithmetic; and a pair of instances a tail call crosses | `tail-and-reference/*.wat`, the pair in the test | `Differential.tailAndReferenceCorpusAgrees` (unit) |
| P5b-c's SIMD, by hand: integer, float, lanes and memory, shuffles, relaxed SIMD on any operands; at every tier of the host's target, lane 2 at each tier's recorded relaxed choices | `simd/*.wat` | `Differential.simdCorpusAgrees` (unit) |
| Divergences once found | `regressions/<seed>.wasm` | `CorpusReplay.everyRegressionAgrees` (unit) |
| 10'000 `wasm-tools smith` modules, each with its canonical twin | `out/corpus/differential/` (never committed) | `ctest -L differential` |
| Modules of the fuzz generator | `tests/fuzz/` (`ModuleGenerator.hpp`) | `isoline_differential_fuzzer`, and `isoline_differential_linked_fuzzer` for linked pairs (`docs/fuzzing.md`) |

The unit run (`isoline_differential_test`, label `unit`) compares every spec binary on every engine, both
lanes and both observation modes. ThreadSanitizer is too slow for all of them within the test's timeout, so
the `clang-tsan` preset sets `ISOLINE_DIFFERENTIAL_SPEC_SAMPLE=8`: it compares the binaries whose index is
divisible by 8, the same eighth lane 2 samples on a pull request. Every other preset, ASan's among them,
compares them all; the corpus replay is never run under ThreadSanitizer.

## Running the corpus

The replay is `ISOLINE_DIFFERENTIAL_SHARDS` ctest entries (24 by default), one per contiguous run of seeds,
for `ctest -j`. Lane 1 replays every module. Lane 2 and Wasmtime replay the seeds divisible by
`ISOLINE_DIFFERENTIAL_SAMPLE`: 8 on a pull request, 1 in the nightly run (`differential-nightly.yml`).

Each seed is two modules: `<seed>.wasm`, its NaNs left as they are, and its canonical twin
`<seed>.canonical.wasm`, the same module with each instruction that may make a NaN followed by `x == x ? x :
canonical NaN` (lane by lane for a vector), so that NaN results alone change and every other value is the
module's (`make-differential-corpus.py`'s `canonicalTwinText()`; smith's `--canonicalize-nans` would read its
entropy differently and make another module for about half of the seeds). Lane 1 and Wasmtime replay the first,
exactly, its signalling and non-canonical NaNs included. Lane 2 replays the twin, exactly (`ModuleNans::Canonical`, its own
reference observed), and a shard fails on a module without one. Lane 2 cannot compare the module itself: the
compiled engine leaves a NaN as the CPU made it, which the text lets be any arithmetic NaN, and once its bits
reach an integer (`i32.reinterpret_f32`, `extract_lane`, `bitmask`) no NaN rule can tell that right difference
from a wrong integer, which [the 2026-12-09 ruling](../../docs/design/rulings/p5b/2026-12-09-lane-2-vector-nan-lanes-need-a-canonical-reference.md)
compares exactly. Seeds 1456 and 2328 were such false findings, on arm64 and x86-64 alike, once compiled code
ran SIMD (`f32x4.nearest` and `f64x2.floor` of a non-canonical NaN, reaching an `extract_lane_u` and a
`bitmask`). The twin keeps lane 2 sound and still exact: the CPU's NaNs are made, and their uses lowered, in
Production, but each is canonicalized before anything can read its bits, so any difference left is a finding. Each shard prints what it counted: modules by
whether they are compared, calls, the oracle's verdicts and why it had no answer, and what was reached. It
fails on a divergence, a module Isoline refuses (wasm-tools validated each), fewer compared modules, calls
or oracle agreements than measured, and any fault of the harness (the oracle's process, module file,
unmapped trap, unparsed output, or an error of Wasmtime's that is neither a trap nor one of its limits in
`WasmtimeLimitRows`). Calls Wasmtime refused for one of its limits while Isoline returned results are
counted and printed.

```sh
python3 -I scripts/make-differential-corpus.py            # out/corpus/differential/<seed>.wasm and <seed>.canonical.wasm
ISOLINE_WASMTIME=$(python3 -I scripts/fetch-tools.py --tool wasmtime) \
    ctest --test-dir out/clang-release -L differential -j4 --output-on-failure
```

## Reproducing and minimizing a divergence

Every divergence is reported with a reproducer. The replay prints each engine's observations and the
lowered listing, and it exits with 1 on a divergence:

```sh
out/clang-release/tests/differential/isoline-differential-replay out/corpus/differential/<seed>.wasm <seed> \
    --nans arbitrary
```

A module's NaN policy picks lane 2's rule and has no default: a corpus module's is `arbitrary` in lane 1, and
its twin's `canonical` in lane 2 (`<seed>.canonical.wasm <seed> --lane production --nans canonical`, as a lane-2
divergence's reproducer prints it); a
regression's is recorded beside it, in `<seed>.policy` (`lane <deterministic|production>`, `nans
<arbitrary|canonical>`), which the replay reads, so a module lane 2 found canonicalized is compared exactly
again. `isoline-fuzz-module` writes both files.

`wasm-tools shrink` minimizes the module while it still diverges, with `tests/fuzz/shrink-predicate.py`
as the predicate. Set `ISOLINE_FIELD` to keep the minimization on one field:

```sh
ISOLINE_REPLAY=out/clang-release/tests/differential/isoline-differential-replay ISOLINE_SEED=<seed> \
    ISOLINE_NANS=arbitrary ISOLINE_FIELD=steps wasm-tools shrink tests/fuzz/shrink-predicate.py <seed>.wasm -o regressions/<seed>.wasm
```

The fix lands in the code that owns it, with a unit test of its own. The minimized module is committed
to `regressions/` with its `<seed>.policy`.
