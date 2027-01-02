# The interpreter

The interpreter runs code lowered once, at load, from a validated module into operations over frame
slots. This document grows with it; its sections state the design decisions an embedder or a contributor
can rely on.

## The internal form

`api::Engine::load()` lowers a validated module once (`lower()`), into code every instance in every store shares
(`LoweredModule`, `LoweredFunction`). The form is register-based and portable C++ alone:

- **Code is words.** A function's code is a vector of 64-bit `Word`s. Each operation is a header word, which says
  what the dispatch runs (`OperationId`, a label offset or a handler address: *The dispatches*), then its slot
  operands, two 32-bit slot indices to a word, the destination first, then its 64-bit immediates. Its size is
  `OperationRow::words`, fixed per operation. A branch's last immediate is its target, a word offset from the
  start of the function's code.
- **A frame is slots.** A slot is 64 bits. A frame holds the parameters, then the declared locals (`localSlots`),
  then the operand stack, each entry's home slot fixed by the values below it; a function's results are written
  from its first slot. A number takes one slot, zero-extended where it is 32 bits wide; a `v128` takes two, lane 0's
  bits first; a reference takes two, its tag word (kind, heap) and then its address (`SlotClass`, `SlotWidths`).
  Declared locals start as runs (`LocalInitRun`): zero, or the null of their hierarchy, stored as its bottom
  (`nofunc`, `noextern`, `noexn`, `none`), which names no type, so the shared code holds it as it is.
- **Lowering is one forward pass** over the body with an abstract operand stack whose entries are values in their
  slots, forwarded `local.get`s, constants not yet written, and runs of a block's or a call's values, one entry for
  all of them. A value is written to its slot only when something needs it there (a block boundary, a branch, a
  `local.set` of the local it forwards), at most once. Data rows fold and fuse: a constant right operand into an
  immediate twin (`ImmediateFold`), a comparison into the branch after it (`FusionTable`), a mul into the add of
  its product (`MultiplyAddTable`), an i32 add into the load of its sum (the `LoadAdded` twins), and a one-slot
  result straight into the local a `local.set` or `local.tee` right after it names (the `ResultWrite` column).
  A fusion is decided on the stack's values, never on its entries: one run entry may hold every operand of a fused
  pair (`Lowering.fusesAMulAddOverARunOfValues`). Dead code after a terminator is skipped to its block's `else`
  or `end`.

## Operations, and how to add one

Every operation is one row of `Operations.def`:

    ISOLINE_INTERPRETER_OPERATION(Name, "text", Form, Slots, Immediates, Family, Result)

from which `OperationId`, `OperationTable` (its layout and size), the listing's names, every dispatch's header
words and the tail-call handlers are generated. The `Family` row of `OperationFamilyTable` says which tail-call
handler file holds its handler and whether the switch dispatch runs it inline or out of line. Its body is
`operation<Id>()` (`Operations.hpp`), which picks the body of its kind (`numericOperation`, `memoryOperation`,
`fusedBranch`, ...) by the tables it is a row of, so most operations have no body of their own. How an
instruction becomes operations is a `LoweringRow` of `LoweringTable.hpp`: a Unary, Binary or BinaryImmediate row
is lowered by the table alone, a Load or Store row by the memory access table, and a Special row by code of its own
in `Lowering.cpp`. Adding an operation is therefore:

1. a row in `Operations.def`, and, for a new kind, its body in `Operations.hpp`;
2. a row in `LoweringTable.hpp` naming it, or, for a Special row, its case in `Lowering.cpp`;
3. a test that runs it. The tables check themselves: `OperationTable.oneRowPerIdInOrder`,
   `Dispatch.everyOperationHasOneHeaderWord` and `Dispatch.everyFamilyHasARow` fail on a row that is out of order
   or unplaced, `LoweringRows.everyRowIsExercised` on a lowering row no test lowers, and a `static_assert` on an
   operation larger than `MaxWordsPerBodyUnit` words, which would break the bound on lowered code.

## The dispatches

How the interpreter moves from one operation to the next is a `Dispatch`, chosen when a module is loaded, as
lowering writes each operation's header word for it. Every dispatch runs every module alike; they differ in speed
and in what a compiler must offer. Each is a row: of `isolineDispatchNameRows` (`interpreter/CMakeLists.txt`),
which names it on command lines and in test names, and of the probe rows of `cmake/IsolineOptions.cmake`, which
decide where it is compiled. `bestDispatch()` is the last compiled of the three, in this order:

| Dispatch | Header word | Compiled | Where the bodies run |
|---|---|---|---|
| `switch` | the `OperationId` | everywhere | one loop over a switch (`SwitchDispatch.cpp`; debug code: `SwitchDebugDispatch.cpp`) |
| `threaded` | the label's offset from the base label, biased by 2^63 | where the labels-as-values probe passes: GNU-compatible front ends, never MSVC's or clang-cl's | one function, a label per operation, each body ending in a computed goto (`ThreadedDispatch.cpp`; debug code: `ThreadedDebugDispatch.cpp`) |
| `tailcall` | the handler's address | where a guaranteed-tail-call probe row passes: Clang, GCC 15 and later without sanitizers | a handler per operation, each ending in a guaranteed tail call (`TailCall*.cpp`) |

**One source of bodies.** Every dispatch runs the bodies `operation<Id>()` of `Operations.hpp`, one per row of
`Operations.def`. The switch and threaded dispatches, which run every operation in one function, share each
operation's step (`placedOperation()`): its body inline, or, for a family `OperationFamilyTable` places out of
line, a call into `SwitchDispatchCold.cpp`, so that the cold families add nothing to the loops' frames. Each of
the two has its own column there: the inline atomics stay in the threaded dispatch's function and leave the switch
loop, where their cases cost every guest without one; so do the memory64 accesses (`OperationFamily::Memory64`),
which MSVC, the compiler of the builds that ship the switch loop, otherwise pays for on every guest.

**The loops' speed does not depend on where they are linked.** Clang used to merge the ends the switch's cases share
into one block that ran into the dispatch, and an x86-64 front end fetches the two fast only where they lie in one
64-byte line: at three function addresses of four (modulo 64) shootout guests took up to a third more cycles for the
same instructions, so a change of code elsewhere could slow the switch without touching it, and no instruction count
showed it. `interpreter/CMakeLists.txt` keeps the ends apart and starts the loops' functions on a line, and
`scripts/check-dispatch-layout.py` (test `interpreter-dispatch-layout`) checks Clang's optimized x86-64 objects.
The price is code: `runSwitch()` grew from 31 KB to 54 KB (Clang 22, `-O2 -fPIE`), and to 77 KB at `-O3`, where every
case ends in a dispatch of its own. One copy of a binary can still run a guest 40 % slower than the next, byte for byte
the same, probably by the physical pages it lies in: compare cycles over several fresh copies of each binary, never
over one.

