# Isoline P20: Garbage Collection (Wasm 3.0 GC) Implementation Plan

> **2026-11-27 naming ruling:** interpreter/ → reference/, fastinterpreter/ → interpreter/, ExecutionEngine::Fast → Interpreter (P4 Task 15b).

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Isoline runs WebAssembly 3.0's garbage-collected types and instructions on all four engines, with the same results, traps, poll sites, step charges and limit points as the reference interpreter:
- struct and array types (packed `i8`/`i16` fields, mutability);
- `i31ref`;
- the `any`/`eq`/`i31`/`struct`/`array`/`none`, `func`/`nofunc` and `extern`/`noextern` hierarchies, with declared subtyping and iso-recursive type groups;
- `ref.eq`, `ref.test`, `ref.cast`, `br_on_cast`, `br_on_cast_fail`, `any.convert_extern` and `extern.convert_any`.

Memory comes from a per-store GC heap that the store's limits bound. A precise collector reclaims it. The collector can move objects and sits behind an `ICollector` seam. Its roots come from the interpreters' value stacks and slot frames, the compilers' stack maps, the store's own entities and host-held handles. The pinned spec suite's GC files run without a single GC skip. GC-generating modules are fuzzed differentially across every engine pair. GC guests from real toolchains are benchmark rows, measured against Wasmtime's GC.

**Architecture:**
- **New directory `src/isoline/garbagecollection/`** (namespace `isoline::garbagecollection`, spelled out as `compiler/registerallocation` is). It holds:
  - the object layout and its storage-type table;
  - `Heap`, the bounded per-store region reached through an injected `IHeapMemory`;
  - the root model: `IRootSource`, a `RootVisitor` over mutable cells, and a data-driven `RootEncoding` table with one row per cell shape (a `runtime::Value`, a `RawValue` cell, a fast-interpreter slot pair, a compiled `RefWord`);
  - `ICollector`, with `CopyingCollector` (Cheney semispace, the default), `NullCollector` (never reclaims) and the test-only `StressCollector` decorator, which collects and moves at every safepoint and poisons from-space.
