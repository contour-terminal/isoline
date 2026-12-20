# Isoline P14a: WIT reader, C++ binding generator, and the local WASI 0.3 packages — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

> **2026-11-27 amendment (from the P15 plan review, I12; paths only):** fuzz harnesses are `tests/fuzz/<Name>Fuzzer.cpp` (built as `isoline_<name>_fuzzer`, registered by `tests/fuzz/CMakeLists.txt`), seeds go in `tests/fuzz/seeds/<target>/`, minimized findings in `tests/fuzz/regressions/<target>/`, and benchmarks under `benchmarks/`. Nothing else in this plan changed.

**Goal:** Give Isoline a WIT reader, its own C++ binding generator (no Rust in the build), the host of
the four WASI 0.3 packages that need no network (`wasi:cli`, `wasi:clocks`, `wasi:random`,
`wasi:filesystem`) behind injected interfaces and a capability permission model, `isoline run` for
`wasi:cli/command` components, the pinned wasi-testsuite runner, and the mechanical 100 % check —
green for these four packages on every OS.

**Split.** Roadmap row P14 does not fit one right-sized plan, so it is two plans: **P14a** (this one,
21 tasks) and **P14b** (`…/plans/2026-11-26-isoline-p14b-wasi-network.md`, 20 tasks: core-cpp
v0.25.0 (Unicode tables, IDNA, termination requests, TLS trust rows), network allow-list,
`wasi:sockets`, `wasi:http` client and server, TLS, `isoline serve`, and the 100 % check closed over
all six packages). P14a merges first; P14b is cut from it. 100 % WASI 0.3 (spec §15a) is claimed only
when P14b has merged.

**Architecture:** Five new targets. `isoline_wit` reads WIT text into a resolved, gated package graph
(flat arenas, no recursion; links `isoline_text` only). `isoline_wit_loader` reads package directories
through `core::fs`. `isoline_wit_component` turns resolved types into P11 component types (the oracle
seam). `isoline_wit_generator` (+ executable `isoline-wit-generator`) emits C++ host bindings over
P11's `api::typed` and P12's async host API; the WASI bindings are generated from one synthetic
union world, **checked in** under `src/isoline/wasi/generated/`, and a lint test regenerates and
diffs them. `isoline_wasi` implements the generated host interfaces over core-cpp (`core::fs`,
`core::net` stdio, `core::IRandom`, clocks), all injected through `WasiServices`, with per-store state
in a `WasiContext` held as P12's per-store embedder state. Host objects own their core-cpp objects by
`shared_ptr`; every stream pump keeps its own share, so a guest that drops a handle under a live
stream never reaches a destroyed object.

**Tech Stack:** C++23, CMake ≥ 3.25 + Ninja, Catch2 v3, core-cpp v0.24.0 (vendored, P13, including
P13 Task 18b), Python 3 (the upstream wasi-testsuite runner, its pinned `requests` and `colorama`, and
importers only). Test data only: `wasm-tools` 1.263.0 (pinned in `scripts/tools.lock`), prebuilt
wasi-testsuite `.wasm` files (pinned by SHA-256, archives too).

**Spec:** `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`
— §5 (WASI row, "Text format" row: a WIT reader shared with the generator), §6 (modularity; core-cpp
prerequisites; coroutine-first I/O; test tooling pinned and fetched only by test targets), §7 (every
guest-growable host resource capped), §9 (WASI host via injected interfaces; own C++ WIT generator;
executor-driven; coroutines in every waiting host function; no recursion on input), §11 (WASI test
suite per OS), §13 (`run`, default grants, permission invariants, key-directory refusal), §14 rules 3/8
(a tampered cache entry never executes), §15a ("100 %": every function of every interface of the
pinned WIT, checked mechanically; the pinned suite passes without skips; unreached interfaces listed
with substitute tests; `@unstable` excluded).
**Roadmap:** `…/plans/2026-11-25-isoline-roadmap.md` row P14 (depends on P12, P13).
**WASI map:** `…/plans/2026-11-26-isoline-p13-wasi-0.3-map.md` (every row this plan implements cites
its core-cpp call there; P13 Task 21 commits it to Isoline as `docs/design/wasi-0.3-map.md`).
**Review:** `…/plans/2026-11-26-isoline-p14-review.md` (resolved below, `## Plan review resolution`).
**Predecessors (their landed code wins over this plan's spelling):** P8 (`VerbRow`, `VerbContext`,
`ExitCode`/`ExitCodes`, `runVerb`, `openToolCache`/`ToolCache` and its key-directory descriptor,
`engineConfigFrom`, `UserDirectoryRows`, the exit band 125–127), P10 (`text::SourcePosition`,
`TextLimits` pattern), P11 (`component::api::{Component, Linker, ComponentStore, ComponentInstance,
HostComponentContext` and its `store()`, `IHostComponentFunction, HostResourceType,
IHostResourceDestructor, ComponentCallError}`, `ICoreModuleLoader::load(CoreModuleKey, bytes)`,
`api::typed::{TypeOf, Record, Enum, Flags, Variant, Own, Borrow, HostResourceTable,
makeTypedHostFunction, TypedFunction, functionType}`, D8 semver linking), P12
(`ComponentStore::createConcurrent(engine, allocator, config, ConcurrencyServices,
std::unique_ptr<IEmbedderState>, observer)`, `IEmbedderState`, `embedderState()`,
`ConcurrencyServices{IExecutor&, std::shared_ptr<IInterruptWake>, ISynchronousDrive*}`,
`loop::LoopInterruptWake::create(loop) → {wake, listener}`, `ComponentInstance::callAsync`,
`ComponentStore::{quiescent, spawn}` with `maxBackgroundHostTasks`, `AsyncHostComponentContext` with
`store()`/`stopToken()`/`newOwn`, `IAsyncHostComponentFunction`, `HostCallOutcome`,
`Linker::defineAsyncFunction`, `HostStreamWriter`/`HostStreamReader`/`HostFutureWriter`/
`HostFutureReader`, `newStream`/`newFuture`/`readerOf`, `typed::{Stream, Future}`), P13
(`fs::IDescriptorFileSystem` incl. `relation` (Task 18b), `fs::IDescriptor`, `fs::isRootedLinkTarget`,
`fs::PathPolicy`, `makeNativeDescriptorFileSystem`, `testing::InMemoryDescriptorFileSystem` incl.
`IdentityModel`, `net::openStandardStreams`, `net::processStandardHandles`, `platform::isTerminal`,
`IRandom`, `platform::IWallClock`, `IClock`, `EventLoop::sleepUntil`).

**Upstream pins (decided here):**

| What | Pin |
|---|---|
| WASI WIT | `WebAssembly/WASI` tag `v0.3.2`, commit `bdadbbb8cadd287cc5014c4b5a0bf76efc60291c`; `proposals/{cli,clocks,filesystem,http,random,sockets}/wit/*.wit` vendored verbatim to `wit/wasi/0.3.2/<package>/` with a `MANIFEST` (SHA-256 per file) |
| Component model / WIT.md | P11's `f78ac03c178ad0f51b307852087792f1f164dc34` (`design/mvp/WIT.md`) |
| wasi-testsuite sources (runner, `.json` configs, `fs-tests.dir`) | `WebAssembly/wasi-testsuite` `main` commit `a7b7e2a67db7db64cd012701642c8bcf388be255` (2026-11-20T08:05:56Z; no tags), fetched as the commit archive, archive SHA-256 in `scripts/tools.lock` |
| wasi-testsuite prebuilt guests | branch `prod/testsuite-base` commit `de056c60895ff589996da758c91200cda41feebe` (merges `a7b7e2a6`), directory `tests/rust/testsuite/wasm32-wasip3/` (55 `.wasm`) — "the pinned suite" means this directory only; archive SHA-256 and each file's SHA-256 in `scripts/tools.lock`; built against `wasi:*@=0.3.2` (`wkg.lock`) |
| Runner's Python packages | `requests`, `colorama`, exact versions with hashes in `tests/wasi/requirements.lock` (`pip --require-hashes` into a build-tree venv) |
| wit-parser corpus | `bytecodealliance/wasm-tools` `v1.263.0`, `crates/wit-parser/tests/ui/**` (P11's wasm-tools pin; its corpus tracks CM `1a743de6`, not `f78ac03c`: drift is a `SkipReasons` row) |

## Decisions

- **D1 WIT reader: its own lexer, P10's position type.** WIT's lexical grammar (C-like punctuation,
  `->`, `<>`, `///` doc comments, nested `/* */`, `%`-escaped identifiers, `@` gates) shares nothing with
  `.wat` S-expressions, so `wit::Lexer` is separate. Versions have no token of their own in WIT's
  grammar (`0.3.0-rc-2025-09-16` is neither a word nor an integer), so the lexer scans a `Version`
  token **contextually**: right after `@` and after `version =`. Shared with P10: `text::SourcePosition`,
  a construction-time limits struct, an error-code row table, explicit stacks. Pipeline: `Lexer` →
  `Parser` (one `ast::Document` per file, types as indices into a flat `ast::TypeExpression` vector) →
  `resolve` (packages, `use`, `include … with`, worlds; Kahn's topological order; cycles refused) →
  `Resolve` (interned `wit::TypeTable`). Worlds follow WIT.md at the pin: `use` and type definitions
  inside worlds, and named imports/exports (`import name: path`, `import name: func(…)`); world items
  are keyed as wit-parser does, `WorldKey = {plain name | interface}`: interface keys de-duplicate,
  plain names conflict (`DuplicateName`). `with` renames plain names only; renaming an interface name
  is refused (`InvalidRename`, WIT.md "Name Conflicts and `with`"). A versioned reference matches a
  supplied package of **exactly** that version (as wit-parser); semver compatibility is P11 D8's
  link-time concern. *Rejected:* parsing WIT through P10's `SExprTree`; wasm-tools' JSON as input.
- **D2 Gates are data; `@unstable` is excluded.** `@since(version = …)`, `@unstable(feature = …)` and
  `@deprecated(version = …)` are recorded on every item. An ungated item inherits its container's gate;
  WIT.md's "contained items must be compatibly gated" rule is **not** enforced (wit-parser does not,
  and WASI's own http WIT has ungated members in gated items: `resource fields { constructor(); … }`,
  the `service` world's items). `GateConfig::enabledFeatures` is empty by default, and an `@unstable`
  item whose feature is not enabled is dropped at resolve time, also through `include`. At the pin the
  only `@unstable` item is `wasi:clocks/timezone` (`iana-id`, `utc-offset`, `to-debug-string`, feature
  `clocks-timezone`): **excluded** from P14 and from "100 %" (spec §5), listed in `docs/wasi.md`.
- **D3 Generated bindings are checked in.** `isoline-wit-generator` writes `src/isoline/wasi/generated/`;
  the CTest `wasi-bindings-up-to-date` (label `lint`) regenerates into a temporary directory and diffs.
  `.gitattributes` marks `src/isoline/wasi/generated/**` and `tests/wit/golden/**` `eol=lf`, and a
  `.clang-format` with `DisableFormat: true` in both directories keeps the formatter out (the emitter
  is not a clang-format fixed point; versions 22 and 23 drift). *Why checked in:* a default build runs
  no generator (cross builds under wine and qemu would need a host-built tool at configure time),
  reviewers see the API in diffs, and P17/P18 wrap stable headers. Embedders get the same tool plus
  `isoline_wit_generate()` (CMake) for their own worlds.
- **D4 C++ shape of the bindings (host side only).** One synthetic **union world**,
  `wit/isoline/host.wit` (`package isoline:host; world wasi { include wasi:cli/command@0.3.2; include
  wasi:http/middleware@0.3.2; }` — valid: no plain names clash), is generated once, so every shared
  interface is emitted once and one `BoundFunctions.cpp` exists (ODR). Per interface, a namespace
  `<root>::<package>::<interface>` holding: types (records → `struct` + `typed::Record` row; enums →
  `enum class : uint8_t` + `typed::Enum`; flags → a `uint32_t`-backed wrapper + `typed::Flags`;
  variants → `std::variant<typed::Case<"name", T>…>`; `result` → `std::expected`; `option` →
  `std::optional`; `list<T>` → `std::vector<T>`; `tuple` → `std::tuple`; `string` → `std::string`);
  per resource an abstract class `I<Resource>` deriving `component::api::IHostObject`; one abstract
  `IHost` for freestanding functions, constructors (`make<Resource>`) and static functions; and
  `define(Linker&, ResourceTypes const&, std::shared_ptr<IHost>, typed::ICallObserver*)`. Per world one
  generated `struct ResourceTypes` (one `HostResourceType` per resource, built once by
  `ResourceTypes::create()`, passed to every `define`), so `wasi:filesystem/preopens` and
  `wasi:filesystem/types` share one `descriptor` identity (P11: identity is the shared token) without a
  static. Sync functions are `[[nodiscard]] virtual HostResult<R> f(HostCall&, …) noexcept = 0`; async
  functions are `[[nodiscard]] virtual core::async::Task<AsyncHostResult<R>> f(AsyncHostCall&, …) = 0`.
  `own<R>` is `std::unique_ptr<I<R>>` (a returned one is adopted, a parameter is moved to the host by
  `release`), `borrow<R>` is `I<R>&`, `stream<T>` is `typed::Stream<T>`, `future<T>` is
  `typed::Future<T>`. **Handles at any depth** (`list<tuple<descriptor, string>>`,
  `option<terminal-input>`, `result<stream<tcp-socket>, …>`, `tuple<request, future<…>>`, stream
  elements a pump writes) go through generated store-aware `HandleCodec<T>` specializations, emitted
  per type in dependency order; `TypeOf` rows serve handle-free types. Exports the host calls
  (`wasi:cli/run`, `wasi:http/handler`) get a binder over `callAsync`. Generated headers contain **no
  internal-linkage entity** (no `static` free function or variable, no unnamed namespace;
  namespace-scope constants are `inline constexpr`), so P18 can `export using` them. *Rejected:*
  templates parameterised on the embedder's resource types (unmappable to P17's C API); one class per
  function; one generation per world (three copies of shared interfaces).
- **D5 Names are rows.** kebab → `CamelCase` for types and enumerators, `camelBack` for functions,
  fields, parameters and namespaces (acronym words capitalise only their first letter:
  `TlsProtocolError`). `ReservedWordRows` hold every C++23 keyword and alternative token, the C-library
  macros (`stdin`, `stdout`, `stderr`, `errno`, `assert`, `offsetof`, `setjmp`, `unix`, `linux`), the
  Windows-SDK macros (`interface`, `min`, `max`, `near`, `far`, `small`) and the generator's own
  parameter names (`call`, `context`); a hit gets its position word appended (`newFunction`,
  `defaultField`, `stdoutInterface`). Any two WIT names mapping to one C++ name in a scope are refused
  (`NameCollision`, both names reported). `wit::Resolve`'s accessors are `typeAt`, `functionAt`,
  `interfaceAt`, `worldAt` for the same reason.
- **D6 Store seams: P12's and one of ours.** P12 owns background host tasks (`ComponentStore::spawn`,
  counted in `maxBackgroundHostTasks`, stopped at lockdown, awaited by `quiescent()`, error
  `ComponentCallError`) and the per-store embedder state (`createConcurrent(…,
  std::unique_ptr<IEmbedderState>, …)`); sync WIT functions reach both through P11's
  `HostComponentContext::store()`. P14a adds only **store-owned host objects** (Task 6):
  `HostResourceType::objectBacked(name)`, and on `ComponentStore` `newObject(type,
  std::unique_ptr<IHostObject>)`, `object(type, rep)` and `release(type, rep) →
  std::unique_ptr<IHostObject>` for `own` parameters that move to the host (`consume-body(this)`,
  `client#send(request)`, `request.new(headers, options)`). The store owns the object, the rep is its
  slot, dropping the last `own` destroys it — nothing else.