**Header words are trusted.** No production loop checks that the word at `pc` names an operation: the threaded dispatch
jumps to its base label plus the word, the tail-call dispatch calls the word, and the switch, built by Clang or GCC,
indexes its jump table with it (MSVC's keeps a range check, being slower without). Every header comes from
`headerWord()`, which takes an `OperationId` and refuses a debug stop in production code, and `loweredModuleOf()`
refuses code of another engine or another dispatch, and debug code in a production interpreter (and the reverse), both
in release builds too. So a wrong word at `pc` is a defect of the interpreter, never something a guest can write.

**The threaded dispatch is position-independent.** Its header words hold offsets, never addresses, so lowered code is
alike in every process. They come from the dispatch function itself: a one-time call publishes every label's offset
from the base label and runs nothing (`threadedHeaderWords()`; debug code's function has offsets of its own,
`threadedDebugHeaderWords()`). Lowering never sees a label. The function is of external linkage, never inlined, and
never cloned (GCC's `noclone`; Clang specializes no function of external linkage), so that one copy of its labels
exists, at the offsets it published. Labels as values are spelled once, in `Threaded.hpp`, with `__extension__`, so
that `-Wpedantic` stays an error for everything else; the probe compiles `ThreadedProbe.cpp`, which includes that same
spelling, with the target policy's warnings as errors.

**The dispatch files' own compile budget.** Every operation's body is instantiated into each dispatch file, so
those files are the build's largest: each must compile within 90 s and 3 GiB under `clang-asan` and
`clang-coverage`, the slowest flavours. Measured on 2026-11-29 (Clang 22, the `-ftime-trace` total and the peak
RSS of each file compiled alone, on a machine at load 28):

| File | clang-asan | clang-coverage |
|---|---|---|
| SwitchDispatch.cpp | 9.9 s, 532 MiB | 6.5 s, 518 MiB |
| SwitchDispatchCold.cpp | 8.7 s, 524 MiB | 4.2 s, 517 MiB |
| ThreadedDispatch.cpp | 10.3 s, 566 MiB | 5.5 s, 540 MiB |
| TailCallControl.cpp | 8.4 s, 512 MiB | 4.0 s, 503 MiB |
| TailCallNumeric.cpp | 6.9 s, 485 MiB | 4.0 s, 483 MiB |
| TailCallMemory.cpp | 8.4 s, 527 MiB | 4.2 s, 523 MiB |
| TailCallSimd.cpp | 5.8 s, 469 MiB | 3.5 s, 475 MiB |
| TailCallExceptions.cpp | 6.0 s, 441 MiB | 3.6 s, 459 MiB |

The files of debug code (*Debug bodies*, below), `SwitchDebugDispatch.cpp`, `ThreadedDebugDispatch.cpp` and
`TailCallDebug.cpp`, are held to the same budget. A rough measurement on a busy machine (2026-12-23) found each below
15 s and 750 MiB in both builds, and taking no more memory than the production file of its dispatch.

An optimized GCC or Clang build without sanitizers or coverage also holds every dispatch file's frames to 4 KiB
(`-Wframe-larger-than=4096`, a policy row of `interpreter/CMakeLists.txt`), since a host's re-entry nests one per
level; the other GCC and Clang builds record their frame sizes (`-fstack-usage`). MSVC has no such option, so no
MSVC build's frames are bounded at compile time: MSVC builds take the `debug` host-stack row
(`src/isoline/CMakeLists.txt`), which `Calls.nestingStackCostIsPublished` holds them to. An MSVC Release build,
every body forced inline (`__forceinline`), measured 8'304 bytes a nesting on the switch dispatch and 2'384 on the
reference (msvc-wine's `cl.exe` 19.51, `/O2 /WX`, under Wine), within that row's 12'544 and 13'056.

## The handler and the poll

**The handler signature.** A tail-call handler is

    Exit handler(Word const* pc, Slot* fp, Context* context, std::byte* memory0, uint64_t memory0Size,
                 uint64_t stepsLeft);

six integer arguments, all in registers on SysV x86-64 and AArch64: the operation, the frame, the cold state, memory
0's base and size, and the step countdown. So a memory-0 access and its bounds check, and a poll's countdown, touch
no memory before the guest's bytes. Every colder field lives behind `context`. The switch and threaded loops keep
the same six as locals (`State`), and an operation's body takes them by reference and is inlined, so they stay in
registers there too. Handlers are not `noexcept`: a `noexcept` function's terminate scope is a cleanup, which a
guaranteed tail call may not skip.

**The poll is one load and a decrement.** `runtime::PollGate` polls: an acquire load of the interrupt word through
a pointer the `Context` holds (two dependent loads), and a decrement of `stepsLeft`, the argument. The countdown is
the store's: the executor commits it on every way out of running code (a host call, an exit, a trap) and reloads it
after, so the store's step count is the reference interpreter's at every site. Lowered code polls where the
reference does, at every `PollSiteTable` site:

- **FunctionEntry**, in the one frame-entry routine every call and the embedder's own invocation go through;
- **LoopBackEdge**, in every transfer to a loop's label: the `.loop` twin of each branch (`jump.loop`,
  `br_if.loop`, the fused comparisons' loop twins, `br_table`'s entries) and a `catch` clause whose label is a
  loop's (`LoopPoll::Yes`);
- **BulkGranule**, before each granule of a bulk operation;
- **HostReturn**, after every host call;
- **Unwind**, at every `UnwindPollItems` items of an unwind, and **Collection**, at every `CollectionPollItems`
  units of a collection's work.

The step limit, `maxCallDepth` and the static stack cost therefore bind identically in both engines, in both
execution modes; the differential harness compares the steps of every call.

## The lowering arena and the compile budget

Lowering charges every byte it allocates to the module's compile budget, through a lowering arena
(`runtime::ICountingArena`, `runtime::CountingArena`): a `std::pmr::memory_resource` that counts what it
charges, lets lowering reserve a bound before the work it covers, and refuses past the budget by throwing
`std::bad_alloc`. `lower()` catches the refusal at its boundary and refuses the module with a
`LoweringError`, which says whether the budget or the host's memory ran out. So a module over the budget is
refused at its first allocation past it, never after its peak.

**Every container of lowering and of lowered code allocates through `LoweringAllocator`**
(`interpreter/LoweringAllocator.hpp`), never through `std::pmr::polymorphic_allocator` directly. It
splits what a container allocates in two:

- **Its own storage**, allocated under the container's element type: charged to the arena, and refusable.
  A vector allocates its storage only in operations that may throw (`reserve`, `push_back`, a copy), so a
  refusal always reaches `lower()` as an exception it handles.
- **A standard library's bookkeeping**, allocated under a type the library rebinds the allocator to:
  neither charged nor refused, but taken from the process heap (`std::pmr::new_delete_resource()`).

The reason is MSVC's debug containers. With `_ITERATOR_DEBUG_LEVEL` above 0, the MSVC STL allocates a
`std::_Container_proxy` of two pointers for each container, through the container's allocator rebound to
it. It does so in the allocator-taking constructor and in the moves, which are `noexcept`. Through the
arena that broke both of the arena's promises:

- **A refusal inside a `noexcept` operation ends the process.** A budget refusal, or a host refusal the
  arena passes on, ends in `std::terminate`. A debug build an embedder ships would crash where a release
  build refuses the module.
- **The budget would differ by standard library.** libstdc++ and libc++ make no such allocation, so the
  same module would be charged 16 bytes more per container on MSVC's debug STL, and accounting tests could
  not state an exact expectation.

Routed around the arena, the bookkeeping is never refused. Every byte the arena counts on libstdc++, libc++
and the MSVC STL alike is one lowering asked for. The tests derive their expectations from the arena's own
accounting (`loweringReservation()`, `charged()`, `peak()`), never from `sizeof` of a standard type.

The split relies on a container allocating its storage as its element type, which is a vector's kind.
A node-based container (`std::unordered_map`, `std::list`) allocates its nodes and buckets under rebound
types too, which no allocator can tell from bookkeeping. So lowering uses none.

Its one map, from a forwarded local to the newest operand stack entry forwarding it, is no hash map
either. It is a `LoweringVector` indexed by local, one for the whole module (`ChainTable`), sized to its
function of the most locals and allocated once, before any body is lowered, where a refusal is caught.
Finding a local's chain is then O(1) in the worst case, whatever locals a body forwards. An open-addressing
table over a published hash could be clustered on purpose: a 1 MB body forwarding 16'383 locals hashed into
one half of the table, then setting locals hashed into that run, took 10^9 probes.
`Lowering.forwardedLocalsCostTheSameHoweverChosen` keeps it so: the clustered shape must lower as fast as
one whose locals are spread, within a factor of 3. The hash map took 27 times as long.

**A function's locals cost its lowering nothing.** Each function resets only the chains it started (one per
`local.get` or `local.tee` at most, the list reserved before its body), not the table. A table per function,
assigned for every local, cost O(declared locals) per function: a three-byte declaration of 50'000 locals,
in each of 20'000 functions of a 120 KB module, made lowering write 10^9 heads, a cost no body unit pays
for. `MemoryBounds.declaredLocalsCostNoLoweringTime` loads that module within a factor of 3 of the same
functions with one local each.

*Rejected:* charging the bookkeeping too, and tolerating it in the tests. The `noexcept` refusals would
remain. *Rejected:* building with `_ITERATOR_DEBUG_LEVEL=0`. It changes the ABI, which an embedder's debug
build does not share. *Rejected:* refusing only at reservation points, with allocations that never throw.
The temporaries and a standard library's growth pattern cannot all be reserved exactly, and a budget
checked only at checkpoints would let the peak pass it.

## The published bounds

Lowered code is linear in the body, and so is lowering's work. A function's body counts in *body units*
(`bodyUnits()`: its instructions, `br_table` labels, catch clauses, typed `select` types and local runs, each
of which took at least one byte of the body), and per unit lowering emits at most
`MaxWordsPerBodyUnit` code words, amortized over the function (a `br_table` label's record is
`BranchTableEntryWords`), plus `FunctionOverheadWords` per function; it does at most `WorkPerBodyUnit` entries of
abstract-stack work per unit (`LoweringStats::work`). Every operation fits its unit by a `static_assert`. The
slot stack takes `SlotBytesPerValue` at most per value the stack budget charges, in chunks of `FirstChunkSlots` and
up to `MaximumGrownChunkSlots` (*Calls, frames and the slot stack*). The values, generated from the constants
(`PublishedLimits.interpreterBoundsMatchDocs`):

<!-- interpreter-bounds:begin -->
- `interpreter::MaxWordsPerBodyUnit`: 4 code words per body unit
- `interpreter::MaxWordsPerDebugBodyUnit`: 6 code words per body unit of debug code
- `interpreter::FunctionOverheadWords`: 16 code words per function
- `interpreter::BranchTableEntryWords`: 2 code words per br_table label
- `interpreter::WorkPerBodyUnit`: 6 stack entries of work per body unit
- `interpreter::WorkPerDebugBodyUnit`: 9 stack entries of work per body unit of debug code
- `interpreter::FirstChunkSlots`: 256 slots
- `interpreter::MaximumGrownChunkSlots`: 65536 slots
- `interpreter::SlotBytesPerValue`: 16 bytes per stack value
- `interpreter::FrameBlockRecords`: 128 records
- `interpreter::FrameRecordBytes`: 64 bytes per active frame
- `api::LoadLimits::maxCompileBytes`: 268435456 bytes by default
<!-- interpreter-bounds:end -->

**The peak is bounded, not only the result.** `loweringPeakBound()` is the most a module's lowering charges its
arena at once: every function's reservation (`loweringReservation()`, which bounds what it keeps), the module's own
tables and its chain table, and for the function whose lowering holds the most, its temporaries (the abstract
stack and its index list at the validator's deepest operand stack, the open blocks, the local runs, the chains it
starts), each reserved to its bound before its body is lowered, plus the copies that fit its code and records to
their size. `MemoryBounds.fastLoweringIsLinear` loads every hostile shape of the lowering tests with exactly its
bound as the compile budget, so a lowering that held a byte more is refused, and checks the bound linear in the
module (at most 128 bytes per module byte). Measured under ASan (libstdc++), in bytes:

| Shape | Module | Bound | Peak |
|---|---|---|---|
| 50'000 forwarded locals, a million operands | 4.25 M | 149 M | 96 M |
| a 7 MB body of constants and drops | 7.0 M | 299 M | 149 M |
| a million `br_if`s to a label of one value; of a thousand | 4.0 M | 224 M | 160 M |
| 3'000'000 calls among 50'000 exnref locals | 6.0 M | 528 M | 336 M |
| 50'000 nested `try_table`s around a million calls | 2.3 M | 198 M | 125 M |
| 20'000 functions of 50'000 declared locals | 0.16 M | 15 M | 6 M |

**What the 256 MiB default refuses.** Valid bodies near the decoder's largest (`maxFunctionBodySize`, 7'654'321
bytes) take up to about 56 bytes of peak per body byte where every instruction is a call site whose frame holds
exnrefs, the densest shape: there each call keeps a site record, two operand nodes and its code bound, and the
copies that fit them double that for a moment. So the default budget refuses the exception-dense 6 MB body above
(`CompileLimitExceeded`, at the budget, never past it), and loads every other shape. That is the budget's purpose,
and `isImplementationLimit()` says a raised `LoadLimits::maxCompileBytes` lifts it; the default stays Contour's
helper data limit's quarter, the embedder's to raise. The test checks both: a module whose peak passes the default
is refused with it, one within it loads.

