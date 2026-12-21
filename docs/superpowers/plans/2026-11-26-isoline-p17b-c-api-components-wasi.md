# Isoline P17b: the C API for components, async and WASI 0.3 — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Extend P17a's `isoline_c` with the parts of `isoline.h` that no standard C API covers:
components (load, link, host interfaces and resources, values, calls), component-model async driven
from C without coroutines, and the WASI 0.3 host (local packages and the network). It keeps P17a's
ABI, error, re-entrancy and lint rules.

**Split.** This is the second half of roadmap row P17. P17a
(`…/plans/2026-11-26-isoline-p17a-c-api-core.md`, 24 tasks in two units) has merged first. This plan
has 14 tasks.

**Architecture:** New headers under `src/isoline/c/`:
- `component.h`: components, linker, WIT host interfaces, store, instance, functions, resources.
- `component_value.h`: a streaming value builder and value reader over P11's `canonical::Values`.
- `executor.h` and `async.h`: executors, calls in flight, pending host calls, byte streams.
- `wasi.h`: grants, WASI host, command runs, network policy.

Each is a thin owner of the C++ object it wraps. Async reaches C by a **completion callback and a
call handle** over an **executor the embedder drives**: P12's `PumpedExecutor`, woken through a
**built-in pollable wake handle** (and optionally a C callback), or an event-loop executor that owns a
`core::net::EventLoop` and runs bounded turns. Isoline still creates no thread.

**Tech Stack:** as P17a; plus P11/P12 (`isoline::component`), P14a/P14b (`isoline::wit`, `isoline::wasi`),
core-cpp's `core::net::EventLoop`.

**Spec:** `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`
(§5 component and WASI rows, §7 limits, §9 concurrency model: "async components are driven by an
embedder-supplied `core::net::EventLoop` … Isoline creates no threads implicitly", §13 default grants)
**Wraps:**
- P11 `…/plans/2026-11-26-isoline-p11-component-model.md`: `Component::load`, `ComponentConfig`,
  `ComponentLimits`/`ComponentLimit`, `Linker`, `ComponentStore`, `ComponentInstance::call`,
  `IHostComponentFunction`, `HostResourceType`, `IHostResourceDestructor`,
  `canonical::{Values, ValueView, ValueBuilder}`, `ComponentCallError`.
- P12 `…/plans/2026-11-26-isoline-p12-component-async.md`: `ComponentStore::createConcurrent`,
  `ConcurrencyServices`, `ComponentInstance::callAsync`, `quiescent()`, `PumpedExecutor`,
  `CallbackInterruptWake`, `LoopInterruptWake`, `ISynchronousDrive`, `ICompletionHostComponentFunction`,
  `IPendingHostCall::{results, complete, completeStaged, fail, stopToken}`, `HostStreamReader::readBytes`,
  `HostStreamWriter::writeBytes`.
- P14a `…/plans/2026-11-26-isoline-p14a-wit-and-wasi-local.md`: `wit::resolve`, `PackageSource`,
  `Resolve::findInterface`, `Interface::functions`, `component::ComponentTypeBuilder::{type, function}`,
  `WasiServices`, `WasiLimits`, `Grants`, `DirectoryGrant`, `EnvironmentVariable`, `TerminalPresence`,
  `WasiContext::create`, `WasiSetupError`, `WasiHost::define`, `ExitRequest`, `cli::run::Exports::bind`,
  `GuestExitRows`.
- P14b `…/plans/2026-11-26-isoline-p14b-wasi-network.md`: `policy::{NetworkPolicy, parseNetworkRule,
  NetworkOperation, LookupRule, makePolicedSocketFactory, makePolicedResolver}`, `WasiHttpServices`,
  `WasiHttp::{define, defineHandler}`, `ComponentHttpHandler`.

  P14a and P14b are still in review; every name above exists in their current drafts (re-read
  2026-11-26, 23:45). That re-read moved one seam: P14b's network policy lives in the `WasiServices`
  of one `WasiHost` ("Grants has none"), and `ComponentHttpHandler` makes a store per request through an
  `IRequestStoreFactory`; so network rules are WASI **host options**, not grants, and serving takes a
  component rather than one store (D8, Task 12). If review renames a seam again, the consuming task
  follows the rename; it does not invent a replacement.

**Checklist:** `…/plans/isoline-brief-checklist.md`

## Global Constraints

Every Global Constraint of P17a applies unchanged: names (with M11's documented exception), C-only
headers, `ISOLINE_NOEXCEPT` and the one-`boundary`-call shape, error values (and M13's exception),
exports and library names, opaque keyed options, bounded input, no threads, the clang-tidy
configuration, build command, lighter gates, capped memory tests, no test code in the library,
commits, vendored code. In addition:

- Worktree `~/projects/isoline-p17b`, branch `feature/c-api-components`, cut from `origin/master`
  **after P17a, P12, P14a and P14b merge**.
- **No coroutine, `Task`, `std::function` or C++ type in a header.** Every C++ awaitable is reached
  through a call handle and a completion callback (P12 D11).
- **Callbacks run only inside an executor drive call** (`isoline_executor_run_ready`,
  `isoline_executor_run`, `isoline_call_wait`, `isoline_component_store_quiescent`) or inside a
  synchronous call the embedder made, never on a thread the embedder did not hand over. The one
  exception is the optional C wake callback (D1), documented as any-thread.
- **Component values never recurse.** Building and reading are flat, index-addressed walks over P11's
  arena, bounded by `ComponentLimits` and the store's live-bytes budget.
- **WASI grants are capabilities.** Nothing is granted beyond spec §13's `run` defaults (arguments,
  stdio, clocks, randomness) unless given.
- **Rows, not edits.** `ErrorCodeRows` gains rows 31 and up, `TrapRows` and `ReentrancyRows` gain rows,
  `PreconditionRows` gains every site `c-api-require-reach` finds, and the API-sequence fuzzer's
  `OperationRows` gains one row per new entry family. Every new struct gets `layout.def` rows and every
  new symbol an `exported-symbols.txt` line.
- **ABI minor:** P17a D8's one rule. If a release was tagged after P17a, the first P17b task that adds
  a symbol bumps `ISOLINE_ABI_VERSION_MINOR`; otherwise P17b ships in P17a's minor.
- **Gates:** **GCC + coverage** on Tasks 3, 6, 9, 12 and 14; `clang-tsan` on every `[threading]` task;
  **wine/qemu** where marked.

## Review Focus

1. **A C completion that races store teardown.** An async host call completed from another thread
   after the store was deleted, a call handle deleted before its completion ran, `isoline_call_cancel`
   from another thread during a run, and a pending-call reference released while another thread
   completes it: each is a no-op or a defined outcome, never a use-after-free. Tests: Task 7
   `pending.completeAfterStoreDeleteIsNoOp`, `pending.releaseRacesCompletion`, Task 6
   `call.handleDeletedBeforeCompletion`, `call.cancelFromOtherThread` (ASan, TSan).
2. **A hostile component value cannot blow the host stack or heap.** A guest result of 10⁵ nested
   options, a string of 2³² claimed code units, and `begin(UINT32_MAX)` for a list are refused by the
   existing limits; nothing recurses or allocates the claimed size. Tests: Task 2
   `ValueBuilder.lyingCountRefused`, Task 3 `values.deepNestingReadsIteratively` (capped).
3. **The interrupt reaches an idle async store without running embedder code.** If every task waits on
   a host future that never completes, `isoline_interrupt_handle_interrupt` from another thread (or a
   signal handler) makes the executor's built-in wake handle readable, and the next drive completes
   every call as `INTERRUPTED`. Test: Task 5 `executor.interruptWakesIdleStore`.
4. **Re-entrant calls from callbacks.** A completion callback, sync host callback, async start callback
   or destroy callback that deletes its store or executor, drives again, or calls synchronously, gets
   its table row: deferred, refused with a code, or allowed. Never `Require`. Test: Task 8
   `reentrancy.everyComponentRowBehaves`.
5. **WASI escapes through the C grant surface.** A preopen `"../"`, a symlinked guest path, a rule
   `"*:*"` given for `connect` when only `bind` was meant, a host with no network rules, and a missing
   grants object all reach P14's capability model unchanged, deny-by-default. Tests: Task 10 `wasi.defaultGrantsAreSpec13`,
   `wasi.dotDotPreopenStaysBeneath`, Task 12 `wasiNetwork.ruleOperationIsExplicit`.
6. **Driving without progress.** `isoline_executor_run(executor, timeout)` with no live work, and
   `isoline_call_wait` on a call whose host future never completes, each return within their timeout,
   on both executor kinds, without spinning. Tests: Task 5 `executor.runReturnsAtTimeout`, Task 6
   `call.waitTimesOutOnPumped`, `call.waitTimesOutOnEventLoop`.

---

## Decisions

- **D1 Executors: two kinds under one handle type (I10).**
  - **Pumped** (`isoline_executor_new_pumped(options)`) wraps P12's `PumpedExecutor`. Its wake is a
    C-layer `WakeTrampoline` that P12's `WakeCallback` calls. The trampoline always signals the
    executor's **built-in wake handle** (eventfd on Linux, a non-blocking pipe on other POSIX systems, a
    manual-reset event on Windows, selected by CMake) and a C-layer condition variable (for timed
    waits); if the embedder gave a C wake callback, it calls that too. The handle serves asyncio
    `loop.add_reader`, a Go `os.File`, tokio `AsyncFd` and `WaitForMultipleObjects`;
    `isoline_executor_run_ready` drains it.
  - **The interrupt never runs embedder code.** For a pumped executor the interrupt wake is a
    `CallbackInterruptWake` whose callback signals only the built-in handle (a `write` to an eventfd or
    pipe is async-signal-safe; on Windows `SetEvent` from another thread, where there are no signals).
    So P17a's promise holds: `isoline_interrupt_handle_interrupt` stays wait-free and signal-safe.
  - The optional C wake callback has a **context finalizer**, run once when the executor is actually
    destroyed (after its last store, so after the last wake). It runs on any thread and must not call
    into Isoline except `isoline_executor_*` wake-safe queries.
  - **Event-loop** (`isoline_executor_new_event_loop()`) owns a `core::net::EventLoop`
    (`core::net::makeDefaultBackend()`) and a `LoopInterruptWake`. `isoline_executor_run(executor,
    timeout, &outcome)` runs turns until no work is ready or the timeout passes. WASI needs it (P14's
    `WasiServices` take an `EventLoop&`); WASI on a pumped executor is `EXECUTOR_KIND`. It exposes **no
    pollable handle** (an IOCP port cannot be waited on, and core-cpp exposes no backend descriptor):
    a foreign event loop dedicates one thread to it and marshals store calls there. `docs/c-api.md`
    shows this pattern, and Task 13's Python smoke uses it.
  - **Owner thread.** An executor and its stores are bound to the thread that drives them **while any
    task is live** (P12 D5); the binding ends when every store is quiescent, and the next drive may
    come from another thread. A drive or store call from another thread while bound is refused with
    `WRONG_THREAD`; a drive while another drive runs is `REENTRANT_CALL` or `WRONG_THREAD`. Go needs
    `runtime.LockOSThread`, tokio a `LocalSet` or pinned task (documented).
  - **Drives report the same way (M10):** `isoline_executor_run_ready` and `isoline_executor_run`
    return `isoline_error_t*` and write `isoline_drive_outcome_t` (`IDLE`, `WORK_REMAINS`, `TIMED_OUT`)
    and the items run; `isoline_call_wait` returns NULL on timeout too and writes the call's state.
    A timeout is never an error.
  - **Timed waits on a pumped executor:** `isoline_call_wait` and `isoline_component_store_quiescent`
    alternate `runReady` with a wait on the trampoline's condition variable until the deadline (P12's
    `driveUntil` has no timeout and returns `NothingToRun`; the C layer does not use it for waits).
  - Executors are reference-counted by their stores: `isoline_executor_delete` with live stores defers
    destruction until the last of them is deleted, then reclaims every bridge frame never drained.
  - The rejected alternative was C embedders implementing an `IExecutor` vtable: it would export
    `coroutine_handle` semantics (resume-once, thread affinity) into C, which no binding can honour.
