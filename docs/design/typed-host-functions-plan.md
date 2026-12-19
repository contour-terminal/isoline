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
2. A context host that changes the rounding mode and returns: `HostCallScope` still restores the defaults, as today
   (phase 2); a leaf's change reaches the guest by the owner's ruling, and a test pins that (Task 3).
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

- [x] Open the issue "Typed host functions: the guest calls the host at native speed", linking the design; put it on
  project 3 with Status In Progress. Sign with "— session macOS laptop". Replace "to be opened with the plan" in the
  design's header with its number.

## Task 1: The guest-to-host benchmark

**Produces:** kinds `guest-generic` and `guest-floor` of `isoline-calls-runner`, `guest-unchecked` of
`wasmtime-calls-runner`, each printing `<kind> <nanoseconds per call> <checksum>`; `benchmark.py guest-calls`.

- [x] `CallGuest.hpp`: `GuestCallsModule`, the bytes of a module importing `"host" "f" (func (param i32) (result i32))`
  and exporting `run (param i32 n) (result i32)`, whose loop runs `value = f(value + 1)` n times and returns `value`;
  `GuestCallsExport = "run"`; and `timeGuestCalls(calls, run) -> CallTime`, the difference of a run of `calls` and a run
  of `calls / 10`, over the difference of their counts. The host's `f` returns its argument, so the checksum is
  `calls`.
- [x] `guest-generic`: `f` made with `runtime::makeHostFunction`, compiled engine, Production mode.
- [x] `guest-floor`: the same loop in C++, calling a `[[gnu::noinline]]` identity through a `volatile` function
  pointer.
- [x] `guest-unchecked`: `f` made with `wasmtime_func_new_unchecked`, epoch interruption on with a deadline no run
  reaches.
- [x] Test `BenchmarkGuests.guestCallsModuleValidates`: `GuestCallsModule` decodes and validates, and one run of 1'000
  calls through the interpreter returns 1'000.
- [x] `benchmark.py guest-calls [--rounds 15] [--calls 10000000] [--core N] [--json FILE]`: the rows interleaved,
  twice the rounds for the A/A spread, as `host-calls` does; each row's median and its ratio to `guest-unchecked`.
  A runner whose checksum is not its call count is refused, with a unit test in `scripts/` as `host-calls` has.
- [x] Run it on the Mac; count instructions on arm64 and x86-64 (callgrind, the 12'000 − 2'000 method); post the
  tables on the issue. PR, merged.

## Task 2: The floating-point environment (ruled)

The owner ruled on 2026-12-18, before measuring, as for #385: the leaf path neither reads nor resets the
floating-point control after the host returns. Nothing to build; the design records it.

## Task 3: The arm64 prototype

**Consumes:** Task 1's runner. **Produces:** on `spike/typed-host-functions`, kind `guest-typed` of
`isoline-calls-runner`.

- [x] `struct TypedHostRecord { void const* thunk; void const* callable; }` and
  `makeTypedLeafPrototype(int32_t (*)(int32_t) noexcept) -> std::shared_ptr<IHostFunction>`, whose
  `IHostFunction::typedRecord() const noexcept -> TypedHostRecord const*` (new, default null) is what
  `Store::addHostFunction` writes into the row's `context`. The thunk's C type:
  `uint64_t thunk(TypedHostRecord const*, ExecutionState*, uint32_t)`, the status in the upper word.
- [x] The arm64 host path: when the row's `context` is not null, the design's steps 1 to 6 for a leaf: exit frame,
  inline `FunctionEntry` poll, inline frame charge of `hostFrameCost()`, the call, the status test into today's
  pending path, the release, the new inline `HostReturn` poll (out of line when observed).
- [x] Tests, each failing when its check is taken out: `TypedHostPrototype.agreesWithTheGenericPathAtEveryStepLimit`,
  `.aHostTrapLeavesTheStoreUsable`, `.anInterruptDuringTheHostTrapsAtHostReturn`, `.anObservedStorePollsOutOfLine`,
  `.aLeafsRoundingModeReachesTheGuest` (the ruling, pinned),
  `.callIndirectAndReturnCallReachIt`, and `.aGenericHostFunctionStillTakesTodaysPath`.
- [x] Measure on the Mac, then by instruction count and wall clock on Linux arm64 CI.

## Task 4: The x86-64 prototype

**Consumes:** Task 3's record, thunk and tests. **Produces:** the same on x86-64 System V.

- [x] The x86-64 host path's typed branch, the shadow stack respected (the thunk is ordinary C++, called and
  returned).
- [x] The same tests, under Rosetta on the Mac and natively on the desktop.
- [x] Measure on the idle desktop (`needs:x86-64` on the issue): wall clock, then callgrind.

## Task 5: Go or stop

- [ ] Post both architectures' tables on the issue: the ratio to Wasmtime, the A/A spread, the distance to the floor,
  and each check's share of it.
- [ ] Both beat Wasmtime: write the phase 2 plan (full signatures and shapes, context callables, every convention,
  the object format, the fuzz target, the documentation, the blocking rows). Either misses: stop, and bring the owner
  where the time goes.

