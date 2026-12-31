# Inspecting the generated code

Isoline's compiled engine turns each function of a module into x86-64 machine code. This page shows how to
see that code: as a map of what lies where, as hex, as disassembled instructions, and through `perf`, which
attributes its samples to the functions by name. None of it needs a third-party tool beyond `perf` itself.

Everything here starts from the **code map** (`compiler/CodeMap.hpp`): a module's code in order, each run of
it a region with a kind and a name.

| Kind | What it is | Its name |
|---|---|---|
| `pad` | Bytes nothing runs: the 16 before the first entry, and the zeros before each typed entry | `pad` |
| `function` | A function of the code section | Its name-section name; `func[N]` where it has none |
| `trampoline` | How the host enters the module's code | `trampoline` |
| `trap exit` | Where a trap leaves the code for the host | `trap exit` |
| `entry adapter` | Places a host call's arguments for one function | Its function's name, then ` (entry adapter)` |
| `typed entry` | A typed call's entry, one per function type ([typed-host-calls.md](design/typed-host-calls.md)) | The first function of its type, then ` (typed entry)` |

`N` is the function's index in the module's function index space, imported functions first, so `func[N]`
is what `wasm-tools print` and the text format call it. A name holding a control character shows it as `?`,
so that each name is one line of a perf map. The runtime stubs generated code calls (`memory.grow`,
`table.init`, …) are not in the map: they are the library's own C++ functions, which a profiler already
knows by the binary's symbols.

The jump tables of `br_table`s and a function's constants (the 0 its Spectre clamps read, after its code) are
data inside their function's code (`CompiledCode::dataRanges`); the dumps show them as data, never as
instructions.

## Dumping the code

Until the `isoline` command-line tool gains `isoline compile <module.wasm> --dump=asm|hex|map`, the dumps
are reachable from the C++ API (`compiler/CodeDump.hpp`) and from the test tool `isoline_inspect`
(`out/<preset>/tests/inspect/isoline_inspect`), which takes the same options:

```sh
isoline_inspect app.wasm --dump=map                       # every region: offset, size, kind, name
isoline_inspect app.wat  --dump=hex --function=square     # one function's bytes
isoline_inspect app.wasm --dump=asm --function=3          # one function's instructions, by index
```

It compiles for the running host's target, with its CPU's features, in Production mode: the code the
compiled engine would run there. A `.wat` input is compiled from text first. `--function` takes a
function's name-section name, its `func[N]` name, or its index; an imported function has no code.

A dump goes to an `IDumpSink` line by line (`isoline_inspect` writes each to standard output as it is made),
so it is never held whole, and it takes time linear in the code however many functions the module has. The
C++ API's `dumpText()` collects one in memory instead, capped by `DumpLimits::maxBytes` (1 GiB by default)
and refused `TooLarge` past it.

### `map`

One line per region, the offset in hex, the size in bytes, and the function index of a function, an entry
adapter or a typed entry (`-` for the others), which `--function=<index>` selects a function by; on arm64:

```
$ isoline_inspect tests/inspect/named.wat --dump=map
offset    size      kind           index  name
00000000  16        pad            -      pad
00000010  532       function       1      square
00000224  532       function       2      func[2]
00000438  616       function       3      switch
000006a0  168       trampoline     -      trampoline
00000748  56        trap exit      -      trap exit
00000780  60        entry adapter  1      square (entry adapter)
000007bc  56        entry adapter  2      func[2] (entry adapter)
000007f4  60        entry adapter  3      switch (entry adapter)
00000830  16        pad            -      pad
00000840  140       typed entry    1      square (typed entry)
000008cc  20        pad            -      pad
000008e0  136       typed entry    2      func[2] (typed entry)
```

`func[2]` has no name in the module's name section; the import `$host` is function 0 and has no code.

### `hex`

Each region's bytes, sixteen to a line, each line led by its offset:

```
$ isoline_inspect tests/inspect/named.wat --dump=hex --function=square
square (function, 0x10, 327 bytes):
  00000010  f3 0f 1e fa 55 48 89 e5 49 8b 07 80 78 07 00 0f
  00000020  85 40 00 00 00 49 83 6f 08 01 0f 82 30 00 00 00
  …
```

### `asm`

Each region's instructions in Intel syntax, as `llvm-mc` spells them, one per line: its offset, its bytes,
its text, and, for a branch, a call or a rip-relative operand, the offset it reaches with the region and the
offset within it:

```
$ isoline_inspect tests/inspect/named.wat --dump=asm --function=switch
switch (function, 0x29a, 406 bytes):
  0000029a  f3 0f 1e fa                   endbr64
  0000029e  55                            push rbp
  0000029f  48 89 e5                      mov rbp, rsp
  000002a2  49 8b 07                      mov rax, qword ptr [r15]
  000002a5  80 78 07 00                   cmp byte ptr [rax + 7], 0
  000002a9  0f 85 78 00 00 00             jne 120  # 00000327 <switch+0x8d>
  …
  000002eb  48 8d 15 1f 00 00 00          lea rdx, [rip + 31]  # 00000311 <switch+0x77>
  000002f2  48 63 0c 8a                   movsxd rcx, dword ptr [rdx + 4*rcx]
  000002f6  48 01 ca                      add rdx, rcx
  000002f9  3e ff e2                      notrack jmp rdx
  …
  00000311  f2 ff ff ff                   .long -14
  00000315  eb ff ff ff                   .long -21
  00000319  f9 ff ff ff                   .long -7
  …
```

