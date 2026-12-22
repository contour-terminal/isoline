# Isoline P17b amendments (2026-12-22)

**This amendment takes precedence over the P17b plan** (`2026-11-26-isoline-p17b-c-api-components-wasi.md`,
"the plan" below) and over its review (`2026-11-26-isoline-p17-review.md`) wherever they disagree. What it
does not change stands.

**Why.** The plan was written against P12's draft. P12 landed differently:

- Gone: `PumpedExecutor`, `ConcurrencyServices`, `ComponentStore::createConcurrent`, `CallbackInterruptWake`,
  `LoopInterruptWake`, `ISynchronousDrive`, `ICompletionHostComponentFunction`, `IPendingHostCall`,
  `HostStreamReader::readBytes` and `HostStreamWriter::writeBytes`.
- Today's model: **each component store drives its own loop.** `ComponentStore::callAsync()` gives a
  `PendingCall`; `tick()` runs one turn and never waits; `runUntil(call)` runs until the call resolves,
  parking on the store's waiter while it awaits the host (the interrupter ends that park).
- Asynchronous host functions are `IAsyncHostComponentFunction::start(context, args,
  shared_ptr<IHostCompletion>)`. `IHostCompletion` settles from any thread: `resolve(ResultProducer)`,
  `fail(HostFailure)`, `cancelled()`, `onCancel(callback)`.
- Streams are a pull model: `IStreamProducer<T>`/`IStreamConsumer<T>` serve a guest's copy through a
  `Destination<T>`/`Source<T>`, and a `Pending` answer keeps a `Waker` that may be woken from any thread.
- Code the plan needs in the library lived in the CLI: the `wasi:cli/run` outcome logic
  (`cli/ComponentRun.cpp`) and `ComponentNetwork` (`cli/ComponentSupport.hpp`).

## Decisions of the owner (2026-12-21, binding)

1. **Stacked on P17a.** P17b is cut from `origin/feat/p17a-c-api` (b6adb0f5b), on branch
   `feat/p17b-c-api-components`, worktree `~/projects/isoline-p17b`. It rebases once P17a merges. The
   plan's "cut from master after P17a, P12, P14a and P14b merge" no longer applies.
2. **The async model is the store's own loop, plus two C++ seams that land first:**
   - **A store waker:** an any-thread notification that a completion arrived for the store (S1 below).
   - **A deadline on `runUntil`** (S2 below).

   C gets `isoline_component_store_tick` and `isoline_component_store_run_until` plus a wake callback, so
   that an event loop (Python asyncio included) integrates without polling. **D1's executors are
   replaced** by the store's own loop: no `isoline_executor_t`, no pumped or event-loop executor kinds, no
   built-in wake handle, no `WakeTrampoline`, no `CompletionBridge`.
3. **WASI threads, both ways.** By default the WASI host's blocking work runs on a pool the library owns,
   sized by an option key. An embedder may instead supply its own executor, which replaces the pool (S5).
   This replaces D8's "inline blocking executor" and the spec §9 "Isoline creates no threads" promise for
   WASI hosts made with the default.
4. **Serving and TLS.** Serving `wasi:http` (`isoline_wasi_serve_http`) is **deferred** out of P17b. A
   TLS-trust option key for outgoing HTTPS stays (Task 12).

## Rulings of the controller (accepted)

- **A host completion released without settling is abandoned,** as in C++ (`IHostCompletion`'s end
  unsettled). The plan's "the last release without a completion fails the guest's subtask with
  `HostFailure`" is withdrawn: the call never resolves and no longer counts as outstanding, so a guest
  that only it could wake deadlocks instead of waiting for ever.
- **The run-outcome logic and `ComponentNetwork` move out of the CLI** into the `wasi` and `wasi_http`
  libraries (S4). The CLI uses them with unchanged behaviour.
- **A re-entrant synchronous call is allowed,** as in P12 D12: a host function may call into its store
  synchronously; the component model's may-enter rule decides. D7's row "`isoline_component_func_call` on
  a concurrent store: refused" is withdrawn (there are no concurrent stores any more).
- **Error codes start at 36** (P17a ends at `ISOLINE_ERROR_RESULT_UNAVAILABLE = 35`, added by its review fixes). P17a's paths apply:
  tests in `src/isoline/c/*_test.cpp` (C++ Catch2 over the C entry points) and `tests/c/*_test.c` (pure
  C), fuzz rows in `tests/fuzz/CApiOperationRows.hpp`.