- **D7 Shared ownership below the handle.** A host object is only the guest's handle: `HostDescriptor`
  holds `std::shared_ptr<core::fs::IDescriptor>`, and every pump (`read-via-stream`,
  `write-via-stream`, `append-via-stream`, `read-directory`) captures its own share (and a
  `shared_ptr<IDirectoryStream>`), never the host object or a raw pointer. Dropping a descriptor while
  its stream lives is legal WIT; the stream keeps working and the core-cpp object closes with its last
  share. P14b applies the same rule to sockets, listeners and HTTP fields.
- **D8 Injected services, per-store context.** `WasiHost` (one per process, shareable) holds
  `WasiServices` (event loop, blocking executor, file system, path policy, random sources, wall clock,
  stdio streams, terminal presence, optional call recorder — P14b adds resolver and socket factory),
  `WasiLimits` and the world's `ResourceTypes`; it `define`s every bound interface on a `Linker`. Each
  store gets a `WasiContext` (grants, opened preopens, stdin remainder, exit request, insecure seed),
  built by the fallible static factory `WasiContext::create` and handed to `createConcurrent` as the
  store's embedder state. `makeNativeWasiServices(loop, blocking)` returns an owning bundle of the
  native implementations (the CLI's and P17's way to get a `WasiServices` without naming C++
  interfaces). Nothing reads the process environment, clock, randomness or file system except through
  `WasiServices`.
