# Performance

How fast Isoline's interpreter runs WebAssembly against the engine Contour ships today, WAMR's fast
interpreter, how fast its compiled engine runs it against the fast interpreter and Wasmtime, and how that is
measured. The numbers between the markers below are written by
`scripts/benchmark.py report` from a `benchmark.json` that `scripts/benchmark.py run` measured; nothing
else edits them.

## The bar

On the reference machine (the owner's Linux x86-64 desktop), each **blocking row**, the dispatch a build ships,
is strictly below 1.00 against `wamr-contour` on **each** of the 19 shootout guests, and in its host→guest round
trip: a cell counts only where its ratio plus its A/A spread is below 1.00, measured on a quiet machine. The
blocking rows (the owner's ruling, Task 19b): `isoline-interpreter-tailcall` (Clang), `-tailcall-gcc` (GCC 15
and later, measured with GCC 16) and `-threaded-gcc14` (GCC 14 and earlier, which has no guaranteed tail call;
built in a container with a static C++ runtime and run on the host), and, measured under Wine, MSVC's Switch.
The other dispatch rows (switch under Clang and GCC, threaded under Clang and GCC 16) no build makes its best
(`bestDispatch()`): they are tested as every dispatch is, and published only. Each row also reports its geomean
and its worst cell. A row with ratios over fewer than all 19 guests (`BAR_MINIMUM_SHOOTOUT_GUESTS`) gets no
verdict, only the reason. Every tree a run takes binaries from carries the commit it was built from
(`benchmark.py build`'s stamp), which `run` checks against the checkout and records. The micro-kernels are
reported apart, and the SIMD micro-kernel has no WAMR column.

The compiled engine (`isoline-compiled`, from P5) is held to two **engine bars**, both blocking, a table of their
own (`ENGINE_BARS`, each decided by a rule of `BAR_RULES`):

| bar | over | rule |
|---|---|---|
| floor | `isoline-interpreter-tailcall` | the geomean over the 19 shootout guests at or below 1.00, every cell valid |
| Wasmtime bar | `wasmtime` | P4's rule: each shootout guest's ratio plus its A/A spread below 1.00 |

Guard pages (`isoline-compiled-guard-parity` and `-capped`, from P7) are held to four more, the same table's rows:

| bar | row | over | rule | role |
|---|---|---|---|---|
| guard parity over explicit | `isoline-compiled-guard-parity` | `isoline-compiled` | the shootout geomean at or below 1.00 | blocking |
| guard capped over explicit | `isoline-compiled-guard-capped` | `isoline-compiled` | the shootout geomean at or below 1.00 | blocking |
| Wasmtime guard-parity bar | `isoline-compiled-guard-parity` | `wasmtime-guard-parity` | P4's rule | published |
| Wasmtime guard-capped bar | `isoline-compiled-guard-capped` | `wasmtime-guard-capped` | P4's rule | published, a miss recorded with its follow-up: P9 makes it Contour's gate |

The Wasmtime bar blocks the merge as the WAMR bar did (the owner's ruling, Task 19: match or beat each phase's
reference before merging), where the plan had it published with a follow-up on a miss. A run's bar is met where
every blocking row and every blocking engine bar it ran is; `combine` requires every one of both. The compiled
engine compiles no SIMD before P5b, so it has no SIMD cell.

## The guests

`benchmarks/guests/` holds 28 guests, each exporting `run(i32 iterations) -> i64 checksum` and importing
nothing: the 19 Sightglass `shootout-*` kernels, 6 micro-kernels (`loop`, `call`, `call_indirect`, `memory`,
`float`, `simd`) and 3 JavaScript guests (`js-*`). The kernels' sources are in `benchmarks/sources/`
(`PROVENANCE.md` there has each one's licence chain), rebuilt freestanding against
`benchmarks/shim/benchmark.h`: a bump allocator over a static arena, the `mem*` and `str*` functions, no
output, and a defined checksum. The JavaScript guests are not: they are QuickJS-ng with one benchmark each,
built by `tests/guests/quickjs/build-guest.sh` from pinned third-party code, with dlmalloc, libm and `snprintf`
from wasi-sdk's `libc.a` (`PROVENANCE.md` lists them; [below](#javascript-guests)). `run()` repeats its kernel
`iterations` times; `run(0)` does its setup alone. `benchmarks/build-guests.sh` builds them all with the pinned
wasi-sdk and a pinned feature list (the MVP, mutable globals, sign extension, saturating conversions and bulk
memory; SIMD for the SIMD guest alone; reference types for the JavaScript guests, whose `libc.a` members encode
`call_indirect`'s table index in that form), validates each with wasm-tools and pins its SHA-256 in
`benchmarks/guests.lock`, which `benchmark.py` and the `isoline_benchmark_test` suite check. That suite also
runs every guest on every engine of the build and compares the checksums, and loads every non-SIMD guest under
the features of Contour's WAMR build.

## The runners

A table in `scripts/benchmark.py` (`RUNNERS`):

| runner | what it runs |
|---|---|
| `isoline-interpreter-tailcall`, `isoline-interpreter-switch` | `isoline-benchmark`, Clang, the interpreter under each dispatch |
| `isoline-interpreter-switch-gcc` | `isoline-benchmark`, GCC, the Switch dispatch |
| `isoline-reference` | `isoline-benchmark`, Clang, the reference interpreter (information) |
| `isoline-compiled` | `isoline-benchmark --engine compiled`, Clang, the compiled engine in Production mode, Spectre guard on, given the running CPU's features (`HostCpuFeatureProbe`) as an embedder that runs its code where it compiles it names them |
| `isoline-compiled-guard-parity` | `isoline-benchmark --engine compiled --bounds guard-parity`: the same engine on guard pages of the `wasmtime-parity` layout (4 GiB reserved, a 32 MiB guard), every bounds check elided, the process's fault handler turning an out-of-bounds access into its trap |
| `isoline-compiled-guard-capped` | `--bounds guard-capped`: the `capped` layout under a 32 MiB memory cap (Contour's), 32 MiB reserved and a 32 MiB guard: the index checked, the offset left to the guard |
| `wamr-contour` | `isoline-benchmark-wamr`: WAMR 2.4.5 at 25bd7eb with Contour's two patches, built with exactly Contour's options |
| `wamr-classic` | `isoline-benchmark-wamr`: Contour's WAMR with its classic interpreter instead of the fast one (information) |
| `wamr-default` | `isoline-benchmark-wamr`: the same WAMR, unpatched, with WAMR's default options (information) |
| `wasmtime` | the pinned Wasmtime's `wasmtime run -W timeout=86400s -O memory-reservation=0 -O memory-guard-size=0 --invoke`, the engine bar's baseline |
| `wasmtime-guard-parity` | the same, in its default signals-based mode with its own default layout on 64-bit hosts, named (`-O memory-reservation=4294967296 -O memory-guard-size=33554432`) |
| `wasmtime-guard-capped` | the same with the capped layout: `-O memory-reservation=33554432 -O memory-guard-size=33554432 -O memory-reservation-for-growth=0` |

`wamr-contour` is what Contour ships: the fast interpreter alone, with the thread manager on, so that it
checks for termination as Isoline polls its interrupt; no hardware bounds checks; bulk memory, reference
types and extended constant expressions on; SIMD, tail calls, memory64, multi-memory, GC and exception
handling off (`benchmarks/wamr/ContourOptions.cmake`). Its patches are copied from Contour with their SHA-256
and the Contour commit they came from (`benchmarks/wamr/patches.lock`), and are refused if they differ. WAMR
has no Spectre mitigation of its bounds checks; Isoline's explicit bounds checks select a zero address when
out of bounds, which every Isoline number below pays for.

Wasmtime runs like for like with the compiled engine's Production mode, whose loops and calls poll for an
interrupt: with epoch interruption, armed by a timeout no guest reaches (its fuel would be Deterministic mode's
counterpart), and with its default Spectre mitigations. It also runs like for like with the compiled engine's
explicit bounds checks and their Spectre mitigation, since P5 has no guard mode: with no virtual reservation
and no guard pages (`-O memory-reservation=0 -O memory-guard-size=0`), Cranelift checks every access
explicitly and masks the checked address, as the compiled engine clamps it. Signal-based traps stay on, because
Wasmtime refuses its heap Spectre masking without them. Wasmtime 50.0.3's code in this mode (`wasmtime
compile` of `shootout-ratelimit`, read with `objdump -d`) has this shape for every access: `lea ptr, [base +
index + offset]; cmp index, bound; cmova ptr, zero`, then the access itself. Out of bounds, the masked address is
null, and the access traps through the null page's fault. It has no trap branch, where the compiled engine
branches to an out-of-line trap and then clamps. With signals-based traps off, Cranelift emits no masking and
branches to a trap stub at every check: 136 of them in `shootout-seqhash`, whose count is 42 % lower with them on.
Wasmtime's defaults (4 GiB reservations and guard pages) measure the platform's
guard mode, not the compiler; that comparison is the guard rows' (`wasmtime-guard-parity`, `-capped`). Its compiled code is not cached between processes
(`-C cache=n`), so `t(0)` includes its compilation as the compiled engine's does.

Every C and C++ build of the runners takes one flag table (`FLAG_TABLE`): the release optimization flags
(`-O2 -DNDEBUG`, LTO off, no `-march=native`) and Contour's production hardening of a Linux build (`-fPIE
-pie`, `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3`, `-fstack-protector-strong`, `-fstack-clash-protection`,
`-fcf-protection` on x86-64, `-Wl,-z,relro -Wl,-z,now`). `scripts/benchmark.py build` configures
`out/benchmark-clang` and `out/benchmark-gcc` with it (and builds WAMR at its `--jobs`), and
`benchmark.json` records it with every compiler's version.

## The method

`benchmark.py run` times each runner's whole process with its own monotonic clock, at `n = N` and `n = 0`,
in 10 rounds of pairs, pinned to one core (`taskset`). Each round times every runner's pair in turn, so that
a change in the machine between rounds falls on every runner alike, and alternates which of `N` and `0`
goes first. Each runner has its own `N`, calibrated so that its `t(N) - t(0)` takes about a second. A
kernel's time is the median of the paired differences over `N`: the median time per iteration, which every
table and every ratio uses, so that numbers compare across runs, runners and subsets of runners whatever
their `N`. Before the pairs, every runner runs the guest at 3 iterations, and their checksums must agree.
Wasmtime is timed with epoch interruption on (`-W timeout=86400s`, a deadline no guest reaches), like for like
with the compiled engine's Production mode, whose loop back edges and calls poll for an interrupt: each engine
pays for its interruption checks.

`--write-pinned-n FILE` writes the `N` of every guest and runner, and `--pinned-n FILE` runs with those `N`
instead of calibrating, refusing a guest or runner the file has none for. When the baseline is taken, its
`N` are committed as `benchmarks/pinned-iterations.json`, so that a later run measures the same work.

`t(0)` is the cold-start row: process start, load, lowering or compilation, and instantiation, which Contour
pays at every extension start. Every series is timed twice (A/A); a spread of 2 % or more between a runner's two medians
means the machine was not quiet, and the run is repeated (exit status 3).

`benchmark.py calls` measures the host→guest call round trip: `run(0)` of `micro-loop` called 100'000 times
in one process, by the runner's own clock.

`benchmark.py faults` times the first fault of a process, a cold row: `isoline-benchmark --measure first-fault`
loads a one-page module whose run() loads 8 bytes at its argument plus a page (the index in bounds, the offset
past the end), calls it once, and reports the call's time from its entry to its out-of-bounds trap returned.
Under guard pages the access faults in the guard and the process's fault handler turns it into the trap, the
handler's first run in the process; under explicit checks (`isoline-compiled`, its denominator) the check traps
without a fault. 30 interleaved rounds by default, a process per runner each; the median and the slowest.

`benchmark.py instructions --update|--compare` counts the instructions of `isoline-benchmark`, of
`wamr-contour` and `wamr-classic`, and of Wasmtime on every guest under callgrind (not `wamr-default`, whose
hardware bounds checks catch SIGSEGV, which valgrind does not pass on), at 1 iteration less at 0 (so the count
is the kernel's, without the start, load and lowering or compilation). Wasmtime is counted with its compiler on
the calling thread (`-C parallel-compilation=n`: a pool's idle threads spin), its JIT code checked as written
(`--smc-check=all-non-file`), and at as many iterations as make a kernel of 20 million instructions by the
smallest count the baseline holds of the guest (at most 5'000), so that its start, which varies by thousands of
instructions between processes, is lost in the kernel; it calls `run()` once, so it has no call row. Counts are
kept in `benchmarks/baseline-instructions.json` and compared before a merge, with a tolerance of 1 % per
kernel: counters, not hosted CI. Its `host-to-guest-call` row is the round trip itself: `run(0)` of
`micro-loop` 1'001 calls less one, per call, so a cost every call pays fails the comparison.
The JavaScript guests are counted by cachegrind instead (`--cache-sim=no`, the same instruction count
without the call graph): callgrind's shadow call stack grew by ~700 MB/s running QuickJS's interpreter loop on
the tail-call dispatch, 5.7 GB in 7 s. `isoline-benchmark-simd-lanes` counts the reference interpreter's SIMD lane kernels alone
(`--toggle-collect='*applySimd*'`).

Where a count or a time points at the compiled engine's code, `perf` attributes it to the guest's functions
through the engine's perf map or jitdump: [inspecting-generated-code.md](inspecting-generated-code.md) says how,
and how to dump the code itself.

## The numbers

### The bar (2026-11-29): met in all 80 cells

The P4 bar, every shipped dispatch row strictly below `wamr-contour` (the MSVC row below `wamr-contour-msvc`) on
each of the 19 shootout guests and in the host→guest round trip, its ratio plus its A/A spread, was measured at
`101d5dc1` in a quiet window, 2026-11-29 13:50-14:07, with nothing else running on the machine. Four lanes ran at
once, each a shipped row and its baseline pinned to one physical core of its own (cores 6, 8, 10 and 12, their SMT
siblings idle; the harness on cores 0-3 and 16-19): `benchmark.py run --core C --runs 12 --target-seconds 1.0`
over the 19 shootout guests (12 interleaved pairs per runner and guest, and 12 more for the A/A spread), then
`benchmark.py calls --rounds 15` (10^6 calls a process, 2·10^5 for the MSVC row under Wine 11.20 Staging, both of
its runners built by msvc-wine's `cl.exe`), then `benchmark.py combine`, which printed the table below. The lanes'
raw runs are `benchmarks/results/2026-11-29/` (`provenance.txt` the head, the load and Wine's version):

```sh
python3 -I scripts/benchmark.py combine benchmarks/results/2026-11-29/isoline-interpreter-tailcall.json \
    benchmarks/results/2026-11-29/isoline-interpreter-tailcall-gcc.json \
    benchmarks/results/2026-11-29/isoline-interpreter-threaded-gcc14.json \
    benchmarks/results/2026-11-29/isoline-interpreter-switch-msvc.json --json out/combined.json
```

| guest | isoline-interpreter-switch-msvc | isoline-interpreter-tailcall | isoline-interpreter-tailcall-gcc | isoline-interpreter-threaded-gcc14 |
|---|---:|---:|---:|---:|
| shootout-ackermann | 0.021 ±0.7 % pass | 0.457 ±0.5 % pass | 0.417 ±1.2 % pass | 0.390 ±0.5 % pass |
| shootout-base64 | 0.042 ±0.3 % pass | 0.577 ±0.2 % pass | 0.608 ±0.4 % pass | 0.608 ±0.2 % pass |
| shootout-ctype | 0.027 ±0.7 % pass | 0.393 ±0.7 % pass | 0.414 ±2.0 % pass | 0.400 ±0.9 % pass |
| shootout-ed25519 | 0.097 ±0.1 % pass | 0.698 ±0.4 % pass | 0.704 ±1.3 % pass | 0.731 ±2.4 % pass |
| shootout-fib2 | 0.031 ±0.2 % pass | 0.565 ±0.8 % pass | 0.573 ±0.2 % pass | 0.519 ±0.0 % pass |
| shootout-gimli | 0.065 ±0.2 % pass | 0.618 ±0.3 % pass | 0.604 ±0.4 % pass | 0.607 ±0.6 % pass |
| shootout-heapsort | 0.019 ±0.3 % pass | 0.433 ±0.3 % pass | 0.430 ±0.2 % pass | 0.426 ±0.9 % pass |
| shootout-keccak | 0.730 ±0.6 % pass | 0.731 ±0.6 % pass | 0.736 ±1.8 % pass | 0.732 ±1.0 % pass |
| shootout-matrix | 0.087 ±1.8 % pass | 0.630 ±0.1 % pass | 0.596 ±0.5 % pass | 0.549 ±7.3 % pass |
| shootout-memmove | 0.133 ±1.1 % pass | 0.923 ±0.2 % pass | 0.946 ±3.1 % pass | 0.939 ±0.3 % pass |
| shootout-minicsv | 0.019 ±0.9 % pass | 0.472 ±0.6 % pass | 0.476 ±0.4 % pass | 0.458 ±0.3 % pass |
| shootout-nestedloop | 0.018 ±3.1 % pass | 0.437 ±0.1 % pass | 0.417 ±1.1 % pass | 0.394 ±0.3 % pass |
| shootout-random | 0.037 ±1.8 % pass | 0.943 ±0.0 % pass | 0.894 ±2.5 % pass | 0.860 ±0.5 % pass |
| shootout-ratelimit | 0.095 ±0.6 % pass | 0.578 ±0.5 % pass | 0.540 ±0.6 % pass | 0.617 ±0.3 % pass |
| shootout-seqhash | 0.209 ±1.3 % pass | 0.525 ±0.2 % pass | 0.531 ±0.3 % pass | 0.525 ±0.1 % pass |
| shootout-sieve | 0.015 ±2.8 % pass | 0.369 ±0.0 % pass | 0.332 ±0.6 % pass | 0.297 ±0.4 % pass |
| shootout-switch | 0.013 ±0.5 % pass | 0.581 ±0.6 % pass | 0.592 ±2.5 % pass | 0.568 ±0.6 % pass |
| shootout-xblabla20 | 0.235 ±0.3 % pass | 0.573 ±0.1 % pass | 0.583 ±0.9 % pass | 0.576 ±0.9 % pass |
| shootout-xchacha20 | 0.135 ±4.8 % pass | 0.460 ±0.1 % pass | 0.481 ±0.3 % pass | 0.465 ±1.1 % pass |
| round trip | 0.043 ±0.4 % pass | 0.897 ±0.6 % pass | 0.902 ±0.1 % pass | 0.900 ±0.7 % pass |
| geomean | 0.055 | 0.558 | 0.553 | 0.539 |

Bar: met.

The worst cell is memmove under GCC 16, 0.946 ±3.1 %. The round trip is 59.0 ns against WAMR's 65.7 ns under Clang
(58.2 against 64.6 under GCC 16, 58.2 against 64.7 under GCC 14; 112 ns against 2'611 under MSVC and Wine) and, in
instructions, 1'491 against 1'962 (0.760; GCC 16 0.782, GCC 14 0.781, MSVC 0.260 over WAMR's MSVC build,
`benchmarks/baseline-instructions.json`). WAMR's fast interpreter under MSVC falls back to a switch, which the
MSVC row's small ratios show; its keccak cell, the one MSVC cell near the others, is 0.730.

### Guard pages (2026-12-02): guard-capped misses its blocking bar; no verdict on the rest yet

Measured at P7's head `4d00882c` plus the harness commit, 2026-12-02 12:14-13:16, on a loaded machine (other
work running, load average 45-58): `benchmark.py run --guests shootout --core 6 --runs 12 --target-seconds 1.0`
over `isoline-compiled`, both guard rows, `wasmtime`, both `wasmtime-guard-*` rows, `isoline-interpreter-tailcall`
and `wamr-contour`, the harness on cores 0-3; then `calls --rounds 15 --invocations 1000000` and `faults
--rounds 30`, both on core 6. The raw runs are `benchmarks/results/2026-12-02/` (`provenance.txt` the head and the
load). **Every runner's A/A spread is 7.8-12.2 %, past the 2 % limit: the timed bars get no verdict from this
run, which is to be repeated in a quiet window.** The instruction counts (callgrind, deterministic whatever the
load, `benchmarks/baseline-instructions.json`) and the timings agree on the one finding that stands anyway:

| bar | rule | instructions (geomean, worst) | time (geomean, worst, under load) |
|---|---|---|---|
| guard parity over explicit | blocking, geomean ≤ 1.00 | 0.964, nestedloop 1.311 | 0.954, nestedloop 1.621 |
| guard capped over explicit | blocking, geomean ≤ 1.00 | **1.173**, nestedloop 2.024 | **1.123**, nestedloop 2.561 |
| Wasmtime guard-parity bar | published, P4's rule | 1.034, nestedloop 1.529 | 1.030, 12 of 19 cells missed |
| Wasmtime guard-capped bar | published, P4's rule | 1.055, nestedloop 1.937 | 1.016, 10 of 19 cells missed; follow-up: P9 makes it Contour's gate |

The capped layout (the index checked, the offset left to the guard) runs more instructions than explicit checks
on 15 of 19 guests: nestedloop 2.02×, seqhash 1.36×, switch 1.29×, matrix 1.26×, heapsort 1.26×. Its bar is
missed by the counts alone, which no quiet machine changes: the strategy selection and bounds-check elimination
under `IndexOnly` are to be tuned and the row measured again (Task 19's rule: a missed floor is tuned, never
loosened). Guard parity elides every check and meets its bar, but for nestedloop, where it too runs 1.31× the
instructions of explicit checks.

The P5 bars at this head: the floor holds (compiled over the tail-call interpreter, geomean 0.174). The
Wasmtime bar's timed cells are missed under this load (fib2 1.043 + 1.7 %), where P5 measured fib2 at 0.979;
by instructions the compiled engine is where P5 left it, geomean 1.002 over P5's counts, the most ackermann
+2.1 %: wasm-to-wasm calls are one instruction longer (`endbr64` at every function entry, Task 6). The P4 bar's
tail-call row is met in every cell (geomean 0.556, worst memmove 0.850) and in the round trip (0.941 + 1.6 %).

The host→guest round trip is the explicit-mode cost of P7's trampoline (the shadow-stack save, `endbr64`, the
16-byte call-target padding and the frame description's prologue): 1'139 instructions per call against P5's
1'037, of which master already had 1'086 (+53 for P7); in time 100.4 ns against 99.1 ns for the same harness at
master's `f55d3cea` (+1.3 %). Guard mode's round trip is explicit mode's (99.5 and 99.9 ns).

The first fault, cold (a process's one out-of-bounds access, from the call to its trap returned): 25.1 µs under
guard parity and 24.8 µs under guard capped, the median of 30 processes (the slowest 40.8 and 39.7 µs), against
19.4 µs for the explicit check's trap without a fault (slowest 56.7 µs).

CET marking at the interpreter's dispatch targets (the ruling at Task 6: measured against the P4 bar, opted out
per target if it costs). Every benchmark build already takes `-fcf-protection` from the flag table, which is
what `ISOLINE_CET_MARKING` adds to an installed package, so the P4 bar above was met with `endbr64` at every
dispatch target, and it is met again at this head (the tail-call row's geomean 0.556 over `wamr-contour`). An
unmarked build (`-fcf-protection=none`, `ISOLINE_CET_MARKING=OFF`, 6 `endbr64` left of 7'054, all the C
runtime's) runs 6.6 % fewer instructions on the tail-call dispatch (geomean over the shootout guests, keccak
9.8 %, memmove 0.5 %), but no measurable time: its geomean over the same WAMR is 0.559 against the marked
build's 0.556, the ratio of the two 0.995, within the run's A/A spread. The dispatch targets keep their marking.

The interrupt latency (spec §7, P7 Task 17's carried gate): `Latency.interruptToReturnP99` in a `clang-release`
build pinned to core 6, every engine row including `compiled-guard`: its p99 interrupt-to-return over 200
trials is 12.8 µs (p50 4.1 µs, max 15.4 µs), the bound 10 ms; every row's p99 is at most 14.4 µs.

### The compiled engine (2026-12-01): the Wasmtime bar met in all 19 cells

The block below is the P5 bar run, generated from the committed raw run
`benchmarks/results/2026-12-01/isoline-compiled.json` (`provenance.txt` the head and the load). It was measured
at `afa6ffe3`, 2026-12-01 06:47-07:10, with every other build on the machine stopped (load average 1.3):
`benchmark.py run --runners isoline-compiled,isoline-interpreter-tailcall,wasmtime --core 6 --runs 12
--target-seconds 1.0` over the 19 shootout guests (core 6 timed, its SMT sibling 22 idle, the harness on cores 0-3),
then `benchmark.py calls --rounds 15`, then `benchmark.py report`. Nothing in the block is edited by hand. Every
cell of the Wasmtime bar, its ratio plus its A/A spread, is below 1.00; the closest are base64 (0.989 + 0.002),
memmove (0.984 + 0.003) and fib2 (0.979 + 0.002), the geomean 0.869. The floor's geomean over the interpreter is
0.167. Every runner's A/A spread is below 2 % (compiled 0.89 %, the interpreter 1.38 %, Wasmtime 1.65 %).

### Run notes (2026-11-28, superseded by the bar above)

The 2026-11-28 interpreter run is generated from the committed raw runs, `benchmarks/results/2026-11-28/`: the
full run (`run.json`, with the host→guest call rows of `benchmark.py calls`), and the guests measured
again (`rerun-1.json`, `rerun-2.json`). Nothing in its block was edited by hand:

```sh
python3 -I scripts/benchmark.py merge benchmarks/results/2026-11-28/run.json \
    benchmarks/results/2026-11-28/rerun-1.json benchmarks/results/2026-11-28/rerun-2.json \
    --json out/benchmark.json
python3 -I scripts/benchmark.py report --json out/benchmark.json
```

`merge` keeps, per guest, the measurement whose worst A/A spread is smaller, records which input each
guest's numbers come from (`merged`), and computes the A/A verdicts and the bar again. `report` reads the
instruction counts from `benchmarks/baseline-instructions.json`. Judged by today's `benchmark.py`, which holds every blocking cell
and the round trip below 1.00, that run's bar reads "missed": the run predates Task 19b's tuning, and its
geomean bar (0.7933) is the one the owner's ruling replaced.

- **Background load.** The runner was pinned to core 2. From 10:00 another lane's builds (P6, arm64)
  shared the machine (load average 9–17 on 32 threads); before that it was 2–4. Nine guests whose A/A
  spread was 2 % or more were measured again with the pinned `N`; six stay just over the tolerance
  (2.3–2.8 %: micro-call, micro-call_indirect, micro-loop, shootout-ed25519, shootout-minicsv,
  shootout-random), so their A/A rows say "repeat". The bar's margin (0.79 against 1.00) is far wider than
  that spread. The quiet-machine rerun of those guests is Task 19b's step 4.
- **Instruction counts** are callgrind's, independent of the load, of the rebased tree (the wall-clock
  binaries were the same interpreter before the rebase onto master).
- **Calls** are where the interpreter trails WAMR. micro-call takes 2.2× WAMR's time at 1.08× its
  instructions, so there the time goes to the call path's dependent loads and calls, which callgrind does
  not price; micro-call_indirect takes 2.7× at 1.57× its instructions, so it also does more work. The
  host→guest round trip was then 3.1× WAMR's (214 ns against 68 ns) at 2.1× its instructions (4'216 against
  1'962, the `host-to-guest-call` row, which `instructions --compare` holds to 1 %); the call-path work of
  Task 19b took it to 0.897 of WAMR's time at 0.760 of its instructions (1'491), the bar above.
- **IPC.** micro-loop's tail-call dispatch runs at 6.4 instructions per cycle (user-space
  `perf_event_open`, 2'000 iterations less 0, core 2, AMD Ryzen 9 9950X3D): 8.40 M instructions and
  1.31 M cycles per iteration, 3 branch misses; WAMR's fast interpreter runs 11.5 M instructions at 4.3.
  The dispatch's indirect jumps are predicted, and the loop's work fits Zen 5's width.
- **Spectre select.** Every memory-0 load and store masks its offset with `accessMask()`, which Clang
  compiles to a `cmov` and GCC keeps as written, the bound's sign spread (`sar $0x3f`, then `not` and `and`),
  in the handler or in the out-of-line lane access it calls; `scripts/check-spectre-select.py` checks it on
  every optimized ELF build (`interpreter-spectre-select`) under every dispatch the build compiles: each
  tail-call handler, and each threaded label and switch case, found by the label table and the jump table and
  traced to the next dispatch. It fails all 90 handlers with the mask removed, and passes Clang 22, GCC 16 and
  GCC 14 release builds. Its cost, tail-call dispatch, the mask removed for the
  measurement only: instructions +4.4 % (geomean over the shootout guests; micro-memory +11.6 %,
  heapsort +7.3 %, nestedloop +13.1 %), time +1.1 % to +5.6 % (sieve, nestedloop, heapsort,
  micro-memory; `spectre-masked.json` and `spectre-unmasked.json`, 5 pairs). `wamr-contour` has no such
  mitigation, so every ratio below carries it.
- **Code size per dispatch backend** (`size`, text bytes of the dispatch objects in `libisoline_core`):
  Clang 22: switch 254 KB (`SwitchDispatch` 130 KB, `SwitchDispatchCold` 124 KB), tail calls 391 KB
  (control 121 KB, memory 156 KB, SIMD 89 KB, numeric 24 KB, exceptions 1 KB); GCC 16: switch 361 KB, tail
  calls 461 KB. `libisoline_core.a`'s whole text: 3.40 MB (Clang), 4.33 MB (GCC).
- **Where a guest is slower than WAMR, and why** (instructions per iteration, callgrind, Clang release,
  tail-call dispatch, after Task 19b's fix round):
  - *shootout-matrix*: `i32.load` was 55 % of its instructions. A load whose address an `i32.add` computes right
    before it is one operation now (the load's added twin, `LoweringRow::added`), an i32 access's Spectre mask
    is one sign instead of three (`maskedOffset()`), and a body's fixed trap is a value the dispatch records as
    it leaves (`trapFlow()`, `exitWith()`), so no handler saves a register for a trap's call. What remains over
    WAMR is the mask's select and a 64-bit effective address on every load, which WAMR does not compute.
  - *shootout-ed25519*: 64-bit multiplies and their carries, loads and stores; below WAMR under Clang's tail
    calls once the trap calls were gone.
  - *shootout-memmove* (32'753'248 against 29'712'058): 71 % is glibc's `memmove`, the same in both; the rest
    is per `memory.copy`, some 144'000 an iteration: the operation's out-of-line body, two out-of-line
    `Store::memory()` lookups, its Spectre-masked ranges, and the bulk loop's `BulkGranule` poll before every
    4 KiB (`runtime::forEachGranule()`), which makes a copy interruptible and metered and which WAMR does not
    do. Defining `Store::memory()` inline saved 1.9 % here but cost every call 2 % (shootout-ackermann,
    fib2, micro-call), so it stays out of line.

<!-- benchmark:begin -->
Measured 2026-12-01 on x86_64, 12 pairs per runner and guest, by `scripts/benchmark.py run`.

**Bar** (every blocking row below 1.00 on each shootout guest and in the round trip, its ratio plus its A/A spread; every blocking engine bar): met.
**Floor** (blocking) isoline-compiled over isoline-interpreter-tailcall: geomean 0.1670 at or below 1.00 over 19 shootout guests, met.
**Wasmtime bar** (blocking) isoline-compiled over wasmtime: every shootout guest below 1.00, its ratio plus its A/A spread: geomean 0.8687, worst shootout-base64 at 0.9890 (+0.2 % A/A), met.

Each cell is the median time per iteration (the median of t(N) - t(0), over the runner's own N, in parentheses), and its ratio over wamr-contour's.

### Shootout guests

| guest | isoline-compiled | isoline-interpreter-tailcall | wasmtime |
|---|---:|---:|---:|
| shootout-ackermann | 878 µs (N 1141) | 5.05 ms (N 197) | 981 µs (N 1035) |
| shootout-base64 | 7.22 µs (N 138778) | 79.1 µs (N 12164) | 7.3 µs (N 137498) |
| shootout-ctype | 155 µs (N 6460) | 764 µs (N 1230) | 162 µs (N 6184) |
| shootout-ed25519 | 187 µs (N 5315) | 2.11 ms (N 480) | 254 µs (N 3937) |
| shootout-fib2 | 180 µs (N 5562) | 2.12 ms (N 473) | 184 µs (N 5475) |
| shootout-gimli | 81.9 ns (N 12185094) | 799 ns (N 1262147) | 101 ns (N 9946116) |
| shootout-heapsort | 642 µs (N 1559) | 2.28 ms (N 437) | 685 µs (N 1462) |
| shootout-keccak | 393 ns (N 2540802) | 2.5 µs (N 411616) | 596 ns (N 1679557) |
| shootout-matrix | 517 ns (N 1936652) | 2.12 µs (N 471287) | 682 ns (N 1469987) |
| shootout-memmove | 436 µs (N 2292) | 548 µs (N 1809) | 443 µs (N 2252) |
| shootout-minicsv | 234 ns (N 4210809) | 2.85 µs (N 348857) | 283 ns (N 3540882) |
| shootout-nestedloop | 231 µs (N 4319) | 2.51 ms (N 398) | 316 µs (N 3181) |
| shootout-random | 218 µs (N 4592) | 316 µs (N 3160) | 236 µs (N 4241) |
| shootout-ratelimit | 8.88 µs (N 112385) | 84.7 µs (N 11407) | 10 µs (N 99866) |
| shootout-seqhash | 810 µs (N 1211) | 7.64 ms (N 145) | 870 µs (N 1127) |
| shootout-sieve | 10.5 µs (N 95155) | 86.5 µs (N 11023) | 13.1 µs (N 74901) |
| shootout-switch | 31.7 µs (N 31495) | 38.2 µs (N 26168) | 35.8 µs (N 27693) |
| shootout-xblabla20 | 472 ns (N 2120448) | 3.94 µs (N 253352) | 491 ns (N 2033308) |
| shootout-xchacha20 | 895 ns (N 1118378) | 7.71 µs (N 128460) | 935 ns (N 1070160) |

### Micro-kernels

| guest | isoline-compiled | isoline-interpreter-tailcall | wasmtime |
|---|---:|---:|---:|

### Cold start

t(0): process start, load, lowering or compilation, and instantiation, the median over every guest's pairs.

| runner | t(0) |
|---|---:|
| isoline-compiled | 2.3 ms |
| isoline-interpreter-tailcall | 1.6 ms |
| wasmtime | 4.0 ms |

### A/A

| runner | worst spread | verdict |
|---|---:|---|
| isoline-compiled | 0.89 % | ok |
| isoline-interpreter-tailcall | 1.38 % | ok |
| wasmtime | 1.65 % | ok |

### Host → guest call round trip

| runner | per call |
|---|---:|
| isoline-compiled | 91 ns |
| isoline-interpreter-tailcall | 60 ns |

### Instructions

callgrind's (cachegrind for the javascript guests) instruction count of one run() iteration (1 iteration less 0), and its ratio over wamr-contour's: deterministic, whatever the machine's load (`benchmark.py instructions`).

| guest | isoline-compiled | isoline-interpreter-switch | isoline-interpreter-switch-gcc | isoline-interpreter-switch-msvc | isoline-interpreter-tailcall | isoline-interpreter-tailcall-gcc | isoline-interpreter-threaded | isoline-interpreter-threaded-gcc | isoline-interpreter-threaded-gcc14 | isoline-reference | wamr-classic | wamr-contour | wamr-contour-msvc | wasmtime |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| host-to-guest-call | 1'037 (0.53×) | 1'596 (0.81×) | 1'576 (0.80×) | 2'273 (1.16×) | 1'491 (0.76×) | 1'535 (0.78×) | 1'536 (0.78×) | 1'520 (0.77×) | 1'533 (0.78×) | 6'855 (3.49×) | 2'830 (1.44×) | 1'962 | 8'751 (4.46×) | – |
| micro-call | 4'400'042 (0.07×) | 43'000'400 (0.72×) | 40'800'377 (0.68×) | 57'500'487 (0.96×) | 39'900'360 (0.66×) | 39'100'358 (0.65×) | 39'600'392 (0.66×) | 36'500'346 (0.61×) | 37'100'332 (0.62×) | 266'203'475 (4.43×) | 93'799'701 (1.56×) | 60'100'536 | 295'103'299 (4.91×) | 4'600'783 (0.08×) |
| micro-call_indirect | 11'172'786 (0.19×) | 59'476'558 (1.01×) | 55'924'215 (0.95×) | 79'380'193 (1.34×) | 55'128'747 (0.93×) | 53'552'617 (0.90×) | 55'526'469 (0.94×) | 51'124'158 (0.86×) | 51'174'173 (0.86×) | 302'179'647 (5.11×) | 91'368'130 (1.54×) | 59'176'663 | 261'205'480 (4.41×) | 7'423'933 (0.13×) |
| micro-float | 1'000'067 (0.14×) | 11'175'476 (1.61×) | 10'650'453 (1.54×) | 18'301'886 (2.64×) | 8'700'461 (1.26×) | 9'075'457 (1.31×) | 9'150'481 (1.32×) | 8'350'402 (1.21×) | 8'250'365 (1.19×) | 97'880'145 (14.13×) | 14'899'349 (2.15×) | 6'925'579 | 35'478'208 (5.12×) | 824'545 (0.12×) |
| micro-loop | 1'100'042 (0.10×) | 11'200'376 (0.98×) | 10'675'355 (0.93×) | 15'375'485 (1.34×) | 8'550'329 (0.75×) | 8'425'381 (0.73×) | 9'250'368 (0.81×) | 8'075'346 (0.70×) | 8'050'356 (0.70×) | 179'378'470 (15.63×) | 22'648'833 (1.97×) | 11'475'512 | 51'427'842 (4.48×) | 1'175'085 (0.10×) |
| micro-memory | 2'100'039 (0.15×) | 16'200'381 (1.15×) | 15'400'365 (1.09×) | 23'875'529 (1.69×) | 12'175'407 (0.86×) | 13'225'373 (0.94×) | 13'625'346 (0.96×) | 12'100'302 (0.86×) | 12'075'336 (0.85×) | 244'378'595 (17.30×) | 35'948'320 (2.54×) | 14'125'515 | 57'177'831 (4.05×) | 2'401'264 (0.17×) |
| micro-simd | – | 36'607'386 | 42'780'473 | 69'881'646 | 31'932'372 | 38'867'989 | 34'894'827 | 41'155'431 | 41'716'766 | 96'498'928 | – | – | – | 637'584 |
| shootout-ackermann | 16'298'658 (0.06×) | 138'358'777 (0.51×) | 130'735'371 (0.48×) | 175'182'048 (0.64×) | 129'693'817 (0.48×) | 124'141'222 (0.46×) | 127'603'823 (0.47×) | 117'202'517 (0.43×) | 119'629'922 (0.44×) | 1'130'691'694 (4.15×) | 400'365'220 (1.47×) | 272'313'881 | 1'556'499'987 (5.72×) | 18'384'473 (0.07×) |
| shootout-base64 | 197'772 (0.09×) | 2'258'242 (0.98×) | 2'255'157 (0.98×) | 3'206'839 (1.40×) | 1'572'163 (0.69×) | 1'656'909 (0.72×) | 1'855'694 (0.81×) | 1'719'733 (0.75×) | 1'717'088 (0.75×) | 35'744'764 (15.59×) | 6'171'772 (2.69×) | 2'292'678 | 11'350'953 (4.95×) | 222'369 (0.10×) |
| shootout-ctype | 3'650'047 (0.10×) | 30'100'372 (0.82×) | 29'750'342 (0.81×) | 44'350'369 (1.21×) | 21'300'365 (0.58×) | 22'950'334 (0.62×) | 25'050'277 (0.68×) | 22'950'294 (0.62×) | 22'900'329 (0.62×) | 479'752'872 (13.04×) | 98'699'310 (2.68×) | 36'800'511 | 190'302'903 (5.17×) | 3'873'679 (0.11×) |
| shootout-ed25519 | 5'934'110 (0.10×) | 55'933'181 (0.98×) | 53'615'801 (0.94×) | 81'721'019 (1.44×) | 45'239'784 (0.80×) | 48'401'285 (0.85×) | 49'003'977 (0.86×) | 44'648'013 (0.79×) | 45'005'899 (0.79×) | 620'282'587 (10.92×) | 116'554'198 (2.05×) | 56'793'635 | 207'800'543 (3.66×) | 7'382'489 (0.13×) |
| shootout-fib2 | 5'462'766 (0.06×) | 53'394'266 (0.61×) | 51'087'761 (0.58×) | 75'881'218 (0.87×) | 50'131'778 (0.57×) | 49'599'812 (0.57×) | 49'381'495 (0.56×) | 46'282'556 (0.53×) | 46'935'911 (0.54×) | 421'437'981 (4.81×) | 126'810'700 (1.45×) | 87'702'190 | 459'058'606 (5.23×) | 6'235'599 (0.07×) |
| shootout-gimli | 3'344 (0.14×) | 28'603 (1.16×) | 27'438 (1.11×) | 37'180 (1.51×) | 20'974 (0.85×) | 21'146 (0.86×) | 23'667 (0.96×) | 20'739 (0.84×) | 20'716 (0.84×) | 514'192 (20.84×) | 59'504 (2.41×) | 24'668 | 108'526 (4.40×) | 3'582 (0.15×) |
| shootout-heapsort | 5'750'817 (0.06×) | 48'678'433 (0.54×) | 47'231'976 (0.53×) | 77'618'898 (0.87×) | 38'845'636 (0.43×) | 41'272'103 (0.46×) | 41'667'944 (0.47×) | 36'855'249 (0.41×) | 36'732'583 (0.41×) | 887'955'411 (9.92×) | 171'123'528 (1.91×) | 89'555'597 | 545'700'986 (6.09×) | 7'324'516 (0.08×) |
| shootout-keccak | 7'217 (0.13×) | 72'537 (1.27×) | 68'422 (1.20×) | 114'636 (2.01×) | 48'442 (0.85×) | 53'397 (0.93×) | 59'844 (1.05×) | 51'183 (0.90×) | 51'189 (0.90×) | 1'102'152 (19.29×) | 158'610 (2.78×) | 57'133 | 197'935 (3.46×) | 10'251 (0.18×) |
| shootout-matrix | 14'225 (0.18×) | 84'254 (1.06×) | 76'156 (0.96×) | 126'179 (1.59×) | 68'693 (0.87×) | 73'278 (0.93×) | 70'914 (0.90×) | 62'260 (0.79×) | 62'162 (0.79×) | 1'246'007 (15.75×) | 151'444 (1.91×) | 79'121 | 289'752 (3.66×) | 19'233 (0.24×) |
| shootout-memmove | 25'783'617 (0.87×) | 28'856'969 (0.97×) | 28'723'631 (0.97×) | 17'662'583 (0.59×) | 27'983'727 (0.94×) | 27'930'359 (0.94×) | 28'436'958 (0.96×) | 28'236'959 (0.95×) | 28'170'335 (0.95×) | 72'688'691 (2.45×) | 33'954'384 (1.14×) | 29'712'036 | 37'747'867 (1.27×) | 25'834'726 (0.87×) |
| shootout-minicsv | 9'650 (0.09×) | 58'192 (0.52×) | 58'227 (0.52×) | 101'549 (0.90×) | 54'820 (0.49×) | 55'882 (0.50×) | 50'263 (0.45×) | 47'159 (0.42×) | 46'923 (0.42×) | 886'578 (7.89×) | 216'935 (1.93×) | 112'384 | 730'304 (6.50×) | 11'180 (0.10×) |
| shootout-nestedloop | 9'007'174 (0.07×) | 89'588'988 (0.70×) | 87'189'025 (0.68×) | 146'312'244 (1.15×) | 77'722'299 (0.61×) | 84'011'189 (0.66×) | 75'900'093 (0.60×) | 69'455'617 (0.54×) | 69'155'647 (0.54×) | 1'293'892'258 (10.15×) | 245'974'576 (1.93×) | 127'455'745 | 734'489'360 (5.76×) | 9'812'300 (0.08×) |
| shootout-random | 800'027 (0.13×) | 5'900'157 (0.93×) | 6'175'164 (0.97×) | 9'274'963 (1.45×) | 4'650'138 (0.73×) | 4'825'147 (0.76×) | 4'850'108 (0.76×) | 4'775'123 (0.75×) | 4'750'103 (0.75×) | 82'954'341 (13.01×) | 23'849'572 (3.74×) | 6'375'610 | 32'528'496 (5.10×) | 825'758 (0.13×) |
| shootout-ratelimit | 244'996 (0.09×) | 2'716'017 (1.01×) | 2'546'019 (0.94×) | 4'225'058 (1.57×) | 2'020'032 (0.75×) | 2'133'006 (0.79×) | 2'286'013 (0.85×) | 1'991'011 (0.74×) | 2'001'013 (0.74×) | 38'702'775 (14.36×) | 5'618'160 (2.08×) | 2'696'021 | 11'543'598 (4.28×) | 247'480 (0.09×) |
| shootout-seqhash | 10'572'703 (0.13×) | 94'892'843 (1.13×) | 88'962'171 (1.06×) | 234'667'980 (2.79×) | 67'973'434 (0.81×) | 70'320'322 (0.83×) | 78'896'622 (0.94×) | 67'984'221 (0.81×) | 67'946'244 (0.81×) | 1'552'434'396 (18.43×) | 183'761'449 (2.18×) | 84'221'891 | 561'715'720 (6.67×) | 13'002'196 (0.15×) |
| shootout-sieve | 402'376 (0.08×) | 2'477'915 (0.48×) | 2'441'454 (0.48×) | 4'944'943 (0.96×) | 2'291'212 (0.45×) | 2'485'626 (0.48×) | 2'094'029 (0.41×) | 1'926'083 (0.37×) | 1'899'745 (0.37×) | 40'452'351 (7.87×) | 11'620'335 (2.26×) | 5'136'956 | 34'079'801 (6.63×) | 472'376 (0.09×) |
| shootout-switch | 119'820 (0.08×) | 661'201 (0.43×) | 665'034 (0.43×) | 1'229'171 (0.80×) | 618'701 (0.40×) | 672'782 (0.44×) | 553'000 (0.36×) | 525'932 (0.34×) | 522'085 (0.34×) | 1'229'742'357 (799.46×) | 1'392'874'930 (905.51×) | 1'538'225 | 10'527'271 (6.84×) | 151'097 (0.10×) |
| shootout-xblabla20 | 13'462 (0.12×) | 119'796 (1.04×) | 113'090 (0.99×) | 191'213 (1.67×) | 86'439 (0.75×) | 92'749 (0.81×) | 100'001 (0.87×) | 86'723 (0.76×) | 86'737 (0.76×) | 2'004'066 (17.47×) | 237'171 (2.07×) | 114'707 | 425'732 (3.71×) | 14'876 (0.13×) |
| shootout-xchacha20 | 25'673 (0.12×) | 227'750 (1.05×) | 214'567 (0.99×) | 305'674 (1.41×) | 164'017 (0.76×) | 168'978 (0.78×) | 189'644 (0.87×) | 164'572 (0.76×) | 164'538 (0.76×) | 3'774'749 (17.41×) | 441'268 (2.04×) | 216'768 | 810'514 (3.74×) | 28'105 (0.13×) |


The flag table of every C and C++ build: `-O2` `-DNDEBUG` `-fno-lto` `-fPIE` `-U_FORTIFY_SOURCE` `-D_FORTIFY_SOURCE=3` `-fstack-protector-strong` `-fstack-clash-protection` `-fcf-protection` `-pie` `-Wl,-z,relro` `-Wl,-z,now` `/O2` `/Ob2` `/DNDEBUG` `/Gw` `/Gy` `/guard:cf` `/OPT:REF` `/OPT:ICF` `/CETCOMPAT`.

<!-- benchmark:end -->

## JavaScript guests

`js-splay`, `js-richards` and `js-json` are QuickJS-ng 0.18.0 compiled to WebAssembly with one benchmark
each: Octane's Splay (at 2000 nodes, a quarter of its tree) and Richards, and a JSON round trip of 400 rows
([javascript-guests.md](javascript-guests.md)). A heavier and branchier workload than the shootout kernels: a
bytecode interpreter's dispatch loop and a garbage collector, running inside Isoline's. They are **information
only**: the `javascript` group of `GUEST_GROUPS` in `scripts/benchmark.py`, never in the bar, which stays the
shootout's, and run only where `--guests` names them, so a default or `--pinned-n` run is unchanged:

```sh
python3 -I scripts/benchmark.py instructions --update --guests javascript \
    --runners isoline-interpreter-tailcall,isoline-interpreter-threaded,isoline-interpreter-switch,wamr-contour,wamr-classic
python3 -I scripts/benchmark.py run --guests javascript --runners isoline-interpreter-tailcall,wamr-contour
```

Their instructions per `run()` iteration (1 iteration less 0, so that QuickJS's runtime, the parse and the
setup cancel out) are the `js-*` rows of the generated [Instructions](#instructions) table above, counted by
cachegrind on `out/benchmark-clang` (2026-11-30) for `isoline-interpreter-tailcall`, `-threaded`, `-switch`,
`wamr-contour` and `wamr-classic`: Isoline's interpreter at 0.46–0.62× `wamr-contour`'s instructions.

The reference interpreter has no row: one Richards iteration is ~37 G instructions on it, most of an hour under
valgrind, and it is the oracle, not a production path.

`wamr-classic`'s rows are its block-address cache thrashing. The classic interpreter finds a branch's target by
scanning the bytecode for the block's end (`wasm_loader_find_block_addr`), and caches the result in a table
of 64 sets of 2 entries (`BLOCK_ADDR_CACHE_SIZE`, `BLOCK_ADDR_CONFLICT_SIZE`); QuickJS's interpreter loop is
one function whose opcode dispatch is a `br_table` over hundreds of blocks, so the cache keeps missing and every
dispatch rescans. One callgrind run of `wamr-classic` on `js-json` at 1 iteration (10.57 G instructions in all,
setup included) puts 8.58 G of them, 81 %, inclusively in `wasm_loader_find_block_addr`. The fast interpreter
resolves every target at load time and has no such cache. `shootout-switch`, a `br_table` kernel too, shows the
same effect in the instruction table above: `wamr-classic` at 905× `wamr-contour`.

No timed run of these guests is published yet.