- **The ABI stays at minor 0.1.** No release was tagged after P17a.

## The C++ seams that land first

Each lands test first, as its own commit, in `src/isoline/component/` and `src/isoline/wasi/`, and keeps
every existing test of the component, wasi, wasi-http and cli binaries (and the wasi-suite groups)
passing. P19's rules hold: every new enum-indexed table is a row of `EnumTables.def`; checks are spelled as
contracts (`ISOLINE_PRECONDITION`), not `Require`.

- **S1 Store waker.** `runtime::IStoreWaker` (`wake() noexcept`, any thread), re-exported as
  `api::IStoreWaker`. A store is given one at construction (configuration, not state: an
  `api::StoreEmbedding { embedderState, waker, observer }` constructor; the old constructors delegate). The
  store's `CompletionQueue` holds it (shared) and calls it **outside its lock** after each post of a
  completion record (a host completion, a stream `Waker`, deferred work), each release that may change what
  the loop awaits, and each `wake()` of a fiber-suspended atomic wait. It is a hint: it may come spuriously,
  and on the store's own thread too. It must not block or call into the store; it is never called once the
  store's queue closed. The interrupt does **not** call it (Review Focus 3: the interrupt runs no embedder
  code); an embedder that ticks and interrupts ticks again itself. Tests: the waker fires on a completion
  from another thread; on a stream `Waker`; never after the store is gone; a store without one works as
  before.
- **S2 Deadline on `runUntil`.** `ComponentStore::runUntil(call, std::chrono::nanoseconds timeout)` beside
  the existing one; `RunOutcome` gains `TimedOut`. The timeout becomes a deadline on the store's wait
  environment's clock once, at entry; the loop's park ends at the earlier of it and the suspended waits'
  earliest deadline (`SuspendedWaits::earliestDeadline`), and a park that reached it returns `TimedOut`,
  the call still running and the store live. A timeout is never an error. Tests: a never-settled host call
  times out within bounds; a completion before the deadline gives `Done`; a zero timeout runs what is ready
  and returns.
- **S3 Resource binding for `ComponentTypeBuilder`.** `wit::component::IResourceBinding` maps a WIT
  resource to the handle type (own or borrow) a linker already knows, through `Linker::ownType()` and
  `Linker::borrowType()`; `LinkerResourceBinding` is the one over a `Linker` and a map WIT resource →
  `HostResourceType`, given at construction. `ComponentTypeBuilder(resolve, arena, binding)` asks the
  binding first, for every `own`, `borrow`, resource-as-value and method `self`; an unbound resource is
  minted as today. So a C-defined host resource is the `HostResourceType` the guest's handles are checked
  against. Tests: own, borrow and `self` of a bound resource equal the linker's types; an unbound one still
  mints; a binding over another arena is a contract violation.
- **S4 Run outcome and network in the libraries.** `wasi/CommandRun.{hpp,cpp}` holds the `wasi:cli/run`
  export name, the drive of a call on the WASI loop, and the outcome rows (`ok` 0, `err` 1, an exit request
  wins, a trap or interrupt, a host failure, a stuck call) as a `CommandOutcome`; `wasi/http/ComponentNetwork`
  holds `ComponentNetwork`. The CLI maps a `CommandOutcome` to its `ExitCode` and `Failure` texts exactly as
  before. Tests: the outcome rows in `isoline_wasi_test`; the CLI's run and serve tests unchanged.
- **S5 Blocking executor seam.** `wasi/BlockingExecutor.{hpp,cpp}`: `BlockingChoice` is a library pool of
  N threads (`BlockingPool { threads }`, default 2, at least 2 as `openStandardStreams()` needs) or an
  embedder's `core::async::IExecutor&`, which replaces the pool. `BlockingExecutor` owns the pool (or names
  the embedder's) and is what `makeNativeWasiServices()` is given. The CLI's `run` and `serve` use the
  default pool with the same thread count as before. Tests: the pool runs blocking work; the embedder's
  executor receives every submit and no pool thread is created; too few threads is refused.

## Task order

S1–S5 first, then **1, 2, 3, 4, 5+6, 7, 9, 8, 10, 11, 12, 13, 14**. Task 9 (streams) comes before Task 8
(re-entrancy) so that the stream callbacks' rows join the table in one pass.