- **D9 Permission model: capabilities only, decided on opened handles.** A guest reaches a file only
  through a descriptor that descends from a preopen; every path goes through core-cpp's beneath
  resolution (P13 D4) and rights through `fs::checkOpenRights` (P13 D10). P14 adds no path logic of its
  own (grep-checked: no `std::filesystem` call and no OS file call in `src/isoline/wasi/` outside
  `WasiContext::create`'s `openPreopen`). `run`'s default grants (spec §13): arguments, stdin/stdout/
  stderr, clocks, randomness; no directory, environment or network. **Key directory:**
  `WasiContext::create` opens each grant once and passes the **opened** descriptor to an injected
  `IPreopenGuard` before keeping it — the descriptor checked is the descriptor the guest gets, so a
  swap between check and open has nothing to race. `policy::KeyDirectoryGuard` decides with
  `IDescriptorFileSystem::relation(opened, keyDirectory)` (P13 Task 18b: real parents, not path text)
  against the key-directory descriptor P8's `ToolCache` holds; `Same`, `FirstContainsSecond` and
  `SecondContainsFirst` refuse, and any error (`Unsupported` on FAT/SMB, `Access`, `CrossDevice`)
  refuses as `IdentityUnavailable` (fail closed). It guards `--dir` and `--read-only-dir` alike. `run`
  opens the key directory (created owner-only if absent, P8 D6) before any grant is checked, under
  `--no-cache` too, so no grant can cover a key that does not exist yet; the CLI uses one
  `IDescriptorFileSystem` for the tool cache and the preopens (`relation` across instances is
  `CrossDevice`). `readlink-at` of an absolute or rooted target answers `not-permitted` through
  `fs::isRootedLinkTarget(target, services.pathPolicy)` (P13 Task 18b).
- **D10 Exit statuses.** `wasi:cli/exit#exit(ok)` → 0, `exit(err)` → 1, `exit-with-code(n)` → n, `run`
  returning `ok` → 0 and `err` → 1, a trap → **134** on every OS (wasmtime's Unix value; wasmtime exits
  3 on Windows, Isoline does not — documented; P8's provisional `Trapped = 3` row is replaced in Task
  17), a `HostFailure` without an exit request → 125 with an `isoline: host failure: …` line. Guest
  codes pass through unchanged, including 125–127 (P8 D15's "document" option). `docs/cli.md` states
  that the `isoline:` stderr prefix is not proof of a tool failure — a guest writes the same stderr and
  can forge it; the exit code and the row table decide. `exit` is a `HostFailure` carrying no message
  after recording the request in `WasiContext`; the CLI checks the request before the failure. Standard
  output and error are **written through** while the stream is open (no host-side buffering: the
  runner reads `cli-stdout-flush`'s READY before it writes stdin). The CLI ignores SIGPIPE (a
  CMake-selected POSIX row), so `isoline run … | head` sees EPIPE as the guest's `pipe` error, not death
  by 141.
- **D11 The mechanical 100 % check is a table derived from the WIT, keyed by (path, direction).**
  `wit::functionsOf(world)` over imports **and** exports yields every in-scope function: 127 (130 minus
  the 3 `@unstable`), and 128 obligations because `wasi:http/handler#handle` is both an export binder
  (service) and a forwarding import (middleware); P14a's four packages are 49. Three sets must agree:
  the WIT's, the generator's `BoundFunctions` manifest, and the `Linker`'s resolution of a dummy
  component per world. Per OS, an `ICallRecorder` (`--wasi-call-log`) records which (path, direction)
  pairs the wasi-testsuite run reached — fired by the generated glue for imports **and** by the
  generated export binders (`run`, `handle`). `tests/wasi/Substitutes.hpp` lists the rest with the
  Catch2 test that covers each and why the suite does not; a substitute counts on an OS only when that
  OS's Catch2 JUnit report shows it **passed** (not skipped), and a function that touches the OS
  (`ServiceRequirementRows`: filesystem, stdio, terminals; P14b: sockets, http) needs a substitute on
  native services, never `InMemoryDescriptorFileSystem`. `scripts/wasi-coverage.py` merges the per-OS
  logs and reports, and fails on any obligation neither reached nor substituted, on a substitute naming
  a missing or unpassed test, and on any stale row. P14a closes it for its four packages; P14b for all.
- **D12 wasi-testsuite: the upstream runner, an Isoline adapter, staged groups, no skips.** The runner
  (`-t` directories, `-r` adapter, `--expectations`) cannot select by proposal (only the sockets/http
  tests carry `"proposals"`; random, monotonic-clock, wall-clock, multi-clock-wait, cli-stdio and
  cli-terminal have no JSON at all), so the wrapper **stages** one suite directory per group from an
  explicit name table (`tests/wasi/SuiteGroups.py`: every one of the 55 guests exactly once; an
  unlisted guest fails staging). The adapter (`tests/wasi/isoline_adapter.py`) maps args, env and root
  to `isoline run` flags and never raises (an exception in `compute_argv` kills the whole run).
  Per-test timeout 30 s × `ISOLINE_WASI_SUITE_TIMEOUT_SCALE` (ASan 4, wine and qemu 10; the runner's
  5 s default is too short for a first uncached compile), and the wrapper warms the tool cache first
  (`isoline run --prepare-only` per guest). Fetched by the test-only target `wasi-testsuite-fetch`;
  offline `ctest` without it skips the label `wasi-suite` with `wasi-testsuite not fetched` (spec §6),
  and a CI job always fetches. The wrapper fails on any skipped or failed test (spec §15a).
- **D13 What P14a leaves to P14b or later.** `wasi:sockets`, `wasi:http`, TLS, `serve`, IDNA. In P14a,
  `run` of a component importing a sockets or http interface exits 126 naming the unsatisfied import.
  Component AOT objects are not in P14; `run` caches each embedded core module through P8's cache via
  P11's `ICoreModuleLoader` keyed by (component hash, ordinal). WASI 0.2 and preview 1 are never
  supported (spec anti-goal).

## Global Constraints

- Repository `contour-terminal/isoline`. Worktree `~/projects/isoline-p14a`, branch
  `feature/wasi-0.3-local`, cut from `origin/master` **once P12's PR has merged and P13 Task 21's
  re-vendor of core-cpp v0.24.0 (with Task 18b) has merged**. Tasks 1–5 and 7 need neither (only
  P10/P11); if P12 or the re-vendor lands late, start those on P11's merged master and rebase. Rebase
  onto `origin/master`; never merge master in. One PR at the end. P14a needs **no** core-cpp release
  of its own.
- C++23 under Isoline's `AGENT.md`: `std::expected`, static factories for fallible setup, `enum class`
  over `bool` (`: uint8_t`, zero = the negative or refusing case), no C-style loops, one declaration
  per line, every member initialized in the initializer list, Doxygen `///` on every public
  declaration, no `NOLINT`, `.hpp` with `#pragma once`.
- **Names spelled out** (owner): directories and namespaces `wit`, `wit::component`, `wit::loader`,
  `wit::generator`, `wasi`, `wasi::cli`, `wasi::clocks`, `wasi::random`, `wasi::filesystem`,
  `wasi::policy`, `wasi::generated::<package>::<interface>`; the tool `isoline-wit-generator`, the
  CMake function `isoline_wit_generate()`; never `bindgen`, `gen`, `fs` (core-cpp's), `cfg`, `ctx`,
  `impl`, `util`.
- **Modularity (spec §6).** `isoline_core` and `isoline_component` link nothing of this plan.
  `isoline_wit` links `isoline_text` only. `isoline_wit_loader` links `isoline_wit` and core-cpp `fs`.
  `isoline_wit_component` links `isoline_wit` and `isoline_component`. `isoline_wit_generator` links
  `isoline_wit` only (the executable adds `isoline_wit_loader`). `isoline_wasi` links
  `isoline_component` and core-cpp `fs`, `net`, `async`, `base` — **no OpenSSL, no `core::http`, no
  `isoline_wit`** (the generated runtime types it needs live in `component::api::typed`). The tool
  links `isoline_wasi`.
- **Dependency injection for all I/O, time and randomness** (spec §9). No `std::chrono::*_clock::now`,
  `std::random_device`, `getenv`, `std::filesystem` call, `std::cout` in `src/isoline/wasi/` (a `lint`
  test greps for them).
- **Coroutine-first** (spec §9, owner): every host function that waits is a coroutine awaiting core-cpp
  I/O; no blocking call on the loop thread; blocking OS calls only through core-cpp's offload on
  `WasiServices::blocking`. Isoline creates no threads; the CLI (an embedder) creates its blocking pool.
  Any thread the CLI owns is `std::thread` with an explicit stop and `join()` — never `std::jthread`.
- **Untrusted input bounded, no recursion on input** (spec §7, §9): WIT text (`WitLimits`) is lexed,
  parsed, resolved **and emitted** with explicit stacks and Kahn orders — the generator has no recursive
  function over WIT structure, and the 100-level nesting cap bounds sizes, not recursion depth. Guest
  lengths (`max-len`, read sizes, directory entries, environment and argument bytes) clamp to
  `WasiLimits` or core-cpp's `maxReadChunk` before any host allocation; every host-side table has a
  cap; exceeding one is a WIT error value or a trap, never host OOM.
- **Data-driven:** tokens, keywords, gates, type mappings, reserved words, error mappings (one table per
  WIT error enum, each enumerator exactly once), exit statuses, CLI grant and run options, suite
  groups, substitutes, service requirements, limits — all `constexpr` rows (Python: one literal table);
  adding a case is adding a row.
- **Mappable to P17/P18:** no template in the public WASI API but the generated typed rows; every
  awaitable is `core::async::Task<std::expected<…>>`; `WasiServices`/`WasiLimits`/`Grants` are plain
  structs and `makeNativeWasiServices` builds them without naming a C++ interface; generated headers
  contain no internal-linkage entity (`WasiBindings.noInternalLinkage`).
- Build: `unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; nice -n 19 ionice -c 3 cmake --build --preset clang-asan -j8`,
  then `ctest --preset clang-asan`. Unit tests: `out/clang-asan/src/isoline/wit/isoline_wit_test "Name"`,
  `…/wasi/isoline_wasi_test "Name"`. Suite: `ctest --preset clang-asan -L wasi-suite`.
- **Gates (owner, 2026-11-26).** Every task: the full suite on `clang-asan` (+ `clang-tsan` for
  `[threading]` tests), clang-tidy and `/usr/bin/clang-format` (version 22; never on `.qml`/`.def`, and
  not on the `DisableFormat` directories). GCC (`gcc-debug`) and coverage (`scripts/coverage-check.py`,
  ratchet only rises; new files 100 % or `uncovered(<marker>)` with a reason) on **Tasks 3, 6, 9, 12,
  15, 18** and the last (**21**), and before merge. On those gates and on every task touching platform
  code, byte order or MSVC-sensitive C++ (Tasks 9–10 and 13–18): `clangcl-cross-debug` (tests under
  wine) and `clang-aarch64-cross` (qemu, `QEMU_CPU=max` and `cortex-a53`), run locally. **Wine is not
  Windows** and clang-cl is not cl.exe: Windows permission, console and stdio behaviour, and the MSVC
  front end and its C4xxx warnings on generated code, are decided by native Windows CI (named in each
  task); a wine-only pass is not a Windows pass.
- **Capped memory tests.** Every memory-bound test, and every red/mutation run of one, runs under
  `ASAN_OPTIONS=hard_rss_limit_mb=4096:allocator_may_return_null=1` (non-ASan:
  `prlimit --as=$((6*1024*1024*1024))`) with a budget-refusing counting allocator. Hostile inputs use
  lying counts, huge indices, long names. No `sizeof`-dependent size assertions (ratios or budgets).
- Portability: no `std::jthread`/`std::stop_token`, no `| std::ranges::to<>()`, no
  `std::views::enumerate` (`core::views::enumerate`), no constexpr optional copies; `[[maybe_unused]]
  auto const` for unused loop variables; structured bindings over non-prvalue ranges by `auto const&`;
  include what you use; platform differences in CMake-selected files or rows, never `#ifdef` in logic.
- Tests that wait on another thread, a guest or the loop are bounded (deadline, watchdog). Assert
  `has_value()` before reading `.error()`/`*`/`->`. Every new check: break it once and see a test fail;
  report the mutation (checklist `isoline-brief-checklist.md`).
- Security boundaries: every guest file operation goes through a `core::fs::IDescriptor` descending
  from a preopen; grep for bypasses before reporting. A check-then-open by name is a race; decide on the
  opened handle (D9). No pump or spawned task holds a host object or a raw pointer into one (D7).
- Docs: `docs/wasi.md` (new), `docs/embedding.md` (WASI section), `docs/cli.md` (`run` for components,
  grants, exit statuses), `docs/conformance.md` (WASI row and pins) are kept exact as code changes — a
  stale doc comment is a review finding. Commits: Conventional Commits subject, ending with exactly
  `Signed-off-by: Christian Parpart <christian@parpart.family>` and no other trailers.

## Review Focus

1. **Escaping a granted directory** by `..` (leading, trailing, `a/../..`), absolute paths, symlinks
   (absolute target, relative target climbing out, a chain, a loop, a dangling one), junctions and mount
   points, a rooted `readlink-at` target, and a concurrent swap of a directory with a symlink to
   outside. Expected: `not-permitted`/`no-entry`/`loop`, never a byte from outside, on every OS. Tests:
   Tasks 15–16 (`Escape.*`, `SwapStress.*`, `Paths.readlinkRootedIsNotPermitted`).
2. **Reaching the cache key through a grant:** a grant that is, contains or lies beneath the key
   directory, through a symlinked component of the key path (`~/.config → /data/dotfiles/.config`), a
   symlinked grant, a swap between check and open, a file system without stable identities, a
   read-only grant. Expected: refused (125) on the opened handle, fail closed. Tests: Tasks 16–17
   (`KeyDirectoryGuard.*`, `RunComponent.keyDirectoryGrantRefused`).
3. **A guest asking the host to allocate for it:** `get-random-bytes(2^64 − 1)`, `read-via-stream` on a
   10 GiB sparse file the guest never reads, `read-directory` of 100 000 entries, an environment grant
   of 1 MiB, `list<u8>` lengths that lie. Expected: clamped to `WasiLimits`, peak host memory bounded by
   the limits. Tests: Tasks 12, 14, 15, 20 (`*.clampsToLimit`, `*.neverReadIsBounded`).
4. **Handles and streams outliving each other:** the guest drops a descriptor under a live
   `read-via-stream`, drops the stream, drops the future, or exits with a pump mid-copy; the store is
   destroyed with pumps parked. Expected: no use-after-free (ASan), pumps stop or finish, file handles
   close with their last share, `quiescent()` completes, no leak (LSan), no hang. Tests: Tasks 6, 11, 14
   (`HostObjects.*`, `Pump.descriptorDroppedWhileReading`, `Pump.guestDropsStream`, `Pump.exitMidCopy`).
5. **Exit paths:** `exit` from inside a nested async task, after stdout writes, with status 125–127, a
   trap after stdout writes, a broken pipe, a host failure. Expected: output written through, the
   guest's code exactly, trap 134, host failure 125, no death by SIGPIPE. Tests: Tasks 13, 17
   (`Exit.*`, `RunComponent.*`).
6. **WIT that an embedder writes:** deep nesting, cyclic `use`/`include`, two packages with one name,
   names colliding after case conversion, keyword or macro escaping, a 1 GiB file, invalid UTF-8.
   Expected: a positioned `WitError`, never a crash, a hang, recursion, or generated code that does not
   compile (cl.exe included). Tests: Tasks 2–4, 7, 20 (`*.refused*`, `Names.collisionRefused`, fuzz).

---

## File structure

```
wit/wasi/0.3.2/{cli,clocks,filesystem,http,random,sockets}/*.wit, wit/wasi/0.3.2/MANIFEST   vendored, verbatim
wit/isoline/host.wit                 the union world (D4)
src/isoline/wit/                     isoline_wit (→ isoline_text), isoline_wit_test
  WitLimits.hpp, WitError.hpp/.cpp   limits; WitErrorCode rows
  Lexer.hpp/.cpp, Tokens.hpp         token and keyword rows
  Ast.hpp, Parser.hpp/.cpp           flat AST per file
  Resolve.hpp, Resolver.cpp, Version.hpp/.cpp, TypeTable.hpp/.cpp, Functions.hpp/.cpp (functionsOf)
  loader/PackageLoader.hpp/.cpp      isoline_wit_loader (→ isoline_wit, core-cpp fs)
  component/ComponentTypes.hpp/.cpp  isoline_wit_component (→ isoline_wit, isoline_component)
  generator/                         isoline_wit_generator, isoline-wit-generator (main.cpp)
    Names.hpp/.cpp, TypeMapping.hpp/.cpp, Emitter.hpp/.cpp, HandleCodecs.cpp, Generator.hpp/.cpp
src/isoline/component/api/           (P11/P12, extended by Task 6) HostObjects.hpp/.cpp, Bindings.hpp
src/isoline/wasi/                    isoline_wasi, isoline_wasi_test
  WasiHost.hpp/.cpp, WasiContext.hpp/.cpp, WasiServices.hpp, NativeWasiServices.hpp/.cpp, WasiLimits.hpp,
  Grants.hpp, Pump.hpp/.cpp, CallRecorder.hpp/.cpp
  generated/<package>/<interface>.hpp/.cpp, generated/ResourceTypes.hpp, generated/BoundFunctions.cpp,
  generated/README.md, generated/.clang-format (DisableFormat)
  cli/, clocks/, random/, filesystem/  one Host*.hpp/.cpp + ErrorMapping per package
  policy/KeyDirectoryGuard.hpp/.cpp
src/isoline/cli/                     (P8) RunVerb.cpp, ComponentRun.hpp/.cpp, GrantOptions.hpp/.cpp, posix/SignalRows.cpp, windows/SignalRows.cpp
cmake/IsolineWitGenerate.cmake       isoline_wit_generate()
.gitattributes                       eol=lf for generated and golden files
tests/wit/                           corpus import (wit-parser ui), oracle fixtures (*.wit.wasm), golden/ (+ .clang-format), scripts
tests/wasi/                          isoline_adapter.py, run-wasi-testsuite.py, SuiteGroups.py, requirements.lock, Substitutes.hpp, worlds/*.dummy.wasm
scripts/fetch-wasi-testsuite.py, scripts/wasi-coverage.py, scripts/tools.lock
docs/wasi.md, docs/embedding.md, docs/cli.md, docs/conformance.md
tests/fuzz/WitReaderFuzzer.cpp, tests/fuzz/WitGeneratorFuzzer.cpp, tests/fuzz/seeds/isoline_wit_reader_fuzzer/
```

---

### Task 1: Pins, vendored WIT, the testsuite fetch and the runner's Python packages

**Files:** Create `wit/wasi/0.3.2/**` (verbatim copies), `wit/wasi/0.3.2/MANIFEST`,
`scripts/vendor-wasi-wit.py`, `scripts/fetch-wasi-testsuite.py`, `tests/wasi/requirements.lock`,
`tests/wasi/CMakeLists.txt` (`wasi-testsuite-fetch`, `wasi-wit-vendored-copy`, `wasi-testsuite-lock`);
modify `scripts/tools.lock`, `docs/conformance.md`, top-level `CMakeLists.txt`.

**Interfaces:**
- Produces: `wit/wasi/0.3.2/<package>/` (the six packages, `deps.toml`/`deps.lock` not copied),
  `MANIFEST` lines `<sha256>  <relative path>`; `scripts/tools.lock` rows
  `wasi-testsuite-source a7b7e2a6… <archive sha256>`, `wasi-testsuite-prebuilt de056c60… <archive sha256>`
  and one `wasi-testsuite/<name>.wasm <sha256>` row per prebuilt guest; `requirements.lock` (`requests`,
  `colorama` and their dependencies, `==` versions, `--hash=sha256:` each); the CMake cache path
  `ISOLINE_WASI_TESTSUITE_DIR` (default `${CMAKE_BINARY_DIR}/wasi-testsuite`) holding the unpacked
  trees and a venv.

- [ ] **Step 1: Failing tests** (CTest, label `lint`)
```
wasi-wit-vendored-copy      # every MANIFEST row matches its file; no unlisted .wit under wit/wasi/0.3.2
wasi-testsuite-lock         # fetch-wasi-testsuite.py --verify-only: 2 archive rows + 55 wasip3 rows, every row a 64-hex digest; requirements.lock hashes present
```
- [ ] **Step 2: Run** → FAIL (no files).
- [ ] **Step 3: Implement.** `vendor-wasi-wit.py <WASI checkout>` refuses unless `HEAD` is
  `bdadbbb8…`. `fetch-wasi-testsuite.py` downloads each pinned tree **by commit** as an archive over
  HTTPS, checks the archive's SHA-256 (runner, JSON and `fs-tests.dir` are covered, not just the
  guests), then each `.wasm` against `tools.lock`, unpacks, and creates a venv installing
  `requirements.lock` with `pip --require-hashes --no-deps`; it is a dependency of `wasi-suite` tests
  only. **Pre-flight (report before Step 4):** run the pinned `wasm-tools component wit` over every
  wasm32-wasip3 guest and record its imported interfaces and versions in `tests/wasi/README.md`. Stop
  and report if any imports a version other than `0.3.x`, or if a guest P14a's groups (D12) assign to
  the local packages imports `wasi:sockets`, `wasi:http` or `wasi:clocks/timezone` (the guests are built
  with `features:["clocks-timezone"]` and `generate_all`; only import pruning keeps timezone out). The
  wasip1 suites are never fetched (spec anti-goal).
- [ ] **Step 4: Run** → PASS. Mutation: change one byte of a vendored `.wit` → `wasi-wit-vendored-copy`
  fails; change one archive digest → the fetch refuses.
- [ ] **Step 5: Commit** `build(wasi): vendor the WASI 0.3.2 WIT and pin the wasi-testsuite`.

---

### Task 2: WIT lexer

**Files:** Create `src/isoline/wit/{CMakeLists.txt, WitLimits.hpp, WitError.hpp, WitError.cpp, Tokens.hpp, Lexer.hpp, Lexer.cpp, Lexer_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wit {
struct WitLimits { std::size_t maxSourceBytes = std::size_t { 16 } << 20U; uint32_t maxFiles = 4'096; uint32_t maxPackages = 1'024;
    uint32_t maxIdentifierBytes = 1'024; uint32_t maxTypeNesting = 100; /* = P11 maxTypeDepth */ uint32_t maxItems = 1'000'000; };
enum class WitErrorCode : uint8_t { SourceTooLarge, InvalidUtf8, UnterminatedComment, InvalidCharacter, InvalidIdentifier, IdentifierTooLong,
    UnexpectedToken, NestingTooDeep, TooManyItems, InvalidVersion, InvalidGate, UnknownName, DuplicateName, InvalidRename, Cycle, TypeMismatch,
    UnsupportedFeature, NameCollision /* generator */, TooManyFiles, TooManyPackages };
struct WitErrorRow { WitErrorCode code; std::string_view message; };
inline constexpr auto WitErrorTable = std::to_array<WitErrorRow>({ /* one row per code, in order */ });
struct WitError { WitErrorCode code; std::string file; text::SourcePosition position; std::string subject; };
template <typename T> using WitResult = std::expected<T, WitError>;
enum class TokenKind : uint8_t { Identifier, ExplicitIdentifier /* %name */, Integer, Version, DocComment, Keyword, Punctuation, End };
struct Token { TokenKind kind; std::string_view text; text::SourcePosition position; };
struct KeywordRow { std::string_view spelling; };                 // use, type, func, async, static, resource, record, …, error-context, map
inline constexpr auto KeywordRows = std::to_array<KeywordRow>({ /* WIT.md at the CM pin */ });
enum class LexMode : uint8_t { Ordinary, Version };              // the parser asks for Version after `@` and after `version =`
class Lexer { public: Lexer(std::string_view file, std::string_view source, WitLimits limits);
    [[nodiscard]] WitResult<Token> next(LexMode mode = LexMode::Ordinary); };
}
```
Identifiers follow WIT.md's `label` grammar (lowercase or uppercase kebab words, a word not starting
with a digit, `%` escape for keywords); `//` and nested `/* */` comments are skipped, `///` and `/** */`
are `DocComment`; punctuation rows: `{ } ( ) < > , ; : = . / @ -> * _`. In `LexMode::Version` the
lexer scans the longest run of SemVer characters (`[0-9A-Za-z.+-]`) as one `Version` token; `parseVersion`
(Task 3) validates it.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Lexer.tokensOfAnInterface")      // "interface x { f: async func(a: u32) -> string; }" → exact kind/text sequence
TEST_CASE("Lexer.explicitIdentifier")       // "%interface" → ExplicitIdentifier "interface"; "%" alone → InvalidIdentifier
TEST_CASE("Lexer.labelGrammar")             // "TLS-protocol-error" ok; "a--b", "-a", "a-", "a-1b" → InvalidIdentifier
TEST_CASE("Lexer.versionsAreContextual")    // "@0.3.0-rc-2025-09-16" → Punctuation "@", Version "0.3.0-rc-2025-09-16"; "version = 1.2.3+b.4" → Version; the same text in Ordinary mode → InvalidCharacter/InvalidIdentifier
TEST_CASE("Lexer.nestedBlockComment")       // "/* a /* b */ c */ x" → x; unterminated → UnterminatedComment at line/column of "/*"
TEST_CASE("Lexer.docCommentsKept")          // "/// d\nx" → DocComment " d", Identifier x
TEST_CASE("Lexer.refusesInvalidUtf8")       // "\xC3\x28" in a comment → InvalidUtf8 at its offset
TEST_CASE("Lexer.sourceAndIdentifierCaps")  // maxSourceBytes + 1 → SourceTooLarge before tokenising; 1'025-byte name → IdentifierTooLong
TEST_CASE("WitError.tableIsComplete")       // every WitErrorCode has exactly one row, in order
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** (character classes as a 256-entry `constexpr` table).
- [ ] **Step 4: Run** → PASS. Mutation: accept a trailing `-` in a label → `labelGrammar` fails; scan
  versions in Ordinary mode → `versionsAreContextual` fails.
- [ ] **Step 5: Commit** `feat(wit): add the WIT lexer`.

---

### Task 3: WIT parser — GCC + coverage gate

**Files:** Create `src/isoline/wit/{Ast.hpp, Parser.hpp, Parser.cpp, Parser_test.cpp, Version.hpp, Version.cpp, Version_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wit {
struct Version { uint64_t major; uint64_t minor; uint64_t patch; std::string prerelease; std::string build; auto operator<=>(Version const&) const = default; };
[[nodiscard]] WitResult<Version> parseVersion(std::string_view text);   // SemVer 2.0.0
struct PackageName { std::string packageNamespace; std::string name; std::optional<Version> version; };
enum class GateKind : uint8_t { None, Since, Unstable, Deprecated };
struct Gate { GateKind kind = GateKind::None; std::optional<Version> version; std::string feature; };
namespace ast {
using TypeExpressionId = uint32_t;   // index into Document::typeExpressions
enum class TypeExpressionKind : uint8_t { Primitive, Named, List, Option, Result, Tuple, Future, Stream, Own, Borrow, Map, ErrorContext };
struct TypeExpression { TypeExpressionKind kind; std::string name; std::vector<TypeExpressionId> children; std::optional<uint32_t> fixedLength; text::SourcePosition position; };
enum class FunctionKind : uint8_t { Freestanding, Method, Static, Constructor };
enum class Asyncness : uint8_t { Sync, Async };
struct Function { std::string name; FunctionKind kind; Asyncness asyncness; std::vector<std::pair<std::string, TypeExpressionId>> params; std::optional<TypeExpressionId> result; Gate gate; std::string docs; text::SourcePosition position; };
struct TypeDefinition { /* record | variant | enum | flags | resource (with functions) | alias */ };
struct Use { std::string path; std::vector<std::pair<std::string, std::optional<std::string>>> names; Gate gate; };
struct Interface { std::string name; std::vector<Use> uses; std::vector<TypeDefinition> types; std::vector<Function> functions; Gate gate; };
enum class WorldItemKind : uint8_t { ImportPath, ExportPath, ImportNamedInterface, ExportNamedInterface, ImportNamedFunction, ExportNamedFunction,
    ImportNamedPath /* import name: path */, ExportNamedPath, Use, Type, Include };
struct WorldItem { WorldItemKind kind; std::string name; std::string path; std::optional<Interface> inlineInterface; std::optional<Function> function;
    std::optional<Use> use; std::optional<TypeDefinition> type; std::vector<std::pair<std::string, std::string>> includeRenames; Gate gate; text::SourcePosition position; };
struct World { std::string name; std::vector<WorldItem> items; Gate gate; };
struct Document { std::string file; std::optional<PackageName> package; std::vector<Interface> interfaces; std::vector<World> worlds;
    std::vector<Use> topLevelUses; std::vector<NestedPackage> nestedPackages; std::vector<TypeExpression> typeExpressions; };
}
[[nodiscard]] WitResult<ast::Document> parseDocument(std::string_view file, std::string_view source, WitLimits const& limits);
}
```
Type expressions are parsed with an explicit stack; `list<T, N>` (🔧) parses into `fixedLength` and is
refused in resolution as `UnsupportedFeature` (P11's gate is off); `map<K, V>` (🗺️) and `error-context`
(📝) parse. The parser requests `LexMode::Version` after `@` and after `version =`.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Parser.everyVendoredFileParses")   // each wit/wasi/0.3.2/**/*.wit → a Document; counts of funcs per file match a literal table (130 total)
TEST_CASE("Parser.gatesRecorded")             // timezone.wit: interface gate Unstable{feature "clocks-timezone"}; every func Since{0.3.0}
TEST_CASE("Parser.prereleaseVersions")        // "package a:b@0.3.0-rc-2025-09-16;" and "@since(version = 0.3.0-rc-2025-09-16)" parse; "@1..0" → InvalidVersion
TEST_CASE("Parser.resourceFunctionKinds")     // "resource r { constructor(); m: func(); s: static async func(); }" → Constructor, Method, Static+Async
TEST_CASE("Parser.worldItems")                // a world with "use a.{t};", "type x = u32;", "import name: func();", "import n: a:b/i;", "export e: interface { … }" → the matching WorldItemKinds
TEST_CASE("Parser.deepTypeIsFlat")            // list<…> 100 deep ok; 101 → NestingTooDeep; 1e6 deep → NestingTooDeep, 0 recursion (stack probe), memory ratio-linear
TEST_CASE("Parser.nestedPackages")            // "package a:b; package c:d@1.0.0 { interface i {} }" → one nested package with its version
TEST_CASE("Parser.includeWith")               // "include x with { a as b }" → rename recorded (validity is the resolver's, Task 4)
TEST_CASE("Version.semverRules")              // "0.3.2", "1.0.0-rc.1+b", "0.3.0-rc-2025-09-16" ok; "01.0.0", "1.0", "1.0.0-" → InvalidVersion
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage.
  Mutation: drop the nesting check → `deepTypeIsFlat` fails under the cap.
- [ ] **Step 5: Commit** `feat(wit): parse WIT documents into a flat AST`.

---

### Task 4: Resolver — packages, `use`, `include`, worlds and gates; the package loader

**Files:** Create `src/isoline/wit/{Resolve.hpp, Resolver.cpp, Resolver_test.cpp, TypeTable.hpp, TypeTable.cpp, Functions.hpp, Functions.cpp, Functions_test.cpp}`, `src/isoline/wit/loader/{CMakeLists.txt, PackageLoader.hpp, PackageLoader.cpp, PackageLoader_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wit {
struct SourceFile { std::string path; std::string text; };
struct PackageSource { std::vector<SourceFile> files; };                       // one directory = one package
struct GateConfig { std::vector<std::string> enabledFeatures; };                // empty: every @unstable item dropped
using TypeId = uint32_t; using InterfaceId = uint32_t; using WorldId = uint32_t; using FunctionId = uint32_t;
enum class TypeKind : uint8_t { Bool, S8, U8, S16, U16, S32, U32, S64, U64, F32, F64, Char, String, List, Option, Result, Tuple,
    Record, Variant, Enum, Flags, Resource, Own, Borrow, Future, Stream, Map, ErrorContext, Alias };
struct Type { TypeKind kind; std::string name; std::optional<InterfaceId> owner; std::vector<TypeId> children; std::vector<std::string> labels; };
struct Function { std::string name; ast::FunctionKind kind; ast::Asyncness asyncness; std::optional<TypeId> resource;
    std::vector<std::pair<std::string, TypeId>> params; std::optional<TypeId> result; Gate gate; };
struct Interface { std::string name; PackageName package; std::vector<TypeId> types; std::vector<FunctionId> functions; Gate gate; };
enum class Direction : uint8_t { Import, Export };
struct PlainName { std::string name; };
using WorldKey = std::variant<PlainName, InterfaceId>;                          // interface keys de-duplicate, plain names conflict
struct WorldEntry { Direction direction; WorldKey key; std::variant<InterfaceId, FunctionId, TypeId> item; };
struct World { std::string name; PackageName package; std::vector<WorldEntry> entries; };
class Resolve { public:
    [[nodiscard]] std::optional<WorldId> findWorld(std::string_view qualified) const;      // "wasi:cli/command@0.3.2"
    [[nodiscard]] std::optional<InterfaceId> findInterface(std::string_view qualified) const;
    [[nodiscard]] Type const& typeAt(TypeId) const; [[nodiscard]] Function const& functionAt(FunctionId) const;
    [[nodiscard]] Interface const& interfaceAt(InterfaceId) const; [[nodiscard]] World const& worldAt(WorldId) const; };
[[nodiscard]] WitResult<Resolve> resolve(std::span<PackageSource const> packages, GateConfig const& gates, WitLimits const& limits);
struct QualifiedFunction { std::string path; /* "wasi:filesystem/types#descriptor.read-via-stream" (P13 map form) */ Direction direction; ast::Asyncness asyncness; FunctionId function; };
/// Every (function, direction) a world imports or exports, transitively through included worlds and used interfaces, in declaration order.
[[nodiscard]] std::vector<QualifiedFunction> functionsOf(Resolve const& resolve, WorldId world);
}
namespace isoline::wit::loader {
/// Reads each directory beneath @p root as one package (files sorted by name), within @p limits.
[[nodiscard]] core::async::Task<WitResult<std::vector<PackageSource>>> loadPackageDirectories(core::fs::IDescriptor& root, std::span<std::string const> directories, WitLimits const& limits);
}
```
Packages are ordered by Kahn's algorithm over `use`/`include` edges (a cycle → `Cycle`, naming one
edge). A reference to `wasi:clocks/types@0.3.2` resolves only to a package of exactly that name and
version (D1). Version-less paths inside one package resolve locally. Gates per D2 (inherited, not
cross-checked). World entries per D1's keys; `include … with { a as b }` renames plain names only.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Resolver.wasiWorldsResolve")           // the six vendored packages + wit/isoline/host.wit → worlds wasi:cli/command, wasi:http/service, wasi:http/middleware, isoline:host/wasi
TEST_CASE("Functions.wasiCountsMatchTheMap")      // functionsOf (imports and exports) over every vendored world, deduplicated by path: 127; with enabledFeatures {"clocks-timezone"}: 130; imports only: 126; per package cli 12, clocks 6 (9), filesystem 26, http 37, random 5, sockets 41
TEST_CASE("Functions.obligationsByDirection")     // functionsOf(isoline:host/wasi) keyed by (path, direction): 128 — wasi:http/handler#handle once as Import, once as Export
TEST_CASE("Functions.pathsMatchTheMap")           // the 130 qualified paths == the P13 map's first column (literal copied into Functions_test.cpp)
TEST_CASE("Resolver.unstableDroppedUnlessEnabled")// timezone absent from wasi:clocks/imports by default; present when enabled
TEST_CASE("Resolver.includedWorldWithGatedOutImport") // world w includes a world importing an @unstable interface, feature off → w resolves, import absent
TEST_CASE("Resolver.ungatedMemberInheritsGate")   // "@since(version = 0.3.0) resource fields { constructor(); }" → resolves; constructor's gate Since 0.3.0
TEST_CASE("Resolver.cyclicUseRefused")            // a uses b, b uses a → Cycle naming "a -> b"
TEST_CASE("Resolver.unknownAndDuplicateNames")    // use of an undefined type → UnknownName at its position; two packages named x:y@1.0.0 → DuplicateName
TEST_CASE("Resolver.worldKeys")                   // the same interface imported twice → one entry; plain name "f" imported twice → DuplicateName
TEST_CASE("Resolver.includeRenamesPlainNames")    // world a { import f: func(); } included with { f as g } → world imports "g"
TEST_CASE("Resolver.interfaceRenameRefused")      // include wasi:cli/imports with { stdin as input } → InvalidRename naming "stdin"
TEST_CASE("Resolver.versionsMatchExactly")        // use x:y/i@1.0.0 with only x:y@1.2.0 supplied → UnknownName
TEST_CASE("Resolver.fixedLengthListRefused")      // list<u8, 4> → UnsupportedFeature "fixed-length lists"
TEST_CASE("PackageLoader.readsDirectories")       // in-memory fs with two package directories → two PackageSources, files sorted; 4'097 files → TooManyFiles
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: keep `@unstable`
  items by default → `wasiCountsMatchTheMap` fails (130); accept semver-compatible versions →
  `versionsMatchExactly` fails.
- [ ] **Step 5: Commit** `feat(wit): resolve WIT packages, worlds and feature gates`.

---

### Task 5: Component types, the wasm-tools oracle and the wit-parser corpus

**Files:** Create `src/isoline/wit/component/{CMakeLists.txt, ComponentTypes.hpp, ComponentTypes.cpp, ComponentTypes_test.cpp}`, `tests/wit/{make-oracle.sh, oracle/*.wit.wasm, import-wit-corpus.py, corpus/**, CorpusRunner_test.cpp, SkipReasons.hpp}`.

**Interfaces:**
```cpp
namespace isoline::wit::component {
class ComponentTypeBuilder { public:
    explicit ComponentTypeBuilder(Resolve const& resolve, isoline::component::types::TypeArena& arena);
    [[nodiscard]] WitResult<isoline::component::types::TypeId> type(TypeId type);
    [[nodiscard]] WitResult<isoline::component::api::FunctionTypeSpec> function(FunctionId function); };
}
```
`make-oracle.sh` (pinned wasm-tools) builds a temporary tree `<package>/deps/<dependency>/` per
package (`component wit <package> --wasm` needs its dependencies there), runs it, and commits the
binaries; the test decodes each with P11's decoder and validator and compares every function type with
`ComponentTypeBuilder`'s under P11's `TypeRelation` both ways. The corpus importer copies
`crates/wit-parser/tests/ui/**` at v1.263.0: files under `parse-fail/` must be refused, the rest must
resolve, and each resolved world is compared with the corpus' `.wit.json` (names, item keys,
directions); skips only from `SkipReasons` rows (`gated <feature>` for 🔧/🧵/🪺, `wit-parser extension
<name>` for syntax WIT.md at the CM pin does not define, `drift CM 1a743de6 <item>` where the corpus
follows a newer CM than P11's pin) — anything else refused.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("ComponentTypes.matchWasmToolsEncoding")  // every function of every vendored interface ≡ the decoded oracle's type (subtype both ways)
TEST_CASE("ComponentTypes.resourceIdentityPerInterface") // descriptor in filesystem/types and in a second interface's use → one resource type
TEST_CASE("ComponentTypes.asyncFunctionsAreAsync")   // descriptor.get-flags → async (30 async funcs at the pin); descriptor.read-via-stream → sync
TEST_CASE("WitCorpus.uiFilesResolve")                // every non-skipped ui/*.wit resolves and matches its .wit.json; every parse-fail/* refused
TEST_CASE("WitCorpus.skipReasonsAreRows")            // a skip without a SkipReasons row fails the run
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: map `borrow<R>`
  to `own<R>` → `matchWasmToolsEncoding` fails.
- [ ] **Step 5: Commit** `feat(wit): build component types from WIT, checked against wasm-tools`.

---

### Task 6: Store-owned host objects and the typed call support — GCC + coverage gate

**Files:** Create `src/isoline/component/api/{HostObjects.hpp, HostObjects.cpp, HostObjects_test.cpp, Bindings.hpp, Bindings_test.cpp}`; modify `api/{ComponentStore.*, Linker.*}` (P11 Task 16, P12 Tasks 16, 19), `docs/embedding.md`.

**Interfaces:**
```cpp
namespace isoline::component::api {
/// A host object a store owns on the guest's behalf (D6). Destroyed when its last own handle drops, when released, or with the store.
class IHostObject { public: virtual ~IHostObject() = default; };
// HostResourceType gains: [[nodiscard]] static HostResourceType objectBacked(std::string name);
// ComponentStore gains (host contexts reach them through store()):
//   [[nodiscard]] std::expected<canonical::ResourceValue, canonical::Trap> newObject(HostResourceType const& type, std::unique_ptr<IHostObject> object);
//   [[nodiscard]] IHostObject* object(HostResourceType const& type, uint32_t rep) noexcept;        // nullptr: not this type or dropped
//   [[nodiscard]] std::expected<std::unique_ptr<IHostObject>, canonical::Trap> release(HostResourceType const& type, uint32_t rep);   // own parameter moved to the host
}
namespace isoline::component::api::typed {   // runtime support every generated binding includes
template <typename T> using HostResult = std::expected<T, isoline::api::HostFailure>;
enum class AsyncEnd : uint8_t { Failed, Cancelled };
struct AsyncHostError { AsyncEnd end = AsyncEnd::Failed; isoline::api::HostFailure failure; };
template <typename T> using AsyncHostResult = std::expected<T, AsyncHostError>;   // Cancelled → HostCallOutcome::Cancelled (P12 Task 18)
enum class BindingDirection : uint8_t { Import, Export };
enum class BindingAsyncness : uint8_t { Sync, Async };
struct BoundFunction { std::string_view path; BindingDirection direction; BindingAsyncness asyncness; };   // generated manifest rows
class ICallObserver { public: virtual ~ICallObserver() = default; virtual void reached(BoundFunction const& function) noexcept = 0; };
class HostCall { public: explicit HostCall(HostComponentContext& context);
    template <typename State> [[nodiscard]] State& state();                      // store().embedderState(), Require(dynamic_cast) — a programmer error otherwise
    template <typename Object> [[nodiscard]] HostResult<canonical::ResourceValue> adopt(HostResourceType const& type, std::unique_ptr<Object> object);
    template <typename T> [[nodiscard]] HostResult<std::pair<StreamWriter<T>, Stream<T>>> newStream();
    template <typename T> [[nodiscard]] HostResult<std::pair<FutureWriter<T>, Future<T>>> newFuture();
    template <typename T> [[nodiscard]] StreamReader<T> reader(Stream<T> stream);
    [[nodiscard]] std::expected<void, ComponentCallError> spawn(core::async::Task<void> task); };   // P12's ComponentStore::spawn, unchanged
class AsyncHostCall { /* the same, over AsyncHostComponentContext, plus */ [[nodiscard]] core::async::StopToken const& stopToken() const noexcept;
    [[nodiscard]] std::unexpected<AsyncHostError> cancelled() const noexcept; };
template <typename T> class StreamWriter { public: [[nodiscard]] core::async::Task<std::expected<CopyOutcome, ComponentCallError>> write(std::vector<T> elements); void close() noexcept; };
template <typename T> class StreamReader { public: [[nodiscard]] core::async::Task<std::expected<std::pair<std::vector<T>, CopyOutcome>, ComponentCallError>> read(uint32_t maxElements); };
template <typename T> class FutureWriter { public: [[nodiscard]] core::async::Task<std::expected<CopyOutcome, ComponentCallError>> write(T value); };
template <typename T> class FutureReader { public: [[nodiscard]] core::async::Task<std::expected<std::pair<T, CopyOutcome>, ComponentCallError>> read(); };
}
```
`StreamWriter<T>`/`StreamReader<T>` wrap P12's `HostStreamWriter`/`HostStreamReader` (the byte path for
`uint8_t`), through `TypeOf<T>` for handle-free `T` and through the generated `HandleCodec<T>` (Task 8)
otherwise; writers and readers own their P12 ends and hold no host object. Host objects live in a
chunked slot table capped by the store's handle budget; dropping or releasing an `objectBacked` handle
runs on the store's thread. There is no store-owned task seam here: `spawn` is P12's.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("HostObjects.dropDestroysOnce")        // guest drops own → object destructor ran once; borrow lookup after → nullptr
TEST_CASE("HostObjects.wrongTypeIsNull")         // rep of type A looked up as type B → nullptr
TEST_CASE("HostObjects.releaseMovesOwnership")   // guest passes own to a host function → release returns the object, handle gone (guest reuse traps UnknownHandle), destructor runs when the host drops it
TEST_CASE("HostObjects.releaseWhileLentTraps")   // own released while a borrow of it is lent → Trap, object stays
TEST_CASE("HostObjects.capIsHandleBudget")       // maxHandles 2 → third newObject Trap Handles, no allocation (counting allocator)
TEST_CASE("HostObjects.storeTeardownDestroysAll")// 10 live objects, store destroyed → 10 destructor calls, LSan clean
TEST_CASE("HostObjects.objectSharesOutliveHandle") // [ASan] host object holding shared_ptr<X>; spawned task keeps a share; guest drops the handle → task still uses X safely, X destroyed after the task
TEST_CASE("Bindings.stateIsTheEmbedderState")    // createConcurrent with a test IEmbedderState → HostCall::state<T>() is it, in sync and async calls
TEST_CASE("Bindings.spawnIsP12s")                // HostCall::spawn counts in maxBackgroundHostTasks (cap 1 → second refused with ComponentCallError); quiescent() waits for it
TEST_CASE("Bindings.typedStreamRoundTrip")       // StreamWriter<uint8_t> writes 3 batches; guest reads all; StreamReader<uint8_t> reads guest bytes exactly
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`; `gcc-debug`;
  coverage; wine. Mutation: leave the handle in the table on `release` → `releaseMovesOwnership` fails.
- [ ] **Step 5: Commit** `feat(component): store-owned host objects and typed call support for generated bindings`.

---

### Task 7: Generator — names and types

**Files:** Create `src/isoline/wit/generator/{CMakeLists.txt, Names.hpp, Names.cpp, Names_test.cpp, TypeMapping.hpp, TypeMapping.cpp, TypeMapping_test.cpp, Emitter.hpp, Emitter.cpp}`, `tests/wit/golden/types/*.{wit,hpp}`, `tests/wit/golden/.clang-format`, `.gitattributes`.

**Interfaces:**
```cpp
namespace isoline::wit::generator {
enum class NamePosition : uint8_t { Type, Enumerator, Function, Field, Parameter, Namespace };
enum class ReservedWordSource : uint8_t { CppKeyword, CLibraryMacro, WindowsSdkMacro, GeneratorParameter };
struct ReservedWordRow { std::string_view word; ReservedWordSource source; };   // D5: keywords, stdin/stdout/stderr/errno/assert/offsetof/setjmp/unix/linux, interface/min/max/near/far/small, call/context
inline constexpr auto ReservedWordRows = std::to_array<ReservedWordRow>({ /* … */ });
struct NamePositionRow { NamePosition position; std::string_view escapeSuffix; };  // Function→"Function", Field→"Field", Namespace→"Interface", …
[[nodiscard]] std::string cppName(std::string_view witName, NamePosition position);   // "read-via-stream"→"readViaStream", "new"→"newFunction", "stdout"→"stdoutInterface"
class NameScope { public: [[nodiscard]] WitResult<std::string> claim(std::string_view witName, NamePosition position, text::SourcePosition where); };  // NameCollision on a repeat
struct TypeMappingRow { TypeKind kind; std::string_view cppTemplate; std::string_view typedRow; };   // U32 → "uint32_t"; List → "std::vector<{0}>"; Result → "std::expected<{0}, {1}>"; …
inline constexpr auto TypeMappingRows = std::to_array<TypeMappingRow>({ /* every TypeKind exactly once */ });
class Emitter { public: void line(std::string_view text); void open(std::string_view head); void close(std::string_view tail = "}"); [[nodiscard]] std::string take(); };   // 4-space indent; deterministic
/// Emits the C++ declarations of every type an interface defines, in dependency order (Kahn), with their typed:: rows.
/// Type expressions are printed from an explicit post-order stack; no function here recurses over WIT structure.
[[nodiscard]] WitResult<std::string> emitTypes(Resolve const& resolve, InterfaceId interface, std::string_view cppNamespace);
}
```
`result<_, E>` → `std::expected<void, E>`, `result` → `std::expected<void, typed::Unit>`, `option<T>`
→ `std::optional<T>`, `char` → `char32_t`, `list<u8>` → `std::vector<uint8_t>`; an alias is a `using`.
Namespace-scope constants are `inline constexpr`; nothing is `static` or in an unnamed namespace (D4).

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Names.caseRules")                // literal table: ("read-via-stream", Function) → "readViaStream"; ("descriptor-stat", Type) → "DescriptorStat"; ("HTTP-request-URI-too-long", Enumerator) → "HttpRequestUriTooLong"
TEST_CASE("Names.reservedWordsEscaped")     // ("new", Function) → "newFunction"; ("default", Field) → "defaultField"; ("stdout", Namespace) → "stdoutInterface"; ("interface", Parameter) → "interfaceParameter"; ("call", Parameter) → "callParameter"
TEST_CASE("Names.collisionRefused")         // functions "new-function" and "new" in one interface → NameCollision naming both and their positions
TEST_CASE("TypeMapping.rowsComplete")       // every TypeKind has one row
TEST_CASE("TypeMapping.goldenTypes")        // tests/wit/golden/types/*.wit → emitted text == *.hpp byte for byte
TEST_CASE("TypeMapping.emittedTypesCompile")// golden headers compiled into this test (static_assert TypeOf rows ≡ ComponentTypeBuilder types)
TEST_CASE("TypeMapping.dependencyOrder")    // record a uses record b declared later → b emitted first
TEST_CASE("TypeMapping.deepTypeIterative")  // a 100-deep nested type → emitted; stack probe shows no growth with depth (0 recursion)
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: drop the
  Windows-SDK rows → `reservedWordsEscaped` fails.
- [ ] **Step 5: Commit** `feat(wit): generate C++ names and type declarations from WIT`.

---

### Task 8: Generator — functions, resources and handles at any depth

**Files:** Create `src/isoline/wit/generator/{Generator.hpp, Generator.cpp, HandleCodecs.cpp, Generator_test.cpp}`, `tests/wit/golden/interfaces/*`, `tests/wit/roundtrip/{toy.wit, toy.wat, ToyBindings_test.cpp}`.

**Interfaces:**
```cpp
namespace isoline::wit::generator {
struct GeneratorOptions { std::string world; std::string cppNamespace; std::string includePrefix; std::string headerComment; };
struct GeneratedFile { std::string path; std::string contents; };
/// One .hpp/.cpp per interface of the world (each once), ResourceTypes.hpp and BoundFunctions.cpp. Deterministic.
[[nodiscard]] WitResult<std::vector<GeneratedFile>> generate(Resolve const& resolve, WorldId world, GeneratorOptions const& options);
}
```
Per imported interface (D4): `class IHost`, `class I<Resource> : public component::api::IHostObject`
per resource, and `void define(Linker&, ResourceTypes const&, std::shared_ptr<IHost>,
typed::ICallObserver*)` registering each function via `makeTypedHostFunction` (sync) or
`Linker::defineAsyncFunction` (async); the glue calls `observer->reached(row)` first when an observer is
set. `ResourceTypes.hpp`: `struct ResourceTypes { HostResourceType <resource>…; [[nodiscard]] static
ResourceTypes create(); }`, one member per resource of the world, each `objectBacked` once.
`HandleCodecs.cpp` emits `HandleCodec<T>` for every type containing `own`/`borrow` at any depth
(lower: every `own` adopted with `newObject`, every `borrow` resolved; lift: `own` parameters taken
with `release`, borrows with `object`; a stale or foreign rep traps `UnknownHandle` before the host
runs), in dependency order, each codec calling only already-emitted ones (call depth = the type's
static depth ≤ 100; values in lists are iterated). This task covers sync and async functions,
constructors, methods, statics and handles in aggregates; streams, futures and exports are Task 9's.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Generator.goldenInterfaces")      // golden interface with a resource (constructor, method, static, async method) → byte-identical .hpp/.cpp
TEST_CASE("Generator.deterministic")         // generate twice → identical bytes; file order sorted by path
TEST_CASE("Generator.resourceTypesShared")   // toy world: interfaces a and b both use resource r → one ResourceTypes member; define(a) and define(b) take the same token
TEST_CASE("ToyBindings.syncAndAsyncRoundTrip")   // toy.wat (P11 text) guest calls host sync f(u32)→string and async g()→u64 through generated glue; values exact
TEST_CASE("ToyBindings.resourceLifecycle")       // guest constructs, calls a method (borrow), drops → IHost::makeCounter once, method sees state, destructor once
TEST_CASE("ToyBindings.staleBorrowTraps")        // guest passes a dropped handle → Trap UnknownHandle, host method never called
TEST_CASE("ToyBindings.handlesInsideAggregates") // list<tuple<counter, string>>, option<counter>, result<counter, e> returned → every handle adopted, guest sees live handles; own<counter> parameter → released to the host
TEST_CASE("ToyBindings.observerSeesImports")     // observer set → reached(path, Import) once per call
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: skip the
  stale-rep check → `staleBorrowTraps` fails; mint a type per `define` → `resourceTypesShared` fails.
- [ ] **Step 5: Commit** `feat(wit): generate C++ host bindings for functions, resources and handles`.

---

### Task 9: Generator — streams, futures, export binders and the union world — GCC + coverage gate

**Files:** Modify `src/isoline/wit/generator/{Generator.cpp, HandleCodecs.cpp, Generator_test.cpp}`; create `wit/isoline/host.wit`, `tests/wit/golden/worlds/*`, extend `tests/wit/roundtrip/{toy.wit, toy.wat, ToyBindings_test.cpp}`.

**Interfaces:** Per exported interface: `class Exports { [[nodiscard]] static std::optional<Exports>
bind(ComponentInstance&, typed::ICallObserver*); [[nodiscard]] core::async::Task<std::expected<R,
ComponentCallError>> f(…); }` over `callAsync`, calling `observer->reached(row)` with
`BindingDirection::Export` before each call. `stream<T>`/`future<T>` parameters and results map to
`typed::Stream<T>`/`Future<T>`, and their elements go through `HandleCodec<T>` when `T` holds handles
(`stream<tcp-socket>`, `future<result<option<trailers>, …>>`). `BoundFunctions.cpp`:
`std::span<typed::BoundFunction const> boundFunctions()`, one row per (path, direction). An interface
both imported and exported (`wasi:http/handler` in middleware) gets `IHost` + `define` and `Exports` in
one namespace.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Generator.goldenStreamsAndExports")   // golden interface with stream<u8>, future<result<_, e>>, stream<r> and an export → byte-identical
TEST_CASE("Generator.boundFunctionsMatchWit")    // BoundFunctions of the toy world == functionsOf(toy world) by (path, direction)
TEST_CASE("Generator.unionWorldEmitsEachInterfaceOnce") // isoline:host/wasi → every interface file once; wasi:http/handler has IHost and Exports; 128 BoundFunctions rows
TEST_CASE("ToyBindings.hostStreamToGuest")       // host returns stream<u8> filled by a spawned writer (P12 spawn); guest reads "abc"; future ok
TEST_CASE("ToyBindings.streamOfHandles")         // host writes stream<counter> elements → each adopted on write; guest drops one, uses another
TEST_CASE("ToyBindings.exportBinderCallsGuest")  // Exports::bind on toy instance; run() → ok; observer saw (run, Export)
TEST_CASE("ToyBindings.wrongWorldFailsBind")     // Exports::bind on an instance without the export → nullopt
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage;
  wine. Mutation: lift stream elements through `TypeOf` instead of the codec → `streamOfHandles` fails.
- [ ] **Step 5: Commit** `feat(wit): generate streams, futures and export binders over one union world`.

---

### Task 10: `isoline-wit-generator`, `isoline_wit_generate()` and the checked-in WASI bindings

**Files:** Create `src/isoline/wit/generator/main.cpp`, `cmake/IsolineWitGenerate.cmake`, `src/isoline/wasi/generated/**` (generated), `src/isoline/wasi/generated/{README.md, .clang-format}`, `scripts/regenerate-wasi-bindings.sh`, `tests/wit/GeneratorTool_test.cmake`, `tests/wasi/WasiBindings_test.cmake`; modify `src/isoline/CMakeLists.txt`, `.gitattributes`, `docs/embedding.md`.

**Interfaces:**
- Produces: `isoline-wit-generator --wit <dir>… --world <qualified> --namespace <ns> --include-prefix <p> --output <dir> [--feature <name>]…`
  (built on `core::cli`, reading through `isoline_wit_loader`; exit 0, 1 on a `WitError` printed
  `file:line:column: message`, 2 on usage); installed; `isoline_wit_generate(TARGET <t> WIT <dirs…>
  WORLD <w> NAMESPACE <ns> OUTPUT <dir>)` adds a custom command with the host-built tool. The checked-in
  bindings: world `isoline:host/wasi` (D4) into namespace `isoline::wasi::generated`, include prefix
  `isoline/wasi/generated`; header comment `// Generated by isoline-wit-generator from WASI v0.3.2 (bdadbbb8). Do not edit.`
  `isoline_wasi` compiles all but `generated/http/**`, which P14b's `isoline_wasi_http` compiles (until
  then only `WasiBindings.compileClean` builds it); the http TU gets `/bigobj` under MSVC front ends.

- [ ] **Step 1: Failing tests**
```
wasi-bindings-up-to-date         # (lint) regenerate into a temp dir; diff -r against src/isoline/wasi/generated → empty (LF, DisableFormat)
GeneratorTool.errorIsPositioned  # bad.wit → exit 1, stderr "bad.wit:3:7: unknown name `foo`"
GeneratorTool.cmakeFunction      # a tiny consumer project in tests/wit/consumer builds with isoline_wit_generate() and runs
WasiBindings.compileClean        # every generated header compiles alone (one TU per header, include-what-you-use) under -Werror and clang-tidy
WasiBindings.noInternalLinkage   # nm/llvm-nm over the one-TU-per-header objects: no local (t/d/b) symbol from generated code; grep: no "static " at namespace scope, no "namespace {"
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine (the tool and the
  generated code under clang-cl). `WasiBindings.compileClean` also runs in **native Windows CI with
  cl.exe** (`/W4 /WX`, `windows.h` and `combaseapi.h` included first), which decides: clang-cl under wine
  checks the STL, not MSVC's front end or C4xxx. Mutation: edit one generated line by hand →
  `wasi-bindings-up-to-date` fails; drop the `stdout` macro row → the cl.exe job fails.
- [ ] **Step 5: Commit** `feat(wasi): generate and check in the WASI 0.3.2 host bindings`.

---

### Task 11: WASI host core — services, limits, context, the preopen guard seam, error rows and stream pumps

**Files:** Create `src/isoline/wasi/{CMakeLists.txt, WasiServices.hpp, NativeWasiServices.hpp, NativeWasiServices.cpp, WasiLimits.hpp, Grants.hpp, WasiContext.hpp, WasiContext.cpp, WasiHost.hpp, WasiHost.cpp, Pump.hpp, Pump.cpp, CallRecorder.hpp, CallRecorder.cpp, WasiHost_test.cpp, Pump_test.cpp, testing/WasiFixture.hpp}`, `tests/wasi/lint-ambient-io.cmake`.

**Interfaces:**
```cpp
namespace isoline::wasi {
enum class Terminal : uint8_t { Absent, Present };
struct TerminalPresence { Terminal input = Terminal::Absent; Terminal output = Terminal::Absent; Terminal error = Terminal::Absent; };
class ICallRecorder : public component::api::typed::ICallObserver {};          // --wasi-call-log writes (path, direction) lines
struct WasiServices { core::net::EventLoop& loop; core::async::IExecutor& blocking; core::fs::IDescriptorFileSystem& fileSystem; core::fs::PathPolicy const& pathPolicy;
    core::IRandom& random; core::IRandom& insecureRandom; core::platform::IWallClock& wallClock;
    core::net::IInputStream& standardInput; core::net::IOutputStream& standardOutput; core::net::IOutputStream& standardError;
    TerminalPresence terminals; ICallRecorder* recorder = nullptr; };
/// The native implementations, owned; the CLI's and P17's way to a WasiServices (D8).
class NativeWasiServices { public: [[nodiscard]] WasiServices services() noexcept; };
[[nodiscard]] std::expected<std::unique_ptr<NativeWasiServices>, WasiSetupError> makeNativeWasiServices(core::net::EventLoop& loop, core::async::IExecutor& blocking);
struct WasiLimits { std::size_t maxReadChunk = 64 * 1024; uint64_t maxRandomBytesPerCall = 64 * 1024; uint32_t maxDirectoryEntriesPerRead = 256;
    std::size_t maxArgumentBytes = 1 << 20; std::size_t maxEnvironmentBytes = 1 << 20; uint32_t maxPreopens = 256; std::size_t maxStdinRemainder = 64 * 1024; };
enum class DirectoryAccess : uint8_t { ReadOnly, ReadWrite };
struct DirectoryGrant { std::filesystem::path hostDirectory; std::string guestPath; DirectoryAccess access = DirectoryAccess::ReadOnly; };
struct EnvironmentVariable { std::string name; std::string value; };
struct Grants { std::vector<std::string> arguments; /* [0] = the component's basename */ std::vector<EnvironmentVariable> environment;
    std::vector<DirectoryGrant> directories; std::optional<std::string> initialWorkingDirectory; };
