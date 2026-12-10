# P12: the component model's asynchronous half — design and decisions

*Approved by the owner on 2026-12-10. Decisions marked **(owner)** were ruled by the owner that day;
**(call)** marks a builder-level choice made by the author, open to correction; the rest follow from the spec, the
suites or the code as it stands.*

This note records how roadmap row P12 completes the component model: the decisions it rests on (D1–D19), the
alternatives rejected, the files it touches, and what it leaves out. The work is tracked as Feature issue
[#159](https://github.com/contour-terminal/isoline/issues/159) with one sub-issue per task, linked by *blocked by*
relations. It builds on the seams the synchronous layer left ([component-model.md § Seams for
P12](component-model.md#seams-for-p12)).

## Goal

Isoline runs the asynchronous half of the component model as the pinned reference defines it
(`design/mvp/canonical-abi/definitions.py` at component-model `f78ac03c`): async lifts (callback and stackful)
and lowers, tasks and subtasks, `task.return`/`task.cancel`, waitable sets, streams and futures with partial
copies, cancellation and forwarding, backpressure, `context.get/set`, and the cooperative `thread.*` built-ins.
A guest that blocks suspends a **fiber**; no OS thread is held.

**Done** means: no `async (P12)` skip is left in `docs/conformance.md`. Of its 827 commands in 66 files, every one
whose features P12 turns on runs and passes on the reference, interpreter and compiled engines (both compiled
modes), on every target the synchronous half runs on (Linux, macOS, FreeBSD, Windows; x86-64 and arm64; the
interpreter-only targets such as s390x under qemu), including the CET and arm64 hardening lanes. A command that
needs a feature P12 leaves off is re-reasoned under that feature's gate (D16). P21 Task 19 (`WaitPolicy::Suspend`)
can be built on the fiber primitive without changing it.

**Priorities** (owner, binding): correctness > Isoline performance > development-lifecycle efficiency.

## What the suites need (measured)

- Built-ins, by use in the 56 async files: `waitable-set.*`, `waitable.join`, `task.return`/`task.cancel`,
  `subtask.cancel`/`drop`, `stream.*` and `future.*` (new, read, write, cancel-read/-write, drop-readable/-writable,
  and **forward**, gated by `ComponentFeature::Forward`), `backpressure.inc`/`dec`, `context.get`/`set`, `yield`,
  and the cooperative threads `thread.index`, `new-indirect`, `resume-later`, `suspend`, `yield`,
  `suspend-then-resume`, `yield-then-resume`, `suspend-then-promote`, `yield-then-promote`. (`backpressure.set`
  appears only as removed: `task-builtins.wast` asserts it malformed.)
- 131 async lifts: 96 with a `callback`, **35 stackful** (gate `cm-async-stackful`).
- Feature gates the files run under: `cm-async`, `cm-async-stackful`, `cm-more-async-builtins` (no validator code
  consults `MoreAsyncBuiltins` yet), `cm-forward` (not in the component-model suite's flags today,
  `scripts/tools.lock:319`), `cm-fixed-length-lists` (`async/abi`, `async/stackful`), and `cm64`
  (`async/threading-and-memory64`, 7 commands).
- **Not used:** `error-context.*` (`cm-error-context`), and `thread.spawn-ref`, `thread.spawn-indirect`,
  `thread.available-parallelism` (gated by `SharedThreading`, not `Threading`).
- The spectest host has six async rows (`never-return`, `return-two-slowly`, `echo-slowly`,
  `[method]resource1.never-return`, `unit-future`, …), left undefined today (`tests/spec/ComponentSpectest.cpp`);
  `unit-future` returns a future to the guest.
- Traps the suites assert by message include `deadlock detected: event loop cannot make further progress` (the
  top-level loop), `cannot block a synchronous task before returning` (a sync-typed callee's loop),
  `cannot enter component instance`, `cannot drop busy stream`, `cannot drop waitable set with waiters`.

## Architecture in one page

```
 host thread ─► ComponentStore event loop (scheduler, on the caller's own stack)
                   │  resume / block (fiber switch)
                   ▼
   fiber 1: thread T1 of task A ── interpreter loop / compiled entry ── guest frames ── canon built-in ─┐
   fiber 2: thread T2 of task A (thread.new-indirect)                                                    │ block()
   fiber 3: thread of task B (async lift of another instance, resumed by fiber 1's canon lower)        ◄──┘
```

- **`isoline::fiber`** (new, in `isoline_core`): a stack, a context switch, and nothing about components. Used by
  the component scheduler now, and by `runtime::Store::atomicWait` for P21 Task 19 later.
- **`runtime::ExecutionContext`** (new, in `isoline_core`): the part of a core store's invocation state that
  belongs to one stack (D6). A fiber carries one; the store swaps it on every switch.
- **`component::runtime`** gains `definitions.py`'s concurrency model as data: `Thread`, `Task` (all five
  states), `Subtask`, `WaitableSet`, `StreamEnd`/`FutureEnd`, the `waiting` list and `tick`. Each component
  thread is one fiber; `block()` switches back to whoever resumed it.
- **`component::api`** gains the host's side: async host functions, an async call that returns a pending
  handle, and an explicit event loop (`ComponentStore::tick`/`runUntil`), with the blocking `call` kept as a
  loop over them.

## Decisions

### D1: Fibers, one per component thread; resumers are fibers or the host

Every component-model thread (`definitions.py`'s `Thread`, a continuation) runs on its own fiber. A thread is
resumed by whoever the reference resumes it from: the store's event loop or a sync caller's loop on the host
thread that called in, or **another fiber** — `canon_lift` resumes the callee's new thread from the caller's thread
(`definitions.py:2119`, reached from `canon_lower`), as does `request_cancellation` (470, 476). `resume(thread)`
switches to the thread's fiber and records the resumer; `block()` switches back to it, carrying the reference's
`switch_to` so `suspend-then-resume` chains without returning (the reference's `Thread.resume` loop). The resumer
chain is a linked list through the fibers, never a recursion on the host stack.

*Rejected:* **stackless only** (callback lifts as state machines, no fibers): cannot run the 35 stackful lifts, the
cooperative threads or a synchronous lower that blocks inside guest frames. **Threads as OS threads** (what
`definitions.py` itself does): one OS thread per component thread, the thing P12 exists to avoid.

### D2: A component that cannot block never gets a fiber (owner, accepted 2026-12-10 after the Wasmtime 51 cross-check)

`buildPlans` computes per component whether any of its code can block: an async function type in an import or
export, an `async` canonical option, or a blocking built-in (`waitable-set.wait`, `thread.*`, `yield`, a sync
stream/future copy, …). This is static at load: an async host function must be defined with an async function
type, and linking already matches function types, asyncness included (**call**: a sync-typed import never binds to
an async host function). A component that cannot block keeps today's synchronous path unchanged: no fiber, no
switch, no scheduler, so Contour's extensions pay nothing. One that can runs every thread on fibers, and
`ComponentInstance::call` still works on it (D10): it runs the loop on the caller's behalf.

**Wasmtime 51, for comparison** (`~/usr/src/wasmtime`, tag v51.0.0, the release the suites come from):

- A sync `Func::call` (core or component) runs on the caller's native stack, never a fiber
  (`runtime/func.rs:962-975`, `runtime/component/func.rs:261-347`); only `call_async` enters one, each call taking a
  stack (`runtime/store/async_.rs:238-262`, one finished stack cached per store, at most 64 live fibers by default).
- The choice is the embedder's, by entry point, plus a sticky per-store flag (`async_required`, `runtime/fiber.rs:398`)
  set when an instance has async imports (`component/instance.rs:1195-1201`). Once set, sync calls are refused
  ("requires that *_async functions are used"), and a component `call` refuses async-typed exports outright.
- There is no "can this component block" analysis; a sync-lowered async import is refused at instantiation when no
  fiber can exist.

So Wasmtime also keeps the synchronous path free of fibers; it gets there by making the embedder pick the entry point
and refusing the sync one wherever blocking is possible. Isoline gets the same zero cost by deciding statically, and
keeps one entry point (`call`) valid for every component, which is the simpler embedding contract. The cost is the
analysis in `buildPlans` (a pass over canonical definitions and types, linear in the component) and two call paths
behind one plan flag. *Rejected:* Wasmtime's sticky-flag model (an embedder API split by asyncness, and Contour would
need two call paths); fibers for every call (a switch pair and a pooled stack per call, a regression on the path
Contour uses); **lazy migration** onto a fiber at the first block (impossible: frames cannot move between stacks).

### D3: The switch: own assembly on POSIX, Windows Fibers on Windows, ucontext elsewhere (owner, accepted 2026-12-10)

`isoline::fiber` has one `IFiberBackend` seam with three backends, chosen per target by a table row
(`FiberBackendTable`, as `PlatformTable` chooses fault handling):

| Target | Backend | Notes |
|---|---|---|
| Linux, macOS, FreeBSD × x86-64 | `Switch` (assembly, SysV) | callee-saved GPRs, `mxcsr`/x87 CW, rsp; CET shadow stack (D5) |
| Linux, macOS, FreeBSD × arm64 | `Switch` (assembly, AAPCS64) | x19–x30, d8–d15, sp, fpcr; GCS (D5); BTI-clean (`ret`, `bti c` on the entry thunk) |
| Windows × x86-64, arm64 | `WindowsFiber` | `CreateFiberEx`/`SwitchToFiber`: the OS keeps the TIB stack bounds, SEH chain, `DeallocationStack` and CET consistent |
| any other (s390x, …; interpreter only) | `UContext` | `makecontext`/`swapcontext`: slow (a signal-mask syscall per switch), correct |

*Why:* the assembly switch is a few ns and under our control, where we already own the trampolines and their
CET/GCS handling. On Windows, hand-switching the TIB, the guard-page machinery and CET is where hand-rolled fibers
break, and the OS fiber does it correctly (Wasmtime makes the same split). *Rejected:* **ucontext everywhere**
(µs switches, deprecated on macOS, no GCS); **own assembly on Windows** (TIB, `DeallocationStack` and CET
bookkeeping redone by hand: a correctness risk for a few ns); **Boost.Context** (a third-party dependency for
~150 lines of assembly). The `.S`/`.asm` files follow the existing `SharedCopyX86_64.S/.asm` pattern.

### D4: Fiber stacks: sized per engine and mode, reserved lazily, charged at a fixed rate (owner, accepted 2026-12-10)

A fiber stack is one reservation: a guard page below, the usable stack above, committed by the OS as it is
touched. Its usable size is the engine's need plus a **host reserve** (`ComponentLimits::fiberHostReserveBytes`,
default 256 KiB) for the host frames above the guest (lift/lower's ~10 KiB scratch, which stays on the stack, the
interpreter loop, the built-ins):

| Engine | Guest part of the stack |
|---|---|
| reference, interpreter | none: guest frames are on the heap |
| compiled, realtime | `nativeStackBytes` (default 1 MiB) |
| compiled, deterministic | `requiredNativeStack(limits)` (~135 MiB at default limits) |

- **What is charged.** Each live fiber charges its **host reserve** (not its reservation) to the store's
  live-bytes budget before it is mapped. Guest stack use stays bounded by the store-wide `maxCallDepth` and
  `maxStackValues`, which count the frames of every fiber (D6), so the committed guest stack of all fibers
  together is bounded by what one thread's would be. Address space is bounded by a new row **`maxThreads`** (live
  component threads per store, default 1 024; past it `thread.new-indirect` traps and a task's implicit thread is
  refused before it starts). 1 024 × 135 MiB is ~135 GiB of address space at the deterministic default: fine for
  47-bit user space, and the row lets an embedder lower it.
- **Pool** (**call**). A per-store pool keeps a few exited fibers' stacks for reuse (no `mmap`/`munmap` per
  task); pooled stacks are `madvise(DONTNEED)`d past a high-water mark. They are never guest-visible, so they are
  not zeroed.

*Rejected:* one small stack per fiber with the scratch moved to the heap (a compiled guest's grant is the real
need: saving 10 KiB buys nothing); charging the whole reservation to live bytes (one deterministic fiber would
exhaust the 256 MiB default); growable or segmented stacks (not with native code).

### D5: Shadow stacks and guard pages keep working

- **x86-64 CET:** when the process runs with a shadow stack (`ARCH_SHSTK_STATUS` on Linux, else off), each fiber
  gets its own shadow stack (`map_shadow_stack(2)` with a restore token), and the switch does
  `saveprevssp`/`rstorssp` on the token. The compiled trampoline already saves and restores the SSP per entry, so
  an entry on a fiber works unchanged. Tested by the `clang-cet` preset and CI's CET job.
- **arm64 GCS:** the same, with `map_shadow_stack(2)` and `gcsss1`/`gcsss2`, when GCS is enabled for the thread.
  **PAC/BTI:** the switch saves `lr` raw and returns with `ret`; the fiber entry thunk starts with `bti c`.
- **Guard pages:** the fiber's guard page turns a host-frame overflow into a fault on the alternate signal stack
  (per thread, already installed), as on a thread stack today. Compiled code never reaches it (D6).
- **Windows:** `CreateFiberEx` stacks carry the OS guard page; CET with fibers is the OS's (the /CETCOMPAT job).
- Wasmtime 51's fibers do none of this (no `rstorssp`, GCS or `bti` in `crates/fiber`): a process with user shadow
  stacks enabled cannot switch them. Isoline does not copy that gap, because its trampolines already run under CET
  and GCS.

### D6: A core store's invocation state splits into store-wide totals and a per-stack `ExecutionContext`

Today a core store assumes one stack, LIFO: the compiled outermost entry derives `nativeStackLimit` from the
thread's bounds, entries restore saved fields and check `callDepthLeft == entryDepth`, the interpreters keep one
`_depth`, the store one `_invocationDepth`, and `SharedInvocationScope` requires its scopes to end in order. With
fibers, invocations on different stacks interleave. The split:

- **Store-wide, unchanged contract:** `maxCallDepth` and `maxStackValues` count the Wasm frames and stack values
  of **every invocation in progress**, suspended fibers' included. This is `runtime/Limits.hpp:51`'s cross-engine
  contract read literally: a suspended fiber's frames are still in progress. The engines keep these as running
  totals (increment at entry, decrement at exit) instead of saved-and-restored values, so out-of-order exits are
  correct; the LIFO equality checks become per-context checks.
- **Steps** (**call**): every outermost host entry into a component store (`call`, `callAsync`, `tick`,
  `runUntil`) starts one step budget, and every fiber resumed under it charges that budget. A fiber suspended under
  one entry and resumed under the next charges the next.
- **Per stack, in `runtime::ExecutionContext`:** the stack's bounds (replacing `IStackBounds`'s one thread-wide
  answer while a fiber runs), the compiled per-invocation fields (`entryStackPointer`, `faultResume`,
  `nativeStackLimit`, `pending`), the nesting of host-to-Wasm re-entries (so **`maxNestedInvocations` is per
  stack**: it guards a stack's host frames, and 80 suspended tasks must not exhaust it), and the chain of
  invocation scopes (`SharedInvocationScope` stays LIFO per stack). The thread's own stack has one; each fiber has
  one; the switch swaps the store's current pointer.

This touches all three engines and `runtime::Store`, which is why it is its own task (3) before any component
work runs on a fiber.

### D7: Threads may resume on another OS thread; nothing caches thread identity across a switch

A store remains used by one thread at a time (as today), but a suspended fiber is resumed by whichever thread
drives the store next. Isoline has no `thread_local` outside tests, and the switch is an opaque out-of-line call,
so the compiler cannot keep a TLS address across it. The rule goes into `AGENT.md`: **no `thread_local` in
fiber-reachable code**, checked by a lint in `scripts/`. *Rejected:* pinning a store to its first thread (it
breaks embedders that move a store between calls, which is allowed today).

### D8: The concurrency model is `definitions.py`'s, transcribed as data

`Thread`, `Task` (`Initial, Started, PendingCancel, CancelDelivered, Resolved`), `Subtask` (`Starting, Started,
Returned, CancelledBeforeStarted, CancelledBeforeReturned`), `WaitableSet`, `Waitable` with its pending event,
`StreamEnd`/`FutureEnd` with their copy state, the instance's `may_leave`, `backpressure`, `num_waiting_to_enter`
and `exclusive_thread`, and the store's `waiting` list, each as the reference has it. The handle-entry variant gains
the waitable kinds (subtask, stream end, future end) and `WaitableSet`; `resourceHandleAt` traps `WrongHandleType`
on them. `TaskStack`'s innermost-only and second-resolve checks become the reference's traps. Every `trap_if` is a
row of a trap table with the suites' message. Every queue and table is capped and charged, so the layer's three
rules hold: no recursion on guest input, memory linear and capped, spec messages win.

### D9: Scheduling is deterministic: the oldest ready thread first

Where `definitions.py` picks at random (`tick`'s candidate, `wait_until`'s optional early return, `WaitableSet`'s
shuffle), Isoline picks deterministically: ready threads in FIFO order of becoming ready, a waitable set's
elements in join order, and `wait_until` never returns early. Any order the reference allows is conformant, and a
fixed one makes runs reproducible. A seeded random order is a test-only option, for the fuzz target (D18).

### D10: The two loops, as the reference has them

- **A sync-typed callee** (`canon_lift` with `not ft.async_`, `definitions.py:2120-2124`): after resuming the
  callee's implicit thread, the resumer runs the **callee instance's** ready threads until the task resolves;
  with none ready it traps `cannot block a synchronous task before returning`. This runs wherever the caller is: on
  the host's stack for `ComponentInstance::call`, or on the calling guest's fiber.
- **The top-level loop** (`Store.tick`, D12) runs any ready thread of the store. `ComponentInstance::call` on an
  async-typed export is `callAsync` + `runUntil`; with no ready thread and no outstanding host completion it traps
  `deadlock detected: event loop cannot make further progress`, and with one outstanding it waits (D12).
- A sync *lower* that blocks waits on its subtask with `wait_until` on its own fiber, as the reference does.

### D11: Async host functions are a completion interface; streams and futures get a full host API (owner, accepted 2026-12-10: the full streaming API now)

**Host functions.** A host function is synchronous (`IHostComponentFunction`, unchanged) or asynchronous:

```cpp
class IAsyncHostComponentFunction {
    virtual std::expected<void, HostFailure> start(HostComponentContext&, canonical::Values const& args,
                                                   std::shared_ptr<IHostCompletion> completion) noexcept = 0;
};
class IHostCompletion {   // any thread; exactly one of resolve/fail/cancelled, once
    virtual void resolve(ResultProducer produce) = 0;  // produce(ValueBuilder&) runs on the store's thread
    virtual void fail(HostFailure) = 0;
    virtual void cancelled() = 0;                      // only after onCancel (D13)
    virtual void onCancel(std::function<void()>) = 0;  // called on the store's thread when the caller cancels
};
```

`Linker::defineAsyncFunction` registers one; `FunctionTypeSpec` gains `Asyncness`. A completion from another thread
posts to the store's completion queue (mutex-guarded, the one lock in the layer) and wakes the loop through the
existing `IInterruptWake` seam. Results are **built on the store's thread** by the producer the host passes, because
every budget charge is taken there (`canonical/Values.hpp:70-71,130`). A sync-lowered call of one blocks the guest's
fiber; an async-lowered call returns a subtask. This covers both of Wasmtime's forms (`func_wrap_async`,
`func_wrap_concurrent`).

