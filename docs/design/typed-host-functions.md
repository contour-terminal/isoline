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

Approved by the owner, 2026-12-23, with the plan's four rulings (#416). The plan is
`2026-12-22-isoline-416-m2-nested-typed-calls.md`; this section holds its decisions.

**What it is.** A *nested typed call* is a call through `api::TypedCall` into a guest function's compiled code, made
while a compiled invocation of the same store is in progress on the current stack and waits in a host call: a context
callable or a generic host function calls back into its guest, possibly recursively (up to
`StoreLimits::maxNestedInvocations` or the native stack), on the thread's own stack or a fiber's. It takes a second
lane beside #385's (typed-host-calls.md, "One fast lane"): the **nested lane**, which runs the same generated typed
entry and differs only in the C++ around it, which carries the limits, the stack floor, the budget and the roots over
from the invocation around it instead of starting them. Every call it does not admit takes today's checked path,
unchanged; the checked path is the oracle of every test. The goal is a typed call's price for the call back, held to
the project's bar: beat `wasmtime_func_new_unchecked()` calling back through `wasmtime_func_call_unchecked()`, in every
row, by time and count, on both architectures.

**The two forms** (D2, D3).

- `TypedCall::call(Store&, …) -> std::expected<R, CallError>` routes itself: the outermost lane's test, then the
  nested lane's, then the checked path (`Store::call()`). Its errors are `CallError` exactly as `Store::call()` builds
  them; an uncaught exception is copied out, and a host that throws it on adds it again (`HostContext::addException()`).
- `TypedCall::call(HostContext&, …) -> std::expected<R, Abrupt>`, a second public overload (ruling 2). Nested by
  construction, no `api::Store` captured, and its error is the `Abrupt` a host function returns, so
  `return ping.call(context, value + 1);` composes. Its checked path, and oracle, is `HostContext::invoke()`: a
  `Thrown` stays the store's live exception, pinned for the host's frame (`pinBorrowed()`), thrown on with no copy; a
  `TypedCall` of another store is `HostFailure{ArgumentMismatch}`.

Traps, interrupts and host failures pass through both unchanged.

**Admission** (D1, D4). One test, as data, one row per condition, each with a case that violates it alone:

| Condition | Why |
|---|---|
| The code has a typed entry; no argument or result is a reference | as the outermost lane |
| A compiled invocation is in progress on the current stack (`entries > 0`) and the innermost one waits in a host call that parked its exit frame | the floor is set; the outer frames are walkable; it is not a leaf |
| The budget is not held, and no `SharedInvocationScope` record is held at this depth | a held record collects the call's refused grows |
| One more invocation may nest | the checked path traps `CallStackExhausted` |
| The stack is not unwinding (P12 D13) | an unwinding stack runs no guest code |
| No poll observer; no paused collection | an observed store polls through the store; a paused collection completes first |
| The thread synchronized with the store's code since it last changed | instruction coherence on arm64 |
| The entry fits above the floor | the checked path traps the same |
| The host scratch covers the store's host functions and tags | as the outermost lane |

**State** (D5, D6, D12). The lane saves `entryStackPointer`, `faultResume`, the native stack floor, the exit frame and
the growth record on the calling C++ frame, zeroes the exit frame, sets the floor from the stack's, counts the
invocation and links its roots, and restores all of it on every way out: what `CompiledExecutor::enter()` does around
a nested checked call, without its cells, values, lookups and float scope. No second generated entry, no object format
change; a measurement that asks for one returns to the owner. A walk in the nested invocation ends at its own entry;
the outer frames are walked from the exit frame its host call parked. A nested call is an invocation of its own for
refused grows.

**The leaf that re-enters** (D6, ruling 1). A leaf callable takes no context and leaves the budget lent; one that
captured the `api::Store` and calls back anyway is **refused**: its call fails with an error of its own (a `CallError`
through the store form) from a test on the checked path's entry, never runs with the budget lent, and never ends the
process.

**Stack** (D7). The nested call runs under the floor the outermost entry on its stack set, taken from the stack, and
checks with one compare that the typed entry, its largest area and the stub reserve fit above it. In Deterministic
mode it checks only that it fits within the grant the outermost entry reserved.

**Budgets across the host frame** (D8). The call depth carries on from the outer invocation; the stack values left are
the outer's net of the host frame's charge; the steps are shared; an abandoned nested call nets what other stacks
gained meanwhile (`leftAfterOthers()`).

- **A, eager, measured first:** the lane lends from the settled store and settles at its end.
- **B, lazy, if A misses the bar:** the budget stays lent across a context call; the admission word gains a state for
  it, and whatever in the store needs it settled (`used()`, `chargeFrame()`, `poll()`, an `InvocationScope`,
  `PollGate::lend()`) settles it on demand through its existing slow path.
- **No third callable shape** (ruling 3): if B misses too, the work stops for the owner's decision on the evidence.

The prototype (`spike/nested-typed-calls`, never merged) decides between A and B; its choice is written here.

**Threads** (D9). One sync record `{thread, generation, slot}` serves both lanes; a call it does not admit (a fiber
that migrated under the host frame, code published by the host) takes the checked path, which synchronizes the thread
and records it.

**Floating point** (D10, ruling 4). A nested typed call runs under the control the host left, as every typed call
does; the lane neither reads nor resets it. The outer guest is unaffected: the context callable's `HostCallScope`
restores the defaults when the host returns. This changes what a nested call that took the checked path saw before
(the defaults), and a test pins it.

**GC** (D11). The nested invocation links its compiled roots inline at its depth, adopts what it allocated inline when
it ends, and never enters a paused collection. No root is taken for arguments or results (none is a reference); only
the context form's `Thrown` is pinned, on the cold path. The context callable's return stays a safepoint.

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