## Debug bodies

An engine with `EngineConfig::debugCode = DebugCode::Emitted` lowers every function to a *debug body* in place of its
production body: code a debugger can stop before any instruction ([embedding.md](embedding.md#debugging-a-guest) shows
its use). A function has one body then, never both, and no observed body. Production lowering knows nothing of it.

**The form.** A debug body differs from a production body in four ways:

- A `debug.stop` operation comes before every reachable instruction, `block`, `loop`, `else` and `end` included. These
  are the instructions the reference interpreter executes, in the same order. An `end` that only branches reach has
  none, as a branch lands after it (`DebugLowering.aBranchLandsAfterItsBlocksEndStop`). Dead code has none either.
- Every operand is in its home slot at every stop. No `local.get` is forwarded and no constant is pending across one.
- Nothing is merged across a stop: no folded immediate, no fused comparison and branch, no multiply-add, no load with
  an added address, no result written straight into a local (`DebugLowering.nothingIsMergedAcrossAStop`).
- Every stop is a site, whose record names the whole operand stack. So a debugger can read the stack with its types,
  and a collection can run while the guest is paused, as at a host call.

Reachable is meant as validation means it. The code after an endless loop counts as reachable, so it has stops, though
nothing ever comes there.

**The stop.** `debug.stop` is two words: the header, and an immediate with the instruction's index in its function and
its ordinal in the module. It tests two things (`isStopAskedFor()`): the debugger's attention word, which is not zero
while a step, a pause or the like is pending and sends every stop to the debugger, and one bit per instruction of the
module, set where a breakpoint is. So the cost does not grow with the number of breakpoints, and the lowered code,
which stores share, is never patched. In a store without a debugger there is neither word nor bits, and nothing stops.
A stop charges no step and polls nothing, so debug code takes the steps production code does
(`Debugger.aStopCostsNoStep`).

**The dispatches.** All three run debug code, and production code pays for none of it. The switch and the threaded
dispatch have a second loop with one more case, apart from the production one (`SwitchDebugDispatch.cpp`,
`ThreadedDebugDispatch.cpp`). Under the tail-call dispatch the stop is one more handler (`TailCallDebug.cpp`). Which
code an interpreter runs is chosen once, when it is made, and `headerWord()` refuses a `debug.stop` in production code.

**The bounds.** Lowering stays one linear pass. A debug body has at most `MaxWordsPerDebugBodyUnit` code words and
takes at most `WorkPerDebugBodyUnit` entries of work per body unit (*The published bounds*, above). Every instruction
is a site there, so it has a record per instruction beside its code. `loweringPeakBound()`, given
`DebugCode::Emitted`, is the peak, and `DebugLowering.staysWithinItsBounds` holds lowering to it. A module may
therefore exceed `LoadLimits::maxCompileBytes` in its debug form alone, and is then refused with
`CompileLimitExceeded`.

**The cost of a stop.** One nobody asked for takes 21 instructions under tail calls (Clang 22, x86-64), in a handler
that holds tail calls alone and so needs no stack frame. Counted by callgrind on 2026-12-23, with a
debugger attached whose one breakpoint is in a function that never runs, over the 19 shootout guests at one iteration (`benchmark.py instructions
--runners isoline-interpreter-debug,isoline-reference`; production code was counted apart, at one iteration too):

| | Geometric mean | Worst guest |
|---|---|---|
| debug code over production code | 6.03 | 350 (`shootout-switch`) |
| the reference interpreter over debug code | 3.28 | 1.79 (`shootout-memmove`) |

`shootout-switch` has 2'572 nested blocks, which production code lowers to nothing and which are a stop each here.
`shootout-memmove` spends its time in copies, which cost every engine the same.

One that was asked for leaves the dispatch loop, as a host call does: it gives the step countdown back to the store,
calls the debugger (`runtime::IDebugHook::onStop()`), completes a collection the client left paused, and reads the
countdown, memory 0 and the heap again. While a step is in progress every stop goes that way, also those of a callee
the step passes over, which the debugger tells by their depth. So stepping over a call costs 9.5 times what the call
costs otherwise: a loop of nine stops a turn takes 2'917 instructions a turn, and 307 with no step in progress (counted
the same way). A breakpoint after the call instead costs the 307.

`runtime/DebugHook.hpp` is the one interface between the two sides. The interpreter knows no breakpoints and no steps,
and the debugger (`src/isoline/debug/`) no slots and no lowered code.

## Calls, frames and the slot stack

**Calls never recurse on the host stack.** A call operation hands its call to the executor out of line
(`callFunction()`), which pushes a frame record of the invocation and returns the callee's registers; the
same dispatch loop then runs the callee, and a return pops the record and resumes the caller. The records are
a stack in blocks of `FrameBlockRecords` (128), so a push never copies the records below it (a growing vector would copy 64 MiB at
once, a million frames deep, with no poll). The first block outlives its invocation: the interpreter keeps it, with
the capacity of the slot-chunk list, for the next one, so a host-to-guest call allocates no records
(`MemoryBounds.hostToGuestCallsReuseTheFrameRecords`); an invocation nested in another, a host function's
re-entry, allocates its own. A million Wasm frames are a million records, on any host stack:
`Calls.deepRecursionDoesNotRecurseOnTheHostStack` runs a million frames deep, alone, under the memory caps and,
on Linux, a 1 MiB main-thread stack (`tests/stack/StackLimit.cmake`).

**Only a host function that invokes the guest again nests on the host stack**, one invocation per level, which
`StoreLimits::maxNestedInvocations` bounds. What one nesting takes is measured per engine and build flavour
(the hidden case `Calls.measureNestingStack`, the distance between the host frames of consecutive nestings) and
published as `runtime::nestedInvocationBytes()`, generated from the flavour's row in `src/isoline/CMakeLists.txt`:
the most measured, rounded up by half again. `Calls.nestingStackCostIsPublished` checks every build against its
row, and `Dispatch.nestedInvocationsFitASmallThread` runs every level on a small thread
(`runtime/testing/SmallStackThread.hpp`) of the flavour's row. Measured, in bytes per nesting (the interpreter's
under Switch and TailCall; the release row's under Switch, Threaded and TailCall, since the call path's steps
are inlined into the call):

| Flavour | Builds measured | Reference | Interpreter | Published (reference, interpreter) | Small thread |
|---|---|---|---|---|---|
| release | clang-release; gcc-release (GCC 14, CI); gcc-release (GCC 16); GCC 14 arm64 (scripts/arm64-podman.sh, qemu); clang-aarch64-cross-release (qemu) | 1'472; 2'192; 2'896; 2'768; 1'504 | 2'464, 2'464, 2'384; 3'104, 3'088; 2'832, 2'640; 3'024 (Switch only); 2'288, 2'320 | 4'352, 4'864 | 512 KiB |
| release-s390x | gcc-s390x (qemu) | 3'232 | 4'056 | 4'864, 6'144 | 2 MiB |
| debug | gcc-debug; clangcl-cross-debug (wine); clang-aarch64-cross (qemu); msvc-debug, real cl.exe (wine) | 3'712; 5'344; 4'784; 8'592 | 3'440, 3'536; 4'992, 5'168; 4'656, 4'752; 8'544 (Switch only) | 13'056, 13'056 | 3 MiB |
| address | clang-asan | 8'096 | 7'264, 7'584 | 12'288, 11'520 | 3 MiB |
| address-arm64 | clang-asan on ubuntu-24.04-arm | 10'240 | 8'544, 15'840 | 15'360, 23'808 | 5 MiB |
| thread | clang-tsan | 7'040 | 6'832, 6'608 | 10'752, 10'496 | 3 MiB |
| coverage | clang-coverage | 4'816 | 4'848, 4'928 | 7'424, 7'424 | 2 MiB |

