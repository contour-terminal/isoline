# Isoline P21: Threads (shared memory and atomics), implementation plan

> **2026-11-27 naming ruling:** interpreter/ → reference/, fastinterpreter/ → interpreter/, ExecutionEngine::Fast → Interpreter (P4 Task 15b).

> **2026-11-30 revision (design review):** the review's three critical findings (T1 determinism under grow, the lost wakeup, the interrupt contract against P12 D6) and its majors and minors are addressed in D4, D5, D7–D11, D13, D14, D16, the Review Focus, the asks and the owning tasks. **Tasks 6–8 are renumbered:** the atomic primitives (formerly Task 8) are now Task 6, because shared memory (now Task 7) and the waiters (now Task 8) are built on them.

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task by task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Isoline runs the WebAssembly threads proposal's shared memories and atomic instructions on all four engines. Every engine gives the same results, traps, poll sites, step charges and limit points as the reference interpreter, under the sequentially consistent model the proposal defines. In scope:
- `shared` linear memories (memory32 and memory64), their import and export matching, and `memory.grow`/`memory.size` on them;
- the 67 `0xFE` instructions:
  - `memory.atomic.notify`, `memory.atomic.wait32` and `memory.atomic.wait64`;
  - `atomic.fence`;
  - 7 atomic loads and 7 atomic stores;
  - 7 × 7 read-modify-writes (`add`, `sub`, `and`, `or`, `xor`, `xchg`, `cmpxchg`);
- the embedding side:
  - a shared memory that several stores reach, each store on its own embedder thread;
  - an injected waiter and clock, which make `wait` deterministic in tests;
  - `wait` under the sticky interrupt and its timeouts;
  - a per-store wait policy, so that `wait` never blocks an executor thread;
  - limits on waiters;
- the threads spec tests on every engine;
- deterministic differential fuzzing through a seeded interleaving scheduler, plus real-thread lanes that are TSan-clean on the interpreters.

**Architecture:**
- **Front end.** Existing tables are extended; no parallel paths are added.
  - `binary::MemoryType` gains a `Sharing` field.
  - `Opcodes.def` gains the `0xFE` rows. Two new row tables, `AtomicAccessTable` (width, extension, value type) and `AtomicRmwTable` (operation, how it meets byte order), describe the instructions once for every engine.
  - The validator, the text format and the spec importer each extend their own tables.
- **Runtime.**
  - A new `runtime::SharedLinearMemory` owns its storage independently of any store. It is reference-counted, reserved at its effective maximum and never moved. It owns its length as one 64-bit atomic that every importing store reads; P21b Task 15 points P5's `MemoryView` slot at it (D4).
  - A new `runtime::WaiterTable` per shared memory holds the waiters: striped mutexes with FIFO lists keyed by address.
  - Parking and time go through one injected seam, `runtime::IWaitEnvironment`, which provides a paired `IAtomicWaiter` and `IMonotonicClock`. An interrupt ends a parked wait through P12's `IInterruptWake` seam where one is injected, and by slices otherwise (D7).
  - Isoline creates no threads. The embedder runs one store per thread, which is the model the existing `api` already has.
- **Engine order.** The reference interpreter comes first, because it is the oracle. Then the fast interpreter, then x86-64, then arm64.
  - The interpreters implement atomics in C++ through `runtime/AtomicAccess.hpp`: `std::atomic_ref`, byte-order aware.
  - The compilers lower atomics to `lock`-prefixed x86-64 forms, and on arm64 to LSE forms or an LL/SC fallback. The embedder's `CpuFeatures` chooses between the arm64 forms.
- **Determinism.** A test-side `InterleavingScheduler` serializes several agents, each a store on its own test-created OS thread, through a baton. It switches agents only at Wasm-level schedule points (atomic instructions, `wait`/`notify`, function entries and loop back-edges), chosen by a seeded PRNG, with a virtual clock. Every engine reaches the same schedule points, so every engine gives the same result for the same seed.
- **Two PRs (D1).**
  - **P21a** (Tasks 0–14) covers everything except compiled code and can be built on master now.
  - **P21b** (Tasks 15–21) covers both compilers, the P7 reservation and guard rows, the P8 key and serialization rows, and the P12 suspension policy.

**Tech stack:** C++23, CMake ≥ 3.25 + Ninja, Catch2 v3, core-cpp (vendored).

