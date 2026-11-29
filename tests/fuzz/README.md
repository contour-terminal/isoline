# Fuzz targets

Five libFuzzer targets, and the module generator the differential and compile ones are driven by. What each
target does with one input lives in `FuzzTargets.hpp`, a library the unit tests share, so the entry points
(`DifferentialFuzzer.cpp`, `CompileFuzzer.cpp`, `LoadFuzzer.cpp`, `TextFuzzer.cpp`, `DisassemblerFuzzer.cpp`)
are one call each.

| Target | Input | Finds |
|---|---|---|
| `isoline_differential_fuzzer` | an argument seed (8 bytes, little-endian), then the generator's entropy | any observable on which an engine (the compiled one included, on x86-64) differs from the reference, in every active lane (`DifferentialRunner.hpp`) |
| `isoline_compile_fuzzer` | a flag byte (bit 0 raw bytes, else a generated module; bit 1 Deterministic; bit 2 every CPU feature; bit 3 canonicalized NaNs), then the module or the generator's entropy | crashes and assertions in the compiler; a generated module it refuses; a raw one refused for a compiler bug (`RawCompileFindings`); a compile past the RSS limit or the timeout |
| `isoline_load_fuzzer` | a binary module | crashes in the decoder, validator and lowering; a lowering past its published bounds (code words, work, the arena's peak); a lowering that is not linear, as a timeout or past the RSS limit |
| `isoline_text_fuzzer` | a module in the text format | crashes in the text reader; what it compiles goes on to the load target |
| `isoline_disassembler_fuzzer` | x86-64 machine code | a read past the bytes (truncated or hostile code) in the disassembler and the assembly dump; an instruction longer than its bytes or 15, or without a text |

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
and a body runs straight through at most once between two (`fuzzLimitsFor()`). A step that would take the body past its budget is rolled back, and the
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
`CompiledGeneratorFeatures`, `GeneratorFeatures` without every feature the compiler defers (no vector, tag,
exception, tail call, typed reference or wide arithmetic), so that the compiled participant runs it rather than
refusing it. `NanPolicy::Canonicalize` canonicalizes a float only where it reaches a sink, and only when its bits
may be an engine's (a NaN-producing operation's result, or a block's): a store, a `global.set` or `local.set`
(so every local holds exact bits), a call's argument, a return or a branch out of the function, a
reinterpretation, and copysign's sign. Seven instructions leave the value unless it is a NaN, and the positive
canonical NaN when it is. Loads, reinterpretations, abs, neg, copysign, variables and constants are bit-exact and
stay as they are, so an operation feeds another and a load feeds an operation (a compiler's memory-operand
rows), as in code nobody canonicalized; a float operation is also written now and then as a statement
`store(a, op(x, load(b)))` on memory 0, so that those rows and the operation-into-store shape are reached.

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

## Running

The targets build with the `clang-fuzz` (optimized) and `clang-fuzz-asan` (with AddressSanitizer and
UndefinedBehaviorSanitizer) presets, which set `ISOLINE_FUZZING`: every Isoline target and vendored core-cpp
are instrumented for coverage, and the targets alone link libFuzzer's main. Every other Clang build links them
with `FuzzReplayMain.cpp` instead, which runs each input file or directory it is given: clang-tidy checks the
entry points, `<target>.replay` runs the committed inputs through them, and a finding replays offline.

```sh
cmake --preset clang-fuzz-asan && cmake --build --preset clang-fuzz-asan
out/clang-fuzz-asan/tests/fuzz/isoline-fuzz-seeds load out/fuzz/seeds/load 262144
mkdir -p out/fuzz/load
out/clang-fuzz-asan/tests/fuzz/isoline_load_fuzzer -max_total_time=300 -rss_limit_mb=2048 -timeout=10 \
    -max_len=262144 out/fuzz/load tests/fuzz/regressions/load out/fuzz/seeds/load
```

`ISOLINE_FUZZ_LANE` (`deterministic` or `production`) runs one lane; unset or empty, every active one.
`isoline-fuzz-seeds` writes the load target's seeds (linear lowering's hostile shapes scaled down, and
generated modules) and the text target's (generated modules as text), refusing any longer than the `-max_len`
it is given. CI's `linux-clang-fuzz-smoke` job runs each target and active lane for five minutes under
`clang-fuzz-asan`, from the committed inputs, the generated seeds, the spec suite's binaries (load) and the
differential edge modules (text); its run table holds each target's `-max_len`. Run campaigns niced, one at a
time, with `-jobs` and `-workers` for more cores.

## Findings

Every finding becomes a committed input and a unit test in the task that owns the code.

- **Inputs.** `regressions/<target>/` holds each target's committed inputs: seeds and minimized findings.
  `FuzzRegressions.everyInputPasses` runs every one of them in the unit run, and the smoke job starts from them.
- **A divergence.** `isoline-fuzz-module <input> tests/differential/regressions [deterministic|production]`
  (which never overwrites) writes the module the input generates in the lane as `<seed>.wasm`, the form of a differential regression, which `isoline-differential-replay`
  replays and `CorpusReplay.everyRegressionAgrees` keeps checking. Minimize it with `shrink-predicate.py`
  (its docstring has the command line).
