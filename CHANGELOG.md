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
- **`isoline run` and `isoline debug` take components with threads of their own** (`thread.new-indirect` and the other
  thread built-ins of the component model). `isoline serve` does not: it refuses such a component as before.
- **`isoline run --invoke` initializes a reactor**: a core module that exports `_initialize`, and no `_start`, has it
  called once before the export that is invoked, as WASI's application ABI asks. A C++ module's global constructors
  run so.
- **The compiled engine on x86-64 refuses a function of more than about 24,900 bulk memory and table operations under
  the default compile budget**, not of more than about 38,100: each reserves what it can take when compiled for
  Windows. `LoadLimits::maxCompileBytes` raises the budget
  ([compiler.md](docs/compiler.md#compile-memory-and-the-artifact-cap)).
- **`context.get` and `context.set` cost no step and no frame in any engine**: components under a step limit get
  further, and poll observers no longer see these two calls (#576).
- **The compiled engine runs `context.get` and `context.set` inline**, one load or store each, in a component's core
  modules, so that programs built for `wasm32-wasip3` no longer pay a host call for each use of their stack pointer
  (#576). **Breaking for an embedder with a loader of its own:** `component::api::ICoreModuleLoader::load()` takes the
  module's context slot imports as a third parameter. Pass them to `Engine::load()`, `precompileWithProof()` and
  `loadPrecompiled()`, and add them to the key of a cache that keys modules by their bytes; `Component::load()` refuses a
  module loaded with another list. See [embedding.md](docs/embedding.md).
- **A loop in compiled code polls for interrupts and the step limit with three instructions, not four**, which makes the
  tightest loops up to a third faster on an M1 Max. Steps, limits and interrupts are as before. **Breaking for code that
  reads the interrupt as generated code does:** `Interrupter::flagForGeneratedCode()`, an address of one byte, is now
  `stepWordForGeneratedCode()`, an address of a 64-bit word that is 1 until the interrupt; `state()` is unchanged (#576).
- **Breaking: two load errors have a new last alternative** (#576), which code that visits every alternative must
  handle: `api::LoadError` has `ContextSlotImportsRefused`, for a list of context slot imports that does not fit the
  module it is given with, and `component::api::ComponentLoadError` has `CoreModuleContextSlotsMismatch`, for a core
  module that a loader returned with another list than it was given.
- **New refusals around context slot imports** (#576): `runtime::LinkErrorCode::ContextSlotMismatch`, where a module
  compiled for such an import is instantiated with anything else there, and
  `api::PrecompiledRefusal::ContextSlotsMismatch` (15 among the C API's details), where an object was compiled for
  another list than the one asked for.
- **Breaking for code that uses these types directly** (#576): both `compiler::Compiler::compile()` overloads take the
  list of context slot imports as their second parameter, `cache::CoreModuleSource` has a second member, `contextSlots`,
  and `cache::EnvelopeField::Reserved2` is `ContextSlotsLength`, the length of the list an entry records.
- **`debug::PausedGuest::call()` refuses a function that may reach `context.get` or `context.set` where no component
  thread runs**, with the new `CallRefusal::NoThread`: there is no stack pointer it could use. It ended the process
  before, and still does where the way there leads through a function reference in a GC object or an exception, or
  through guest code that a host function calls (#576).
- **Objects and cache entries of earlier builds are compiled again**: the object format is version 10, and cache keys are
  derived anew. An `.isoline` file must be made again from its `.wasm`.

### Fixed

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
