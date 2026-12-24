# P12: the component model's asynchronous half — design and decisions

*Approved by the owner on 2026-12-10, revised the same day after the #161 review (the owner ruled D4's reserve and
budget anew). Decisions marked **(owner)** were ruled by the owner; **(call)** marks a builder-level choice made by
the author, open to correction; the rest follow from the spec, the suites or the code as it stands. Where a question
was open, what Wasmtime 51 does was checked first and is cited.*

This note records how roadmap row P12 completes the component model: the decisions it rests on (D1–D21), the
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

**Priorities** (owner, binding): correctness > Isoline performance > development-lifecycle efficiency; the best
long-lived architecture over quick fixes.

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
  top-level loop), `cannot block a synchronous task before returning` (a sync-typed callee's loop, and blocking in a
  start function: `async/dont-block-start`), `cannot enter component instance`, `cannot drop busy stream`,
  `cannot drop waitable set with waiters`.

## Architecture in one page

```
 host thread ─► ComponentStore event loop (scheduler, on the caller's own stack)
                   │  resume / block (fiber switch, only inside a host call: D6)
                   ▼
   fiber 1: stackful thread T1 of task A ── interpreter loop / compiled entry ── guest frames ── built-in ─┐
   fiber 2: thread T2 of task A (thread.new-indirect)                                                      │ block()
   worker fiber: one core call of callback-lifted task B (returned to the pool at EXIT/WAIT/YIELD)        ◄──┘
```

- **`isoline::fiber`** (new, in `isoline_core`): a stack, a context switch, and nothing about components. Used by
  the component scheduler now, and by `runtime::Store::atomicWait` for P21 Task 19 later.
- **`runtime::ExecutionContext`** (new, in `isoline_core`): the part of a core store's invocation state that
  belongs to one stack (D6). Each fiber carries one; the store saves and loads it at every switch.
- **`component::runtime`** gains `definitions.py`'s concurrency model as data: `Thread`, `Task` (all five
  states), `Subtask`, `WaitableSet`, `StreamEnd`/`FutureEnd`, the `waiting` list and `tick`.
- **`component::api`** gains the host's side: async host functions, host streams and futures, an async call that
  returns a pending handle, and an explicit event loop (`ComponentStore::tick`/`runUntil`), with the blocking
  `call` kept as a loop over them.

## Decisions

### D1: Stackful threads own a fiber; callback-lifted calls borrow a worker fiber; resumers are fibers or the host