## Task changes

Tasks not listed keep the plan's text, with these global substitutions: "executor" drives become store
drives; `REENTRANT_CALL` from a nested drive is P12's `LoopReentered`; every callback runs on the thread
driving the store, inside `tick`, `run_until`, a synchronous call, or a host call it made.

### Global Constraints

- Worktree and branch per decision 1.
- **"Callbacks run only inside an executor drive call"** becomes: inside `isoline_component_store_tick`,
  `isoline_component_store_run_until`, `isoline_component_func_call`, `isoline_wasi_run_command`, or a
  host call any of them made. Exceptions, documented as any-thread: the store wake callback, and the
  embedder's blocking-executor submit callback.
- Gates: unchanged, but `clang-tsan` is a Linux-lane gate; on this Mac `[threading]` tests run under the
  default build and the Linux session runs TSan at Task 14.

### Task 1 (unchanged)

Its tests become `src/isoline/c/Component_test.cpp` (C++) and `tests/c/component_test.c` (C), per the
ruling on paths. Error codes renumber: see "Error codes".

### Task 2 (unchanged)

### Task 3

- `isoline_component_store_new(engine, options, out)` takes `isoline_component_store_options_t` (opaque,
  keyed), which carries the store's limits and, from Task 5, its wake callback. There is no "synchronous
  only" store: every store has its own loop.
- `componentCall.asyncExportOnSyncStoreRequiresAsync` is withdrawn (no such store). An async export called
  synchronously runs its loop inside the call, as `ComponentInstance::call` does.

### Task 4

- `isoline_component_interface_new` resolves the WIT text; `isoline_component_linker_define_interface`
  builds each function type with `ComponentTypeBuilder::function(FunctionId)` **over a
  `LinkerResourceBinding`** (S3) holding every bound `isoline_component_resource_type_t`'s
  `HostResourceType`. An unbound resource is refused (`WIT`, naming it) before the builder runs.
- `isoline_component_new_own` wraps `HostComponentContext::newOwn`.

### Tasks 5+6 (merged): the store's loop and async calls

Replaces Tasks 5 and 6. No executor objects.

```c
typedef void (ISOLINE_CALL *isoline_store_wake_callback_t)(void* context);   /* any thread; a hint */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_options_set_wake_callback(
  isoline_component_store_options_t* options, isoline_store_wake_callback_t wake, void* context,
  void (ISOLINE_CALL *finalizer)(void*));   /* finalizer: once, after the store's last possible wake */
typedef uint8_t isoline_tick_result_t; enum isoline_tick_result_enum {
  ISOLINE_TICK_IDLE, ISOLINE_TICK_RAN, ISOLINE_TICK_AWAITING_HOST };
typedef uint8_t isoline_run_outcome_t; enum isoline_run_outcome_enum {
  ISOLINE_RUN_IDLE, ISOLINE_RUN_DONE, ISOLINE_RUN_TIMED_OUT };
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_tick(isoline_component_store_t* store,
  isoline_tick_result_t* out_result);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_store_run_until(isoline_component_store_t* store,
  const isoline_call_t* call, uint64_t timeout_nanoseconds, isoline_run_outcome_t* out_outcome);
typedef struct isoline_call_t isoline_call_t;
typedef uint8_t isoline_call_state_t; enum isoline_call_state_enum {
  ISOLINE_CALL_RUNNING, ISOLINE_CALL_RETURNED, ISOLINE_CALL_CANCELLED, ISOLINE_CALL_FAILED };
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_func_call_async(const isoline_component_func_t* func,
  const isoline_component_values_t* arguments, isoline_call_t** out_call, wasm_trap_t** out_trap);
ISOLINE_API isoline_call_state_t ISOLINE_CALL isoline_call_state(const isoline_call_t* call);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_call_take_results(isoline_call_t* call,
  isoline_component_values_t** out_results, wasm_trap_t** out_trap);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_call_cancel(isoline_call_t* call);   /* store's thread */
ISOLINE_API void ISOLINE_CALL isoline_call_delete(isoline_call_t* call);   /* lets go; the call runs on */
```

