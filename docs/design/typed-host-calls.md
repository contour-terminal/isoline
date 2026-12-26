# Typed calls from the host into compiled code

Issue [#385](https://github.com/contour-terminal/isoline/issues/385). Status: approved by the owner, 2026-12-16.

## Intent

Isoline is to be a general-purpose WebAssembly runtime at top speed. Today a C++ embedder has one way to call a
guest function, the checked `Store::call()`: 45.0 ns for a function that returns its argument (x86-64, the
reference machine, after #390). Wasmtime's typed call takes 7.2 ns. This design gives Isoline a typed call that
beats it, or at least matches it.

It is the first of three projects, each with a design of its own, in this order:

1. **The host calls the guest** (this document).
2. **The guest calls the host**: typed C++ host functions, entered from compiled code without converting each value
   twice. It starts by measuring Wasmtime, for which there is no number yet.
3. **Components**: `component::TypedFunction` on top of 1 and 2, then measured against Wasmtime.

## Goals

- **Speed, x86-64** (the reference machine, wall clock, both runtimes in one run): a typed call of
  `(func (param i32) (result i32) (local.get 0))` against Wasmtime 50.0.3's `wasmtime_func_call_unchecked` with
  epoch interruption on, since Isoline's calls can always be interrupted.
  - **Beat:** ratio + A/A spread < 1.00. This is the target.
  - **Match:** the ratio is within the A/A spread of 1.00.
- **Speed, arm64:** the same target, with the same weight (the owner, 2026-12-16: Isoline has to beat Wasmtime on both
  architectures). On Linux CI both the instruction count and the wall clock must beat Wasmtime's, the wall clock
  with its A/A spread, because the count does not show what an `isb` costs.
- **A match is accepted on neither by default.** Where the measurements show that beating is impossible with every
  check in place, that is the owner's decision, on the evidence.
- **Every guarantee of `Store::call()` holds**, with the same results, traps, step counts and limits.
- **One handle for every engine.** An interpreter runs it through the checked call.

## Non-goals

- Guest-to-host calls and components (projects 2 and 3).
- A C API for typed calls. It can follow, over the same generated code.
- Making `Store::call()` itself faster, beyond what shared code gives it.

## What would make it a failure

- A check dropped to reach the number. "Correctness first" (the ruling on #44) stands.
- A fast path whose behaviour differs from `Store::call()` in any case the tests can tell apart.

## Constraints

- **It runs alongside P5's gates (#81, #89, #104)** and waits for none of them (the owner, 2026-12-16). So that
  neither disturbs the other:
  - P5's measurements, fuzz hours and full lane name the commit they ran on, and stand for it.
  - The generated entry is added beside today's trampoline and adapters, whose code and behaviour do not change, so
    what P5 measured still runs the same instructions.
  - A change that would alter them lands after the gates, or P5's affected evidence is taken again.
- x86-64 (System V and Windows, with CET) and arm64 (Linux, macOS and Windows, with PAC and BTI). A host without a
  generated entry takes the checked call. An MSVC build for Windows arm64 runs no compiled code today
  (`FloatEnvironmentUnpinned`), so its entry is emitted and checked, but not run.
- AGENT.md: no `thread_local` in fiber-reachable code, no new dependency, no `NOLINT`.

## Approaches considered

- **A. Prepare once, keep today's entry code.** The handle keeps what each call looks up now; values go through an
  array. The smallest change, but it is Wasmtime's own approach, so parity is the likely best case.
- **B. Generated entry code per signature.** Arguments stay in registers and generated code does the bookkeeping.
  The best chance to win; the cost is new machine code per target, a format change and fuzzing of its own.
- **C. A first, then B underneath.** Earlier gains, with some of A's code replaced later.

**The owner chose B** (2026-12-16).

## The design

### What the embedder writes

```cpp
auto const add = store.typed<int32_t(int32_t, int32_t)>(function); // std::expected: checked once
auto const sum = add->call(store, 2, 3);                           // std::expected<int32_t, CallError>
```

- `api::TypedCall<Signature>` is a small copyable value, made by `Store::typed()` from a `Function`, or by
  `Instance::typed<Signature>(name)`. The name avoids `component::TypedFunction`.
- Making one fails with an error enum of its own: no such export, not a function, another store's function, or a
  signature that differs from the guest's (naming both).
- C++ types map one to one: 32- and 64-bit integers of either sign, `float`, `double`, `V128` and `Ref`. No result
  is `void`; several are a `std::tuple`. Anything else does not compile.
- `call()` is `noexcept` and takes the store, whose identity it checks, as `Store::call()` does for a `Function`.
  As with every handle, the store passed must be alive.

### One fast lane, and the checked call behind it

A call takes the generated entry only if all of these hold. Otherwise it takes the path of `Store::call()`,
unchanged, so every rare case keeps today's behaviour:

| Condition | Why |
|---|---|
| The function is the guest's and its code has a generated entry | host functions and interpreters have none |
| No poll observer, and the budget is settled | an observed call must poll through the store |
| The outermost call, on the thread's own stack, with no invocation scope held open | nested calls and fibers carry limits over from the call around them |
| The stack's end is known for this thread, settled for the grant, and a Deterministic call's whole grant fits | see "What must still hold"; the main thread on macOS and FreeBSD is below |
| The store's host scratch is large enough, and one more invocation may nest | both can change between calls |
| The host's floating-point control register holds the IEEE defaults | otherwise it must be switched and restored |
| No argument is a reference | a reference must be checked against the store |

Nested calls (a host function calling back into the guest) are refused by this lane. A re-entry callable's call back
(`TypedCall::call(ReentryContext&, …)`) takes a second one, the **re-entry lane** (typed-host-functions.md, "Milestone 2:
nested calls"): it runs the same generated entry, on the budget the compiled code that called the host still holds, so
it lends and settles nothing. What it does around the entry is in C++ on the caller's frame:

- **Admission**, one compare per condition, each sending a call that fails it to `HostContext::invoke()`, unchanged:
  the budget lent to generated code with no observer running (one 16-bit word), one more invocation may nest, the
  budget not held and no held record at this depth, the stack not unwinding, no poll observer and no paused
  collection, the store's callable generation the one the lane last synchronized the thread and covered the host
  scratch for, and the entry, its largest area and the stub reserve above the stack's floor. That the caller is
  compiled code in progress on the current stack, its exit frame recorded, holds by construction: only a call from
  compiled code hands the callable a context with the lane's execution state.
- **State**: the outer invocation's entry stack pointer, fault resume, exit frame and growth record saved, the exit
  frame parked on the stack (so a walk of the outer frames starts at it), the invocation counted at the stack's next
  depth; restored on every way out, and an abrupt end's depth and stack values netted of what other stacks gained.
- **Roots**: the nested frames' `CompiledRoots` and their registration live in a slot of the current stack's
  `LaneRootSlots` (`runtime::ExecutionContext`), one per depth, made by the stack's first call back and never moved:
  linking a registration on the C++ stack cost some 8 cycles more a hop on Zen 5. The slots are the stack's own, so
  they move with a fiber to any thread and never meet another stack's.

The general form, `TypedCall::call(HostContext&, …)`, and `TypedCall::call(Store&, …)` from inside a host call take the
checked path.

**The main thread on macOS and FreeBSD.** macOS maps the main thread's whole stack when the process starts, and
`pthread_get_stacksize_np()` keeps answering that size whatever `RLIMIT_STACK` becomes, so the checked call already
grants all of it. Lowering the limit takes none of it away: in the published kernel source, from xnu-8020 (macOS 12) to
xnu-12377 (macOS 26), the number of bytes `setrlimit()` protects comes out as zero. So the stack is settled whole, and a
test uses it under a lowered limit to find a kernel that changes this. On FreeBSD the question is open, and its main
thread stays on the checked call, as the platform is deferred.

### What the generated entry does

The compiler emits one entry per distinct function signature of a module, shared by every function of that
signature. It follows the host's C calling convention: the entry's record and the function's code first, then the
arguments in the registers C++ passes them in.

1. Saves the host's callee-saved registers, as today's trampoline does.
2. Sets the step budget, the stack-value budget, the call depth and the native stack floor in the execution state.
3. Records its stack pointer, its fault-resume address and the shadow-stack pointer, so that traps and faults leave
   through it as they do through today's trampoline. Walks of the stack, for exceptions and for roots, end at it as
   they end at today's entry adapter: the code index learns it as a part of its own.
4. Moves the arguments to the internal convention and calls the function directly: one call where there are two
   today (trampoline, adapter).
5. Settles the budgets, moves the result to its C++ register, restores the registers and returns.

A single result comes back in a register. Several, or a `V128`, go to memory the caller provides. Whether the call
trapped is read from the execution state's pending record; building the `CallError` is out of line.

### What must still hold, and how

| Guarantee | In the fast lane |
|---|---|
| Step, depth and stack-value limits, `Store::used()` | set on entry and settled on every way out |
| Interruption | unchanged: the function's own entry poll |
| Native stack limit | the same floor as today, and a check that the entry itself fits above it |
| A store moved to another thread (#390) | the thread's key (`IStackBounds::threadKey()`) is compared on every call. On POSIX systems an address, a thread pointer or `pthread_self()` alone is not enough: a later thread can reuse each. On Windows the key stays the reservation's low end, which decides the answer by itself |
| Coherent instructions on arm64 | today every entry runs an `isb`. The fast lane may skip it only where this thread has synchronized since the code it can reach was last published; otherwise it runs it |
| Exnrefs among the results | marked escaped, as `Store::call()` does |
| Exception roots, exit frame | a sweep during the call sees the same roots as today |
| Floating-point environment | read on every call; anything but the defaults takes the checked call |
| Refused grows (`CallError::refusedGrowth`) | reported per call, as today |
| Traps, CET, PAC/BTI, unwind tables | the same rules as today's trampoline, held by the same verifier and structure checks |

The thread key, the floating-point register and, on arm64, the `isb` are the costs that cannot simply be prepared
ahead. They are the main risk to the target, so they are measured first.

### The object format

The generated entries become a section of the cached object, with one offset per signature. The loader checks each
as it checks an adapter: inside the code, at a frame's start, one per distinct signature. `ObjectFormatVersion`
goes up by one.

## Testing

- **Equivalence:** for a set of signatures and guests, every step limit and stack-value limit gives the same
  outcome, steps and charges through `TypedCall` and `Store::call()`, on every engine, in both modes.
- **Each condition of the fast lane** has a case that violates it alone and shows the checked path's result.
- **The #390 case:** a store moved to a second thread whose stack lies where a finished one's did.
- **Signatures:** every type, more arguments than registers on each convention, several results, and `V128`,
  against the reference interpreter.
- **Traps, faults and uncaught exceptions** leaving through a generated entry, under CET and with signed returns.
- **Fuzzing:** the differential target calls each module's exports through both paths. 100 CPU-hours per
  architecture with no open finding, as P5's campaigns.
- **Platforms:** the full lane and the Windows gate.

## Measuring

- `benchmark.py calls` gains typed rows for Isoline, and Wasmtime's checked and unchecked calls through its C API.
- Cells: `(i32) -> i32` decides. No arguments, eight mixed arguments, two results and `V128` are published.
- Compile time and code size on quickjs.wasm are reported. More than 1 % of either needs the owner's agreement.

## Order of work, and when to stop

1. The benchmark rows, so that the target is measured in our own harness.
2. A throwaway prototype for `(i32) -> i32` only, with every check in place: on x86-64 Linux, then on arm64.
3. If both beat Wasmtime, the full design. If either does not, stop, and bring the owner a breakdown of where the
   time goes before building more.

## Left to the builder

- How the thread key is read cheaply on each system, within the rule above.
- Which bookkeeping is generated and which is inline C++ in front of the entry, by measurement.
- How exception roots are registered without a list node per call.
- Names, file layout, and how the work splits into pull requests.