enum class GrantRefusal : uint8_t { IsKeyDirectory, ContainsKeyDirectory, InsideKeyDirectory, IdentityUnavailable };
/// Decides on an opened preopen before the guest can see it (D9).
class IPreopenGuard { public: virtual ~IPreopenGuard() = default;
    [[nodiscard]] virtual core::async::Task<std::expected<void, GrantRefusal>> check(core::fs::IDescriptor const& opened) const = 0; };
enum class WasiSetupFailure : uint8_t { PreopenFailed, GrantRefused, TooManyPreopens, ArgumentsTooLarge, EnvironmentTooLarge, StandardStreamsFailed };
struct WasiSetupError { WasiSetupFailure failure; std::string subject; std::optional<core::fs::FsError> cause; std::optional<GrantRefusal> refusal; };
struct ExitRequest { uint8_t code; };
class WasiContext final : public component::api::IEmbedderState { public:
    /// Opens every grant once (rights from DirectoryAccess), passes each opened descriptor to @p guard (nullptr: none) and keeps exactly that descriptor; checks the size limits.
    [[nodiscard]] static core::async::Task<std::expected<std::unique_ptr<WasiContext>, WasiSetupError>> create(WasiServices const& services, Grants grants, WasiLimits limits, IPreopenGuard const* guard);
    [[nodiscard]] std::optional<ExitRequest> exitRequest() const noexcept; void requestExit(ExitRequest request) noexcept;
    [[nodiscard]] Grants const& grants() const noexcept; };