A multi-config generator's build and MSVC's take the debug row: their frames no option bounds. A target may
have a row of its own, `<flavour>-<target>`: s390x's ABI gives every frame a 160-byte register save area, so its
release build takes `release-s390x`; ASan grows arm64's frames past x86-64's, so its address build takes
`address-arm64`. The rows are this
machine's toolchains' (Fedora's Clang 22 and GCC 16, clang-cl over the MSVC 2022 headers); before the
interpreter merges, each row is raised to the most CI's GCC 14, Apple Clang and MSVC jobs measure, which
`Calls.nestingStackCostIsPublished` prints with the published figure on every run.

**Every frame enters through one routine, in the reference interpreter's order.** The call operation names
its callee by data (`CallTable`): a function of the caller's own module by code index, with no look-up
through the store; an imported one by function index; a table element; or a function reference. A table
element or a reference is checked first, before anything else: `UndefinedElement` and
`UninitializedElement` naming the element, `IndirectCallTypeMismatch`, `NullFunctionReference`, with no
FunctionEntry poll for the callee. Then the FunctionEntry poll; then, for a Wasm callee, the depth check
against `maxCallDepth`, one count over every invocation in progress, host-nested ones included; then the
frame's static charge (`Store::chargeFrame()`); and only then are its slots placed. So when the steps and the
depth, or the steps and the stack budget, run out at the same entry, both engines trap with
`StepLimitExceeded` (`Calls.tiesFollowTheEntryOrder`). A tail call ends its caller's frame, its charge given
back, before the callee's entry polls and charges, so `return_call` recursion runs in one frame's budget.
Every frame's charge is given back however it ends, a trap included.

**A host callee runs through `runtime::callHostFunction()`**, the one host-frame routine of every engine:
charge `hostFrameCost`, escape every argument (`Store::markEscaped()`), call under a `HostCallScope` with a
`HostContext`, check the outcome, give the charge back, poll at HostReturn. The executor commits its step
countdown before and reloads it after, since the host frame charges, polls and may invoke the guest through
the store. The embedder's own invocation of a host function polls at FunctionEntry and runs it the same way,
with no caller instance.

**The slot stack is per invocation and chunked.** A callee's frame begins at its arguments, in the caller's
frame, where the whole frame fits in the caller's chunk; otherwise it starts the next chunk, and its arguments,
and nothing else, are copied there. A tail callee left alone in its chunk (no other frame of the invocation is
in it) takes that chunk instead, replacing it where it is too small, so a chain of ever larger tail-called frames
holds one chunk, not one per frame (`Calls.tailChainKeepsOneChunk`); but where its frame fits at its caller's
arguments, in the chunk below, it goes back there, as if called from there. An invocation's first chunk holds at
least `FirstChunkSlots` (256) slots, and every later one at least twice the one before it, up to
`MaximumGrownChunkSlots` (65'536), and at least its first frame's slots. A chunk no active frame is in is kept for
the frames entered later, unless it holds more than twice what the frame that starts it needs, or less: then it is
replaced, every chunk after it freed first. All are freed when the invocation ends, but for a first chunk of
`FirstChunkSlots`, which the interpreter keeps for its next invocation, as it keeps the first block of frame
records: a host's every call into the guest would otherwise allocate and free one.

**What an invocation holds** counts against no budget once its frame returned, since the frame's charge was given
back, and other guest code of the store may spend it: a guest a host function invokes, or another fiber's. So an
invocation frees what no active frame is in before it goes away from its code, at a host call, at
`memory.atomic.wait`, and at a debug stop or a trap told to a debugger, whose client may call the guest there: the
chunks past its newest frame's but for a next one of at most `SpareChunkSlots` (512), the blocks of records past its
newest, and the host-call buffers beyond the call's own values (`Calls.aHostCallHoldsNoReturnedFrames`,
`Calls.aWaitHoldsNoReturnedFrames`, `Debugger.aPausedInvocationHoldsNoReturnedFrames`,
`MemoryBounds.aWideHostCallsValuesAreGivenBack`). A host function that the invocation's own function tail-calls
finds no frame: a large first chunk is replaced by one of the size its results need
(`Calls.aHostTailCallHoldsNoFrame`); and a trap that left no frame frees it
(`Debugger.aTrapWithoutAFrameHoldsNoSlots`). With A the slots of the invocation's frames active at once
(each frame's whole `frameSlots`, though a caller's frame and its callee's overlap at the arguments):

    chunk slots ≤ 2 × A + max(min(4 × A, 2 × MaximumGrownChunkSlots), 2 × A)
                  + 2 × FirstChunkSlots + SpareChunkSlots

Each chunk but the last is one the next chunk's first frame did not fit in, so it holds fewer slots than its own
frames and that frame together: all of them hold fewer than 2 × A. That is why a tail callee goes back to its
caller's chunk: staying where the frame it replaces was, a small callee of a big function would hold a chunk per
level for next to no charge (`Calls.tailCalleesHoldNoBigFrames`). The last chunk holds at most twice what its first
frame needs: twice the frame, or twice a chunk grown to twice the one before. While a tail callee's chunk is
replaced, the chunk it replaces is held too, until the arguments are copied. An invocation of one small frame
costs `FirstChunkSlots` (2 KiB), not a grown chunk (`Calls.nestedInvocationsHoldSmallChunks`, 100 levels), and one
block of records.

While an invocation runs its own code it may keep more than its active frames' memory, but no more than the bound
allowed when it entered the last of its chunks: every other invocation of the store stood still since, and the
frames active then were charged together. So the bound holds for the whole store, whichever of its invocations
runs. `interpreter::heapBytesBound()` states it in bytes, from the store's limits and the number of invocations
that may be in progress at once, n, with C = `maxStackValues` and *results* the most results of a function invoked
from outside the guest:

    slots = 12 × C + min(16 × C, 2 × MaximumGrownChunkSlots × n) + 6 × results × n
            + (2 × FirstChunkSlots + SpareChunkSlots) × (n + 1) + MaximumGrownChunkSlots
    bytes = 8 × slots + FrameRecordBytes × (min(maxCallDepth, C) + FrameBlockRecords × (n + 1))
            + the lists of chunks and blocks, and the host-call buffers' spare room

saturated at the largest `uint64_t`, as the limits are an embedder's (`Interpreter.heapBytesBoundSaturates`).

`isoline serve` counts a request's calls by it ([cli.md](cli.md#the-memory-of-a-request)), with its own
`maxStackValues` and *results* 1, the most a component's core function has.

So a value of the budget costs 96 bytes of slots at most, and an active frame 64 bytes of record; each invocation
costs a grown chunk, 1 MiB, at most. The 12 slots per value are these. A callee's arguments begin, in its caller's
frame, above only what the caller is charged for, two slots per value: so all that lies in the chunks below the
frames that did not fit there is 2 × C. A frame that did not fit has two slots per value it is charged, or per
result its caller is charged; each frame of the store is counted so once as itself and once as such a caller, so
those are 4 × C. An invocation's last chunk holds at most twice its first frame, 4 × C in all; or it was grown, to
at most four times the chunk before it. And a tail callee's chunk is held beside the one it replaces, 2 × C, or a
grown chunk. Only the results of the invocation's own function are charged to nobody.

`MemoryBounds.invocationsHoldNoMoreThanPublished` holds the whole heap to it for the shapes that take the most: many
small frames, few big ones, tail calls, results no frame pushes, nested invocations.

Trimming costs a guest that alternates, in one frame, between a callee whose frame starts a chunk and a host call:
a chunk of more than `SpareChunkSlots` is allocated anew each time. One that calls the host from the frames it keeps allocates nothing.

The reference interpreter's stacks are vectors, which keep the capacity of the most they held. At the same places
(a host call, a wait) each gives back what it keeps beyond twice its elements (`runtime::dropSpareCapacity()`),
and `reference::heapBytesBound()` is its bound: three times what the budget charges, since a vector doubles and
holds its old storage while it moves to the new.

The stack budget is charged in values, the same in every engine (`StoreLimits::maxStackValues`); a value takes one
slot as a number and two as a vector or a reference (`SlotBytesPerValue`, 16 bytes). A frame's slots are its
highest operand stack, and at least its locals' and its results' slots: a frame holds its results whether or not
its body pushes them, which a body ending in a `return_call` or in dead code does not, though a host function it
tail-calls writes them there. The charge (`ValidatedModule::frameCost()`) counts only what the body pushes, so
such a frame's result slots are beyond it; but every frame's results are counted in its caller's charge, where a
call pushes them (a tail call passes the caller's own on), all but the invocation's own function's. So A is at
most twice the active frames' charge for their operands and locals, plus twice it again for the results, plus the
invocation's own function's result slots (at most `2 × DecodeLimits::maxResults`): `A ≤ 4 × charge + 2'000`
slots, and `A ≤ 2 × charge + 1'000` where every value is a number. The chunks hold at most the bound above of
that A, per invocation in progress (`Calls.newChunkCopiesOnlyTheArguments`, `Calls.framesHoldTheirResults`).
The reference interpreter takes `reference::ValueBytes` (one `runtime::Value`) per value, on vectors that grow
as needed: it writes no fixed frame, so it has no such overflow to guard against, and its own results take the
same uncharged room. Running out of host memory for a chunk or a block of
frame records terminates, as running out of it does anywhere in `runtime::invokeChecked()`.

## Linear memory and the cached memory 0

**Memory 0 lives in the registers.** Its base and size are two of the handler arguments (`State::memory0`,
`State::memory0Size`), so a load or store of memory 0 reads no memory before it reaches the bytes. Each scalar
row of `binary::MemoryAccessTable` lowers to two operations of its own, one for a memory of i32 addresses and a
`.memory64` twin for i64 addresses; an access to any other memory is `load.indexed` or `store.indexed`, which
names the memory and the memory 0 operation whose body it runs over that memory's bytes, read from the store
each time. `memory.size` and `memory.grow` go through the store too. The vector accesses are rows of the same
table and lower alike: `v128.load` and its extending, splatting, zeroing and lane forms, `v128.store` and its
lane forms, each with its `.memory64` twin, reach another memory through `load.indexed` and `store.indexed` too,
whose word then also names the lane. A lane load replaces one lane of the vector above its address: lowering
moves that vector to its home slots, right above the address, where the access reads it before the result
replaces both.

**Bounds checks are explicit and never overflow.** For i32 addresses the address and the offset are below
2^32, so `address + offset + width ≤ size` is exact in 64 bits. For memory64 the sum is checked for its carry
and the width compared against what is left. Custom page sizes need nothing of their own: the check is in
bytes. Every access traps exactly where the reference interpreter does, with the same `Trap`
(`Memory.boundsMatchReferenceAtTheEdges`: every row, scalar and vector, at both edges of both address types in
memory 0 and memory 1, the sums that reach or pass 2^32 and 2^64, pages of one byte, memories of no pages and of
15, 16 and 17 bytes for the 16-byte accesses). A vector access is checked by the same `accessFits()` at its own
width, 16 bytes for `v128.load` and `v128.store`, the lane's for a lane, splat or zero access, 8 for an extending
load; no vector access has a check or a mask of its own.

**Spectre.** On the checked path the effective address is masked by a data-dependent select: all ones where
the access fits, zero where it does not, so code running ahead of a mispredicted check reads memory's first
bytes and nothing past them. The mask is `runtime::rangeMask()` of the access's bytes, derived from the same
bound as the check but not from its outcome, which the compiler would know on the predicted path and fold
away: the sign of the bytes left after the access, or'ed with the sign of the bytes left after its offset and
with the sign of the offset itself. An offset of 2^63 or more never fits (memories are allocated, so their sizes
stay below 2^63) and its bytes left would otherwise wrap to a positive count, a speculative read below the base
the guest chooses; a memory smaller than the access leaves its bytes left after the access negative for every
offset below 2^63 (`accessMask()`, `Memory.accessMaskAtTheEdges`, whose rows include the 16-byte width at
memories of 0, 15, 16 and 17 bytes and offsets near 2^32 and 2^64). A memory of i32 addresses takes the first
sign alone: its effective offsets stay below 2^33, so the others are never set, and one subtraction and its sign
spread replace the three (`maskedOffset()`, `Memory.i32AccessMaskIsTheGeneralOnes`). Where the compiler has
an optimization barrier (GCC and Clang), that subtraction is the check too: the access traps where the bytes left
are negative, and the mask spreads their sign after an empty assembly statement has taken them in a register
(`bytesLeftAfter()`, `maskOfSign()`, `barrierValue()`), so the compiler cannot fold it into the branch it
follows. `runtime::maskOfSign()` spreads every mask of this section, and passes the finished mask through the
barrier as well: a mask the compiler knows to be 0 or all ones it may turn into a select on the sign, and that into
a branch, as Clang 20 did in the threaded dispatch (#388); `scripts/check-spectre-select.py` checks that it survives and feeds the access, in every dispatch (what it
proves, and where, is under *The check proves the mask feeds the access*). What remains is the
masked access itself, which reads the access's width of bytes at the memory's base: for a memory smaller than
the access, code ahead of the check reads past its end: `runtime::MaxAccessWidth` bytes past a memory of none,
whatever its pages. They are the memory's own: a memory of `size` bytes keeps `MaxAccessWidth − min(size,
MaxAccessWidth)` bytes past its end, readable or guarded, at every size it grows to (`requiredTailBytesOf()`,
`ILinearMemory::tailBytes()`). `HeapMemoryAllocator` keeps `MaxAccessWidth` zeroed bytes past every memory's end,
and the store refuses, with `Refusal::Guard`, an embedder's memory that keeps fewer than its size needs
(`MemoryRequest::requiredTailBytes`); a grow asks for its new size's tail (`GrowRequest::requiredTailBytes`), and a
memory that cannot keep it refuses with `Refusal::Guard`, so `memory.grow` returns -1. The check itself still
traps. An i32 address is read as 32 bits whatever its slot holds, so the one comparison of the i32 check is exact
even for a slot left with high bits set (`Memory.i32AddressIgnoresTheSlotsHighBits`); so is `memory.grow`'s
delta (`Bulk.memoryGrowReadsAnI32DeltaAs32Bits`).

**The cache is invalidated by `Store::memoryGeneration()`.** Its contract, which P5's compiled code relies on
too: it starts at 0 and increases by one with every `Store::growMemory()` that adds at least one page, to any
memory of the store, whoever asked and whether or not the storage moved; refused grows, grows by zero, and
adding or dropping memories leave it unchanged. While it is unchanged, every memory's `bytes()` are the data
and size last read. The executor records the generation whenever it reads memory 0, and compares it after
each point where code it does not see may have grown a memory: after a host function returns, after a Wasm
callee returns to the same instance, and after `memory.grow` of any index (two imports may be one memory). It
reads memory 0 again only when the generation moved (`Interpreter::memoryRefreshes()` counts those,
`Memory.generationSkipsUnchangedRefresh`). A call into another instance, a tail call into one, and a return
from one read the frame's memory 0 afresh, whatever the generation: the registers held the other instance's
(`Memory.crossInstanceCallSwitchesMemory0`). `Memory.cacheRefreshedAfterEveryGrowPath` grows memory 0 in the
function, in a callee, in a host function and in a host function's re-entry, on the heap and on an embedder's
memory that moves on every grow.

## Tables, references and the bulk operations

**One body per bulk operation, shared with the reference.** `memory.fill`, `memory.copy`, `table.fill` and
`table.copy` run through `runtime::fillItems()` and `runtime::copyItems()`, and `memory.init` and `table.init`
through `runtime::copySegment()` (`runtime/Segment.hpp`), the same functions the reference interpreter runs. Each
checks its ranges before it writes anything, without overflowing (`runtime::fits()`, so a memory64 range whose end
`destination + count` passes 2^64 is out of bounds), so a trapping operation writes nothing
(`Bulk.boundsCheckedBeforeAnyWrite`). Then it runs in granules of 65'536 bytes or 4'096 references
(`runtime::GranuleItems`), polling at `BulkGranule` before each, through the executor's `PollGate` and its
countdown, never through the store directly. A copy visits its granules backwards whenever its destination is
above its source (`runtime::copyOrder()`), within one memory or table or across two, and copies within each
granule in the same direction, so an overlapping copy is a `memmove` and an interrupted one leaves the reference's
partial writes. `Bulk.granulesMatchReference` checks a 64 MiB `memory.fill` and a 64 MiB overlapping
`memory.copy` with the destination above: 1'024 granule polls on both engines, and interrupted at the first, the
513th and the last poll, the written prefix (the fill's first granules, the copy's last) against a model of its
own and against the reference byte for byte. `Tables.opsMatchReference` does the same for `table.init` and a
`table.copy` one up over three granules, and `Bulk.stepLimitStopsAtTheSameGranule` for a step budget spent
mid-fill on an unobserved store.

**Spectre and the bulk loops: the ranges are masked.** After the explicit checks, `fillItems()`, `copyItems()`
and `copySegment()` mask their offsets and counts once per operation with the mask `runtime::checkedRanges()`
gives with the check, so that code running ahead of a mispredicted check sees empty ranges at the start of the
memory or table. Without it a guest could train the check in bounds, then copy one byte from an out-of-bounds
source: the speculative copy moves a host byte into guest memory, store-to-load forwarding hands it to the
guest's next load, and a load dependent on that leaks it. A wide range (memory64, another memory, a table, a
segment) takes the sign of the items left after the range, of those left after its first item, and of the offset
and the count themselves; sizes stay below 2^63, so for an offset and a count below 2^63 the differences cannot
wrap past the sign. Where the compiler has an optimization barrier, those four are or'ed into one value whose sign
is the check, and the mask spreads it after `barrierValue()`, as the narrow ranges below do; without one (MSVC),
`runtime::fits()` checks and `runtime::rangeMask()` masks (`Segment.rangeMaskAtTheEdges` holds both forms to the
same decision at the 64-bit edges). Every bounds check derives its mask from it:
`accessMask()` is the mask of an access's bytes, `elementMask()` of one element (`Segment.rangeMaskAtTheEdges`,
every pair of 8-bit offsets and counts against a model, and the 64-bit edges). The memory-0 twins
(`memory.fill.memory0`, `memory.copy.memory0`) take narrow ranges, offsets and counts below 2^32, whose items left
decide alone (`RangeWidth::Narrow`): where the compiler has an optimization barrier, those items left are the
check, and the mask spreads their sign after `barrierValue()`, as an i32 access does, so the compiler cannot fold
it into the branch it follows (`Segment.narrowRangesCheckAndPollAsTheWideOnes`). The bodies are the ones the
reference interpreter and P5's compiled stubs run too, so the mask protects every engine.
`scripts/check-spectre-select.py` checks every bulk row beside the loads and stores, under every dispatch.

**The check proves the mask feeds the access.** The script does not stop at finding a select: from each row's
code, along every path to the next dispatch, it follows the registers a sign select writes (x86-64's `cmovs`,
`cmovns` and their signed kin, AArch64's `csel` on `lt`, `ge`, `mi` or `pl`, or the sign spread itself, `sar $0x3f`,
the accumulator's `cqo`/`cdq` into the d register as GCC 16's tail-call dispatch spreads it (a one-operand
`div`, `idiv`, `mul` or `imul` after it overwrites that register), or `asr #63`,
folded into a `bic` as Clang does on AArch64) through the arithmetic, the 32-bit moves and the stack
spills that compute from them. A select on the trap's path, one on equality or a carry (the choice between two
memories, `std::min()`), or one whose value no access reads proves nothing. A callee proves it from the arguments
the caller tainted: GCC 14 calls `storeLittleEndian()` out of line with the masked address, and GCC's switch hands
`runOutOfLine<Id>()` to the `runStep()` it jumps to; a callee outside a section of its own (an ordinary function,
`storeReference()`) is read by its symbol, in its section's whole disassembly. A bulk call is the access itself,
proven only where every address it is handed and its count are masked: `memset`, `memmove` and `memcpy`, and the
runtime's entries to its bulk kernels, `unsharedFill()`, `sharedFill()` and `sharedCopy()`, which reach the host
tier's assembly kernel through a table of function pointers no trace follows. How a path goes on, in an object
whose branches await their relocations:

