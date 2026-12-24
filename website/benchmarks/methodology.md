# How performance is measured

This page says how Isoline's speed is measured, against what, and how to repeat a measurement. It quotes no result:
every number Isoline publishes is in [the performance report](../reference/performance.md), between markers that
`scripts/benchmark.py report` writes from a measured run and that nothing else edits. The harness's own tables
below are generated from its rows (`scripts/benchmark.py tables`), so this page cannot drift from what it runs.

## What is compared

Isoline's interpreter is compared with the engine Contour ships today, WAMR's fast interpreter, and its compiled
engine with that interpreter and with Wasmtime, the yardstick for compiled code. Each *runner* is one engine, built
one way, with one set of options:

<!-- benchmark-runners:begin -->
| Runner | Kind | Build | Roles | Ratios over |
|---|---|---|---|---|
| `isoline-interpreter-tailcall` | isoline | clang | blocking | `wamr-contour` |
| `isoline-interpreter-tailcall-gcc` | isoline | gcc | blocking | `wamr-contour` |
| `isoline-interpreter-threaded` | isoline | clang | published | `wamr-contour` |
| `isoline-interpreter-threaded-gcc` | isoline | gcc | published | `wamr-contour` |
| `isoline-interpreter-threaded-gcc14` | isoline | gcc14 | blocking | `wamr-contour` |
| `isoline-interpreter-switch` | isoline | clang | published | `wamr-contour` |
| `isoline-interpreter-switch-gcc` | isoline | gcc | published | `wamr-contour` |
| `isoline-interpreter-switch-msvc` | isoline | msvc | blocking | `wamr-contour-msvc` |
| `isoline-reference` | isoline | clang | information | `wamr-contour` |
| `isoline-interpreter-debug` | isoline | clang | information | `wamr-contour` |
| `isoline-compiled` | isoline | clang | engine | `wamr-contour` |
| `isoline-compiled-guard-parity` | isoline | clang | engine | `wamr-contour` |
| `isoline-compiled-guard-capped` | isoline | clang | engine | `wamr-contour` |
| `wamr-contour` | wamr | clang | baseline | `wamr-contour` |
| `wamr-contour-msvc` | wamr | msvc | baseline | `wamr-contour` |
| `wamr-classic` | wamr | clang | information | `wamr-contour` |
| `wamr-default` | wamr | clang | information | `wamr-contour` |
| `wamr-gc` | wamr | clang | baseline | `wamr-contour` |
| `wasmtime` | wasmtime | pinned | baseline | `wamr-contour` |
| `wasmtime-p5b` | wasmtime | pinned | baseline | `wamr-contour` |
| `wasmtime-guard-parity` | wasmtime | pinned | baseline | `wamr-contour` |
| `wasmtime-guard-capped` | wasmtime | pinned | baseline | `wamr-contour` |
| `wasmtime-gc` | wasmtime | pinned | baseline | `wamr-contour` |
| `wasmtime-gc-null` | wasmtime | pinned | information | `wamr-contour` |
<!-- benchmark-runners:end -->

A *blocking* runner is the dispatch a build ships, held to the bar below; a *baseline* is a denominator; a
*published* or *information* runner is reported and holds nothing; an *engine* runner is held to its engine bars.

## Equal safety

A comparison holds only between engines that pay for the same guarantees. The compiled engine runs in Production
mode, with its Spectre guard on and its interruption checks at every loop back-edge and call; so the `wasmtime`
runner runs with epoch interruption armed and Cranelift's own bounds checks and Spectre masking, without guard
pages. The guard-page runners compare like with like on each published memory layout, against Wasmtime on the same
layout. Each runner's arguments, and the reason for each, are rows of `RUNNERS` in `scripts/benchmark.py`.

## The bars

Each blocking runner must be faster than its baseline on every shootout guest: a guest counts only where its ratio
*plus* its A/A spread (below) is under the limit. The compiled engine is held to its engine bars:

<!-- benchmark-bars:begin -->
| Bar | Row | Over | Rule | Limit | Role | Machines |
|---|---|---|---|---:|---|---|
| Floor | `isoline-compiled` | `isoline-interpreter-tailcall` | geomean | 1.00 | blocking | every |
| Wasmtime bar | `isoline-compiled` | `wasmtime` | cells | 1.00 | blocking | every |
| Guard parity over explicit | `isoline-compiled-guard-parity` | `isoline-compiled` | geomean | 1.00 | blocking | x86_64, AMD64, aarch64, arm64 |
| Guard capped over explicit | `isoline-compiled-guard-capped` | `isoline-compiled` | geomean | 1.00 | blocking | x86_64, AMD64, aarch64, arm64 |
| Wasmtime guard-parity bar | `isoline-compiled-guard-parity` | `wasmtime-guard-parity` | cells | 1.00 | published | every |
| Wasmtime guard-capped bar | `isoline-compiled-guard-capped` | `wasmtime-guard-capped` | cells | 1.00 | published | every |
<!-- benchmark-bars:end -->

A *cells* bar holds every shootout guest to the limit; a *geomean* bar holds their geometric mean. Contour's own
gate, its rendering time and its warm start against Wasmtime's, is measured in Contour, not by this harness.

## The method

Every runner's whole process is timed with its own monotonic clock, at `N` iterations and at none, in rounds of
pairs, pinned to one core. Each round times every runner in turn, so that a change in the machine falls on all of
them alike. A guest's time is the median, over the pairs, of the difference over `N`: the time per iteration, whatever
each runner's `N`. Before the pairs, every runner runs the guest briefly, and their checksums must agree.

Every series is timed twice, *A* and *B*. Their spread says how much of a difference is noise: a run whose spread is
too large was not quiet, and is repeated. Where the time of a run would be noise, the harness counts instructions
under valgrind instead.

## Where numbers come from

- **A reference machine.** The published numbers are measured on one stated machine, quiet and pinned, and each
  report says which, with the commit every runner's binary was built from.
- **Never a hosted CI runner.** Shared machines are too noisy to measure on; CI builds and tests the harness, and
  never publishes a number from it.
- **Written, not typed.** `scripts/benchmark.py report` writes a run's results between the report's markers; a
  number outside them, on this site or anywhere else, is not one Isoline publishes.

## Repeat a measurement

The [performance report](../reference/performance.md#the-method) gives each command, with the options its numbers
were taken with: `scripts/benchmark.py build` builds the runners' trees, `run` times them, `report` writes the
report, and `gate` exits non-zero where a blocking bar is missed.