class WasiHost { public: WasiHost(WasiServices services, WasiLimits limits);   // builds generated::ResourceTypes once
    /// Defines every interface of the union world this build implements (P14a: all but wasi:sockets and wasi:http) on @p linker.
    void define(component::api::Linker& linker) const; };
enum class ChunkEnd : uint8_t { More, Reached };
struct ByteChunk { std::vector<std::byte> bytes; ChunkEnd end = ChunkEnd::More; };
template <typename Error> class IByteSource { public: virtual ~IByteSource() = default;
    [[nodiscard]] virtual core::async::Task<std::expected<ByteChunk, Error>> read(std::size_t maxBytes) = 0; };
template <typename Error> class IByteSink { public: virtual ~IByteSink() = default;
    [[nodiscard]] virtual core::async::Task<std::expected<std::size_t, Error>> write(std::vector<std::byte> bytes) = 0;
    [[nodiscard]] virtual core::async::Task<std::expected<void, Error>> finish() = 0; };
/// Copies @p source into the guest-readable stream until its end, an error, a guest drop or a stop; then resolves @p completion.
/// The source owns shares of whatever it reads (D7); the pump holds no host object.
template <typename Error> [[nodiscard]] core::async::Task<void> pumpToGuest(std::shared_ptr<IByteSource<Error>> source, typed::StreamWriter<uint8_t> writer, typed::FutureWriter<std::expected<void, Error>> completion, std::size_t maxChunk);
/// Copies the guest's stream into @p sink until the guest closes it; each chunk is written through before the next read.
template <typename Error> [[nodiscard]] core::async::Task<std::expected<void, Error>> pumpFromGuest(typed::StreamReader<uint8_t> reader, std::shared_ptr<IByteSink<Error>> sink, std::size_t maxChunk);
}
```
`testing/WasiFixture.hpp` builds a `WasiServices` from `InMemoryDescriptorFileSystem` (POSIX policy), a
`ManualExecutor`-driven test loop, a deterministic `IRandom`, a fixed wall clock and in-memory stdio,
plus a store from `createConcurrent(…, WasiContext, …)` — every later task's tests use it. The
generated glue fires the recorder (Task 8); host classes never call it. `lint-ambient-io` greps
`src/isoline/wasi/` for the banned ambient calls.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("WasiContext.preopensOpenedWithRights") // ReadOnly grant → descriptor flags Read; ReadWrite → Read|MutateDirectory
TEST_CASE("WasiContext.guardSeesTheKeptDescriptor") // spy guard: check() receives the descriptor later returned by get-directories (isSameObject), openPreopen called once per grant
TEST_CASE("WasiContext.guardRefusalFails")        // guard refuses → GrantRefused with its refusal, naming the grant; no context
TEST_CASE("WasiContext.missingDirectoryFails")    // grant of a non-existent dir → PreopenFailed naming it, NoEntry cause
TEST_CASE("WasiContext.limitsChecked")            // 257 preopens → TooManyPreopens; 1 MiB + 1 of environment → EnvironmentTooLarge
TEST_CASE("NativeWasiServices.builds")            // makeNativeWasiServices over a test loop → services() usable, stdio handles from processStandardHandles
TEST_CASE("Pump.copiesUntilEnd")                  // 1 MiB source in 64 KiB chunks → guest reads exact bytes; completion ok
TEST_CASE("Pump.sourceErrorResolvesFuture")       // source fails after 2 chunks → guest got 2 chunks, future err(the mapped error)
TEST_CASE("Pump.guestDropsStream")                // guest drops the readable end mid-copy → pump stops, source's last share released, completion resolved
TEST_CASE("Pump.chunkNeverExceedsLimit")          // source asked with maxChunk only (spy), even when the guest posts 2^28 − 1 elements
TEST_CASE("Pump.fromGuestReportsSinkError")       // sink fails → pumpFromGuest returns that error; stream read stops
TEST_CASE("Pump.fromGuestWritesThrough")          // guest writes "a", keeps the stream open → sink saw "a" before the guest's next write (no buffering)
TEST_CASE("CallRecorder.recordsReachedFunctions") // recorder set: one call → one (path, Import) line
TEST_CASE("Lint.noAmbientIo")                     // grep finds none of the banned calls (driven by the CTest script; mutation: add std::getenv)
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: let the pump
  ask the source for the guest's posted length → `chunkNeverExceedsLimit` fails; reopen the grant after
  the guard → `guardSeesTheKeptDescriptor` fails.
- [ ] **Step 5: Commit** `feat(wasi): add the WASI host core over injected services`.

---

### Task 12: `wasi:random` and `wasi:clocks` — GCC + coverage gate

**Files:** Create `src/isoline/wasi/random/{HostRandom.hpp, HostRandom.cpp, HostRandom_test.cpp}`, `src/isoline/wasi/clocks/{HostClocks.hpp, HostClocks.cpp, HostClocks_test.cpp, ClockResolutionRows*.cpp}`; modify `WasiHost.cpp`.

**Interfaces:**
- Consumes: generated `random::random::IHost`, `random::insecure::IHost`, `random::insecureSeed::IHost`,
  `clocks::monotonicClock::IHost`, `clocks::systemClock::IHost` (D5 spellings; the generator's output
  wins); `WasiServices::{random, insecureRandom, wallClock, loop}`.
- Produces: `class HostRandom final : public generated::random::random::IHost, …` and `class HostClocks final : …`,
  each constructed from `WasiServices const&, WasiLimits const&`.
- Rules: `get-random-bytes(n)` returns `min(n, maxRandomBytesPerCall)` bytes, at least 1 when `n > 0`,
  empty for 0; `get-insecure-seed` is drawn once per `WasiContext`; monotonic `now` is
  `loop.clock().now()` in ns; `wait-until` a past mark completes at once; `wait-for(0)` yields one loop
  turn; both are coroutines on `EventLoop::sleepUntil` and, when the stop token fires, return
  `call.cancelled()`; `get-resolution` is a row (`ClockResolutionRows`, CMake-selected per OS); system
  `now` splits `IWallClock::now()` into `{seconds, nanoseconds}` with nanoseconds < 10^9, before-epoch
  times as negative seconds with positive nanoseconds.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Random.clampsToLimit")                 // get-random-bytes(2^64 − 1) → exactly maxRandomBytesPerCall bytes; counting allocator peak ≤ 2 × limit
TEST_CASE("Random.zeroIsEmptyNonZeroIsNonEmpty")  // 0 → []; 1 → 1 byte
TEST_CASE("Random.insecureSeedStablePerContext")  // two calls → equal; a second WasiContext → different
TEST_CASE("Clocks.monotonicFollowsLoopClock")     // advance manual clock 5 ms → now delta 5'000'000
TEST_CASE("Clocks.waitForSleepsOnTheLoop")        // wait-for(10 ms) pending until the clock advances 10 ms; no blocking executor job
TEST_CASE("Clocks.waitCancelled")                 // subtask.cancel during wait-until → the host task ends; loop timer count 0
TEST_CASE("Clocks.systemClockSplit")              // wall clock -1.5 s → {seconds −2, nanoseconds 500'000'000}
TEST_CASE("Clocks.timezoneNotDefined")            // Linker::resolve of a component importing wasi:clocks/timezone@0.3.2 → Unsatisfied (D2)
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage;
  wine; qemu. Mutation: return `n` bytes → `clampsToLimit` fails under the cap.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:random and wasi:clocks`.

