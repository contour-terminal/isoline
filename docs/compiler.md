# The compiler

Isoline's optimizing compiler turns a validated module into position-independent machine code for one
target (x86-64 in P5). This page holds what the compiler publishes about its resource caps and what its
compile costs were measured at; the full description of its pipeline, tables and contracts follows with
the rest of P5's documentation. How to read the code it generates, and to profile it with `perf`, is
[inspecting-generated-code.md](inspecting-generated-code.md).

## Compile memory and the artifact cap

Every allocation of a compile goes through the counting arena of `LoadLimits::maxCompileBytes`, the same
budget the fast interpreter's lowering draws on. Before any of its work, each function reserves its bound on
that arena: the weights of its units, each by its class (`compiler::CompileWeights`: an instruction's class is
its opcode's, a `br_table` label and a declared local are classes of their own), plus
`CompileFunctionOverheadBytes`. A module whose function's bound does not fit what is left of the budget is
refused `BudgetExceeded` before that function is translated, not after its peak; a body over
`CompileLimits::maxFunctionBodyUnits` is refused `FunctionTooLarge` before its bound is reserved. Past its bound,
a function draws on the rest of the budget, refused at the first allocation past it. The code built so far is
checked against the artifact cap after each function and once more after the trampoline and the entry
adapters; past it, the module is refused `ArtifactTooLarge`.

A function allocates its temporaries from an arena of its own (`compiler::FunctionArena`), chunks of 4 KiB
doubling to 64 KiB over the counting arena, a block of its own past 16 KiB, and a freed small block kept for the
next allocation of its size class. When the function is done, or cancelled, the arena gives everything back
chunk by chunk; once the compile is cancelled, nothing is freed one by one.

The published constants (checked against the code by `PublishedLimits.compilerConstantsMatchDocs`):

<!-- compiler-constants:begin -->
- `CompileWeights plain`: 992 bytes per unit, the compile memory a unit of the class reserves, measured on chains of arithmetic, branches, ifs, loops, selects, global accesses, memory.size, table.size and ref.func.
- `CompileWeights br_table label`: 192 bytes per unit, the compile memory a unit of the class reserves, measured on br_tables of 1'000 labels.
- `CompileWeights declared local`: 24 bytes per unit, the compile memory a unit of the class reserves, measured on 49'000 declared locals.
- `CompileWeights memory access`: 3585 bytes per unit, the compile memory a unit of the class reserves, measured on loads and stores of a 32-bit, a 64-bit and another memory, and chained loads.
- `CompileWeights checked arithmetic`: 11274 bytes per unit, the compile memory a unit of the class reserves, measured on trapping and saturating conversions, divisions and remainders.
- `CompileWeights runtime stub call`: 7037 bytes per unit, the compile memory a unit of the class reserves, measured on data.drop, elem.drop, memory.fill, memory.copy, memory.init, memory.grow, table.get of an import, table.set, table.fill, table.copy, table.init and table.grow.
- `CompileWeights call`: 4707 bytes per unit, the compile memory a unit of the class reserves, measured on calls of none, two and twenty arguments.
- `CompileWeights call_indirect`: 32391 bytes per unit, the compile memory a unit of the class reserves, measured on call_indirects of none and two arguments.
- `CompileWeights bit count`: 1640 bytes per unit, the compile memory a unit of the class reserves, measured on popcnt, clz and ctz without POPCNT, LZCNT and BMI1.
- `CompileWeights float operation`: 3774 bytes per unit, the compile memory a unit of the class reserves, measured on f32 and f64 arithmetic, minima, maxima and signs, and unsigned conversions to floats.
- `CompileWeights float rounding`: 8712 bytes per unit, the compile memory a unit of the class reserves, measured on f32 and f64 ceil, floor, trunc and nearest without SSE4.1.
- `CompileFunctionOverheadBytes`: 187854 bytes, what every function reserves besides, however small its body.
- `CompileLiveInEntryBytes`: 21 bytes per live-in entry, what each value live into a block reserves past its function's bound, as liveness finds it.
- `artifactBytesPerModuleByte`: 4 bytes per module byte, the artifact cap's share of the module's size.
- `artifactBytesPerFunction`: 1024 bytes per function, the artifact cap's allowance for each function's prologue, epilogue and entry adapter.
- `artifactBytesPerSwitchTarget`: 4 bytes per br_table label, the artifact cap's allowance for each jump table entry.
- `artifactBytesFloor`: 65536 bytes, the artifact cap of the smallest module.
<!-- compiler-constants:end -->

### How the weights were measured

`Hostile.eachWeightClassStaysWithinItsWeight` (`src/isoline/compiler/Hostile_test.cpp`, `[.hostile]`) compiles one
probe function per row of its table, a piece of WebAssembly repeated until the probe's class dominates the
body, on a counting arena that measures what is allocated from the function's reservation on, its share of the
code buffer included, reservations aside. A probe's class share is that allocation less the weights of its
units of other classes, divided by its units of the class; a class's weight is its largest share over its
probes and both execution modes, with half again of headroom, rounded up. Plain is fixed first, from the probes
of plain units alone; every other probe holds only plain units besides its class's, so its share rests on Plain
alone, and the column is a fixed point after one more run. Measured with clang-release on x86-64, Production
and Deterministic alike, Spectre guard on (2026-11-29):

| Class | Probes | Largest share (bytes per unit) | Weight |
|---|---|---:|---:|
| plain | arithmetic, branches, ifs, empty and countdown loops, selects, globals, `memory.size`, `table.size`, `ref.func` | 661 (`ref.func`) | 992 |
| br_table label | `br_table`s of 1'000 labels | 128 | 192 |
| declared local | 49'000 unused `i64` locals | 16 | 24 |
| memory access | loads and stores of a 32-bit, a 64-bit and another memory; chained loads | 2'384 (chained loads; the plain loads and stores 111, re-measured 2026-11-30) | 3'585 |
| checked arithmetic | trapping conversions and divisions; remainders and saturating conversions; signed remainders and unsigned divisions | 7'516 (trapping conversions and divisions) | 11'274 |
| runtime stub call | `data.drop`, `elem.drop`, `memory.fill`/`copy`/`init`/`grow` (of locals and of constants), `table.get` of an import, `table.set`/`fill`/`copy`/`init`/`grow` | 4'691 (`table.init`) | 7'037 |
| call | calls of none, two and twenty arguments | 3'138 (none) | 4'707 |
| call_indirect | `call_indirect`s of none and two arguments | 21'594 (none) | 32'391 |
| bit count | `popcnt`, `clz` and `ctz` without POPCNT, LZCNT and BMI1 | 1'093 | 1'640 |
| float operation | `f32` and `f64` arithmetic and square roots, minima, maxima and signs; `f32.demote_f64`, `f64.promote_f32`; unsigned conversions to floats | 2'516 (unsigned conversions, Deterministic) | 3'774 |
| float rounding | `f32` and `f64` `ceil`, `floor`, `trunc` and `nearest` without SSE4.1 | 5'808 (`f32`, Deterministic) | 8'712 |

A loop measured nothing past its units' plain weights, so it is a plain unit. Every probe's result reads the
values its pieces write, so that no chain of them is dead code the passes remove before it is measured: until
2026-11-29 the float probes' were, and measured nothing; measured live, the float operations and roundings are
classes of their own. A chained load, whose address is the
load before it, takes a bounds check of its own, where loads from one address share theirs: three times the
share, and the class's weight. Every lowering sequence of the selector (`x86_64::Sequence`) names the probe that
measures it (`Hostile.everyLoweringSequenceHasAWeightProbe`, complete by a `static_assert`), so a sequence added
without one fails the build rather than reserving as Plain unmeasured, and the probe it names selects it
(`Hostile.everyWeightProbeReachesItsSequences`); the bit counts' sequences outweighed Plain, so they are a class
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

Under the default 256 MiB `maxCompileBytes`, a function of 200'000 plain units reserves 190 MB and one of
50'000 units of calls of two arguments 95 MB (`Hostile.compilesLargeOrdinaryFunctionsUnderTheDefaultBudget`),
and every bundled guest of Contour's (`plasma.wasm`, the largest at 92'684 bytes, reserves 2.6 MB for its largest
function, and compiles in 52 ms at a 3.0 MB peak). Of Review Focus 5's hostile shapes, the 100'000 nested blocks
compile; the switches, the 50'000 locals across a loop and the nested loops are refused `BudgetExceeded` before
any of their work, and the 10'000-parameter merge, whose spills outgrow the artifact cap, `ArtifactTooLarge`.

