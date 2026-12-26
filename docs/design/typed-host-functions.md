# Typed host functions: the guest calls the host at native speed

Project 2 of the call-speed work ([typed-host-calls.md](typed-host-calls.md) was project 1, #385). Issue
[#416](https://github.com/contour-terminal/isoline/issues/416). Status: approved by the owner, 2026-12-18.

## Intent

Isoline is to be a general-purpose WebAssembly runtime at top speed. #385 made the host's calls into the guest
faster than Wasmtime's on both architectures. This design does the same for the other direction, a guest calling an
imported host function, which is what every embedder's API surface (Contour's included) is made of.

The owner's bar (2026-12-18) is **as fast as possible**: the target is the floor, a plain C++ call through a function
pointer, plus only the checks Isoline cannot drop. Beating Wasmtime is the minimum, not the goal.

### How a guest calls the host today

A call of an import goes through the callee's dispatch row (`runtime::FunctionDispatch`). A host function's row has
no `code`, so the call takes the call site's out-of-line host path, which:

1. stores the arguments to the store's host scratch, one 16-byte cell each;
2. records its exit frame and calls the `CallHost` stub;
3. polls at `FunctionEntry`, looks up the function and its type in the store;
4. decodes every cell into a tagged `runtime::Value`;
5. saves the stack's state for a possible stack switch (`StubCall::mayYield`);
6. calls `runtime::callHostFunction()`: charges the host frame, escapes the arguments, fills default results, opens a
   `HostCallScope`, builds a `HostContext`, makes the virtual call `IHostFunction::call(context, span, span)`, checks
   each result's type, releases the frame, polls at `HostReturn`, normalizes nulls;
7. restores the stack's state, synchronizes the instruction stream, covers the host scratch again, encodes the
   results back into cells;
8. and back in generated code, loads each result from its cell.

## Goals

- **Speed, both architectures, the same weight** (the owner, as for #385). The deciding row is a guest loop calling an
  imported `(i32) -> i32` host function that returns its argument.
  - **Must:** beat Wasmtime 50.0.3's fastest host function a C++ embedder can make, `wasmtime_func_new_unchecked()`
    with epoch interruption on, in **every** published row, by wall clock (ratio + A/A spread < 1.00) and by
    instruction count, on x86-64 and on arm64. The owner's rule from #385: every row, count and time, both archs.
  - **The floor:** the same loop calling a `noinline` C++ function through a function pointer. The result is
    published as the distance to the floor, with every instruction above it attributed to the check that needs it.
    An instruction no check needs is a defect.
- **Every guarantee of today's host call holds**, with the same results, traps, step counts and limits, in every
  engine: an interpreter calls the same typed function through its generic form.
- **Nested calls**: a typed call (#385's `TypedCall`) made from inside a host call takes the fast lane, which #385
  left to this project. A second, smaller milestone, after the first is merged.

## Non-goals

- Component host functions (`component::makeTypedHostFunction`, project 3). They keep today's path until then.
- A C API for typed host functions. It can follow over the same mechanism.
- Making the generic `makeHostFunction` path faster, beyond what shared code gives it.
- Inlining host code into guest code: that needs the host's code at compile time.

## What would make it a failure

- A check dropped to reach the number. "Correctness first" (the ruling on #44) stands.
- A typed host function whose behaviour differs from the same function made with `makeHostFunction`, in any case the
  tests can tell apart.

## Constraints

- x86-64 (System V and Windows, with CET) and arm64 (Linux, macOS and Windows, with PAC and BTI).
- AGENT.md: no `thread_local` in fiber-reachable code, no new dependency, no `NOLINT`, enum class over bool.
- Compile time and code size on quickjs.wasm: more than 1 % of either needs the owner's agreement.

## Approaches considered

- **A. Typed host functions called natively.** The embedder registers a C++ callable with a static signature; generated
  code calls a per-signature C++ thunk with the host's C calling convention, the arguments in registers. The checks
  that remain are inline instructions. The most work; the only one that can reach the floor.
- **B. A leaner generic path.** Raw cells instead of `Value`s, a precomputed per-import record, no lookups or virtual
  call. Less work, perhaps two to three times faster, but the stub, the memory round trip and the indirect call stay.
- **C. Inlining host code.** Needs the host's code when the guest is compiled; rules out every runtime-registered host.

**The owner chose A** (2026-12-18).

## The design

### What the embedder writes

```cpp
auto const twice = runtime::makeTypedHostFunction<int32_t(int32_t)>(
    [](int32_t value) noexcept { return value * 2; });

auto const log = runtime::makeTypedHostFunction<void(int32_t, int32_t)>(
    [&](runtime::HostContext& context, int32_t pointer, int32_t length) noexcept
        -> std::expected<void, runtime::Abrupt> { ... });
```

- The signature maps C++ types one to one, as #385's `TypedCall` does: 32- and 64-bit integers of either sign, `float`,
  `double`, `V128` and `Ref`. No result is `void`; several are a `std::tuple`. Anything else does not compile.
- The callable may take a `HostContext&` first, or not. It may return the result, or `std::expected<Result, Abrupt>`
  to trap or throw. All four shapes are accepted; the thunk is built for the shape it is given, so a callable that
  needs no context and cannot fail pays for neither.
- The callable must be `noexcept`, as today's host callables are.
- The result is an `IHostFunction`, so it is imported exactly where a host function is imported today, and checked
  against the import's type at instantiation as today. Its generic `call()` adapts the spans to the typed callable, so
  every engine runs it.
- A typed host function is `HostOrigin::Embedder`.

### Two kinds of callable: leaf and context

The callable's shape decides what its call must do, and the cheap kind pays only for what it can observe:

- **A leaf callable** takes no `HostContext`. It cannot reach the store: it cannot re-enter the guest, add an
  exception, read `Store::used()`, sweep, switch stacks or publish code. So its call keeps the budget lent to generated
  code (no settle and re-lend), does not count itself among the store's host calls in progress, and saves no stack
  state. It can still trap, if it returns `std::expected`.
  This is the floor path, and the deciding row's.
- **A context callable** takes a `HostContext&` first. Before it runs, the thunk does, out of line in C++, what
  today's stub does around a host call: settles the budget (`StubCall`'s settle; `chargeFrame`, `releaseFrame` and
  re-entry require it), opens a `HostCallScope` (the count that keeps an exception sweep from running inside a host
  call), and saves the stack's state for a switch below it (`mayYield`'s `StackState`); after it returns, it
  restores the state, synchronizes the instruction stream for the thread it returned on, and lends the budget again.
  It is faster than today's path by everything else (no cells, no `Value`s, no lookup, no virtual call, no type check)
  but not at the floor.

### The call

A typed host function's dispatch row keeps `code` null, so every call that reaches it (a direct call of an import,
`call_indirect`, `call_ref`, and the tail calls of each) takes the call site's host path, as today. Its row's
`context` points at its **typed record**: the thunk's address and the callable's. A generic host function's row keeps
`context` null.

The host path tests `context`. When it is null, it does exactly what it does today. When it is not:

1. Records the exit frame, as today (two instructions on arm64, three on x86-64).
2. For a leaf callable, polls at `FunctionEntry` and charges the host frame inline against the lent budget:
   `hostFrameCost()` is known from the import's type at compile time (the reviewer confirmed it depends on the type
   alone), and the step, depth and stack-value budgets are checked as a Wasm callee's prologue checks them. For a
   context callable the thunk does both after it settles, through the store, as today.