- **A branch by relocation against a function symbol is a tail call**, conditional or not (`jmp callThrough`,
  `jmp memmove`, `jne` to a function): the callee is traced with the registers it is handed, and a conditional one's
  fall-through goes on unclobbered.
- **A branch by relocation against a section symbol or a `*.cold` part stays in the function.** GCC's hot/cold split
  leaves such jumps between `.text` and `.text.unlikely` (`.text.unlikely+0x394`, `.text+0x3b21`, the assembler naming
  a local target by its section): the script follows each into that section of the same object, with every register's
  taint and the base's. So are a direct branch past the disassembled function into its own section, and a call
  relocated against a section where the function there is isoline's own (a `.part` or `.isra` clone). GCC 16's
  `callFunction.cold`, which the indirect calls reach, is traced so; `threadedDispatch.cold` is the contract check of
  the loop's entry, which no row's path passes.
- **A branch or call whose code is not found in the objects is a finding**: nothing past it is proven.

What a row must show:

- **A masked access.** Such a register forms the address of a load or a store, or every address and the count of
  a `memset`, `memmove` or `memcpy` call: a call whose count is unmasked writes or reads past the masked range.
  A call a select reaches in part, on any path, is a finding: a masked byte copied on one path proves nothing of a
  `memmove` on another (`copySegment()` with its count's mask dropped passed so until the count was required).
- **Every access through the memory's base masked, where the base is an argument.** A second taint follows the
  guest memory's base: memory 0's register in a tail-call handler (its fourth argument), and the base argument of
  every `accessMemory<Id>()` instantiation, the access of every memory other than memory 0, which `load.indexed` and
  `store.indexed` reach through a table of function pointers no trace follows, so the script checks each
  instantiation in the objects directly (104 under Clang). Every access, and every bulk call, whose address the base
  forms must also be formed by a select's value, on every path: one masked access does not excuse a second.

The rows: every memory-0 load and store (and its `.memory64` and added twins), every bulk row, `table.get`,
`table.set`, `call_indirect` and `return_call_indirect` (the element their resolution reads), under each dispatch,
and every `accessMemory<Id>()`. **What it does not prove:** in the switch and threaded loops the base is a local of
the loop, in a register no table names, so there only the first rule holds: a masked access on some path, not every
access. Nor does it trace a loop's bound: `table.fill` writes element by element, so its count's mask is beyond
it. Red runs, each against Clang's release build: an empty barrier statement leaves 175 findings over
the three dispatches (every i32 access and both twins); the twins' mask dropped alone leaves the six twin rows,
which a check of the select's presence passed, by the `std::min()` select of the granule size; the bulk counts'
masks and the element mask dropped leave 78 findings on 33 rows (every bulk row but `table.fill`, `table.get`,
`table.set` and both indirect calls, under all three); and one more load through the base, unmasked, in `accessMemory()` leaves
208: its 104 instantiations and the 104 memory rows of the tail-call handlers, the loops none. Against Clang 20.1.8's
release build, the finished mask left out of the barrier leaves 53 findings, all in the threaded dispatch.

**Table indices are masked like addresses.** `table.get`, `table.set` and `call_indirect` read their element at
the index `elementChecked()` returns: where the compiler has an optimization barrier, the elements left after the
element or'ed with the index, whose sign is the check and, spread after `barrierValue()`, the mask; elsewhere the
explicit `index >= size` check, then the index anded with `elementMask()`, which is `runtime::rangeMask()` of a
one-element range, the same select derived from the same bound. An index of
2^63 or more, or any index into a table of no elements, masks to zero (`Tables.elementMaskAtTheEdges`, around
0, size − 1, size, 2^32 − 1, 2^63 and 2^64 − 1). What remains: a masked index reads the table's first element,
and for a table of no elements code ahead of the check may read one element at its base. Optimized for x86-64,
the mask is a `cmovs` on that sign before the element's address is formed, in the `table.get` and `table.set`
handlers and in `call_indirect`'s resolution, which the Spectre check proves.

**i32 operands of memories and tables are read as 32 bits.** An index, address, size, count or delta of a
memory or table of i32 addresses is read as the low 32 bits of its slot (`narrowToAddressType()`), whatever
the high bits hold, and `table.grow`'s and `table.size`'s results, like `memory.grow`'s, are written as 32
bits, `-1` included (`Tables.table32OperandsIgnoreTheSlotsHighBits`, `Bulk.memory32OperandsIgnoreTheSlotsHighBits`,
which run code written by hand with high bits planted in those slots).

**A null is its hierarchy's bottom.** Every engine stores a null as `nofunc`, `noextern`, `noexn` or `none` with
type index 0 (`runtime::bottomOf()`): a null's static type is erased at run time. A concrete type's bottom is its
composite kind's, `nofunc` for a function type and `none` for a struct or an array type, so every site that makes
a null passes the composite kind its type index names: the module's type section (`SectionKinds`), or the store's
interned types for a host's value (`StoreKinds`). So `ref.null` of any heap, a concrete one included, lowers with
the bottom as its immediate, which names no `TypeId` and needs no instance to map it
(`nullSlots()`), as a reference local's initialization does (`Tables.nullsAreTheirBottom`, with a duplicate
type so that the `TypeId` is not the type index; `NullNormalization.everyEngineStoresTheBottom` over every
source and path). `ref.func` reads the instance's function address. `ref.is_null` and `ref.as_non_null` test the
reference's tag word. `data.drop` and `elem.drop` change the instance, which only the store hands out
mutable (`dropDataSegment()`, `dropElementSegment()`, out of line).

