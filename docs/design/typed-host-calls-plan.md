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

- [x] `CallGuest.hpp`: `IdentityModule`, the bytes of
  `(module (func (export "run") (param i32) (result i32) (local.get 0)))`, and
  `timeCalls(calls, call) -> CallTime { double nanoseconds; uint32_t checksum; }`, whose loop runs
  `value = call(value + 1)`.
- [x] Test `CallGuest.everyRunnerReturnsTheSameChecksum`: after 1'000 calls the checksum is 1'000. (Landed as a
  check of every run instead: `measureHostCalls()` refuses a runner whose checksum is not its call count, and
  `HostCallsTest` holds it.)
- [x] Both runners, built in Release. Wasmtime's has epoch interruption on and a deadline it never reaches.
- [x] `benchmark.py host-calls [--rounds 15] [--calls 10000000] [--core N] [--json FILE]`: runs every row once per
  round, interleaved, and twice the rounds for the A/A spread, as `measureCalls()` does. Prints each row's median and
  its ratio to `wasmtime-unchecked`.
- [x] Run it on the Mac; commit.

## Task 2: What the checks cost

**Produces:** kinds `thread-key`, `float-control` and `isb` (arm64) of `isoline-calls-runner`: the time of one such
step, in the same loop.

- [x] Time `ThreadStackBounds::threadKey()`, a read of the floating-point control register, and one `isb`. (The runner
  keeps `thread-key` and `float-control`; the `isb` was timed on the spike alone.)
- [x] Record the numbers for the Mac in #385; ask for the desktop's. Commit.

## Task 3: The arm64 prototype

**Consumes:** Task 1's runner. **Produces:** on `spike/typed-calls`, kind `typed` of `isoline-calls-runner`.

- [x] `Arm64Target::emitTypedEntry(binary::FuncType const&, machine::CodeBuffer&)`, for `(i32) -> i32` alone:
  `uint32_t entry(TypedEntryRecord const*, uint32_t)`, with
  `struct TypedEntryRecord { ExecutionState* state; InstanceContext const* context; void const* function; }`. It does
  steps 1 to 5 of the design.
- [x] `TypedCallPrototype::call(api::Store&, int32_t) -> std::expected<int32_t, api::CallError>`: the fast lane's
  conditions, inline, and `Store::call()` behind them.
- [x] Tests, each failing when its check is taken out: `TypedCallPrototype.agreesWithTheCheckedCallAtEveryStepLimit`,
  `.aReusedStackIsNotTheFinishedThreads`, `.theHostsRoundingModeDoesNotReachTheGuest`, `.aTrapLeavesTheStoreUsable`,
  `.anInterruptBetweenCallsTraps`, and `.aNewModulesCodeIsSynchronized`.
- [x] Measure on the Mac, then by instruction count and wall clock on Linux arm64 CI.

## Task 4: The x86-64 prototype

**Consumes:** Task 3's record, front and tests. **Produces:** the same on x86-64 System V.

- [x] `X64Target::emitTypedEntry()`, the shadow-stack save included.
- [x] The same tests, under Rosetta on the Mac and natively on the desktop.
- [x] Measure on the idle desktop (`needs:x86-64` on #385): wall clock, then callgrind.

## Task 5: Go or stop

- [x] Post both architectures' tables on #385: the ratio, the A/A spread, and where the time goes.
- [x] Both beat: write the phase 2 plan. Either only matches, or misses: stop, and ask the owner.

**Result, 2026-12-17: go.** Both beat Wasmtime on every machine measured (#385): the reference machine 7.62 ns against
8.47 (0.900, A/A 0.2 %), Neoverse V3 0.578, M1 Max 0.496.

# Phase 2: the full version

The prototype's findings that bind this phase:
- The store's admission word is written whole: a byte written and two read back stalled AMD cores by 8 ns a call.
- The stack pointer itself is read, not the frame's address, which misses an `alloca`.
- A normal return reloads only the registers the entry changed; the trap exit restores all of them.
- The window of stack addresses a thread may call from is prepared once per thread, and one counter in the store says
  that functions or tags were added.

## Task 6: typed entries in the compiler

**Produces:** `ITarget::emitTypedEntry(binary::FuncType const&, machine::CodeBuffer&, machine::CodeLabel trapExit)`;
`CompiledCode::typedEntryOffsets`, per code index, shared by functions of equal types; `CodePart::TypedEntry`.

The entry's C type is `Result entry(TypedEntryRecord const*, Parameters...)`, with
`struct TypedEntryRecord { ExecutionState* state; InstanceContext const* context; void const* function; void* results; }`.
Numbers travel as the host's C convention passes them. A `V128` parameter is a pointer to it. One number is returned in
its register; a `V128` or several results are written to `results`, a `RawValue` each. A `Ref` has no typed entry.

- [x] Emit one entry per distinct signature without a `Ref`, after the adapters, each a call target as the trampoline
  is: aligned, after zeros. Both architectures, System V, AAPCS64, Apple's stack packing, and Microsoft x64.
- [x] Tests run each entry against the checked call: every type alone, 1 to 20 parameters of mixed types, 0 to 4
  results, host registers kept on a return and on a trap (`TypedEntry.*`).
- [x] The code index ends walks at a typed entry; an exception caught and one uncaught below it.

## Task 7: typed entries in the cached object

- [x] Section `TypedEntryOffsets`, `ObjectFormatVersion` 8, and a structure rule: each offset a frame's start past the
  adapters, a call target, one per distinct signature. Refusals tested one by one; goldens regenerated.

## Task 8: `api::TypedCall`

- [x] `Store::typed<Signature>(Function const&)` and `Instance::typed<Signature>(name)`, with `TypedCallError`.
- [x] The fast lane and its fallback as in the prototype, whose tests move here for every engine; new ones for a poll
  observer, a held invocation, a suspended fiber, a host failure and an uncaught exception.
- [x] The benchmark's `isoline-typed` row, blocking.

## Task 9: macOS' main thread, fuzzing, documentation

- [x] Whether a macOS main thread's used stack survives a lowered `RLIMIT_STACK`; settle it if so. (It does, from
  xnu-8020 to xnu-12377: [typed-host-calls.md](typed-host-calls.md), "The main thread on macOS and FreeBSD".)
- [x] The differential target calls each export through both paths; 100 CPU-hours per architecture.
- [x] `embedding.md`, `compiler.md`, `cache.md`, `performance.md`; compile time and code size on quickjs.wasm.

**Result, 2026-12-18: merged** (#408, `dfcfae0b`). A typed call beats Wasmtime's unchecked call in every row, on both
architectures, by time and by instructions; [performance.md](../performance.md#typed-host-calls-issue-385-2026-12-18-every-row-beats-wasmtime-by-time-and-by-instructions) has the tables. The
owner's ruling of the same day: a typed call runs under the floating-point control the host left, as Wasmtime's do,
so the lane does not read it (`Store::call()` still sets the IEEE defaults).