- **A stackful thread** (a stackful lift's implicit thread, a `thread.new-indirect` thread) runs on its own fiber
  for its whole life: it can block anywhere in its frames. Its life starts when it enters: an async-typed call
  that may not enter its instance yet (backpressure, the exclusive lock, calls queued before it) is **staged**
  with no fiber, waiting on its entry in FIFO order, and takes its stack only when a tick starts it (#246, as
  Wasmtime 51's `stage_call()` keeps `ConcurrentInstanceState::pending`); a staged call cancelled meanwhile is
  resolved on its canceller's stack and never takes one.
- **A callback-lifted implicit thread** has no frames while it is parked between callbacks. Each of its core calls
  (the callee, then each `callback`) runs on a **worker fiber** taken from the store's pool and given back when the
  call returns `EXIT`, `WAIT` or `YIELD`; its loop state (`definitions.py:2088-2113`: the code, the waitable set,
  the cancellable flag) is a small struct on the task. Wasmtime 51 does the same with its reused worker
  (`component/concurrent.rs:1711`, `run_on_worker`). For a component that cannot block (D2) the call runs on the
  resumer's stack, with no worker fiber.
- **Resumers.** A thread is resumed by whoever the reference resumes it from: the store's event loop or a sync
  caller's loop on the host thread that called in, or **another fiber** — `canon_lift` resumes the callee's new
  thread from the caller's thread (`definitions.py:2119`, reached from `canon_lower`), as does
  `request_cancellation` (470, 476). `resume(thread)` switches to the thread's fiber and records the resumer;
  `block()` switches back to it, carrying the reference's `switch_to`, so `suspend-then-resume` chains without
  returning (the reference's `Thread.resume` loop). The resumer chain is a linked list through the fibers, never a
  recursion on the host stack.

*Rejected:* **stackless only** (callback lifts as state machines, no fibers): cannot run the 35 stackful lifts, the
cooperative threads or a synchronous lower that blocks inside guest frames. **Threads as OS threads** (what
`definitions.py` itself does): the thing P12 exists to avoid. **A fiber per callback task for its whole life**: a
parked task would hold a fiber (and on the deterministic compiled row a ~135 MiB reservation) with no frames on it,
and `maxThreads` would cap concurrent requests.

### D2: A component that cannot block never gets a fiber (owner, accepted 2026-12-10 after the Wasmtime 51 cross-check)

`buildPlans` computes per component `Blocking { Never, May }` (an `enum class : uint8_t`, `Never` = 0) from a table
of the definitions through which code can block **on a stack**:

- a stackful async lift (its implicit thread may block anywhere);
- a synchronous lower of an async-typed function (the caller waits for the subtask);
- a blocking built-in: `waitable-set.wait`, the synchronous stream/future copies and cancels, synchronous
  `subtask.cancel`, `yield`, and every `thread.*` built-in that suspends or yields;
- `thread.new-indirect`: it blocks nothing itself, but the thread it creates is stackful and needs a fiber.

Callback lifts and async lowers alone do not make a component `May`: a callback core call returns to its loop, and an
async lower returns `BLOCKED` instead of waiting. A new blocking built-in is one row of the table. This is static at
load: an async host function must be defined with an async function type, and linking already matches function
types, asyncness included (**call**: a sync-typed import never binds to an async host function). A `Never` component
keeps today's synchronous path unchanged: no fiber, no switch, no scheduler, so Contour's extensions pay nothing. A
`May` component runs its stackful threads and its callback calls on fibers (D1), and `ComponentInstance::call` still
works on it (D10). A block where the current stack is not a fiber traps (D10), so a miss in the table is a named
trap, never undefined behaviour; a test-only "force fibers" policy runs every suite through the fiber path as well.

**Wasmtime 51, for comparison** (`~/usr/src/wasmtime`, tag v51.0.0, the release the suites come from):

- A sync `Func::call` (core or component) runs on the caller's native stack, never a fiber
  (`runtime/func.rs:962-975`, `runtime/component/func.rs:261-347`); only `call_async` enters one.
- The choice is the embedder's, by entry point, plus a sticky per-store flag (`async_required`, `runtime/fiber.rs:398`)
  set when an instance has async imports (`component/instance.rs:1195-1201`). Once set, sync calls are refused, and
  a component `call` refuses async-typed exports outright. There is no "can this component block" analysis.

So Wasmtime also keeps the synchronous path free of fibers, by making the embedder pick the entry point. Isoline gets
the same zero cost by deciding statically and keeps one entry point valid for every component. *Rejected:* Wasmtime's
sticky-flag model (an embedder API split by asyncness); fibers for every call (a switch pair and a pooled stack per
call); **lazy migration** onto a fiber at the first block (frames cannot move between stacks).

### D3: The switch: own assembly on POSIX, Windows Fibers on Windows, ucontext elsewhere (owner, accepted 2026-12-10)

`isoline::fiber` has one `IFiberBackend` seam with three backends. The default is chosen per target by a table row
(`FiberBackendTable`, as `PlatformTable` chooses fault handling), and the backend is **injected at construction** of
the component store's fiber layer, so the `UContext` backend also runs in the Linux CI lane, not only on s390x:

| Target | Backend | Notes |
|---|---|---|
| Linux, macOS, FreeBSD × x86-64 | `Switch` (assembly, SysV) | callee-saved GPRs and rsp; CET shadow stack (D5) |
| Linux, macOS, FreeBSD × arm64 | `Switch` (assembly, AAPCS64) | x19–x30, d8–d15, sp; GCS (D5); BTI-clean (D5) |
| Windows × x86-64, arm64 | `WindowsFiber` | `CreateFiberEx`/`SwitchToFiber`: the OS keeps the TIB stack bounds, SEH chain, `DeallocationStack` and CET consistent |
| any other (s390x, …; interpreter only) | `UContext` | `makecontext`/`swapcontext`: slow (a signal-mask syscall per switch), correct |

**No FP control state is switched** (MXCSR, x87 CW, FPCR): guest code always runs under the defaults the host entry
pins (D7), so a switch has nothing to restore, and saving the whole MXCSR would roll back the sticky flags another
fiber raised (`embedding.md` § the FP environment: flags stay raised). glibc's `swapcontext` does save and restore
the FP environment, so the `UContext` backend carries the raised exception flags across it: it reads them before
`swapcontext` and raises them again after (`fetestexcept`/`feraiseexcept`), so the flags stay raised there too.

*Why:* the assembly switch is a few ns and under our control, where we already own the trampolines and their
CET/GCS handling. On Windows, hand-switching the TIB, the guard-page machinery and CET is where hand-rolled fibers
break, and the OS fiber does it correctly (Wasmtime makes the same split, `crates/fiber/src/windows.rs:110-125`).
*Rejected:* **ucontext everywhere** (µs switches, deprecated on macOS, no GCS); **own assembly on Windows** (TIB,
`DeallocationStack` and CET bookkeeping redone by hand); **Boost.Context** (a third-party dependency for ~150 lines
of assembly). The `.S`/`.asm` files follow the existing `SharedCopyX86_64.S/.asm` pattern.

### D4: Fiber stacks: a guest part per engine, a 1 MiB host reserve with nesting fitted to it, a fiber budget (owner, ruled anew 2026-12-10)

A fiber stack is one reservation, made through the injected `platform::IVirtualMemory` (failures are
`std::expected<FiberStack, FiberError>`, and tests inject them): a guard region below, the usable stack above,
committed by the OS as it is touched. Its usable size is the engine's guest part plus a **host reserve**
(`ComponentLimits::fiberHostReserveBytes`, default **1 MiB**) for the host frames above the guest: lift/lower's
~10 KiB scratch (it stays on the stack), the interpreter loop, the built-ins, and **nested component hops**.

| Engine | Guest part of the stack |
|---|---|
| reference, interpreter | none: guest frames are on the heap |
| compiled, realtime | `nativeStackBytes` (default 1 MiB) |
| compiled, deterministic | `requiredNativeStack(limits)` (~135 MiB at default limits; it already includes `NestedInvocationBytes × maxNestedInvocations`) |

- **The hop cost** is one constant per build configuration: the **largest** per-hop cost measured across all three
  engines and both hop shapes (`Calls.stackPerHop`, `Typed.stackPerDirectReentryHop`), with a 2× margin, plus its
  base; the measurement tests hold the constants to the build.
- **Realtime mode fits nesting to the reserve**, as `StackFit::FitToThisThread` fits a thread: on a fiber, the store
  nests at most `min(maxNestedCalls, maxNestedInvocations, (reserve − base) / hopCost)`. One hop more traps
  `CallStackExhausted`, as on a thread: a guest can never run a fiber into its guard region, on any engine (the
  interpreters have no native stack guard). The 1 MiB default gives release builds the full 80 hops (clang: 80 × 2 ×
  4 704 B ≈ 753 KB); debug builds nest fewer hops on a fiber than on an 8 MiB thread.
- **Deterministic mode never fits**, because a fitted bound would differ per build. There the fiber's host part is
  raised to hold the configured hops, `max(fiberHostReserveBytes, hops × hopCost + base)`, as
  `coverDeterministicStack` already raises `nativeStackBytes` (`api/EngineChoice.cpp`), so every build nests exactly
  `min(maxNestedCalls, maxNestedInvocations)` hops. The budget is still charged the configured
  `fiberHostReserveBytes`, not the raised size, so the charge, and with it the point where `maxFiberStackBytes` is
  reached, is the same in every build. *Rejected:* refusing a deterministic store whose reserve cannot hold the hops
  (with a 2× margin, MSVC debug needs ~2.6 MB for 80 hops, so every deterministic async store would be refused there
  at the defaults).
- **Budgets.** A new row **`maxFiberStackBytes`** (default 1 GiB) is charged each live fiber's **host reserve**
  before its stack is mapped (charge before allocate); `maxLiveValueBytes` keeps its meaning. A new row
  **`maxThreads`** (live component threads per store, default 1 024) bounds address space: past it
  `thread.new-indirect` traps and a task's implicit thread is refused before it starts. Guest stack use stays bounded
  by the store-wide `maxCallDepth` and `maxStackValues` (D6). Wasmtime 51 caps live fibers per store at 64 by default
  (`runtime/fiber.rs:124`) and sizes a fiber at `async_stack_size` (2 MiB) with `max_wasm_stack` (512 KiB) inside it
  (`config.rs:295-297`): the same split into a guest part and a host part.
- **Commit and address space, stated honestly.** Committed memory is a per-fiber high-water mark: a fiber that ran
  deep and then suspends shallow keeps its pages, so the bound is `live fibers × their high-water marks`. A stack
  returned to the pool is decommitted past the pool's resident limit (`madvise(DONTNEED)` / `MEM_DECOMMIT`). Address
  space is `maxThreads × reservation` per store: ~135 GiB at the deterministic defaults, fine on 47-bit user space;
  on 39-bit arm64 kernels (256 GiB of user space, shared by every store of the process) an embedder lowers
  `maxThreads`. A refused mapping is the trap `FiberUnavailable`, which, like the host running out of memory, is not
  deterministic.
- **Pool** (**call**). A per-store pool keeps a few exited fibers' stacks for reuse (no `mmap`/`munmap` per task).
  They are never guest-visible, so they are not zeroed (Wasmtime's `async_stack_zeroing` defaults off too). A pooled
  stack stays charged to `maxFiberStackBytes` until the pool releases it to the OS, so the budget bounds live and
  pooled stacks together.
- **Shadow stacks** (D5) double the reserved address space of each fiber on a CET or GCS process. They are not charged
  (they hold return addresses only and are committed as they are used), but `maxThreads` bounds them too.

*Rejected:* a small stack with the scratch moved to the heap (the guest part, not 10 KiB of scratch, is the real
need); charging the reserve to `maxLiveValueBytes` (async capacity would depend on how many values a guest holds;
the owner chose a dedicated budget); a reserve sized per build for 80 hops (2.6 MB per fiber in MSVC debug);
growable or segmented stacks (not with native code).

### D5: Shadow stacks and guard pages keep working

- **x86-64 CET:** when the process runs with a shadow stack (`ARCH_SHSTK_STATUS` on Linux, else off), each fiber
  gets its own shadow stack (`map_shadow_stack(2)` with a restore token), sized as the kernel sizes a thread's (the
  usable stack's size), so it holds every return address and the kernel's signal frame for a fault on the fiber. The
  switch does `saveprevssp`/`rstorssp` on the tokens.
- **First entry.** A fresh fiber is entered by a start routine that the switch reaches by `jmp` (x86-64) or
  `br x16`/`x17` (arm64), never by `ret`, so nothing has to be seeded on the fresh shadow stack; the start routine
  begins with `endbr64` / `bti c` and never returns: it calls the entry, then switches away for good.
- **Pooled stacks** get a fresh shadow stack on every reuse (the old token was consumed); the old one is unmapped.
- **arm64 GCS:** the same with `map_shadow_stack(2)` and `gcsss1`/`gcsss2`, when `chkfeat` reports GCS enabled.
  **PAC/BTI:** the switch saves `lr` raw and returns with `ret`; the switch routine itself starts with `bti c`
  because the backend seam reaches it through `blr`.
- **Guard pages:** the fiber's guard region turns a host-frame overflow into a fault on the alternate signal stack
  (per thread, D7), as on a thread stack today; D4's fitted nesting and D6's per-stack limit keep guests from it.
- **Windows:** `CreateFiberEx` stacks carry the OS guard page; CET with fibers is the OS's (the /CETCOMPAT job).
- Wasmtime 51's fibers do none of this (no `rstorssp`, GCS or `bti` in `crates/fiber`). Isoline does not copy that
  gap, because its trampolines already run under CET and GCS.

### D6: A core store's invocation state splits into store-wide totals and a per-stack `ExecutionContext`

Today a core store assumes one stack, LIFO. With fibers, invocations on different stacks interleave. The split, and
the mechanism for each engine:

**Where a switch can happen (the invariant everything rests on).** A fiber switches only inside a **host call**: a
canonical built-in or a lowered import, which the core store sees as a host call. In compiled code that is the
`CallHost` stub (`Settles::Yes`); in the interpreters it is their host-call path, which settles too. The switch
**checks** that the lease is settled (`BudgetState::Settled`) and refuses otherwise, so a future caller cannot
switch from an unsettled stub: P21's atomic-wait stubs are `Settles::WhenObserved`, so P21 Task 19 settles before it
suspends. Nothing else switches.

**Store-wide, unchanged contract.** `maxCallDepth` and `maxStackValues` count the Wasm frames and stack values of
**every invocation in progress**, suspended fibers' included (`runtime/Limits.hpp:51` read literally: a suspended
fiber's frames are still in progress). The engines keep them as running totals changed by difference (increment at
entry, decrement at exit), not saved and restored by assignment: the compiled trap path's `callDepthLeft =
entryDepth` / `stackValuesLeft = entryValues` and the `Require(state.callDepthLeft == entryDepth)` check
(`CompiledExecutor.cpp:321`) become per-context differences, so an out-of-order exit gives back exactly its own.

**Per stack, in `runtime::ExecutionContext`.** The thread's own stack has one, each fiber has one:
- the stack's bounds (replacing `IStackBounds`'s single thread-wide answer while a fiber runs);
- the outermost-entry test (`binding.invocations == 0`, `CompiledExecutor.cpp:272`): "outermost" is per context, so
  the first entry on a new fiber sets its own `nativeStackFloor` rather than inheriting another stack's;
- the compiled per-invocation fields: `entryStackPointer`, `faultResume`, `nativeStackFloor`, `exitFramePointer`,
  `exitReturnAddress` (P5b D17's walk start), `resume` (`ResumeTarget`), and the executor record's lease
  (`ExecutorRecord::lent`). `pending` and a stub's `Abrupt` are never live across a host call, so they are checked
  empty at a switch instead of swapped;
- the nesting of host-to-Wasm re-entries (`maxNestedInvocations` and `maxNestedCalls` apply per stack, fitted on a
  fiber, D4), and the count of embedder host functions running on that stack (below);
- the invocation-scope chain: `_invocationDepth`, `_heldDepth`/`_stepsHeld` and the `GrowthRecord` chain.

**The compiled engine's mechanism.** `ExecutionState` stays one per store and executor, pointed at by the pinned
register (r15 / x28, `ContextLayout.hpp:79`): suspended compiled frames hold that pointer in the register and in
spills, so it cannot be swapped. At every switch the store **saves the per-stack fields** of `ExecutionState` into the
suspending fiber's `ExecutionContext` and **loads** the resumed one's. Offsets do not move; `BuildIdentity` already
invalidates cached objects if they ever do. A resumed fiber's compiled frames therefore see their own limit, exit
frame and lease in the same `ExecutionState`. Wasmtime 51 does the same per resume and suspend: `FiberResumeState`
swaps the stack limit, the async guard range and its TLS call state (`runtime/fiber.rs:580-660`).
*As built (Task 3):* the per-stack fields come back at **host return**, not at the switch: the `CallHost` stub keeps
them on the calling stack's frame and restores them when the host call returns (`RuntimeStubs.cpp`'s `StackState`),
and each `CompiledExecutor::enter()` restores its own at its exit. The same values reach the resumed frames, since
compiled code reads them only after that return; while a fiber waits, though, `ExecutionState` holds the stack that
ran last's, which `CompiledRoots`' exit-frame walk must not take for the waiting fiber's. *As built (#238):* the same
`StackState` parks the calling invocation's exit frame on its stack for as long as the host call runs: a record on
its own frame (`runtime::ParkedExit`: the exit frame and the invocation's depth on the stack), linked into
`NativeStackState::parked`, innermost first. A waiting invocation's `CompiledRoots` finds its record there by its
depth, whether another stack ran since or an invocation nested on its own, and only a running one walks from
`ExecutionState`'s. `enter()` pays nothing for it: only host calls that may yield do.

**Invocation scopes across a suspension.** A fiber's invocations are not "made in" the host entry's
`InvocationScope`: each fiber's first core invocation opens its own outermost scope on its own context, joined to the
step budget of the host entry that resumed it (below). Suspending leaves that scope open on the fiber's context;
`tick` returns with it outstanding, which is legal because it belongs to another context (the "scope destroyed while
a call made in it runs" check, `embedding.md:514`, is per context).

**"A call is running" checks.** A suspended fiber is not a running call: the store's re-entrancy checks
(`instantiate`'s refusal while a call runs, `CallerCode::Running`) look only at the current stack chain, so an
embedder may instantiate or call between `tick`s while tasks are suspended, as Wasmtime 51 allows. Teardown is the
exception: it counts suspended fibers and unwinds them first (D13).

**Steps** (**call**): every outermost host entry into a component store (`call`, `callAsync`, `tick`, `runUntil`)
starts one step budget, and every fiber resumed under it charges that budget. A fiber suspended under one entry and
resumed under the next charges the next.

**Exception sweeps visit every stack.** Today `addException` does not sweep while any host function runs
(`_hostCalls > 0`, `Store.cpp:556`), because a host function's locals are no roots. A component built-in or lowering
that a fiber is suspended in holds no core exception reference (the canonical ABI has none), so it must not stop
sweeps. The rule becomes: **a sweep runs only when no stack, running or suspended, has an embedder host function in
progress** (each context counts its embedder host functions, and the store sums them; Isoline's own built-ins and
lowerings are not counted). An embedder host function may hold an unescaped `exnref` in its locals, and once fibers
reach core stores (P21 Task 19) one may be suspended on another stack, so counting only the current stack would be
unsound. A sweep walks every context's frames — the running one from `ExecutionState`, each suspended one from its
saved exit frame — and every `ExceptionRootsRegistration` (already a doubly linked list, so out-of-order
unregistration is fine).

The compiled half of that walk rests on P5b's per-site stack maps and exit-frame recording (P5b D16, D17; Tasks 13
and 14). Until they landed, **a sweep was skipped while a compiled fiber was suspended**, or a compiled invocation
nested on one stack, so the rule was sound before and complete after; since #238 each waiting invocation's roots walk
from its parked exit frame (above), and neither holds a sweep off. Async guests then reclaim exceptions as synchronous ones do, and P20's
GC roots get the walk they need. *Rejected:* keeping the store-wide count of every host call (sweeps would stop
whenever any fiber is suspended, so exception-heavy async guests would hit `ExceptionLimitExceeded` early: a
behaviour difference between sync and async, and P20 would have to redo it).

This touches all three engines, `runtime::Store`, `compiler/ContextLayout.hpp` and `execution/RuntimeStubs.*`,
which is why it is its own task (3) before any component work runs on a fiber.

### D7: Fibers may resume on another OS thread; nothing thread-affine is live across a switch

A store remains used by one thread at a time (as today), but a suspended fiber is resumed by whichever thread drives
the store next (Wasmtime 51 allows this too: `RawFiber` is `Send`, `runtime/fiber.rs:~524-572`, and its resume asserts
no TLS state points into the stack). The compiler may cache a TLS address across any call, opaque ones included (it
treats the thread pointer as invariant within a function), and glibc declares `__errno_location` `const`, so the rule
is about what is live, not about the call being opaque:

- **Nothing thread-affine is live across a switch:** no `thread_local`; no `errno` read after a switch in the same
  function; no C++ exception in flight or catch handler open across a switch (the EH globals are per thread); no
  `JitWriteScope` (macOS's per-thread `MAP_JIT` toggle). The switch sites are a small set of `noinline` functions,
  and a lint in `scripts/` checks them and the absence of `thread_local` in fiber-reachable code.
- **The FP environment belongs to the thread** (`embedding.md:1465`; P12 is the executor it anticipates). The host
  entry (`call`, `callAsync`, `tick`, `runUntil`) pins the defaults on the driving thread before resuming any fiber
  and restores the host's environment when it returns. No fiber-side scope restores a host environment, and the
  switch touches no FP control state (D3).
- **Thread preparation.** A thread that resumes a compiled fiber must hold a `ThreadPreparation`
  (`Engine::prepareThread()`, `embedding.md:147`: the alternate signal stack, the code-memory sync), as a thread that
  calls in must today. As today this is the embedder's contract (`embedding.md:147`), documented for `tick` and
  `runUntil` beside `call`, and checked by a `Require` when a compiled fiber is resumed; moving a store between
  threads between `tick`s needs nothing more.
- **Windows:** the driving thread is converted with `ConvertThreadToFiber` on its first switch if it is not one yet
  (`IsThreadAFiber`), and converted back only if Isoline converted it.

*Rejected:* pinning a store to its first thread (it breaks embedders that move a store between calls, which is
allowed today).

### D8: The concurrency model is `definitions.py`'s, transcribed as data

- **State**, each as the reference has it: `Thread` (with `storage`, two slots, i32 or i64 under cm64, read by
  `context.get/set`; `cancellable`; `index` in the instance's **thread table**, `ComponentInstance.threads`, a
  `Table` separate from `handles`, which `thread.index` and the `thread.*` indices use), `Task` (`Initial, Started,
  PendingCancel, CancelDelivered, Resolved`; `num_borrows`), `Subtask` (`Starting, Started, Returned,
  CancelledBeforeStarted, CancelledBeforeReturned`; lenders), `Waitable` (pending event, `has_sync_waiter`),
  `WaitableSet` (`num_waiting`), `StreamEnd`/`FutureEnd` with their copy state, the instance's `may_leave`,
  `backpressure` (capped at 2^16), `num_waiting_to_enter` and `exclusive_thread`, and the store's `waiting` list.
- **Handles.** The handle-entry variant gains the waitable kinds (subtask, stream end, future end) and
  `WaitableSet`; `resourceHandleAt` traps `WrongHandleType` on them.
- **Callbacks own their state.** `canonLift`'s `OnStart`/`OnResolve` are `CallbackRef`s today: non-owning, for the
  one call they run (`Calls.hpp:72-111`). An async lower returns `BLOCKED` before they run
  (`definitions.py:2188-2213`), so they would dangle. `on_start`/`on_resolve`/`on_cancel` become state owned by the
  `Subtask` (or by the host's `PendingCall`); `CallbackRef` stays on the synchronous path only.
- **`TaskStack` becomes a task table.** Async tasks legitimately end in any order: the innermost-only check is
  **dropped** (the reference has no such trap). Only the second resolve becomes the reference's
  `trap_if(state == RESOLVED)`, beside `trap_if(num_borrows > 0)`. `component-model.md` § Seams for P12 is corrected
  to say so.
- **Traps.** Every `trap_if` is a row of a trap table with the suites' message. Every queue and table is capped and
  charged, so the layer's three rules hold: no recursion on guest input, memory linear and capped, spec messages win.

### D9: Scheduling is deterministic

Where `definitions.py` consults `DETERMINISTIC_PROFILE`, Isoline behaves as if it were `True`: `wait_until` never
returns early, with one exception: `waitable-set.wait` takes an event its set holds already without suspending, as
Wasmtime 51 does (`concurrent.rs`, `waitable_check`) and the reference may (`definitions.py:347`), which the
reference suite's `async/big-interleaving-test` asserts (a stackful callee whose wait finds its event returns
`RETURNED` to an async lower). And `End.cancel` against a **guest** peer notifies at once (988-989). Against a
**host** peer it notifies as soon as the host has answered `Finish::Yes`, whatever the answer: a `Pending` answer
too cancels the copy at once, with the progress already written (Ruling 560/572), and a later wake asks nothing for
it. `Finish::Yes` is asked only of a copy the host has answered `Pending` to, or of one it was never asked to serve:
a copy that waited for a reader or writer the host then piped, whose serve the pipe posted for the store's next turn,
and that the guest cancels before that turn. Only a cancel that comes while the host is serving that very copy (from
inside its own producer or consumer) waits for the serve below it: an async cancel returns `BLOCKED` and the serve
asks `Finish::Yes` once it has answered. A sync cancel waits for that answer, as `definitions.py`'s `cancel_copy`
waits for the copy and Wasmtime 51's sync cancel of a host copy blocks: from a thread of the reading instance that a
loop under the host's call resumed, the serve's answer brings its event, and the copy whose serve it waited for
returns `BLOCKED`, the event being the cancel's (a sync copy, which would wait beside it for that one event, traps
`ConcurrentFutureStreamOp`). No canceller runs on the serve's own thread or stack, which holds the host's frame: a
guest runs inside a serve only through a call the host makes, on a thread and a fiber of its own. When the serve's
answer needs the cancel's own wait (the thread of that very call cancels), nothing can make progress, and the loop it
waits in traps as D10 says: `BlockSync` in a sync-callee loop, `Deadlock` in the top-level one (D11). The remaining
random choices are fixed: `tick` and the sync-callee loop (`definitions.py:2124`, `random.choice`) take the **first
thread, in the store's `waiting` order (the order of `start_waiting`), whose `ready_func` holds**; a waitable set
takes its elements in join order (the reference shuffles). Readiness is a predicate, not an event, so the order is
that of `start_waiting`, not of becoming ready. Any order the reference allows is conformant, and a fixed one makes
runs reproducible. A seeded random order is a test-only option, for the fuzz target (D18).

### D10: The two loops, and blocking outside a task

- **A sync-typed callee** (`canon_lift` with `not ft.async_`, `definitions.py:2120-2124`): after resuming the
  callee's implicit thread, the resumer runs the **callee instance's** ready threads until the task resolves (D9's
  order); with none ready, and no host completion or live `Waker` outstanding (D11), it traps `cannot block a
  synchronous task before returning`; with one outstanding it waits (D12). This runs wherever the caller is: on the
  host's stack for `ComponentInstance::call`, or on the calling guest's fiber.
- **The top-level loop** (`Store.tick`, D12) runs any ready thread of the store. `ComponentInstance::call` on an
  async-typed export is `callAsync` + `runUntil`; with no ready thread and nothing outstanding it traps `deadlock
  detected: event loop cannot make further progress` (Wasmtime 51 traps the same, `AsyncDeadlock`, only on its
  trap-on-idle path: `component/concurrent.rs:1305-1312`).
- A sync *lower* that blocks waits on its subtask with `wait_until` on its own fiber, as the reference does.
- **Blocking where the stack is not a fiber traps.** A core start function runs on the host stack, with no fiber,
  under a synchronous task of its own: a built-in or a sync lower that would block in a start function traps `cannot block a
  synchronous task before returning` (`async/dont-block-start`). The same holds for any block on a non-fiber stack
  (D2's safety net). Resource destructors run on the stack of whoever drops the resource (`resource.drop` lifts and
  lowers the destructor synchronously), so a destructor that blocks traps the same way when that stack is not a
  fiber. A thread the destructor makes with `thread.new-indirect` is not the destructor: it runs on a fiber of
  its own on a later tick, and its sync lower waits there as any thread's does (`canon_lower`'s `wait_until` has
  no destructor clause, `definitions.py` ~2191). Task 4c's F3 clause had it trap `BlockSync`; that clause is
  gone (#262, `AsyncBuiltins.destructorThreadWaitsInSyncLower`).
- **Interrupts and steps:** D19.

### D11: Async host functions are a completion interface; streams and futures get a full host API (owner, accepted 2026-12-10: the full streaming API now)

**Host functions.** A host function is synchronous (`IHostComponentFunction`, unchanged) or asynchronous:

```cpp
class IAsyncHostComponentFunction {
    virtual std::expected<void, HostFailure> start(HostComponentContext&, canonical::Values args,
                                                   std::shared_ptr<IHostCompletion> completion) noexcept = 0;
};
class IHostCompletion {   // any thread; exactly one of resolve/fail/cancelled, once
    virtual void resolve(ResultProducer produce) = 0;  // produce(ValueBuilder&) runs on the store's thread
    virtual void fail(HostFailure) = 0;
    virtual void cancelled() = 0;                      // only after onCancel (D13)
    virtual void onCancel(std::function<void()>) = 0;  // called on the store's thread when the caller cancels
};
```

- **Arguments are owned.** `start` takes `canonical::Values` by value: the host needs the arguments after `start`
  returns, and the owns among them are the host's (the owns rule, `ComponentStore.hpp:155-159`).
- **Completion lifetime.** The completion holds the store's queue through a weak handle: after the store is gone,
  `resolve`/`fail`/`cancelled` are no-ops. A second call on one completion is a checked contract violation.
- **Results are built on the store's thread** by the producer the host passes, because every budget charge is taken
  there (`canonical/Values.hpp:70-71,130`). A producer that fails (a budget, a `HostFailure`) fails the subtask as a
  host failure does today: the call traps and the store locks down (the component model's D6).
- **The wake.** A completion from another thread posts to the store's completion queue (mutex-guarded, the one lock
  in the layer; nothing allocates under it) and wakes `runUntil` through the waiter of the store's existing
  `IWaitEnvironment` (the DI seam that pairs the waiter with its clock), not through the interrupter's
  `IInterruptWake`: a completion is not an interrupt.
- `Linker::defineAsyncFunction` registers one; `FunctionTypeSpec` gains `Asyncness`. A sync-lowered call of one
  blocks the guest's fiber; an async-lowered call returns a subtask. This covers both of Wasmtime 51's forms
  (`Linker::func_wrap_async`, `linker.rs:735`; `func_wrap_concurrent`, `linker.rs:799`).

**Streams and futures** follow Wasmtime 51's producer/consumer shape (`component/concurrent/futures_and_streams.rs`:
`StreamProducer` at 576, `StreamConsumer` at 1069, `FutureProducer`/`FutureConsumer` at 1169/1213), in C++ and
without Rust's `Future`. Every call into them happens on the store's thread; another thread reaches them only through
a `Waker` (a wake handle posting to the completion queue).

```cpp
enum class StreamResult : uint8_t { Completed = 0, Dropped = 1, Cancelled = 2 };  // the reference's CopyResult order
enum class Progress : uint8_t { Pending, Completed, Dropped, Cancelled };          // Pending carries no result

template <typename T> class IStreamProducer {          // the host is the writer
    virtual std::expected<Progress, HostFailure> produce(HostComponentContext&, Destination<T>&, Finish finish,
                                                         Waker const& waker) noexcept = 0;
};
template <typename T> class IStreamConsumer {          // the host is the reader
    virtual std::expected<Progress, HostFailure> consume(HostComponentContext&, Source<T>&, Finish finish,
                                                         Waker const& waker) noexcept = 0;
};
// IFutureProducer<T>::produce -> variant<FuturePending, T, FutureCancelled>; IFutureConsumer<T>::consume(T).
// HostStream<T>: a move-only handle on a readable end the host holds, weak to the store as PendingCall.
// HostStream<T>::create(store, producer); adopt(store, end) for an end a host function was passed;
// pipe(handle, consumer) to read one a guest writes; handOver() into a guest's value; close(), or the
// handle's destruction, drops it. The same for HostFuture<T>.
```

- **Buffers.** `Destination<T>` and `Source<T>` copy through the guest's buffer with the canonical ABI's lift and
  lower; for `stream<u8>` and the other integer element types they also offer **direct** access to the guest's
  bytes (`Source::readDirect()`/`Destination::writeDirect()` hand a callable a `std::span`, during which the
  store may not be entered, so the span cannot go stale), so a byte stream is one copy, as Wasmtime's
  `DirectSource` is. Element counts follow the reference (`Buffer.MAX_LENGTH = 2^28 − 1`, zero-length copies as
  readiness probes).
- **Flow control** (not to be confused with `backpressure.inc/dec`) is the guest's buffer size and the host's
  `Pending`: a producer is asked for at most what the pending read has room for, and keeps the rest.
- **Cancellation:** `Finish::Yes` asks the host to finish the copy now, asked only after a `Pending` answer, or as
  the first ask of a copy a pipe found waiting and the guest cancels before its posted serve ran (D9): a future
  consumer, which never answers `Pending`, is asked it only then, and takes nothing. The host may answer `Cancelled`,
  a final `Completed` or `Dropped`, or `Pending`; the copy ends at once in every case, `Pending` as `Cancelled` with
  the progress already written (D9; Ruling 560/572). `Cancelled` answered to `Finish::No`, and `Completed` to a copy
  that moved nothing over all its asks when asked for something, are `HostFailure{ResultMismatch}`, as Wasmtime 51
  refuses both; like Wasmtime, it counts the whole copy, not the last ask, so a `Completed` to `Finish::Yes` after a
  partial `Pending` is a completion.
- **No re-entrant serve.** A host end's serve is never re-entered (`HostServe`: idle, serving, woken), as
  Wasmtime 51 never polls a producer inside its own poll. While a producer or consumer runs, the guest's copy,
  drop or forward of the very end traps busy; its async `cancel-read`/`cancel-write` returns `BLOCKED` and the
  serve asks `Finish::Yes` once the host answered; a sync cancel waits for that answer (D9), and D10's
  no-progress trap ends a wait the answer itself needs; a wake marks the end woken and
  the serve asks again after a `Pending` answer. The serve holds the endpoint and the buffer across the call.
- **Ends the host holds.** Each carries the host's hold in the end itself: by a handle, as an argument not yet
  settled, or as a result of a guest export not yet adopted. They count with the host's owns against
  `maxHostOwns`, are charged as every end is, and the store destroys what is left with it. A guest taking the end
  suspends the hold, a rollback resumes it, the guest's lift ends it. An argument end a host function neither
  adopts nor returns is dropped when its call settles.
- **What is refused.** A wrongly typed end a host passes a guest traps the lowering `LowerWrongEnd` (the typed
  rows check their types at definition). A host's own stream is not piped to the host, and a guest's forward of
  two host-served ends traps `ForwardHostToHost`: no host serves another, where Wasmtime 51 moves the data
  itself. A consumer's `own` elements are read by kind, not resource type.
- **Live `Waker`s count as outstanding** for D10's deadlock and sync-callee tests: a guest reading a host stream
  whose producer answered `Pending` waits; it does not trap.
- **Typed layer:** `api/Typed.hpp` maps `HostStream<T>`/`HostFuture<T>` by one `TypeOf` row each; an adapter in its
  own header beside it turns a `core::async::Task<R>` into an async host function, so the core API depends on no
  coroutine library.

*Rejected:* `core::async::Task` in the interface (it ties every embedder to core-cpp's executor model); a polling
`poll()` on async host functions (busy loops); results built on the completing thread (races on the store's
budgets); `std::pair<Progress, StreamResult>` (it lets `Pending` carry a meaningless result).

### D12: The embedder drives the loop explicitly when it wants to

`ComponentStore` gains `callAsync(instance, function, args) -> PendingCall` (results, or cancel), `tick()` (run one
ready thread: `definitions.py`'s `Store.tick`), and `runUntil(PendingCall const&)` (tick until resolved, waiting on
host completions through the `IWaitEnvironment`'s waiter, interruptible; with nothing ready and nothing outstanding
it returns `Idle` rather than trapping, as Wasmtime's `run_concurrent` returns pending, `concurrent.rs:1294-1302`).
The blocking `call` is `callAsync` + `runUntil`, trapping `deadlock detected` where `runUntil` would return `Idle`.
Contour's model, one store per extension driven from its own loop, gets `tick`.

**Re-entry** (**call**): a host function called from a guest may call back into the store, as today. The reference
forbids `tick` at nesting > 0 (`definitions.py:557`), and Wasmtime rejects a nested event loop
(`check_event_loop_not_running`), so:

- a re-entrant `call` on a **sync-typed** export runs only the sync-callee loop of D10; if its callee needs the
  top-level loop to make progress, it traps `cannot block a synchronous task before returning`;
- a re-entrant `call` on an **async-typed** export runs only the callee instance's loop, as the sync case does, and
  traps the same way if it cannot finish there;
- `callAsync` at nesting > 0 is allowed (the reference's `Store.invoke` allows it): it starts the task and returns
  its `PendingCall`, which the outer `runUntil` or `tick` drives once the host function returns;
- `tick`/`runUntil` from inside a host function is refused with a named `ComponentCallError`.

*As built (Task 7.2), the work a drain runs* (a result producer, a deferred turn) is host code as a host function is,
and keeps these rules: it may call an export, whose loop (its callee instance's, as above) drains in turn. Wasmtime 51 refuses that
(`check_event_loop_not_running`, `concurrent.rs:1818`; a host future calls the guest through `call_concurrent`, which
only queues the call), but it can tell its embedder so in the type of the call; here the embedder's `call` is one
entry point (D2), and whether an export it calls runs a loop is the guest's choice, so a check would let a guest end
the process, and a refusal would fail a call a host function may make. What nesting must not cost is bounded instead:

- **order**: of two posts the earlier's work begins first, each post's work runs once, whichever drain runs it;
- **recursion**: a drain counts as one invocation on its stack (`maxNestedInvocations`), as a host-to-guest hop does,
  for no guest frame lies between two nested loops on the host's stack: past the cap it traps `CallStackExhausted`;
- **termination**: a drain runs what was posted when it began, and polls the interrupt between two works, as nothing
  else does there; the guest code a work calls charges the entry's step budget;
- **deadlock detection**: a settled host call's record is released before its results are built, so that a loop nested
  under its producer does not wait for a call that only the frames below it could end; and a nested loop, which is
  its callee instance's (a host callee's runs no thread), waits only for the host calls made from that instance's
  side: another's could ready only threads it does not run, so with none of its own outstanding it is BlockSync.

*As built (Task 7.2b), the API:* `callAsync(function, args)` takes no instance (the store is the receiver and the
function names its store, as Wasmtime's `Func::call_concurrent` takes none). What a `PendingCall` keeps (its
arguments until the callee takes them, its results until the embedder does) lives in the store, the handle naming
it by id, so it ends with the store after the unwind; a handle that ends first lets go of its call, which runs on, as
Wasmtime's task runs on once its `call_concurrent` future is dropped (fix round 1). A host call is detached: it still
counts as outstanding, never builds its results, and its failure still locks the store down, as Wasmtime's event
loop polls every host task whoever awaits it. A lifted callee's task is not detached, since a task without a caller
traps (B1's detach, meant for unwound stack callers): its record stays in the store as a sink until the task
resolves, starting the task with the arguments it keeps (where Wasmtime, whose arguments are lowered lazily, still
traps a call dropped before it started) and discarding the results, the owns among them orphaned to the store. `tick`, `runUntil`, `callAsync` and `PendingCall::cancel` each hold an
entry (`ActiveCall`) and one invocation, so a call a drained work makes is nested and runs its callee instance's loop
only. `ComponentInstance::call` on an async export keeps the runtime's loop (the same loop `runUntil` runs, `Idle`
trapping `Deadlock`): re-expressed through `callAsync` it would copy arguments it only lends, and could not run the
callee instance's loop when nested. `TickResult` and `RunOutcome` are the runtime's enums, and `IHostCompletion` the
runtime's interface, which its completion implements: one definition each.

### D13: Cancellation follows the reference; dropping a store unwinds its fibers

- Guest cancellation (`subtask.cancel`, `task.cancel`, `stream`/`future` `cancel-*`) is `definitions.py`'s. A host's
  `PendingCall::cancel()` is `Store.invoke`'s `on_cancel`. An async host function learns of it through its `onCancel`
  callback and answers `cancelled()` or resolves anyway.
- **Unwinding a suspended fiber** (store dropped, lockdown, a trap elsewhere): the fiber is resumed with an *unwind*
  request. The switch point returns the trap code `Unwound` to the built-in that blocked, which returns it as a trap
  through the guest frames exactly as any trap does (the trampoline's trap exit; the interpreters' `Flow`). Every C++
  frame on the fiber is left by return, so RAII and the budgets give everything back. No fiber is ever freed with live
  frames. (Wasmtime 51 disposes of a dropped fiber the same way, by resuming it with an error:
  `runtime/fiber.rs:466-470, 1021-1034`.)
- **Embedder frames on a fiber.** A sync host function that re-enters the store puts embedder frames on the fiber
  (host function → `call` → guest → blocking built-in). While a store unwinds, every entry into it (`call`, drop,
  `callAsync`, `tick`) is refused (`CannotEnter`), so an embedder frame can only return.
- **Unwinding takes no polls** (the `HostReturn` poll of an unwinding host call is skipped, so the interrupt cannot
  replace `Unwound`) and calls no observer.
- Any trap in a thread locks down the store (the component model's D6), then unwinds every other fiber; per-store
  records that live across a suspension (pending guest buffers, host call records) are released after the unwind.

### D14: `flattenFunction` takes the options; async ABI shapes per the reference

Today's `flattenFunction(layouts, function, FlattenContext)` takes the canonical options as well (`AbiOptions`: the
pointer type, async, callback). The async branch uses `MaxFlatAsyncParams` (4, `Layout.hpp:28`) and the
callback/stackful result shapes, and `task.return`'s signature is checked against the lift it ends. Stream and future
copies lift and lower element runs through the existing interpretive lift/lower (the component model's D3), into
guest buffers or between two guests, with the reference's intra-component rule: a component may not read from and
write to the same future or stream when its payload is not numeric (`definitions.py:966`).

### D15: Every async trap and refusal keeps the stage and message the suites assert

As in the synchronous half (the stage-fidelity ruling): validation refusals happen at the stage wasm-tools reports,
traps carry the reference suite's text, and every new one is a row of the existing trap and refusal tables.

### D16: Feature gates flip with their spec files; 64-bit component memories come in (owner, accepted 2026-12-10)

P12 flips to `Implemented`, each in the task that makes its files pass: `Async`, `StackfulAsync`, `Threading`
(cooperative threads; `spawn-*` and `available-parallelism` stay under `SharedThreading`, refused),
`MoreAsyncBuiltins` (validator support added), `Forward` (added to the component-model suite's flags),
**`FixedLengthLists`** (`async/abi`, `async/stackful`, and the 7 `gated 🔧` commands of
`component-wasm-tools fixed-length-lists`) and **`Memory64`**. Until its flip a gate is `Staged`: admitted only by a
feature set the tests and the spec runner make, so no production component reaches a half-built path.

- **`Memory64` overturns the component model's D14 (32-bit addresses only).** The canonical ABI is parameterized on
  the pointer type of the canonical options' memory, as `definitions.py`'s `ptr_type`/`ptr_size` are: a
  `LiftLowerContext` carries it, layouts of `list`/`string` (and buffers of stream/future copies) take their pointer
  and length size from it, `realloc` and `task.return`/`thread.new-indirect` signatures take `i64` where the
  reference says so, and every bound check is done in 64-bit arithmetic. It turns on `async/threading-and-memory64`
  (7 commands) and the 36 `gated 🐘` commands of `component-wasm-tools memory64/*`. Wasmtime 51 has only partial
  groundwork here (`Config::wasm_component_model_memory64`, "very incomplete", with ~33 `FIXME(#4311)` sites), so
  Isoline parameterizes the whole ABI from the start rather than patching sites.
- `ErrorContext` stays refused: the suites don't use it.

### D17: The suites run; skips shrink per task

`scripts/import-spec-tests.py` drops the `async (P12)` file skip per file as each passes, and the spectest host
defines its six async rows on `IAsyncHostComponentFunction`. Any command the oracle (whose component-model pin
differs from the suite's) cannot judge is re-reasoned `oracle unavailable`, with the reason. Each task's PR carries
the files it makes pass, on all three engines.

### D18: Testing beyond the suites

- `isoline::fiber`: unit tests per backend (the switch preserves callee-saved state and leaves FP control state
  alone, deep recursion to the guard, unwinding, CET/GCS when enabled, first entry and pooled reuse under CET), run
  under ASan (the switch calls `__sanitizer_start/finish_switch_fiber`) and TSan (`__tsan_create/switch_to_fiber`);
  allocation-failure injection through the `IVirtualMemory` seam.
- **Migration across threads** under TSan, with `errno` and the FP environment checked after the move (D7).
- `ExecutionContext`: interleaved invocations on two stacks keep depth, stack values, steps, nesting and traps right
  on every engine; an exception sweep with a suspended fiber reclaims what only the running stack held and keeps
  what a suspended stack holds (D6).
- Blocking at instantiation traps (D10); a nesting attempt past the fitted limit on a fiber traps instead of crashing
  (D4).
- Scheduler and built-ins: unit tests against `definitions.py`'s behaviour, built with the test builder.
- A fuzz target `component_async` (seeded schedule, D9) checks that the engines agree on trap or result
  (`docs/fuzzing.md` gains its row).

### D19: Interrupts, polls and steps: a switch is not a poll site

A switch is not a poll site and charges nothing. A thread blocks only inside a canonical built-in or a lowered
import, which the core store sees as a host call (D6). Its resumption returns through that host call's `HostReturn`
poll (one step, the interrupt checked first), so every engine charges a block/resume pair identically and
`PollSiteTable` is unchanged by design. `tick`, `runUntil` and the sync-callee loop check the interrupter before each
resume. Stream and future copies poll at `HostBulk` every `BulkPollBytes` (64 KiB), as lift/lower does. Unwinding
takes no polls (D13).

### D20: Performance bar

- A component that cannot block: no change (D2), checked by the existing component call benchmarks.
- A fiber switch round trip ≤ 20 ns on the 9950X3D and on the M1 (assembly backends), and an async call to an async
  export that returns at once within 2× a sync call of the same signature. Measured and reported in
  `docs/performance.md`, not gated per cell.

### D21: No C API and no cache format change

The component layer has no C surface, so the C API gains nothing. Nothing new is serialized in the AOT cache: any
change to `ExecutionState`'s layout is covered by `BuildIdentity`, which already invalidates cached objects.

## Files

- New: `src/isoline/fiber/` (`Fiber.hpp/.cpp`, `FiberStack*.cpp`, `SwitchX86_64.S`, `SwitchArm64.S`,
  `FiberWindows.cpp`, `FiberUContext.cpp`, `FiberBackendTable.hpp`, tests); `src/isoline/runtime/ExecutionContext.*`;
  in `src/isoline/component/runtime/`: `Scheduler`, `Threads`, `Waitables`, `Streams`, `AsyncBuiltins` (with tests);
  `component/api/AsyncHost.hpp`; the typed adapter header beside `component/api/Typed.hpp`.
- Changed:
  - core (D6, D7): `runtime/Store.*`, `runtime/Limits.hpp` (D6's wording), `runtime/PollGate.*`,
    `interpreter/Interpreter.*`, `reference/ReferenceInterpreter.*`, `execution/CompiledExecutor.cpp`,
    `execution/StackBounds*`, `execution/RuntimeStubs.*`, `compiler/ContextLayout.hpp`, `api/Store.*`,
    `api/Engine.*` (thread preparation);
  - component (D2, D8, D14, D16): `component/runtime/HandleTable.hpp`, `Resources.*`, `Calls.*`, `Builtins.*`,
    `ComponentPlan.*`, `canonical/Layout.*`, `canonical/GuestMemory.*` (`LiftLowerContext` takes the pointer type),
    `canonical/LiftLower.*`, `component/validate/Validator.cpp`, `component/Features.hpp`, `component/Limits.hpp`;
  - component API (D11, D12): `component/api/ComponentStore.*`, `Linker.*`, `Typed.hpp`/`TypedAbi.hpp`,
    `canonical/Values.*`;
  - tests, tools and docs: `tests/spec/ComponentSpectest.*`, `scripts/import-spec-tests.py`, `scripts/tools.lock`
    (`cm-forward`), `tests/fuzz/` (the `component_async` target), `docs/conformance.md`, `docs/embedding.md`,
    `docs/platform.md` (backend rows), `docs/performance.md` (D20's rows), `docs/fuzzing.md`,
    `docs/design/component-model.md` (the seams text, D8), `AGENT.md` (D7's rule).

## Task outline (for the plan)

1. `isoline::fiber`: stacks, pool, the assembly backends (x86-64, arm64), shadow stacks, sanitizer hooks, the D7 lint.
2. Windows and ucontext backends. *(after 1; parallel with 3)*
3. `ExecutionContext`: per-stack state and store-wide totals in all three engines, exception sweeps over every stack
   (D6, D7's FP environment and thread preparation, D19). *(after 1)*
4. Concurrency core: threads, tasks, subtasks, waitable sets, the scheduler, handle kinds, traps; async lift and
   lower (callback and stackful), `flattenFunction`, `Blocking` (D1, D2, D8–D10, D14), and the minimal unwinding a
   store destroyed with suspended fibers needs, so its tests leak nothing under ASan. *(after 3 and 9)*
5. Built-ins: task, subtask, waitable, backpressure, context, `thread.*`, `yield`; `MoreAsyncBuiltins`. *(after 4)*
6. Streams and futures, forwarding, zero-length copies, cancellation; `Forward`. *(after 5 and 8)*
7. Host API: async host functions, `callAsync`/`tick`/`runUntil`, the typed adapter, spectest rows (D11, D12).
   *(after 4)*
7b. Host streams and futures: producers, consumers, direct buffers, typed rows (D11). *(after 6 and 7)*
8. Unwinding at lockdown, embedder frames, record release (D13). *(after 4)*
9. Fixed-length lists and 64-bit component memories in the canonical ABI (D16). *(independent; before 4)*
10. Gate: feature flips, suites, conformance, fuzz target, benchmarks (D16–D20). *(after all)*

## Out of scope

- `error-context` (`cm-error-context`); real parallel threads (`thread.spawn-*`, `available-parallelism`, under
  `SharedThreading`).
- Guest-visible stack switching (the core stack-switching proposal).
- P21 Task 19 itself (`WaitPolicy::Suspend`): it uses `isoline::fiber` and `ExecutionContext` but is P21's.
- Fused adapters for async (P5c).