---

### Task 13: `wasi:cli` — environment, exit, stdio and terminals

**Files:** Create `src/isoline/wasi/cli/{HostEnvironment.*, HostExit.*, HostStdio.*, HostTerminals.*, ErrorMapping.hpp, ErrorMapping.cpp, posix/PipeRows.cpp, windows/PipeRows.cpp, Cli_test.cpp}`; modify `WasiHost.cpp`, `WasiContext.*` (stdin remainder).

**Interfaces:**
- Produces: `HostEnvironment` (`get-environment`, `get-arguments` — `arguments[0]` is the component's
  basename, as the suite's `cli-env` expects `["cli-env.wasm","a","b","42"]` — `get-initial-cwd`, from
  `WasiContext::grants()`), `HostExit` (`exit`, `exit-with-code`: `requestExit`, then
  `HostFailure{"exit"}`), `HostStdio` (`stdin#read-via-stream` → `pumpToGuest` over `standardInput`;
  `stdout`/`stderr#write-via-stream` → a P12-`spawn`ed `pumpFromGuest` into the output stream, each
  chunk written through, resolving the returned future), `HostTerminals` (`get-terminal-std*` →
  `some(terminal-input|output)` objects when `TerminalPresence` says `Present`).
- **Stdin remainder:** bytes the stdin pump read beyond what the guest took when it dropped the stream
  are kept in `WasiContext` (capped by `maxStdinRemainder`; the pump never reads further ahead than
  that) and delivered first by the next `read-via-stream`. Stdin may be read by one stream at a time: a
  second `read-via-stream` while one is live returns a stream that ends at once with `err(io)`.
