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

The Wasmtime bar blocks the merge as the WAMR bar did (the owner's ruling, Task 19: match or beat each phase's
reference before merging), where the plan had it published with a follow-up on a miss. A run's bar is met where
every blocking row and every blocking engine bar it ran is; `combine` requires every one of both. The compiled
engine compiles no SIMD before P5b, so it has no SIMD cell.

## The guests

`benchmarks/guests/` holds 25 guests, each a kernel exporting `run(i32 iterations) -> i64 checksum` and
importing nothing: the 19 Sightglass `shootout-*` kernels and 6 micro-kernels (`loop`, `call`,
`call_indirect`, `memory`, `float`, `simd`). Their sources are in `benchmarks/sources/`
(`PROVENANCE.md` there has each one's licence chain), rebuilt
freestanding against `benchmarks/shim/benchmark.h`: a bump allocator over a static arena, the `mem*` and
`str*` functions, no output, and a defined checksum. `run()` repeats its kernel `iterations` times; `run(0)`
does its setup alone. `benchmarks/build-guests.sh` builds them with the pinned wasi-sdk and a pinned feature
list (the MVP, mutable globals, sign extension, saturating conversions and bulk memory; SIMD for the SIMD
guest alone), validates each with wasm-tools and pins its SHA-256 in `benchmarks/guests.lock`, which
`benchmark.py` and the `isoline_benchmark_test` suite check. That suite also runs every guest on every engine
of the build and compares the checksums, and loads every non-SIMD guest under the features of Contour's WAMR
build.

## The runners

A table in `scripts/benchmark.py` (`RUNNERS`):

| runner | what it runs |
|---|---|
| `isoline-interpreter-tailcall`, `isoline-interpreter-switch` | `isoline-benchmark`, Clang, the interpreter under each dispatch |
| `isoline-interpreter-switch-gcc` | `isoline-benchmark`, GCC, the Switch dispatch |
| `isoline-reference` | `isoline-benchmark`, Clang, the reference interpreter (information) |
| `isoline-compiled` | `isoline-benchmark --engine compiled`, Clang, the compiled engine in Production mode, Spectre guard on, given the running CPU's features (`HostCpuFeatureProbe`) as an embedder that runs its code where it compiles it names them |
| `wamr-contour` | `isoline-benchmark-wamr`: WAMR 2.4.5 at 25bd7eb with Contour's two patches, built with exactly Contour's options |
| `wamr-classic` | `isoline-benchmark-wamr`: Contour's WAMR with its classic interpreter instead of the fast one (information) |
| `wamr-default` | `isoline-benchmark-wamr`: the same WAMR, unpatched, with WAMR's default options (information) |
| `wasmtime` | the pinned Wasmtime's `wasmtime run -W timeout=86400s -O memory-reservation=0 -O memory-guard-size=0 --invoke`, the engine bar's baseline |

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
guard mode, not the compiler; that comparison belongs to P7, which adds guard mode. Its compiled code is not cached between processes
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
`isoline-benchmark-simd-lanes` counts the reference interpreter's SIMD lane kernels alone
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

### Run notes (2026-11-28, superseded by the bar above)

The numbers below are generated from the committed raw runs, `benchmarks/results/2026-11-28/`: the
full run (`run.json`, with the host→guest call rows of `benchmark.py calls`), and the guests measured
again (`rerun-1.json`, `rerun-2.json`). Nothing in the block is edited by hand:

```sh
python3 -I scripts/benchmark.py merge benchmarks/results/2026-11-28/run.json \
    benchmarks/results/2026-11-28/rerun-1.json benchmarks/results/2026-11-28/rerun-2.json \
    --json out/benchmark.json
python3 -I scripts/benchmark.py report --json out/benchmark.json
```

`merge` keeps, per guest, the measurement whose worst A/A spread is smaller, records which input each
guest's numbers come from (`merged`), and computes the A/A verdicts and the bar again. `report` reads the
instruction counts from `benchmarks/baseline-instructions.json`. Judged by today's `benchmark.py`, which holds every blocking cell
and the round trip below 1.00, the block's bar reads "missed": the run predates Task 19b's tuning, and its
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
Measured 2026-11-28 on x86_64, 10 pairs per runner and guest, by `scripts/benchmark.py run`.

**Bar** (every blocking row below 1.00 on each shootout guest and in the round trip, its ratio plus its A/A spread): missed.
**Round trip**: not measured (`scripts/benchmark.py calls`); without it the bar is met nowhere.
**Blocking row** isoline-interpreter-tailcall over wamr-contour: geomean 0.7933 over 19 shootout guests, worst shootout-fib2 at 1.6575 (+0.3 % A/A), missed in 5 of 19.
**Published row** isoline-interpreter-switch over wamr-contour: geomean 1.0338 over 19 shootout guests, worst shootout-memmove at 1.6319 (+1.5 % A/A), published.
**Published row** isoline-interpreter-switch-gcc over wamr-contour: geomean 2.0859 over 19 shootout guests, worst shootout-matrix at 4.0988 (+1.9 % A/A), published.

Each cell is the median time per iteration (the median of t(N) - t(0), over the runner's own N, in parentheses), and its ratio over wamr-contour's.

### Shootout guests

| guest | isoline-interpreter-tailcall | isoline-interpreter-switch | isoline-interpreter-switch-gcc | isoline-reference | wamr-contour | wamr-classic | wamr-default | wasmtime |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| shootout-ackermann | 16.5 ms (N 60), 1.49× | 13.8 ms (N 74), 1.25× | 19.5 ms (N 51), 1.76× | 46.6 ms (N 22), 4.21× | 11.1 ms (N 91) | 14.2 ms (N 70), 1.28× | 4.5 ms (N 226), 0.41× | 535 µs (N 1888), 0.05× |
| shootout-base64 | 78.2 µs (N 12669), 0.61× | 133 µs (N 6681), 1.04× | 294 µs (N 3367), 2.29× | 1.99 ms (N 503), 15.48× | 129 µs (N 7731) | 257 µs (N 3859), 2.00× | 94 µs (N 10626), 0.73× | 5.91 µs (N 169808), 0.05× |
| shootout-ctype | 963 µs (N 1160), 0.56× | 1.26 ms (N 679), 0.73× | 3.58 ms (N 277), 2.09× | 24.7 ms (N 40), 14.41× | 1.72 ms (N 583) | 3.4 ms (N 290), 1.98× | 1.1 ms (N 900), 0.64× | 92.2 µs (N 10927), 0.05× |
| shootout-ed25519 | 4.58 ms (N 226), 1.56× | 4.64 ms (N 219), 1.58× | 8.32 ms (N 123), 2.84× | 31.5 ms (N 33), 10.75× | 2.93 ms (N 350) | 5.07 ms (N 205), 1.73× | 2.3 ms (N 442), 0.79× | 149 µs (N 6898), 0.05× |
| shootout-fib2 | 6.12 ms (N 164), 1.66× | 5.45 ms (N 186), 1.48× | 7.31 ms (N 137), 1.98× | 19.1 ms (N 53), 5.18× | 3.69 ms (N 275) | 5.04 ms (N 206), 1.36× | 1.7 ms (N 591), 0.46× | 132 µs (N 7592), 0.04× |
| shootout-gimli | 844 ns (N 1168098), 0.64× | 1.62 µs (N 602061), 1.22× | 3.45 µs (N 280247), 2.60× | 24.6 µs (N 39901), 18.55× | 1.33 µs (N 743622) | 3.24 µs (N 291435), 2.44× | 1.08 µs (N 905468), 0.81× | 85.1 ns (N 11550151), 0.06× |
| shootout-heapsort | 2.61 ms (N 356), 0.54× | 3.35 ms (N 305), 0.69× | 7.33 ms (N 126), 1.51× | 43.4 ms (N 17), 8.97× | 4.84 ms (N 140) | 7.86 ms (N 85), 1.63× | 2.86 ms (N 223), 0.59× | 556 µs (N 1794), 0.11× |
| shootout-keccak | 2.52 µs (N 403164), 0.78× | 4.19 µs (N 237738), 1.30× | 8.54 µs (N 117604), 2.65× | 60.4 µs (N 16462), 18.73× | 3.22 µs (N 314597) | 16.4 µs (N 61014), 5.10× | 3.24 µs (N 310938), 1.01× | 585 ns (N 1723668), 0.18× |
| shootout-matrix | 4.29 µs (N 237349), 1.28× | 5.42 µs (N 185008), 1.62× | 13.7 µs (N 74878), 4.10× | 57.8 µs (N 17632), 17.29× | 3.34 µs (N 285266) | 7.34 µs (N 140440), 2.20× | 2.9 µs (N 349681), 0.87× | 342 ns (N 2998017), 0.10× |
| shootout-memmove | 764 µs (N 1314), 1.24× | 1.01 ms (N 990), 1.63× | 1.33 ms (N 753), 2.15× | 2.73 ms (N 371), 4.41× | 619 µs (N 1620) | 685 µs (N 1478), 1.11× | 576 µs (N 1740), 0.93× | 463 µs (N 2187), 0.75× |
| shootout-minicsv | 3.97 µs (N 250600), 0.65× | 4.57 µs (N 215310), 0.75× | 8.46 µs (N 113682), 1.38× | 39.6 µs (N 24919), 6.46× | 6.13 µs (N 161177) | 9.74 µs (N 100507), 1.59× | 3.35 µs (N 295827), 0.55× | 160 ns (N 6051728), 0.03× |
| shootout-nestedloop | 3.76 ms (N 263), 0.69× | 4.75 ms (N 206), 0.87× | 12.3 ms (N 82), 2.25× | 59.9 ms (N 17), 10.95× | 5.47 ms (N 179) | 8.51 ms (N 119), 1.56× | 2.99 ms (N 340), 0.55× | 151 µs (N 6659), 0.03× |
| shootout-random | 311 µs (N 3323), 0.85× | 434 µs (N 2323), 1.19× | 956 µs (N 1051), 2.62× | 5.34 ms (N 187), 14.66× | 364 µs (N 2718) | 692 µs (N 1476), 1.90× | 285 µs (N 3591), 0.78× | 240 µs (N 4243), 0.66× |
| shootout-ratelimit | 126 µs (N 7995), 0.91× | 170 µs (N 5301), 1.23× | 337 µs (N 2945), 2.44× | 1.79 ms (N 552), 12.97× | 138 µs (N 6555) | 244 µs (N 3799), 1.77× | 136 µs (N 6850), 0.99× | 5.76 µs (N 173825), 0.04× |
| shootout-seqhash | 8.53 ms (N 146), 0.60× | 11.6 ms (N 106), 0.82× | 23.8 ms (N 43), 1.68× | 130 ms (N 12), 9.21× | 14.1 ms (N 80) | 21 ms (N 49), 1.49× | 13.6 ms (N 87), 0.97× | 691 µs (N 1429), 0.05× |
| shootout-sieve | 103 µs (N 9685), 0.43× | 139 µs (N 7204), 0.59× | 287 µs (N 3490), 1.21× | 1.82 ms (N 530), 7.70× | 236 µs (N 4218) | 408 µs (N 2440), 1.73× | 100 µs (N 10215), 0.42× | 7.97 µs (N 128315), 0.03× |
| shootout-switch | 40.5 µs (N 24650), 0.62× | 42 µs (N 23843), 0.64× | 90.7 µs (N 11051), 1.38× | 49.4 ms (N 21), 753.55× | 65.6 µs (N 6879) | 49 ms (N 21), 747.36× | 41.9 µs (N 23942), 0.64× | 28.4 µs (N 35492), 0.43× |
| shootout-xblabla20 | 4.48 µs (N 223694), 0.68× | 8.31 µs (N 120878), 1.26× | 15.9 µs (N 62799), 2.42× | 93.1 µs (N 10767), 14.15× | 6.58 µs (N 152283) | 13 µs (N 72360), 1.97× | 6.16 µs (N 162058), 0.94× | 360 ns (N 2784795), 0.05× |
| shootout-xchacha20 | 8.92 µs (N 109710), 0.58× | 12.1 µs (N 76279), 0.79× | 30.3 µs (N 31940), 1.97× | 179 µs (N 5461), 11.58× | 15.4 µs (N 62990) | 25.3 µs (N 38357), 1.64× | 13 µs (N 72969), 0.85× | 682 ns (N 1425718), 0.04× |

### Micro-kernels

| guest | isoline-interpreter-tailcall | isoline-interpreter-switch | isoline-interpreter-switch-gcc | isoline-reference | wamr-contour | wamr-classic | wamr-default | wasmtime |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| micro-call | 5.12 ms (N 190), 2.21× | 4.4 ms (N 216), 1.90× | 6.07 ms (N 159), 2.63× | 11.8 ms (N 79), 5.12× | 2.31 ms (N 415) | 3.03 ms (N 320), 1.31× | 1.26 ms (N 772), 0.55× | 134 µs (N 7394), 0.06× |
| micro-call_indirect | 6.86 ms (N 144), 2.70× | 6.22 ms (N 164), 2.45× | 8.39 ms (N 123), 3.30× | 14.8 ms (N 69), 5.82× | 2.54 ms (N 385) | 3.47 ms (N 287), 1.37× | 1.88 ms (N 550), 0.74× | 511 µs (N 1969), 0.20× |
| micro-float | 494 µs (N 2017), 1.18× | 624 µs (N 1602), 1.49× | 1.58 ms (N 636), 3.77× | 6.11 ms (N 165), 14.59× | 419 µs (N 2385) | 1.41 ms (N 709), 3.37× | 386 µs (N 2599), 0.92× | 184 µs (N 5475), 0.44× |
| micro-loop | 248 µs (N 3953), 0.48× | 561 µs (N 1761), 1.09× | 1.25 ms (N 796), 2.44× | 9.15 ms (N 108), 17.83× | 513 µs (N 1980) | 1.06 ms (N 933), 2.06× | 452 µs (N 2217), 0.88× | 109 µs (N 9205), 0.21× |
| micro-memory | 676 µs (N 1318), 1.03× | 759 µs (N 1313), 1.16× | 2.12 ms (N 471), 3.23× | 11.2 ms (N 90), 17.03× | 656 µs (N 1533) | 1.31 ms (N 744), 1.99× | 572 µs (N 1746), 0.87× | 63.5 µs (N 15847), 0.10× |
| micro-simd | 1.72 ms (N 592) | 4.11 ms (N 248) | 5.04 ms (N 199) | 4.92 ms (N 205) | – | – | – | 75.9 µs (N 13206) |

### Cold start

t(0): process start, load, lowering and instantiation, the median over every guest's pairs.

| runner | t(0) |
|---|---:|
| isoline-interpreter-tailcall | 1.7 ms |
| isoline-interpreter-switch | 1.7 ms |
| isoline-interpreter-switch-gcc | 1.7 ms |
| isoline-reference | 1.6 ms |
| wamr-contour | 2.6 ms |
| wamr-classic | 2.3 ms |
| wamr-default | 4.3 ms |
| wasmtime | 3.9 ms |

### A/A

| runner | worst spread | verdict |
|---|---:|---|
| isoline-interpreter-switch | 1.88 % | ok |
| isoline-interpreter-switch-gcc | 2.85 % | repeat on a quieter machine |
| isoline-interpreter-tailcall | 2.61 % | repeat on a quieter machine |
| isoline-reference | 1.44 % | ok |
| wamr-classic | 2.79 % | repeat on a quieter machine |
| wamr-contour | 2.61 % | repeat on a quieter machine |
| wamr-default | 2.26 % | repeat on a quieter machine |
| wasmtime | 2.72 % | repeat on a quieter machine |

### Host → guest call round trip

| runner | per call |
|---|---:|
| isoline-interpreter-switch | 223 ns |
| isoline-interpreter-switch-gcc | 304 ns |
| isoline-interpreter-tailcall | 214 ns |
| isoline-reference | 295 ns |
| wamr-classic | 86 ns |
| wamr-contour | 68 ns |
| wamr-default | 51 ns |

### Instructions

callgrind's instruction count of one run() iteration (1 iteration less 0), and its ratio over wamr-contour's: deterministic, whatever the machine's load (`benchmark.py instructions`).

| guest | isoline-interpreter-switch | isoline-interpreter-switch-gcc | isoline-interpreter-switch-msvc | isoline-interpreter-tailcall | isoline-interpreter-tailcall-gcc | isoline-interpreter-threaded | isoline-interpreter-threaded-gcc | isoline-interpreter-threaded-gcc14 | isoline-reference | wamr-classic | wamr-contour | wamr-contour-msvc |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| host-to-guest-call | 1'596 (0.81×) | 1'576 (0.80×) | 2'273 (1.16×) | 1'491 (0.76×) | 1'535 (0.78×) | 1'536 (0.78×) | 1'520 (0.77×) | 1'533 (0.78×) | 6'855 (3.49×) | 2'830 (1.44×) | 1'962 | 8'751 (4.46×) |
| micro-call | 43'000'400 (0.72×) | 40'800'377 (0.68×) | 57'500'487 (0.96×) | 39'900'360 (0.66×) | 39'100'358 (0.65×) | 39'600'392 (0.66×) | 36'500'346 (0.61×) | 37'100'332 (0.62×) | 266'203'475 (4.43×) | 93'799'701 (1.56×) | 60'100'536 | 295'103'299 (4.91×) |
| micro-call_indirect | 59'476'558 (1.01×) | 55'924'215 (0.95×) | 79'380'193 (1.34×) | 55'128'747 (0.93×) | 53'552'617 (0.90×) | 55'526'469 (0.94×) | 51'124'158 (0.86×) | 51'174'173 (0.86×) | 302'179'647 (5.11×) | 91'368'130 (1.54×) | 59'176'663 | 261'205'480 (4.41×) |
| micro-float | 11'175'476 (1.61×) | 10'650'453 (1.54×) | 18'301'886 (2.64×) | 8'700'461 (1.26×) | 9'075'457 (1.31×) | 9'150'481 (1.32×) | 8'350'402 (1.21×) | 8'250'365 (1.19×) | 97'880'145 (14.13×) | 14'899'349 (2.15×) | 6'925'579 | 35'478'208 (5.12×) |
| micro-loop | 11'200'376 (0.98×) | 10'675'355 (0.93×) | 15'375'485 (1.34×) | 8'550'329 (0.75×) | 8'425'381 (0.73×) | 9'250'368 (0.81×) | 8'075'346 (0.70×) | 8'050'356 (0.70×) | 179'378'470 (15.63×) | 22'648'833 (1.97×) | 11'475'512 | 51'427'842 (4.48×) |
| micro-memory | 16'200'381 (1.15×) | 15'400'365 (1.09×) | 23'875'529 (1.69×) | 12'175'407 (0.86×) | 13'225'373 (0.94×) | 13'625'346 (0.96×) | 12'100'302 (0.86×) | 12'075'336 (0.85×) | 244'378'595 (17.30×) | 35'948'320 (2.54×) | 14'125'515 | 57'177'831 (4.05×) |
| micro-simd | 36'607'386 | 42'780'473 | 69'881'646 | 31'932'372 | 38'867'989 | 34'894'827 | 41'155'431 | 41'716'766 | 96'498'928 | – | – | – |
| shootout-ackermann | 138'358'777 (0.51×) | 130'735'371 (0.48×) | 175'182'048 (0.64×) | 129'693'817 (0.48×) | 124'141'222 (0.46×) | 127'603'823 (0.47×) | 117'202'517 (0.43×) | 119'629'922 (0.44×) | 1'130'691'694 (4.15×) | 400'365'220 (1.47×) | 272'313'881 | 1'556'499'987 (5.72×) |
| shootout-base64 | 2'258'242 (0.98×) | 2'255'157 (0.98×) | 3'206'839 (1.40×) | 1'572'163 (0.69×) | 1'656'909 (0.72×) | 1'855'694 (0.81×) | 1'719'733 (0.75×) | 1'717'088 (0.75×) | 35'744'764 (15.59×) | 6'171'772 (2.69×) | 2'292'678 | 11'350'953 (4.95×) |
| shootout-ctype | 30'100'372 (0.82×) | 29'750'342 (0.81×) | 44'350'369 (1.21×) | 21'300'365 (0.58×) | 22'950'334 (0.62×) | 25'050'277 (0.68×) | 22'950'294 (0.62×) | 22'900'329 (0.62×) | 479'752'872 (13.04×) | 98'699'310 (2.68×) | 36'800'511 | 190'302'903 (5.17×) |
| shootout-ed25519 | 55'933'181 (0.98×) | 53'615'801 (0.94×) | 81'721'019 (1.44×) | 45'239'784 (0.80×) | 48'401'285 (0.85×) | 49'003'977 (0.86×) | 44'648'013 (0.79×) | 45'005'899 (0.79×) | 620'282'587 (10.92×) | 116'554'198 (2.05×) | 56'793'635 | 207'800'543 (3.66×) |
| shootout-fib2 | 53'394'266 (0.61×) | 51'087'761 (0.58×) | 75'881'218 (0.87×) | 50'131'778 (0.57×) | 49'599'812 (0.57×) | 49'381'495 (0.56×) | 46'282'556 (0.53×) | 46'935'911 (0.54×) | 421'437'981 (4.81×) | 126'810'700 (1.45×) | 87'702'190 | 459'058'606 (5.23×) |
| shootout-gimli | 28'603 (1.16×) | 27'438 (1.11×) | 37'180 (1.51×) | 20'974 (0.85×) | 21'146 (0.86×) | 23'667 (0.96×) | 20'739 (0.84×) | 20'716 (0.84×) | 514'192 (20.84×) | 59'504 (2.41×) | 24'668 | 108'526 (4.40×) |
| shootout-heapsort | 48'678'433 (0.54×) | 47'231'976 (0.53×) | 77'618'898 (0.87×) | 38'845'636 (0.43×) | 41'272'103 (0.46×) | 41'667'944 (0.47×) | 36'855'249 (0.41×) | 36'732'583 (0.41×) | 887'955'411 (9.92×) | 171'123'528 (1.91×) | 89'555'597 | 545'700'986 (6.09×) |
| shootout-keccak | 72'537 (1.27×) | 68'422 (1.20×) | 114'636 (2.01×) | 48'442 (0.85×) | 53'397 (0.93×) | 59'844 (1.05×) | 51'183 (0.90×) | 51'189 (0.90×) | 1'102'152 (19.29×) | 158'610 (2.78×) | 57'133 | 197'935 (3.46×) |
| shootout-matrix | 84'254 (1.06×) | 76'156 (0.96×) | 126'179 (1.59×) | 68'693 (0.87×) | 73'278 (0.93×) | 70'914 (0.90×) | 62'260 (0.79×) | 62'162 (0.79×) | 1'246'007 (15.75×) | 151'444 (1.91×) | 79'121 | 289'752 (3.66×) |
| shootout-memmove | 28'856'969 (0.97×) | 28'723'631 (0.97×) | 17'662'583 (0.59×) | 27'983'727 (0.94×) | 27'930'359 (0.94×) | 28'436'958 (0.96×) | 28'236'959 (0.95×) | 28'170'335 (0.95×) | 72'688'691 (2.45×) | 33'954'384 (1.14×) | 29'712'036 | 37'747'867 (1.27×) |
| shootout-minicsv | 58'192 (0.52×) | 58'227 (0.52×) | 101'549 (0.90×) | 54'820 (0.49×) | 55'882 (0.50×) | 50'263 (0.45×) | 47'159 (0.42×) | 46'923 (0.42×) | 886'578 (7.89×) | 216'935 (1.93×) | 112'384 | 730'304 (6.50×) |
| shootout-nestedloop | 89'588'988 (0.70×) | 87'189'025 (0.68×) | 146'312'244 (1.15×) | 77'722'299 (0.61×) | 84'011'189 (0.66×) | 75'900'093 (0.60×) | 69'455'617 (0.54×) | 69'155'647 (0.54×) | 1'293'892'258 (10.15×) | 245'974'576 (1.93×) | 127'455'745 | 734'489'360 (5.76×) |
| shootout-random | 5'900'157 (0.93×) | 6'175'164 (0.97×) | 9'274'963 (1.45×) | 4'650'138 (0.73×) | 4'825'147 (0.76×) | 4'850'108 (0.76×) | 4'775'123 (0.75×) | 4'750'103 (0.75×) | 82'954'341 (13.01×) | 23'849'572 (3.74×) | 6'375'610 | 32'528'496 (5.10×) |
| shootout-ratelimit | 2'716'017 (1.01×) | 2'546'019 (0.94×) | 4'225'058 (1.57×) | 2'020'032 (0.75×) | 2'133'006 (0.79×) | 2'286'013 (0.85×) | 1'991'011 (0.74×) | 2'001'013 (0.74×) | 38'702'775 (14.36×) | 5'618'160 (2.08×) | 2'696'021 | 11'543'598 (4.28×) |
| shootout-seqhash | 94'892'843 (1.13×) | 88'962'171 (1.06×) | 234'667'980 (2.79×) | 67'973'434 (0.81×) | 70'320'322 (0.83×) | 78'896'622 (0.94×) | 67'984'221 (0.81×) | 67'946'244 (0.81×) | 1'552'434'396 (18.43×) | 183'761'449 (2.18×) | 84'221'891 | 561'715'720 (6.67×) |
| shootout-sieve | 2'477'915 (0.48×) | 2'441'454 (0.48×) | 4'944'943 (0.96×) | 2'291'212 (0.45×) | 2'485'626 (0.48×) | 2'094'029 (0.41×) | 1'926'083 (0.37×) | 1'899'745 (0.37×) | 40'452'351 (7.87×) | 11'620'335 (2.26×) | 5'136'956 | 34'079'801 (6.63×) |
| shootout-switch | 661'201 (0.43×) | 665'034 (0.43×) | 1'229'171 (0.80×) | 618'701 (0.40×) | 672'782 (0.44×) | 553'000 (0.36×) | 525'932 (0.34×) | 522'085 (0.34×) | 1'229'742'357 (799.46×) | 1'392'874'930 (905.51×) | 1'538'225 | 10'527'271 (6.84×) |
| shootout-xblabla20 | 119'796 (1.04×) | 113'090 (0.99×) | 191'213 (1.67×) | 86'439 (0.75×) | 92'749 (0.81×) | 100'001 (0.87×) | 86'723 (0.76×) | 86'737 (0.76×) | 2'004'066 (17.47×) | 237'171 (2.07×) | 114'707 | 425'732 (3.71×) |
| shootout-xchacha20 | 227'750 (1.05×) | 214'567 (0.99×) | 305'674 (1.41×) | 164'017 (0.76×) | 168'978 (0.78×) | 189'644 (0.87×) | 164'572 (0.76×) | 164'538 (0.76×) | 3'774'749 (17.41×) | 441'268 (2.04×) | 216'768 | 810'514 (3.74×) |


The flag table of every C and C++ build: `-O2` `-DNDEBUG` `-fno-lto` `-fPIE` `-U_FORTIFY_SOURCE` `-D_FORTIFY_SOURCE=3` `-fstack-protector-strong` `-fstack-clash-protection` `-fcf-protection` `-pie` `-Wl,-z,relro` `-Wl,-z,now`.

<!-- benchmark:end -->
