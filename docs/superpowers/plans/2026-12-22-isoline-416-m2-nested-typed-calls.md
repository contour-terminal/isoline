# Isoline #416, milestone 2: nested typed calls

> **For agentic workers:** REQUIRED SUB-SKILL: use superpowers:subagent-driven-development (recommended) or
> superpowers:executing-plans to carry this out task by task. Steps use checkboxes.

**Status:** draft for the owner's review, 2026-12-22. Nothing is built before the owner approves it and answers the
questions at the end.

**Goal:** a typed host function that calls back into its guest pays a typed call's price for the call back, not a
checked one, with every guarantee of the checked path kept. Measured by a ping-pong (the guest calls the host, which
calls a guest export, both typed) at depth 1 and at depth N, held to the owner's bar on both architectures.

**Architecture:** a second lane beside #385's `TypedLane`: the **nested lane**, which admits a typed call into
compiled code made while a compiled invocation on the same stack waits in a host call. It runs the same generated
typed entry as the outermost lane; what differs is the C++ around it, which carries the limits, the stack floor, the
budget and the roots over from the invocation around it instead of starting them. It is reached from the existing
`TypedCall::call(Store&, …)` and from a new `TypedCall::call(HostContext&, …)`. Because a context callable's own
bracket (settle, scope, stack state, polls through the store) costs about ten times a whole leaf call today, the plan
also takes that bracket apart, behind a prototype and a go/stop gate, as phase 1 of #416 did.

