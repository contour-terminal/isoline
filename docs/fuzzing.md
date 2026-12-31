# Fuzzing

How Isoline is fuzzed, and how to run it yourself. This guide assumes you have built Isoline before but have
never fuzzed it. The code is in `tests/fuzz/`; [tests/fuzz/README.md](../tests/fuzz/README.md) describes how
the module generator works inside.

**The rule for local campaigns: no fuzzing on the owner's machines between 22:00 and 08:00.** A smoke run of a
minute is fine at any hour; a campaign is not. Run campaigns niced (`nice -n 19`), and one at a time.

## The tools

Every tool prints its own usage with `-h` or `--help`, and exits with status 2 on an option it does not know.

| Tool | What it is |
|---|---|
| `isoline_differential_fuzzer` | A fuzz target: runs a generated module on every engine and compares them |
| `isoline_differential_linked_fuzzer` | A fuzz target: runs two generated modules, one importing the other, in one store on every engine and compares them |
| `isoline_load_fuzzer` | A fuzz target: decodes, validates and lowers a binary module |
| `isoline_text_fuzzer` | A fuzz target: compiles the text format, then lowers what compiles |
| `isoline_compile_fuzzer` | A fuzz target: compiles a generated or raw module for x86-64 or arm64, running nothing |
| `isoline_disassembler_fuzzer` | A fuzz target: disassembles x86-64 machine code and dumps it as assembly |
| `isoline_threads_fuzzer` | A fuzz target: runs a generated program of several agents sharing one memory on every engine |
| `isoline_garbage_collection_oracle_fuzzer` | A fuzz target: calls a generated GC module's exports on the reference interpreter and on Wasmtime |
| `isoline_c_api_sequence_fuzzer` | A fuzz target: runs its input as a script of C API calls with hostile arguments |
| `isoline-fuzz-seeds` | Writes the load and text targets' generated seeds |
| `isoline-fuzz-module` | Turns a differential input into the module it generates: a regression |

### What each target checks

**`isoline_differential_fuzzer`.** It reads each input as an argument seed (the first 8 bytes, little-endian)
and then entropy. From the entropy, `generateModule()` builds a module that always validates. The seed
chooses the arguments of each call and which call is interrupted. The module then runs on every engine of the
build: the reference interpreter, which is the expected side, and the interpreter under each of its dispatches
(`interpreter.switch`, `interpreter.tailcall` where the compiler has it), and, on a host that runs compiled
code, the compiled engine in the lane's mode (`compiled.deterministic`, `compiled.production`). Each engine runs twice, unobserved
(the fast paths) and observed (with a poll observer). For each call, the harness compares these
observables exactly, in this order (`ObservationFields`, `tests/differential/README.md`):

- `thrown`, the exception the call threw, and `outcome`, its results or trap (NaN bits compared);
- `steps`, the steps charged, `polls`, the polls of each site, and `collections`, the collections completed;
- `memoryHashes`, a digest of every memory, then `globals` and `tables`;
- `growth`, the refused grows, and then the live exceptions, dropped segments, the stack values still
  charged, and the calls into the recording host.

The first difference is a finding. It also checks the instantiation, and a generated module that does not
validate is a finding against the generator (participant `generator`, field `validation`).

*One module per input.* The target instantiates one generated module per store, whose imports are the
recording host's functions, so no call it makes crosses into another instance. The calls that do are the next
target's.

