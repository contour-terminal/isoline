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
engine compiles SIMD since P5b-c, whose SIMD guests are its cells (below).

On arm64 the engine bars are measured natively on GitHub's Cobalt 100 runners (`ubuntu-24.04-arm`) by the
`Benchmark arm64` workflow (`.github/workflows/benchmark-arm64.yml`): the Clang tree with the flag table, the
compiled engine given the host's features and on both guard-page layouts, the fast interpreter its build ships,
Wasmtime (explicit and on each layout) and Contour's WAMR: arm64 compiles guard-page code, so its gate holds the
guard bars as x86-64's does. A shared runner is not a quiet machine, so a run whose A/A spread is 2 % or more is
measured again, at most three times in all. `benchmark.py gate` then reads the run: it exits 0 where every
blocking engine bar is met, 5 where one is missed, and 6 where one is **unmeasured** (no verdict, or a noisy A/A
spread) and none missed. An unmeasured bar is never met.

**P5b's cells** ([D20](design/p5b-compiler-language-completion.md)) are gated one by one, a table of their own
(`CELL_GATES`): each guest using a P5b feature is a cell, held to two bars under P4's rule, its ratio below 1.00.
The Wasmtime bar is `isoline-compiled` over `wasmtime-p5b`; the floor is `isoline-compiled` over
`isoline-interpreter-tailcall`. D20 asks no guard-page layout of them.

**The arm64 method.** An arm64 cell is measured on Linux arm64 CI (`aarch64`; the owner's ruling of 2026-12-09),
never on Apple Silicon, and is decided by its **callgrind instruction count** there, as an x86-64 cell is on the
reference machine (the owner's ruling of 2026-12-14,
[rulings/p5b/2026-12-14-arm64-cells-counted-by-instructions.md](design/rulings/p5b/2026-12-14-arm64-cells-counted-by-instructions.md)).
Each gate names its metric (`CellGate.metric`, a row of `CELL_METRICS`) and the machines whose measurement of
it decides; the other metric is published beside it. `instructions --cells p5b-a --json FILE` counts the P5b-a
cells (`tailcall-threaded-interpreter`, `tailcall-mutual`, `callref-dispatch`, `wide-bignum-mul`) on the three rows
as `instructions` counts every kernel (an iteration less none, each pair of a bar at one N), and writes the counts
with the machine; a count is exact, so a cell's ratio carries no spread and meets the bar only strictly below
1.00. `run --cells p5b-a` times the same cells (P4's method and its A/A rule), and that wall clock is **published
beside the count and decides nothing**. `gate --cells p5b-a --instructions FILE` exits as `gate` does (0, 5 or 6),
each cell's line giving its count ratio and the published wall clock, and `report --cells p5b-a` (with
`--instructions` and `--json`) writes the cells' own block of this page. A cell is **unmeasured**, and so not met,
where it has no count (no counts file, or its guest or either row was not counted) or its counts were taken on a
machine that does not decide it. `Benchmark arm64` installs Valgrind and counts all three gates first, then times
them, before the shootout bars (minutes, before the shootout's hours), each in a JSON of its own
(`instructions-arm64-<gate>.json`, `benchmark-arm64-<gate>.json`); its shootout bars are unchanged, decided by wall
clock.

**arm64 against Wasmtime, honestly, per guest.** By geomean over the 19 shootout guests arm64 meets the explicit
and the capped bars (0.980 and 0.953 of Wasmtime, probe of 2026-12-03) and misses guard parity (1.026 of Wasmtime
on the same layout). The geomean hides guests that miss on their own, and `benchmark.py gate` reads guests, not
the geomean, so it exits 5 on arm64 today:

| Bar | Guests above Wasmtime (time ratio) | Probe |
| --- | --- | --- |
| explicit | fib2 1.21, nestedloop 1.15, sieve 1.09, matrix 1.09 | probe 8 |
| guard parity | fib2 1.38, sieve 1.35, ratelimit 1.24, ackermann 1.22, nestedloop 1.16, base64 1.13, xchacha20 1.08, xblabla20 1.07, switch 1.03, memmove 1.03, heapsort 1.03 | probe 12, 2026-12-03 |
| capped | fib2 1.39, ackermann 1.22, nestedloop 1.15, ratelimit 1.07, memmove 1.02, keccak 1.01, gimli 1.01 | probe 12, 2026-12-03 |

Most of the gap is not the guard itself: fib2 and ackermann trail by as much with explicit checks, and the rest
is calls, the back-edge poll and ratelimit's stores. All of it is deferred to issue #42, the owner's decision of
2026-12-03 for the guard-parity gap; the per-guest misses of the explicit bar were deferred by the owner on
2026-12-04 to #42 (item 4), a recorded exception: the bar is unchanged. Final numbers at the merge head are re-measured by the arm64 benchmark job.

## The guests

`benchmarks/guests/` holds 58 guests, each exporting `run(i32 iterations) -> i64 checksum` and importing
nothing: the 19 Sightglass `shootout-*` kernels, 6 micro-kernels (`loop`, `call`, `call_indirect`, `memory`,
`float`, `simd`), 3 JavaScript guests (`js-*`), the 20 guests of P5b's cells (below), and P20's 10 GC kernels
(below). The kernels' sources are in `benchmarks/sources/`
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
runs every guest's `run(0)` and `run(3)` on every engine of the build and compares the checksums, and loads every
guest built within the features of Contour's WAMR build under them.

P5b's guests (`docs/design/p5b-compiler-language-completion.md` D20, D28, D29) measure the compiled engine's
P5b features against Wasmtime:

- the `.wat` kernels of `benchmarks/sources/{simd,exceptions,tailcall,references,wide}/`, assembled by the pinned
  wasm-tools, each naming its features on a `;; build-guests: features = ...` line;
- `eh-cxx-expressions`, C++ exceptions in Wasm's exnref form with wasi-sdk's libc++abi and libunwind;
- `sightglass-blake3-simd` and `sightglass-intgemm-simd`, Sightglass's SIMD benchmarks, built from their
  libraries at pinned commits.

Their relaxed SIMD kernels take only operands for which every lowering gives the same result, so their checksums
agree on every engine. Every guest built from a kernel in `benchmarks/sources/` is frozen: the lock records the
kernel's SHA-256 (`<guest>.wasm.source-sha256`). `isoline_benchmark_test` and `benchmark.py` check it, so a kernel
is never tuned in place. Each runner row of `benchmark.py` names the features it runs: Isoline's interpreters
and Wasmtime run every P5b guest. The compiled engine runs none until each P5b gate (Tasks 9, 17, 28) adds its
features to `COMPILED_FEATURES`, and WAMR runs none. P5b's groups (`simd`, `exceptions`, `tailcall`,
`references`, `wide`, `sightglass`) are measured only where `--guests` names them.

P20's GC kernels (the P20 plan's D13, D14) are the blocking rows of garbage collection's bars: ten `.wat`
kernels in `benchmarks/sources/gc/`, assembled by the pinned wasm-tools (Isoline's text format assembles them to
the same bytes), frozen at P20 Task 18 before any tuning (`BenchmarkGuests.gcKernelSourcesFrozen`; a kernel
changes only by a new row with a new name):

| kernel | what it exercises |
|---|---|
| `gc-binary-trees` | allocation and collection: short-lived trees beside a long-lived one |
| `gc-linked-list` | allocation and the field chase: 8,192-cell lists built, walked and rewritten |
| `gc-array-sum` | the `array.get` loop over 65,536 `i64` |
| `gc-casts` | `br_on_cast` dispatch over a depth-4 hierarchy and a sibling |
| `gc-i31` | boxing arithmetic: `ref.cast` to `i31ref`, `i31.get_s`/`i31.get_u`, `ref.i31` |
| `gc-array-copy` | `array.copy` of numbers and references, overlapping ones too, and `array.fill` |
| `gc-struct-fields` | `struct.get`/`struct.set` of every storage type, packed ones signed and unsigned |
| `gc-vtable-dispatch` | the Kotlin/Java method call: `struct.get` of the vtable, of the method, then `call_ref` |
| `gc-packed-strings` | the Java/Dart string: `array.new_data` and `array.copy` over packed `i16` arrays |
| `gc-large-retained-heap` | 256 MiB live through many collections: Cheney's worst case |

`BenchmarkGuests.gcChecksumsMatchWasmtime` holds every kernel's `run(0)` and `run(3)` to the pinned Wasmtime's,
on every engine that runs GC (a row of its `GcEngineNames`: the reference interpreter, the fast interpreter on
every dispatch and the compiled engine), and every other engine to refusing it. Their group, `gc`, is measured where `--guests`
or `--cells` names it. Its columns are `wasmtime-gc`, `wasmtime-gc-null` (information) and `wamr-gc`, and its
gates `p20a-gc` (the fast interpreter strictly below `wamr-gc`) and `p20b-gc` (the compiled engine at most
`wasmtime-gc`), counted on the reference machine (x86-64). The compiled runners run them since P20b added GC to
`COMPILED_FEATURES`.

CI's *The benchmark guests match their sources* job runs `benchmarks/build-guests.sh --check`. It rebuilds every
guest with the pinned toolchain and compares each, and the lock, byte for byte. The build passes `--no-wasm-opt`,
because clang otherwise runs any `wasm-opt` it finds on the `PATH` over its output. A second step of the job does the
same for the debug guests and components (`scripts/build-debug-guests.py --check`,
`scripts/build-debug-components.py --check`), which no benchmark uses.

## The runners

A table in `scripts/benchmark.py` (`RUNNERS`):

| runner | what it runs |
|---|---|
| `isoline-interpreter-tailcall`, `isoline-interpreter-switch` | `isoline-benchmark`, Clang, the interpreter under each dispatch |
| `isoline-interpreter-switch-gcc` | `isoline-benchmark`, GCC, the Switch dispatch |
| `isoline-reference` | `isoline-benchmark`, Clang, the reference interpreter (information) |
| `isoline-interpreter-debug` | `isoline-benchmark --debug`, Clang, the interpreter's debug code under tail calls, a debugger attached with one breakpoint in a function that never runs (information) |
| `isoline-compiled` | `isoline-benchmark --engine compiled`, Clang, the compiled engine in Production mode, Spectre guard on, given the running CPU's features (`HostCpuFeatureProbe`) as an embedder that runs its code where it compiles it names them |
| `isoline-compiled-guard-parity` | `isoline-benchmark --engine compiled --bounds guard-parity`: the same engine on guard pages of the `wasmtime-parity` layout (4 GiB reserved, a 32 MiB guard), every bounds check elided, the process's fault handler turning an out-of-bounds access into its trap |
| `isoline-compiled-guard-capped` | `--bounds guard-capped`: the `capped` layout under a 32 MiB memory cap (Contour's), 32 MiB reserved and a 32 MiB guard: the index checked, the offset left to the guard |
| `wamr-contour` | `isoline-benchmark-wamr`: WAMR 2.4.5 at 25bd7eb with Contour's two patches, built with exactly Contour's options |
| `wamr-classic` | `isoline-benchmark-wamr`: Contour's WAMR with its classic interpreter instead of the fast one (information) |
| `wamr-default` | `isoline-benchmark-wamr`: the same WAMR, unpatched, with WAMR's default options (information) |
| `wasmtime` | the pinned Wasmtime's `wasmtime run -W timeout=86400s -O memory-reservation=0 -O memory-guard-size=0 --invoke`, the engine bar's baseline |
| `wasmtime-p5b` | the `wasmtime` row with every P5b feature pinned on: `wasmtime.flags.p5b-features` of `scripts/tools.lock`, the flags' one source, after its arguments; P5b's cells' Wasmtime bar (D20) |
| `wasmtime-guard-parity` | the same, in its default signals-based mode with its own default layout on 64-bit hosts, named (`-O memory-reservation=4294967296 -O memory-guard-size=33554432`) |
| `wasmtime-guard-capped` | the same with the capped layout: `-O memory-reservation=33554432 -O memory-guard-size=33554432 -O memory-reservation-for-growth=0` |
| `wamr-gc` | `isoline-benchmark-wamr`: Contour's WAMR with `WAMR_BUILD_GC 1`, its fast interpreter, a 1 GiB GC heap (WAMR's largest); the GC kernels' interpreter bar (P20 D13) |
| `wasmtime-gc` | the `wasmtime` row with `-W gc=y -C collector=copying`: Wasmtime's default collector (`Collector::Auto` picks the copying one), named; the GC kernels' compiled bar (P20 D13) |
| `wasmtime-gc-null` | the same with `-C collector=null`, which never reclaims (information) |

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

`benchmark.py host-calls` compares one host→guest call with Wasmtime's: a function that returns its argument, called
through `Store::call()` and through Wasmtime's C API, checked and unchecked (the call its typed functions make, the
one a typed call of Isoline's has to beat: [typed-host-calls.md](design/typed-host-calls.md)). It needs a Release tree
with `ISOLINE_BENCHMARKS=ON` and the pinned Wasmtime C API.