**Tech stack:** C++23, Catch2, the pinned Wasmtime 50.0.3 C API (`scripts/tools.lock`), `scripts/benchmark.py`,
valgrind/callgrind (in colima containers on the Mac, as for #385 and #416 phase 1).

**Spec:** `docs/design/typed-host-functions.md` ("Milestone 2: nested calls") and `docs/design/typed-host-calls.md`
("One fast lane"). Both deferred this milestone to its own plan once phase 2 merged (#422, `18745509`). Once the
owner approves this plan, Task 0 turns its decisions into the design's milestone 2 section.

## What "nested" means here

A **nested typed call** is a call into a guest function's compiled code, through `api::TypedCall`, made while at
least one compiled invocation is in progress on the store's current stack and waits in a host call. In practice:

- A **typed context callable** (`makeTypedHostFunction` with `HostContext&` first) or a **generic** host function
  (`makeHostFunction`) calls back into the guest through a `TypedCall` of an export. The export may be typed or not
  on the guest side: what matters is the C++ side, which is a `TypedCall`.
- **Recursively:** the export calls the host again, which calls back again, up to `StoreLimits::maxNestedInvocations`
  (100 by default) or the native stack, whichever ends first.
- **On any stack:** the thread's own, or a fiber's (P12), since a host function runs on the stack its guest called it
  from.

Through every one of those calls these must behave exactly as the checked path does: interrupts, traps (and faults),
exceptions thrown by the guest and caught by the host or thrown on by it (across the boundary, in both directions),
GC roots and safepoints (P20b), the step budget, the stack-value budget and the call depth, the native stack limit, and
fibers that switch or migrate under the host frame.

A **leaf** typed host function cannot re-enter: it takes no `HostContext` and its call leaves the budget lent and
records no exit frame. One that captures the `api::Store` and re-enters anyway is not a nested call this plan speeds
up (D6, owner question 1).

## Global constraints

- **The bar** (the owner, #416): beat Wasmtime 50.0.3 in every published row, by wall clock (ratio + A/A spread <
  1.00) and by instruction count, on x86-64 and on arm64. The opponent here is a `wasmtime_func_new_unchecked()` host
  function that calls back through `wasmtime_func_call_unchecked()` on its caller's context, epoch interruption on.
- **The target is the floor:** a C++ function calling a C++ function, each through a `noinline` function pointer. Every
  instruction above it is attributed to the check that needs it; an instruction no check needs is a defect.
- **No check dropped to reach the number** ("correctness first", the ruling on #44). Every call the nested lane does not
  admit takes today's checked path, unchanged; the checked path is the oracle of every test.
- **Today's paths keep their code and behaviour:** the outermost lane (#385), the leaf host path (#416 phase 2), the
  generic host path, `Store::call()` and `HostContext::invoke()`. A change to any of them is named in its task and
  measured against its published row, which must not regress beyond its A/A spread.
- **No generated-code change is planned** (D5): no `ObjectFormatVersion` bump, no compile-time or code-size change on
  quickjs.wasm. A task that finds one needed stops and says so on the issue.
- AGENT.md: no `thread_local` in fiber-reachable code (D7 of P12), no `NOLINT`, no new dependency, `enum class` over
  `bool`, `std::expected`, dependency injection, data-driven tables.
- Before every push: the `lint` label, clang-tidy 22 on every changed `.cpp`, the GCC 16 enum-tables check,
  clang-format 22, and the Windows gate with `--force` (every C++ change, the rule since #417).

## Review focus

1. **A trap or fault in a nested call, then one in the outer call.** The outer one must leave through its own entry:
   `entryStackPointer`, `faultResume`, the exit frame and `nativeStackFloor` are restored on every way out of the
   nested call (Tasks 4 and 6).
2. **A host that catches a nested call's exception and throws on.** The outer host-call path unwinds from its own
   exit frame, which the nested call saved and restored (Tasks 4 and 5).
3. **A fiber that migrates threads under the host frame, then calls back.** The new thread has not synchronized with
   the store's code: the nested lane must refuse, or synchronize (D9, Task 7).
4. **The step and stack-value budgets across a lazily settled host call** (D8): `Store::used()` read inside the host,
   a generic re-entry, and a typed one, in any order, give the checked path's numbers (Task 3).
5. **A collection during the nested call.** The outer invocation's frames are walked from the exit frame its host call
   parked, the nested call's from its own; a GC object allocated inline in the nested call is adopted when it returns
   (finding B of `tests/fuzz/campaigns/p20b.json`) (Task 8).
6. **A leaf that captured the store and re-enters** (D6): refused, never run with the budget still lent (Task 2).

## Decisions

### D1 Scope: what the nested lane admits

The nested lane admits a typed call when a compiled invocation of the same store is in progress **on the current
stack** (`NativeStackState::entries > 0` of `store.executionContext()`) and **the innermost one waits in a host call
that parked its exit frame** (`NativeStackState::parked`, which `StubCall::mayYield` and `runTypedContext` record).
The first condition gives it a native stack floor already set (D7). The second is what makes the outer invocation's
frames walkable while the nested one runs (D6, D11) and what tells a context callable or a generic host apart from a
leaf. A host function the embedder called directly, or one an interpreter called, has no compiled entry on the stack
below it, so its calls back take the checked path, as today.

### D2 The re-entry API

How a host function calls back into the guest at a typed call's price.

- **A. `TypedCall::call(Store&, …)` routes itself.** The embedder writes what it writes today (the host captures the
  `api::Store`, as `TypedCall.aNestedCallIsCheckedAndSharesTheBudget` does); the call takes the nested lane when it
  admits it. No new API, and #385's promise holds: which path a call takes shows in nothing but the time. Its errors
  are `CallError`, as `Store::call()` says them.
- **B. `TypedCall::call(HostContext&, …) -> std::expected<R, Abrupt>`, a second overload.** The context is the host
  call's, so the call is nested by construction: no outermost-lane test to fail first, no `api::Store` captured, and
  its error is the `Abrupt` a host function returns, so `return ping.call(context, value + 1);` composes (D3). Its
  checked path, and oracle, is `HostContext::invoke()`. A leaf, having no context, cannot call it.
- **C. A typed `HostContext::invoke<Signature>(FuncAddr, …)`.** No handle made ahead: every call looks its target up,
  which costs more than the lane saves.

**Recommendation: A and B,** both over the one nested lane. A keeps today's code fast without a change; B is the
idiomatic form for a host function, cheaper by the first test it skips, and gives the error mapping D3 needs. B adds
public API (owner question 2).

### D3 The error mapping

What a nested call's failure is to the host that made it.

- **Through A,** a `CallError`, exactly as `Store::call()` builds it (`Store::abandonTypedCall()`): an uncaught
  exception is copied out (`UncaughtException`), its slot left reclaimable. A host that wants to throw it on into its
  own guest adds it again (`HostContext::addException()`).
- **Through B,** an `Abrupt`, exactly as `HostContext::invoke()` returns it: a `Thrown` stays the store's live
  exception, pinned for the host's frame in its innermost root scope (`pinBorrowed()`, P20 D9, the scope findings D and
  E put on every context call), so the host throws it on by returning it, with no copy. A `TypedCall` of another
  store is `HostFailure{ArgumentMismatch}`, as `invoke()` says of a function it does not hold.
- *Rejected:* one mapping for both (a `CallError` from B, or an `Abrupt` from A). Each form's checked path already has
  its own, and the nested lane must match the checked path it stands in for.

Traps, interrupts and host failures pass through unchanged in both. A nested call's `Trap{Interrupted}` that the host
returns is replaced by the outer `HostReturn` poll's own, as today.

### D4 One admission test; every refusal takes the checked path

The nested lane admits a call only when all of these hold; any one failing sends the call to the checked path of its
form (A: `Store::call()`; B: `HostContext::invoke()`), which keeps today's behaviour, traps included:

| Condition | Why |
|---|---|
| The function's code has a typed entry; no argument or result is a reference | as the outermost lane (#385) |
| D1: `entries > 0` on the current stack, the innermost invocation parked | a floor is set; the outer frames are walkable; not a leaf |
| The budget is not held (`isStepBudgetHeld()`), and no `SharedInvocationScope` record is held at this depth | a held record collects the call's refused grows (D12) |
| One more invocation may nest (`invocationDepth < nestingLimit`) | the checked path traps `CallStackExhausted` |
| The stack is not unwinding (P12 D13) | an unwinding stack runs no guest code |
| No poll observer; no paused collection | an observed store polls through the store; a paused collection completes before guest code runs (D11) |
| The thread synchronized with the store's code since it last changed (D9) | instruction coherence on arm64 |
| The entry fits above the floor (D7) | the checked path traps the same |
| The store's host scratch covers its host functions and tags | as the outermost lane |

The table is data: one row per condition, each with its test that violates it alone (Task 4), as #385 did for the
outermost lane.

### D5 How the lane saves and restores state

The generated typed entry writes `entryStackPointer` and `faultResume` and leaves through its trap exit; the
invocation around the nested call owns both, and the exit frame, the floor and the pending record.

- **A. In C++, on the caller's frame.** `NestedTypedLane::begin()` saves `{entryStackPointer, faultResume,
  nativeStackFloor, exitFramePointer, exitReturnAddress, growth record}` into a `NestedEntry` on the calling C++ frame,
  zeroes the exit frame, sets the floor from the stack's (`native.stackFloor`), counts the invocation and links its
  roots; `end()` restores them on every way out. What `CompiledExecutor::enter()` does around a nested checked call
  today, without its cells, values, lookups and float scope. The same generated entry serves both lanes.
- **B. A second generated entry per signature** that saves and restores the fields on its own frame. Faster by a few
  loads and stores, but doubles the typed entries, bumps the object format and grows quickjs.wasm's object.
- **C. The one entry always saves them.** No new entry, but the outermost lane, which needs none of it, pays for it.

**Recommendation: A.** The fields are on the execution state's first cache lines and the outer invocation touched them
just before; the measurement decides whether B is ever worth asking for.

### D6 The exit frame, and the leaf that re-enters

The nested call saves the state's exit frame and records none (`ExitFrameScope`'s semantics), so that a walk in the
nested invocation ends at its own entry and the outer host-call path, after the nested call returned, unwinds a
host's `Thrown` from its own exit frame again (`runTypedContext` → `unwound()`). The outer invocation's frames are
walked meanwhile from the exit frame its host call parked (D1).

A leaf records no exit frame and parks nothing, so D1 refuses its re-entry. Today the checked path behind that refusal
reaches `PollGate::lend()` with the budget still lent and, by a reading of the code, ends the process on its `Require`
(Task 2 confirms it first). Owner question 1 asks
whether it should instead be a refused call; the plan's default (Task 2) pins today's behaviour with a death test and
documents it as the leaf's precondition.

### D7 Stack checks

The nested call runs under the floor the outermost entry on its stack set (`native.stackFloor`, which the state may not
hold if another stack ran meanwhile, so it is set from the stack's), and checks that the typed entry, its largest area
and the stub reserve fit above it from the caller's stack pointer: `EntryOverheadBytes + TypedEntryAreaLimit`, one
compare. No thread window is needed, unlike the outermost lane's: the floor is the stack's own. In Deterministic mode
the outermost entry already reserved the grant, and a nested entry checks only that it fits, as `enter()` does for a
nested checked call. A call that does not fit takes the checked path, which traps `CallStackExhausted` at the same
place; `TypedCall.aNestedCallRunsUnderTheTypedCallsStackLimit` is the model for its test.

### D8 Budgets across the host frame: settle eagerly or lazily

A context callable's call settles the budget before the callable runs and lends it again after
(`runTypedContext`, via `StubCall`), so that the store's `used()`, `chargeFrame()` and re-entry see it settled.
A nested call must then lend it again and settle it again: two settles and two lends a hop, plus the store's own
bookkeeping around each.

- **A. Eager, as today.** The nested lane lends from the settled store (`maxSteps − steps`, `maxStackValues −
  charged`), carries the call depth on, and settles at its end. Simple; its cost sits on every hop.
- **B. Lazy: the budget stays lent across a context call.** The admission word (`FrameAdmission`) gains a state for a
  budget lent to generated code that waits in a host call. Whatever in the store needs it settled (`used()`,
  `chargeFrame()`, `poll()`, an `InvocationScope`, `PollGate::lend()`) settles it on demand through the slow path its
  admission check already has; the nested lane runs straight on the lent counters, which it finds in the execution
  state; the context call's return lends again only if something settled meanwhile.
- **C. A narrower callable kind for re-entering hosts** (a "re-entry context" offering only typed calls back and the
  caller's memory), whose call settles nothing by construction. Fastest by construction, but a third callable shape
  embedders must choose between, and its own path.

**Recommendation: measure A first (Task 3's prototype), then B if A misses** (see Risks: by phase 2's own counts, A
likely misses at depth 1). B keeps one `HostContext` and puts the cost only where a host uses what needs settling,
which is the data-driven answer; C is the fallback if B proves too invasive, and is an owner question (3) because it
adds a public callable shape.

Whichever is built: the call depth carries on from the outer invocation (never reset); the stack values left are the
outer's net of the host frame's charge; the steps are shared, as `InvocationScope` shares them for a nested call; an
abandoned nested call nets what other stacks gained meanwhile (`leftAfterOthers()`), as `TypedLane::abandon()` does.

### D9 Instruction coherence and the thread

The outermost lane admits a call only on the thread that synchronized with the store's code since it last changed
(`threadKey() == _thread`, `callableGeneration == _generation`). The nested lane keeps the same rule, through one
**sync record** `{thread, generation, slot}` that both lanes share. Inside a host call the thread usually is the
outer invocation's, but a fiber may have suspended and resumed on another thread under the host frame (P12 D7), and a
host may have published code. A call the record does not admit takes the checked path, which synchronizes the thread
(an `isb` on arm64, nothing on x86-64) and records it, so the next nested call is admitted.

*Rejected:* an unconditional `isb` per nested call (its price was measured in #385 Task 2;
x86-64 would pay nothing, arm64 every hop); and trusting the outer invocation's thread, which a migration breaks.

### D10 The floating-point environment

The owner's ruling of 2026-12-18 for typed calls (#385) and typed leaves (#416) applies to nested typed calls: the
nested guest runs under the control the host left, as Wasmtime's do, and the lane neither reads nor resets it. The
outer guest is unaffected: the context callable's `HostCallScope` restores the defaults when the host returns, as
today. This changes one observable behaviour: a nested typed call that today takes the checked path, which pins the
defaults (`InvocationScope`'s `FloatEnvironmentScope`), will run under the host's rounding mode. A test pins the new
behaviour, as `TypedCall.theGuestRunsUnderTheHostsRoundingMode` pins the outermost one (owner question 4 confirms the
ruling reaches this far).

### D11 GC roots and safepoints

- The nested invocation registers its compiled roots (`CompiledRoots` at depth `entries + 1`) with an inline link, as
  `enter()` does; unlike the outermost lane's `linkAlone()`, the list is not empty.
- Its end adopts what it allocated inline (`Store::adoptInlineAllocations()`), as `TypedLane::end()` does since
  finding B.
- A paused collection is never entered: the lane refuses (D4) and the checked path completes it, polling.
- No result or argument is a reference, so no host root is taken on the way in or out; only B's `Thrown` is pinned
  (D3), on the cold path.
- The context callable's return stays the safepoint it is (`callTypedHost()`'s `hostReturnSafepoint()`), in a store
  with object types; a store without them pays nothing, as today.

### D12 Refused grows

A nested call is an invocation of its own for refused grows (`CallError::refusedGrowth`: "this call's … never a nested
call's"): the lane saves the context's growth record, starts it empty and restores it after, as `RefusalScope` does.
A call at a depth where a `SharedInvocationScope` holds a record goes to the checked path (D4).

### D13 Interrupts, observers and unwinding

No new poll: the nested function's own entry poll, its loops' polls and the outer `HostReturn` poll do what they do
today. An observed store never opens either lane. An unwinding stack (P12 D13) refuses the lane, and the checked path
returns its trap as it does today.

## Files

| File | Responsibility |
|---|---|
| `benchmarks/CallGuest.hpp` | The ping-pong module (depth 1 and N) and the floor's two C++ functions |
| `benchmarks/IsolineCallsRunner.cpp`, `benchmarks/WasmtimeCallsRunner.cpp` | Kinds `nested-*` (Task 1) |
| `scripts/benchmark.py`, `scripts/benchmark_test.py` | Command `nested-calls`, `NESTED_CALL_ROWS` |
| `src/isoline/execution/TypedLane.{hpp,cpp}` | The sync record split out (D9); the outermost lane otherwise unchanged |
| `src/isoline/execution/NestedTypedLane.{hpp,cpp}` | New: admission (D4), `NestedEntry` (D5), begin/end/abandon |
| `src/isoline/execution/CompiledExecutor.{hpp,cpp}` | The store binding holds the nested lane beside the outermost one |
| `src/isoline/api/TypedCall.hpp` | Routing of `call(Store&)`; the `call(HostContext&)` overload (D2) |
| `src/isoline/api/Store.{hpp,cpp}` | `abandonNestedTypedCall()` (D3, form A) |
| `src/isoline/runtime/HostFunction.{hpp,cpp}` | What form B needs of `HostContext`: the store, its root scope, `pinBorrowed()` |
| `src/isoline/runtime/Store.hpp`, `PollGate.hpp` | D8 B only: the lent-across-host admission state and settling on demand |
| `src/isoline/execution/RuntimeStubs.cpp`, `src/isoline/runtime/HostCall.cpp` | The context bracket's diet (Task 9) |
| `src/isoline/api/NestedTypedCall_test.cpp` | New test area `NestedTypedCall` (a row of `isolineTestAreas`) |
| `tests/fuzz/…` (the differential target and its participant rows) | Typed imports that call back through typed exports |
| `docs/design/typed-host-functions.md`, `typed-host-calls.md`, `docs/embedding.md`, `docs/performance.md` | Task 0 and Task 11 |

## Task 0: The design section

- [ ] Replace "Milestone 2: nested calls" in `docs/design/typed-host-functions.md` with this plan's decisions as the
  owner approved them and his answers; in `typed-host-calls.md`, "One fast lane" names the nested lane. Commit
  `docs(design): nested typed calls, as approved`.

## Task 1: The nested-call benchmark

**Produces:** kinds of `isoline-calls-runner` and `wasmtime-calls-runner`, each printing
`<kind> <nanoseconds per hop> <checksum>`; `benchmark.py nested-calls`.

- [ ] `CallGuest.hpp`: `NestedCallsModule`, importing `"host" "h" (func (param i32) (result i32))` and exporting
  `run (param i32 n) (result i32)`, a loop of `value = h(value + 1)`, and `down (param i32 k) (result i32)`, which
  returns its argument at `k == 0` and calls `h` otherwise. A host's `h` calls `down` back: at depth 1 with `0`, at
  depth N with `k − 1`, so one outer call is N hops. The checksum is the hop count, whatever N.
- [ ] Kinds, depth 1 and depth N (N = 32: below the default `maxNestedInvocations`, and far inside Wasmtime's default
  stack):
  - `nested-typed-{1,N}`: `h` a typed context callable, calling `down` through `TypedCall::call(HostContext&, …)`
    (form B; before Task 6, the checked `HostContext::invoke()` stands in, and the row is published, not held);
  - `nested-typed-store-1`: the same through `TypedCall::call(Store&, …)` (form A);
  - `nested-generic-1`: `makeHostFunction` and `HostContext::invoke()`, today's path, published for comparison;
  - `nested-floor-{1,N}`: two `noinline` C++ functions calling each other through `volatile` function pointers;
  - Wasmtime `nested-unchecked-{1,N}`: `wasmtime_func_new_unchecked()` calling `down`, fetched ahead, through
    `wasmtime_func_call_unchecked()` on `wasmtime_caller_context()`; epoch interruption on, a deadline no run reaches.
- [ ] Test `BenchmarkGuests.nestedCallsModuleValidates`: the module validates, and 1'000 hops through the reference
  engine return 1'000, at depth 1 and N.
- [ ] `benchmark.py nested-calls [--rounds 15] [--calls N] [--core N] [--json FILE]`, `NESTED_CALL_ROWS` beside
  `GUEST_CALL_ROWS`, interleaved, A/A as `guest-calls`; a runner whose checksum is not its hop count is refused, with a
  unit test.
- [ ] Run on the Mac; count instructions on arm64 and x86-64 (callgrind, the 12'000 − 2'000 method); attribute the
  `nested-typed-1` count to its parts (the guest's side, the context bracket, the checked re-entry). Post the tables on
  #416; `needs:x86-64` for the desktop's wall clock. PR, merged.
- [ ] Commit `bench(calls): nested calls, guest to host to guest, against Wasmtime and the floor`.

## Task 2: The oracle tests, and the leaf that re-enters

**Produces:** `NestedTypedCall.*`, every case run through the checked path first and passing on master; and a
probe, `testing::ExecutorInternals::nestedLaneCalls()`, that the "takes the lane" cases assert on and that fails
until Task 4.

- [ ] An equivalence harness: one ping-pong guest, a host made as a typed context callable and as a generic host,
  calling back through form A, form B and `HostContext::invoke()`; for every step limit up to the run's steps and every
  stack-value limit: the same outcome, `Store::used()` of both limits, and the same call depth reached. On every engine
  (the interpreters take the checked path) and both modes.
- [ ] Cases, each against the checked path: a trap in the nested call, returned by the host and swallowed by it; a
  fault (an out-of-bounds load) in the nested call, then one in the outer; an interrupt raised inside the nested call,
  and one raised in the host between two nested calls; an exception the nested guest throws and the host throws on
  (form A by `addException`, form B by returning it), caught by the outer guest; one the host throws into a nested
  guest that catches it; recursion to `maxNestedInvocations` and to the native stack, trapping at the same hop;
  `return_call`, `call_indirect` and `call_ref` of the re-entering import.
- [ ] `NestedTypedCall.aLeafThatReentersEndsTheProcess` (a death test, per the plan's default for D6; replaced by a
  refusal if the owner answers question 1 so).
- [ ] Commit `test(api): nested typed calls agree with the checked path`.

## Task 3: The prototype and the go/stop gate

**Consumes:** Tasks 1 and 2. **Produces:** on `spike/nested-typed-calls`, never merged, `nested-typed-1` through a
throwaway nested lane for `(i32) -> i32` with every check of D4 in place.

- [ ] D8 A first: the lane lends from the settled store and settles at its end. Task 2's cases pass on it. Measure
  `nested-typed-1` by wall clock on the Mac and by count on both architectures.
- [ ] If A misses: D8 B, the budget lent across the context call, settled on demand. Task 2's cases, plus
  `NestedTypedCall.usedInsideAHostSettlesOnDemand` (Review focus 4), pass on it. Measure again, and attribute every
  instruction of the context bracket to the check that needs it.
- [ ] Post the tables on #416. **Go** when both architectures beat Wasmtime by count and the Mac by time: write the
  chosen D8 into the design (Task 0's section) and go on. **Stop** otherwise, and bring the owner where the time goes
  and what C (owner question 3) would buy.

## Task 4: The nested lane, form A

**Consumes:** Task 3's go. **Produces:** `execution::NestedTypedLane`, and `TypedCall::call(Store&, …)` routed to it.

**Interfaces:**
- `struct LaneSync { uint64_t thread; uint64_t generation; std::optional<pthread_key_t> slot; }`, held by the store
  binding and referenced by both lanes (D9); `TypedLane` reads it where it read its own fields.
- `class NestedTypedLane` (constructed with the store, state, record, invocation count, code index, sync record and
  mode, like `TypedLane`):
  - `[[nodiscard]] bool admits(std::uintptr_t stack) const noexcept;` (D4, reads only)
  - `void begin(NestedEntry& entry, std::uintptr_t stack) noexcept;` (D5)
  - `[[nodiscard]] bool end(NestedEntry& entry) noexcept;` (restores; false where something is pending or the depth
    moved)
  - `[[nodiscard]] TypedLane::Ending abandon(NestedEntry& entry) noexcept;`
- `struct NestedEntry` on the caller's frame: the saved fields of D5, the entry's depth and stack values, the
  `CompiledRoots` and their link.
- `TypedTarget` gains `NestedTypedLane* nested`.
- `api::Store::abandonNestedTypedCall(NestedTypedLane&, NestedEntry&) -> std::optional<CallError>`.

- [ ] Failing first: `NestedTypedCall.aCallBackTakesTheLane` (the probe) and one case per D4 row that violates it
  alone and asserts the checked path's result and an unchanged probe.
- [ ] Route in `TypedCall::call(Store&)`: the outermost lane's test, then the nested lane's, then the checked path;
  which test comes first, and whether the invocation depth is read once for both, by measurement, with the
  outermost rows (`host-calls`) held within their A/A spread.
- [ ] The checked path, on refusing a nested call because the sync record did not admit it, records the thread once it
  synchronized (the nested counterpart of `TypedLane::prepare()`, which only the sync record learns).
- [ ] Task 2's cases pass with the probe counting; Review focus 1 and 2 each have a case.
- [ ] Commit `feat(api): typed calls from inside a host call take a nested lane`.

## Task 5: Form B, `TypedCall::call(HostContext&, …)`

**Produces:** `std::expected<R, Abrupt> TypedCall<R(Args...)>::call(runtime::HostContext&, Args...) const noexcept`.

- [ ] Failing first: `NestedTypedCall.theContextFormReturnsWhatInvokeReturns`, for each outcome (result, trap, host
  failure, thrown, interrupted), against `HostContext::invoke()` of the same function and arguments, at every step
  limit; `.aThrownExceptionIsThrownOnWithoutACopy` (the exception the outer guest catches is the same address);
  `.anotherStoresTypedCallIsAnArgumentMismatch`.
- [ ] The store is the context's; the lane's store is compared with it (no `api::Store` captured). A `Thrown` is
  pinned in the innermost root scope (`pinBorrowed()`) on the cold path; failing to pin is
  `Trap{AllocationLimitExceeded}`, as `invoke()` says it.
- [ ] Interpreters and every refusal: `HostContext::invoke()` with values, as `callChecked()` does for form A.
- [ ] Commit `feat(api): a typed call back from a host function, through its HostContext`.

## Task 6: Every signature and both architectures

- [ ] The lane for every signature the outermost lane takes: every number type, `V128`, more arguments than registers
  on each convention, 0 to 4 results (cells), against the reference interpreter, through both forms.
- [ ] Both architectures and every convention the compiled engine runs: x86-64 System V, Microsoft x64 (the Windows
  gate and `clangcl-cross-debug` under wine), arm64 Linux and macOS, under CET and PAC/BTI where the lane runs.
- [ ] Commit `test(api): nested typed calls of every signature, on every convention`.

## Task 7: Fibers

- [ ] Cases, against the checked path: a nested call on a fiber's stack (P12), whose floor is the fiber's; a fiber
  that suspends inside a nested call's host and is resumed by another host entry, with invocations of other stacks
  beginning and ending out of LIFO order meanwhile (roots, P12 item 13; the depth and stack values netted,
  `leftAfterOthers()`); a fiber that migrates to another thread under the host frame, then calls back (Review focus 3:
  the first call back takes the checked path and synchronizes, the next the lane); an unwinding stack refusing it.
- [ ] `scripts/check-thread-local.py` clean; no fiber switch site added.
- [ ] Commit `test(api): nested typed calls on fibers, across suspensions and migrations`.

## Task 8: GC

- [ ] Cases in a store with object types, under the stress collector and the copying one: a collection inside the
  nested call walks the outer frames from the parked exit and the nested ones from theirs (an object held in an outer
  local survives, by content); an object allocated inline in the nested call is adopted when it returns (the heap's
  bytes equal the reference's, finding B's check); a collection paused by an interrupt in a nested call is completed
  before the next guest code, through the checked path; the context call's return is a safepoint (findings D and E's
  root-scope checks, repeated through a typed call back).
- [ ] Commit `test(api): nested typed calls under the collectors`.

## Task 9: The context bracket's diet

**Consumes:** Task 3's attribution. **Produces:** the context callable's bracket with every instruction attributed.

- [ ] Whatever Task 3 chose for D8, built in full, with its tests.
- [ ] Each remaining part of `runTypedContext` → `callTypedHost()` measured, and taken out of the common path where a
  check allows it, each step its own commit with the `guest-calls` `context` row and `nested-calls` before and after:
  the `HostCallScope` count, the stack state `mayYield` keeps (only where a switch below the frame is possible), the
  polls through the store (inline, as the leaf's, where the store is unobserved), the host-scratch cover and the
  instruction-stream synchronization after the call (one generation compare when nothing changed).
- [ ] The phase 2 `context` row must not regress; it is expected to improve.
- [ ] Commit per part, `perf(runtime): <part> of a typed context call off its common path`.

## Task 10: Measuring and fuzzing

- [ ] `benchmark.py nested-calls`: every blocking row (below) beats Wasmtime by time and by count on both
  architectures; post the tables on #416 with the floor and the distance to it, attributed.
- [ ] The differential fuzz target's typed participant: a typed context import that calls back through a typed export
  of the same module, chosen by the generator, beside its generic twin. 100 CPU-hours per architecture with no open
  finding, as for #385 and phase 2.
- [ ] Commit `fuzz(differential): typed host functions that call back through typed calls`.

## Task 11: Documentation and the full lane

- [ ] `embedding.md`: calling back from a host function (both forms, the error mapping of D3, the leaf's
  precondition or refusal); `typed-host-calls.md`: the nested lane beside "One fast lane"; `performance.md`: the
  `nested-calls` section, as #385's and phase 2's; `compiler.md` only if Task 3 or 9 changed what generated code
  does.
- [ ] The full lane (GCC nightly included), the Windows gate, the coverage ratchet.
- [ ] PR. Every merged PR leaves `master` with every row it publishes meeting the bar.

## The benchmark rows and the bar

| Row | What | Held to |
|---|---|---|
| `isoline-nested-typed-1` | context callable, form B, one hop | **blocking:** `wasmtime-nested-unchecked-1` |
| `isoline-nested-typed-N` | the same, N = 32 hops of recursion, per hop | **blocking:** `wasmtime-nested-unchecked-N` |
| `isoline-nested-typed-store-1` | context callable, form A, one hop | **blocking:** `wasmtime-nested-unchecked-1` |
| `isoline-nested-generic-1` | `makeHostFunction` + `HostContext::invoke()`, today | published |
| `isoline-nested-floor-{1,N}` | two C++ functions through `noinline` pointers | published: the floor |
| `wasmtime-nested-unchecked-{1,N}` | `wasmtime_func_new_unchecked()` calling back with `wasmtime_func_call_unchecked()` | the opponent |

Each blocking row must, on x86-64 and on arm64: have ratio + the larger A/A spread < 1.00 by wall clock (x86-64 on the
reference machine, `--core 7`; arm64 on the M1 Max and Linux arm64 CI), and fewer instructions per hop than Wasmtime by
callgrind. Every published Isoline row besides the baselines (`generic`, `floor`) is blocking: the owner's rule of
#385, every row, count and time, both architectures.

## Risks

- **The context bracket is the likely miss.** By phase 2's own counts a context call costs 640 (x86-64) and 601
  (arm64) instructions alone, a leaf 64 and 59, an outermost typed call 172 and 192, while Wasmtime's host function and
  typed call together count about 330 and 320. With a nested lane as cheap as the outermost one, the context bracket
  would have to come down to about a quarter of today's for `nested-typed-1` to win by count. Hence the prototype and
  gate (Task 3) before anything else is built, and Task 9.
- **Lazy settling (D8 B) touches the store's invariants** every frame relies on (`requireFrameAdmitted()`, the two
  `Require`s of `PollGate`). A missed settle point would count steps twice or not at all. Mitigated by funnelling every
  reader through the admission word's slow path, and by Task 2's equivalence sweep at every limit, with `used()` read
  inside the host.
- **A field the nested call fails to restore** corrupts the outer invocation's next trap or fault, which shows only on
  that later path. Review focus 1 and a case per field.
- **Thread migration under the host frame** (D9) on arm64: a missed `isb` runs stale code. The sync record and Task 7.
- **The routing order** in `TypedCall::call(Store&)` could cost the outermost rows a load or a branch; they are held
  within their A/A spread (Task 4).
- **Wasmtime's nested call may be cheaper inside a callback** than its outermost `func_call_unchecked`, which would raise
  the bar beyond the estimate above. Task 1 measures it before anything is built.

## Out of scope

- Component host functions and `component::TypedFunction` (#416's project 3); async component calls.
- A C API for nested typed calls.
- Making `HostContext::invoke()` or `Store::call()` faster, beyond what shared code gives them.
- References in nested typed calls: a signature with one takes the checked path, as the outermost lane's does.
- A host function the embedder or an interpreter called (no compiled entry on its stack): the checked path.
- A leaf that re-enters (D6): refused or a precondition, never fast.
- A second generated entry per signature (D5 B) unless the measurement asks for it, which returns to the owner.

## Owner questions

1. **A leaf that captured the store and re-enters** (D6). Today it ends the process on a `Require`. Keep that as the
   leaf's documented precondition (the plan's default), or make it a refused call (a `CallError`/`Abrupt` of its own,
   one more test on the checked path's entry)? *Recommendation:* refuse it; the test is on the cold path.
2. **A second public overload, `TypedCall::call(HostContext&, …) -> std::expected<R, Abrupt>`** (D2 B, D3), beside the
   store form. *Recommendation:* yes.
3. **If the prototype misses with lazy settling** (D8 B), may a third callable shape, a narrow re-entry context, be
   added (D8 C), or does the work stop there for your decision on the evidence? *Recommendation:* stop and decide on the
   evidence.
4. **The floating-point ruling reaching nested typed calls** (D10): a nested typed call runs under the host's rounding
   mode, where today's checked nested call pins the defaults. *Recommendation:* yes, as for every typed call.

## Dependencies at a glance

| PR | Task | Starts | Waits on |
|---|---|---|---|
| — | 0 Design section | after approval | the owner's answers |
| 1 | 1 Nested-call benchmark | after approval | — |
| 2 | 2 Oracle tests, leaf re-entry | after approval | question 1 (its leaf case only) |
| spike | 3 Prototype, go/stop | after 1, 2 | the x86-64 desktop for its wall clock |
| 3 | 4 Nested lane, form A | after 3's go | 3 |
| 3 | 5 Form B | after 4 | 4; question 2 |
| 3 | 6 Every signature and convention | after 4 | 4, 5 |
| 3 | 7 Fibers | after 4 | 4 |
| 3 | 8 GC | after 4 | 4 |
| 4 | 9 Context bracket's diet | after 3's go | 3 (its D8 choice); question 3 if it stopped |
| 4 | 10 Measuring, fuzzing | after 5-9 | 5-9 |
| 4 | 11 Documentation, full lane | after 10 | 10 |
