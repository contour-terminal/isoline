# Changelog

The changes an embedder notices, newest first. What is on `master` and in no release yet is under "Unreleased".
The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the versions
[Semantic Versioning](https://semver.org/) as [docs/stability.md](docs/stability.md) states it.

## Unreleased

### Added

- **`isoline debug`** ([debugging.md](docs/debugging.md)). A server of the Debug Adapter Protocol: an editor starts it
  and debugs a core module or a `wasm32-wasip3` command component, with breakpoints, steps by line, variables, watches
  and a console. `editors/vscode/` has a small extension for Visual Studio Code, not published (issue #17).

### Changed

- **core-cpp is no longer in the source tree or the source archive.** A build uses an installed one or downloads the
  pinned release ([building.md](docs/building.md#where-core-cpp-comes-from)). To build without a network, install
  core-cpp first and configure with `-DISOLINE_CORE_CPP=system`.
- **`isoline run`, `isoline debug` and `isoline serve` take components with threads of their own**
  (`thread.new-indirect` and the other thread built-ins of the component model). In `serve`, a request's handler may
  have 15 threads beside its own, and what they still do after the response ends with `--post-response-grace`
  ([cli.md](docs/cli.md#threads-in-a-service)).
- **`isoline serve` limits the stack values of a request to 262,144**, over all its threads (`maxStackValues`; it was
  4,194,304). A guest whose nested calls hold more now traps, and its request is answered 500: 10,000 nested calls, the
  most a store allows, still fit for functions of up to about 20 locals ([cli.md](docs/cli.md#serve-input-options)).
- **`isoline serve` limits what else a request may hold**: 64 MiB of GC heap, both halves of it (`maxGcHeapBytes`; it was
  1 GiB), 16 MiB of live component values (`maxLiveValueBytes`; 256 MiB), 16,384 handles (`maxHandles`; 1,000,000) in
  1,000 component instances (`maxComponentInstances`; 10,000), and 65,536 exception values (`maxExceptionValues`;
  1,048,576). A guest that goes past one traps, and its request is answered 500
  ([cli.md](docs/cli.md#the-memory-of-a-request)). And 64 MiB for the instances of its component (`maxInstanceBytes`):
  a component whose instances take more is refused before the serve listens, with exit status 126.
- **A store limits the bytes its module instances take**, to 1 GiB by default (`StoreLimits::maxInstanceBytes`,
  `ISOLINE_LIMIT_INSTANCE_BYTES`): the references of their element segments, their exports, functions, globals and
  types, and what a component's store keeps of its component instances, which `component::api::ComponentStore::used()`
  reads. Before, a component that instantiated one core module many times could take any number
  ([embedding.md](docs/embedding.md)).
- **`isoline run --invoke` initializes a reactor**: a core module that exports `_initialize`, and no `_start`, has it
  called once before the export that is invoked, as WASI's application ABI asks. A C++ module's global constructors
  run so.
- **The compiled engine on x86-64 refuses a function of more than about 24,900 bulk memory and table operations under
  the default compile budget**, not of more than about 38,100: each reserves what it can take when compiled for
  Windows. `LoadLimits::maxCompileBytes` raises the budget
  ([compiler.md](docs/compiler.md#compile-memory-and-the-artifact-cap)).

### Fixed

- **`read-via-stream` of `wasi:filesystem` reads a file to its end.** A component got the first 64 KiB of a longer
  file, and then the end of the stream, without an error.
- **`--memory-budget` of `isoline serve` counts what a request may really take**: the whole stack of each of its
  threads, the calls in progress of the interpreters, its tables, its live component values and handles, the instances
  of its component, and the GC heap and exceptions of a component that can use them. It counted 100 to 132 MiB, while
  a request could hold 500 MiB and more. A request counts for more now, so the default budget admits fewer at once:
  with compiled code 29 instead of 40, or 10 instead of 31 with `--mode deterministic`; with the interpreter 19
  instead of 40 ([cli.md](docs/cli.md#the-memory-of-a-request)). A `--memory-budget` that worked may now be below one
  request, and serve then exits 125 before it listens: the least is 141 MiB with compiled code, 393 MiB with
  `--mode deterministic`, 210 MiB with the interpreter and 197 MiB with the reference interpreter; 64 MiB more for a
  component that uses the GC heap, and 11 MiB more for one that throws exceptions.
- **The headers a peer sent count against `maxHttpHostBytes`** (4 MiB for each store), as the guest's own do: those of
  the request, of the responses to its own requests, of trailers, and every clone of them. A guest could keep any number.
  Past the limit `send` answers `internal-error`, and a clone traps.
- **What a guest gave back no longer stays in the host's memory**: a subtask that returned the handles lent to it kept
  the list of them until it was dropped, and a wasi:http `fields` kept the room of its deleted entries. A guest that kept
  thousands of either made the host hold hundreds of MiB that no limit counted.
- **What the host holds of a guest's streams is limited**, to 64 MiB for each store by default
  (`WasiLimits::maxStreamHostBytes`, `ISOLINE_WASI_LIMIT_STREAM_HOST_BYTES`) and 1 MiB for a request of `isoline serve`:
  the chunks it took from standard output, files, TCP and HTTP bodies until they are written, and those it read for the
  guest until they are taken, also after the guest dropped the stream. Nothing counted them before. As the budget fills,
  chunks get smaller, and a stream past it fails at once with the error its interface has for it
  ([wasi.md](docs/wasi.md)). What small writes to a WASI 0.2 output stream queue takes little more than its bytes now;
  single bytes took 73 times theirs.
- **The arguments of an asynchronous host call count against `maxLiveValueBytes` until the call is done.** They counted
  only until it started, so a guest that started and cancelled calls with long strings could make the host keep any
  number of them. A host function of your own that copies its arguments keeps the charge with
  `IHostCompletion::holdArguments()`, which an implementation of `IHostCompletion` must now have
  ([embedding.md](docs/embedding.md)).
- **`isoline_wasi_host_run_until` reports `ISOLINE_RUN_DONE` for a host function called straight from the embedder**, one
  the component exports as it imports it. It said `ISOLINE_RUN_IDLE` although the call had just returned or been
  cancelled.
- **A path of more than 98,301 bytes is `name-too-long` and a datagram of more than 65,527 `datagram-too-large`** before
  the call waits for a thread or for the socket, on every system.
- **`isoline serve` no longer crashes when it is stopped while a request waits for a store**
  (`--max-concurrent-requests`, `--memory-budget`). Such a request may still be served within `--drain-timeout`, and is
  refused after it.
- **`isoline serve` holds to `--drain-timeout`** for work that goes on after a response, when `--post-response-grace` is
  longer. It waited five seconds for such work, whatever the drain timeout, and then ended while the work still ran.
- **A silent upstream no longer holds a request of `isoline serve`.** A response that a service forwards from another
  server ends with the request's store, at `--request-timeout` or `--drain-timeout`, and so does a read of a body the
  service consumes. Both waited for that server, for up to ten minutes by default, and the connection stayed open.
- **The `--post-response-grace` of a request in `isoline serve` counts only the time its store could run**, as its
  deadline does. Another request that kept the server busy used it up.
- **The debugger no longer shows overwritten values of optimised code**
  ([debug-symbols.md](docs/debug-symbols.md)). A variable whose place may hold another value by now is `not available`,
  with the reason, and not shown with that other value.
- **`isoline run` writes the last output of a component that does not wait for it.** What a guest gave to a WASI 0.2
  output stream just before it ended, without a flush, could be dropped.
- **A component that is always ready no longer keeps everything else waiting.** Where a guest's threads yielded without
  ever waiting for the host, `isoline run` wrote no output and saw no timer meanwhile, and `isoline serve` served no
  other connection.
- **Byte streams of a component on a big-endian host (s390x) are copied in place**, as on every other host: TCP, HTTP
  bodies, files and standard streams took some 48 bytes of host memory for each byte of a chunk, and far more time.
  `Destination::writeDirect()` and `Source::readDirect()` are offered there for `uint8_t` and `int8_t`.

## 1.0.0-beta.1 — 2026-12-25

The first public pre-release of Isoline, a WebAssembly runtime written in C++23. It runs WebAssembly 3.0, garbage
collection included, on two interpreters and, on x86-64 and arm64, compiled to native code ahead of time or on load,
with an AOT cache whose objects are sealed under a per-user key. It hosts components of the component model with
async, and all of WASI 0.3: command line, clocks, randomness, files, sockets and HTTP, behind grants that deny
everything by default. It is embedded from C++ (`isoline::core` and its companions, a CMake package and a C++ module)
or from C (`wasm.h` and `isoline.h`), and the `isoline` tool compiles, disassembles, runs and serves WebAssembly from
the command line. Prebuilt `isoline` binaries for Linux, macOS and Windows on x86-64 and arm64 come with it, beside
the source archive. What the beta promises, and what may still change before 1.0.0, is
[docs/stability.md](docs/stability.md).

### Known limitations of the beta

- **The 1.0 fuzzing gate has not run yet.** The fuzz targets exist and run in CI, but the campaign that 1.0.0
  requires (P15a) has not been run to its hours.
- **No mutation testing and no published benchmarks yet.** Both are 1.0.0 work: the mutation score of the tests,
  and the benchmark against Wasmtime, WAMR and V8 at stated, equal safety settings.
- **The C ABI is a candidate.** `wasm.h` and `isoline.h` may still change before 1.0.0; every change is a changelog
  entry. It is frozen at 1.0.0.
- **`isoline build-exe` comes after 1.0.0**, in 1.1.
- **The prebuilt binaries are built without TLS**: `https` from `wasi:http` is `configuration-error` there. A
  source build with `ISOLINE_WITH_TLS` has it.
- **The installed CMake package needs core-cpp**
  ([release 0.28](https://github.com/contour-terminal/core-cpp/releases)) installed beside it,
  as a source install does: the binary archives carry Isoline's libraries, headers and package, not core-cpp's. The
  C API's shared library (`isoline::c`, `isoline-c.pc`) needs nothing more.

### Added

- **Isoline builds against an installed core-cpp** ([building.md](docs/building.md#where-core-cpp-comes-from)).
  `ISOLINE_CORE_CPP` is `auto` (an installed core-cpp if it is suitable, else the pinned release, downloaded and checked),
  `system` (an installed one or an error, for a distribution) or `fetch` (always the pinned release).
  `ISOLINE_CORE_CPP_SOURCE_DIR` builds a core-cpp source tree instead.
- **The module model without engines** ([building.md](docs/building.md#the-module-model-alone)). With
  `ISOLINE_BINARY_ONLY` a build has one library, `isoline::binary`: `binary/Module.hpp` with its decoder, its encoder
  and the name section. It also builds with Emscripten, for a compiler to WebAssembly that itself runs in a browser.
- **Bulk access to numeric GC arrays**: `Store::newArrayFromBytes()`, `arrayReadBytes()` and `arrayWriteBytes()`
  copy the elements of an array of numbers or of a packed type to or from a host buffer in one call, little-endian
  on every host ([embedding.md](docs/embedding.md#garbage-collection)).
- **Debugging a guest from C++** ([embedding.md](docs/embedding.md#debugging-a-guest)). `isoline::debug::Debugger`,
  given to a store as `StoreOptions::debugger`, stops its guest at breakpoints, after steps, on request, at entry, at
  traps and at throws. While it is stopped, its client, an `IDebugHandler`, reads and changes locals, globals, tables,
  memories and GC objects, reads the operand stack and exceptions, and calls guest functions. It needs an engine that
  makes debug code (`EngineConfig::debugCode`), which the interpreter alone does; every other engine runs the code it
  ran before. A component store takes one as `ComponentConfig::debugger`
  ([embedding.md](docs/embedding.md#debugging-a-component)). No Debug Adapter Protocol yet (issue #17).
- **Debugging a guest's C and C++ source** ([debug-symbols.md](docs/debug-symbols.md)). `isoline::symbols`, a library of
  its own, reads the module's DWARF: breakpoints on lines and functions, the call stack with its inlined calls, steps by a
  line, and variables that can be read and changed. Containers of the C++ library are shown by their elements, and types
  of a program by rules in JSON. `StepDriver` and `PausedProgram` leave a client little more to write than what it
  shows.
- **Debugging a module without debug information**
  ([debug-symbols.md](docs/debug-symbols.md#code-without-debug-information)). `symbols::WasmSymbols` shows functions by
  the names of the name section, locals, operands and globals by their numbers, and steps by an instruction.
  `text::InstructionPrinter` gives the text of single instructions, as `ModuleWriter` writes them;
  `debug::CodeMap` gives a function's name and the instruction at an offset.
- **WASI 0.3's network: `wasi:sockets` and `wasi:http`** ([docs/wasi.md](docs/wasi.md)). TCP, UDP and name
  lookup, and an HTTP/1.1 client, service and middleware over core-cpp's `core::http`, all behind one network
  policy per `WasiHost` (`policy::NetworkPolicy`) that denies everything by default and is checked on the address
  at the moment of each operation. An embedder passes the policy to `makeNativeWasiServices`
  (`NativeNetworkOptions`) and defines wasi:http with `wasi::http::WasiHttp` beside `WasiHost`
  ([embedding.md](docs/embedding.md#the-wasi-host)). `https` needs a build with `ISOLINE_WITH_TLS` (system
  OpenSSL); without it an `https` request is `configuration-error`.
- **`isoline serve`** serves a `wasi:http/service` component, a fresh store per request, bounded by a request
  deadline, a post-response grace, admission by concurrency and memory budget, and a drain on SIGINT or SIGTERM
  ([docs/cli.md](docs/cli.md#serve-input-options)).
- **Network grants for `isoline run` and `serve`**: `--allow-connect`, `--allow-bind`, `--allow-listen`,
  `--allow-lookup`, `--inherit-network` and `--tls-trust`; with none, a component has no network.
- **The 100 % WASI 0.3 check covers all six packages**: every bound function is reached by the pinned
  wasi-testsuite or covered by a named test that passed, on every OS ([docs/conformance.md](docs/conformance.md)).

### Fixed

- **`Engine::loadPrecompiled()` and the cache no longer refuse arm64 code of a function that allocates or calls
  out of line before a tail call** with a reference live across it (`SlotOutsideSpillRange`). The code was
  right and ran when it was compiled in the process; only the check of a stored object was wrong.

### Changed

- **A component's exports are found by semver-compatible version**, as its imports already were: `isoline run`,
  `isoline serve`, `ComponentInstance::function`, `module` and `resource`, and the typed bindings take the exact
  name, else the highest compatible version of the interface. A guest built against another WASI 0.3 release than
  the host's (wasi-sdk 34 targets 0.3.0) is no longer refused as "not a wasi:cli/command component".
- **A component store's lockdown destroys the host resources it holds, and a store's end destroys the guests' owns
  before the host's.** A host type's destructor (`HostResourceType`) now runs when the store locks down, as it
  did at the store's end, and `drop` of a host type's own that an unwinding thread runs destroys it too. At the
  end of a store that never locked down, the owns the guests hold are destroyed first, then the host's.
- **`api::GrowthRecord` is a class, no longer a struct of public fields (source-incompatible).** It is also
  `runtime::GrowthRecord`, and module `isoline` exports it. It is now one trivially copyable 32-bit word, so
  that every checked call copies it with one load and one store (issue #44, PR #148).
  - Reading: `record.memory`, `record.table` and `record.sharedMaximum` become `record.memory()`,
    `record.table()` and `record.sharedMaximum()`. They return the same `std::optional<Refusal>`,
    `std::optional<Refusal>` and `std::optional<MaximumClamp>` as before, so code that tests or compares the
    values needs only the parentheses: `error.refusedGrowth.memory() == Refusal::Limit`.
  - Building one: designated initializers now go through `GrowthRecord::Fields`, as in
    `GrowthRecord { { .memory = Refusal::Limit, .table = {}, .sharedMaximum = {} } }`. `GrowthRecord {}` is
    still the empty record.
  - Writing: `recordMemory()`, `recordTable()` and `recordSharedMaximum()` record a refusal or clamp unless
    one of its kind is recorded already. An embedder that assigned the fields directly calls these instead.
  - `MaximumClamp::None` now means "no clamp". `GrowthRecord { { .sharedMaximum = MaximumClamp::None } }` is
    the empty record: its `sharedMaximum()` is `std::nullopt`, and it compares equal to `GrowthRecord {}`.
    Before, such a record held an engaged `MaximumClamp::None` and compared unequal to an empty one. The store
    never records `None`, so this shows only in records an embedder builds itself.
