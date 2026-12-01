# Fuzz targets

Three libFuzzer targets, two tools, and the module generator the differential target is driven by. What each
target does with one input lives in `FuzzTargets.hpp`, a library the unit tests share. Each entry point
(`DifferentialFuzzer.cpp`, `LoadFuzzer.cpp`, `TextFuzzer.cpp`) defines a `FuzzerEntry` of one call, and the two
mains (`LibFuzzerMain.cpp` under libFuzzer, `FuzzReplayMain.cpp` elsewhere) own the command line, the signals
and what a finding does. The five tools' usage texts and command lines are one table, `FuzzTools.hpp`.

What each target checks, how to build, run and read them, and what to do with a finding is in the guide,
[docs/fuzzing.md](../../docs/fuzzing.md). This file is about how the module generator works inside.

## The generator

`generateModule()` (`ModuleGenerator.hpp`) builds a module that validates under `GeneratorFeatures` (WebAssembly
3.0, wide arithmetic and custom page sizes) from any bytes.
It writes a function body one step at a time: a step picks a group of instructions by weight, then a row of
the group. The rows are every `OpcodeTable` row of the cut: the `OpcodeSignature` rows, typed by
`SignatureTable`; the loads and stores, typed by `MemoryAccessTable`; and a table of special rows (control,
calls, variables, tables, memory, references, exceptions), each with its emitter. A new instruction lands with
its row: a row of the cut that none of the three types stops the generator.

The writer tracks each block's operand types. An operand an instruction does not find on top of the stack is
made: a constant (an edge value of its type a quarter of the time), or a read of a local or a global. An
address, a bulk length and a table index are biased toward values that do not trap at once. Every block
closes with exactly its results; an unconditional branch closes its block next. A loop sits in a block of its
own and tests and decrements a counter local at its head, leaving through that block at zero, so every branch
to it is bounded: its back edge, and a br, br_if (a comparison right before it, which the interpreter fuses,
half the time), br_table, br_on_null or catch clause from inside it. Calls may still recurse, and
`FuzzLimits.maxSteps` bounds them; a module that throws runs with `ThrowingModuleSteps` (10'000) instead, as
each throw on a full exception arena sweeps it, which charges a step per 4'096 items it visits, and a module
whose longest body has n instructions with at most `FuzzInstructionBudget` (2'000'000) / n, as a step is a poll
and a body runs straight through at most once between two (`fuzzLimitsFor()`). On top of that, an input's
work is sized from libFuzzer's timeout and the build (`laneLimitsFor()` in `tests/differential/WorkBudget.hpp`):
every participant's every call, in both observation modes, shares a quarter of the 10 s timeout, scaled by the
build's `BuildCosts` row (ASan's 8), so a slow but legal input ends in `StepLimitExceeded` well inside the
timeout, and a timeout is work no step charges. A step that would take the body past its budget is rolled back, and the
open blocks are closed, so a body holds at most `maxFunctionInstructions()` instructions and a module at most
`maxModuleBytes()` bytes.

The module has three memories: memory 0 (cached by the interpreter), a 64-bit memory 1, and memory 2 of 1-byte
pages. `GeneratorMode::Oracle` builds modules that import nothing and whose functions take numbers, which
Wasmtime can run: `GeneratedOracle.agreesWithWasmtime` (label `oracle-nightly`) holds them against it in the
nightly differential run, since the engines share their numeric kernels and only the oracle checks those.

Two program shapes reach what a random body does not: a recursion hundreds of frames deep inside eight blocks
that throws at the bottom, one unwind past `UnwindPollItems` labels; and a loop that throws and catches more
exceptions than the store holds, which sweeps.

`ModuleGenerator_test.cpp` checks that 5'000 fixed-seed buffers all validate, that the same entropy builds the
same module, that the generated modules reach every row of the cut, every `OperationForm` the interpreter
lowers to and every `PollSite`, that each kind of branch reaches a loop, that the oracle mode imports nothing,
and the bound on the output.

## Lanes

`DifferentialLanes` (`FuzzTargets.hpp`) says which lanes are fuzzed. Lane 2 (Production) lowers exactly as lane
1 until P5's compiler lowers it otherwise, so it is inactive until then: no campaign hours, no CI smoke run.
`ISOLINE_FUZZ_LANE=production` still runs it on request.