*Lanes.* A lane is an execution mode, and how its modules are generated (`DifferentialLanes`). Both are
active. Lane 1, `deterministic`, generates with `NanPolicy::Raw`, in the harness's mode or the compiled one (the
seed's high half picks), and compares every observable exactly. Lane 2, `production`, where the compiled engine
leaves a NaN as the CPU made it, generates in the compiled mode with `NanPolicy::Canonicalize`, and so compares
exactly too. The generated corpus keeps the same contract: lane 2 replays each seed's canonical twin
(`<seed>.canonical.wasm`: the module with each NaN result canonicalized, nothing else changed), never the raw
module, which lane 1 replays with its signalling NaNs, because a CPU-made NaN is any
arithmetic NaN by the text, and once its bits reach an integer (a reinterpret, an `extract_lane`, a `bitmask`)
the [2026-12-09 ruling](design/rulings/p5b/2026-12-09-lane-2-vector-nan-lanes-need-a-canonical-reference.md)
compares that integer exactly, so a right difference would read as a finding (`tests/differential/README.md`).
On any other module, a spec binary or a regression recorded `arbitrary`, lane 2 tolerates a difference solely
in NaN-valued float results, globals and memory words (`Comparison.hpp`'s `LaneRules`); a vector result or global only in lanes that
are NaNs on both sides, and a canonical NaN (of either sign) in the reference's, under the f32x4 or the f64x2 view:
an integer lane that only reads as a NaN is compared exactly. `NanPolicy::Canonicalize` covers vectors too: a
vector operation that may make a NaN is canonicalized at once, in its own lanes' view. A relaxed SIMD operator
may give any of a few results, which `numerics/RelaxedResults.hpp` numbers, each with the parameter of the
wg-3.0 text it is a result of and its value, or none. The text's deterministic profile is
`RelaxedChoicePolicy::deterministic()`, every parameter at 0 (unfused `madd`, saturating signed dot products):
numerics' kernels compute it, so the interpreter does in both modes and the reference does by default, and lane 1
compares them exactly. Choice 0 is the spec's reference interpreter's and Wasmtime's deterministic profile
(`RelaxedChoicePolicy::wasmtimeDeterministic()`), and `checkNormative()` holds a production policy to results of
the text, each parameter at one value. Lane 2 compares a production lowering on any operands against the reference
at that lowering's choices (`referenceParticipant(RelaxedChoicePolicy)`, once compiled code has relaxed rows),
and `RelaxedOperands::Unambiguous` generates only operands every choice agrees on, for a participant whose
choices are not Isoline's. A compiled participant that refuses a
feature it defers makes a run `Inconclusive`, never a pass of a finding. `ISOLINE_FUZZ_LANE=deterministic` or
`ISOLINE_FUZZ_LANE=production` runs that one lane; unset, every active lane runs. The fuzzer's first line says
which.

**`isoline_differential_linked_fuzzer`.** The differential target on two linked modules, whose calls cross
instances: see [Linked pairs](#linked-pairs).

**`isoline_load_fuzzer`.** It loads each input as a binary module with every feature, and lowers what
validates for the switch dispatch within a small compile budget. A crash (or an ASan report) is a finding. So
is a lowering past one of linear lowering's published bounds: the arena's peak within its budget, the budget
the only refusal, each function's code within `codeBoundWords()`, and the work within its bound per body unit.
A lowering that is not linear in its input shows as a timeout, or as memory past the RSS limit.

**`isoline_text_fuzzer`.** It compiles each input as the WebAssembly text format, and gives what compiles to
the load target. A crash in the text reader is a finding, and so is a broken lowering bound. A reader that is
not linear in its source shows as a timeout.

**`isoline_compile_fuzzer`.** Its first byte is a set of flags: bit 0 takes the rest as a raw module, else as
the generator's entropy (within the compiled engine's features); bit 1 compiles for Deterministic mode; bit 2
with every CPU feature; bit 3 generates with canonicalized NaNs; bit 4 compiles for arm64 rather than x86-64. It compiles through the compiler alone, so it
fuzzes on every host. A crash or an assertion is a finding, and so is a generated module the compiler refuses,
or a raw one refused for a compiler bug (`RawCompileFindings`). A compile past the RSS limit or the timeout is
one too.

**`isoline_disassembler_fuzzer`.** It decodes each input as x86-64 machine code from every offset, and dumps it
as one function's assembly: the disassembler meets truncated and hostile bytes in a dump of any code. A read
past the bytes is AddressSanitizer's finding; an instruction longer than its bytes or 15, or one without a text,
is the target's.

### Linked pairs

`isoline_differential_linked_fuzzer` compares what the differential target compares, by the same code
(`DifferentialEntry.hpp`) with the same lanes, row flags and environment, but each input generates two modules
(`generateLinkedPair()`): a provider, and a consumer that imports some of the provider's functions and its table
beside the host's functions. Every engine instantiates both in one store, the provider first, and binds the
consumer's imports to it by name. Then it calls the exports of both, and what is compared holds both instances'
memories, globals and tables. A callee's context load and a caller's reload after a call into another instance
are thereby fuzzed (P5b Decision D7).

The consumer reaches the provider by each of `call`, `call_indirect`, `call_ref`, `return_call`,
`return_call_indirect` and `return_call_ref`. Some consumers write functions of their own into the provider's
table, so that the provider's `call_indirect` calls back into the consumer that waits for it.
`differential::Crossings` counts the calls that cross while a pair runs, and `FuzzRegressions.linkedInputsCross`
holds the committed inputs to all six forms and to a call back.

It is a target of its own so that no input of the differential target changes its meaning. Its rows in the
table are `differential-linked` and `differential-linked-production`. An input is an argument seed of 8 bytes,
then 2 bytes that split the rest between the two modules. Each module gets half of the differential target's
extra functions and globals, since the time one input may take bounds them.

*A finding is its one input*: both modules are generated from it, so nothing can drift apart. Reproduce it by
running the file through the target in any build. `isoline-fuzz-module` writes no pair: it reads its input as
the differential target does.

What it does not reach:

- A call back into a waiting instance from within an invocation that a host function nested: 4'000 generated pairs
  made none. The hand-written pair of `Differential.linkedModulesAgree` makes one.
- GC modules: they import no host functions, so the target refuses `-isoline_features=gc`.
- Guard pages: there is no guard-page build of it.

Beside it, the property test `Differential.crossInstanceTailCallsAgree` (`tests/differential/CrossInstance.cpp`)
runs random pairs whose every callee and caller reads its own instance's global and memory, by the tail-call forms
and `call_ref`. Its seed count is a row of `SeedCountTable`, which `ISOLINE_CROSS_INSTANCE_SEEDS` names: `unit`
(48 pairs) in the unit run, `differential` (2'000) in the `isoline_differential_cross_instance` entry of the
`differential` label, which CI's differential job and the nightly run.

### The object loader's target

**`isoline_object_fuzzer`** is not among the tools above: it has the component targets' mains and no row in
`FuzzTools`. It fuzzes the loader of a precompiled object (spec D5, D7), in modes picked by an input's first
byte; the rest of the input is that mode's. Each mode is a row of `objectModes()` in
`tests/fuzz/ObjectFuzzTargets.cpp`, so adding one is adding a row.

| Byte | Mode | What it does with the rest |
|---|---|---|
| 0 | `verify-object` | `verifyObject()` under a fixed key: the path before the MAC, which reads fixed offsets only. A mutated seed fails the MAC, so this mode finds the reads that come before it; an object that does verify must not be torn and must fit its limits |
| 1 | `load-precompiled` | The rest as an envelope (`acceptFromTrustedChannel()`, no MAC) whose identity is spliced to the compiled engine's own (the build identity is the running build's by sealing), re-sealed with the fixed key and loaded through the `loadPrecompiled()` overloads on a recording, non-executing code memory (a MAC-valid object's instructions are trusted, D5; the fuzzer copies them and never runs them). The object is loaded through one of the two overloads (alternating with a bit of the input), after the sealed view and the parsed view of the re-sealed object are compared field by field. An input whose re-sealing would exceed the object limits is no object here. A host that runs no compiled code does nothing here. Oracles: the two views agree, a refusal seals nothing, a load seals |
| 2 | `decode-payload` | `decodePayload()` as a payload alone, then `checkStructure()` of what decodes, against a fixed validated module (the first of `Modules`) |

The seeds are not committed. `tests/fuzz/make-object-corpus.py` writes them into `out/corpus/object/`, from two
sources, both sealed under `cache::testing::fixedSealingKey()`, which is the fuzzer's key:

- `isoline-object-seeds`: the sealed objects (mode 0) and bare payloads (mode 2) of three sample modules, for
  x86-64 **and** arm64 System V in Deterministic mode (the compiler cross-compiles either on any host, so the
  arm64 seeds need no cross tree), and, on a host that runs compiled code, the engine's own envelopes (mode 1).
  Mode 2 decodes every payload under both architectures' configurations.
- `isoline_spec_runner --write-objects`: the objects of thirteen spec files' modules, each written as a mode-0 and
  a mode-1 input. (Built by `clang-fuzz`; left out with a notice when the runner is absent.)

`isoline-object-seeds stats <path>...` runs mode 1 on the mode-1 files of a corpus and prints how far they got:
refused as no object, refused by `loadPrecompiled()`, loaded, and how many reached `checkStructure()`, with the refusals counted by reason (named by `PrecompiledRefusalTable`).

The target ships libFuzzer's custom mutator (`ObjectFuzzerMutator.cpp`, `mutateObjectInput()`): a mode-1 input that is
an envelope keeps its envelope and has one payload section's body mutated (the size is never larger unless the
mutation is one of the growing ones, and mostly unchanged, so counts and offsets still agree), or, one mutation in
four, the core module's bytes mutated with the source's and the payload's module hash recomputed, so that the loader
checks code against a module other than the one it was compiled from. It is sealed again under the fixed key, so the
mutant is still an object; a mutant that would seal beyond the object limits or the caller's size is mutated plainly
instead. One mutation in 16 is
a plain byte mutation of the whole input, which keeps the envelope parser covered; other modes are mutated as before.

```sh
cmake --build --preset clang-fuzz --target isoline_object_fuzzer isoline-object-seeds isoline_spec_runner
tests/fuzz/make-object-corpus.py out/clang-fuzz out/corpus/object
mkdir -p out/fuzz/object
out/clang-fuzz/tests/fuzz/isoline_object_fuzzer -max_total_time=60 -rss_limit_mb=4096 -max_len=1048576 \
    -timeout=10 -print_final_stats=1 out/fuzz/object tests/fuzz/regressions/object out/corpus/object
```

The CTest `object-fuzzer-smoke` (label `fuzz`, every `ISOLINE_FUZZING` preset: `clang-fuzz` and `clang-fuzz-asan`) is that run (in its own `fuzz/object-smoke` under the build tree, emptied before each run, so it starts from the seeds alone), and must exit 0. In every other
preset `isoline_object_fuzzer.replay` replays `tests/fuzz/regressions/object/` (empty until a finding
lands there) and the seed writer's objects (`isoline_object_fuzzer.seeds`), and fails if it replays nothing; a finding is committed there and becomes a unit test in the file of the task that owns the code.

## Building

The fuzz targets fuzz only in the two fuzz presets, which build with Clang:

```sh
cmake --preset clang-fuzz-asan && cmake --build --preset clang-fuzz-asan   # with ASan and UBSan
cmake --preset clang-fuzz && cmake --build --preset clang-fuzz             # optimized, several times faster
```

Both set `ISOLINE_FUZZING`. With it, every Isoline target and the core-cpp it is built with are instrumented for
coverage, and the three targets link libFuzzer's `main`. Use `clang-fuzz-asan` to find memory errors and
`clang-fuzz` to cover more inputs per hour; a campaign spends time in both.

In every other build, the three targets link `FuzzReplayMain.cpp` instead. That main does not fuzz: it runs
each file you name, and every file of each directory you name, and exits with 1 at the first finding. This is
how a finding replays in an ordinary build (`out/clang-asan/tests/fuzz/isoline_load_fuzzer crash-…`), and how
the unit run replays the committed inputs (`<target>.replay`).

**`isoline_threads_fuzzer`.** It splits each input as the differential target does: an 8-byte seed, then
entropy. From the entropy, `generateThreadsModule()` (`tests/fuzz/ThreadsGenerator.hpp`) builds a program of
one to four agents, each a store of its own that instantiates the same module and calls its `agent` export
with its index; the stores share one memory of one to four pages. The bodies race on it with plain accesses,
atomics (mostly aligned), `wait` and `notify`, and grows interleaved with accesses to the pages they add. Each
agent returns a digest of each kind of value it saw (`AgentResult`). The program runs on the reference
interpreter, on the interpreter under each dispatch and on the compiled engine under each CPU feature set the
host has (`threadsParticipants()`: on arm64 with LSE also without it), in each of three lanes
(`ThreadsLanes`):

- `t1` serializes the agents under the interleaving scheduler of the seed, whose clock is virtual, and
  compares everything exactly: each agent's trap and digests, its steps, the memory's pages and bytes. Its
  programs come in three shapes (the seed's high half picks): unrestricted, weighted to growing the memory
  while an agent is parked, and race-free.
- `t2` runs race-free programs on real threads, production code with no observer, and compares only what no
  schedule changes: the traps, the plain values, the memory. A race-free program keeps each agent's plain
  accesses in its own region, makes only commutative read-modify-writes on cells of one operation each, waits
  only in barriers whose timeout is infinite, and drops every schedule-dependent value. Where
  `ISOLINE_WASMTIME_THREADS_RUNNER` names Wasmtime's runner process (built in Release configurations only), it
  compares Wasmtime too. A runner killed (past its deadline and grace of CPU time, or past the wall-clock
  backstop) is run once more with four times that CPU budget, as `t2s` does with Wasmtime below
  (`stat::wasmtime_threads_runner_reruns` counts these reruns).
- `t2s` runs one agent with the unrestricted generator on production code, and compares everything exactly;
  where `ISOLINE_WASMTIME` names Wasmtime, its results and traps too. A Wasmtime process is judged by its CPU
  time (`ProcessRunner`, isoline#113): it is killed once it used its own 2 s timeout and a 3 s grace of CPU
  time, or once it took 12 s of wall time whatever it used (`ThreadsWasmtimeBackstop`, for a process blocked
  where no CPU time passes). A process killed is run once more with four times that CPU budget, as a stalled
  machine is the likelier cause, and that run's answer is compared; killed again, it is a finding. The rerun
  gets more CPU time, not more wall time: the same 12 s backstop bounds it. The final statistics count these
  reruns as `stat::wasmtime_oracle_reruns`.

The target takes `-timeout=30`, not the other targets' 10, so that a blocked Wasmtime and its rerun (12 s
each) end before libFuzzer's timeout does. The bound is per lane: with `ISOLINE_FUZZ_LANE` unset, `t2` and
`t2s` each run Wasmtime on the same input, and an input that is starved but ends may take that twice.

Each engine's run of an input has a guard (`ThreadsGuard`, `tests/differential/ThreadsRunner.hpp`), so that a
hang names the engine instead of ending in libFuzzer's anonymous timeout: 2 s of CPU time of the threads the run
started for its agents (`ThreadsCpuClock`), which only their work spends, for a run that spins, and 25 s of the
wall clock for a run blocked where no CPU time passes (an
agent waiting forever for a wake-up that was lost). A run past its budget runs once more with four times it
(`RunFailureRows`), as the kernel's work for the agents' threads counts too and a loaded machine short of memory
can charge them seconds of it that are no engine's; a spinning engine strikes the rerun too, and the final
statistics count these reruns as `stat::threads_engine_reruns`. A run a guard ends for good is that engine's hang (`failure`, `a
hang: …`), the reference's too, and nothing of it is compared, as where the guard cut the agents off is the
machine's to decide. A machine that starves the process stretches every run on the wall clock without its
spending more CPU time: under `SCHED_IDLE`, P21b's local campaign saw runs of a few milliseconds take up to
19 s, which the 2 s wall-clock deadline the guard was until then cut off and compared, as a divergence in
`failure` or, both runs cut off, in `memoryDigest`.

`ISOLINE_FUZZ_LANE=t1`, `t2` or `t2s`, or its row's `-isoline_lane=t1`, runs that one lane; unset, every lane runs. Why the lanes compare what
they do, and the memory model they hold the engines to, is in [threads.md](threads.md#determinism-and-the-lanes).

A run of `t1` in `clang-fuzz-asan` longer than a few minutes takes `ASAN_OPTIONS=malloc_context_size=8`, as
`fuzz.yml` gives it. ASan keeps every allocation stack it records, and under the interleaving scheduler the
scheduler allocates with compiled code, at an address new for every module, within 12 frames: at ASan's default
depth a process passes 2 GB after some two hours.

## The fuzz-target table

Every fuzz target, and every way it is run, is a row of `tests/fuzz/targets.txt` (P15a D1). A row names a run
configuration: its target, the lane, the engines a differential target compares, the generator's feature set, the
hosts and build kinds it runs in, its libFuzzer limits and, for a milestone's campaign, its budget. Several rows
may share a target, which CMake builds once (`tests/fuzz/FuzzTargets.cmake`); the file's header says what each
column holds. Two smaller tables go with it: `scripts/build-kinds.txt`, each build kind's preset and how it caps a
process (P15a D2: 12 GiB of address space without a sanitizer, the sanitizer's RSS limit with one, as the capped
unit tests), and `tests/fuzz/campaign-policy.txt`, how a campaign credits its hours (D3).

`scripts/fuzz-tables.py` reads the three and refuses an unknown value by name; `scripts/fuzz-tables.py check`
checks them. The workflows read the table through it: `fuzz-tables.py runs --host $(uname -m)` prints the runs
`fuzz.yml` fuzzes, every row whose `smoke` column is `run` for CI's smoke run, or the rows its `runs` input names
for a campaign. Two lints (label `lint`) hold the tables against what they describe: `tests/fuzz/targets_test.py`
(every harness has a row, the rows of one target agree on how it is built, the guard-page rows run unsanitized and
leave the faults to Isoline, the M-Contour rows compare one engine pair each, the table agrees with
`FuzzTools.hpp` and with the build presets) and `scripts/build-kinds_test.py`.

A differential row's `participants`, `lane` and `feature-set` reach its target as flags of its command line,
which libFuzzer warns about, ignores, and passes on to the children of `-fork`; the target reads them at
initialization (`tests/fuzz/FuzzRowOptions.hpp`), and so does its replay main, so that a finding replays as its row
ran it:

- `-isoline_participants=reference,interpreter` compares the reference interpreter with the interpreter under each
  dispatch alone; `debug-code` is the interpreter's debug code under each dispatch, its states before the
  instructions compared too; `compiled-explicit` is the compiled engine with explicit bounds checks, `compiled-guard` the
  compiled engine on guard pages (which brings its exact peer, `compiled-explicit`, that it is compared with bit for
  bit), `compiled-typed` the compiled engine called by its typed entries, and `every` every engine of the target, as without the flag. The reference comes first.
- `-isoline_lane=deterministic|production` runs that lane alone, as `ISOLINE_FUZZ_LANE` does (when both are given,
  they must agree).
- `-isoline_features=m-contour` generates every module within the compiled engine's features
  (`GeneratorMode::Compiled`), which every engine runs; `full`, the default, each lane's own generator modes.

An unknown value, or a participant the build or host cannot run (the compiled engine on a host without a code
generator, guard pages under a sanitizer or outside the guard-page target), refuses the run at initialization,
naming it: a row never runs with fewer engines than it names. Every other target refuses the flags.

`isoline_canary_crash_fuzzer` (`CanaryCrashFuzzer.cpp`, row `canary`) is no campaign's: it crashes on an input that
starts with `ISOLINE-CANARY-1` (`tests/fuzz/seeds/canary/marker`), printing the marker in hex and in Base64 as
libFuzzer prints a short input, so that the campaign workflow's custody check (P15a Task 4) always has a crash to
look for in what a run leaves. Its replay passes when it reports the marker.

`isoline_wit_reader_fuzzer` and `isoline_wit_generator_fuzzer` (rows `wit-reader`, `wit-generator`; P14a Task 20)
read each input as one WIT file, one package, and resolve it with no `@unstable` feature (`WitFuzzTargets.hpp`).
The reader's target holds a refusal to the input's file and a position within it, and finds every world and
interface by its qualified name; the generator's generates the bindings of every world twice, and holds the two to
each other and their paths to a sorted, unique list. They share the component targets' mains and their seeds: the
vendored WIT, the wit-parser corpus, and what campaigns added (`tests/fuzz/seeds/wit_reader/`). The first 200 corpus
files that resolve are also generated at build time and compiled as one translation unit under `-Werror`
(`Generator.generatedCodeAlwaysCompiles`, `WriteWitBindingBatch.cpp`).

Four targets read what a debugger reads of a guest (`DebugFuzzTargets.hpp`), and share the component targets' mains.
`isoline_dwarf_fuzzer` (row `dwarf`) takes the debug sections of each input, a Wasm module that need not be whole, and
reads every unit, entry, attribute, line table and range, and evaluates every expression. `isoline_symbols_fuzzer`
(row `symbols`) takes the same input and asks `DwarfSymbols` for its files, lines, functions, stacks, steps and
variables, for some inputs under small limits; each place must be one to stop at, each text UTF-8, a value that was
written one that can be written again, and the memory kept within its budget. It also looks up the names of the shown
variables, of the enumerators they are and of some that may not be there, asks each value for its number, its string, its
address and single children, and evaluates expressions over them. The code is what the input has before its
debug information; an input that does not begin with a module's first four bytes, or whose code does not load, is asked
about the code of a debug guest instead, which its first byte chooses. Bytes 4 to 7 are the seed of the questions and
of the guest's memory, whose words lead along chains and trees, or anywhere, so that the formatters have containers to
walk over; an ordinary module's four bytes there mean one memory of each kind. The seeds of both are the debug guests
(`tests/debug-guests/`). `-max_len` leaves all whole but `containers-o0-v4`, in whose place `library-o0-v4` and
`kinds-o0-v4` have a type for each kind of formatter rule. CI's smoke run fuzzes these two rows. `isoline_json_fuzzer` (row `json`)
reads each input as JSON, and reads what it writes of it again; `isoline_formatter_rules_fuzzer` (row
`formatter-rules`) reads each as a file of formatter rules, and where a byte 0 and an input of `symbols` follow shows its
variables by them. An error of either must be at a place of its text. `MutatedGuests.everyQuestionHasAnAnswer`, a unit
test, asks the same of guests with some 2,000 changes, the same ones each time.

`isoline_wasi_http_fields_fuzzer` (row `wasi-http-fields`; P14b Task 19) runs each input as a program of wasi:http
`fields` operations and of the requests that take fields as their headers and hand out immutable children
(`WasiHttpFieldsFuzzer.cpp`), against a model written apart from the host: RFC 9110's name and value syntax, WASI's
forbidden names, and the section's byte, line and entry limits, set small so that short programs reach each. After
every operation each handle's entries must be the model's; so no CR, LF or NUL is ever accepted, an immutable child
never changes, the limits hold, and a child keeps its entries once its parent is dropped. Its seeds are short
programs that reach each refusal (`tests/fuzz/seeds/wasi_http_fields/`).

`isoline_expression_fuzzer` (row `expression`; issue #17) reads each input as an expression that a debugger's client
evaluates (`symbols/Expression.hpp`, `ExpressionFuzzer.cpp`). A refusal's place must be within the text, and its words
valid UTF-8 without control characters; a tree must keep its order and its depth, and read again with parentheses
around every operation it must be the same expression. The same input is read as one that a brace ends, as in a log
message. Its seeds are `tests/fuzz/seeds/expression/`.

`isoline_c_api_sequence_fuzzer` (row `c-api-sequence`; P17a Task 18) runs each input as a script of at most 256 calls
of the C API (`CApiSequenceFuzzer.cpp`), one row of `CApiOperationRows.hpp` per family of entry, its arguments chosen
among hostile ones: NULLs, handles of another store or of a deleted one, sizes that lie about the data behind them,
nonzero reserved bytes, unknown option keys, and calls from inside a host function on the store that runs it. It
links `isoline_c_static`, so its fail handler is the library's: a precondition of the C++ code reached from C is a
finding (named before the abort), as are a crash and a leak; a refusal is not. The script never uses a handle after
its own `_delete()`, which the C API leaves undefined. Adding an entry point to it is adding a row; its inputs
(`tests/fuzz/regressions/c_api_sequence/`) reach each refusal, a deleted store's function called among them.

Adding a target is adding its source and a row; adding a run of a target is adding a row. The M-Contour rows
(milestone `m-contour`, one engine pair and one lane each, 50 CPU-hours per row: 100 per engine pair, spec §2) are
the gate P9 waits for; they are no smoke rows, as the every-engine rows the smoke run fuzzes compare what they do.

## Seeds and committed inputs

A run starts from directories of inputs. libFuzzer adds what it finds to the first one, its corpus, and only
reads the others.

- `tests/fuzz/regressions/<target>/` holds the committed inputs: seeds and every minimised finding. Start every
  run from it. `FuzzRegressions.everyInputPasses` replays them all in the unit run.
- `isoline-fuzz-seeds` writes generated seeds. For `load`, these are linear lowering's hostile shapes scaled
  down, plus generated modules. For `text`, they are generated modules in the text format. The last operand is
  the target's `-max_len`, and a longer seed is an error, which keeps the seeds and the runs in step:

  ```sh
  out/clang-fuzz-asan/tests/fuzz/isoline-fuzz-seeds load out/fuzz/seeds/load 262144
  out/clang-fuzz-asan/tests/fuzz/isoline-fuzz-seeds text out/fuzz/seeds/text 262144
  ```

  The differential and threads targets need no seeds: any bytes generate a module.
- `isoline-fuzz-module <input> <directory> [deterministic|production [explicit|guard-pages]]` writes the
  module a differential input generates in the lane for the engine set (the guard-page target's:
  `guard-pages`), as `<directory>/<seed>.wasm`. That is the form of `tests/differential/regressions/`, which
  `isoline-differential-replay <module> <seed>` replays (`--engines guard-pages` for a guard-page finding,
  within the limits the fuzzer ran it with) and `CorpusReplay.everyRegressionAgrees` keeps checking. It never
  overwrites a file. Minimize a finding with `tests/fuzz/shrink-predicate.py` (its docstring has the command
  line; `ISOLINE_ENGINES=guard-pages` for a guard-page finding).

### Dictionaries

A target that reads a format starts with its words: a row's `dictionary` column names a file of
`tests/fuzz/dictionaries/`, which `fuzz.yml`, a campaign and the OSS-Fuzz build give libFuzzer as `-dict`.

| Dictionary | Words | Rows |
|---|---|---|
| `wasm-binary` | The preambles of a module and a component, the section ids and every opcode | `load`, `compile`, `component-decode` |
| `wasm-text` | The text format's keywords and instructions | `text` |
| `component-text` | Those and the component model's keywords | `component-text` |
| `wit` | WIT's keywords and punctuation | `wit-reader`, `wit-generator` |

`scripts/make-fuzz-dictionaries.py` writes them from the tables the readers themselves use (`Opcodes.def`,
`Keywords.hpp` and their like), so nothing in them is typed by hand. After a change to such a table, run it and commit
what it writes: the lint `fuzz-dictionaries-current` fails until then.

### Where a run's files go

`out/` is never committed. Use this layout:

| Path | What |
|---|---|
| `out/fuzz/<target>/` | The run's corpus, which grows as it finds coverage; keep it between runs to resume |
| `out/fuzz/seeds/<target>/` | Generated seeds |
| `out/corpus/object/` | The object target's seeds (`tests/fuzz/make-object-corpus.py`) |
| `out/fuzz/<target>-findings/` | `-artifact_prefix`: where libFuzzer writes `crash-`, `timeout-`, `oom-` and `slow-unit-` files |

## A smoke run

A minute per target, to see that a build fuzzes. It is allowed at any hour:

```sh
B=out/clang-fuzz-asan/tests/fuzz
mkdir -p out/fuzz/differential out/fuzz/load out/fuzz/text
$B/isoline_differential_fuzzer -max_total_time=60 -max_len=8192 -timeout=10 -print_final_stats=1 \
    out/fuzz/differential tests/fuzz/regressions/differential
$B/isoline_load_fuzzer -max_total_time=60 -max_len=262144 -timeout=10 -print_final_stats=1 \
    out/fuzz/load tests/fuzz/regressions/load out/fuzz/seeds/load
$B/isoline_text_fuzzer -max_total_time=60 -max_len=262144 -timeout=10 -print_final_stats=1 \
    out/fuzz/text tests/fuzz/regressions/text out/fuzz/seeds/text
```

Each threads lane has a smoke CTest in a `clang-fuzz-asan` (or `clang-fuzz`) tree, label `fuzz-smoke`, which no
test preset selects; `ISOLINE_FUZZ_SMOKE_SECONDS` (60 by default) is each run's length:

```sh
ctest --test-dir out/clang-fuzz-asan -L fuzz-smoke --output-on-failure
```

Ctrl+C (SIGINT) or SIGTERM stops a run at any time with exit status 72, and with libFuzzer's final statistics
when `-print_final_stats=1` is given. The stop waits for the input that runs to end, which is at most
`-timeout` seconds: give `-timeout` always, as libFuzzer's default is 1200 s. A second Ctrl+C stops the run at
once, without the statistics. There is one short window in which this does not hold: from the start until the
first input runs, while libFuzzer reads the names of the corpus directories' files, libFuzzer's own signal
handler is in place (`LibFuzzerMain.cpp` says why), and a stop there can still hang the run until SIGKILL.

## A campaign

Before a change to an engine or the generator is merged, a local campaign meets these budgets with no open
finding. They are the project's policy:

| Lane | Budget |
|---|---|
| Differential, each active lane (today: `deterministic`) | ≥ 8 CPU-hours, of which ≥ 2 under `clang-fuzz-asan` |
| Threads, each lane (`t1`, `t2`, `t2s`) | P21a's campaign: ≥ 100 CPU-hours each for `t1` and for `t2`/`t2s` against Wasmtime, plus 25 of `t2` under `clang-tsan` |
| Load | 1 CPU-hour |
| Text | none beyond CI's smoke run |

Before Isoline replaces the runtime Contour ships, the bar is 100 CPU-hours per pair of engines.

A CPU-hour is one core for an hour, so `-fork=8` for an hour is 8 of them. Check the clock first: a campaign
must end by 22:00.

```sh
B=out/clang-fuzz/tests/fuzz
mkdir -p out/fuzz/differential out/fuzz/differential-findings
ISOLINE_FUZZ_LANE=deterministic nice -n 19 $B/isoline_differential_fuzzer -fork=8 -max_total_time=3600 \
    -rss_limit_mb=2048 -timeout=10 -max_len=8192 -print_final_stats=1 \
    -artifact_prefix=out/fuzz/differential-findings/ out/fuzz/differential tests/fuzz/regressions/differential
```

Run 2 of the 8 hours with `out/clang-fuzz-asan` in place of `out/clang-fuzz`. Note the hours and the corpus
sizes where the change is reviewed.

CI's `linux-clang-fuzz-smoke` job (`.github/workflows/fuzz.yml`) runs each target and active lane for five minutes
under `clang-fuzz-asan`, on x86-64 and on arm64, where the differential target's compiled participant is arm64's
code. A campaign on a CI runner dispatches the same workflow with hours per process and several processes per run,
sharing each run's corpus: `gh workflow run fuzz.yml -f runner=ubuntu-24.04-arm -f runs=differential -f
seconds=7200 -f processes=4` is eight CPU-hours of lane 1 on arm64's four cores, and
`runs=differential-production` the same of lane 2; `differential-guard` and `differential-guard-production` are
the guard-page target's lanes, on either architecture, without a sanitizer (spec §7); `threads-t1`, `threads-t2`
and `threads-t2s` the threads target's, with the pinned Wasmtime as `t2s`'s oracle: one row each of the fuzz-target
table ([below](#the-fuzz-target-table)), under `clang-fuzz-asan`, `-max_len=4096`, the row's lane passed as `ISOLINE_FUZZ_LANE`, each with a
corpus of its own and the `threads` seeds and regressions. The 25 CPU-hours of `t2` under ThreadSanitizer that
P21a's campaign asks for are no row of it. A push of a branch `fuzz/<anything>/<run>` starts the same campaign, on
arm64, before the workflow reaches the default branch, where a dispatch needs it: `git push origin
HEAD:fuzz/p6/differential-guard` is eight CPU-hours of that run.

A dispatched campaign can force an x86-64 tier with `-f cap=<cap>`: every process of the job runs under
`ISOLINE_CPU_FEATURE_CAP`, a row of `CpuFeatureCapTable` (`baseline`, `ssse3`, `sse4.1`, `sse4.2`, `avx2`, `avx512`,
`avx512-full`; `src/isoline/execution/CpuFeatureCap.hpp`), and selects its code by the CPU within that cap; `none`,
the default, runs the runner's own CPU. The fuzz presets build with `ISOLINE_TESTING`, so their trees read the cap.
A cap only masks features, so on a CPU below it the probe would quietly report the CPU's own tier. Before it fuzzes,
the job therefore runs `isoline-fuzz-cpu` (`tests/fuzz/CheckCpuCap.cpp`), which prints the CPU's features, the
highest cap they reach, the cap and the features in force, and fails the job when the cap is above the CPU (`avx512`
on a runner without AVX-512), is an x86-64 tier on arm64, or is not in force. What it prints goes into the log, the
job's summary and the artifact (`cpu.txt`), whose name ends in `-cap-<cap>`: the campaign's record counts its hours
by tier from them. P5b's D21 and D27 split lane 1's 100 CPU-hours into 40 at AVX-512, 30 at AVX2, 15 at SSE4.1 and
15 at SSE2, and lane 2's into 50 at AVX-512 and 50 at AVX2. Lane 1's 15 hours at SSE4.1, for instance, are one run of
`gh workflow run fuzz.yml -f runner=ubuntu-24.04 -f runs=differential -f seconds=13500 -f processes=4 -f cap=sse4.1`
(4 × 13'500 s); `baseline` is SSE2, and `avx512-full` the AVX-512 tier. Hosted
x86-64 runners mostly lack AVX-512, so a run capped there at `avx512` or `avx512-full` fails at the check on most of
them rather than counting AVX2 hours as AVX-512 ones.

- **`-fork=N`, not `-jobs`.** `-fork=N` fuzzes in N child processes, shares one corpus, and stops them all on
  Ctrl+C. `-jobs=J -workers=W` runs J separate runs, W at a time, each with its own log (`fuzz-<n>.log` in the
  working directory). Its parent ignores Ctrl+C while a job runs, so a job that Ctrl+C stops is replaced by the
  next one while jobs remain. With `-jobs` greater than `-workers`, stop it with SIGTERM to the parent and then
  to its children.
- **Resuming.** Point a new run at the same corpus directory: it starts where the last one stopped.
- **Minimising the corpus.** `-merge=1` keeps only the inputs that add coverage:
  `$B/isoline_load_fuzzer -merge=1 out/fuzz/load-min out/fuzz/load`, and then replace `out/fuzz/load` with
  `out/fuzz/load-min`.

## A milestone's campaign

A milestone's fuzzing gate (M-Contour's: at least 100 CPU-hours per engine pair with no open finding, spec §2) is
measured, not claimed. `scripts/fuzz-campaign.py` (P15a D3–D5) runs the rows of the fuzz-target table whose
`milestone` column names it, keeps a ledger of what they did, and says per row whether it is done. Its subcommands,
which its docstring lists in full, are the only way campaign hours are counted:

| Subcommand | What it does |
|---|---|
| `run --row R --build-kind K --hours H [--jobs J] [--deadline EPOCH]` | One `-fork=J` run (J ≤ 8) under `nice -n 19 ionice -c 3`, the kind's cap (`build-kinds.txt`) and, with `--scope user` or `system`, a systemd scope of J × `rss-mb` + headroom with no swap; `-ignore_crashes=1 -ignore_timeouts=1 -ignore_ooms=1`, so a finding does not stop it; with `--deadline`, it ends by that epoch second. Prints one counts line, and fails after it when the fuzzer executed nothing or ran for less than half the time asked. Refuses a row whose seed directory is missing |
| `merge --row R [--delta DIR]` | Replays the run's new corpus entries under `asan` (a guard row through its explicit-bounds peer row), 64 to a process and several processes at once, a failing batch halved until each failing entry failed alone; moves the failing ones to `artifacts/quarantine/`, counted on a `quarantine` line of their own before anything else can fail, merges the rest with `-merge=1` into the corpora checkout, and records the corpus size; past `corpus-limit-mb` it writes no delta and fails. Without `--delta` the checkout holds the entries, so it credits the job's hours |
| `measure --row R` | Records the size of the row's corpus, after the owner minimized one past its limit |
| `ingest FILE... --deltas DIR...` | Appends campaign jobs' counts to the ledger (only `run`, `quarantine`, `merge`, `checkpoint` and `replay` records; a file with any other or invalid line is refused whole; a line already in the ledger is skipped) and their corpus deltas to the corpora (a row's one after another, in the order of their paths, up to the first that would pass `corpus-limit-mb`; the size recorded is the one with all of them); credits the hours of each job whose merge line's delta went in; with `--annotate`, warns of each row that awaits triage, counts alone; exits 1 when it refused anything |
| `checkpoint --row R --before DIR` | Replays the row's corpus of the corpora checkout `DIR`, a copy from before the hours measured, then the entries its merged corpus added, through the one `coverage` build (`clang-fuzz-coverage`), and records the branches of the first replay and of both together (`llvm-cov export -summary-only`): the row's edges before and after, never fewer after. Refuses a corpus that lost entries of `DIR`'s |
| `replay --row R --preset P` | The merged corpus and the row's regressions through one preset; `campaign-policy.txt`'s `replay-presets` must all be clean |
| `finding open` / `finding fix` | A finding by the SHA-256 of its minimized input and its size, or with `--security yes` by an HMAC-SHA-256 keyed by `ISOLINE_FUZZ_FINDING_KEY` and no size; `fix` needs that input committed in the row's directory under `tests/fuzz/regressions/` (its `inputs`, or its own `regressions` where it has one, as the GC rows' `differential-gc`) and names an existing unit test |
| `triage --row R --job RUN_ID [--finding SHA256]... [--duplicates N] [--dismissed N --reason WORD]` | What a job's findings, reports and quarantined entries came down to: findings already opened, by this row or another, N further inputs of those, and N false alarms; together they account for every artifact and quarantined entry the job counted. The reasons for a false alarm are `asan-quarantine` (only ASan's quarantine passed the RSS limit), `within-limits` (legal work that ends under a higher RSS limit) and `slow-runner` (legal work that only a slow or busy machine timed out); [Triage](#triage) says how to tell |
| `waive --row R --reference URL` | The owner's written plateau waiver: the URL of the line |
| `status [--json] [--milestone M] [--commit SHA]` | D4 per row, per engine pair and overall |

Runs on a workstation are local hours (`--host-kind local`, Linux: the wrappers are `nice`, `ionice`, `prlimit` and
`systemd-run`). `run` refuses an emulated host where it can tell: under qemu-user, by the executable the kernel
reports for a child process. It cannot tell a wholly emulated machine from a real one, so do not run a campaign on
one. A run that has not ended ten minutes after its time is ended with its whole process group: its ledger line is
written, and it fails. An oracle row (`gc-wasmtime`) runs and replays only with `ISOLINE_WASMTIME`
naming the pinned Wasmtime, without which it would compare nothing. A row starts only with its seeds: `object`
(`build:object-seeds`) and `component-text` (`build:seeds/component_text`) name directories that building the fuzz
target does not write, and neither the driver nor the workflow builds them, so `run` refuses these rows until somebody
has put the directories under the tree's `tests/fuzz/`. Settle that before a 1.0 campaign; no M-Contour row names a
seed. Build the row's trees first, then, for instance:

```sh
cmake --preset clang-fuzz-asan && cmake --build --preset clang-fuzz-asan --target isoline_differential_fuzzer
mkdir -p out/fuzz && rm -rf out/fuzz/corpora-before
cp -r ~/.cache/isoline/isoline-fuzz-corpora out/fuzz/corpora-before  # what the checkpoint measures against
scripts/fuzz-campaign.py run --row interpreter-deterministic --build-kind asan --hours 1 --jobs 8
scripts/fuzz-campaign.py merge --row interpreter-deterministic
scripts/fuzz-campaign.py checkpoint --row interpreter-deterministic --before out/fuzz/corpora-before
scripts/fuzz-campaign.py status
```

`--corpora` (or `ISOLINE_FUZZ_CORPORA`; by default `~/.cache/isoline/isoline-fuzz-corpora`) is a checkout of the
corpora repository: one directory per row, `ledger.jsonl` and `findings.jsonl`. It is public, so every line the driver
appends is checked against a schema of counts, names, commits and fingerprints; an input's bytes or a report's text
fit no field, and a count is a finite number below 2^53. Every `run`, `quarantine`, `merge`, `checkpoint`, `replay`,
`corpus` and `credit` line names the job that wrote it in `run_id` (`--run-id`, or `ISOLINE_FUZZ_RUN_ID`; the
workflow's is `<run id>-<attempt>-<job>`), so a counts line is ingested once however often `collect` runs. By default
it is a random `local-…` name that `out/fuzz/campaign/<row>/run-id` keeps beside the row's corpus, so a local `merge`
credits the runs of its own build tree and no other workstation's.

The `commit` of a `run`, `quarantine`, `merge`, `checkpoint` or `replay` line is the one its binary was built from:
the build tree records none, so the driver takes the commit `HEAD` named, by its reflog, when the binary was written.
After a pull without a rebuild, that is the old commit, and the driver says so. It refuses a binary older than the
checkout. It does not see uncommitted changes, so build from a clean tree, and commit a fix before building it.

**When a row is done** (D4). All of these hold:

1. **Hours.** The ledger's CPU-hours, from the children's `getrusage` (never processes × wall time), reach the
   required hours, and the `asan` ones the row's `asan-share` of them. A run's hours count once a `credit` line after it
   says that the corpora took what its job found (`merge` or `ingest` writes it); a failed merge, or a delta that was
   lost or refused, leaves them in `uncredited_cpu_hours`. An hour counts toward the one engine pair its
   row compares (`campaign-policy.txt`'s `hour-credit per-pair`); with `every-pair`, an owner's choice, an hour of a
   row of more engines counts toward each pair it holds in its lane and feature set.
2. **Plateau.** The checkpoints after the latest one at least a window (`checkpoint-percent` of the budget) before the
   last together added fewer than `plateau-edges` edges. Each measures its old and its new corpus with one build, so a
   change of master between two checkpoints adds and removes nothing. A checkpoint that did not start from the corpus
   its predecessor ended with (both name theirs by a digest), is no plateau: a checkpoint nobody took, or a corpus
   minimized since, starts the window anew. Until the row has plateaued, the required hours grow by
   `extension-percent` of the budget at a time, unless the owner waives the plateau in writing.
3. **No open finding** of the row, and **none untriaged**: a `run`, `quarantine` or `merge` line that counts findings,
   reports or quarantined entries blocks the row (`untriaged`) until a later `triage` line names its job. The row goes
   on fuzzing meanwhile. A finding of another row that the row's triage names is the row's own too, here and in 4 and 5:
   two rows that met one bug both wait for its fix. A `slow-unit-` file is no finding.
4. **Fixes covered.** The runs and checkpoints of the plateau window ran on commits that hold every fix commit.
5. **Clean replay** under each of `replay-presets`, after the last checkpoint, on a commit that holds every fix. A
   replay of no input is not clean.
6. **Corpus within its limit.** The row's latest corpus size (a `merge` or a `corpus` line) is at most
   `corpus-limit-mb`; past it, the blocker is `corpus-limit` until the owner minimizes the corpus and `measure`s it, and
   `matrix` plans no job for the row.

`status --json` is the contract P9 reads (schema 1; pre-1.0, so it may change, and P9 pins the Isoline commit it
reads). `--commit SHA` is done only if every fixed finding's fix commit is an ancestor of `SHA`:

```json
{"schema": 1, "milestone": "m-contour", "commit": "<sha>", "hour_credit": "per-pair", "done": false,
 "rows": [{"row": "interpreter-deterministic", "pair": "interpreter/reference@x86-64", "cpu_hours": 12.5,
           "uncredited_cpu_hours": 0.0, "budget": 50.0, "required_cpu_hours": 50.0,
           "asan_share": 25, "asan_cpu_hours": 12.5,
           "edges_last_window": null, "plateaued": false, "open_findings": 0,
           "untriaged_jobs": [], "fixes_covered": true,
           "clean_replay": false, "waived": false, "done": false, "blockers": ["hours", "plateau", "replay"]}],
 "pairs": [{"pair": "interpreter/reference@x86-64", "rows": ["interpreter-deterministic", "interpreter-production"],
            "cpu_hours": 12.5, "budget": 100.0, "done": false}]}
```

### On hosted runners

`.github/workflows/fuzz-campaign.yml` runs a milestone's campaign on GitHub's hosted runners, dispatched
(`gh workflow run fuzz-campaign.yml -f milestone=m-contour -f hours-per-job=5`) or nightly while a row of it is not
done. While `.github/fuzzing-recipients.txt` holds the committed placeholder, a scheduled run ends quietly; any other
fault in that file fails it. Its `matrix` job asks `fuzz-campaign.py matrix` for the jobs still needed: the canary,
then for each row that is not done, has no open finding and is within its corpus limit enough jobs of `hours-per-job`
hours on four cores for its missing hours and asan share (`ubuntu-24.04` for x86-64 rows, `ubuntu-24.04-arm` for arm64
ones), or one replay job where only the replay is missing. Before any of them, the short `deploy-key` job tries a push
with the corpora's deploy key that sends nothing (`--dry-run`); when that fails, no job after it starts. Each
`campaign` job first encrypts a probe to every recipient, so a mistyped key costs minutes, then builds what its entry
names, runs, merges and seals within 345 minutes: the fuzzer ends at a deadline that leaves `TAIL_MINUTES` (110) for
the merge, the seal and the upload, so a job asked for 5 hours fuzzes 235 minutes less its builds. The merge has 75 of
them, an estimate: its `-merge=1` pass executes the row's old corpus and the new entries in one process, at 15 to 40
inputs a second. One that runs out of time writes no `merge` line, so its job's hours do not count, and a corpus that
large does so every night: minimize it, or give the step more. What it quarantined is recorded all the same. Then one
`checkpoint` job per fuzzed row copies the corpora, ingests every shard's counts and delta into its own clone and
measures the row's corpus before and after with its one build, so its CPU-hours and edges are the whole run's, and
seals its logs and artifacts as a `campaign` job does;
`collect` appends the jobs' counts (the checkpoints after the runs) to the ledger and their corpus deltas to the
corpora and pushes both with the deploy key, rebasing and retrying up to five times when another milestone's run
pushed first (the JSON-lines files merge as a union); and `custody-check` runs last. A refused counts file or delta
fails `collect` after the push, so the rest of the run is kept; a row whose jobs left something to triage gets a
warning there, counts alone. A fuzzer that executed nothing, died early or had to be ended fails its job, whose bundle
is sealed and uploaded all the same. The jobs of one run start from the same corpora, so keep `hours-per-job` × 4 near
a checkpoint window (5 CPU-hours for a 50-hour row) when a row nears its plateau.

### Crash custody

A finding in a sandbox is a vulnerability until it is fixed, and the repository is public (spec §4). So:

- **Every fuzzer output stays on the runner** in `out/fuzz/campaign/<row>/{corpus,artifacts,logs}` and leaves it
  only inside one `age` bundle per job (`fuzz-campaign.py seal`), encrypted to `.github/fuzzing-recipients.txt`.
  `seal` refuses while that file names no real recipient, as the committed placeholder does.
- **Logs carry counts only.** The driver prints a counts line and never a line of fuzzer output; no campaign step
  traces its commands (`set -x` is refused by `tests/ci/fuzz_campaign_workflow_test.py`).
- **A corpus entry becomes public only after an ASan replay**, and the ledger and findings hold counts and SHA-256
  fingerprints only; a security finding's is keyed and has no size, so a tiny crasher cannot be brute-forced from it.
- **No credential where a fuzzed binary runs.** The `campaign` and `checkpoint` jobs check out without persisting the
  token; the deploy key is a secret of the `fuzz-corpora` environment, which only `deploy-key` and `collect` use, and
  neither runs a fuzzed binary; the key's file is removed on every path out of the step.
- **The custody check reads what GitHub stored**: every job's log of the run and every artifact. The canary
  (`isoline_canary_crash_fuzzer`) crashes on `ISOLINE-CANARY-1` in every run, and the check fails if that marker shows
  outside a `.age` file raw, in hex, as libFuzzer's `0x49,0x53,…` byte list or in Base64 at any alignment, if the
  canary found nothing or sealed no `canary.age`, or if it read fewer job logs than the plan's jobs (a check of nothing
  would pass). It cannot read the step summaries: GitHub's API does not serve them. So no step writes fuzzer output to
  one; `collect`'s summary is the `status` table, counts only.
- **A security finding** (one that touches a §4 anti-goal or corrupts memory from untrusted bytes) is fixed through
  a private advisory, never a public issue: decrypt its bundle locally (`age --decrypt -i <identity> <run>.age | tar
  -xz`), minimize it, and record only its fingerprint with `finding open --security yes`.

What the owner provides before the first campaign (#186's owner inputs): the public corpora repository (the
repository variable `ISOLINE_FUZZ_CORPORA_REPOSITORY`, by default `contour-terminal/isoline-fuzz-corpora`); the
environment `fuzz-corpora`, restricted to the `master` branch (Settings → Environments → Deployment branches), holding
a deploy key with write access to that repository alone (the environment secret `ISOLINE_FUZZ_CORPORA_DEPLOY_KEY`); one
or more age public keys in `.github/fuzzing-recipients.txt`; a finding key of their own for security fingerprints
(`ISOLINE_FUZZ_FINDING_KEY` where they run `finding`, never committed); whether `hour-credit` stays `per-pair`; and
any plateau waiver, as a written line whose URL `waive` records.

## Reading the output

These lines are from real runs. Each section shows what one fuzzer printed for a smoke run of 30 s under
`clang-fuzz-asan`, cut down to what is worth knowing. Paths are shortened.

### The start

```text
isoline_differential_fuzzer: comparing against the reference interpreter: every engine of the build in every active lane (deterministic and production), modules of feature set full
INFO: Running with entropic power schedule (0xFF, 100).
INFO: Seed: 4061222197
INFO: Loaded 1 modules   (71430 inline 8-bit counters): 71430 [0xea1d18, 0xeb341e),
INFO:        0 files found in out/fuzz/differential
INFO:        2 files found in tests/fuzz/regressions/differential
INFO: seed corpus: files: 2 min: 237b max: 256b total: 493b rss: 43Mb
#4 INITED cov: 4173 ft: 5304 corp: 2/493b exec/s: 0 rss: 102Mb
```

The first line is the harness's own, and only the differential fuzzer prints one: it names the lanes it
compares. Each report the harness prints starts with a line that names the tool, followed by indented detail
lines (see "A finding" below). Every other line is libFuzzer's:

- `Seed:` is libFuzzer's random seed; `-seed=<it>` repeats a run's choices.
- `Loaded 1 modules (N inline 8-bit counters)`: N is how many coverage points the build has.
- `files found` counts each input directory. An empty file is not counted, which is why the differential
  target counts 2 of its 3 committed inputs.
- `INITED` ends the start: every input of every directory has been run once.

### The status lines

```text
#11 NEW    cov: 4195 ft: 5835 corp: 4/934b lim: 256 exec/s: 0 rss: 159Mb L: 248/256 MS: 3 ChangeByte-ChangeASCIIInt-InsertRepeatedBytes-
#273 REDUCE cov: 2896 ft: 9515 corp: 132/1370Kb lim: 200029 exec/s: 0 rss: 160Mb L: 2420/200029 MS: 4 ChangeBinInt-InsertByte-ChangeBit-EraseBytes-
#4096 pulse  cov: 3119 ft: 10187 corp: 296/2239Kb lim: 200029 exec/s: 2048 rss: 341Mb
    NEW_FUNC[1/3]: 0x0000008cead8 in isoline::interpreter::Flow isoline::interpreter::accessMemory<(isoline::interpreter::OperationId)21>(…)
#56939 DONE   cov: 3487 ft: 11201 corp: 622/6683Kb lim: 200029 exec/s: 1836 rss: 420Mb
```

| Field | Meaning |
|---|---|
| `#N` | Inputs run so far |
| `INITED` | The starting inputs have all been run |
| `NEW` | This input reached new coverage and was added to the corpus (and written into the corpus directory) |
| `REDUCE` | A shorter input reaches the same coverage as one in the corpus, and replaces it |
| `pulse` | Nothing new; libFuzzer says it is alive, at each power of two inputs |
| `RELOAD` | It read inputs that other processes added to the corpus directory (`-fork`, `-jobs`) |
| `DONE` | The run reached `-max_total_time` or `-runs` |
| `cov:` | Coverage points reached so far: edges of the instrumented code |
| `ft:` | Features: libFuzzer's finer measure, which also counts how often an edge ran and the values compared. It grows when `cov:` does not, and is what decides `NEW` |
| `corp:` | Inputs in the corpus / their total size |
| `lim:` | The longest input libFuzzer makes for now; it grows up to `-max_len` |
| `exec/s:` | Inputs per second, over the whole run |
| `rss:` | The process's resident memory, in megabytes. Under ASan it grows with ASan's quarantine and is not a leak |
| `L: a/b` | This input's length / the longest in the corpus, in bytes |
| `MS: n ops` | The n mutations that made this input from a corpus input; `DE:` names a dictionary entry it used |
| `NEW_FUNC` | A function run for the first time, with its source line |

The differential target runs about 15 to 40 inputs per second under ASan and about 100 without it, depending
on what it generates. The load and text targets run about 2'000 under ASan. A run that drops far below that is
spending its time in a slow input, which the next `slow-unit-` file or timeout names.

### The end

```text
###### Recommended dictionary. ######
"\000\000\000\000\000\000\000\003" # Uses: 0
###### End of recommended dictionary. ######
Done 1311 runs in 31 second(s)
stat::number_of_executed_units: 1311
stat::average_exec_per_sec:     42
stat::new_units_added:          398
stat::slowest_unit_time_sec:    0
stat::peak_rss_mb:              602
```

The dictionary is byte strings libFuzzer found useful; `-dict=<file>` can feed them to the next run. The
`stat::` lines come with `-print_final_stats=1`: the inputs run, inputs per second, the inputs added to the
corpus, the slowest input in seconds, and the peak resident memory in megabytes. A stopped run prints
`==<pid>== libFuzzer: run interrupted; exiting` before them.

### Under `-fork`

The campaign command runs the fuzzer in child processes, and the parent prints a status line of its own as
each job ends. A run of 60 s with `-fork=2`, under `clang-fuzz`:

```text
INFO: -fork=2: fuzzing in separate process(s)
INFO: -fork=2: 2 seed inputs, starting to fuzz in /tmp/libFuzzerTemp.FuzzWithFork3814721.dir
#376: cov: 3801 ft: 4692 corp: 2 exec/s: 188 oom/timeout/crash: 0/0/0 time: 2s job: 1 dft_time: 0
#1241: cov: 5197 ft: 12292 corp: 128 exec/s: 288 oom/timeout/crash: 0/0/0 time: 3s job: 2 dft_time: 0
#4609: cov: 7521 ft: 19278 corp: 758 exec/s: 25 oom/timeout/crash: 0/0/0 time: 14s job: 5 dft_time: 0
#23306: cov: 9350 ft: 27247 corp: 2046 exec/s: 148 oom/timeout/crash: 0/0/0 time: 66s job: 13 dft_time: 0
INFO: fuzzed for 67 seconds, wrapping up soon
INFO: exiting: 0 time: 67s
```

| Field | Meaning |
|---|---|
| `#N:` | Inputs run so far, by every job together |
| `cov:`, `ft:` | Coverage points and features of the merged corpus, as above |
| `corp:` | Inputs in the merged corpus (a count, without their size) |
| `exec/s:` | Inputs per second of the job that just ended; a job that met a slow input shows a low one (25 above) |
| `oom/timeout/crash: a/b/c` | Out-of-memory, timeout and crash findings so far. The first finding ends the run, unless `-ignore_ooms=1`, `-ignore_timeouts=1` or `-ignore_crashes=1` keeps it going |
| `time:` | Seconds since the run started |
| `job:` | The number of the job that just ended. Each job fuzzes a sample of the corpus for a while, and its new inputs are merged back |
| `dft_time:` | Seconds spent on data-flow tracing, which these runs do not use: always 0 |

The children's own status lines do not reach the terminal, only the parent's, and the `NEW_FUNC` lines of what
each job reached. The parent prints no `stat::` lines; `INFO: exiting: <status> time: <seconds>` is its last
line. A finding is reported as it is without `-fork`, and its file lands in `-artifact_prefix` the same way.
After Ctrl+C the parent prints `libFuzzer: a child was interrupted; exiting` and `INFO: exiting: 72`.

### A finding

Every finding ends the same way: libFuzzer writes the input that found it to a file, names it, and exits with
a status that says what it found.

| Finding | libFuzzer prints | File | Exit status |
|---|---|---|---|
| A divergence or a broken bound (the harness traps) | `ERROR: libFuzzer: deadly signal` | `crash-<sha1>` | 77 |
| A memory error, undefined behaviour | `ERROR: AddressSanitizer: …` or `runtime error: …` | `crash-<sha1>` | 1 |
| One input past `-timeout` seconds | `ALARM: working on the last Unit for N seconds`, then `ERROR: libFuzzer: timeout after N seconds` | `timeout-<sha1>` | 70 |
| Memory past `-rss_limit_mb` | `ERROR: libFuzzer: out-of-memory (used: …; limit: …)` | `oom-<sha1>` | 71 |
| The slowest input so far, once past 10 s (`-report_slow_units`); not a finding | `Slowest unit: N s:` | `slow-unit-<sha1>` | — |

`<sha1>` is the SHA-1 of the input. The file goes where `-artifact_prefix` says, and into the working
directory without it; the line `Test unit written to <path>` names it.

A divergence, captured from a build whose reference interpreter was broken on purpose (it read a local holding
7 as 8):

```text
isoline_differential_fuzzer: DIVERGENCE: interpreter.switch (deterministic lane, unobserved) differs from the reference interpreter in thrown
  reference interpreter: f6: none
  interpreter.switch (deterministic lane, unobserved): f6: tag @0 payload []
isoline_differential_fuzzer: under libFuzzer, the "Test unit written to" line below names this input; `isoline-fuzz-module <that file> tests/differential/regressions` writes its module (docs/fuzzing.md, "Triage")
==3636756== ERROR: libFuzzer: deadly signal
    #4 0x0000004e6523 in LLVMFuzzerTestOneInput ../../tests/fuzz/LibFuzzerMain.cpp:112:9
    …
SUMMARY: libFuzzer: deadly signal
MS: 1 EraseBytes-; base unit: a920af8e4344fb76d2a297b05b5e7c73ecd0649f
0x1,0x0,0x0,0x0,0x0,0x0,0x0,0x0,0xff,0xff,…
artifact_prefix='out/fuzz/differential-findings/'; Test unit written to out/fuzz/differential-findings/crash-28450a88b1d398e2f3f6d813ce67ffbf14642d7e
Base64: AQAAAAAAAAD/////////////////////vr6+vr6+vr6+vr6+vr4AAAAAAAAAAPsAAAAAAAABKgAAAAAA…
```

The `DIVERGENCE` line names the engine that differs, its lane and its observation mode, and the observable it
differs in (here `thrown`). The next two lines give that observable's value on each side, after the export the
call was to (`f6`). The stack below is libFuzzer's and always ends in the trap; the harness's lines above it
are what matter. `MS:` and `base unit:` say which corpus input it was mutated from, and the input follows as
bytes and as Base64. The load and text targets print `BOUND BROKEN: …` in the same place, naming the bound.

A timeout, from the campaign of 2026-11-28:

```text
ALARM: working on the last Unit for 15 seconds
       and the timeout value is 10 (use -timeout=N to change)
artifact_prefix='…/artifacts/diff-det-asan-1-'; Test unit written to …/artifacts/diff-det-asan-1-timeout-ab3f916d1e3d31f13b79ef134eb033c71bced64e
==3310500== ERROR: libFuzzer: timeout after 15 seconds
    #17 0x000000873228 in isoline::interpreter::Invocation::appendLocals(…) ../../src/isoline/interpreter/Interpreter.cpp:1092:30
    #21 0x0000007b605c in isoline::runtime::Store::sweepExceptions(…)
    …
SUMMARY: libFuzzer: timeout
```

The stack shows where the input was when the alarm rang: here, sweeping exceptions.

An out-of-memory, from a load run with `-rss_limit_mb=200`:

```text
==3621791== ERROR: libFuzzer: out-of-memory (used: 344Mb; limit: 200Mb)
   To change the out-of-memory limit use -rss_limit_mb=<N>
Live Heap Allocations: 30841586 bytes in 4811 chunks; quarantined: 253734079 bytes in 36839 chunks; …
…
artifact_prefix='out/fuzz/oom-'; Test unit written to out/fuzz/oom-oom-da39a3ee5e6b4b0d3255bfef95601890afd80709
Base64:
SUMMARY: libFuzzer: out-of-memory
```

This one is no finding. The input is empty (`da39a3ee…` is the SHA-1 of nothing), and most of the memory is
ASan's quarantine, not live heap. An RSS check runs on a timer and blames whatever input runs at that moment.

## Triage

First reproduce the finding. Run the file through the target, under libFuzzer or in any other build:

```sh
out/clang-fuzz-asan/tests/fuzz/isoline_differential_fuzzer out/fuzz/differential-findings/crash-28450a88…
out/clang-asan/tests/fuzz/isoline_differential_fuzzer out/fuzz/differential-findings/crash-28450a88…
```

A file name instead of a directory runs that input once and exits. Then decide whose bug it is:

- **An engine bug.** A crash or sanitizer report in `src/isoline/`, a broken lowering bound, or a divergence
  in which the reference interpreter is right. For an import-free module, `isoline-differential-replay` and
  the Wasmtime oracle settle which side is right; otherwise, the specification does. The fix goes to the
  task that owns the code, with the finding as its regression test.
- **A generator bug.** A divergence of participant `generator` in `validation` means the generator built a
  module that does not validate. A crash in `tests/fuzz/ModuleGenerator.cpp` is the generator's too. Fix it in
  `ModuleGenerator.cpp`, and add the input to `tests/fuzz/regressions/differential/`.
- **A harness limit.** The differential target sizes each input's steps from the timeout and the build
  (`laneLimitsFor()` in `tests/differential/WorkBudget.hpp`): every call of every participant, in both
  observation modes, shares a quarter of `FuzzTimeoutSeconds` (10) at the plain build's measured speed, over
  the build's `BuildCosts` factor (ASan's is 8). The participants are the ones the runner is given and the
  references it adds to them, one per distinct set of relaxed SIMD choices that is not the first
  participant's (`addedReferenceChoices()`), so production compiled code, whose choices are its target's,
  costs its lane one more. `isoline-differential-replay` sizes its limits by the same function, from the same
  engine set. So a differential timeout is work that no step charges, a
  hang or a cost a poll does not account for, and a finding: fix the engine or the charge, not the budget.
  Work no step can charge, as compiling and lowering each function the module defines, is bounded in the
  generator instead: `budgetedFunctions()` caps the extra functions at what fits the same share on the
  slowest runner (`timeout-wide-functions-production.bin`), and `budgetedGcGlobals()` caps a GC module's extra
  globals (`GeneratorLimits::maxGcExtraGlobals`) at what fits it on the stress lane, whose collector walks every
  global at each of its collections (`StressGlobalMicroseconds`; P20b's campaign timed out on modules of 12,463
  to 32,766 of them).
  When the input's work is legal and a factor is just wrong for a new runner or build, measure it and correct
  that row. An out-of-memory within the other limits (`FuzzLimits` in `tests/differential/Observation.hpp`: a
  million stack values, 64 MiB per memory, eight nested invocations), or one that only ASan's quarantine
  pushes past the RSS limit, reruns in `clang-fuzz` or with a higher `-rss_limit_mb`; if it ends there, it is
  no engine bug. Commit such an input as a regression anyway when it is a shape worth keeping fast (as
  `timeout-reentry-fanout.bin`, `timeout-sweep-per-throw-*.bin` and `timeout-global-get-tail-call-loop.bin`
  are).

To make a finding smaller before committing it:

- libFuzzer shrinks an input with the same crash:
  `$B/isoline_load_fuzzer -minimize_crash=1 -runs=100000 -exact_artifact_path=min.wasm crash-…`.
- A divergence is better shrunk as a module. `isoline-fuzz-module crash-… out/fuzz` writes `<seed>.wasm`, and
  `wasm-tools shrink tests/fuzz/shrink-predicate.py out/fuzz/<seed>.wasm -o <seed>.wasm` with
  `ISOLINE_REPLAY` and `ISOLINE_SEED` set keeps it diverging. `shrink-predicate.py`'s docstring has the whole
  command line, and `ISOLINE_FIELD` keeps it diverging in the same observable.

## Committing a regression

Every finding becomes a committed input and a unit test in the task that owns the code:

- The input goes to `tests/fuzz/regressions/<target>/` (a GC row's of the differential target to `differential-gc/`),
  under a name that says what it is (for example, `timeout-reentry-fanout.bin`). `FuzzRegressions.everyInputPasses`
  and `<target>.replay` replay it in every unit run, and every later run starts from it.
- An input of the `differential`, `differential_linked` or `compile` directory names its feature set: an `input <target>/<file> <set>` line
  in `tests/fuzz/regressions/pinned-features.txt` (below), the set the fuzzer drew from where it was found.
  `FuzzRegressions.everyInputPasses` fails for an input of those directories without one.
- A divergence's module goes to `tests/differential/regressions/` too, except a linked pair's, which its input alone
  keeps:
  `isoline-fuzz-module crash-… tests/differential/regressions` (or the shrunk `<seed>.wasm`), which
  `CorpusReplay.everyRegressionAgrees` keeps checking on every engine.
- The unit test that pins the fix goes with the code it fixes.

## Pinned feature sets

The generator's `GeneratorMode::Compiled` draws from `GeneratorLimits::compiledFeatures`. The live fuzzer's is
`CompiledGeneratorFeatures` (`tests/fuzz/ModuleGenerator.hpp`): `GeneratorFeatures` without every row of
`compiler::CompilerFeatureTable` that is not `Compiled`. So each row's flip grows the candidates, and the same
entropy generates another module: a drift no test could tell from a generator regression. Every generated input the
repository pins therefore names the set it was pinned under, and no flip changes it:

- A digest test generates within a constant of its own, spelled out: `ModuleGenerator.rareEdgesGenerateAsBefore`
  within `RareEdgesFeatures` (P5's compiled features, `P5CompiledGeneratorFeatures`).
- A committed input of a target that replays through the generator (`differential`, `differential-linked`, `compile`) names its set in
  `tests/fuzz/regressions/pinned-features.txt`, beside the target directories rather than in one, which libFuzzer
  would read as an input. `set <name> <feature>…` names a set by `FeatureTable`'s names, and
  `input <target>/<file> <set>` pins an input to a set defined above it. The unit replay
  (`FuzzRegressions.everyInputPasses`) and the tests that read one input (`DifferentialFuzzer.boundsTheWideFunctionTail`)
  generate within it. A new input names the live `CompiledGeneratorFeatures` of the commit it was found on, with a
  new `set` line when none spells it.
- A campaign, a smoke run and `<target>.replay` start from the same inputs as corpus, under the live set: they fuzz
  what the compiler offers now.

`ModuleGenerator.pinnedFeaturesIgnoreTableFlips` makes each of P5b's gate flips (`TailCall`,
`TypedFunctionReferences`, `WideArithmetic`, `ExceptionHandling`, `Simd` with `RelaxedSimd`) in a test-local copy of
the table: the live set it yields changes the pinned digest, which is what the digest test would do if it read the
table again; the pinned set keeps it.

## GC modules

`GeneratorMode::GarbageCollection` (P20 Task 14) writes what `GeneratorMode::Oracle` writes, numeric exports and no
imports, and past it a GC part (`tests/fuzz/GarbageCollectionProgram.cpp`). The GC part is drawn from the entropy
before the random functions, so that it never starves. Its types follow the random ones, and its functions every
other function:

- A recursion group of struct and array types: a list node first, then subtypes of open types, structs and arrays
  of their own, with packed, numeric, abstract-reference and in-group reference fields. An array of numbers is
  added when none is drawn.
- Up to `GeneratorLimits::maxGcFunctions` functions of `[i32] -> [i32]`, `[anyref]` or `[externref]`, each a run
  of GC statements from a weighted table (`statementRows()`): allocations, field and element reads and writes, bulk
  array operations, `ref.test`, `ref.cast`, `br_on_cast` and `br_on_cast_fail` (their targets are group types and
  abstract heaps, so some casts succeed and others fail), i31, `ref.eq`, the extern conversions, list walks, and
  allocation loops that keep their list or drop it.
- Three functions in four allocate first, so that calls collect: `differential::FuzzLimits` caps the GC heap at
  512 KiB (256 KiB live), so a collection runs whenever the active half fills (`ModuleGenerator.forcesCollections`).
- `GeneratorFeatures` holds GC. `NonGcGeneratorFeatures` is what Harness and Oracle draw from, so every input
  pinned before GC builds the module it did.

A lane opts into GC by feature set `gc` (`-isoline_features=gc`). Only participants whose
`ParticipantNameRow::garbageCollection` is `Runs` may take part: the reference, the fast interpreter on every
dispatch (P20 Task 17) and, since P20b, the compiled engine's explicit, guard-page and typed participants. `every`
is refused, and so is a participant that defers GC (none does now).

What a GC reference shows (`tests/differential/ObservedReference.hpp`) is never its offset. Each struct and array
that a result, a global, a table, or an exception payload refers to is observed once (`Observation::references`):
its kind and view, its type as a structural digest, and a digest of the graph it reaches. That graph is walked
breadth first over at most 1,024 objects and 64 KiB of field bytes, and a walk the bounds cut is flagged. The Ref
then holds the object's position in that list. `gcLiveBytes` (the heap's used bytes) and `collections` are compared
in lane 1.

**The stress lane** (`-isoline_collector=stress`, `differential::underStressCollector()`) runs the reference as it
is, then every participant again under `StressCollector`, which collects and moves at every safepoint. Results,
traps and steps must be equal (D5). The collector-dependent fields (`CollectorDependence::Dependent`:
`gcLiveBytes`, `collections`, `collectionPolls`, and the live `exceptions`, whose garbage a collection sweeps) are
not compared across collectors. Exceptions are named by content (`ExceptionNaming::ByContent`), as the arena reuses
its slots at other times. An interrupted call's planned poll (`InterruptionPlan`) does not count the collection
polls, so the interrupt lands at the same point on either collector. Stress collections charge no steps, so the
steps do not bound their work: a store's stress collections stop at `stressCollectionBudget()`
(`tests/differential/WorkBudget.hpp`), units of collection work sized as the steps are, but to `StressTimeoutShare`
(an eighth) of the timeout, at `PlainCollectionUnitsPerSecond`: `CollectionPollItems` per collection, and as many
again at each of its polls (one per 4,096 roots visited or 64-byte granules copied). Past it, the collector
collects only where a plain run's does. Without the bound, P20a's campaign timed out on modules of 32,774 globals,
each walked at every safepoint (`timeout-stress-global-roots.bin`), and on one that collected 77,200 times
(`timeout-stress-every-allocation.bin`). The stress lane's modules also define at most 2,048 extra globals, not
32,768 (`CollectorGenerations` in `tests/fuzz/FuzzTargets.hpp`), so that such an input takes a quarter of the
timeout at most; each selection names its collector (`DifferentialSelection::collector`).

**The reference × Wasmtime lane** is `GeneratedOracle.gcAgreesWithWasmtime` (ctest `isoline_fuzz_oracle_gc`, label
`oracle-nightly`), which needs `ISOLINE_WASMTIME`. It runs `ISOLINE_FUZZ_ORACLE_MODULES` modules (200 by default),
or with `ISOLINE_FUZZ_ORACLE_SECONDS` a timed smoke run from seed `ISOLINE_FUZZ_ORACLE_FIRST`. Wasmtime runs with
`-W gc=y` and its default collector. For a reference result, it prints only the hierarchy and whether the
reference is null (`<anyref>`, `<null externref>`), so the lane compares only those. An i31's payload reaches it
through the i32 that a function folds. Traps are mapped by `TrapMappingRows`: `cast failure`,
`out of bounds array access`, and the null struct and array references. Isoline's own limits are never compared,
`AllocationLimitExceeded` among them, and neither is Wasmtime's `GC heap out of memory` (a `WasmtimeLimitRows` row),
because the two heaps differ. The same case runs every module's entropy and seed through the fuzz lanes of every
participant that runs GC (`fuzz::runDifferential()`, the fast interpreter on every dispatch against the reference),
on the copying collector and on the stress lane, in every active lane; a finding or an inconclusive run fails it
(`Differential.interpreterJoinsGcLanes` is its unit twin). `ModuleGenerator.gcModulesValidate` checks 10^4
modules, and with `ISOLINE_WASM_TOOLS` set it also runs `wasm-tools validate` on each.

**The P20a campaign** (P20 D17) runs three rows of the fuzz-target table, milestone `p20a`, feature set `gc`, none
of them in the smoke run. `gc-interpreter` compares the reference with the fast interpreter, whose participant
runs every input under each of its dispatches (switch, threaded, tail call), in both lanes: 100 CPU-hours.
`gc-stress` is the same pair on the stress lane (the row's flag `-isoline_collector=stress`): 25. `gc-wasmtime`
is `isoline_garbage_collection_oracle_fuzzer` (`GarbageCollectionOracleFuzzer.cpp`), the lane above under
libFuzzer: each input's GC module, its first 8 bytes the argument seed, called export by export on the reference
and on the Wasmtime `ISOLINE_WASMTIME` names, which `fuzz.yml` fetches for every run: 100. Without
`ISOLINE_WASMTIME` it runs the reference alone; its first line and its `stat::wasmtime_oracle_compared` say
which, and a run that compared nothing counts no hour. `tests/fuzz/campaigns/p20a.json` is the ledger.

**The P20b campaign** (P20 D17) runs the same GC modules against the compiled engine: three rows, milestone
`p20b`, feature set `gc`, participants `reference,compiled-explicit`, none of them in the smoke run.
`gc-compiled-x86-64` compares them on x86-64 in both lanes (lane 2 by D6's verdict, `Comparison.hpp`'s
`LaneRootRules`): 100 CPU-hours. `gc-compiled-arm64` compares them on arm64 in lane 1, natively, as the compiled
engine's code is its host's: 100. `gc-compiled-stress` is the pair on the stress lane, on both hosts: 25.
`Differential.compiledJoinsGcLanes` is the first two rows' unit twin. `tests/fuzz/campaigns/p20b.json` is the
ledger: the campaign ran at 100287cb (16 jobs, 112 + 112 + 32 CPU-hours) and found nothing; findings A–G, found
before and in its first run, are fixed with tests.

## Guard pages

`isoline_differential_guard_fuzzer` is the differential target built with `ISOLINE_FUZZ_GUARD_PAGES`
(`DifferentialFuzzer.cpp`). It runs `everyEngineWithGuardPages()` (`DifferentialRunner.hpp`): every engine,
and the compiled engine on guard pages (spec §7) on each `MemoryLayoutTable` row, its code registered with
the process's fault handler, which the target installs at initialization. Its modules are generated with
`AccessEdges::Biased` (`ModuleGenerator.hpp`): half the addresses an edge seed (the last in-bounds index, one
straddling the end, the end, the top of the address space, an i32 wrapped from an i64 whose upper word is not
zero), a quarter of the static offsets the guard's (guard − size, guard), so that the faults and the explicit
checks the layout leaves are both reached. `AccessEdges::Rare`, every other target's, generates what it did
before (`ModuleGenerator.rareEdgesGenerateAsBefore`), so the committed inputs keep their modules, each within its
pinned feature set ("Pinned feature sets").

It runs without a sanitizer (P7 Decision "Sanitizers coexist by mode"): CMake builds it only where
`ISOLINE_SANITIZE` is empty, in `clang-fuzz` and in the replay builds, and libFuzzer runs it with
`-handle_segv=0 -handle_bus=0`, so that its own handler leaves the guests' faults to Isoline's, which chains
every other fault to the default action, a crash libFuzzer reports as one. It writes no crash file for it,
though: a fault Isoline's handler chains kills the process outside libFuzzer's handler. So, with
`ISOLINE_FUZZ_LAST_INPUT=<file>` set, the differential targets write each input there before running it, and
CI's smoke job uploads `out/fuzz/differential-guard*` (the lanes' corpora and logs) and every
`out/fuzz/*-last-input` when it fails: the input that killed the lane is its last input. Installing a handler
over libFuzzer's instead is ruled out (P7 Decision "Sanitizers coexist by mode"). Its unit cases run apart
(`[guardpages]`, never under ThreadSanitizer, under AddressSanitizer with `allow_user_segv_handler=1`).

```sh
cmake --preset clang-fuzz && cmake --build --preset clang-fuzz --target isoline_differential_guard_fuzzer
mkdir -p out/fuzz/differential-guard
ISOLINE_FUZZ_LANE=deterministic out/clang-fuzz/tests/fuzz/isoline_differential_guard_fuzzer \
    -handle_segv=0 -handle_bus=0 -max_total_time=300 -rss_limit_mb=2048 -timeout=10 -max_len=8192 \
    out/fuzz/differential-guard tests/fuzz/regressions/differential
```

## CI

The `linux-clang-fuzz-smoke` job (`.github/workflows/build.yml`) runs every smoke row of the fuzz-target table for
five minutes, on x86-64 and on arm64, in two parts side by side split by build tree (the workflow's `trees`
input), each well inside the hour one job of all four trees outgrew. The `libFuzzer + ASan` part builds
`clang-fuzz-asan`, writes the generated seeds, adds the spec suite's binaries to the load seeds, and runs each
target and active lane under it (the threads target once per lane, with the pinned Wasmtime as its `t2s`
oracle). The `guard pages + TSan` part runs the guard-page target in each lane under `clang-fuzz` and lane `t2`
under `clang-fuzz-tsan`, then replays what the guard-page lanes grew under `clang-release`. The runs start from
the committed inputs, the seeds and, for the text target, `tests/differential/edges`. A finding fails the job,
and its files and logs are uploaded as a `fuzz-findings-<runner>-<trees>` artifact: download it, and triage as
above. The table holds each target's `-max_len` (8192 for the differential target, 4096 for threads, 262144
for load and text), the same values as each target's `-h`.

