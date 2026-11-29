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
- `CompileWeights plain`: 927 bytes per unit, the compile memory a unit of the class reserves, measured on chains of arithmetic, branches, ifs, loops, selects and global accesses.
- `CompileWeights br_table label`: 192 bytes per unit, the compile memory a unit of the class reserves, measured on br_tables of 1'000 labels.
- `CompileWeights declared local`: 26 bytes per unit, the compile memory a unit of the class reserves, measured on 49'000 declared locals.
- `CompileWeights memory access`: 1092 bytes per unit, the compile memory a unit of the class reserves, measured on loads and stores of a 32-bit memory.
- `CompileWeights checked arithmetic`: 8123 bytes per unit, the compile memory a unit of the class reserves, measured on trapping and saturating conversions, divisions and remainders.
- `CompileWeights runtime stub call`: 6716 bytes per unit, the compile memory a unit of the class reserves, measured on data.drop, memory.fill, memory.copy, memory.init, memory.grow, table.grow and table.get of an import.
- `CompileWeights call`: 4709 bytes per unit, the compile memory a unit of the class reserves, measured on calls of none, two and twenty arguments.
- `CompileWeights call_indirect`: 31770 bytes per unit, the compile memory a unit of the class reserves, measured on call_indirects of none and two arguments.
- `CompileFunctionOverheadBytes`: 187854 bytes, what every function reserves besides, however small its body.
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
| plain | arithmetic, branches, ifs, empty and countdown loops, selects, globals, `f64.floor` | 618 (globals) | 927 |
| br_table label | `br_table`s of 1'000 labels | 128 | 192 |
| declared local | 49'000 unused `i64` locals | 17 | 26 |
| memory access | loads and stores | 728 | 1'092 |
| checked arithmetic | trapping conversions and divisions; remainders and saturating conversions | 5'415 | 8'123 |
| runtime stub call | `data.drop`, `memory.fill`/`copy`/`init`/`grow` (of locals and of constants), `table.grow`, `table.get` of an import | 4'477 (`memory.init`) | 6'716 |
| call | calls of none, two and twenty arguments | 3'139 (none) | 4'709 |
| call_indirect | `call_indirect`s of none and two arguments | 21'180 (none) | 31'770 |

A loop measured nothing past its units' plain weights, so it is a plain unit. `CompileFunctionOverheadBytes` is
the most any function of the committed spec selftests the compiler compiles (5'123 that are not their module's
last, `Hostile.specFunctionsStayWithinTheirReservation`) allocated past its units' weights and its share of the
code: 125'236 bytes (`call.0.wasm`'s function 76), with half again of headroom. Most of it is what every
function allocates however small (its machine function, its liveness, the allocator's tables), and the rest
the arena's last chunk, at most 64 KiB. The artifact's own containers (the code buffer, its fixups and labels,
which grow by doubling) are counted apart from a function's temporaries, as the arena's budget covers both: one
function's temporaries plus the artifact built so far.

Under the default 256 MiB `maxCompileBytes`, a function of 200'000 plain units reserves 186 MB and one of
50'000 units of calls of two arguments 94 MB (`Hostile.compilesLargeOrdinaryFunctionsUnderTheDefaultBudget`),
and every bundled guest of Contour's (`plasma.wasm`, the largest at 92'684 bytes, reserves 2.2 MB for its largest
function, and compiles in 33 ms at a 4.4 MB peak). Of Review Focus 5's hostile shapes, the 100'000 nested blocks
compile; the switches, the 50'000 locals across a loop and the nested loops are refused `BudgetExceeded` before
any of their work, and the 10'000-parameter merge, whose spills outgrow the artifact cap, `ArtifactTooLarge`.

A call costs one operand for its clobbers, `machine::ClobberOperand`, which names its convention's row: the
registers the row does not preserve, written at the call, as the allocator, the verifier and the assignment
checker all derive from the row (`machine::forEachClobbered()`). A call's operands are its leading ones, one per
argument register, the clobber set and one per result register; a 48-byte operand pool entry each
(`static_assert`ed). Liveness's live-in sets are sparse, per block the values live into it, found value by value
from their readers up to their definition: their size is the liveness itself, not values × blocks, so a long run
of branches costs what lives across it, and `CompileLimits::maxLiveInEntries` (2^24) caps it.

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
its walks. `Hostile.cancelsALargeFunctionPromptly` (release only, `ctest -L perf`) compiles a
function of 600'000 blocks (1.9 s) and cancels it from another thread at each eighth of that time: each returns
`Cancelled` 3 to 39 ms after the cancellation, the function's arena given back chunk by chunk; a cancellation the
compile outruns fails the case.
