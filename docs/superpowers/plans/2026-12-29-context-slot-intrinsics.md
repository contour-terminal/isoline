# Context slot intrinsics Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A `wasm32-wasip3` component's `context.get` and `context.set` compile to memory accesses, so that it runs at about core-module speed (#576).

**Architecture:** The component's plans tell, per embedded core module, which function imports are always bound to a context built-in. That list travels through the loader into the compiler, which emits a load or store of `ExecutionState::contextSlots` instead of a call. The state holds the current thread's two slots, copied out and in at every switch. Every other way to reach the built-ins goes through one uncharged host path shared by all engines.

**Tech Stack:** C++23, Catch2 v3, CMake presets, wasi-sdk 34, Wasmtime 50.0.3, callgrind.

**Spec:** [docs/superpowers/specs/2026-12-29-context-slot-intrinsics-design.md](../specs/2026-12-29-context-slot-intrinsics-design.md)

## Global Constraints

- AGENT.md and docs/agent-protocol.md hold. No `thread_local` in fiber-reachable code, no new dependency, no `NOLINT`, `enum class` over `bool`, tables over scattered logic, no `std::jthread`, only the range adaptors AGENT.md allows.
- `context.get` and `context.set` cost no step and no frame in any engine.
- `ExecutionState` grows only at its end; no existing offset moves.
- Core modules that use no context slot compile to byte-identical code: `ctest --preset macos-clang -R '^isoline_crosshost_(x64_)?test'` passes with unchanged goldens.
- x86-64 (System V, Windows) and arm64 (Linux, macOS, Windows).
- Bars: on arm64 one get and one set take no more instructions than Wasmtime 50.0.3's, and at most its time plus the measured spread (first: less time; Task 9's outcome). On x86-64 this holds for the get's instructions alone: get and set take 9 against 7. `sin` and `malloc` + `free` within 10 % of the core module.
- Commits: Conventional Commits subject, `Signed-off-by:` (`git commit -s`), **no Claude trailer or attribution** in commits, pull requests or comments (the owner's rule).
- Tests are Catch2 cases in the `*_test.cpp` beside the code, in the areas named below. Four binaries hold them: `isoline_test` (runtime, compiler, execution, object, api; a new area there needs a row in `isolineTestAreas`, `src/isoline/CMakeLists.txt`), `isoline_component_test` (all of `component/`), `isoline_cache_test` and `isoline_c_test`. Each lies in `out/macos-clang/` under its directory of `src/isoline/`.
- Build and run (on this Mac): `cmake --preset macos-clang`, `cmake --build --preset macos-clang --target <binary>`, then e.g. `out/macos-clang/src/isoline/component/isoline_component_test "Scheduler.*"`.
- Before each push: `ctest --preset macos-clang -L lint`, clang-format 22, clang-tidy 22 on every changed `.cpp`, the GCC 16 enum-table check (`scripts/check-enum-tables.py`), and `ctest --preset macos-clang -L unit`.

## Review Focus

1. A component whose thread traps between a set and the next switch: the next call into the store must see its own slots, not the dead thread's (Task 2).
2. A `realloc` or guest destructor called in the middle of a function with a frame: the outer function's stack pointer must be unchanged after it (Task 2).
3. A component that instantiates the same module twice, with the context built-ins in one and its own functions in the other: both must run correctly, uninlined (Task 4).
4. The same core module bytes loaded alone and inside a component through one C API cache: neither may get the other's code (Task 6).
5. `context.set i32` after `context.set i64` on the same slot, then `context.get i64`: the high half must be zero, inline as well as through the host path (Tasks 2 and 5).

## Files

| File | Responsibility |
|---|---|
| Create `src/isoline/runtime/ContextSlot.hpp` | The access, the import list, and what one access does |
| Create `src/isoline/component/runtime/ContextSlotImports.{hpp,cpp}`, `_test.cpp` | The analysis over `ComponentPlans` |
| Create `benchmarks/component/context-slots/` | The guest source, its two `.wasm` files, how they were built |
| Modify `runtime/{HostFunction,Store,HostCall,Instantiate,ModuleCode}` | The uncharged host path, the store's current slots, the bind check |
| Modify `component/runtime/{Scheduler,ComponentStore,AsyncBuiltins}`, `component/api/Component` | Publishing slots, making the built-ins, handing the list to the loader |
| Modify `compiler/`, `execution/`, `object/`, `cache/`, `c/`, `api/` | Inline code, the state field, the recorded list, the key |

---

# Pull request 1: benchmark and charging rule (branch `feat/576-context-slots`)

Before Task 1: claim #576 as docs/agent-protocol.md says (assign, `Claimed: …` comment ending in `— session macOS laptop`), and re-read the issue.

### Task 1: The benchmark

**Files:**
- Create: `benchmarks/component/context-slots/context-slots.cpp`, `component.wasm`, `core.wasm`, `README.md`
- Modify: `benchmarks/component/measure.py`, `benchmarks/component/baseline-instructions.json`, `docs/performance.md`
- Test: `benchmarks/component/measure_test.py`

**Interfaces:**
- Produces: `measure.py run --benchmark context-slots` and the same rows in `check`. Phases `get`, `getset`, `sqrt`, `sin`, `malloc`. Runners `isoline-component`, `isoline-core`, `wasmtime-component` (`get` and `getset` have no core row). Times and counts are per loop iteration: (n = W + N) less (n = W).

- [ ] **Step 1: Write the guest.** `context-slots.cpp` holds the issue's three loops as `extern "C"` functions, plus `loop_get(int n)`, which calls `__wasm_get_stack_pointer()` n times and sums it, and `loop_getset(int n)`, which gets and sets the same value back n times (both declared `extern "C"`: `void* __wasm_get_stack_pointer()`, `void __wasm_set_stack_pointer(void*)`; compiled out under `NO_MAIN`). `main(argc, argv)` takes a phase name and n, runs that loop once and prints its result as the checksum.
- [ ] **Step 2: Build both guests with the pinned wasi-sdk 34 and commit them.** The README records these commands:

```sh
clang++ --target=wasm32-wasip3 -O3 context-slots.cpp -o component.wasm
clang++ --target=wasm32-wasip1 -O3 -DNO_MAIN -mexec-model=reactor -Wl,--export=loop_sqrt,--export=loop_sin,--export=loop_malloc context-slots.cpp -o core.wasm
```

- [ ] **Step 3: Write the failing tests** in `measure_test.py`: `test_context_slot_commands` asserts the exact argument vector of each runner:
  - `isoline run --no-cache --bounds explicit component.wasm sin 1000`
  - `isoline run --no-cache --bounds explicit core.wasm --invoke loop_sin 1000`
  - `wasmtime run -W component-model-async=y,timeout=86400s -S p3=y -O memory-reservation=0 -O memory-guard-size=0 component.wasm sin 1000`

  `test_context_slot_bars` feeds made-up numbers and asserts: a get row passes at time ratio 0.99 with equal instructions, fails at time ratio 1.01, fails with one instruction more; `sin` passes at 1.10 of the core module and fails at 1.11.
- [ ] **Step 4: Run them:** `python3 -I benchmarks/component/measure_test.py`. Expected: FAIL, no such benchmark.
- [ ] **Step 5: Implement it as a third table in `measure.py`,** beside `extension` and `async`. A runner whose program is absent (Wasmtime) skips its rows with a message. Bars are reported, not enforced, until Task 8.
- [ ] **Step 6: Run the tests** (PASS), **then the benchmark** on a release tree: `python3 -I benchmarks/component/measure.py run --benchmark context-slots --tree <release tree>`. Expected: `sin` near 330 ns for `isoline-component` and near 12 ns for `isoline-core` on the M1 Max. Put the table in `docs/performance.md` as the baseline.
- [ ] **Step 7: Commit:** `test(benchmarks): a wasm32-wasip3 guest that reads its context slots (#576)`.

### Task 2: One uncharged path for every engine

**Files:**
- Create: `src/isoline/runtime/ContextSlot.hpp`
- Modify: `src/isoline/runtime/HostFunction.hpp`, `Store.{hpp,cpp}`, `HostCall.{hpp,cpp}`; `src/isoline/interpreter/Interpreter.cpp:589,816,1396`; `src/isoline/reference/ReferenceInterpreter.cpp:481`; `src/isoline/execution/RuntimeStubs.cpp:785`, `CompiledExecutor.cpp:333`; `src/isoline/component/runtime/Scheduler.{hpp,cpp}`, `ComponentStore.{hpp,cpp}`, `AsyncBuiltins.{hpp,cpp}`, `Builtins.hpp`, `testing/SchedulerFixtures.hpp`; `src/isoline/api/Store.{hpp,cpp}`
- Test: `src/isoline/runtime/HostCall_test.cpp`, `src/isoline/component/runtime/Scheduler_test.cpp`, `AsyncBuiltins_test.cpp`, `AsyncThreads_test.cpp`, `Unwind_test.cpp`

**Interfaces:**
- Produces, in `isoline::runtime`:

```cpp
inline constexpr auto ContextSlotCount = std::size_t { 2 };
enum class ContextSlotDirection : uint8_t { Get, Set };
enum class ContextSlotWidth : uint8_t { Bits32, Bits64 };
struct ContextSlotAccess { ContextSlotDirection direction; ContextSlotWidth width; uint8_t slot; bool operator==(ContextSlotAccess const&) const = default; };
struct ContextSlotImport { uint32_t function; ContextSlotAccess access; bool operator==(ContextSlotImport const&) const = default; };
// function: the index in the module's function index space. A list is ascending by it, without repeats.

std::shared_ptr<IHostFunction> makeContextSlotFunction(ContextSlotAccess access);
std::optional<ContextSlotAccess> IHostFunction::contextSlot() const noexcept;   // virtual; nullopt by default
std::optional<ContextSlotAccess> FunctionInstance::contextSlot;                 // copied as the store adds it
void Store::setContextSlots(uint64_t* slots) noexcept;                          // null: no thread
uint64_t* Store::contextSlots() const noexcept;
void callContextSlot(Store&, ContextSlotAccess, std::span<Value const> args, std::span<Value> results) noexcept; // HostCall.hpp
```

- Produces, in `isoline::component::runtime`: `virtual void IStackSwitcher::publishContextSlots(uint64_t* slots) noexcept = 0;`, which `StoreStackSwitcher` forwards to the core store.

- [ ] **Step 1: Write the failing runtime tests** in `HostCall_test.cpp`, with a store whose slots point at a local `std::array<uint64_t, 2>`:
  - `HostCall.contextSlotGetReadsTheCurrentSlots`: slots `{ 0x1'0000'0007, 9 }`; get i32 0 gives 7, get i64 0 gives `0x1'0000'0007`, get i32 1 gives 9.
  - `HostCall.contextSlotSetI32ClearsTheHighHalf`: slot 0 holds all ones; set i32 5; the slot is exactly 5.
- [ ] **Step 2: Write the failing engine test** `AsyncBuiltins.contextSlotsCostNoStep`, on every engine row the file's fixtures give: an exported function that sets and gets slot 0 a hundred times uses the same steps as one with those calls removed, and gives the same result at every step limit from 0 to that total. Include a direct call, `call_indirect`, `call_ref` and `return_call`. Add `AsyncBuiltins.contextSlotsNeedNoFrame`: at the deepest permitted call depth the access succeeds.
- [ ] **Step 3: Write the failing publishing tests** in `Scheduler_test.cpp`, with `FakeSwitcher` recording what is published:
  - `Scheduler.publishesTheInnermostThreadsSlots`: for a resume, a switch from one thread to another, a seatless begin and end, and the return to the host, after each the last published address is `innermostThread()`'s `storage().data()`, or null with none.
  - `Scheduler.resumedFiberGetsItsSeatlessThreadsSlots`: a thread suspended under a seatless call gets that call's slots back when resumed.
- [ ] **Step 4: Write the failing thread tests** with real components, each on every engine:
  - `AsyncThreads.eachThreadKeepsItsContextSlots`: two threads alternate set and get through `thread.yield`, 100 rounds, each reading only its own value; once more with the fiber resumed on another OS thread.
  - `Unwind.trapLeavesTheNextCallItsOwnSlots`: a thread sets slot 0 and traps; a call in a second component instance, set up as that file does it, reads 0 first.
  - `AsyncBuiltins.reallocAndDestructorKeepTheCallersSlots`: a function sets slot 0, makes a call that runs `realloc` and one that runs a guest destructor, both of which set slot 0; the function still reads its own value.
- [ ] **Step 5: Run them:** `isoline_test "HostCall.*"` and `isoline_component_test "Scheduler.*,AsyncBuiltins.*,AsyncThreads.*,Unwind.*"`. Expected: the new cases fail, or do not compile for the missing names.
- [ ] **Step 6: Implement the runtime part.** At each of the six places that poll `PollSite::FunctionEntry` before a host callee, look at `FunctionInstance::contextSlot` first and take `callContextSlot()` with no poll, no charge and no `HostReturn` poll. In `Interpreter::callResolved` and `tailCall` this means resolving the callee before the poll; its comment says that the result does not depend on the order, but a callee that traps while resolving must still trap *after* the poll, as today. `callContextSlot()` has the precondition `store.contextSlots() != nullptr`.
- [ ] **Step 7: Implement the component part.** One private `Scheduler::publishInnermost()` calls the switcher; `resume()` calls it after each assignment of `_current`, and `exchangeInnermost()` after its exchange. `makeContextGet()` and `makeContextSet()` return `makeContextSlotFunction()`; `contextGet()`, `contextSet()` and their uses go away, and tests that called them use the store.
- [ ] **Step 8: Run the areas of Step 5** (PASS), **then `ctest --preset macos-clang -L unit`.** Step totals pinned by existing tests of components with context slots may change; update one only where the difference is exactly two steps per access, and say so in the commit.
- [ ] **Step 9: Document the rule** in `docs/embedding.md` (step limits, poll observers) and `docs/interpreter.md`.
- [ ] **Step 10: Commit:** `perf(component): context.get and context.set charge no step and no frame (#576)`. Run the pre-push gates, push, open the pull request ("Part of #576"), and ask for the review the protocol requires.

---

# Pull request 2: inline access (branch `feat/576-context-slots-inline`, from pull request 1's head)

### Task 3: Throwaway prototype, then go or change course

**Files:** none kept. Branch `spike/576-inline`, never merged.

- [ ] **Step 1:** On arm64 only, hard-wire `context.get i32 0` and `context.set i32 0`: a state field set by `Scheduler`'s publishing, and a direct call of an import named `env.__wasm_get_stack_pointer` or `env.__wasm_set_stack_pointer` emitted as the two instructions of the spec's section 4.
- [ ] **Step 2:** Run `measure.py run --benchmark context-slots --runs 15` for times on the Mac, and count instructions with callgrind in an arm64 Linux container.
- [ ] **Step 3: Decide by the bars in Global Constraints.** Both hold: go on. One misses: repeat with the two slots stored in `ExecutionState` itself, copied out and in by the publishing. If that holds, change the spec's section 4 and Tasks 5 and 7 to it before going on. If it misses too: stop and bring the owner the numbers.
- [ ] **Step 4:** Post the numbers on #576, signed as the protocol says.

**Outcome (2026-12-30):** the slots live in `ExecutionState` itself (spec, section 4). `sin` and `malloc` + `free` hold; bare get and getset miss because of the back-edge poll, which Task 9 takes on. **The order is 4, 5, 7a, 6, 7b, 8, 9**, where 7a is Task 7's Instantiate and Contract tests with their implementation, and 7b its AsyncBuiltins test, Step 4 and Step 5: Task 6 makes components emit inline accesses, which need the state's slots filled.

### Task 4: Which imports qualify

**Files:**
- Create: `src/isoline/component/runtime/ContextSlotImports.hpp`, `ContextSlotImports.cpp`, `ContextSlotImports_test.cpp`
- Modify: `src/isoline/component/CMakeLists.txt` (the source beside `runtime/ComponentPlan.cpp`, and the header)

**Interfaces:**
- Consumes: `runtime::ContextSlotImport` (Task 2), `ComponentPlans`, the core module types validation found (`ValidatedComponent::coreModules`, for each import's names and order).
- Produces: `[[nodiscard]] std::vector<std::vector<isoline::runtime::ContextSlotImport>> contextSlotImportsOf(validate::ValidatedComponent const& validated, ComponentPlans const& plans);`, one list per module ordinal.

- [ ] **Step 1: Write the failing tests,** a table of component texts and expected lists:

| Case | Expected |
|---|---|
| `wit-component`'s wiring: built-ins exported from an inline core instance passed as `env` | get and set listed, with their function indices |
| all eight of get/set × i32/i64 × slot 0/1 | eight entries, ascending |
| two instantiations that bind alike | listed |
| two that differ in the slot; in the type; in one being an ordinary function | that import not listed, the agreeing one still listed |
| the module exported from its component | empty |
| the module passed to a nested component's instantiation | empty |
| the module defined outside and reached by `alias outer` | empty |
| the built-in reached through another core module's re-export | that import not listed |
| a module never instantiated | empty |

- [ ] **Step 2: Run** `isoline_component_test "ContextSlotImports.*"`. Expected: FAIL.
- [ ] **Step 3: Implement it** in one pass per plan: note which core function slots are context built-ins and which core instance slots are inline exports (`SynthesizeCoreInstance`), then intersect the bindings of every `InstantiateCore` of an ordinal. A module slot used by `ExportSlot`, `InstantiateComponent`, `SynthesizeInstance` or an `OuterSlot` alias empties its list. Work must stay linear in the plans' size; add a case with 10,000 instantiations.
- [ ] **Step 4: Run again** (PASS) **and commit:** `feat(component): find the imports always bound to a context slot (#576)`.

### Task 5: The compiler emits the access

**Files:**
- Modify: `src/isoline/compiler/ContextLayout.hpp`, `Compiler.{hpp,cpp}`, `CompiledCode.hpp`; `translation/Translator.{hpp,cpp}`; `intermediate/Operations.def`, `OperationMeaningsControl.def`; `arm64/Selection.def`, `arm64/StepRows.def`; `x86_64/Selection.def`, `x86_64/StepRows.def`
- Test: `ContextLayout_test.cpp`, `translation/Translator_test.cpp`, `intermediate/OperationMeanings_test.cpp`, both `StepInterpreter_test.cpp`

**Interfaces:**
- Consumes: `runtime::ContextSlotImport`.
- Produces: `std::array<uint64_t, runtime::ContextSlotCount> ExecutionState::contextSlots {};` as the last field, `ExecutionStateField::ContextSlots` as the last enumerator. `Compiler::compile(module, std::span<runtime::ContextSlotImport const> contextSlots)` and the overload with a sealer; `TranslationInput::contextSlots`; `std::vector<runtime::ContextSlotImport> CompiledCode::contextSlots`. Operations `ContextSlotGet32`, `ContextSlotGet64`, `ContextSlotSet32`, `ContextSlotSet64`, each with the slot as its one immediate.

- [ ] **Step 1: Write the failing tests.**
  - `ContextLayout_test.cpp`: the new golden row; every earlier row unchanged.
  - `Translator.contextSlotImportsAreNoCalls`: a module that calls two listed imports translates to one `ContextSlotGet32` and one `ContextSlotSet32`, no `CallImport`, and no countdown store for them. The same module with an empty list has the two `CallImport`.
  - `Translator.tailCallOfAContextSlotReturns`: `return_call` of a listed get becomes the access, then the function's ordinary return.
  - `Translator.accessesAreNotMergedAcrossCalls`: get, call, get gives two gets after optimization; get, set, get never returns the first get's value.
  - Meanings and steps on both architectures: all four operations in both slots. `Set32` stores 64 bits with a zero high half, and `Get32` yields the low 32.
- [ ] **Step 2: Run** `isoline_test "ContextLayout.*,Translator.*,X86_64Steps.*,Arm64Steps.*"`. Expected: FAIL.
- [ ] **Step 3: Implement it.** In `Translation::call()`, look the callee up in the list before anything is stored or reserved for a call. The step rows access `ContextSlots + 8 * slot` from the state register, in one memory instruction. `Set32` stores 64 bits: it zero-extends its operand's register first, unless `isZeroExtendedI32()` knows it is clean. `Get32` must yield a clean i32 also when the slot's high half is set; if it loads 64 bits, it must not join `AlwaysWWrittenI32Operations`. Each operation needs rows for both architectures, and those without a result an entry in `ResultlessStepRows`. Give the operations an effect class that calls, polls and each other order against, and no trap: they are neither safepoints nor fault sites. A list must name function imports of matching type (`Require`).
- [ ] **Step 4: Run again** (PASS), **then the cross-host goldens** (unchanged).
- [ ] **Step 5: Commit:** `feat(compiler): context slot imports compile to a load or a store (#576)`.

### Task 6: The list through loading, objects and caches

**Files:**
- Modify: `src/isoline/api/Engine.{hpp,cpp}`, `Module.{hpp,cpp}`, `ExecutionEngines.{hpp,cpp}`, `detail/PrecompiledCode.hpp`; `src/isoline/object/Sections.hpp`, `Structure.{hpp,cpp}`; `src/isoline/cache/CacheKey.{hpp,cpp}`, `Envelope.{hpp,cpp}`; `src/isoline/c/Cache.cpp`, `c/detail/Cache.hpp`, `c/Component.cpp`; `src/isoline/component/api/Component.{hpp,cpp}`; every `ICoreModuleLoader` the compiler then reports; `docs/embedding.md`, `docs/cache.md`
- Test: `api/Precompiled_test.cpp`, `object/Payload_test.cpp`, `object/Structure_test.cpp`, `cache/CacheKey_test.cpp`, `cache/Envelope_test.cpp`, `component/api/Component_test.cpp`, `c/Component_test.cpp`

**Interfaces:**
- Consumes: Task 4's `contextSlotImportsOf()`, Task 5's `Compiler::compile()` and `CompiledCode::contextSlots`.
- Produces:

```cpp
// api::Engine; the existing overloads mean an empty list
load(std::span<std::byte const> bytes, std::span<runtime::ContextSlotImport const> contextSlots, LoadCancellation const&) const noexcept;
precompileWithProof(std::span<std::byte const> bytes, std::span<runtime::ContextSlotImport const> contextSlots) const noexcept;
loadPrecompiled(…, CallerModuleBytes caller, std::span<runtime::ContextSlotImport const> contextSlots = {}) const noexcept; // each overload
std::span<runtime::ContextSlotImport const> api::Module::contextSlots() const& noexcept;
PrecompiledRefusal::ContextSlotsMismatch;
SectionId::ContextSlots;                                              // the last section
struct CoreModuleSource { Digest moduleHash; std::vector<runtime::ContextSlotImport> contextSlots {}; };
CacheKeyDomain = "isoline-cache-key-v2";  ObjectFormatVersion = 10;
// component::api
ICoreModuleLoader::load(CoreModuleKey key, std::span<std::byte const> bytes, std::span<isoline::runtime::ContextSlotImport const> contextSlots) noexcept;
struct CoreModuleContextSlotsMismatch { uint32_t ordinal; };          // a ComponentLoadError alternative
```

- [ ] **Step 1: Write the failing tests.**
  - `CacheKey.contextSlotsChangeTheKey`: the empty list, one entry, and that entry with another function, slot, width or direction all give different keys.
  - `Envelope.contextSlotsRoundTrip`, and a list out of order, repeated or longer than the bytes left is refused.
  - `Payload.contextSlotsRoundTrip`; `Structure.refusesContextSlotsOfNoFunctionImport`, also for an import of another type.
  - `Precompiled.anotherContextSlotListIsRefused`: `ContextSlotsMismatch` for an object with a list loaded without one, and the reverse.
  - `Component.loaderGetsTheContextSlotImports`; `Component.refusesAModuleOfAnotherContextSlotList`, with a loader that ignores the list and one that changes it.
  - `Component.sameModuleWiredTwoWaysThroughTheCache` in `c/Component_test.cpp`: one module's bytes loaded alone, in a component that binds the built-ins and in one that binds ordinary functions, twice each, through one `isoline_cache_t`: three entries, the second round all hits, each result right.
- [ ] **Step 2: Run** `isoline_test "Payload.*,Structure.*,Precompiled.*"`, `isoline_cache_test "CacheKey.*,Envelope.*"`, `isoline_component_test "Component.*"` and `isoline_c_test "Component.*"`. Expected: FAIL.
- [ ] **Step 3: Implement it.** `Component::load()` calls `buildPlans()` and `contextSlotImportsOf()` before `loadCoreModules()`, which compares `loaded->contextSlots()` with what it passed, after the engine check. `CachedCoreModuleLoader` passes the list into `loadCached()`, which puts it in the `CoreModuleSource`. An `EmbeddedCoreModuleSource` needs no list: the component's hash and the build fix it, and `loadPrecompiled()` compares the recorded one. An engine that does not compile only records the list.
- [ ] **Step 4: Run again** (PASS); `ctest --preset macos-clang -L unit`.
- [ ] **Step 5: Document it:** `docs/embedding.md` (a loader passes the list on and keys by it; the checklist's bullet too), `docs/cache.md` (key and object format).
- [ ] **Step 6: Commit:** `feat(cache)!: compiled core modules record and are keyed by their context slot imports (#576)`.

### Task 7: Binding it at run time

**Files:**
- Modify: `src/isoline/runtime/ModuleCode.hpp`, `Instantiate.{hpp,cpp}`; `src/isoline/execution/CompiledExecutor.{hpp,cpp}`, `CompiledModuleCode`; `src/isoline/api/Store.cpp`
- Test: `runtime/Instantiate_test.cpp`, `execution/CompiledExecutor_test.cpp`, `component/runtime/AsyncBuiltins_test.cpp`, `component/api/Component_test.cpp`

**Interfaces:**
- Consumes: `CompiledCode::contextSlots`, `FunctionInstance::contextSlot`, `Store::contextSlots()`, `ExecutionState::contextSlots`.
- Produces: `virtual std::span<ContextSlotImport const> ModuleCode::contextSlots() const noexcept` (empty by default); `LinkErrorCode::ContextSlotMismatch`, its message `"context slot import bound to another function"`; `virtual void ICodeExecutor::contextSlotsChanged(Store&, uint64_t* slots) noexcept {}`.

- [ ] **Step 1: Write the failing tests.**
  - `Instantiate.refusesAContextSlotImportBoundOtherwise`: code that lists get i32 0, given an ordinary host function, a module function, get i32 1, get i64 0 and set i32 0: `ContextSlotMismatch` at that import's index each time, and nothing allocated. Given the right one: it instantiates.
  - `Contract.stateFollowsTheStoresContextSlots`: slots set before the executor's first use and changed after it are both what generated code reads.
  - `Contract.unboundExecutorWritesTheSlotsBack`: slots changed by generated code are in the thread's storage after the executor is unbound or destroyed before its store.
  - `AsyncBuiltins.inlineAndHostPathsShareTheSlots`: one component reads and writes the same slot by direct calls and through a table, in both orders, i32 and i64, high half included.
- [ ] **Step 2: Run** `isoline_test "Instantiate.*,Contract.*"` and `isoline_component_test "AsyncBuiltins.*"`. Expected: FAIL.
- [ ] **Step 3: Implement it.** `instantiate()` checks the list once the imports are resolved, before `admitModule()`. The core store's publishing tells the executor through `contextSlotsChanged()`; the compiled executor, if it has a binding, copies the state's slots out to the old thread's storage and the new thread's in. `StoreBinding`'s constructor copies the current ones in, its end copies them out. `callContextSlot()` must reach the live copy in every engine. The old thread's storage must be alive at each publish: check every place where a thread ends. `Store::addFunction` checks that a context slot function has the type its access needs. A store's built-ins read that store's own slots, so one made for another store needs no check of its own (this replaces the spec's "of this store").
- [ ] **Step 4: Run again** (PASS), **then every thread test of Task 2,** which now runs inline code on the compiled engine.
- [ ] **Step 5: Prove that no call is left.** `Component.contextSlotAccessesLeaveNoCall` loads a component of the `wit-component` wiring whose one function gets, sets and returns, and asserts on its core module's compiled code that the function has no call site and no host-call path. (`isoline_inspect` reads core modules only, and loads them with an empty list, so it cannot show this.)
- [ ] **Step 6: Commit:** `perf(component): compiled code reads and writes context slots inline (#576)`.

### Task 8: Prove it and land it

**Files:** Modify `benchmarks/component/measure.py`, `baseline-instructions.json`, `docs/performance.md`, `docs/compiler.md`, `docs/design/component-model.md`, and the spec's status line.

- [ ] **Step 1:** Run `measure.py run --benchmark context-slots --runs 15` on the Mac. For x86-64, label the pull request `needs:x86-64`, with the head's SHA and that command.
- [ ] **Step 2:** Enforce the `sin` and `malloc` + `free` bars in `check` and pin the instruction counts. The get and getset bars stay reported until Task 9. Also time a loop of thread switches before and after, since each now copies the slots.
- [ ] **Step 3:** Write the results into `docs/performance.md`, and the operation and state field into `docs/compiler.md`.
- [ ] **Step 4:** Run the sanitizer lanes on the component areas (ASan + UBSan, and TSan for `AsyncThreads.*`), the cross-host goldens, `x86_64` tests under Rosetta, and the pre-push gates. List in the pull request anything not run.
- [ ] **Step 5: Commit** `docs(performance): context slots measured inline (#576)`, push, and open the pull request with "Part of #576".
- [ ] **Step 6:** File the follow-up issue on Isoline's core-module code for `sin` and `malloc` (11.8 against Wasmtime's 7.7 ns, 16.7 against about 7.7), with the commands that measured them.

---

# Pull request 3: the back-edge poll (branch `perf/576-back-edge-poll`, from pull request 2's head)

### Task 9: A loop's poll costs no more than Wasmtime's

The owner asked for the best performance possible (2026-12-30), so the get and getset bars stay. This task changes the code of every loop, core modules included, so it moves the cross-host goldens on purpose.

- [ ] **Step 1: Design.** Compare ways to spend at most 3 instructions a back edge on both architectures (`compiler/translation/BackEdgePolls.hpp`, `Translation::backEdge()`), each with its cost and its effect on step counts and interruption latency. Prototype the best, time it on the context-slots loops and on the core benchmarks, and write it down in `docs/superpowers/specs/`.
- [ ] **Step 2: Hold the contract.** Step totals, the step at which a limit traps, interruption from another thread, poll observers and all engines' agreement stay exactly as they are, proved by the existing tests and new ones for whatever the design touches.
- [ ] **Step 3: Implement it on both architectures,** regenerate the goldens, enforce the get and getset bars in `check`, and pin the counts. A miss goes to the owner with its numbers.
- [ ] **Step 4:** Run Task 8 Step 4's gates and open the pull request with "Closes #576".

**Outcome (2026-12-30):** a tie with Wasmtime on arm64, not a win (`docs/performance.md`), so the bars of get and getset are "no more
instructions" and "at most its time plus the measured spread" (`docs/superpowers/specs/2026-12-30-back-edge-poll-design.md`).