The unit run of every other build replays the committed inputs through each target's replay main, and
`isoline_fuzz_tools_test` runs the tools with `-h`, an unknown option and Ctrl+C.

## OSS-Fuzz

[OSS-Fuzz](https://google.github.io/oss-fuzz/) builds a project's fuzz targets in its own images, with its own flags
and engine, and runs them on its own machines. This repository holds what such a build needs. Isoline is not
submitted: that waits for the owner, whose contact address it takes ("The project's files" below).

### The build

`scripts/oss-fuzz-build.sh` is what the project's `build.sh` calls. It reads the variables OSS-Fuzz sets (`CC`, `CXX`,
`CFLAGS`, `CXXFLAGS`, `LIB_FUZZING_ENGINE`, `SANITIZER`, `WORK`, `OUT`), configures with `ISOLINE_OSS_FUZZ=ON`, builds
the target `isoline_oss_fuzz` and stages the fuzzers into `$OUT`. Under `ISOLINE_OSS_FUZZ`
(`cmake/IsolineOssFuzz.cmake`):

- the compiler gets OSS-Fuzz's flags and no warning, sanitizer or coverage flag of ours. The one flag Isoline adds is
  `-ffp-contract=off`, which its float semantics need;
- every fuzz target links what `LIB_FUZZING_ENGINE` names;
- `ISOLINE_SANITIZE` is read from `CXXFLAGS`, since the fiber switch's hooks and the guard-page target depend on it;
  setting it, or another switch that decides flags (`ISOLINE_WERROR`, `ISOLINE_COVERAGE`), is a configure error.

