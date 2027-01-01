# The compiler

Isoline's optimizing compiler turns a validated module into position-independent machine code for one
target: x86-64 (P5) or arm64 (P6). This page publishes its pipeline, its tables, the contracts its code keeps with the
runtime, its resource caps and what its compile costs were measured at. How to read the code it generates,
and to profile it with `perf`, is [inspecting-generated-code.md](inspecting-generated-code.md).

## The pipeline

`compiler::Compiler::compile()` takes a validated module and a `CompileConfig` (the target description, the
execution mode, the Spectre guard and the `CompileLimits`) and returns a `CompiledCode`, or a `CompileError`.
It runs inside a `FloatEnvironmentScope`, so constant folding never sees the host's rounding or flush-to-zero.
Every function goes through the same stages, one function at a time, its bound reserved before any of its work
(below):

1. **Feature check** (`FeatureSupport.cpp`): every type position and every opcode, dead code included, against
   `CompilerFeatureTable`; a deferred feature refuses the module `UnsupportedFeature`.
2. **Translation** (`compiler/translation`): the body to SSA with block parameters, without recursion; the
   step countdown and memory 0's base and bound are SSA values (`loadContext`, `storeContext`).
3. **Passes** (`compiler/optimization`), `PassTable` in its order: remove trivial parameters, fold constants
   (through P4's `numerics::` kernels, `FoldingTable`), simplify control flow, eliminate bounds checks, forward
   stored values, eliminate dead code, simplify control flow again, hoist loop constants (below). A debug
   build verifies the IR after each pass, a release build once at the end.
4. **Selection** (`ITarget::select`): table-driven maximal munch over single-use trees within a block.
5. **Machine layer** (`compiler/machine`): linearization (loops contiguous, cold blocks to the end of their
   innermost loop), liveness, and linear-scan register allocation with lifetime holes and splitting
   (`compiler/registerallocation`), checked by the machine verifier.
6. **Encoding** (`ITarget::encode`): the blocks in the order `machine::latchesBeforeHeaders()` rotates the
   layout to (below), the encoding table, every row verified against `llvm-mc` by
   `scripts/check-encodings.py`; then the module's entry trampoline and one entry adapter per function.

The module's artifact is checked against its cap after each function; the copy of the finished artifact is
charged to the budget before it is made (`artifactReservationOf()`).

## The tables

Each of these is one table, in its enumerator's order with the repository's row-order `static_assert`; adding
an operation, a pattern or an encoding is adding a row:

| What | Table |
|---|---|
| IR operations, their operands, results, effect and immediates | `intermediate/Operations.def` (`OperationTable`) |
| Immediate fields and their ranges | `ImmediateFieldTable` |
| Folding | `optimization/FoldingTable.hpp` |
| Passes | `PassTable` |
| Compiler feature support | `CompilerFeatureTable` |
| Compile weights per instruction class | `CompileWeights` |
| Calling conventions | `ConventionRow`s: x86-64's `WasmInternal`, `SystemV`, `Windows64`, `Safepoint`; arm64's `WasmInternal`, `Aapcs64`, `Safepoint` |
| Frame rule | `ITarget::frameRule()`; x86-64's `X64FrameRule` |
| Instruction selection | `x86_64/Selector.hpp`'s selection table; a row's `Requires` is a set of CPU features, all needed |
| Encodings | `x86_64/Encodings.def`: legacy SSE and VEX rows, each VEX row's map, `pp` and `L` its `PrefixTable` row; a 16-byte memory operand `M128A` where the instruction needs it aligned, which the machine verifier holds it to |
| CPU features, and where the probe finds them | `machine::CpuFeatureTable`; `execution::CpuidFeatureTable` and `OsStateTable` (AVX, AVX2 and FMA only where XCR0 shows the YMM state saved; AVX2 and FMA only beside AVX, their rows' prerequisites) |
| SIMD tiers a test or a campaign masks the probe to | `x86_64/SimdTierTable.hpp` |
| Context layout | `ContextLayout.hpp`'s field rows, checked against a golden on every host |
| Runtime stubs and helpers | `RuntimeStubTable`, `RuntimeHelperTable` |
| Exceptions to an effect's rule | `MemoryMotionTable` (which Poll operations run no code), `CountdownRuleTable` |
| What a loop's constants are | `LoopConstantTable` |
| What is known of a value's bits | `KnownBitsTable` |
| Atomics: the checks, the stubs | `AtomicCheckLoweringTable`, `AtomicStubTable` (`translation/Atomics.hpp`) |
| Atomics: the forms | x86-64's `AtomicReadModifyWriteTable` and `AtomicWidthTable`; arm64's `AtomicOperationTable` and `AtomicWidthTable` |
| Flags a branch may reuse (x86-64) | `ZeroFlagWriters` |

## The Ref word

A `Ref` travels through compiled code as one 64-bit word, `kind | heap.kind << 8 | address << 32`
(`RefWordHeapKindShift`, `RefWordAddressShift`): in a register, a spill slot, a block parameter or an argument
like an `I64`. It is exact with typed function references too (P5b Decision D3): a non-null reference's head
depends only on its kind and a null's only on its hierarchy (its bottom), so `heap.typeIndex` is always 0.
A table slot (`runtime::RefSlot`, 16 bytes) holds that word, read and written whole, and beside it the dispatch row
of the function it names, null for any other reference: what the store gives a reference it puts in a table
(`Store::slotOf()`), and what compiled `table.set` computes from the word as the store does (`slotRowOf()`), the
address clamped against `dispatchCapacity` under Spectre mitigation like every other step from an address to a
row. Only those two make a slot; everything else copies slots, which carry their rows.

A function's dispatch row (`runtime::FunctionDispatch`: code, context, `TypeId` and its own function address,
24 bytes) lies at `dispatchRows + address × 24`: the store reserves its rows once
(`runtime::DispatchRowTable`, `StoreLimits::maxFunctionInstances` of them) and commits them as functions are added, so
they never move, and `ExecutionState::dispatchRows` and `dispatchCapacity` are fixed for the store's life. A
row's address is two instructions from the Ref word's (`lea t, [a + a*2]; lea row, [rows + t*8]`, arm64's
`add t, a, a, lsl #1; add row, rows, t, lsl #3`), and every such step from an address compares nothing to trap,
as the store issued the address: under `SpectreGuard::Enabled` the address is compared against the capacity,
and at or past it, which only a misspeculated path forms, the row's address is replaced by 0. `call_indirect`
takes no such step: `loadTableRow` reads the row its table slot holds, which the store or `table.set` formed
that way, and traps `UninitializedElement` where it is null. A call through a row loads its code and context;
a host row's (code null) path reads the function address it passes to `CallHost` from the row, so no address
travels beside the row, and a clamped row of 0 makes that load fault.

`call_ref` (P5b Decision D8) is `checkFunctionReference`, which traps `NullFunctionReference` on a null
reference and returns its dispatch row's guarded address, then `callReference` through that row, as
`call_indirect`'s call. No `TypeId` is compared, as the validator typed the reference, and the address is never
compared to trap, as the store issued it; under `SpectreGuard::Enabled` it is clamped all the same.
`ref.as_non_null` traps `NullReference`, and `br_on_null` and `br_on_non_null` test the kind byte. A
non-defaultable local starts as its hierarchy's null, which validation guarantees is never read.

## The native stack

Compiled code runs on the calling thread's stack. Every frame is bounded by the target's frame rule,
`bytesPerStackValue × frameCost + frameOverhead`: x86-64's is `{32, 64, 256}`, from at most 8 bytes of spill, 8
of outgoing argument, 8 of result area and 8 of slack per Wasm stack value, and an overhead for the saved
registers, the alignment, the return address, `rbp` and the three context values. A module that involves a
`v128` anywhere (`wideValuesOf()`, recorded as `CompiledCode::wideValues`) takes the wide rate,
`bytesPerWideStackValue`: 16 bytes of each per value. Its spill slots are 16 bytes (`SlotSize::Bytes16`),
packed apart from the 8-byte ones and laid out first, and a convention's `PreservedWidth` says which
callee-saved Float registers keep a value of each width across a call (`calleeSavedFor()`): AAPCS64 keeps the
low 64 bits of v8–v15, so a v128 is spilled across a call there. Host-call arguments and
results never sit in a frame: `CallHost` marshals them through `ExecutionState`'s heap scratch.

Only the outermost entry sets the native limit, `max(entry − nativeStackBytes, lowest + StubReserve)`, the
thread's lowest usable address from the injected `IStackBounds`, kept across entries by the store's binding
(`KnownStackBounds`) for the thread and the stack range it was asked from, while its answer key holds
(RLIMIT_STACK's soft limit on POSIX systems, which the main thread's stack follows). Reading that key is a system
call, as long as the rest of an entry, so an entry needs none where its whole grant is *settled*
(`IStackBounds::settle()`): a thread's own stack always is; the main thread's is on Linux, where the first entry
uses its stack down to its grant's end once, since the kernel never takes back what a stack has grown to. On macOS
the main thread's is settled whole: it is mapped when the process starts, and no limit changes it. On FreeBSD neither
is established, so an entry on the main thread asks there. The limit is stored with `StubReserve` folded in (`ExecutionState::nativeStackFloor`), so that
every prologue checks `rsp − frameBytes` against that floor (on arm64, `ldr`, `add` of the frame's bytes,
`cmp sp, x16`, `b.lo`) before it allocates the frame and traps `CallStackExhausted`. Frames past a page are allocated a page at a time, each page touched,
and when the frame's rest and what the code touches below it first (a poll's slow path, a call's return
address) pass a page, the new `rsp` is touched too, as Windows' guard pages require. `requiredNativeStack()`
and its constants are published in [embedding.md](embedding.md#deterministic-mode).

A function that runs no other code while its frame lives (a leaf: no call, stub, throw or polled back edge,
`intermediate::FrameAccounting::CheckedOnly`) only tests the call depth and the stack values left, on both
architectures: it traps `CallStackExhausted` exactly where the charge would, and stores and gives back nothing.
Its frame needs no native stack check up to `machine::UncheckedLeafFrameBytes` (1 KiB), since every way into it
ran one that kept `StubReserve` bytes free; a larger one checks like any other.

## The poll fast path

A poll tests the store's interrupt, then charges its step. The interrupt is one 64-bit atomic of the store's
`runtime::Interrupter`, the **step word**: 1 while the store runs, 2^64 - 1 once it is interrupted. Its address is an IR
value of its own, `InterruptFlagAddress`, which `Poll` takes beside the countdown: it is the same for a whole execution,
so it is pure, and a loop keeps it in a register (*Loops*, below). A back edge's poll then subtracts the word from the
countdown and leaves on one branch, for an interrupt, a last step and a spent countdown alike (#576;
[the design](superpowers/specs/2026-12-30-back-edge-poll-design.md)):

| Target | A loop's poll | Instructions |
|---|---|---|
| x86-64 | `mov rax, [flag]; sub countdown, rax; jbe slow` | 3 |
| arm64 | `ldr x16, [flag]; subs countdown, countdown, x16; b.ls slow` | 3 |

| Countdown before the poll | Running (the word is 1) | Interrupted (the word is 2^64 - 1) |
|---|---|---|
| 2 or more | goes on, one step less | slow path |
| 1 | slow path, which charges the last step and goes on with 0 | slow path |
| 0: spent, or lent by an observed store | slow path: the observer, the interrupt, the limit | slow path |

- **The slow path gives back first what was taken**, by adding the same register to the countdown, so no reader sees the
  subtraction. It never loads the word again, which another thread may have changed since.
- **The branch is "lower or same"** (`b.ls`, `jbe`), not "lower": an interrupted word equals a countdown of 2^64 - 1, the
  default step limit, which a loop can poll with where a component's thread waits and goes on in a later invocation.
- **x86-64 does not subtract from memory** (`sub countdown, [flag]; jbe slow`, 2 instructions): what was taken would then
  be unknown, and at the ends of the range could not be told.
- A site that charges no step (the `Atomic` poll, `StepCharge::None`) makes the same test and takes nothing
  (`cmp countdown, rax`, `subs xzr, countdown, x16`): an observed store lends a countdown of 0, which must reach its
  observer.

Every other reader tests one byte of the word, its most significant one (`Interrupter::InterruptByteOffset`, 7): 0 while
running and 0xFF once interrupted. A function entry's poll (`PollStored`, whose countdown the execution state holds)
loads the address first, `mov rax, [r15+InterruptFlag]` on x86-64 and `ldr x16, [x28, #InterruptFlag]` on arm64, then
tests the byte and the countdown: x86-64 decrements and tests at once (`sub` borrows to the slow path, which undoes the
borrow); arm64 tests the countdown before it decrements it (P6's "Interrupt flag" decision). In a loop that calls, or
one past its register budget, the address is not hoisted, and the loop loads it again before each poll, into a register
of its own.

Cranelift's epoch check, at the pinned Wasmtime, is 3 instructions a back edge too (`ldr; cmp; b.hs`, `mov; cmp; jae`, its
epoch pointer and deadline kept in registers), and charges no step. Every function entry, and every back edge but those
below, tests the interrupt at every poll (spec §7), so an interrupt is seen within one poll; a shorter form that tested it
only every N polls was rejected for that reason.

### Back edges that call

A loop whose every iteration calls a function tests the flag in that callee's entry poll anyway, so its own
back edge may leave the test out (#42 item 1). The rule (`translation/BackEdgePolls.hpp`):

- **The step charge stays at every back edge**, in every mode: a step limit traps after the same guest code in
  every engine, with the same memory. Only the interrupt test moves.
- **Only in Production code compiled without observer polls** (`ObserverPolls::Omitted`). Deterministic code and
  code with observer polls test the flag at every back edge, as the reference does.
- **Only a back edge that a call dominates within its loop's body**: a `call` of a function the module defines,
  made at the loop's own level (not inside a `block`, `if`, `try_table` or inner loop of the body), translated
  before the branch. Nothing in the body reaches a later instruction without passing that call, since a branch
  out of a nested construct goes to its end, back to the header, or out of the loop. A call on a conditional
  path covers nothing.
- **Only a callee whose entry is known to test the flag**: `call` of a defined function, whose code this compile
  makes with `PollStored` at `FunctionEntry` before anything else (`CallFormTable`'s `entryPoll` column,
  `CalleeEntryPoll::WhenDefined`). `call` of an import, `call_indirect` and `call_ref` may enter a host function
  or another module's code and cover nothing; a tail call leaves the loop.

Such an edge is `PollCountdown` (`poll_countdown` in the IR): the countdown tested and charged, the same slow path.
With no flag to test, its loop needs no `InterruptFlagAddress` either, which a loop that calls would otherwise
reload after every call:

| Target | A covered back edge | Instructions |
|---|---|---|
| x86-64 | `sub countdown, 1; jb exhausted` | 2 |
| arm64 | `cbz countdown, slow; sub countdown, countdown, #1` | 2 |

**Why it is safe.** Every cycle of the function's control flow still passes a flag test: a cycle through a
covered back edge passes the call that covers it, whose callee tests the flag at its entry. An interrupt is
asynchronous, so the trap comes at that callee's entry, at most one iteration after the back edge that would
have seen it, and nothing a guest or embedder can observe changes. At a countdown of 0 the slow path polls the
store in full, so an interrupt still beats `StepLimitExceeded` there; and an observer still sees every back edge
if such code runs under one (possible only for a module without `ObserverOnly` sites), since an observed store
lends a countdown of 0 and every poll takes the slow path.

The word's load is only a hint: acting on an interrupt goes through `PollSlow` → `Store::poll`, which reads
the same atomic with acquire ordering, so the argument holds on every target. The slow path keeps
every register the host call clobbers but `PollScratch` (rax) (`pollKeptRegisters()`), on the stack below the
frame.

### Calls of a leaf

A call reloads the context after it, since its callee may have charged steps, grown a memory or polled the
store. A callee whose body is MVP instructions with no `loop`, no call and no `memory.grow`
(`chargesOnlyItsEntry()` in `translation/Translator.cpp`) can do none of that: it charges its entry's step and
returns. For a direct `call` of such a function, the caller keeps every context value (memory 0's base and bound
stay in registers) and takes the countdown as `CountdownPastEntry` of the one it stored before the call
(`countdown_past_entry` in the IR) (#42):

| Target | `countdown_past_entry` | Instructions |
|---|---|---|
| x86-64 | `mov r, c; sub r, 1; cmovb r, c` | 3 |
| arm64 | `subs t, c, #1; csel r, t, c, hs` | 2 |

It is the callee's countdown, so the state still holds it (`CountdownRule::FollowsStored`) and no store precedes
the next call. Without it, the caller waited on the callee's decrement of the stored countdown, and so did its next
access, through memory 0's base reloaded behind it; `ratelimit`, a loop that calls an empty
`benchmark_black_box` per hit, took 1.17 of Wasmtime's time with guard pages on both sides, and takes 1.02 of it.

**Why one less.** The step charge is unchanged, at the callee's entry, so a step limit traps where it did. On an
unobserved store the countdown lent is all the steps left, so a callee that returns charged exactly one from it.
An observed store lends a countdown of 0, its every poll takes the slow path, and the slow path lends 0 again:
the subtraction borrows only from 0, and the result is then 0, not one less.

## The execution budget and per-invocation state

The executor lends steps and stack values through P4's `PollGate` into `ExecutionState` at entry; generated
code counts them down inline. Every call into the runtime (`PollSlow`, a host call, a stub whose row
`Settles`) and every exit settles first and lends again after. With a poll observer installed the lease lends
no steps, so every poll takes the slow path. One `ExecutionState` serves a store's nested invocations: each
entry saves the entry stack pointer, the depth and the stack values on its own C++ frame, and both exits
restore them; a nested entry carries on the caller's depth.

### Context slots, inline

`compile()` takes a list of *context slot imports* (`runtime::ContextSlotImport`: a function import, get or set, slot 0
or 1, `i32` or `i64`), which `component::api::Component::load()` finds: the imports that every place able to
instantiate the module binds to the same `canon context.get` or `context.set` (#576). A direct call of a listed import,
a tail call included, is no call: the translator emits one of four operations, `context_slot_get32`,
`context_slot_get64`, `context_slot_set32` and `context_slot_set64`, whose immediate is the slot.

The slots of the component thread whose code runs lie in the execution state itself, `ExecutionState::contextSlots`, its
last field, so an access needs no address first:

| Operation | x86-64 | arm64 |
|---|---|---|
| `context_slot_get32` | `mov r32, [r15 + slot]` | `ldr x, [x28, #slot]` |
| `context_slot_get64` | `mov r64, [r15 + slot]` | `ldr x, [x28, #slot]` |
| `context_slot_set32` | `mov r32, r32; mov [r15 + slot], r64` | `mov w, w; str x, [x28, #slot]` |
| `context_slot_set64` | `mov [r15 + slot], r64` | `str x, [x28, #slot]` |

- **A set writes all 64 bits**, an `i32` zero-extended first, by a move that is left out where the high half is known to
  be zero. On arm64 a get of an `i32` reads all 64 too: the M1 Max forwards a store to a load of the same width only (a
  loop of one get and one set takes 1.7 cycles so, and 6.8 with `ldr w`). The register's high half may then be dirty, as
  any `i32`'s may.
- **No step, no frame, no reload.** An access charges nothing, in any engine, so the countdown is not stored before it
  and the context is not loaded again after it. Loops and function entries still poll.
- **A get reads memory and a set writes it**, for the optimizer's order of effects. A callee may switch component
  threads, so no value of a slot is kept across a call. Neither moves what is known of linear memory's bytes.
- **The state follows the thread.** The executor holds a `runtime::ContextSlotLease` on its store:
  `Store::setContextSlots()`, which the component scheduler calls wherever the innermost thread changes, copies the two
  slots out to the thread that stops and in from the one that starts. While a thread runs, the state holds the live
  slots, and `Store::contextSlots()` gives them to every other reader.
- **The list is part of the code.** `CompiledCode::contextSlots` records it, a precompiled object and the cache's key
  carry it, and instantiation refuses a listed import that is bound to anything else
  (`LinkErrorCode::ContextSlotMismatch`).

An indirect call, and an import that is not listed, take the host-call path, which reads or writes the same slots
(`runtime::callContextSlot()`). A caller of a small function still counts a listed import's call in it as a call
(*Calls of a leaf*, above), and reloads its context. [performance.md](performance.md) has the times.

## Typed entries

The host calls a function in one of two ways. `Store::call()` goes through the entry trampoline and the function's
entry adapter, its arguments in memory. `api::TypedCall` calls the function's *typed entry*
([typed-host-calls.md](design/typed-host-calls.md)): generated code, one per function type of the module
(`ITarget::emitTypedEntry()`, after the adapters), which takes its arguments where the host's C convention passes
them and moves them where the internal one wants them. What both sides agree on is `compiler/TypedEntry.hpp`: the
record its first argument points at, and the C type each WebAssembly type crosses as (an integer a `uint64_t`, a
float a `double` of its bits, a `v128` a pointer), so that no convention packs a stack argument narrower than a word.
One number comes back in the host's result register; a `v128`, or more than one result, in the record's cells. A type
with a reference has none, nor has one whose arguments need more than `TypedEntryAreaLimit` bytes of stack.

A typed entry's frame is the trampoline's: it saves the same registers and records the same entry stack pointer, so a
trap, a stub's abrupt end and an exception that leaves the guest all come back through the one trap exit. It is a call
target of the host's (`CompiledCode::callTargets`): aligned, and after zeros, as the trampoline is. What the
executor does around a call is the store's `execution::TypedLane`.

## Typed host functions: host adapters

A guest calls a host function through its dispatch row, whose `code` is null, so the call takes the call site's
out-of-line host-call path. Where the row's `context` holds a typed host function's record
([typed-host-functions.md](design/typed-host-functions.md)), the path calls the module's *host adapter* of the call's
signature instead of the `CallHost` stub: generated code, one per signature the module's host-call paths reach
(`ITarget::emitHostAdapter()`, `machine::HostAdapterTable`, after the typed entries, each in a frame of its own, its
offset in `CompiledCode::hostAdapterOffsets`). A call site keeps a load of the record, a branch on it, a `bl` or `call`
of the adapter and a test of its status: done, the generic path (nothing done yet), resumed (a context callable's
exception a Wasm frame catches) or pending. One adapter per module, not per call site, keeps the code within 0.5 % of
QuickJS's.

An adapter checks the host frame's stack values and takes the FunctionEntry poll's fast path, changing nothing where
either fails, so that the generic path then charges and polls in the reference's order; moves the arguments to the
record's thunk under the host's convention (each number a 64-bit word; each `v128` a native vector in a vector register
on arm64 and x86-64 System V, two words on Microsoft x64); calls it; takes the HostReturn poll; and puts the result
where the internal convention wants it. A *leaf* (a callable without a `HostContext&`) needs nothing more. A *context*
callable's record is tagged in its low bit: out of line, the adapter takes the FunctionEntry poll's step alone, the
HostReturn poll being the thunk's frame's, writes the caller's instance context to the execution state's
`TypedHostFrame`, and the thunk runs the callable inside the executor's frame (`execution::runTypedContext()`), which
settles the budget, keeps the stack's state for a switch below it and takes the polls through the store, as `CallHost`
does. Where the function records exception sites, the call site records the exit frame before a context callable's
call, so that its exception unwinds as one from `CallHost` would; a context callable's tail call there takes the
generic path, as the instruction has one Discarded site.

## Traps, the trap exit and P7's obligations

No C++ frame is ever skipped. Stubs return a status and never trap themselves; a trap site stores the
countdown, writes the trap into `ExecutionState::pending` and jumps to the entry trampoline's trap exit, which
restores `rsp` from the entry stack pointer and the host's callee-saved registers and returns a status. Only
generated frames lie between a trap and its trampoline. **P7 owns** what that jump means for the platform:
CET shadow-stack correctness (`incssp` over the generated frames the exit leaves), unwind information for
generated code, and control-flow-guard registration of the entry points.

## Guard-page mode (P7)

**Strategies and the index clamp.** Each memory access takes the strategy `runtime::StrategyTable`
decides for its memory's type, the engine's layout and the access (`docs/platform.md`, "Bounds strategies and
layouts"): `Explicit` (the check and clamp of explicit mode), `IndexOnly` or `Elided`. `IndexOnly` compares the
zero-extended index alone against the bound (the offset and size lie within the guard) and, under the Spectre
guard, clamps **the index**, not the address: a copy of its own (`mov`), `cmp`, `jae` to the trap, `cmovae`
from the function's constant 0, and the access reads `[base + index + offset]`. A misspeculated access thus
reads `base + offset`, which the guard holds (`StrategyRule::BeyondTheGuard`): it never leaves the reservation
and its guard, as explicit mode's `MemoryClamp::Index` never leaves the declared minimum
(`Lowering.indexOnlyClampsTheIndex`). This replaced the whole-address clamp (owner decision, 2026-12-02), whose
`lea` cost an instruction per checked access and whose "0, never a guest-chosen low address" argument does not
arise with the base still added; the safety bar, nothing outside the sandbox's reservation and guard, is the
same. `Elided` emits no check: the 32-bit index is zero-extended and folded with the offset into the access's
addressing mode, `[base + index + offset]`, and the reservation plus the guard covers every such address;
so does `IndexOnly` without the Spectre guard, which has no select. A dominated index check becomes
`clampAddress(index, base, dominating)`: its own offset on the dominating check's clamped index, no
instruction of its own (the verifier holds `dominating` to a guard that selects an index, of the same memory
and index: `Verifier.clampAddressTakesTheIndexOfASelectingGuard`). A guard of the very memory, index and
offset a dominating guard took shares that guard's pointer, which lets store forwarding see one address
(`BoundsChecks.guardPageAccessesOfOneOffsetShareTheirAddress`).
An index check closes a window of explicit checks.

**Contained store checks (arm64, P6 Task 16).** A store wider than a byte keeps its explicit check on arm64,
whose straddling stores may tear, so that a store past the end never modifies memory. Under a layout that
contains every address it can form (`StrategyRule::ContainedTearingStore`, decided from the layout row: it
holds for Wasmtime parity, not for a capped reservation) the check is `checkMemoryContained`: `cmp xEnd,
xBound; b.hi trap` and the pointer, with **no `csel` and no `csdb`** (`intermediate::PointerClamp::
WithinReservation`; `Arm64GuardMode.aContainedStoreCheckSelectsNothing`). At offset 0 the store then reads
`[xBase, wIndex, uxtw]` itself. Bounds-check elimination lets an unclamped check prove only guards that need
no select either (`BoundsChecks.aCheckWithoutASelectProvesOnlyWhatNeedsNone`): a load it covers takes its
pointer in place of its own `unguardedAddress`, same memory, same index and an end no further, so the
reservation and its guard contain the load by the very proof that elided its guard, and a `guardAddress` of
the pointer keeps no select either (`Arm64GuardMode.loadsServedByAContainedStoreCheckStayUnclamped`;
`BoundsChecks.aContainedStoreCheckServesItsLoadsSafely` runs them mispredicted on every edge index). A
capped layout keeps the store's clamp, as its loads keep their index clamp. x86-64 emits no store check
under guard pages at all (its stores fault before they write), so the two targets agree: no clamp on a
store the layout contains.

**Fault sites.** Every access left to the guard (`FaultMode::MayFault`) records a `FaultSite` (20 bytes: the
code offset of the instruction carrying the memory operand, the memory, the trap, and where the step
countdown is at that instruction). **The countdown stays in a register:** translation names the live
countdown to a faulting access as it does to an explicit check's trap path (`trapCountdown`; the verifier holds
the access to `CountdownRule::TrapSite`, stored or named), and the selector puts the named countdown into the
access's memory operand (`machine::MemoryOperand::countdown`), a phantom use beside its base and index. Liveness
carries the countdown to every fault site, the allocator gives it a register there (reloading it where it was
spilled, never a store), the assignment checker holds that register to the countdown's value, and the encoder
records it (`FaultSiteLocationKind::Register`, `machine::memoryAccessFault()`). Where none is named, the
execution state holds the live countdown (after a call, or at entry) and the site says `ExecutionState`. No
site uses `FrameSlot`: that would need the allocator to leave a spilled countdown in its slot for a memory
operand (`AllowsMemory`), which it does not do yet. The sites are sorted by
offset and registered with the fault handler, which writes the countdown back to `ExecutionState` and the
trap into `pending`, and resumes at the trampoline's return site (`ExecutionState::faultResume`), which takes
the trap exit. A function's code cap grows by `artifactBytesPerMemoryAccess` per access for the sites it may
record.

**The fold-rule column.** The selector folds a load into its user's memory operand only across what the
load's `FaultMode` row of `machine::FoldRuleTable` lists. A load that cannot fault passes `Pure` and `MayTrap`
instructions; a load that may fault is a trap site of its own and passes only `Pure` ones: moved past a trap
it would report the wrong trap, past a write it would leave the write undone at its fault
(`FaultSites.faultingLoadsFoldOnlyAcrossPure`).

**Frame descriptions.** Every function, adapter, out-of-line slow path and the trampoline records one
`compiler::FrameDescription` and its `UnwindRecord`s in prologue order (`CodeBuffer::recordFrame`,
`recordUnwind`). One x86-64 prologue shape serves every ABI: `push rbp; mov rbp, rsp`, the callee-saved
pushes, one `sub rsp`, and canonical `add rsp, k; pop …; ret` epilogues (no `add` where nothing was allocated;
not `lea rsp, [rbp - n]`, which costs a call-bound guest on Zen 5, #248), so that Windows can describe
every frame. A frame is a code range, not a function: an out-of-line slow path is a range of its own. Windows
targets encode the descriptions as unwind tables in the code buffer, sealed and registered with the code;
POSIX registers none, since every walker there follows the frame-pointer chain.

**Shadow-stack rows.** The trampoline saves the shadow-stack pointer into its own frame's lowest slot and the
trap exit pops back to it (`machine::ShadowStackTable`, `docs/platform.md`, "Shadow stacks and landing pads").
Every address reached indirectly starts with `endbr64`; a `br_table` jumps with `notrack jmp`.

**Cross-plan notes for P5.** P7 extends P5's files: (a) the phantom countdown operand touches the operand
pools, the selector, the encoder and `AssignmentChecker`; (b) the trampoline and trap-exit bytes change in
explicit mode too (the shadow-stack save and unwind, `endbr64`, the canonical epilogues), which moved P5's
shape tests and `benchmarks/baseline-instructions.json`; (c) Control Flow Guard needs 16-byte-aligned call
targets, so the trampoline offset is padded in every mode. The `IndexOnly` clamp follows P5's Spectre
Decision and never contradicts it.

## Loops

**Latch rotation.** At encoding, `machine::latchesBeforeHeaders()` moves a loop's latch (a block that ends in
an unconditional jump back to its header) whose layout predecessor ends in a two-way branch to it and to the
block after it, to just before the header. The latch then falls through into the header, and its
predecessor's branch becomes the back edge: the exit test sits at the bottom of the loop, which pays one jump
per entry instead of one per iteration. The pass is target-independent (the target names only its jump), and
both targets encode the rotated order; it is an order for the encoder, never one liveness numbers. On arm64 a
held conditional branch followed by `b` then becomes one inverted conditional branch, so a counted loop ends
in `sub; cbnz`. On x86-64 a branch on a register that the instruction just before it wrote by an `add`,
`sub`, `and`, `or` or `xor` reuses that instruction's zero flag and emits no `test` (`ZeroFlagWriters`), so it
ends in `sub; jne`.

**Loop constants.** The last pass, `hoist-loop-constants` (`HoistLoopConstants`), moves the operations of
`LoopConstantTable` out of a loop: integer constants (an atomic's operand on arm64, whose LSE forms take no
immediate; an x86 `lock xadd`'s; a loop's step) and the interrupt flag's address, taken first. Each moves to
the end of the block that immediately dominates its innermost loop's header, one loop level per run. The flag
address is the table's one `Copies::Shared` row: of its copies that move to one block, the first is kept and
the others' uses take it, so a loop with several polling back edges holds it in one register. A hoisted
constant is live across the whole loop, so the pass keeps three limits:

- **The register budget.** A loop takes no more constants than keep its register pressure (the most general
  registers live at once at any point of it, nested loops included) within `PassContext::loopRegisterBudget`:
  the target's allocatable general registers less its `TargetRow::loopRegisterMargin` (`LoopRegisterMargin`:
  4 on x86-64, 6 on arm64), the temporaries selection adds beyond the values the pass counts. Loops are
  decided outermost first, each starting from what its parents hoisted. Unlimited, a large loop spills what it
  hoisted (shootout-ed25519's frame outgrew its limit).
- **No calls.** A loop that makes a call (`Effect::Call`, its nested loops' included) takes none: a constant
  live across a call is saved and restored or spilled and reloaded around it, which costs what materializing
  it again would. shootout-ackermann's recursion, a loop around a call, ran 12.5 % more instructions with its
  constants hoisted. Such a loop's polls load the flag address at each poll.
- **Linear work.** The pressure comes from an SSA liveness by path exploration, whose size is the product of
  values and the blocks they are live across, which a function's compile reservation does not bound. The pass
  runs only where the function has a loop, takes each block's predecessors and successors once
  (`DistinctNeighbours`), and gives up, hoisting nothing, once its live-in entries and the predecessors its
  walk pushes pass `LiveInEntriesPerInstruction` (8) per instruction of the function.
  `Hostile.liveInEntriesStayWithinTheReservation` and the hostile shape `locals_across_a_switch` (50'000
  locals live across a `br_table` of 65'520 labels to one block) hold it there.

## Known bits

`intermediate::knownBitsOf()` says, for an integer value, how many of its lowest bits are 0 and an upper bound
on its unsigned value, from the operations that define it. Each rule is a row of `KnownBitsTable`, for both
widths: integer constants, `add`, `sub`, `mul`, `and`, `or`, `xor`, `shl` and `shr_u` (exact by a constant),
`rem_u` (bounded by a nonzero constant), `i64.extend_i32_u` and `i32.wrap_i64`; a sum or a product whose bound
could wrap keeps no bound. It follows at most `KnownBitsDepth` (6) definitions; a
block parameter, a value no rule describes or one past the depth is unknown. Every rule reads operations and
their constant operands, never a value the program computes, so a bound holds under misspeculation too. Its
readers:

- constant folding drops an atomic's alignment check whose effective address has its low bits known 0
  (`(i << 2) & 252` is a multiple of 4: `foldCheckAlignment`);
- x86-64's selector drops a `br_table`'s range guard where its index's bound stays within the table;
- arm64's selector forms a 32-bit memory's access end with one `add w, w, #(offset + size)` where the index's
  bound keeps the sum below 2^32 and the sum encodes as an immediate, instead of a constant moved into a
  register and an extended-register add.

## Shared memories and atomics (P21b)

Compiled code runs the threads proposal ([threads.md](threads.md)) on x86-64 and arm64, in explicit and in
guard-page mode. Every atomic is sequentially consistent, by the C++11 mapping V8, SpiderMonkey and Cranelift
use too:

| Instruction | x86-64 | arm64 with LSE (`CpuFeature::Lse`) | arm64 without (LL/SC) |
|---|---|---|---|
| `atomic.load` | `mov` / `movzx` | `ldar` | `ldar` |
| `atomic.store` | `xchg` | `stlr` | `stlr` |
| `atomic.rmw.add` | `lock xadd` | `ldaddal` | `ldaxr; add; stlxr; cbnz` |
| `atomic.rmw.sub` | `neg`, then `lock xadd` | `ldaddal` of the negated operand | `ldaxr; sub; stlxr; cbnz` |
| `atomic.rmw.and` | a `lock cmpxchg` loop | `ldclral` of the complemented operand | `ldaxr; and; stlxr; cbnz` |
| `atomic.rmw.or` | a `lock cmpxchg` loop | `ldsetal` | `ldaxr; orr; stlxr; cbnz` |
| `atomic.rmw.xor` | a `lock cmpxchg` loop | `ldeoral` | `ldaxr; eor; stlxr; cbnz` |
| `atomic.rmw.xchg` | `xchg` | `swpal` | `ldaxr; stlxr; cbnz` |
| `atomic.rmw.cmpxchg` | `lock cmpxchg`, the expected value in `rax` | `casal` | `ldaxr; cmp; b.ne; stlxr; cbnz`, `clrex` on a mismatch |
| `atomic.fence` | `mfence` | `dmb ish` | `dmb ish` |

On x86-64 an `add`, `sub`, `and`, `or` or `xor` whose result nothing reads is one locked instruction on memory,
of a register or of a sign-extended 8-bit immediate. A narrow form zero-extends what it reads; a narrow
compare-exchange compares the expected value wrapped to its width (`casalb` and `casalh` do that themselves; the
LL/SC loop wraps it with `uxtb`/`uxth` first). Each arm64 LL/SC loop is one pseudo-instruction
(`ExclusiveReadModifyWrite`, `ExclusiveCompareExchange`) that `expandExclusiveLoop()` expands after register
allocation with the scratch pair x16 and w17, so that no spill, reload or move falls between `ldaxr` and
`stlxr`, where it could clear the exclusive monitor; `verifyExclusivePairs()` checks the emitted code for that.
Which arm64 form a module gets is its CPU feature set's (`CpuFeature::Lse`, part of the AOT key); the
threads lanes run arm64 with LSE also without it, so the LL/SC loops are tested on any arm64 host.

**On an unshared memory** an atomic keeps its alignment trap and runs as a plain access of its width
(`binary::UnsharedLowering::Plain`): translation emits a load, the operation and a store. x86-64's selector
folds that load, operation and store of one address into one instruction on memory without the lock
(`StoredReadModifyWrite`), as it does for any `mem[i] += c`. arm64 keeps the plain `ldur; add; stur`: on a
Neoverse-N2 it runs the `unshared-atomics` row 2.25× faster than Wasmtime's `ldaddal` and 2.15× faster than a
relaxed `stadd`, though it takes more instructions ([performance.md](performance.md#threads)).

**The checks** come in `runtime::AtomicTrapOrderTable`'s order, alignment first, each a row of
`AtomicCheckLoweringTable`: alignment as `checkAlignment` (`test`/`tst` of the effective address's low bits,
dropped where known bits prove it), bounds as the memory's `checkMemory`, and a wait's sharing check in its
stub. **Waits and notifies** are calls (`AtomicStubTable`): `memory.atomic.wait32`, `wait64` and `notify` call
the `AtomicWait32`, `AtomicWait64` and `AtomicNotify` runtime stubs, which run the store's wait or the memory's
notify ([threads.md](threads.md#waiting-and-notifying)). A wait's stub makes its own `AtomicWait` poll after
its checks; every other threads instruction is preceded by an `Atomic` poll where the compile emits observer
polls (`CompileConfig::observerPolls`, [threads.md](threads.md#interrupts-and-the-slice)).

**The shared bound.** A shared memory's length is one atomic another agent may grow. Compiled code reads it as
the bound its accesses check against, and reads it again, at the next access that needs it, after each
synchronizing operation: an atomic, a fence, `memory.size` (a sequentially consistent load,
`SharedMemorySize`), a call, and, under `ObserverPolls::Emitted`, a poll at a schedule point, where a
deterministic scheduler may run an agent that grows it (`reloadsSharedBounds()`). Another agent's grow becomes
visible only through such an operation, so a lazy read is as fresh as an eager one, and a spin loop of
atomics loads no bound. The optimizer treats the same operations as moving the memory (`memoryMotionOf()`).
A shared memory never moves, so its base stays in its register. In guard-page mode a shared memory reserves
the memory32 index range and the guard, so its accesses, atomic ones included, leave the bounds check to
their fault, and every instruction of an atomic that may fault (each `lock` form, `xchg`, `ldar`/`stlr`, the
LSE forms, both halves of an LL/SC loop) records a fault site; a folded unshared read-modify-write is one.

## Bulk memory

`memory.copy` and `memory.fill` run a granule of up to `runtime::BulkPollBytes` (64 KiB) at a time, a
`BulkGranule` poll between two. On a shared memory the bytes are reached by a kernel outside the C++ object
model, so a guest racing with it is no data race in Isoline's code; on an unshared one a copy is `memmove`
and a fill the host tier's unshared fill.

**The kernels are a table, picked at startup.** Each x86-64 tier is a row of
`runtime/SharedCopyX86_64Tiers.cpp`, naming the CPU features it needs; `sharedBulkTierFor()` takes the first row
the host has, from the CPU feature probe (CPUID, and XGETBV for the state the operating system saves), once
(`hostSharedBulkTier()`):

| `SharedBulkTier` | x86-64 | Needs |
|---|---|---|
| `Evex512` | four 64-byte zmm vectors a step, opmask tails | AVX, AVX-512 F and BW, BMI2; passed over where `ZmmFrequencyTable` says zmm lowers the clock |
| `Evex256` | four 32-byte EVEX vectors a step, opmask tails | as `Evex512`, and AVX-512 VL |
| `Wide` | 128-byte AVX2 steps, then SSE2's | AVX, AVX2 |
| `Baseline` | 64-byte SSE2 steps | nothing |

`ZmmFrequencyTable` follows glibc's rule: zmm lowers the clock on Intel parts without AVX-VNNI (that is, before
Sapphire Rapids); AMD has no row. Each row holds a copy, a shared fill and an unshared fill
(`isolineSharedCopyEvex512`, `isolineSharedFillEvex512`, … in `runtime/SharedCopyX86_64.S` and `.asm`). A copy
loads every byte of a step before it stores any, so either direction is overlap-safe; the EVEX tiers move up
to one vector with one masked load and store, so no byte past the length is touched, and longer copies loop
over aligned vector stores. arm64 has one tier (`Baseline`, `runtime/SharedCopyArm64.S`): the copy in 64-byte
steps through four Q registers, the fill in 128-byte steps of `stp` from a broadcast Q register, for a shared
memory and an unshared one alike, as on x86-64. The tier is the runtime's choice, not the compiled code's: generated code calls the kernel
through `ExecutionState` (`sharedCopyBytes`, `fillBytes`, `sharedFillBytes`, from `hostSharedCopyEntry()` and
its siblings), so an artifact compiled on one host copies at the best tier of the host it runs on. A long
forward copy hands over to `rep movsb`, where ERMSB outruns the vector loop; no tier uses non-temporal stores
or `rep stosb`, which measured slower than the vector loops on every granule size the engines hand them (on
Zen 5 only).

**One granule inline (x86-64).** A `memory.copy` or `memory.fill` of at most one granule takes a fast path in
the generated code (`Pseudo::CopyMemory`, `SharedCopyMemory`, `FillMemory`, `SharedFillMemory`): the count
check, the interrupt flag, the range check (clamped under the guard), the step charge, then the transfer,
with no stub call. An unshared copy calls `copyBytes`; a shared copy runs `rep movsb` inline when it may run
forward, and calls the kernel when it must run backward (its destination starts within its source), since a
backward `rep movsb` has no fast-string microcode and moves about a byte a cycle. A fill calls `fillBytes` or
`sharedFillBytes` with the byte zero-extended. Anything past one granule, and every bulk operation on arm64,
goes through the runtime stub, granule by granule.

## Behind `ITarget`, and what P8 caches

A backend implements `machine::ITarget`: its description, frame and stack rules, convention rows, allocatable
registers, operand constraints, register copies, `select`, `encode`, the entry adapters (and their argument
area), the entry trampoline and the typed entries. P6's arm64 backend is another implementation of it. A `CompiledCode` holds no
absolute address and depends only on the module's bytes and the `CompileConfig` it was compiled under (the
target description included): it is what P8 caches, keyed by both.

## Cancelling a compile

A compile polls its `CompileCancellation` between functions, every 65'536 IR instructions of translation and
the passes, and every 4'096 intervals of allocation; once cancelled it fails `Cancelled` within that much work.
An embedder cancels a load through `Engine::load(bytes, LoadCancellation const&)`: `cancel()` from any thread
ends the compile, and the load is refused `CompileRefused` with `CompileErrorCode::Cancelled`.

## P5b

Every row of `CompilerFeatureTable` is `Compiled` since the P5b-c gate (Task 28), which flipped SIMD and relaxed
SIMD (`Intermediate` from P5b Task 18, `Staged` once both targets lowered them, as below). Exception handling (with
the exception roots above) is `Compiled` since the P5b-b gate (Task 17). P5b-a's
three rows, typed function references, tail calls and wide arithmetic, are `Compiled` on both targets since its gate
(P5b Task 9, Decision D2): they flipped together, as `return_call_ref` needs both of the first two, and the compiled
engine offers them (`compiledFeatures()`), so their code reaches the identity, the cache key and the object format
(Decision D19: the payload's `WideValues` and `ContextReload` sections, format version 5).

A row is staged per target: its `lowered` column names the architectures whose lowering of it is complete (none
for `Deferred` and `Intermediate`, at least one for `Staged`, every one for `Compiled`; a `static_assert` holds
the table to it). `checkModule()` admits, for the architecture it compiles for, exactly `moduleFeatures(target)`,
the rows whose column names it, so a feature lowered on x86-64 alone compiles there and is refused
`UnsupportedFeature` on arm64 before any of arm64's selection rows sees it; `compiledFeatures()` stays one
constexpr set of the `Compiled` rows on every host. That is how a feature's x86-64 and arm64 tasks land apart:
the first stages its row for its own target, with `tests/spec/compiled-skips.txt` rows naming the other target
for the spec commands still skipped there, and the second completes the column.

Tail calls are compiled on both targets (P5b Tasks 5, 6 and 7, flipped by Task 9). Exception handling compiles on
both targets (P5b Tasks 14 and 15), and the gate task, Task 17, flipped its row to `Compiled`; how it compiles is
[*Exception handling (P5b-b)*](#exception-handling-p5b-b) below. Every call instruction is a row of
`translation::CallFormTable`: a tail call makes its call's checks, then `leave_frame` and its terminator,
`return_call`, `return_call_indirect` or `return_call_reference` (Decision D7), and the verifier refuses a tail call
that does not come right after `leave_frame`.

**Tail-call order** (Decision D7) is the reference's `tailCall`: the step countdown is stored first, as for a call;
then an indirect call's checks (the table bound, a null, the type) trap with the frame still charged, as
`call_indirect`'s do; then `leave_frame` releases the frame, and the terminator jumps. The callee's entry poll and
its frame charge follow, as for any entry. A check that traps finds the countdown already stored, and nothing
between the store and `leave_frame` changes it, so it leaves the countdown the reference leaves.

On x86-64 the `WasmInternal` convention is callee-pop (`StackArgumentCleanup::Callee`): a function returns by
`ret imm16`, popping its own stack arguments (a signature of more than 65'535 bytes of them is refused
`FrameTooLarge`), and a caller, an entry adapter among them, subtracts them again after a call that passed any, so
that every call still leaves from the frame's bottom; a call whose arguments all fit in registers is P5's. A tail call
evaluates its arguments into its own outgoing area, as a call does, then restores the callee-saved registers from
their slots (`mov`, never `pop`) and passes on the hidden result pointer it was given. One that keeps its
stack-argument area moves the arguments above the frame link and leaves by `lea rsp, [rbp]; pop rbp` and its jump:
`jmp rel32` to another function, `rex.w jmp r11` to a dispatch row's code or to the function's own entry, which
Windows x64's unwinder reads as an epilogue. One that resizes the area (areas are 16-byte units) copies the frame link
by the difference and switches `rbp` to it out of line, in a link-only code range of its own (pushed `rbp`, `rbp`
established), then moves the arguments and jumps alike; it reserves twice the callee's area as its outgoing area, so
that the moved link never lands on an argument still to move, and nothing is ever written below `rsp`. A tail call
through a dispatch row takes `r14` from the row and jumps to its code; a host row (code null) is called out of line
instead, by the function address the row holds (`FunctionDispatch::address`, so that no address travels beside
the row), its results returned by the function's own epilogue, the frame released before the call as the reference
releases it. A jump leaves the shadow stack as the chain's first call left it, so CET needs nothing. A tail call
reserves compile memory as its call does (`CompileWeightOpcodes`: `return_call` a call, `return_call_indirect` and
`return_call_ref` a `call_indirect`); no weight probe of its own measures it yet (`Hostile_test.cpp`'s
`weightProbes()`).

On arm64 the `WasmInternal` convention is callee-pop too: a function pops its stack arguments by `add sp` before
`ret` (any size, through `movz`/`movk w17` and `add sp, sp, w17, uxtw` past an immediate's reach, so arm64 has no
popped-bytes limit), and a caller, the entry adapter among them, subtracts them again after a call. The shuffle
restores the callee-saved registers from their slots and the frame record into `x29`/`x30`, moves the stack
arguments into the caller's incoming area, and moves `sp` from the frame's bottom straight to the callee's entry,
never past it, so that no argument is below `sp` at any instruction. Where no stack argument moves, the canonical
epilogue's `autiasp` authenticates `x30` at the entry `sp`; where one does, the entry `sp` is never `sp` again, and
`x30` is authenticated against it in `x16` (`autia1716`, HINT space). `x16` and `x17` are the expansions' scratch,
so a dispatched callee's code is computed into `x11` and moved into `x16` as the last instruction before `br x16`
(BTYPE 01, which `bti c` and `paciasp` accept); the machine verifier refuses any other write of them in between
(`verifyTailBranches()`). From the restored frame to the branch, the code range is described as "frame restored"
(no record, the return address in `x30`).

A module with a cross-instance tail call (`return_call_indirect`, `return_call_ref`, a `return_call` of an import),
or with a `try_table`, whose frames the unwinder reads the instance of from their context slot
(`translation::ContextSlotReaders`, P5b D6), is `ContextReload::AfterEveryCall` (`CompiledCode::contextReload`, an object section of its own): each of its functions
pushes `r14` into its frame's context slot (`contextSlot()`: x86-64 `[rbp − 8]`, the first push below the saved
`rbp`, which the epilogue pops; arm64 `[x29 + 16]`), reloads it from there after every call, and calls and saves
under the context-reload `WasmInternal` row (`ITarget::internalConventionRow()`), which does not preserve
`r14`/`x27`. A cross-instance tail call would otherwise return to its caller's caller with the callee's instance
context; other modules keep P5's bytes, because a dispatched call already restores the context
(`RestoreInstanceContext`) and a direct call reaches only its own module. A `Compiler` may be configured with any
feature its plans compile (`plannedFeatures()`), a module of one it does not compile yet being refused by use: the
codegen corpus compiles to the bytes of `compiledFeatures()` under every planned feature
(`Compiler.p5CorpusIsByteIdenticalAtAll`).

Wide arithmetic is compiled on both targets too (P5b Decision D9), flipped with tail calls and typed function
references by the gate task, which carries its performance cells and fuzz campaign. Its 128-bit values are pairs of
`i64` halves, never a `v128`, so it keeps the narrow frame rate: the wide rule (`wideValuesOf()`, D5) is that only a
function involving a `v128` makes its module's frames wide. Each instruction
is one IR operation of two results, a 128-bit value's low half and then its high half (`ResultRule::Multiple`, typed
by the instruction's signature), and constant folding evaluates it through the interpreters' kernels,
`numerics::add128`, `sub128`, `mulWideS` and `mulWideU` (`WideFoldingTable`): a folded instruction becomes the
constant of its low half, and a constant of its high half is listed right after it. `i64.add128` and `i64.sub128`
are one flags chain on each target, with nothing that writes the flags between its two instructions: on x86-64 both
halves of the left value copied, then `add` and `adc` (`sub`, `sbb`), the `adc` (`sbb`) of an imm8 where the right
high half is a constant that fits one (most often zero: a word added to a 128-bit value); on arm64 `adds` and `adc`
(`subs`, `sbc`). The multiplications are x86-64's one-operand `mul` and `imul`, the product in `rdx:rax`, or with BMI2
`mulx` for `i64.mul_wide_u`, the multiplicand in `rdx` and the halves in registers of their own; and arm64's `mul` (a
`madd` of the zero register) for the low half and `umulh` or `smulh` for the high one.

SIMD and relaxed SIMD were `Intermediate` from P5b Task 18 (`translate()` admitting them, every target refusing their
modules until its lowering landed), `Staged` once both targets lowered them (Tasks 21–26), and are `Compiled` since the
P5b-c gate (Task 28); [*SIMD and relaxed SIMD (P5b-c)*](#simd-and-relaxed-simd-p5b-c) below gathers how. A v128 is `Type::V128`, a Float-class
value 16 bytes wide (Decision D4): it takes the float argument and result registers, a 16-byte stack slot at a
16-byte offset past them, a 16-byte spill slot at a 16-byte offset of a spill area that starts 16-aligned, and a
function of one takes the frame rule's wide rate (D5). Every vector instruction without an immediate is one IR
operation of its own name, generated from `Opcodes.def` into `intermediate/SimdOperations.def`
(`isoline_generate_simd_operations`, kept current by the test `simd-operations.uptodate`); the ones with an
immediate are hand-written rows: `v128.const` (its two words), `i8x16.shuffle` (sixteen lane immediates),
`extract_lane` and `replace_lane` (a lane, its width, an extract's extension and scalar type), and the memory
accesses `load_vector` (a `VectorLoad`: plain, splat, zero or extend), `load_lane`, `store_lane` and a `store` of a
V128, each through its own `check_memory` of the bytes it moves. Deterministic mode follows every vector operation
that may make a NaN with `canonicalize_nan_vector` of its lane type (D13, `translation::VectorNanTable`). A relaxed
instruction is its `RelaxedTranslationTable` row's deterministic operation in Deterministic mode, the one of its own
name, which computes the text's deterministic profile as the interpreters' kernels do, and its production operation
in Production mode: the fused multiply-adds for madd and nmadd (choice 0), a `*_production` operation whose choice
the target's selection row names for the rest (D14). Constant folding evaluates every generated operation a numerics
kernel computes by that kernel, the fused multiply-adds by their relaxed choice and `canonicalize_nan_vector` lane by
lane; a production operation stays. At the host boundary a v128 is a RawValue cell's two words, the low 64 bits
first (`machine::HostCellTable`), and stubs stay word-only. A target whose selection rows of the vector operations
were `Unlowered` refused a function of any V128 value before it read one (`checkValuesLowered()`); both targets'
rows are lowered now, and the check stays for a future target.

x86-64 lowers the float operations and their conversions (P5b Task 22) through `x86_64/VectorSequences.def`: each row
a short three-address program of legacy SSE forms over the operands, the result and temporaries, which the selector
interprets (`EmitterKind::VectorSequence`) in legacy SSE (a two-address step after a `movaps` of its first source)
or, on an `Avx` row, every step's VEX form (`VexFormTable`, D10). `min` and `max` are Cranelift's sequences (both
`minps` orders, the unordered lanes' payload cleared), rounding is `roundps` with SSE4.1 and a `(|x| + 2^23) - 2^23`
sequence without it, the unsigned conversions are Cranelift's, and a lane mask is a constant of the module's pool (`pool()`,
`splat32`, `splat64`): the rip-relative memory operand of every step whose form has a memory form reading it from
ModRM.rm (`memoryFormOf()`, Encodings.def's next row), and loaded into a register only for a step that reads it
elsewhere (`pshufb`'s table). A `v128.const` operand of a sequence is read alike, and not loaded at all where every
step reads it as memory. The integer and bitwise operations (P5b Task 21) are
rows of the same table: an AVX-512 row first where one lowers the operation (D23), a VEX row, then the legacy rows of
the SSSE3, SSE4.1 and SSE4.2 instructions an operation has (`pabsb`, `pshufb`, `pmulld`, `pminsb`, `pcmpgtq`, ...),
then its SSE2 fallback, such as `i64x2.gt_s` from `pcmpgtd` and `pcmpeqd` of operands whose low doublewords' sign
bits are flipped, byte shifts from word shifts and a lane mask, and `popcnt` from bit sums. A count masked or a lane
mask's bits counted takes steps of General registers (`G0` … `G2`), which have no VEX form and are emitted as they
are. With Task 23's rows every operation lowers, and SIMD's and relaxed SIMD's rows in `CompilerFeatureTable` name
both targets among those that lower them (`Staged` until Task 28, the P5b-c gate, flipped them to `Compiled`). Its
executed tests (`X86_64Simd.*`, `X86_64Relaxed.*`) compile through `x86_64/testing/SimdLowering.hpp` (`compileSimd()`,
`instantiateSimd()`, `simdSelection()`), the one seam every x86-64 SIMD test takes, which named SIMD and relaxed
SIMD as lowered (`ITarget::loweredFeatures()`, `SelectionContext::lowered`) while the column did not.

x86-64's vector memory, lanes, shuffles, constants and relaxed rows (P5b Task 23) are data too. A sequence may also
name General operands (a replace's scalar, an extract's result) and the access's memory operand (`Mem`: what a load
reads, or a lane store writes, the access's fault site under guard pages), an immediate of the instruction's lane
(`lane()`, `LaneImmediate`) and a constant of the module's pool (`pool()`); a VEX row's form as it is needs the Vex
encoding (`minimumEncodingOf()`). The thirteen vector loads, a lane's load and store of every width, and the
extracts and replaces are `x86_64/VectorChoices.def`'s rows, a sequence per shape, tier and, where it differs, lane
(`movdqu`; SSE4.1's `pmovsx`/`pmovzx`, `pinsr*`, `pextr*`, `insertps`; SSSE3's `pshufb` and `movddup` splats; AVX2's
`vpbroadcast*`; SSE2's unpacks, `pinsrw` and `pextrw`, and a byte shifted into its lane and blended in by a mask),
which a `vectorChoice()` row of the highest tier its features run selects. Every access goes through its
`check_memory`, whose clamp covers the whole address under Spectre (the access's memory operand the clamped pointer,
or the base and the clamped index + offset, no displacement past the clamp). `v128.const` is
`Pseudo::LoadVectorConstant`: `pxor` for zero and `pcmpeqd` for all ones (`VectorIdiomTable`), any other constant
`movdqu` RIP-relative from the module's pool (`VectorConstantPool`, after every function, in
`CompiledCode::dataRanges`, first-use order, D11); `pshufb`'s indices are pool constants too. `i8x16.shuffle` takes
`x86_64/ShufflePatterns.def`'s cheapest row the features run (D12): `pshufd`, `pshuflw`/`pshufhw`, the unpacks,
`movss`/`movsd`, `shufps`, SSSE3's `palignr` and `pshufb` of one operand or of both and `por`, SSE4.1's `pblendw`,
and SSE2's fallback, each word made in a General register (`pextrw`, the bytes shifted and or'd) and inserted
(`pinsrw`). `i8x16.swizzle` is `paddusb` of 0x70 and `pshufb` with SSSE3, and without it the `VectorSwizzle` stub
per half (D10's SSE2 fallback by a stub). The relaxed production rows compute the choices
`x86_64/RelaxedChoices.hpp` records per row (`X64RelaxedChoiceTable`; each tier's policy normative): `madd` and
`nmadd` fused, `vfmadd213ps` with FMA and the `VectorFusedMultiplyAdd` stub per half below it (ruled 2026-12-11);
laneselect by each lane's top bit under AVX (`vpblendvb`, `vblendvps`), bit by bit in legacy SSE; `pshufb`,
`pmulhrsw` and `pmaddubsw` with SSSE3, choice 0 and the signed saturating dot products without; and `cvttps2dq`,
`cvttpd2dq`, `minps` and `maxps` of the operands exchanged on every tier. Their deterministic rows compute the
text's profile on every tier, FMA or not (`madd` unfused, `mulps` then `addps`). With Task 21's integer rows, x86-64
runs the spec suite's `simd` and `relaxed-simd` files with the probe masked to {SSE2} and {SSE4.1}
(`Spec.simdUnderAMaskedProbe`).

## SIMD and relaxed SIMD (P5b-c)

Both targets compile every SIMD and relaxed SIMD instruction, and the compiled engine offers both features since
the P5b-c gate (Task 28, Decision D2). The paragraphs of [*P5b*](#p5b) above give x86-64's tables row by row; this
section is the map.

**V128** (D4, D5). A v128 is `Type::V128` in the Float register class, never a class of its own: x86-64's XMM and
arm64's V registers hold one whole, its moves are `movaps`/`vmovaps` and `orr` of 16 bytes, its spills 16-byte
slots, and a function that involves one takes the frame rule's wide rate and makes its module `WideValues::Yes`
(`CompiledCode::wideValues`), which a Deterministic store's grant must cover. `WasmInternal` preserves no V128: a
vector live across a call is spilled. At the host boundary a v128 is two RawValue words, low first.

**Feature rows** (D10, D25). What a lowering may use is a `CpuFeatures` set in the target description, one bit per
`machine::CpuFeatureTable` row: its architecture, its name and whether a lowering reads it (`LoweringUse`). The
x86-64 rows are SSE4.1, SSE4.2, POPCNT, LZCNT, BMI1, BMI2, SSSE3, AVX, AVX2, FMA, the AVX-512 rows (F, VL, BW,
DQ, VBMI, BITALG, VNNI), AVX-VNNI and GFNI; arm64's are CSSC and LSE, neither of which a SIMD row needs. `CpuFeatureImplicationTable` holds
what each implies (`Avx512Vl ⇒ Avx512F`, `Avx2 ⇒ Avx`, …): the probe's prerequisites equal it, and a configuration
that breaks it is refused `InconsistentCpuFeatures`, so a masked probe never selects a row it cannot run. Selection
takes the first `Selection.def` row whose pattern matches and whose `Requires` set is within the configuration's
features; an AVX-512 row sits before the AVX2 row of the same operation and the SSE2 row is last, and no lowering
tests a feature anywhere else (`X86_64Simd.noFeatureTestsOutsideTheSelector`). `x86_64::SimdTierTable` names the
tiers the tests, the fuzzer and the benchmarks mask the probe to: SSE2, SSSE3, SSE4.1, SSE4.2, AVX2 (with AVX and
FMA), AVX-512 (F, VL, BW, DQ) and AVX-512 full (VBMI, BITALG, VNNI besides); AVX-VNNI is a VEX feature beside them.
Selection never consults the tier table. The features a lowering reads are the code's: `readByLowering()` of them
is the identity's `target.features`, which the cache key hashes and a load holds within the host's
([cache.md](cache.md)).

**VEX and EVEX** (D10, D24). `x86_64/Encodings.def` holds each XMM instruction once, with its legacy, VEX and
EVEX columns on the same row. Under AVX every XMM row takes its VEX form, scalar float rows and vector moves
included (`X86_64Simd.noLegacySseUnderAvx`, `noLegacySseMovesUnderAvx`). The EVEX column states each row's `W`,
tuple type, broadcast and whether it may be masked, or `NoEvex`; EVEX-only rows (`vpternlog*`, `vpermi2b`,
`vrangep*`, `vfixupimmp*`, `vcvtudq2p*`, `vcvttp*2udq`, `vpmullq`, `vpabsq`, `vpsraq`, `vprol*`, `vpopcnt*`,
`vpbroadcast*` from a GPR, `vpmov*2m`, `vptestnm*`, the VNNI dot products) have no VEX form
(`X86_64Encoder.evexOnlyRowsRefuseVex`). The encoder chooses per instance: VEX where the row has a VEX form, every
XMM register is below xmm16 and no mask, `{z}` or broadcast is asked, EVEX otherwise; it builds the four-byte prefix
from the row and the operands and scales a disp8 by `EvexTupleTable`'s N. Every EVEX instruction is 128-bit
(`L'L = 00`), so no code runs at a reduced AVX-512 licence. `llvm-mc` checks every encoding row
(`check-encodings.py`, the golden of `EncodingSamples.cpp`).

**The SIMD tiers** (D23). AVX-512 pays for 128-bit Wasm SIMD through new instructions on XMM registers, never
through width. Its single-operation rows replace a sequence by one or two instructions where the AVX2 tier needs
three to twelve: `i64x2.mul` (`vpmullq`), `i64x2.abs` and `shr_s` (`vpabsq`, `vpsraq`), `i8x16.popcnt` (BITALG's
`vpopcntb`), the unsigned conversions and saturating truncations (`vcvtudq2p*`, `vmaxp*` and `vcvttp*2udq`,
`vfixupimmp*`), float `min`/`max` (`vrangep*`), `bitselect`, `not` and the inverted comparisons (`vpternlogq`), splats
from a General register (`vpbroadcast*`), `i16x8.bitmask` and `all_true` (through a k-register), a two-source
`i8x16.shuffle` (VBMI's `vpermi2b`), and the relaxed unsigned truncations. Its fusion rows match several IR nodes
(`Selection.def`'s Pattern column): a bitwise tree of up to three distinct leaves is one `vpternlogd`, whose immediate
is the tree evaluated on 0xF0, 0xCC and 0xAA (`ternaryLogicImmediate()`), a rotate by constant counts is
`vprold`/`vprolq`, and `i32x4.add` of `i32x4.dot_i16x8_s` is `vpdpwssd`, by AVX-VNNI's VEX form where it is there
(shorter) and AVX-512 VNNI's EVEX one otherwise. GFNI's `vgf2p8affineqb` shifts bytes (D29). D23 lists the operations
that gain nothing (narrowing, extending, one-source shuffles, `madd`, `laneselect`, rounding, …): they keep the AVX2
row on the AVX-512 tiers.

**Registers of the AVX-512 tiers** (D26). xmm16–31 are encodable: the encoder, the disassembler and the oracle name
them under EVEX. They become allocatable for a compilation whose features hold `Avx512F` and `Avx512Vl` (the Float
class grows from 16 to 32 registers, Task 23d); until then the allocator assigns xmm0–15 only. A row without an
EVEX form constrains its XMM operands to `RegisterSubset::Low16`, derived from its `Encodings.def` row, and the
machine verifier refuses an upper register in it. xmm16–31 are caller-saved under SysV and Microsoft x64, so no
prologue saves them. k-registers are never allocated: Wasm has no mask type, so a k value never outlives the row
that makes it. A sequence that needs one names k1 (k2 for a second) as row-internal scratch, writes it before it
reads it (`isWellFormed()`), and no other row names an opmask register (`X86_64Simd.kRegistersAreRowScratch`).

**arm64** (Tasks 25 and 26). Every operation NEON computes in one instruction is one `Selection.def` row of that
instruction; the others are vector sequences, rows of `arm64/StepRows.def` the step interpreter emits
(`ne`, `bitselect`, `any_true`/`all_true`, `bitmask`, the narrowings, shifts by a register count, `i64x2.mul`, the
dot products, `pmin`/`pmax`, the f64 conversions and `canonicalize_nan_vector`). Float `min`/`max` are `fmin`/`fmax`
(correct with AH = 0, D13). Memory takes `ldur q`/`s`/`d`, `ld1r` and `ld1`/`st1` of a lane at the clamped
pointer; lanes take `umov`, `smov` and `ins`.

**Shuffles** (D12). Each target has a `ShufflePatternTable` of rows `{shape, requires, cost, emitter}` matched
against the sixteen lane indices; the cheapest match wins and a tie goes to the earlier row. x86-64's
(`x86_64/ShufflePatterns.def`) is described above. arm64's (`arm64/ShufflePatterns.def`) has a copy, `dup`, `zip1`/
`zip2`, `uzp1`/`uzp2`, `trn1`/`trn2` at each lane width, `ext`, the `rev`s, `ins` of a word, halfword or byte, and
`tbl` of one register; `tbl` of two registers takes the fixed pair v30/v31 (`RegisterListBase`), both operands
moved there, and matches every shuffle, so every shuffle selects (`Arm64Simd.shufflePatternsMatchTheKernel`).
Both targets emit the chosen row as data (#537): x86-64 by its shape's sequence template or step row, arm64 by its
shape's row of `arm64/StepRows.def` (`ShuffleShapeTable`) in the pattern's form, of the match's operands and
immediates (its parameter, and `tbl`'s indices as a pool constant).

**Constant pools** (D11). Zero is `pxor`/`movi`, all ones `pcmpeqd`/`mvni`, and on arm64 any value a vector
modified immediate writes is one `movi`/`mvni`/`fmov` (`arm64/VectorModifiedImmediates.def`, generated and checked
in). Every other `v128.const`, and every mask a sequence names (`pool()`, `pshufb`'s indices), is an entry of the
module's one `machine::VectorConstantPool`: deduplicated in first-use order, 16-byte aligned, emitted as data after
the last function and listed in `CompiledCode::dataRanges`, so no function has a literal island and no function
size limit follows from one. x86-64 reaches an entry RIP-relative; arm64 by `adrp` of its page and `ldr q` of its
offset within it (`Pseudo::LoadVectorConstant`, the `Page21` and `PageOffset16` fixups), which reaches ±4 GiB
(`Arm64Simd.constantPoolReachedByAdrp`; a sealed code region starts page-aligned). The artifact records where the
pool lies (`CompiledCode::constantPoolOffset`/`constantPoolBytes`, its `ConstantPool` section), and the loader
refuses a pool that is not aligned, whole and inside one data range (`PoolOutsideDataRange`,
[cache.md](cache.md)).

**The relaxed profile and choice indices** (D14). `numerics/RelaxedResults.hpp` enumerates each relaxed operator's
allowed results as numbered choice kernels, each citing the pinned `wg-3.0` text, and a `RelaxedChoicePolicy`
names one choice per operator. A relaxed instruction translates to its `RelaxedTranslationTable` row: in
Deterministic mode an operation that computes the text's deterministic profile (`RelaxedChoicePolicy::deterministic()`:
unfused `madd`/`nmadd`, signed saturating dot products), as the interpreters do in both modes; in Production mode
its production operation, whose selection row names the choice it computes. Each target records its production
choices as a table, a choice per production row: `x86_64::X64RelaxedChoiceTable`, whose rows differ by tier
(`x64RelaxedPolicy()` of the features), and `arm64::Arm64RelaxedChoiceTable`, one policy (`arm64RelaxedPolicy()`). Both are normative policies, every choice a
result of the text and each global parameter at one value (`checkNormative()`, a `static_assert`): `madd` and `nmadd`
are fused on every target (`vfmadd*` with FMA, the `VectorFusedMultiplyAdd` stub below it; `fmla`/`fmls`), the dot
products saturate each pair sum (never `vpdpbusd`'s unsaturated sum), and NEON computes choice 0 for the rest. The
executed tests hold each production row to its choice's kernel (`X86_64Relaxed.*`, `Arm64Relaxed.*`), and the
differential fuzzer's lane 2 runs the reference at the compiled engine's choices for the host
(`compiledRelaxedPolicy()`) and compares exactly.

## Exception handling (P5b-b)

Compiled code throws, catches and unwinds through tables written at compile time. Nothing runs on the normal path:
there is no handler chain pushed at a `try_table`'s entry, no pending flag tested after a call, and no C++
exception ([D15](design/p5b-compiler-language-completion.md#d15-exceptions-unwind-through-tables-at-no-cost-on-the-normal-path)).
A throw calls a runtime stub; the stub walks the frames from the exit frame the throw recorded, looks each return
address up in its code's site table, and either finds a clause that catches, whose landing pad generated code then
jumps to, or leaves the invocation as `Thrown`. The exception sweep reads the same frames through the same sites'
stack maps. The row was `Staged` on both targets (P5b Tasks 14 and 15) until the gate task, Task 17, flipped it.

### Which code has sites

A module's calls are *safepoints* (`translation::ExceptionSites::AtEveryCall`) where the compile's features hold
exception handling (`exceptionSitesFor()`), whether the module uses it or not, or where the module itself uses it
(`exceptionSitesOf()`: a tag, an exnref anywhere, a `try_table`, `throw` or `throw_ref`). Every module of one engine
shares the features, so an engine with the feature records a site at every call of every module: a call to an import
may reach another module's code, which throws through it, and an exception sweep under it reads its frame. Its
frames are then walked like any other ([D6](design/p5b-compiler-language-completion.md#d6-compileconfig-gains-featureset-features)).
A safepoint with no roots and no exception edges lowers as P5's call, so the code bytes do not change, only the
records (`StackMaps.noTablesWithoutExceptionHandling`). Code compiled without the feature
has no site table at all (`CompiledCode::exceptionSites` empty), and the unwinder tells it by that absence, not by
the features: such a frame is left as a Wasm frame without handlers (its frame item counted, its depth and stack
charge given back; its labels at the call are recorded nowhere, so they are not counted), and it holds no root,
since validation refuses an `exnref` without the feature (D15, *Frames without sites*).

### Exception edges and landing pads

Translation (`translation/ExceptionTranslation.hpp`, the translator's safepoints) turns a call inside a
`try_table` into a call with *exception edges*: one `(block, args)` per clause the site may unwind to in its own
function, innermost `try_table` first and each one's clauses in order, the args being the locals' current values.
A `try_table` with clauses gets a `HandlerRecord` (its label depth, its parent, its run of `CatchRecord`s); one
without catches nothing and is a label only. Such a call is followed by its block's `jump` alone (the IR verifier
holds it), and `throw` and `throw_ref` are terminators. The edge count per function is capped by
`CompileLimits::maxExceptionEdges` (`TooManyExceptionEdges`).

Each (site, clause) gets a landing pad of its own, a split edge block: it reads the caught values with
`caught_value` from `ExecutionState::hostScratch` (the payload one value per cell where the clause catches by tag,
then the exnref in the next cell, `exceptionReferenceCell()`, where it hands it), reloads the context values the
function reads (memory base and bound, table views), and jumps to the label as a branch from outside the
`try_table`. Where the clause's label is a `loop`, the pad jumps instead to the loop's *exception back
edge*: one cold block per loop (and per `BackEdgePoll` its pads need), made by the first pad that needs it, which
polls `PollSite::LoopBackEdge` and jumps to the header. So each taken edge still charges its step, as the
reference's branch does, but the function has one poll for all of those pads rather than one per pad. A poll's
out-of-line slow path keeps every caller-saved register (xmm16–31 too on the AVX-512 tiers), so a poll per pad
made the code grow with a `try_table`'s calls times its clauses, past the artifact cap
(`Translator.landingPadsToALoopShareOneBackEdgePoll`, `StackMaps.landingPadsToALoopStayWithinTheirCap`). The IR
verifier refuses a pad that reads the edge call's results and a `caught_value` outside a pad.

At the machine level a call or throw with exception edges gives its block one `machine::EdgeKind::Exceptional`
edge per clause, its pad's only predecessor, beside the normal edge; a pad the passes threaded away gets a split
block of its own. The call clobbers every allocatable register (`ClobberScope::Everything`, Cranelift's
`try_call` model), so every value a pad reads is in a slot at the call and the prologue saves every callee-saved
register; the catching frame's callers get their registers back from it. The allocator reads an exceptional
edge's sources at the call (`machine::exceptionSourceOf()`), never at the terminator, and places its moves at the
pad's entry. A pad's code offset is recorded per site in edge order (`CodeBuffer::recordLandingPad()`), and the
records come out as `ExceptionSite::firstLandingPad` and `landingPadCount`: one pad per clause along the site's
handler chain, which `buildExceptionTables()` holds the count to.

### Spill slots as root cells, and stack maps

P3's contract makes every local and operand of every active frame a root of the exception sweep; only an `exnref`
can hold an exception without GC, so a safepoint's *root set* is every `exnref` local, and every `exnref` operand
below the call's own arguments or a throw's payload, dead ones included, in both modes; the rest of the root set
is an `opaqueCount`. Counting the reference's items exactly is what keeps `ExceptionLimitExceeded`, and the
sweep's polls, at the same point in every engine
([D16](design/p5b-compiler-language-completion.md#d16-per-site-stack-maps); live-only roots in Production were
rejected for that).

Each value that is a root at any safepoint gets a *root cell*: a one-word spill slot, a RefWord
(`MachineFunction::rootCell()`), within `CompileLimits::maxRootCells` (`TooManyRootCells`). The cell is the root's
own wherever it may be written or read for it: the store after its definition and an edge's moves into a
parameter, its live ranges, and every safepoint that lists it with every block on a way there from the definition,
so that a dead root the abstract stack keeps is held around a loop and through a
cold block laid out far away, kept as ranges (an allocation's slow path, laid out at the function's end, lists
the roots of the block it left). Roots whose ranges do not meet share a cell (`rootCellLifetimes()`,
`packRootCells()`: first fit among the last 64 cells opened, past the spill slots), so the cells grow with the
roots alive together rather than with every definition of a local, which kept a function of many short-lived
references within its frame rule (P20b's campaign). The
assignment checker holds every root in its cell at every safepoint that lists it (`RootCellLost`).
The allocator stores the value into its cell once, in the gap right after its definition (a parameter's at its
block's first gap or by the moves of every edge that delivers it): a local at `local.set`, `local.tee` and entry,
an operand where it is made. A safepoint therefore adds no store, and since a call with exception edges clobbers
every register, a root is never only in a register at a safepoint. `machine::verifyRootCells()` checks this inside
the allocator, between its moves and its rewrite: each root defined once and given a cell, the cell written right
after the definition, and nothing else writing it before a safepoint. On x86-64 a two-address form or a Ref read
from a cell defines a register more than once, so the selection binds a root to a `mov` copy of one definition,
which the allocator coalesces where it can.

A safepoint's stack map is `StackMapEntry{codeOffset, firstSlot, slotCount, opaqueCount}` over
`CompiledCode::stackMapSlots`, each slot the cell's offset from the frame pointer (`appendRootSlots()`,
`framePointerOffset()`), within `CompileLimits::maxStackMapSlots` per function (`TooManyStackMapSlots`).
`buildExceptionTables()` sorts every function's sites by return address over the whole module, out-of-line paths
included, one map per site, deterministic for equal input. The frame's spill range (`FrameDescription::spillOffset`
and `spillBytes`, fp-relative) bounds the slots, which the loader checks ([cache.md](cache.md#the-payload),
[D19](design/p5b-compiler-language-completion.md#d19-artifact-format)). The artifact cap grows by 16 bytes per
entry and 4 per slot ([D22](design/p5b-compiler-language-completion.md#d22-new-compilelimits)).

`execution::CompiledRoots` is the `runtime::IExceptionRoots` of one invocation of compiled code: walking its frames,
it decodes every slot of each site's map with the RefWord decoder and adds each map's opaque count. It reads only
the innermost invocation, the one a sweep can run in, since no sweep runs under a host function.

### Sites and their kinds

Every `Call`, `CallIndirect`, `CallReference` and `CallDispatched` return address is a site, calls to imports
included, and so is every `Throw` and `ThrowReference` stub call. What the unwinder does with a frame stopped at a
site is its `SiteKind`'s row of `SiteKindTable`: `Call` and `Throw` are `SiteFrame::Logical` (a Wasm frame: its
labels and itself count as items, its handlers may catch, leaving it releases its depth and stack charge) with
their records kept; `Discarded` is `SiteFrame::Physical` with `SiteRecords::Empty`.

A `Discarded` site is a host tail call's out-of-line `CallHost` (D7). A tail call to a host import releases its
Wasm frame before its terminator, as the reference does, then calls the host from inside the native frame it kept
(arm64 with x8 pushed 16 bytes below the body; x86-64 with the forwarded result pointer in its outgoing area,
`HostTailBody`), and returns its results by the canonical epilogue. That `CallHost`'s return address names
a frame that is native only: it has no labels, no frame item, no second release, its enclosing `try_table` does
not catch, and it has no roots; the walk pops it physically and reads nothing of it, so the `sp` below its body is
never resumed to. `buildExceptionTables()` drops whatever records its function wrote for it, and the loader holds
it to none.

The one call that is no site is the dispatched call's host path's own `CallHost`: a host's exception unwinds from
the dispatched call's in-line site that took the path (below), and no sweep runs under a host before P20a.

### The unwinder

`execution::unwind()`, which the `Throw` and `ThrowReference` stubs call, and `CallHost` when its host returned
`Thrown`, all through the stubs' one `unwound()`:

1. walks the frame-pointer chain (`execution::FrameWalker`, [D18](design/p5b-compiler-language-completion.md#d18-the-walker-finds-modules-through-executioncompiledcodeindex))
   from `ExecutionState::exitFramePointer` and `exitReturnAddress`. Both targets lay a frame record out alike (the
   caller's frame pointer at `[fp]`, the return address at `[fp + 8]`), so one walk serves both; an arm64 return
   address is stripped of its pointer-authentication code (`xpaclri`) before it is looked up. Each return address
   is found in `CompiledCodeIndex`, the executor's sorted list of every module's code; one inside an entry adapter
   ends the walk, any other unknown one is an invariant failure;
2. binary-searches each return address's `ExceptionSite`;
3. for a `Logical` frame, counts its labels from the site out and, through the `parent` links, each `try_table`'s
   clauses until one catches, matching a clause's tag through the frame's **own** instance (its context slot's
   `InstanceContext::tags`), never the thrower's. Items are counted through `runtime::UnwindItems`, the fast
   interpreter's, polling at `PollSite::Unwind` every 4096, so a long unwind is interruptible and charges what
   the interpreters charge;
4. leaving a `Logical` frame releases its depth and its own function's stack charge (`Store::releaseFrame()` of
   `CompiledCode::frameCosts`); a `Physical` frame is popped only.

Where a clause catches, it writes the landing pad's values into the host scratch (the payload, then the exnref;
`deliverCaught()`, encoded as the stubs encode values) and returns `ResumeTarget{framePointer, stackPointer,
landingPad, physicalFrames, logicalFrames}`: the catching frame's frame pointer, the stack pointer of its body
(`frameBodyBytes()` of its prologue records: the frame's bottom, where every call leaves from) and the pad's
address. The stub stores it in `ExecutionState::resume` and returns `StubStatus::Resume` (`StubResumed`). Where no
frame catches, the stub leaves `Thrown` pending, and generated code takes the trap exit with it, so the call ends
as `UncaughtException`, as in the interpreters. An `Unwind` poll's trap ends the walk with that trap. The scratch
is sized for every tag of the store plus one cell (`caughtScratchCellsOf()`, in `coverHostScratch()`): a clause of
any module may catch a tag of any other.

**Physical and logical frames.** `physicalFrames` counts the native frames the walk left, `Discarded` ones
included: the return addresses the shadow stack must pop (CET's `incssp`, GCS's `gcspopm`). `logicalFrames`
counts the Wasm frames left, whose depth and stack charge were released. They differ by the `Discarded` frames
today; a future inliner makes them differ the other way (below).

**The context slot.** Matching a clause reads the frame's instance from its context slot (`contextSlot()`:
x86-64 `[rbp − 8]`, arm64 `[x29 + 16]`), which only a module that reloads its context keeps: in any other the word
there is a saved register. So a module with a `try_table` is `ContextReload::AfterEveryCall`
(`translation::ContextSlotReaders`), as one with a cross-instance tail call is, and `contextOf()` holds every
frame it reads to it (`Contract.Unwind.contextSlotOnlyWhereTheCodeKeepsIt`).

### Exit-frame recording, and its cost

The walk starts at the exit frame: before a stub call that may walk the frames, generated code writes its frame
pointer and the site's return address to `ExecutionState::exitFramePointer` and `exitReturnAddress`
([D17](design/p5b-compiler-language-completion.md#d17-exit-frame-recording); a stub's own
`__builtin_return_address` was rejected: under PAC it is signed against an unknown modifier). Only `Throw`,
`ThrowReference` and `CallHost` record it, since a sweep or an unwind runs only under them, and only in a
function that records sites (one with safepoints, `recordsExits()`), so code compiled without the feature stays
P5's bytes. A dispatched call's host path records the in-line call's return address, its site, since a host's
exception unwinds from there; a host tail call's `CallHost` records its own, the `Discarded` site. Each such stub
spends the pair when it returns (`SpentExitFrame` zeroes it), so a later stub call from code that records none
finds 0 and a host's exception leaves as `Thrown`, never walking a frame that has returned. `CompiledExecutor::enter()`
saves the outer pair and restores it on every exit (`ExitFrameScope`), so that a walk after a nested invocation
returned still starts at the outer exit.

The cost outside a throw is the host call's: two instructions on arm64 (`adr x17, <return>; stp x29, x17,
[x28, #exitFramePointer]`) and three on x86-64 (`lea rax, [rip + <return>]; mov [r15 + exitReturnAddress], rax;
mov [r15 + exitFramePointer], rbp`), in an engine with the feature, plus one out-of-line resume sequence per
function that has a host path or a throw (15 words on arm64). A direct call, and a `call_indirect` or dispatched
call that reaches compiled code, pays nothing (`Arm64Exceptions.noHostPathNoCost` holds the import-free core
modules byte-identical). The owner accepted that cost on 2026-12-11 (#206; D17): it is the one cost exception
handling adds outside a throw, and D15's "no cost on the normal path" holds for every compiled-to-compiled call.
A host call measured about 2 µs on an M1 either way, and a Wasm-to-Wasm call 4.3 ns either way.

### Per-target sequences

| | x86-64 (System V and Windows alike) | arm64 |
|---|---|---|
| Throw site | the payload stored to the host scratch (one cell a value: a Ref's two words, any other value zero-extended in word 0), the exit recorded, `mov rax, [r15 + stubs]; call [rax + 8·stub]` (`Throw` of the tag, `ThrowReference` of the exnref), then `Pseudo::ThrowExit`, a terminator that jumps to the resume test | the same, the exit recorded by `adr; stp`, then `ldr x16, stubs; ldr x16, [x16, #8·stub]; blr x16` and `b` to the resume test |
| Host call | the exit recorded before `CallHost`; a status other than `StubSucceeded` goes to the resume test rather than straight to the pending exit | the same, `cbnz w0` to the resume test |
| Landing pad | `endbr64` on every row (a NOP where IBT is off), then `mov r14, [rbp − 8]`, then the edge's moves; a pad always emits its entry, so nothing falls through into it | `bti j` where the row pads (SystemV), then `ldr x27, [x29, #16]`, then the edge's moves |
| Resume | `cmp rax, 2; jne <pending exit>; mov eax, [r15 + resume.physicalFrames]`, `IntelCetPop`, `mov rbp, [r15 + resume.framePointer]; mov rsp, [r15 + resume.stackPointer]; mov rax, [r15 + resume.landingPad]; jmp rax` (IBT-tracked, which the pad's `endbr64` accepts) | `cmp w0, #2; b.ne <pending exit>; ldr w17, [x28, #resume.physicalFrames]`, `ArmGcsPop`, `ldr x16, sp; mov sp, x16; ldr x29, fp; ldr x17, pad; br x17` (BTYPE 01, which `bti j` accepts) |
| Shadow-stack pop | `IntelCetPop`: nothing where `rdsspq` reads 0 (shadow stacks off) or for no entry, else `incsspq` at most 255 entries at a time | `ArmGcsPop`: nothing where `chkfeat` says GCS is off, else `gcspopm` once per entry |

The resume sequence is one per function, emitted once something asks for its label (`unwoundExit()`), after the
body's out-of-line paths and inside the function's code range, so the frame's unwind description covers it. The
pads reload only `r14`/`x27`; `r15`/`x28` hold the store's state in every frame. The pop sequences are rows of
`machine::ShadowStackTable` (P7's `ShadowStackRow`, its `pop` column), so that every frame left pops exactly the
entry its `call`/`bl` pushed and the catching frame's `ret` meets its own on top.

### What a future inliner and P20b must keep

The design rests on invariants a later change could silently break. Each is checked where it can be, but a new
pass has to keep them:

- **A future inliner** (functions are not inlined today, so one Wasm frame is one native frame):
  - must keep a site at every call, and give each inlined callee a *virtual frame*: a site's labels, handler
    chain, landing pads and root set must then describe every logical frame at one return address, and the
    unwinder must count, release (`frameCosts` per inlined function) and match each one through its own handlers.
    `logicalFrames` then exceeds `physicalFrames` for such a frame;
  - must keep every root in its root cell from its definition on, the inlined callee's locals and operands
    included, dead ones too, so that the sweep's count stays the reference's;
  - must keep a call with exception edges clobbering every register, and its block's `jump` its only successor
    but the pads;
  - must keep the context slot where a frame's clauses read it: an inlined cross-instance call is not an
    inlining candidate unless the slot is kept per virtual frame;
  - must keep the exit recorded before `Throw`, `ThrowReference` and `CallHost` on every host path, and a
    `Discarded` site for every host tail call.
- **P20b** (GC in the compilers) extended these maps rather than replacing them, as
  [Garbage collection](#garbage-collection-p20b) below says:
  - a root set that grows from `exnref` to every GC reference where the compile holds the feature, in the same
    one-word root cells and the same `StackMapEntry`, with a count of opaque items for the roots a map does not
    read;
  - the safepoint redefinitions: a root a collection may move is reloaded from its cell after every safepoint,
    never kept in a register across one;
  - exit recording on the stub that may collect (`AllocateObject`), beside the three that may unwind.

## Garbage collection (P20b)

The compiled engine runs WebAssembly 3.0's GC on both targets and in both modes: the `GarbageCollection` row of
`CompilerFeatureTable` is `Compiled` on every target (P20b Task 26), and the pinned suite's GC files run on compiled
code under the copying collector and under the stress collector (`spec.compiled-stress.<mode>.*`). The object
layout, the heap and the collectors are the interpreters' ([garbage-collection.md](garbage-collection.md)); this
section is what the compiler adds.

**The IR.** Translation lowers each GC instruction to a few operations of `intermediate/Operations.def`:
`heapBase`, `reserveObject` and `reserveArray` (inline allocation), `allocateStruct` and `allocateArray` (the
runtime's), `loadField` and `storeField`, `writeBarrier`, `arrayLength`, `checkArrayIndex`, `testCast`,
`bulkArray`, `ref.eq`, `ref.i31`, `i31.get` and `convertView`. A null is translation's to trap on (`trapIf` of
`ref.is_null`), so a field access traps only on a corrupt heap. Casts read the supertype display of the object's
header TypeId (P20 D11); `call_indirect` of a non-final expected type takes the `CastSlow` stub where the equality
fast path fails.

**The heap view.** Compiled code reads the heap through the store's `runtime::GcHeapView`, which the instance
context points at: the active half's base, its first offset and its bound, the bump pointer and the limit of
inline allocation, the type displays, and a zero word a cast reads in place of a header for a reference with
none. `heapBase` reads the context, so it is read again after every safepoint, as a memory's base is after a
call: a collection may move or flip the heap and an intern may move the displays.

**Inline allocation.** `struct.new`, `struct.new_default` and `array.new_fixed` of at most 512 bytes
(`InlineObjectBytes`) reserve their object inline (`reserveObject`), and `array.new` and `array.new_default` of a
run-time length do so by their computed size (`reserveArray`): the code advances the view's bump pointer up to its
limit, charges the reference's steps to the execution state's countdown, and writes the header and the nonzero
fields, as every byte from the bump pointer to the limit is zero. The limit is never past the active half, the
bytes the collection trigger has left, or `runtime::InlineAllocationWindowBytes` (64 KiB) past the bump pointer,
so inline allocation never needs a collection; the store adopts what it advanced by whenever the code settles its
budget. Where the window is used up, or for an array past one granule of elements, the code calls the
`AllocateObject` stub, which runs the reference interpreter's allocation over the operands it finds in the host
scratch, rooted while it runs.

**Inline `array.copy`.** An `array.copy` of numeric or packed elements copies inline where it can
(`copyArrayInline`): translation traps on a null destination or source first, as the stub would, then the
selector checks, without a branch, each array whole against the heap's bound (D12), both ranges within their
lengths, a count of 1 to one granule of elements (`BulkPollBytes` / the element's bytes), a step in the countdown
the execution state holds and no interrupt flagged; where all hold it charges the granule's step there, which is
what the stub's one `BulkGranule` poll charges, and calls the `CopyElements` stub, a leaf `memmove` of the heap's
bytes that neither polls nor fails. Elsewhere it copies nothing (the bytes it passes are 0) and is 0, and the
`BulkArray` stub runs as before: every trap but a null's, an empty copy, a copy past one granule, which polls per
granule, an observed store, whose code is lent no step, and an interrupt. Step counts are therefore the
reference's. A reference array keeps the stub, which tells the barrier of each element (D4).

**Heap bases across blocks and loops.** A `heapBase`, and every address derived from it, is good until a
collection site (`CollectionSiteTable`: a call, an allocation, a throw, a stub that may suspend), never past one:
the verifier holds every use to the stretch of collection sites its definition ran in
(`HeapBaseAcrossSafepoint`, `DerivedAddressAcrossSafepoint`). A poll is no collection site (D5): its slow path
may run the store's observer, which must not change the store (`IPollObserver`, checked), interrupts, or traps
on a spent budget, and none of these collects or moves the heap. So the back edge's poll does not end a loop's
stretch, and a loop free of collection sites keeps one heap base throughout. Translation loads one ahead of every
loop of a function that reaches the heap; `ShareHeapBases`, a pass before dead code, replaces each `heapBase`
that every path from the entry reaches through one `heapBase` and no collection site after it by that one (a
forward must-availability over reverse postorder), and dead code removes the loads ahead of loops that kept
their own. The selector then carries what it checked of the objects (offset, half-relative offset, reach,
array length; arm64's object pointer too) from a block's immediate dominator into the block, keyed by the
`heapBase` value and the object's: an array read in a loop whose length was read ahead of it is checked
there once, and each iteration checks only its index against the length and its element's end against the
bound. A loop with a call keeps its own `heapBase` after the call, as before. A collection never happens at a
poll, so nothing needs reloading on the poll's slow path: the rule is the verifier's. What changed is
translation's habit of loading the base again in every block, and the stretch numbering under
`StretchBoundary::Collection` (`MemoryStretches`): rounds over reverse postorder until no exit changes, a block's
entry the meet of its predecessors' exits, so that a block every edge reaches in one stretch is in it, where the
forward walk memory motion still uses gives a block its own stretch once a second stretch reached it, even if its
edges later agree. `ShareHeapBases` replaces a `heapBase` only within the stretch the one reaching it was loaded in,
by that numbering, so every rewrite is one the verifier accepts.

**Safepoints.** A collection starts only in the runtime: at the `AllocateObject` stub, a throw, a call (whose
callee may collect) and the atomic wait that may suspend a fiber. Each records its exit frame first. `BulkArray`
(`array.fill`, `array.copy`, `array.init_data`, `array.init_elem`) polls per granule and may trap but never
collects, and neither do `CastSlow` and `CopyElements`.

**Stack maps and root cells.** A compile whose features hold GC roots every reference of the `any` hierarchy and
every `externref` beside the `exnref`s, whether its module uses the feature or not, since any frame of the store
may hold an object (`compiler::rootMotionFor()`). Each root gets a one-word root cell, written at its definition;
a safepoint's `StackMapEntry` lists the cells that are roots there and counts the items it does not read
(`opaqueCount`). A slot may be listed twice where one cell backs two items: each is a logical root, the cell is
forwarded once (D18). Since a collection moves what a root holds, no root stays in a register across a
safepoint where it is live past it: it is reloaded from its cell after (`SafepointRoots::MovingEvery`,
`MovingLive`; without GC, `Fixed` keeps P5b's code byte for byte). Since only listed roots are spilled and
reloaded, the verifier holds the lists complete, in every build: translation records each value it traces
(`Function::markTraced()`, by `rootReferenceOf()` and its `TracedHeapTable`), and a traced value live past a
safepoint that does not list it is refused (`VerifierErrorCode::ReferenceNotRooted`), so a later pass that
stretches a reference's life across a call fails the compile instead of leaving a from-space offset in a
register. At a collection, `CompiledRoots` (registered by
each invocation) walks the invocation's Wasm frames along the frame-pointer chain from its exit frame
(`execution::FrameWalker`, return addresses stripped of their pointer authentication on arm64), looks each frame's
site up and visits its map's cells; a fiber's suspended invocation is walked from the exit frame its wait parked.

**No two-word roots (a departure from the plan).** The P20b plan named `RootEncoding::TwoWordReference` roots for
compiled frames, P5b's two-word spill form of a reference. Compiled code never emits one: every root cell is one
word (`ReferenceWord`), and the only value that would need the second word, its code word, is a function
reference, which is never traced (`compiler::translation::TracedHeapTable`: `func` and `nofunc` are
`TracedBy::Never`, and `rootReferenceOf()` roots no concrete function type's reference). This is sound, because a function reference never points into the GC
heap: a collection can neither move nor free what it names, so a frame need not report it. (An `i31` is traced
with the rest of the `any` hierarchy, harmlessly: it holds no address, so the collector leaves it as it is.)
`TwoWordReference` stays a row of `RootEncodingTable`, which no root source reports today.

**Root policies** (P20 D6), a row of `RootPolicyTable` by the mode (`ModeRootPolicyTable`):

| Mode | Policy | A root dead past the safepoint |
|---|---|---|
| Deterministic | `AbstractStack`: every traced local and operand, as the interpreters report them | kept: its cell is a slot of the map |
| Production | `Live`: only the references live past the safepoint, as Wasmtime and V8 keep them | counted among the opaque items, its cell not read |

Both count the same logical roots, so poll positions follow the reference's. Deterministic mode reaches
`AllocationLimitExceeded` at the same allocation as the interpreters; Production keeps a subset alive, so it may
only succeed where they trap with it, never the reverse, which the differential's lane 2 holds it to
(`Comparison.hpp`'s `LaneRootRules`). `api::EngineIdentity` records the policy, so an AOT artifact of one mode is
never loaded for the other.

**The barrier hook** (P20 D4). Translation puts a `writeBarrier(object)` right before every `storeField` of a
reference, in the same block with no collection site between: `struct.set`, `array.set`, and the field writes
of an inline allocation; a `bulkArray` of a reference array (`array.fill`, `array.copy`, `array.init_elem`) has one
of its destination before it. The verifier
refuses a reference store without it (`VerifierErrorCode::StoreWithoutBarrier`). The copying collector needs no
barrier (`BarrierKind::None`), which lowers to nothing, so the hook costs no instruction today; a generational
collector would lower it without a new seam. `EngineIdentity::collectorBarrier` records it.

**Heap-bound checks** (P20 D12). Every compiled field access checks the object's offset against the active half:
`offset - activeHalfStart` plus the bytes it reaches, unsigned, against the view's bound, a subtract and a compare,
trapping `HeapCorrupted` past it, which valid code never meets: a collector or compiler bug cannot read or write
outside the heap. An array access checks the index against the array's length (`checkArrayIndex`), traps with the
spec's trap past it, and clamps the index to zero under misspeculation where the Spectre guard is on (`cmov` on
x86-64, `csel` and `csdb` on arm64, as P5 clamps a table index); the element's end is checked against the bound
too. Eliding the bound check with a guard reservation is P20 Task 23b, a contingency taken only if the P20b bar
misses on a row where the check is measured to be the cost.

## Compile memory and the artifact cap

Every allocation of a compile goes through the counting arena of `LoadLimits::maxCompileBytes`, the same
budget the fast interpreter's lowering draws on. Before any of its work, each function reserves its bound on
that arena: the weights of its units, each by its class (`compiler::CompileWeights`: an instruction's class is
its opcode's; a `br_table` label, a declared local, a parameter of its type and an argument of its calls are classes
of their own; a class cheaper on an x86-64 SIMD tier the target has takes that tier's weight,
`compiler::CompileWeightsWithFeature`), plus `CompileFunctionOverheadBytes`. A module whose function's bound does not fit what is left of the budget is
refused `BudgetExceeded` before that function is translated, not after its peak; a body over
`CompileLimits::maxFunctionBodyUnits` is refused `FunctionTooLarge` before its bound is reserved. Past its bound,
a function draws on the rest of the budget, refused at the first allocation past it. Each function's code is
checked against its own cap right after it, and again once its entry adapter is added; the trampoline against the
floor. A function's cap is derived from its shape (`compiler::artifactCapOf()`): its body units times its
architecture's `bytesPerUnit`, plus its parameters, results and declared locals times `bytesPerLocal`
(`compiler::ArtifactExpansionTable`: on x86-64, 416 and 36 bytes, the most measured over the compile fuzzer's
generated functions, the spec suite and a function of 1'000 parameters re-entering through a host import, by half
again), never under `CompileLimits::artifactBytesFloor` (64 KiB) nor over
`artifactBytesCeiling` (64 MiB). Past it, the module is refused `ArtifactTooLarge`, naming the function, its
bytes and its cap; a module's code past what a 32-bit offset addresses is refused naming no function. The cap
bounds code, not memory: the code buffer draws on the same budget, and the engine seals the code straight from
it (`compiler::ICodeSealer`), so no copy of the code lies outside the budget or outlives the sealing.

A function allocates its temporaries from an arena of its own (`compiler::FunctionArena`), chunks of 4 KiB
doubling to 64 KiB over the counting arena, a block of its own past 16 KiB, and a freed small block kept for the
next allocation of its size class. When the function is done, or cancelled, the arena gives everything back
chunk by chunk; once the compile is cancelled, nothing is freed one by one.

The published constants (checked against the code by `PublishedLimits.compilerConstantsMatchDocs`):

<!-- compiler-constants:begin -->
- `CompileWeights plain (x86-64)`: 992 bytes per unit, the compile memory a unit of the class reserves, measured on chains of arithmetic, branches, ifs, loops, selects, global accesses, memory.size, table.size and ref.func.
- `CompileWeights plain (arm64)`: 1157 bytes per unit, the compile memory a unit of the class reserves, measured on chains of arithmetic, branches, ifs, loops, selects, global accesses, memory.size, table.size and ref.func.
- `CompileWeights br_table label (x86-64)`: 309 bytes per unit, the compile memory a unit of the class reserves, measured on br_tables of 1'000 labels, and one of 16'384.
- `CompileWeights br_table label (arm64)`: 291 bytes per unit, the compile memory a unit of the class reserves, measured on br_tables of 1'000 labels, and one of 16'384.
- `CompileWeights declared local (x86-64)`: 24 bytes per unit, the compile memory a unit of the class reserves, measured on 49'000 declared locals.
- `CompileWeights declared local (arm64)`: 24 bytes per unit, the compile memory a unit of the class reserves, measured on 49'000 declared locals.
- `CompileWeights memory access (x86-64)`: 3585 bytes per unit, the compile memory a unit of the class reserves, measured on loads and stores of a 32-bit, a 64-bit and another memory, and chained loads.
- `CompileWeights memory access (arm64)`: 4214 bytes per unit, the compile memory a unit of the class reserves, measured on loads and stores of a 32-bit, a 64-bit and another memory, and chained loads.
- `CompileWeights checked arithmetic (x86-64)`: 11274 bytes per unit, the compile memory a unit of the class reserves, measured on trapping and saturating conversions, divisions and remainders.
- `CompileWeights checked arithmetic (arm64)`: 9825 bytes per unit, the compile memory a unit of the class reserves, measured on trapping and saturating conversions, divisions and remainders.
- `CompileWeights runtime stub call (x86-64)`: 10764 bytes per unit, the compile memory a unit of the class reserves, measured on data.drop, elem.drop, memory.fill, memory.copy, memory.init, memory.grow, table.get of an import, table.set, table.fill, table.copy, table.init and table.grow.
- `CompileWeights runtime stub call (arm64)`: 8016 bytes per unit, the compile memory a unit of the class reserves, measured on data.drop, elem.drop, memory.fill, memory.copy, memory.init, memory.grow, table.get of an import, table.set, table.fill, table.copy, table.init and table.grow.
- `CompileWeights call (x86-64)`: 4707 bytes per unit, the compile memory a unit of the class reserves, measured on calls of none, two and twenty arguments, and return_calls of two.
- `CompileWeights call (arm64)`: 5690 bytes per unit, the compile memory a unit of the class reserves, measured on calls of none, two and twenty arguments, and return_calls of two.
- `CompileWeights call_indirect (x86-64)`: 32391 bytes per unit, the compile memory a unit of the class reserves, measured on call_indirects of none and two arguments, and call_refs, return_call_indirects and return_call_refs of two.
- `CompileWeights call_indirect (arm64)`: 39975 bytes per unit, the compile memory a unit of the class reserves, measured on call_indirects of none and two arguments, and call_refs, return_call_indirects and return_call_refs of two.
- `CompileWeights bit count (x86-64)`: 1640 bytes per unit, the compile memory a unit of the class reserves, measured on popcnt, clz and ctz without POPCNT, LZCNT and BMI1.
- `CompileWeights bit count (arm64)`: 1157 bytes per unit, the compile memory a unit of the class reserves, measured on popcnt, clz and ctz without POPCNT, LZCNT and BMI1.
- `CompileWeights float operation (x86-64)`: 3774 bytes per unit, the compile memory a unit of the class reserves, measured on f32 and f64 arithmetic, minima, maxima and signs, and unsigned conversions to floats.
- `CompileWeights float operation (arm64)`: 2588 bytes per unit, the compile memory a unit of the class reserves, measured on f32 and f64 arithmetic, minima, maxima and signs, and unsigned conversions to floats.
- `CompileWeights float rounding (x86-64)`: 8712 bytes per unit, the compile memory a unit of the class reserves, measured on f32 and f64 ceil, floor, trunc and nearest without SSE4.1.
- `CompileWeights float rounding (arm64)`: 2996 bytes per unit, the compile memory a unit of the class reserves, measured on f32 and f64 ceil, floor, trunc and nearest without SSE4.1.
- `CompileWeights parameter (x86-64)`: 963 bytes per unit, the compile memory a unit of the class reserves, measured on functions of 1'000 parameters, with and without a call.
- `CompileWeights parameter (arm64)`: 986 bytes per unit, the compile memory a unit of the class reserves, measured on functions of 1'000 parameters, with and without a call.
- `CompileWeights reference check (x86-64)`: 3359 bytes per unit, the compile memory a unit of the class reserves, measured on br_on_null and ref.as_non_null of a global.
- `CompileWeights reference check (arm64)`: 1353 bytes per unit, the compile memory a unit of the class reserves, measured on br_on_null and ref.as_non_null of a global.
- `CompileWeights call argument (x86-64)`: 248 bytes per unit, the compile memory a unit of the class reserves, measured on calls of 1'000 arguments.
- `CompileWeights call argument (arm64)`: 230 bytes per unit, the compile memory a unit of the class reserves, measured on calls of 1'000 arguments.
- `CompileWeights vector shuffle (x86-64)`: 33737 bytes per unit, the compile memory a unit of the class reserves, measured on 4'096 distinct i8x16.shuffles of two operands, on x86-64 without SSSE3.
- `CompileWeights vector shuffle (arm64)`: 486 bytes per unit, the compile memory a unit of the class reserves, measured on 4'096 distinct i8x16.shuffles of two operands, on x86-64 without SSSE3.
- `CompileWeights vector operation (x86-64)`: 4742 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3.
- `CompileWeights vector operation (arm64)`: 4328 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3.
- `CompileWeights vector sequence (x86-64)`: 12582 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3.
- `CompileWeights vector sequence (arm64)`: 11906 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3.
- `CompileWeights long vector sequence (x86-64)`: 25200 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3.
- `CompileWeights long vector sequence (arm64)`: 3736 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSSE3.
- `CompileWeights vector rounding (x86-64)`: 41260 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSE4.1.
- `CompileWeights vector rounding (arm64)`: 6034 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each of its SIMD opcodes, on x86-64 without SSE4.1.
- `CompileWeights vector memory access (x86-64)`: 7794 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each SIMD load and store, on x86-64 without SSSE3.
- `CompileWeights vector memory access (arm64)`: 5888 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 1'024 of each SIMD load and store, on x86-64 without SSSE3.
- `CompileWeights gc allocation (x86-64)`: 63107 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 5'000 struct.new, 5'000 array.new and array.new_default of a run-time length, and 5'000 array.new_fixed of four values.
- `CompileWeights gc allocation (arm64)`: 70728 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 5'000 struct.new, 5'000 array.new and array.new_default of a run-time length, and 5'000 array.new_fixed of four values.
- `CompileWeights gc access (x86-64)`: 8604 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 5'000 struct.get and struct.set, and of 5'000 array.get, array.set and array.len, of a global's object.
- `CompileWeights gc access (arm64)`: 9578 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 5'000 struct.get and struct.set, and of 5'000 array.get, array.set and array.len, of a global's object.
- `CompileWeights gc cast (x86-64)`: 34644 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 5'000 ref.test and ref.cast, and of 5'000 br_on_cast and br_on_cast_fail, of an anyref global.
- `CompileWeights gc cast (arm64)`: 37070 bytes per unit, the compile memory a unit of the class reserves, measured on chains of 5'000 ref.test and ref.cast, and of 5'000 br_on_cast and br_on_cast_fail, of an anyref global.
- `CompileWeightsWithFeature vector shuffle (x86-64, SSSE3)`: 3354 bytes per unit, the compile memory a unit of the class reserves on a target with the tier's features, measured on 4'096 distinct i8x16.shuffles of two operands, with SSSE3's pshufb.
- `CompileWeightsWithFeature long vector sequence (x86-64, AVX2)`: 18678 bytes per unit, the compile memory a unit of the class reserves on a target with the tier's features, measured on chains of 1'024 of each of its SIMD opcodes, with AVX2 and FMA.
- `CompileWeightsWithFeature long vector sequence (x86-64, AVX-512 full)`: 13654 bytes per unit, the compile memory a unit of the class reserves on a target with the tier's features, measured on chains of 1'024 of each of its SIMD opcodes, with AVX-512, VBMI, BITALG and VNNI.
- `CompileWeightsWithFeature vector rounding (x86-64, SSE4.1)`: 11718 bytes per unit, the compile memory a unit of the class reserves on a target with the tier's features, measured on chains of 1'024 of each of its SIMD opcodes, with SSE4.1's roundps and roundpd.
- `CompileWeightsWithFeature vector memory access (x86-64, AVX2)`: 2304 bytes per unit, the compile memory a unit of the class reserves on a target with the tier's features, measured on chains of 1'024 of each SIMD load and store, with AVX2.
- `CompileFunctionOverheadBytes (x86-64)`: 187854 bytes, what every function reserves besides, however small its body.
- `CompileFunctionOverheadBytes (arm64)`: 161645 bytes, what every function reserves besides, however small its body.
- `CompileLiveInEntryBytes`: 21 bytes per live-in entry, what each value live into a block reserves past its function's bound, as liveness finds it.
- `artifactBytesFloor`: 65536 bytes, the code cap of the smallest function, its entry adapter included.
- `artifactBytesCeiling`: 67108864 bytes, the hard ceiling on a function's code cap, whatever its shape derives.
- `ArtifactExpansionTable x86-64 bytesPerUnit`: 416 bytes per body unit, a function's code cap past the floor, per its shape.
- `ArtifactExpansionTable x86-64 bytesPerLocal`: 36 bytes per parameter, result or local, a function's code cap past the floor, per its shape.
- `ArtifactExpansionTable arm64 bytesPerUnit`: 832 bytes per body unit, a function's code cap past the floor, per its shape.
- `ArtifactExpansionTable arm64 bytesPerLocal`: 72 bytes per parameter, result or local, a function's code cap past the floor, per its shape.
<!-- compiler-constants:end -->

The caps of `CompileLimits {}`, per function unless stated, each refused with its named `CompileError`, and what
the artifact cap grows by per stack-map record (P5b Decision D22; checked against the code by the same test, its
`CompileCaps` table):

<!-- compiler-caps:begin -->
- `maxFunctionBodyUnits`: 7654321 body units per function, refused FunctionTooLarge.
- `maxFunctionInstructions`: 4000000 IR instructions per function, refused TooManyInstructions.
- `maxBlockParameters`: 100000 parameters per block, refused TooManyBlockParameters.
- `maxTotalBlockParameters`: 4000000 loop-header parameters per function, refused TooManyBlockParameters.
- `maxBranchArguments`: 16000000 branch arguments per function, refused TooManyBranchArguments.
- `maxPoolEntries`: 4294967295 entries per pool, refused PoolTooLarge.
- `maxLiveInEntries`: 16777216 live-in entries per function, refused LiveSetTooLarge.
- `artifactBytesPerMemoryAccess`: 20 bytes per memory access, what a function's code cap grows by per guest memory access, a fault site's record.
- `maxExceptionEdges`: 4000000 exception edges per function, refused TooManyExceptionEdges.
- `maxStackMapSlots`: 16000000 stack-map slots per function, refused TooManyStackMapSlots.
- `maxRootCells`: 100000 root cells per function, refused TooManyRootCells.
- `StackMapEntryBytes`: 16 bytes per stack-map entry, what the artifact cap grows by per safepoint.
- `StackMapSlotBytes`: 4 bytes per stack-map slot, what the artifact cap grows by per root a safepoint lists.
<!-- compiler-caps:end -->

Translation holds both IR pools to `maxPoolEntries` (at most half of what a pool index addresses,
`translationPoolCap()`) by reserving before it appends: every instruction room for its fixed part, and a wide
construct (a call's arguments and results, a branch's or a `br_table`'s edges, a block's parameters) its width
on top. A construct that appends more than it reserved is a translator defect. In release builds the backstop
refuses it, `PoolTooLarge` at the next instruction, but only once the pools pass the cap. Debug builds, which
the tests run, also hold the pools to the latest reservation's ceiling (`ReservationCeiling`: the pools when it
was made, plus what it reserved), checked at the next reservation and at the function's end. So any test that
drives a construct wider than an instruction's fixed part ends on its shortfall, whatever the pools' fill.

### How the weights were measured

`Hostile.eachWeightClassStaysWithinItsWeight` (`src/isoline/compiler/Hostile_test.cpp`, `[.hostile]`) compiles one
probe function per row of its table, a piece of WebAssembly repeated until the probe's class dominates the body, on a
counting arena that measures what is allocated from the function's reservation on, its share of the code buffer
included, reservations aside. A probe's class share is that allocation less the weights of its units of other classes,
divided by its units of the class; a class's weight is its largest share over its probes and both execution modes,
with half again of headroom, rounded up (less under MSVC's debug build, below). Plain is fixed first, from the probes
of plain units alone; every other probe holds only plain units besides its class's, so its share rests on Plain alone,
and the column is a fixed point after one more run. Measured with clang-release on x86-64, Production and
Deterministic alike, Spectre guard on (2026-11-29):

| Class | Probes | Largest share (bytes per unit) | Weight |
|---|---|---:|---:|
| plain | arithmetic, branches, ifs, empty and countdown loops, selects, globals, `memory.size`, `table.size`, `ref.func` | 661 (`ref.func`) | 992 |
| br_table label | `br_table`s of 1'000 labels; one of 16'384 labels | 206 (the one of 16'384, 2026-12-02) | 309 |
| declared local | 49'000 unused `i64` locals | 16 | 24 |
| memory access | loads and stores of a 32-bit, a 64-bit and another memory; chained loads | 2'384 (chained loads; the plain loads and stores 111, re-measured 2026-11-30) | 3'585 |
| checked arithmetic | trapping conversions and divisions; remainders and saturating conversions; signed remainders and unsigned divisions | 7'516 (trapping conversions and divisions) | 11'274 |
| runtime stub call | `data.drop`, `elem.drop`, `memory.fill`/`copy`/`init`/`grow` (of locals and of constants), `table.get` of an import, `table.set`/`fill`/`copy`/`init`/`grow` | 7'176 (`memory.init`, `table.copy` and `table.init`, MSVC `msvc-debug` under Windows' ABI, 2026-12-27; 4'691 under Clang and System V) | 10'764 |
| call | calls of none, two and twenty arguments; `return_call`s of two (none past the calls', 2026-12-11) | 3'138 (none) | 4'707 |
| call_indirect | `call_indirect`s of none and two arguments; `call_ref`s, `return_call_indirect`s and `return_call_ref`s of two (at most 14'992, 2026-12-11) | 21'594 (none) | 32'391 |
| bit count | `popcnt`, `clz` and `ctz` without POPCNT, LZCNT and BMI1 | 1'093 | 1'640 |
| float operation | `f32` and `f64` arithmetic and square roots, minima, maxima and signs; `f32.demote_f64`, `f64.promote_f32`; unsigned conversions to floats | 2'516 (unsigned conversions, Deterministic) | 3'774 |
| float rounding | `f32` and `f64` `ceil`, `floor`, `trunc` and `nearest` without SSE4.1 | 5'808 (`f32`, Deterministic) | 8'712 |
| parameter | functions of 1'000 parameters, with and without a call (2026-12-11) | 642 (around a call) | 963 |
| reference check | `br_on_null` and `ref.as_non_null` of a global (2026-12-11) | 2'239 | 3'359 |
| call argument | calls of 1'000 arguments, 996 of them distinct constants (2026-12-12) | 165 (GCC 16 `gcc-debug` on the reference machine; 86 under Clang) | 248 |
| vector shuffle | 4'096 distinct `i8x16.shuffle`s of two operands, without SSSE3: each word of the result built of two `pextrw` and a `pinsrw` (2026-12-13, clang `macos-clang`) | 22'491 | 33'737 |
| vector operation | a chain of 1'024 of each of its SIMD opcodes (2026-12-13, Apple Clang `macos-clang`, as the rows below) | 2'372 (`i32x4.extadd_pairwise_i16x8_s`) | 4'742 |
| vector sequence | a chain of 1'024 of each of its SIMD opcodes | 6'292 (`i16x8.q15mulr_sat_s`) | 12'582 |
| long vector sequence | a chain of 1'024 of each of its SIMD opcodes | 12'601 (`f32x4.relaxed_madd` without FMA) | 25'200 |
| vector rounding | a chain of 1'024 of each of `f32x4` and `f64x2` `ceil`, `floor`, `trunc` and `nearest`, without SSE4.1 | 20'631 (`f32x4.ceil`) | 41'260 |
| vector memory access | a chain of 1'024 of each SIMD load and store, each of an offset of its own | 3'898 (`v128.load8_splat`) | 7'794 |
| gc allocation | 5'000 each of `struct.new`, `array.new` with `array.new_default` of a run-time length, and `array.new_fixed` of four (P20b Task 26, 2026-12-20) | 42'071 (`array.new_fixed`) | 63'107 |
| gc access | 5'000 each of `struct.get` with `struct.set`, and `array.get`, `array.set` and `array.len`, of a global's object | 5'736 (the arrays') | 8'604 |
| gc cast | 5'000 each of `ref.test` with `ref.cast`, and `br_on_cast` with `br_on_cast_fail`, of an `anyref` global | 23'096 (the branches) | 34'644 |

A class whose lowering takes a sequence of its own without a CPU feature is measured without it, its column's
weight, and on an x86-64 SIMD tier that has it (`x86_64::SimdTierTable`) as a row of `CompileWeightsWithFeature`,
which a target with all of the tier's features reserves instead, the least of the rows it has
(`compiler::compileWeightOf()`, measured by `Hostile.eachFeatureWeightStaysWithinItsWeight` on the tier's
features). The vector shuffle was the first such class (#95): x86-64 has no byte permute before SSSE3, so the general `i8x16.shuffle` builds each
word of its result from two `pextrw` and a `pinsrw`, up to 64 instructions, and reserves 33'737 bytes; with
SSSE3 it is two `pshufb` and a `por`, a largest share of 2'236 bytes and a weight of 3'354. Each shuffle of the
probe has a mask of its own, since a pool keeps one constant per distinct mask. Under Plain's 992 bytes,
32'768 distinct shuffles (`Hostile.manyDistinctShufflesWithinTheArtifactCap`) overran their reservation on
x86-64 at every tier, by 1.6 times with SSSE3 and by 10.7 without; under these weights the function reserves
1.1 GB without SSSE3, refused `BudgetExceeded` before its work, and 143 MB with it, which it stays within.

Every other SIMD opcode is measured on a probe of its own (#303): a chain of 1'024 of it on a `v128`
accumulator, each operation's operand the one before, compiled at every x86-64 SIMD tier and for arm64 in both
modes. An operation to a scalar is followed by the splat of its result, one from a scalar preceded by lane 0's
extraction, a lane operation names its highest lane, a shift is measured by a variable and by a constant count,
and a memory access takes an offset of its own, further from the one before than a widened bounds check spans,
so that each keeps its own check. The splat or extraction a chain needs besides is charged to the opcode, not
taken off at its weight, so that a share rests on Plain alone and no SIMD class's weight lowers another's.
Before, every one of them reserved as Plain (or a load as a memory access); 888 of the 2'136 probes, each
measured at a tier or on arm64, overran their reservation. An opcode whose share stays within half of Plain's
weight on every tier and on arm64 stays Plain (the integer additions and subtractions, saturating or not, the
bitwise operations, the comparisons of an instruction of their own, `i16x8.mul`, the averages, the signed
narrowing, the float comparisons and `pmin`/`pmax`); the others are grouped by their largest share, on the baseline or on
arm64, into the five classes of the table, each opcode's class a row of `compiler::CompileWeightOpcodes`. Their
weights are twice their largest share (to within a byte), not half again, a margin for the toolchains they were
not measured under: GCC 16's and MSVC's debug builds allocate more (#283). The tiers above the baseline reserve the rows of
`CompileWeightsWithFeature` where the class's share falls by a quarter or more, measured at the tier:

| Class | Tier | Largest share (bytes per unit) | Weight |
|---|---|---:|---:|
| long vector sequence | AVX2 (with FMA, which fuses the relaxed multiply-adds) | 9'340 (`f32x4.max`) | 18'678 |
| long vector sequence | AVX-512 full | 6'828 (`i32x4.extadd_pairwise_i16x8_u`) | 13'654 |
| vector rounding | SSE4.1 (`roundps`, `roundpd`) | 5'860 (`f32x4.ceil`) | 11'718 |
| vector memory access | AVX2 | 1'153 (`v128.load`) | 2'304 |

`Hostile.everyVectorOpcodeStaysWithinItsWeight.<tier>` holds every opcode's probe within its class's weight at
each tier above the baseline, so that a tier of more features never costs more than the rows it has give it.

A `br_table` label is measured on one table of 16'384 labels as well as on runs of narrow ones (2026-12-02):
a run of narrow tables frees each table's temporaries before the next, so its share is what a label keeps,
while one wide table holds them all at once (the target list the IR hands the selector, the edge leaders and
labels, the switch's operand list before the machine function copies it), and its operand storage has just
outgrown a doubling. That is 206 bytes a label against 129 for the narrow tables, so the weight is calibrated
from the wide table: under the narrow tables' weight of 192, the wide table overran its reservation.

Each architecture has a column of its own (`CompileWeights`' `bytesPerUnit`, and
`CompileFunctionOverheadBytes`), since each backend's selection, register allocation and encoding allocate
what they allocate. arm64's was measured the same way by `Arm64Hostile.eachWeightClassStaysWithinItsWeight` (the
probes compiled for arm64 on an x86-64 host; the compile does not depend on the host), Production and
Deterministic alike, Spectre guard on (re-measured 2026-12-02 on P5's merged pipeline, clang-asan: what is
allocated does not depend on the sanitizer):

| Class | Largest share on arm64 (bytes per unit) | arm64 weight |
|---|---:|---:|
| plain | 771 (`ref.func`) | 1'157 |
| br_table label | 194 (the one of 16'384) | 291 |
| declared local | 16 | 24 |
| memory access | 2'809 (chained loads) | 4'214 |
| checked arithmetic | 6'550 (trapping conversions and divisions) | 9'825 |
| runtime stub call | 7'632 (`table.set`, MSVC `msvc-debug`, 2026-12-27; 5'344 under Clang, which the weight is half again of) | 8'016 |
| call | 3'793 (none) | 5'690 |
| call_indirect | 26'650 (none) | 39'975 |
| bit count | none past Plain (`clz`, `rbit` and `clz`, `cnt`: no sequence of its own) | 1'157 (Plain's) |
| float operation | 1'725 (`f32` arithmetic and conversions, Deterministic) | 2'588 |
| float rounding | 1'997 (`f64` roundings, Deterministic: `frint*` and the canonicalization) | 2'996 |
| parameter | 657 (1'000 parameters alone, 2026-12-11) | 986 |
| reference check | 902 | 1'353 |
| call argument | 153 (GCC 16 `gcc-debug`, 2026-12-12; under Clang none past the constants' Plain 1'157) | 230 |
| vector shuffle | 324 (`tbl` of two registers and its pool constant, 2026-12-13) | 486 |
| vector operation | 2'165 (`i16x8.shr_s`, 2026-12-13, Apple Clang `macos-clang`, as the rows below) | 4'328 |
| vector sequence | 5'954 (`i8x16.bitmask` and its splat) | 11'906 |
| long vector sequence | 1'869 (`f32x4.min`) | 3'736 |
| vector rounding | 3'018 (`f32x4.ceil`) | 6'034 |
| vector memory access | 2'945 (`v128.load8x8_s`) | 5'888 |
| gc allocation | 47'152 (`array.new_fixed`, P20b Task 26, 2026-12-20) | 70'728 |
| gc access | 6'385 (the arrays') | 9'578 |
| gc cast | 24'713 (the branches) | 37'070 |

arm64's overhead is the most any spec selftest function allocated past its units' weights on arm64, 107'763
bytes (`Arm64Hostile.specFunctionsStayWithinTheirReservation`), with half again of headroom: 161'645. Under
x86-64's column, P5's shape of 70 `br_table`s of 65'520 labels peaked on arm64 at 940'047'260 bytes against a
reservation of 881'311'068; under arm64's it stays within its reservation, as every other shape does under each
of arm64's ABI rows (`Arm64Hostile.hostileShapesStayWithinTheBudget`).

A parameter is a class of its own since P5b Task 8 (2026-12-11). A function's parameters reserved nothing
before, and a function of 1'000 parameters whose body is one instruction allocated 608'408 bytes on x86-64
against a reservation of 275'854 (572'640 against 249'975 on arm64), which
`Hostile.tailCallChainsWithThousandArguments` found: each parameter's value at entry, its frame slot and its
move in the entry adapter cost about what a plain unit does. A function's reservation counts its type's
parameters as it counts its declared locals. The probes hold the most parameters a type has, so their share
still carries what such a small function allocates besides, which 1'000 units dilute less than 49'000 locals do.

An argument of a call is a class of its own since #261 (2026-12-12), counted from the body: each call of any form
(`call`, `call_indirect`, `call_ref` and their `return_` forms) adds its callee type's parameters
(`compiler::callArgumentsOf()`). Its producer is a unit of its own, but the argument costs past it: an operand
of the call, a value live up to it, an outgoing register or stack slot and the move there. A function of one
parameter whose body is 999 constants and a `return_call` of 1'000 arguments
(`Hostile.tailCallChainsWithThousandArguments`' `rotate` entry) allocated 1'309'656 bytes on x86-64 against a
reservation of 1'272'532 that counted no argument, as it did before exception handling was compiled (the same bytes
at `4745a267`, and with the compile's features without exception handling: that function's calls have no site).
Under the weight it reserves 1'520'532. The weights are GCC's: a debug build with GCC 16 (`gcc-debug`, libstdc++)
allocates 165 bytes an argument on x86-64 (24'241'888 bytes for the probe's 20'000, on the reference machine, and
the same on macOS) and 153 on arm64, where Clang's builds measured 86 and nothing past the constants' Plain weight.
The first weights, 129 and 0, were measured under Clang alone, and GCC 16's build overran both: 248 and 230 are
half again over GCC's shares.

A weight must hold on every supported toolchain and build type. The headroom, half again (twice for the SIMD classes
but the shuffle), is over the largest share Clang's and GCC's builds measured, but for the x86-64 runtime stub call,
whose is over MSVC's (below). MSVC's debug build allocates more than they do, and every weight holds there too, with
less to spare. Three are closest (MSVC `msvc-debug`, 2026-12-27; the x86-64 vector shuffle follows with 18 %), and a
change that makes one of them allocate more fails there first:

| Class | Largest share under `msvc-debug` | Weight | To spare |
|---|---:|---:|---:|
| plain (x86-64) | 978 | 992 | 1 % |
| runtime stub call (arm64) | 7'632 (`table.set`) | 8'016 | 5 % |
| float operation (x86-64) | 3'233 | 3'774 | 17 % |

Plain keeps its weight: half again over 978 is 1'467, under which a function of 200'000 plain units would no longer
compile within the default budget.

The runtime stub call's x86-64 weight, 7'037, held under System V and not under Windows' ABI (2026-12-27): a unit of
`memory.init`, `table.copy` or `table.init` allocates 7'176 bytes in MSVC's debug build (101'540'296 bytes for the
probe's 10'000 units), more than the weight. Most of it is the target's ABI, not the toolchain: the same MSVC builds
compiling for System V allocate 5'493 bytes for the same unit (debug) and 4'914 (Release), and for Windows 7'176 and
6'555. A compile for Windows allocates that much on every host, so the weight covers it, with half again of headroom:
10'764. `Hostile.runtimeStubCallsStayWithinTheirWeightUnderWindowsAbi` compiles the heaviest pieces for Windows on
every host.

`br_on_null`, `br_on_non_null` and `ref.as_non_null` are a class of their own too (2026-12-11): measured as plain
units, a piece of each measured 1'303 bytes a unit on x86-64 against Plain's 992, a test of the reference's kind
byte with a branch or a trap site of its own.

arm64's `br_table` label is calibrated from the wide table too: 194 bytes a label against 119 for the narrow
tables (under its narrow tables' weight of 216 the wide table held, but only just). arm64 writes a jump table's
entries resolved from the branch layout's block offsets, not as a fixup each (40 bytes in a list that
doubles), which took its wide table from 197 to 184 bytes an added label.

A loop measured nothing past its units' plain weights, so it is a plain unit. Every probe's result reads the
values its pieces write, so that no chain of them is dead code the passes remove before it is measured: until
2026-11-29 the float probes' were, and measured nothing; measured live, the float operations and roundings are
classes of their own. A chained load, whose address is the
load before it, takes a bounds check of its own, where loads from one address share theirs: three times the
share, and the class's weight. Every lowering sequence of the selector (`x86_64::Sequence`) names the probe that
measures it (`Hostile.everyLoweringSequenceHasAWeightProbe`, complete by a `static_assert`), so a sequence added
without one fails the build rather than reserving as Plain unmeasured, and the probe it names selects it
(`Hostile.everyWeightProbeReachesItsSequences`), as it selects the step rows (#528) of the sequences that became
steps, each named with its sequence's probe in `StepRowProbes`; the bit counts' sequences outweighed Plain, so they are a class
of their own. An opcode's class is its `CompileWeightOpcodes` row, or else its immediate's
(`CompileWeightImmediates`): a load or a store is a memory access, a numeric, local, global, branch or constant
Plain; an opcode the compiler compiles whose immediate names a function, a table, a segment, a memory, a type or a
tag has no class of its immediate, and fails the build without a row (`memory.size`, `table.size` and `ref.func`
have Plain rows, measured). `CompileFunctionOverheadBytes` is
the most any function of the committed spec selftests the compiler compiles (5'123 that are not their module's
last, `Hostile.specFunctionsStayWithinTheirReservation`) allocated past its units' weights and its share of the
code: 125'236 bytes (`call.0.wasm`'s function 76), with half again of headroom. Most of it is what every
function allocates however small (its machine function, its liveness, the allocator's tables), and the rest
the arena's last chunk, at most 64 KiB. The artifact's own containers (the code buffer, its fixups and labels,
which grow by doubling) are counted apart from a function's temporaries, as the arena's budget covers both: one
function's temporaries plus the artifact built so far.

Under the default 256 MiB `maxCompileBytes`, a function of 200'000 plain units reserves 198.6 MB and one of
50'000 units of calls of two arguments 95 MB (`Hostile.compilesLargeOrdinaryFunctionsUnderTheDefaultBudget`),
and every bundled guest of Contour's (`plasma.wasm`, the largest at 92'684 bytes, reserves 2.6 MB for its largest
function, and compiles in 52 ms at a 3.0 MB peak). Of Review Focus 5's hostile shapes, the 100'000 nested blocks
and the 10'000-parameter merge compile (the merge's 650 KB of code within the 25 MB its shape derives); the
switches, the 50'000 locals across a loop and the nested loops are refused `BudgetExceeded` before any of their
work.

Not every large function compiles under the default budget. A `call_indirect` is the costliest unit: about 22 KB
of compile memory each (its bounds and signature checks, the dispatch row and the host-call path), so it reserves
32'391 bytes, and a function of more than about 8'300 of them is refused `BudgetExceeded`. A load or a store
reserves 3'585 bytes, so a function of more than about 75'000 loads and stores is refused `BudgetExceeded` too,
as is one of more than about 23'800 checked arithmetic units (11'274 bytes each: trapping conversions
and divisions measured the class's largest share, 7'516 bytes, in both modes), and so is one of more than about
31'000 float roundings (8'712 bytes each) or 24'900 runtime stub calls (10'764 bytes each: bulk memory and table
operations). A module that needs more raises `maxCompileBytes`.

A call costs one operand for its clobbers, `machine::ClobberOperand`, which names its convention's row: the
registers the row does not preserve, written at the call, as the allocator, the verifier and the assignment
checker all derive from the row (`machine::forEachClobbered()`). A call's operands are its leading ones, one per
argument register, the clobber set and one per result register; a 48-byte operand pool entry each
(`static_assert`ed). Liveness's live-in sets are sparse, per block the values live into it, found value by value
from their readers up to their definition: their size is the liveness itself, not values × blocks, so a long run
of branches costs what lives across it, and `CompileLimits::maxLiveInEntries` (2^24) caps it.

Liveness is also the one analysis a reservation linear in the body cannot bound: its size can be the product of
two input dimensions, values live across blocks × those blocks. So it charges its live-in entries to the arena as
it finds them, a batch of 4'096 ahead of those it stores (`compiler::ILiveInCharge`), `CompileLiveInEntryBytes`
each on top of the function's bound; past the budget, the function is refused `BudgetExceeded` before the
entries are stored. `Hostile.liveInEntriesStayWithinTheReservation.*` measures it on 2'048 values live across a
run of 2'048 `if`s, 12.6 M entries from a body of 22 K units, and on 1'365 values, just past 2^23 entries, where a
table grown by doubling would hold twice what it needs (the allocator counts its live-in table by block, then
fills it: one allocation of 4 bytes an entry, no growth and no sort): 7 bytes per entry past the function's bound
(the entry as found and as stored by block, the ranges and the edge moves it becomes; clang-release, both modes,
2026-11-29; 14 while the table grew by doubling), within the charge, which keeps the 21 bytes measured on the
doubling table's 14 with half again of headroom. The function's whole allocation stays within its bound and the charge;
under the default budget it is refused `BudgetExceeded` in its liveness.

## Lowering as data

A row of either target's `Selection.def` says what it emits, as data, and what that computes (#528,
[docs/design/528-lowering-as-data.md](design/528-lowering-as-data.md)), so that a solver can check it (#531) and a new
target or instruction form is a matter of rows.

- **Steps** (`machine/Steps.hpp`). A converted row names `steps(Name)`, whose row in the target's `StepRows.def`
  lists its steps in order: instructions, traps, constants, derived operands and the address a guard binds. Each
  step applies under the **facts** it names (`when`, `unless`), which the selector computes once per instruction
  before the first step: the offset is zero or fits a displacement, its end fits, the Spectre guard, the
  speculation barrier, the index clamp, a known-zero high half, a folded address. A `Facts` set holds 128 facts in
  two words (#541's E12), a row's steps name at most 8 of them. CPU features stay in the row's `requirement`,
  decided when the row is chosen.
- **Slots** name the values: the instruction's operands and result, temporaries of each register class, an
  immediate of the instruction, a condition, a memory operand made of slots, the function's zero. A register is
  created at the step that defines it, so the order of virtual registers is the handwritten code's.
- **Derived operands** keep the memos the handwritten code kept: `ZeroExtended` (the block's zero-extending copy),
  `BoundLess`. Their providers are C++, so each target's `StepProviders.def` is a table of them, each marked
  `EmitsNothing` or `EmitsCode` (`machine::ProviderEffect`) with what it defines; the table, not an enumerator's
  place, classifies a provider. Since #541's L9 none emits code: a provider names the register a memo keeps where
  a fact says the block made it (`ZeroExtensionKnown`, `LimitKnown`, `ArrayChecked`, `WideningKnown`), and the
  row's own steps make it where not, which the provider of Use operands, or the selector after the row, then keeps.
  What would make a row name too many facts goes in a row the selector emits before it (`StepRowPreludes`:
  x86-64's `ArrayCheck`, arm64's `ArrayCheck` and `MemoryCheckShares`), which makes the memo's value first.
- **Bounded loops.** A `ForEach` step opens a body, closed by `EndForEach`, that runs once per iteration of a source
  the target names (x86-64's SSE2 shuffle: the eight words of the lane immediate), at most its bound. Each iteration
  has facts of its own (`IterationFacts`, which only a body may test), its index (`Slot::Iteration`) and immediates
  strided by it (`Slot::IterationImmediate`). A register the body defines is the iteration's own; one value may be
  carried through the iterations (the carry takes the body's `next` register at the end of an iteration that
  defines it), and one defined before the loop may be rewritten in place (`UseDef`). A `ForEach` emits nothing and
  is no provider.
- **Shuffles** (#537). Each target's `ShufflePatterns.def` matches a shuffle's sixteen lane indices against its rows;
  the match's shape picks, by the target's `ShuffleShapeTable`, the `StepRows.def` row that emits it (arm64's `tbl`
  rows also name the table indices they load), so a shuffle is a row of data, and
  `shufflePatternGuaranteesHold` checks each row's shape predicate.
- **Stub calls** (#528's E6). `stubCall(Name)` names a row of the target's `StubRows.def`: the runtime stub, the
  words it passes (the operation's code, operands, immediates, constants; a v128 operand by halves, a float by its
  bits) and what it gives (a value, a v128 joined from two halves, a float's bits): x86-64's rounding without
  SSE4.1, its fused multiply-add without FMA and its swizzle without SSSE3.
- **Edges, spreads, stub calls and entry operands** (#541's E14 to E17). A terminator's row names its successors'
  labels (`Slot::Edge`, one; `Slot::EdgeList`, every one from the first named on) and a list's length
  (`Slot::SpreadCount`, a switch's count of targets); a `Spread` operand (its `SpreadRule`: arguments, results,
  trailing types, edges) becomes one operand per element, in order, and a `ForEach` over a spread
  (`forEachOperand()`) runs once per element, its body checked once since every iteration begins as the first. A
  `SetEdges` step gives a block no successors (a trap's). A `StubCall` step calls a runtime stub under the host
  convention, through the target's call rows (`CallStub`'s; x86-64's `callStub()` and arm64's `emitCall()` are
  gone), its words registers and its last operand, if it defines one, the stub's
  value: the only register it defines. An `EntryOperand` step writes an immediate into an operand of the function's
  `Entry` pseudo-instruction (the FunctionEntry poll's). `Jump`, `Switch` and `PollStoredAtEntry` are such rows on
  both targets, and the inline `array.copy` (`CopyArrayInline`) one of a stub call on both. An arm64 row holds up
  to `machine::MaxSteps` (64) steps, as a cast's (`TestCast`, 60) and that copy's (51) need.
  An arm64 call or return is a sequence of such rows over its lists (`CallSpreads`, #541's L4; `StepRowPreludes`,
  `postludesOf()`): a `ForEach` over `WasmArguments` stores those on the stack, the call's pseudo-instruction takes
  the same list spread to one operand per register position of its `CallLayout` (0 where nothing is passed), and a
  `ForEach` over `Results` loads those in memory. A tail call (#541's L5) is one too, of the same argument list, with
  its frame's release as a spread of its own (`TailRelease`): the frame's cost, the callee's, and the live step
  countdown, which `LoadTailCountdown` loads first where only the execution state holds it.
  A throw (`Throw`, #541's L6) loops over its `Payload`, each value stored to its 16-byte cell of the host scratch, and
  ends in the stub's call, its landing pads as the block's successors (the `ExceptionEdges` provider) and `ThrowExit`; a
  `CaughtValue` is the same loop over the one cell it reads.
- **Contracts** (#541's E18). Every pseudo-instruction has a row of its target's `PseudoContracts.def`
  (`machine/Contracts.hpp`): its operands by position (single operands, or runs a convention spells: its argument
  registers, its result area's pointer, its result registers; and a call's clobber position), the registers it
  clobbers (a convention's caller-saved set), the stubs it calls, how it traps, what it does with the step
  countdown and the stack, and the records its expansion makes (fault sites, safepoints, exception sites, return
  addresses, unwind steps). The allocator's and the verifier's operand constraints are derived from it per host
  convention at build time (`constraintsOf()`, `DerivedConstraints`): a pseudo's constraints are no table of
  their own. `Contracts.recordsMatchTheEmitter` holds the records to what the encoders make.
- **Contract meanings** (#541's E19). An operation whose effect is a call or a runtime transition states its
  meaning with `ISOLINE_CONTRACT_OPERATION_MEANING(Name, Contract, Nodes, Build)`: its result (or, without one,
  its meaning's root) is the uninterpreted call of its contract's callee (`MeaningOp::Call`) over its arguments,
  and what it writes, charges, traps with and collects is its contract's effects (`OperationContract`), not
  terms of its own. `AllocateStruct`, `AllocateArray`, `BulkArray` and `CopyArrayInline` are such rows. So are
  the calls (#541's L4), whose callee no fixed stub is but what their operands name (`CalleeKind`: a function, an
  import, a table's row, a reference's row, the stub `call_stub`'s immediate names), which the call reads first
  (`CalleeKindTable`); their arguments are variadic (`CallOperands::Omitted`) and their effects any call's
  (`CallEffects`: memory, countdown, traps, collections, throws). The tail calls (#541's L5), terminators, state
  the same of the callee they leave by, and that they leave their function by it (`TailCallEffects`,
  `ContractEffect::LeavesFunction`: a lowering that calls and falls through is refused,
  `*Contracts.tailCallRowsLeaveTheFunction`): `return_call`'s a module's function, `return_call_import`'s an import (as
  `call_import`'s, one uninterpreted callee), `return_call_indirect`'s a table's row, `return_call_reference`'s a
  reference's row. So do the throws (#541's L6), terminators that leave by their stub's call: `throw`'s the `Throw`
  stub of its tag, its values through the host scratch (`CallOperands::Omitted`), `throw_ref`'s the
  `ThrowReference` stub of its exnref; each may write memory, trap and throw, and `throw` may collect (its
  exception takes a slot of the store's arena, `Store::addException()`), `throw_ref` never. A landing pad's
  `caught_value` is no call: its value is the host-scratch cell its immediate names.
- **Frame meanings** (#541's L3). `enter_frame` and `leave_frame` state what every pattern of their rows computes,
  over two variables a verifier binds per selected row (`OperationContext::FrameAccounting`, the function's
  `FrameAccounting`, and `ReleaseIntoTailCall`): a frame charged keeps its charge until `leave_frame` gives it
  back; one only checked leaves the counts as they were (`LeaveCheckedFrame` emits nothing), and so does a
  `leave_frame` whose give-back arm64 moves into the tail call after it (`LeaveFrameIntoTailCall`). Where
  `enter_frame` traps it may have written the counts (`TrapWrites::ResetByTrapExit`: x86-64 subs them in memory
  before its checks), which the trap exit sets back to the invocation's own; every other operation writes nothing
  where it traps.
- **Post-allocation steps** (#528's E8, grown by #541's E20; `machine/ExpansionSteps.hpp`). A pseudo-instruction
  the allocator sees as one instruction expands into a row of its target's `ExpansionRows.def`: instructions over
  its allocated operands (six named, and a variadic tail's by position), role registers (`ExpansionRole`: the
  execution state, the instance context, the countdown, the stack and frame pointers, the link register, scratch
  registers, a stub's arguments, results), frame quantities and execution-state fields that C++ computes
  (`FrameQuantity`), physical registers, immediates and table forms its operands choose, and up to sixteen local
  labels, in at most `machine::MaxExpansionSteps` (96) steps. A step may hold only under expansion facts (`ExpansionFact`, a 128-bit space of its
  own: `when`, `unless`), and `ForEach`/`EndForEach` repeat a body over a list (`ExpansionIteration`: saved and
  kept registers, stack argument and tail words, parameters, result cells), checked once since every iteration
  begins as the first. `isWellFormedExpansion()` refuses at build time memory inside an exclusive pair, a label
  bound twice, inside a loop or under other facts than its branches, and a loop nested, unclosed or under facts.
  Each target expands a row through a template over a trait class (`machine/ExpansionInterpreter.hpp`) that says
  what the slots are for the pseudo at hand, and a sink of the target's assembler: compiled at build time
  (`expandCompiled()`, below), or interpreted by `expandSteps(assembler, steps, trait)` through the shared walk
  `interpretExpansion()`, the reference both are held to. #541's E21 adds what a body places out of line and
  what it records: `Defer`/`EndDefer` open a section, emitted after the body where its `DeferredOrder` says (with
  the body's paths, after its exits, or last) and entered at its local label, its way back `FunctionLabel::Resume`;
  a branch may name a function label (`FunctionLabel`: a trap site, the pending and unwound exits, a block, the
  jump table, the trap exit); `Record` makes a record where it stands (`ExpansionRecord`: return address, fault
  site, safepoint, exception site, unwind step, frame), which its pseudo's contract must name; `StubCall` calls a
  runtime stub as `callStubNow()` does; `EmitCode` emits a code row of `ShadowStackTable` (`ExpansionCode`). Memory
  operands compose a role's register with a displacement: an execution-state field (`StateAddress`, `StateField`,
  the runtime layout's offset) or a frame quantity (`FrameAddress`). A section names of its body's labels only its
  own entry, and is checked with it. #541's E22 gives frames (`machine/Frames.hpp`: `FrameRow` per OS ABI, its
  prologue, body entry, epilogue and tail leave; `HardeningRow` at a target's sites under facts) and routines
  (`machine/Routines.hpp`: `RoutineRow` per `RoutineKind`) the same form. A table operand (`TableOperand`) is a
  memory or constant operand the trait makes of the pseudo's registers (a jump table's entry and address). Rows so
  far: arm64's exclusive loops and subject traps (`TrapIfSubject`, `TrapIfZeroSubject`), switch (`Switch`, its
  barrier and a count of two instructions as facts, the count's instructions table forms), traps (`Trap`,
  `TrapIf`, `TrapIfZero`, `TrapIfPending`) and polls (`Poll`, `PollCountdown`, `PollStored`: whether the site
  charges a step a fact, the slow path a section keeping the registers the host call clobbers in pairs, `ForEach`
  over the kept General registers and then the Float ones, a pair's second register its `Element`'s part 1, the
  Float ones one q each where the function holds vectors, `KeepsVectors`, around a `StubCall` of PollSlow), and its
  frames (#541's L3, `arm64/FrameRows.def`): one `FrameRow` per OS ABI, the prologue (the frame's record, the
  `CallTarget` site's `paciasp` or `bti c` spliced in from its `HardeningRow`s, the entry poll, its slow path a
  `Last` section in a range of its own, and the charge or check of the call depth and the stack values), what a
  tail entry repeats of it (`bodyEntry`: the native stack check, the frame record, the saves, the body with its
  probe, the context slot) and the epilogue, `Return`'s row; `Entry`'s row is empty, and `LoadIncoming*`,
  `LoadVectorConstant`, `RestoreInstanceContext`, `MoveConstant` and `AllocateStack` are rows. A list's elements may
  have facts of their own (a trait's `elementFacts()`: a save of two registers, `PairedElement`, of the Float file,
  `FloatElement`); a number no immediate holds is a list of its parts (`CostParts`, `FrameParts`, `AllocationParts`,
  `ProbePageParts`, `PoppedParts`, `ConstantParts`: its immediates, or the `movk`s past the first instruction that
  makes it); a `Bind` of a function label says where a tail entry goes on in the prologue (`PastSigning`, `NativeCheck`). The
  hardening rows are held to `Hardening.hpp`'s policy tables at build time; and its calls (#541's L4): `CallDirect`,
  `CallDispatched` and `CallStub`, a dispatched one's host path a shared body (`HostCallBody`: the typed leaf branch,
  `ForEach` over the `Parameters` to their cells, CallHost with the call's return address as its exit, `ExitAddress`,
  and the `ResultCells` back), a routine's length rather than a row's; and its tail calls (#541's L5): `TailCallDirect`
  and `TailCallDispatched`, whose facts say what becomes of the frame's release (`LeavesRelease` to the callee's tail
  entry, `ReleasesFrame` here) and whether stack arguments move (`MovesArguments`, by `ForEach` over the `TailWords`,
  `CoversFrame`), an address made of a base and an offset a list's element (`TailMoveEnds`, `EntryStack`,
  `CalleeStack`), and the two paths of a dispatched one shared bodies: `HostTailBody`, `HostCallBody`'s call with the
  function's own epilogue after it, and `UntailedRowBody`; the tail entries they go to are `TailEntryTable`'s
  (`FrameRows.def`), one per `machine::TailEntryKind` and `TailEntryShape` (whether the release and the function's charge
  are one, and how the frame is accounted for), each filtered at build time to the steps such a function emits, since
  every function has all four; and an exception's way (#541's L6): `ThrowExit`, and of `FrameRows.def` the unwound exit
  every stub that may unwind branches to (`ResumeSequence`, the shadow stack's pop its `ResumePop` hardening), what a
  landing pad opens with (`LandingPadSequence`: its hardening, the context from its slot) and the pending exit; and the
  stub calls (`CallStub`'s rows; `emitCall()` is gone); its generated routines (#541's L8,
  `arm64/Routines.def`: the entry trampoline, the trap exit, an entry adapter, a typed entry and a host adapter) are
  each a list of named sequences, a frame's (`CallTargetSequence`, `AllocationSteps`) among them, joined at build time;
  `Trampoline.cpp` computes only what their loops ask for, an element at a time, a host adapter's arguments one ordered
  list of moves (`RegisterMoves`); x86-64's atomic loop
  (`AtomicLoop`), subject trap (`TrapIfSubject`), branches (`Branch`, `CompareBranch`, `FloatCompareBranch`, the
  edge that falls through and flags already set as facts), switch (`Switch`, its guard as facts) and traps (`Trap`,
  `TrapIf`, `TrapIfPending`) and polls (`Poll`, `PollCountdown`, `PollStored`: whether the site charges a step a
  fact, the borrow undone and the slow path two sections with the body's paths, the slow path keeping the registers
  the host call clobbers by `ForEach` over the kept Float and General registers, each at its slot, `ElementAddress`,
  around a `StubCall` of PollSlow), and its frames (#541's L3, `x86_64/FrameRows.def`): one `FrameRow` per OS ABI,
  the prologue (the frame's record, the FunctionEntry site's `endbr64` spliced in from its `HardeningRow`, push and
  set of the frame pointer each with its unwind step, the entry poll, the charge or check of the call depth and the
  stack values, the native stack check, each step a fact of the function's `Entry` and frame), what it runs past
  the checks (`bodyEntry`: the saves by `ForEach` over `SavedRegisters` and the allocation with its probe), and the
  epilogue, `Return`'s row (the pops by `ForEach` over `RestoredRegisters`); the pre-frame range and the entry
  poll's slow path are the prologue's `Last` sections, which go back past the poll to a `BindResume` step, and a
  branch to a section's entry may stand under facts of its own (the Defer binds it under none). CET's other sites
  are hardening rows too: a landing pad's `endbr64` and the resume sequence's shadow-stack pop. `Entry`'s row is
  empty; `LoadIncoming*`, `RestoreInstanceContext` and `LoadVectorConstant` (its idioms as facts) are rows; and its
  calls (#541's L4): `CallDirect` (a `Call` of the `Callee` function label), `CallDispatched` and `CallStub`, whose
  rows take the popped stack arguments back and reload r14 as facts say, and a dispatched call's host path is its
  own `HostCallBody` (the typed leaf branch, `ForEach` over the `Parameters` to their cells by `HostCellTable`, a
  `StubCall` of CallHost and the `ResultCells` back); and its tail calls (#541's L5): `TailCallDirect` and
  `TailCallDispatched` restore the saves by `ForEach` over `SavedRegisters` and move the stack arguments by
  `ForEach` over `TailWords`; where the two areas differ in size the frame link moves in an `AfterExits` section,
  the first of a function opening its link-only range by `Record` steps (`OpensLinkRange`); then the frame row's
  `tailLeave` (lea rsp, [rbp], pop rbp and the jump). A dispatched one's host path is `HostTailBody`, the host
  call from the frame not yet left, then the epilogue, `Return`'s steps as one macro; and an exception's way (#541's
  L6): `ThrowExit`, and of `FrameRows.def` the `LandingPadSequence` and the `ResumeSequence`; and the stub calls,
  through the call rows (`CallStub`'s; `callStub()` is gone). Each target's traps branch to its shared trap site, a
  body of its own (`TrapSiteBody`).
- **Compiled rows** (#541's stage 7). The rows are data; what runs per instruction is that data compiled at build
  time, each step a constant of a template's instantiation, so that its kind, its facts, its operands' slots and a
  `ForEach`'s extent cost nothing at run time. The interpreters stay, as the reference every compiled walk is held
  to.
  - A step row: each target's `CompiledStepRows` holds, at its `StepRowId`'s index, the compiled function of every
    row of `StepRows.def`, generated from the `.def` by its row macro (x86-64's `compiledSteps<rowSteps::NameSteps>`,
    over `machine/CompiledSteps.hpp`'s `WalkedStepsOf` and `ArraySteps`; arm64's per `StepRowPart`, a folded
    comparison's flags apart). The selector calls `emitStepRow()`, which sets up the row's run once and calls that
    function; `emitSteps()` interprets the same steps.
  - An expansion row: `expandCompiled<Source>(assembler, trait)` walks the body a `machine::ExpansionStepSource`
    gives, `machine::compiledExpansion()` at its heart, and `expandCompiledSection<Source>()` one of its deferred
    sections (`machine::compiledSection()`, the section chosen at run time among the body's `Defer`s). The sources
    are a pseudo's row (`ExpansionRowSteps<P>`), a constexpr array (`machine::ExpansionArraySteps<Array>`) and a
    row of a table (`machine::TableRowSteps<Table, Row>`: a hardening's, a tail entry's, an exclusive loop's). A
    call site whose pseudo or row is known only at run time names its candidates: `expandRow<P...>()` and
    `expandRowSection<P...>()` instantiate one walk per pseudo and take the one that matches, and
    `machine::visitIndexed<Count>()` one per row of a table, its index a template argument.
  - The routines (`Routines.def`: the trampolines, adapters and typed entries) go through the compiled path too:
    arm64's by `expandCompiled<machine::ExpansionArraySteps<routineRows::KindRoutine>>`, x86-64's by
    `expandCompiled<machine::TableRowSteps<RoutineTable, Row>>` with the row chosen at run time
    (`Trampoline.cpp`). Each target's `*Routines.everyRoutineEmitsTheOldBytes` holds them to their record.
  - The equivalence tests hold each compiled walk to the interpreter's, emission for emission:
    `X86_64Steps.compiledRowsEmitWhatTheInterpreterDoes` and `.everyCompiledRowEmitsWhatTheInterpreterDoes` (every
    step row under every combination of the facts it names that can hold, past 2^10 of them a sample, but the rows
    only their selection gives forms, listed by name), `Arm64Steps.compiledRowsEmitWhatTheInterpreterDoes` (every
    row and part), and `X86_64Expansion`'s and `Arm64Expansion.compiledBodiesEmitWhatTheInterpreterDoes` (every
    expansion row, frame sequence, hardening row, tail entry and exclusive loop, and each section of each).
  - A new step row is compiled with no more than its row in `StepRows.def`: the `.def` generates its entry of
    `CompiledStepRows`. A new expansion row is compiled where its pseudo is expanded: give the call site its
    `expandCompiled<ExpansionRowSteps<P>>()` call, or add the pseudo to its `expandRow<...>()` candidates (and, if it
    defers a section, to `emitSection()`'s, which a `static_assert` over the rows' `Defer`s enforces); a new body or
    table is a source of its own. Then add it to its target's equivalence test.
- **Well-formedness** is checked at build time, under every combination of the facts a row names: each slot is
  defined once before it is read, and each operand's role is its form's. A loop's body is checked under every
  combination of its iteration's facts and the instruction's: every iteration begins as the first does, so one
  walk per combination checks them all. Its sets of slots (`SlotSet`) hold 128 slots (#541's E13); each target's
  check of its rows runs in parts, each within the constexpr budget.
- **Meanings** (`machine/Meaning.hpp`) are expressions over bit vectors: per IR operation in
  `intermediate/OperationMeanings.def` (a result, if it has one, and where it traps its condition and `TrapCode`, a
  guard's its `trap` immediate's; a guard's meaning is built from `intermediate/Guards.hpp`'s own functions, an
  operand of more than one type, an I32 or I64 index, read through its type's variable, and what it reads of the
  runtime's records as a `Load` from the instance context or the execution state; a guard's `ClampRule` too: where
  its Spectre clamp selects, for `checkMemory`, `checkMemoryIndex`, `checkTable` and `checkArrayIndex` exactly its
  trap condition, and what it gives there (`clampedResult`; `clampWhen` for a clamp on a condition of its own), which each target's `guardsClampExactlyWhereTheirMeaningsTrap` holds its rows to), and per
  instruction in each target's `Meanings.def` (results and flags). A constexpr evaluator checks a row's composed instructions against its operation's meaning;
  an SMT-LIB printer (`machine/testing/SmtLib.hpp`, tests and tools only) is what #531's verifier reads.
  SIMD meanings are per lane (`OperationMeaningsSimd.def`); a float's (`OperationMeaningsFloat.def`) is exact on
  bits where Wasm is (abs, neg, copysign, constants, `canonicalizeNan`, the checked truncations' traps, from
  `intermediate/TruncationBounds.hpp`) and an `Apply` of a `numerics` kernel elsewhere. Each float row has a
  `NanRule`: `Exact`, or `AnyNan`, whose row states the predicate a result must meet (a NaN lane any NaN). A relaxed
  operation has a row per `numerics/RelaxedResults.hpp` choice (`ISOLINE_RELAXED_OPERATION_MEANING`,
  `ISOLINE_RELAXED_FLOAT_OPERATION_MEANING`): its deterministic operation at the text's deterministic profile, its
  production operation at each choice a target's `RelaxedChoices.hpp` names, which is what that target's row is
  checked against (the truncations' choice 1, say, x86-64's indefinite 0x80000000 for a NaN or out of range).
- **The lint** (`scripts/check-lowering-data.py`, the `lint` label) holds `scripts/lowering-data-lists.txt` to the
  rows that still name a C++ emitter, those without a meaning, (`[provider]`) the providers that emit code,
  (`[expansion]`) each target's pseudos without rows in its `ExpansionRows.def`, and (`[routine]`) each target's
  `RoutineKind` (entry trampoline, trap exit, entry adapter, typed entry, host adapter) without rows in its
  `Routines.def` (#541's E23; a table not written yet has no rows): the file names exactly what the tables compute. It also compares the file with its copy at the merge base of `HEAD` and `origin/master` (or the file
  `--base` names) and refuses a line the base has not, so the lists only shrink; #528 ended with them empty, and
  they stay so. Without git, that ref or the file at the merge base (an offline tarball, the file's first version),
  there is no base, and only the match with the tables is checked. CI's vendor-check job runs it with
  `--require-base` and a full history (`fetch-depth: 0`), so that a missing base fails there rather than passing
  unchecked.

**Adding a row.** Write its steps in the target's `StepRows.def` and name them from `Selection.def` with
`steps(Name)`; give its operation a row in `OperationMeanings.def` and each instruction it emits one in
`Meanings.def`; a new pseudo gets its contract in `PseudoContracts.def` and its expansion a row in
`ExpansionRows.def`, compiled where it is expanded (**Compiled rows**, above). `lowering-data-lists.txt` stays
empty: a row with a C++ emitter, or an operation without a meaning, fails the lint. The build refuses a row that is
not well formed; the goldens (below) refuse one that changes code it was not meant to.

## Code goldens

`tests/determinism/` holds the SHA-256 of the code each target generates for the corpus: every committed spec
binary and every benchmark guest (`benchmarks/guests/`). A golden row is an OS ABI and a configuration
(`GoldenMatrix.hpp`'s `GoldenConfig`): the CPU features code is selected for, how memory accesses are
bounds-checked (explicitly, or by the guard pages of `wasmtime-parity` or `capped`), the Spectre guard, and the
observer polls. Each row is one ctest entry and one file, `x64-<row>.sha256` or `arm64-<row>.sha256`.

- **The quick lane** (every pull request) checks the OS ABI rows of the baseline: no CPU feature, explicit bounds,
  the Spectre guard on, no polls.
- **The matrix** (`isoline_crosshost_matrix.*`, the full lane) checks the rest: on x86-64 each SIMD tier of
  `SimdTierTable`, the scalar features with GFNI, AVX2 with GFNI and AVX-VNNI, and every feature (the Zen 5
  reference machine's) under each bounds layout; on arm64 LSE, CSSC and both, and Apple silicon's LSE under each
  bounds layout; on both the Spectre guard off and the polls on.

`ctest -L goldens` runs both lanes' entries. `CrossHost.*EverySelectionRowIsInAGolden` holds every row of either
`SelectionTable` to some golden whose features it applies under, so that a row gated on a new feature cannot go
unchecked. A change meant to change code regenerates the goldens it touches with
`ISOLINE_WRITE_CROSSHOST_GOLDEN=1`; a change meant not to (#528's) leaves every one of them as it is. The corpus is every file
of `benchmarks/guests/`, so adding or rebuilding a guest is such a change too: it regenerates every golden, in a
pull request of its own.

## Compile time

Spec §10 asks a 16 MiB module to compile in under 10 s. `scripts/make-compile-time-module.py` generates the pinned
one with `wasm-tools smith` 1.263.0 (seed 1, only the features the compiled engine compiles, its SHA-256 checked),
and the release-only `Hostile.compileTimeOf16MiBModule` compiles it under the default limits: `ctest -L perf`
(the clang-release-perf test preset), whose `compile-time-module-scalar` fixture makes the module first, so the
case measures it or fails, never skips.

| Module | Functions | Code | Compile time | Arena peak | Allocation peak |
|---|---:|---:|---:|---:|---:|
| 17'092'408 bytes | 13'001 | 11'591'150 bytes | 0.99 to 1.05 s | 44'153'740 bytes | 44'153'740 bytes |

Measured on a loaded 32-core x86-64 host (clang-release, Production, Spectre guard on). A function's reservation
is now below what is allocated at once (most of it the code buffer), so the arena's peak is the allocations'.

The same bar holds with SIMD (P5b Task 27): `make-compile-time-module.py --variant simd` pins a second smith module
(seed 2, SIMD and relaxed SIMD on besides, its SHA-256 checked), which the release-only
`Hostile.compileTimeOfSimdSmithModule` compiles for every target that lowers SIMD (arm64 while x86-64's lowering
is open), its `compile-time-module-simd` fixture making it first.

| Module | Target | Functions | Code | Compile time | Arena peak |
|---|---|---:|---:|---:|---:|
| 18'123'808 bytes | arm64 | 13'000 | 10'570'980 bytes | 2.14 s | 38'132'281 bytes |

Measured on an Apple M1 Max (Apple Clang, Release, Production), where the scalar module compiles for x86-64 in 1.6 s.

**The baseline of #528** (lowering as data), against which each of its pull requests holds compile time within 2 %
and the arena's peak at most where it is. Provisional: measured with the host loaded by other sessions, so it
is re-measured on a quiet machine before stage 1 lands. Three runs on `7ce85274e`, Apple M1 Max, Apple Clang, Release. The scalar module compiles for the host (arm64).

| Module | Target | Code | Compile time (three runs) | Arena peak | Allocation peak |
|---|---|---:|---:|---:|---:|
| scalar, 17'092'408 bytes | arm64 | 12'926'286 bytes | 1'598, 1'611, 1'615 ms | 47'382'521 bytes | 46'467'152 bytes |
| SIMD, 18'123'808 bytes | x86-64 | 12'697'217 bytes | 1'744, 1'748, 1'751 ms | 53'910'303 bytes | 46'874'145 bytes |
| SIMD, 18'123'808 bytes | arm64 | 13'666'136 bytes | 1'992, 1'992, 2'018 ms | 54'293'788 bytes | 47'747'497 bytes |

A comparison interleaves runs of the build before a change and after it on the same host, since the absolute
times drift with its load.

A cancellation (`CompileCancellation`) is polled by every phase of a function's compile, each counting its units
of work on one `CancellationPoll` (an instruction, its operands and immediates, a `br_table` label, a block, an
edge, a move: whatever the phase walks) and asking every 65'536 of them: translation, the passes and the IR
verifier, selection, the machine verifier, the dominator tree, the loop nesting and the layout, liveness, the
allocator's scan and its tails (the gap moves, their sequentialization, the operands' rewrite), and the encoder
with its out-of-line paths. The phases after the passes ask the cancellation as an `intermediate::IInterruption`
(the compile's `CancellationInterruption`), as the IR's walks do, so that the `CompileCancellation.stops*AtEveryQuestion`
sweeps stop each phase at every question it asks, one run per question, over shapes that put the work in each of
its walks. A phase's sorts are counting sorts by their keys (`compiler::countingSort()`), polled like any walk, so
no sort of millions runs unpolled. `Hostile.cancelsALargeFunctionPromptly` (release only, `ctest -L perf`)
compiles a function of 600'000 blocks, one of `i32.load`s at `CompileLimits::maxFunctionInstructions` (1'999'996
loads) and one of 12.6 M live-in entries (2'048 values across the 6'146 blocks of 2'048 `if`s), and cancels
each from another thread at each eighth of its compile's time. Its work stops at the first poll that sees the
cancellation (`CompileCancellation::hasStopped()`, which tells compute that allocates nothing from the
unwinding), within 100 ms in every case; the 600'000 blocks and the live-ins also return `Cancelled` within
100 ms. The function at the cap holds 4 to 5 GB by then, which the heap and the system take back at their own pace
(unmapping 4 GiB takes 318 ms on Linux 7.2), one that the machine's load scales and the compiler does not own. Its
return is therefore bounded in two parts: the frees passed upstream after the cancellation are timed,
and the rest of the return, the compiler's own unwinding, is within 100 ms; those frees take no more than twice
what freeing the same pieces again takes, every page of each touched, measured right after the case on the same
machine, both by the thread's CPU time (user and kernel), which leaves out the waits for a CPU that a loaded
machine adds to either side. The unwinding frees nothing piece by piece that the function arena gives back whole: a small free is not
kept once the compile is cancelled, and a cancelled register allocation abandons its per-register trees of held
ranges to the arena instead of destroying them node by node (at the cap, that walk was 76 % of the unwinding,
120–220 ms; without it the compiler's share is 25–30 ms). A return within 100 ms at that size would take giving the memory back after the compile returns, which
the compile does not do: what it charged is all given back before it returns.

## arm64: registers, frames and code layout

**The register file** (`compiler/arm64/Registers.hpp`'s `GeneralRegisterTable` and `FloatRegisterTable`;
the allocation orders and the preserved sets derive from them):

<!-- arm64-registers:begin -->
- x0–x15, x19–x26: allocatable.
- x16, x17: scratch (IP0, IP1): branch relaxation, stub calls, the bounds check's end value, far frame offsets and the stack probe; never allocated.
- x18: reserved, the platform register: never read or written.
- x28: the `ExecutionState*`, pinned.
- x27: the `InstanceContext*`, pinned.
- x29: the frame pointer, always a valid frame record.
- x30: the link register.
- sp: the stack pointer, 16-byte aligned.
- v0–v31: allocatable as scalars.
- AAPCS64 preserves x19–x29, and the low 64 bits of v8–v15.
<!-- arm64-registers:end -->

**The convention rows.** `ConventionRows` holds three: `WasmInternal` between compiled functions (AAPCS64's
argument and result registers value by value, further results in the caller's area through x8, so that no
argument shifts), `Aapcs64` for the runtime stubs and the entry trampoline (16 bytes of results in x0:x1, a
larger aggregate through x8), and `Safepoint` for a poll's call out of line (every allocatable register
preserved). One `Aapcs64` row serves Linux, macOS and Windows: x18 is the platform register on all three
(Windows' TEB, Apple's reserved register, Linux's shadow call stack), so no row ever names it
(`Arm64Registers.x18IsNeverAllocatable`), and the host-call boundary passes no stack, variadic or narrow
argument, where the three ABIs differ.

**The frame rule** is `{32, 256}`, as x86-64's: per Wasm stack value at most 8 bytes of spill, 8 of outgoing
argument, 8 of result area and 8 of slack; per frame the record x29/x30 (16), x19–x26 (64), d8–d15 (64),
the context values (24) and alignment, at most 183 bytes. `requiredNativeStack()` publishes both rows in
[embedding.md](embedding.md#deterministic-mode). No frame passes 256 MiB − 16 bytes, the most Windows'
`alloc_l` describes: the rule's row bounds it (`FrameRule::largestFrameBytes`), so a larger one is refused
`FrameTooLarge`. That holds for an entry adapter's frame too, whose size follows its signature rather than
the per-value charge: its record, stack arguments, result area and two slots
(`Arm64Target::entryAdapterFrameBytes()`), which a signature of some 33 Mi parameters under raised
`DecodeLimits` passes; `emitEntryAdapter()` refuses it before it emits (`machine::checkLargestFrame()`). The
adapter reaches a result area past 16 MiB through w8's halfwords (`movz`, `movk`, `add x8, sp, w8, uxtw`),
and carries a stack argument in x17, never x16, which addresses a slot past `ldr`'s scaled reach. Every prologue has one shape, in this order: the row's entry placement (`bti c`, or
`paciasp` where the row signs), the FunctionEntry poll, the frame charge (the call depth and the stack
values, one `ldp`/`stp` pair), the native stack check, then `stp x29, x30, [sp, #-save]!`, the
callee-saved stores inside that area (an odd last one alone), and only then `mov x29, sp`, then the body's
allocation: one or two `sub sp` immediates below 16 MiB; past it, after the probe loop, the rest below x16
and `mov sp, x16`, the one instruction its `AllocateStack` record names. Slots past 16 MiB above sp are
reached through their offset in w16 (`movz`, `movk`, `add x16, sp, w16, uxtw`). x29 is set **after** the saves because Windows' unwinder
replays the codes in reverse, each against the sp the later ones left: undoing `set_fp` first moves sp back
to x29 before any save is read, wherever the body left sp (a poll's slow path keeps registers below the
frame). Every function, entry-poll slow path, adapter and the trampoline records its `FrameDescription` and
`UnwindRecord`s in that order; `Arm64Frame.everyStackMoveIsUnwound` walks every instruction of every range,
the trampoline's trap exit (`mov sp, x16`, the recorded entry stack pointer) included, and replays Windows'
unwind at each.

**Immediates** are tables (`compiler/arm64/Immediates.hpp`). Encoding a logical immediate is a binary
search in a generated table, never a second bit-twiddling encoder; `ctest logical-immediates.uptodate`
regenerates it from the ARM ARM's `DecodeBitMasks` and compares. A constant takes the cheapest synthesis
rule that applies, ties to the earlier row, so the output is deterministic and at most four instructions; a
float constant is `fmov`'s 8-bit immediate where it encodes, else synthesized and moved across. A vector
constant whose two halves are one of the generated `VectorModifiedImmediates.def`'s values is one `movi`,
`mvni` or `fmov` (P5b D11), the first form of `VectorImmediateFormTable` that writes it, so zero is
`movi v.4s, #0` and all ones `mvni v.4s, #0`; `ctest vector-modified-immediates.uptodate` regenerates the
table from the ARM ARM's `AdvSIMDExpandImm`, and `encoding-oracle.arm64-vector-immediates` has `llvm-mc` read
every row.

<!-- arm64-immediates:begin -->
- Logical immediates (`and`, `orr`, `eor`, `ands`): 5334 values of a 64-bit operand and 1302 of a 32-bit one, each at its canonical encoding in the generated `LogicalImmediates.def`.
- Vector modified immediates (`movi`, `mvni`, `fmov`): 5078 values of each 64-bit half, each at its first form in the generated `VectorModifiedImmediates.def`.
- Arithmetic immediate (`add`, `sub`, `cmp`): 12 bits, as is.
- Arithmetic immediate (`add`, `sub`, `cmp`): 12 bits, `lsl #12`, as is.
- Arithmetic immediate (`add`, `sub`, `cmp`): 12 bits, negated by the opposite operation.
- Arithmetic immediate (`add`, `sub`, `cmp`): 12 bits, `lsl #12`, negated by the opposite operation.
- Constant: one `movz`: at most one halfword is not zero.
- Constant: one `movn`: at most one halfword is not 0xFFFF.
- Constant: one `orr` from the zero register with a logical immediate.
- Constant: `movz`, then a `movk` per further halfword that is not zero.
- Constant: `movn`, then a `movk` per further halfword it did not write.
- Constant: `orr` of the nearest logical immediate, then a `movk` per halfword it gets wrong.
<!-- arm64-immediates:end -->

**No literal pool.** Every constant is synthesized in line and a `br_table`'s jump table lies right after
its dispatch (a data range, at an `adr` displacement). Code reads no data it does not branch over, so a
function's bytes are position-independent, its size is the layout's by construction, and nothing waits on a
pool's range limit.

**Relaxation and `codeLimit()`.** `b.cond`, `cbz` and `cbnz` reach ±1 MiB, `tbz` and `tbnz` ±32 KiB. The
branch layout sizes every instruction by the encoder's own expansion and relaxes a short branch whose block
is out of reach into its inverse over a `b` (±128 MiB), until a fixed point. The encoder `Require`s that it
emitted the bytes the layout sized. A function whose end would pass `codeLimit()` is refused with
`ArtifactTooLarge` before it is encoded, so every `b` and `bl` of a module reaches its target. A host adapter is
laid out the same way (`layoutStubBranches()`): its out-of-line paths lie past the moves of its arguments and
results, so a large signature's tag test, a `tbnz` to the context entry, becomes a `tbz` over a `b`, and a small
one keeps its bytes.

<!-- arm64-relaxation:begin -->
- `BCond`: relaxed to its inverted condition over a `b`.
- `CbzW`: relaxed to `CbnzW` over a `b`.
- `CbnzW`: relaxed to `CbzW` over a `b`.
- `CbzX`: relaxed to `CbnzX` over a `b`.
- `CbnzX`: relaxed to `CbzX` over a `b`.
- `Tbz`: relaxed to `Tbnz` over a `b`.
- `Tbnz`: relaxed to `Tbz` over a `b`.
- `MaximumRelaxationPasses`: 8 passes, then every relaxable branch is relaxed.
- `Arm64CodeLimit` (`codeLimit()`): 134217728 bytes, what `b` and `bl` reach.
<!-- arm64-relaxation:end -->

## arm64: bounds checks and the Spectre guard

On arm64 the Spectre clamp covers the final effective address, as on x86-64: the register a `csel` zeroes
is the one the access reads through, and nothing the guest chose is added to it afterwards
(`compiler/arm64/LoweringMemory.cpp`, P6 Task 11). The clamp is the `csel` alone: a `csdb` after it is
opt-in, `SpeculationBarrier::AfterClamp` (`CompileConfig::speculationBarrier`, `EngineConfig::
speculationBarrier`, part of the engine identity and so of the cache key). The sequences below write it as
`[; csdb]` ([ruling 2026-12-12](design/rulings/p5b/2026-12-12-arm64-clamp-without-csdb.md)).

- **memory32:** the end constant `offset + size` is synthesized, then
  `add xEnd, xEnd, wIndex, uxtw; cmp xEnd, xBound; b.hi trap; add xAddr, xBase, xEnd`, and under
  `SpectreGuard::Enabled` `csel xAddr, xAddr, xzr, ls[; csdb]`. The access is `ldur`/`stur [xAddr, #−size]`.
  A clamped pointer reaches `−size`, which no EL0 mapping holds. Every memory32 address reads the index
  through `uxtw`, never as the raw X register.
- **memory64:** `adds xSum, xIndex, xEnd` folds its carry into all ones with
  `csinv xEnd, xSum, xzr, lo`. One compare, one `b.hi` and one clamp then cover the overflow too. A separate
  `b.cs` would let a wrapped end pass the `ls` clamp whenever that branch is mispredicted.
- **guardAddress** adds its offset to the dominating check's pointer, then clamps again with
  `cmp xPointer, #0; csel …, ne[; csdb]`, so a clamped 0 stays 0. **inBoundsAddress** is `base + offset`:
  no guest index reaches it.
- **Without the guard** the sequence is the same without `csel` and `csdb`. A check of offset 0 whose one
  access is in its block leaves the address to that access: `[xBase, wIndex, uxtw]`.
- **Tables** clamp the element pointer, `data + index << 4`, with `csel …, lo[; csdb]`. **Dispatch rows**
  clamp the row's address, `rows + address × 24`, with `cmp xAddress, xCapacity; csel …, lo[; csdb]`. **br_table** clamps its index to
  the default entry (Task 9).

A memory pointer's register therefore holds the end of the access its root check covered, and each access
reads at minus that size. `Arm64Memory.guardsHoldOnEveryEdgeRow` runs every guard on every row of
`intermediate/testing/GuardEdges.hpp`, past its trap as a mispredicted branch would, and checks the pointer
each clamp leaves.

### Cranelift at the pinned Wasmtime (50.0.3, 9bbe3e2)

Cranelift was checked at the Wasmtime version `scripts/tools.lock` pins.

- **Full address before the guard:** yes.
  - `crates/cranelift/src/bounds_checks.rs:583–627`: `explicit_check_oob_condition_and_compute_addr` computes
    the address with `compute_addr` before `select_spectre_guard` (line 623).
  - `compute_addr` (lines 648–681) adds the static offset first, and its comment at lines 672–675 gives the
    reason: otherwise speculation reads "the whole first 4GiB of memory".
- **`csel` + `csdb`:** only with an option that Wasmtime leaves off.
  - `cranelift/codegen/src/isa/aarch64/lower.isle:2339–2350`: `select_spectre_guard` lowers to `csel`, and
    `maybe_csdb_after_select` adds `csdb` only when the ISA flag `use_csdb` is set.
  - `cranelift/codegen/meta/src/isa/arm64.rs:73–78`: `use_csdb` defaults to false, and nothing under
    `crates/` sets it.
- **Jump tables:** `cranelift/codegen/src/isa/aarch64/inst/emit.rs:3240–3282`, `JTSequence`, clamps the
  index to the default entry with `csel …, lo` (line 3271). It adds `csdb` (lines 3278–3282) only under
  `enable_table_access_spectre_mitigation` and `use_csdb`.
- **Under explicit checks:** no clamp at all.
  - `bounds_checks.rs:175–177`: the clamp needs `clif_memory_traps_enabled()`, which is
    `signals_based_traps` (`crates/cranelift/src/func_environ.rs:6026–6028`).
  - With `signals-based-traps=n`, the configuration Contour runs and P6's benchmark bar compares against,
    each access is only a `trapnz` branch (`OobBehavior::ExplicitTrap`, lines 203–213).

P6 kept `csel` and `csdb` on every checked access, table index and dispatch row under
`SpectreGuard::Enabled`, stricter than Cranelift. The
[ruling of 2026-12-12](design/rulings/p5b/2026-12-12-arm64-clamp-without-csdb.md) (#81) replaced that: the
default clamp is the `csel` alone, as Cranelift's `select_spectre_guard` is without `use_csdb`, and `csdb`
follows it only under `SpeculationBarrier::AfterClamp`. On Apple's cores a `csdb` is a
barrier of tens of cycles, which a checked access in a loop pays each time: on an M1 Max the P6 rows made
`shootout-matrix` 26 times and `wide-bignum-mul` 14 times slower than the `csel` alone. Against Wasmtime on
explicit bounds checks, each checked access now costs Isoline one instruction more than Cranelift emits, the
`csel`, and two under `AfterClamp`. With `SpectreGuard::Disabled`, both emit a branch only, and the barrier
policy is moot. On x86-64 the policy adds no barrier, since the clamp is a `cmov`;
it decides only how a dispatched call enters its context, below.

A call or tail call through a dispatch row enters the row's context as `EngineConfig::rowContextEntry` asks,
which `RowContextEntryTable` (`compiler/RowContextEntry.hpp`) resolves with the barrier policy, alike on arm64
(x27) and x86-64 (r14). By default (`RowContextEntry::SameInstanceKept`) the row's context is moved into the
register only where it differs (`ldr x17, [x9, #8]; cmp x17, x27; b.eq 1f; mov x27, x17`, and
`cmp r14, [r10 + 8]; je 1f; mov r14, [r10 + 8]`), so that a same-instance callee's loads from it wait on no row
load: `tailcall-threaded-interpreter` takes about half the time. A mispredicted branch runs a cross-instance callee
speculatively with its caller's context, within the caller's memories and tables. `AlwaysLoaded` loads the
register every time, one instruction, as Wasmtime's code does, and leaves no such window; under `AfterClamp` the
table does so whatever the field asks, also on x86-64, where that policy changes nothing else. The field is part
of the engine's identity
([ruling 2026-12-17](design/rulings/p5b/2026-12-17-same-instance-context-kept-by-default.md), which supersedes
the default of the [ruling 2026-12-15](design/rulings/p5b/2026-12-15-row-context-always-loaded.md)).

## arm64: guard-page mode

Guard-page mode on arm64 takes the strategies of [Guard-page mode (P7)](#guard-page-mode-p7), in arm64's
spelling (`compiler/arm64/LoweringMemory.cpp`):

- **The index clamp.** `IndexOnly` compares `bound − uxtw(index)` (`subs xzr, xBound, wIndex, uxtw`; a bound
  of 2^32 bytes included, which no W compare holds), traps on `ls`, and under the Spectre guard clamps the
  **index**: `csel wIdx, wIndex, wzr, hi[; csdb]`. The W `csel` zero-extends, and the access reads
  `[xBase, wIdx, uxtw]` (or adds its offset first): a misspeculated access reads `base + offset`, which
  the guard holds.
- **Dominated reuse.** `clampAddress` takes the dominating check's clamped index with its own offset and
  emits nothing.
- **`Elided`** emits no check: the access reads the index through `uxtw`, never as the raw X register, so
  that an upper half the guest never wrote cannot reach past the reservation.
- **Wide stores keep their check.** An arm64 store that straddles the end may tear, writing its in-bounds
  bytes before the fault, so every store wider than a byte keeps an explicit check.
- **No clamp on a contained store check (A+).** Where the layout contains every address such a store can
  form (`StrategyRule::ContainedTearingStore`), its check is `cmp xEnd, xBound; b.hi trap` with no `csel`
  and no `csdb`. The proof: the check exists so that a store past the end traps before it tears, not to
  keep an address inside the sandbox. Past a mispredicted `b.hi`, the store's address `base + uxtw(index)
  + offset` lies, for every 32-bit index, within the reservation and its guard by the layout's own row, so
  neither a speculative write nor a load forwarded from it leaves them: the safety bar the index clamp
  keeps. A load the check covers takes its pointer by the same proof ("Contained store checks" above). A
  capped layout keeps the clamp.

## arm64: landing pads and return-address signing

Each OS's arm64 code is hardened by the row `compiler/arm64/Hardening.hpp`'s `OsHardeningTable` gives its
ABI (P6 Task 12):

| ABI | Landing pads | Return-address signing |
|---|---|---|
| SystemV (Linux, FreeBSD) | `bti c` at every call target, `bti j` at every `br_table` target | `paciasp` first, `autiasp` before every `ret` |
| Windows | none | none |
| Apple (arm64) | none | none |

SystemV's row matches distribution toolchains' `-mbranch-protection=standard`. `paciasp` is an implicit
`bti c`, so a signed frame's first instruction is its landing pad too. Every one of these instructions is in
HINT space: a NOP on a core without BTI or PAC, so the rows depend on the OS alone, never on the CPU.

`verifyLandingPads` checks what every `encode` emitted, and the trampoline and each entry adapter as they are
emitted. Every indirect-branch target must start with a pad that accepts its branch. Under signing, every
frame's entry must sign, every `ret` must follow its `autiasp`, and no label may be bound at a `ret`, where a
direct branch would return unauthenticated. A function that fails is refused with
`InternalVerificationFailed` after the pass `landing-pads`, naming the offending word's code offset. The
trampoline and adapters are the same for every module, so their failure is a `Require`.

Proof that the hardening executes, under qemu (`scripts/arm64-cross.sh`, which exports
`ISOLINE_EXPECT_ARM64_HARDENING` so that the `max` lane requires `HWCAP_PACA` and enforced BTI, and the
`cortex-a53` lane their absence):

- **BTI:** `isoline_hardening_helper padless` runs a `br_table` program sealed with `PROT_BTI` with its
  `bti j` pads stripped. It dies under `-cpu max`, and runs padded.
- **PAC:** `isoline_hardening_helper mis-signed` replaces every `paciasp` by `paciaz`, which signs against
  0, not `sp`. It dies under `-cpu max` (`SIGILL` with FEAT_FPAC, else `SIGSEGV` at the poisoned `ret`), and
  runs to completion under `-cpu cortex-a53`, where every hint is a NOP.

**Sealing.** The target reports `branchTargets()` (`ArmBti` exactly where its row emits pads), the compiled
code carries it, and code memory seals such code `PROT_BTI | PROT_EXEC` on Linux arm64. A kernel without
BTI refuses the flag as unknown (`EINVAL`); the pages are then sealed read-execute, the pads stay, and
`Module::branchTargets()` reports `Unenforced`, so an embedder can tell.

**GCS.** The trampoline emits P7's `ArmGcs` row: it saves `gcspr_el0` (0 where GCS is off) into its own
frame's lowest slot, and the trap exit pops the guarded control stack back to it with `gcspopm` before it
returns (`ShadowStack.arm64TrampolineEmitsTheRow`). Generated code itself needs nothing: its `bl`, `blr`
and `ret` push and check their own records. A C++ exception under GCS needs a GCS-aware unwinder (libgcc's
from GCC 15 on): with an older `libgcc_s` the first exception thrown across a frame crashes the process
([platform.md](platform.md), GCS).

**arm64e is unsupported.** Apple's arm64e ABI signs more than return addresses. It would need signed
pointers to the runtime stubs, a signed trampoline pointer handed to the host, and `blraa` (an
authenticating indirect call) in place of every `blr`. None of this exists: Isoline targets Apple's plain
arm64 ABI, whose processes neither sign nor enforce BTI.