## Shared memories and atomics

**Chosen per memory, at lowering.** A memory that is not shared keeps every row above: its accesses lower to
their own operations, an `i32.add` before a load fuses, and memory 0 lives in the registers. A shared memory's
plain accesses, scalar and vector, lower to `load.shared` and `store.shared` instead (D5), which name the memory
and the memory 0 operation whose access they run, through the relaxed primitives of `runtime/AtomicAccess.hpp`,
never through a span; nothing fuses with them, and the bulk operations take their generic rows, which reach the
shared copy and fill kernels (`InterpreterThreads.unsharedKeepsPlainAccess`). An unshared module therefore pays
nothing for the proposal.

**A shared memory's length is read at every access** (D4): its base never moves, and its length is a relaxed load
of `SharedLinearMemory::length()` at each access (`bytesNowOf()`), so that a grow by another agent, published by
an atomic, is seen by the next access of the same invocation, as no cache in the registers would let it be
(`InterpreterThreads.boundFreshAfterAtomic`, which fails when the bound is kept per invocation). `memory.size` of
a shared memory is a sequentially consistent load, as the reference's.

**The common atomic accesses run inline,** a family of their own (`InlineAtomics`): one operation per
`binary::AtomicOperation`, width and sharing, 72 in all, generated with `InlineAtomicTable` from the nine rows of
`InlineAtomics.def`. Lowering picks one for every access of i32 addresses to an unshared memory 0, whose bytes the
registers hold (`atomic.load8` … `atomic.rmw64.cmpxchg`, a plain read and write, as no other agent reaches them),
and to a shared memory, whichever its index (`shared.load8` … `shared.rmw64.cmpxchg`, which name the memory and
run one sequentially consistent primitive). Each runs under the switch and threaded dispatches inline, and in
`TailCallAtomics.cpp` under the tail-call one, with its checks and its Spectre mask, and with no call: its
access is the very kernel the out-of-line path runs (`runtime/AtomicKernels.hpp`), instantiated for its own
operation and width. `InterpreterThreads.inlineAtomicLowering` checks which accesses lower to which, and
`InterpreterThreads.inlineAtomicOnSharedMemoryOne` that a shared memory other than memory 0 is the one reached.

**Only memory64 and unshared memories other than memory 0 run `atomic.access` out of line,** in the switch
dispatch and in `TailCallAtomics.cpp` for the tail-call one: it runs a row of `binary::AtomicAccessTable` (loads,
stores, read-modify-writes and compare-exchanges, the row an immediate), and `memory.atomic.wait`,
`memory.atomic.notify` and `atomic.fence` the rest of the threads instructions, each by the very `runtime`
functions the reference calls (`runtime/AtomicExecution.hpp`). Inline or not, each checks its address in
`runtime::AtomicTrapOrderTable`'s order, alignment first, so an access both unaligned and out of bounds traps
alike on every engine (`AtomicTrapOrder.unalignedAndOutOfBounds` runs on the reference and on each dispatch).
`InterpreterThreads.everyRowMatchesReference` runs every one of these rows, and every plain access of a shared
memory, over memories of either address type, shared and not, in bounds, unaligned and past the end, observed
and not: the same results, traps, steps, bytes and polls as the reference, under every dispatch.
`InterpreterThreads.rmwOnBigEndian` checks the read-modify-writes against the kernels rather than another engine,
their bytes read back as little-endian one at a time, which is what the s390x lane is for.

**Observed bodies (D10).** Every threads instruction but a wait polls `PollSite::Atomic`, and only where the
store has a poll observer (`PollEmission::ObserverOnly`). Rather than test for an observer at every such
instruction, lowering gives each function with one a second body, `LoweredFunction::observedBody`, with an
`atomic.poll` before each of them; a function without one has its own body alone. `LoweredModule` holds two
tables of bodies, `bodies(BodySet::Production)` and `bodies(BodySet::Observed)`, which share every function that
has no observed body (`InterpreterThreads.observedBodyOnlyForAtomicFunctions`). A frame carries the table its
store's observer picked, fixed when the store was constructed, so an internal call is one load from it,
`frame.bodies[index]` (two instructions on x86-64, where the index arithmetic into the module's functions took
three), read where the call enters the callee's frame, after the `FunctionEntry` poll, so that no field of the
record is live, nor spilled, across the call's other steps. An invocation selects the set once, at its entry,
and a resolved callee (the entry, an import, `call_indirect`, a reference) is one scaled load into the module's
table of the set's first bodies. The entry, `call_indirect` and a call from an observed body all reach the body of
the same set (`InterpreterThreads.observerPicksObservedBody`). Observed, the interpreter polls where the reference
does, in the same order, and an interrupt at any `Atomic` poll stops both at the same instruction
(`InterpreterThreads.atomicPollParity`). The observed bodies count towards the code bounds
(`codeBoundWords()`), and lowering reserves them with the module's own.