`benchmark.py guest-calls` measures the other direction, one guest→host call
([typed-host-functions.md](design/typed-host-functions.md)): a guest loop calling an imported `(i32) -> i32` that
returns its argument. The import is made by `makeHostFunction()` (`isoline-guest-generic`), and by Wasmtime's
`wasmtime_func_new_unchecked()` (`wasmtime-guest-unchecked`), the fastest host function a C or C++ embedder can make
there and the row every other is held against. `isoline-guest-floor` is the same loop in C++ through a function
pointer: the floor a typed host function aims for. After an untimed warm-up run, a run of n calls less a run of
n / 10, over their difference, leaves the call alone. The same tree as `host-calls`.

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
hardware bounds checks catch SIGSEGV, which valgrind does not pass on), at N iterations less at 0 (so the count
is the kernel's, without the start, load and lowering or compilation). N is 1 unless a counter asks for more, and
every runner a ratio compares (a dispatch row and its baseline, an engine bar's two rows) counts a guest at the same
N, the most any of their counters asks for: a guest whose later iterations take shorter paths compares like work. Wasmtime is counted with its compiler on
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

<!-- command: examples/website/commands/performance.sh#combine -->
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
instructions, 1'559 against 1'962 (0.795; GCC 16 0.814, GCC 14 0.819, MSVC 0.283 over WAMR's MSVC build,
`benchmarks/baseline-instructions.json`, recounted 2026-12-03). Task 19b counted 1'491 (0.760); the 68 instructions
since are master's, all landed with PR #32 before P7 began (each commit counted, Clang, tail-call): +23 at
`4daaa026a` (host arguments normalized once), +19 at `aa5b5f3e6` and `7c2aae64a` (the store-level bulk poll and
the invocation scope across calls), +30 at `02d2f1603` (dispatch rows, moving views and the lendable budget, whose
`callFunction` and `returnFrom` also take 8 more each on every guest call: about 2 % on micro-call, ackermann and
fib2), less 4 before them. Under MSVC the same range adds 199 to 2'265, and PR #43 10 more. Master after PR #32
adds none, P7 none (its harness's per-call outcome test, 3, is gone). Tracked in issue #44, by whose fix the round
trip is 1'530 (0.780) since 2026-12-10 (the call path, below). WAMR's
fast interpreter under MSVC falls back to a switch, which the MSVC row's small ratios show; its keccak cell, the one
MSVC cell near the others, is 0.730.

### The host→guest call path (issue #44, 2026-12-10)

Master had added 76 instructions to the round trip since Task 19b's 1'491 (1'567 at P21b's head, `3974001c5`; the
attribution is issue #44's), and 8 to every guest→guest call. The fix took back what costs no check: 37 per round
trip on every Clang dispatch, 48 on every GCC 16 one, 24 in the compiled engine, and 4 per guest→guest call under
Clang (7 under GCC 16). Counted as `benchmark.py instructions` counts (callgrind, the flag table's trees, the round
trip 1'001 calls less one, a kernel run(1) less run(0)), Clang 22, tail-call dispatch, each step on top of the one
before, on master `36917730f` (P21b and merge train A; the interpreters' round trip is still P21b's 1'567). Steps 2
to 4 leave the guest-call kernels where step 1 put them, within 6 instructions, which is callgrind's spread here (two
counts of one binary differed by as much); those cells read =:

| step | host→guest call | micro-call | ackermann | fib2 |
|---|---:|---:|---:|---:|
| master `36917730f` | 1'567 | 39'900'371 | 129'694'138 | 50'131'753 |
| the frame's two checks in one compare | 1'556 (−11) | 39'500'374 (−399'997) | 128'308'222 (−1'385'916) | 49'646'180 (−485'573) |
| `PollGate` reads the stack limit where it lends | 1'554 (−2) | = | = | = |
| nulls normalized only for a reference parameter | 1'543 (−11) | = | = | = |
| `GrowthRecord` one word, `growthRecord()` inline | 1'530 (−13) | = | = | = |
| total | **−37 (−2.4 %)** | **−1.0 %** | **−1.1 %** | **−1.0 %** |

The round trip's rows of `benchmarks/baseline-instructions.json` were recounted with it, against the same count of
master `36917730f`: −37 on each Clang dispatch (switch 1'663 → 1'626, threaded 1'601 → 1'564), −48 on each GCC 16
one (switch 1'639 → 1'591, tail calls 1'600 → 1'552, threaded 1'586 → 1'538; GCC 16's micro-call −700'004,
ackermann −1.9 %, fib2 −2.0 %), −24 on the compiled engine and both guard-page layouts (1'118 → 1'094, 1'119 →
1'095 guard-capped, 1'110 → 1'086 guard-parity, on top of PR #115's entry check, which had taken 1'138 to 1'118), −36
on the reference interpreter (8'545 → 8'509: its 6'981 had grown before P21b's head, as had its micro-loop kernel,
not here). GCC 14's and MSVC's rows are recounted on CI.
Rebased onto master `d748ade07` (2026-12-11), the compiled rows were recounted there: 1'183 → 1'159, 1'184 →
1'160 guard-capped, 1'175 → 1'151 guard-parity, the same −24; master's compiled call row had grown by 53 since the
baseline's recount of 2026-12-03, and its reference rows by about 30 %, neither this change's (issue #237).

What stays, and why (the owner's ruling on issue #44: correctness first):

- **Both frame checks, on every frame.** `Store::chargeFrame()` and `releaseFrame()` Require that no poll observer
  runs and that the budget is Settled: a lent budget that reaches an interpreter's frame must end the process at
  the frame, not rest on an argument that none can. The two states are one 16-bit word now (`FrameAdmission`),
  zero when a frame is legal, tested by one compare (2 instructions a check, not 4); a word that is not zero goes out
  of line to Require each state, so the process ends on the same text as before. That function is `[[noreturn]]`:
  a returning call there kept the frame's registers in memory across it and cost 21 more per round trip than the
  two checks it replaced. `Contract.Interpreter.lentBudgetEndsAt*` and `Contract.Observer.*FrameWithTheBudgetLent`
  pin it. Taking the checks off the interpreters' frames instead would have saved about 11 more per round trip.
- **`InvocationScope`'s checks**: no observer at entry, the budget Settled at the end (2 each per round trip).
- **The null normalization**, at `invokeChecked()`, the one checked entry for every engine: a function with a
  reference parameter has its arguments scanned and, for a null not yet in its stored form, copied. A function of
  numbers alone, which `checkCall()` recognizes on its fast path, skips both.
- **The growth record's three copies per call** (saved and cleared, restored, reported): each is one 32-bit load
  and store now.

### Typed host calls (issue #385, 2026-12-18): every row beats Wasmtime, by time and by instructions

`api::TypedCall` ([typed-host-calls.md](design/typed-host-calls.md)) against Wasmtime 50.0.3's unchecked typed
call, `wasmtime_func_call_unchecked()`, of the same signature: `typed` and `typed-thread` are `(i32) -> i32`, the
others `ShapesModule`'s exports (`benchmarks/CallGuest.hpp`). Below 1.00 Isoline is ahead.

By time, `benchmark.py host-calls` (15 rounds of each series, every A/A spread under 2 %): the M1 Max at `95f11cdb`,
before the x86-64 entry's commits and with the lane still reading the floating-point control, which it no longer does
(the owner's ruling of 2026-12-18); the reference machine at the merged head `0f14fa56`, `--core 7`:

| row | M1 Max | reference machine (x86-64) |
|---|---:|---:|
| typed | 0.606 (9.43 ns against 15.57) | 0.815 |
| typed-thread | | 0.888 |
| none | 0.623 | 0.805 |
| mixed | 0.582 | 0.782 |
| swap | 0.736 | 0.914 |
| vector | 0.697 | 0.896 |

By instructions, on master `4f6575d9`: callgrind's count at 12'000 calls less its count at 2'000, over 10'000, so
that setup cancels and both runners' loops count alike. Clang 22 Release, libstdc++ 14, Ubuntu 24.04: arm64
natively and x86-64 through Rosetta, in containers on the M1 Max (callgrind counts the instructions the program
runs, whatever executes them):

| row | x86-64 Isoline | x86-64 Wasmtime | ratio | arm64 Isoline | arm64 Wasmtime | ratio |
|---|---:|---:|---:|---:|---:|---:|
| typed | 172.1 | 245.9 | 0.70 | 192.0 | 253.2 | 0.76 |
| none | 166.0 | 231.0 | 0.72 | 186.0 | 238.0 | 0.78 |
| mixed | 199.0 | 270.6 | 0.74 | 216.0 | 270.6 | 0.80 |
| swap | 196.0 | 253.6 | 0.77 | 217.0 | 263.8 | 0.82 |
| vector | 188.0 | 249.7 | 0.75 | 209.0 | 245.4 | 0.85 |

An earlier count had Wasmtime's `swap` and `vector` at 131 and 139; counted as its `(i32) -> i32` call is, they are
the figures above. The checked `Store::call()` stays where it was: the typed call is a second path beside it.

What the entries cost a module, on `tests/guests/quickjs/quickjs.wasm` (`isoline aot`, Release, the M1 Max, 21
interleaved rounds after two warm-ups): compile time unchanged, a median of 1'017.1 ms against 1'017.7 before #408
(`f7dca180` and the merge `dfcfae0b`; the fastest runs 1'009.3 and 1'005.6 ms, +0.4 %); its object 0.67 % larger,
4'834'547 bytes against 4'802'542, with every byte of the code before it master's.

### A loop's poll in three instructions (issue #576, 2026-12-30)

A loop's back edge polls with 3 instructions instead of 4 ([compiler.md](compiler.md#the-poll-fast-path)). The tightest
loops, the bare context slot accesses, now tie with Wasmtime 50.0.3 on arm64. M1 Max, Release (Apple Clang), the poll of
`cbf44c310` before and that of `bd28aa727` after, `measure.py run --benchmark context-slots --runs 15`; ns per iteration:

| loop | before | after | Wasmtime | after / Wasmtime | instructions / cycles before | after | Wasmtime |
|---|---:|---:|---:|---:|---:|---:|---:|
| get | 0.49 | 0.33 | 0.33 | 0.998 to 1.008 | 8.0 / 1.51 | 7.0 / 1.00 | 7.0 / 1.00 |
| getset | 0.56 | 0.33 | 0.33 | 0.997 to 1.002 | 9.0 / 1.72 | 8.0 / 1.00 | 8.0 / 1.00 |
| sqrt | 5.23 | 5.27 | 5.76 | | 5.8 / 16.1 | 5.5 / 16.0 | 7.3 / 17.6 |
| sin | 11.77 | 11.80 | 12.35 | | 261.0 / 35.5 | 261.0 / 35.4 | 244.6 / 36.9 |
| malloc + free | 17.18 | 17.13 | 28.30 | | 285.9 / 52.6 | 285.8 / 52.2 | 356.1 / 87.0 |

The ratios are the range of four undisturbed series (the fourth after a rebase, with nothing else changed), the
instructions and cycles macOS's counters (median of 7 and 5 interleaved rounds), not callgrind's. The load average was
11 to 25.

**The bars for `get` and `getset`** are a tie, not a win:

- no more instructions than Wasmtime's, in whole instructions, which `measure.py check` enforces, for `getset` on arm64
  only;
- at most Wasmtime's time plus the measured spread, the larger of the two rows' A/A spreads, which `measure.py run`
  reports. A spread of 2 % or more judges nothing.

By time, six of the eight series held. Two missed: `get` at 1.008 with a spread of 0.005, and `getset` at 1.002 with
one of 0.001. An A/A spread of two medians is often below 0.2 %, less than two equal loops differ by from one series
to the next, so a miss of a few tenths of a percent says little, and the instruction bar is the one to rely on.

**On x86-64 `getset` takes 9 instructions against Wasmtime's 7**, and `get` 8 in both. These are read from the code
both compilers generate, not run or timed. Wasmtime makes the read, the change and the write of the slot one `xor` of
memory. Isoline has no such fold, as the stack frames of wasi-sdk's code keep the new value in a local too, where it
does not apply: of the 42 places in this guest, only this loop's would gain ([the
design](superpowers/specs/2026-12-30-back-edge-poll-design.md#bars)). `check` reports that bar on x86-64 and does not
enforce it.

Core guests, after over before, `isoline run --invoke run` at n and 2n, the difference; median of paired rounds with
the quartiles:

| guest | instructions | cycles | rounds |
|---|---:|---:|---:|
| micro-loop | 0.944 | 1.000 [0.994..1.001] | 11 |
| micro-memory | 0.986 | 1.002 [0.999..1.003] | 11 |
| micro-float | 0.975 | 1.002 [1.001..1.004] | 11 |
| shootout-nestedloop | 0.962 | 0.97, the runs of both scattered by 35 % | 40 |
| shootout-sieve | 0.932 | 0.899 [0.893..0.920] | 11 |
| shootout-heapsort | 0.979 | 0.986 [0.980..0.992] | 11 |
| shootout-random | 0.973 | 1.000 [0.994..1.002] | 11 |
| shootout-gimli | 0.988 | 0.992 [0.990..0.994] | 17 |
| shootout-matrix | 0.991 | 0.988 [0.938..1.019] | 11 |
| shootout-ratelimit | 1.000 | 1.000 [0.997..1.002] | 25 |
| shootout-fib2 (calls) | 1.000 | 1.003 [0.990..1.019] | 31 |

Most loops retire fewer instructions and take the same time; `sieve`, with very short ones, is 10 % faster. `micro-float` may
be 0.2 % slower. x86-64 also goes from 4 instructions to 3, which is not timed.

### Context slots, inline (issue #576, 2026-12-30)

Compiled code reads and writes a component's context slots inline ([compiler.md](compiler.md#context-slots-inline)).
Nanoseconds per iteration of the loops of `benchmarks/component/context-slots/`, on the M1 Max, by `measure.py run
--benchmark context-slots --runs 15`, Release (Apple Clang) at `cbf44c310`, against Wasmtime 50.0.3 with epoch
interruption on; both engines with explicit bounds checks and no guard pages, not pinned:

| loop | before (`528d4166f`) | Isoline, component | Isoline, core module | Wasmtime, component | judged against | ratio | bar |
|---|---:|---:|---:|---:|---|---:|---|
| get | 46.70 | 0.47 | | 0.32 | Wasmtime | 1.50 | below 1.00: **missed** |
| getset | 92.55 | 0.54 | | 0.32 | Wasmtime | 1.70 | below 1.00: **missed** |
| sqrt | 4.99 | 5.11 | 5.12 | 5.61 | | | the control |
| sin | 331.69 | 11.58 | 12.04 | 12.11 | the core module | 0.96 | at most 1.10: held |
| malloc + free | 385.89 | 16.71 | 16.72 | 27.47 | the core module | 1.00 | at most 1.10: held |

Every A/A spread was below 1.5 %; the load average was 10 before and after, with 73 % of the processor idle. A second
series, with every spread below 0.7 %, gave the same ratios within 0.003.

Instructions and cycles per iteration, by macOS's retired-instruction counter (`/usr/bin/time -l`, the difference of two
counts of iterations, median of 5 pairs), not by callgrind:

| loop | Isoline, component | Isoline, core module | Wasmtime, component |
|---|---:|---:|---:|
| get | 8.0 / 1.51 | | 7.0 / 1.01 |
| getset | 9.0 / 1.71 | | 8.0 / 1.01 |
| sqrt | 5.8 / 16.1 | 5.8 / 16.1 | 7.3 / 17.5 |
| sin | 261.0 / 35.6 | 272.0 / 36.7 | 244.6 / 36.9 |
| malloc + free | 285.8 / 52.5 | 274.0 / 52.6 | 356.0 / 86.6 |

- **`get` and `getset` miss their bars by the loop, not by the access**, which is one instruction in either engine. The
  loop's back edge polls with 4 instructions against Wasmtime's 3 ([compiler.md](compiler.md#the-poll-fast-path)): it
  tests an interrupt flag and a step countdown, Wasmtime one epoch. That poll has 3 since: the section above.
- **`sin` is faster than in the core module**, whose stack pointer is a global: three loads to read it, a store and two
  loads to write it.
- **A switch between component threads now copies the slots.** Two threads that take turns through `thread.yield`, a
  turn of each: 804 to 808 ns before (`2c42a6d8f`, host calls that charge nothing) and 812 to 816 after, about 0.9 % or
  81 instructions for its four changes of the innermost thread. Where each turn also writes and reads a slot, it takes
  859 to 861 ns before and 807 to 817 after. The guest and the script of these figures are not in the repository; they
  are timed as above, on a component whose two threads each run a loop of `thread.yield`.

`measure.py check` counts the same loops under callgrind, and fails where the component's `sin` or `malloc` + `free`
takes more than 1.10 times the core module's instructions, or `get`, or on arm64 `getset`, more than Wasmtime's. No CI
job judges the last two yet: the `linux-arm64` job's CTest run includes `check`, but fetches no Wasmtime. And no count
is pinned (`contextSlots` in `benchmarks/component/baseline-instructions.json`): callgrind does not run on macOS, and
`check` prints the counts to pin where it does. It cannot see a loop that became slower at the same count: on arm64, a
get by `ldr w` in place of `ldr x` makes `getset` seven times slower and changes no count. Only `run`, which times,
shows that. x86-64 is not measured.

### Context slots (issue #576, 2026-12-29): the baseline, before inline access

wasi-sdk 34 keeps the C stack pointer of `wasm32-wasip3` in context slot 0, so every function with a stack frame calls
`context.get` and `context.set`, which at this baseline Isoline's compiled code made as host calls. Nanoseconds per
iteration of the loops of `benchmarks/component/context-slots/`, on the M1 Max, by `measure.py run --benchmark
context-slots` (10 pairs per series, twice, every A/A spread under 2 %, not pinned, on a machine under load: a load
average of 38 before and 25 after), Release at `528d4166f`, against Wasmtime 50.0.3:

| loop | Isoline, component | Isoline, core module | Wasmtime, component |
|---|---:|---:|---:|
| get | 46.70 | | 0.32 |
| getset | 92.55 | | 0.31 |
| sqrt | 4.99 | 4.97 | 5.45 |
| sin | 331.69 | 11.83 | 11.90 |
| malloc + free | 385.89 | 16.28 | 27.10 |

`sqrt` keeps no stack frame and costs the same in both; `sin` costs 28 times the core module's and `malloc` + `free`
24 times. Wasmtime's `get` and `getset` loops take one cycle per iteration on the M1 Max, and in them it keeps the slot's
address outside the loop. Both engines ran with explicit bounds checks and no guard pages, and Wasmtime with epoch
interruption on (`timeout=86400s`), so its times may differ from those at its defaults. Instructions are not counted yet:
callgrind does not run on macOS.

### Typed host functions (issue #416, 2026-12-19): every row beats Wasmtime, by time and by instructions

A guest's call of a host function made with `makeTypedHostFunction()` ([typed-host-functions.md](design/typed-host-functions.md))
against Wasmtime 50.0.3's `wasmtime_func_new_unchecked()` host function of the same signature, epoch interruption on:
`typed` is `(i32) -> i32`, `context` the same signature taking a `HostContext&`, the others leaves of
`GuestShapesText`'s signatures (`benchmarks/CallGuest.hpp`). `generic` is the same call of a `makeHostFunction()`,
and `floor` a C++ call through a function pointer. Below 1.00 Isoline is ahead.

By time, `benchmark.py guest-calls` on the M1 Max at `710bf9b9` (15 rounds of each series, 5M calls a process
after a warm-up, every A/A spread at most 1.1 %):

| row | Isoline | Wasmtime | ratio |
|---|---:|---:|---:|
| typed | 2.97 ns | 3.96 ns | 0.749 |
| none | 2.98 ns | 3.63 ns | 0.821 |
| mixed | 3.63 ns | 3.96 ns | 0.916 |
| swap | 3.31 ns | 3.96 ns | 0.835 |
| vector | 3.97 ns | 6.93 ns | 0.572 |
| context | 30.67 ns | 50.07 ns | 0.613 |
| generic | 45.07 ns | | |
| floor | 0.99 ns | | |

By instructions, callgrind as for #385 above (the count at 1.2 n calls, a tenth of them the warm-up, less the count
at 0.2 n, over n), at `fc5d0dd3`; what followed it moved code, not instructions:

| row | x86-64 Isoline | x86-64 Wasmtime | ratio | arm64 Isoline | arm64 Wasmtime | ratio |
|---|---:|---:|---:|---:|---:|---:|
| typed | 64.0 | 83.1 | 0.77 | 59.0 | 69.9 | 0.84 |
| none | 61.0 | 68.9 | 0.89 | 54.0 | 66.5 | 0.81 |
| mixed | 91.1 | 96.8 | 0.94 | 79.0 | 84.1 | 0.94 |
| swap | 76.0 | 83.7 | 0.91 | 70.0 | 81.5 | 0.86 |
| vector | 67.0 | 84.7 | 0.79 | 58.0 | 75.2 | 0.77 |
| context | 640.0 | 795.2 | 0.80 | 601.0 | 712.0 | 0.84 |

Wasmtime's counts move by a few instructions between runs (its `typed` row was 73.6 and 69.9 on arm64, 75.1 and 83.1
on x86-64); Isoline's do not. The x86-64 wall clock waits on the reference machine.

What the adapters cost a module, on `tests/guests/quickjs/quickjs.wasm` (`isoline aot`, Release, the M1 Max, 21
interleaved rounds after two warm-ups): compile time unchanged, a median of 1'018.0 ms against 1'019.3 before; its
object 0.78 % larger, 4'880'991 bytes against 4'843'292: one adapter per signature a host-call path reaches, and at
each such path the record's load, its branch and the adapter's call.

### Nested typed calls (issue #416, milestone 2, 2026-12-24): the re-entry rows beat Wasmtime on x86-64

One hop, guest to host to guest (`NestedCallsModule`, `benchmarks/CallGuest.hpp`), at depth 1 (each call of the
host's back one hop deep) and depth 32 (32 hops nested), against Wasmtime 50.0.3's `wasmtime_func_new_unchecked()`
host function calling back through `wasmtime_func_call_unchecked()` on its caller's context, epoch interruption on.
`reentry` is a re-entry callable calling back through `TypedCall::call(ReentryContext&, …)`, the re-entry lane
([embedding.md](embedding.md), "Calling back from a host function"), blocking; `typed` a context callable calling back
through `TypedCall::call(HostContext&, …)`, `typed-store` one through `TypedCall::call(Store&, …)`, `generic` a
`makeHostFunction()` through `HostContext::invoke()`, all published; `floor` two C++ functions calling each other
through function pointers.

By instructions per hop, callgrind 3.27.1 on the Release benchmark tree, the main thread alone
(`--separate-threads=yes`: Wasmtime's pool threads add a nondeterministic ±100k to a whole-process count), the count at
96'000 hops less the count at 19'200, over 1.2 × 76'800:

| row | x86-64 Isoline | x86-64 Wasmtime | ratio |
|---|---:|---:|---:|
| reentry-1 | 333.1 | 352.0 | 0.946 |
| reentry-32 | 322.3 | 338.4 | 0.952 |
| typed-1 | 1859.1 | 352.0 | 5.28 |
| typed-32 | 1851.3 | 338.4 | 5.47 |
| typed-store-1 | 1915.4 | 352.0 | 5.44 |
| generic-1 | 2207.1 | 352.0 | 6.27 |
| floor-1 / floor-32 | 32.0 / 20.4 | | |

By time, `benchmark.py nested-calls` on the desktop (Ryzen 9 9950X3D) at `1da5e223`, 15 rounds of each series, 3M hops a
process, run once pinned to core 0 and once to core 21. The machine was shared: load average 47 to 53, every core at
least 87 % busy, so read each ratio against its A/A spread. By `perf stat cycles:u` on core 0, (3.2M − 320k hops) / 1.2,
three interleaved runs: 99.1, 101.9, 101.8 against Wasmtime's 104.0, 108.9, 106.6 at depth 1, and 200.6, 199.6, 180.6
against 282.9, 278.1, 285.7 at depth 32.

| row | core 0: ns (A/A) | ratio | core 21: ns (A/A) | ratio |
|---|---:|---:|---:|---:|
| reentry-1 | 20.69 (1.4 %) | 0.960 | 21.27 (0.8 %) | 0.970 |
| reentry-32 | 39.63 (1.2 %) | 0.705 | 40.29 (1.3 %) | 0.705 |
| typed-1 | 136.02 (1.7 %) | 6.315 | 140.71 (0.5 %) | 6.416 |
| typed-32 | 221.41 (1.3 %) | 3.941 | 226.80 (0.0 %) | 3.966 |
| typed-store-1 | 137.54 (3.0 %) | 6.386 | 140.75 (2.8 %) | 6.418 |
| generic-1 | 147.46 (0.5 %) | 6.846 | 147.02 (2.4 %) | 6.704 |
| floor-1 / floor-32 | 3.02 / 1.82 | | 2.55 / 1.85 | |
| Wasmtime, depth 1 / 32 | 21.54 (1.5 %) / 56.18 (0.8 %) | | 21.93 (2.5 %) / 57.19 (1.3 %) | |

Both blocking rows meet the bar on both cores: ratio plus the larger A/A spread is 0.975 and 0.717 on core 0, 0.995 and
0.718 on core 21. The depth-1 row is the narrow one.

On a reserved core (15, its SMT sibling 31 idle; the rest of the machine busy, load average 20 to 40), by `perf stat
cycles:u` at 9M hops less 3M over 6M, the depth-1 row missed: 87.5 to 92.9 cycles a hop against Wasmtime's 75.0 to 77.3,
though it ran 399.7 instructions a hop to Wasmtime's 422.4 (`perf stat`, every thread). The hop was backend-bound: Zen 5
stalled dispatch on full address-generation queues for 29.9 cycles a hop, against Wasmtime's 13.2
(`de_dispatch_stall_cycle_dynamic_tokens_part2.ag_tokens`), the addresses of nearly every access of the call back's
begin waiting at the end of a chain of loads from its `TypedCall` to the store's current stack. Three changes brought it
to parity, each timed against the one before in interleaved rounds (medians; the instructions a hop by `perf stat`, the
outermost rows' unchanged):

| change | reentry-1 | reentry-32 | typed | guest-typed |
|---|---:|---:|---:|---:|
| before (`2ebc991f`) | 87.5 (399.7 instr.) | 191.1 | 36.9 (185.0 instr.) | 14.9 (78.0 instr.) |
| the context keeps the store, its stack and the state | 79.6 (402.1) | 185.4 | 35.6 | 14.8 |
| a slot's registration made once and linked per call | 73.8 (393.6) | 181.7 | 36.7 | 14.6 |
| the poll observer asked when the lane is prepared | 77.2 (391.2) | 178.8 | 36.3 | 14.6 |
| Wasmtime | 75.0 (422.4) | 277.1 | | |

The rows of each round run interleaved, but a round's spread is some ±3 cycles: over 59 rounds of four sessions the
depth-1 row's median is 75.9 against Wasmtime's 76.1 (0.997; quartiles 73.9 to 79.3 against 75.0 to 77.8). What is
left is the design's own: removing the per-call link of the slot's roots (D11) saves some 5 cycles a hop, and the
whole admission (D4) some 6, of which the three conditions a store sets rarely (a held step budget, a paused
collection, unwinding) are less than one.

Two more changes took the depth-1 row past Wasmtime, each timed against the head before it on the same core, in three
sessions of 15 interleaved rounds (the third with the machine otherwise quiet, load average 8), medians over the 45
rounds with their quartiles, the instructions a hop by `perf stat -e instructions:u`:

| change | reentry-1 | reentry-32 | typed | guest-typed |
|---|---:|---:|---:|---:|
| before (`ce7dba1e`) | 75.5 (73.4 to 80.9; 373.2 instr.) | 176.1 | 36.5 (184.0 instr.) | 14.9 (78.0 instr.) |
| the adapter takes a context callable's one step once | 72.9 (71.5 to 76.6; 374.4) | 176.1 | 36.6 | 13.8 |
| a call back leaves the executor's invocation count alone | 70.1 (68.4 to 74.5; 372.0) | 175.2 | 36.8 | 13.6 |
| Wasmtime | 76.7 (74.3 to 79.1) | 277.6 | | |

In each session the depth-1 row's median was below Wasmtime's by 5.1, 9.3 and 7.8 %, the quartiles apart every time.
The host adapter took both polls' steps for every typed host call, then gave one back to memory for a context callable
for its frame to take again; it now takes the one step out of line, and the leaf's path, which used to jump over that
block, falls through (`guest-typed` 14.9 to 13.6, the same 78.0 instructions). A call back no longer increments and
decrements the executor's count of invocations, which every reader compares with zero and the calling invocation holds
at one or more throughout. By ablation, what costs most of the rest is memory traffic the design keeps: the stack's two
counts (some 3 cycles each; storing them from registers instead of incrementing them in memory gains nothing), the
exit frame's copy and the values saved for an abrupt end (some 4 each), and the host frame's charge (some 2.5).

arm64 waits on the M1 Max.

### Guard pages (2026-12-02, counts 2026-12-03): both blocking bars met by instructions; no timed verdict yet

Measured at P7's head `4d00882c` plus the harness commit, 2026-12-02 12:14-13:16, on a loaded machine (other
work running, load average 45-58): `benchmark.py run --guests shootout --core 6 --runs 12 --target-seconds 1.0`
over `isoline-compiled`, both guard rows, `wasmtime`, both `wasmtime-guard-*` rows, `isoline-interpreter-tailcall`
and `wamr-contour`, the harness on cores 0-3; then `calls --rounds 15 --invocations 1000000` and `faults
--rounds 30`, both on core 6. The raw runs are `benchmarks/results/2026-12-02/` (`provenance.txt` the head and the
load). **Every runner's A/A spread is 7.8-12.2 %, past the 2 % limit: the timed bars get no verdict from this
run, which is to be repeated in a quiet window.** The instruction counts (callgrind, deterministic whatever the
load, `benchmarks/baseline-instructions.json`) are the bars' verdict until then. They are the counts of P7's final
head (the index clamp and the register-resident countdown, Task 19), 2026-12-03, every runner recounted on the
corrected basis below; the timed column is the 2026-12-02 run's, before those two changes:

| bar | rule | instructions (geomean, worst) | time (geomean, worst, under load, 2026-12-02) |
|---|---|---|---|
| guard parity over explicit | blocking, geomean ≤ 1.00 | **0.849, met**, random 1.000 | 0.954, nestedloop 1.621 |
| guard capped over explicit | blocking, geomean ≤ 1.00 | **0.955, met**, gimli 1.011, base64 1.010 | 1.123, nestedloop 2.561 |
| Wasmtime guard-parity bar | published, P4's rule | 0.909, 2 of 19 cells missed: ratelimit 1.080, seqhash 1.015 | 1.030, 12 of 19 cells missed |
| Wasmtime guard-capped bar | published, P4's rule | 0.858, met, memmove 0.998 | 1.016, 10 of 19 cells missed; follow-up: P9 makes it Contour's gate |

The counting basis was corrected with these counts: callgrind had counted Isoline at `run(1)` and Wasmtime at its
sized N (about a hundred), and a guest whose state persists from one iteration to the next takes shorter paths in
later ones. ratelimit's slot table is the case studied: guard parity over Wasmtime's was 1.112 on the mixed basis
and is 1.080 with both at one N (per hit, 189.4 against 175.3 instructions, both at Wasmtime's 115 iterations),
so about a quarter of its gap was the harness; the rest is call overhead (the frame lease's charge and
release, the countdown stored around a call, the memory base reloaded after one) and zero extensions. Now every
runner a ratio compares (a dispatch row and its baseline, an engine bar's two rows) counts a guest at one N, the
most any of their counters asks for; a runner no ratio compares keeps its own counter's.

At the 2026-12-02 head the capped layout ran more instructions than explicit checks on 15 of 19 guests
(nestedloop 2.02×). Task 19 clamps the index once and lets a dominated access reuse it, and keeps a faulting
access's countdown in a register: capped over explicit is 0.955, no guest above
1.011 (gimli; base64 1.010, switch 1.001). `instructions --matrix` still lists it, as it lists P5's Wasmtime
memmove (0.998) and random (0.970) cells: its tuning target is 0.95, below the bar, since instructions undershoot
time. Guard parity elides every check and runs fewer instructions than explicit mode on every guest but random, where
it is level (1.000015: 800'019 against 800'007 instructions).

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
what `ISOLINE_CONTROL_FLOW_MARKING` adds to an installed package, so the P4 bar above was met with `endbr64` at every
dispatch target, and it is met again at this head (the tail-call row's geomean 0.556 over `wamr-contour`). An
unmarked build (`-fcf-protection=none`, `ISOLINE_CONTROL_FLOW_MARKING=OFF`, 6 `endbr64` left of 7'054, all the C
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

<!-- command: examples/website/commands/performance.sh#merge -->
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
  Task 19b took it to 0.897 of WAMR's time at 0.760 of its instructions (1'491); master's PR #32 then
  added 68, 76 by P21b's head (issue #44), of which the fix took 37 back: 0.780 (1'530) now, the call path above.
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

| guest | isoline-compiled | isoline-compiled-guard-capped | isoline-compiled-guard-parity | isoline-interpreter-switch | isoline-interpreter-switch-gcc | isoline-interpreter-switch-msvc | isoline-interpreter-tailcall | isoline-interpreter-tailcall-gcc | isoline-interpreter-threaded | isoline-interpreter-threaded-gcc | isoline-interpreter-threaded-gcc14 | isoline-reference | wamr-classic | wamr-contour | wamr-contour-msvc | wasmtime | wasmtime-guard-capped | wasmtime-guard-parity |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| host-to-guest-call | 1'094 (0.56×) | 1'095 (0.56×) | 1'086 (0.55×) | 1'626 (0.83×) | 1'591 (0.81×) | 2'479 (1.26×) | 1'530 (0.78×) | 1'552 (0.79×) | 1'564 (0.80×) | 1'538 (0.78×) | 1'606 (0.82×) | 8'509 (4.34×) | 2'830 (1.44×) | 1'962 | 8'755 (4.46×) | – | – | – |
| js-json | – | – | – | 408'454'740 (0.59×) | – | – | 336'752'349 (0.49×) | – | 358'915'158 (0.52×) | – | – | – | 4'946'815'847 (7.16×) | 690'986'673 | – | – | – | – |
| js-richards | – | – | – | 759'019'953 (0.58×) | – | – | 596'436'625 (0.46×) | – | 640'167'533 (0.49×) | – | – | – | 225'884'108'477 (172.41×) | 1'310'170'439 | – | – | – | – |
| js-splay | – | – | – | 355'620'882 (0.62×) | – | – | 286'613'966 (0.50×) | – | 307'212'499 (0.53×) | – | – | – | 41'870'069'608 (72.90×) | 574'370'438 | – | – | – | – |
| micro-call | 4'500'057 (0.07×) | 4'400'049 (0.07×) | 4'300'047 (0.07×) | 43'700'390 (0.73×) | 41'900'374 (0.70×) | 62'200'702 (1.03×) | 40'600'378 (0.68×) | 40'200'382 (0.67×) | 40'300'365 (0.67×) | 37'600'346 (0.63×) | 38'000'349 (0.63×) | 269'403'510 (4.48×) | 93'799'702 (1.56×) | 60'100'512 | 295'102'774 (4.91×) | 4'599'234 (0.08×) | 4'599'377 (0.08×) | 4'500'280 (0.07×) |
| micro-call_indirect | 11'272'626 (0.19×) | 10'822'623 (0.18×) | 10'122'616 (0.17×) | 60'276'444 (1.02×) | 57'124'272 (0.97×) | 84'178'910 (1.42×) | 55'928'590 (0.95×) | 54'752'513 (0.93×) | 56'326'418 (0.95×) | 52'324'253 (0.88×) | 51'774'255 (0.87×) | 306'579'560 (5.18×) | 91'368'127 (1.54×) | 59'176'574 | 261'205'183 (4.41×) | 7'425'705 (0.13×) | 7'225'143 (0.12×) | 6'373'380 (0.11×) |
| micro-float | 1'000'078 (0.14×) | 1'000'054 (0.14×) | 1'000'046 (0.14×) | 11'175'485 (1.61×) | 10'650'461 (1.54×) | 18'300'758 (2.64×) | 8'700'450 (1.26×) | 9'075'475 (1.31×) | 9'150'444 (1.32×) | 8'350'416 (1.21×) | 8'250'420 (1.19×) | 98'455'295 (14.22×) | 14'899'350 (2.15×) | 6'925'572 | 35'478'037 (5.12×) | 825'064 (0.12×) | 825'253 (0.12×) | 850'062 (0.12×) |
| micro-loop | 1'100'054 (0.10×) | 1'100'050 (0.10×) | 1'100'044 (0.10×) | 11'200'387 (0.98×) | 10'675'372 (0.93×) | 15'375'605 (1.34×) | 8'550'368 (0.75×) | 8'425'380 (0.73×) | 9'250'359 (0.81×) | 8'075'341 (0.70×) | 8'050'347 (0.70×) | 180'478'509 (15.73×) | 22'648'834 (1.97×) | 11'475'507 | 51'427'913 (4.48×) | 1'175'004 (0.10×) | 1'175'209 (0.10×) | 1'175'007 (0.10×) |
| micro-memory | 2'100'051 (0.15×) | 1'800'050 (0.13×) | 1'325'045 (0.09×) | 16'200'379 (1.15×) | 15'400'364 (1.09×) | 23'875'559 (1.69×) | 12'175'364 (0.86×) | 13'225'367 (0.94×) | 13'625'350 (0.96×) | 12'100'332 (0.86×) | 12'075'338 (0.85×) | 247'028'620 (17.49×) | 35'948'296 (2.54×) | 14'125'501 | 57'177'847 (4.05×) | 2'400'104 (0.17×) | 2'074'960 (0.15×) | 1'324'694 (0.09×) |
| micro-simd | – | – | – | 36'607'496 | 42'780'703 | 69'881'760 | 31'932'459 | 38'868'201 | 34'894'958 | 41'155'655 | 41'716'981 | 96'948'932 | – | – | – | 637'569 | – | – |
| shootout-ackermann | 16'645'132 (0.06×) | 16'645'136 (0.06×) | 16'645'125 (0.06×) | 140'783'562 (0.52×) | 134'548'025 (0.49×) | 191'466'654 (0.70×) | 132'118'595 (0.49×) | 127'953'857 (0.47×) | 130'028'547 (0.48×) | 121'015'146 (0.44×) | 122'747'540 (0.45×) | 1'143'526'547 (4.20×) | 400'365'216 (1.47×) | 272'313'854 | 1'556'500'040 (5.72×) | 18'377'596 (0.07×) | 18'379'880 (0.07×) | 18'374'194 (0.07×) |
| shootout-base64 | 197'766 (0.09×) | 199'757 (0.09×) | 187'719 (0.08×) | 2'258'229 (0.98×) | 2'255'148 (0.98×) | 3'207'332 (1.40×) | 1'572'174 (0.69×) | 1'656'939 (0.72×) | 1'855'661 (0.81×) | 1'719'729 (0.75×) | 1'717'078 (0.75×) | 35'975'494 (15.69×) | 6'171'772 (2.69×) | 2'292'749 | 11'350'692 (4.95×) | 222'431 (0.10×) | 220'588 (0.10×) | 191'026 (0.08×) |
| shootout-ctype | 3'575'038 (0.10×) | 3'325'036 (0.09×) | 2'825'037 (0.08×) | 29'625'325 (0.82×) | 29'225'321 (0.81×) | 46'600'512 (1.29×) | 20'950'326 (0.58×) | 22'500'324 (0.62×) | 24'625'304 (0.68×) | 22'525'299 (0.62×) | 22'475'305 (0.62×) | 484'002'560 (13.40×) | 98'699'317 (2.73×) | 36'125'477 | 190'302'492 (5.27×) | 3'874'020 (0.11×) | 3'726'040 (0.10×) | 2'825'116 (0.08×) |
| shootout-ed25519 | 5'872'675 (0.10×) | 5'417'788 (0.10×) | 4'923'053 (0.09×) | 56'348'788 (0.99×) | 54'330'734 (0.96×) | 84'619'217 (1.49×) | 45'655'922 (0.80×) | 49'116'753 (0.86×) | 49'419'852 (0.87×) | 45'363'322 (0.80×) | 45'421'773 (0.80×) | 625'632'678 (11.02×) | 116'554'198 (2.05×) | 56'792'740 | 207'800'631 (3.66×) | 7'409'920 (0.13×) | 6'861'596 (0.12×) | 5'738'218 (0.10×) |
| shootout-fib2 | 5'341'378 (0.06×) | 5'341'365 (0.06×) | 5'341'354 (0.06×) | 54'244'022 (0.62×) | 52'544'495 (0.60×) | 81'466'641 (0.93×) | 50'981'518 (0.58×) | 51'056'540 (0.58×) | 50'231'244 (0.57×) | 47'739'290 (0.54×) | 47'785'665 (0.54×) | 424'976'131 (4.85×) | 126'810'712 (1.45×) | 87'702'171 | 459'058'648 (5.23×) | 6'234'104 (0.07×) | 6'236'716 (0.07×) | 6'237'370 (0.07×) |
| shootout-gimli | 3'261 (0.13×) | 3'296 (0.14×) | 3'247 (0.13×) | 28'058 (1.15×) | 26'948 (1.11×) | 37'210 (1.53×) | 20'505 (0.84×) | 20'656 (0.85×) | 23'196 (0.95×) | 20'336 (0.84×) | 20'312 (0.84×) | 516'977 (21.27×) | 59'492 (2.45×) | 24'308 | 108'591 (4.47×) | 3'583 (0.15×) | 3'515 (0.14×) | 3'496 (0.14×) |
| shootout-heapsort | 5'751'691 (0.06×) | 5'741'695 (0.06×) | 4'224'554 (0.05×) | 48'685'911 (0.54×) | 47'239'449 (0.53×) | 77'619'163 (0.87×) | 38'851'154 (0.43×) | 41'278'001 (0.46×) | 41'674'442 (0.47×) | 36'861'024 (0.41×) | 36'738'324 (0.41×) | 895'346'908 (10.00×) | 171'123'528 (1.91×) | 89'570'004 | 545'700'418 (6.09×) | 7'327'827 (0.08×) | 7'038'049 (0.08×) | 4'548'973 (0.05×) |
| shootout-keccak | 7'219 (0.13×) | 7'218 (0.13×) | 7'214 (0.13×) | 72'557 (1.27×) | 68'445 (1.20×) | 114'905 (2.01×) | 48'468 (0.85×) | 53'423 (0.94×) | 59'863 (1.05×) | 51'206 (0.90×) | 51'204 (0.90×) | 1'108'217 (19.40×) | 158'610 (2.78×) | 57'130 | 198'028 (3.47×) | 10'250 (0.18×) | 10'264 (0.18×) | 10'232 (0.18×) |
| shootout-matrix | 14'209 (0.18×) | 10'309 (0.13×) | 6'540 (0.08×) | 83'994 (1.06×) | 75'924 (0.96×) | 127'057 (1.61×) | 68'487 (0.87×) | 73'066 (0.93×) | 70'696 (0.90×) | 62'072 (0.79×) | 61'972 (0.78×) | 1'253'493 (15.88×) | 151'444 (1.92×) | 78'950 | 289'878 (3.67×) | 19'232 (0.24×) | 17'322 (0.22×) | 10'456 (0.13×) |
| shootout-memmove | 25'783'606 (0.87×) | 25'732'006 (0.87×) | 25'648'682 (0.86×) | 28'856'964 (0.97×) | 28'723'628 (0.97×) | 17'662'253 (0.59×) | 27'983'722 (0.94×) | 27'930'372 (0.94×) | 28'436'987 (0.96×) | 28'236'978 (0.95×) | 28'170'336 (0.95×) | 73'262'014 (2.47×) | 33'954'406 (1.14×) | 29'712'039 | 37'747'771 (1.27×) | 25'836'694 (0.87×) | 25'789'142 (0.87×) | 25'716'612 (0.87×) |
| shootout-minicsv | 9'664 (0.09×) | 9'518 (0.08×) | 7'397 (0.07×) | 58'360 (0.52×) | 58'489 (0.52×) | 102'779 (0.91×) | 54'992 (0.49×) | 56'152 (0.50×) | 50'457 (0.45×) | 47'444 (0.42×) | 47'099 (0.42×) | 895'770 (7.97×) | 216'936 (1.93×) | 112'373 | 730'410 (6.50×) | 11'178 (0.10×) | 11'100 (0.10×) | 8'913 (0.08×) |
| shootout-nestedloop | 9'007'178 (0.07×) | 8'607'169 (0.07×) | 7'206'760 (0.06×) | 89'588'922 (0.70×) | 87'188'927 (0.68×) | 147'311'235 (1.16×) | 77'722'246 (0.61×) | 84'011'136 (0.66×) | 75'900'028 (0.60×) | 69'455'587 (0.54×) | 69'155'584 (0.54×) | 1'314'681'279 (10.31×) | 245'974'577 (1.93×) | 127'455'608 | 734'489'262 (5.76×) | 9'812'082 (0.08×) | 9'413'563 (0.07×) | 7'721'899 (0.06×) |
| shootout-random | 800'007 (0.13×) | 800'015 (0.13×) | 800'019 (0.13×) | 5'900'086 (0.93×) | 6'175'090 (0.97×) | 9'274'848 (1.45×) | 4'650'066 (0.73×) | 4'825'074 (0.76×) | 4'850'072 (0.76×) | 4'775'066 (0.75×) | 4'750'066 (0.75×) | 83'479'359 (13.09×) | 23'849'574 (3.74×) | 6'375'450 | 32'528'514 (5.10×) | 825'029 (0.13×) | 824'799 (0.13×) | 825'053 (0.13×) |
| shootout-ratelimit | 228'408 (0.09×) | 209'408 (0.08×) | 189'408 (0.07×) | 2'627'922 (1.00×) | 2'465'652 (0.94×) | 4'281'240 (1.63×) | 1'961'751 (0.75×) | 2'073'158 (0.79×) | 2'214'701 (0.84×) | 1'933'023 (0.73×) | 1'941'023 (0.74×) | 39'010'775 (14.83×) | 5'618'160 (2.14×) | 2'630'751 | 11'543'664 (4.39×) | 247'240 (0.09×) | 232'352 (0.09×) | 175'322 (0.07×) |
| shootout-seqhash | 12'334'758 (0.13×) | 11'308'338 (0.12×) | 10'869'444 (0.11×) | 110'707'608 (1.13×) | 103'788'528 (1.06×) | 235'491'103 (2.40×) | 79'301'776 (0.81×) | 82'039'815 (0.83×) | 92'045'444 (0.94×) | 79'314'388 (0.81×) | 79'270'074 (0.81×) | 1'566'602'472 (15.94×) | 183'761'449 (1.87×) | 98'258'320 | 561'715'638 (5.72×) | 13'009'932 (0.13×) | 12'594'220 (0.13×) | 10'713'860 (0.11×) |
| shootout-sieve | 402'382 (0.08×) | 394'189 (0.08×) | 313'542 (0.06×) | 2'477'921 (0.48×) | 2'441'457 (0.48×) | 4'945'040 (0.96×) | 2'291'242 (0.45×) | 2'485'651 (0.48×) | 2'094'011 (0.41×) | 1'926'086 (0.37×) | 1'899'773 (0.37×) | 41'028'687 (7.99×) | 11'620'335 (2.26×) | 5'137'043 | 34'079'707 (6.63×) | 472'440 (0.09×) | 464'067 (0.09×) | 350'814 (0.07×) |
| shootout-switch | 119'737 (0.08×) | 119'816 (0.08×) | 92'775 (0.06×) | 661'240 (0.43×) | 665'077 (0.43×) | 1'233'243 (0.80×) | 618'732 (0.40×) | 672'823 (0.44×) | 553'035 (0.36×) | 525'972 (0.34×) | 522'118 (0.34×) | 1'239'782'360 (805.93×) | 1'392'874'930 (905.45×) | 1'538'318 | 10'527'322 (6.84×) | 150'719 (0.10×) | 142'187 (0.09×) | 96'816 (0.06×) |
| shootout-xblabla20 | 13'467 (0.12×) | 12'391 (0.11×) | 11'900 (0.10×) | 119'833 (1.04×) | 113'182 (0.99×) | 191'636 (1.67×) | 86'521 (0.75×) | 92'848 (0.81×) | 100'044 (0.87×) | 86'819 (0.76×) | 86'758 (0.76×) | 2'019'006 (17.61×) | 237'171 (2.07×) | 114'680 | 425'758 (3.71×) | 14'895 (0.13×) | 14'058 (0.12×) | 12'373 (0.11×) |
| shootout-xchacha20 | 25'553 (0.12×) | 23'744 (0.11×) | 22'804 (0.11×) | 227'866 (1.05×) | 214'781 (0.99×) | 306'976 (1.42×) | 164'159 (0.76×) | 169'205 (0.78×) | 189'785 (0.88×) | 164'814 (0.76×) | 164'697 (0.76×) | 3'803'176 (17.55×) | 441'266 (2.04×) | 216'752 | 810'562 (3.74×) | 28'124 (0.13×) | 26'534 (0.12×) | 23'430 (0.11×) |


The flag table of every C and C++ build: `-O2` `-DNDEBUG` `-fno-lto` `-fPIE` `-U_FORTIFY_SOURCE` `-D_FORTIFY_SOURCE=3` `-fstack-protector-strong` `-fstack-clash-protection` `-fcf-protection` `-pie` `-Wl,-z,relro` `-Wl,-z,now` `/O2` `/Ob2` `/DNDEBUG` `/Gw` `/Gy` `/guard:cf` `/OPT:REF` `/OPT:ICF` `/CETCOMPAT`.

<!-- benchmark:end -->

### P5b-a cells (D20)

P5b's cells are gated one by one, not over the shootout (see *P5b's cells* under *The bar*). `Benchmark arm64`
writes this block into its artifact's copy of this page (`performance-arm64.md`), from
`instructions-arm64-p5b-a.json` (the counts, which decide) and `benchmark-arm64-p5b-a.json` (the wall clock, published).

<!-- benchmark:p5b-a:begin -->
Callgrind instruction count counted 2026-12-16 on aarch64, an iteration less none, by `scripts/benchmark.py instructions --cells p5b-a`. Wall clock measured 2026-12-16 on aarch64, 10 pairs per runner and guest, by `scripts/benchmark.py run --cells p5b-a`.

**P5b-a cells (D20)**: each cell's ratio, plus its A/A spread where it has one, below 1.00 over each bar's row; decided by callgrind instruction count on aarch64 alone, wall clock published beside it. 8 met, 0 missed, 0 unmeasured.

| cell | Wasmtime bar: isoline-compiled over wasmtime-p5b | Floor: isoline-compiled over isoline-interpreter-tailcall |
|---|---|---|
| tailcall-threaded-interpreter | met (0.9709) | met (0.1212) |
| tailcall-mutual | met (0.8147) | met (0.0789) |
| callref-dispatch | met (0.9202) | met (0.0985) |
| wide-bignum-mul | met (0.8164) | met (0.1149) |

| guest (callgrind instruction count) | isoline-compiled | wasmtime-p5b | isoline-interpreter-tailcall |
|---|---:|---:|---:|
| tailcall-threaded-interpreter | 5'971'776 | 6'150'823 | 49'265'681 |
| tailcall-mutual | 2'634'006 | 3'233'229 | 33'383'154 |
| callref-dispatch | 3'216'763 | 3'495'597 | 32'674'006 |
| wide-bignum-mul | 29'896 | 36'619 | 260'285 |

Wall clock, published: each bar's ratio.

| cell | Wasmtime bar | Floor |
|---|---:|---:|
| tailcall-threaded-interpreter | 0.9660 +0.1 % A/A | 0.1306 +0.2 % A/A |
| tailcall-mutual | 1.0266 +0.0 % A/A | 0.1272 +0.0 % A/A |
| callref-dispatch | 1.1374 +0.1 % A/A | 0.1697 +0.5 % A/A |
| wide-bignum-mul | 0.8734 +0.3 % A/A | 0.0694 +0.1 % A/A |

| guest (wall clock) | isoline-compiled | wasmtime-p5b | isoline-interpreter-tailcall |
|---|---:|---:|---:|
| tailcall-threaded-interpreter | 631 µs (N 1582) | 653 µs (N 1536) | 4.83 ms (N 209) |
| tailcall-mutual | 446 µs (N 2231) | 435 µs (N 2262) | 3.51 ms (N 286) |
| callref-dispatch | 587 µs (N 1698) | 516 µs (N 1926) | 3.46 ms (N 288) |
| wide-bignum-mul | 1.78 µs (N 557660) | 2.04 µs (N 485237) | 25.6 µs (N 37782) |

| runner | worst A/A spread | verdict |
|---|---:|---|
| isoline-compiled | 0.06 % | ok |
| isoline-interpreter-tailcall | 0.49 % | ok |
| wasmtime-p5b | 0.30 % | ok |

<!-- benchmark:p5b-a:end -->

**x86-64 (2026-12-17): all four Wasmtime cells met by count.** Isoline compiled over Wasmtime 50.0.3 on the reference
machine at master `f56cc48b`, 12 pairs (#81 and #396), the A/A spread beside the time. Three take more time than
Wasmtime's code though they take fewer instructions; #396 follows that up.

| cell | instructions | wall clock |
|---|---:|---:|
| tailcall-threaded-interpreter | 0.9916 | 1.1023 +0.1 % |
| tailcall-mutual | 0.8390 | 1.0016 +0.1 % |
| callref-dispatch | 0.9690 | 1.0580 +0.1 % |
| wide-bignum-mul | 0.8375 | 0.9755 +0.4 % |

### P5b-b cells (D20)

The exception-handling guests on arm64: `eh-deep-throw`, `eh-no-throw` (the normal-path cost of a `try_table`
that never catches) and the C++ exnref guest `eh-cxx-expressions`. `Benchmark arm64` writes this block into its
artifact's copy of this page (`performance-arm64.md`), from `instructions-arm64-p5b-b.json` (the counts,
which decide) and `benchmark-arm64-p5b-b.json` (the wall clock, published).

<!-- benchmark:p5b-b:begin -->
Callgrind instruction count counted 2026-12-16 on aarch64, an iteration less none, by `scripts/benchmark.py instructions --cells p5b-b`. Wall clock measured 2026-12-17 on aarch64, 10 pairs per runner and guest, by `scripts/benchmark.py run --cells p5b-b`.

**P5b-b cells (D20)**: each cell's ratio, plus its A/A spread where it has one, below 1.00 over each bar's row; decided by callgrind instruction count on aarch64 alone, wall clock published beside it. 6 met, 0 missed, 0 unmeasured.

| cell | Wasmtime bar: isoline-compiled over wasmtime-p5b | Floor: isoline-compiled over isoline-interpreter-tailcall |
|---|---|---|
| eh-deep-throw | met (0.4619) | met (0.4802) |
| eh-no-throw | met (0.8493) | met (0.1457) |
| eh-cxx-expressions | met (0.6672) | met (0.3004) |

| guest (callgrind instruction count) | isoline-compiled | wasmtime-p5b | isoline-interpreter-tailcall |
|---|---:|---:|---:|
| eh-deep-throw | 2'718'842 | 5'886'701 | 5'662'006 |
| eh-no-throw | 2'920'052 | 3'438'192 | 20'040'693 |
| eh-cxx-expressions | 1'495'148 | 2'240'852 | 4'977'367 |

Wall clock, published: each bar's ratio.

| cell | Wasmtime bar | Floor |
|---|---:|---:|
| eh-deep-throw | 0.4903 +0.0 % A/A | 0.4739 +0.9 % A/A |
| eh-no-throw | 0.5771 +0.1 % A/A | 0.1298 +0.4 % A/A |
| eh-cxx-expressions | 0.6208 +0.2 % A/A | 0.2554 +0.2 % A/A |

| guest (wall clock) | isoline-compiled | wasmtime-p5b | isoline-interpreter-tailcall |
|---|---:|---:|---:|
| eh-deep-throw | 276 µs (N 3549) | 562 µs (N 1773) | 582 µs (N 1706) |
| eh-no-throw | 233 µs (N 4259) | 403 µs (N 2431) | 1.79 ms (N 554) |
| eh-cxx-expressions | 146 µs (N 6710) | 236 µs (N 4199) | 573 µs (N 1723) |

| runner | worst A/A spread | verdict |
|---|---:|---|
| isoline-compiled | 0.16 % | ok |
| isoline-interpreter-tailcall | 0.90 % | ok |
| wasmtime-p5b | 0.22 % | ok |

<!-- benchmark:p5b-b:end -->

**x86-64 (2026-12-17): all three Wasmtime cells met.** Isoline compiled over Wasmtime 50.0.3 on the reference machine at
master `f56cc48b` (#89).

| cell | instructions | wall clock |
|---|---:|---:|
| eh-deep-throw | 0.440 | 0.447 |
| eh-no-throw | 0.850 | 0.734 |
| eh-cxx-expressions | 0.659 | 0.551 |

### P5b-c cells (D20, D28)

The SIMD guests on arm64. `Benchmark arm64` writes this block into its artifact's copy of this page
(`performance-arm64.md`), from `instructions-arm64-p5b-c.json` (the counts, which decide) and
`benchmark-arm64-p5b-c.json` (the wall clock, published). D28's x86-64 cells, at the AVX2 and AVX-512 tiers, are
counted on the reference machine: callgrind where it runs both sides, Intel SDE's `-icount` where it does not
(`docs/design/rulings/p5b/2026-12-13-avx512-cells-counted-by-sde.md`).

**arm64 (2026-12-17): all 13 Wasmtime cells met.** The block below is `Benchmark arm64` run
[49934520863](https://github.com/contour-terminal/isoline/actions/runs/49934520863) at master `176afc48`, committed with its
raw counts and times in `benchmarks/results/2026-12-17/` (`provenance.txt` the head and the run). The cells are decided by
callgrind instruction count (`docs/design/rulings/p5b/2026-12-14-arm64-cells-counted-by-instructions.md`); the wall clock
is published beside it. The worst cell is `sightglass-intgemm-simd` at 0.8687, after #361's cut of its checksum loops
(0.8913 before it, in `benchmarks/results/2026-12-15/`).

<!-- benchmark:p5b-c:begin -->
Callgrind instruction count counted 2026-12-16 on aarch64, an iteration less none, by `scripts/benchmark.py instructions --cells p5b-c`. Wall clock measured 2026-12-17 on aarch64, 10 pairs per runner and guest, by `scripts/benchmark.py run --cells p5b-c`.

**P5b-c cells (D20, D28)**: each cell's ratio, plus its A/A spread where it has one, below 1.00 over each bar's row; decided by callgrind instruction count on aarch64 alone, wall clock published beside it. 26 met, 0 missed, 0 unmeasured.

| cell | Wasmtime bar: isoline-compiled over wasmtime-p5b | Floor: isoline-compiled over isoline-interpreter-tailcall |
|---|---|---|
| simd-convert-unsigned | met (0.7460) | met (0.0176) |
| simd-fir | met (0.6820) | met (0.0871) |
| simd-i64-arith | met (0.7824) | met (0.0896) |
| simd-i8-shift | met (0.7416) | met (0.0271) |
| simd-mandelbrot | met (0.6974) | met (0.0345) |
| simd-matmul-f32 | met (0.6160) | met (0.0526) |
| simd-memchr | met (0.7146) | met (0.0878) |
| simd-popcount | met (0.7887) | met (0.0545) |
| simd-relaxed-dot | met (0.8575) | met (0.0716) |
| simd-relaxed-madd | met (0.7572) | met (0.0365) |
| simd-transpose-shuffle | met (0.8318) | met (0.0134) |
| sightglass-blake3-simd | met (0.8141) | met (0.0125) |
| sightglass-intgemm-simd | met (0.8687) | met (0.0241) |

| guest (callgrind instruction count) | isoline-compiled | wasmtime-p5b | isoline-interpreter-tailcall |
|---|---:|---:|---:|
| simd-convert-unsigned | 32'867 | 44'055 | 1'870'735 |
| simd-fir | 705'653 | 1'034'627 | 8'097'922 |
| simd-i64-arith | 30'817 | 39'386 | 344'068 |
| simd-i8-shift | 65'634 | 88'502 | 2'423'840 |
| simd-mandelbrot | 491'890 | 705'335 | 14'255'969 |
| simd-matmul-f32 | 602'847 | 978'596 | 11'460'434 |
| simd-memchr | 191'303 | 267'697 | 2'177'806 |
| simd-popcount | 61'530 | 78'013 | 1'129'625 |
| simd-relaxed-dot | 28'722 | 33'494 | 401'418 |
| simd-relaxed-madd | 71'255 | 94'102 | 1'954'198 |
| simd-transpose-shuffle | 16'594 | 19'950 | 1'235'020 |
| sightglass-blake3-simd | 382'708 | 470'117 | 30'583'559 |
| sightglass-intgemm-simd | 7'994'291 | 9'202'132 | 332'136'610 |

Wall clock, published: each bar's ratio.

| cell | Wasmtime bar | Floor |
|---|---:|---:|
| simd-convert-unsigned | 0.8596 +0.3 % A/A | 0.0275 +0.0 % A/A |
| simd-fir | 0.6094 +0.1 % A/A | 0.0580 +0.1 % A/A |
| simd-i64-arith | 0.7849 +0.2 % A/A | 0.0868 +0.0 % A/A |
| simd-i8-shift | 0.9192 +0.0 % A/A | 0.0263 +0.1 % A/A |
| simd-mandelbrot | 0.8389 +0.1 % A/A | 0.0754 +0.0 % A/A |
| simd-matmul-f32 | 0.5935 +0.0 % A/A | 0.0346 +0.0 % A/A |
| simd-memchr | 0.7854 +0.1 % A/A | 0.0772 +0.0 % A/A |
| simd-popcount | 0.7987 +0.0 % A/A | 0.0360 +0.1 % A/A |
| simd-relaxed-dot | 0.7743 +0.1 % A/A | 0.0506 +0.1 % A/A |
| simd-relaxed-madd | 0.7978 +0.0 % A/A | 0.0359 +0.3 % A/A |
| simd-transpose-shuffle | 0.7882 +0.1 % A/A | 0.0100 +0.1 % A/A |
| sightglass-blake3-simd | 0.8238 +0.0 % A/A | 0.0270 +0.1 % A/A |
| sightglass-intgemm-simd | 0.8995 +0.0 % A/A | 0.0254 +0.1 % A/A |

| guest (wall clock) | isoline-compiled | wasmtime-p5b | isoline-interpreter-tailcall |
|---|---:|---:|---:|
| simd-convert-unsigned | 3.51 µs (N 282871) | 4.09 µs (N 243451) | 128 µs (N 7723) |
| simd-fir | 39.6 µs (N 25146) | 65 µs (N 15224) | 683 µs (N 1461) |
| simd-i64-arith | 2.23 µs (N 447731) | 2.84 µs (N 352775) | 25.6 µs (N 38854) |
| simd-i8-shift | 5.27 µs (N 188894) | 5.74 µs (N 176169) | 200 µs (N 4987) |
| simd-mandelbrot | 79.5 µs (N 12505) | 94.8 µs (N 10264) | 1.05 ms (N 944) |
| simd-matmul-f32 | 33.7 µs (N 29597) | 56.7 µs (N 17667) | 972 µs (N 1030) |
| simd-memchr | 16.4 µs (N 60348) | 20.9 µs (N 48017) | 212 µs (N 4688) |
| simd-popcount | 4.17 µs (N 238412) | 5.22 µs (N 193798) | 116 µs (N 8617) |
| simd-relaxed-dot | 1.57 µs (N 636285) | 2.02 µs (N 496922) | 31 µs (N 32373) |
| simd-relaxed-madd | 5.73 µs (N 174060) | 7.19 µs (N 141731) | 160 µs (N 6264) |
| simd-transpose-shuffle | 917 ns (N 1077131) | 1.16 µs (N 847076) | 92.1 µs (N 10839) |
| sightglass-blake3-simd | 65.1 µs (N 15445) | 79 µs (N 12630) | 2.41 ms (N 416) |
| sightglass-intgemm-simd | 683 µs (N 1464) | 759 µs (N 1349) | 26.9 ms (N 38) |

| runner | worst A/A spread | verdict |
|---|---:|---|
| isoline-compiled | 0.06 % | ok |
| isoline-interpreter-tailcall | 0.35 % | ok |
| wasmtime-p5b | 0.29 % | ok |

<!-- benchmark:p5b-c:end -->

**x86-64 (D28).** Isoline compiled over Wasmtime 50.0.3 at the same tier, on the reference machine. All 26 cells are met.

- **AVX2 instructions:** callgrind's, at master `f56cc48b` (#104, 2026-12-17).
- **AVX-512 instructions:** Intel SDE `-icount`'s, which decide that tier
  (`docs/design/rulings/p5b/2026-12-13-avx512-cells-counted-by-sde.md`), at master `b139c613` (#104, 2026-12-14).
- **Wall clock:** at master `f56cc48b`, 12 pairs, the machine idle, with the A/A spread. This CPU runs the AVX-512 tier,
  so the AVX2 tier has no time of its own.
- **Spills:** the instructions in the generated code that store to and reload from a spill slot, in brackets those that move
  a vector register (static counts, explicit bounds checks). `micro-simd`, the 14th SIMD guest, spills nothing at either
  tier; it is no cell of the gate.

| cell | AVX2 instructions | AVX-512 instructions (SDE) | wall clock (AVX-512) | spills, AVX2 | spills, AVX-512 |
|---|---:|---:|---:|---:|---:|
| simd-convert-unsigned | 0.876 | 0.597 | 0.4759 +0.1 % | 1 (1) / 1 (1) | 1 (1) / 1 (1) |
| simd-fir | 0.672 | 0.773 | 0.3766 +0.2 % | 1 (1) / 1 (1) | 1 (1) / 1 (1) |
| simd-i64-arith | 0.831 | 0.688 | 0.2548 +0.1 % | 1 (1) / 1 (1) | 1 (1) / 1 (1) |
| simd-i8-shift | 0.855 | 0.712 | 0.5368 +0.3 % | 1 (1) / 1 (1) | 1 (1) / 1 (1) |
| simd-mandelbrot | 0.905 | 0.904 | 0.5966 +0.1 % | 0 / 0 | 0 / 0 |
| simd-matmul-f32 | 0.522 | 0.754 | 0.3758 +0.1 % | 0 / 0 | 0 / 0 |
| simd-memchr | 0.729 | 0.724 | 0.5337 +1.4 % | 1 (0) / 2 (0) | 1 (0) / 2 (0) |
| simd-popcount | 0.788 | 0.742 | 0.3762 +0.1 % | 0 / 0 | 0 / 0 |
| simd-relaxed-dot | 0.729 | 0.773 | 0.4748 +0.2 % | 1 (1) / 1 (1) | 1 (1) / 1 (1) |
| simd-relaxed-madd | 0.859 | 0.918 | 0.7841 +0.1 % | 24 (24) / 14 (14) | 24 (24) / 14 (14) |
| simd-transpose-shuffle | 0.825 | 0.916 | 0.5746 +0.2 % | 3 (1) / 5 (1) | 3 (1) / 5 (1) |
| sightglass-blake3-simd | 0.946 | 0.701 | 0.7610 +0.1 % | 346 (98) / 501 (173) | 295 (47) / 415 (87) |
| sightglass-intgemm-simd | 0.847 | 0.866 | 0.8449 +0.1 % | 180 (0) / 236 (0) | 180 (0) / 236 (0) |

## Threads

Shared memories, atomics and waits ([threads.md](threads.md)) are held to bars of their own, P4's bar shape
applied to the threads rows. Their guests are hand-written `.wat` kernels in `benchmarks/sources/threads/`,
small and licence-free, built by Isoline's own text format.

**The interpreter bar (P21a, blocking).** The fast interpreter, each shipped dispatch, strictly below WAMR's
fast interpreter built with shared memory (`WAMR_BUILD_SHARED_MEMORY=1`) on each blocking single-agent row,
ratio plus A/A spread. Single-agent rows are measured by instructions, as the shootout's are; threaded rows by
wall-clock time (the median of P4's repetitions, with the A/A spread), since instructions summed over threads
say nothing of latency or contention. Rows with several agents are blocking only where WAMR's embedding API can
give instances on several threads one shared memory; otherwise they are published with Isoline's figures alone.

| Row | Agents | Measures | Metric | Role | Ratio over WAMR |
|---|---|---|---|---|---|
| `atomic-counter` | 1 | an uncontended `i32.atomic.rmw.add` loop | instructions | blocking | 0.293 / 0.255 / 0.281 (tail-call / threaded / switch): met |
| `atomic-cas-loop` | 1 | a compare-exchange loop | instructions | blocking | 0.278 / 0.244 / 0.271: met |
| `atomic-load-acquire-loop` | 1 | atomic loads in a loop | instructions | blocking | 0.333 / 0.309 / 0.349: met |
| `shared-array-sum` | 1 | plain loads of a shared memory: the bound read at every access | instructions | blocking | 0.562 / 0.570 / 0.614: met |
| `shared-memory-copy` | 1 | `memory.copy` of a shared memory: the shared copy kernel | instructions | blocking | 0.115 / 0.116 / 0.116: met |
| `shared-memory-copy-backward` | 1 | an overlapping copy whose destination lies above its source | instructions | blocking | 0.954 / 0.959 / 0.962: met |
| `shared-memory-fill` | 1 | `memory.fill` of a shared memory: the shared fill kernel | instructions | blocking | added in P21b, after this run: not in it |
| `unshared-atomics` | 1 | atomics on an unshared memory, lowered as plain accesses | instructions | blocking | 0.489 / 0.437 / 0.495: met |
| `wait-notify-pingpong` | 2 | the round trip of a wait woken by a notify | wall clock | blocking | 0.926 / 0.861 (A / B, 101 runs a pass), A/A spread 5.2 %: **met** (P4's 2 % rule alone could not decide it; Isoline's slower pass median 45.91 ms is below WAMR's faster pass median 49.60 ms by 7.4 %, more than its own 5.2 % spread, and below WAMR at every quartile of both passes) |
| `spsc-ring` | 2 | a single-producer, single-consumer ring | wall clock | blocking | 0.132 / 0.130 (A / B), A/A spread 1.9 %: met |
| `contended-counter` | 4 | one counter, every agent adding | wall clock | published | 0.095 / 0.095 (A / B) |
| `spinlock-handoff` | 4 | a spinlock passed among the agents | wall clock | published | 0.116 / 0.115 (A / B) |

The contended rows are published only: their time measures the cache-coherence fabric more than the engine,
and their spread is too wide for a bar. Wasmtime 50.0.3, with threads and shared memory on, is the compiled
engine's bar (below), not the interpreter's.

**These interpreter counts predate the start subtraction.** They are P21a's whole-process counts. Since P21b,
`benchmark.py threads` subtracts each column's start from every instruction column, the count of
`benchmarks/sources/threads/start.wat`, an agent that returns at once, so a re-measured interpreter row reads
about 3.4 M instructions lower than the table above. The ratios over WAMR were not re-measured.

**The compiled bar (P21b, blocking).** The compiled engine against Wasmtime 50.0.3 with threads and shared
memory on, both with explicit bounds checks (Wasmtime's runner with `signals-based-traps=n`), on each blocking
row: a row is met where its ratio plus its A/A spread is below 1.00 (P4's rule). The columns are
`isoline-compiled` over `wasmtime-explicit`, and on arm64 also `isoline-compiled-llsc` (the host's features
without LSE) over `wasmtime-explicit-nolse` (Cranelift's `has_lse=false`), so that each pair runs the same
instruction class. Both bars block, as the interpreter's does:

- **Instructions** for the single-agent rows: callgrind over the whole process, less each column's start
  (Isoline 3.89 M and Wasmtime 5.66 M on x86-64, 2.78 M and 4.89 M on arm64). The counts are deterministic, so
  their A/A spread is 0 or close to it. On x86-64 valgrind hides AVX-512 from CPUID, so callgrind counts the
  AVX2 bulk kernels on both sides; the copy and fill rows are therefore also timed.
- **Wall clock** for the rows with several agents: the median of the runs of a pass, over two passes (31 for
  `wait-notify-pingpong`), whose spread is the A/A.

x86-64 is measured on the reference machine (AMD Ryzen 9 9950X3D, Zen 5; single-agent rows on core 6,
threaded rows under `taskset -c 6,22`); arm64 natively on GitHub's free `ubuntu-24.04-arm` runner (a
Neoverse-N2 with LSE) by `.github/workflows/benchmark-threads-arm64.yml`, triggered by `workflow_dispatch` or a
`bench-threads-arm64/*` tag. Each figure is from the final bar (2026-12-09), measured on the integrated tree,
taken from its run's JSON; the run is named below each table. Since that tree the code has changed only by
arm64's fill kernel, whose row was measured on its own tree, so the figures hold for the code as merged.

The **guard pages** column is information only (D13): the compiled engine's guard-page layouts have no
threads column in `benchmark.py` yet, so no row has an Isoline figure there (—). The one guard-page figure
measured is Wasmtime's own default, guard pages, on `shared-array-sum` (x86-64, one pass): 158,782,000
instructions, which Isoline's explicit checks beat too (158,480,000 then, 0.998).

*x86-64:*

| Row | Agents | Metric | Isoline | Wasmtime | Ratio | A/A | Verdict | Guard pages |
|---|---|---|---|---|---|---|---|---|
| `atomic-counter` | 1 | instructions | 70,420,508 | 80,574,701 | 0.874 | 0 | met | — |
| `atomic-cas-loop` | 1 | instructions | 130,718,304 | 190,966,028 | 0.685 | 0 | met | — |
| `atomic-load-acquire-loop` | 1 | instructions | 170,550,327 | 220,813,882 | 0.772 | 0 | met | — |
| `shared-array-sum` | 1 | instructions | 158,567,031 | 222,120,178 | 0.714 | 0 | met | — (Wasmtime: 158,782,000) |
| `shared-memory-copy` | 1 | instructions | 656,920,140 | 657,468,996 | 0.999 | 0 | met | — |
| | | wall clock | 4.941 ms | 7.328 ms | 0.674 | | (information) | |
| `shared-memory-copy-backward` | 1 | instructions | 86.68 M | 95.31 M | 0.909 | 0 | met | — |
| | | wall clock | 3.504 ms | 3.470 ms | 1.010 | | **exception** (below) | |
| `shared-memory-fill` | 1 | instructions | 55.37 M | 985.38 M | 0.056 | 0 | met | — |
| | | wall clock | 3.225 ms | 3.205 ms | 1.006 | | (information) | |
| `unshared-atomics` | 1 | instructions | 70,488,652 | 80,550,603 | 0.875 | 0 | met | — |
| `wait-notify-pingpong` | 2 | wall clock | 49.56 ms | 47.51 ms | 1.043 | 26.1 % | **exception** (below) | — |
| `spsc-ring` | 2 | wall clock | 20.31 ms | 25.32 ms | 0.802 | 2.6 % | met | — |
| `contended-counter` | 4 | wall clock | 51.08 ms | 51.56 ms | 0.991 | 0.3 % | published | — |
| `spinlock-handoff` | 4 | wall clock | 31.09 ms | 14.34 ms | 2.169 | 29.2 % | published | — |

Runs: the final bar of 2026-12-09, the box at load average 16–24 from other builds. The single-agent rows by
callgrind, two passes on core 6, and by wall clock over five passes of 10 runs on core 6 with the columns'
order alternated, on the host's `Evex512` tier: the copy-backward row was slower in 4 of the 5.
`shared-memory-fill` also by `perf stat -e instructions:u`, which sees the `Evex512` tier: 28.3 M against
29.2 M, 0.970. The threaded rows two passes of 10 runs under `taskset -c 6,22`; `spsc-ring` also over 20 passes
with the order alternated, 0.856, no pass slower. `wait-notify-pingpong` over 31 passes at `parkSpin` 0 (1.043),
and over 31 passes with the order alternated (1.043, 25 of them slower).

*arm64 (Neoverse-N2):*

| Row | Agents | Metric | LSE: ratio (A/A) | LL/SC: ratio (A/A) | Verdict | Guard pages |
|---|---|---|---|---|---|---|
| `atomic-counter` | 1 | instructions | 0.9983 (0.02 %) | 0.9987 (0.02 %) | met | — |
| `atomic-cas-loop` | 1 | instructions | 0.9989 (0.02 %) | 0.9997 (0.02 %) | met | — |
| `atomic-load-acquire-loop` | 1 | instructions | 0.904 (0.01 %) | 0.904 (0) | met | — |
| `shared-array-sum` | 1 | instructions | 0.940 (0.01 %) | 0.940 (0.01 %) | met | — |
| `shared-memory-copy` | 1 | instructions | 0.791 (0) | 0.791 (0.03 %) | met | — |
| `shared-memory-copy-backward` | 1 | instructions | 0.694 (0.01 %) | 0.694 (0) | met | — |
| `shared-memory-fill` | 1 | instructions | 0.797 (0.07 %) | 0.797 (0.07 %) | met | — |
| `unshared-atomics` | 1 | instructions | 1.282 (0) | 0.899 (0) | LL/SC met; LSE an **exception** (below) | — |
| `wait-notify-pingpong` | 2 | wall clock | 0.994 (3.2 %) | 0.993 (3.9 %) | **at parity**: an **exception** (below) | — |
| `spsc-ring` | 2 | wall clock | 1.022 (36 %) | 1.027 (28 %) | **exception** (below) | — |
| `contended-counter` | 4 | wall clock | 0.997 (3.5 %) | 1.075 (9.8 %) | published | — |
| `spinlock-handoff` | 4 | wall clock | 1.120 (13.2 %) | 1.021 (8.6 %) | published | — |

Runs: every row but `shared-memory-fill` in run 48250959800, on the integrated tree. The single-agent rows two
passes (`atomic-counter` 70,430,880 against 70,552,128 instructions with LSE, 100,444,898 against 100,578,898
with LL/SC); the published rows two passes of 10 runs; `wait-notify-pingpong` 31 passes at `parkSpin` 0 (243.01
against 244.49 ms with LSE, 242.90 against 244.69 ms with LL/SC; two passes read 1.000 and 0.994); `spsc-ring`
40 passes, the order of its four columns rotated, each figure the median of the passes' ratios (two
passes in the same run read 0.964 and 1.039). `shared-memory-fill` in run 48257962997, on arm64's fill kernel:
50.84 M against 63.79 M instructions with LSE, 50.85 M against 63.82 M with LL/SC, where the relaxed steps
before it took 2,953.8 M (46.3); the other single-agent rows read the same there as in 48250959800, to within
0.0005. A/A spreads of the single-agent rows are the larger of the two columns' passes.

**The documented exceptions.** Each row below misses `ratio + A/A < 1.00` with its reason; the owner accepted
each (2026-12-08 and 2026-12-09), and further work on each is tracked in
[isoline#65](https://github.com/contour-terminal/isoline/issues/65).

- **arm64 `unshared-atomics` with LSE: 1.28 by instructions (1.42 when the owner ruled), 2.25× faster by wall
  clock.** An atomic on an unshared memory runs as a plain access (*Atomics on an unshared memory*,
  [threads.md](threads.md#the-memory-model)), so Isoline emits `ldr; add; str`, where Wasmtime keeps `ldaddal`.
  The plain form takes more instructions and runs faster: 17.94 ms against Wasmtime's 40.33 ms (three passes
  of 15 runs each, all within 0.02 ms). The only form that nears the instruction bar, a relaxed `stadd`, read
  1.140 and ran 38.59 ms, 2.15× slower than plain, and still missed. The instruction metric rewards the slower
  code here, so wall clock decides this row (owner, 2026-12-08). The LL/SC column, where Wasmtime also loops,
  is met.
- **`wait-notify-pingpong`: at parity on arm64 (0.993–0.994), about 1.04 on x86-64.** With `parkSpin` 0, the
  default, both engines block in the futex at every round trip: every wait blocks once, in each engine. On
  arm64 Isoline's median is below Wasmtime's, and the row misses only by its run-to-run spread (3–4 %). On
  x86-64 the ratio follows the machine's load, not the code: over 214 passes with the columns' order rotated it
  read 1.049 at load average below 10, 1.078 at 10–20 and 0.979 at 20 and above, where longer wake-ups dilute
  the difference (the 0.99 first recorded here was measured on a box at load 37). What remains on a quiet
  machine is Isoline's user path from the stub to the futex (the memory lookup, the poll, the stripe lock and
  the park): about 900 instructions per wait and notify against Wasmtime's 675, some 225 on the critical path
  of a hand-over of about 1.2 µs. With `parkSpin` at 256 the row runs about 20× faster (0.051 with LSE and
  0.048 with LL/SC on arm64), which is why the spin is the embedder's to choose
  ([threads.md](threads.md#waiting-and-notifying)).
- **x86-64 `shared-memory-copy-backward`: 1.010 by wall clock, the instructions met (0.909).** Per call the
  copy is cheaper than Wasmtime's (128 B: 3.39 against 3.70 ns), and the kernel alone ties glibc's `memmove`
  (3.215 against 3.214 ms in one process). The residual follows the benchmark's shape: the guest's byte store
  to the copy's first source byte, just before the copy, a store-to-load forwarding interaction with the
  copy's first wide load. With that store moved elsewhere the row ties, 0.999.
- **arm64 `spsc-ring`: at parity with LSE, about 3 % slower with LL/SC.** Over 40 passes with the columns'
  order rotated, Isoline was slower in 25 with LSE (sign test p = 0.15: parity, the passes' ratios
  0.96–1.09 between their quartiles) and in 30 with LL/SC (p = 0.002, the pre-LSE fallback). The free
  runner's A/A spread over those passes, 22–36 % on every column, Wasmtime's included, puts `ratio + A/A`
  below 1.00 out of reach for any row within about 10 % of parity; the swings of earlier rounds, 0.90 to
  1.24, were that noise around these two values. Isoline runs 1.078 when it goes first in a pass and
  0.99–1.02 otherwise, which the rotation balances.

**No regression without threads.** The rows without shared memories must not regress against
`benchmarks/baseline-instructions.json` by P4's noise rule: what "an unshared memory pays nothing" means in
numbers. Result: met. No kernel went up against the baseline on any dispatch (tail-call: 20 kernels moved, every
one down, from -1.0 % to -12.1 %; switch and threaded: 51 moved, every one down), before and after the inline
atomics. P21b holds the compiled engine to the same rule, on explicit checks and on both guard-page layouts
(`benchmark.py instructions --compare`): nothing went up, and 15 rows went down by 1.06 % to 4.84 %, from the
loop rotation, the loop constants and the shorter poll (shootout-minicsv −3.2 %, −4.8 % on guard parity;
xchacha20 −2.5 %; host-to-guest-call −2.8 %).

**`Wait.interruptLatencyP99`.** The time from `Store::interrupt()` to the end of a guest's parked
`memory.atomic.wait`, over 1,000 rounds on real threads, for each wake seam of `ParkWakeTable` and for the
slice fallback (`EngineConfig::waitInterruptSlice`, 1 ms). The requirement (spec §7) is **p99 ≤ 10 ms** on
each; the Release performance job measures it.

| Wait environment | p50 | p99 | Requirement |
|---|---|---|---|
| `futex` (Linux) | 3.0 us | 13.3 us | p99 ≤ 10 ms |
| `eventfd` (Linux) | 3.9 us | 27.3 us | p99 ≤ 10 ms |
| `pipe` (POSIX) | 4.3 us | 12.1 us | p99 ≤ 10 ms |
| slices of 1 ms (every host) | 52.3 us | 82.1 us | p99 ≤ 10 ms |

## JavaScript guests

`js-splay`, `js-richards` and `js-json` are QuickJS-ng 0.18.0 compiled to WebAssembly with one benchmark
each: Octane's Splay (at 2000 nodes, a quarter of its tree) and Richards, and a JSON round trip of 400 rows
([javascript-guests.md](javascript-guests.md)). A heavier and branchier workload than the shootout kernels: a
bytecode interpreter's dispatch loop and a garbage collector, running inside Isoline's. They are **information
only**: the `javascript` group of `GUEST_GROUPS` in `scripts/benchmark.py`, never in the bar, which stays the
shootout's, and run only where `--guests` names them, so a default or `--pinned-n` run is unchanged:

<!-- command: examples/website/commands/performance.sh#javascript -->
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

## Garbage collection

P20's bars (its plan's D13) are counted on the ten GC kernels of [The guests](#the-guests), with callgrind's
instructions on the reference machine (x86-64):

- **`p20a-gc`, merge-blocking for P20a:** `isoline-interpreter-tailcall` strictly below `wamr-gc` (the pinned WAMR's
  fast interpreter built with `WAMR_BUILD_GC=1`, its GC heap 1 GiB) on every kernel;
- **`p20b-gc`, merge-blocking for P20b:** `isoline-compiled` at most `wasmtime-gc` (Wasmtime 50.0.3's default
  collector, its copying one) plus the A/A spread;
- `wasmtime-gc-null`, Wasmtime's null collector, is published as information, as Isoline's own
  `CollectorKind::None` would be;
- the non-GC rows must not regress: `benchmarks/baseline-instructions.json` within P4's noise rule.

<!-- command: examples/website/commands/performance.sh#p20a-gc -->
```sh
python3 -I scripts/benchmark.py build
python3 -I scripts/benchmark.py instructions --cells p20a-gc
python3 -I scripts/benchmark.py run --cells p20a-gc
```

**The P20a gate, on the reference machine** (callgrind, `benchmark.py gate --cells p20a-gc` at `7265bd0a`, each
tree built by `benchmark.py build --builds clang`): every kernel strictly below `wamr-gc`, the gate's exit 0.

| kernel | `isoline-interpreter-tailcall` / `wamr-gc` |
|---|---|
| `gc-array-copy` | 0.899 |
| `gc-struct-fields` | 0.857 |
| `gc-vtable-dispatch` | 0.776 |
| `gc-i31` | 0.772 |
| `gc-binary-trees` | 0.716 |
| `gc-casts` | 0.632 |
| `gc-linked-list` | 0.627 |
| `gc-packed-strings` | 0.512 |
| `gc-array-sum` | 0.487 |
| `gc-large-retained-heap` | 0.370 |

The non-GC baseline at the same head, against its master base `ff160412` (130 rows): the threaded interpreter
4.1–8.8 % below master (x86-64's threaded jumps take one add, 464f6a87), the switch interpreter −2.4 % to
+0.6 %, every other row within 0.5 %. `host-to-guest-call`, the generic `Store::call()`, is at or below master on every
engine (f1771514: a store without GC object types skips the handle path).

**The compiled GC rows (P20b).** `isoline-compiled` runs the ten kernels since P20b added GC to
`COMPILED_FEATURES` (so do the guard-page rows, `isoline-compiled-guard-parity` and `-capped`, as information).
The `p20b-gc` cells are `isoline-compiled` against `wasmtime-gc`, the bar at most 1.00 plus the A/A spread, by
callgrind's instructions on the reference machine (x86-64), arm64 following; the non-GC rows hold to
`benchmarks/baseline-instructions.json` within P4's noise rule. A miss attributed to the heap-bound check
([compiler.md](compiler.md#garbage-collection-p20b)) takes P20 Task 23b, a guard reservation in its place, and is
measured again.

<!-- command: examples/website/commands/performance.sh#p20b-gc -->
```sh
python3 -I scripts/benchmark.py build
python3 -I scripts/benchmark.py instructions --cells p20b-gc --json out/p20b-gc-instructions.json
python3 -I scripts/benchmark.py run --cells p20b-gc
python3 -I scripts/benchmark.py gate --cells p20b-gc --instructions out/p20b-gc-instructions.json
python3 -I scripts/benchmark.py report --cells p20b-gc --instructions out/p20b-gc-instructions.json
python3 -I scripts/benchmark.py instructions --compare
```

`report --cells p20b-gc` writes its table between the markers below.

<!-- benchmark:p20b-gc:begin -->
Callgrind instruction count counted 2026-12-20 on x86_64, an iteration less none, by `scripts/benchmark.py instructions --cells p20b-gc`.

**P20b GC cells (D13 compiled bar)**: each cell's ratio, plus its A/A spread where it has one, below 1.00 over each bar's row; decided by callgrind instruction count on x86_64 alone. 10 met, 0 missed, 0 unmeasured.

| cell | Wasmtime GC bar: isoline-compiled over wasmtime-gc |
|---|---|
| gc-binary-trees | met (0.0795) |
| gc-linked-list | met (0.1911) |
| gc-array-sum | met (0.3692) |
| gc-casts | met (0.6949) |
| gc-i31 | met (0.7873) |
| gc-array-copy | met (0.9738) |
| gc-struct-fields | met (0.8721) |
| gc-vtable-dispatch | met (0.3448) |
| gc-packed-strings | met (0.8513) |
| gc-large-retained-heap | met (0.3645) |

| guest (callgrind instruction count) | isoline-compiled | wasmtime-gc |
|---|---:|---:|
| gc-binary-trees | 1'560'923 | 19'623'725 |
| gc-linked-list | 1'709'470 | 8'944'918 |
| gc-array-sum | 1'114'230 | 3'017'774 |
| gc-casts | 3'040'122 | 4'374'599 |
| gc-i31 | 5'177'384 | 6'575'937 |
| gc-array-copy | 1'777'667 | 1'825'561 |
| gc-struct-fields | 1'802'505 | 2'066'842 |
| gc-vtable-dispatch | 3'984'647 | 11'555'644 |
| gc-packed-strings | 2'082'281 | 2'446'092 |
| gc-large-retained-heap | 5'601'258 | 15'366'597 |

<!-- benchmark:p20b-gc:end -->

> **Placeholder, filled by the P20b gate:** `wasmtime-gc-null`'s instructions beside the table above, the wall
> clock published beside it, the non-GC baseline's verdict, and `CollectionLatency.interruptP99`'s `compiled` row,
> from the reference machine.

On the M1 Max (Release, not the reference machine), the reference interpreter's checksums equal Wasmtime's and
`wamr-gc`'s on every kernel, at 2–19 ms per iteration; `gc-large-retained-heap`'s `run(200)` takes 1.8 s on it
against Wasmtime's 1.7 s. Those are a smoke run's, not a bar's.

**The interrupt latency inside a collection.** A collection that sees an interrupt pauses within 4,096 units of its
work, so the call returns `Interrupted` in a time that does not grow with the live heap
([garbage-collection.md](garbage-collection.md#interrupts-inside-a-collection)). `CollectionLatency.interruptP99`
(`benchmarks/CollectionLatency_test.cpp`, CTest `isoline_collection_latency`, label `perf`, Release builds only)
measures it on both interpreters, `gc-large-retained-heap`'s shape, each interrupt in a store of its own raised a
random time into a collection; the bar is p99 ≤ 10 ms (spec §7). Its size comes from the environment:

<!-- command: examples/website/commands/performance.sh#collection-latency -->
```sh
ISOLINE_COLLECTION_LATENCY_LIVE_MIB=512 ISOLINE_COLLECTION_LATENCY_INTERRUPTS=10000 \
    out/clang-release/benchmarks/isoline_benchmark_test "CollectionLatency.interruptP99"
```

**Measured on the reference machine** (AMD Ryzen 9 9950X3D, Linux, Release, alone on core 7, `7bc458f4`;
`ISOLINE_COLLECTION_LATENCY_LIVE_MIB=512`, `ISOLINE_COLLECTION_LATENCY_INTERRUPTS=1000`: the P20a gate ruled
1,000 samples rather than 10,000, since an interrupt is sticky and each sample builds a fresh 512 MiB store):

| engine | live | a full collection | interrupts (outside a collection) | p50 | p99 | slowest |
|---|---:|---:|---:|---:|---:|---:|
| reference interpreter | 511 MiB | 239.4 ms | 1,000 (233) | 96.0 µs | **4.22 ms** | 5.22 ms |
| fast interpreter | 511 MiB | 260.6 ms | 1,000 (311) | 95.4 µs | **4.10 ms** | 4.94 ms |

Both are under half the 10 ms bar, while a full collection of the heap takes about 250 ms.

## `isoline serve`: a store per request

`isoline serve` gives every request a fresh store (P14b D9), and P8's cache removes compilation only: there is no
pooling and no copy-on-write, so each request still opens its WASI context (its preopens reopened), maps the store's
memories, copies the data segments and runs the start functions, and destroys it all after the response.
`benchmarks/ServeInstantiationBenchmark.cpp` (`isoline-benchmark-serve-instantiation`, built with the tests; CTest
`isoline-benchmark-serve-instantiation-runs`, label `benchmark`, a smoke run that asserts no time and skips until
`wasi-testsuite-fetch` ran) does exactly what serve's `makeStore()` does, under serve's limits (`applyServeLimits()`),
on the wasi-testsuite's `http-service.wasm`, loaded once. It prints each phase's median microseconds per store over
five timed runs of 1,000 stores after a warm-up run:

<!-- command: examples/website/commands/performance.sh#serve-instantiation -->
```sh
out/clang-release/benchmarks/isoline-benchmark-serve-instantiation \
    --component out/clang-release/wasi-testsuite/prebuilt/http-service.wasm --engine compiled
```

`--engine interpreter` measures the interpreter instead, and `--dir <dir>` grants each store one read-only
directory.

| engine | context | instantiate | destroy | request |
|---|---:|---:|---:|---:|
| compiled | pending measurement | | | |
| interpreter | pending measurement | | | |

`context` is `WasiContext::create()`; `instantiate` is the `ComponentStore` and `instantiate()`; `destroy` is the
instance's and the store's destruction; `request` is the three together, what serve pays per request before and after
its handler. The numbers are taken in a Release build on a quiet machine.