- **D2 Synchronous component calls** on a concurrent store block through P12's `ISynchronousDrive`,
  which is the executor itself. A store made without an executor is synchronous-only: async-typed
  exports there are refused with `REQUIRES_ASYNC` (P12 `RequiresAsync`), and the store stays live.
- **D3 Component values are a builder and a reader over P11's flat arena, not a tagged-union tree.**
  Wasmtime's `wasmtime_component_val_t` is a recursive owned union; P11's `Values` is a flat,
  budget-charged node array, and mapping one to the other would add an allocation per node and a
  recursion. `isoline_component_value_builder_t` (`scalar`, `string`, `begin`/`end`, `resource`,
  `finish`) and `isoline_component_values_t` (owned). The reader is `isoline_component_value_t`, an
  8-byte `{values slot, node}` value; kind, scalar, string, child count, first child, next sibling,
  case index and flags are read without allocation. Kind constants come from
  `ComponentValueKindRows`. The builder walks the expected type, refusing each wrong step as it is
  made; if P11's `ValueBuilder` reports some mismatches only at `finish` (review assumption 5, checked
  in Task 2), the C layer checks those steps against the type walk itself.
- **D4 Host functions and pending calls (I11).** A WIT interface binds each function to a sync callback
  (over `IHostComponentFunction`) or an async start callback (over `ICompletionHostComponentFunction`).
  - The start callback receives a **reference-counted** `isoline_pending_host_call_t*`: one reference,
    which the callee releases with `isoline_pending_host_call_release`. `isoline_pending_host_call_copy`
    adds a reference, so a worker thread holds its own. The C object (and its "completed once" atomic)
    lives until the last reference is released, so a release on one thread can never free a handle that
    another thread is completing.
  - `isoline_pending_host_call_results` and `_complete` run on the executor thread only;
    `_complete_staged`, `_fail` and `_is_cancelled` on any thread (they submit to the executor, P12
    `completeStaged`/`fail`). A second completion is `INVALID_ARGUMENT`; a completion after store
    teardown is a no-op (P12 D10); the last release without a completion fails the guest's subtask with
    `HostFailure`.
- **D5 Host resources:** `isoline_component_resource_type_new(name, destroy, context, finalizer)` wraps
  `HostResourceType` + an `IHostResourceDestructor` calling `destroy(context, representation)`. Copies of
  one C handle share the identity token (P11 `hostResourceIdentityShared`). `isoline_component_new_own`
  wraps `HostComponentContext::newOwn`.
- **D6 Errors.** `ComponentCallError` maps to a `wasm_trap_t` whose `isoline_trap_failure` gains
  `LOCKED_DOWN`, `CANCELLED`, `REQUIRES_ASYNC`, `NO_EXECUTOR` and `STORE_DELETED` (rows appended). Load,
  link, WIT and instantiate errors are `isoline_error_t`. New codes, from 31 up:
  `COMPONENT_DECODE` 31, `COMPONENT_VALIDATION` 32, `CORE_MODULE_LOAD` 33, `UNSATISFIED_IMPORT` 34,
  `IMPORT_TYPE_MISMATCH` 35, `FOREIGN_INSTANCE` 36, `INSTANTIATION_FAILURE` 37, `VALUE_TYPE_MISMATCH` 38,
  `VALUE_BUDGET_EXCEEDED` 39, `REQUIRES_ASYNC` 40, `EXECUTOR_KIND` 41, `CONCURRENCY_SETUP` 42,
  `WASI_SETUP` 43, `NOT_A_COMMAND` 44, `NETWORK_RULE` 45, `WRONG_THREAD` 46, `WIT` 47. There is no
  `TIMED_OUT` code (D1). Each C++ alternative gets one row with P17a's completeness checks.
- **D7 Threading and re-entrancy (C4).**
  - Components, linkers, WIT interfaces, resource types and executors may be shared across threads, as
    their C++ types are. A component store and its instances are one unit, bound per D1.
  - The C wake callback, `isoline_call_cancel`, `_complete_staged`, `_fail`, `_is_cancelled`,
    `_copy`, `_release` and the interrupt may be called from any thread. Completion callbacks run on
    the driving thread.
  - `ReentrancyRows` (P17a D7) gains one row per call made from inside a completion callback, a sync
    host callback, an async start callback, a resource destroy callback or a stdio callback:

| Call, on the store or executor being driven | Outcome |
|---|---|
| `isoline_component_store_delete` | deferred to the end of the outermost drive; its in-flight calls end as below |
| `isoline_executor_delete` | deferred to the end of the outermost drive, then until its last store |
| `isoline_executor_run_ready`, `isoline_executor_run`, `isoline_call_wait`, `isoline_component_store_quiescent` | refused: `REENTRANT_CALL` (no nested drive) |
| `isoline_component_func_call` on a concurrent store | refused: `REENTRANT_CALL` (a sync call would drive) |
| `isoline_component_func_call` on a sync-only store, from its sync host callback | allowed; the component model's may-enter rule decides (a trap if not) |
| `isoline_component_func_call_async`, `isoline_call_cancel`, `isoline_call_state`, `isoline_call_take_results`, `isoline_call_delete` | allowed (a submit; runs on a later turn) |
| pending-call `results`/`complete`/`complete_staged`/`fail`/`copy`/`release` | allowed |
| `isoline_component_instantiate`, `isoline_component_store_new*` on the same executor | refused: `REENTRANT_CALL` |
| value builders and readers, `isoline_interrupt_handle_*` | allowed |
| any call on a store from a callback run by that store's teardown | refused: `STORE_DELETED` |

  - **In-flight calls at store deletion:** each ends `FAILED` with a `STORE_DELETED` trap; its completion
    runs at the next drive of the executor (or is reclaimed by `isoline_executor_delete`).