**Waiting is the runtime's, not the interpreter's.** `memory.atomic.wait` takes its `AtomicWait` poll and hands
the rest to `runtime/AtomicExecution.hpp`, as the reference does: the store's wait policy, its waiter table, its
wait environment and the interrupt. [threads.md](threads.md) has the memory model, the waits and the lanes that
compare the interpreter with the reference.

## Vector instructions, relaxed SIMD and wide arithmetic

**One kernel per instruction, resolved once.** A v128 takes two slots, lane 0's bits first. Every vector operator
of a kernel shape (`numerics::SimdShape`: unary, binary, ternary, test, shift) lowers to its shape's generic
operation, `simd.unary` to `simd.shift`, whose last word is the operator's kernel as `numerics::simd*Kernel()`
returns it: the look-up happens at lowering, and running the operation is a call through that word, of the very
function the reference interpreter calls (`Simd.lowersEachOpcodeToItsKernelOnce`). A listing names that word by
the first instruction whose kernel it is, never by its address. Kernel addresses are code words, so the
interpreter needs 64-bit pointers, as its tail-call handlers already do. `i32x4.add` and `f32x4.mul`
have dedicated operations that call the same kernel inline (`SimdInlineKernel`, checked equal to the table's,
`Simd.dedicatedRowsRunTheTablesKernels`). The lane operations take or give a scalar slot, which no kernel does, so
each has a dedicated operation over the lanes its row of `SimdLaneTable` names; `i8x16.shuffle` (the shared
`numerics::shuffle()`) and `v128.const` carry their 16 bytes as two immediates. Wide arithmetic
(`WideArithmeticTable`) writes its low and high halves to two consecutive slots, by the kernels of
`numerics/Integer.hpp`. The family is out of line in the switch dispatch and has its own tail-call handler file,
`TailCallSimd.cpp`.

**Deterministic in both modes.** The kernels are numerics', so NaN canonicalization and every lane-wise float
rule are the reference's by construction, and relaxed SIMD follows the wg-3.0 text's deterministic profile that
`numerics/SimdKernels.hpp` documents (unfused `madd`, saturating dot products), in `Production` as in
`Deterministic` (Decision C2): no result depends on the host. `Simd.everySimdOpcodeAgreesWithReference` runs every SIMD row of the opcode table, relaxed SIMD's
included, and every vector access over 64 fixed-seed vectors (NaNs with payloads and either sign, infinities,
zeros, denormals, integer and saturation edges) with its operands forwarded and in their home slots, under every
dispatch and in both modes, and compares results bit for bit, traps, steps and memory with the reference's;
`Simd.relaxedUsesTheDeterministicProfile` pins the profile's own values (a fused, singly rounded madd, swizzle's
zero for every index of 16 or more, bit-wise laneselect, saturating trunc, the 16-bit wrap of the i7 dot product).

## Exceptions: linear handlers, unwinding and exact roots

**What lowering records.** `throw` and `throw_ref` are operations of their own family, out of line in the switch
dispatch and in `TailCallExceptions.cpp` for the tail-call one; a `try_table` emits no operation at all. What
unwinding and the exception roots need is data beside the code, in each `LoweredFunction`:

- a `SiteRecord` per call that keeps its frame, per `throw` and per `throw_ref`, in code order: the code offset of
  its operation, its operand stack below the call's arguments or the throw's payload (one `OperandNode` index), its
  innermost `try_table` and its label depth (the block, loop, if and try_table labels open, the function's body not
  counted). The executor finds the site of a frame by binary search on the code offset: the throw's own, or for a
  caller the last site before where it goes on;
- a `HandlerRecord` per `try_table`: its label depth, its run of catch clauses, and the `try_table` around it;
- a `CatchRecord` per clause: what it catches, the slots its label's values go to, whether the label is a loop's
  (so taking it polls `LoopBackEdge`), and where it goes on: the label's loop start, its end (a chain resolved when
  the end is lowered, like the branches'), or a return for the function's label.

Each is O(1) per instruction: no site copies the handlers around it, the locals or the operand stack.
`recordBounds()` counts them from the body before the function is lowered, and `loweringReservation()` reserves
them, so the arena keeps no byte it did not reserve: one site per call or throw, one handler per `try_table`, one
catch per clause, and, only where a function has a site, one operand node per instruction plus one per site and
one constant per constant instruction. `Exceptions.hostileShapesStayLinear` lowers 50'000 exnref locals around
3'000'000 calls and 50'000 nested `try_table`s around 1'000'000 calls within those bounds.

**Unwinding counts what the reference counts.** The executor unwinds in a loop over frames, never recursing: from
the site, the labels out to the innermost `try_table` and that `try_table`'s own (label depths subtracted, O(1)),
then its clauses one by one until one catches (by `TagAddr`, so an imported tag is the tag it imports), then the
`try_table` around it through the parent link; then the frame's remaining labels and the frame itself, which ends,
its depth and stack charge given back, and its caller's labels from its call's site. Every label, every clause tried
and every frame left is an item, counted from zero at each `throw`, each `throw_ref` and each exception a host
function returns, with a poll at `PollSite::Unwind` at every `UnwindPollItems` of them, in order, as the reference
interpreter polls: `Exceptions.unwindPollsMatchReference` throws past three frames of 2'000 labels each, and a
host's exception past 4'095, 4'096 and 4'097 items. The count is `runtime::UnwindItems` (`runtime/Unwinding.hpp`),
one per unwinding, which the compiled unwinder shares so that the two engines cannot poll apart
(`Interpreter.unwindUnchangedByTheHoist`). A catch writes the payload and the exnref its kind hands into
the label's slots, makes the registers the catching frame's (its instance's memory 0 included, as a return does:
`Exceptions.catchInAnotherInstanceRestoresMemory0`), polls `LoopBackEdge` for a loop's label, and goes on there or
returns. An exception a host function returns goes on in its caller from the call's site; after a tail call to the
host, from the call its caller's caller went on after. One no frame of the invocation catches ends it as
`runtime::Thrown`.

**The roots are the reference's values.** P3's contract is every operand and every local of every active frame,
and a collection polls once per `CollectionPollItems` units it visits, so the executor registers a root source
(`garbagecollection::IRootSource`) whose `visitRoots()` visits as many values as the reference interpreter's operand
and locals stacks hold at the same instruction, with the same exnrefs among them. Only the references are decoded;
every number and vector, which holds no reference, is counted instead (`RootVisitor::visitOpaque()`), and the
collection polls for those all the same, so a frame of numbers costs a collection a count, not a decode per value:

- the locals of every frame, decoded by the module's own parameter and local declarations;
- the operands of every frame, decoded from its site's operand tree: the throwing frame's below the payload, every
  other frame's below its call's arguments, which are the callee's locals in both engines. A node is a slot, a
  forwarded local (read from the local), a constant (a number, only counted), or a run of a function
  type's results or params.