The function opens with its entry poll (the interrupt, by the last byte of the word that `[r15]` points at, then
the step countdown), its charges and the native-stack check; the `lea`/`movsxd`/`add`/`jmp` run is the
`br_table`'s dispatch through the jump table at `0x311`, whose three entries follow the function's returns. After
them comes what runs rarely: a jump to the trap exit, the `add` that gives the step countdown back what an
exhausted entry poll took, then that poll's slow path. The `endbr64` and the `notrack` are for processors that
check indirect branches (Intel CET).

The branch displacement is relative to the instruction's end, as `llvm-mc --disassemble` prints it; the
comment names the absolute offset. Jump-table entries show as `.long`s (each a signed displacement from its
table's start), and bytes that are no instruction, the pad's among them, as `.byte`s.

The disassembler decodes from the very encoding table the encoder interprets
(`compiler/x86_64/Encodings.def`), so it reads exactly what the compiler can emit and nothing else, and a row
added to the table is decoded with no code of its own. Every sample of every row is checked to round-trip:
encoded, decoded and printed, it reads as `llvm-mc` reads the same bytes (`Disassembler.roundTripsEveryGoldenSample`
offline against the cached agreement, and the `disassembler-oracle` test against the pinned `llvm-mc`). arm64
has no disassembler yet, so `--dump=asm` of arm64 code is refused (`inspect-refuses-asm-without-a-disassembler`
checks it on an arm64 host).

## Profiling with perf

Without symbols, `perf` sees the compiled engine's code as an anonymous mapping and cannot say which
function a sample landed in. Asked to, the engine tells `perf` what each region is when it seals a module's
code. It is off by default and chosen per engine:

```cpp
auto config = isoline::api::EngineConfig {
    .engine = isoline::api::ExecutionEngine::Compiled,
    .cpuFeatures = isoline::api::HostCpuFeatureProbe {}.features(),
    .profilerOutput = isoline::execution::ProfilerOutput::JitDump, // or PerfMap
};
```

| Output | What it writes | What reads it |
|---|---|---|
| `PerfMap` | `/tmp/perf-<pid>.map`: one `start size name` line per region | `perf report`, by itself |
| `JitDump` | `jit-<pid>.dump` in the working directory: each region's name, address and bytes | `perf inject --jit`, then `perf report` and `perf annotate` |

A perf map names the code; a jitdump also carries its bytes, so `perf annotate` can show the instructions a
sample landed on after the code is gone. Both go through an injected sink (`execution::IProfilerSink`,
`EngineConfig::profilerSink`); when none is given, the host's files are used, through
`execution::FileProfilerSink` over the host's system calls (`execution/ProfilerFiles.hpp`). Only Linux has them: on any
other host, a load asking for profiler output is refused (`EngineUnavailable{ProfilerUnavailable}`), never
silently ignored. A sink that cannot write refuses the load the same way.

Until `isoline run --perf-map/--jitdump` arrives, `isoline_inspect --run=EXPORT --profile=perf-map|jitdump`
runs a module's `[] -> [i32]` export on the compiled engine with either output.

### With a perf map

```sh
perf record -o perf.data -- isoline_inspect app.wasm --run=main --profile=perf-map
perf report -i perf.data --sort sym
```

### With a jitdump

`perf record -k mono` makes perf sample with the clock the jitdump's records are stamped with
(`CLOCK_MONOTONIC`); `perf inject --jit` then turns each record into a small ELF file next to the dump and
points the profile's samples at it:

```sh
perf record -k mono -o perf.data -- isoline_inspect app.wasm --run=main --profile=jitdump
perf inject --jit -i perf.data -o perf.jit.data
perf report   -i perf.jit.data --sort sym
perf annotate -i perf.jit.data hot_loop     # the instructions, with each one's share of the samples
```

`perf report` then lists generated functions by their names, as `[.] hot_loop`, beside the library's own
symbols. The `perf-attribution-perf-map` and `perf-attribution-jitdump` tests (label `perf`, left out of the
test presets) check exactly this on a hot loop; they skip where `perf` is absent or may not record.

Recording needs `perf_event_paranoid` at 2 or below for a user's own processes.

### The files, and code that is freed

Neither file is opened through a symbolic link (`O_NOFOLLOW`): a link planted at the path is refused, the
load with it. The perf map is opened to append and never truncated, because perf names it after the process
alone: another JIT in the same process (Qt's V4 engine, a second runtime) writes the same file, and its
symbols stay. The jitdump is created afresh, as it starts with its header; a process with two jitdump
writers needs them to agree on one.

Code a module no longer holds is not unregistered, and only the jitdump can tell its loads apart in time:

- **The jitdump** stamps every record with the time of its load (`CLOCK_MONOTONIC`, the clock
  `perf record -k mono` samples with), so when a module is freed and another is sealed at the same address,
  `perf inject` attributes each sample to the code that was loaded there at the sample's time.
- **The perf map** has no unload record in perf's format, and `perf report` reads it as one table: a module
  sealed where a freed one lay can be attributed to the stale symbol.

A long-running embedder that frees and reloads modules profiles with the jitdump; the perf map suits a
process that loads its modules once.
