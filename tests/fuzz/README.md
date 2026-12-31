# Fuzz targets

The libFuzzer targets, two tools, the module generator the differential, linked and compile targets are driven by,
and the threads generator the threads target is.
What each target does with one input lives in `FuzzTargets.hpp`, a library the unit tests share. Each entry point
(`DifferentialFuzzer.cpp`, `DifferentialLinkedFuzzer.cpp`, `CompileFuzzer.cpp`, `LoadFuzzer.cpp`, `TextFuzzer.cpp`, `DisassemblerFuzzer.cpp`,
`ThreadsFuzzer.cpp`)
defines a `FuzzerEntry` of one call, and the two mains (`LibFuzzerMain.cpp` under libFuzzer, `FuzzReplayMain.cpp`
elsewhere) own the command line, the signals and what a finding does. The tools' usage texts and command lines are
one table, `FuzzTools.hpp`.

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
build's `BuildCosts` row (ASan's 8), where the participants include the references the runner adds at other relaxed
SIMD choices (`addedReferenceChoices()` in `tests/differential/DifferentialRunner.hpp`), so a slow but legal input ends in `StepLimitExceeded` well inside the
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

Two generator modes and a NaN policy serve the compiled engine. `GeneratorMode::Compiled` keeps a module within
`GeneratorLimits::compiledFeatures`. For the live fuzzer that is `CompiledGeneratorFeatures`, `GeneratorFeatures`
without every feature the compiler does not yet offer (`compiler::CompilerFeatureTable`), so that the compiled
participant runs it rather than refusing it. That set follows the table, so a row's flip changes what an entropy
generates. A pinned input therefore names its own set: a digest test generates within a constant of its own
(`ModuleGenerator.rareEdgesGenerateAsBefore` within `RareEdgesFeatures`, P5's compiled features), and a committed
input within the set `tests/fuzz/regressions/pinned-features.txt` names for it (docs/fuzzing.md, "Pinned feature
sets"). `ModuleGenerator.pinnedFeaturesIgnoreTableFlips` flips each of P5b's gate rows in a test-local copy of the
table: the live set would change the pinned digest, the pinned set does not. `NanPolicy::Canonicalize` canonicalizes a float only where it reaches a sink, and only when its bits
may be an engine's (a NaN-producing operation's result, or a block's): a store, a `global.set` or `local.set`
(so every local holds exact bits), a call's argument, a return or a branch out of the function, a
reinterpretation, and copysign's sign. Seven instructions leave the value unless it is a NaN, and the positive
canonical NaN when it is. Loads, reinterpretations, abs, neg, copysign, variables and constants are bit-exact and
stay as they are, so an operation feeds another and a load feeds an operation (a compiler's memory-operand
rows), as in code nobody canonicalized; a float operation is also written now and then as a statement
`store(a, op(x, load(b)))` on memory 0, so that those rows and the operation-into-store shape are reached.

## Linked pairs

`generateLinkedPair()` builds two modules from one entropy: its first `LinkedPairSplitBytes` say how many of the bytes
after them build the provider, and the rest build the consumer. The provider exports its functions, and its function
table as `ProviderTableName`. The consumer imports some of those functions and that table from `ProviderModuleName`.
An imported function is one like any other of the consumer's index space, so the same rows that call a function of its
own also cross. The indirect calls get help, as a random slot rarely holds a function of the right type: the emitter
aims three in four of a linked module's at a slot it knows (`aimedSlot()`), and half its functions open with a call.
The imported types are among the consumer's own, so that a tail call's results often match. An active element segment
writes the consumer's functions over some of the provider's table now and then, and the provider's `call_indirect`
then calls back. `ModuleGenerator.linkedPairsLink` holds every import to an export of its kind and type,
`ModuleGenerator.linkedPairsCrossByEveryCall` the code to the six call forms, and
`Differential.linkedPairsCrossAsTheyRun` the runs. The GC mode generates no pairs, as its modules import nothing of
the host.

`DifferentialEntry.hpp` holds what the differential target and the linked one share; `DifferentialForm` says which of
the two an input generates.

## Lanes

`DifferentialLanes` (`FuzzTargets.hpp`) says which lanes are fuzzed and how their modules are generated. Both
are active. Lane 1 (Deterministic) generates with `NanPolicy::Raw`, in the harness's mode or the compiled one
(the seed's high half picks), and compares every observable exactly. Lane 2 (Production), where the compiled
engine leaves a NaN as the CPU made it, generates in the compiled mode with `NanPolicy::Canonicalize`, and so
compares exactly too: no `NanPayload` verdict exists on its inputs. On any other module, the corpus's, lane 2
tolerates a difference solely in NaN-valued float results, globals and memory words (`Comparison.hpp`'s `LaneRules`): a spec module that stores 0 / 0 stores the CPU's NaN in Production. A
compiled participant that refuses a deferred feature makes a run `Inconclusive`, never a pass of a finding. The
target observes one run in eight (`DifferentialObservers`), by its seed: the observer forces every poll down the
slow path, and the other seven keep the fast paths fuzzed.


## The threads generator

`generateThreadsModule()` (`ThreadsGenerator.hpp`) builds a program of several agents from any bytes: one
function, `agent`, which every agent's store instantiates and calls with its index, over one shared memory.
It writes the text format, one instruction a line, and compiles it; the text is kept, so a test engine can
rewrite one instruction (`Differential.injectedDivergenceIsFound`) and a finding reads as it ran.

A statement is picked by its shape's weight (`ShapeRows`), and each statement leaves the stack as it found it.
The memory's layout is fixed: i64 and i32 cells for the read-modify-writes, one counter per barrier, the wait
cells, a region per agent, and the pages a grow adds. Every value the agent sees is folded into one of five
digests by kind (`AgentResult`), which are its results; a wait's result reaches its own digest alone, so a
divergence in it is named for it. Under `RaceFree` nothing schedule-dependent is kept: the plain accesses stay
in the agent's own region, each cell takes the read-modify-writes of one commutative class (its index modulo
four: add and sub, and, or, xor) at one width, waits are a barrier's (every agent reaches each barrier once, at
the top level, and waits on it with timeout -1), a grow is one page at the top level, and the old values are
dropped.

## The component_async campaign

`isoline_component_async_fuzzer` (`ComponentAsyncTargets.cpp`, D18) was run on a `clang-fuzz` tree for 10 minutes
per scenario, one CPU each, every run from its scenario's two seeds in `seeds/component_async`
(`-max_total_time=600 -max_len=64 -timeout=10 -rss_limit_mb=2048`). An input's first byte picks its scenario and
mutates like the rest, so a corpus is a scenario's only by the seeds it started from: all six reached the same
coverage. No run found anything; peak RSS was 48-50 MB.

| Scenario seeds | Executions | Coverage | Corpus |
|---|---|---|---|
| `ping-pong` | 43 642 | 17 311 | 255 |
| `future-relay` | 24 903 | 17 311 | 244 |
| `cancel-race` | 25 470 | 17 311 | 244 |
| `forward-chain` | 24 933 | 17 311 | 241 |
| `yield` | 25 431 | 17 311 | 244 |
| `host-stream` | 42 488 | 17 311 | 258 |