- `ErrorMapping.cpp`: `CliErrorRows` — `NetErrorCode::{SystemError, BadHandle, ResourceExhausted}` →
  `io`; `SystemError` with EPIPE / `ERROR_BROKEN_PIPE` / `ERROR_NO_DATA` → `pipe` (`PipeRows`, per OS).

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Cli.argumentsAndEnvironmentFromGrants") // grants {args ["c.wasm","a","b"], env [X=1]} → exact; no grant → arguments [basename] and [] (default deny)
TEST_CASE("Cli.initialCwd")                        // none by default; "/work" when granted
TEST_CASE("Exit.withCodeRecorded")                 // exit-with-code(42) → call fails HostFailure, context exitRequest 42, store LockedDown
TEST_CASE("Exit.fromNestedTask")                   // guest subtask calls exit while the root awaits → exitRequest set, every callAsync completes
TEST_CASE("Exit.resultMapping")                    // exit(ok) → 0, exit(err) → 1
TEST_CASE("Stdio.stdoutWritesInOrder")             // three guest writes → in-memory stdout "abc"; future ok after close
TEST_CASE("Stdio.writeThroughBeforeClose")         // guest writes "READY" and keeps the stream open → stdout holds "READY" before the guest reads stdin (cli-stdout-flush)
TEST_CASE("Stdio.stdinEndResolves")                // stdin "xyz" then end → guest reads "xyz", future ok
TEST_CASE("Stdio.stdinRemainderKept")              // stdin "abcdef"; guest reads 2 bytes, drops the stream; second stream reads "cdef"
TEST_CASE("Stdio.brokenPipeIsPipe")                // output stream fails SystemError(EPIPE) → future err(pipe)
TEST_CASE("Stdio.secondStdinStreamEnds")           // two concurrent read-via-stream → second ends at once with err(io)
TEST_CASE("Terminals.presenceRows")                // Present/Absent per stream → some/none
TEST_CASE("CliErrorRows.complete")                 // every NetErrorCode maps to exactly one row
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine; qemu (native Windows
  CI decides console and pipe rows). Mutation: drop `requestExit` before failing → `withCodeRecorded`
  fails; discard the remainder → `stdinRemainderKept` fails.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:cli environment, exit, stdio and terminals`.

---

### Task 14: `wasi:filesystem` — preopens, descriptor I/O and metadata

**Files:** Create `src/isoline/wasi/filesystem/{HostDescriptor.hpp, HostDescriptor.cpp, HostPreopens.hpp, HostPreopens.cpp, ErrorMapping.hpp, ErrorMapping.cpp, Descriptor_test.cpp}`; modify `WasiHost.cpp`.

**Interfaces:**
- Produces: `class HostDescriptor final : public generated::filesystem::types::IDescriptor` holding one
  `std::shared_ptr<core::fs::IDescriptor>` (D7); `HostPreopens` (`get-directories` →
  `list<tuple<descriptor, string>>`, one adopted `HostDescriptor` per opened grant sharing the
  context's descriptor, guest path as given). Functions in this task (rows of the P13 map):
  `read-via-stream` (a source over `IDescriptor::read(maxBytes, offset)` at advancing offsets, clamped
  to `maxReadChunk`, holding its own share), `write-via-stream`, `append-via-stream` (sinks holding
  their own share), `advise`, `sync-data`, `sync`, `get-flags`, `get-type` (`Unknown` →
  `other(none)`), `set-size`, `set-times`, `stat`, `metadata-hash`. The three `*-via-stream` functions
  are sync WIT functions that start their pump with P12's `spawn`; the other nine are `async func`s
  and coroutines (`get-flags` completes without suspending).
- `ErrorMapping.cpp`: `FsErrorRows` — the 36 one-to-one rows of the P13 map and `WouldBlock` →
  `other(some("would-block"))`.

- [ ] **Step 1: Failing tests** (in-memory file system; the native one in Task 16)
```cpp
TEST_CASE("Descriptor.readViaStreamFromOffset")   // file "0123456789", offset 3 → guest reads "3456789", future ok
TEST_CASE("Descriptor.neverReadIsBounded")        // 10 GiB sparse file, guest never reads → host holds at most one chunk (counting allocator); drop → file closed
TEST_CASE("Pump.descriptorDroppedWhileReading")   // [ASan] guest drops the descriptor handle while its read stream is live → the stream keeps delivering to the end, then the file closes (fake fs counts closes); no use-after-free
TEST_CASE("Descriptor.writeThenAppend")           // write-via-stream "ab" at 0, append-via-stream "cd" → stat size 4, content "abcd"
TEST_CASE("Descriptor.readOnlyRefusesWrite")      // ReadOnly preopen, file opened read-only, write-via-stream → future err(not-permitted) (P13 D10)
TEST_CASE("Descriptor.statAndTimes")              // set-times(no-change, timestamp t) → stat mtime t, atime unchanged
TEST_CASE("Descriptor.flagsAndType")              // directory preopen → get-type directory, get-flags read|mutate-directory
TEST_CASE("Pump.exitMidCopy")                     // guest calls exit while a read pump is parked → store tears down, pump stopped, descriptor closed
TEST_CASE("Preopens.guestNames")                  // grants "/a"::"data", "/b"::"." → [(desc, "data"), (desc, ".")]
TEST_CASE("FsErrorRows.complete")                 // every FsErrorCode once; every generated ErrorCode reachable from some row except none
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine; qemu. Mutation:
  capture a raw `IDescriptor*` in the pump → `descriptorDroppedWhileReading` fails under ASan.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:filesystem descriptors, streams and metadata`.

---

### Task 15: `wasi:filesystem` — paths and directories — GCC + coverage gate

**Files:** Create `src/isoline/wasi/filesystem/{HostPaths.cpp, HostDirectories.hpp, HostDirectories.cpp, Paths_test.cpp}`; modify `HostDescriptor.*`.

**Interfaces:**
- Produces the remaining 13 `descriptor.*` rows: `open-at` (child `HostDescriptor`, rights via
  core-cpp), `create-directory-at`, `stat-at`, `set-times-at`, `link-at`, `readlink-at` (a target for
  which `fs::isRootedLinkTarget(target, services.pathPolicy)` holds → `not-permitted`, P13 Task 18b),
  `remove-directory-at`, `rename-at`, `symlink-at`, `unlink-file-at`, `metadata-hash-at`,
  `is-same-object` (an `FsError` → `false`), and `read-directory` (a P12-`spawn`ed pump over a
  `shared_ptr<IDirectoryStream>` writing `directory-entry` elements, at most
  `maxDirectoryEntriesPerRead` per write). A second descriptor (`link-at`, `rename-at`) resolves to the
  other `HostDescriptor`'s shared core-cpp descriptor; one of another store is `UnknownHandle` (trap).
- `path-flags.symlink-follow` → `SymlinkPolicy::Follow`; `open-flags`/`descriptor-flags` map by rows;
  the WIT enum and flag positions are asserted against the generated types.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Paths.openCreateReadBack")             // open-at(create|truncate, read|write) "f" → write "x" → open-at "f" read → "x"
TEST_CASE("Paths.renameAndLinkAcrossDescriptors") // rename-at(a, otherDir, b) → b exists; link-at with Follow → err(invalid) (P13 D4)
TEST_CASE("Paths.symlinkAbsoluteRefused")         // symlink-at("/etc/passwd", "l") → err(not-permitted)
TEST_CASE("Paths.readlinkRootedIsNotPermitted")   // fixture links l→/etc, under the Windows policy l→C:x and l→\x → not-permitted; l→a/b → "a/b"
TEST_CASE("Paths.isSameObject")                   // two opens of one file → true; different files → false; error → false
TEST_CASE("Directories.readsEveryEntryOnce")      // 1'000 entries → 1'000 unique names (no "." or ".."), future ok
TEST_CASE("Directories.clampsToLimit")            // 100'000 entries, guest posts 2^28 − 1 → each write ≤ maxDirectoryEntriesPerRead; peak host memory ratio-bounded
TEST_CASE("Directories.descriptorDroppedWhileListing") // [ASan] drop the descriptor under a live read-directory stream → listing completes
TEST_CASE("Directories.guestDropsStream")         // drop after 10 entries → directory stream's last share released, future resolved
TEST_CASE("Paths.foreignStoreDescriptorTraps")    // handle rep of store A used in store B → UnknownHandle, no host call
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`; coverage;
  wine; qemu. Mutation: return the link target unchecked → `readlinkRootedIsNotPermitted` fails.
- [ ] **Step 5: Commit** `feat(wasi): implement wasi:filesystem path operations and directory streams`.

---

### Task 16: The permission model on every OS, and the key-directory guard

**Files:** Create `src/isoline/wasi/policy/{KeyDirectoryGuard.hpp, KeyDirectoryGuard.cpp, KeyDirectoryGuard_test.cpp}`, `src/isoline/wasi/filesystem/{Escape_test.cpp, SwapStress_test.cpp, posix/SwapRows.cpp, windows/SwapRows.cpp}`, `tests/wasi/escape-fixtures.md`; modify `docs/wasi.md`.

**Interfaces:**
```cpp
namespace isoline::wasi::policy {
/// Refuses a preopen that is, contains or lies beneath the key directory, by IDescriptorFileSystem::relation on the opened handles; any error refuses (D9).
class KeyDirectoryGuard final : public IPreopenGuard { public:
    KeyDirectoryGuard(core::fs::IDescriptorFileSystem& fileSystem, core::fs::IDescriptor const& keyDirectory);
    [[nodiscard]] core::async::Task<std::expected<void, GrantRefusal>> check(core::fs::IDescriptor const& opened) const override; };
}
```
`relation(opened, key)`: `Same` → `IsKeyDirectory`, `FirstContainsSecond` → `ContainsKeyDirectory`,
`SecondContainsFirst` → `InsideKeyDirectory`, `Unrelated` → allowed, any `FsError` →
`IdentityUnavailable` (a row table, `RelationRefusalRows`). P14 adds no path logic; a failure here is a
core-cpp defect — stop and report; it is fixed by a core-cpp release, never a vendored edit. The escape
and stress tests run the **native** file system on a `ThreadPoolExecutor` under a temporary root with
`granted/` and `outside/secret`, through `HostDescriptor`, on Linux (`openat2` and `BeneathStrategy::Walk`),
macOS, FreeBSD and Windows (native CI decides; wine runs them but does not). Swaps per OS are rows
(`SwapRows`: `renameat2(RENAME_EXCHANGE)` on Linux, `renamex_np(RENAME_SWAP)` on macOS, two renames on
FreeBSD and Windows). Junction and mount-point rows need no privilege, so they always run on Windows
CI; symlink rows needing `SeCreateSymbolicLinkPrivilege` `SKIP` with that reason only where the runner
lacks it (CI runs with developer mode).

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("Escape.dotDotRows")         // "..", "../outside/secret", "a/../../outside", "./../x", "a/b/../../.." → not-permitted or no-entry, never a descriptor
TEST_CASE("Escape.absolutePaths")      // "/etc", "C:\\Windows", "\\\\?\\C:\\" → not-permitted (per-OS PathPolicy row)
TEST_CASE("Escape.symlinkRows")        // l→/outside/secret, l→../outside/secret, chain l1→l2→outside, loop l→l, dangling → not-permitted | loop | no-entry; Follow or not
TEST_CASE("Escape.junctionAndMountPointRows") // [windows] junction and mount point to outside → not-permitted (no privilege needed)
TEST_CASE("Escape.hardLinkOutOfGrant") // link-at to a path outside → not-permitted
TEST_CASE("Escape.readOnlyGrantNoMutation") // create, unlink, rename, symlink, set-size → not-permitted / bad-descriptor
TEST_CASE("SwapStress.renameRace")     // [threading] until a 5 s deadline: thread A swaps granted/d with a symlink to outside (SwapRows); guest-side opens of d/secret → never "SECRET"; reports the open count
TEST_CASE("KeyDirectoryGuard.rows")    // grant = key dir → IsKeyDirectory; its parent → ContainsKeyDirectory; key dir/sub → InsideKeyDirectory; sibling → ok
TEST_CASE("KeyDirectoryGuard.symlinkedKeyPathComponent") // config → dotfiles/config (symlink), key at config/isoline; grant dotfiles → ContainsKeyDirectory (review C1 bypass)
TEST_CASE("KeyDirectoryGuard.symlinkedGrant")  // grant is a symlink to the key dir's parent → ContainsKeyDirectory
TEST_CASE("KeyDirectoryGuard.swapBetweenCheckAndOpen") // [threading] grant path swapped with the key dir's parent right after WasiContext::create's check → the guest's preopen is the checked object (isSameObject), never the key's parent
TEST_CASE("KeyDirectoryGuard.failsClosed")     // in-memory IdentityModel::Unavailable → IdentityUnavailable; CrossDevice (another fs instance) → IdentityUnavailable
TEST_CASE("KeyDirectoryGuard.readOnlyGrantGuarded") // ReadOnly grant of the key's parent → ContainsKeyDirectory
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.**
- [ ] **Step 4: Run** → PASS; `clang-tsan`; wine; qemu. Mutation: give the guest a descriptor reopened
  by host path → `swapBetweenCheckAndOpen` fails; map an `FsError` to allowed → `failsClosed` fails.
- [ ] **Step 5: Commit** `feat(wasi): refuse grants covering the key directory and pin the permission invariants`.

---

### Task 17: `isoline run` for components

**Files:** Create `src/isoline/cli/{ComponentRun.hpp, ComponentRun.cpp, ComponentRun_test.cpp, GrantOptions.hpp, GrantOptions.cpp, GrantOptions_test.cpp, posix/SignalRows.cpp, windows/SignalRows.cpp}`; modify `src/isoline/cli/{RunVerb.cpp, Verbs.hpp, Verbs.cpp, Verbs_test.cpp, ToolCache.hpp (keyDirectory() accessor), main.cpp, CMakeLists.txt}` (P8 Tasks 13, 15), P8's `Run.trapExitsThree` (→ `Run.trapExits134`), `docs/cli.md`.

**Interfaces:**
```cpp
namespace isoline::tool {
enum class ProcessExitCode : uint8_t {};                       // any value; named constants come from ExitCodes rows
// ExitCode rows (P8 D15) change: Trapped = 134 (was 3); VerbRow::run returns core::async::Task<ProcessExitCode>.
struct GrantOptionRow { std::string_view flag; std::string_view valueName; std::string_view help; };
inline constexpr auto GrantOptionRows = std::to_array<GrantOptionRow>({
    { "--dir", "HOST[::GUEST]", "grant HOST read-write as GUEST (default: the same path)" },
    { "--read-only-dir", "HOST[::GUEST]", "grant HOST read-only" },
    { "--env", "NAME[=VALUE]", "pass NAME (with VALUE, or the host's value)" },
    { "--cwd", "GUEST", "the guest's initial working directory" },
    { "--wasi-call-log", "PATH", "append every WASI (function, direction) the guest reaches (diagnostics, conformance)" } });
struct RunOptionRow { std::string_view flag; std::string_view help; };   // --prepare-only: load and cache the core modules, exit 0 without instantiating
[[nodiscard]] std::expected<wasi::Grants, std::string> grantsFrom(VerbArguments const& arguments, core::Environment const& environment, std::string_view componentPath);
struct GuestExitRow { std::string_view outcome; uint8_t code; };   // exit(ok)→0, exit(err)→1, run ok→0, run err→1, trap→134, host failure→125
[[nodiscard]] core::async::Task<ProcessExitCode> runComponent(VerbContext& context, VerbArguments const& arguments, std::span<std::byte const> bytes);
}
```
Flow: `SignalRows` at startup (POSIX: SIGPIPE ignored; Windows: none) → P11 layer check → component
branch: refuse `--invoke` (126) → `api::Component` load with P8's tool cache behind P11's
`ICoreModuleLoader` (cache failure → one warning, uncached) → `--prepare-only` exits 0 here → open
the key directory (created owner-only if absent, under `--no-cache` too; failure → 125) →
`makeNativeWasiServices` → `WasiContext::create(…, KeyDirectoryGuard{fileSystem, keyDirectory})`
(refusal → 125 naming the grant, the key directory and the refusal; other failure → 125) →
`LoopInterruptWake::create(loop)` (keep the listener) → `createConcurrent(engine, allocator, config,
{executor, wake, nullptr}, std::move(context))` → `Linker` + `WasiHost::define` → instantiate
(unsatisfied import → 126 naming it; for sockets/http "not implemented in this build") →
`cli::run::Exports::bind(instance, recorder)` (missing → 126 "not a wasi:cli/command component") →
`run()` → `quiescent()` → `GuestExitRows`. The CLI owns the `EventLoop`, a `ThreadPoolExecutor`
(blocking) and one native file system used for both the tool cache and the preopens.