Lowering makes a node for an entry only once a site has the entry on its stack, so nodes are linear: each entry gets
one, and a run one more per site it shrank before. What a node reads is what its entry held when the node was made,
so a forwarded local's node reads the local even at a later site where the entry has a slot of its own and the local
changed: the number of values is still exact, and the values differ only where no collection looks. A reference a
collection traces — an exnref, a GC object's, an externalized one's; every reference outside func's hierarchy —
is never a forwarded local's node: ahead of a site's operation, lowering copies each forwarded local of such a type that
the site makes a node for into its entry's slot, so the references a collection reads are always the operands' own and
a `local.get` costs nothing more, an externref's in a module that uses no GC included (`Exceptions.slotHeldExnrefSurvivesCollection` and
`Exceptions.objectHeldInAFrameSurvivesCollection`, whose operands outlive a call that saw them while their local still
held them). A collection visits each reference in its slots, which a moving collector rewrites in place; every other
value is only counted. A collection runs at a site of the invocation's newest frame, a call (whose callee, a host function
included, may collect), a `throw`, a GC allocation or an atomic wait that may suspend its fiber
([Garbage collection](#garbage-collection)): the countdown is committed before it and reloaded after, and the frame's
site is that instruction's. `Exceptions.collectionPollsLikeReference` puts 100'000 operands of mixed types below a
throwing call at the count where the reference's collections start to poll once more, and one below it, so that a
single value too many or too few shows in the polls.

*Rejected:* per-site runs of exnref slots and handlers (quadratic: 1.5·10¹¹ entries for 50'000 exnref locals ×
3'000'000 calls); exnref-only roots (a collection would poll less often than the reference's); a conservative scan of the
slots (it keeps more alive, and traps `ExceptionLimitExceeded` at a different throw); a node made eagerly at every
push (records for entries no site ever has below it, and a reservation for them in functions with no site at all).

## Garbage collection

The interpreter runs every GC instruction on every dispatch. How objects are laid out and collected is
[garbage-collection.md](garbage-collection.md); this section is what lowering and the executor do for it.

**Operations.** The GC instructions are one family, `OperationFamily::Aggregates`, out of line in the switch and
threaded dispatches and in `TailCallAggregates.cpp` for the tail-call one, so that a `struct.get` in the switch
loop's frame costs no other guest anything (the inline-atomics precedent). `interpreter/AggregateTable.hpp` has a
row per instruction, its operation and whether it allocates (`AggregateOperationTable`), and one per cast branch
(`CastBranchTable`: `br_on_cast` and `br_on_cast_fail` to a block or a loop label, the values in place or moved,
each a single operation, since a test plus a `br_if` would not fit a body unit's four words). The bodies are in
`AggregateOperations.hpp`, shaped as the reference interpreter's rows (`reference/Aggregates.cpp`): the same trap
order, and the bulk array instructions' granule order, allocating first and then polling `BulkGranule` before each
granule. Lowering gives `struct.get` and `struct.set` their field as one word, its offset in the low 32 bits and its
storage kind above (`garbagecollection::FieldOffsets`, the layout's own computation), from a per-module field table
that `loweringPeakBound()` counts.

**Casts** name their target in one word (`castWord()`: the heap kind, the nullability, a defined type's index). A
cast to a defined type is decided inline, the object's header `TypeId` (or a function's) against the target,
equality first and the supertype display after (`isSubtypeByDisplay()` through `Context::displays`); one to an
abstract heap goes through `runtime::isReferenceOf()`, the boundary's own check, so the casts and the host boundary
share one typing. `call_indirect` compares `TypeId`s and reads the display only when they differ.

**Allocations are sites.** An allocating instruction is a `SiteRecord`, as a call and a throw are: `recordBounds()`
counts it, and `materializeTracedForwarders()` copies every forwarded local of a traced type into its entry's slot
ahead of it, so that no operand node reads a GC reference from a local (*Exceptions: linear handlers, unwinding and
exact roots*). `struct.new`, `array.new` and `array.new_fixed` home their operands in frame slots from a base and
keep them on the stack across the allocation, so the site roots them, and write them into the object after it; the
others read and pop theirs first. The interpreter allocates with no pending span (`Store::allocateDefaultStruct()`,
`allocateArray()` with a default fill), so it hands the store no view that could alias its frames.

**The heap window.** `Context` holds the store's `HeapWindow` (the active semispace's base, first offset and bound)
and its display index, which a collection or a host's instantiation may change. `reloadHeap()` reads both again at
every safepoint that may change them: after an allocation, a host call's return, a throw and an atomic wait. A
frame's call of a guest callee needs none, since one `Context` serves every frame of an invocation and the callee's
own safepoints reload it. `objectIn()` reaches an object through the window, its bound checked in debug builds only:
offsets come from the runtime, never from the guest.

**Roots.** The invocation is a registered root source: every reference local and every reference operand of every
active frame, visited in place in its slot pair, the rest counted, as for exceptions above. Its
`holdsCellIn()` answers whether an allocation's pending values would alias its slots, which the store refuses.
`InterpreterGc.*` holds each of these to the stress collector, which moves every object at every safepoint, on every
dispatch: `noReferenceInScratchAcrossSafepoint`, `localOperandAliasesItsSlot`, `heapBaseReloadedAfterGrowth`,
`rootsWrittenBackAfterMove`; and the whole spec suite runs under it on every dispatch
(`spec.interpreter-stress.<dispatch>.*`).

## Performance

The bar of the interpreter is WAMR's fast interpreter as Contour builds it (`wamr-contour`): every shipped dispatch
row, each of the 19 shootout guests on its own and the host-to-guest round trip, strictly below it, ratio and A/A
spread together. The shipped rows are the dispatch each compiler gets by default: `tailcall` under Clang and under
GCC 15 and later, `threaded` under GCC 14, and `switch` under MSVC, against WAMR built by the same MSVC (timed
under Wine). How it is measured, and why each guest costs what it does, is [performance.md](performance.md).
The threads rows (shared memories, atomics, waits) have a bar of their own against WAMR, in
[performance.md, Threads](performance.md#threads).

<!-- interpreter-performance:begin -->
**Wall time: the bar is met in all 80 cells** (ratio over wamr-contour, the MSVC row over wamr-contour-msvc, ±
the A/A spread; every cell's ratio plus its spread below 1.00), measured at `101d5dc1` on 2026-11-29, 13:50-14:07,
in a quiet window (no other build or test on the machine): four lanes at once, each a shipped row and its WAMR
baseline pinned to one physical core of its own (cores 6, 8, 10 and 12, the SMT siblings idle, the harness on
cores 0-3 and 16-19), `benchmark.py run` with an `N` calibrated to 1 s per guest and 12 interleaved pairs of `t(N)` and
`t(0)` per runner and guest, then as many again for the A/A spread, then `benchmark.py calls`, 15 interleaved
rounds of the host→guest round trip (10^6 calls a process, 2·10^5 under Wine) and as many for its spread, then
`benchmark.py combine` (`scripts/benchmark.py`, `docs/performance.md`). The MSVC row runs under Wine 11.20
(Staging), both it and its baseline built by msvc-wine's `cl.exe`; WAMR's fast interpreter under MSVC falls back to
a switch, which the row's small ratios show.

| Guest | tailcall, Clang | tailcall, GCC 16 | threaded, GCC 14 | switch, MSVC (Wine) |
|---|---|---|---|---|
| ackermann | 0.457 ±0.5 % | 0.417 ±1.2 % | 0.390 ±0.5 % | 0.021 ±0.7 % |
| base64 | 0.577 ±0.2 % | 0.608 ±0.4 % | 0.608 ±0.2 % | 0.042 ±0.3 % |
| ctype | 0.393 ±0.7 % | 0.414 ±2.0 % | 0.400 ±0.9 % | 0.027 ±0.7 % |
| ed25519 | 0.698 ±0.4 % | 0.704 ±1.3 % | 0.731 ±2.4 % | 0.097 ±0.1 % |
| fib2 | 0.565 ±0.8 % | 0.573 ±0.2 % | 0.519 ±0.0 % | 0.031 ±0.2 % |
| gimli | 0.618 ±0.3 % | 0.604 ±0.4 % | 0.607 ±0.6 % | 0.065 ±0.2 % |
| heapsort | 0.433 ±0.3 % | 0.430 ±0.2 % | 0.426 ±0.9 % | 0.019 ±0.3 % |
| keccak | 0.731 ±0.6 % | 0.736 ±1.8 % | 0.732 ±1.0 % | 0.730 ±0.6 % |
| matrix | 0.630 ±0.1 % | 0.596 ±0.5 % | 0.549 ±7.3 % | 0.087 ±1.8 % |
| memmove | 0.923 ±0.2 % | 0.946 ±3.1 % | 0.939 ±0.3 % | 0.133 ±1.1 % |
| minicsv | 0.472 ±0.6 % | 0.476 ±0.4 % | 0.458 ±0.3 % | 0.019 ±0.9 % |
| nestedloop | 0.437 ±0.1 % | 0.417 ±1.1 % | 0.394 ±0.3 % | 0.018 ±3.1 % |
| random | 0.943 ±0.0 % | 0.894 ±2.5 % | 0.860 ±0.5 % | 0.037 ±1.8 % |
| ratelimit | 0.578 ±0.5 % | 0.540 ±0.6 % | 0.617 ±0.3 % | 0.095 ±0.6 % |
| seqhash | 0.525 ±0.2 % | 0.531 ±0.3 % | 0.525 ±0.1 % | 0.209 ±1.3 % |
| sieve | 0.369 ±0.0 % | 0.332 ±0.6 % | 0.297 ±0.4 % | 0.015 ±2.8 % |
| switch | 0.581 ±0.6 % | 0.592 ±2.5 % | 0.568 ±0.6 % | 0.013 ±0.5 % |
| xblabla20 | 0.573 ±0.1 % | 0.583 ±0.9 % | 0.576 ±0.9 % | 0.235 ±0.3 % |
| xchacha20 | 0.460 ±0.1 % | 0.481 ±0.3 % | 0.465 ±1.1 % | 0.135 ±4.8 % |
| host→guest round trip | 0.897 ±0.6 % | 0.902 ±0.1 % | 0.900 ±0.7 % | 0.043 ±0.4 % |
| **geomean** | **0.558** | **0.553** | **0.539** | **0.055** |
| **worst, ratio + spread** | **0.943** | **0.978** | **0.942** | **0.736** |

**Instructions** (callgrind, ratio over wamr-contour; the MSVC row over wamr-contour-msvc, counted by `perf`
under Wine), every cell at most 0.95, the gate a tuning commit is held to before a timed run (instructions
undershoot time): `benchmarks/baseline-instructions.json` at `101d5dc1`, after the leaner entry and call
(`benchmark.py instructions --compare`, stamped trees; `--matrix` prints the rows). MSVC inlines every body
(`__forceinline`, the forced-body row), which in wall time took keccak from 1.00-1.07 of wamr-contour-msvc to 0.73:

| Guest | tailcall, Clang | tailcall, GCC 16 | threaded, GCC 14 | switch, MSVC (Wine) |
|---|---|---|---|---|
| ackermann | 0.476 | 0.456 | 0.439 | 0.113 |
| base64 | 0.686 | 0.723 | 0.749 | 0.283 |
| ctype | 0.579 | 0.624 | 0.622 | 0.233 |
| ed25519 | 0.797 | 0.852 | 0.792 | 0.393 |
| fib2 | 0.572 | 0.566 | 0.535 | 0.165 |
| gimli | 0.850 | 0.857 | 0.840 | 0.343 |
| heapsort | 0.434 | 0.461 | 0.410 | 0.142 |
| keccak | 0.848 | 0.935 | 0.896 | 0.579 |
| matrix | 0.868 | 0.926 | 0.786 | 0.435 |
| memmove | 0.942 | 0.940 | 0.948 | 0.468 |
| minicsv | 0.488 | 0.497 | 0.418 | 0.139 |
| nestedloop | 0.610 | 0.659 | 0.543 | 0.199 |
| random | 0.729 | 0.757 | 0.745 | 0.285 |
| ratelimit | 0.749 | 0.791 | 0.742 | 0.366 |
| seqhash | 0.807 | 0.835 | 0.807 | 0.418 |
| sieve | 0.446 | 0.484 | 0.370 | 0.145 |
| switch | 0.402 | 0.437 | 0.339 | 0.117 |
| xblabla20 | 0.754 | 0.809 | 0.756 | 0.449 |
| xchacha20 | 0.757 | 0.780 | 0.759 | 0.377 |
| host→guest round trip | 0.760 | 0.782 | 0.781 | 0.260 |
| **worst** | **0.942** | **0.940** | **0.948** | **0.579** |
<!-- interpreter-performance:end -->