**Streams and futures** follow Wasmtime 51's producer/consumer shape (`component/concurrent/futures_and_streams.rs`),
in C++ and without Rust's `Future`. Every call into them happens on the store's thread; another thread reaches them
only through a `Waker` (a wake handle posting to the completion queue).

```cpp
enum class StreamResult : uint8_t { Completed, Cancelled, Dropped };
enum class Progress : uint8_t { Ready, Pending };     // Pending: the host keeps the Waker and wakes later

template <typename T> class IStreamProducer {          // the host is the writer
    virtual std::expected<std::pair<Progress, StreamResult>, HostFailure>
        produce(StoreContext&, Destination<T>&, Finish finish, Waker waker) = 0;
};
template <typename T> class IStreamConsumer {          // the host is the reader
    virtual std::expected<std::pair<Progress, StreamResult>, HostFailure>
        consume(StoreContext&, Source<T>&, Finish finish, Waker waker) = 0;
};
// IFutureProducer<T>::produce -> optional<T> (or Pending); IFutureConsumer<T>::consume(T).
// HostStream<T>::create(store, producer) -> the readable end to hand a guest;
// HostStream<T>::pipe(store, readableEnd, consumer) to read one a guest handed over; close(); the same for HostFuture<T>.
```

- **Buffers.** `Destination<T>` and `Source<T>` copy through the guest's buffer with the canonical ABI's lift and
  lower; for `stream<u8>` (and other primitive element types) they also offer **direct** access to the guest's bytes
  (`Source::direct()`/`Destination::direct()` as `std::span`), so a byte stream is one copy, as Wasmtime's
  `DirectSource` is. Element counts follow the reference (`Buffer.MAX_LENGTH = 2^28 − 1`, zero-length copies as
  readiness probes).