- **The front end** extends existing tables rather than adding parallel paths. `binary::` gains composite and sub types, recursion groups, the GC heaps and the `0xFB` opcode rows. `validate::HeapTable` gains the `any` hierarchy, and declared subtypes become a supertype display per `TypeId` in the store. `text::` gains the GC syntax.
- **The runtime** generalizes P3's exception sweep into one collection. The exception arena stays address-stable as a non-moving space of the same collection. `Store` owns the heap and the collector, roots its globals, tables and element segments, and charges `StoreLimits::maxGcHeapBytes`.
- **The engines** are done in this order: the reference interpreter first (the oracle), then the fast interpreter, then both compilers. The compilers' work is safepoints and stack maps from register allocation, keyed by code offset, not by function, because P5/P6 frame descriptions are code ranges (P7 Task 4 ruling, 2026-11-29).
- **Two PRs** (Decision D1): **P20a** (Tasks 0–19: everything but compiled code, buildable on master now) and **P20b** (Tasks 21–27, with contingency Task 23b: both compilers, after P5–P8 and P5b). Task 20 (fibers' roots) goes with whichever of P20a and P12 lands second.

**Tech Stack:** C++23, CMake ≥ 3.25 + Ninja, Catch2 v3, core-cpp (vendored).

Pinned test tools from `scripts/tools.lock`:
- `wasm-tools` 1.263.0 (validator oracle, `smith` corpus with GC on);
- Wasmtime 50.0.3 (execution oracle and performance reference, GC enabled);
- `llvm-mc` (P5/P6 encoding oracle);
- a WAMR built with `WAMR_BUILD_GC=1`, which is new and pinned in Task 18;
- prebuilt GC guests, each pinned by SHA-256 (spec §6: prebuilt non-C++ artifacts are allowed as test inputs and fetched only by test targets).

**Spec:** `docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`. The relevant sections:
- §4: the GC non-goal, lifted 2026-11-29; the "latest finished standards only" rule; the anti-goals;
- §5 feature scope; §6 constraints and DI; §7 limits (every guest-growable host resource capped) and interrupt latency; §9 engines; §10 performance; §11 quality; §14 rule 4 (the AOT key covers the complete compile configuration); §15a (the GC cut, which this plan removes).

**Roadmap:** `docs/superpowers/plans/2026-11-25-isoline-roadmap.md` (rows P20a and P20b; P15b depends on both).
**Cross-plan notes (binding):** `…/2026-11-25-isoline-roadmap-crossplan-notes.md`: P19 contracts (enum tables, namespaces, `ISOLINE_PRECONDITION`), P16 doc fences, P18 export rows, the P7 frame-range ruling, and the 2026-11-30 P20 section (the asks of P5b and P12; the 2026-11-27 performance ruling marked superseded, see D13).
**Predecessors whose names this plan uses (their spelling wins):**
- P3 `Store`, `IExceptionRoots`, `PollSite`, `LimitTable`;
- P4 `Lowering`, `SiteRecord`, `DifferentialRunner`, `ModuleGenerator`, `benchmark.py`;
- P5 `intermediate::`, `CompiledCode`, `ContextLayout`, `RuntimeStubTable`, the `Ref` word;
- P5b, the compiler's language completion: typed function references, exception handling and **per-site stack maps for exnref roots** (P5 Decision "Exception roots");
- P6 `arm64::` rows; P7 `FrameDescription`, code ranges; P8 `CompiledCode` serialization and key; P10 `text::`; P12 fibers; P17a `c::detail` rows.

**Dependencies and start (summary; details in "Dependencies on P5–P8, P5b, P12"):**
- **Can start on master now:** Tasks 0–19 (P20a). They need only what is on `origin/master`: P1–P4, P10, P17a, P19a.
- **P20a opens its PR after P5–P8 merge** (roadmap order, D1). It rebases onto each as it lands, so the merge cost falls on P20a and not on the open compiler lanes.
- **P20b needs P5, P6, P7, P8 and P5b merged** (Tasks 21–27). P5b is the roadmap row "Compiler language completion"; it lands first, because P20b extends its stack maps rather than inventing its own.
- **Task 20 (fiber roots) belongs to whichever of P20a and P12 lands second.** If P12 is on master before P20a's PR opens, Task 20 runs in P20a, before Task 19. If P20a merges first, P12 carries Task 20 as one of its own tasks, from the ask recorded in the cross-plan notes. Either way, Task 26 reruns its tests on the compiled engine.

## Global Constraints

- Repository `contour-terminal/isoline`.
  - P20a works in the git worktree `~/projects/isoline-p20` on branch `feature/garbage-collection`, from `origin/master`.
  - P20b works in `~/projects/isoline-p20b` on `feature/garbage-collection-compiled`, from `origin/master` once P20a and its prerequisites have merged.
  - Fetch and rebase before every push and force-push. Never merge master in; never push to master.
  - The local `~/projects/isoline` master is 270 commits behind `origin/master`: always branch from `origin/master`.
- C++23. Namespace `isoline::` with **one sub-namespace per directory**. Identifiers are **spelled-out words**: `GarbageCollection`, `StructType`, `FieldIndex`, `Supertype`, `RecursionGroup`; never `Gc`, `Rtt`, `Fld` or `Rec`. Wasm text names (`struct.new`, `i31ref`) and the spec suite's paths (`core/gc/*`) are data and keep their spelling. `.hpp` with `#pragma once`, Doxygen `///` on every public declaration, and Isoline's `AGENT.md` in full.
- `std::expected` for every fallible API, with one error enum per subsystem, extended by appending rows. `enum class … : uint8_t` over `bool`, the negative or default case zero (`Finality::Open`, `Nullable::No`). One declaration per line; no C-style `for`.
- **DI for every ambient resource:**
  - the heap's memory: `garbagecollection::IHeapMemory`, default `HeapMemory` over `std::pmr`, a P7 `IVirtualMemory`-backed row in P20b;
  - the collector: `ICollector`, chosen by `CollectorKind` at engine construction and injected through `runtime::StoreServices` in tests;
  - the poll observer and the rounding mode as today.
  - No collector creates threads, reads clocks or allocates outside `IHeapMemory` and the store's `CountingArena`.
- **Configuration at construction:** `CollectorKind`, `StoreLimits::maxGcHeapBytes`, `maxHostRoots`, the collection trigger and the root policy are fixed when the engine or store is made. No setter changes them afterwards.
- **Data-driven, one row per thing:**
  - the storage types (size, alignment, packed-ness, canonical name);
  - the heap hierarchy (`HeapTable` rows);
  - cast targets by abstract heap (`CastTable`);
  - the GC opcode rows (`Opcodes.def`);
  - the fast interpreter's GC operations (`Operations.def`);
  - root encodings (`RootEncodingTable`), collectors (`CollectorTable`) and barrier kinds (`BarrierTable`);
  - limits (`LimitTable`), trap codes, poll sites;
  - the compilers' GC lowering sequences (selection rows);
  - each in the repository's row-order `static_assert` form, registered in `src/isoline/meta/EnumTables.def` in the same PR (P19 contract), with the new namespace added to `DiscoveredNamespaces`.
  - Adding an instruction, a heap or a root shape is adding a row. **Every row is exercised by a test**, and a row-coverage test asserts it (spec §11).
- **Determinism:**
  - In `ExecutionMode::Deterministic`, every engine reaches the same `AllocationLimitExceeded` and `StepLimitExceeded` points, because the root set, the object layout, the trigger and the step charge are all functions of Wasm-level state (D6, D7). GC work is charged in steps at allocation, never at collection, so where a collection happens never changes a step count.
  - Object addresses are never observable to a guest or a host.
  - Code generation stays byte-identical (P5 I9): stack maps are sorted by code offset, with total-order tie-breaks.
- **Safety (spec §4 anti-goals):**
  - A missed root, a stale handle or a forged reference is never undefined behaviour reachable from guest input or host misuse. It is a test failure in development (`StressCollector`, poisoned from-space) and an error value at the API.
  - The GC heap is a bounded region. Every compiled access is checked against its bound (D12).
  - Exhausting the heap is a trap or a refusal, never host OOM.
- **Implementer checklist** (`docs/superpowers/plans/isoline-brief-checklist.md`), binding on every task:
  - Every new check, guard, `Require`, error path and ordering rule is broken once on purpose; a named test must fail, and the task reports the mutation. A task's mutation runs in that task.
  - Never read `.error()`, `->` or `*` of an `expected` without asserting `has_value()` first.
  - Memory-bound tests run capped: `prlimit --as=$((6*1024*1024*1024))`, or for ASan `ASAN_OPTIONS=hard_rss_limit_mb=4096:allocator_may_return_null=1`.
  - Hostile inputs per task: 1,000,000 types, recursion groups of 10,000, subtype chains of depth 63 and 64, structs of 10,000 fields, `array.new_fixed` of 10,000 operands, an `array.new` of 2^32−1 `v128` elements (a byte size beyond u32), an allocation loop that fills `maxGcHeapBytes`.
  - Portability: GCC 14, Clang, Apple Clang/libc++, MSVC; no `std::views::enumerate`; `sizeof`-dependent assertions hold on all three standard libraries.
  - Bounded waits.
- Zero warnings with `-Werror` / `/WX`; clean clang-tidy; no `NOLINT` or mutes.
- Build, one heavy build at a time, niced, through Pace: configure with `-DPACE_SCHEDULER=127.0.0.1:6674` (it is baked in at configure time), then `unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; flock -o ~/.cache/isoline-build.lock nice -n 19 ionice -c 3 cmake --build --preset clang-asan -j8` when quiet mode is off (`-j4`, or quiet mode's own cap, while it is on), then `ctest --preset clang-asan`. Single test: `out/clang-asan/src/isoline/isoline_test "Name"`.
- **Gates:**
  - Every task: the full suite on `clang-asan`, clang-tidy, `/usr/bin/clang-format` (v22), `editorconfig-checker`.
  - Tasks 5, 11, 12, 17, 19, 22, 26 and 27: also `gcc-debug`, the s390x podman run of the fast interpreter's suites (`scripts/s390x-podman.sh`; byte order, D3), and the coverage run (`clang-coverage` + `scripts/coverage-check.py`). The ratchet only rises, and every new file enters it in the task that creates it.
  - Tasks 19 and 27 are the pre-merge gates: spec suite on every engine, fuzz campaign (D17), benchmark bar (D13).
- Commits use a Conventional Commits subject and end with exactly `Signed-off-by: Christian Parpart <christian@parpart.family>`, with no other trailer.
- This plan file is local and untracked: never `git add` anything under `docs/superpowers/`.

## Review Focus

1. **A stale reference after a move.** One root that an engine fails to report (a fast-interpreter scratch slot, a reference interpreter C++ local held across an allocation, a compiled value in a callee-saved register) dangles silently under a moving collector. Expected:
   - every engine passes the whole spec suite and the fuzz corpus under `StressCollector`, which collects and moves at every safepoint;
   - from-space is filled with `0xDEADBEEF` words and, under ASan, poisoned;
   - no derived heap address and no reference outside a root cell survives a safepoint.
   - Tests: `StressCollector.poisonsFromSpace` (Task 10), `ReferenceGc.allocationKeepsPoppedOperands` (Task 12), `InterpreterGc.noReferenceInScratchAcrossSafepoint` (Task 15), `CompiledGc.calleeSavedHoldsNoReference` (Task 22).
1b. **One root cell visited twice.** Aliasing is normal, not a bug: a fast-interpreter Local operand is the local's own slot, a P5b spill slot can back two operands, and a value a source reports may also sit in a span the collector was handed. Under a moving collector, forwarding the same cell twice reads a to-space offset as if it were from-space and corrupts the heap. Expected: the visitor contract is **"count every logical root, update each physical cell once"** (D18). A cell whose offset already lies in to-space is counted and left alone; `fields`/`pending` are a mutable `std::span<Value>` that never aliases a registered source; Constant-node operands are counted, never written. Tests: `CopyingCollector.cellVisitedTwiceForwardedOnce`, `CopyingCollector.aliasedCellsCountedEachTime` (Task 10), `InterpreterGc.localOperandAliasesItsSlot` (Task 15), `StackMaps.sharedSpillSlotForwardedOnce` (Task 22).
1c. **GC references in C++ locals outside the interpreters.** Instantiation (`referencesOf()` in `runtime/Instantiate.cpp`, which builds a segment's `std::vector<Ref>`; the constant-expression operand stack across a nested `struct.new`) and `api::Store::newStruct` (handles turned into offsets before the allocation) hold references a collection cannot see. Expected: the evaluator stack and the partly built segment are a `RootSourceRegistration` for their lifetime; the API resolves handles to offsets only after the allocation, from the root table. Tests: `Instantiate.nestedStructNewSurvivesCollection`, `Instantiate.partialSegmentIsRooted` (Task 11), `ApiAggregates.newStructResolvesHandlesAfterAllocating` (Task 13); `Instantiate.*` and `ApiAggregates.*` also run under `StressCollector`.
2. **The heap base after a safepoint.** A collection flips semispaces and may move the heap to a larger region, so the heap base (and every heap-relative address) changes at every safepoint, as the memory base does after `memory.grow`. Expected: base, active half start, bound and the display index (the safepoint-reload set) are reloaded from the context after every call and allocation in the fast interpreter and both compilers. Tests: `InterpreterGc.heapBaseReloadedAfterGrowth`, `CompiledGc.heapBaseReloadedAfterCall` (forced growth mid-call, executed).
3. **`call_indirect` and imports are subtype checks now, not TypeId equality.** A table slot holding a function whose type is a declared subtype of the expected type must be callable; a supertype must trap with `IndirectCallTypeMismatch`. Expected: an equality fast path, then a display check (D11), in all four engines. Tests: `ReferenceGc.callIndirectAcceptsDeclaredSubtype`, `InterpreterGc.callIndirectSubtypeSlowPath`, `CompiledGc.callIndirectSubtypeSlowPath`; spec `type-subtyping.wast`.
4. **Iso-recursive canonicalization across modules.** Two modules that declare the same recursion group get equal `TypeId`s per position. Groups that differ only in finality, in the supertype, in field mutability, or in which position of the group a type sits at must not. The algorithm must stay O(n log n) on hostile input (no adversarial hashing, no recursion on input). Tests: `TypeCanon.recursionGroupsEqualByPosition`, `TypeCanon.finalityDistinguishes`, `TypeCanon.hostileGroupsStayLinearithmic`; spec `type-canon.wast`, `type-rec.wast`, `type-equivalence.wast` with 0 GC skips.
5. **Packed fields and byte order.** `struct.get_s` of an `i8` field holding `0x80` is `-128`; `_u` is `128`. `array.new_data` of `i16` elements reads little-endian pairs on every host, s390x included (D3). Tests: `ObjectLayout.packedSignExtension`, `ReferenceGc.arrayNewDataIsLittleEndian`, run under the s390x podman lane by Task 17.
6. **An interrupt during a collection** pauses it; it never finishes the whole heap first, and it never leaves the heap observable half-collected. Expected (D7): polls at `PollSite::Collection` every `CollectionPollItems` units, charging no steps; on `Interrupted` the Cheney state (scan and free pointers, the grey region) stays in the store and the trap returns within `CollectionPollItems` units, which meets spec §7's p99 ≤ 10 ms. **Any next heap access** — a guest re-entry, a return from a host function into guest code, a host handle use, an API call on the store — resumes and completes the paused collection first. The next call on the same instance works (spec §7). Tests: `CopyingCollector.interruptPausesAndResumes`, `Store.hostAccessCompletesPausedCollection`, `Store.hostReturnCompletesPausedCollection`, `Store.instanceCallableAfterInterruptedCollection`; the p99 measurement in Task 19.
7. **Root parity in deterministic mode.** The same module, inputs and limits hit `AllocationLimitExceeded` at the same allocation in all four engines. Expected: every reference-typed Wasm local and operand of every active frame is a root in deterministic mode, none pruned as dead (D6, extending P3's exception-roots contract); the trigger counts bytes allocated since the last *real* collection, which stress collections do not reset. Tests: `Differential.allocationLimitAtSameSite` (Task 14, 17, 26), `Store.stressCollectionsLeaveTheTriggerAlone`; lane 1 compares `gcLiveBytes` after every call.
7b. **Lane 2 compares production with deterministic soundly.** `RootPolicy::Live` changes what survives a collection, so later collections and limit points differ; it must change no step count. Expected (D6): GC work is charged at allocation (one step per 64 bytes), so the two modes' step counts agree call by call; at the first call whose observations differ, deterministic mode must have stopped at a resource limit (`AllocationLimitExceeded`), and the lane stops comparing after that call. Tests: `Differential.productionMayOnlySucceedMore`, `Differential.laneTwoStopsAfterFirstLimitDivergence` (Task 26).
8. **Safepoints in out-of-line ranges.** An allocation slow path or a poll slow path moved to the end of a function (P7 Task 4) is its own `FrameDescription` range but runs on the function's frame. Expected: stack maps are looked up by return address, with frame-pointer-relative slots, never by "the function's range". Tests: `StackMaps.outOfLineSlowPathFindsItsMap`, P8's loader check `StackMapValidation.everySafepointInARange`.
9. **Host handles.** A GC reference the host holds is a root-table handle, never a heap offset (D9). Using one after its scope ended is an error value (`RefError::Released`), never a read of freed memory; one from another store is `RefError::WrongStore`; no generation wrap-around turns a stale handle into a valid one. Tests: `RootScope.releasedHandleIsRefused`, `RootScope.slotRetiredBeforeGenerationWraps`, `ApiAggregates.foreignStoreRefused`, `OwnedRoot.survivesCollections`, `HostCall.argumentsRootedForTheCall`.
10. **The display table under re-entrant instantiation.** A host function can instantiate a module that interns new types while compiled or interpreted frames hold a pointer into the displays. Expected (D11): one store-wide table, its displays in a `StableVector`, its index pointer in the safepoint-reload set. Tests: `Store.displaysStableAcrossReentrantIntern` (Task 4), `CompiledGc.displayIndexReloadedAfterCall` (Task 23).
11. **GC bulk work polls.** `array.new`, `array.new_data`, `array.new_elem`, `array.fill`, `array.copy`, `array.init_data` and `array.init_elem` of a huge length must not run unbounded between polls. Expected: they poll at `PollSite::BulkGranule` by P3's byte and element granules, and `LoopBackEdge`'s rule text names `br_on_cast` and `br_on_cast_fail`. Tests: `ReferenceGc.arrayFillPollsPerGranule`, `InterpreterGc.arrayCopyPollsPerGranule`, `PollSites.rulesNameEveryBranchingInstruction`.
12. **Nulls and views.** A null read back from a field, a table or a host value must compare and check the same on every engine; a view (`{Struct, heap Extern}`) must be checked by its view, not by its referent. Expected (D2, D3): every null is stored as its hierarchy's bottom (`none`, `noextern`, `nofunc`, `noexn`); `familyOf` and `ReferenceTable` decide a value's hierarchy from its heap view; `ref.eq` compares referents, never `Ref ==`. Tests: `ValueCheck.nullIsStoredAsBottom`, `ValueCheck.externalizedStructChecksAsExtern`, `ValueCheck.concreteStructFamilyIsAny`, `ReferenceGc.refEqIgnoresView`.
13. **A refused reservation at the flip.** `IHeapMemory::reserve` may refuse to-space. Expected (D4): the collection traps with nothing moved, every root untouched. Test: `CopyingCollector.refusedReserveTrapsWithNothingMoved`.

## Decisions

These are made here, each with its reason and the alternatives considered. Executors do not reopen them; the owner may overturn any before Task 1.

- **D1: Two PRs, P20a now and P20b after the compilers.**
  - P20a (Tasks 0–19) covers the front end, text, the spec import, the collector, the store, the reference and fast interpreters, the C++ API, the C rows, fuzzing and the interpreter benchmarks. Everything it touches is on master.
  - P20b (Tasks 21–27, and 23b if the bar needs it) covers both compilers. Task 20 (fiber roots) belongs to whichever of P20a and P12 lands second.
  - P20a's PR opens after P5–P8 merge (roadmap: "P4–P8 merged"). The reason is the hot spots that the open P5–P8 branches also touch: `binary/Types.hpp` (`Module::types`), `runtime/Value.hpp` (`RefKind`), `Trap.hpp`, `Interrupt.hpp` (`PollSite`), `validate/Subtyping`, `call_indirect` and `Store`. P20a carries that rebase cost, so the long compiler lanes are not asked to rebase onto a type-model change.
  - *Rejected:* one PR (it would block the interpreters, the API and the spec work on unmerged compilers for months); merging P20a first (it would push a cross-cutting rebase onto the open P5–P8 branches).
  - Same shape as P16a/b and P17a/b.
- **D2: A GC reference's representation.**
  - `RefKind` gains `Struct`, `Array` and `I31`, appended after `Exn`.
  - Inside the runtime and engines, `Ref::address` of a `Struct`/`Array` is its **byte offset into the store's GC heap**. Offset 0 is reserved, so no object is ever at 0. An `I31`'s address is its 31-bit payload.
  - `Ref::kind` says what the referent is. `Ref::heap.kind` says which hierarchy views it. The conversions **rewrite the heap only and never allocate**:
    - `extern.convert_any` sets heap `Extern` (null → `NoExtern`);
    - `any.convert_extern` sets heap `Any` (null → `None`).
    - A host `externref` internalized is `{Extern, heap Any}`; an object externalized is `{Struct, heap Extern}`. Converting back restores the original exactly, as the spec requires.
    - The collector traces by `kind` whatever the view.
  - **A non-null GC object's `Ref::heap.kind` is its view's top, `Any` or `Extern`, never `Concrete`.** Casts never rewrite it. The static type lives in the validator, the dynamic type in the object's header. So `heap.typeIndex` is unused by non-null objects, and D9 uses it for the handle's generation.
  - **Every null is stored as its hierarchy's bottom** (controller ruling, 2026-11-30): `ref.null t`, a defaulted field, a cleared table slot and a host-supplied null all carry `None`, `NoExtern`, `NoFunc` or `NoExn`, with `typeIndex` 0. No engine then depends on an immediate or on the containing object's field type to rebuild a null, and a null in a `RefWord` round-trips exactly. This is visible at the API (a null funcref reads back as `nofunc`); `docs/embedding.md` and Task 11's tests say so.
  - **Hierarchy checks read the view.** `runtime/ValueCheckTables.hpp`'s `ReferenceTable.top` (per `RefKind`) is replaced by a `ViewTable`, one row per (`RefKind`, view top) that is legal: `{Struct, Any}`, `{Struct, Extern}`, `{Array, Any}`, `{Array, Extern}`, `{I31, Any}`, `{I31, Extern}`, `{Extern, Extern}`, `{Extern, Any}`, `{Func, Func}`, `{Exn, Exn}`. `ValueCheck.cpp`'s `familyOf(Concrete)` asks the store for the type's composite kind through `CompositeTopTable` (func → `Func`, struct and array → `Any`) instead of assuming `Func`; a null's family is its bottom's.
  - **`ref.eq` never uses `Ref ==`**, which compares views and heap words: `runtime::referencesEqual(Ref, Ref)` is true when both are null, or both are `I31` with equal payloads, or both name the same object (equal kind and address). `Ref ==` stays exact identity, for tests.
  - `AbstractHeapType` gains `Any`, `Eq`, `I31`, `Struct`, `Array` and `None`, inserted before `Concrete`, which stays last. The renumbering of `Concrete` is safe because P8's key carries the build identity, so no stale artifact can survive it.
  - *Rejected:*
    - Wasmtime-style wrapper allocation for `any.convert_extern` (an allocation, so a safepoint, at every conversion);
    - a handle-table indirection for every object (one more load per field access in every engine);
    - widening `Ref` (it would touch the published `RefLayout`, `RawValue`, P5's Ref word and P17a's `layout.def` at once).
- **D3: One object layout for every engine and host.**
  - The header is 8 bytes: `TypeId` (u32) and an auxiliary u32 (the collector's forwarding word, 0 otherwise). Arrays add a u32 length, padded to 8.
  - Fields follow in **declaration order at natural alignment, capped at 8**, from `StorageTypeTable`: `i8` 1, `i16` 2, `i32`/`f32` 4, `i64`/`f64` 8, `v128` 8 (16 bytes in size). A reference field is 8 bytes, a `RefWord`: `kind | heap.kind << 8 | address << 32`, P5's Ref word.
  - Object sizes round to 8, and every object starts 8-aligned.
  - **`v128` is aligned to 8, not 16.** A 16-aligned field inside an 8-aligned object would be meaningless, and aligning objects to 16 only where they hold a `v128` would make the bump pointer's alignment depend on the type (padding that differs between a type and its subtype's prefix, and a second allocation path). The interpreters read `v128` fields with `memcpy`; compiled code uses unaligned vector loads (`movdqu`, `ldr q`), which cost nothing extra on the target CPUs.
  - Declaration order is what makes a subtype's layout a prefix of its supertype's, so a `struct.get` at a supertype's offset is right for every subtype. Reordering for padding would break that.
  - Fields are stored in **host byte order**. Only `array.new_data` and `array.init_data` convert, from little-endian (the only place bytes become elements).
  - A null read from a field or element is its hierarchy's bottom, exactly as it was stored (D2): the `RefWord` holds `Null` and the bottom heap, so nothing is rebuilt from the field's declared type. Task 7 checks this against how the pinned suite's `ref.null` results match.
  - Because this layout is the real heap layout, the limit charges real bytes, and those bytes are equal on every engine and host.
- **D4: The collector.**
  - **`CopyingCollector`, a Cheney semispace collector, is the default.** It is precise, compacting and deterministic (copy order = root order, then breadth-first), O(live), with bump allocation and **no write barrier**. It moves every live object at every collection, which is what proves the seam "moving-capable": a design that only claims to move would never be tested.
  - `NullCollector` never reclaims. It is Wasmtime's null-collector analogue and the benchmark floor, and it is what `CollectorKind::None` selects for short-lived stores.
  - **Both semispaces share one u32 offset range**, split by bit 31: half A is offsets `[8, 2^31)`, half B `[2^31 + 8, 2^32)`. Each half is backed by its own `IHeapMemory` region of its current size; `Heap` translates an offset by subtracting the active half's start. So "is this offset in to-space" is one compare, which D18 and the paused collection (D7) rely on.
  - **The 2× reserve is charged to `Limit::GcHeapBytes`.** `maxGcHeapBytes` bounds the bytes reserved from `IHeapMemory` at any instant, both halves included, so a collection's peak never exceeds it. The live (active) space is therefore at most `maxGcHeapBytes / 2`; from-space is released when a collection completes, so between collections the store holds one half. The semispaces grow by doubling within that bound. `docs/embedding.md` states the rule ("a guest holds at most half of `maxGcHeapBytes` live").
  - **A refused reservation traps with nothing moved.** To-space is reserved before the first object is copied; if `IHeapMemory::reserve` refuses, the collection returns `CollectionStop::ReservationRefused`, the allocation traps with `AllocationLimitExceeded`, and every root and every object is as it was. Host OOM never escapes.
  - `ICollector::traits()` returns a `BarrierKind` row (`None` today). Every engine and the compilers' IR carry a **write-barrier hook** at every reference store (`struct.set`, `array.set`, `array.fill`, `array.copy`, `array.init_elem`), so a later generational collector needs no engine redesign. A test-only `RecordingBarrier` proves that the hook fires at every such site in every engine.
  - *Rejected for 1.0:*
    - mark-sweep (it never moves, so the seam's moving promise would go untested);
    - mark-compact (one space, but three passes and much more code to verify);
    - generational or incremental (they need barriers on the hot path now, a cost the bar would pay before any guest needs it);
    - deferred reference counting, Wasmtime's DRC (a barrier on every reference copy, ruinous in the interpreters).
- **D5: Safepoints are calls, allocations and throws, not polls.** A collection starts only:
  - at an allocation (`struct.new*`, `array.new*`, a constant expression at instantiation, `throw`'s exception);
  - in a host function, through `api::Store::collect()`, or through a re-entry that allocates.
  
  So the only Wasm sites that need root records are call sites (the callee may collect), allocation sites and throw sites. Loop back-edges and function-entry polls check the interrupt but never collect.
  - **The trigger is "bytes allocated since the last real collection"** ≥ `max(GcTriggerMinimumBytes, liveBytesAfterLastRealCollection)`, never more than the active half allows. A `StressCollector` collection, and a host's `collect()`, do not reset the counter, so stress runs reach the same real collections as plain runs.
  - **GC work is charged at allocation.** Every allocation polls at the new `PollSite::Allocation` before it bumps, charging ⌈bytes / `AllocationStepBytes` (64)⌉ steps (a new `StepCharge::PerAllocationUnit` row), whether or not it then collects. `PollSite::Collection` charges nothing. Allocation sizes are layout functions (D3), so the charge is equal in every engine, mode and collector.
  - **GC bulk work polls by P3's granules.** `array.new` and `array.new_default` of a length above one granule, `array.new_data`, `array.new_elem`, `array.fill`, `array.copy`, `array.init_data` and `array.init_elem` poll at `PollSite::BulkGranule` before every `BulkPollBytes` bytes (numeric and packed elements) or `BulkPollElements` elements (reference elements), backwards when `array.copy` copies down, as `memory.copy` does. `LoopBackEdge`'s rule text gains `br_on_cast` and `br_on_cast_fail`, and `BulkGranule`'s gains the array instructions.
  - *Rejected:* collecting at polls (it would put a stack map at every back-edge); charging per root visited or per byte copied (it made step counts depend on when collections run, so `RootPolicy::Live` changed every later step count).
- **D6: The root set: the abstract stack in deterministic mode, liveness in compiled production.**
  - The interpreters always report every reference-typed local and operand of every active frame: P3's exception-roots contract, extended to every safepoint.
  - Compiled code in `ExecutionMode::Deterministic` does the same (`RootPolicy::AbstractStack`). Its stack maps record dead reference locals too, which keeps them in spill slots, so deterministic runs hit the heap limit at the same site as the interpreters.
  - Compiled code in `ExecutionMode::Production` records only live references (`RootPolicy::Live`), as Wasmtime and V8 do. Keeping dead references alive would cost register pressure on exactly the guests the bar measures.
  - The divergence is one-sided, and only at a limit: production keeps a subset alive, so it can only succeed where deterministic traps with `AllocationLimitExceeded`, never the reverse. Because GC work is charged at allocation (D5), the root policy changes no step count; it changes only when real collections happen and where the heap limit is reached. **Lane 2's verdict:** observations are compared call by call; at the first call that differs, deterministic mode must have stopped with `AllocationLimitExceeded` (a `FewerRootsSucceeded` verdict), and the lane stops comparing after that call, since the two instances' states have legitimately diverged. Any other first difference is a finding.
  - The policy is a `CompileConfig` field and therefore part of P8's key.
- **D7: A collection that sees an interrupt is paused, not finished** (controller ruling, 2026-11-30; replaces "completes, then traps").
  - A collection polls at `PollSite::Collection` before every `CollectionPollItems` (4,096) units: one unit per logical root visited (D18) and one per 64 bytes copied. The poll checks the interrupt and charges **no steps** (D5).
  - When a poll returns `Interrupted` (or `StepLimitExceeded`, should a budget already be spent), the collection **pauses**: its Cheney state — the scan and free pointers, the grey region between them, the to-space half and the reserved regions — stays in the store as `PausedCollection`, and the trap returns within `CollectionPollItems` units. That bounds the interrupt latency independently of the heap's size and meets spec §7's p99 ≤ 10 ms.
  - **Any next heap access resumes and completes it first:** a guest re-entry (`Store::call`, a component lowering's call), a return from a host function into guest code (`HostCall`'s return path, whose outer frames still hold from-space offsets), a host handle use (every `api::Store` accessor and `own`), `collect()`, and an instantiation. So the heap is never observable mid-collection.
  - **Resuming re-visits every current root source** (the frames of the trapped call are gone; the store, the registrations still alive and the host roots remain). That is sound because to-space offsets are recognisable (D4, D18): a root already forwarded is counted and left. Objects copied for frames that have since unwound are floating garbage until the next collection.
  - **Amended 2026-12-03 (Task 10 review ruling):** a resume does **not** re-walk the roots. Inside the root phase it continues from a per-category cursor; past it, it walks none. Roots that vanished since the pause (the trapped call's frames) are harmless. This makes the resume-first rule load-bearing: **every guest entry and every root writer** (host `table.set`/`global.set`, `markEscaped`, root unregistration) must complete a paused collection before it mutates anything, checked by a `Require` (Task 11). Copying is granule-wise in the scan, so no reader may see a to-space object before it is scanned.
  - A resume inside a guest re-entry polls as before and may pause again on a new interrupt; each slice advances at least `CollectionPollItems` units before it polls, so it terminates. A resume from a host accessor has no trap channel and completes without polls; its cost falls on that call, not on the interrupt's latency.
  - This **changes P3's sweep rule** ("a poll that traps abandons the sweep before it reclaims anything") to "a poll that traps pauses the collection; the next heap access completes it". The exception-sweep tests are updated in Task 11, with the reason, and `docs/embedding.md` states both the latency bound and the deferred cost.
  - *Rejected:* completing before trapping (latency bounded only by the heap's size, which breaks §7's p99 for heaps of a few hundred MiB); rollback on interrupt (it costs as much as finishing, and it is the least-tested path in the collector); incremental collection with the mutator running (it needs barriers, see D4).
- **D8: Exceptions join the collection as a non-moving space.**
  - One collection traces both the GC heap and P3's exception arena. GC fields may hold `exnref`, and payloads may hold `anyref`, so two separate collectors would have to trace each other anyway.
  - The arena keeps its stable `ExnAddr`, `markEscaped`, `isLiveException`, `maxExceptions` and `maxExceptionValues`. Exceptions never move; their payload references are updated when objects move.
  - A full arena triggers a full collection.
  - `PollSite::Sweep` becomes `PollSite::Collection` (pre-1.0 rename; the C mirror row and `docs/embedding.md` follow).
  - `IExceptionRoots` is replaced by `garbagecollection::IRootSource`, and `ExceptionRootsRegistration` by `RootSourceRegistration`. The difference is that roots are now **mutable cells**.
  - *Rejected:* moving exceptions into the GC heap (it would break `ExnAddr`'s API contract and P17a's `wasm_exn`-style handles for no gain).
- **D9: The host sees handles, never offsets.**
  - At the public API boundary, and at `runtime::HostCall` for host functions, a GC `Ref` becomes a **root-table handle**: `address = slotIndex | storeTag << 20` (`maxHostRoots ≤ 2^20`, a 12-bit store tag assigned by the engine, never 0) and `heap.typeIndex` = the slot's **32-bit generation**, a field non-null objects leave unused under D2. The review asked for the generation and the tag both in `typeIndex`; a u32 holds only the 32-bit generation, so the tag takes the address's free upper bits.
  - `WrongStore` is decidable: a handle whose tag is not the receiving store's is refused before any lookup. Tags are reused only after a store is destroyed; a handle carried across that reuse still meets the slot's generation and the object's type check, so memory safety never depends on the tag.
  - **Generations never wrap onto a live slot:** a slot whose generation reaches 2^32 − 1 is retired and never reused, at the cost of one slot of `maxHostRoots` per 2^32 reuses.
  - Every argument a host function receives is rooted for that call's duration.
  - Every result `api::Store::call` returns, and every `globalValue`/`tableGet` value, is rooted in the innermost `api::RootScope`, which is LIFO and RAII.
  - `api::OwnedRoot` is move-only, survives scopes, and is charged against `StoreLimits::maxHostRoots`.
  - A handle whose slot is free, or whose generation differs, is refused with `RefError::Released`; one whose tag differs with `RefError::WrongStore`.
  - Handles are resolved to heap offsets **at the moment of use, after any allocation the call makes**: `api::Store::newStruct` allocates first (its `fields` copied into a rooted span of handles), then reads each handle's object from the root table.
  - This replaces "no sweep under a host function": collections may now run under host functions, which Kotlin/Wasm and Dart guests need (they call imports that re-enter). The old rule stays in force from Task 11 until Task 13 lands the handles.
  - *Rejected:* `markEscaped` for GC objects (a guest calling a logging import in a loop would pin its whole heap); raw offsets at the API (they would dangle at the next move).
- **D10: Limits are rows; implementation limits follow the JS API's (and so wasm-tools').**
  - **Amended 2026-11-30 (Task 4 review):** each type charges (supertype-display depth + 1) units into the store's type units, so displays cost a bounded, charged amount; `maxSubtypeDepth` has a hard ceiling of 63 that an embedder may lower, never raise. `array.new_fixed` has no operand limit (Task 0, wasm-tools 1.263.0).
  - `Limit::GcHeapBytes` (`maxGcHeapBytes`, default 1 GiB, at most 4 GiB − 16: two halves of the u32 offset range, D4; both halves are charged, so at most half of it is live) and `Limit::HostRoots` (`maxHostRoots`, default 65,536, at most 2^20) are appended to `LimitTable`.
  - `maxTypes` keeps its type-unit weighting, extended to struct fields and array elements.
  - Decode and validation limits in `DecodeLimits.hpp`: types 1,000,000; struct fields 10,000; subtype depth 63; `array.new_fixed` operands 10,000; a recursion group at most the type count. Task 0 confirms each against the pinned wasm-tools source, so the oracle cut stays exact.
- **D11: Casts use a supertype display.**
  - At interning, every `TypeId` gets its depth (≤ 63) and its display: the ancestor at each depth, itself last.
  - `isStoreSubtype(t, s)` is `depth(s) ≤ depth(t) && display(t)[depth(s)] == s`: O(1), with no recursion and no search.
  - Abstract targets are decided by `CastTable`, one row per (`RefKind`, target `AbstractHeapType`).
  - **The display table is store-wide.** Each `TypeDisplay` lives in a `runtime::StableVector` in the `Store`, so a display's address never changes once interned, even when a re-entrant instantiation (a host function instantiating a module mid-call) interns new types. The StableVector's index (its address vector) may reallocate on that append, so `ContextLayout` carries the index pointer as a **safepoint-reload field**, reloaded after every call and allocation together with the heap base and bound (Review Focus 2). The interpreters read it from the store at each cast; compiled code from the context (Task 23).
  - *Rejected:* walking the supertype chain (O(depth) per cast, and casts dominate Kotlin and Dart dispatch); a per-instance display table (an instance's frames see objects of types it never declared, and a re-entrant instantiation would leave it stale).
- **D12: The GC heap is a sandbox region.**
  - Compiled struct and array accesses compute `heapBase + offset + fieldOffset`. In 1.0 each is checked against the heap's bound: one compare per access, the trap being `AllocationLimitExceeded`'s internal-error sibling `HeapCorrupted`, which never fires on valid code.
  - Array element accesses add the spec's index check with a Spectre clamp (`cmov`/`csel` + `csdb`, as P5/P6 clamp tables).
  - The check is on the half-relative offset (`offset − activeHalfStart < activeBytes`, unsigned; D4): a subtract and a compare.
  - So a collector or compiler bug cannot read or write outside the heap. **Eliding the bound with a guard reservation is a contingency task inside P20b (Task 23b)**, taken only if Task 27's bar misses on a row where the check is measured to be the cost; otherwise it stays a later P7-row optimization.
  - The interpreters check the bound with `Require` in debug builds only (their offsets come from the runtime).
- **D13: The performance reference is Wasmtime 50.0.3 with GC enabled and its default collector.**
  - Wasmtime 50.0.3 is the `scripts/tools.lock` pin; its default collector is the one `Collector::Auto` selects, which Task 0 records, expected to be DRC. Its null collector is published as information.
  - Compiled bar (P20b): on each blocking GC row, Isoline's compiled median is ≤ Wasmtime's × 1.00, plus the A/A spread, x86-64 on the reference machine, with P4's `benchmark.py` methodology. arm64 follows x86-64.
  - Interpreter bar (P20a): the fast interpreter is strictly below WAMR (pinned, `WAMR_BUILD_GC=1`, fast interpreter if it supports GC, otherwise its classic interpreter, stated next to the numbers) on each blocking GC row, P4's bar shape.
  - Non-GC rows must not regress: `benchmarks/baseline-instructions.json` within P4's noise rule.
  - **Resolved 2026-11-30 (controller, from the owner's standing rule of 2026-11-28):** match or beat the reference before merging, no tune-later PRs — the bar is merge-blocking for P20a and P20b. The 2026-11-27 "a miss does not block" ruling is marked superseded in the cross-plan notes.
  - **The kernels are frozen at Task 18, before any tuning:** their sources' SHA-256 go into `benchmarks/guests.lock`, and `BenchmarkGuests.gcKernelSourcesFrozen` fails on any later edit. A kernel changes only by a new row with a new name.
- **D14: Benchmark guests.**
  - **Blocking rows** are hand-written `.wat` kernels in `benchmarks/sources/gc/`, small, licence-free and buildable by Isoline's own text format:
    - `gc-binary-trees` (allocation and collection);
    - `gc-linked-list` (allocation, field chase);
    - `gc-array-sum` (`array.get` loop);
    - `gc-casts` (`br_on_cast` dispatch over a depth-4 hierarchy);
    - `gc-i31` (boxing arithmetic);
    - `gc-array-copy`;
    - `gc-struct-fields`;
    - `gc-vtable-dispatch` (`struct.get` of a vtable field + `call_ref`, the Kotlin/Java method-call shape);
    - `gc-packed-strings` (`array.new_data` + `array.copy` over packed `i16` arrays, the Java/Dart string shape);
    - `gc-large-retained-heap` (a few hundred MiB live through many collections: Cheney's worst case, every live byte copied each time).
  - **Toolchain rows** are prebuilt and pinned: Kotlin/Wasm (`wasmWasi` target), dart2wasm, wasm_of_ocaml, J2Wasm. Each is built with its JS-host imports satisfied by a test-only shim (the Sightglass precedent, spec §10). A guest that needs JS string builtins or another JS-only feature (anti-goal) cannot be a row. Task 0 records which toolchains yield a runnable kernel.
  - The toolchain rows are conformance rows (they must run and match Wasmtime's checksum), and performance information until the owner promotes them.
- **D15: Feature defaults.**
  - `Feature::GarbageCollection` is appended (`Standard::Wasm3`; prerequisites `ReferenceTypes`, `TypedFunctionReferences`), and `FeatureSet::wasm3()` includes it.
  - Until P20b, `compiler::compiledFeatures()` excludes it, so `ExecutionEngine::Compiled` with GC is P5's construction-time refusal. `docs/conformance.md` lists the deviation, exactly as P5b's deferred features are listed.
  - Contour's `EngineFeatures` keeps it `Off` (P9 is unaffected).
- **D16: Finished standards only.**
  - In: the GC of the `wg-3.0` tag at the pinned commit.
  - Out, as `exclude` rows with reasons: shared-everything threads (shared GC types, P21 does not cover them), custom descriptors, stringref, JS string builtins (anti-goal), weak references and finalization (the standard has none), GC in the component model's canonical ABI (not finished), the pre-standard GC opcode numberings, and the type names of earlier drafts.
- **D17: The fuzz campaign is a merge gate.**
  - P20a: ≥ 100 CPU-hours each for reference × fast interpreter (all three dispatches: switch, threaded, tail call) and reference × Wasmtime, with the GC generator, plus 25 CPU-hours of the stress lane. No open finding.
  - P20b: ≥ 100 CPU-hours each for reference × compiled x86-64 (lanes 1 and 2) and reference × compiled arm64 (lane 1), plus stress. No open finding.
  - The campaigns run through P15a's `scripts/fuzz-campaign.py` and ledger if it is on master by then. Otherwise they use P4's harness with the same accounting, written to `tests/fuzz/campaigns/p20{a,b}.json`. They respect `docs/fuzzing.md`'s 22:00–08:00 rule.
  - The count matches spec §2's bar for M-Contour's subset, and P15b's top-up does not repeat it.
- **D18: The root visitor counts every logical root and updates each physical cell once.**
  - One cell can be reported more than once in a collection, legitimately: a fast-interpreter Local operand is its local's slot, a P5b spill slot can back two operands, and a resumed collection (D7) re-visits roots it has already forwarded.
  - **Chosen: to-space offsets are recognisable.** Both halves live in one offset range (D4), so `RootVisitor::visit` forwards a cell only when its offset lies in from-space; a cell already holding a to-space offset is counted and left. Every visit counts one unit (so poll positions follow the logical root set, D7), and the physical update happens exactly once.
  - *Rejected:* per-source dedupe with aliases reported through `visitOpaque`. It makes every source (both interpreters, the frame walker, P12's fibers, P5b's spill layout) responsible for knowing its own aliases, so the same corruption returns with each new source; and it cannot cover the re-visit after a paused collection, which crosses sources. The chosen rule is one compare in one place.
  - **Spans handed to the store are mutable and never alias a source.** `Store::allocateStruct`'s `fields` and `allocateArray`'s `pending` are `std::span<Value>`, visited as `ValueCell` roots and rewritten in place. The reference interpreter copies the operands into a scratch span it owns (or pops them into it) rather than passing a view over its unpopped `_values`, which `Machine` also reports. The fast interpreter's lowering passes operands by slot, and a Constant-node operand (an immediate, never a cell) is counted with `visitOpaque` and never written.
  - `RootEncodingTable` gains `TwoWordReference`, P5b's two-word spill form of a typed function reference (whose code word is not a heap reference and is never forwarded).

## Dependencies on P5–P8, P5b, P12, and what each must provide

| Plan | State (2026-11-30) | P20 needs | Where |
|---|---|---|---|
| P5 | unmerged (`~/projects/isoline-p05`) | `intermediate::` operations table, `LinearScan` with spill slots, `RuntimeStubTable`, `ContextLayout` rows, the CallHost exit, deterministic code generation | 21–23 |
| P5b | roadmap row; not yet planned | typed function references (two-word Ref), exception handling and its **per-site stack maps** of every Wasm local and operand (P5 Decision "Exception roots"), with an opaque count and the two-word spill form; a spill range on `FrameDescription`. P20b generalizes those maps; it does not replace them | 21, 22, 25 |
| P6 | unmerged (`~/projects/isoline-p06`) | `arm64::` selection and encoding tables (P20 appends rows), x29 frame records | 24 |
| P7 | unmerged | `FrameDescription` per code range (out-of-line slow paths included), `IVirtualMemory` for an `IHeapMemory` row | 22, 25 |
| P8 | unmerged | `CompiledCode` serialization (gains `stackMaps`), the loader's frame-range validator (gains stack-map checks), key fields (gain collector traits and root policy) | 25 |
| P12 | unmerged (`~/projects/isoline-p12`) | a suspended fiber's invocation stays a registered `IRootSource`; fiber stacks are roots; a resumed fiber reloads the safepoint-reload set; Task 20 itself if P20a merges first | 20 |
| P10, P17a, P19a | on master | text format, C rows, enum-table and contract rules | 6, 13 |
| P15a | not on any branch | `fuzz-campaign.py` (optional, D17) | 19, 27 |

**P20 asks of P5b, to be written into P5b's plan** (also recorded in the cross-plan notes, 2026-11-30):
1. The stack-map record is `StackMapEntry { uint32_t codeOffset; uint32_t firstSlot; uint16_t slotCount; uint16_t opaqueCount; }` over a `std::vector<StackMapSlot>`, `StackMapSlot { int32_t frameOffset; SlotForm form; }` with `enum class SlotForm : uint8_t { OneWord, TwoWord }` (P5b's two-word typed-funcref spill), in `CompiledCode::stackMaps`, sorted by offset. `opaqueCount` counts the frame's non-reference Wasm values, for P3's opaque-item accounting (`visitOpaque`).
2. References live across a safepoint sit in spill slots, never in callee-saved registers. Two operands may share one spill slot (D18 makes that safe).
3. The CallHost and stub paths record the exit frame pointer and return address in `ExecutionState`.
4. `FrameDescription` gains the frame's spill range (`spillOffset`, `spillBytes`, frame-pointer-relative), taken from P5's `FrameLayout` spill range, so P8's loader can check that every stack-map slot lies in it (Task 25). P7's `FrameDescription` has no such field today.

**P20 asks of P12** (also in the cross-plan notes): a suspended fiber's invocation keeps its `RootSourceRegistration`; a resumed fiber reloads the heap base, bound and display index; a cancelled fiber unregisters; and, if P20a merges before P12, Task 20 is one of P12's tasks.

If P5b's or P12's spelling differs, theirs wins and Tasks 20 and 22 adapt.

## File structure

```
src/isoline/Features.hpp/.cpp                  Feature::GarbageCollection row                         (T1)
src/isoline/binary/Types.hpp                   StorageType, FieldType, StructType, ArrayType, CompositeType,
                                               SubType, RecursionGroup, GC heaps                       (T1)
src/isoline/binary/Module.hpp, Decoder.cpp, Encoder.cpp, Encodings.hpp, Opcodes.def, Opcode.hpp,
                    DecodeLimits.hpp, NameSection.cpp (field names, id 10)                             (T2)
src/isoline/binary/TypeCanon.hpp/.cpp          iso-recursive canonical ids                             (T3)
src/isoline/validate/Subtyping.hpp/.cpp, Validator.cpp, ValidatedModule.hpp                            (T4, T5)
src/isoline/text/*                             GC keywords, types, instructions, writer, script values (T6)
scripts/import-spec-tests.py, tests/spec/files.txt, docs/conformance.md                                (T7)
src/isoline/garbagecollection/StorageTypes.hpp, ObjectLayout.hpp/.cpp                                  (T8)
src/isoline/garbagecollection/HeapMemory.hpp/.cpp (IHeapMemory), Heap.hpp/.cpp                         (T8)
src/isoline/garbagecollection/Roots.hpp/.cpp (IRootSource, RootVisitor, RootEncodingTable)            (T9)
src/isoline/garbagecollection/Collector.hpp (ICollector, CollectorTable, BarrierTable), NullCollector.cpp (T9)
src/isoline/garbagecollection/CopyingCollector.hpp/.cpp, testing/StressCollector.hpp/.cpp,
                    testing/RecordingBarrier.hpp                                                       (T10)
src/isoline/runtime/Store.hpp/.cpp, Limits.hpp, Trap.hpp, Interrupt.hpp, Value.hpp, ValueWords.cpp,
                    ConstantExpression.cpp, Instantiate.cpp, HostCall.cpp, ValueCheck.cpp              (T11)
src/isoline/reference/ReferenceInterpreter.cpp, reference/Aggregates.cpp                               (T12)
src/isoline/api/Store.hpp/.cpp, api/Roots.hpp/.cpp, api/Aggregates.hpp/.cpp, api/Types.hpp, Engine.hpp (T13)
src/isoline/c/detail/EnumRows.hpp, ErrorRows.hpp, isoline.h                                            (T13)
tests/fuzz/ModuleGenerator.*, tests/differential/*                                                     (T14, 17, 26)
src/isoline/interpreter/Operations.def, Lowering.cpp, Context.hpp, TailCallAggregates.cpp, …           (T15–T17)
benchmarks/sources/gc/*.wat, benchmarks/guests.lock, scripts/benchmark.py                              (T18, T27)
src/isoline/compiler/intermediate/Operations.def, translation/*, registerallocation/*,
                    StackMaps.hpp/.cpp, FrameWalker.cpp                                                (T21, T22)
src/isoline/compiler/x86_64/Selection.def, LoweringAggregates.cpp                                      (T23)
src/isoline/platform/* guard-reservation IHeapMemory row (contingency only)                             (T23b)
src/isoline/compiler/arm64/Selection.def, LoweringAggregates.cpp                                       (T24)
src/isoline/cache/*                            stackMaps serialization, key rows, loader checks         (T25)
docs/garbage-collection.md (new), embedding.md, interpreter.md, compiler.md, performance.md,
                    conformance.md, fuzzing.md; mkdocs.yml nav row if P16a has landed                   (T19, T27)
```
(Each has its `*_test.cpp`.)

---

## P20a: on master now

### Task 0: Pins and feasibility (measurement, no library code)

**Files:**
- Modify: `scripts/tools.lock` (WAMR-with-GC row, GC guest rows), `benchmarks/guests.lock`.
- Create: `benchmarks/sources/gc/PROVENANCE.md`.

**Steps:**
- [ ] Record, from the pinned wasm-tools 1.263.0 source, each D10 limit and the exact `smith` GC switch.
- [ ] Record, from Wasmtime 50.0.3, the GC and collector switches and the collector `Collector::Auto` selects.
- [ ] Record whether the pinned WAMR's fast interpreter runs GC (D13).
- [ ] For each of Kotlin/Wasm, dart2wasm, wasm_of_ocaml and J2Wasm, record whether a kernel builds without JS-only imports (D14).
- [ ] Write the results into the SDD ledger. Every later "Task 0 records" reference reads them from there. If a D10 limit differs from the table, D10 takes the measured value.
- [ ] Commit `chore(tools): pin the GC oracles, the WAMR GC baseline and the GC guests`.

### Task 1: The feature row and the type model

**Files:**
- Modify: `Features.hpp/.cpp` (append `GarbageCollection`; prerequisites).
- Modify: `binary/Types.hpp` (the types below; heaps per D2).
- Modify: `binary/Module.hpp` (`types` becomes `std::vector<SubType>`, plus `std::vector<RecursionGroup> recursionGroups`; `funcType(index)` accessor).
- Modify: every reader of `Module::types` (mechanical: through `funcType()`).
- Modify: `meta/EnumTables.def` (new tables), `meta/reflection/EnumTablesCheck.cpp` (namespace `garbagecollection` added in Task 8).

**Interfaces:**
```cpp
namespace isoline::binary {
enum class PackedType : uint8_t { None, I8, I16 };
struct StorageType { PackedType packed = PackedType::None; ValueType value {}; };   // value unused when packed
struct FieldType { StorageType storage; Mutability mutability = Mutability::Const; };
struct StructType { std::vector<FieldType> fields; auto operator<=>(StructType const&) const = default; };
struct ArrayType { FieldType element; auto operator<=>(ArrayType const&) const = default; };
using CompositeType = std::variant<FuncType, StructType, ArrayType>;
enum class Finality : uint8_t { Open, Final };
struct SubType { Finality finality = Finality::Final; std::optional<uint32_t> supertype; CompositeType composite; };
struct RecursionGroup { uint32_t first = 0; uint32_t count = 0; };
[[nodiscard]] FuncType const* asFuncType(SubType const&) noexcept;   // null for struct/array
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Features.garbageCollectionNeedsTypedReferences` (enabling it without TFR → `UnmetPrerequisite`);
  - `Features.wasm3IncludesGarbageCollection`;
  - `Types.subTypeDefaultsToFinalFunction`;
  - `Module.funcTypeOfStructIsRefused` (`Require` death test);
  - `Types.heapTableHasEveryGcHeap` (compile-time row check).
- [ ] **Step 2:** Run → FAIL.
- [ ] **Step 3:** Implement. Every existing test stays green with non-GC modules: every type is a final func type in a group of one.
- [ ] **Step 4:** Run the full suite → PASS. Mutation: let `wasm3()` omit the row → `wasm3IncludesGarbageCollection` fails.
- [ ] **Step 5:** Commit `feat(binary): GC's type model and feature row`.

### Task 2: Decoding GC

**Files:**
- Modify: `binary/Decoder.cpp`, `Encodings.hpp`, `Opcodes.def` (32 rows: `0xFB 0x00`–`0x1E`, `ref.eq` `0xD3`), `Opcode.hpp` (new `ImmediateKind`s `TypeField`, `TypeData`, `TypeElement`, `TypeType`, `HeapTypeNullable`, `CastBranch`), `DecodeLimits.hpp` (D10), `NameSection.cpp` (field names, id 10, now read), `Encoder.cpp` (round-trip).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Decoder.recursionGroupOfThree` (`0x4E 03 …` → 3 sub types, group `{0,3}`);
  - `Decoder.subFinalAndOpen` (`0x4F`/`0x50` and the bare composite form);
  - `Decoder.packedFieldTypes`;
  - `Decoder.gcHeapShorthands` (`0x6E`…`0x6A`, `0x71`–`0x73`; malformed with the feature off, as today's test asserts);
  - `Decoder.everyGcOpcodeRowDecodes` (a generated body per row);
  - `Decoder.brOnCastFlags` (flags bits 0/1 → source and target nullability; flags > 3 malformed);
  - `Decoder.structFieldLimit` (10,000 ok, 10,001 refused with `ImplementationLimit`);
  - `Decoder.subtypeChainHostile` (1,000,000 types decode in bounded time and memory, capped);
  - `NameSection.fieldNamesRead`;
  - `Encoder.roundTripsGcModules`.
- [ ] **Step 2–4:** As usual. Mutation: swap the `br_on_cast` flag bits → `brOnCastFlags` fails.
- [ ] **Step 5:** Commit `feat(binary): decode and encode GC types, heaps and instructions`.

### Task 3: Iso-recursive canonicalization and store interning

**Files:**
- Modify: `binary/TypeCanon.hpp/.cpp`.
- Modify: `runtime/Store.hpp/.cpp` (`internRecursionGroup` replaces `internType` for module types; host function types intern as groups of one; `typeUnits` per D10).

**Interfaces:**
```cpp
namespace isoline::binary {
/// One canonical id per type: equal when their groups are equal position by position, intra-group references
/// compared by relative index, references outside by canonical id. Ordered-map lookup of whole groups,
/// O(n log n), no recursion on input.
[[nodiscard]] std::vector<uint32_t> canonicalTypeIds(std::span<SubType const> types,
                                                     std::span<RecursionGroup const> groups);
}
namespace isoline::runtime {
/// Interns a group in store form; returns the TypeId of its first type (the rest follow). LimitExceeded of Types.
[[nodiscard]] std::expected<TypeId, LimitExceeded> Store::internRecursionGroup(std::span<binary::SubType const> group);
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `TypeCanon.recursionGroupsEqualByPosition`;
  - `TypeCanon.finalityDistinguishes`;
  - `TypeCanon.supertypeDistinguishes`;
  - `TypeCanon.positionInGroupDistinguishes` (`(rec $a $b)` vs `(rec $b $a)`);
  - `TypeCanon.hostileGroupsStayLinearithmic` (comparison count ≤ c·n·log n on 10^5 adversarial types);
  - `Store.twoModulesShareGroupTypeIds`;
  - `Store.groupChargesTypeUnits`.
- [ ] **Step 4:** Mutation: compare intra-group references by absolute index → `positionInGroupDistinguishes` passes wrongly, and `recursionGroupsEqualByPosition` across modules fails.
- [ ] **Step 5:** Commit `feat(types): canonicalize recursion groups iso-recursively`.

### Task 4: Subtyping and the supertype display

**Files:**
- Modify: `validate/Subtyping.hpp/.cpp`:
  - `HeapTable` rows: `Any` top; `Eq`, `I31`, `Struct`, `Array` with ranks;
  - `None` bottom of `Any`;
  - `Concrete`'s top decided by its composite kind, through a `CompositeTopTable`;
  - declared `sub` checking.
- Modify: `runtime/Store` (per-`TypeId` depth and display, store-wide in a `StableVector<TypeDisplay>`, D11).

**Interfaces:**
```cpp
namespace isoline::validate {
enum class HeapRank : uint8_t { Top, Abstract, Defined, Bottom, BelowAll };     // Abstract: eq, i31, struct, array
[[nodiscard]] bool isSubtype(binary::ValueType sub, binary::ValueType super, TypeContext const& context) noexcept;
/// Checks one declared sub type against its supertype: not final, composite kinds equal, fields width/depth
/// with mutable fields invariant, func params contravariant and results covariant, depth ≤ 63.
[[nodiscard]] std::expected<void, ValidationError> checkSubtypeDeclaration(uint32_t typeIndex, TypeContext const&);
}
namespace isoline::runtime {
[[nodiscard]] bool Store::isTypeSubtype(TypeId sub, TypeId super) const noexcept;       // display check (D11)
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Subtyping.structIsEqIsAny`;
  - `Subtyping.i31IsEqNotStruct`;
  - `Subtyping.noneBelowEveryAnyHeap`;
  - `Subtyping.concreteStructBelowStruct`;
  - `Subtyping.concreteFuncBelowFuncNotAny`;
  - `Subtyping.mutableFieldInvariant`;
  - `Subtyping.immutableFieldCovariant`;
  - `Subtyping.finalSupertypeRefused`;
  - `Subtyping.depth63AcceptedDepth64Refused`;
  - `Store.displayCheckMatchesChainWalk` (randomized hierarchy, 10^4 pairs, display vs reference chain walk);
  - `Store.displaysStableAcrossReentrantIntern` (a display's address taken, then 10^4 groups interned: unchanged);
  - `Subtyping.everyHeapRowExercised`.
- [ ] **Step 4:** Mutation: off-by-one in the display depth comparison → `displayCheckMatchesChainWalk` fails.
- [ ] **Step 5:** Commit `feat(validate): GC heap hierarchy, declared subtypes and supertype displays`.

### Task 5: Validating GC instructions and constant expressions

**Files:**
- Modify: `validate/Validator.cpp` (one typing rule per row, data-driven where the signature is fixed), `ValidatedModule.hpp` (frame costs unchanged in kind), constant-expression rules (the new constant instructions; `global.get` of an earlier defined immutable global if not yet admitted), import matching through subtyping.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Validator.structGetOnPackedRefused` (`struct.get` of an `i8` field → invalid; `_s`/`_u` ok);
  - `Validator.structSetImmutableRefused`;
  - `Validator.structNewDefaultNeedsDefaultableFields`;
  - `Validator.arrayNewDataRefusesReferenceElements`;
  - `Validator.arrayCopyNeedsSubtypeElements`;
  - `Validator.brOnCastTargetMustBeSubtypeOfSource`;
  - `Validator.brOnCastFailLabelGetsDifferenceType`;
  - `Validator.refEqNeedsEq`;
  - `Validator.convertsKeepNullability`;
  - `Validator.constantStructNew`;
  - `Validator.importMatchesBySubtype`;
  - `Validator.everyGcOpcodeRowHasARule` (row coverage).
- [ ] **Step 4:** Gate task (gcc-debug, coverage). Mutation: drop the `mutability` check in `struct.set` → `structSetImmutableRefused` fails.
- [ ] **Step 5:** Commit `feat(validate): type GC instructions and GC constant expressions`.

### Task 6: The text format (P10)

**Files:**
- Modify: `text/Keywords.hpp` (the GC keywords from the pinned `lexer.mll`; remove the "Isoline implements no GC" exclusions and their tests), the parser (`rec`, `sub`, `final`, `struct`, `array`, `field` with names, `mut` storage, GC instructions with type/field identifiers, `br_on_cast` text form), the writer (round-trip), the wast script values the pinned suite uses (`ref.i31`, `ref.struct`, `ref.array`, `ref.eq`, `ref.any`, `ref.extern`, `ref.null` of every GC heap; the list derived from `lexer.mll` at the pin).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `TextParser.recursionGroupWithNames`;
  - `TextParser.fieldIdentifiersResolve` (`struct.get $point $x`);
  - `TextParser.brOnCastText`;
  - `TextWriter.roundTripsEveryGcRow` (write → read → equal module);
  - `Keywords.gcKeywordsKnown` (inverts today's `CHECK_FALSE(isKnownKeyword("struct"))`);
  - `ScriptValues.refStructMatchesAnyStruct`.
- [ ] **Step 4:** Mutation: resolve field identifiers in the wrong type's namespace → `fieldIdentifiersResolve` fails.
- [ ] **Step 5:** Commit `feat(text): read and write GC types and instructions`.

### Task 7: Remove the GC cut from the spec import

**Files:**
- Modify: `scripts/import-spec-tests.py` (the oracle's features become `wasm3,wide-arithmetic,compact-imports,custom-page-sizes`, with GC on), `tests/spec/files.txt` (import `core/gc/*`, `ref_null`, `type-canon`, `type-rec`; D16's unfinished proposals stay `exclude` rows with reasons), `docs/conformance.md` (delete "The GC cut"; a GC row in the feature table).
- Modify: the runner: a temporary `pending: <engine> (P20 Task n)` skip class, counted and pinned per file, which must be 0 for the reference interpreter by Task 12 and for the fast interpreter by Task 17. `check-conformance.py` refuses it at Task 19.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `import-spec-tests_test.py::test_no_gc_skips` (every `gc:` skip gone);
  - `check-conformance_test.py::test_pending_refused_at_gate`.
- [ ] **Step 3:** Run every decode, validate and text assertion (`assert_invalid`, `assert_malformed`) → PASS now. `module` and `assert_unlinkable` instantiate, and so evaluate GC constant expressions and match imports by subtype, which needs Task 11: they are `pending: reference (P20 Task 11)` until then, and Task 11's Step 3 drops that class. Execution commands are `pending: reference (P20 Task 12)`.
- [ ] **Step 4:** Mutation: leave `-gc` in the features → the importer fails on `core/gc/struct`.
- [ ] **Step 5:** Commit `test(spec): import the GC suites and retire the GC cut`.

### Task 8: Object layout and the heap

**Files:**
- Create: `garbagecollection/StorageTypes.hpp` (`StorageTypeTable`: size, alignment, packed-ness), `ObjectLayout.hpp/.cpp`, `HeapMemory.hpp/.cpp`, `Heap.hpp/.cpp`.
- Register the namespace in `DiscoveredNamespaces` and the tables in `EnumTables.def`.

**Interfaces:**
```cpp
namespace isoline::garbagecollection {
using HeapOffset = uint32_t;                                   // 0 is no object (D2); bit 31 names the half (D4)
struct ObjectLayout { uint32_t headerBytes; std::vector<uint32_t> fieldOffsets; uint32_t fixedBytes;
                      uint32_t elementBytes; /* arrays */ std::vector<uint32_t> referenceFieldOffsets; };
[[nodiscard]] ObjectLayout layoutOf(binary::CompositeType const& type);           // D3: declaration order
class IHeapMemory { public: virtual ~IHeapMemory() = default;
    [[nodiscard]] virtual std::expected<std::span<std::byte>, AllocationFailure> reserve(uint64_t bytes) = 0;
    virtual void release(std::span<std::byte> region) noexcept = 0; };
class Heap { public:
    Heap(IHeapMemory& memory, uint64_t maxBytes);
    [[nodiscard]] std::optional<HeapOffset> tryBump(uint64_t bytes) noexcept;     // fast path; nullopt when full or
                                                                                  // when bytes exceed the half
    [[nodiscard]] std::byte* base() noexcept; [[nodiscard]] uint64_t bound() const noexcept;
    [[nodiscard]] HeapOffset activeHalfStart() const noexcept;                    // 8 or 2^31 + 8 (D4)
    [[nodiscard]] bool isInToSpace(HeapOffset offset) const noexcept;             // meaningful during a collection
    [[nodiscard]] uint64_t usedBytes() const noexcept; [[nodiscard]] uint64_t reservedBytes() const noexcept; /* … */ };
/// An array's byte size from its length and element size, in u64: never wraps (2^32−1 × 16 fits).
[[nodiscard]] constexpr uint64_t arrayBytes(ObjectLayout const& layout, uint32_t length) noexcept;
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `ObjectLayout.subtypeIsPrefixOfSupertype` (randomized width subtyping);
  - `ObjectLayout.naturalAlignment`;
  - `ObjectLayout.packedSignExtension`;
  - `ObjectLayout.sizesRoundToEight`;
  - `ObjectLayout.sameOnEveryHost` (a golden of offsets for 20 types, checked on libstdc++, libc++ and MSVC STL);
  - `ObjectLayout.v128AlignedToEight` (D3);
  - `Heap.offsetZeroNeverAllocated`;
  - `Heap.refusesPastMaxBytes`;
  - `Heap.hugeArrayByteSizeRefusedWithoutWrap` (2^32−1 `v128` elements: `arrayBytes` is 2^36−16, `tryBump` refuses; no u32 truncation);
  - `Heap.halvesAreDistinguishable` (every half-A offset is from-space when B is to-space, and the reverse);
  - `Heap.reservedBytesCountBothHalves` (D4: the limit charges both);
  - `StorageTypes.everyRowExercised`.
- [ ] **Step 4:** Mutations: order fields by size → `subtypeIsPrefixOfSupertype` fails; narrow `tryBump`'s parameter to u32 → `hugeArrayByteSizeRefusedWithoutWrap` fails.
- [ ] **Step 5:** Commit `feat(garbagecollection): object layout and the bounded heap`.

### Task 9: Roots and the collector seam

**Files:**
- Create: `garbagecollection/Roots.hpp/.cpp`, `Collector.hpp`, `NullCollector.cpp`.

**Interfaces:**
```cpp
namespace isoline::garbagecollection {
enum class RootEncoding : uint8_t { ValueCell, RawValueCell, SlotPair, ReferenceWord, TwoWordReference };
                                                                        // RootEncodingTable rows: read/write a Ref in place
class RootVisitor { public:
    /// Counts one logical root; forwards the cell only if it holds a from-space offset (D18), so a cell
    /// reported twice is updated once.
    void visit(RootEncoding encoding, void* cell) noexcept;
    void visitOpaque(uint64_t count) noexcept;                         // counted, unread (P3's opaqueItems; Constant nodes)
    [[nodiscard]] uint64_t logicalRoots() const noexcept; };
class IRootSource { public: virtual ~IRootSource() = default;
    virtual void visitRoots(RootVisitor& visitor) = 0; };                // non-const: roots are mutable (D8)
class RootSourceRegistration;                                            // replaces ExceptionRootsRegistration
enum class CollectionCause : uint8_t { HeapFull, ExceptionArenaFull, HostRequest, Stress, Resume };
enum class CollectionStop : uint8_t { Interrupted, StepLimitExceeded, ReservationRefused };  // Interrupted/StepLimit: paused (D7)
enum class BarrierKind : uint8_t { None, Recording /* test-only */ };
struct CollectorTraits { MovesObjects moves; BarrierKind barrier; };    // enum class MovesObjects { No, Yes }
class ICollector { public: virtual ~ICollector() = default;
    [[nodiscard]] virtual CollectorTraits traits() const noexcept = 0;
    [[nodiscard]] virtual std::expected<void, CollectionStop> collect(CollectionCause cause, CollectionContext& context) = 0;
    [[nodiscard]] virtual bool isPaused() const noexcept = 0;            // D7: a heap access must resume first
    [[nodiscard]] virtual std::expected<void, CollectionStop> resume(CollectionContext& context, PollMode mode) = 0; };
                                                                        // PollMode { None, Polls }: host accessors vs re-entry
enum class CollectorKind : uint8_t { Copying, None };                   // CollectorTable rows: name, factory
}
```
`CollectionContext` carries the heap, the exception space, the ordered root sources (store entities first, then registrations in registration order, then host roots, then pending values), and the poll callback.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Roots.everyEncodingRoundTrips` (each row reads and rewrites a Ref in its cell shape);
  - `Roots.twoWordReferenceForwardsOnlyTheHeapWord`;
  - `Roots.visitCountsEveryLogicalRoot` (a cell visited twice counts two);
  - `Roots.orderIsStoreThenRegistrationsThenHost`;
  - `NullCollector.neverReclaims`;
  - `Collector.tableRowsBuildTheirCollector`.
- [ ] **Step 4:** Mutation: swap two root source categories → `orderIsStoreThenRegistrationsThenHost` fails.
- [ ] **Step 5:** Commit `feat(garbagecollection): mutable roots and the ICollector seam`.

### Task 10: The copying collector and the stress decorator

**Files:**
- Create: `garbagecollection/CopyingCollector.hpp/.cpp`, `testing/StressCollector.hpp/.cpp`, `testing/RecordingBarrier.hpp`.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `CopyingCollector.keepsReachableReclaimsRest`;
  - `CopyingCollector.updatesEveryRootEncoding`;
  - `CopyingCollector.preservesCyclesAndSharing` (a diamond stays a diamond);
  - `CopyingCollector.tracesExternalizedViews` (a `{Struct, heap Extern}` root keeps its object);
  - `CopyingCollector.tracesThroughExceptionPayloads`;
  - `CopyingCollector.copyOrderIsDeterministic` (two runs → identical heap bytes);
  - `CopyingCollector.growsByDoublingWithinLimit`;
  - `CopyingCollector.pollsEveryCollectionPollItems` (observer counts);
  - `CopyingCollector.collectionPollsChargeNoSteps` (D5);
  - `CopyingCollector.cellVisitedTwiceForwardedOnce` (D18: a source reports one cell twice; the object survives intact and the cell holds its to-space offset);
  - `CopyingCollector.aliasedCellsCountedEachTime` (the poll positions follow the logical count);
  - `CopyingCollector.interruptPausesAndResumes` (D7: an interrupt at the n-th poll returns within `CollectionPollItems` units with the scan state kept; `resume` completes it; the heap equals an uninterrupted run's, modulo floating garbage of the unwound frames);
  - `CopyingCollector.resumeRevisitsForwardedRootsSafely`;
  - `CopyingCollector.refusedReserveTrapsWithNothingMoved` (a `RefusingHeapMemory` refuses to-space: `ReservationRefused`, every root and object byte-identical to before);
  - `StressCollector.poisonsFromSpace` (a stale offset read in a test sees `0xDEADBEEF`; under ASan the read aborts);
  - `StressCollector.collectsAtEverySafepoint`;
  - `StressCollector.leavesTheTriggerCounterAlone` (D5).
- [ ] **Step 4:** Gate-free task. Mutations: skip the update of `SlotPair` roots → `updatesEveryRootEncoding` fails; poll one item late → `pollsEveryCollectionPollItems` fails; drop the to-space test in `visit` → `cellVisitedTwiceForwardedOnce` fails; drop the scan state on pause → `interruptPausesAndResumes` fails.
- [ ] **Step 5:** Commit `feat(garbagecollection): a Cheney copying collector and the stress decorator`.

### Task 11: The store: limits, store roots, exceptions, constant expressions

**Files:**
- Modify: `runtime/Limits.hpp` (`GcHeapBytes`, `HostRoots` rows; `PublishedLimits_test`).
- Modify: `Trap.hpp` (append `CastFailure`, `ArrayOutOfBounds`, `NullStructReference`, `NullArrayReference`, `NullI31Reference`, `AllocationLimitExceeded`, `HeapCorrupted`; messages from the pinned suite).
- Modify: `Interrupt.hpp` (`Sweep` → `Collection`, charge `None`; `CollectionPollItems`; `PollSite::Allocation` appended with `StepCharge::PerAllocationUnit` and `AllocationStepBytes`; the `LoopBackEdge` rule text gains `br_on_cast` and `br_on_cast_fail`; `BulkGranule`'s gains the array instructions, D5).
- Modify: `Value.hpp` (`RefKind` rows; `referencesEqual`), `ValueWords.cpp`, `ValueCheckTables.hpp` (`ReferenceTable.top` replaced by `ViewTable`, D2), `ValueCheck.cpp` (`familyOf` reads the view; `familyOf(Concrete)` through `CompositeTopTable`; nulls normalized to the bottom; `CastTable`).
- Modify: `Store.hpp/.cpp`:
  - owns `Heap` and `ICollector` (from `StoreServices::collector`, default per `CollectorKind`), the trigger counter (D5) and the `PausedCollection` state (D7);
  - globals, **every table whose element type can hold a GC reference** (the `any` and `extern` hierarchies as well as `exn`; today's sweep filters to exn tables only, `Store.cpp`'s `exnTables`) and element segments as store roots;
  - the exception arena as a non-moving space (D8);
  - allocation API; `collect()`; every entry that touches the heap resumes a paused collection first.
  - "No collection under a host function" (P3) **stays in force until Task 13**: a collection requested while a host function runs is deferred to its return, exactly as the sweep is today. Task 13 lifts it with the handles.
- Modify: `ConstantExpression.cpp` (allocating, fallible; its operand stack is a `RootSourceRegistration` for the evaluation, so a nested `struct.new` cannot lose an outer operand), `Instantiate.cpp` (an allocation refusal is a limit refusal at instantiation, spec §7; `referencesOf()`'s partly built `std::vector<Ref>` is registered as a root source while it grows), `HostCall.cpp` (subtype check for host function import matching; its return path resumes a paused collection before guest code runs).

**Interfaces:**
```cpp
namespace isoline::runtime {
/// fields: a mutable span the caller owns, rooted and rewritten in place; never a view over a registered
/// source's cells (D18).
[[nodiscard]] std::expected<Ref, Trap> Store::allocateStruct(TypeId type, std::span<Value> fields);
[[nodiscard]] std::expected<Ref, Trap> Store::allocateArray(TypeId type, uint32_t length, ArrayInit const& init,
                                                            std::span<Value> pending);
[[nodiscard]] bool Store::isCollectionPaused() const noexcept;
[[nodiscard]] std::expected<void, Trap> Store::completePausedCollection(garbagecollection::PollMode mode);   // D7
/// Whether two references are ref.eq: both null, equal i31 payloads, or the same object, whatever their views.
[[nodiscard]] bool referencesEqual(Ref const& left, Ref const& right) noexcept;
[[nodiscard]] std::expected<void, Trap> Store::collect(garbagecollection::CollectionCause cause);
[[nodiscard]] std::expected<Value, Trap> evaluateConstantExpression(Store& store, ModuleInstance const&, /*…*/);
}
```

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Store.globalsTablesSegmentsAreRoots` (an `anyref` table, an `externref` table holding an externalized struct, an `exnref` table and a segment, each the only path to an object);
  - `Store.allocationPastLimitTrapsAllocationLimitExceeded`;
  - `Store.allocationChargesStepsPerSixtyFourBytes` (D5);
  - `Store.stressCollectionsLeaveTheTriggerAlone`;
  - `Store.collectionReserveIsChargedToTheLimit` (D4: at most half of `maxGcHeapBytes` live);
  - `Store.exceptionArenaFullCollectsBoth`;
  - `Store.escapedExceptionPinsItsPayloadObjects`;
  - `Store.instanceCallableAfterInterruptedCollection`;
  - `Store.noCollectionUnderHostFunctionUntilHandles` (deferred to the host function's return; removed by Task 13);
  - `ValueCheck.nullIsStoredAsBottom`, `ValueCheck.externalizedStructChecksAsExtern`, `ValueCheck.concreteStructFamilyIsAny`, `ValueCheck.everyViewRowExercised`;
  - `PollSites.rulesNameEveryBranchingInstruction`;
  - `Instantiate.globalInitializerAllocates`;
  - `Instantiate.nestedStructNewSurvivesCollection` (`(struct.new $o (struct.new $i …) (struct.new $i …))` under `StressCollector`);
  - `Instantiate.partialSegmentIsRooted` (a segment of `struct.new` items collects between items);
  - `Instantiate.allocationRefusalIsLimitRefusal`;
  - `Limits.everyRowNamed`;
  - the updated `Store.sweep*` tests (D7's pause rule, the reason in the commit body).
- [ ] **Step 3:** The spec suite's `module` and `assert_unlinkable` commands: `pending: reference (P20 Task 11)` → 0. `Instantiate.*` also runs under `StressCollector` (`Instantiate.stress.*`).
- [ ] **Step 4:** Gate task. Mutations: leave element segments out of the store roots → `globalsTablesSegmentsAreRoots` fails under `StressCollector`; keep the exn-only table filter → the same test fails on its `externref` table; unregister the constant-expression stack → `nestedStructNewSurvivesCollection` fails.
- [ ] **Step 5:** Commit `feat(runtime): a GC heap per store, one collection with exceptions, allocating constant expressions`.

### Task 12: The reference interpreter (the oracle)

**Files:**
- Modify: `reference/ReferenceInterpreter.cpp` (`Machine` becomes an `IRootSource` over `_values` and `_locals` as `ValueCell` roots; the call-indirect subtype check).
- Create: `reference/Aggregates.cpp` (struct, array, i31, casts, conversions: plain, spec-shaped code).

Rule: an instruction allocates **before** it pops its operands, or moves them into a scratch `std::span<Value>` it owns and passes that as `fields`/`pending` — never a span over `_values`' unpopped tail, which `Machine` reports too (D18). No GC `Ref` is held in a C++ local across an allocation or a call. `ref.eq` uses `referencesEqual`, never `Ref ==`.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `ReferenceGc.allocationKeepsPoppedOperands` (under `StressCollector`);
  - `ReferenceGc.fieldsSpanNeverAliasesTheStack` (a `Require` in `allocateStruct` checks the span is outside every registered source; a death test passes a view over `_values`);
  - `ReferenceGc.refEqIgnoresView` (an object and its externalized-then-internalized self are `ref.eq`);
  - `ReferenceGc.nullFieldReadsBackAsBottom`;
  - `ReferenceGc.arrayFillPollsPerGranule` (and `array.new`, `array.new_data`, `array.copy` down and up, `array.init_elem`: poll counts by granule);
  - `ReferenceGc.castFailureTraps`;
  - `ReferenceGc.brOnCastBothFlags`;
  - `ReferenceGc.refTestNullable`;
  - `ReferenceGc.convertRoundTripsHostExternref`;
  - `ReferenceGc.arrayNewDataIsLittleEndian`;
  - `ReferenceGc.arrayCopyOverlapping`;
  - `ReferenceGc.callIndirectAcceptsDeclaredSubtype`;
  - `ReferenceGc.recordingBarrierSeesEveryReferenceStore`;
  - `OpcodeRows.everyGcRowExecutes`.
- [ ] **Step 3:** The spec suite on reference: `pending: reference` → 0. The whole suite also runs under `StressCollector` (`spec.reference-stress.*`).
- [ ] **Step 4:** Gate task. Mutations: pop before allocating in `struct.new` → `allocationKeepsPoppedOperands` fails; implement `ref.eq` with `Ref ==` → `refEqIgnoresView` fails; skip `array.fill`'s granule poll → `arrayFillPollsPerGranule` fails.
- [ ] **Step 5:** Commit `feat(reference): execute GC instructions`.

### Task 13: Host rooting, the C++ API and the C rows

**Files:**
- Create: `api/Roots.hpp/.cpp` (`RootScope`, `OwnedRoot`), `api/Aggregates.hpp/.cpp`.
- Modify: `api/Store.hpp/.cpp` (handle conversion at every boundary, D9: slot index and store tag in the address, the 32-bit generation in `heap.typeIndex`, slot retirement at wrap; handles resolved after any allocation the call makes; every accessor first completes a paused collection, D7; `collect()`), `runtime/Store.cpp` (lifts Task 11's "no collection under a host function"), `api/Types.hpp` (`StructType`, `ArrayType`, `FieldType`, `StorageType` exports), `api/Engine.hpp` (`EngineConfig::collector`), `runtime/HostCall.cpp` (per-call root scope).
- Modify: `c/detail/EnumRows.hpp` (heap rows for the GC heaps, `ISOLINE_HEAP_*`; trap code and limit mirror rows), `c/isoline.h`. GC values crossing C are refused with an error value of the existing taxonomy until P17b.
- Modify: the P18 export rows for the new public headers.

**Interfaces:**
```cpp
namespace isoline::api {
class RootScope { public: explicit RootScope(Store& store) noexcept; ~RootScope(); /* non-copyable, non-movable */ };
class OwnedRoot { public: [[nodiscard]] Ref ref() const noexcept; /* move-only; releases on destruction */ };
enum class RefError : uint8_t { Released, NotAnObject, WrongStore, FieldIndex, Immutable, TypeMismatch, OutOfBounds, LimitExceeded };
[[nodiscard]] std::expected<OwnedRoot, RefError> Store::own(Ref const& reference) noexcept;
[[nodiscard]] std::expected<Ref, RefError> Store::newStruct(StructTypeHandle type, std::span<Value const> fields) noexcept;
[[nodiscard]] std::expected<Value, RefError> Store::structGet(Ref const& object, uint32_t field) const noexcept;
[[nodiscard]] std::expected<void, RefError> Store::structSet(Ref const& object, uint32_t field, Value const& value) noexcept;
[[nodiscard]] std::expected<uint32_t, RefError> Store::arrayLength(Ref const& array) const noexcept;
// arrayGet, arraySet, newArray likewise; matches(Ref, ValueType) is ref.test for the host
[[nodiscard]] std::expected<void, CallError> Store::collect() noexcept;
}
```

**C API hook (for P17b's plan; P20 delivers only the C++ side):** `isoline_anyref_t` over `OwnedRoot` with clone and release; scoped roots; `isoline_store_collect`; struct and array accessors mirroring the functions above; the valkind and heap rows; the limit rows `max_gc_heap_bytes` and `max_host_roots`. Wasmtime's `wasmtime_anyref_t` family is the prior art.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `RootScope.releasedHandleIsRefused`;
  - `RootScope.slotRetiredBeforeGenerationWraps` (a test seam starts a slot at generation 2^32 − 2);
  - `RootScope.lifoNesting`;
  - `Store.hostAccessCompletesPausedCollection` (D7: an interrupted collection, then `structGet` on an owned root → the collection completes first and the value is right);
  - `Store.hostReturnCompletesPausedCollection` (a re-entry interrupted mid-collection; the outer guest frame resumes only after completion);
  - `ApiAggregates.newStructResolvesHandlesAfterAllocating` (the allocation collects under `StressCollector`; the fields read the moved objects);
  - `OwnedRoot.survivesCollections`;
  - `OwnedRoot.limitIsMaxHostRoots`;
  - `HostCall.argumentsRootedForTheCall` (a host function collects, then reads its argument);
  - `ApiAggregates.structGetSetRoundTrip`;
  - `ApiAggregates.immutableFieldRefused`;
  - `ApiAggregates.foreignStoreRefused` (`RefError::WrongStore` from the store tag);
  - `CApi.gcValueRefusedAsErrorValue`;
  - `Contract.collectorKindAtConstruction`.
  - `ApiAggregates.*` also runs under `StressCollector` (`ApiAggregates.stress.*`); `Store.noCollectionUnderHostFunctionUntilHandles` is deleted, with the reason in the commit body.
- [ ] **Step 4:** Mutations: skip the generation compare → `releasedHandleIsRefused` fails; resolve handles before allocating in `newStruct` → `newStructResolvesHandlesAfterAllocating` fails under stress; skip the tag compare → `foreignStoreRefused` fails.
- [ ] **Step 5:** Commit `feat(api): root GC references the host holds, and reach objects from the host`.

### Task 14: GC module generation and the reference × Wasmtime lane

**Files:**
- Modify: `tests/fuzz/ModuleGenerator.*` (`GeneratorFeatures` with GC; recursion groups, subtypes, struct and array operations, casts that succeed and fail, allocation loops that force collections; `GeneratorLimits` rows), `tests/differential/*` (observations `gcLiveBytes` and `collections` in deterministic mode; the `WasmtimeOracle` with GC switches; a trap mapping for the new codes; `AllocationLimitExceeded` excluded against Wasmtime, whose heap differs), the stress lane (`--stress-collector`: every participant under `StressCollector` against reference without it; results, traps and step counts equal, because GC work is charged at allocation and stress collections neither charge steps nor reset the trigger (D5); `gcLiveBytes` and `collections` are not compared on this lane, since they count collections).

**How a GC reference result is observed** (`ObservedReference`, one per reference-typed result, global and table slot the observation reads):
- its `RefKind` and its view's top;
- whether it is null;
- an `i31`'s payload;
- the canonical type of a struct or array: its recursion group rendered structurally plus its position in the group, so two stores and two engines compare without sharing `TypeId`s;
- a bounded digest of the object graph it reaches: a breadth-first walk of at most 1,024 objects and 64 KiB of field bytes, hashing each object's canonical type, its scalar fields and, for each reference field, the referent's discovery index (or null, or the i31 payload), with a truncation flag when the bound cuts it;
- never a handle or an offset.
Against Wasmtime the lane observes kind, null and the i31 payload only, which is what its runner reports.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `ModuleGenerator.gcModulesValidate` (10^4 seeds, the oracle `wasm-tools validate` agrees);
  - `ModuleGenerator.forcesCollections` (≥ 1 collection in ≥ 30 % of seeds);
  - `Differential.allocationLimitAtSameSite`;
  - `Differential.stressLaneEqualsPlain` (steps included; `gcLiveBytes` excluded);
  - `Differential.observedReferenceIgnoresAddresses` (the same graph built in two orders, at different offsets: equal observations);
  - `Differential.observedReferenceDigestIsBounded` (a 10^6-node list: the walk stops at the bound and sets the flag).
- [ ] **Step 3:** A one-hour smoke run of reference × Wasmtime; findings fixed in their owning files.
- [ ] **Step 4:** Mutation: make `ref.cast` accept a supertype in reference → the Wasmtime lane finds it within the smoke budget (recorded).
- [ ] **Step 5:** Commit `test(fuzz): generate GC modules and compare them against Wasmtime`.

### Task 15: Fast interpreter: allocation, fields, arrays, i31, roots

**Files:**
- Modify: `interpreter/Operations.def` (GC rows; the array bulk rows poll at `BulkGranule`, D5), `Lowering.cpp` (lowering; `SiteRecord` at every allocation site; a Local operand names its local's slot, which the invocation also reports, so it is a counted alias under D18; a Constant operand is counted with `visitOpaque`), `Context.hpp` (heap base and bound and the display index, reloaded after every safepoint operation), `Interpreter.cpp` (`Invocation` as an `IRootSource` with `SlotPair` roots, written back after a move, not decoded into a scratch copy).
- Create: `interpreter/TailCallAggregates.cpp` (the handlers for every dispatch: switch, threaded, tail call).

Rule: lowering keeps no reference in a scratch slot across a safepoint. The lowering verifier (`LoweringRows_test`) checks it per row.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `InterpreterGc.noReferenceInScratchAcrossSafepoint`;
  - `InterpreterGc.heapBaseReloadedAfterGrowth`;
  - `InterpreterGc.rootsWrittenBackAfterMove`;
  - `InterpreterGc.localOperandAliasesItsSlot` (`struct.new` whose operands are `local.get $x` twice: the local's slot is visited three times, forwarded once, under `StressCollector`);
  - `InterpreterGc.arrayCopyPollsPerGranule`;
  - `InterpreterGc.packedFields`;
  - `InterpreterGc.arrayBoundsTrap`;
  - `LoweringRows.everyGcRowLowered`;
  - `Dispatch.gcRowsOnEveryDispatch`.
- [ ] **Step 4:** Mutation: drop the base reload after `struct.new` → `heapBaseReloadedAfterGrowth` fails.
- [ ] **Step 5:** Commit `feat(interpreter): allocate and access GC objects`.

### Task 16: Fast interpreter: casts, branches on casts, conversions, `call_indirect` subtyping

**Files:**
- Modify: `interpreter/Operations.def`, `Lowering.cpp`, `TailCallAggregates.cpp`, `TailCallControl.cpp` (the `call_indirect` slow path: TypeId equality, then the display).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `InterpreterGc.castTableRowsExecuted` (every `CastTable` row);
  - `InterpreterGc.brOnCastFailKeepsOperand`;
  - `InterpreterGc.callIndirectSubtypeSlowPath`;
  - `InterpreterGc.finalTypeTakesEqualityPathOnly` (poll observer and counter).
- [ ] **Step 4:** Mutation: invert `br_on_cast_fail` → the spec's `br_on_cast_fail.wast` fails.
- [ ] **Step 5:** Commit `feat(interpreter): casts and subtype-checked indirect calls`.

### Task 17: Fast interpreter: spec, s390x, the third participant

**Steps:**
- [ ] **Step 1:** The spec suite on every dispatch, with `pending: interpreter` → 0. The suite also runs under `StressCollector`.
- [ ] **Step 2:** `scripts/s390x-podman.sh` runs `spec.interpreter.*` with GC (byte order, D3).
- [ ] **Step 3:** The fast interpreter joins the differential runner and the stress lane. Smoke run of one hour.
- [ ] **Step 4:** Gate task. Mutation: store fields little-endian on s390x without converting on reads → the s390x lane fails `arrayNewDataIsLittleEndian`'s execution twin.
- [ ] **Step 5:** Commit `test(interpreter): GC spec suites on every dispatch and on big-endian`.

### Task 18: Benchmarks: GC guests and baselines

**Files:**
- Create: `benchmarks/sources/gc/*.wat` (D14), built by `isoline compile` into `benchmarks/guests/gc-*.wasm`.
- Modify: `benchmarks/guests.lock` (toolchain guests from Task 0; the SHA-256 of every kernel source, frozen here before any tuning, D13), `scripts/benchmark.py` (a `gc` group; columns `wasmtime-gc` (D13), `wasmtime-gc-null` (information), `wamr-gc`), `benchmarks/BenchmarkGuests_test.cpp` (every guest's checksum equals Wasmtime's on every engine).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `BenchmarkGuests.gcChecksumsMatchWasmtime`;
  - `BenchmarkGuests.gcKernelSourcesFrozen` (each kernel's source hash equals its `guests.lock` row);
  - `benchmark_test.py::test_gc_group_has_blocking_rows` (all ten D14 kernels, `gc-vtable-dispatch`, `gc-packed-strings` and `gc-large-retained-heap` included).
- [ ] **Step 2:** Measure on the reference machine. Record the interpreter bar (D13) and the non-GC instruction baseline (no regression).
- [ ] **Step 4:** Mutation: edit one byte of `gc-casts.wat` → `gcKernelSourcesFrozen` fails; drop a kernel's row → `test_gc_group_has_blocking_rows` fails.
- [ ] **Step 5:** Commit `bench: GC kernels and toolchain guests against Wasmtime and WAMR`.

### Task 19: P20a gate: docs, fuzz campaign, PR

**Files:**
- Create: `docs/garbage-collection.md` (types, layout, collector, roots, safepoints, limits and the 2× reserve inside `maxGcHeapBytes`, the paused-collection rule and its measured latency, the host rooting rules, nulls as bottoms, determinism rules).
- Create: `benchmarks/CollectionLatency_test.cpp` (or a `scripts/benchmark.py latency` row): the interrupt-to-trap latency inside a collection.
- Modify: `docs/embedding.md`, `interpreter.md`, `performance.md`, `conformance.md`, `fuzzing.md`; `mkdocs.yml` and the P16 fence classes if P16a has landed.

**Steps:**
- [ ] **Step 1:** `check-conformance.py` with `pending` refused; every GC file is green on reference and on the fast interpreter.
- [ ] **Step 2:** The D17 P20a campaign; the ledger committed under `tests/fuzz/campaigns/p20a.json`.
- [ ] **Step 2b:** The p99 interrupt latency inside a collection (D7): 10,000 interrupts raised at random points of collections over a 512 MiB live heap (`gc-large-retained-heap`'s shape, `maxGcHeapBytes` 2 GiB), release build, both interpreters, on the reference machine; the p99 from the interrupt to the trap's return is ≤ 10 ms (spec §7) and is published in `docs/embedding.md` with the machine. A miss blocks the merge.
- [ ] **Step 3:** The D13 interpreter bar met (merge-blocking); the coverage ratchet risen; Mull on `garbagecollection/` and the validator's GC rules, with survivors triaged.
- [ ] **Step 4:** Once P5–P8 have merged: rewrite into semantic commits, rebase, push, and open `feat: Isoline P20a — Wasm 3.0 garbage collection on the interpreters`. The body carries spec counts, fuzz hours and findings, the benchmark tables, coverage, the risk assessment and the performance impact on non-GC rows.

---

## P20b: after P5–P8 and P5b (Task 20: after P12, owned as its note says)

### Task 20: Fibers' stacks are roots (P12)

**Owner of the task:** whichever of P20a and P12 lands second (see "Dependencies and start"). Listed here because, in the expected order, P20a merges first and P12 carries it; if P12 is on master first, it runs inside P20a before Task 19.

**Files:**
- Modify: P12's fiber or execution-chain types: a suspended fiber's invocation keeps its `RootSourceRegistration`; a resumed fiber re-reads its heap base, bound and display index, and first completes a paused collection (D7).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `FiberRoots.suspendedFiberKeepsObjects` (collect while two fibers are suspended → their locals survive and are updated);
  - `FiberRoots.resumedFiberReloadsHeapBase`;
  - `FiberRoots.cancelledFiberReleasesRoots`.
  - Each runs on both interpreters here and on the compiled engine in Task 26.
- [ ] **Step 4:** Mutation: unregister on suspend → `suspendedFiberKeepsObjects` fails under `StressCollector`.
- [ ] **Step 5:** Commit `feat(fiber): suspended fibers are GC roots`.

### Task 21: Compiler IR: GC operations

**Files:**
- Modify: `compiler/intermediate/Operations.def` (`AllocateStruct`, `AllocateArray`, `LoadField`, `StoreField`, `ArrayLength`, `CheckArrayIndex`, `TestCast`, `BranchOnCast`, `WriteBarrier`, `HeapBase`), `translation/*` (Wasm → IR), `Verifier.cpp`. Verifier rules:
  - no derived heap address is live across a safepoint;
  - `HeapBase` is re-materialized after every safepoint;
  - a `WriteBarrier` stands before every reference `StoreField`.
- Modify: `FeatureSupport.cpp` (Gc enters `compiledFeatures()` at Task 26).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `Verifier.derivedAddressAcrossSafepointRefused`;
  - `Verifier.heapBaseStaleAfterCallRefused`;
  - `Verifier.referenceStoreWithoutBarrierRefused`;
  - `Translation.everyGcOpcodeTranslated`.
- [ ] **Step 4:** Mutation: let the verifier skip calls as safepoints → `heapBaseStaleAfterCallRefused` fails.
- [ ] **Step 5:** Commit `feat(compiler): GC operations in the IR`.

### Task 22: Safepoints, stack maps and the frame walker

**Files:**
- Modify: `registerallocation/LinearScan.cpp` (a reference value live across a safepoint is spilled; callee-saved registers hold no references across one; `RootPolicy` per D6), `CompiledCode.hpp` (`stackMaps`, extending P5b's).
- Create: `compiler/StackMaps.hpp/.cpp`, `FrameWalker.cpp` (an `IRootSource` for compiled invocations: from `ExecutionState`'s exit frame pointer and return address, along the frame-pointer chain; each return address → its `StackMapEntry` by binary search; `ReferenceWord` roots, frame-pointer-relative). Host-call scratch cells are `RawValueCell` roots. Two-word spills are `TwoWordReference` roots; each entry's `opaqueCount` goes to `visitOpaque`; a spill slot shared by two operands is reported once per operand and forwarded once (D18).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `StackMaps.sortedAndDeterministic`;
  - `StackMaps.outOfLineSlowPathFindsItsMap`;
  - `StackMaps.deterministicPolicyKeepsDeadLocals`;
  - `StackMaps.productionPolicyOnlyLive`;
  - `StackMaps.sharedSpillSlotForwardedOnce` (under `StressCollector`);
  - `StackMaps.opaqueCountMatchesTheInterpreters` (the logical root and opaque counts at a safepoint equal the fast interpreter's for the same Wasm state, deterministic policy);
  - `CompiledGc.calleeSavedHoldsNoReference`;
  - `FrameWalker.walksThroughHostReentry` (compiled → host → compiled → allocation);
  - `FrameWalker.walksTrampolineFrames`.
- [ ] **Step 4:** Gate task. Mutation: look the stack map up by function start instead of return address → `outOfLineSlowPathFindsItsMap` fails.
- [ ] **Step 5:** Commit `feat(compiler): stack maps and the compiled frame walker`.

### Task 23: x86-64 lowering

**Files:**
- Modify: `compiler/x86_64/Selection.def` (rows), `ContextLayout.hpp` (heap base, active half start and bound, bump pointer and limit, the store's display index pointer — all in the safepoint-reload set, D11; `ISOLINE_LAYOUT_TABLE` rows per P19), `RuntimeStubTable` (`allocateSlow`, which polls `Allocation` and charges its steps; `collect`; `castSlow`; `bulkArraySlow` for the granule-polling array operations).
- Create: `x86_64/LoweringAggregates.cpp`:
  - inline bump allocation with a stub slow path (a safepoint);
  - field access with the heap-bound check (D12);
  - arrays with the index check and the `cmov` clamp;
  - casts: null, kind, header TypeId, display;
  - i31 by shift;
  - the `call_indirect` subtype slow path.

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `X86_64Gc.everySelectionRowExercised`;
  - `X86_64Gc.encodingsMatchLlvmMc` (oracle);
  - `CompiledGc.heapBaseReloadedAfterCall`;
  - `CompiledGc.displayIndexReloadedAfterCall` (a host import instantiates a module that interns 10^4 types, then a cast runs);
  - `CompiledGc.refEqIgnoresView`;
  - `CompiledGc.arrayIndexClampedUnderSpectre`;
  - `CompiledGc.heapBoundCheckCatchesCorruptOffset` (a test-only corrupted root → `HeapCorrupted`, never a host fault);
  - `CompiledGc.callIndirectSubtypeSlowPath`.
- [ ] **Step 4:** Mutation: drop the clamp → `arrayIndexClampedUnderSpectre` fails (`check-spectre-select.py` too).
- [ ] **Step 5:** Commit `feat(compiler): x86-64 GC lowering`.

### Task 23b (contingency): elide the heap-bound check with a guard reservation

**Taken only if** Task 27's Step 1 misses the bar on a blocking row and a profile attributes the miss to D12's bound check (the elided build, measured first, closes the gap). Otherwise it is not done, and Task 27 records why.

**Files:**
- Modify: the `IHeapMemory` row over P7's `IVirtualMemory`: each half reserved at its 2 GiB maximum plus a guard, committed as it grows; `CollectorTraits` gains `HeapBoundMode { Checked, GuardReservation }` (a key row, §14 rule 4); x86-64 and arm64 selection rows for the unchecked access; P7's fault handler maps a guard fault in the GC heap to `HeapCorrupted`.

**Steps:**
- [ ] **Step 1: Failing tests:** `CompiledGc.guardReservationFaultIsHeapCorrupted`, `CacheKey.flippingHeapBoundModeChangesKey`, `HeapMemory.guardRowReservesBothHalves`.
- [ ] **Step 4:** Mutation: commit the guard pages → `guardReservationFaultIsHeapCorrupted` fails.
- [ ] **Step 5:** Commit `perf(compiler): elide GC heap-bound checks behind a guard reservation`.

### Task 24: arm64 lowering

As Task 23 on P6's rows (`csel` + `csdb` clamp; x29 frame chain; `uxtw` offsets; the same safepoint-reload set).

**Steps:**
- [ ] **Step 1: Failing tests:** `Arm64Gc.everySelectionRowExercised`, `Arm64Gc.encodingsMatchLlvmMc`, `Arm64Gc.clampCoversTheElementAddress`, `Arm64Gc.displayIndexReloadedAfterCall`; the executed tests under `scripts/arm64-cross.sh --cpu max` and `cortex-a53`.
- [ ] **Step 4:** Mutation: drop the `csdb` after the clamp → `clampCoversTheElementAddress` fails (and `check-spectre-select.py`).
- [ ] **Step 5:** Commit `feat(compiler): arm64 GC lowering`.

### Task 25: AOT cache (P8)

**Files:**
- Modify: `cache/*`: `stackMaps` serialized; key rows for `CollectorTraits`, `RootPolicy` and the object layout version (§14 rule 4); the loader validates that every stack-map offset lies in a `FrameDescription` range, that entries are sorted and unique, and that slots lie within that frame's spill range. The spill range is not a field of P7's `FrameDescription` today; it is P5b's ask 4 (`spillOffset`, `spillBytes`). If P5b does not add it, this task adds it, serialized and validated (disjoint from the outgoing area, inside the frame the unwind records describe).

**Steps:**
- [ ] **Step 1: Failing tests:**
  - `CacheKey.flippingRootPolicyChangesKey`;
  - `CacheKey.flippingCollectorChangesKey`;
  - `StackMapValidation.everySafepointInARange`;
  - `StackMapValidation.slotOutsideFrameRefused`;
  - `CacheRoundTrip.gcModuleRunsFromArtifact`.
- [ ] **Step 4:** Mutation: drop `RootPolicy` from the key → `flippingRootPolicyChangesKey` fails.
- [ ] **Step 5:** Commit `feat(cache): store and verify stack maps; key the collector and root policy`.

### Task 26: Compiled spec suite and differential lanes

**Steps:**
- [ ] **Step 1:** `compiledFeatures()` gains GC; `docs/conformance.md` loses the deviation.
- [ ] **Step 2:** `spec.compiled.{deterministic,production}.*` and `spec.compiled-stress.*`, green on x86-64 and arm64 (the arm64 runs under qemu and natively on `ubuntu-24.04-arm`).
- [ ] **Step 3:** Lane 1 (exact), lane 2 (D6's verdict: step counts equal call by call; at the first differing call deterministic mode stopped with `AllocationLimitExceeded`; nothing compared after it — tested by `Differential.productionMayOnlySucceedMore` and `Differential.laneTwoStopsAfterFirstLimitDivergence`, plus `Differential.laneTwoStepCountsAgree`), the stress lane, and Task 20's fiber tests on the compiled engine.
- [ ] **Step 4:** Gate task. Mutations: let lane 2 accept the reverse direction → `productionMayOnlySucceedMore` fails; let it keep comparing after the divergence → `laneTwoStopsAfterFirstLimitDivergence` reports a false finding.
- [ ] **Step 5:** Commit `test(compiler): GC spec suites and differential lanes on both targets`.

### Task 27: P20b gate: bar, campaign, docs, PR

**Steps:**
- [ ] **Step 1:** The D13 compiled bar on x86-64 against `wasmtime-gc`, merge-blocking, on the kernels frozen at Task 18; arm64 follows x86-64; non-GC rows show no regression. A miss attributed to the heap-bound check takes Task 23b, then measures again. The p99 collection-latency measurement of Task 19 is repeated on the compiled engine.
- [ ] **Step 2:** The D17 P20b campaign; `tests/fuzz/campaigns/p20b.json`.
- [ ] **Step 3:** `docs/compiler.md` (safepoints, stack maps, root policies, barrier hook, heap-bound checks), `garbage-collection.md`, `performance.md`; coverage ratchet; Mull on `StackMaps.cpp` and `FrameWalker.cpp`.
- [ ] **Step 4:** PR `feat: Isoline P20b — garbage collection in compiled code`, with the same body sections as P20a's.

## Out of scope

- Shared-everything threads and shared GC types (P21 covers shared linear memory only).
- Custom descriptors, stringref, JS string builtins, weak references and finalization.
- GC types in the component model's canonical ABI.
- Generational, incremental or concurrent collection (the seam and the barrier hook only, D4).
- Eliding the heap-bound check with guard pages, unless the bar needs it (contingency Task 23b, D12).
- The C API's GC surface (P17b, from the hook list in Task 13).

### Critical Files for Implementation
- ~/projects/isoline/src/isoline/runtime/Store.hpp (on `origin/master`: the exception arena, `IExceptionRoots`, `StoreLimits` usage)
- ~/projects/isoline/src/isoline/binary/Types.hpp (on `origin/master`: heaps, `ValueType`, the type model)
- ~/projects/isoline/src/isoline/validate/Subtyping.hpp (on `origin/master`: `HeapTable`, `isSubtype`, `isStoreSubtype`)
- ~/projects/isoline/src/isoline/interpreter/Interpreter.cpp (on `origin/master`: `Invocation`'s roots and site records)
- ~/projects/isoline-p05/src/isoline/compiler/CompiledCode.hpp (with P7's `~/projects/isoline-p07/src/isoline/compiler/FrameDescription.hpp`)

---
