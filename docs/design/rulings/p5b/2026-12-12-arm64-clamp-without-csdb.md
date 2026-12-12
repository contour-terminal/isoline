# arm64's Spectre clamp is the `csel` alone; `csdb` after it is opt-in

*Ruled 2026-12-12 on #81; applied by the pull request of branch `perf/arm64-p5b-a`.*

**Ruling:** under `SpectreGuard::Enabled`, arm64's clamp of a checked memory access, a guard-page index, a
table element, a dispatch row and a `br_table` index is the `csel` alone by default; a `csdb` follows each
`csel` only under the new `SpeculationBarrier::AfterClamp` (`CompileConfig::speculationBarrier`,
`EngineConfig::speculationBarrier`, default `None`), which is part of the engine identity and so of the cache
key. x86-64 ignores the policy — **why:** on Apple's cores a `csdb` is a barrier of tens of cycles that every
checked access in a loop pays: on an M1 Max, Isoline's compiled code ran the P5b-a cells 4.5 to 15.8 times
slower than Wasmtime and slower than its own interpreter, and the `csdb` alone accounts for that gap.
Cranelift at the pinned Wasmtime emits the `csel` without `csdb` (`use_csdb` defaults to false), and Isoline's
x86-64 clamp is a `cmov` with no `lfence` after it — **cost if wrong:** where a core speculates a `csel`'s
flags (value-predicts the condition), a misspeculated access could read through an unclamped address; the
clamp then protects no more than Cranelift's does there. An embedder that needs Arm's strict sequence sets
`SpeculationBarrier::AfterClamp` and pays the barrier; the default would have to flip if such a core turns
out to be common among the hosts Isoline targets.

## Measurements

The diagnosis and the timings, per iteration, on an M1 Max (macOS, Release, `isoline-benchmark --engine
compiled`, explicit bounds checks; the median of three; indicative):

| Cell | With `csdb` | Without | Wasmtime 50.0.3 (explicit bounds) |
|---|---|---|---|
| tailcall-threaded-interpreter | 4.67 ms | 1.12 ms | 0.786 ms |
| callref-dispatch | 2.64 ms | 0.957 ms | 0.592 ms |
| wide-bignum-mul | 26.6 µs | 1.84 µs | 1.68 µs |
| tailcall-mutual | 453 µs | 452 µs | 410 µs |
| shootout-matrix | 23.2 µs | 0.887 µs | |
| shootout-sieve | 314 µs | 24.2 µs | |
| shootout-heapsort | 6.61 ms | 1.03 ms | |
| micro-memory | 1.97 ms | 0.189 ms | |

A loop of one checked i64 load per iteration took 11.2 µs per 1024 iterations with the `csdb` and 0.91 µs
without. The sampled hot spots were the accesses right after each `csdb`; the wide arithmetic (`mul` and
`umulh`, `adds` and `adc`) and the tail-call sequences were not the cost.

## What it changes

- `compiler/SpeculationBarrier.hpp` holds the policy; `compiler/arm64/LoweringMemory.cpp`'s `clamped()` and
  `checkMemoryIndex32()`, and `LoweringFrame.cpp`'s `switchTable()`, emit `csdb` only under `AfterClamp`.
- The identity encoding gains field 23, `speculationBarrier`; the interpreters' identities keep `None`.
- The arm64 cross-host goldens are regenerated: every module with a checked access changes its code.
- `docs/compiler.md`'s *arm64: bounds checks and the Spectre guard* replaces P6's note that kept `csdb`.
