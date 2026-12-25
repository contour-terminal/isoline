# Conformance

Isoline implements the WebAssembly core language of the 3.0 release, plus four proposals beyond 3.0: wide
arithmetic, custom page sizes, the compact import section and threads, which every engine runs, the compiled one
included; garbage collection it decodes, validates, reads the text of and executes on every engine: both
interpreters (P20a) and the compiled engine (P20b, below). This page pins, for each feature, the proposal and specification revision it follows and the
spec test suite that proves it. The suites are imported by `scripts/import-spec-tests.py` into
`tests/spec/<source>/<path>/` and run by CTest (label `spec`), one test per file and engine;
`tests/spec/files.txt` names every imported file and pins its skip and pending counts.

## The runner

Every file is imported natively: the `.wast` script verbatim (or the commands
`tests/spec/selections.txt` selects of it, below), and an oracle manifest beside it.
`isoline_spec_runner` reads the script itself with Isoline's text format (`tests/spec/WastReader.cpp`,
on the reader's S-expression tree), compiles every module given as text, `quote` included, with
`text::compileText`, and runs each command against the decoder, the validator and an engine
(`tests/spec/ScriptRunner.cpp`), as the spec interpreter runs a `.wast` file. Nothing in the run needs
`wasm-tools` or the network.

The threads proposal's script commands run as its interpreter runs them. `(thread $T (shared (module
$M))… <command>…)` runs its commands as another agent, on a thread and a store of its own: it sees the
`spectest` module and the modules it shares, by name, and no other module, definition or registration of
the script, nor the script any of its own. A shared module's exports must all be shared memories ("module
M is not sharable" otherwise). `(wait $T)` joins the thread within a deadline (30 s): one still running then
is interrupted, so that its guest code traps, and fails the wait, so a script never hangs. A script is read
as one sequence, a thread's commands right after it, nested threads' included, so that a command's
ordinal is its index in `wasm-tools json-from-wast`'s commands flattened in pre-order.

A script that starts threads then runs again under 64 seeds (`isoline_spec_runner --seeds 64`, the threads
suite's count), its threads interleaved by the deterministic scheduler (`tests/threads/InterleavingScheduler.hpp`):
each run of consecutive `thread` commands is one batch of agents, serialized through one baton and switched
only at Wasm-level schedule points (function entries, loop back-edges, atomics, waits) by a PRNG of the seed,
with a virtual clock for wait timeouts. Every command must pass under every seed, so each litmus `either` set
holds under those schedules too; a batch whose agents all wait where nobody notifies is a deadlock, reported
with its seed rather than waited out.

The manifest, `<name>.oracle`, is keyed by command ordinal, the index of the command in
`wasm-tools json-from-wast`'s output, not by line: its first line counts the script's commands,
`commands <n>`, and every other is `<ordinal> <line> <kind> <value>`, the line for diagnostics only. A
reader that split or merged a command would count differently, or land an entry on a command it does not
fit (a `wasm` entry on an action, say); either fails the whole script as a harness failure before any
command runs, rather than checking one command against another's binary. The kinds:

- `wasm`: the oracle's binary, `<name>.<ordinal>.wasm`, of a command whose module is given as text. A
  module given as bytes (`module binary`) has none: the runner takes its bytes from the script.
- `skip`: a command that is never compiled nor run, with its reason. Only the unrunnable proposals (below)
  write them, and none is today: the importer checks the module of every command against the oracle (below)
  and fails on a disagreement, so nothing is cut. Each file pins its count, 0 today, in `tests/spec/files.txt`,
  which CTest passes the runner.
- `unrunnable`: a module of an unrunnable proposal (below), loaded only, with its reason: its parity is
  checked, it is decoded and typed, and validation must refuse it as an unsupported proposal after typing.
  It is never instantiated.
- `message` and `parity`: the divergences `tests/spec/divergences.txt` records (below).

### Parity

Isoline's encoding of a module given as text must mean the same module as the oracle's binary: the two
are compared by their canonical encodings, `binary::canonicalize`, which is
`encodeModule(normalize(decodeModule(bytes)))`, byte for byte. The normalizations are the encoding choices
that do not change a module's meaning:

- LEB128 widths, segment flag forms, and a compact import group, which encodes as one plain entry per
  import;
- a data count section that is redundant (its count is the data segments' and no function body holds a
  `memory.init` or `data.drop`), which is dropped, as the text format writes one only when a body needs
  it;
- local runs: runs of no locals are dropped and adjacent runs of one type merged;
- custom sections: one anchored to a section the encoder does not write is anchored to the last one
  before it that it writes, and all of them ordered as the encoder writes them;
- a branch hint section the decoder read whole, which is dropped and written again from the hints at the
  offsets the encoding gives the hinted instructions (one it refused stays verbatim);
- a name section that decodes, which is written again in subsection order, by ascending index, without
  what the codec skips (unknown, out-of-order and repeated subsections)
  and without empty subsections; one that does not decode is compared byte for byte.

Two binaries that do not decode are compared byte for byte; one that decodes and one that does not
differ. A difference fails the command at the first canonical offset the two differ at, unless the
oracle records it as a parity divergence.

## Text format limits

Reading text is bounded by `text::TextLimits`, every cap a published default an embedder may lower or
raise (`src/isoline/text/TextLimits.hpp`). Nothing reading or writing text recurses on its input: the
lexer, the tree, folded instructions, labels, float literals, the writer and the script reader are loops
over explicit stacks. Reading and writing take time linear in the text but for a logarithmic factor:
identifiers, labels, implicit types and the writer's names are looked up in ordered maps, never in hash
tables, which a text could collide on purpose, and an error deferred to a module's end is located once,
when it is reported. `isoline_text_test`'s `LinearTime` and `FunctionTypes` cases hold crafted inputs
(names one string hash maps to one value, types one type hash did) to their controls, and growing inputs
to linear growth.

| Limit | Default | What it bounds |
|---|---|---|
| `maxSourceBytes` | 1 GiB | the source, below 2^32 as tokens and nodes keep 32-bit offsets |
| `maxNesting` | 10 000 | the nesting of parenthesized lists, checked before the tree is reserved, so that a text of open lists past it holds nothing for them; flat `block … end` nests without it |
| `maxNumberLength` | 4 096 bytes | a numeric token, and so the exact arithmetic of its literal |
| `maxModuleBytes` | 64 MiB (`api::LoadLimits::maxModuleBytes`) | the binary a text compiles to, which a compact import group can make far larger than its source |

Within these, reading text holds memory linear in the source: at most `BytesPerSourceByte` bytes per
source byte beyond a fixed 64 KiB, measured with a budget-refusing allocator by `isoline_text_memory_test`
(`tests/memory/TextMemoryBounds_test.cpp`) on hostile inputs:

| `BytesPerSourceByte` | Bound | Measured densest case |
|---|---|---|
| the S-expression tree | 20 | 20.0, one-byte punctuation tokens |
| a module compiled from text | 20, plus each defined function's fixed cost | 15.6 under MSVC's debug runtime and 15.2 under Clang, a compact import group of short names |
| a module of one dense function body | 23 | 22.9, folded blocks nested to the cap |

The output a compact import group asks for is bounded apart, by `maxModuleBytes`: compiling holds at
most three copies of it. Writing text (`text::ModuleWriter`, `isoline disassemble`) is bounded by
`WriterOptions::maxTextBytes`, which defaults to `maxSourceBytes`, so that what it writes reads back:
writing holds at most 3 bytes per byte of text and 64 per byte of the module, and decides whether a
branch hint section can be written as annotations by encoding the hinted bodies alone, never the module.
That decision is bounded by what it allocates in all, freed or not: writing a hinted module allocates
less than one encoding of the module more than writing it without the hint
(`TextMemoryBounds.writtenHintSectionIsNotReencoded`), so no whole-module encoding fits in it.

## Suite sources

The suites are pinned in `scripts/tools.lock` as `source.<name>.repository` and
`source.<name>.commit`.

| Source | Repository | Commit |
|---|---|---|
| `wasm3` | [WebAssembly/spec](https://github.com/WebAssembly/spec), tag `wg-3.0` | `9d36019973201a19f9c9ebb0f10828b2fe2374aa` |
| `wide-arithmetic` | [WebAssembly/wide-arithmetic](https://github.com/WebAssembly/wide-arithmetic) | `93d0a5a7f5a2e09671fd1a6f1320d6af97a10b0a` |
| `custom-page-sizes` | [WebAssembly/custom-page-sizes](https://github.com/WebAssembly/custom-page-sizes) | `61c873a1860acad2772539164f284cc5110f1b1b` |
| `compact-imports` | [WebAssembly/compact-import-section](https://github.com/WebAssembly/compact-import-section) | `c968af8596355ad5ba4f78a1d2b291bd136ca249` |
| `threads` | [WebAssembly/threads](https://github.com/WebAssembly/threads), `main` | `cc535ada1aa21cfaa3cabf3ac73b89acef78a0a0` |

The `threads` fork predates multi-memory and the rest of 3.0, so only its own files (`core/threads/*.wast`)
are imported whole. Of the core files it forks, `binary`, `memory` and `exports` are imported in part, their
threads cases only (`tests/spec/selections.txt`, listed below), and every other is an `exclude` row naming
the `wasm3` file that supersedes it.

**The threads suite** is 17 files: the 13 of `core/threads` (`atomic`, `wait_notify`, `thread`, `simple`,
`nested`, `deeply_nested`, `unlinkable`, and the litmus files `LB`, `MP`, `SB` and their `_atomic` variants)
and the threads cases of `core/binary`, `core/exports`, `core/memory` and `core/ref_null`. Every command of
every file runs: each pins 0 skips in `tests/spec/files.txt`. CTest registers each file on the reference
interpreter (`spec.threads.<path>`) and on the fast interpreter under each dispatch
(`spec.interpreter.<switch|threaded|tailcall>.threads.<path>`), 68 tests, and on the compiled engine as every
other suite is (`spec.compiled.<production|deterministic>.threads.<path>`, on guard pages of each layout and
through sealed objects besides), 153 more; every one of them passes `--seeds 64`, so a script that starts
threads runs on real threads and then under the scheduler (above), whose seeded runs compile the observer's
poll sites in (P21 D10). The fast interpreter runs the whole suite once more on debug code
(`spec.interpreter-debug.<switch|threaded|tailcall>.*`), the threads files among it on real threads alone: the
scheduler observes polls, and debug code has no observer-only poll sites. Debug code runs it twice more, stopping
at every instruction. `spec.debug-compare.*` compares the call stack and every local and operand there with the
reference interpreter's (`tests/spec/StateTrace.hpp`); the scripts that start threads are skipped, since no two
engines interleave them alike. `spec.debug-step-stress.*` steps through every script under a debugger that reads
all of that, and compares results, traps, steps, memories, tables and globals with a run without one, and the
number of stops, throws and traps the debugger reports with what the engine itself tells. It runs on one
dispatch, under the stress collector, collecting at every stop; the comparison does so there
(`spec.debug-compare-stress.*`), and runs plainly on the others. These runs are the ASan build's, and read every
stop of a script's first million (fewer where the frames hold thousands of values), then every 64th, and their
count line names the bound; every build compares the first 4096 states and every 64th after
(`spec.debug-sample.*`), and the nightly differential run compares and steps at every stop
(`spec.debug-nightly-*`), one dispatch a night in turn. A thread runs compiled code on a stack that holds its
executor's native grant too: in the deterministic mode, what the default limits' deepest call needs.
[threads.md](threads.md) says what the
suite holds the engines to.

Every `.wast` file of the pinned `wasm3` `test/core` and `test/custom` trees has a row in
`tests/spec/files.txt`: a row that imports it, or an `exclude` row with its reason. Checked from this checkout,
against a checkout of `WebAssembly/spec` beside it in `../spec` (any commit containing the pinned one), in a scratch
directory, where `comm` printing nothing means the two lists are equal:

<!-- command: examples/website/commands/conformance.sh#spec-files -->
```sh
repo="$PWD" && spec="$(cd ../spec && pwd)" && cd "$(mktemp -d)"
git -C "$spec" ls-tree -r --name-only 9d36019973201a19f9c9ebb0f10828b2fe2374aa test/core test/custom \
  | sed -n 's|^test/\(.*\)\.wast$|\1|p' | LC_ALL=C sort > pinned.txt
awk '$1 == "wasm3" { print $2 }' "$repo/tests/spec/files.txt" | LC_ALL=C sort > listed.txt
comm -3 pinned.txt listed.txt
```

### WASI

Isoline's WASI host interfaces target WASI 0.3, pinned to one tag of its WIT definitions. The core-cpp
services that will serve them (`core::fs`, `core::net`, `core::http`, vendored from core-cpp v0.27.0)
were mapped function by function against that tag. wasi:sockets' name lookup makes a host name ASCII with
`core::text::toAsciiDomainName` under its `wasi` profile (UTS #46 Nontransitional, libunicode 0.10.0).

| Interface | Repository | Tag | Commit |
|---|---|---|---|
| WASI 0.3 WIT (`proposals/<package>/wit/*.wit`, every package `@0.3.2`) | [WebAssembly/WASI](https://github.com/WebAssembly/WASI) | `v0.3.2` | `bdadbbb8cadd287cc5014c4b5a0bf76efc60291c` |
| WASI 0.2.9 WIT, narrowed to D13's exception (below) | [WebAssembly/WASI](https://github.com/WebAssembly/WASI) | `v0.2.9` | `34c0258951fbd31b2e7591c5d4cdc5ebc760bcfc` |
| wasi-testsuite sources (the runner) | [WebAssembly/wasi-testsuite](https://github.com/WebAssembly/wasi-testsuite) | (none; `main`) | `a7b7e2a67db7db64cd012701642c8bcf388be255` |
| wasi-testsuite prebuilt guests (`tests/rust/testsuite/wasm32-wasip3/`, 55 guests) | [WebAssembly/wasi-testsuite](https://github.com/WebAssembly/wasi-testsuite) | (none; `prod/testsuite-base`) | `de056c60895ff589996da758c91200cda41feebe` |

**Scope: all of WASI 0.3.** This build implements every package of WASI 0.3.2, `wasi:cli`, `wasi:clocks`,
`wasi:random`, `wasi:filesystem` (P14a), `wasi:sockets` and `wasi:http` (P14b: the client, the `wasi:http/service`
world through `isoline serve`, and the middleware world's imported handler), whole but for `wasi:clocks/timezone`
(`@unstable(feature = clocks-timezone)`, excluded: WIT's unstable items are dropped unless their feature is
enabled), and the fourteen WASI 0.2.9 interfaces of D13's exception (below); every network operation is denied
unless the command line grants it. **The claim** is D11's: every one of the 128 bound functions is reached by the
pinned wasi-testsuite or covered by a named test that passed over native services, on Linux, macOS and Windows,
in the TLS build (`ISOLINE_WITH_TLS`), as `.github/workflows/wasi-coverage.yml` merges them; a build without TLS
answers `https` with `configuration-error` and is not what the claim covers. [wasi.md](wasi.md) has what each interface does, the grants and the permission
model, and the error mappings.

The WIT is vendored verbatim into `wit/wasi/<release>/<package>/` by `scripts/vendor-wasi-wit.py`, which reads
GitHub's archive of the pinned commit only when its SHA-256 is the one `scripts/tools.lock` records; each release's
`MANIFEST` lists every file's SHA-256, and the CTest `wasi-wit-vendored-copy` (label `lint`) holds the trees to them.
Of 0.2.9 only the files of the exception's interfaces are taken, and `cli/package.wit`, which the script writes: the
package declaration alone, as upstream declares `wasi:cli@0.2.9` only in files whose worlds name packages not taken. The
wasi-testsuite is fetched into the build tree, never committed, by the target `wasi-testsuite-fetch`
(`scripts/fetch-wasi-testsuite.py`): each archive by its commit and SHA-256, then each guest by its own SHA-256, and
the runner's Python packages by the hashes of `tests/wasi/requirements.lock`; `wasi-testsuite-lock` (label `lint`)
checks those pins offline. `tests/wasi/README.md` records what each pinned guest imports.

`tests/wasi/run-wasi-testsuite.py` runs the pinned guests against `isoline run`, and those of the
`wasi:http/service` world against `isoline serve --listen 127.0.0.1:0`, one CTest per group (label `wasi-suite`):
`wasi-suite-cli`, `-clocks`, `-random`, `-filesystem`, `-sockets` and `-http`. The adapter grants the network by
proposal, as the reference adapter does: `sockets` tests get `--inherit-network`, `http` tests may connect to the
runner's loopback servers (`--allow-connect 127.0.0.1:*`, `[::1]:*`) and look up `localhost`, and receive the
runner's `HTTP_SERVER_*` through `--env`. It stages one suite directory per group from `tests/wasi/SuiteGroups.py` (every guest listed exactly once,
`SuiteGroups.complete`), loads each guest once with `isoline run --prepare-only`, and runs the upstream runner from
the fetched venv with `tests/wasi/isoline_adapter.py`, its per-test timeout 30 s times
`ISOLINE_WASI_SUITE_TIMEOUT_SCALE` (4 sanitized, 10 cross). Without a fetched suite each test skips with
`wasi-testsuite not fetched`. A group test fails on any failed test; a test blocked by a reason of
`SuiteGroups.SKIP_REASONS` is reported as that skip, and `wasi-suite-skips-are-zero` fails on any skip.
Every pinned guest also imports 14 WASI 0.2.9 interfaces and exports `wasi:cli/run@0.2.0` (Rust's `wasm32-wasip3`
standard library), which D13's exception below serves; `NeedsWasi029Layer` is the skip of a guest stopped at a 0.2
import outside it.

At the pin (clang-asan, Linux, 2026-12-20) no guest is skipped: `wasi-suite-cli` passes 7 of 7, `-clocks` 3 of 3,
`-random` 1 of 1, and `-filesystem` 14 of 14; with P14b (macOS arm64, TLS off, 2026-12-21) `-sockets` passes 12 of
12 and `-http` 18 of 18, `http-client-path-none` and `http-service-uri` among them, which Wasmtime expects to fail. Each guest runs in a directory of its own with its own copy of its root:
the upstream runner shares a root between the guests of a directory and its cleanup leaves the `*.cleanup` symbolic
links they make, so one guest's `parent.cleanup` was the next one's unexpected entry (`filesystem-read-directory`).
Where the WIT says an operation "is similar to" a POSIX call and is silent on an error, the host answers that call's:
`open-at` with neither `read` nor `write` reads (`openat`'s `O_RDONLY` is zero; a directory opened with
`mutate-directory` alone still opens what lies beneath it), `set-size` on a descriptor not open for writing is
`bad-descriptor` (`ftruncate`'s `EBADF`), a read at an offset no signed 64-bit offset holds is `invalid` (`pread`'s
`EINVAL`), and `advise` on a directory, which has no file data to advise on, is `bad-descriptor`. One answer follows
Wasmtime where the WIT is silent and POSIX differs, by the coordinator's ruling: a file opened with `create` is opened
for writing too (`open-at` with `create` and `read`, or with no flags, reports `read | write`; with `create` and
`write`, `write`), as `filesystem-flags-and-type` expects. POSIX's `O_CREAT` grants no access mode, but the grant is no
wider: `create` needs the base's `mutate-directory`, which is all an explicit `write` open needs
(`Paths.createImpliesWrite`). A `directory` open is left as asked. A descriptor not open for writing answers two ways,
by the coordinator's second ruling: `set-size` is `bad-descriptor` (`ftruncate`'s `EBADF`, which the suite's
`filesystem-set-size` checks; `Descriptor.setSizeReadOnlyIsBadDescriptor`), while `write-via-stream` and
`append-via-stream` keep P13 D10's `not-permitted` (`Descriptor.readOnlyRefusesWrite`), though `pwrite`'s answer would
be `EBADF` too. `set-size` is a call on the descriptor, answered as the POSIX call it names; a stream's write is refused
by the rights check core-cpp's descriptor makes for every operation a right it lacks (`fs::checkOpenRights`, P13 D10),
whose answer is `not-permitted` everywhere, and the stream reports it through its future. No pinned guest expects
otherwise: the filesystem group passes 14 of 14.

#### The mechanical 100% check (D11)

Every bound function is an obligation, one per (path, direction): `Coverage.witEqualsBound` holds the generator's
`BoundFunctions` equal to the vendored WIT's, and `scripts/wasi-coverage.py` (CTest `wasi-coverage`, label `wasi-suite`)
requires each to be reached by the suite's run (its `--wasi-call-log`) or covered by a row of
`tests/wasi/Substitutes.hpp` whose test passed in that OS's JUnit report, over native services where
`ServiceRequirementRows` says the function touches the host (every `wasi:filesystem`, standard-stream, terminal,
`wasi:sockets` and `wasi:http` one). The obligations are two tables, never one count: WASI 0.3.2's, all six packages in
scope since P14b Task 18 (`--scope all`, the default; 128 obligations: `wasi:cli` 12, `wasi:clocks` 6, `wasi:filesystem`
26, `wasi:http` 38, `wasi:random` 5, `wasi:sockets` 41, `wasi:http/handler#handle` counted as export and import), and the
33 functions of D13's 14 interfaces (12 of them have functions; `terminal-input` and `terminal-output` hold only a
resource). At the P14a pin (clang-asan, Linux, 2026-12-20) P14a's 49 were whole (47 reached, `exit-with-code` and
`readlink-at` substituted), and the 0.2.9 layer 33 of 33, every one substituted. With P14b (macOS arm64, 2026-12-21)
both are whole again: 128 of 128 and 33 of 33. P14b's 79 are reached by the
`sockets` and `http` groups but for five, substituted over native services: `resolve-addresses` (the sockets guests
connect to literal addresses; `NameLookup.localhostLoopback` resolves through the system), TCP `get-is-listening` and
`get-remote-address` (`Tcp.bindConnectListenAccept`), UDP `get-address-family` (`Udp.addressFamilyIsTheCreatedOne`),
and `wasi:http/handler#handle` as an import, which only a `wasi:http/middleware` has (`Middleware.forwardsThroughClient`,
in `isoline_wasi_http_test`: a row's `binary` names the test binary, each binary checks its own rows' names, and the
CTest reads both binaries' JUnit reports from one directory per OS). P14a's pinned guests reach the layer only to report a
panic (its message through `get-stderr`, `check-write`, `write` and `blocking-flush`, and `get-environment` for
`RUST_BACKTRACE`), so a run in which every guest passes reaches none of it; P14b's `sockets-echo` prints through
`wasi:cli/stdout@0.2.9`, so `get-stdout`, `check-write`, `write` and `blocking-flush` are the suite's since then and
their substitutes are gone (`wasi-coverage` fails on a substitute the suite reaches on every OS). The `Wasi029Layer.*` cases call the layer's
own hosts: wasi:io's streams and error and the standard-stream and terminal getters over core-cpp's native streams on
files of a temporary directory (`testing/NativeStandardStreams.hpp`; a file is a blocking handle on every OS, its reads
and writes run on the fixture's loop, and a standard output opened for reading only gives the OS's own write failure),
and the monotonic clock and the environment over the fixture's doubles. Three dummy worlds (`tests/wasi/worlds/dummy.wit`:
P14a's WASI 0.3.2 packages without `wasi:sockets`, P14b's `wasi:sockets` and `wasi:http` imports, and the 14 interfaces
of the 0.2.9 layer) are checked in as components made by the pinned wasm-tools (`tests/wasi/worlds/make-dummy-worlds.sh`,
reproducible byte for byte), and `Coverage.linkerSatisfiesEveryImport` (P14a's and the layer's) and
`CoverageHttp.linkerSatisfiesEveryImport` (P14b's, its linker with wasi:http and the forwarding handler a middleware imports defined too) hold the host's linker to
satisfying every import of each. Across operating
systems, the workflow `.github/workflows/wasi-coverage.yml` builds with TLS (`ISOLINE_WITH_TLS`), runs the groups,
`isoline_wasi_test` and `isoline_wasi_http_test` on Linux, macOS and Windows, uploads each OS's call logs and JUnit
reports, and merges them with `wasi-coverage.py`, which fails on a
function some OS neither reached nor covered by a passed substitute. The merged table, `docs/wasi-coverage.md`, is that
job's artifact and is not checked in: a local run holds one OS's results, and a copy in the tree would go stale with
every test renamed or row added, with no gate to notice; the CTest writes this OS's table to
`out/<preset>/wasi-suite/wasi-coverage.md`.

#### D13's exception: the WASI 0.2 interfaces wasip3 toolchains still link

**WASI 0.2 is never supported, except the interfaces that wasip3 toolchains still link (this list), served from the
0.3 host** (P14a D13, the owner's ruling on #437). Rust's `wasm32-wasip3` target reaches its standard library through
WASI 0.2 (its stdout, `std::process::exit`, `std::env`, `std::thread::sleep`), so every guest it builds imports these
besides its WASI 0.3 interfaces. They are not general WASI 0.2 support: no other 0.2 interface is defined, a component
importing one is refused at instantiation naming it, and a 0.2 command (one exporting only `wasi:cli/run@0.2.x`) is
not a command to `isoline run`. Each interface is one row of `compat::wasi029Rows()`
(`src/isoline/wasi/compat/Wasi029.cpp`; `Wasi029Rows.exactlyTheLinkedInterfaces` holds the table to this list), so
the exception shrinks row by row, to nothing, once the toolchains stop linking them.

| Interface (`@0.2.9`) | Served from the 0.3 host by |
|---|---|
| `wasi:io/error` | an error resource carrying the failure's description (`to-debug-string`) |
| `wasi:io/poll` | `pollable` over what it waits for (a deadline on the loop, room in an output, standard input); `poll` and `block` wait on the guest's thread |
| `wasi:io/streams` | `output-stream` over the context's ordered standard output or error, which `wasi:cli/stdout@0.3.2`'s pumps share (one order, one write in flight); `input-stream` over standard input's claim and remainder, which `wasi:cli/stdin@0.3.2`'s streams share |
| `wasi:clocks/monotonic-clock` | 0.3's clock (the loop's); `subscribe-instant`/`-duration` are pollables over its deadlines |
| `wasi:cli/environment` | 0.3's: the granted arguments, environment and working directory |
| `wasi:cli/exit` | 0.3's: the context's exit request |
| `wasi:cli/stdin`, `stdout`, `stderr` | the streams above, over the context's standard streams |
| `wasi:cli/terminal-input`, `terminal-output` | 0.2.9's own handle types |
| `wasi:cli/terminal-stdin`, `terminal-stdout`, `terminal-stderr` | 0.3's terminal presence |

What blocks in WASI 0.2 (`poll`, `pollable.block`, the `blocking-*` methods) is a task over a synchronous type, which
the bindings generate from the `--blocking` rows of `tests/wasi/WasiBindings_test.cmake`: the linker takes an
asynchronous body for a sync type (a blocking host function), whose wait is a sync lower's of an async-typed function:
the guest's task (`wasi:cli/run@0.3.2#run` is async-lifted) waits on its own fiber, never the store or the loop. Writes are queued and never
block (`check-write` permits `WasiLimits::maxOutputBacklog` bytes queued); a write past the permit, a blocking write
of more than 4096 bytes and a `poll` of nothing trap, as the WIT says (`WasiHostFailure::IoContractBroken`).

**`wasi:cli/run@0.2.0`.** `isoline run` calls `wasi:cli/run@0.3.2#run` and nothing else: a guest exporting both is
run through 0.3.2, its 0.2.0 export never called, and a guest exporting only 0.2.0 is refused as no
`wasi:cli/command@0.3.2` component. The 0.2.0 export is the same program's entry point for a WASI 0.2 host, so calling
it as well would run the program twice; and a component that only a 0.2 host can start is a WASI 0.2 command, which
the exception does not cover.

## The component suites

The component model's suites (P11, D12) are imported by `scripts/import-spec-tests.py --suite component`
into `tests/<source>/<path>/`, one directory per `.wast` file, and run by CTest (label `component-spec`) on
the reference engine under the component suites' rules: an assertion's message is found as a substring,
of Isoline's message or of one of the suites' wordings of it (`tests/spec/ComponentWording.hpp`: Wasmtime's
and wasm-tools' texts for the same failure, by stage), and a core trap is worded as Wasmtime words it.
`tests/component-files.txt` names every file, pins its skip count, and the core and component features it
runs with, which the import derives from the file (wasm-tools' `;; RUN:` line, Wasmtime's `;;!`
directives, or the component model's `test/README.md`); wasm-tools' own tests run short of executing
anything, as its `wast` does: a component is validated, never instantiated, and an action is read.

| Source | Repository | Commit |
|---|---|---|
| `component-model` | [WebAssembly/component-model](https://github.com/WebAssembly/component-model) `test/` | `f78ac03c178ad0f51b307852087792f1f164dc34` |
| `component-wasm-tools` | [bytecodealliance/wasm-tools](https://github.com/bytecodealliance/wasm-tools) 1.263.0 `tests/cli/component-model/` | `7a2fa422cdf9aeeaf488a2acac8bc94a078bfa32` |
| `component-wasmtime` | [bytecodealliance/wasmtime](https://github.com/bytecodealliance/wasmtime) 52.0.1 `tests/misc_testsuite/component-model/`, a curated list | `f2806c6e85233af950703a0b7df4a804458563ed` |

The oracle is wasm-tools 1.264.0, whose component model submodule is at `1a743de6`; the `component-wasm-tools` suite is 1.263.0's tests, pinned apart from it. A command is skipped
only for a reason of `SkipReasons` (`tests/spec/SpecCheck.hpp`), which the runner refuses any other of:

- a rule of the importer's `FILE_SKIPS` skips a whole file: `gated <emoji>` for a gate Isoline refuses
  (🧵②, 📝, 🪙), `core feature cut <name>` for GC and custom descriptors, `legacy text indices` for the
  legacy text syntax;
- the component cut (`component.cut.features` in `scripts/tools.lock`: the oracle's features less GC,
  threads included, with the component model and the gates Isoline implements) changes a command's
  verdict: it is skipped for the gate or core feature that gives the suite's verdict back, as wasm-tools
  validates it;
- the pinned wasm-tools fails the directive: `upstream nyi.txt` in a file the suite's `nyi.txt` lists,
  else `oracle unavailable since <commit>`, recorded in `tests/component-skips.txt` with the suite's commit
  that introduced the expectation;
- `wasmtime restriction (restrictions.wast:<line>)`, recorded there too: Wasmtime refuses what the component
  model admits (a root import or export of a component, a re-exported host function), as the assert_invalid
  at that line of its `restrictions.wast` does with the same message (the names it quotes aside), and the
  pinned wasm-tools admits it;
- `diverges from CM pin (definitions.py:<line>)`, recorded there too: the suite asserts what the pinned
  canonical ABI does otherwise at that line;
- and every command that uses a skipped module, for its root's reason.

`task.return`'s options match its task's when the string encodings are equal and, where `task.return` names
a memory, the memory is the lift's; one that names none matches a lift with a memory. The pin's
`LiftOptions.equal` (definitions.py:599-601, which `canon_task_return` checks at 2296) compares the memory
too, so it traps there; Wasmtime 51 rules as Isoline does (`concurrent.rs`, `task_return`), which its
`cross-abi-calls` test needs: a lift with a memory returns a scalar result through a `task.return` without
one.

Two Wasmtime tests are not imported: `same-instance-call.wast` expects an entry check the pin's
`definitions.py` does not make, and `big-strings.wast` strings past its `MAX_STRING_BYTE_LENGTH`.

`waitable-set.drop` traps on a set that still has members ("cannot drop waitable set with members"), as
the pin's `WaitableSet.drop` does (`trap_if(len(self.elems) > 0)`, definitions.py:813); Wasmtime 51
checks only the set's waiters and drops a set with members. No suite asserts either way.

<!-- component-exclusions:begin -->
```text
component-wasmtime big-strings: it sends strings of 2^31 bytes, past the pin's MAX_STRING_BYTE_LENGTH of 2^28 - 1 (definitions.py:1337, trapped at definitions.py:1360), raises Wasmtime's own hostcall fuel through a `wasmtime` instance no other runtime has, and needs about 4 GiB of memory
component-wasmtime same-instance-call: it expects a call from an instance into a function it lifted itself to trap, an entry check the pin's synchronous entry (definitions.py:425-445, canon_lift at definitions.py:2056) does not make
```
<!-- component-exclusions:end -->

Skips by file and reason:

<!-- component-skips:begin -->
```text
component-model binary/binary: 3 × core feature cut gc
component-model binary/binary: 11 × upstream nyi.txt
component-model validation/kebab: 1 × upstream nyi.txt
component-wasm-tools attribute-order: 5 × gated 🔗
component-wasm-tools canon-names: 21 × gated 🔗
component-wasm-tools custom-descriptors: 7 × core feature cut custom-descriptors
component-wasm-tools error-context/error-context: 9 × gated 📝
component-wasm-tools gc/enum-types: 2 × core feature cut gc
component-wasm-tools gc/error-context: 2 × core feature cut gc
component-wasm-tools gc/flag-types: 2 × core feature cut gc
component-wasm-tools gc/futures: 2 × core feature cut gc
component-wasm-tools gc/gc: 14 × core feature cut gc
component-wasm-tools gc/lift-func-many-params: 1 × core feature cut gc
component-wasm-tools gc/lift-func-no-params: 1 × core feature cut gc
component-wasm-tools gc/list-types: 2 × core feature cut gc
component-wasm-tools gc/option-types: 6 × core feature cut gc
component-wasm-tools gc/primitive-types: 60 × core feature cut gc
component-wasm-tools gc/record-types: 4 × core feature cut gc
component-wasm-tools gc/resource-types: 4 × core feature cut gc
component-wasm-tools gc/result-types: 6 × core feature cut gc
component-wasm-tools gc/tuple-types: 4 × core feature cut gc
component-wasm-tools gc/variant-types: 6 × core feature cut gc
component-wasm-tools implements-version-suffix: 7 × gated 🔗
component-wasm-tools legacy-indices: 8 × legacy text indices
component-wasm-tools map: 1 × gated 📝
component-wasm-tools memory64/async: 2 × gated 📝
component-wasm-tools naming: 24 × gated 📡
component-wasm-tools nested-names: 1 × gated 🪺
component-wasm-tools shared-everything-threads/globals: 3 × gated 🧵②
component-wasm-tools shared-everything-threads/not-accepted: 3 × gated 🧵②
component-wasm-tools tags: 3 × core feature cut gc
component-wasm-tools values/start: 9 × gated 🪙
component-wasm-tools values/values: 18 × gated 🪙
component-wasmtime core-import-func-subtype: 2 × core feature cut gc
component-wasmtime core-type-out-of-group-deps: 6 × core feature cut gc
component-wasmtime empty-rec-groups: 3 × core feature cut gc
```
<!-- component-skips:end -->

Recorded skips, by line:

<!-- component-recorded-skips:begin -->
```text
component-model validation/attributes:88: oracle unavailable since fb27002f
component-model validation/attributes:92: oracle unavailable since fb27002f
component-model validation/outer-alias:106: oracle unavailable since f7c23034
component-wasm-tools async/threading:89: oracle unavailable since fd0a4f8a
component-wasm-tools async/threading:272: oracle unavailable since 61072ce2
component-wasm-tools async/threading-and-memory64:66: oracle unavailable since 61072ce2
component-wasm-tools resources:779: oracle unavailable since 11cf92cf
component-wasm-tools resources:1200: oracle unavailable since 042b9e6c
component-wasm-tools resources:1224: oracle unavailable since 042b9e6c
component-wasm-tools resources:1250: oracle unavailable since 042b9e6c
component-wasm-tools resources:1275: oracle unavailable since 042b9e6c
component-wasm-tools type-export-restrictions:319: oracle unavailable since 11cf92cf
component-wasmtime adapter:98: diverges from CM pin (definitions.py:425)
component-wasmtime import:2: wasmtime restriction (restrictions.wast:9)
component-wasmtime resources:1318: diverges from CM pin (definitions.py:1432)
component-wasmtime restrictions:2: wasmtime restriction (restrictions.wast:1)
component-wasmtime restrictions:6: wasmtime restriction (restrictions.wast:5)
component-wasmtime restrictions:10: wasmtime restriction (restrictions.wast:9)
component-wasmtime restrictions:17: wasmtime restriction (restrictions.wast:16)
component-wasmtime simple:25: wasmtime restriction (restrictions.wast:1)
component-wasmtime simple:31: wasmtime restriction (restrictions.wast:5)
component-wasmtime types:524: diverges from CM pin (definitions.py:1493)
component-wasmtime types:525: diverges from CM pin (definitions.py:1503)
```
<!-- component-recorded-skips:end -->

Divergences from the oracle (`tests/component-divergences.txt`), each checked by the runner:

<!-- component-divergences:begin -->
```text
component-wasm-tools very-nested:1871: message unexpected token
```
<!-- component-divergences:end -->

### Hostile components

Beyond the suites, a component is held to the host's memory and time under inputs made to break them.
`isoline_component_memory_test` (`tests/memory/ComponentMemory_test.cpp`, label `memory`, under the build's
memory cap) measures what the host holds with a counting allocator, through the whole path (`Component::load`,
`ComponentStore::instantiate`, a call), and asserts each bound as a ratio, at most 2.2 times at an input of 2n
what it holds at n (3.3 under the MSVC STL, whose vectors grow by 1.5, not 2), or as a refusal under a budget
the test sets, never as bytes per input:

| Case | Input | Bound |
|---|---|---|
| `deepTypes` | a list chain 50 000 and 100 000 deep | refused at `maxTypeDepth`, holding linearly |
| `doublingGraphs` | 500 and 1 000 levels of records naming the previous twice (effective size 2^n) | refused at `maxTypeSize`, holding linearly |
| `deepNesting` | components nested 45 and 90 deep, each instantiating the next; 101 and 1 100 deep | instantiated holding linearly; refused at `maxNesting` within the component's budget |
| `exponentialInstantiation` | 40 levels each instantiating the next twice (2^39 instances) | refused at a `maxInstantiationSteps` of 50 000 and 100 000, holding linearly in the steps; the store locks down |
| `lyingLengths` | results claiming 2^32 - 1 and 2^31 - 1 bytes, or a whole 4 MiB memory | `OutOfBounds`, or `LiveValueBytes` under a 64 KiB budget, before the host holds the claim |
| `recursiveSelfCalls` | 100 hops of a 100 MiB and a 200 MiB list, budget one and a half copies | fits, holding linearly; optimized builds only (`isoline_component_memory_test_heavy`), as it copies 40 GB |
| `handleCap` | 500 000 and 1 000 000 handles (the default `maxHandles`), then one more | held linearly; the one more traps `Handles` and locks the store down |
| `reverseDrops` | 50 000 and 100 000 resources made, then dropped from the last down | held linearly; making them again reuses every slot |

Four fuzz targets (`tests/fuzz/ComponentFuzzers.cmake`) check oracles on arbitrary inputs, built with
libFuzzer by the `clang-fuzz` and `clang-fuzz-asan` presets, and in every other build replaying their seeds
and committed findings (`tests/fuzz/regressions/<target>/`) as unit tests:

| Target | Input | Oracle |
|---|---|---|
| `isoline_component_decode_fuzzer` | bytes, decoded under the WASI 0.3 features | the encoding of a decoded component decodes to itself (the canonical form is a fixed point); a valid one plans into one plan per component |
| `isoline_component_lift_fuzzer` | one of eight fixed signatures, a string encoding, 16 core values and a memory | a lift charges exactly what its values hold, lowers again into a fresh memory and lifts back to equal values, and gives its charge back |
| `isoline_component_text_fuzzer` | text, compiled with the component forms | a component it reads from text decodes under every feature and encodes back to the same bytes (a binary form compiles to its bytes as they are, as wasm-tools compiles it: the decode target covers those) |
| `isoline_component_async_fuzzer` | one of six async scenarios (stream ping-pong, future relay, cancel race, forward chain, cooperative-thread yield, host stream with a deferred producer), its parameters and a scheduling seed | every engine returns the same values or traps with the same message, and each store gives back every live byte it charged once dropped |

The decode target starts from the imported suites and `tests/component` (each directory read recursively,
as libFuzzer reads a corpus); the text target from `tests/component` and every component form of the
suites' scripts, one `.wat` file each, which the build writes to `<build>/tests/fuzz/seeds/component_text`
(`isoline-component-fuzz-seeds`), since a whole script is no component text; the lift target from
`tests/fuzz/seeds/component_lift` (`tests/fuzz/make-component-lift-seeds.py`); the async target from
`tests/fuzz/seeds/component_async`, two per scenario (its campaign is in `tests/fuzz/README.md`). A campaign
runs each for 10 minutes on a `clang-fuzz-asan` tree:

    out/clang-fuzz-asan/tests/fuzz/isoline_component_decode_fuzzer -max_total_time=600 -rss_limit_mb=2048 \
        -timeout=10 <corpus> tests/component tests/component-model tests/component-wasm-tools tests/component-wasmtime

A finding is minimized (`-minimize_crash=1`) and committed to `tests/fuzz/regressions/<target>/` with its fix.

## Features

Suite paths are relative to the source's `test/` directory.

| Feature | Proposal | Spec revision | Suite source | Suite files |
|---|---|---|---|---|
| Wasm 1.0 (MVP, mutable-global import/export) | — | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/*.wast` |
| Sign-extension operators | [sign-extension-ops](https://github.com/WebAssembly/sign-extension-ops) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/i32.wast`, `core/i64.wast` |
| Non-trapping float-to-int | [nontrapping-float-to-int-conversions](https://github.com/WebAssembly/nontrapping-float-to-int-conversions) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/conversions.wast` |
| Multi-value | [multi-value](https://github.com/WebAssembly/multi-value) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/block.wast`, `core/func.wast`, `core/if.wast`, `core/loop.wast`, … |
| Reference types | [reference-types](https://github.com/WebAssembly/reference-types) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/ref_*.wast`, `core/table*.wast`, `core/select.wast` |
| Bulk memory | [bulk-memory-operations](https://github.com/WebAssembly/bulk-memory-operations) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/bulk-memory/*.wast` |
| 128-bit SIMD | [simd](https://github.com/WebAssembly/simd) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/simd/*.wast` |
| Tail calls | [tail-call](https://github.com/WebAssembly/tail-call) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/return_call*.wast` |
| Extended constant expressions | [extended-const](https://github.com/WebAssembly/extended-const) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/data.wast`, `core/elem.wast`, `core/global.wast` |
| Typed function references | [function-references](https://github.com/WebAssembly/function-references) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/call_ref.wast`, `core/br_on_*null.wast`, `core/ref_as_non_null.wast`, `core/local_init.wast`, `core/type-equivalence.wast`, … |
| Multiple memories | [multi-memory](https://github.com/WebAssembly/multi-memory) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/multi-memory/*.wast` |
| Relaxed SIMD | [relaxed-simd](https://github.com/WebAssembly/relaxed-simd) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/relaxed-simd/*.wast` |
| Garbage collection | [gc](https://github.com/WebAssembly/gc) | WebAssembly 3.0 (`wg-3.0`): decoding, validation and text; executed by both interpreters and the compiled engine (P20b) | `wasm3` | `core/gc/*.wast`, `core/ref_null.wast`, `core/type-canon.wast`, `core/type-rec.wast`, `core/type-equivalence.wast` |
| Exception handling (`exnref`) | [exception-handling](https://github.com/WebAssembly/exception-handling) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/exceptions/*.wast` |
| memory64 and table64 | [memory64](https://github.com/WebAssembly/memory64) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `core/memory64/*.wast` |
| Branch hinting | [branch-hinting](https://github.com/WebAssembly/branch-hinting) | WebAssembly 3.0 (`wg-3.0`) | `wasm3` | `custom/metadata.code.branch_hint/branch_hint.wast` |
| Custom annotations (text format) | [annotations](https://github.com/WebAssembly/annotations) | WebAssembly 3.0 (`wg-3.0`): `@custom` and `@name`, and branch hinting's `@metadata.code.branch_hint`; every other annotation is ignored | `wasm3` | `core/annotations.wast`, `custom/custom/custom_annot.wast`, `custom/name/name_annot.wast` |
| Wide arithmetic | [wide-arithmetic](https://github.com/WebAssembly/wide-arithmetic) (phase 4) | the proposal at the pinned commit | `wide-arithmetic` | `core/wide-arithmetic.wast` |
| Custom page sizes | [custom-page-sizes](https://github.com/WebAssembly/custom-page-sizes) (phase 3) | the proposal at the pinned commit | `custom-page-sizes` | `core/custom-page-sizes/*.wast` |
| Compact import section | [compact-import-section](https://github.com/WebAssembly/compact-import-section) (phase 4) | the proposal at the pinned commit | `compact-imports` | `core/compact-import-section/*.wast` |
| Threads (every engine) | [threads](https://github.com/WebAssembly/threads) (phase 4) | the proposal at the pinned commit | `threads` | `core/threads/*.wast`, the threads cases of `core/binary.wast`, `core/memory.wast`, `core/exports.wast`, and `core/ref_null.wast` (imported beside its 3.0 successor) |

## The compiled engine

The optimising compiler (`ExecutionEngine::Compiled`, x86-64 and arm64) runs the whole suite too, in both
execution modes: CTest registers `spec.compiled.production.<source>.<path>` and
`spec.compiled.deterministic.<source>.<path>` (labels `spec` and `compiled`) for every imported file, on hosts
with a compiled backend (an `isolineCompiledArchitectures` row of `src/isoline/CMakeLists.txt`,
`compiler::machine::targetRows()`) whose build pins the floating-point control register (not MSVC on arm64,
whose compiled engine refuses every load: `docs/embedding.md`, *Floating point*). The
runner drives the compiler below the API, so the compiler refuses a module by its use of a feature, not by
the feature set it was validated with: a module it refuses `UnsupportedFeature`, and every command on it or on
a module importing from it, is skipped with the reason `compiler: <feature> deferred to <plan>`, the plan
being the feature's `compiler::CompilerFeatureTable` row's: P5b, or P20b for garbage collection; none is since
P20b compiled garbage collection (Task 26), so nothing skips as deferred.
`tests/spec/compiled-skips.txt` pins those skips per file beside `files.txt`'s; every other refusal, and every
failed command, fails the file. A row of it may name an architecture (`X64` or `Arm64`, as
`compiler::machine::Architecture` spells them), and then counts on that target alone: a feature P5b stages for
one target while the other's lowering is still open (`CompilerFeatureTable`'s `lowered` column) is skipped only on
the other. CMake refuses an architecture it does not know at configure time (`spec-compiled-skips-*`, label
`lint`). In Deterministic mode the runner grants each outermost invocation
`requiredNativeStack()` of the default store limits and runs the script on a thread that holds it.

**Implementation limits.** The compiled engine compiles the subset `compiler::compiledFeatures()` names: every
feature of the table above, as roadmap row P5b completed it (tail calls, typed function references and wide
arithmetic are compiled since P5b-a's gate, Task 9, exception handling since P5b-b's, Task 17, and 128-bit SIMD and
relaxed SIMD since P5b-c's, Task 28), threads since P21b and garbage collection since P20b (Task 26). Every row of
`compiler::CompilerFeatureTable` is `Compiled`, so the compiled engine deviates from the interpreters in no
feature: `tests/spec/compiled-skips.txt` holds no row, and `tests/spec/object-outside.txt` none either, its last
rows having been the modules that needed GC's validation rules alone (a constant expression reading a defined
global, a recursion group), which an engine whose identity named the compiled part without GC could not decode. An
embedder's `api::Engine` of the compiled engine is constructed with features within that subset or a `Deferred`
row's (`compiler::admittedFeatures()`, checked), so it decodes and validates exactly the modules the other engines
do with those features. Compiled GC code roots the abstract stack in Deterministic mode and the live references
alone in Production (P20 D6), so Production may succeed where Deterministic runs out of GC heap, never the
reverse; the step counts are the same. Its own caps are `compiler::CompileLimits`, each refused with
a named `CompileRefused`: `maxFunctionInstructions` of 4'000'000 IR instructions per function, the block
parameter, branch argument, pool and live-in caps (`maxLiveInEntries`, 2^24 values live into blocks), and the
per-function code cap, derived from the function's shape (its body units, parameters, results and declared
locals, by `compiler::ArtifactExpansionTable`'s row for the target), at least 64 KiB and at most 64 MiB, plus 20
bytes per memory access for the fault sites the code may record (20 bytes each, guard-page mode only), the same in
either bounds mode.
A function's compile memory is its units' weights by class plus 187'854 bytes (`docs/compiler.md`), out of
`LoadLimits::maxCompileBytes`: the default 256 MiB compiles a function of about 270'400 plain units, or of 50'000
units of calls, and refuses a larger one `BudgetExceeded` before any of its work.

**Pinned totals**, per target and mode, over the 285 imported files (a row naming both targets pins each of
them):

| Targets | Mode | Commands passed | Skipped: pinned in files.txt | Skipped: deferred | Failed |
|---|---|---|---|---|---|
| x86-64 | Production | 66'053 | 0 | 0 | 0 |
| x86-64 | Deterministic | 66'053 | 0 | 0 | 0 |
| arm64 | Production | 66'053 | 0 | 0 | 0 |
| arm64 | Deterministic | 66'053 | 0 | 0 | 0 |

**On guard pages.** The compiled engine runs the whole suite, the derived scripts included, with its bounds
checks left to guard pages too (spec §7, opt-in): CTest registers
`spec.compiled-guard.<layout>.<mode>.<source>.<path>` (labels `spec`, `compiled` and `guardpages`) for both
published layouts and both modes, on the same hosts. The runner (`--bounds guard-parity|guard-capped`) installs
the process's fault handler, prepares its thread (`Engine::prepareThread()`), compiles every module for the
layout and reserves every memory with it (`Engine::defaultMemoryAllocator()`). `parity` is Wasmtime's layout
(4 GiB reservation, 32 MiB guard: index checks elided); `capped` is Contour's present one, a 32 MiB reservation
and a 32 MiB guard, where the index is checked and only the offset is left to the guard. A memory64 or
custom-page memory stays explicitly checked in either. Every out-of-bounds access whose check the layout
leaves to the guard faults, and the handler turns it into the trap the explicit check would have raised, with
the same steps; the totals are the explicit run's, command for command, with no skip of its own:

| Layout | Targets | Mode | Commands passed | Skipped: pinned in files.txt | Skipped: deferred | Failed | Derived commands |
|---|---|---|---|---|---|---|---|
| `parity` | x86-64 | Production | 66'053 | 0 | 0 | 0 | 0 |
| `parity` | x86-64 | Deterministic | 66'053 | 0 | 0 | 0 | 0 |
| `parity` | arm64 | Production | 66'053 | 0 | 0 | 0 | 0 |
| `parity` | arm64 | Deterministic | 66'053 | 0 | 0 | 0 | 0 |
| `capped` | x86-64 | Production | 66'053 | 0 | 0 | 0 | 0 |
| `capped` | x86-64 | Deterministic | 66'053 | 0 | 0 | 0 | 0 |
| `capped` | arm64 | Production | 66'053 | 0 | 0 | 0 | 0 |
| `capped` | arm64 | Deterministic | 66'053 | 0 | 0 | 0 | 0 |

ThreadSanitizer's run excludes the `guardpages` label (sanitizer jobs do not run guard mode); AddressSanitizer's
runs them with Isoline's handler allowed over its own. The guard rows run wherever the suite runs compiled code
through the engine: x86-64 (Linux, Windows, macOS Intel) and, since P6, arm64 (Linux arm64 natively and under
qemu, macOS on Apple silicon), with the same `spec.compiled-guard.*` rows and totals; Windows on arm64 withholds
the compiled engine while its float row is portable, so it runs none. FreeBSD's job runs the `[guardpages]`
unit cases instead, in both of its protection-fault translations.

The totals are the same on both backends while no feature is staged for one target alone: the runner fails a
file whose skips differ from the pinned ones, so arm64 passes exactly the commands x86-64 does, in each mode,
under qemu's `max` CPU (PAC, BTI, FEAT_CSSC and FEAT_AFP) and its `cortex-a53` (ARMv8.0, none of them). A
pull request that stages a feature for one target splits the rows above per target.

**The x86-64/arm64 asymmetry.** One cap differs by target: the code one module may span
(`ITarget::codeLimit()`), which its call and branch forms must reach from its first byte to its last. x86-64's
`call` and `jmp rel32` reach 2 GiB − 1; arm64's `b` and `bl` reach ±128 MiB, so `compiler::arm64::Arm64CodeLimit`
is 128 MiB. A module past its target's cap is refused `ArtifactTooLarge` before it is encoded, and no spec module
comes near either (checked against the code by `Arm64Hostile.codeLimitIsPublished`):

<!-- code-limits:begin -->
- x86-64: 2147483647 bytes.
- arm64: 134217728 bytes.
<!-- code-limits:end -->

Within a function, arm64's conditional branches reach ±1 MiB (`b.cond`, `cbz`, `cbnz`) and ±32 KiB (`tbz`,
`tbnz`). A branch past its reach, to a block or to an out-of-line path or trap site after the body, is relaxed
into the inverted branch over a `b`, selected per branch by its row's fixup range, so a function of any size
within the code limit compiles (`Arm64Hostile.threeMebibyteFunctionRuns` runs one of more than 3 MiB). Each
architecture reserves a function's compile memory by its own weight column (`docs/compiler.md`), measured on
its own backend, so the refusal before a function's peak holds on both. P5's hostile-input suite runs against
x86-64 (`Hostile.*`) and against arm64 under each of its ABI rows (`Arm64Hostile.*`).

**Derived scripts.** A file whose deferred skips are a few fields of a module that is otherwise in scope runs on
compiled code as a derivation too: `scripts/derive-spec-tests.py` strips the fields that use typed function
references or exception handling (and what names them, the commands on them, and the later commands on a module
whose stripped action they depend on) from the verbatim import, and imports the result with the pinned oracle
into `tests/spec/derived/<source>/<path>/`, each with a provenance header naming the upstream file and its
SHA-256. `tests/spec/derived/files.txt` lists them; CTest runs each on the reference interpreter
(`spec.derived.*`, which shows the stripped script still means what it asserts) and on the compiled engine in
both modes (`spec.compiled.<mode>.derived.*`), and `spec-derived-current` fails when a derivation is stale or
this page's totals are not `files.txt`'s and `compiled-skips.txt`'s sums. No derived file is left since P5b's
flips (Tasks 9 and 17), which compile both features the derivations stripped.

The derivations of files that stripped typed function references alone (`core/br_table`, `core/linking`,
`core/ref_is_null`, `core/unreached-valid`, `core/table`, `core/bulk-memory/table-sub` and `core/ref`) were
deleted when the feature's row flipped (P5b Task 9, Decision D2): those files run whole on compiled code.

**Uncovered in scope.** Every other file with deferred skips was about a deferred proposal as a whole (SIMD,
relaxed SIMD, exception handling), except one, which no stripping keeps meaningful:
`compact-imports core/compact-import-section/imports-compact` (a compact import group's items are named by
position, so dropping its tags renumbers every later import). Typed function references, tail calls and wide
arithmetic are compiled on both targets (P5b Tasks 3, 4, 6 and 7, their rows flipped together by Task 9): their
files, the `return_call*` ones and `wide-arithmetic core/wide-arithmetic`, run whole. Exception handling compiles on
both targets (P5b Tasks 14 and 15) and is offered since its row flipped to `Compiled` (Task 17, the P5b-b gate): the
exception scripts, `imports`, `instance`, `custom/name/name_annot` and
`compact-imports core/compact-import-section/imports-compact` run whole (P5b Task 16), through the object route too.
SIMD and relaxed SIMD compile on both targets (P5b Tasks 21 to 23 on x86-64, 25 and 26 on arm64) and are offered
since their rows flipped to `Compiled` (Task 28, the P5b-c gate): `core/simd/*` and `core/relaxed-simd/*` run whole,
through the object route too. No derivation is left.

### Through objects

The compiled engine's code also runs through the ahead-of-time cache's object format (`spec.compiled-object.*`
and, on guard pages, `spec.compiled-object-guard.*`, label `object`): each module is precompiled, sealed into
an object under a fixed test key, then verified, or accepted from the trusted channel, and loaded back from
the object's bytes, with the same skips and the same assertions as a fresh compile. The object format is
version 9 (`cache::ObjectFormatVersion`; [cache.md](cache.md)): a change to the format bumps it, an object of
another version is a miss, and nothing is migrated. A module of a `Staged` feature would stay outside the route:
the engine does not offer the feature, so it precompiles no such module, and the runner falls back to its own
compile, as many times per file as `tests/spec/object-outside.txt` pins, and no object carries a staged feature's
code (`StagedFeatures.*`). P5b's gates flipped typed function references, tail calls and wide arithmetic (Task 9),
exception handling (Task 17) and SIMD with relaxed SIMD (Task 28), the last staged rows, so the file pins no module:
every module of every object-route run goes through the object.

## The oracle

The language Isoline accepts is exactly what the pinned oracle accepts:

<!-- command: examples/website/commands/conformance.sh#oracle -->
```sh
wasm-tools validate --features=wasm3,threads,wide-arithmetic,compact-imports,custom-page-sizes <module.wasm>
```

with `wasm-tools` at the version `scripts/tools.lock` pins, and the features its `oracle.features` names:
the whole 3.0 release, garbage collection included, and threads. wasm-tools' `wasm3` group includes threads,
and the oracle names `threads` explicitly: the threads suite is imported, and Isoline validates shared
memories and atomic instructions. The importer runs the oracle on the module of every command of every suite
source, a quote module's included, and any disagreement between the oracle and the suite fails the import.
Nothing is cut, and nothing is skipped but the unrunnable proposals' (below): every module the suites give as
text is read, and every
assertion about text (`assert_malformed` of a quote module, `assert_malformed_custom`, the annotations
of `annotations.wast`, `custom_annot.wast`, `name_annot.wast` and `branch_hint.wast`) runs.

## Pending

While P20 gave the engines garbage collection, an engine that did not execute it yet refused a valid module
that holds a GC instruction in a function body, as a proposal its row leaves unrunnable
(`ValidationErrorCode::UnsupportedProposal` naming garbage collection, `validate::UnrunnableProposals`). Every
engine executes GC now: the reference interpreter since P20 Task 12, the fast one since Task 16 and the compiled
engine since P20b Task 26. Every command of the suite runs on each of them, under the copying collector and again
under the stress collector (`spec.reference-stress.*`, `spec.interpreter-stress.<dispatch>.*` on every dispatch,
and `spec.compiled-stress.<mode>.*` in both compiled modes), which collects and moves every object at every
safepoint. A GC instruction in a constant expression the runtime evaluates, allocating in the store's GC heap. The
runner reported such a module as
pending, and every command that uses it: an action on it, its registration, an instance of its
definition, and a module or assertion importing from its registration. Each was pending for its engine,
`pending: <engine> (<task>)`, one row of `PendingRows` (`tests/spec/SpecCheck.hpp`) each; Tasks 12 and 17
deleted the two rows, so none is left. A refusal
never answers an
assertion that a module is malformed or invalid: it comes after validation, so such an assertion fails.
Each file pins its count per engine in `tests/spec/files.txt`, `pending reference:<n> interpreter:<n>`,
which CTest passes the runner, so a pending command never appears or goes unnoticed; the task that does
the work deletes its rows and the counts go to 0, and `scripts/check-conformance.py --gate`, run by P20
Task 19's gate, refuses any count left. Generated and checked as the exclusions are,
`<source> <path>: reference <n>, interpreter <n>`:

<!-- pending:begin -->
```text
```
<!-- pending:end -->

## Unrunnable proposals

A proposal the oracle admits that Isoline's engines do not run yet is a row of the importer's `UNRUNNABLE`
table, with the task that makes it run. A module the suite expects valid that the oracle without the
proposal's feature rejects is loaded only, an `unrunnable` entry `<feature>: runs from <task>: <oracle
message>`: its parity against the oracle's binary is checked, it is decoded and typed in full, and validation
must refuse it as an unsupported proposal, so the encoder, the decoder and the validator are held to every
such module now. Only its run is skipped, with every command that uses it; the suite's assertions that a
module is invalid or malformed still run. A module that uses one (in a thread that shares it, or importing from
its registration) is loaded only too when it needs the proposal itself, with its own reason, so the litmus and
thread modules are held to the same checks. Lifting the row turns both into commands that run, and the pinned
counts of its files fall with it. Generated by `scripts/check-conformance.py --update`, one line per file
and row, `<source> <path>: <n> skipped, <m> loaded only, <feature>: runs from <task>`.

None is unrunnable today: threads, the last row, runs on every engine.

<!-- unrunnable:begin -->
```text
```
<!-- unrunnable:end -->

## Selections

The files imported in part, from `tests/spec/selections.txt`: only the commands that start on the lines
named are kept, every other one blanked with its newlines, so that each keeps its line. Generated the
same way, `<source> <path>: lines <line>…`.

<!-- selections:begin -->
```text
threads core/binary: lines 776 785 823 833
threads core/exports: lines 204 205 206 207 208 209
threads core/memory: lines 9 10 12
```
<!-- selections:end -->

## Exclusions

Generated by `scripts/check-conformance.py --update` from the `exclude` rows of
`tests/spec/files.txt` (a `skip` entry of an imported oracle fails the check, as the importer writes
none); the CTest test `conformance-doc-current` fails when it is not current. Each line is an excluded
file, `<source> <path>: <reason>`.

<!-- exclusions:begin -->
```text
threads core/address: superseded by wasm3 core/address
threads core/align: superseded by wasm3 core/align
threads core/binary-leb128: superseded by wasm3 core/binary-leb128
threads core/block: superseded by wasm3 core/block
threads core/br: superseded by wasm3 core/br
threads core/br_if: superseded by wasm3 core/br_if
threads core/br_table: superseded by wasm3 core/br_table
threads core/bulk: superseded by wasm3 core/bulk-memory/bulk
threads core/call: superseded by wasm3 core/call
threads core/call_indirect: superseded by wasm3 core/call_indirect
threads core/comments: superseded by wasm3 core/comments
threads core/const: superseded by wasm3 core/const
threads core/conversions: superseded by wasm3 core/conversions
threads core/custom: superseded by wasm3 core/custom
threads core/data: superseded by wasm3 core/data
threads core/elem: superseded by wasm3 core/elem
threads core/endianness: superseded by wasm3 core/endianness
threads core/f32: superseded by wasm3 core/f32
threads core/f32_bitwise: superseded by wasm3 core/f32_bitwise
threads core/f32_cmp: superseded by wasm3 core/f32_cmp
threads core/f64: superseded by wasm3 core/f64
threads core/f64_bitwise: superseded by wasm3 core/f64_bitwise
threads core/f64_cmp: superseded by wasm3 core/f64_cmp
threads core/fac: superseded by wasm3 core/fac
threads core/float_exprs: superseded by wasm3 core/float_exprs
threads core/float_literals: superseded by wasm3 core/float_literals
threads core/float_memory: superseded by wasm3 core/float_memory
threads core/float_misc: superseded by wasm3 core/float_misc
threads core/forward: superseded by wasm3 core/forward
threads core/func: superseded by wasm3 core/func
threads core/func_ptrs: superseded by wasm3 core/func_ptrs
threads core/global: superseded by wasm3 core/global
threads core/i32: superseded by wasm3 core/i32
threads core/i64: superseded by wasm3 core/i64
threads core/if: superseded by wasm3 core/if
threads core/imports: superseded by wasm3 core/imports
threads core/inline-module: superseded by wasm3 core/inline-module
threads core/int_exprs: superseded by wasm3 core/int_exprs
threads core/int_literals: superseded by wasm3 core/int_literals
threads core/labels: superseded by wasm3 core/labels
threads core/left-to-right: superseded by wasm3 core/left-to-right
threads core/linking: superseded by wasm3 core/linking
threads core/load: superseded by wasm3 core/load
threads core/local_get: superseded by wasm3 core/local_get
threads core/local_set: superseded by wasm3 core/local_set
threads core/local_tee: superseded by wasm3 core/local_tee
threads core/loop: superseded by wasm3 core/loop
threads core/memory_copy: superseded by wasm3 core/bulk-memory/memory_copy
threads core/memory_fill: superseded by wasm3 core/bulk-memory/memory_fill
threads core/memory_grow: superseded by wasm3 core/memory_grow
threads core/memory_init: superseded by wasm3 core/bulk-memory/memory_init
threads core/memory_redundancy: superseded by wasm3 core/memory_redundancy
threads core/memory_size: superseded by wasm3 core/memory_size
threads core/memory_trap: superseded by wasm3 core/memory_trap
threads core/names: superseded by wasm3 core/names
threads core/nop: superseded by wasm3 core/nop
threads core/ref_func: superseded by wasm3 core/ref_func
threads core/ref_is_null: superseded by wasm3 core/ref_is_null
threads core/return: superseded by wasm3 core/return
threads core/select: superseded by wasm3 core/select
threads core/simd/simd_address: superseded by wasm3 core/simd/simd_address
threads core/simd/simd_align: superseded by wasm3 core/simd/simd_align
threads core/simd/simd_bit_shift: superseded by wasm3 core/simd/simd_bit_shift
threads core/simd/simd_bitwise: superseded by wasm3 core/simd/simd_bitwise
threads core/simd/simd_boolean: superseded by wasm3 core/simd/simd_boolean
threads core/simd/simd_const: superseded by wasm3 core/simd/simd_const
threads core/simd/simd_conversions: superseded by wasm3 core/simd/simd_conversions
threads core/simd/simd_f32x4: superseded by wasm3 core/simd/simd_f32x4
threads core/simd/simd_f32x4_arith: superseded by wasm3 core/simd/simd_f32x4_arith
threads core/simd/simd_f32x4_cmp: superseded by wasm3 core/simd/simd_f32x4_cmp
threads core/simd/simd_f32x4_pmin_pmax: superseded by wasm3 core/simd/simd_f32x4_pmin_pmax
threads core/simd/simd_f32x4_rounding: superseded by wasm3 core/simd/simd_f32x4_rounding
threads core/simd/simd_f64x2: superseded by wasm3 core/simd/simd_f64x2
threads core/simd/simd_f64x2_arith: superseded by wasm3 core/simd/simd_f64x2_arith
threads core/simd/simd_f64x2_cmp: superseded by wasm3 core/simd/simd_f64x2_cmp
threads core/simd/simd_f64x2_pmin_pmax: superseded by wasm3 core/simd/simd_f64x2_pmin_pmax
threads core/simd/simd_f64x2_rounding: superseded by wasm3 core/simd/simd_f64x2_rounding
threads core/simd/simd_i16x8_arith: superseded by wasm3 core/simd/simd_i16x8_arith
threads core/simd/simd_i16x8_arith2: superseded by wasm3 core/simd/simd_i16x8_arith2
threads core/simd/simd_i16x8_cmp: superseded by wasm3 core/simd/simd_i16x8_cmp
threads core/simd/simd_i16x8_extadd_pairwise_i8x16: superseded by wasm3 core/simd/simd_i16x8_extadd_pairwise_i8x16
threads core/simd/simd_i16x8_extmul_i8x16: superseded by wasm3 core/simd/simd_i16x8_extmul_i8x16
threads core/simd/simd_i16x8_q15mulr_sat_s: superseded by wasm3 core/simd/simd_i16x8_q15mulr_sat_s
threads core/simd/simd_i16x8_sat_arith: superseded by wasm3 core/simd/simd_i16x8_sat_arith
threads core/simd/simd_i32x4_arith: superseded by wasm3 core/simd/simd_i32x4_arith
threads core/simd/simd_i32x4_arith2: superseded by wasm3 core/simd/simd_i32x4_arith2
threads core/simd/simd_i32x4_cmp: superseded by wasm3 core/simd/simd_i32x4_cmp
threads core/simd/simd_i32x4_dot_i16x8: superseded by wasm3 core/simd/simd_i32x4_dot_i16x8
threads core/simd/simd_i32x4_extadd_pairwise_i16x8: superseded by wasm3 core/simd/simd_i32x4_extadd_pairwise_i16x8
threads core/simd/simd_i32x4_extmul_i16x8: superseded by wasm3 core/simd/simd_i32x4_extmul_i16x8
threads core/simd/simd_i32x4_trunc_sat_f32x4: superseded by wasm3 core/simd/simd_i32x4_trunc_sat_f32x4
threads core/simd/simd_i32x4_trunc_sat_f64x2: superseded by wasm3 core/simd/simd_i32x4_trunc_sat_f64x2
threads core/simd/simd_i64x2_arith: superseded by wasm3 core/simd/simd_i64x2_arith
threads core/simd/simd_i64x2_arith2: superseded by wasm3 core/simd/simd_i64x2_arith2
threads core/simd/simd_i64x2_cmp: superseded by wasm3 core/simd/simd_i64x2_cmp
threads core/simd/simd_i64x2_extmul_i32x4: superseded by wasm3 core/simd/simd_i64x2_extmul_i32x4
threads core/simd/simd_i8x16_arith: superseded by wasm3 core/simd/simd_i8x16_arith
threads core/simd/simd_i8x16_arith2: superseded by wasm3 core/simd/simd_i8x16_arith2
threads core/simd/simd_i8x16_cmp: superseded by wasm3 core/simd/simd_i8x16_cmp
threads core/simd/simd_i8x16_sat_arith: superseded by wasm3 core/simd/simd_i8x16_sat_arith
threads core/simd/simd_int_to_int_extend: superseded by wasm3 core/simd/simd_int_to_int_extend
threads core/simd/simd_lane: superseded by wasm3 core/simd/simd_lane
threads core/simd/simd_linking: superseded by wasm3 core/simd/simd_linking
threads core/simd/simd_load: superseded by wasm3 core/simd/simd_load
threads core/simd/simd_load16_lane: superseded by wasm3 core/simd/simd_load16_lane
threads core/simd/simd_load32_lane: superseded by wasm3 core/simd/simd_load32_lane
threads core/simd/simd_load64_lane: superseded by wasm3 core/simd/simd_load64_lane
threads core/simd/simd_load8_lane: superseded by wasm3 core/simd/simd_load8_lane
threads core/simd/simd_load_extend: superseded by wasm3 core/simd/simd_load_extend
threads core/simd/simd_load_splat: superseded by wasm3 core/simd/simd_load_splat
threads core/simd/simd_load_zero: superseded by wasm3 core/simd/simd_load_zero
threads core/simd/simd_splat: superseded by wasm3 core/simd/simd_splat
threads core/simd/simd_store: superseded by wasm3 core/simd/simd_store
threads core/simd/simd_store16_lane: superseded by wasm3 core/simd/simd_store16_lane
threads core/simd/simd_store32_lane: superseded by wasm3 core/simd/simd_store32_lane
threads core/simd/simd_store64_lane: superseded by wasm3 core/simd/simd_store64_lane
threads core/simd/simd_store8_lane: superseded by wasm3 core/simd/simd_store8_lane
threads core/skip-stack-guard-page: superseded by wasm3 core/skip-stack-guard-page
threads core/stack: superseded by wasm3 core/stack
threads core/start: superseded by wasm3 core/start
threads core/store: superseded by wasm3 core/store
threads core/switch: superseded by wasm3 core/switch
threads core/table: superseded by wasm3 core/table
threads core/table-sub: superseded by wasm3 core/bulk-memory/table-sub
threads core/table_copy: superseded by wasm3 core/bulk-memory/table_copy
threads core/table_fill: superseded by wasm3 core/bulk-memory/table_fill
threads core/table_get: superseded by wasm3 core/table_get
threads core/table_grow: superseded by wasm3 core/table_grow
threads core/table_init: superseded by wasm3 core/bulk-memory/table_init
threads core/table_set: superseded by wasm3 core/table_set
threads core/table_size: superseded by wasm3 core/table_size
threads core/token: superseded by wasm3 core/token
threads core/tokens: superseded by wasm3 core/token
threads core/traps: superseded by wasm3 core/traps
threads core/type: superseded by wasm3 core/type
threads core/unreachable: superseded by wasm3 core/unreachable
threads core/unreached-invalid: superseded by wasm3 core/unreached-invalid
threads core/unreached-valid: superseded by wasm3 core/unreached-valid
threads core/unwind: superseded by wasm3 core/unwind
threads core/utf8-custom-section-id: superseded by wasm3 core/utf8-custom-section-id
threads core/utf8-import-field: superseded by wasm3 core/utf8-import-field
threads core/utf8-import-module: superseded by wasm3 core/utf8-import-module
threads core/utf8-invalid-encoding: superseded by wasm3 core/utf8-invalid-encoding
```
<!-- exclusions:end -->

## Expected divergences

Where Isoline reports another error of a malformed text module first than the reference interpreter
does, or its decoder names a malformed binary module's error otherwise than the suite's interpreter does,
`tests/spec/divergences.txt` records Isoline's message for that `assert_malformed` or
`assert_malformed_custom`, the file's oracle carries it as a `message` entry, and the runner requires exactly that message instead of the suite's: the
assertion still runs, and the divergence is listed here rather than hidden as a skip. Generated and
checked the same way, from the `message` entries of the `.oracle` manifests,
`<source> <path>:<wast line>: <Isoline's message>`.

<!-- divergences:begin -->
```text
threads core/binary:777: malformed limits flags
threads core/binary:786: malformed limits flags
```
<!-- divergences:end -->

### Parity divergences

Where the oracle's binary of a module given as text is known to be wrong, so that Isoline's canonical
encoding differs from it, `tests/spec/divergences.txt` records the first offset the two differ at, the
SHA-256 of Isoline's canonical encoding and why, and the file's oracle carries it as a `parity` entry,
`0x<offset> sha256:<digest> <reason>`. The runner then requires the parity check to fail at exactly
that offset, with Isoline's encoding having exactly that digest: a divergence that goes away or moves
fails as stale, and so does any later change to Isoline's encoding, behind the offset as well as before
it, and the command still runs. What the row cannot see is a second difference already behind the
offset when it is recorded: checking there is none is the job of whoever records the row. Generated
and checked the same way, from the `parity` entries, `<source> <path>:<wast line>: 0x<offset>
sha256:<digest> <reason>`.

<!-- parity-divergences:begin -->
```text
wasm3 core/type-rec:45: 0x9 sha256:f42d91f12f80836a8e2d8ca253dcb1231f54d64a8bbabe338adde402ac811711 wasm-tools never takes a type written in (rec …) as a function's implicit type; the reference parser's inline_functype takes the first final function type alone in its group, $ft
wasm3 core/type-rec:185: 0x9 sha256:6a1e443ba9cbe7844b86d121207b766e28d7dc5fc13b8537bf5f0f5244d4e18b wasm-tools never takes a type written in (rec …) as a function's implicit type; the reference parser's inline_functype takes the first final function type alone in its group, $f2
wasm3 core/type-rec:197: 0x9 sha256:da5252406cfe8cc3f7b57689ee2126eb59cd6f7e124e04a027eb414e5b3f0aca wasm-tools never takes a type written in (rec …) as a function's implicit type; the reference parser's inline_functype takes the first final function type alone in its group, $t
```
<!-- parity-divergences:end -->

### Other divergences

Two more places where Isoline reads text other than one of its references does, neither reached by an
assertion of the suites:

- **An implicit type spelled two ways.** `(func (param (ref $t)))` and `(func (param (ref 0)))`, where
  `$t` is type 0, use one implicit type in Isoline, as in the reference interpreter (`parser.mly`'s
  `inline_functype` resolves the identifier before it looks the type up). The pinned wasm-tools
  1.263.0 appends a second, identical type for the second spelling. Only `ref.wast` mixes the
  spellings, never two in one module, so its parity holds.
- **Instances in scripts.** The script reader refuses `(module instance)` that names no definition
  ("a module instance must name its definition"), where the reference instantiates the latest one, and
  an assertion about a module instance (`assert_trap`, `assert_unlinkable` of `(module instance …)`:
  "an assertion on a module instance is not supported"); it accepts `(module definition …)` there. The
  suites use none of these forms.

### Stream copies in chunks

A stream copy between a reader and a writer moves its elements in chunks (`copyElements()`,
`src/isoline/component/runtime/Streams.cpp`): 4 KiB of bytes for integers, or `CopyChunkElements` through
the lift and the lower, so that what it holds lifted is bounded by a chunk rather than by the copy's count.
The pinned definitions.py (`End.copy`) and Wasmtime 51 lift every element before they lower any. Each
chunk is lifted wholly before it is lowered, so a copy that completes writes what theirs writes. One that
traps partway differs: the chunks before the trap are already written, and their owns are already in the
reader's table, where the reference has written nothing. The store locks down on the trap, so no guest
code sees the difference; only an embedder that reads guest memory afterwards could.

### `thread.new-indirect` never returns -1

The pinned definitions.py (`canon_thread_new_indirect`, component-model 38db7ee) lets a host return -1 from
`thread.new-indirect` nondeterministically, outside the deterministic profile, in case of resource
exhaustion. Isoline never does: a new thread past the instance's room traps, in every execution mode, so a
guest that would have handled the -1 traps instead. The deterministic profile never returns -1 either, and
no assertion of the suites reaches it.

### Annotations beyond the reference

The reference interpreter's `@name` handler (`interpreter/custom/handler_name.ml` at `wg-3.0`) names
the module, functions and tags only, and refuses the rest as "not yet supported". Isoline reads `@name`
where wasm-tools does, directly after an entity's optional identifier, and so names what the reference
refuses or places differently. No assertion of the suite reaches any of these:

- globals, memories, tables, element and data segments, and types, which the reference refuses;
- parameters and locals, `(param $x? (@name "…") t)`, which it refuses as "local names not yet
  supported", and block labels, which it does not name;
- a function's `@name` only right after its identifier, where the reference takes one anywhere before
  its type use, `(func (export "e") (@name "f"))` included;
- a tag's `@name` right after its identifier, where the reference takes one anywhere before the tag's
  end.

Every `@name` Isoline does not place is "misplaced @name annotation", where the reference reports some
of those as "@name annotation: misplaced annotation". Beyond names: a branch hint annotation with no
contents is "invalid hint value", where the reference fails on it, and an unknown annotation outside
the module form is ignored, where the reference refuses every annotation it leaves outside a module as
"misplaced annotation", as Isoline does a known one.