**Prototype results, 2026-12-18** (#416): the typed leaf beats Wasmtime by wall clock on the M1 Max (0.612 macOS,
0.562 Linux arm64) and by instruction count on both architectures (arm64 58.0 against 60.6, 0.957; x86-64 55.0
against 78.2, 0.703). The x86-64 wall clock is the desktop's to take.

# Phase 2: the full version

The prototype's findings that bind this phase:
- The host trap is tested after the `HostReturn` poll, whose own trap replaces it, as `callHostFunction()` polls.
- A leaf path records no exit frame: a leaf cannot walk, sweep or throw.
- A register live across an inline poll's slow path is one PollSlow keeps: on x86-64 not `rax`, PollSlow's own result,
  nor `r10` unless the poll keeps it.
- The slow paths go out of line, past the function's body: two taken branches a call in the prototype.

## Task 6: `makeTypedHostFunction`

**Produces:** in `src/isoline/runtime/TypedHostFunction.hpp`, `makeTypedHostFunction<Signature>(F)` returning
`std::shared_ptr<IHostFunction>`; `struct TypedHostRecord { Thunk thunk; void const* callable; TypedHostKind kind; }`
with `enum class TypedHostKind : uint8_t { Leaf, Context }`; `IHostFunction::typedRecord(binary::FuncType const&)`,
null but for the function's own type. Exported from `api/Types.hpp` as `api::makeTypedHostFunction`.

- [ ] The thunk is shaped like a runtime stub:
  `compiler::StubResult thunk(void const* callable, ExecutionState* state, uint64_t words...)`.
  - Each argument is a 64-bit word: a float as its bits, a `V128` as two words, a `Ref` as its word. The callable gets
    its C++ types back.
  - One result comes back in `value`.
  - Several results, or a `V128`, go to the execution state's host scratch.
  - `status` is 0, or names the `Abrupt`.

  Being stub-shaped lets generated code call it as it calls a stub. That includes Microsoft x64's hidden result
  pointer, and stack words past the host convention's registers.
- [ ] The four callable shapes: with or without `HostContext&` first, returning the result or
  `std::expected<Result, Abrupt>`. A shape that cannot fail never sets `status`.
- [ ] The generic `call()` adapts the spans, so every engine runs it.
- [ ] Tests (`TypedHostFunction.*`) check each type alone, and each shape, through the generic call on the reference
  engine and the interpreters. Equal results and equal traps come from `makeHostFunction` of the same function.
  Another type gets no record.

## Task 7: the leaf path in both compilers

**Consumes:** Task 6's record and thunk. **Produces:** arm64's and x86-64's host-call path call a leaf's thunk when
the row's `context` is a record of kind `Leaf`.

- [ ] Every signature: the moves into the thunk's words by the host convention, the result out of `value` or the
  scratch, `hostFrameCost()` from the import's type. Both directions of a tail call.
- [ ] The trimmings that keep every check (#416's table): the slow paths out of line; the stack values only checked
  for a leaf, since nothing observes its charge; both polls' steps taken at entry when two are left, the flag alone
  at return; no move to the same register.
- [ ] The status goes out of line to one stub, `TypedHostFailed`, which makes the `Abrupt` pending. It is tested after
  the `HostReturn` poll.
- [ ] The prototype's tests generalized (`TypedHostLeaf.*`), on every target and convention the compiled engine runs:
  - every type alone;
  - 1 to 20 parameters of mixed types, past the registers of each convention;
  - 0 to 4 results;
  - each limit, trap, interrupt and observer case, against the generic path.
- [ ] `ObjectFormatVersion` goes up by one, and the goldens are regenerated.

## Task 8: context callables

**Produces:** a record of kind `Context`, whose thunk brackets the callable with two stubs it reaches through
`ExecutionState::stubs`.
- **Before:** settle the budget, open the `HostCallScope`, keep the stack's state.
- **After:** restore it, synchronize the instruction stream for the thread it returned on, cover the host scratch,
  lend the budget again.

The FunctionEntry poll, the charge and the HostReturn poll run inside, through the store, as today.

- [ ] A thrown exception unwinds from the exit frame, which a context call records, as `CallHost`'s does.
- [ ] Tests (`TypedHostContext.*`), against the generic path:
  - re-entry through `HostContext::invoke`;
  - an exception thrown and caught by the guest;
  - `callerMemory`;
  - a host that instantiates a module, or adds a host function or a tag;
  - a suspension below the frame (a fiber switch in a generic host that the re-entered guest calls);
  - a step and stack-value limit sweep.

## Task 9: measuring, fuzzing, documentation

- [ ] `benchmark.py guest-calls` gains the typed rows (blocking) and the published shapes. Those are no arguments,
  eight mixed, two results, `V128`, and a context callable that reads the caller's memory, each against Wasmtime's
  unchecked host function of the same signature. Every row must beat it, by time and by count, on both
  architectures.
- [ ] The differential fuzz target links its imports as typed host functions as well as generic ones: 100 CPU-hours
  per architecture with no open finding.
- [ ] `embedding.md` (the README's example uses a typed host function), `compiler.md`, `performance.md`; compile time
  and code size on quickjs.wasm (more than 1 % needs the owner).

Milestone 2, nested typed calls, gets its own plan once phase 2 is merged.