The build downloads core-cpp, its libunicode, the Unicode data and Catch2, so it needs the network.

### What `$OUT` holds

OSS-Fuzz starts a fuzzer by its file alone, so a row's participants, lane and features cannot come from a command line
or the environment. `scripts/oss-fuzz.py stage` therefore makes each row of the fuzz-target table a fuzzer of its own,
`isoline_<row>_fuzzer` with `_` for `-`, a copy of the row's target. A new row needs no edit elsewhere. Beside it are:

| File | What |
|---|---|
| `<fuzzer>.options` | The row's libFuzzer flags and limits, its row flags (`isoline_participants`, `isoline_lane`, ...) and its sanitizer options |
| `<fuzzer>_seed_corpus.zip` | The row's committed inputs and its seeds, the generated ones included, without those over its `max-len` |
| `<fuzzer>.dict` | Its dictionary, where the row names one |

The rows of kind `canary` and `oracle` are left out: the one crashes on purpose, the other needs Wasmtime. So are the
rows of another host, and those that run under ThreadSanitizer alone, which OSS-Fuzz does not offer. Which of the others
a build fuzzes depends on its sanitizer:

| `SANITIZER` | Rows |
|---|---|
| `address` | Those of build kind `asan` |
| `undefined`, `coverage` | Those and the guard-page rows, which cannot run under AddressSanitizer |
| any other | Refused by name; for `memory` see "MemorySanitizer" below |