- [ ] **Step 1: Failing tests** (prebuilt fixtures from the pinned testsuite where present, else P11 `.wat`)
```cpp
TEST_CASE("RunComponent.helloWorld")            // a command printing "hi" → stdout "hi", exit 0
TEST_CASE("RunComponent.exitStatusPassThrough") // exit-with-code 0, 1, 42, 125, 126, 127 → the same; no "isoline:" line on stderr
TEST_CASE("RunComponent.trapIs134")             // guest unreachable → 134 on every OS, stderr names the trap
TEST_CASE("RunComponent.hostFailureIs125")      // a failing test host function (no exit request) → 125, "isoline: host failure: …"
TEST_CASE("RunComponent.runErrIs1")             // run returns err → 1
TEST_CASE("RunComponent.argumentZeroIsBasename")// run dir/cli-env.wasm a b 42 → guest sees ["cli-env.wasm","a","b","42"]
TEST_CASE("RunComponent.defaultGrantsDenyAll")  // guest lists preopens and env → both empty
TEST_CASE("RunComponent.keyDirectoryGrantRefused") // --dir <key dir parent> and --read-only-dir <key dir> → 125 naming both paths; also with a symlinked key-path component
TEST_CASE("RunComponent.keyCreatedBeforeGrants")// fresh home, --no-cache, --dir <configHome> → key directory exists owner-only and the grant is refused
TEST_CASE("RunComponent.brokenPipe")            // [posix] spawned `isoline run writer.wasm | head -c1` → isoline not killed by SIGPIPE (exit as the guest decides on err(pipe))
TEST_CASE("RunComponent.notACommand")           // component without wasi:cli/run → 126 "not a wasi:cli/command component"
TEST_CASE("RunComponent.unsatisfiedImportNamed")// imports wasi:sockets/types@0.3.2 → 126 "… wasi:sockets/types@0.3.2 …"
TEST_CASE("RunComponent.prepareOnlyCaches")     // --prepare-only → exit 0, no guest code run, second run has one cache hit per core module
TEST_CASE("RunComponent.stdoutWrittenBeforeExit") // write 1 MiB then exit-with-code 3 → all bytes on stdout, exit 3
TEST_CASE("GrantOptions.parse")                 // "--dir /a::/b", "--read-only-dir C:\\x::/x", "--env X=1", "--env HOME" → Grants; "--dir ::/x" → error message
TEST_CASE("Verbs.exitCodeRowsAreComplete")      // updated: values {0, 125, 126, 127, 134}; P8's Run.trapExits134
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine; qemu; native Windows
  CI decides `trapIs134` and the console rows. Mutation: skip the guard for `--read-only-dir` →
  `keyDirectoryGrantRefused` fails; drop the SIGPIPE row → `brokenPipe` fails.
- [ ] **Step 5: Commit** `feat(tool): run wasi:cli/command components with explicit grants`.

---

### Task 18: The wasi-testsuite runner — cli, clocks, random, filesystem green — GCC + coverage gate

**Files:** Create `tests/wasi/{isoline_adapter.py, run-wasi-testsuite.py, SuiteGroups.py, CMakeLists.txt (wasi-suite tests), README.md}`; modify `docs/conformance.md`.

**Interfaces:**
- `SuiteGroups.py`: one row per wasm32-wasip3 guest — `(name, group, world, needsServe)`; groups
  `cli`, `clocks`, `random`, `filesystem` (P14a), `sockets`, `http` (P14b). Staging copies each group's
  guests and their JSON (where present) into `out/<preset>/wasi-suite/<group>/`; a guest not in the
  table, or a row without a guest, fails staging.
- `isoline_adapter.py`: `get_name` → `isoline`, `get_version`, `get_wasi_versions` →
  `["wasm32-wasip3"]`, `get_wasi_worlds` → `["wasi:cli/command"]` in P14a, `compute_argv` →
  `isoline run [--env K=V]… [--dir <root>::/] [--wasi-call-log $ISOLINE_WASI_CALL_LOG] <test.wasm> [--] <args…>`;
  it never raises (unknown fields become flags or are ignored by row; staging, not the adapter, decides
  what runs).
- `run-wasi-testsuite.py --isoline <tool> --groups cli,clocks,random,filesystem --report <json>`:
  stages, warms the tool cache (`isoline run --prepare-only` per guest, untimed), runs the pinned
  runner from the fetched venv on each staged directory with the per-test timeout 30 s ×
  `ISOLINE_WASI_SUITE_TIMEOUT_SCALE` (D12), and fails on any skipped or failed test. CTest
  `wasi-suite-<group>` (label `wasi-suite`, `FIXTURES_REQUIRED wasi-testsuite`) and
  `wasi-suite-skips-are-zero`; presets set the scale (ASan 4, cross presets 10).

- [ ] **Step 1: Failing tests:** the CTest entries above, red on Linux; `SuiteGroups.complete`
  (python: every staged guest listed once).
- [ ] **Step 2: Run** `ctest --preset clang-asan -L wasi-suite` → FAIL (adapter missing).
- [ ] **Step 3: Implement**, then fix every red test at its cause in the WASI host (each fix in the
  task that owns the code, with a unit test reproducing it first; listed in the commit body).
- [ ] **Step 4: Run** → PASS on Linux; `gcc-debug`; coverage; `clangcl-cross-debug` under wine (report
  differences; not decisive); `clang-aarch64-cross` under qemu. CI runs macOS, Windows and FreeBSD
  natively and decides.
- [ ] **Step 5: Commit** `test(wasi): run the pinned wasi-testsuite for cli, clocks, random and filesystem`.

---

### Task 19: The mechanical 100 % check

**Files:** Create `tests/wasi/{Substitutes.hpp, Coverage_test.cpp, worlds/make-dummy-worlds.sh, worlds/*.dummy.wasm}`, `scripts/wasi-coverage.py`, `.github/workflows/` job step `wasi-coverage` (each OS uploads its call log and its Catch2 JUnit report); modify `docs/conformance.md`, `docs/wasi.md`.

**Interfaces:**
```cpp
namespace isoline::wasi::conformance {
enum class Services : uint8_t { InMemory, Native };
struct SubstituteRow { std::string_view function; component::api::typed::BindingDirection direction; std::string_view testName; Services services; std::string_view reason; };
inline constexpr auto Substitutes = std::to_array<SubstituteRow>({ /* e.g. "wasi:cli/terminal-stdin#get-terminal-stdin", Import, "Terminals.presenceRows", Native, "the suite runs without a terminal" */ });
struct ServiceRequirementRow { std::string_view interfacePrefix; Services required; };   // wasi:filesystem/, wasi:cli/std, wasi:cli/terminal- → Native (P14b: wasi:sockets/, wasi:http/)
enum class ScopeRow : uint8_t { InScope, ExcludedUnstable, NotYetImplemented /* P14a only: sockets, http */ };
}
```
- `Coverage_test.cpp`: `Coverage.witEqualsBound` (in-scope `functionsOf(isoline:host/wasi)` by (path,
  direction) == `boundFunctions()` restricted to implemented packages, every difference named);
  `Coverage.linkerSatisfiesEveryImport` (each dummy world component → `Linker::resolve` `Satisfied` for
  every implemented interface); `Coverage.excludedAreUnstable`; `Coverage.substitutesNameRealTests`
  (each `testName` in the binaries' `--list-tests`); `Coverage.nativeWhereRequired` (every substitute
  matching a `ServiceRequirementRow` is `Native`).
- `wasi-coverage.py --wit wit/wasi/0.3.2 --logs <os>=<log>… --junit <os>=<xml>… --substitutes tests/wasi/Substitutes.hpp --scope p14a|all`
  writes the table (obligation × Linux/macOS/Windows/FreeBSD: `suite`, `substitute <test>`, `—`) to
  `docs/wasi-coverage.md` (49 rows in P14a, 128 in all) and fails on a `—` in any in-scope row, on a
  substitute whose test did not **pass** in that OS's JUnit report (skipped counts as missing), on a
  stale substitute (reached by the suite on every OS), or on a path not in the WIT.
- Dummy worlds (wasm-tools 1.263.0, settled): `component embed --dummy` is `--dummy-names standard32`,
  which is sync-only (no `task.return`, no stream intrinsics) — enough for `Linker::resolve`, because
  types come from the WIT; the async round-trip dummies use `--dummy-names legacy --async-callback`.

- [ ] **Step 1: Failing tests:** the five `Coverage.*` cases and `wasi-coverage` over a Linux log and report.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement**; add substitute rows only with a reason the suite
  cannot reach the function (no terminal on CI, `advise` has no observable effect, …).
- [ ] **Step 4: Run** → PASS. Mutation: delete one substitute row → the script fails naming that
  obligation; mark its test skipped in the JUnit input → the script fails.
- [ ] **Step 5: Commit** `test(wasi): check WASI 0.3 coverage mechanically against the WIT`.

---

### Task 20: Hostile inputs and fuzzing

**Files:** Create `tests/fuzz/{WitReaderFuzzer.cpp, WitGeneratorFuzzer.cpp}`, `tests/fuzz/seeds/isoline_wit_reader_fuzzer/` (seeded from the vendored WIT and the wit-parser corpus; findings in `tests/fuzz/regressions/<target>/`), `tests/memory/WasiMemory_test.cpp`; modify `tests/fuzz/CMakeLists.txt`.

**Interfaces:** `LLVMFuzzerTestOneInput` for `wit::parseDocument`+`resolve` (one file as one package)
and for `generate` (every resolved world of the input). Memory tests drive the host through
`WasiFixture` with a budget-refusing allocator.

- [ ] **Step 1: Failing tests**
```cpp
TEST_CASE("WitMemory.linearInSource")            // 1 MiB vs 2 MiB of generated records → peak ratio ≤ 2.2
TEST_CASE("WitMemory.manyPackagesRefused")       // 1'025 package sources → TooManyPackages before parsing the 1'025th
TEST_CASE("WasiMemory.argumentsLieAboutLength")  // guest passes a list<u8> length 2^31 at an out-of-range pointer → trap, no host allocation over budget
TEST_CASE("WasiMemory.manyDescriptors")          // guest opens until refused → handles cap trap or err, host memory ≤ budget
TEST_CASE("WasiMemory.dropUnderManyStreams")     // [ASan] 1'000 descriptors each with a live read stream, all handles dropped first → every stream completes, LSan clean
TEST_CASE("Generator.generatedCodeAlwaysCompiles") // 200 fuzz-corpus WIT files that resolve → generated headers compile (batch TU) under -Werror
```
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** fixes at their cause. Run each fuzzer 30 minutes
  locally (`-rss_limit_mb=4096`), commit new corpus entries.
- [ ] **Step 4: Run** → PASS. Mutation: drop `maxPackages` → `manyPackagesRefused` fails.
- [ ] **Step 5: Commit** `test(wit): fuzz the WIT reader and generator; bound WASI host memory`.

---

### Task 21: Documentation, final verification, PR — GCC + coverage gate

**Files:** Modify `docs/wasi.md` (packages implemented; `@unstable` exclusion with feature names;
grants, the permission model and the key-directory guard; shared ownership below handles; error
mappings by table), `docs/embedding.md` (`WasiHost`, `WasiServices`, `makeNativeWasiServices`,
`WasiContext` as P12 embedder state, `IPreopenGuard`, `isoline_wit_generate`), `docs/cli.md` (`run` for
components, grant flags, `--prepare-only`, exit statuses incl. 125–127 pass-through, 134 on every OS
vs wasmtime's 3 on Windows, 125 for host failures, the forgeable `isoline:` prefix, SIGPIPE),
`docs/conformance.md` (WASI 0.3.2 pin, testsuite pins, P14a scope), `README.md`.

- [ ] **Step 1:** Full gate: `clang-asan` + `clang-tsan` (`[threading]`), `gcc-debug`, `gcc-release`,
  coverage (`scripts/coverage-check.py`), clang-tidy, clang-format, `clangcl-cross-debug` (wine),
  `clang-aarch64-cross` (qemu, both CPUs), `ctest -L wasi-suite`, `ctest -L lint`.
- [ ] **Step 2:** `/simplify`, then `/code-review` on the branch (worktree, not the main checkout); fix
  every finding.
- [ ] **Step 3:** Rebase onto `origin/master`, push, open the PR (`docs/wasi-coverage.md` attached as the
  P14a table), drive CI green on all tier-1/tier-2 jobs; native macOS, Windows (cl.exe included) and
  FreeBSD results decide what wine and qemu could not.
- [ ] **Step 4: Commit** `docs(wasi): document the WIT generator, the WASI host and run for components`.

## Plan review resolution

Review `2026-11-26-isoline-p14-review.md` (2 Critical, 6 Important, 19 Minor): 27 fixed, 0 declined.

- **C1** Fixed (controller ruling 1): P13 Task 18b adds `relation` and `isRootedLinkTarget`; the guard checks the opened preopen through `IPreopenGuard` against `ToolCache`'s key-directory handle, fails closed, guards `--read-only-dir`, key opened first (D9, Tasks 11, 15–17).
- **C2** Fixed: host objects are handles over `shared_ptr` core-cpp objects, pumps keep a share (D7, Tasks 6, 11, 14, 15; `Pump.descriptorDroppedWhileReading`); sockets and HTTP in P14b.
- **I1** Fixed (ruling 3): W1 dropped for P12's `spawn`/`maxBackgroundHostTasks`; W3 moved into P12's `createConcurrent`; W2 here with `release`; P12's `ConcurrencyServices`/`LoopInterruptWake` shape (D6, Tasks 6, 17).
- **I2** Fixed: `HandleCodec<T>` at any depth (Task 8), per-world `ResourceTypes` (D4), the union world (Task 9), C-library/Windows-SDK macro rows and `interfaceAt` (D5, Task 7), `/bigobj`, native cl.exe (Task 10), `eol=lf` + `DisableFormat` (D3).
- **I3** Fixed: contextual `Version` token (Task 2); world `use`/types/named items and `WorldKey` (Tasks 3–4); interface renames refused, plain-name rename tested; gate inheritance, unenforced compatibility, included gated-out import; exact versions (D1, D2, Task 4).
- **I4** P14b (D2, D5, Tasks 1–2, 5–13).
- **I5** Fixed: per-OS JUnit pass and native services for substitutes; recorder in export binders; (path, direction), 128 rows; staged groups and a non-raising adapter; timeout scale and cache warm-up; pinned Python packages (D11, D12, Tasks 1, 8–9, 18–19); `serve`'s log, `--env` and cli imports in P14b.
- **I6** P14b (D9, Tasks 3, 15–16).
- **M1** Fixed: 13 remaining rows (Task 15); 126 imports-only vs 127 imports and exports (Task 4); P14b's 31 and 8.
- **M2** Fixed (ruling 5): 134 kept, 125 for a host failure, Windows vs wasmtime documented, forgeable prefix (D10, Task 17); P8's plan amended.
- **M3** Fixed: SIGPIPE ignored by row; real-pipe test (D10, Task 17).
- **M4** Fixed: write-through, `Stdio.writeThroughBeforeClose` (D10, Tasks 11, 13).
- **M5** Fixed: argument 0 is the basename (Tasks 13, 17).
- **M6** Fixed: stdin remainder in `WasiContext` (Task 13); `serve`'s stdin EOF in P14b.
- **M7** P14b (Task 15).
- **M8** P14b (Tasks 11, 13–16).
- **M9** P14b (Tasks 7–9).
- **M10** Fixed: junction and mount-point rows, `SwapRows` per OS, stress until its deadline (Task 16).
- **M11** P14b (Task 4).
- **M12** Fixed: dummy-name flags, temporary `deps/` tree, CM drift rows, `.wit.json` comparison (Tasks 5, 19).
- **M13** Fixed: pre-flight also refuses sockets/http/timezone imports in P14a's groups; "the pinned suite" = wasm32-wasip3 (Task 1).
- **M14** Fixed: fetched by commit, archives hashed (Task 1).
- **M15** Fixed: `loadPackageDirectories` moved to `isoline_wit_loader`; `isoline_wit` links `isoline_text` only (Task 4).
- **M16** Fixed (ruling 4): `isoline-wit-generator`, `isoline_wit_generate()`.
- **M17** Fixed: Task 8 split into Tasks 8–9; C1 primitives in P13 (no P14a release); P14b's splits there.
- **M18** Fixed: `call`/`context` reserved, no internal linkage (`WasiBindings.noInternalLinkage`), `makeNativeWasiServices` (D4, D5, D8, Tasks 7, 10, 11).
- **M19** Fixed: emission iterative (Global Constraints, Task 7 `deepTypeIterative`).

> **2026-11-27 (from P19, owner ruling):** P19 Task 14 (generated bindings against their WIT descriptors, verified by reflection) now belongs to P14. Fold it into P14a's binding-generator task: the tables stay the source, and reflection verifies them behind isoline::meta on GCC 16, with the fallback elsewhere.

> **Input from P13 (2026-11-28):** the WASI 0.3 map written in P13 Task 0 sits in `~/projects/core-cpp-p13/.superpowers/sdd/2026-11-26-isoline-p13-core-cpp-prerequisites/` (see task-0-report.md). Turn it into P14a's own design doc, with the plan references removed, when P14a starts.