- **Backpressure** is the guest's buffer size and the host's `Pending`: a producer is asked for at most what the
  pending read has room for, and keeps the rest.
- **Cancellation:** `Finish::Yes` asks the host to finish the copy now and answer `Cancelled` (the guest's
  `cancel-read`/`cancel-write`); a dropped end answers `Dropped`. An end the host holds is tracked like the host's
  owns (capped by `maxHostOwns`, charged, destroyed with the store) and closed when its handle is dropped.
- **Typed layer:** `api::typed` maps `HostStream<T>`/`HostFuture<T>` by one `TypeOf` row each; an adapter in its own
  header turns a `core::async::Task<R>` into an async host function, so the core API depends on no coroutine library.

*Rejected:* `core::async::Task` in the interface (it ties every embedder to core-cpp's executor model); a polling
`poll()` on async host functions (busy loops); results built on the completing thread (races on the store's budgets);
a minimal host end now and the streaming API later (the owner chose the full API now).

### D12: The embedder drives the loop explicitly when it wants to

`ComponentStore` gains `callAsync(instance, function, args) -> PendingCall` (results, or cancel), `tick()` (run one
ready thread: `definitions.py`'s `Store.tick`), and `runUntil(PendingCall const&, IWaiter&)` (tick until resolved,
waiting on host completions through the injected waiter, interruptible; with nothing ready and nothing outstanding it
returns `Idle` rather than trapping, as Wasmtime's `run_concurrent` returns pending). The blocking `call` is `callAsync` +
`runUntil` with the default waiter. Contour's model, one store per extension driven from its own loop, gets `tick`.

**Re-entry** (**call**): a host function called from a guest may call back into the store, as today. The
reference forbids `tick` at nesting > 0 (`definitions.py:557`), so a re-entrant call runs only the sync-callee loop
of D10: if its callee needs the top-level loop to make progress, it traps `cannot block a synchronous task before
returning`. `tick`/`runUntil` from inside a host function is refused with a named `ComponentCallError`.

### D13: Cancellation follows the reference; dropping a store unwinds its fibers

- Guest cancellation (`subtask.cancel`, `task.cancel`, `stream`/`future` `cancel-*`) is `definitions.py`'s. A
  host's `PendingCall::cancel()` is `Store.invoke`'s `on_cancel`. An async host function learns of it through its
  `onCancel` callback and answers `cancelled()` or resolves anyway.
- **Unwinding a suspended fiber** (store dropped, lockdown, a trap elsewhere): the fiber is resumed with an
  *unwind* request. The switch point returns `Abrupt::Unwound` to the built-in that blocked, which returns it as a
  trap through the guest frames exactly as any trap does (the trampoline's trap exit; the interpreters' `Flow`).
  Every C++ frame on the fiber is left by return, so RAII and the budgets give everything back. No fiber is ever
  freed with live frames.
- Any trap in a thread locks down the store (the component model's D6), then unwinds every other fiber.

### D14: `flattenFunction` keys on the option; async ABI shapes per the reference

`flattenFunction(type, options, direction)` takes the canonical options. The async branch uses
`MaxFlatAsyncParams` (4) and the callback/stackful result shapes, and `task.return`'s signature is checked
against the lift it ends. Stream and future copies lift and lower element runs through the existing interpretive
lift/lower (the component model's D3), into guest buffers or between two guests (`same-component-stream-future`).

### D15: Every async trap and refusal keeps the stage and message the suites assert

As in the synchronous half (the stage-fidelity ruling): validation refusals happen at the stage wasm-tools reports,
traps carry the reference suite's text, and every new one is a row of the existing trap and refusal tables.

### D16: Feature gates flip with their spec files; 64-bit component memories come in (owner, accepted 2026-12-10)

P12 flips to `Implemented`, each in the task that makes its files pass: `Async`, `StackfulAsync`, `Threading`
(cooperative threads; `spawn-*` and `available-parallelism` stay under `SharedThreading`, refused),
`MoreAsyncBuiltins` (validator support added), `Forward` (added to the component-model suite's flags),
**`FixedLengthLists`** (`async/abi`, `async/stackful`) and **`Memory64`**.

- **`Memory64` overturns the component model's D14 (32-bit addresses only).** The canonical ABI is parameterized on
  the pointer type of the canonical options' memory, as `definitions.py`'s `ptr_type`/`ptr_size` are: a
  `LiftLowerContext` carries it, layouts of `list`/`string` (and buffers of stream/future copies) take their pointer
  and length size from it, `realloc` and `task.return`/`thread.new-indirect` signatures take `i64` where the
  reference says so, and every bound check is done in 64-bit arithmetic. It turns on `async/threading-and-memory64`
  (7 commands) and the 36 `gated 🐘` commands of `component-wasm-tools memory64/*`.
- `ErrorContext` stays refused: the suites don't use it.

### D17: The suites run; skips shrink per task

`scripts/import-spec-tests.py` drops the `async (P12)` file skip per file as each passes, and the spectest host
defines its six async rows on `IAsyncHostComponentFunction`. Any command the oracle (whose component-model pin
differs from the suite's) cannot judge is re-reasoned `oracle unavailable`, with the reason. Each task's PR carries
the files it makes pass, on all three engines.

### D18: Testing beyond the suites

- `isoline::fiber`: unit tests per backend (the switch preserves callee-saved and FP control state, deep recursion
  to the guard, unwinding, resuming on another thread, CET/GCS when enabled), run under ASan (the switch calls
  `__sanitizer_start/finish_switch_fiber`) and TSan (`__tsan_create/switch_to_fiber`).
- `ExecutionContext`: interleaved invocations on two stacks keep depth, stack values, steps and nesting right on
  every engine.
- Scheduler and built-ins: unit tests against `definitions.py`'s behaviour, built with the test builder.
- A fuzz target `component_async` (seeded schedule, D9) checks that the engines agree on trap or result.

### D19: Performance bar

- A component that cannot block: no change (D2), checked by the existing component call benchmarks.
- A fiber switch round trip ≤ 20 ns on the 9950X3D and on the M1 (assembly backends), and an async call to an
  async export that returns at once within 2× a sync call of the same signature. Measured and reported, not gated
  per cell.

## Files

- New: `src/isoline/fiber/` (`Fiber.hpp/.cpp`, `FiberStack*.cpp`, `SwitchX86_64.S`, `SwitchArm64.S`,
  `FiberWindows.cpp`, `FiberUContext.cpp`, `FiberBackendTable.hpp`, tests); `src/isoline/runtime/ExecutionContext.*`;
  in `src/isoline/component/runtime/`: `Scheduler`, `Threads`, `Waitables`, `Streams`, `AsyncBuiltins` (with tests);
  `component/api/AsyncHost.hpp`; `component/api/typed/AsyncTask.hpp`.
- Changed: `runtime/Store.*`, `runtime/Limits.hpp` (D6's wording), `interpreter/Interpreter.*`,
  `reference/ReferenceInterpreter.*`, `execution/CompiledExecutor.cpp`, `execution/StackBounds*` (D6);
  `component/runtime/HandleTable.hpp`, `Resources.*`, `Calls.*`, `Builtins.*`, `Plans.*` (D2), `canonical/Layout.*`
  (D8, D14, fixed-length lists); `component/validate/Validator.cpp`, `component/Features.hpp`,
  `component/Limits.hpp` (D4, D16); `component/api/ComponentStore.*`, `Linker.*`, `canonical/Values.*`
  (D11, D12); `tests/spec/ComponentSpectest.*`, `scripts/import-spec-tests.py`, `scripts/tools.lock` (`cm-forward`),
  `docs/conformance.md`, `docs/embedding.md`, `docs/design/component-model.md`, `AGENT.md` (D7's rule).

## Task outline (for the plan)

1. `isoline::fiber`: stacks, pool, the assembly backends (x86-64, arm64), shadow stacks, sanitizer hooks.
2. Windows and ucontext backends. *(after 1's interface; parallel with 3)*
3. `ExecutionContext`: per-stack state and store-wide totals in all three engines (D6). *(after 1)*
4. Concurrency core: threads, tasks, subtasks, waitable sets, the scheduler, handle kinds, traps; async lift and
   lower (callback and stackful), `flattenFunction` (D8–D10, D14). *(after 3)*
5. Built-ins: task, subtask, waitable, backpressure, context, `thread.*`, `yield`; `MoreAsyncBuiltins`. *(after 4)*
6. Streams and futures, forwarding, zero-length copies, cancellation; `Forward`. *(after 4; parallel with 5)*
7. Host API: async host functions, `callAsync`/`tick`/`runUntil`, the typed adapter, spectest rows (D11, D12).
   *(after 4)*
7b. Host streams and futures: producers, consumers, direct buffers, typed rows (D11). *(after 6 and 7)*
8. Unwinding and lockdown of suspended fibers (D13). *(after 4)*
9. Fixed-length lists and 64-bit component memories in the canonical ABI (D16). *(independent; before 6)*
10. Gate: feature flips, suites, conformance, fuzz target, benchmarks (D16–D19). *(after all)*

## Out of scope

- `error-context` (`cm-error-context`); real parallel threads (`thread.spawn-*`, `available-parallelism`, under
  `SharedThreading`).
- Guest-visible stack switching (the core stack-switching proposal).
- P21 Task 19 itself (`WaitPolicy::Suspend`): it uses `isoline::fiber` and `ExecutionContext` but is P21's.
- Fused adapters for async (P5c).