3. Moves the arguments from the internal convention to the host's C convention and calls the thunk with the
   execution state and the typed record first. No cells, no `Value`s, no stub, no store lookup.
4. The thunk calls the callable (inlined into it, not virtual), and returns the result in its C register with a status.
5. On a status other than success, an out-of-line path does what today's does with the same outcome: a trap pending,
   or an exception unwound from the exit frame.
6. Releases the frame, polls at `HostReturn`, and moves the result into the internal convention. No inline poll
   exists at a return today, so this is new: an inline poll built as `FunctionEntry`'s is (counting down the lent
   steps), which takes the out-of-line path whenever the store is observed, so that steps and observer notifications
   match the generic path exactly.

The typed record says which kind the callable is, so the host path's two branches are decided by data the record
carries, never by a flag in generated code.

The thunk is a C++ function template, instantiated per signature and callable shape where the embedder calls
`makeTypedHostFunction`; it is the per-signature adapter, so the compiler emits no per-signature code of its own
beyond each call site's moves.

### What must still hold, and how

| Guarantee | On the typed path |
|---|---|
| `FunctionEntry` poll before the host frame | leaf: the inline poll, before the charge. Context: as today |
| Step, depth and stack-value limits | leaf: charged and released inline against the lent budget. Context: settled, then charged through the store as today |
| `Store::used()` and `requireFrameAdmitted()` | only a context callable can read the store, and it runs with the budget settled |
| `HostReturn` poll, and no interrupt replacing an unwinding stack's trap | a new inline poll, out of line when observed; skipped as today when the stack unwinds |
| The exception sweep skipped inside a host call (`HostCallScope`'s count) | context: the scope is opened. A leaf cannot sweep or throw, so it needs none: a `Thrown` it returns names no exception of the store's and is a `HostFailure{ResultMismatch}`, as a generic host function's of a dead exception is |
| Traps and exceptions from the host | the status sends the call out of line to today's pending and unwind paths |
| Result types | typed by construction: nothing to check |
| Reference arguments and results | escaped and null-normalized in the thunk, only for signatures that have them |
| Exception roots and the exit frame | the exit frame is recorded as today, so a sweep or a walk during the call sees the same |
| A stack switch below the host frame (re-entry into a guest whose generic host suspends a fiber) | context: the stack's state saved and restored, and the instruction stream synchronized for the thread the call returned on, as `mayYield` does. A leaf cannot re-enter |
| A host that publishes code or adds a host function or tag during the call | only a context callable can; its return path synchronizes and covers the host scratch again, as today |
| Re-entry (`HostContext::invoke`, a nested `TypedCall`) | works as today; fast in milestone 2 |
| Host roots and the host-return safepoint (P20 D9, D5), in a store with object types | context: the call opens a root scope of its own, as the generic path's does, so the handle of an object a re-entry returned is released when the call returns; its return is a safepoint, where the stress collector collects. A store without object types pays nothing for either, as on the generic path. A leaf takes no handle |
| Exceptions the host borrows (P20 D9), in every store | context: one it made, or a re-entry returned or threw, is pinned for the call (`BorrowedRoots`) and released when it returns, as on the generic path. A call that borrows none opens no scope for it. A leaf borrows none |
| Floating-point environment | the owner's ruling, 2026-12-18, as for #385's typed calls: the guest runs on under the floating-point control the host left, as Wasmtime's do, so the typed path neither reads nor resets it. A context callable's `HostCallScope` resets it as today |
| CET, PAC/BTI, unwind tables | the thunk is ordinary C++; the call site follows the rules the verifier holds today |

### The object format

The host path's code changes, so `ObjectFormatVersion` goes up by one. No section is added.

### Milestone 2: nested calls

Approved by the owner, 2026-12-23, with the plan's four rulings (#416), and amended by the owner's choice of
2026-12-24 for D8: **option C, a re-entry callable** (the "option A" of #416's go/stop comments). The plan is
`2026-12-22-isoline-416-m2-nested-typed-calls.md`; this section holds its decisions as built. The prototype
(`spike/416-reentry-context`, never merged) met the bar on x86-64 at depth 1 and 32 by instructions and time (#416,
2026-12-24).

**What it is.** A *nested typed call* is a call through `api::TypedCall` into a guest function's compiled code, made
while a compiled invocation of the same store is in progress on the current stack and waits in a host call, possibly
recursively (up to `StoreLimits::maxNestedInvocations` or the native stack), on the thread's own stack or a fiber's.
The fast one is a **re-entry callable**'s call back: a third kind of typed host function, beside the leaf and the
context callable, whose callable takes an `execution::ReentryContext&` first (`api::ReentryContext`,
`TypedHostKind::Reentry`). The context offers typed calls back into its store and the caller's memory, nothing else.
So its call, like a leaf's, settles nothing: the budget stays lent to the generated code that called it, and a call
back runs on the lent counters through the **re-entry lane**, which runs the same generated typed entry as #385's lane
and differs only in the C++ around it. Every call back it does not admit takes the checked path,
`HostContext::invoke()`, unchanged; the checked path is the oracle of every test. The bar: beat
`wasmtime_func_new_unchecked()` calling back through `wasmtime_func_call_unchecked()`, in every published row, by time
and count, on both architectures (rows `nested-reentry-{1,32}`, blocking).

**The forms** (D2, D3).

- `TypedCall::call(ReentryContext&, …) -> std::expected<R, Abrupt>`: the re-entry lane where it admits the call, else
  `HostContext::invoke()` inside a host call's frame opened for the call back (the budget settled, the exit frame
  parked, the thread synchronized as it returns, counted among the store's host calls). Its error is the `Abrupt` a
  host function returns, so `return ping.call(context, value + 1);` composes: a `Thrown` stays the store's live
  exception, pinned for the callable's call, thrown on with no copy; a `TypedCall` of another store is
  `HostFailure{ArgumentMismatch}`.
- `TypedCall::call(HostContext&, …) -> std::expected<R, Abrupt>` (ruling 2): the general form, for a context callable
  or a generic host function, which calls as `HostContext::invoke()` does.
- `TypedCall::call(Store&, …)` from inside a host call takes the checked path (`Store::call()`), its errors
  `CallError`; an uncaught exception is copied out, and a host that throws it on adds it again.

Traps, interrupts and host failures pass through every form unchanged.

**The call of a re-entry callable.** Its typed record carries the context tag, so compiled code calls it through the
host path's context branch, as a context callable (the exit frame recorded, the caller written): no codegen change, no
`ObjectFormatVersion` bump. Its thunk's bracket keeps the budget lent: it charges the host frame on the lent stack
values (the adapter checked that it fits), runs the `HostReturn` poll's fast path inline, and spends the exit frame.
Anything else (an abrupt end, the poll's slow path, an observed store's polls) replays through the context callable's
frame (`runTypedContext`) with a body that ends as the callable did, so trap, interrupt, `Thrown` unwinding, the
paused-collection completion and the stress safepoint are exactly a context callable's. A call back the lane does not
take returns its results as `HostContext::invoke()` does, an object among them a handle: the first such call back in a
store with object types opens the call's own root scope, which ends with the call, as a context callable's call opens
one (findings D and E). Called any other way (an interpreter, the generic host path), its context holds the call's
`HostContext`, and every call back takes `HostContext::invoke()`.

**Admission** (D1, D4). One test, a compare per condition; each condition has a case that violates it alone
(`NestedTypedCall.eachRefusalAloneTakesTheCheckedPathWithTheSameResult`):

| Condition | Why |
|---|---|
| The code has a typed entry; no argument or result is a reference | as the outermost lane |
| The context is of a call from compiled code of this store's executor | the floor is set, the outer frames are walkable; holds by construction for a context that holds the lane's state |
| The budget lent with no observer running (one 16-bit word) | the lane runs on the lent counters |
| One more invocation may nest | the checked path traps `CallStackExhausted` |
| The budget is not held, and no `SharedInvocationScope` record is held at this depth | a held record collects the call's refused grows |
| The stack is not unwinding (P12 D13) | an unwinding stack runs no guest code |
| No poll observer (asked when the lane is prepared: a store's observer is its for good); no paused collection | an observed store polls through the store; a paused collection completes first |
| The store's callable generation is the one the lane last prepared | instruction coherence and the host scratch (D9) |
| The entry, its largest area and the stub reserve fit above the floor | the checked path traps the same |
| The stack has a root slot at the next depth | the host had memory for it |

**Reaching the store.** The context of a call from compiled code finds the store and the store's current stack as the
call begins, from the execution state its bracket is given, and keeps them: a call back reaches the stack's counts and
root slots with one load of the context, not through its `TypedCall`'s target, lane and store, a chain of loads whose
end the addresses of nearly every access of the call's begin waited for (some 6 cycles a hop on Zen 5). The callable
calls back from the stack it was called on, whose context is the store's current one whenever it does.

**State** (D5, D6, D12). The call saves the outer invocation's entry stack pointer, fault resume, exit frame and growth
record on the calling C++ frame (`execution::ReentryEntry`), parks the exit frame on the stack, starts the growth record
afresh, counts the invocation at the stack's next depth, and restores all of it on every way out; an abrupt end gives
back the depth and stack values the trap exit dropped, net of what other stacks gained (`leftAfterOthers()`). The
executor's count of invocations in progress is left alone: every reader compares it with zero, and a call back runs
inside the invocation that called the callable, which counts (an increment and a decrement in memory, some 3 cycles a
hop on Zen 5). No
second generated entry. A walk in the nested invocation ends at its own entry; the outer frames are walked from the
parked exit frame.

**The leaf that re-enters** (D6, ruling 1). A leaf takes no context and leaves the budget lent; one that captured the
`api::Store` and calls into it is **refused** before anything runs or is charged: `runtime::invokeChecked()` returns
`HostFailure{LeafReentry}` while the budget is lent, which `Store::call()` reports as a `CallError` of
`CallFailure::HostFailure`. A re-entry callable that calls into the store other than through its context is refused
alike. Every engine refuses it the same way: the generic host path, which the interpreters take and which lends no
budget, closes the store to calls (`runtime::CallsIn`) while a leaf or a re-entry callable runs, and
`invokeChecked()` refuses a call into a closed store as it refuses one while the budget is lent. A re-entry callable's
call back through its context opens the store again for that call alone.

**Stack** (D7). The call back runs under the floor of the invocation that called the host, the state's (a host call
restores it for the stack it returns on), and checks with one compare that the entry fits above it.

**Budgets across the host frame** (D8 = C). Nothing is settled or lent: the call depth, the stack values and the steps
carry on in the execution state, as for the guest's own calls. The host frame's charge is the context callable's,
taken on the lent stack values.

**Threads** (D9). A re-entry callable reaches nothing that could switch threads or publish code: a fiber switches only
in a host call that settled the budget (P12 D6), which a nested host call does, and its return synchronizes the thread
it returns on. So the lane compares only the store's callable generation, which every published code, host function
and tag bumps; a call back it does not admit takes the checked path, which synchronizes the thread (an `isb` on arm64)
and prepares the lane again. A fiber suspended inside a call back and resumed on another thread calls back through the
lane on its return (`NestedTypedCall.callsBackOnAFiberSuspendedInsideAndResumedOnAnotherThread`).

**Floating point** (D10, ruling 4). A call back through the lane runs under the control the host left, as every typed
call does; the lane neither reads nor resets it. One the lane refuses takes `HostContext::invoke()`, which pins the
defaults, as today.

**GC** (D11, per-stack root slots). The nested frames' `CompiledRoots` and their registration live in a slot of the
current stack's `LaneRootSlots`, owned by `runtime::ExecutionContext` (the runtime layer holds them through a
forward-declared deleter): one slot per depth on the stack, the first 64 inline and then chunks of 16, made by the
stack's first call back and never moved, since a linked slot is in the root list by its address. A slot's roots are made
with it, and so is its registration, unlinked (`garbagecollection::RootSourceLink`, which shares the root list's nodes
with `RootSourceRegistration`); a call only links and unlinks it, last as it begins and first as it ends, so the root
order is unchanged, and an unwinding stack unregisters too. A stack's invocations nest LIFO on it, so a slot serves one
call at a time however other stacks begin and end meanwhile (P12 item 13), and the slots move with a fiber to any thread
(P12 D7); no `thread_local`. Linking a registration on the C++ stack cost some 8 cycles a hop more on Zen 5 (#416,
2026-12-24), and making the slot's registration anew for each call some 6 more than linking the one made with it. The
lane never enters a paused collection. What the call back allocated inline is adopted when the outer invocation settles,
as its own allocations are; the host, holding no store, cannot read the heap meanwhile.

**Interrupts, observers, unwinding** (D13). No new poll: the nested function's entry and loop polls and the outer
`HostReturn` poll do what they do today.

## Testing

- **Equivalence:** every test of the generic host path that a typed signature can express, run with the same function
  made both ways, on every engine, with every step and stack-value limit: same outcome, steps and charges.
- **Each guarantee in the table** has a case: a trap and an exception from the host; an interrupt at each poll; a host
  that instantiates a module, adds a host function or tag, or re-enters the guest during the call; reference
  arguments; a refused stack switch.
- **Every way of calling:** direct, `call_indirect`, `call_ref`, and the tail call of each.
- **Signatures:** every type, more arguments than registers on each convention, several results and `V128`, against
  the reference interpreter.
- **Fuzzing:** the differential target links its imports as typed host functions as well as generic ones. 100
  CPU-hours per architecture with no open finding, as for #385.
- **Platforms:** the full lane and the Windows gate.

## Measuring

- The calls runners gain guest-to-host rows: Isoline typed, Isoline generic (today's), Wasmtime unchecked, and the
  native floor. The guest is one loop of calls; per-call cost is the difference of two loop lengths.
- Cells: `(i32) -> i32` with a leaf callable decides. No arguments, eight mixed arguments, two results, `V128`, and a
  context callable that reads the caller's memory are published, and each must beat Wasmtime too.
- Instruction counts by callgrind on both architectures, as for #385.

## Order of work, and when to stop

1. The benchmark rows, so that today's cost, Wasmtime's and the floor are measured in our own harness.
2. A throwaway prototype for `(i32) -> i32` only, with every check in place, on x86-64 Linux, then arm64.
3. If both beat Wasmtime, the full design. If either does not, stop, and bring the owner where the time goes.
4. Milestone 2, nested calls, after the first is merged.

## Left to the builder

- The questions a builder's read raised (budget settling, `HostCallScope`, a switch below the frame, the poll at
  return) are answered above by the leaf/context split.
- The thunk's exact C signature and how its status comes back (a second register, a flag in the execution state).
- Whether the frame charge and the polls are inline at every call site or in one shared sequence, by measurement
  against code size.
- How the code and function generations are read cheaply after the call.
- Names, file layout, and how the work splits into pull requests.