- The wake callback is S1's `IStoreWaker`. It may be called on any thread, spuriously, and on the store's
  thread; it must not block or call into Isoline. Its finalizer runs once, when the store's completion
  queue is gone, so no wake follows it. An asyncio binding calls `loop.call_soon_threadsafe(tick)` from it;
  an epoll loop writes an eventfd it made itself (`docs/c-api.md` shows both). The plan's built-in wake
  handle is dropped: the callback is enough, and adding a handle later is an appended option.
- `isoline_call_t` wraps `PendingCall`; it is weak to its store as every P17a handle is
  (`STORE_DELETED` after the store is gone). There is no completion callback: after a wake the embedder
  ticks (or runs until) and reads `isoline_call_state`. `isoline_call_cancel` is `PendingCall::cancel`,
  on the store's thread; from another thread an embedder interrupts or marshals the cancel.
- `run_until` and `tick` from inside the store (a host callback) are refused: P12's `LoopReentered` →
  `ISOLINE_ERROR_REENTRANT_CALL`. Timeouts are outcomes, never errors (M10 kept).
- An interrupt ends a `run_until` park (`Interrupted` trap, store locked down) and runs no embedder code.
- Tests (`src/isoline/c/ComponentAsync_test.cpp`, `tests/c/async_test.c`): `asyncCall.completesThroughRunUntil`;
  `asyncCall.tickReportsAwaitingHost`; `asyncCall.runUntilTimesOut` (never-settled host call, 20 ms →
  `TIMED_OUT` within 200 ms, no busy spin); `asyncCall.wakeCallbackFromOtherThread` [threading];
  `asyncCall.wakeFinalizerAfterLastWake` (ASan); `asyncCall.interruptEndsRunUntil` [threading], also from a
  `SIGALRM` handler on POSIX, the wake callback not called; `asyncCall.cancelResolvesCancelled`;
  `asyncCall.deleteLetsGo`; `asyncCall.handleAfterStoreDeleteRefused`; `asyncCall.tickInsideHostRefused`;
  `asyncCall.createsNoThread` (no WASI: a plain store makes no thread).
- Commit: `feat(c): drive component stores and async calls from C through the store's own loop`.

### Task 7: async host functions over `IHostCompletion`

```c
typedef struct isoline_host_completion_t isoline_host_completion_t;   /* reference-counted */
typedef void (ISOLINE_CALL *isoline_component_async_func_callback_t)(void* context, isoline_component_caller_t* caller,
  const isoline_component_values_t* arguments, isoline_host_completion_t* completion /* one reference */);
typedef isoline_error_t* (ISOLINE_CALL *isoline_result_producer_t)(void* context, isoline_component_value_builder_t* results);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_component_interface_bind_async_func(isoline_component_interface_t* interface_,
  const char* name, size_t name_length, isoline_component_async_func_callback_t start, void* context, void (ISOLINE_CALL *finalizer)(void*));
ISOLINE_API isoline_host_completion_t* ISOLINE_CALL isoline_host_completion_copy(isoline_host_completion_t* completion);  /* any thread */
ISOLINE_API void ISOLINE_CALL isoline_host_completion_release(isoline_host_completion_t* completion);  /* any thread */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_host_completion_resolve(isoline_host_completion_t* completion,
  isoline_result_producer_t produce, void* context, void (ISOLINE_CALL *finalizer)(void*));   /* any thread */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_host_completion_fail(isoline_host_completion_t* completion, uint32_t embedder_code);  /* any thread */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_host_completion_cancelled(isoline_host_completion_t* completion);  /* any thread */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_host_completion_on_cancel(isoline_host_completion_t* completion,
  void (ISOLINE_CALL *callback)(void* context, isoline_host_completion_t* completion), void* context, void (ISOLINE_CALL *finalizer)(void*));
```

- `resolve` wraps `IHostCompletion::resolve(ResultProducer)`: the C producer runs **on the store's
  thread**, once, with a value builder (Task 2's), or never when the call ended first (its finalizer then
  runs). This replaces the plan's `isoline_staged_values_t` and `complete`/`complete_staged`: there is one
  settle path, any thread.
- The C object keeps an atomic "settled" flag: a second settle is `INVALID_ARGUMENT` (the C++ contract
  would abort), except after a cancel request, where the first wins and the rest do nothing, as in C++.
- The last release unsettled **abandons** the call (controller ruling). After the store is gone, every
  settle is a no-op returning NULL.
