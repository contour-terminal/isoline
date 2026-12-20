# JavaScript guests

JavaScript runs on Isoline as a **guest**: a JavaScript engine compiled to WebAssembly, run by Isoline's
engines like any other core module. Nothing in Isoline knows about JavaScript. The engine is
[QuickJS-ng](https://github.com/quickjs-ng/quickjs) 0.18.0, whose release amalgamation `scripts/tools.lock`
pins by SHA-256 (`quickjs.*`), compiled by the pinned wasi-sdk 34 (`clang 23.1.0-wasi-sdk`) into core modules
that use no WASI.

## What is tested

`tests/guests/quickjs/quickjs.wasm` is the conformance guest, committed and pinned in
`tests/guests/quickjs/guest.lock` the way the benchmark guests are pinned in `benchmarks/guests.lock`. Its
one import is `env.print(i32 bytes, i32 length)`, one printed line. It exports `run(i32 script) -> i64`, which
evaluates one embedded script in a fresh QuickJS runtime and returns the FNV-1a hash of every line it printed,
and `script_count` and `script_name`. Its 12 scripts are embedded at build time:

| script | what it exercises |
|---|---|
| `01-arith.js` | number formatting, `Math`, `BigInt`, 32-bit integer operators |
| `02-closures.js` | closures, generators, classes with private fields, promises and `async` |
| `03-gc-cycles.js` | 10 rounds of 1000-object cycles, which only the cycle collector frees |
| `03-objects.js` | objects, `Map`, `WeakMap`, `Proxy`, symbols, typed arrays |
| `04-strings.js` | strings, Unicode, normalization, URI coding, template literals |
| `05-regex.js` | named groups, lookbehind, `\p{L}`, sticky and dotAll flags |
| `06-json.js` | `JSON` with a reviver, `toJSON`, parse errors |
| `07-exceptions.js` | exceptions, `finally` order, `Error` subclasses, `AggregateError`, stack overflow |
| `08-test262.js` | 16 test262-style cases of 19 asserts (`assert.sameValue`, `assert.throws`), one failing on purpose |
| `09-splay.js`, `10-richards.js` | Octane's Splay (a splay tree under allocation and GC pressure, at 2000 nodes instead of 8000: `benchmarks/splay-size.js`) and Richards, one iteration, each checking its own result |
| `11-json-roundtrip.js` | a JSON round trip of 400 rows |

`isoline_quickjs_guest_test` (CTest label `guest`, one entry per script, `isoline_quickjs_guest.<script>`, so
that `ctest -j` runs them side by side) runs every script on every engine of the build, the rows
of `EngineRowTable` (`src/isoline/api/testing/EngineRows.hpp`): the reference interpreter and the interpreter
under each dispatch it compiled. The compiled engine joins the suite by joining that table. Each script's
printed lines must equal `tests/guests/quickjs/expected/<script>.txt`, and `run()` must return the hash of
exactly what the host received. A script's reach is matched against each row's cost (`EngineRow::cost`): the
reference interpreter, the oracle, skips the three scripts that take it minutes under a sanitizer
(`ScriptReach::FastEngines`: `03-gc-cycles.js` and the two Octane benchmarks), and runs the rest, `03-objects.js`
among them; the fast engines run them all.

The guest is deterministic by construction. Its clock is fixed at 2026-01-01T00:00:00Z (`Date.now()` and
`Math.random()`'s seed). Its **recursion cap is pinned**: each JS call is a C recursion of QuickJS's
interpreter on the guest's shadow stack, and left at QuickJS's default, deep recursion meets an engine's own
call-depth or native-stack limit first, which differs between engines (Wasmtime traps where Isoline does not).
The guest caps QuickJS's stack at 128 KiB (`GUEST_JS_STACK_BYTES` in `src/runtime.h`), so unbounded recursion
is a `RangeError` at the same JS depth on every engine, 388 frames. `expected/07-exceptions.txt` is the one pin:
its `overflow RangeError Maximum call stack size exceeded 388` line holds every engine, the reference included,
to that depth.

QuickJS needs `malloc`, the `mem*` and `str*` functions, libm and `snprintf`, which the guest takes from
wasi-libc's `libc.a`: a static archive contributes only the members referenced, and `src/shim.c` shadows each
member that would import from WASI (the clock, `abort`, the stdio sinks, the `FILE` lock). The build checks
the import section after every link, and the test checks it again: nothing of WASI preview 1 is supported or
used. QuickJS gets memory, a fixed clock, no file system, no `Intl`, no threads and no `os`/`std` modules.

`tests/guests/quickjs/build-guest.sh` rebuilds the guest and its lock from the pinned amalgamation and Octane
sources; it is maintainer tooling, as `benchmarks/build-guests.sh` is, and neither a build nor a test runs it.

### Non-blocking for now

Every build with tests compiles the suite, and the test presets leave its label out
(`isoline-test-common`'s exclude list in `CMakePresets.json`). CI's `linux-clang-guests` job runs it
(`ctest --test-dir out/clang-asan -L guest`) with `continue-on-error: true`: a failure shows on the pull
request without failing it. In the next phase it becomes blocking: `guest` leaves the exclude list, so every
lane's `ctest` runs it, and the separate job is removed.

## Benchmarks

`benchmarks/guests/js-splay.wasm`, `js-richards.wasm` and `js-json.wasm` are the same QuickJS with one
benchmark each, built by `build-guest.sh --benchmarks` (called by `benchmarks/build-guests.sh`, which pins
them in `benchmarks/guests.lock`). They keep the benchmark guests' contract: they import nothing, and
`run(iterations)` runs the benchmark `iterations` times in a fresh runtime, `run(0)` doing QuickJS's setup and
the parse alone. They are the `javascript` group of `scripts/benchmark.py`'s guest table (`GUEST_GROUPS`):
**information only**, never in the bar, and run where `--guests` names them (`--guests javascript`). Their
instructions are counted with cachegrind; [performance.md](performance.md#javascript-guests) has the numbers.

## Why no WASI

Isoline implements the latest standards only: WASI arrives as WASI 0.3, with the component model, in P14, and
WASI preview 1 and 0.2 will never be supported (but for the 0.2 interfaces wasip3 toolchains still link, served from
the 0.3 host: [conformance.md](conformance.md#d13s-exception-the-wasi-02-interfaces-wasip3-toolchains-still-link)). So the guests are core modules whose single import is the
host's `print`, and everything else QuickJS needs is linked in.

## Later

- **A test262 subset.** QuickJS-ng runs test262 itself; the guest needs that runner's in-guest half
  (`$262.createRealm`, `evalScript`, `detachArrayBuffer`, `gc`, the `$DONE` protocol), all C over QuickJS's
  API, and scripts written by the host into the guest's memory rather than embedded. The expected result per
  test is what native QuickJS-ng at the same tag passes, so the row tests Isoline, not QuickJS: a pinned
  test262 commit in `scripts/tools.lock`, a checked-in pass list, non-blocking first, with `intl402/`, the
  `$262.agent` tests (threads) and module tests left out.
- **StarlingMonkey** (SpiderMonkey compiled to WebAssembly, the engine of ComponentizeJS) ships as a component
  targeting WASI 0.2, which Isoline will not support. Once a StarlingMonkey release targets WASI 0.3, and P14
  is in progress, it becomes the WASI 0.3 acceptance guest: it exercises the component model, its async (JS
  promises over streams and futures), WASI 0.3 itself and a guest ten times QuickJS's size, which no core
  module covers.