Two of OSS-Fuzz's own steps start a fuzzer without reading its `.options`: the first run of its build check, and the
coverage report. A row's fuzzer then runs as its target does without row flags, so a coverage report does not tell the
rows of one target apart.

### CI's build of it

The job `linux-clang-oss-fuzz` (label `ci:fuzz`, and the runs that take every group: [ci.md](ci.md)) runs the same
script for `address` and `undefined`, on x86-64, with the flags of OSS-Fuzz's images but not the images themselves.
Then `scripts/oss-fuzz.py check` holds `$OUT` to the table, and `scripts/oss-fuzz.py smoke` starts each fuzzer as
OSS-Fuzz's build check does and runs it for ten seconds on its seed corpus, with its options and dictionary.

Its engine differs from OSS-Fuzz's. There, `LIB_FUZZING_ENGINE` is `-fsanitize=fuzzer`, the libFuzzer of its own Clang,
which brings libc++ along. The libFuzzer that apt.llvm.org ships needs libstdc++, so the job builds one from LLVM's
pinned sources (`scripts/oss-fuzz-engine.py`) and passes the archive's path. That one lacks libFuzzer's interceptors, so
the job's `undefined` fuzzers do not see the operands of `memcmp`; OSS-Fuzz's do.

The engine is compiled without the sanitizer and the fuzzers with it, so they must not share a function of libc++: a
vector that one half grows with AddressSanitizer's annotations and the other without is reported as a
container-overflow that is none. The script therefore links the engine into one object, in which only libFuzzer's
interface stays global, refuses an archive that offers any other symbol, and tries the engine on a corpus directory.

