# Isoline — a C++23 WebAssembly runtime for the contour-terminal organisation — design

Date: 2026-11-25 · Status: for owner approval (rev. 3, after two full reviews) · Repository:
<https://github.com/contour-terminal/isoline> (namespace `isoline::`)

"PRIOR" below is `docs/superpowers/specs/2026-11-24-out-of-process-extension-host-design.md`; Contour
file references are to branch `feature/out-of-process-extension-host` (draft PR #2431).

## 1. Intent and the why

Contour runs extensions as WebAssembly behind the engine-neutral seam `src/vtextension/wasm/WasmRuntime.hpp`,
with two backends today:

- **WAMR** — small, but Contour builds it interpreter-only, and it is too slow.
- **Wasmtime** — excellent, but a Rust toolchain and a very large dependency to pull casually into a
  terminal emulator's build.

The goal is a WebAssembly runtime of our own, **written in C++23 (or newer) only — no Rust in its source
or build** — hosted as its own project in the `contour-terminal` organisation, general-purpose, modern,
and engineered to Contour's quality bar. Contour is the first consumer.

**Success = Contour drops WAMR and Wasmtime entirely** (`wasm/wamr/`, `wasm/wasmtime/` and their build
options deleted), running every extension on Isoline alone.

## 2. Milestones (the finish lines)

- **M-Contour** — what Contour needs to switch: the core features that are `On` in Contour's
  `EngineFeatures.hpp`; both bounds-check modes; x86-64 + arm64 code generation on every tier-1 and
  tier-2 OS; the reference **and** the fast interpreter; the AOT cache and its engine-free cache library
  (§14); Contour's contract + hosted-engine + sandbox suites green on all three engines; and, for the
  M-Contour feature subset, the §11 gates: spec suite green on all three engines, differential fuzzing
  (≥ 100 CPU-hours per engine pair, no open finding), sanitizer presets, cache-tamper tests; and the
  Contour gate (§10). Deleting WAMR additionally requires the fast interpreter green under Contour's
  suites on one architecture without a code generator (s390x under emulation). Contour's guests
  are `wasm32-wasip1` core modules with a hand-written Canonical ABI (PRIOR), so M-Contour needs none of
  the component model, WASI 0.3, the text format or the CLI.
- **Isoline 1.0** — the whole feature scope (§5) plus the conformance suites (§11). This is "first
  release" wherever this document says so.

M-Contour comes first; everything else follows. Success (§1) = M-Contour reached **and** Contour has
deleted both old backends.

## 3. Goals

1. General-purpose runtime for the *modern* WebAssembly ecosystem: Wasm 2.0 + 3.0 **minus GC and JS
   string builtins**, the component model, **100 % WASI 0.3 conformance**.
2. Performance: at least Wasmtime's best, ideally significantly better. The only *blocking* bar is the
   Contour gate (§10); the general benchmark is tracked and published, not a release gate.
3. Quality: 100 % coverage (as defined in §11), mutation testing where it pays, ASan/UBSan/TSan,
   differential fuzzing.
4. Ahead-of-time compilation with cachable compiled objects, as part of the runtime project.
5. A command-line tool: text → binary, binary → AOT object, run, disassemble.
6. Satisfies Contour's backend contract in full and runs inside Contour's extension-host processes.

## 4. Non-goals, anti-goals

**Non-goals (1.0; may come later):**
- ~~**Garbage collection** (Wasm 3.0).~~ **Lifted 2026-11-29 (owner): in scope as roadmap phase P20, before 1.0.** Was: Kotlin/Wasm, Dart, OCaml, J2Wasm output will not run; C, C++, Rust,
  Zig, TinyGo will. Typed function references (GC's foundation) is in, so GC stays addable.
- **Anything JavaScript-host specific**: JS string builtins, JS Promise Integration, ESM integration,
  CSP, BigInt↔i64 integration.
- ~~**Threads** (phase 4)~~ **Lifted 2026-11-29 (owner): in scope as roadmap phase P21, before 1.0.** Was: deferred; memory and code generation are designed so they can be added.
- **Guest-visible stack switching** (phase 3) — the machinery is built (component-model async needs it);
  exposed to guests once the proposal reaches phase 4.
- A JIT that tiers up running code. (A C API was a non-goal here; the owner moved it into scope on 2026-11-26 as roadmap phase P17.)

> **2026-11-29 (owner):** "we do not care about supporting legacy draft nor interim releases - but instead as many of the latest ones as possible." The latest finished standards are in scope; superseded and interim ones stay anti-goals.

**Anti-goals (a failure even if it works):**
- **Supporting superseded standards**: no WASI preview 1, no WASI 0.2, no legacy (pre-`exnref`)
  exception handling, no superseded proposal drafts.
- **Rust (or any non-C++ toolchain) in Isoline's source or build.**
- Trading safety for speed: a tampered cache entry that executes, a trap that escapes as a crash, an
  interrupt that can be outrun, a guest that exhausts host memory.
- **Isoline linked into Contour's GUI or daemon process.** It runs only in extension-host processes
  (PRIOR's anti-goal: no executable mappings or signal handlers in the GUI/daemon).

## 5. Feature scope (1.0), pinned

Moving targets are pinned per release in a table in the repository (`docs/conformance.md`): for each
feature, the proposal/spec revision and the test-suite commit. Rules:

| Area | In |
|---|---|
| Wasm 1.0 | MVP, mutable-global import/export |
| Wasm 2.0 | sign-extension, non-trapping float→int, multi-value, reference types, bulk memory, 128-bit SIMD |
| Wasm 3.0 | tail calls, extended const, typed function references, multiple memories, relaxed SIMD, exception handling (`exnref`), memory64, branch hinting, **custom annotations** (text format) |
| Phase 4 extras | wide arithmetic, compact import section |
| Phase 3 extra | custom page sizes |
| Component model | binary component format, canonical ABI, resources and handles, multi-module components and linking, **async** (streams, futures, async lift/lower, error-context), plus whatever WASI 0.3 requires. The component model is still a **phase-1** proposal in the CG; Isoline tracks the revision WASI 0.3 is defined against, not the CG phase |
| WASI | **0.3 only, 100 % conformant**: every 0.3 package and world — `wasi:cli` (incl. the command world), `wasi:clocks`, `wasi:random`, `wasi:filesystem`, `wasi:sockets`, `wasi:http` (client and server). Target: the latest 0.3.x at release, accepting semver-compatible 0.3.0+ imports. `@unstable` items do not count toward "100 %". Proven per OS as defined in §15a |
| Embedding | first-class hosting of plain core modules with embedder-defined imports (Contour's preview-1 shim stays in Contour as ordinary host imports) |
| Text format | `.wat` reader and writer for **core modules and components** (incl. annotations); also reads the spec suites' `.wast` scripts, core and component. A WIT reader (shared with the binding generator, §9) |

## 6. Constraints

- **Language and rules:** C++23 or newer; CMake; Apache-2.0; the contour-terminal C++ guidelines
  (`std::expected`, enum class over bool, DI for all I/O/time/randomness, configuration at construction,
  data-driven design, zero warnings with `-Werror`, clang-tidy).
- **Compilers:** builds warning-free with current GCC, Clang, Apple Clang and MSVC (Contour vendors it,
  so all four compile it). Clang-only facilities (`[[clang::musttail]]`, source-based coverage) have a
  portable fallback or run in Clang-only CI jobs.
- **Modularity and size:** the runtime core (decoder, validator, interpreters, compiler, runtime) builds
  and links without the component layer, WASI, text format, CLI or OpenSSL; each is a separate target.
  Contour's extension host links only what it uses. The size of that linked core is tracked in CI and
  published next to Wasmtime's (no hard budget; §1's complaint is the motivation).
- **Foundation: core-cpp.** Isoline builds from source with no network. It uses the **consumer's**
  core-cpp when one is provided and its own vendored copy only when built standalone — never two copies
  of `namespace core` in one binary (ODR). core-cpp is pre-1.0 (0.21.0), so in practice compatibility is
  one tag: **core-cpp, Isoline and Contour release in lockstep** — Isoline pins a core-cpp tag, and Contour
  upgrades both together; Contour's build feeds its own vendored core-cpp to Isoline.
- **How Contour takes Isoline (my call):** as a vendored verbatim copy of a tagged release, checked
  against a `MANIFEST` exactly like `vendor/core-cpp`; a distribution may substitute a system package.
- **Prerequisite work in core-cpp:** core-cpp today has sockets, optional OpenSSL-backed TLS and a
  `Content-Length`-only HTTP/1.1 server (`core/net/HttpServer.hpp`). Before the `wasi:http` milestone,
  core-cpp gains an HTTP/1.1 client and server with streamed bodies, chunked transfer-encoding, keep-alive
  and trailers (HTTP/2 later); released and re-vendored. OpenSSL is a dependency of the TLS/HTTP part only.
  Also before the WASI milestones: a **descriptor-relative, non-blocking file-system interface**
  (`core/platform/FileSystem.hpp` is path-based, synchronous iostream today) and an **injectable name
  resolver that owns no threads** (`ThreadedAddressResolver` owns a pool; blocking OS calls go through
  the injected executor instead). TLS: core-cpp's OpenSSL is system-provided and off by default; the
  WASI conformance build turns it on, uses each OS's trust store, and "100 %" is claimed for that
  configuration.
  Every addition to core-cpp follows its **coroutine-first** I/O style (`core::async::Task`, awaitable
  sockets/streams), not callbacks or blocking calls (owner).
- **Platforms (tiers, my call):**
  - Tier 1 (CI-gated, code generator): Linux x86-64 + arm64, macOS arm64, Windows x86-64.
  - Tier 2 (built and tested in CI, not release-blocking): Windows arm64, macOS x86-64, FreeBSD x86-64 + arm64.
  - Every other **64-bit** architecture (e.g. ppc64le, riscv64, s390x): **the fast interpreter** (§9), so
    extensions keep working everywhere Contour builds. 32-bit hosts are not supported. Big-endian hosts
    are supported (Wasm memory stays little-endian; the interpreter byte-swaps); CI runs the fast
    interpreter's suites on s390x under emulation (tier 2).
  - Engine choice (compiler / fast interpreter) is a construction-time option on every platform, never
    automatic, so an embedder can pick the interpreter where executable memory is denied (SELinux
    `execmem`). The fast interpreter's suites also run on tier-1 CI.
- **Test tooling:** no Rust in Isoline's source or build. Prebuilt Rust-made tools and artifacts are
  allowed as test inputs, oracles and baselines (`wasm-tools`, `wasm-component-ld`, the component-model
  `.wast` suites, precompiled benchmark guests, a Wasmtime binary). They are **pinned by version +
  SHA-256 and fetched only by test targets**; a default build and an offline `ctest` need none of them.
- **Per-feature switches at construction time**, so Contour keeps its narrow `EngineFeatures.hpp` table
  and every engine refuses exactly the same modules.

## 7. Contour's contract — what Isoline must honour

Hard requirements, from `WasmRuntime.hpp`, `testing/BackendContract.hpp` and the hosted-engine seam:

- **Interrupt:** `interrupt()` is callable from any thread, **wait-free and lock-free** (the watchdog
  holds the lanes' mutex, PRIOR §5.5), level-triggered and never cleared by the engine; every later call
  fails as `Interrupted` without entering the guest. *New in Isoline, not in today's contract:* the
  interrupt handle belongs to the store and exists before instantiation, so start functions and
  instantiation are interruptible too (Contour refuses start sections today, `CompiledExtension.cpp`).
  **Interrupt latency** (Contour kills the helper after `interruptGrace` = 50 ms, `BackendConfig.hpp:29`):
  generated code and both interpreters poll at every loop back-edge and function entry, and bulk
  memory/table operations poll at least every 64 KiB of work — published limits, asserted by poll-counting
  tests. Release perf job: p99 interrupt-to-return ≤ 10 ms on the reference machine.
- **Errors are distinguishable:** `Trap`, `Interrupted`, `HostFailure`; refused `memory.grow` is
  *reported* to the embedder, which decides whether to declare `MemoryGrowthReporting::Reported`
  (optional capability, `WasmRuntime.hpp:64-77`); a limit
  refusal at instantiation is distinguishable from other failures; a host import can end a call as a
  trap (`proc_exit`).
- **Re-entrancy and threads:** host functions may re-enter the same instance, and a nested failure stays
  nested; an instance stays callable after a trap; one module is instantiated concurrently on several
  threads, and an instance may move between (prepared) threads. Host callbacks are `noexcept`.
- **Loading:** load succeeds with unsatisfied imports, described truthfully; host imports may take i32
  and i64 parameters.
- **Limits:** every guest-growable host resource has a construction-time cap — linear memory, stack,
  table elements (as today) **and** number of memories, `exnref` objects (arena/refcount, no GC), core
  instances per component, handle tables, tasks, waitables, streams, fiber stacks. Exceeding a cap is a
  refusal or a trap, never host OOM. **Compilation** has construction-time caps too: compile memory
  budget (Contour's helper runs under a 1 GiB data limit), per-function size, and artifact size (Contour
  caps it at 4× the module, PRIOR §5.4); exceeding one refuses the load.
- **Hosted engine (`host/IHostedEngine.hpp`, `host/MemoryProvision.hpp`):** Isoline runs an instance on
  **embedder-provided linear memory** whose growth the embedder (Contour's parent) decides, declares the
  guard size its code relies on, and refuses to instantiate on a mapping with less.
- **Sandbox:** everything privileged happens in an explicit per-thread prepare step before lock-down.
  Afterwards Isoline stays inside the existing `GuestCode::Compiled` system-call set
  (`host/linux/SystemCallRows.*`): W^X (no `PROT_EXEC` `mmap`, no W+X `mprotect`), **no thread creation**
  (so compilation in a locked-down helper is single-threaded), no file or socket calls. The fast
  interpreter runs under `GuestCode::Interpreted`, whose rows were measured for WAMR
  (`SystemCallRows.cpp`) and are re-measured for Isoline.
- **Signal handlers:** none in an embedding that forbids them (Contour's in-process contract
  composition, `installsNoSignalHandlers`; Contour's sanitizer and coverage helpers select explicit
  checks, `wasmtime/HelperEngine.cpp:15-19`). Hence Isoline has **two bounds-check modes**: explicit
  checks (signal-free, always available) and guard pages with a fault handler (opt-in).
- **Bounds-check layout:** checks are driven by (*reservation*, *guard*) given at construction; an index
  check is elided only where reservation + guard covers the whole index range; otherwise the guard only
  folds static offsets. With Contour's present layout (reservation = the 32 MiB memory cap + 32 MiB
  guard, `wasmtime/WasmtimeEngine.*`) guard-page mode means **explicit index check + folded offset +
  fault handler** — the same as the Wasmtime baseline. A ≥ 4 GiB reservation is a per-OS Contour
  decision and is impossible on FreeBSD (2×data + 256 MiB address-space limit, `HostBootstrap.hpp`).
  Memory64 and custom page sizes always use explicit checks. The Contour gate measures guard-page mode.
- **Instrumentation:** Isoline's own *coverage* job runs guard-page mode (source-based coverage installs
  no handler); only its *sanitizer* jobs cannot. The guard-page fuzz lane runs libFuzzer without
  sanitizers and with `-handle_segv=0 -handle_bus=0`, or by corpus replay.
- **Process model:** Contour is moving every platform to one extension-host process per extension (owner
  decision, 2026-11-25; the separate WAMR→Wasmtime migration session). Removing
  `CONTOUR_EXTENSION_HOST=in-process` and giving every shipped OS/arch its extension host is a
  **precondition of Success owned by that work, not by Isoline.**

## 8. Approaches considered

**Compilation strategy** (owner picked **A**):
- **A. Reference interpreter + optimizing AOT compiler** (+ fast interpreter as the fallback on
  architectures without a code generator, added by the owner) — *chosen*. Own IR, optimization passes, real
  register allocation, x86-64 and arm64; compiled objects cached. The reference interpreter is the executable
  specification and differential-fuzzing oracle. First run of a new module pays a full compile.
- B. Interpreter + single-pass baseline compiler — rejected: leaves code well behind an optimizing
  compiler, repeating the reason WAMR was dropped.
- C. Baseline + optimizing tiers with tier-up — rejected: most work; AOT caching removes most of its
  benefit.

**Generality** — owner picked general-purpose over "Contour's feature set only".
**WASI level** — owner picked 0.3 only over 0.2 + 0.3; accepted cost: components built by 0.2
toolchains do not run until their toolchains target 0.3.

## 9. Architecture (decided at this level; detail is the builder's)

- **Decoder + validator** — one pass, streaming-capable, feature-gated.
- **Text format** — `.wat` reader/writer.
- **Reference interpreter** — clarity and spec fidelity over speed; the oracle for differential
  fuzzing, never a production path.
- **Fast interpreter** — the production engine on architectures without a code generator (owner
  decision). Portable C++ only: validated Wasm is translated to a compact internal register-based form,
  dispatched by a tail-call/threaded loop (`[[clang::musttail]]` where available, a portable loop
  elsewhere). Honours the full contract (interrupt latency, limits, explicit bounds checks). Bar (my
  call): at least as fast as WAMR's fast interpreter on the general benchmark. It is a third
  differential-fuzzing participant.
- **Optimizing compiler** — Wasm → own SSA IR → optimization passes → register allocation → machine code
  for x86-64 and arm64; data-driven instruction selection where practical; bounds-check elimination is a
  first-class goal. **Code generation is deterministic** (same input + key → same bytes).
- **Runtime core** — instances, memories, tables, globals, traps, interrupts, limits, host-call
  trampolines, both bounds-check modes, internal stack switching (fibers) for component-model async.
- **Component layer** — component binary, canonical ABI, resources, async.
- **WASI 0.3 host** — all I/O, time, randomness, filesystem and network only through injected interfaces.
  Host bindings are produced from the WIT definitions **by Isoline's own C++ generator** (no Rust in the
  build); the generated code is checked in or generated at build time — builder's call.
- **Concurrency model of the embedding API:** async components are driven by an **embedder-supplied
  `core::net::EventLoop`**; async entry points return `core::async::Task`; synchronous entry points
  block. Isoline creates **no threads implicitly** — any parallelism (e.g. parallel compilation outside
  a sandbox) uses an injected executor.
- **Embedding API** — C++23, `std::expected`-based, no exceptions for recoverable failures.
- **C++ coroutines wherever they improve the flow (owner):** the WASI 0.3 host (every host function that
  waits — file, socket, HTTP, clock — is a coroutine awaiting core-cpp I/O), driving component-model
  async (guest futures/streams/waitables map onto `core::async::Task`/awaitables), cache storage I/O, and
  the CLI. Not in the interpreters' dispatch loops or in generated code, where a coroutine frame per call
  would cost speed. Guest-side stack switching (fibers for stackful async lift) is a separate mechanism;
  the host side of it is still expressed as coroutines.
- **Robustness:** decoder, validator, compiler and text reader use no unbounded recursion on input and
  publish their implementation limits.

## 10. Performance

- **General benchmark (tracked, published, not gating):** a fixed set (builder chooses; a
  Sightglass-like set of real programs plus micro-kernels) against Wasmtime, each in its fastest mode.
  Sightglass programs are wasip1; they are **rebuilt as core modules against a test-only host-import
  shim** in the benchmark harness (not WASI preview 1 support in Isoline). The fast interpreter is
  compared with WAMR's fast interpreter on the core-module subset.
- **Spectre posture:** Isoline's default matches Wasmtime's default heap/table mitigations, so
  comparisons are at equal safety; any difference is stated next to the numbers. The bar is the
  sandbox's: no access, retired or mispredicted, reaches outside the memory's reservation and its
  guard.
  - **Guard-page mode clamps the index, not the whole address** (owner decision, 2026-12-02;
    replaces "equal to Wasmtime's whole-address clamp"). `IndexOnly` compares the index alone,
    `cmovae` selects 0 for a copy of it, and the access reads `[base + index + offset]`: a
    mispredicted access reads `base + offset`, which the guard holds (`offset + size ≤ guard`,
    `StrategyRule::BeyondTheGuard`), exactly as explicit mode's `MemoryClamp::Index` keeps a
    mispredicted access within the declared minimum. Wasmtime selects 0 for the whole address, so a
    mispredicted access reads near address 0; both stay inside memory the guest may already read or
    that holds no data (guard pages are never backed), so the safety is equal for the threat model,
    and the difference is stated next to the numbers. The "0, never a guest-chosen low address"
    argument for the whole-address clamp does not arise: the base is still added. Why: the
    whole-address clamp costs a `lea` per checked access and a dominated access its own compare and
    select (about 2.5 % of the guard-capped instruction count, measured), where the index clamp lets a
    dominated access of any offset reuse the dominating clamped index at no cost (`clampAddress`).
- **Contour gate (blocking: Wasmtime is not deleted until it passes):**
  - Measurement: `Process.measureRender` and `measureBundledRender`, section "memory shared", **both
    workloads (steady and uncached)**, release build, same machine, guard-page mode, Linux x86-64 and
    arm64 plus macOS arm64 and Windows x86-64 (each through the extension process that platform ships,
    sandboxed or not), at least 10 alternating runs, against the Wasmtime version pinned at switch-over.
  - Noise floor: an A/A run (Wasmtime vs. Wasmtime) on the same machine must show a spread below the
    tolerance, or the measurement is repeated on a quieter machine.
  - Render: Isoline's median-of-medians and median-of-p90 render **time** ≤ Wasmtime's × 1.02.
  - Warm start: a new measurement (added by the Isoline plan) — `load()` on a cache hit until the first
    returned call, 30 samples; Isoline's median ≤ Wasmtime's × 1.02. Baseline is Wasmtime with PRIOR
    §5.8's compile cache, **which must land in Contour first.**
  - PRIOR's orchestrator workload (`update(procs)`): same median/p90 criterion, once it exists as a
    measurement.
  - First-time compile: on the reference machine (the owner's Linux x86-64 desktop), release build, for the
    largest bundled guest and a 16 MiB module from a pinned `wasm-tools smith` seed: within Contour's 10 s
    load timeout. Optimization passes are bounded in complexity (no super-linear pass without a size
    cutoff) together with §7's per-function cap. Sanitizer builds are exempt. On overrun the load fails
    with a timeout (no silent fallback).
- Performance regressions are tracked by **instruction counts** (Callgrind / `bench-headless`-style
  counters, which cover generated code too) on a dedicated self-hosted runner or locally before merge —
  hosted CI runners usually lack counters (`AGENT.md`).

## 11. Quality

- Official WebAssembly spec suite, component-model tests and WASI 0.3 test suite, gated per feature
  and per OS.
- **Differential fuzzing:** compiler and fast interpreter vs. reference interpreter. Lane 1 uses a
  construction-time **deterministic mode** in all engines (canonical NaNs; relaxed SIMD makes the same
  choices as the Wasmtime oracle's deterministic setting — Contour's `RelaxedSimdDeterministic` row; a
  deterministic step/stack limit). Lane 2 runs **production mode**, comparing modulo NaN payload and
  against each relaxed operation's allowed result set, so production lowerings are checked too. Inputs: libFuzzer plus an
  offline corpus from prebuilt `wasm-tools smith`. Second oracles: `wasm-tools validate` for validation,
  a prebuilt Wasmtime for execution. Decoder, validator, text reader and compiler are also fuzzed for
  crashes, time and memory.
- **Coverage:** source-based line + branch coverage (clang `-fprofile-instr-generate`), merged across
  architecture jobs; target 100 %, exclusions listed and justified. Plus: **every instruction-selection
  and encoding table row is exercised** by a test (line coverage cannot see table rows), and encodings
  are checked against an independent oracle: a pinned prebuilt disassembler (LLVM's `llvm-mc
  --disassemble`) as a test input.
- **Mutation testing:** Mull, on decoder, validator, interpreter and canonical ABI first; the code
  generator where survivors are meaningful. Pin a Mull version that supports the LLVM in use.
- **Sanitizers:** ASan, UBSan, TSan presets; generated code is not instrumented by them, and fibers carry
  the sanitizer stack-switch annotations.
- Zero warnings; clang-tidy.

## 12. Platform risks (named, to be handled in the plan)

- **Control-flow hardening:** Contour ships with `/guard:cf`, `/CETCOMPAT`, `-fcf-protection`
  (`cmake/ProductionBuild.cmake`). Generated code, trap unwinding, `exnref` unwinding and fiber switches
  must be shadow-stack (CET) and BTI/PAC correct; on Windows, generated code registers unwind info and
  CFG targets, and guard-page mode uses a vectored exception handler. If a helper must opt out, it is
  stated and justified.
- **macOS:** works under hardened runtime with `com.apple.security.cs.allow-jit` only — `MAP_JIT` plus
  per-thread write protection — so PRIOR's `allow-unsigned-executable-memory` entitlement can be
  narrowed. Compiled code is never a file-backed executable mapping there (copied into JIT pages).
- **Windows:** ACG stays off for the helper (PRIOR §5.6); generated code registers CFG call targets and
  unwind info; no reliance on file-backed executable mappings.
- **Determinism vs. relaxed SIMD and NaNs:** handled by deterministic mode (§11).

## 13. Command-line tool

```
isoline compile      app.wat      -o app.wasm      # text (core module or component) → binary
isoline disassemble  app.wasm     -o app.wat       # binary → text format
isoline aot          app.wasm     -o app.isoline   # binary → cachable AOT object (`.isoline`)
isoline run          app.wasm     [args…]          # a WASI 0.3 command component, or a core module's export
isoline run          app.isoline  [args…]          # same, from a precompiled object (verified, §14)
isoline serve        app.wasm     --listen <addr>  # host a wasi:http server-world component
```

- AOT objects use the `.isoline` extension (not `.iso`).
- **Default grants of `run`:** arguments, stdin/stdout/stderr, clocks and randomness; **no** filesystem,
  environment variables or network. Directories, environment and network are opt-in flags.
- **WASI permission invariants:** a guest granted directory D reaches nothing outside D. Resolution is
  component-wise relative to a held directory handle and never follows a symlink by path
  (`openat2(RESOLVE_BENEATH)` or the OS equivalent). Tests per OS cover `..`, symlinks, and a
  rename/swap stress run. Network policy is an allow-list of address/port for connect,
  bind, listen and name lookup; `wasi:http` obeys the same policy.
- `run app.wasm` uses the per-user cache implicitly (compile once, reuse), `--no-cache` turns it off;
  `run` refuses directory grants that cover the key directory.
- The CLI is a thin client of the public embedding API; built on `core::cli`.

## 14. AOT cache — threat model and rules

**Adversaries:** (a) anyone who can write cache storage but cannot read the embedder's key; (b) a
compromised compiling process.

**Rules:**
0. **Engine-free cache library.** Isoline ships `isoline::cache` — key derivation, MAC seal/verify,
   storage — with no code generator, executable mapping or signal handler. It is the **only** Isoline
   target Contour's GUI/daemon may link; §4's anti-goal and Contour's containment lint refer to the
   engine. The embedder passes the target CPU-feature set to the compiler; the compiler never chooses it.
1. Untrusted bytes are compiled only in a process that has run no guest code and been given no other
   module. In Contour: an extension's own helper may compile only while fresh (before any guest code
   ran); otherwise — e.g. updated bytes under an identity whose helper already runs — Contour spawns a
   dedicated compile helper. Artifact return, MAC and store complete before any guest code runs.
2. The **embedder** computes the cache key from bytes it holds; nothing the compiler reports enters it.
3. Entries are authenticated with a **MAC whose key the embedder injects**. An unkeyed hash is not an
   integrity mechanism. Key custody: Contour's main process holds a per-user key in its private
   configuration directory (readable only by the user); the CLI uses a per-user key likewise, created
   on first use.
4. Key fields: module hash, **build identity** (not just the version, so dev builds of a changing
   compiler never share entries), target arch + OS ABI + CPU features, and a hash of the **complete
   compile configuration** — feature set, bounds-check mode and memory layout (reservation, guard),
   deterministic/production mode, Spectre settings, baked-in limits. A test flips each configuration
   field and expects a different key.
5. The loader re-checks the recorded CPU and memory assumptions against the running system.
6. A standalone `.isoline` file embeds the hash of its source module and is MAC-verified against the
   local user's key; an `.isoline` produced elsewhere is refused (recompile from `.wasm`).
7. In Contour, **this replaces PRIOR §5.8's trust model** (which accepted tampered entries as contained):
   Contour's main process owns cache, key and verification; extension-host processes receive verified,
   read-only compiled code and never write the cache or hold the key.
8. Tested invariant: no process that runs guest code can change what a later load executes. Rules 7-8
   bind embedders that separate key holder from guest runner (Contour). The CLI, which is one process,
   guarantees only authentication against other writers of the cache.
9. Storage goes through an injected interface (directory, in-memory for tests, Contour's own).
10. Format and MAC algorithm are the builder's call within these rules.

## 15. Contour-side work and its owners

Isoline's plan owns everything in the `contour-terminal/isoline` repository **and** these Contour items
(each lands on Contour's tree, in Contour's PR flow):

| Item | Owner |
|---|---|
| `IHostedEngine` adapter `src/vtextension/wasm/isoline/` + switch mapping for all `EngineFeatures` rows | Isoline plan |
| Cache owner in the main process: key custody, MAC verify via `isoline::cache`, store | Isoline plan |
| Compile-helper spawn + artifact PDUs (rule 1 above) | Isoline plan |
| Warm-start measurement (§10) | Isoline plan |
| Seccomp rows for Isoline (`Compiled` + `Interpreted`) | Isoline plan |
| Containment lint update (engine vs. cache library) | Isoline plan |
| PRIOR §5.8 compile cache for Wasmtime (gate baseline) | Contour extension-host work |
| One extension process per extension on every platform; removing `in-process` | WAMR→Wasmtime migration session |
| Deleting `wamr/` and `wasmtime/` and their build options | Isoline plan, last step |

## 15a. Decisions log

- Architectures without a code generator run the **fast interpreter** (owner).
- `isoline compile` takes text for **core modules and components** (owner); the component-model
  `.wast` suites are read natively, `wasm-tools` remains a test-only oracle and fuzz-corpus source.
- **Feature cut for "typed function references in, GC out":** the accepted language is exactly what the
  pinned `wasm-tools validate` accepts with `gc` off and §5's features on; `docs/conformance.md` lists
  the spec-suite files and assertions excluded as GC.
- **100 % WASI 0.3:** every function of every interface in the pinned 0.3.x WIT is implemented (checked
  mechanically against the WIT) and the pinned WASI test suite passes without skips; interfaces the suite
  does not reach are listed with substitute tests.
- `wasi:http` server worlds are hosted by `isoline serve` (and the embedding API).

## 16. Left to the builder

- Repository layout and module boundaries.
- IR design, register allocator, optimization pass order.
- Cache file format and MAC algorithm (within §14).
- Exact CLI verbs and flags.
- Whether generated WASI bindings are checked in or generated at build time.
- Milestone order within 1.0, after M-Contour.