- Tests (`src/isoline/c/HostCompletion_test.cpp`, `tests/c/pending_test.c`): `hostCompletion.resolveDuringStart`;
  `hostCompletion.resolveFromOtherThread` [threading]; `hostCompletion.producerRunsOnStoreThread`;
  `hostCompletion.failLocksDown`; `hostCompletion.secondSettleRefused`; `hostCompletion.cancelRequested`;
  `hostCompletion.releasedUnsettledAbandons` (the call deadlocks as `AsyncHost.abandonedCompletionDeadlocks`);
  `hostCompletion.settleAfterStoreDeleteIsNoOp` [threading]; `hostCompletion.releaseRacesSettle`
  [threading] (10'000 rounds, ASan clean, each round settles once).
- Commit: `feat(c): async host functions settled from any thread through counted completions`.

### Task 9: byte streams over the pull model (before Task 8)

- Host producer and consumer as C vtables over `IStreamProducer<uint8_t>` / `IStreamConsumer<uint8_t>`:
  `produce(context, isoline_stream_destination_t*, isoline_stream_finish_t, isoline_stream_waker_t*)` and
  `consume(context, isoline_stream_source_t*, finish, waker)` return `isoline_stream_progress_t`
  (`COMPLETED`, `PENDING`, `DROPPED`, `CANCELLED`) or an error (`HostFailure`).
- `isoline_stream_destination_remaining/_write`, `isoline_stream_source_remaining/_read` are valid only
  inside the callback. `isoline_stream_waker_copy/_wake/_delete`: wake from any thread, after the store
  too (no-op).
- `isoline_component_value_builder_stream(builder, producer)` gives a guest a stream the C producer
  serves; `isoline_component_value_stream_consume(values, value, consumer)` adopts a guest's stream end
  into a C consumer (`HostStream::adopt`). Futures follow the same shape, `isoline_future_*`, bytes only.
- Tests (`src/isoline/c/Streams_test.cpp`, `tests/c/streams_test.c`): `streams.hostProducesGuestReads`
  (1 MiB in 64 KiB chunks, checksum); `streams.hostConsumesGuestWrites`; `streams.pendingThenWakeFromOtherThread`
  [threading]; `streams.guestDropEnds`; `streams.backpressureBounded` (capped RSS).
- Commit: `feat(c): byte streams and futures between C hosts and components`.

### Task 8: the re-entrancy table (after Task 9)

The plan's D7 table is replaced by:

| Call, on the store being driven, from inside a callback | Outcome |
|---|---|
| `isoline_component_store_delete` | deferred to the end of the outermost entry; its calls end `FAILED`, `STORE_DELETED` |
| `isoline_component_store_tick`, `_run_until` | refused: `REENTRANT_CALL` (P12 `LoopReentered`) |
| `isoline_component_func_call` | allowed (P12 D12); the may-enter rule decides (a trap if not) |
| `isoline_component_func_call_async`, `isoline_call_cancel`, `_state`, `_take_results`, `_delete` | allowed |
| host-completion `resolve`/`fail`/`cancelled`/`copy`/`release` | allowed |
| `isoline_component_instantiate` on the same store | refused: `REENTRANT_CALL` |
| value builders and readers, streams' destination/source/waker, `isoline_interrupt_handle_*` | allowed |
| any call on a store from a callback run by that store's teardown | refused: `STORE_DELETED` |

Callback kinds: sync host, async start, result producer, on-cancel, resource destroy, stream produce and
consume, WASI stdio (Task 10). The wake callback and blocking submit are any-thread and must not call in.

### Task 10: WASI grants, options and host

- `isoline_wasi_host_new(options, out)` takes no executor. The host owns a `core::net::EventLoop`
  (`makeDefaultBackend()`), its `BlockingExecutor` (S5) and the native services. The store is driven on
  the loop's thread (P14a's `requireStoreOnLoopThread`): `isoline_component_store_new_wasi` registers a
  store waker that wakes the host's loop, and `isoline_wasi_host_run_until(host, store, call, timeout,
  out_outcome)` alternates loop turns and store ticks (no polling: the waker ends the loop's wait).
  `isoline_component_store_run_until` on a WASI store is refused (`WASI_SETUP`: use the host's drive).
- **Blocking work (decision 3):** `ISOLINE_WASI_OPTION_BLOCKING_THREADS` (keyed limit row, default 2,
  minimum 2) sizes the library pool; `isoline_wasi_options_set_blocking_executor(options, submit, context,
  finalizer)` replaces the pool: `submit(context, isoline_blocking_work_t*)` is called on any thread, and
  the embedder runs the work once with `isoline_blocking_work_run(work)` on a thread of its own (it must
  not run it on the store's thread while the store is driven).
- `wasi.pumpedExecutorRefused` is withdrawn; `wasi.blockingPoolSized` and
  `wasi.embedderExecutorReplacesPool` [threading] are added.

### Task 11: running commands

`isoline_wasi_run_command(host, store, instance, timeout, out_outcome, out_trap)` uses S4's
`wasi::CommandRun` (export name, drive, outcome rows). `isoline_command_outcome_t` keeps its shape (`end`
gains `ISOLINE_COMMAND_TIMED_OUT`; `exit_code` is the `CommandOutcome`'s).

### Task 12: network and TLS

- Network rules and lookups as in the plan. `isoline_wasi_host_define_http` builds S4's
  `wasi::http::ComponentNetwork` over the host's loop, policed resolver and policy.
- **TLS trust:** `isoline_wasi_options_set_tls_trust(options, isoline_tls_trust_t, path, length)` with
  `SYSTEM` (default), `NONE` (https refused, `configuration-error`) and `FILE` (a PEM bundle); a build without
  TLS refuses `SYSTEM`/`FILE` with `WASI_SETUP`.
- **Deferred:** `isoline_wasi_serve_http` and its tests (`serveAnswersOneRequest`,
  `servingUsesAStorePerRequest`). A follow-up issue tracks it.

### Task 13

`smoke_component.py` drives a store from **asyncio** with the wake callback calling
`loop.call_soon_threadsafe` and `tick`/`run_until(0)` on the loop's thread; the event-loop-executor and
wake-handle scenarios are dropped. `async_host.c` waits on an eventfd/pipe it writes from the wake
callback.

### Task 14

`PreconditionRows` sites come from `c-api-require-reach`, now over the store loop
(`LoopReentered` is a value, not a `Require`), `IHostCompletion`'s settle-once contract (guarded by the C
flag), the stream callbacks' buffer contracts, and the WASI loop-thread check. Fuzz rows go to
`tests/fuzz/CApiOperationRows.hpp`. Measurements: one `isoline_component_func_call` over
`ComponentInstance::call`, and one async round trip woken by the wake callback.

## Error codes

From 36, one row each in `ErrorRows`, in this order (the plan's 31–47 renumbered; `EXECUTOR_KIND`,
`CONCURRENCY_SETUP` and `WRONG_THREAD` dropped with the executors):

| Code | Name | From |
|---|---|---|
| 36 | `COMPONENT_DECODE` | component load |
| 37 | `COMPONENT_VALIDATION` | component load |
| 38 | `CORE_MODULE_LOAD` | component load |
| 39 | `UNSATISFIED_IMPORT` | instantiate |
| 40 | `IMPORT_TYPE_MISMATCH` | instantiate |
| 41 | `FOREIGN_INSTANCE` | instantiate |
| 42 | `INSTANTIATION_FAILURE` | instantiate |
| 43 | `VALUE_TYPE_MISMATCH` | values |
| 44 | `VALUE_BUDGET_EXCEEDED` | values |
| 45 | `WASI_SETUP` | WASI |
| 46 | `NOT_A_COMMAND` | WASI |
| 47 | `NETWORK_RULE` | WASI |
| 48 | `WIT` | host interfaces |

`isoline_trap_failure` gains `LOCKED_DOWN`, `CANCELLED`, `STORE_DELETED` (rows appended);
`REQUIRES_ASYNC` and `NO_EXECUTOR` are dropped.

## Review Focus, amended

1. Races with store teardown: a host completion settled from another thread after the store is gone, a
   call handle deleted before its call resolves, a completion released while another thread settles it,
   a stream waker woken after the store: each a no-op or a defined outcome (Tasks 5+6, 7, 9).
2. Hostile values: unchanged.
3. **The interrupt reaches an idle store without running embedder code:** `run_until` parks on the
   store's waiter, which the interrupter ends; the wake callback is not called (Task 5+6).
4. Re-entrant calls from callbacks: the table above (Task 8).
5. WASI escapes: unchanged (Tasks 10, 12).
6. Driving without progress: `run_until` with a timeout returns `TIMED_OUT` within it; `tick` never waits
   (Task 5+6).
