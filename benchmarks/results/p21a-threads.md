# P21a threads benchmarks (2026-12-06)

The tables for `docs/performance.md`'s `## Threads` section. Branch `p21/task14a` at 43c507583, `out/clang-release`
(Clang 22.1.8, Release), AMD Ryzen 9 9950X3D. Columns: Isoline's fast interpreter (`isoline-threads-runner`,
Production mode, real threads), WAMR's fast interpreter at `wamr.commit` with Contour's options plus
`WAMR_BUILD_SHARED_MEMORY=1` (`isoline-threads-wamr`, the `wamr-threads` variant), Wasmtime 50.0.3 through its
C API (`wasmtime-threads-runner`). Every column agreed on every row's checksum and final memory digest.

## Single-agent rows: instructions (blocking)

`python3 -I scripts/benchmark.py threads --core 6`, plus the other two dispatches by `isoline-threads-runner`'s
participant argument, each under callgrind on the reserved core 6. Each count is the whole process: a kernel of
10 million iterations (one 64 KiB copy for the two copy rows) and a start of 3.42 M instructions for Isoline,
3.28 M for WAMR, measured on an empty agent. Instruction counts are deterministic, so there is no A/A spread.

| Row | tail-call | threaded | switch | WAMR | tail-call / WAMR | threaded / WAMR | switch / WAMR | Wasmtime |
|---|---|---|---|---|---|---|---|---|
| `atomic-counter` | 2,583,315,061 | 2,463,327,717 | 2,623,291,760 | 3,423,430,207 | 0.755 | 0.720 | 0.766 | 85,629,835 |
| `atomic-cas-loop` | 5,173,334,326 | 4,933,346,894 | 5,223,310,892 | 6,983,438,385 | 0.741 | 0.706 | 0.748 | 195,976,225 |
| `atomic-load-acquire-loop` | 2,833,321,532 | 2,713,334,186 | 2,933,298,237 | 3,733,433,619 | 0.759 | 0.727 | 0.786 | 185,749,709 |
| `shared-array-sum` | 1,483,796,092 | 1,452,262,513 | 1,620,167,811 | 2,639,300,785 | 0.562 | 0.550 | 0.614 | 163,915,159 |
| `shared-memory-copy` | 76,939,734 | 77,212,412 | 77,696,585 | 669,408,044 | 0.115 | 0.115 | 0.116 | 662,456,382 |
| `shared-memory-copy-backward` | 102,343,263 | 102,615,941 | 103,100,102 | 107,244,531 | 0.954 | 0.957 | 0.961 | 100,298,515 |
| `unshared-atomics` | 2,693,378,050 | 2,573,390,722 | 2,733,354,765 | 1,723,429,298 | **1.563** | **1.493** | **1.586** | 85,600,579 |

**Verdict:** met on six of the seven rows on every dispatch; **missed on `unshared-atomics`** on every dispatch.
WAMR's shared atomics take a lock (342 instructions an iteration on `atomic-counter`), its unshared ones do not
(172); Isoline's take the same out-of-line path either way (258 shared, 269 unshared). Where Isoline's go
(callgrind, tail-call, `unshared-atomics`, of 269 an iteration): `interpreter::atomicAccess` 98,
`runtime::checkAtomicAddress` 41, the handler of operation 381 33, of operation 130 24, `runtime::atomicMemoryOf`
21, `runtime::executeAtomicAccess` 18, `plainKernel<14>` 6. So the generic atomic path costs about 190 of them:
an RMW on an unshared memory is not a specialised handler the way a plain store is, and D3's plain lowering
saves only its last 6 instructions. Not tuned here (Task 14 Step 1's rule).

## Multi-agent rows: wall clock

PENDING: measured once the 1-minute load average is below 12.

## No regression without threads

`python3 -I scripts/benchmark.py instructions --compare --runners isoline-interpreter-tailcall
--tree clang=out/clang-release`: no kernel is worse than `benchmarks/baseline-instructions.json` by P4's 1 %
tolerance. 20 kernels moved, every one of them down (from -1.0 % to -12.1 %: `shootout-ackermann` -12.1 %,
`shootout-fib2` -11.7 %, `micro-call` -11.3 %, `host-to-guest-call` 1,559 -> 1,486). Which part of the drop is master's
since the baseline was taken and which is P21's is not separated here; the row's claim is only that nothing
went up.

## `Wait.interruptLatencyP99`

PENDING: measured once the 1-minute load average is below 12.