Not every large function compiles under the default budget. A `call_indirect` is the costliest unit: about 22 KB
of compile memory each (its bounds and signature checks, the dispatch row and the host-call path), so it reserves
32'391 bytes, and a function of more than about 8'300 of them is refused `BudgetExceeded`. A load or a store
reserves 3'585 bytes, so a function of more than about 75'000 loads and stores is refused `BudgetExceeded` too,
as is one of more than about 23'800 checked arithmetic units (11'274 bytes each: trapping conversions
and divisions measured the class's largest share, 7'516 bytes, in both modes), and so is one of more than about
31'000 float roundings (8'712 bytes each). A module that needs more raises `maxCompileBytes`.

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
entries are stored. `Hostile.liveInEntriesStayWithinTheReservation` measures it on 2'048 values live across a
run of 2'048 `if`s, 12.6 M entries from a body of 22 K units, and on 1'365 values, just past 2^23 entries, where a
table grown by doubling would hold twice what it needs (the allocator counts its live-in table by block, then
fills it: one allocation of 4 bytes an entry, no growth and no sort): 7 bytes per entry past the function's bound
(the entry as found and as stored by block, the ranges and the edge moves it becomes; clang-release, both modes,
2026-11-29; 14 while the table grew by doubling), within the charge, which keeps the 21 bytes measured on the
doubling table's 14 with half again of headroom. The function's whole allocation stays within its bound and the charge;
under the default budget it is refused `BudgetExceeded` in its liveness.

## Compile time

Spec §10 asks a 16 MiB module to compile in under 10 s. `scripts/make-compile-time-module.py` generates the pinned
one with `wasm-tools smith` 1.263.0 (seed 1, only the features the compiled engine compiles, its SHA-256 checked),
and the release-only `Hostile.compileTimeOf16MiBModule` compiles it under the default limits: `ctest -L perf`
(the clang-release-perf test preset), whose `compile-time-module` fixture makes the module first, so the case
measures it or fails, never skips.

| Module | Functions | Code | Compile time | Arena peak | Allocation peak |
|---|---:|---:|---:|---:|---:|
| 17'092'408 bytes | 13'001 | 11'591'150 bytes | 0.99 to 1.05 s | 44'153'740 bytes | 44'153'740 bytes |

Measured on a loaded 32-core x86-64 host (clang-release, Production, Spectre guard on). A function's reservation
is now below what is allocated at once (most of it the code buffer), so the arena's peak is the allocations'.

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
loads) and one of 12.6 M live-in entries (2'048 values across the 6'150 blocks of 2'048 `if`s), and cancels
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