- **D8 WASI services from C.** `isoline_wasi_host_new(executor, options)` builds `WasiServices` from the
  event-loop executor's loop, plus: its inline blocking executor (spec §9: blocking file I/O runs on the
  driving thread; a pool is a later option key), the native file system, system and insecure random
  sources, the wall clock, terminal presence, and stdio.
  - **Options are opaque and keyed:** `isoline_wasi_options_set_limit(options, isoline_wasi_limit_t, value)`
    over `CWasiLimitRows` (one row per `WasiLimits` field, completeness checked by a field-count test),
    and per-stream stdio modes `NULL`, `INHERIT`, `CALLBACK`.
  - **Stdio callbacks (M10)** run on the driving thread and must not block. `read_input` returns an
    `isoline_stdio_read_t` (`DATA` with a length, `END`, `WOULD_BLOCK`, `ERROR`); after `WOULD_BLOCK`
    the C layer parks the guest's read until `isoline_wasi_host_input_ready(host)` (any thread; wakes
    the executor). `ERROR` becomes the stream's `last-operation-failed`.
  - Grants are an `isoline_wasi_grants_t` built by appending (arguments, environment variables,
    directory grants with access, initial working directory), each bounded by `WasiLimits` at
    `WasiContext::create`. Paths are UTF-8 (`u8string`, P17a M9).
  - **The network policy is per WASI host** (P14b: it lives in the host's `WasiServices`): network
    rules are `(operation, text)` pairs added to the WASI options and given to `parseNetworkRule`;
    lookup rules are names. A host with no rules denies everything.
- **D9 WIT host interfaces (I12).** The unit a C host defines is a **WIT interface in a complete WIT
  package document** the host supplies, e.g.
  `package local:host; interface api { resource counter; add: func(a: u32, b: u32) -> u32; }`.
  - `isoline_component_interface_new(wit, length, interface_name, …)` resolves the text alone with P14a's
    `wit::resolve` (one `PackageSource`, default gates); a `use` of another package is refused (`WIT`,
    "use of an external package"; later an option key). Records, variants, enums, flags and resources
    are named in the text as in any WIT.
  - Every function is then bound by name to a callback (sync or async), and every `resource` by name to
    an `isoline_component_resource_type_t`; `isoline_component_linker_define_interface` refuses an
    interface with an unbound item (`WIT`, naming it) and builds each function type with
    `ComponentTypeBuilder::function(FunctionId)`.
  - Because the host's own text is what P14a parses (no synthetic wrapper), error positions are the
    host's: `isoline_error_source_position(error, &line, &column)` (1-based, bytes).
  - Rejected: bare `func(...)` signature strings (P14a resolves packages, not signatures; a bare
    signature cannot name records or the host's resource types; positions would need remapping).

## File structure

```
src/isoline/c/
  component.h  component_value.h  executor.h  async.h  wasi.h      (pure C, linted as P17a D9)
  Component.cpp  ComponentInterface.cpp  ComponentLinker.cpp  ComponentStore.cpp  ComponentValue.cpp
  Executor.cpp  WakeHandle{Linux,Posix,Windows}.cpp (CMake-selected)  AsyncCall.cpp  PendingHostCall.cpp
  ComponentStreams.cpp  Wasi.cpp  WasiNetwork.cpp
  detail/ComponentHandles.hpp  detail/ComponentValueKindRows.hpp  detail/WakeTrampoline.hpp/.cpp
  detail/CompletionBridge.hpp/.cpp  detail/CWasiLimitRows.hpp
tests/c/  component_test.c  component_call_test.c  interface_test.c  executor_test.c  async_test.c
          pending_test.c  reentrancy_component_test.c  streams_test.c  wasi_test.c  wasi_command_test.c
          wasi_network_test.c  ValueBuilder_test.cpp  data/components/*.wasm (+ .wat)
tests/c/examples-isoline/  component_hello.c  async_host.c  wasi_command.c   (Isoline's own C examples)
tests/c/bindings/python/smoke_component.py
```

---

### Task 1: Loading components and their types

**Files:** Create `src/isoline/c/{component.h, Component.cpp, detail/ComponentHandles.hpp}`, `tests/c/component_test.c`, `tests/c/data/components/{hello.wat, two-exports.wat}` (+ `.wasm`)

**Interfaces:**
- Consumes: P11 `Component::load(engine, bytes, ComponentConfig, ICoreModuleLoader&, ICoreModuleValidator&)`, `EngineCoreModuleLoader`; P17a `isoline_cache_t`.
```c
typedef struct isoline_component_t isoline_component_t;
typedef struct isoline_component_options_t isoline_component_options_t;   /* opaque, keyed */
typedef uint32_t isoline_component_feature_t;   /* stable numbers from CComponentFeatureRows */
typedef uint32_t isoline_component_limit_t;     /* stable numbers over ComponentLimit rows */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_options_new(isoline_component_options_t** out_options);  /* wasi03() features */
ISOLINE_API void ISOLINE_CALL isoline_component_options_delete(isoline_component_options_t* options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_options_set_feature(isoline_component_options_t* options,
  isoline_component_feature_t feature, isoline_feature_state_t state);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_options_set_limit(isoline_component_options_t* options,
  isoline_component_limit_t limit, uint64_t value);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_options_set_cache(isoline_component_options_t* options, isoline_cache_t* cache);  /* borrowed; outlives users */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_new(wasm_engine_t* engine, const isoline_component_options_t* options,
  const uint8_t* bytes, size_t size, isoline_component_t** out_component);
ISOLINE_API void ISOLINE_CALL isoline_component_delete(isoline_component_t* component);
ISOLINE_API size_t ISOLINE_CALL isoline_component_import_count(const isoline_component_t* component);
ISOLINE_API size_t ISOLINE_CALL isoline_component_export_count(const isoline_component_t* component);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_import_name(const isoline_component_t* component, size_t index, const char** out_name, size_t* out_length);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_export_name(const isoline_component_t* component, size_t index, const char** out_name, size_t* out_length);
ISOLINE_API void ISOLINE_CALL isoline_component_hash(const isoline_component_t* component, uint8_t out_hash[32]);
```
  The cache adapter is an `ICoreModuleLoader` over P17a's single cached-load path; a cache failure falls
  back to an uncached load, as P14a's `run` does.
- [ ] **Step 1: Failing tests:** `component.loadDescribesExports` (export 0 `"hello"`);
  `component.decodeErrorIsComponentDecode` (code 31); `component.coreModuleErrorCarriesOrdinal`
  (`core module 1`); `component.indexPastEndRefused`; `component.throughCacheHitsSecondTime` (compiled
  rows); `component.sharedAcrossThreads` (`[threading]`); `component.hostileSizeRefused` (label `memory`,
  capped: 3 GiB over a 1-byte buffer → refused by `ComponentLimit::ComponentBytes` before it reads);
  `component.unknownOptionKeyRefused`.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: bypass the size
  check → ASan out-of-bounds read in `hostileSizeRefused`.
- [ ] **Step 5: Commit** `feat(c): load components and describe their imports and exports`.

---

### Task 2: Component values — builder and reader, unit-tested in C++ first

**Files:** Create `src/isoline/c/{component_value.h, ComponentValue.cpp, detail/ComponentValueKindRows.hpp}`, `tests/c/ValueBuilder_test.cpp`; modify `abi/layout.def` (`isoline_component_value_t`)

**Interfaces:**
- Consumes: P11 `canonical::{Values, ValueView, ValueBuilder, StringEncoding, ResourceValue, Ownership}`, `types::ValueKind`, `types::TypeArena`.
```c
typedef uint8_t isoline_component_value_kind_t;   /* one constant per types::ValueKind, ComponentValueKindRows */
typedef struct isoline_component_values_t isoline_component_values_t;             /* owned, charged to its store */
typedef struct isoline_component_value_t { uint32_t values_slot; uint32_t node; } isoline_component_value_t;  /* borrowed view, 8 bytes */
typedef struct isoline_component_value_builder_t isoline_component_value_builder_t;  /* borrowed from its call */
ISOLINE_API size_t ISOLINE_CALL isoline_component_values_count(const isoline_component_values_t* values);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_values_root(const isoline_component_values_t* values, size_t index, isoline_component_value_t* out_value);
ISOLINE_API isoline_component_value_kind_t ISOLINE_CALL isoline_component_value_kind(const isoline_component_values_t* values, isoline_component_value_t value);
ISOLINE_API uint64_t ISOLINE_CALL isoline_component_value_scalar_bits(const isoline_component_values_t* values, isoline_component_value_t value);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_string_utf8(const isoline_component_values_t* values,
  isoline_component_value_t value, wasm_byte_vec_t* out_utf8);   /* transcodes Utf16/Latin1 */
ISOLINE_API uint32_t ISOLINE_CALL isoline_component_value_child_count(const isoline_component_values_t* values, isoline_component_value_t value);
ISOLINE_API bool ISOLINE_CALL isoline_component_value_first_child(const isoline_component_values_t* values, isoline_component_value_t value, isoline_component_value_t* out_child);
ISOLINE_API bool ISOLINE_CALL isoline_component_value_next_sibling(const isoline_component_values_t* values, isoline_component_value_t value, isoline_component_value_t* out_sibling);
ISOLINE_API uint32_t ISOLINE_CALL isoline_component_value_case_index(const isoline_component_values_t* values, isoline_component_value_t value);
ISOLINE_API uint32_t ISOLINE_CALL isoline_component_value_flag_bits(const isoline_component_values_t* values, isoline_component_value_t value);
ISOLINE_API void ISOLINE_CALL isoline_component_values_delete(isoline_component_values_t* values);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_scalar(isoline_component_value_builder_t* builder, uint64_t bits);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_string(isoline_component_value_builder_t* builder, const char* utf8, size_t length);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_begin(isoline_component_value_builder_t* builder, uint32_t case_index_or_count);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_end(isoline_component_value_builder_t* builder);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_resource(isoline_component_value_builder_t* builder, uint32_t handle);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_value_builder_finish(isoline_component_value_builder_t* builder, isoline_component_values_t** out_values);
```
  A wrong kind at a position is `VALUE_TYPE_MISMATCH` with the path as message; a count is charged
  before anything grows, so a lying count is `VALUE_BUDGET_EXCEEDED`; each step is checked as it is made
  (D3). The C tests that need a component call come in Task 3; here the builder and reader are tested
  in C++ over a `TypeArena` and a `Values` built directly, through the C entry points.
- [ ] **Step 1: Failing tests** (`ValueBuilder_test.cpp`, linked against `isoline_c_static`):
  `ValueBuilder.everyKindRoundTrips` (one row per `ComponentValueKindRows` entry);
  `ValueBuilder.lyingCountRefused` (label `memory`, capped: `begin(UINT32_MAX)` for a list →
  `VALUE_BUDGET_EXCEEDED`, peak RSS below 64 MiB); `ValueBuilder.wrongKindNamesPath`;
  `ValueBuilder.mismatchReportedAtTheStep` (settles assumption 5: the error comes from the step, not
  from `finish`); `ValueReader.utf16StringTranscoded`; `values.viewLayout` (8 bytes; wine, qemu).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine, qemu.
- [ ] **Step 5: Commit** `feat(c): build and read component values without recursion`.

---

### Task 3: Component stores, instances and synchronous calls — GCC + coverage

**Files:** Create `src/isoline/c/{ComponentLinker.cpp, ComponentStore.cpp}`, `tests/c/component_call_test.c`, `tests/c/data/components/{echo.wat, nested.wat}`; modify `component.h`, `func.h` (call-failure rows), `detail/ErrorRows.*`, `detail/TrapRows.hpp`

**Interfaces:**
- Consumes: P11 `Linker`, `ComponentStore(engine, allocator, config, observer)`, `instantiate(component, linker)`, `ComponentInstance::{function, call, argumentsFor}`, `interrupter()`, `isLockedDown()`; P17a `StoreContext`/`EntryGuard` pattern.
```c
typedef struct isoline_component_linker_t isoline_component_linker_t;
typedef struct isoline_component_store_t isoline_component_store_t;
typedef struct isoline_component_instance_t isoline_component_instance_t;
typedef struct isoline_component_func_t isoline_component_func_t;
typedef uint8_t isoline_lockdown_state_t; enum isoline_lockdown_state_enum { ISOLINE_STORE_LIVE, ISOLINE_STORE_LOCKED_DOWN };
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_linker_new(const isoline_component_options_t* options, isoline_component_linker_t** out_linker);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_linker_define_module(isoline_component_linker_t* linker,
  const char* name, size_t name_length, const wasm_module_t* module);
ISOLINE_API void ISOLINE_CALL isoline_component_linker_delete(isoline_component_linker_t* linker);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_new(wasm_engine_t* engine, const isoline_component_options_t* options,
  isoline_component_store_t** out_store);                                   /* synchronous-only (D2) */
ISOLINE_API isoline_interrupt_handle_t* ISOLINE_CALL isoline_component_store_interrupt_handle(const isoline_component_store_t* store);
ISOLINE_API isoline_lockdown_state_t ISOLINE_CALL isoline_component_store_lockdown_state(const isoline_component_store_t* store);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_instantiate(isoline_component_store_t* store, const isoline_component_t* component,
  const isoline_component_linker_t* linker, isoline_component_instance_t** out_instance);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_instance_func(const isoline_component_instance_t* instance,
  const char* path, size_t length, isoline_component_func_t** out_func);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_func_arguments(const isoline_component_func_t* func, isoline_component_value_builder_t** out_builder);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_func_call(const isoline_component_func_t* func, const isoline_component_values_t* arguments,
  isoline_component_values_t** out_results, wasm_trap_t** out_trap);
ISOLINE_API void ISOLINE_CALL isoline_component_store_delete(isoline_component_store_t* store);   /* + instance/func deletes */
```
  A call after lockdown gives a `LOCKED_DOWN` trap with no guest entry. An argument builder made for
  function A given to function B is `VALUE_TYPE_MISMATCH`. P17a D3 (weak handles, whole-call lock) and
  D7 apply to stores, instances and functions. Components here import nothing from the host.
- [ ] **Step 1: Failing tests:** `componentCall.helloReturnsString`; `values.roundTripEveryKind` (through
  `echo`); `values.deepNestingReadsIteratively` (capped: a guest returns `list<option<…>>` nested 10⁵
  deep, `TypeDepth` raised for the test → one `first_child`/`next_sibling` loop, stack flat under a
  256 KiB `ulimit -s`); `componentCall.trapLocksDown`; `componentCall.interruptBeforeCall`;
  `componentCall.unsatisfiedImportNamed` (code 34, names the import); `componentCall.foreignBuilderRefused`;
  `componentCall.handleAfterStoreDeleteRefused`; `componentCall.asyncExportOnSyncStoreRequiresAsync`
  (`REQUIRES_ASYNC`, store live, 0 guest entries).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`.
- [ ] **Step 5: Commit** `feat(c): instantiate components and call them synchronously`.

---

### Task 4: WIT host interfaces, synchronous host functions and host resources

**Files:** Create `src/isoline/c/ComponentInterface.cpp`, `tests/c/interface_test.c`; modify `component.h`, `ComponentLinker.cpp`

**Interfaces:**
- Consumes: P14a `wit::resolve`, `PackageSource`, `Resolve::findInterface`, `Interface::functions`, `ComponentTypeBuilder::function(FunctionId)`; P11 `Linker::{defineFunction, defineResource, defineInstance}`, `IHostComponentFunction`, `HostComponentContext::newOwn`, `HostResourceType`, `IHostResourceDestructor`.
```c
typedef struct isoline_component_interface_t isoline_component_interface_t;   /* resolved WIT + bindings */
typedef struct isoline_component_caller_t isoline_component_caller_t;         /* borrowed for one host call */
typedef struct isoline_component_resource_type_t isoline_component_resource_type_t;
typedef isoline_error_t* (ISOLINE_CALL *isoline_component_func_callback_t)(void* context, isoline_component_caller_t* caller,
  const isoline_component_values_t* arguments, isoline_component_value_builder_t* results);
typedef void (ISOLINE_CALL *isoline_resource_destroy_callback_t)(void* context, uint32_t representation);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_interface_new(const char* wit, size_t wit_length,
  const char* interface_name, size_t interface_name_length, isoline_component_interface_t** out_interface);  /* "local:host/api" */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_interface_bind_func(isoline_component_interface_t* interface_,
  const char* name, size_t name_length, isoline_component_func_callback_t callback, void* context, void (ISOLINE_CALL *finalizer)(void*));
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_interface_bind_resource(isoline_component_interface_t* interface_,
  const char* name, size_t name_length, const isoline_component_resource_type_t* type);
ISOLINE_API void ISOLINE_CALL isoline_component_interface_delete(isoline_component_interface_t* interface_);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_linker_define_interface(isoline_component_linker_t* linker,
  const isoline_component_interface_t* interface_);   /* refuses unbound items (WIT) */
ISOLINE_API bool ISOLINE_CALL isoline_error_source_position(const isoline_error_t* error, uint32_t* out_line, uint32_t* out_column);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_resource_type_new(const char* name, size_t name_length,
  isoline_resource_destroy_callback_t destroy, void* context, void (ISOLINE_CALL *finalizer)(void*), isoline_component_resource_type_t** out_type);
ISOLINE_API isoline_component_resource_type_t* ISOLINE_CALL isoline_component_resource_type_copy(const isoline_component_resource_type_t* type);  /* same identity */
ISOLINE_API void ISOLINE_CALL isoline_component_resource_type_delete(isoline_component_resource_type_t* type);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_new_own(isoline_component_caller_t* caller,
  const isoline_component_resource_type_t* type, uint32_t representation, uint32_t* out_handle);
```
  (`interface_` because `interface` is a macro in Windows' `<objbase.h>`.) D9 decides the unit. A
  callback error becomes `HostFailure{Embedder}` and its message comes back by identity (P17a D4); a
  NULL callback result is success, and P17a's immortal OOM error means an allocation failure can never
  read as success.
- [ ] **Step 1: Failing tests:** `interface.hostFuncCalledWithArguments`; `interface.recordAndVariantTypes`
  (a host function taking a record and returning a variant named in the text);
  `interface.witParseErrorPosition` (`isoline_error_source_position` → line 2, column 9 of the host's text);
  `interface.externalUseRefused`; `interface.unboundFunctionRefused` (names it);
  `interface.hostErrorMessageReachesCaller`; `interface.resourceIdentitySharedByCopies`;
  `interface.resourceDestroyedOnceAtDrop`; `interface.finalizerRunsWhenLinkerAndStoresGone`;
  `interface.hostileWitBounded` (capped: 1 MiB nested 10⁵ deep → refused by P14a's `WitLimits`, no
  recursion).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `feat(c): define component host interfaces and resources from WIT text`.

---

### Task 5: Executors — pumped with a built-in wake handle, event-loop, concurrent stores (wine)

**Files:** Create `src/isoline/c/{executor.h, Executor.cpp, WakeHandleLinux.cpp, WakeHandlePosix.cpp, WakeHandleWindows.cpp, detail/WakeTrampoline.hpp, detail/WakeTrampoline.cpp}`, `tests/c/executor_test.c`; modify `component.h`

**Interfaces:**
- Consumes: P12 `PumpedExecutor(WakeCallback, void*)`, `runReady(maxItems)`, `CallbackInterruptWake`, `ComponentStore::createConcurrent(…, ConcurrencyServices{executor, interruptWake, synchronousDrive})`, `ConcurrencyError`; P12 `loop::LoopInterruptWake::create(loop)`; core-cpp `makeDefaultBackend`, `EventLoop`.
```c
typedef struct isoline_executor_t isoline_executor_t;
typedef uint8_t isoline_executor_kind_t; enum isoline_executor_kind_enum { ISOLINE_EXECUTOR_PUMPED, ISOLINE_EXECUTOR_EVENT_LOOP };
typedef uint8_t isoline_drive_outcome_t; enum isoline_drive_outcome_enum { ISOLINE_DRIVE_IDLE, ISOLINE_DRIVE_WORK_REMAINS, ISOLINE_DRIVE_TIMED_OUT };
typedef void (ISOLINE_CALL *isoline_wake_callback_t)(void* context);   /* any thread; never from the interrupt */
typedef uint8_t isoline_native_handle_kind_t; enum isoline_native_handle_kind_enum { ISOLINE_NATIVE_FILE_DESCRIPTOR, ISOLINE_NATIVE_WINDOWS_HANDLE };
typedef struct isoline_native_handle_t { size_t struct_size; isoline_native_handle_kind_t kind; uint8_t reserved[7]; uint64_t value; } isoline_native_handle_t;  /* output */
typedef struct isoline_pumped_executor_options_t isoline_pumped_executor_options_t;   /* opaque */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_pumped_executor_options_new(isoline_pumped_executor_options_t** out_options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_pumped_executor_options_set_wake_callback(isoline_pumped_executor_options_t* options,
  isoline_wake_callback_t wake, void* context, void (ISOLINE_CALL *finalizer)(void*));   /* optional, beside the handle */
ISOLINE_API void ISOLINE_CALL isoline_pumped_executor_options_delete(isoline_pumped_executor_options_t* options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_executor_new_pumped(const isoline_pumped_executor_options_t* options, isoline_executor_t** out_executor);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_executor_new_event_loop(isoline_executor_t** out_executor);
ISOLINE_API isoline_executor_kind_t ISOLINE_CALL isoline_executor_kind(const isoline_executor_t* executor);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_executor_wake_handle(const isoline_executor_t* executor, isoline_native_handle_t* out_handle);  /* pumped; EXECUTOR_KIND otherwise */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_executor_run_ready(isoline_executor_t* executor, size_t max_items,
  isoline_drive_outcome_t* out_outcome, size_t* out_items_run);     /* pumped; drains the wake handle */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_executor_run(isoline_executor_t* executor, uint64_t timeout_nanoseconds,
  isoline_drive_outcome_t* out_outcome, size_t* out_items_run);     /* either kind; pumped waits on the trampoline's condvar */
ISOLINE_API void ISOLINE_CALL isoline_executor_delete(isoline_executor_t* executor);   /* deferred while stores live (D1) */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_new_concurrent(wasm_engine_t* engine, const isoline_component_options_t* options,
  isoline_executor_t* executor, isoline_component_store_t** out_store);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_quiescent(isoline_component_store_t* store, uint64_t timeout_nanoseconds,
  isoline_drive_outcome_t* out_outcome);   /* drives */
```
  Owner-thread binding and `WRONG_THREAD` per D1; the binding is an atomic owner id set at the first
  drive with live tasks and cleared at quiescence.
- [ ] **Step 1: Failing tests** (every wait has a deadline): `executor.wakeHandleReadableOnSubmit`
  [threading] (submits from 4 threads → the handle becomes readable; `run_ready` drains it);
  `executor.wakeCallbackOptional` (no callback → the handle alone works; with one → both fire);
  `executor.wakeFinalizerRunsOnceAfterLastStore` (ASan: the context is freed only after the last wake);
  `executor.runReturnsAtTimeout` (no work, 20 ms → returns within 200 ms, `TIMED_OUT`, 0 items, on both
  kinds); `executor.interruptWakesIdleStore` [threading] (a guest awaits a never-completing host future;
  interrupt from another thread, and from a `SIGALRM` handler on POSIX → the handle becomes readable,
  no embedder code runs, the next `run_ready` completes the call `INTERRUPTED`);
  `executor.otherThreadRefusedWhileBound` [threading] (`WRONG_THREAD`); `executor.bindingEndsAtQuiescence`
  [threading] (after quiescence a second thread may drive); `executor.deleteWithLiveStoreDeferred`;
  `executor.createsNoThread`; `executor.syncCallOnConcurrentStoreDrives` (P12 `SyncCall.blocksThroughDrive`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`; wine (Windows
  event handle; event-loop row over IOCP). Mutation: call the C wake callback from the interrupt →
  `interruptWakesIdleStore`'s signal case runs embedder code (the test's callback records it).
- [ ] **Step 5: Commit** `feat(c): drive component stores from C through pumped or event-loop executors`.

---

### Task 6: Async calls — completion callbacks, polling, timed waits, cancellation, teardown — GCC + coverage

**Files:** Create `src/isoline/c/{async.h, AsyncCall.cpp, detail/CompletionBridge.hpp, detail/CompletionBridge.cpp}`, `tests/c/async_test.c`

**Interfaces:**
- Consumes: P12 `ComponentInstance::callAsync(function, Values) -> Task<expected<Values, ComponentCallError>>`, cancellation by `StopToken`.
```c
typedef struct isoline_call_t isoline_call_t;
typedef uint8_t isoline_call_state_t; enum isoline_call_state_enum { ISOLINE_CALL_STATE_RUNNING, ISOLINE_CALL_STATE_RETURNED, ISOLINE_CALL_STATE_FAILED };
typedef void (ISOLINE_CALL *isoline_call_completion_t)(void* context, isoline_call_t* call);   /* driving thread, once */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_func_call_async(const isoline_component_func_t* func,
  isoline_component_values_t* arguments /* consumed */, isoline_call_completion_t completion, void* context, isoline_call_t** out_call);
ISOLINE_API isoline_call_state_t ISOLINE_CALL isoline_call_state(const isoline_call_t* call);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_call_take_results(isoline_call_t* call, isoline_component_values_t** out_results, wasm_trap_t** out_trap);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_call_wait(isoline_call_t* call, isoline_executor_t* executor, uint64_t timeout_nanoseconds,
  isoline_call_state_t* out_state);   /* drives; a timeout returns NULL with RUNNING */
ISOLINE_API void ISOLINE_CALL isoline_call_cancel(isoline_call_t* call);   /* any thread; effect on the next turn */
ISOLINE_API void ISOLINE_CALL isoline_call_delete(isoline_call_t* call);   /* before completion: cancels and drops the callback */
```
  `CompletionBridge` is one detached coroutine per call, on the store's executor; it writes the outcome
  into a reference-counted `CallRecord` shared by the C handle and the bridge, then invokes the
  completion unless the handle was deleted. Every bridge frame is registered with its executor, so
  `isoline_executor_delete` reclaims frames never drained. A store deleted with calls in flight ends
  each `FAILED` with a `STORE_DELETED` trap; completions run at the next drive (D7).
- [ ] **Step 1: Failing tests:** `call.completesAtTaskReturn`; `call.pollWithoutCallback`;
  `call.waitTimesOutOnPumped` and `call.waitTimesOutOnEventLoop` (never-completing host future, 20 ms →
  NULL and `RUNNING` within 200 ms, no busy spin: fewer than 100 `run_ready` turns);
  `call.cancelFromOtherThread` [threading] (`FAILED`, `CANCELLED`, TSan clean);
  `call.handleDeletedBeforeCompletion`; `call.trapInAsyncLocksDown`; `call.reentryFromHostSharesBudget`
  (P12 `Roots.reentryInsideActivationShares` through C); `call.storeDeletedWithCallsInFlight` (`FAILED`,
  `STORE_DELETED`, completion at the next drive); `call.executorDeleteReclaimsUndrainedFrames` (LSan
  clean with work never driven).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`; `gcc-debug`,
  `clang-coverage`. Mutation: wait with `driveUntil` → `waitTimesOutOnPumped` hangs into the watchdog.
- [ ] **Step 5: Commit** `feat(c): call async component exports with completions, polling and timed waits`.

---

### Task 7: Async host functions — reference-counted pending calls

**Files:** Create `src/isoline/c/PendingHostCall.cpp`, `tests/c/pending_test.c`; modify `async.h`, `component.h`, `ComponentInterface.cpp`

**Interfaces:**
- Consumes: P12 `ICompletionHostComponentFunction::start(context, args, shared_ptr<IPendingHostCall>)`, `IPendingHostCall::{results, complete, completeStaged, fail, stopToken}`, `HostCallOutcome`, `Linker::defineAsyncFunction`, `canonical::OwnedValues`.
```c
typedef struct isoline_pending_host_call_t isoline_pending_host_call_t;   /* reference-counted (D4) */
typedef uint8_t isoline_host_call_outcome_t; enum isoline_host_call_outcome_enum { ISOLINE_HOST_CALL_RETURNED, ISOLINE_HOST_CALL_CANCELLED };
typedef uint8_t isoline_cancellation_t; enum isoline_cancellation_enum { ISOLINE_NOT_CANCELLED, ISOLINE_CANCELLED };
typedef void (ISOLINE_CALL *isoline_component_async_func_callback_t)(void* context, isoline_component_caller_t* caller,
  const isoline_component_values_t* arguments, isoline_pending_host_call_t* pending /* one reference, released by the callee */);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_interface_bind_async_func(isoline_component_interface_t* interface_,
  const char* name, size_t name_length, isoline_component_async_func_callback_t start, void* context, void (ISOLINE_CALL *finalizer)(void*));
ISOLINE_API isoline_pending_host_call_t* ISOLINE_CALL isoline_pending_host_call_copy(isoline_pending_host_call_t* pending);   /* any thread */
ISOLINE_API void ISOLINE_CALL isoline_pending_host_call_release(isoline_pending_host_call_t* pending);                       /* any thread */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_pending_host_call_results(isoline_pending_host_call_t* pending,
  isoline_component_value_builder_t** out_builder);   /* executor thread */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_pending_host_call_complete(isoline_pending_host_call_t* pending, isoline_host_call_outcome_t outcome);  /* executor thread */
typedef struct isoline_staged_values_t isoline_staged_values_t;   /* host-owned OwnedValues builder, same step functions */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_pending_host_call_complete_staged(isoline_pending_host_call_t* pending,
  isoline_staged_values_t* staged /* consumed */);   /* any thread; converted on the executor */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_pending_host_call_fail(isoline_pending_host_call_t* pending, uint32_t embedder_code);  /* any thread */
ISOLINE_API isoline_cancellation_t ISOLINE_CALL isoline_pending_host_call_cancellation(const isoline_pending_host_call_t* pending);   /* any thread */
```
  `isoline_staged_values_*` (`new`, `scalar`, `string`, `begin`, `end`, `delete`) build a host-owned
  `canonical::OwnedValues` off-thread. Every completion function checks the shared "completed once"
  atomic; a second completion is `INVALID_ARGUMENT`; a completion after store teardown is a no-op; the
  last release without a completion fails the subtask with `HostFailure`.
- [ ] **Step 1: Failing tests:** `pending.completeOnExecutorThread`; `pending.completeStagedFromOtherThread`
  [threading]; `pending.failFromOtherThread`; `pending.completeAfterStoreDeleteIsNoOp` [threading] (ASan,
  TSan); `pending.secondCompletionRefused`; `pending.cancelVisible`; `pending.releasedWithoutCompletionFails`
  (LSan); `pending.releaseRacesCompletion` [threading] (the executor thread releases its reference while a
  worker holding a copy completes, 10'000 rounds → TSan and ASan clean, each round completes once).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`. Mutation: free
  the C object at the start callback's release → `releaseRacesCompletion` reports a use-after-free; no
  "completed once" flag → `secondCompletionRefused` double-resumes.
- [ ] **Step 5: Commit** `feat(c): async host functions completed from any thread through counted references`.

---

### Task 8: The component re-entrancy table

**Files:** Create `tests/c/reentrancy_component_test.c`; modify `detail/ReentrancyRows.hpp`, `Executor.cpp`, `AsyncCall.cpp`, `ComponentStore.cpp`, `PendingHostCall.cpp`, `docs/c-api.md` (re-entrancy section, generated)

**Interfaces:** no new entry point. `ReentrancyRows` gains D7's rows; `detail::DriveGuard` (one per
executor) records the active drive and the deferred deletions (store and executor), released at the
end of the outermost drive.
- [ ] **Step 1: Failing tests:** `reentrancy.everyComponentRowBehaves` (a walk over the published rows:
  for each callback kind — completion, sync host, async start, resource destroy, stdio — each row's
  call gives its outcome, with no `Require`; the stdio rows run in Task 10 once WASI exists and are
  listed as pending until then); `reentrancy.storeDeleteInsideCompletionDeferred` (ASan clean; finalizers
  once at the end of the drive); `reentrancy.executorDeleteInsideCallbackDeferred`;
  `reentrancy.nestedDriveRefused` (`REENTRANT_CALL` from `run_ready` inside a completion);
  `reentrancy.syncCallInsideTurnRefused`; `reentrancy.gcFinalizerPattern` (a binding-style finalizer
  deleting the store from inside a callback, as a Python GC would → deferred, no abort).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`. Mutation:
  delete the store immediately → `storeDeleteInsideCompletionDeferred` reports a use-after-free; allow
  the nested drive → P12's `Require` aborts `nestedDriveRefused`.
- [ ] **Step 5: Commit** `fix(c): defer deletion and refuse nested drives from inside component callbacks`.

---

### Task 9: Host byte streams and futures — GCC + coverage

**Files:** Create `src/isoline/c/ComponentStreams.cpp`, `tests/c/streams_test.c`; modify `async.h`

**Interfaces:**
- Consumes: P12 `HostStreamReader::readBytes`, `HostStreamWriter::writeBytes`, `HostFutureReader/Writer`, `typed::Stream<uint8_t>`.
- Produces: `isoline_stream_reader_t`, `isoline_stream_writer_t` (byte streams only; other element
  types later), with `isoline_component_value_stream_reader(values, value, isoline_stream_reader_t**)`,
  `isoline_component_value_builder_stream(builder, isoline_stream_writer_t**)`, asynchronous
  `isoline_stream_reader_read(reader, max_bytes, completion(context, const uint8_t*, size_t,
  isoline_stream_end_t), context)` and `isoline_stream_writer_write(writer, bytes, length,
  completion(context, size_t written, isoline_stream_end_t), context)`, `isoline_stream_writer_finish`
  and `_delete`. All return `isoline_error_t*`. Completions run on the driving thread; `max_bytes` is
  capped by the live-bytes limit. Re-entrancy rows for stream completions are appended.
- [ ] **Step 1: Failing tests:** `streams.hostReadsGuestStream` (1 MiB in 64 KiB chunks, checksum equal);
  `streams.hostWritesGuestReads`; `streams.guestDropEndsRead` (`DROPPED`); `streams.backpressureBounded`
  (capped: the guest never reads, the host writes 1 GiB in 64 KiB steps → stalls at the budget, peak RSS
  below 128 MiB).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`.
- [ ] **Step 5: Commit** `feat(c): byte streams between C hosts and components`.

---

### Task 10: WASI grants, options and the WASI host (wine)

**Files:** Create `src/isoline/c/{wasi.h, Wasi.cpp, detail/CWasiLimitRows.hpp}`, `tests/c/wasi_test.c`

**Interfaces:**
- Consumes: P14a `WasiServices`, `WasiLimits`, `Grants`, `DirectoryGrant`, `DirectoryAccess`, `EnvironmentVariable`, `TerminalPresence`, `WasiContext::create` (a `Task`, run on the event-loop executor), `WasiSetupError`, `WasiHost::{WasiHost, define}`.
```c
typedef struct isoline_wasi_grants_t isoline_wasi_grants_t;
typedef uint8_t isoline_directory_access_t; enum isoline_directory_access_enum { ISOLINE_DIRECTORY_READ_ONLY, ISOLINE_DIRECTORY_READ_WRITE };
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_new(isoline_wasi_grants_t** out_grants);  /* spec §13 defaults only */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_argument(isoline_wasi_grants_t* grants, const char* text, size_t length);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_environment(isoline_wasi_grants_t* grants, const char* name, size_t name_length, const char* value, size_t value_length);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_add_directory(isoline_wasi_grants_t* grants, const char* host_path, size_t host_path_length,
  const char* guest_path, size_t guest_path_length, isoline_directory_access_t access);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_grants_set_working_directory(isoline_wasi_grants_t* grants, const char* guest_path, size_t length);
ISOLINE_API void ISOLINE_CALL isoline_wasi_grants_delete(isoline_wasi_grants_t* grants);
typedef uint8_t isoline_stdio_stream_t; enum isoline_stdio_stream_enum { ISOLINE_STDIO_INPUT, ISOLINE_STDIO_OUTPUT, ISOLINE_STDIO_ERROR };
typedef uint8_t isoline_stdio_mode_t;   enum isoline_stdio_mode_enum { ISOLINE_STDIO_NULL, ISOLINE_STDIO_INHERIT, ISOLINE_STDIO_CALLBACK };
typedef uint8_t isoline_stdio_read_t;   enum isoline_stdio_read_enum { ISOLINE_STDIO_READ_DATA, ISOLINE_STDIO_READ_END,
  ISOLINE_STDIO_READ_WOULD_BLOCK, ISOLINE_STDIO_READ_ERROR };
typedef isoline_stdio_read_t (ISOLINE_CALL *isoline_stdio_read_callback_t)(void* context, uint8_t* buffer, size_t capacity, size_t* out_length);
typedef void (ISOLINE_CALL *isoline_stdio_write_callback_t)(void* context, isoline_stdio_stream_t stream, const uint8_t* bytes, size_t length);
typedef uint32_t isoline_wasi_limit_t;   /* stable numbers from CWasiLimitRows */
typedef struct isoline_wasi_options_t isoline_wasi_options_t;   /* opaque */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_new(isoline_wasi_options_t** out_options);   /* WasiLimits{} defaults; stdio NULL */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_limit(isoline_wasi_options_t* options, isoline_wasi_limit_t limit, uint64_t value);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_stdio_mode(isoline_wasi_options_t* options, isoline_stdio_stream_t stream, isoline_stdio_mode_t mode);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_set_stdio_callbacks(isoline_wasi_options_t* options,
  isoline_stdio_read_callback_t read, isoline_stdio_write_callback_t write, void* context, void (ISOLINE_CALL *finalizer)(void*));
ISOLINE_API void ISOLINE_CALL isoline_wasi_options_delete(isoline_wasi_options_t* options);
typedef struct isoline_wasi_host_t isoline_wasi_host_t;
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_new(isoline_executor_t* executor, const isoline_wasi_options_t* options, isoline_wasi_host_t** out_host);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_define(const isoline_wasi_host_t* host, isoline_component_linker_t* linker);
ISOLINE_API void ISOLINE_CALL isoline_wasi_host_input_ready(const isoline_wasi_host_t* host);   /* any thread: retry a WOULD_BLOCK read */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_new_wasi(wasm_engine_t* engine, const isoline_component_options_t* options,
  isoline_wasi_host_t* host, const isoline_wasi_grants_t* grants, isoline_component_store_t** out_store);
ISOLINE_API void ISOLINE_CALL isoline_wasi_host_delete(isoline_wasi_host_t* host);
```
  A pumped executor gives `EXECUTOR_KIND`. A `WasiSetupError` gives `WASI_SETUP` (the message names the
  subject, the cause is the `FsError` text, `isoline_error_detail` its enumerator). Directory grants are
  opened only by `WasiContext::create`'s `openPreopen` (P14a D8); the C layer copies bytes (UTF-8 paths).
- [ ] **Step 1: Failing tests:** `wasi.defaultGrantsAreSpec13`; `wasi.pumpedExecutorRefused`;
  `wasi.preopenMissingIsSetupError`; `wasi.dotDotPreopenStaysBeneath`; `wasi.stdoutCallbackReceivesBytes`;
  `wasi.stdinWouldBlockThenReady` (`WOULD_BLOCK` → the guest's read parks; `input_ready` from another
  thread → it completes); `wasi.stdinErrorIsStreamError`; `wasi.argumentsTooLargeRefused` (capped:
  `max_argument_bytes` 1 KiB, 2 KiB given → `WASI_SETUP`); `wasi.everyLimitRowSettable`;
  the stdio rows of `reentrancy.everyComponentRowBehaves`.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine (Windows `NtCreateFile`
  row of P13 D4, a non-ASCII grant path).
- [ ] **Step 5: Commit** `feat(c): configure WASI grants and stdio, and host WASI from C`.

---

### Task 11: Running `wasi:cli/command` components (wine/qemu)

**Files:** Create `tests/c/wasi_command_test.c`, `tests/c/examples-isoline/wasi_command.c`; modify `wasi.h`, `Wasi.cpp`

**Interfaces:**
- Consumes: P14a `cli::run::Exports::bind`, `WasiContext::exitRequest`, `GuestExitRows`.
```c
typedef uint8_t isoline_command_end_t; enum isoline_command_end_enum { ISOLINE_COMMAND_RETURNED, ISOLINE_COMMAND_EXIT_REQUESTED, ISOLINE_COMMAND_TRAPPED };
typedef struct isoline_command_outcome_t { size_t struct_size; isoline_command_end_t end; uint8_t exit_code; uint8_t reserved[6]; } isoline_command_outcome_t;  /* output */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_run_command(isoline_component_store_t* store, isoline_component_instance_t* instance,
  isoline_executor_t* executor, isoline_command_outcome_t* out_outcome, wasm_trap_t** out_trap);
```
  Drives until `run()` returns and `quiescent()` holds, as P14a's `run` does. A missing `wasi:cli/run`
  export is `NOT_A_COMMAND`. The exit code is the `GuestExitRows` code (`exit(ok)` → 0, `exit(err)` → 1,
  trap → 134 with the trap in `out_trap`); `end` says which (M10: no `bool` field).
- [ ] **Step 1: Failing tests:** `wasiCommand.helloPrints`; `wasiCommand.exitCodeFromExit`;
  `wasiCommand.trapIs134`; `wasiCommand.notACommand`; `wasiCommand.interruptEndsRun` [threading];
  `wasiCommand.olderOutcomeStructGetsPrefix`; `wasiCommand.testsuiteSubset` (10 pinned wasi-testsuite
  cli/clocks/random/filesystem cases, expected outcomes from P14a's runner manifest).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine, qemu.
- [ ] **Step 5: Commit** `feat(c): run wasi:cli/command components from C`.

---

### Task 12: WASI network — policy, sockets and HTTP — GCC + coverage (wine)

**Files:** Create `src/isoline/c/WasiNetwork.cpp`, `tests/c/wasi_network_test.c`; modify `wasi.h`

**Interfaces:**
- Consumes: P14b `policy::{NetworkOperation, NetworkPolicy, parseNetworkRule, LookupRule, makePolicedSocketFactory, makePolicedResolver}`, `WasiHttpServices`, `WasiHttp::{define, defineHandler}`, `ComponentHttpHandler`.
```c
typedef uint8_t isoline_network_operation_t; enum isoline_network_operation_enum { ISOLINE_NETWORK_CONNECT, ISOLINE_NETWORK_BIND, ISOLINE_NETWORK_LISTEN };
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_add_network_rule(isoline_wasi_options_t* options,
  isoline_network_operation_t operation, const char* rule, size_t length);          /* "10.0.0.0/8:80-443"; NETWORK_RULE on parse error */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_options_add_lookup(isoline_wasi_options_t* options, const char* name, size_t length);  /* "*.example.com" */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_host_define_http(const isoline_wasi_host_t* host, isoline_component_linker_t* linker);  /* client */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_wasi_serve_http(wasm_engine_t* engine, const isoline_component_t* component,
  const isoline_component_linker_t* linker, isoline_wasi_host_t* host, const isoline_wasi_grants_t* grants,
  isoline_executor_t* executor, const char* address, size_t length, uint64_t run_timeout_nanoseconds,
  isoline_drive_outcome_t* out_outcome);   /* wasi:http/handler; one store per request; drives until the timeout */
```
  Network services (resolver, socket factory, connector, TLS) are built by `isoline_wasi_host_new` and
  policed by the host's rules (P14b: `makeNativeWasiServices`' policy). Deny-all is the default. Serving
  adapts P14b's `IRequestStoreFactory`: each request gets a fresh WASI store of `component` with `grants`.
- [ ] **Step 1: Failing tests:** `wasiNetwork.denyByDefault` (a host without rules); `wasiNetwork.ruleOperationIsExplicit`;
  `wasiNetwork.badRuleIsNetworkRule`; `wasiNetwork.lookupRuleIdna`; `wasiNetwork.httpClientToLoopbackServer`
  (deadline); `wasiNetwork.serveAnswersOneRequest` [threading] (200, then the run timeout ends serving
  with `TIMED_OUT` reported); `wasiNetwork.servingUsesAStorePerRequest` (two requests see fresh guest state).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`; wine.
- [ ] **Step 5: Commit** `feat(c): grant and police WASI network access from C`.

---

### Task 13: Isoline's own C examples and the component ctypes smoke binding, with an ASan variant (wine/qemu)

**Files:** Create `tests/c/examples-isoline/{component_hello.c, async_host.c, CMakeLists.txt, golden/*.txt}`, `tests/c/bindings/python/smoke_component.py`; modify `tests/c/bindings/CMakeLists.txt`

**Interfaces:**
- Three C examples in the upstream examples' style (one `main`, printing steps), registered as
  `c_api.isoline_example.<name>`, with goldens written by hand from their source (as P17a D11); there is
  no external oracle. `wasi_command.c` (Task 11) is the third. `async_host.c` waits on the pumped
  executor's wake handle with `poll`/`WaitForSingleObject`.
- `smoke_component.py` (label `bindings`): loads `hello` as a component; defines a host interface from
  WIT text with an async function; drives a pumped executor from **asyncio** with `loop.add_reader` on
  the wake handle; runs an event-loop executor on a dedicated Python thread with store calls marshalled
  to it (D1's documented pattern); builds a Python tree from the value reader; runs
  `isoline_wasi_run_command` with a stdout callback capturing `"hello\n"`; wraps every callback so a
  Python exception becomes an error or trap (P17a D4).
- **ASan variant (M12):** `c_api.bindings.python_asan` (label `bindings`, `clang-asan`, Linux only) runs
  the same script with `LD_PRELOAD` of the compiler's shared ASan runtime (`gcc -print-file-name=libasan.so`;
  `clang -print-file-name=libclang_rt.asan-x86_64.so`) and `ASAN_OPTIONS=detect_leaks=0`, so the async
  scenarios run under ASan.
- [ ] **Step 1: Write** the examples, goldens and script. **Step 2: Run** → FAIL until registered.
  **Step 3: Fix** what the binding exposes. **Step 4: Run** → PASS (`clang-release` `-L bindings`,
  `clang-asan` `python_asan`; examples on every preset, wine, qemu).
- [ ] **Step 5: Commit** `test(c): component, async and WASI examples in C and from Python`.

---

### Task 14: Symbols, preconditions, documentation, final verification, PR — GCC + coverage (wine/qemu)

**Files:** Modify `src/isoline/c/{isoline.h (umbrella), exported-symbols.txt, isoline_c.map, abi/layout.def, detail/PreconditionRows.hpp}`, `tests/c/fuzz/OperationRows.hpp`, `docs/c-api.md` (Components, WIT host interfaces, Async, WASI), `docs/embedding.md`, P18 module interface if P18 merged (no change: C headers are not modules)

**Interfaces:**
- Every new symbol in `exported-symbols.txt` and `isoline_c.map` under the minor of the Global
  Constraints' rule; `c-headers-standalone` rows (GCC, Clang, clang-cl, `msvc-wine`) for the 5 new headers.
- `PreconditionRows` with every site `c-api-require-reach` finds through the component and WASI code:
  concurrent-store `Require`s, P12's executor-thread binding (D5), `PumpedExecutor`'s owning thread,
  `IPendingHostCall::results`' executor thread, Fiber `Require`s, core-cpp's EventLoop affinity.
- `OperationRows` for the component, executor, async, pending-call and WASI families (deleted stores
  and executors, foreign builders, calls from inside callbacks).
- `docs/c-api.md`: which thread runs what and the owner binding (D1, D7); the two executor kinds, the
  wake handle and the dedicated-thread pattern; why C does not implement `IExecutor`; the pending-call
  reference counts (D4); teardown and in-flight calls (D7, P12 D10); WIT host interfaces (D9); the
  re-entrancy table (generated).
- [ ] **Step 1: Run** `c-exported-symbols`, `c-noexcept`, `c-headers-standalone`, `c-api-require-reach`,
  `preconditions.everyRowRefusesWithoutAbort`, the fuzzer smoke (component rows) → fix until green.
- [ ] **Step 2: Full gate.** `clang-asan`, `clang-tsan` (`threading`), `gcc-debug`, `clang-coverage`
  (ratchet), `clang-release` + `bindings`, `clangcl-cross-debug` (wine), `msvc-wine` lint rows,
  `clang-aarch64-cross` (qemu, both CPUs); clang-tidy, clang-format.
- [ ] **Step 3: Measure** one `isoline_component_func_call` over `ComponentInstance::call`, and one async
  round trip through a pumped executor woken by its handle (Callgrind, recorded).
- [ ] **Step 4: Final review** (`/code-review`), with all findings addressed.
- [ ] **Step 5: Commit** `docs(c): document components, async and WASI in the C API`; push; open the PR.

---

## Spec coverage

| Roadmap / spec item | Task |
|---|---|
| `isoline.h`: components | 1–4 |
| … WASI 0.3 | 10–12 |
| Async without coroutines in C | 5–9 |
| §9 executor-driven, no implicit threads | 5 (`createsNoThread`), D1, D8 |
| §7 limits for hostile guests (values, streams, handles) | 2, 3, 9, 10 |
| §13 default grants | 10 |
| Errors, not aborts, under re-entrancy | 8, 14 |
| Conformance tests in C; examples | every task, 13 |
| ABI stability; header lint; usability from a binding | 13, 14 (P17a machinery) |

## Plan review resolution

Review: `…/plans/2026-11-26-isoline-p17-review.md`. Every finding touching P17b is fixed; none is declined.

- **C1** P17a finding (examples); P17b's own examples follow its hand-derived goldens (Task 13).
- **C2** inherited — `ISOLINE_NOEXCEPT` and the one-`boundary`-call shape apply to every P17b symbol (Global Constraints, Task 14).
- **C3** P17a finding; component stores take engines built through P8-F1's `chooseEngine`.
- **C4** fixed — the component re-entrancy table (deferred deletion of stores and executors, refused nested drives and sync calls in a turn), each row tested (D7, Task 8).
- **I1** fixed — component, WASI and pumped-executor options are opaque and keyed (`CWasiLimitRows`, component limit and feature rows); only output structs are size-first (Tasks 1, 5, 10, 11).
- **I2** P17a finding; nothing in P17b prepares threads.
- **I3** P17a finding (Unit A).
- **I4** inherited — the root clang-tidy configuration covers the 5 new headers (Global Constraints).
- **I5** inherited — weak handles with the whole-call lock for component stores, instances and functions (Task 3).
- **I6** fixed — P17a's one minor rule replaces "0.1, or 0.2 if a release came between" (Global Constraints, Task 14).
- **I7** fixed — value-builder tests are a C++ binary over the static target; no test export (Task 2).
- **I8** inherited — the immortal OOM error makes a NULL-means-success callback safe (Task 4).
- **I9** fixed — the builder is unit-tested in C++ first (Task 2); store, instance and calls come before host interfaces (Tasks 3, 4).
- **I10** fixed — built-in pollable wake handle; the interrupt runs no embedder code; owner-thread binding with `WRONG_THREAD`; `run_ready` reports errors; timed waits through a C-layer condvar; wake-context finalizer; in-flight calls at store deletion specified; undrained frames reclaimed (LSan); the event-loop executor's dedicated-thread pattern documented and tested (D1, D7, Tasks 5, 6, 13).
- **I11** fixed — pending host calls are reference-counted (`_copy`/`_release`) with a race test (D4, Task 7).
- **I12** fixed — the unit is a WIT interface in a complete package document, decided before the host-function task; positions are the host's own (D9, Task 4).
- **I13** P17a finding (cache threading); P17b's component cache adapter uses that serialised cache (Task 1).
- **I14** fixed — P17b's sites come from `c-api-require-reach` and its families join the fuzzer (Global Constraints, Task 14).
- **M1** inherited — `ISOLINE_CALL` on every P17b finalizer parameter (Tasks 4, 5, 7, 10).
- **M2–M9** P17a findings; P17b follows them (UTF-8 paths in grants, M9; output struct bounds, M6).
- **M10** fixed — `exit_requested` became `isoline_command_end_t`; `executor_run` and `call_wait` both report a timeout as an outcome; `read_input` returns `WOULD_BLOCK`/`ERROR` and must not block (D1, D8, Tasks 5, 6, 10, 11).
- **M11** inherited — the documented exception for `wasm.h` spellings.
- **M12** fixed — the ASan ctypes variant with `LD_PRELOAD` and `detect_leaks=0` (Task 13).
- **M13** inherited — the documented OOM-mid-mutation exception.
