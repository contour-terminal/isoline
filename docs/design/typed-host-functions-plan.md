# Typed host functions: implementation plan, phase 1

> **For agentic workers:** REQUIRED SUB-SKILL: use superpowers:subagent-driven-development (recommended) or
> superpowers:executing-plans to carry this out task by task. Steps use checkboxes.

**Goal:** measure a guest's call of a host function against Wasmtime's and against a native call, and find out with
two prototypes whether a leaf typed host function called natively beats Wasmtime and how close it comes to the floor.

**Architecture:** one guest, a loop calling an imported `(i32) -> i32`, runs in Isoline (generic and, later, typed
host functions) and in Wasmtime (`wasmtime_func_new_unchecked`); a C++ loop calling a `noinline` function through a
pointer is the floor. Then a throwaway typed path for the leaf `(i32) -> i32` is built on arm64 and x86-64, with every
check of the design in place, and measured.

**Tech stack:** C++23, Isoline's assemblers, the pinned Wasmtime 50.0.3 C API (`scripts/tools.lock`), Catch2,
`scripts/benchmark.py`, valgrind/callgrind (in colima containers on the Mac, as for #385).

**Spec:** [typed-host-functions.md](typed-host-functions.md)

Phase 2, the full design, gets its plan after Task 5: what the prototypes measure decides how it is built.
Milestone 2 (nested calls) gets its own plan after phase 2 is merged.

## Global constraints

- The bar: beat Wasmtime 50.0.3's `wasmtime_func_new_unchecked()` with epoch interruption on, in every published row,
  by wall clock (ratio + A/A spread < 1.00) and by instruction count, on x86-64 and on arm64.
- The target is the floor: every instruction above the native row is attributed to the check that needs it.
- No check may be dropped to reach the number. No `thread_local` in fiber-reachable code, no `NOLINT`, no new
  dependency, `enum class` over `bool`.
- Today's host path keeps its code and behaviour for generic host functions (`FunctionDispatch::context` null).
- The benchmark (Task 1) is merged. The prototypes (Tasks 3 and 4) stay on `spike/typed-host-functions` and are never
  merged.
- Before every push: the `lint` label, clang-tidy 22 on every changed `.cpp`, the GCC 16 enum-tables check,
  clang-format 22.

## Review focus

1. A compiler or the guest folding the loop away: each call's argument must depend on the last result, and the
   checksum must equal the call count (Task 1).
2. A leaf host that changes the rounding mode and returns: the guest's next float operation must round to nearest
   (Task 3), unless the owner rules otherwise (see Task 2).
3. An interrupt raised while the host runs: the call must trap `Interrupted` at `HostReturn`, with the same step count
   as the generic path (Task 3).
4. A host trap, then a second call on the same store: the store must be usable and its budget fresh (Task 3).
5. A step limit that runs out exactly at the host frame's charge: the same trap and `Store::used()` as the generic
   path (Task 3).

## Files

| File | Responsibility |
|---|---|
| `benchmarks/CallGuest.hpp` | Also the guest-to-host module's bytes and the floor's loop |
| `benchmarks/IsolineCallsRunner.cpp` | Kinds `guest-generic`, later `guest-typed` |
| `benchmarks/WasmtimeCallsRunner.cpp` | Kind `guest-unchecked` |
| `scripts/benchmark.py` | Command `guest-calls`, beside `host-calls` |
| `src/isoline/runtime/TypedHostFunction.hpp` | Spike only: the leaf `(i32) -> i32` typed host function and its record |
| `src/isoline/compiler/{arm64,x64}/LoweringFrame.cpp` | Spike only: the host path's typed branch |

## Task 0: The issue

- [ ] Open the issue "Typed host functions: the guest calls the host at native speed", linking the design; put it on
  project 3 with Status In Progress. Sign with "— session macOS laptop". Replace "to be opened with the plan" in the
  design's header with its number.

## Task 1: The guest-to-host benchmark

**Produces:** kinds `guest-generic` and `guest-floor` of `isoline-calls-runner`, `guest-unchecked` of
`wasmtime-calls-runner`, each printing `<kind> <nanoseconds per call> <checksum>`; `benchmark.py guest-calls`.

- [ ] `CallGuest.hpp`: `GuestCallsModule`, the bytes of a module importing `"host" "f" (func (param i32) (result i32))`
  and exporting `run (param i32 n) (result i32)`, whose loop runs `value = f(value + 1)` n times and returns `value`;
  `GuestCallsExport = "run"`; and `timeGuestCalls(calls, run) -> CallTime`, the difference of a run of `calls` and a run
  of `calls / 10`, over the difference of their counts. The host's `f` returns its argument, so the checksum is
  `calls`.
- [ ] `guest-generic`: `f` made with `runtime::makeHostFunction`, compiled engine, Production mode.
- [ ] `guest-floor`: the same loop in C++, calling a `[[gnu::noinline]]` identity through a `volatile` function
  pointer.
- [ ] `guest-unchecked`: `f` made with `wasmtime_func_new_unchecked`, epoch interruption on with a deadline no run
  reaches.
- [ ] Test `BenchmarkGuests.guestCallsModuleValidates`: `GuestCallsModule` decodes and validates, and one run of 1'000
  calls through the interpreter returns 1'000.
- [ ] `benchmark.py guest-calls [--rounds 15] [--calls 10000000] [--core N] [--json FILE]`: the rows interleaved,
  twice the rounds for the A/A spread, as `host-calls` does; each row's median and its ratio to `guest-unchecked`.
  A runner whose checksum is not its call count is refused, with a unit test in `scripts/` as `host-calls` has.
- [ ] Run it on the Mac; count instructions on arm64 and x86-64 (callgrind, the 12'000 − 2'000 method); post the
  tables on the issue. PR, merged.

## Task 2: What the checks cost

**Produces:** kinds `fp-reset` and `fp-check` of `isoline-calls-runner`: the time of writing the IEEE defaults to the
floating-point control register, and of reading it and comparing, in the same loop.

- [ ] Both kinds, both architectures; post the numbers on the issue.
- [ ] Ask the owner whether the leaf path resets the floating-point environment after the host returns (the design)
  or leaves it as the host left it, as the 2026-12-18 ruling on #385 does for typed calls into the guest. Record the
  answer in the design.

## Task 3: The arm64 prototype

**Consumes:** Task 1's runner. **Produces:** on `spike/typed-host-functions`, kind `guest-typed` of
`isoline-calls-runner`.

- [ ] `struct TypedHostRecord { void const* thunk; void const* callable; }` and
  `makeTypedLeafPrototype(int32_t (*)(int32_t) noexcept) -> std::shared_ptr<IHostFunction>`, whose
  `IHostFunction::typedRecord() const noexcept -> TypedHostRecord const*` (new, default null) is what
  `Store::addHostFunction` writes into the row's `context`. The thunk's C type:
  `uint64_t thunk(TypedHostRecord const*, ExecutionState*, uint32_t)`, the status in the upper word.
- [ ] The arm64 host path: when the row's `context` is not null, the design's steps 1 to 6 for a leaf: exit frame,
  inline `FunctionEntry` poll, inline frame charge of `hostFrameCost()`, the call, the status test into today's
  pending path, the release, the new inline `HostReturn` poll (out of line when observed), the floating-point
  environment as Task 2 decides.
- [ ] Tests, each failing when its check is taken out: `TypedHostPrototype.agreesWithTheGenericPathAtEveryStepLimit`,
  `.aHostTrapLeavesTheStoreUsable`, `.anInterruptDuringTheHostTrapsAtHostReturn`, `.anObservedStorePollsOutOfLine`,
  `.theHostsRoundingModeDoesNotReachTheGuest` (or its inverse, by Task 2's ruling),
  `.callIndirectAndReturnCallReachIt`, and `.aGenericHostFunctionStillTakesTodaysPath`.
- [ ] Measure on the Mac, then by instruction count and wall clock on Linux arm64 CI.

## Task 4: The x86-64 prototype

**Consumes:** Task 3's record, thunk and tests. **Produces:** the same on x86-64 System V.

- [ ] The x86-64 host path's typed branch, the shadow stack respected (the thunk is ordinary C++, called and
  returned).
- [ ] The same tests, under Rosetta on the Mac and natively on the desktop.
- [ ] Measure on the idle desktop (`needs:x86-64` on the issue): wall clock, then callgrind.

## Task 5: Go or stop

- [ ] Post both architectures' tables on the issue: the ratio to Wasmtime, the A/A spread, the distance to the floor,
  and each check's share of it.
- [ ] Both beat Wasmtime: write the phase 2 plan (full signatures and shapes, context callables, every convention,
  the object format, the fuzz target, the documentation, the blocking rows). Either misses: stop, and bring the owner
  where the time goes.
