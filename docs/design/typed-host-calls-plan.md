# Typed host calls: implementation plan, phase 1

> **For agentic workers:** use superpowers:executing-plans to carry this out task by task. Steps use checkboxes.

**Goal:** measure a typed host call against Wasmtime's, and find out with two prototypes whether generated entry code
can match or beat it.

**Architecture:** one benchmark drives the same tiny guest through Isoline and through Wasmtime's C API. Then a
throwaway entry for `(i32) -> i32` is generated on arm64 and x86-64, with every check of the design in place, and
measured against it.

**Tech stack:** C++23, Isoline's assemblers, the pinned Wasmtime 50.0.3 C API (`scripts/tools.lock`), Catch2,
`scripts/benchmark.py`.

**Spec:** [typed-host-calls.md](typed-host-calls.md)

Phase 2, the full design, gets its plan after Task 5: what the prototypes measure decides how it is built.

## Global constraints

- The bar is to beat Wasmtime on both architectures: ratio + A/A spread < 1.00 by wall clock on x86-64; by
  instruction count and by wall clock on arm64 (Linux CI). A match (within the spread of 1.00) goes to the owner.
- The opponent is `wasmtime_func_call_unchecked` with epoch interruption on, both runtimes in one run.
- No check may be dropped to reach the number. No `thread_local`, no `NOLINT`, no new dependency.
- Today's trampoline and adapters keep their code and behaviour.
- The benchmark (Tasks 1 and 2) is merged. The prototypes (Tasks 3 and 4) stay on `spike/typed-calls` and are never
  merged.

## Review focus

1. A thread that reuses a finished thread's stack and `pthread_self()`: the call must see the new stack's end (Task 3).
2. A host that rounds upward or flushes subnormals: the result must be the guest's (Task 3).
3. A trap inside a typed call, then a second call: the store must be usable and its budget fresh (Task 3).
4. An interrupt raised between two calls: the next call must trap `Interrupted` (Task 3).
5. A compiler that folds the benchmark loop away: each call's argument must depend on the last result (Task 1).

## Files

| File | Responsibility |
|---|---|
| `benchmarks/CallGuest.hpp` | The guest's bytes and the loop both runners time |
| `benchmarks/WasmtimeCallsRunner.cpp` | Wasmtime's checked and unchecked calls |
| `benchmarks/IsolineCallsRunner.cpp` | Isoline's checked call, the parts of a call, and later the typed one |
| `cmake/IsolineWasmtimeThreadsRunner.cmake` | Also builds `wasmtime-calls-runner`, under the same conditions |
| `scripts/benchmark.py` | The `typed-calls` command |

## Task 1: Isoline and Wasmtime in one call benchmark

**Produces:** `isoline-calls-runner <kind> <calls>` and `wasmtime-calls-runner <kind> <calls>`, each printing
`<kind> <nanoseconds per call> <checksum>`. Kinds: `checked` for both, and `unchecked` for Wasmtime.

- [ ] `CallGuest.hpp`: `IdentityModule`, the bytes of
  `(module (func (export "run") (param i32) (result i32) (local.get 0)))`, and
  `timeCalls(calls, call) -> CallTime { double nanoseconds; uint32_t checksum; }`, whose loop runs
  `value = call(value + 1)`.
- [ ] Test `CallGuest.everyRunnerReturnsTheSameChecksum`: after 1'000 calls the checksum is 1'000.
- [ ] Both runners, built in Release. Wasmtime's has epoch interruption on and a deadline it never reaches.
- [ ] `benchmark.py typed-calls [--rounds 15] [--calls 10000000] [--core N] [--json FILE]`: runs every row once per
  round, interleaved, and twice the rounds for the A/A spread, as `measureCalls()` does. Prints each row's median and
  its ratio to `wasmtime-unchecked`.
- [ ] Run it on the Mac; commit.

## Task 2: What the checks cost

**Produces:** kinds `thread-key`, `float-control` and `isb` (arm64) of `isoline-calls-runner`: the time of one such
step, in the same loop.

- [ ] Time `ThreadStackBounds::threadKey()`, a read of the floating-point control register, and one `isb`.
- [ ] Record the numbers for the Mac in #385; ask for the desktop's. Commit.

## Task 3: The arm64 prototype

**Consumes:** Task 1's runner. **Produces:** on `spike/typed-calls`, kind `typed` of `isoline-calls-runner`.

- [ ] `Arm64Target::emitTypedEntry(binary::FuncType const&, machine::CodeBuffer&)`, for `(i32) -> i32` alone:
  `uint32_t entry(TypedEntryRecord const*, uint32_t)`, with
  `struct TypedEntryRecord { ExecutionState* state; InstanceContext const* context; void const* function; }`. It does
  steps 1 to 5 of the design.
- [ ] `TypedCallPrototype::call(api::Store&, int32_t) -> std::expected<int32_t, api::CallError>`: the fast lane's
  conditions, inline, and `Store::call()` behind them.
- [ ] Tests, each failing when its check is taken out: `TypedCallPrototype.agreesWithTheCheckedCallAtEveryStepLimit`,
  `.aReusedStackIsNotTheFinishedThreads`, `.theHostsRoundingModeDoesNotReachTheGuest`, `.aTrapLeavesTheStoreUsable`,
  `.anInterruptBetweenCallsTraps`, and `.aNewModulesCodeIsSynchronized`.
- [ ] Measure on the Mac, then by instruction count and wall clock on Linux arm64 CI.

## Task 4: The x86-64 prototype

**Consumes:** Task 3's record, front and tests. **Produces:** the same on x86-64 System V.

- [ ] `X64Target::emitTypedEntry()`, the shadow-stack save included.
- [ ] The same tests, under Rosetta on the Mac and natively on the desktop.
- [ ] Measure on the idle desktop (`needs:x86-64` on #385): wall clock, then callgrind.

## Task 5: Go or stop

- [ ] Post both architectures' tables on #385: the ratio, the A/A spread, and where the time goes.
- [ ] Both beat: write the phase 2 plan. Either only matches, or misses: stop, and ask the owner.