Pinned test tools from `scripts/tools.lock`:
- `wasm-tools` 1.263.0 (validation oracle, and `smith` with threads on);
- Wasmtime 50.0.3 (execution oracle and performance reference, threads and shared memory on);
- **new:** the matching prebuilt `wasmtime-c-api` 50.0.3 archive, used for the multi-agent oracle and the multi-thread benchmarks (D14). It is linked only into a separate Release-only runner process, never into an Isoline test binary, so no Rust enters the build and no sanitizer or MSVC `/MDd` build links it;
- **new:** `source.threads`, the WebAssembly/threads repository at a pinned commit (Task 0);
- `llvm-mc` (the P5/P6 encoding oracle);
- the pinned WAMR, built with `WAMR_BUILD_SHARED_MEMORY=1` (Task 0 records whether Contour's patched source builds this way).

**Spec:** `docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`. The relevant sections:
- §4: the threads non-goal, lifted 2026-11-29; the "latest finished standards only" rule; the anti-goals;
- §6: DI and configuration at construction;
- §7: the interrupt contract (callable from any thread, wait-free and lock-free, level-triggered, p99 ≤ 10 ms; P12 D6 adds that the wake it calls is async-signal-safe), limits, re-entrancy and threads ("an instance may move between prepared threads"), bounds-check modes;
- §9: engines, and "Isoline creates no threads implicitly";
- §10: performance;
- §11: quality (spec suite, differential fuzzing, TSan);
- §14 rule 4: the AOT key covers the whole compile configuration.

**Roadmap:** `docs/superpowers/plans/2026-11-25-isoline-roadmap.md`, row P21. P15b depends on it.

**Cross-plan notes (binding):** `…/2026-11-25-isoline-roadmap-crossplan-notes.md`. In particular:
- the P19 contracts (enum tables in `EnumTables.def`, `DiscoveredNamespaces`, `ISOLINE_PRECONDITION` only in `noexcept` functions of `.cpp` files);
- the P16 doc fences and nav rows;
- the P18 export rows;
- the P7 frame-range ruling;
- the 2026-11-27 performance ruling, which D13 supersedes, as P20 D13 did.

**Format model:** P6 and P20 (`2026-11-26-isoline-p06-arm64-backend.md`, `2026-11-30-isoline-p20-garbage-collection.md`).

**Predecessors whose names this plan uses (their spelling wins):**
- P3: `Store`, `StoreServices`, `StoreLimits`/`LimitTable`, `PollSite`/`PollSiteTable`, `IPollObserver`, `Interrupter`, `ILinearMemory`/`IMemoryAllocator`, `MemoryRequest`/`GrowRequest`, `TrapTable`;
- P4: `Lowering`, `Operations.def`, `LittleEndian.hpp`, `Bounds.hpp`, `memoryGeneration`, `DifferentialRunner`, `ModuleGenerator`, `benchmark.py`, `SmallStackThread`;
- P5: `intermediate::Operation`/`Effect`, `MemoryView` and `InstanceContext` (both exist only on P5's branch, not on master), `ContextLayout`, `RuntimeStubTable`, `CpuFeature`/`CpuFeatures` (in `compiler/machine/TargetDescription.hpp`), `ICpuFeatureProbe`, `Selection.def`/`Encodings.def`;
- P6: the `arm64::` rows, `HostCpuFeatureProbe`'s arm64 files, `scripts/arm64-cross.sh --cpu max|cortex-a53`;
- P7: `IVirtualMemory`, `TargetFaultRow`, `boundsStrategyFor`, `FrameDescription` code ranges;
- P8: the `CompiledCode` serialization and key;
- P10: the `text::` reader and writer, and the native `.wast` runner (`tests/spec-native`);
- P12: fibers and `core::async::IExecutor`; `api::IInterruptWake` (D6); `ConcurrencyError` and `createConcurrent`;
- P17a: the `c::detail` rows;
- P20: whichever of `Feature`, `TrapCode`, `PollSite` and `Limit` rows lands first (see D1); P20's `PollSite` rows (`Allocation`, `Collection`, `BulkGranule`) receive P21's two `PollSiteRow` columns (D12).

**Dependencies and start (summary; details in "Dependencies on P5–P8 and P12"):**
- **Can start on master now:** Tasks 0–14 (P21a). They need only what `origin/master` has: P1–P4, P10, P17a, P19a.
- **P21a opens its PR after P5–P8 merge**, for the same reason as P20 D1. The hot spots are `binary/Types.hpp` (`MemoryType`), `Opcodes.def`, `runtime/Store`, `LinearMemory.hpp`, `Trap.hpp` and `Interrupt.hpp`, and the open compiler branches touch them too (P5 adds `MemoryView`, which P21a does not use). P21a carries the rebase.
- **`IInterruptWake`:** if P12 has not merged when Task 8 runs, Task 8 introduces `api::IInterruptWake` with P12's exact spelling and the `Interrupter`'s shared ownership of it (P12 Task 17's interface), and P12 rebases onto it. Whichever lands second reuses the other's.
- **P21b needs P5, P6, P7 and P8 merged** (Tasks 15–18, 20, 21) and **P12 merged** (Task 19). It does not need P5b: atomics use no feature that P5b defers.
- **P20 and P21 run in parallel lanes.** Both append rows to `Feature`, `TrapCode`, `PollSite`, `Limit`, `Opcodes.def` and the C mirrors. Whichever merges second appends after the other's rows and rebases (mechanical; recorded in the ledger). Neither waits for the other.

## Global constraints

- **Repository and branches.** Repository `contour-terminal/isoline`.
  - P21a works in the worktree `~/projects/isoline-p21` on branch `feature/threads`, from `origin/master`.
  - P21b works in `~/projects/isoline-p21b` on branch `feature/threads-compiled`, from `origin/master` once P21a and its prerequisites have merged.
  - Fetch and rebase before every push and every force-push. Never merge master in, and never push to master.
  - The local `~/projects/isoline` master is stale: always branch from `origin/master`.
- **Language and naming.** C++23. Namespace `isoline::` with one sub-namespace per directory.
  - Identifiers are spelled-out words: `SharedLinearMemory`, `WaiterTable`, `AtomicReadModifyWrite`, `CompareExchange`, `Sharing`. Never `Shm`, `Rmw`, `Cas` or `Cmpxchg` in C++ identifiers.
  - Wasm text names (`i32.atomic.rmw8.cmpxchg_u`) and spec paths are data and keep their spelling.
  - `.hpp` files with `#pragma once`, Doxygen `///` on every public declaration, and Isoline's `AGENT.md` in full.
- **API conventions.**
  - `std::expected` for every fallible API, with one error enum per subsystem, extended by appending rows.
  - `enum class … : uint8_t` over `bool`, with the default case zero: `Sharing::Unshared`, `WaitPolicy::Block`, `WaitOutcome::Woken` = 0 (which matches the Wasm result code).
  - One declaration per line; no C-style `for`.
- **DI for every ambient resource.**
  - Parking and time: `runtime::IWaitEnvironment`, which hands out a paired `IAtomicWaiter&` and `IMonotonicClock&`. The production default is `SystemWaitEnvironment` (`ConditionWaiter` + `SteadyClock`, or a wake-seam waiter, D7); tests use the scheduler, which is its own environment. A waiter and a clock are never injected separately, so `ConditionWaiter` + `ManualClock` cannot be constructed.
  - Shared storage: `runtime::ISharedMemoryAllocator`, default `ReservedSharedMemoryAllocator` (a P7 `IVirtualMemory` row in P21b).
  - CPU features: `EngineConfig::cpuFeatures` (P5), with `CpuFeature::Lse` appended in Task 17.
  - The library creates no threads, uses no `thread_local`, reads no clock except through `IMonotonicClock`, and never parks except through `IAtomicWaiter`. Tests may create threads (`SmallStackThread`) and bound every join.
- **Configuration at construction.** `WaitPolicy`, the wait environment, `waitInterruptSlice`, `SharedMemoryOptions::maxWaiters`, a shared memory's effective maximum and the compile-time `ObserverPolls` are fixed when the engine, store or shared memory is made. No setter changes them later.
- **Data-driven, one row per thing:**
  - the opcode rows (`Opcodes.def`, 67 at `0xFE`);
  - `AtomicAccessTable`, `AtomicRmwTable`;
  - the trap order (`AtomicTrapOrderTable`), the trap codes, the poll sites (with their `emission` and `schedulePoint` columns), the limits (`SharedMemoryLimitTable`, D11), the wait results (`WaitOutcomeTable`), the wait policies, the park-wake rows (`ParkWakeTable`, D7);
  - the fast interpreter's operations;
  - the compilers' selection and lowering rows: x86-64 `lock`/`xchg`/`mfence`, arm64 LSE and LL/SC, each with a `Requires` mask;
  - the spec importer's command kinds.

  Each table is in the repository's row-order `static_assert` form and registered in `src/isoline/meta/EnumTables.def` in the same PR (P19 contract). **Every row is exercised by a test**, and a row-coverage test asserts it (spec §11).
- **Determinism.**
  - Schedule points are Wasm-level places, so the same module, inputs, limits and scheduler seed give the same observations on every engine.
  - Under the scheduler and `ManualClock`, `wait`'s timeouts are virtual.
  - Code generation stays byte-identical (P5 I9).
- **Safety (spec §4 anti-goals).**
  - A guest race on a shared memory is never a data race in Isoline's own code. The interpreters, the runtime stubs and every host path reach shared bytes only through the D5 primitives (relaxed or seq-cst `atomic_ref`, or a per-target asm kernel). The one case the C++ standard does not cover, mixed-size overlapping atomics, is stated precisely in D5.
  - A shared memory never moves, so no engine can hold a stale base.
  - A waiter record never outlives its stack frame while it is still in a list (Review Focus 3).
- **Implementer checklist** (`docs/superpowers/plans/isoline-brief-checklist.md`), binding on every task:
  - **Mutations.** Every new check, guard, `Require`, error path and ordering rule is broken once on purpose, a named test must fail, and the task reports the mutation. A task's mutation runs in that task.
  - Never read `.error()`, `->` or `*` of an `expected` without asserting `has_value()` first.
  - **Memory caps.** Memory-bound tests run capped: `prlimit --as=$((6*1024*1024*1024))`, or for ASan `ASAN_OPTIONS=hard_rss_limit_mb=4096:allocator_may_return_null=1`. Shared memories reserve their maximum, so capped tests declare small maxima.
  - **Hostile inputs per task:**
    - `maxWaiters` + 1 waiters on one address, with a small `maxWaiters` (64), since every waiter is a thread;
    - `notify` with count `0xFFFFFFFF`;
    - a timeout of `INT64_MAX` ns and one of `-1`;
    - 10,000 shared memories in one store;
    - a `cmpxchg8` whose expected value has high bits set;
    - an atomic at the last aligned offset and one past it;
    - an unaligned atomic that is also out of bounds.
  - **Portability:** GCC 14, Clang, Apple Clang/libc++, MSVC. `std::atomic_ref` is probed (Task 6); no `std::views::enumerate`; no `std::jthread`.
  - Every wait and join is bounded by a deadline.
- Zero warnings with `-Werror` / `/WX`; clean clang-tidy; no `NOLINT` and no mutes.
- **Build.** One heavy build at a time, niced: `unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; flock -o ~/.cache/isoline-build.lock nice -n 19 ionice -c 3 cmake --build --preset clang-asan -j4`, then `ctest --preset clang-asan`. TSan: the same with `clang-tsan` and `ctest --preset clang-tsan -L threading`.
- **Gates:**
  - **Every task:** the full suite on `clang-asan`; `clang-tsan` on `[threading]` and `[atomics]`; clang-tidy; `/usr/bin/clang-format` (v22); `editorconfig-checker`.
  - **Tasks 6, 7, 9, 12, 14, 17, 20 and 21:** also `gcc-debug`; the s390x podman run of the fast interpreter's suites (`scripts/s390x-podman.sh`, byte order, D6); and the coverage run (`clang-coverage` + `scripts/coverage-check.py`). The ratchet only rises, and every new file enters it in the task that creates it.
  - **Tasks 14 and 21 are the pre-merge gates:** the spec suite on every engine, the fuzz campaign (D16), the benchmark bar (D13).
- **Commits** use a Conventional Commits subject and end with exactly `Signed-off-by: Christian Parpart <christian@parpart.family>`, with no other trailer.
- This plan file is local and untracked: never `git add` anything under `docs/superpowers/`.

## Review focus

1. **Stale bound after a grow by another store.** Thread A grows a shared memory, then does an atomic store to a flag. Thread B atomically loads the flag, sees 1, and accesses a newly grown page. B must not trap.
   - Expected: the interpreters read the shared memory's own atomic length fresh at every shared access (D4). Compiled code reloads its SSA bound after every call, stub, atomic instruction and shared `memory.size` (`Effect::Atomic`, D4), and an atomic's own bounds check reads the bound **after** its poll.
   - **T1 determinism (the review's critical case).** Under the scheduler, agent B can be parked at any schedule point (a `LoopBackEdge`, say) while agent A grows the memory, and B's next plain access may touch the new pages. The interpreters see the new length; compiled code must too, or T1 diverges. Expected: under `ObserverPolls::Emitted`, **every schedule-point poll** (each `PollSiteRow` with `schedulePoint = Yes`) carries `Effect::Atomic` and invalidates the shared bounds (D4, D10).
   - Tests: `SharedMemory.growPublishedByAtomicIsVisible` (Task 9), `InterpreterThreads.boundFreshAfterAtomic` (Task 12), `CompiledThreads.boundReloadedAfterAtomic` (Task 15, executed on real threads), `CompiledThreads.boundReloadedAfterSchedulePoint` (Task 15), and `Differential.growWhileParkedSameOnEveryEngine` (Tasks 13 and 20): an agent touches pages another agent grew while it was parked at a `LoopBackEdge`, a `FunctionEntry` and an `Atomic` poll, and every engine gives the same observations for the same seed.
2. **Missing or wrong fences in compiled code.** A seq-cst store compiled as a plain `mov` on x86-64, or `ldar` paired with a plain `str` on arm64, is only visible as a forbidden litmus outcome on real hardware.
   - Expected: the SB, MP, LB, IRIW and 2+2W litmus rows run 10^6 times on native x86-64 and native arm64 (with LSE, and with `Lse` removed from `CpuFeatures`), and never show a forbidden outcome. The iterations run inside the guest (Task 20's litmus7-style harness), so host-call overhead does not hide the window.
   - Tests: `Litmus.storeBufferingForbidsBothZero`, `Litmus.messagePassingForbidsStaleData` (Task 20). The mutation demotes the x86 store row to `mov`, and `storeBufferingForbidsBothZero` must fail within the run budget.
   - **LL/SC loops.** A spill, reload or other memory access between `ldaxr` and `stlxr` can clear the exclusive monitor on some cores, and the loop then never succeeds. Expected: each LL/SC loop is **one post-register-allocation pseudo-instruction** with fixed registers, expanded after allocation, so nothing is scheduled or spilled inside it; a machine-verifier rule refuses any instruction between the pair other than the loop's own. Tests: `Arm64Atomics.llscLoopIsOnePseudo`, `Verifier.refusesSpillInsideExclusivePair` (Task 17).
3. **Waiter lifetime and the lost wakeup.** A waiter that times out or is interrupted must leave the `WaiterTable` before its stack frame dies. A `notify` must never touch a freed record, and a `notify` that lands between the stripe unlock and `park` must not be lost.
   - Expected (D7): each `WaitRecord` carries its parking `IAtomicWaiter*` and an atomic `state`. `notify` sets the state and calls the record's **own** waiter's `unpark`, and `unpark` returns before the stripe lock drops, so the record is alive throughout. `park` loops on the state and never returns merely because a slice or timeout elapsed without re-checking it. Removal and the outcome are decided under the stripe lock. Host `SharedMemory::notify` uses the same path.
   - Tests: `WaiterTable.timeoutRemovesUnderLock`, `WaiterTable.notifyRacingTimeoutWakesExactlyOnce` (TSan, 10^5 rounds), `WaiterTable.interruptedWaiterLeavesTheList`, `WaiterTable.notifyBetweenUnlockAndParkIsNotLost` (a test waiter that blocks between step 5's unlock and `park` until a `notify` has run; the wait must return `Woken`), `WaiterTable.notifyUsesEachRecordsOwnWaiter` (two stores with different environments on one address), `Threads.hostNotifyReachesEachRecordsWaiter` (Task 8 and Task 10).
4. **Narrow compare-exchange.** `i32.atomic.rmw8.cmpxchg_u` compares the expected value wrapped to 8 bits. An LL/SC loop that compares the zero-extended loaded byte with an unwrapped register never succeeds when the expected value has high bits set.
   - Expected: every narrow cmpxchg row wraps the expected value (`uxtb`/`uxth`, or `movzx` on x86-64).
   - Tests: `ReferenceAtomics.cmpxchg8WrapsExpected`, `Arm64Atomics.llscCmpxchg8WrapsExpected` (executed under `--cpu cortex-a53`), `X86Atomics.cmpxchg16WrapsExpected`.
5. **Trap order.** For an atomic access that is both unaligned and out of bounds, every engine must report the trap the spec interpreter reports.
   - Expected: one `AtomicTrapOrderTable` row, which Task 0 measures (in the spec interpreter, and in Wasmtime, whose order is recorded too) and every engine reads. In guard mode, where the index check is elided, an alignment failure branches to a slow path that checks the bound explicitly whenever the table puts bounds first (D9).
   - Tests: `AtomicTrapOrder.unalignedAndOutOfBounds` in all four engines, and `GuardMode.unalignedOutOfBoundsAtomicTrapsInTableOrder` (Task 18).
6. **Byte order.** On s390x an atomic `add` on little-endian Wasm bytes is not a native atomic add.
   - Expected: `AtomicRmwTable::byteOrder` is `CommutesWithSwap` for `and`/`or`/`xor`/`xchg`/`cmpxchg` (swap the operands, one native atomic) and `NeedsCompareExchangeLoop` for `add`/`sub`.
   - Tests: `AtomicAccess.addIsLittleEndianOnEveryHost` and `InterpreterThreads.rmwOnBigEndian`, both in the s390x lane.
7. **Interrupt during `wait`.** An interrupt must end a parked `wait` and trap `Interrupted`, and the store must stay usable for later calls (which fail `Interrupted`, the sticky contract).
   - Expected (D7): `interrupt()` keeps spec §7's contract (callable from any thread, wait-free and lock-free) and P12 D6's extension of it: one release store of the flag, then the injected `IInterruptWake::wake()`, which is wait-free, allocation-free and async-signal-safe. A parked wait wakes through that seam (the futex, eventfd and pipe rows of `ParkWakeTable`). Only where no wake seam is injected does the waiter fall back to `waitInterruptSlice` slices.
   - Tests: `Wait.interruptWakesParkedWaitThroughTheSeam` (one row per `ParkWakeTable` entry; the park ends without any slice elapsing on `ManualClock`), `Wait.interruptEndsParkedWaitWithinOneSlice` (no seam: ends after at most one slice, counted on virtual time), `Wait.interruptBeforeWaitNeverParks`, `Interrupter.wakeIsAsyncSignalSafe` (each wake row is called from a signal handler in a `[threading]` test while the target thread is parked; the wait ends `Interrupted`, and the row's body is checked against an allow-list of async-signal-safe calls: an atomic RMW, `futex(FUTEX_WAKE)`, `write`). The p99 ≤ 10 ms figure is measured in the Release performance job (Task 14), not in a sanitizer suite.
8. **No executor thread blocks.** A store driven by a P12 executor must not park its thread.
   - Expected (D8): an executor store defaults to `Trap` until P21b Task 19 and to `Suspend` after it; `createConcurrent` refuses `Block` with `ConcurrencyError::BlockingWaitOnExecutor`.
   - Tests: `AsyncThreads.executorStoreDefaultsToSuspend`, `AsyncThreads.waitSuspendsTheFiber`, `AsyncThreads.blockPolicyRefusedOnExecutor` (Task 19).
9. **Plain accesses to shared memory are race-free C++.**
   - Expected (D5): the interpreters' shared-memory load and store rows (v128 and `load_lane`/`store_lane` included), every bulk stub on a shared memory (`memory.copy`, `memory.fill`, `memory.init`), instantiation's active data segments, `memory.size`, `HostContext::callerMemory` and `MemoryInstance::bytes()` all go through the D5 primitives. Unshared memories keep `memcpy`.
   - Tests: `ThreadsTsan.racyGuestIsTsanClean` (two agents racing plain stores, under `clang-tsan`, zero reports), `ThreadsTsan.v128AndLaneAccessesAreClean`, `ThreadsTsan.dataSegmentWhileAnotherAgentRuns`, `HostContext.callerMemoryRefusesShared`, `InterpreterThreads.unsharedKeepsPlainAccess` (a lowering row check), `Threads.unsharedMemoryFromOtherStoreIsForeignImport` (pins D3's premise: an unshared memory stays bound to its store).

## Decisions

These decisions are made here, each with its reason and the alternatives considered. Executors do not reopen them; the owner may overturn any before Task 1.

- **D1: Two PRs, P21a now and P21b after the compilers.**
  - P21a (Tasks 0–14): the front end, text, the spec import, the shared-memory runtime, waiters, both interpreters, the API, the C rows, the scheduler, fuzzing and the interpreter benchmarks.
  - P21b (Tasks 15–21): both compilers, the P7/P8 rows, the P12 policy.
  - P21a's PR opens after P5–P8 merge, as P20a's does, so that the long compiler lanes are not asked to rebase onto a `MemoryType`/`MemoryView` change.
  - *Rejected:* one PR (it would block the interpreters and the API on unmerged compilers); merging P21a first (it would push a rebase onto the open P5–P8 branches).
- **D2: Which standard.**
  - The threads proposal is at phase 4. It is not part of the released Wasm 3.0, but the owner lifted it explicitly on 2026-11-29, and that note treats phase 4 as finished ("stack switching stays out until it reaches phase 4").
  - `Feature::Threads` is appended with `Standard::Proposal`, as wide-arithmetic and custom-page-sizes are. So `FeatureSet::wasm3()` excludes it, `all()` includes it, and Contour's `EngineFeatures` keeps it `Off`. It has no prerequisite. It combines with `Memory64` (wait64 and notify take i64 addresses) and `MultiMemory` (the memarg index).
  - Out, each as an `exclude` row or a non-goal with its reason:
    - shared-everything threads (`shared` on globals, tables, functions and heap types; `thread.spawn`; `pause`), which is not finished;
    - wasi-threads, an interim proposal (anti-goal);
    - the component model's threading built-ins;
    - the JS API's `Atomics` integration.
  - The roadmap's "`wasi-threads` only if it is current when planned" is decided here: it is not current. It is a legacy interim proposal that the WASI 0.3 line supersedes.
- **D3: Memory model mapping.** All Wasm atomics are sequentially consistent, and plain accesses are unordered. The mapping is the C++11 seq_cst mapping, which is proven sound and is what V8, SpiderMonkey and Wasmtime/Cranelift emit. One row per (operation, width) in each target's selection table:

  | Wasm | Interpreters (C++) | x86-64 | arm64 + LSE | arm64 LL/SC fallback |
  |---|---|---|---|---|
  | atomic load | `atomic_ref::load(seq_cst)` | `mov` / `movzx` | `ldar[b\|h]` | `ldar[b\|h]` |
  | atomic store | `store(seq_cst)` | `xchg` (implicitly locked) | `stlr[b\|h]` | `stlr[b\|h]` |
  | `add`/`sub` | `fetch_add`/`fetch_sub` (CAS loop on big-endian) | `lock xadd` (+ `neg` for sub) | `ldaddal` (of the negated value for sub) | `ldaxr; add; stlxr; cbnz` |
  | `and`/`or`/`xor` | `fetch_and`/`or`/`xor` | `lock cmpxchg` loop; `lock and/or/xor` when the result is unused (a row) | `ldclral` (of `~v`) / `ldsetal` / `ldeoral` | `ldaxr; op; stlxr; cbnz` |
  | `xchg` | `exchange` | `xchg` | `swpal` | `ldaxr; stlxr; cbnz` |
  | `cmpxchg` | `compare_exchange_strong` | `lock cmpxchg` (fixed `rax`) | `casal[b\|h]` | `ldaxr; cmp; b.ne; stlxr; cbnz` (`clrex` on the early exit) |
  | `atomic.fence` | `atomic_thread_fence(seq_cst)` | `mfence` | `dmb ish` | `dmb ish` |

  - **Narrow forms.** The result is zero-extended to the value type. The expected and replacement values of a narrow cmpxchg are wrapped to the width first (Review Focus 4).
  - **Atomics on an unshared memory** keep the alignment trap but lower as plain accesses (`AtomicAccessTable` column `unsharedLowering = Plain`): no other agent can observe the memory, and validation knows each memory's sharing statically. This saves the `lock` cost for single-threaded toolchains that emit atomics anyway (wasi-libc built with threads). The premise is master's rule that an unshared memory is bound to its store (an import from another store fails `ForeignImport`); `Threads.unsharedMemoryFromOtherStoreIsForeignImport` (Task 10) pins it, so a later relaxation of that rule breaks a named test before it breaks this lowering.
  - **`memory.size` on a shared memory** is a seq_cst read of the length (`mov` on x86-64, `ldar` on arm64; `load(seq_cst)` in the interpreters). It refreshes the cached bound and is in the `Effect::Atomic` set (D4).
  - **arm64 form choice.** The LSE rows carry `Requires = Lse`; the LL/SC rows are the baseline fallback, chosen by the embedder's `CpuFeatures`. Both mappings are seq_cst-correct and interoperate, so stores compiled with and without `Lse` may share one memory.
  - *Rejected:*
    - `mov` + `mfence` for x86 stores (slower than `xchg` on every current core);
    - `dmb`-bracketed plain accesses on arm64 (slower than `ldar`/`stlr`);
    - outline-atomics calls (`__aarch64_ldadd4_acq_rel`), which put a call and a runtime check in hot code that the embedder's `CpuFeatures` already decides at load time.
- **D4: Shared memory never moves, and it owns its length as one atomic.**
  - **The effective maximum.** At creation the declared maximum is clamped to the smallest of: the declared maximum; the defining store's **remaining** `maxMemoryBytes` budget (or `SharedMemoryOptions::maxBytes` for an embedder-created memory); and what `ISharedMemoryAllocator::reservableBytes()` reports (FreeBSD's address-space cap, `RLIMIT_AS`, a 32-bit host). The result is immutable. It is reported through `SharedLinearMemory::effectiveMaximumPages()` and `api::SharedMemory::effectiveMaximumPages()` and recorded in the creating store's `RefusalScope` as a clamp note, so a guest declaring 65,536 pages (or a memory64 maximum of 2^48) does not refuse at creation. A grow past the effective maximum fails (`memory.grow` returns −1), which the proposal allows. The validator ensures every shared memory declares a maximum.
  - **The reservation** depends on the bounds strategy fixed at creation (D9): explicit mode reserves `effectiveMaximumBytes + requiredTailBytes`; guard mode (memory32 only) reserves the whole memory32 index range plus P7's guard, independent of the maximum, so the index check can be skipped. Pages past the length stay uncommitted. An importing store whose strategy needs more than the reservation provides refuses the import (`Store.guardShortfallRefusedOnImport`).
  - A grow commits pages under the memory's own `std::mutex`, which serializes concurrent grows from several stores. Then it publishes the new length with a seq_cst store to the memory's own `std::atomic<uint64_t>` length, after the pages are readable.
  - **P21a (master has no `MemoryView`):** `SharedLinearMemory` owns the atomic length itself, and every importing store's `MemoryInstance` refers to the one `SharedLinearMemory`, not to a copy. So no per-store length goes stale, and P4's `memoryGeneration` stays a store-local cache key that shared memories do not use. **P21b Task 15** points P5's `InstanceContext` memory slot at a P5-layout `MemoryView` embedded in the `SharedLinearMemory`, whose `bytes` field is that same atomic.
  - **Reads of the bound:**
    - Interpreters: `length.load(relaxed)` at every shared access. This is one plain load on x86-64 and arm64. It costs no reload logic, and it is always fresh.
    - Compiled code: the bound is an SSA `memoryBound` value as P5 defines it. A new `Effect::Atomic` invalidates the `ReadsContext` values of shared memories, as `Call` invalidates all of them. Its set: every atomic instruction, wait, notify, fence, `memory.size` on a shared memory (a seq_cst read that refreshes the bound), and, **under `ObserverPolls::Emitted`, every schedule-point poll** (D10). An atomic's own bounds check reads the bound after its `Atomic` poll, because the poll may hand the baton to an agent that grows the memory.
  - **Why this is enough:** another agent's grow can only become visible to this agent through a synchronizing operation (an atomic, `memory.size` or a call). A bound cached between two synchronizing operations is allowed to be older. Under the scheduler, a schedule point is where another agent can run, so it is treated as synchronizing; that keeps T1 exact (Review Focus 1). Task 0 records the proposal's wording on this ("memory.grow on a shared memory is an atomic event; the length observed is monotonic"). If the pinned text is stricter, D4 falls back to the interpreters' rule (a fresh bound per access) in compiled code, which costs one load per access.
  - **Accounting:** a shared memory is charged **once, at its effective maximum**, against the `maxMemoryBytes` of the store that defines it, or against `SharedMemoryOptions::maxBytes` for an embedder-created one. A grow charges nothing more.
    - Why: grows arrive from many stores' threads. Charging per grow would mutate one store's counters from another store's thread, a cross-thread race on state that the existing "one thread at a time" contract leaves unguarded.
    - An importing store charges one `Limit::Memories` and no bytes.
    - The grow refusal is reported in the *growing* store's `RefusalScope`.
  - *Rejected:* a movable shared memory with a global stop-the-world on grow (needs a safepoint protocol across stores); per-store view copies refreshed by a broadcast (a cross-thread write into every store).
- **D5: Plain accesses, bulk operations and host access on shared memories.**
  - A racy guest is valid Wasm, but a racy `memcpy` is a data race, and so UB, in C++. So for shared memories only:
    - the interpreters' plain load and store rows use relaxed `atomic_ref` when the access is aligned to its width, and relaxed byte-wise `atomic_ref<uint8_t>` when it is not;
    - **v128** loads and stores, and `load_lane`/`store_lane`, `load_splat`, `load_zero` and the extending loads, split into two relaxed 8-byte `atomic_ref` accesses when the address is 8-aligned and into relaxed byte accesses otherwise (no portable lock-free 16-byte atomic exists); a lane access uses its lane width's rule;
    - `memory.copy`, `memory.fill` and `memory.init` use relaxed copies that respect overlap direction: **word-wise only when both pointers are 8-aligned**, byte-wise otherwise (no realignment of one side against the other);
    - compiled code's shared bulk stubs, and the interpreters' where the target has one, call a per-target asm kernel (`rep movsb` emitted on x86-64; an `ldp`/`stp` kernel in `runtime/SharedCopyArm64.S`). Machine code is outside the C++ object model, so this is not a C++ race; the relaxed C++ copy stays the portable fallback (s390x, MSVC/arm64 until a MASM kernel exists);
    - **every other host path:** instantiation's active data segments (`sharedWrite`), `memory.size` (a seq_cst length load), `HostContext::callerMemory` (returns `std::nullopt` for a shared memory; host functions use the new `HostContext::callerSharedMemory(index)`, which hands out the `api::SharedMemory` primitives), and `MemoryInstance::bytes()` (a precondition that the memory is unshared; shared callers use `MemoryInstance::shared()`). A grep-based lint row in Task 7 lists every caller of `bytes()` and `callerMemory` and fails when a new one is added without a sharing check.
  - **The precise guarantee.** Every access Isoline makes to shared bytes is a relaxed or seq_cst `atomic_ref` of a width that is always lock-free (1, 2, 4 or 8 bytes, Task 6's `static_assert`), naturally aligned, or a per-target asm kernel. For same-size accesses this is race-free C++. Guests can also make **mixed-size overlapping** accesses (an 8-bit atomic inside a 32-bit one), and the C++ standard does not define overlapping `atomic_ref` objects of different sizes. For those, Isoline relies on the hardware's single-copy atomicity of each naturally aligned access on the supported targets (x86-64, arm64, s390x), which is what the proposal requires, and TSan, which models each as an atomic access of its own size, reports nothing. Isoline does not claim this case is defined by the C++ standard.
  - Unshared memories keep today's `memcpy` paths unchanged. Lowering and stub selection decide per memory, statically.
  - At the API, `Store::memoryRange` on a shared memory returns `MemoryAccessError::SharedMemory`, because a raw `std::span` would invite a data race. `api::SharedMemory` offers `read`, `write`, `atomicLoad`, `atomicStore` and `notify`, all built on the same primitives.
  - **Phases that hand out spans** must refuse shared memories explicitly rather than inherit `std::nullopt` by accident: P11's canonical ABI (a canon option's `memory`) and P14's WASI host functions (asks in "Dependencies").
  - *Rejected:* `memcpy` with TSan suppressions. It would hide real runtime races, and TSan lanes that need suppressions prove nothing.
- **D6: Byte order.**
  - Wasm memory is little-endian, and `runtime/AtomicAccess.hpp` implements every row for both host orders.
  - Loads, stores, `xchg`, `cmpxchg`, `and`, `or` and `xor` commute with a byte swap: the operands are swapped and one native atomic runs.
  - `add` and `sub` do not commute with a swap. On a big-endian host they run as a `compare_exchange_weak` loop (load, swap, op, swap, CAS).
  - `wait` compares the swapped loaded value.
  - The `AtomicRmwTable::byteOrder` column holds this. The s390x lane runs every row (gates).
- **D7: How `wait` and `notify` are implemented.**
  - **`WaiterTable` per shared memory:**
    - 64 stripes (`std::mutex` + intrusive FIFO list), chosen by a hash of the effective address;
    - records live on the waiting thread's stack: no allocation, so no host OOM;
    - FIFO order within one address, which is what the proposal requires.
  - **The record:** `WaitRecord { uint64_t address; IAtomicWaiter* waiter; std::atomic<WaitState> state; intrusive links; }` with `enum class WaitState : uint8_t { Queued, Waking, Notified, Removed }`. *Amended 2026-12-08 (P21b tuning round 3):* `Waking` is set by `notify` under the stripe lock before it calls `unpark`; `Notified` is stored (release) after `unpark` returns, and is notify's last access to the record. `waiter` is the parking store's own waiter, so a `notify` from any store, or from the host, wakes each record through the waiter that parked it.
  - **Two helper types** (Task 8): `ExpectedValue { uint64_t value; uint8_t widthBytes; }` (4 for `wait32`, whose value is the low 32 bits; 8 for `wait64`), and `WaitContext { IAtomicWaiter& waiter; IMonotonicClock const& clock; Interrupter const& interrupter; uint32_t maxWaiters; }`, built by the store from its `IWaitEnvironment` for each wait.
  - **`wait(address, expected, timeout)`:**
    1. Bounds, alignment and sharing checks (an unshared memory traps `ExpectedSharedMemory`).
    2. The `PollSite::AtomicWait` poll (interrupt, then one step). This is the only poll `wait` takes: `wait32`/`wait64` take no `PollSite::Atomic` poll, so their step charge and schedule points are the same with and without an observer. Every other `0xFE` instruction, `notify` and `fence` included, takes `Atomic`.
    3. The `WaitPolicy` check.
    4. Under the stripe lock: a seq_cst load and compare (on mismatch, result `NotEqual` = 1); `maxWaiters` checked (past it, trap `WaiterLimitExceeded`); the record enqueued with `state = Queued`.
    5. Unlock, then `record.waiter->park(record, deadline)`. **`park` loops on `record.state`:** it returns only once the state is no longer `Queued`, the interrupter has fired, or the deadline has passed by the paired clock. A slice or spurious wake re-checks all three and parks again; it never returns on a bare timeout. A `notify` that ran between the unlock and `park` has already set `Waking` or `Notified`, so `park` returns at once: no lost wakeup. *Amended 2026-12-08:* before it blocks, `park` may spin for `EngineConfig::parkSpin` spin-wait hints (default 0 = never; owner, 2026-12-08), checking the state, the interrupter and a finite deadline at each step.
    6. The outcome is decided, **interrupt first**. *Amended 2026-12-08:* a waiter that observes `Notified` (acquire) decides `Woken` without taking the stripe lock again, because `Notified` is notify's last access to the record; a waiter still `Queued` (timeout or interrupt) takes the stripe lock, under which the state can only be `Queued` or `Notified`, never `Waking`. Otherwise as before: if the interrupter has fired, the record is removed if still queued and the wait traps `Interrupted` (even if a notify also dequeued it); otherwise `Woken` (0) if the state is `Notified`; otherwise the record is removed and the outcome is `TimedOut` (2).
  - **`notify(address, count)`:** bounds and alignment checks; an unshared memory returns 0. Under the stripe lock, it dequeues up to `count` records of that address in FIFO order, sets each one's state to `Waking`, calls `record.waiter->unpark(record)`, then stores `Notified` (release). *Amended 2026-12-08:* the waiter may now decide on `Notified` without the lock (step 6), so `Notified` is the last access, not the lock release. **Every `unpark` returns before the stripe lock drops**, so the record (on the waiter's stack) is alive for the whole call: the waiter cannot pass step 6 until the lock is free. `unpark` never takes the stripe lock, and `park` never holds a waiter-internal lock while taking it, so the order is stripe → waiter and cannot deadlock. It returns how many it woke. `notify` is not a poll site: its work is bounded by `maxWaiters`. `api::SharedMemory::notify` runs exactly this path.
  - **Waking a parked wait on interrupt (P12 D6).** `interrupt()` keeps spec §7's contract (callable from any thread, wait-free and lock-free) in P12 D6's form: one release store of the flag, then the store's injected `IInterruptWake::wake()`, which P12 requires to be wait-free, allocation-free and async-signal-safe. P21 adds the wake rows a parked guest needs, as `ParkWakeTable` (one row each, `Requires` a platform):
    - `Futex` (Linux): the waiter parks with `FUTEX_WAIT` on a word owned by the wake object (shared ownership, so it outlives the store); `wake()` and `unpark` both bump the word (seq_cst RMW), then load the sleeper count (seq_cst) and call `FUTEX_WAKE` only when a thread sleeps; a waiter counts itself a sleeper (seq_cst `fetch_add`) before `FUTEX_WAIT`, so either the waker sees the sleeper or the kernel's compare sees the bumped word (*amended 2026-12-08*);
    - `EventFd` (Linux) and `Pipe` (other POSIX, P12's `core::platform::SystemPipe`): the waiter parks in `poll` on the fd with the remaining timeout; `wake()` and `unpark` write one byte through an `exchange` latch, as P12's `LoopInterruptWake` does;
    - every row's `wake()` is an atomic RMW plus `futex`/`write`, all async-signal-safe.

    The wake object is also the store's `IWaitEnvironment` waiter, so the record's waiter and the interrupt's wake are the same object. Where a P12 loop wake is also injected, `CompositeInterruptWake` calls both (each wait-free). **Where no wake seam is injected** (Windows and macOS until a row exists, or an embedder that passes none), `ConditionWaiter` parks in slices: `wait_until(min(deadline, now + waitInterruptSlice))` on a condition variable owned by the waiter, re-checking the state and the interrupter after each. `waitInterruptSlice` defaults to 1 ms (engine construction), which keeps spec §7's p99 ≤ 10 ms.
  - **Timeouts:** i64 nanoseconds; a negative value means forever; the deadline is `IMonotonicClock::now()` plus the timeout, saturating. A timeout of 0 still compares first, so a mismatch returns `NotEqual`.
  - **Interrupts:** the interrupt wins over a concurrent notify (step 6). A notified record still counts in `notify`'s result, and the waiter traps `Interrupted`, because the store is dead for good anyway.
  - *Rejected:* one global waiter list (contention across unrelated memories); heap-allocated records (an allocation per wait, and host OOM).
- **D8: `wait`'s policy per store, with the default resolved per store kind.** `enum class WaitPolicy : uint8_t { Block, Trap }` in P21a; Task 19 appends `Suspend`.
  - `Block` parks the thread. It is the default for a synchronous `api::Store`.
  - `Trap` traps `WaitNotAllowed`, for an embedder that runs a store on a thread that must never park (as a browser main thread must not).
  - `Suspend` (P21b Task 19) suspends the P12 fiber, so the executor thread runs on. A notify from another thread resumes the fiber through the executor's thread-safe post. **It is not declared in P21a**, so it cannot be requested before it has behaviour: it is refused by the type until P21b.
  - **Executor stores** (P12's `createConcurrent`) default to `Trap` until Task 19 lands and to `Suspend` after it. An explicit `Block` is refused by `createConcurrent` with a new row, **`ConcurrencyError::BlockingWaitOnExecutor`** (appended to P12's enum). Master has no `StoreError` and no fallible `Store` factory, so the refusal lives where a fallible factory already exists. That is how the roadmap's "never blocking an executor" holds.
  - A synchronous `Store` given `Suspend` (P21b) is a programmer error: it has no fiber to suspend. Its constructor checks it with `Require` and documents it on `StoreOptions::waitPolicy`.
- **D9: The bounds-check strategy for shared memories.** Shared memories use the same two modes as unshared ones (spec §7):
  - **Explicit:** the check is against the D4 bound, with the same Spectre mask (`interpreter::accessMask`, P5/P6 clamps). The alignment check (`ea & (width − 1)`) runs in the order of `AtomicTrapOrderTable`.
  - **Guard pages (P7, P21b Task 18):** the reservation covers the memory32 index range plus the guard (D4's guard-mode reservation, not the effective maximum), so the index check is elided. A shared memory's uncommitted reserved pages are `PROT_NONE`, so an access past the current length faults and P7's handler turns the fault into `OutOfBoundsMemoryAccess`.
    - **Every atomic memory instruction is a recorded fault site** (a P7 `TargetFaultRow` entry per emitted access: `lock`-prefixed forms, `xchg`, `ldar`/`stlr`, the LSE forms, and both halves of each LL/SC pseudo), so a fault in any of them maps to the trap and never escapes as SIGSEGV. `GuardMode.everyAtomicIsAFaultSite` checks the table against the emitted code.
    - **Trap order in guard mode.** If `AtomicTrapOrderTable` puts bounds before alignment, the inline alignment check's failure branch goes to a slow path that checks the bound explicitly (against the D4 length) and traps `OutOfBoundsMemoryAccess` if it fails, `UnalignedAtomic` otherwise. If the table puts alignment first, the slow path traps `UnalignedAtomic` directly.
  - Memory64 and custom page sizes stay explicit (spec §7).
  - Shared memories always use the reserved layout, so their base never moves and compiled code may keep it in a register across calls.
- **D10: Determinism and fuzzing.**
  - Concurrency is made deterministic by **serialized interleaving**, not by fibers. That works on master now and needs no P12.
  - Each agent is a store on a test-created OS thread. A test-side `InterleavingScheduler` holds one baton and acts as each store's `IPollObserver` and `IWaitEnvironment` (its waiter and its virtual clock).
  - At each schedule point the running agent hands the baton to an agent chosen by a seeded PRNG (or by an exhaustive enumerator for litmus rows). When every agent is parked, virtual time jumps to the earliest deadline.
  - **Schedule points are a column, not a list.** `PollSiteRow` gains two columns (D12): `emission` (`Always`, `ObserverOnly`) and `schedulePoint` (`No`, `Yes`). The `Yes` rows are `FunctionEntry`, `LoopBackEdge`, the new `Atomic` (before every atomic instruction except `wait`, D7 step 2) and the new `AtomicWait`. `Atomic` is `StepCharge::None` and `ObserverOnly`, so production and non-observed runs pay nothing. Every other row, P20's `Allocation`, `Collection` and `BulkGranule` included, is `schedulePoint = No` (a collection poll depends on heap state, so it could not be a cross-engine point); whichever of P20 and P21 merges second fills both columns for the other's rows.
  - Under `ObserverPolls::Emitted` every `schedulePoint = Yes` poll is in compiled code's `Effect::Atomic` set and invalidates the shared bounds (D4).
  - **Compiled code** emits `ObserverOnly` sites only under `CompileConfig::observerPolls = ObserverPolls::Emitted`. That config is part of the P8 key. A store with an observer refuses a module compiled without it (`InstantiateError::ObserverPollsMissing`) **only if the module contains an `ObserverOnly` site** (any `0xFE` instruction other than `wait`); a module without atomics instantiates either way, since both compilations are identical for it.
  - **The fast interpreter** lowers at module compilation, before any store or observer exists. It **lowers both forms**: a function containing an `ObserverOnly` site gets a second, observed body (`LoweredFunction::observedBody`) with the `Atomic` polls; every other function has one body. Instantiation picks the body set by whether the store has an observer. This costs memory only for functions with atomics and no branch in production code. *Rejected:* deciding at instantiation (re-lowering per store); a per-store flag tested before every atomic (a production branch).
  - **Lanes:**
    - **T1 (exact):** the same module, seed and limits on every engine give the same observations: each agent's results or trap, wait outcomes, the final memory hash and the step counts. It includes the grow-while-parked rows of Review Focus 1.
    - **T2 (real threads, production):** generated programs that are schedule-independent by construction (commutative RMWs, disjoint plain regions, wait/notify barriers with counters and **infinite** timeouts, so no barrier result depends on timing). They compare only schedule-independent state exactly, across engines and against Wasmtime (C API runner process): final memory, each agent's results, and traps. **Excluded from the comparison:** RMW and `cmpxchg` old values, wait results, notify counts, `memory.grow` results, and step counts, all of which depend on the schedule. The `RaceFree` generator drops each excluded value (it never flows into memory, a branch or a result), so what is compared is schedule-independent by construction. They run under TSan on the interpreters.
    - **T2s (single agent, production):** the unrestricted generator (races impossible with one agent) on production code, no observer, compared exactly (all observations, step counts included) across engines and against Wasmtime. This covers what the race-free generator cannot produce.
    - **T3 (litmus, compiled only, native hardware):** outcome sets are checked against the SC set.
  - *Rejected:* model checking each compiled binary (no tool for our machine code); fibers for agents (would make P21a wait for P12); comparing racy real-thread runs exactly (nondeterministic by nature).
- **D11: Limits, in their own table.**
  - Master's `LimitRow::value` reads a `StoreLimits`, and these two limits belong to a shared memory, not to a store. So they are a separate table, **`SharedMemoryLimitTable`**, of `SharedMemoryLimitRow { SharedMemoryLimit limit; std::string_view name; std::string_view field; uint64_t (*value)(SharedMemoryOptions const&) noexcept; }`, in `runtime/Limits.hpp` beside `LimitTable`, registered in `EnumTables.def`:
    - `SharedMemoryLimit::Waiters` (`SharedMemoryOptions::maxWaiters`, default 65,536, per shared memory; past it, trap `WaiterLimitExceeded`);
    - `SharedMemoryLimit::Bytes` (`SharedMemoryOptions::maxBytes`, default 4 GiB, for embedder-created ones; D4's clamp reads it).
  - `LimitTable` itself is unchanged. A store holds at most one parked waiter (one thread at a time), so waiters ≤ threads ≤ the embedder's choice. The limit bounds `notify`'s critical section and documents the cap (spec §7).
  - `maxMemories` counts shared memories as usual.
  - A reservation that fails is refused with `Refusal::HostMemory` at creation, never later.
- **D12: Traps and poll sites.**
  - Appended to `TrapTable`:
    - `UnalignedAtomic` ("unaligned atomic");
    - `ExpectedSharedMemory` ("expected shared memory");
    - `WaiterLimitExceeded`;
    - `WaitNotAllowed`.

    The two spec texts are confirmed by Task 0.
  - `PollSiteRow` gains the columns `emission` (`PollEmission : uint8_t { Always, ObserverOnly }`) and `schedulePoint` (`SchedulePoint : uint8_t { No, Yes }`), zero the existing behaviour. Every existing row is `Always`; `FunctionEntry` and `LoopBackEdge` are `schedulePoint = Yes`, the rest `No`; P20's rows as D10 says.
  - Appended to `PollSiteTable`:
    - `Atomic` (`StepCharge::None`, `ObserverOnly`, schedule point);
    - `AtomicWait` (`OneStep`, `Always`, schedule point), so a spin on `wait` with timeout 0 is metered like a loop.
  - The C mirror rows follow (P17a), and so does `docs/embedding.md`.
- **D13: The performance reference is Wasmtime 50.0.3 with threads and shared memory on, and the bar is merge-blocking.**
  - **Ruling.** The owner's standing rule of 2026-11-28, applied to P20 on 2026-11-30 and restated for this phase: match or beat the reference before merging, with no tune-later PR. That supersedes the 2026-11-27 "a miss does not block" note.
  - **Compiled bar (P21b):** on each blocking row, Isoline's compiled median ratio to Wasmtime plus the A/A spread is below 1.00 (P4's rule, as `cellsOver`; ruled 2026-12-08), x86-64 on the reference machine, using P4's `benchmark.py` methodology. Both sides run explicit bounds checks (`signals-based-traps=n`, P6's runner row). Guard mode is published as information.
  - **arm64 (resolved 2026-11-30, the owner's standing rule that P6 also meets ≤ 1.00 against Wasmtime):** arm64 is **merge-blocking** too, measured on native `ubuntu-24.04-arm`, LSE and LL/SC separately. For the LL/SC rows Wasmtime runs with Cranelift's `has_lse=false`, so both sides use the same instruction class.
  - **Metrics.** Single-agent rows use P4's instruction-count methodology. **Threaded rows use wall-clock time** (median of P4's repetition count, with the A/A spread), since instruction counts across threads say nothing about latency or contention.
  - **Contended rows are published only** (`contended-counter`, `spinlock-handoff`): their time measures the cache-coherence fabric more than the engine, and their variance is too high for a ≤ 1.00 bar. The uncontended and two-agent rows are blocking.
  - **Interpreter bar (P21a):** the fast interpreter is strictly faster than WAMR's fast interpreter (`WAMR_BUILD_SHARED_MEMORY=1`) on each blocking single-agent row, P4's bar shape. Multi-agent interpreter rows are blocking only if Task 0 finds that WAMR's embedding API can give several instances on several threads one shared memory, in which case `benchmarks/WamrThreadsRunner.cpp` runs them; otherwise they are **published only** (Isoline's figures, no WAMR column).
  - **No regression:** rows without threads must not regress (`benchmarks/baseline-instructions.json`, P4's noise rule). This is what the "unshared paths unchanged" claims of D3 and D5 mean in practice.
- **D14: Benchmark guests.**
  - **Blocking rows** are hand-written `.wat` kernels in `benchmarks/sources/threads/`, small, licence-free, and built by Isoline's own text format:
    - `atomic-counter` (an uncontended `i32.atomic.rmw.add` loop);
    - `atomic-cas-loop`;
    - `atomic-load-acquire-loop`;
    - `shared-array-sum` (plain loads on a shared memory: the bound strategy of D4 and D9);
    - `shared-memory-copy` (D5's bulk path, through the emitted `rep movsb` or the arm64 asm kernel; the relaxed C++ fallback would not meet the bar against Wasmtime's `memmove`, and is not what is measured);
    - `shared-memory-copy-backward` (added by Task 6's fix round 1: an overlapping `memory.copy` whose destination lies above its source, the path `rep movsb` cannot take forward; the kernels copy it from the end down in vector steps, and the emitted code must too);
    - `unshared-atomics` (D3's plain lowering);
    - `wait-notify-pingpong` (2 agents, round-trip latency);
    - `contended-counter` (4 agents);
    - `spinlock-handoff` (4 agents);
    - `spsc-ring` (2 agents).
  - **The multi-agent Wasmtime runner** is `benchmarks/WasmtimeThreadsRunner.cpp`, built as **its own executable, `wasmtime-threads-runner`, only in Release configurations without sanitizers** (never under ASan/TSan, never with MSVC `/MDd`, whose CRT the prebuilt archive does not match). It links the pinned prebuilt `wasmtime-c-api` and gives each agent a `wasmtime_store_t` on its own thread importing one `wasmtime_sharedmemory_t`. `benchmark.py` and the T2 differential lane drive it as a subprocess over a line protocol (module path, agent count, seed in; observations and timings out), so no Isoline test binary links Wasmtime. Where the runner is not built, the Wasmtime participant is skipped with a recorded reason, never silently. The Wasmtime CLI cannot spawn agents without wasi-threads, which is out (D2).
- **D15: Spec suite.**
  - `source.threads` pins WebAssembly/threads.
  - Only the threads-specific files are imported: `atomic`, `memory` and `imports`/`exports` with shared memories, `binary` shared-limits cases, and the litmus files (`LB`, `MP`, `SB`, their `_atomic` and `_wait` variants, `wait_notify`). Task 0 lists them.
  - Files of the fork that duplicate older core tests are `exclude` rows that name the 3.0 file superseding them.
  - The script commands `thread` and `wait` become `CommandKind::Thread` and `CommandKind::Wait`, in the JSON oracle path if `wasm-tools json-from-wast` 1.263.0 emits them (Task 0), and in P10's native runner regardless.
  - The runner runs each script twice: on real threads (one store per `thread`), and under `InterleavingScheduler` across 64 seeds. Each litmus `either` set must hold in both.
- **D16: The fuzz campaign is a merge gate.**
  - **P21a:** ≥ 100 CPU-hours each for:
    - reference × fast interpreter, lane T1, both dispatches;
    - reference × Wasmtime, single-agent (T2s) and T2 (through the runner process);
    - plus 25 CPU-hours of T2 under `clang-tsan`.
  - **P21b:** ≥ 100 CPU-hours each for:
    - reference × compiled x86-64 (T1, T2, T2s);
    - reference × compiled arm64 with LSE and with LL/SC (T1 and T2s), **under qemu-user** (`arm64-cross.sh --cpu max|cortex-a53`): T1 serializes the agents, so qemu's TCG not modelling weak ordering does not matter to it;
    - plus the T3 litmus budget (10^8 iterations per row per target), the **only** part that needs native hardware: x86-64 on the reference machine, and arm64 on GitHub's free `ubuntu-24.04-arm` runners through a `workflow_dispatch` campaign job (`.github/workflows/litmus-campaign.yml`, sharded under the 6-hour job limit and the Team plan, no paid runners).
  - No open finding at the end of either.
  - The campaigns use P15a's `scripts/fuzz-campaign.py` and its ledger if they are on master by then; otherwise P4's harness with the same accounting, written to `tests/fuzz/campaigns/p21{a,b}.json`. They respect `docs/fuzzing.md`'s 22:00–08:00 rule.

## Dependencies on P5–P8 and P12, and what each must provide

| Plan | State (2026-11-30) | P21 needs | Where |
|---|---|---|---|
| P5 | unmerged (`~/projects/isoline-p05`) | `intermediate::Effect` (P21 appends `Atomic`); fixed-register operands (already used for `div`; `cmpxchg` needs `rax`); `MemoryView`/`InstanceContext` memory slots as pointers (P21b Task 15 points a slot at the view embedded in `SharedLinearMemory`); `RuntimeStubTable` (wait/notify stubs, shared bulk stubs); `CompileConfig` (gains `observerPolls`); `llvm-mc` oracle | 15, 16 |
| P6 | unmerged (`~/projects/isoline-p06`) | `arm64::` selection and encoding tables; `CpuFeature` (in `compiler/machine/TargetDescription.hpp`) and `HostCpuFeatureProbe` arm64 files; post-RA pseudo-instruction expansion. **P6 rejected `Lse` rows ("no atomics"); P21 Task 17 appends `CpuFeature::Lse`**, with probes for Linux `HWCAP_ATOMICS`, FreeBSD `elf_aux_info`, macOS `hw.optional.arm.FEAT_LSE`, and Windows `PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE` | 17 |
| P7 | unmerged (`~/projects/isoline-p07`) | `IVirtualMemory` (reserve, commit, and a reservable-size query) for `ReservedSharedMemoryAllocator`; guard-mode rows and the fault handler for a shared memory's uncommitted pages; `TargetFaultRow`s for atomic accesses; `boundsStrategyFor` sees `Sharing` | 18 |
| P8 | unmerged (`~/projects/isoline-p08`) | key fields: `CpuFeatures` already covers `Lse`, and P21 adds `observerPolls`; serialization of the new operations' fixups | 18 |
| P11 | planned | an explicit refusal of a shared memory as a canon option's `memory` | none (P11's own task) |
| P12 | unmerged (`~/projects/isoline-p12`) | `api::IInterruptWake` (D6) and its `Interrupter` ownership; `ConcurrencyError` (P21 appends `BlockingWaitOnExecutor`); the default wait policy per store kind; a suspend/resume hook for a guest blocked in a host-level wait on a fiber, and a thread-safe post onto the store's `IExecutor` | 8 (the seam), 19 |
| P14 | planned | WASI host functions refuse a shared caller memory explicitly | none (P14's own task) |
| P10, P17a, P19a | on master | text format and native `.wast` runner; C mirror rows; enum-table and contract rules | 4, 5, 10 |
| P15a | not on any branch | `fuzz-campaign.py` (optional, D16) | 14, 21 |

**Asks to be written into the predecessor plans** (also recorded in the cross-plan notes, 2026-11-30 P21 section; each predecessor's spelling wins):
1. **P5:**
   - `Effect::Atomic` is appended after `Call`. It reads and writes memory, invalidates the shared memories' `ReadsContext` values, and is never removed, reordered across a memory effect, or merged. Its set: every atomic instruction, wait, notify, fence, `memory.size` on a shared memory, and, under `ObserverPolls::Emitted`, every schedule-point poll. If P5 prefers a column over a new enumerator, P5's spelling wins.
   - `memory.size` on a shared memory lowers as a seq_cst load of the length (`mov` on x86-64, `ldar` on arm64) and refreshes the cached bound.
   - The `InstanceContext` memory slot is a pointer, so it can point at a view embedded in a store-independent object.
2. **P6:** the "no atomics" rejection of `Lse` is lifted by P21; P6's plan gets a note pointing at P21 Task 17. The arm64 backend supports post-register-allocation pseudo-instructions with fixed registers, expanded after allocation, and a verifier hook that can refuse an instruction between an exclusive pair.
3. **P7:**
   - `MemoryRequest` gains `Sharing`. A shared request is reserved once (explicit mode: the effective maximum plus tail; guard mode: the memory32 index range plus guard) and never moved.
   - `IVirtualMemory` reports how many bytes it can reserve (FreeBSD's address-space cap, `RLIMIT_AS`), which D4's clamp reads.
   - Every atomic memory instruction is a recorded fault site.
4. **P11:** a canon option naming a shared memory is refused at component validation or instantiation with a named error, not by an incidental `std::nullopt` from `callerMemory` (unless Task 0 finds the component spec forbids it already, in which case P11's validator rule cites it).
5. **P12:** `IInterruptWake` keeps its D6 contract (wait-free, allocation-free, async-signal-safe), and P21 adds the futex, eventfd and pipe park-wake rows on it; if P21a lands first, it introduces the interface in P12's spelling. `ConcurrencyError` gains `BlockingWaitOnExecutor`. `createConcurrent` defaults the wait policy to `Trap` until P21b Task 19 and to `Suspend` after it. The fiber API exposes `suspendUntil(IWakeSource&)` and a cross-thread `resume` that posts to the executor.
6. **P14:** a WASI host function called from a guest whose memory is shared refuses with a named error (at link time where the import's memory is known), never a raw span.

## File structure

```
src/isoline/Features.hpp/.cpp                    Feature::Threads row                                      (T1)
src/isoline/binary/Types.hpp                     Sharing in MemoryType                                     (T1)
src/isoline/binary/Opcodes.def, Opcode.hpp,       0xFE rows; AtomicAccessTable, AtomicRmwTable               (T1)
                    AtomicAccess.hpp (new)
src/isoline/binary/Decoder.cpp, Encoder.cpp, Encodings.hpp                                                  (T2)
src/isoline/validate/Validator.cpp, Subtyping.cpp (import matching), ValidationError rows                 (T3)
src/isoline/text/*                               `shared`, atomic names, writer; Script Thread/Wait        (T4)
scripts/import-spec-tests.py, scripts/tools.lock, tests/spec/files.txt, tests/spec/*, tests/spec-native/*  (T0, T5)
src/isoline/runtime/AtomicAccess.hpp/.cpp, SharedBulk.cpp, SharedCopyArm64.S                            (T6)
src/isoline/runtime/SharedLinearMemory.hpp/.cpp, SharedMemoryReservation{Posix,Windows}.cpp               (T7)
src/isoline/runtime/LinearMemory.hpp, Store.hpp/.cpp, Limits.hpp, Instantiate.cpp, HostFunction.hpp/.cpp   (T7)
src/isoline/runtime/Waiting.hpp/.cpp (IWaitEnvironment, IAtomicWaiter, IMonotonicClock, ConditionWaiter,
                    SteadyClock, ParkWakeTable rows), WaiterTable.hpp/.cpp, Trap.hpp, Interrupt.hpp        (T8)
src/isoline/reference/ReferenceInterpreter.cpp, reference/Atomics.cpp                                      (T9)
src/isoline/api/SharedMemory.hpp/.cpp, Store.hpp/.cpp, Imports.hpp, Extern.hpp, Engine.hpp, Threads_test.cpp (T10)
src/isoline/c/detail/EnumRows.hpp, ErrorRows.hpp; modules export rows                                      (T10)
tests/threads/InterleavingScheduler.hpp/.cpp, ManualClock.hpp, Litmus.hpp                                  (T11)
src/isoline/interpreter/Operations.def, Lowering.cpp, TailCallAtomics.cpp, SwitchDispatch*.cpp, Threaded*  (T12)
tests/fuzz/ModuleGenerator.*, tests/differential/*                                                         (T13, T20)
benchmarks/sources/threads/*.wat, benchmarks/WasmtimeThreadsRunner.cpp, scripts/benchmark.py              (T14, T21)
src/isoline/compiler/intermediate/Operations.def, translation/Atomics.cpp, execution/RuntimeStubs.cpp     (T15)
src/isoline/compiler/x86_64/Selection.def, Encodings.def, LoweringAtomics.cpp                             (T16)
src/isoline/compiler/arm64/Selection.def, Encodings.def, LoweringAtomics.cpp; execution/CpuFeatureProbeArm64* (T17)
src/isoline/platform/* (P7 rows), src/isoline/cache/* (P8 rows)                                           (T18)
src/isoline/concurrency/* or component/* (P12 wait suspension)                                            (T19)
docs/threads.md (new), embedding.md, interpreter.md, compiler.md, conformance.md, fuzzing.md, performance.md;
                    mkdocs.yml nav row if P16a has landed                                                  (T14, T21)
```
(Each has its `*_test.cpp`.)

---

## P21a: on master now

### Task 0: Pins and feasibility (measurement, no library code)

**Files:**
- Modify: `scripts/tools.lock` (`source.threads`, the `wasmtime-c-api` rows).
- Create: `benchmarks/sources/threads/PROVENANCE.md`.

**Steps:**
- [ ] Pin WebAssembly/threads at a commit. List its threads-specific `.wast` files, and the duplicated older core files with the 3.0 file that supersedes each (D15).
- [ ] Record whether `wasm-tools json-from-wast` 1.263.0 emits `thread` and `wait` commands, and in what JSON shape. If it does not, Task 5 uses only the native runner for those files.
- [ ] Record the following from the pinned spec interpreter and the tests:
  - the exact trap texts ("unaligned atomic", "expected shared memory");
  - the trap order for an access that is both unaligned and out of bounds (→ `AtomicTrapOrderTable`), from the spec interpreter **and** from Wasmtime 50.0.3 (both explicit and signals-based modes); a disagreement is written down, the spec interpreter's order wins, and the T2s lane's Wasmtime comparison names that row as a known divergence;
  - the validation texts for a shared memory without a maximum and for an atomic alignment that is not natural;
  - whether the alignment immediate must equal the natural alignment exactly;
  - the proposal's wording on how a shared memory's length is observed (D4).
- [ ] Record the `wasm-tools smith` switches for threads and shared memory, and Wasmtime 50.0.3's `-W threads=y,shared-memory=y` behaviour.
- [ ] Pin `wasmtime-c-api` 50.0.3 per platform (SHA-256), and build a 2-agent smoke harness locally.
- [ ] Record whether the pinned WAMR source builds with `WAMR_BUILD_SHARED_MEMORY=1` and its fast interpreter, and whether its embedding API lets several instances on several threads import one shared memory. That decides whether `WamrThreadsRunner.cpp` exists or the multi-agent interpreter rows are published only (D13).
- [ ] Record the Cranelift flag spelling that turns LSE off in Wasmtime 50.0.3 (`-C cranelift-has-lse=false` or its C API equivalent) for D13's LL/SC rows.
- [ ] Record whether the pinned component-model spec allows a shared memory in a component's core modules or canon options. This decides whether Task 19 has a component case or only a core-on-fiber case.
- [ ] Record whether Apple Clang's libc++ on the `macos-15` runner provides `std::atomic_ref` (Task 6's probe).
- [ ] Write everything into the SDD ledger. Later "Task 0 records" references read it from there.
- [ ] Commit `chore(tools): pin the threads spec suite and the Wasmtime C API`.

### Task 1: The feature row, the type model and the opcode rows

**Files:**
- Modify: `Features.hpp/.cpp`, `binary/Types.hpp`, `binary/Opcodes.def`, `binary/Opcode.hpp`.
- Create: `binary/AtomicAccess.hpp`.
- Modify: `meta/EnumTables.def`.

**Interfaces:**
```cpp
namespace isoline::binary {
enum class Sharing : uint8_t { Unshared, Shared };
// MemoryType gains: Sharing sharing = Sharing::Unshared;
enum class AtomicOperation : uint8_t { Load, Store, Add, Sub, And, Or, Xor, Exchange, CompareExchange };
enum class ByteOrderRule : uint8_t { CommutesWithSwap, NeedsCompareExchangeLoop };
enum class UnsharedLowering : uint8_t { Atomic, Plain };
struct AtomicAccessRow { Opcode opcode; AtomicOperation operation; uint8_t widthBytes; ValueType value; UnsharedLowering unshared; };
struct AtomicRmwRow { AtomicOperation operation; ByteOrderRule byteOrder; std::string_view textStem; };
inline constexpr auto LastAtomicOperation = AtomicOperation::CompareExchange;
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Features.threadsIsAProposal` (`wasm3()` excludes it; `all()` includes it);
  - `Opcodes.atomicPrefixHas67Rows`;
  - `AtomicAccess.everyAtomicOpcodeHasOneRow` (a compile-time check);
  - `AtomicAccess.narrowRowsZeroExtend`;
  - `AtomicRmw.addAndSubNeedTheLoop` (D6);
  - `Types.memoryDefaultsToUnshared`.
- [ ] **Step 2:** Run → FAIL.
- [ ] **Step 3:** Implement.
- [ ] **Step 4:** Run the full suite → PASS. Mutation: mark `Add` as `CommutesWithSwap` → `addAndSubNeedTheLoop` fails.
- [ ] **Step 5:** Commit `feat(binary): the threads feature, shared memory types and the atomic opcode rows`.

### Task 2: Decoding and encoding

**Files:**
- Modify: `binary/Decoder.cpp` (limits flags `0x02`/`0x03` and their memory64 and custom-page-size combinations; the `0xFE` prefix; `atomic.fence`'s reserved byte), `Encoder.cpp`, `Decoder_test.cpp`.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Decoder.sharedMemoryFlags` (`0x03` → shared with a maximum; with the feature off, `MalformedLimitsFlags` as today);
  - `Decoder.sharedMemory64Flags` (`0x07`);
  - `Decoder.sharedTableIsMalformed` (table flag `0x03` stays malformed: shared tables belong to shared-everything);
  - `Decoder.everyAtomicOpcodeDecodes` (a generated body per row);
  - `Decoder.fenceReservedByteMustBeZero`;
  - `Encoder.roundTripsThreadsModules`.

  Update the existing `Decoder.malformedLimitsFlags` comment and the `0x02`/`0x03` cases for feature-off versus feature-on.
- [ ] **Steps 2–4:** As usual. Mutation: accept a non-zero fence byte → `fenceReservedByteMustBeZero` fails.
- [ ] **Step 5:** Commit `feat(binary): decode and encode shared memories and atomic instructions`.

### Task 3: Validation

**Files:**
- Modify: `validate/Validator.cpp`, the validation error rows, and import matching (sharing must match exactly).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Validator.sharedMemoryNeedsMaximum`;
  - `Validator.atomicAlignmentMustBeNatural` (smaller and larger both refused, per Task 0's rule);
  - `Validator.waitTypes` (`wait32`: `[addr i32 i64] → [i32]`; `wait64`: `[addr i64 i64] → [i32]`);
  - `Validator.atomicsOnMemory64TakeI64Addresses`;
  - `Validator.atomicsAllowedOnUnsharedMemory`;
  - `Imports.sharedDoesNotMatchUnshared` (both directions unlinkable);
  - `Validator.multiMemoryAtomicIndex`.
- [ ] **Steps 2–4:** Mutation: let `≤ natural` pass → `atomicAlignmentMustBeNatural` fails.
- [ ] **Step 5:** Commit `feat(validate): validate shared memories and atomic instructions`.

### Task 4: Text format

**Files:**
- Modify: `text/*` (the `shared` keyword in memory types; atomic instruction keywords taken from `Opcodes.def` rows; the writer; script values).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `TextReader.sharedMemoryType` (`(memory 1 2 shared)`);
  - `TextReader.everyAtomicKeyword` (one per row);
  - `TextWriter.roundTripsAtomics` (text → binary → text is identical);
  - `TextReader.sharedWithoutMaximumIsInvalidNotMalformed`.
- [ ] **Steps 2–4:** Mutation: drop one keyword row → `everyAtomicKeyword` fails.
- [ ] **Step 5:** Commit `feat(text): shared memories and atomic instructions in the text format`.

### Task 5: Spec import and the `thread`/`wait` commands

**Files:**
- Modify: `scripts/import-spec-tests.py` (the `threads` source; `thread`/`wait` in the JSON path if Task 0 found them), `tests/spec/files.txt` (rows), `tests/spec/Script.hpp` (append `CommandKind::Thread`, `CommandKind::Wait`; a `ThreadCommand { name, sharedModules, commands }`), `SpecCheck.cpp`, `tests/spec-native/*`.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `SpecScript.threadCommandParses`;
  - `SpecScript.waitJoinsWithDeadline` (a thread that never ends fails the script at the deadline; it never hangs);
  - `SpecCheck.threadGetsItsOwnStore`;
  - `SpecCheck.sharedModuleIsVisibleInThread`.

  The threads files are registered on the reference engine only and marked `WILL_FAIL` until Task 9 turns them green.
- [ ] **Steps 2–4:** Mutation: run a thread's commands on the parent's store → `threadGetsItsOwnStore` fails.
- [ ] **Step 5:** Commit `test(spec): import the threads suite and run thread and wait commands`.

### Task 6: Atomic primitives over memory bytes

Runs before Tasks 7 and 8: shared memory's data segments and host access, and `wait`'s compare, are built on these primitives, and the `atomic_ref` probe decides the fallback before anything depends on it.

**Files:**
- Create: `runtime/AtomicAccess.hpp/.cpp`, `runtime/SharedBulk.cpp` (D5's relaxed copy, fill, init and `sharedWrite`), `runtime/SharedCopyArm64.S` (D5's kernel; the x86-64 one is emitted, P21b Task 16, and the interpreters use `rep movsb` through a one-instruction `.S` on x86-64 too, MASM on MSVC).
- Modify: `cmake/IsolineLanguageFeatures.cmake` (an `atomic_ref` probe row; if it fails, `__atomic` builtins on GCC/Clang and `_Interlocked*` on MSVC behind the same header).

**Interfaces:**
```cpp
namespace isoline::runtime {
template <binary::AtomicOperation Operation, typename T, std::endian HostOrder = std::endian::native>
[[nodiscard]] T atomicReadModifyWrite(std::byte* address, T operand) noexcept;                 // little-endian Wasm bytes
template <typename T, std::endian HostOrder = std::endian::native>
[[nodiscard]] T atomicCompareExchange(std::byte* address, T expected, T replacement) noexcept; // wraps both to T
template <typename T> [[nodiscard]] T sharedPlainLoad(std::byte const* address) noexcept;      // relaxed; byte-wise if unaligned
template <typename T> void sharedPlainStore(std::byte* address, T value) noexcept;            // relaxed; byte-wise if unaligned
[[nodiscard]] V128 sharedVectorLoad(std::byte const* address) noexcept;                        // two 8-byte halves if 8-aligned, bytes otherwise
void sharedVectorStore(std::byte* address, V128 value) noexcept;
void sharedCopy(std::byte* destination, std::byte const* source, uint64_t bytes) noexcept;     // relaxed, overlap-safe;
                                                                                               // word-wise only if both are 8-aligned
void sharedWrite(std::byte* destination, std::span<std::byte const> source) noexcept;          // data segments, host writes
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `AtomicAccess.addIsLittleEndianOnEveryHost` (`HostOrder = big` instantiated on every host, plus the s390x run);
  - `AtomicAccess.everyRowAgreesWithItsScalarKernel` (generated per row × width);
  - `AtomicAccess.cmpxchgWrapsExpected`;
  - `SharedBulk.copyOverlapsBothDirections`;
  - `SharedBulk.copyIsByteWiseUnlessBothAligned` (a counting test double of the word and byte steps, for each of the four alignment combinations of source and destination);
  - `SharedBulk.unalignedPlainLoadIsByteWise`;
  - `SharedBulk.vectorAccessSplitsByAlignment` (v128 at 8-aligned and odd addresses; `load_lane` at each lane width);
  - `SharedBulk.asmKernelMatchesRelaxedCopy` (every length 0–257 and both overlap directions, kernel against the C++ fallback);
  - `AtomicAccess.isAlwaysLockFree` (a `static_assert` for 1, 2, 4 and 8 bytes);
  - `ThreadsTsan.sharedCopyRacingStoresIsClean` (`clang-tsan`).
- [ ] **Steps 2–4:** Mutations: let `sub` commute with the swap → `addIsLittleEndianOnEveryHost` fails under `HostOrder = big`; copy word-wise when only the destination is aligned → `copyIsByteWiseUnlessBothAligned` fails.
- [ ] **Step 5:** Commit `feat(runtime): byte-order-aware atomic access to linear memory`.

### Task 7: Shared linear memory in the runtime

**Files:**
- Create: `runtime/SharedLinearMemory.hpp/.cpp`, `SharedMemoryReservation{Posix,Windows}.cpp` (mmap/VirtualAlloc reserve plus commit). These are throwaway: **if P7 has merged when P21a rebases, the rebase replaces them with P7's `IVirtualMemory`** instead of waiting for Task 18 (ledger note).
- Modify: `LinearMemory.hpp` (`MemoryRequest::sharing`; `ISharedMemoryAllocator` with `reservableBytes()`), `Store.hpp/.cpp` (a `MemoryInstance` holds either storage kind; `bytes()` gains the unshared precondition and `shared()` the shared path; shared memories are charged at their effective maximum, D4), `Limits.hpp` (`SharedMemoryLimitTable`, D11), `Instantiate.cpp` (importing a shared memory from another store; active data segments through `sharedWrite`), `HostFunction.hpp/.cpp` (`callerMemory` refuses shared; `callerSharedMemory`), and a lint row listing the callers of `MemoryInstance::bytes()` and `HostContext::callerMemory` (D5).

**Interfaces:**
```cpp
namespace isoline::runtime {
struct SharedMemoryOptions { uint64_t maxBytes = uint64_t { 1 } << 32; uint32_t maxWaiters = 65'536; };
/// Store-independent, reference-counted, thread-safe; reserved once at its effective maximum, never moved.
class SharedLinearMemory {
public:
    [[nodiscard]] static std::expected<std::shared_ptr<SharedLinearMemory>, Refusal> create(
        binary::MemoryType const& type, uint64_t remainingBudgetBytes, BoundsStrategy strategy,
        SharedMemoryOptions const& options, ISharedMemoryAllocator& allocator) noexcept;
    [[nodiscard]] std::byte* base() const noexcept;                   // never changes
    [[nodiscard]] uint64_t sizeBytes() const noexcept;                // seq_cst load of the owned length
    [[nodiscard]] std::atomic<uint64_t> const& length() const noexcept; // what the interpreters read (relaxed) and P5's view wraps
    [[nodiscard]] uint64_t effectiveMaximumPages() const noexcept;    // D4's clamp, immutable
    [[nodiscard]] std::expected<uint64_t, Refusal> grow(uint64_t deltaPages) noexcept;   // old pages; serialized
    [[nodiscard]] WaiterTable& waiters() noexcept;
};
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `SharedLinearMemory.baseNeverMoves` (grow to the maximum; `base()` unchanged);
  - `SharedLinearMemory.concurrentGrowsSerialize` (8 threads grow by 1 page: final size = initial + 8, and the old sizes are a permutation; `[threading]`);
  - `SharedLinearMemory.growPublishesAfterCommit` (an injected `BlockingSharedMemoryAllocator` holds `commit` on a latch; a reader thread polls the length during the window and must see the old length until `commit` returns, then reads zeros, never a fault);
  - `SharedLinearMemory.maximumClampedToRemainingBudget` (declared 65,536 pages against a smaller budget; the clamp is reported and a grow past it returns −1);
  - `SharedLinearMemory.maximumClampedToReservable` (a test allocator reporting a FreeBSD-like cap);
  - `SharedLinearMemory.guardModeReservesTheIndexRange`;
  - `Store.sharedMemoryChargedAtMaximumOnce`;
  - `Store.importingStoreChargesNoBytes`;
  - `Store.growRefusalReportedInGrowingStore`;
  - `Store.sharedMemoryOutlivesItsCreator` (destroy store A; store B keeps using the memory);
  - `Store.guardShortfallRefusedOnImport`;
  - `Instantiate.sharedDataSegmentUsesSharedWrite`;
  - `HostContext.callerMemoryRefusesShared` and `HostContext.callerSharedMemoryReadsAndWrites`;
  - `Lint.everyBytesCallerChecksSharing`;
  - `SharedMemoryLimitTable.rowsReadTheirOptions` (row coverage);
  - `SharedLinearMemory.reservationFailureIsHostMemory` (capped with `prlimit`).
- [ ] **Steps 2–4:** Mutations: publish the length before committing → `growPublishesAfterCommit` fails deterministically (the reader sees the new length while `commit` is still held); charge the declared rather than the effective maximum → `maximumClampedToRemainingBudget` fails.
- [ ] **Step 5:** Commit `feat(runtime): shared linear memories, reserved and never moved`.

### Task 8: Waiters, the clock and the wait policy

**Files:**
- Create: `runtime/Waiting.hpp/.cpp` (`IWaitEnvironment`, `IAtomicWaiter`, `IMonotonicClock`, `SystemWaitEnvironment`, `ConditionWaiter`, `SteadyClock`, `ParkWakeTable` and its rows `Waiting{Linux,Posix}.cpp`), `WaiterTable.hpp/.cpp`.
- Modify: `Trap.hpp` (D12), `Interrupt.hpp` (the D12 rows and columns; the `Interrupter` shares ownership of an `api::IInterruptWake`, introduced here in P12's spelling if P12 has not merged), `Store.hpp` (`StoreServices` gains `IWaitEnvironment&`; `WaitPolicy`).

**Interfaces:**
```cpp
namespace isoline::runtime {
enum class WaitOutcome : uint8_t { Woken, NotEqual, TimedOut };          // the Wasm result codes 0, 1, 2
enum class WaitPolicy : uint8_t { Block, Trap };                         // Suspend appended in Task 19 (D8)
enum class WaitState : uint8_t { Queued, Notified, Removed };
struct MonotonicTime { uint64_t nanoseconds = 0; };
struct ExpectedValue { uint64_t value = 0; uint8_t widthBytes = 4; };    // 4: wait32 (low 32 bits), 8: wait64
class IMonotonicClock { public: virtual ~IMonotonicClock() = default; [[nodiscard]] virtual MonotonicTime now() const noexcept = 0; };
class IAtomicWaiter;
/// Intrusive, on the waiting thread's stack; in a list only while state == Queued.
struct WaitRecord { uint64_t address; IAtomicWaiter* waiter; std::atomic<WaitState> state; /* intrusive links */ };
class IAtomicWaiter {
public:
    virtual ~IAtomicWaiter() = default;
    /// Returns once record.state != Queued, the interrupter fired, or until has passed; loops on spurious wakes and slices.
    virtual void park(WaitRecord& record, MonotonicTime until, Interrupter const& interrupter) noexcept = 0;
    /// Called by notify under the stripe lock, after record.state = Notified; returns before the lock drops.
    virtual void unpark(WaitRecord& record) noexcept = 0;
};
/// The waiter and the clock it measures deadlines on, injected as one so they cannot be mismatched.
class IWaitEnvironment {
public:
    virtual ~IWaitEnvironment() = default;
    [[nodiscard]] virtual IAtomicWaiter& waiter() noexcept = 0;
    [[nodiscard]] virtual IMonotonicClock const& clock() const noexcept = 0;
};
struct WaitContext { IAtomicWaiter& waiter; IMonotonicClock const& clock; Interrupter const& interrupter; uint32_t maxWaiters; };
class WaiterTable {
public:
    /// Steps 4–6 of D7; Interrupted and WaiterLimitExceeded as traps.
    [[nodiscard]] std::expected<WaitOutcome, Trap> wait(uint64_t address, ExpectedValue expected, int64_t timeoutNanoseconds,
                                                        WaitContext const& context) noexcept;
    /// Wakes up to count records of address in FIFO order, each through its own record.waiter.
    [[nodiscard]] uint32_t notify(uint64_t address, uint32_t count) noexcept;
};
}
```

**Steps:**
- [ ] **Step 1: Failing tests** (all `[threading]`; the `ManualClock` ones deterministic):
  - `WaiterTable.notEqualReturnsOneWithoutParking`;
  - `WaiterTable.timeoutZeroComparesFirst`;
  - `WaiterTable.negativeTimeoutWaitsForever` (woken by notify, `ManualClock` never advanced);
  - `WaiterTable.notifyWakesFifo` (3 waiters, `notify(…, 2)` wakes the first two);
  - `WaiterTable.notifyCountZeroWakesNone`;
  - `WaiterTable.notifyOtherAddressWakesNone` (same stripe, a different address);
  - `WaiterTable.timeoutRemovesUnderLock`;
  - `WaiterTable.notifyRacingTimeoutWakesExactlyOnce` (10^5 rounds);
  - `WaiterTable.interruptedWaiterLeavesTheList`;
  - `WaiterTable.notifyBetweenUnlockAndParkIsNotLost` (a test waiter that holds the thread between step 5's unlock and `park` until a `notify` has returned; the wait returns `Woken` with no deadline advance);
  - `WaiterTable.parkNeverReturnsOnASliceAlone` (a waiter forced to report slices; the wait returns only on notify);
  - `WaiterTable.unparkCompletesBeforeUnlock` (an instrumented waiter records that the stripe lock is held for the whole `unpark`);
  - `WaiterTable.notifyUsesEachRecordsOwnWaiter` (two environments on one address; each records its own `unpark`);
  - `WaiterTable.limitTraps` (`maxWaiters` = 64, the 65th waiter → `WaiterLimitExceeded`);
  - `Wait.interruptWakesParkedWaitThroughTheSeam` (one section per `ParkWakeTable` row available on the host; ends with zero slices elapsed on virtual time);
  - `Wait.interruptEndsParkedWaitWithinOneSlice` (no seam; `ConditionWaiter` paired with a test clock inside one test environment: the number of slices between interrupt and return is ≤ 1, counted on virtual time; the p99 ≤ 10 ms figure is left to Task 14's Release performance job);
  - `Wait.interruptBeforeWaitNeverParks`;
  - `Wait.interruptBeatsNotify` (D7 step 6: notified and interrupted → `Interrupted`, and the notify still counts it);
  - `Wait.trapPolicyTraps`;
  - `Wait.deadlineSaturates` (`INT64_MAX`);
  - `Interrupter.wakeIsAsyncSignalSafe` (each wake row called from a signal handler while the target thread is parked; and the rows' bodies are checked against an allow-list of async-signal-safe calls);
  - `Interrupter.interruptIsWaitFree` (`interrupt()` is a store plus one `wake()` call, no lock, no allocation: run under an allocation-counting and lock-counting harness);
  - `PollSiteTable.atomicIsObserverOnly`, `PollSiteTable.schedulePointsAreTheFourRows`, `PollSiteTable.waitTakesOnlyAtomicWait`.
- [ ] **Steps 2–4:** Mutations: decide the outcome outside the lock → `notifyRacingTimeoutWakesExactlyOnce` fails under TSan; use LIFO → `notifyWakesFifo` fails; let `park` return on a slice without re-checking the state → `parkNeverReturnsOnASliceAlone` fails; drop the stripe lock before `unpark` → `unparkCompletesBeforeUnlock` fails.
- [ ] **Step 5:** Commit `feat(runtime): wait queues with an injected wait environment and interrupt wake`.

### Task 9: The reference interpreter (the oracle)

**Files:**
- Create: `reference/Atomics.cpp`.
- Modify: `reference/ReferenceInterpreter.cpp` (dispatch from `AtomicAccessTable` rows; `AtomicTrapOrderTable`; plain shared accesses, v128 and lane accesses through Task 6's primitives; `memory.size` as a seq_cst length load; `PollSite::Atomic` when observed; wait through `WaiterTable`).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `ReferenceAtomics.everyRowExecutes` (one module per row; results against `AtomicAccess` kernels);
  - `ReferenceAtomics.cmpxchg8WrapsExpected`;
  - `ReferenceAtomics.unalignedTraps`;
  - `AtomicTrapOrder.unalignedAndOutOfBounds`;
  - `ReferenceAtomics.waitOnUnsharedTraps`;
  - `ReferenceAtomics.notifyOnUnsharedReturnsZero`;
  - `ReferenceAtomics.atomicPollOnlyWhenObserved` (the poll count with and without an observer);
  - `SharedMemory.growPublishedByAtomicIsVisible` (2 real threads, 10^4 rounds);
  - `ReferenceAtomics.memorySizeIsSeqCstAndRefreshes`;
  - `ReferenceAtomics.waitTakesNoAtomicPoll` (D7 step 2);
  - `ThreadsTsan.racyGuestIsTsanClean`;
  - `ThreadsTsan.v128AndLaneAccessesAreClean` (two agents racing v128 and `load_lane`/`store_lane` on one region);
  - `ThreadsTsan.dataSegmentWhileAnotherAgentRuns` (a second module instantiated into a shared memory another agent is writing).

  The spec threads files on the reference engine turn green (real threads, plus 64 seeds once Task 11 lands).
- [ ] **Steps 2–4:** Mutation: swap the trap order → `unalignedAndOutOfBounds` and the spec `atomic` file fail.
- [ ] **Step 5:** Commit `feat(reference): shared memories and atomic instructions in the reference interpreter`.

### Task 10: The C++ API and the C rows

**Files:**
- Create: `api/SharedMemory.hpp/.cpp`.
- Modify: `api/Imports.hpp` (`define(module, name, SharedMemory)`), `api/Extern.hpp` (`Memory::sharing()`), `api/Store.hpp/.cpp` (`StoreOptions::waitPolicy` and `waitEnvironment`; `memoryRange` → `MemoryAccessError::SharedMemory` on shared memories; `Instance::sharedMemory(name)`), `api/Engine.hpp` (`EngineConfig::waitInterruptSlice`), `api/Threads_test.cpp`, `c/detail/EnumRows.hpp`, `ErrorRows.hpp`, the P18 export manifest, and the P17b hook list (the `isoline_shared_memory_*` surface mirroring `wasmtime_sharedmemory_*`).

**Interfaces:**
```cpp
namespace isoline::api {
class SharedMemory {                 // copyable handle; thread-safe; outlives stores
public:
    [[nodiscard]] static std::expected<SharedMemory, SharedMemoryError> create(Engine const& engine, MemoryType const& type,
                                                                              SharedMemoryOptions const& options = {});
    [[nodiscard]] uint64_t sizeBytes() const noexcept;
    [[nodiscard]] uint64_t effectiveMaximumPages() const noexcept;   // D4's clamp
    [[nodiscard]] std::expected<uint64_t, MemoryGrowthError> grow(uint64_t deltaPages) noexcept;
    [[nodiscard]] std::expected<void, MemoryAccessError> read(uint64_t offset, std::span<std::byte> into) const noexcept;
    [[nodiscard]] std::expected<void, MemoryAccessError> write(uint64_t offset, std::span<std::byte const> from) noexcept;
    template <typename T> [[nodiscard]] std::expected<T, MemoryAccessError> atomicLoad(uint64_t offset) const noexcept;
    template <typename T> [[nodiscard]] std::expected<void, MemoryAccessError> atomicStore(uint64_t offset, T value) noexcept;
    [[nodiscard]] std::expected<uint32_t, MemoryAccessError> notify(uint64_t offset, uint32_t count) noexcept; // WaiterTable::notify
};
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Threads.sharedMemoryAcrossStores` (4 stores on 4 threads, one embedder-created memory, a counter reaches 4 × 10^5; `[threading]`);
  - `Threads.exportedSharedMemoryImportedElsewhere`;
  - `Threads.hostNotifyWakesGuestWait`;
  - `Threads.hostNotifyReachesEachRecordsWaiter` (guests in two stores with different wait environments wait on one address; one host `notify` wakes both through their own waiters);
  - `Threads.unsharedMemoryFromOtherStoreIsForeignImport` (pins D3's premise);
  - `SharedMemory.effectiveMaximumIsReported`;
  - `Store.memoryRangeRefusesShared`;
  - `SharedMemory.unalignedAtomicLoadRefused`;
  - `Store.blockPolicyDefault` (a synchronous store defaults to `Block`; `WaitPolicy` has no `Suspend` yet, D8);
  - `CApi.trapRowsMirrorThreads` (the P17a mirror check);
  - the module export lint passes.
- [ ] **Steps 2–4:** Mutation: return a span for a shared memory → `memoryRangeRefusesShared` fails.
- [ ] **Step 5:** Commit `feat(api): shared memories between stores, the wait policy, waiter and clock`.

### Task 11: The deterministic interleaving scheduler and litmus rows

**Files:**
- Create: `tests/threads/InterleavingScheduler.hpp/.cpp`, `ManualClock.hpp`, `Litmus.hpp` (rows: SB, MP, LB, IRIW, 2+2W, each with its SC-allowed outcome set).
- Modify: `tests/spec*` (the 64-seed runs, D15).

**Interfaces:**
```cpp
namespace isoline::testing {
enum class ScheduleChoice : uint8_t { Seeded, Exhaustive };
class InterleavingScheduler final : public runtime::IPollObserver, public runtime::IWaitEnvironment {   // waiter + virtual clock
public:
    InterleavingScheduler(uint64_t seed, ScheduleChoice choice, uint32_t agents);
    [[nodiscard]] std::expected<std::vector<AgentObservation>, SchedulerError> run(std::span<AgentProgram const> programs,
                                                                                std::chrono::milliseconds deadline);
};
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Scheduler.sameSeedSameTrace` (the trace of schedule points is byte-identical over 100 runs);
  - `Scheduler.virtualTimeAdvancesWhenAllParked`;
  - `Scheduler.deadlockReportedNotHung` (two agents waiting forever → `SchedulerError::Deadlock`);
  - `Scheduler.isItsOwnWaitEnvironment` (the scheduler's waiter and virtual clock come from one `IWaitEnvironment`);
  - `Litmus.exhaustiveOutcomesEqualScSet` (reference engine: every interleaving of every row; the observed set equals the allowed set exactly, so the scheduler also proves it explores);
  - `SpecThreads.allSeedsPass`.
- [ ] **Steps 2–4:** Mutation: skip the schedule point before atomic stores → `exhaustiveOutcomesEqualScSet` fails because **LB and 2+2W** lose an allowed outcome (in LB each load is then fused with the following store, so both loads can no longer precede both stores; 2+2W loses interleavings of its paired stores). SB does not fail: its only store precedes a load that still has its schedule point.
- [ ] **Step 5:** Commit `test(threads): a seeded interleaving scheduler and SC litmus rows`.

### Task 12: The fast interpreter

**Files:**
- Modify: `interpreter/Operations.def` (atomic rows; separate shared and unshared plain-access rows, v128 and lane rows included), `Lowering.cpp` (the D3 and D5 choice per memory; D10's two bodies, `LoweredFunction::observedBody`, for functions containing an `ObserverOnly` site), `Instantiate` (picks the body set by whether the store has an observer), `TailCallAtomics.cpp` (new), `SwitchDispatch*.cpp`, `ThreadedDispatch.cpp`, `LoweringRows_test.cpp`.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `InterpreterThreads.everyRowMatchesReference` (both dispatches plus switch);
  - `InterpreterThreads.boundFreshAfterAtomic`;
  - `InterpreterThreads.unsharedKeepsPlainAccess`;
  - `InterpreterThreads.rmwOnBigEndian` (the s390x lane);
  - `InterpreterThreads.atomicPollParity` (the same poll sequence as the reference, observed);
  - `InterpreterThreads.observedBodyOnlyForAtomicFunctions` (a function without atomics has one body; the production body has no `Atomic` poll);
  - `InterpreterThreads.observerPicksObservedBody`;
  - `AtomicTrapOrder.unalignedAndOutOfBounds` on this engine.

  The spec threads files, real threads plus seeds, turn green.
- [ ] **Steps 2–4:** Mutation: cache the shared bound per invocation → `boundFreshAfterAtomic` fails.
- [ ] **Step 5:** Commit `feat(interpreter): shared memories and atomics in the fast interpreter`.

### Task 13: The generator and differential lanes T1 and T2

**Files:**
- Modify: `tests/fuzz/ModuleGenerator.*` (shared memories, atomics with mostly aligned addresses, wait/notify with small or virtual timeouts, multi-agent programs, grows interleaved with accesses to the new pages; a `RaceFree` mode for T2 that uses infinite barrier timeouts and drops every schedule-dependent value, D10), `tests/differential/*` (an `AgentObservation` with a per-lane comparison mask; the Wasmtime single-agent participant, and the C API runner process for T2).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Differential.threadsT1ReferenceVsInterpreter` (1,000 module × seed pairs, exact);
  - `Differential.threadsT2RaceFreeMatchesWasmtime` (skipped with a recorded reason where the runner process is not built);
  - `Differential.threadsT2MaskExcludesScheduleDependentValues` (the T2 mask excludes RMW old values, wait results, notify counts, grow results and step counts; T1's includes them);
  - `Differential.threadsT2sSingleAgentUnrestricted` (production code, no observer, the unrestricted generator, exact);
  - `Differential.growWhileParkedSameOnEveryEngine` (Review Focus 1: hand-written rows plus a generator mode);
  - `Differential.injectedDivergenceIsFound` (a test-only engine with `xchg` returning the new value is caught within the corpus);
  - `ModuleGenerator.raceFreeModeIsScheduleIndependent` (100 seeds on the reference engine give one outcome under the T2 mask);
  - `ModuleGenerator.raceFreeBarriersWaitForever` (every generated barrier `wait` has timeout −1).
- [ ] **Steps 2–4:** Mutation: drop the wait outcome from `AgentObservation` → `injectedDivergenceIsFound` fails for a wait-result divergence.
- [ ] **Step 5:** Commit `test(differential): threads lanes under the interleaving scheduler and on real threads`.

### Task 14: P21a gate: benchmarks, docs, campaign, PR

**Files:**
- Create: `benchmarks/sources/threads/*.wat`, `benchmarks/WasmtimeThreadsRunner.cpp` (the Release-only `wasmtime-threads-runner` executable, D14), `benchmarks/WamrThreadsRunner.cpp` (only if Task 0 found it possible, D13), `docs/threads.md`.
- Modify: `scripts/benchmark.py` (a `threads` group; columns `wasmtime`, `wamr`; a `metric` column per row, `instructions` or `wall-clock`; a `published-only` flag for the contended rows and, without a WAMR runner, the multi-agent interpreter rows; the runner driven as a subprocess), `docs/embedding.md` (shared memories, one store per thread, the wait policy, the interrupt slice, D4 accounting), `interpreter.md`, `conformance.md`, `fuzzing.md`, `performance.md`; `mkdocs.yml` and the P16 fence classes if P16a has landed.

**Steps:**
- [ ] **Step 1:** Benchmarks, in a Release build: the interpreter bar against WAMR on the blocking rows (D13; single-agent rows by instructions, threaded rows by wall clock); the published-only rows published; rows without threads within the noise rule; the Wasmtime columns published. The Release performance job also measures `Wait.interruptLatencyP99` (1,000 rounds, real threads, each wake row and the slice fallback; p99 ≤ 10 ms, spec §7) and records it in `performance.md`.
- [ ] **Step 2:** The D16 P21a campaign; the ledger in `tests/fuzz/campaigns/p21a.json`.
- [ ] **Step 3:** Coverage ratchet; Mull on `WaiterTable.cpp`, `AtomicAccess.cpp` and the validator's threads rules, with survivors triaged.
- [ ] **Step 4:** Once P5–P8 have merged: rewrite into semantic commits, rebase, push, and open `feat: Isoline P21a — threads on the interpreters`. The body carries spec counts, fuzz hours and findings, benchmark tables, coverage, the risk assessment and the impact on rows without threads.

---

## P21b: after P5–P8 (and P12 for Task 19)

### Task 15: Compiler IR and the runtime stubs

**Files:**
- Modify: `compiler/intermediate/Operations.def` (`atomicLoad`, `atomicStore`, `atomicReadModifyWrite`, `atomicCompareExchange`, `fence`, `checkAlignment`, `sharedMemorySize`; `Effect::Atomic`), `translation/Atomics.cpp` (new; D3's unshared lowering; `AtomicTrapOrderTable`; `ObserverPolls`; under `Emitted`, every `schedulePoint = Yes` poll carries `Effect::Atomic`, and an atomic's bounds check reads the bound after its poll), `execution/RuntimeStubs.cpp` (wait32, wait64, notify, and the shared bulk stubs), `CompileConfig`, and P5's `InstanceContext` memory slot, **pointed at the P5-layout `MemoryView` embedded in `SharedLinearMemory`**, whose `bytes` is the memory's own atomic length (D4).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Translation.atomicInvalidatesSharedBound`;
  - `Translation.memorySizeIsSeqCstAndInvalidates`;
  - `Translation.schedulePointPollInvalidatesSharedBoundWhenEmitted` (and does not when `ObserverPolls` is off);
  - `Translation.atomicChecksBoundAfterItsPoll`;
  - `ContextLayout.sharedSlotPointsAtTheMemorysView`;
  - `Translation.atomicDoesNotInvalidateUnsharedBound`;
  - `Translation.unsharedAtomicIsPlain`;
  - `Passes.atomicNeverMovedAcrossMemoryEffects`;
  - `Translation.observerPollsOnlyWhenConfigured`;
  - `Store.observerRefusesModuleWithoutObserverPolls` (only a module with an `ObserverOnly` site);
  - `Store.observerAcceptsAtomicFreeModuleWithoutObserverPolls`;
  - `CompiledThreads.boundReloadedAfterAtomic` (executed, real threads);
  - `CompiledThreads.boundReloadedAfterSchedulePoint` (under the scheduler: an agent parked at a `LoopBackEdge` while another grows touches the new pages without trapping, as the interpreters do).
- [ ] **Steps 2–4:** Mutations: make `Atomic` invalidate nothing → `boundReloadedAfterAtomic` fails; leave schedule-point polls out of the set → `boundReloadedAfterSchedulePoint` and `Differential.growWhileParkedSameOnEveryEngine` fail.
- [ ] **Step 5:** Commit `feat(compiler): atomic operations in the IR, and wait and notify stubs`.

### Task 16: x86-64 selection and encoding

**Files:**
- Modify: `x86_64/Selection.def`, `Encodings.def` (`lock` prefix, `xadd`, `cmpxchg`, `xchg`, `mfence`; the result-unused `lock and/or/xor` rows; `rep movsb` with fixed `rdi`/`rsi`/`rcx` and `std`/`cld` for the backward shared copy, D5), `LoweringAtomics.cpp`, the `llvm-mc` oracle samples.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `X86Atomics.everyRowEncodesAsLlvmMc`;
  - `X86Atomics.everySelectionRowExecuted` (row coverage);
  - `X86Atomics.storeIsXchg`;
  - `X86Atomics.cmpxchg16WrapsExpected`;
  - `X86Atomics.cmpxchgPinsRax`;
  - `X86Atomics.unusedOrUsesLockOr`;
  - `X86Atomics.sharedCopyIsRepMovsb` (both directions; the direction flag restored).
- [ ] **Steps 2–4:** Mutation: demote the store row to `mov` → `storeIsXchg` fails, and Task 20's SB litmus fails.
- [ ] **Step 5:** Commit `feat(x86_64): lock-prefixed atomic lowering`.

### Task 17: arm64: the `Lse` feature, the LSE rows and the LL/SC fallback

**Files:**
- Modify: `compiler/machine/TargetDescription.hpp` (append `CpuFeature::Lse`), `execution/CpuFeatureProbeArm64{Linux,FreeBSD,MacOS,Windows}.cpp`, `arm64/Selection.def` (LSE rows `Requires = Lse`, baseline LL/SC rows, each LL/SC loop **one post-register-allocation pseudo-instruction** with fixed registers, expanded after allocation, so no spill or reload falls between `ldaxr` and `stlxr`), the arm64 machine verifier (a rule refusing any instruction inside an exclusive pair other than the loop's own), `Encodings.def` (`ldar*`, `stlr*`, `ldaddal*`, `ldclral*`, `ldsetal*`, `ldeoral*`, `swpal*`, `casal*`, `ldaxr*`, `stlxr*`, `clrex`, `dmb ish`), `LoweringAtomics.cpp`.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `CpuFeatureProbe.lseAgreesWithTheKernel`;
  - `Arm64Atomics.everyRowEncodesAsLlvmMc`;
  - `Arm64Atomics.lseRowsNeedLse` (without `Lse` in `CpuFeatures`, the LL/SC rows are selected);
  - `Arm64Atomics.llscCmpxchg8WrapsExpected`;
  - `Arm64Atomics.llscLoopRetriesOnContention` (native, 4 threads);
  - `Arm64Atomics.llscLoopIsOnePseudo` (under maximal register pressure, the expanded loop contains only its own instructions);
  - `Verifier.refusesSpillInsideExclusivePair` (a hand-built sequence with a spill between `ldaxr` and `stlxr` is refused);
  - `Engine.lseModuleRefusedOnCpuWithoutLse` (`MissingCpuFeatures`, never SIGILL).

  Executed under `arm64-cross.sh --cpu max` (LSE) and `--cpu cortex-a53` (LL/SC), and natively on `ubuntu-24.04-arm`.
- [ ] **Steps 2–4:** Mutations: drop the `uxtb` before the LL/SC compare → `llscCmpxchg8WrapsExpected` fails under `cortex-a53`; expand the pseudo before allocation → `llscLoopIsOnePseudo` fails.
- [ ] **Step 5:** Commit `feat(arm64): LSE atomics with an LL/SC fallback chosen by CPU features`.

### Task 18: The P7 and P8 rows

**Files:**
- Modify: `ReservedSharedMemoryAllocator` → the P7 `IVirtualMemory` row (delete Task 7's reservation files, unless the P21a rebase already did), `boundsStrategyFor` (sees `Sharing`), the guard-mode reservation (the memory32 index range plus guard, D4), the fault handler's uncommitted shared pages, a `TargetFaultRow` per emitted atomic access, the guard-mode unaligned slow path (D9), the P8 key (`observerPolls`), serialization, and the loader checks.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `GuardMode.sharedPastLengthFaultsToTrap`;
  - `GuardMode.sharedIndexCheckElided` (row check);
  - `GuardMode.everyAtomicIsAFaultSite` (every emitted atomic access, LL/SC halves included, has a fault row; an atomic past the length traps, never SIGSEGV);
  - `GuardMode.unalignedOutOfBoundsAtomicTrapsInTableOrder`;
  - `CacheKey.observerPollsInKey`;
  - `CacheKey.lseInKey`;
  - `Cache.roundTripsAtomicCode`.
- [ ] **Steps 2–4:** Mutation: leave `observerPolls` out of the key → `observerPollsInKey` fails.
- [ ] **Step 5:** Commit `feat(platform,cache): shared memories in guard mode and the AOT key`.

### Task 19: `WaitPolicy::Suspend` on P12 fibers

**Files:**
- Modify: the P12 concurrency and fiber seam (spelling per P12), `WaitPolicy` (append `Suspend`), `createConcurrent` (default `Suspend`; `Block` refused with `ConcurrencyError::BlockingWaitOnExecutor`), the synchronous `Store` (a `Require` that its policy is not `Suspend`, D8), `WaiterTable` (a fiber-aware waiter whose `unpark` posts to the executor before the stripe lock drops, and whose record stays alive until the fiber resumes).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `AsyncThreads.waitSuspendsTheFiber` (the executor runs another task while the guest waits);
  - `AsyncThreads.notifyFromOtherThreadResumes`;
  - `AsyncThreads.blockPolicyRefusedOnExecutor` (`ConcurrencyError::BlockingWaitOnExecutor`);
  - `AsyncThreads.executorStoreDefaultsToSuspend`;
  - `AsyncThreads.interruptEndsSuspendedWait`;
  - a component case if Task 0 found shared memories permitted there.
- [ ] **Steps 2–4:** Mutation: resume inline on the notifier's thread → a TSan report and `notifyFromOtherThreadResumes` fail.
- [ ] **Step 5:** Commit `feat(concurrency): guest waits suspend fibers instead of blocking the executor`.

### Task 20: Compiled spec suite, differential lanes and litmus on hardware

**Steps:**
- [ ] **Step 1:** `spec.compiled.{deterministic,production}.threads.*`, green on x86-64 and arm64 (LSE and LL/SC), real threads plus seeds.
- [ ] **Step 2:** T1 and T2s for compiled x86-64 and arm64 (arm64 under qemu-user, LSE and LL/SC, D16), `Differential.growWhileParkedSameOnEveryEngine` on both compilers; T2 against the reference and Wasmtime (the runner process).
- [ ] **Step 3:** T3 litmus rows: `Litmus.storeBufferingForbidsBothZero`, `messagePassingForbidsStaleData`, `loadBufferingForbidsCycle`, `iriwForbidsDisagreement`, `twoPlusTwoWForbidsCycle`. They run through an **in-guest, litmus7-style iteration harness** (`tests/threads/LitmusHarness.wat`): each agent loops over N iterations inside the guest, with per-iteration variable slots in shared memory, a sense-reversing spin barrier between iterations, and outcomes recorded into a guest-side histogram read once at the end, so no host call or store entry sits between two iterations. 10^6 iterations per row in CI and 10^8 in the campaign, native only (qemu's TCG does not model weak ordering): x86-64 on the reference machine, arm64 on `ubuntu-24.04-arm` (D16).
- [ ] **Step 4:** Gate task. Mutation: replace `ldar` with `ldr` in the arm64 load row → `messagePassingForbidsStaleData` fails on native arm64 within the CI budget; if it cannot fail there, record why and rely on the campaign budget.
- [ ] **Step 5:** Commit `test(compiler): threads spec suite, differential lanes and hardware litmus`.

### Task 21: P21b gate: bar, campaign, docs, PR

**Steps:**
- [ ] **Step 1:** The D13 compiled bar against Wasmtime (the Release-only runner process for multi-agent rows; wall clock for threaded rows; contended rows published only), merge-blocking on x86-64 **and on arm64** (native `ubuntu-24.04-arm`, LSE and LL/SC separately, Wasmtime with `has_lse=false` for the LL/SC rows; the owner's rule, resolved in D13). Rows without threads show no regression.
- [ ] **Step 2:** The D16 P21b campaign; `tests/fuzz/campaigns/p21b.json`.
- [ ] **Step 3:** `docs/compiler.md` (the memory-model mapping table, `Effect::Atomic`, LSE versus LL/SC, the shared bound), `threads.md`, `performance.md`; the coverage ratchet; Mull on `translation/Atomics.cpp` and both `LoweringAtomics.cpp`.
- [ ] **Step 4:** PR `feat: Isoline P21b — threads in compiled code`, with the same body sections as P21a's.

## Out of scope

- Shared-everything threads: shared globals, tables, functions and GC types; `thread.spawn`; `pause`. P20 excludes shared GC types for the same reason.
- wasi-threads, and any guest-initiated thread creation. The embedder creates every thread.
- Park-wake rows for Windows and macOS (`WakeByAddress*`, `os_sync_wake_by_address_*` are not async-signal-safe); those hosts use the slice fallback until a safe row exists (D7).
- Atomics on tables and globals (they are not part of the finished proposal).
- The C API's shared-memory surface beyond the enum mirrors (P17b, from Task 10's hook list).
- Embedder-provided (hosted) shared memories for Contour's `IHostedEngine`. Contour has no need for them; a shared request through it is refused with `Refusal::Embedder`.

### Critical files for implementation
- ~/projects/isoline/src/isoline/runtime/LinearMemory.hpp and ~/projects/isoline/src/isoline/runtime/Store.hpp (on `origin/master`: `ILinearMemory`, `MemoryRequest`, `MemoryInstance`, `StoreServices`, charging)
- ~/projects/isoline/src/isoline/runtime/Interrupt.hpp (on `origin/master`: `Interrupter`, which gains P12 D6's shared `IInterruptWake`, and `PollSiteTable`, which gains the `Atomic`/`AtomicWait` rows and the `emission` and `schedulePoint` columns); ~/projects/isoline/src/isoline/runtime/Limits.hpp (`LimitRow` reads `StoreLimits`, hence D11's separate table) and ~/projects/isoline/src/isoline/runtime/HostFunction.hpp (`callerMemory`, D5)
- ~/projects/isoline/src/isoline/binary/Opcodes.def and ~/projects/isoline/src/isoline/binary/Types.hpp (on `origin/master`: the `0xFE` rows, `MemoryType`)
- ~/projects/isoline/src/isoline/interpreter/LittleEndian.hpp and ~/projects/isoline/src/isoline/interpreter/Bounds.hpp (on `origin/master`: byte order and Spectre masks, which `AtomicAccess.hpp` builds on)
- ~/projects/isoline-p05/src/isoline/compiler/intermediate/Operation.hpp (P5's `Effect`, which gains `Atomic`), with ~/projects/isoline-p05/src/isoline/runtime/Store.hpp (`MemoryView`) and P6's `~/projects/isoline-p06/src/isoline/compiler/machine/TargetDescription.hpp` (`CpuFeature`, which gains `Lse`); P12's plan, D6 and Task 17 (`IInterruptWake`, `ConcurrencyError`)
