# Changelog

The changes an embedder notices, newest first. Isoline has not made a release yet: everything below is on
`master`, under "Unreleased", until the first one. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## Unreleased

### Added

- **Bulk access to numeric GC arrays**: `Store::newArrayFromBytes()`, `arrayReadBytes()` and `arrayWriteBytes()`
  copy the elements of an array of numbers or of a packed type to or from a host buffer in one call, little-endian
  on every host ([embedding.md](docs/embedding.md#garbage-collection)).
- **Debugging a guest from C++** ([embedding.md](docs/embedding.md#debugging-a-guest)). `isoline::debug::Debugger`,
  given to a store as `StoreOptions::debugger`, stops its guest at breakpoints, after steps, on request, at entry, at
  traps and at throws. While it is stopped, its client, an `IDebugHandler`, reads and changes locals, globals, tables,
  memories and GC objects, reads the operand stack and exceptions, and calls guest functions. It needs an engine that
  makes debug code (`EngineConfig::debugCode`), which the interpreter alone does; every other engine runs the code it
  ran before. A component store takes a debugger as `ComponentConfig::debugger`
  ([embedding.md](docs/embedding.md#debugging-a-component)). The tool serves editors over it, below (issue #17).
- **`isoline debug`** ([debugging.md](docs/debugging.md)). A server of the Debug Adapter Protocol: an editor starts it
  and debugs a core module or a `wasm32-wasip3` command component, with breakpoints, steps by line, variables, watches
  and a console. `editors/vscode/` has a small extension for Visual Studio Code, not published.
- **Debugging a guest's C and C++ source** ([debug-symbols.md](docs/debug-symbols.md)). `isoline::symbols`, a library of
  its own, reads the module's DWARF: breakpoints on lines and functions, the call stack with its inlined calls, steps by a
  line, and variables that can be read and changed. Containers of the C++ library are shown by their elements, and types
  of a program by rules in JSON. `StepDriver` and `PausedProgram` leave a client little more to write than what it
  shows. In optimised code a variable whose place may hold another value by now is `not available`, with the reason, and
  not shown with that other value.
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

- **`isoline run` and `isoline debug` take components with threads of their own** (`thread.new-indirect` and the other
  thread built-ins of the component model). `isoline serve` does not: it refuses such a component as before.
- **`isoline run --invoke` initializes a reactor**: a core module that exports `_initialize`, and no `_start`, has it
  called once before the export that is invoked, as WASI's application ABI asks. A C++ module's global constructors
  run so.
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