### The project's files

These three go into `projects/isoline/` of a fork of
[google/oss-fuzz](https://github.com/google/oss-fuzz), the first two below the licence header its checks ask for.
`<PRIMARY_CONTACT>` stands for the address of the Google account that is to get the reports. The owner fills it in when
submitting; no address belongs in this repository.

`Dockerfile`:

```dockerfile
FROM gcr.io/oss-fuzz-base/base-builder:ubuntu-24-04
RUN apt-get update && apt-get install -y ninja-build
RUN git clone --depth 1 https://github.com/contour-terminal/isoline.git isoline
WORKDIR isoline
COPY build.sh $SRC/
```

`build.sh`:

```sh
#!/bin/bash -eu
exec scripts/oss-fuzz-build.sh
```

`project.yaml`:

```yaml
homepage: "https://github.com/contour-terminal/isoline"
language: c++
primary_contact: "<PRIMARY_CONTACT>"
main_repo: "https://github.com/contour-terminal/isoline.git"
base_os_version: ubuntu-24-04
sanitizers:
  - address
  - undefined
fuzzing_engines:
  - libfuzzer
```

The engine is libFuzzer alone, as the rows' flags are libFuzzer's.

Before submitting, try the files in that fork, on a machine with Docker:

```sh
python3 infra/helper.py build_image isoline
python3 infra/helper.py build_fuzzers --sanitizer address isoline
python3 infra/helper.py check_build --sanitizer address isoline
```

and the last two again with `undefined`.

### What no run has proven

- The three files, and any build in OSS-Fuzz's images: their Clang, their libc++, their `-fsanitize=fuzzer`.
- `SANITIZER=coverage`, and arm64. `scripts/oss-fuzz.py` knows their rows, but no job builds them.

### MemorySanitizer

OSS-Fuzz accepts a project without MemorySanitizer, and `SANITIZER=memory` is refused here. It would need the fiber
switch to announce itself (`__msan_start_switch_fiber`), and a build in which every engine choice leaves the compiled
engine out and shared memory is copied by the portable kernel: generated code and the assembly kernel write memory
without its shadow, so what they wrote would be reported as uninitialized. It can only be tried where libc++ is
instrumented too, as in OSS-Fuzz's images.
