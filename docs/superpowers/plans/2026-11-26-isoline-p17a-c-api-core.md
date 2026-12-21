# Isoline P17a: the C API for core modules (`wasm.h` + `isoline.h`) — Implementation Plan

> **2026-11-27 naming ruling:** interpreter/ → reference/, fastinterpreter/ → interpreter/, ExecutionEngine::Fast → Interpreter (P4 Task 15b).

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give Isoline a stable C ABI: the standard WebAssembly C API (`wasm.h`, wasm-c-api revision
`9d6b937`, the one Wasmtime v48 LTS through v51 vendor) and an `isoline.h` for what `wasm.h` lacks
(engine choice, limits and deterministic budgets, the interrupt, thread preparation, the AOT cache).
It ships as a separate `isoline_c` library over the C++ API, with conformance tests written in C, the
upstream wasm-c-api examples run as tests, a Python ctypes smoke binding, and ABI checks.

**Split.** Roadmap row P17 does not fit one right-sized plan, so it is two plans: **P17a** (this one,
24 tasks: the core-module C API) and **P17b** (`…/plans/2026-11-26-isoline-p17b-c-api-components-wasi.md`,
14 tasks: components, async and WASI 0.3). P17a itself is **two units**, reviewed and merged apart:
- **Unit A (Tasks 1–4): embedding-API additions** to `isoline::api` that `wasm.h` needs (instance-free
  memories, globals, tables, host-made externs, positional instantiation, calls with no instance, a
  `Store` constructor taking limit overrides, and foreign handles as error values everywhere). They are
  C++ API design, not C glue, so they are reviewed as embedding-API changes and merged as their own PR.
- **Unit B (Tasks 5–24): the C layer** over them.

**Architecture:** A new directory `src/isoline/c/` holds the C headers (`isoline/c/*.h`, pure C) and
their C++ implementation (namespace `isoline::c`). The implementation defines the opaque structs that
`wasm.h` declares (`struct wasm_store_t { … }`) as thin owners of `isoline::api` objects. Two library
targets are built from these sources: `isoline_c_shared` and `isoline_c_static`. The shared library
exports only `wasm_*` and `isoline_*` symbols. Every `isoline_` function is declared `ISOLINE_NOEXCEPT`;
every `wasm_` body is one `noexcept` `detail::boundary(…)` call; every fallible function reports an
error value. Engines are built through the library-level engine-choice builder the CLI also uses
(P8 follow-up F1, below), so the C API and `isoline run` agree on every identity.

**Tech Stack:** C11/C17 (headers, tests), C++23 (implementation), CMake ≥ 3.25 + Ninja, Catch2 v3,
libFuzzer, core-cpp (vendored, as P8 pins it), Python 3 (lints, the ctypes binding), LLVM `opt`
(precondition reach), libabigail `abidw`/`abidiff` (script only until 1.0), `llvm-readobj` (PE exports).
Test data only: the pinned wasm-c-api examples, and the Wasmtime v48.0.0 prebuilt `c-api` archive
(pinned by SHA-256), used to cross-check five example goldens.

**Spec:** `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md`
(§4 note on the C API, §7 limits and the interrupt, §9 concurrency model, §14 AOT cache)
**Roadmap:** `…/plans/2026-11-25-isoline-roadmap.md` row P17 (binding)
**Wraps:** P3 (`~/projects/isoline-p03`: `src/isoline/api/`, `docs/embedding.md`); P4 (`ExecutionEngine::Interpreter`);
P5/P6 (`Compiled` on x86-64 and arm64); P7 (`ThreadPreparation`); P8 (`Engine::precompile`,
`loadPrecompiled`, `cache::Cache`, `MacKey`, `DirectoryCacheStorage`, `loadOrCreateKey`) and P8-F1.
**Checklist:** `…/plans/isoline-brief-checklist.md` (every item applies to every task)

> **2026-11-27 (from P3's final review, M1):** Unit A must make use-after-store-delete an error for `api::Instance`, `Function` and `Memory`: a `std::shared_ptr<void>` alive-token owned by the immovable `Store`, `std::weak_ptr` in each handle, checked before every dereference. P3 ships it as documented UB.

## Global Constraints

- Repository `contour-terminal/isoline`. Unit A: worktree `~/projects/isoline-p17a-api`, branch
  `feature/embedding-api-for-c`. Unit B: worktree `~/projects/isoline-p17a`, branch `feature/c-api`,
  cut after Unit A merges. Both are cut from `origin/master` **after P4, P6, P8 and P8-F1 merge**
  (P4 gives the FAST rows, P6 the qemu compiled rows). Rebase, never merge master in.
- **C names:** `isoline_` prefix, spelled out (`isoline_interrupt_handle_t`, never `isoline_intr_t`);
  `wasm_` names exactly as `wasm.h` dictates. Types end `_t`, constants are `ISOLINE_UPPER_CASE`.
  Callback context parameters are `void* context`, except in `wasm.h`'s own typedefs (`env`).
  **Parameter names are camelBack** (`headerVersion`, `outEngine`, `outOptions`; amended 2026-11-27,
  Unit B Task 5): the C++ definition must repeat each declaration's parameter names
  (`readability-inconsistent-declaration-parameter-name`), and there `readability-identifier-naming`
  requires camelBack. Spellings such as `out_options` below read as their camelBack form.
  **Documented exception (M11):** `isoline_` names that extend a `wasm.h` family keep its spelling
  (`func`, `val`, `valtype`, `memorytype`, `externtype`), so `isoline_func_call` sits beside
  `wasm_func_call`. The exception covers only spellings `wasm.h` already uses; `docs/c-api.md` lists them.
- **No C++ in C headers.** Every `src/isoline/c/*.h` compiles alone as C11 and C17 with zero warnings
  under `-Wall -Wextra -Wpedantic -Wstrict-prototypes -Wmissing-prototypes -Wconversion
  -Wsign-conversion -Wshadow -Wcast-qual -Wundef -Werror` (GCC, Clang), `/W4 /WX` (clang-cl, and real
  MSVC 14.51 under wine where the two differ, D9), and as C++23. No C `enum` type appears in a struct
  field or a signature: enumerations are `typedef uint8_t`/`uint32_t` with `enum …_enum` constants, as
  `wasm.h` does. No `#pragma pack`, no bit-field, no implicit padding (layout rows assert it).
- **No C++ exceptions or types across the boundary (C2).** `isoline_` declarations carry
  `ISOLINE_NOEXCEPT` (`noexcept` under `__cplusplus`, empty in C), so their definitions are `noexcept`.
  `wasm_*` definitions stay without `noexcept` (the vendored `wasm.h` declares them without it, and a
  mismatching definition does not compile); each `wasm_` body is exactly one `detail::boundary(…)`
  call, and `boundary` is `noexcept`. `std::bad_alloc` is caught there and reported with the immortal
  `HOST_MEMORY_EXHAUSTED` error (D5). The `c-noexcept` lint checks both shapes.
- **Error values, not aborts.** Every fallible `isoline_` function returns `own isoline_error_t*` (NULL on
  success) and writes results through `out` parameters. A `wasm_` function that cannot report returns
  NULL, `false` or a trap, as `wasm.h` defines. No `Require` is reachable from C input (Task 17, derived
  mechanically). **Documented exception (M13):** running out of host memory midway through a store
  mutation (P3's documented policy; `Instance::call` is `noexcept`) terminates the process.
- **Exports:** `ISOLINE_API` (`__declspec(dllexport)` building, `dllimport` consuming, nothing with
  `ISOLINE_C_STATIC`; `__attribute__((visibility("default")))` on ELF/Mach-O). `WASM_API_EXTERN` is
  defined to the same before the vendored header is included in the build. An ELF version script and a
  macOS exported-symbols list hide every other symbol **of the shared library**; the static archive
  carries every internal C++ symbol (M3, D8). `ISOLINE_CALL` (`__cdecl` on `_WIN32`, empty elsewhere)
  annotates every `isoline_` function, every `isoline_` callback typedef, and every plain
  `void (*finalizer)(void*)` parameter. `/Gv` (vectorcall default) consumers are unsupported (M1).
- **64-bit only:** `isoline/c/abi.h` asserts `sizeof(void*) == 8` and `sizeof(bool) == 1`
  (`_Static_assert` in C, `static_assert` under `__cplusplus`).
- **Configuration at construction; data-driven (I1).** Engine, store and cache options are **opaque
  objects with keyed setters** (`isoline_engine_options_set_limit(options, ISOLINE_LIMIT_…, value)`),
  driven by row tables: `CLimitRows` over `runtime::LimitTable`, `CFeatureRows` over `FeatureRows`,
  `CCpuFeatureRows`. A new limit or feature is a row, never an ABI change. Size-first structs remain
  only for flat **output** structs; the caller sets `struct_size = sizeof(T)`, and the library refuses
  a size below the first field set or above 4 KiB (M6). Every enumeration mapping, error code, trap
  mapping, precondition, re-entrancy rule and example is a table row; adding one is a row.
- **Bounded input:** every length crossing the boundary is a `size_t` checked before it allocates
  (overflowing `n * sizeof(T)` → refusal). Names are byte spans, never NUL-scanned. Error messages are
  capped at 4 KiB. The C-layer limit `ISOLINE_LIMIT_FOREIGN_OBJECTS` (default 1'000'000) bounds
  externref objects. Paths made from C bytes are UTF-8 (`std::filesystem::path(std::u8string)`, M9).
- **Isoline creates no threads** (spec §9), uses no `thread_local`, installs no signal handler (P17a
  offers explicit bounds checks only, so no fault handler exists).
- **clang-tidy on C headers (I4, controller ruling; the owner may overrule).** In the one root
  `.clang-tidy` (no module-local overrides): `readability-identifier-naming`'s `FunctionIgnoredRegexp`,
  `TypedefIgnoredRegexp`, `StructIgnoredRegexp`, `MemberIgnoredRegexp`, `PublicMemberIgnoredRegexp` and
  `ParameterIgnoredRegexp` become `'(wasm|isoline)_.*'` (C-ABI names mandated by `wasm.h` and the C ABI;
  configuration, not NOLINT). clang-tidy anchors an IgnoredRegexp at both ends, so the pattern is the
  whole name (`'^(wasm|isoline)_'` matches nothing), and a struct's public member is checked under
  `PublicMember`, not `Member` (amended 2026-11-27, Unit B Task 5; the `clang-tidy-c-names` lint pins
  both). `ExcludeHeaderFilterRegex` gains `src[/\\]isoline[/\\]c[/\\][^/\\]+\.h$`. `tests/c/*.c` are **excluded**
  from clang-tidy: the one config is C++-oriented (naming, `modernize-*`), a C check subset would need a
  second config, which the one-config rule forbids, and the C tests already build under the strict
  warning set above plus ASan/UBSan.
- Build (one heavy build at a time unless the owner lifts it, as for Isoline on 2026-11-26):
  `unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; flock -o ~/.cache/isoline-build.lock nice -n 19 ionice -c 3 cmake --build --preset clang-asan -j8`,
  then `ctest --preset clang-asan`. C tests carry the CTest label `c-api`; one is
  `ctest --preset clang-asan -R c_api.<name>`.
- **Gates (owner, lighter):** per task the `clang-asan` suite + clang-tidy + `/usr/bin/clang-format`
  (C++ and C sources; never `.qml`). Tasks marked **GCC + coverage** (every third task and the last)
  also run `gcc-debug` and `clang-coverage` (ratchet `scripts/coverage-check.py`; the baseline only
  rises). `[threading]` work also runs `clang-tsan`. Tasks marked **wine/qemu** also run
  `clangcl-cross-debug` (tests under wine) and `clang-aarch64-cross` (`QEMU_CPU=max` and `cortex-a53`).
- **Capped memory tests:** every test labelled `memory`, and every deliberate red run of one, runs under
  `ASAN_OPTIONS=hard_rss_limit_mb=4096:allocator_may_return_null=1` (the test's CTest `ENVIRONMENT`),
  or `prlimit --as=$((6*1024*1024*1024))` on non-ASan builds.
- **Test-only code stays out of the library (I7).** No `ISOLINE_TESTING` branch and no `isoline_test_*`
  export exists in `isoline_c`. Probes are reached from C++ test binaries linked against
  `isoline_c_static`; the examples' engine choice is a force-included prelude in a test-support static
  library (D11).
- Commits: Conventional Commits; the message ends with exactly
  `Signed-off-by: Christian Parpart <christian@parpart.family>` and no other trailer.
- Vendored code (`vendor/wasm-c-api/`) is byte-for-byte upstream, checked by its `MANIFEST`. The upstream
  examples compile with warnings off for that target only. Isoline's zero-warning rule covers Isoline's
  code and every header a consumer includes.

## Review Focus

1. **A C caller who misuses a handle gets an error, not an abort or UB.** The cases: store A's function
   called with store B's values, a store-bound handle used after `wasm_store_delete`, a NULL where a
   handle is due, a host type naming a concrete `(ref $t)`, and a store deleted inside its own callback.
   Each returns NULL, a trap or an `isoline_error_t` with its code. **Out of scope, and documented as
   UB:** borrowed pointers used past their window (`isoline_caller_t`, `wasm_memory_data`, result
   arrays) and a handle used after its own `_delete`. Tests: Task 17 `preconditions.everyRowRefusesWithoutAbort`,
   Task 11 `store.handleAfterDeleteRefuses`, Task 15 `reentrancy.everyRowBehaves`, Task 18's fuzzer.
2. **Hostile sizes cannot exhaust host memory.** `wasm_byte_vec_new_uninitialized(&v, SIZE_MAX)`, a 3 GiB
   module given to an engine whose module byte limit is 1 MiB, and 2 million `wasm_foreign_new` calls
   each refuse small and fast under the capped allocator. Tests: Task 8 `vectors.overflowingSizeIsEmpty`,
   Task 12 `module.tooLargeRefusedBeforeDecode`, Task 14 `foreign.capRefuses`.
3. **ABI drift between header and library.** Struct layouts, `bool` and enum sizes match on clang-cl,
   MSVC and arm64, with no implicit padding; reserved fields must be zero; an output struct with a
   smaller `struct_size` gets only its prefix written; an unknown option key is refused. Tests: Task 6
   `layout.rowsMatch` (wine, qemu), `layout.noImplicitPadding`, Task 10 `engineOptions.unknownKeyRefused`,
   Task 20 `cache.olderStatisticsStructGetsPrefix`.
4. **Host callback outcomes survive the crossing intact.** A callback's trap message, an exit code
   given as a host trap, a callback that re-enters the guest and absorbs a nested trap, a finalizer that
   runs exactly once even when the store dies first, and a store deleted inside a callback. Tests:
   Task 15 `func.hostTrapMessageReachesCaller`, `func.nestedTrapStaysNested`,
   `func.finalizerRunsOnceAtStoreDelete`, `store.deleteInsideCallbackIsDeferred`.
5. **The interrupt from another thread and from a signal handler.** `isoline_interrupt_handle_interrupt`
   from a second thread during `loop (br 0)`, and from a `SIGALRM` handler, ends the call with
   `ISOLINE_CALL_FAILURE_INTERRUPTED` within its poll granule, and the handle stays safe after the store
   is deleted. Tests: Task 19 `threads.interruptFromOtherThread`, `threads.interruptFromSignal`,
   `threads.handleOutlivesStore`.

---

## Prerequisite: P8 follow-up F1 — the library-level engine choice (C3)

P17a depends on this task; it lands on master before either unit is cut. It is recorded in P8's plan
as a dated note at the top, and executed as a P8 follow-up (worktree `~/projects/isoline-p08-f1`,
branch `refactor/engine-choice`, its own PR, gates as P8's).

**Files:** Create `src/isoline/api/EngineChoice.hpp/.cpp`, `api/EngineChoice_test.cpp`; move
`HostLayoutRowDefault.cpp`/`HostLayoutRowFreeBsd.cpp` and `IFaultHandlerProvider` from `src/isoline/cli/`
to `src/isoline/api/`; modify `cli/EngineChoice.{hpp,cpp}` (becomes option-row parsing over the new
builder), `cli/EngineChoice_test.cpp`, `docs/embedding.md`.

**Interfaces:**
```cpp
namespace isoline::api {
enum class CpuFeatureChoice : uint8_t { HostProbe, Baseline, Explicit };     // CLI native | baseline | (none)
enum class BoundsChoice : uint8_t { Explicit, GuardPages };
/// Everything an embedder chooses; defaults are the published per-architecture rows the CLI prints.
struct EngineChoiceRequest { std::optional<ExecutionEngine> engine; ExecutionMode mode; FeatureSet features;
    CpuFeatureChoice cpuFeatures; machine::CpuFeatures explicitCpuFeatures; BoundsChoice bounds;
    compiler::SpectreGuard spectre; runtime::StoreLimits storeLimits; compiler::CompileLimits compileLimits; };
/// The ambient resources the choice reads (DI): CPU and page-size probes, code memory, fault handlers.
struct EngineChoiceEnvironment { execution::ICpuFeatureProbe& cpuProbe; execution::IPageSizeProbe& pageSizeProbe;
    execution::ICodeMemory& codeMemory; IFaultHandlerProvider& faultHandlers; };
enum class EngineChoiceError : uint8_t { EngineUnavailable, UnmetFeaturePrerequisite, CpuFeaturesMissing,
    GuardPagesNeedCompiled, FaultHandlerUnavailable, Last = FaultHandlerUnavailable };
struct EngineChoice { IdentityInputs inputs; EngineConfig config; };
/// The one builder of an engine's configuration and identity (spec §14 rule 0); the CLI and isoline_c call it.
[[nodiscard]] std::expected<EngineChoice, EngineChoiceError> chooseEngine(EngineChoiceRequest const& request, EngineChoiceEnvironment& environment) noexcept;
/// Same, constrained to an object's identity (isoline run app.isoline).
[[nodiscard]] std::expected<EngineChoice, EngineChoiceError> chooseEngine(EngineIdentity const& identity, EngineChoiceRequest const& request, EngineChoiceEnvironment& environment) noexcept;
}
```
- [ ] **Step 1: Failing tests:** `EngineChoice.identityMatchesTheEngine` and
  `EngineChoice.guardPagesUseTheHostRowAndOneHandler` move from `cli` and run against `api::chooseEngine`;
  `EngineChoice.everyRefusalIsAValue` (each `EngineChoiceError`, no `Require`); `EngineChoice.defaultsAreTheCliDefaults`
  (an empty request equals `isoline run`'s defaults); the CLI's existing `Aot.*`/`Run.*` tests stay green.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** (the CLI parses rows into `EngineChoiceRequest` and maps
  `EngineChoiceError` to its messages). **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`. Mutation:
  let the CLI fill `IdentityInputs` itself → `identityMatchesTheEngine` fails.
- **Carry from P4 Task 14 (fix round 1, 2026-11-27):** P4 put two engine choices into `EngineConfig` that
  this builder must expose. `EngineChoiceRequest` gains `std::optional<interpreter::Dispatch> dispatch`
  (absent → `bestDispatch()`; only the fast engine's identity carries it) and
  `std::shared_ptr<std::pmr::memory_resource> loweringMemory` (null → global heap; the fast engine's lowered
  code keeps it alive). `EngineChoiceError` gains `DispatchUnavailable` (a dispatch outside
  `availableDispatches()`, refused as a value: `api::Engine`'s constructor `Require`s it), before `Last`.
  The engine names come from `api::engines` rows (`rowNamed()`), dispatch names from
  `interpreter::dispatchNamed()`; the CLI parses neither itself.
- [ ] **Step 5: Commit** `refactor(api): one engine-choice builder for the CLI and embedders`.

---

## Decisions

These are made here, each with its reason. Executors do not reopen them.

- **D1 `wasm.h` revision: WebAssembly/wasm-c-api `9d6b93764ac96cdd9db51081c363e09d2d488b4d`
  (2026-03-19, "Add TagType support").** Upstream `main`; Wasmtime v48.0.0 (the LTS Contour pins) and
  v51.0.0 vendor exactly it (line 2 of their `wasm.h`; byte-identical after a 6-line prefix). Measured:
  zero warnings as C11/C17 under GCC 16.2 and Clang 22.1 with the flag set above, as C++23, and under
  clang-cl and MSVC 14.51 (wine) at `/W4 /WX`. It declares 293 `WASM_API_EXTERN` functions after
  preprocessing (plus 26 `static inline` helpers, which are not exports). Isoline implements all 293;
  none aborts.
- **D2 Model mapping (the divergence table, published in `docs/c-api.md`):**

| `wasm.h` | Isoline | What the C layer does |
|---|---|---|
| `wasm_config_t`, `wasm_engine_new[_with_config]` | `api::chooseEngine` → `api::Engine` | `wasm_config_t` holds an `isoline_engine_options_t`. Options become an `EngineChoiceRequest`; every refusal is an `EngineChoiceError` value before any C++ `Require` can see it. `wasm_engine_new()` uses the request's defaults: the published engine row, host-probed CPU features (as `isoline run`), explicit bounds. |
| `wasm_store_t` (engine only) | `api::Store(engine, allocator, StoreOptions)` | A C store owns a `HeapMemoryAllocator`, its `api::Store` (constructed with the store options' limit overrides, Task 4; limits are not part of `EngineIdentity`), a store context (foreign objects, host info, trap slots, deferred deletion) and its interrupt. |
| `wasm_module_new(store, …)` | `Engine::load` | Loads with the store's engine. `wasm_module_validate` loads and discards. `share`/`obtain` copy the immutable `Module`; `obtain` into a store of another `EngineIdentity` returns NULL (`isoline_module_obtain` → `ENGINE_MISMATCH`). Host info belongs to each `wasm_module_t` object, never to the shared `Module` (M7). |
| `wasm_func_new[_with_env]` | `IHostFunction` | `CallbackHostFunction` owns `env` + finalizer; the finalizer runs once, when the store's host-function map is destroyed. |
| `wasm_func_call` (no instance) | `Store::call` (Task 3) | Instance-free; foreign handles are error values. |
| `wasm_instance_new` (positional imports) | `Store::instantiateByPosition(Module, span<Extern const>)` (Task 3; renamed 2026-11-27 so `instantiate(m, {})` stays unambiguous) | A by-name map cannot hold two imports of one name with different externs. |
| `wasm_memory_*` on a `wasm_memory_new` memory | `Store::memorySize`/`memoryRange` (Task 2) | Instance-free. |
| `wasm_trap_t` | `CallError` / `Abrupt` | One trap object for every call failure: `isoline_call_failure_t`, the `TrapCode`, the message, the refused growth and, for an uncaught exception, tag + payload. A callback's trap comes back by identity (D4). |
| `wasm_ref_t`, `wasm_foreign_t`, externref | `Ref{Extern, address}` | A per-store foreign table: address = slot; slots live until store deletion (no GC). Capped by `ISOLINE_LIMIT_FOREIGN_OBJECTS`. Finalizers run at `wasm_store_delete`, in slot order. |
| `*_get/set_host_info[_with_finalizer]` | none | A side table per store keyed by (kind, address), so copies share host info. Module host info is per `wasm_module_t`; engine host info lives with the engine. |
| `wasm_frame_t`, `wasm_trap_origin/trace` | no backtraces | `origin` returns NULL and `trace` an empty vector (documented). |
| `wasm_valkind_t` (no v128, exnref) | `ValueKind::V128`, `RefKind::Exn` | `ISOLINE_VALKIND_V128 = 0x7B` (wasm's own v128 type code, so `wasm_valkind_is_num` holds; Task 9 ruling) and `ISOLINE_VALKIND_EXNREF = 0xF1`, from a private range `0xF0`–`0xFF` documented as Isoline's (M2; upstream uses 0–3, 128, 129; Task 9 files the coordination issue upstream). A `wasm_func_call` touching v128 returns an `ARGUMENT_MISMATCH` trap, "v128 values need isoline_func_call" (Wasmtime aborts here). |
| `wasm_limits_t` (uint32 pages) | memory64, custom page sizes | Values above `UINT32_MAX` clamp to `wasm_limits_max_default`; `isoline_memorytype_*` gives 64-bit limits and the page size. |
| `wasm_memory_grow` → `bool` | `GrowthError` | `isoline_memory_grow` returns `GROWTH_REFUSED` with the `isoline_refusal_t`. |
| `WASM_EXTERN_TAG` | `api::Tag` | A tag export is a `wasm_extern_t` of kind `WASM_EXTERN_TAG`, reachable through `isoline_extern_as_tag`. |
| `wasm_module_serialize/deserialize` | P8 objects | Task 20: sealed with the engine's MAC key (D10); bytes that do not verify give NULL. |

- **D3 Handles and ownership.** Every `own` pointer is a heap object the caller deletes once, as in
  `wasm.h`. A store-bound reference (`wasm_func_t`, `wasm_memory_t`, …) holds
  `std::weak_ptr<StoreContext>` plus the address.
  - **Every entry point locks once and holds the `shared_ptr<StoreContext>` for the whole call**, so a
    store deleted inside a callback stays alive until the outermost entry returns (D7). The cost, one
    `weak_ptr::lock` (about two atomic RMW operations) per entry, is measured in Task 24.
  - `StoreContext` is created with `std::shared_ptr<StoreContext>(new …)`, never `make_shared`, so a
    weak handle never pins the context's storage after deletion.
  - Use after `wasm_store_delete` is refused: `wasm_` functions return NULL, `false` or an
    `ARGUMENT_MISMATCH` trap whose message names "store deleted"; `isoline_` functions return
    `STORE_DELETED`. Deleting a handle after its store is always fine.
  - Engines and modules are reference-counted, so a module outlives its engine.
  - **Divergence from Wasmtime (published):** in Wasmtime each `wasm.h` object holds an `Arc` of its
    store, so `wasm_store_delete` with live externs keeps the store alive and finalizers run with the
    last owner. Isoline ends the store at `wasm_store_delete`: later use is an error and finalizers run
    then. **Still UB, and documented:** borrowed pointers past their window and a handle used after its
    own `_delete`.
- **D4 Traps from callbacks.** A callback's returned `wasm_trap_t*` is parked in the store context's
  trap-slot stack, and the host function ends with `HostFailure{Embedder, code = slot token}`. When the
  entry sees that failure with a live token, it hands the caller the *same* trap object, so the message
  survives; its failure is `HOST_FAILURE`. Tokens are unique per slot and invalid once consumed, so a
  nested call that absorbs a trap cannot leak a stale one. `isoline_trap_new_host_trap(store, subject)`
  yields `Trap{HostTrap, subject}` (WASI `proc_exit`), which every engine returns unchanged.
  **Binding authors (M8, in `docs/c-api.md`):** a callback must return; it must not unwind or `longjmp`
  through Isoline (Lua's `lua_error`, a C++ throw, a Rust panic). Python ctypes turns an exception in a
  callback into a NULL return, which reads as success; wrap callbacks so they return a trap.
- **D5 Errors.** `isoline_error_t` is an immutable value object, usable on any thread.
  - `isoline_error_code(e)`: a stable `isoline_error_code_t` from `ErrorCodeRows`, append-only.
  - `isoline_error_detail(e)`: a stable `uint32_t` sub-code, the C++ enumerator's published number
    (M4), so `PrepareError`, `KeyError`, `MissReason`, `PrecompiledRefusal`, `StorageErrorCode` and
    `EngineChoiceError` stay distinguishable behind one code.
  - `isoline_error_message(e)` (NUL-terminated UTF-8, borrowed, at most 4 KiB) and `_message_length(e)`.
  - `isoline_error_cause(e)`: the borrowed next link or NULL; the chain is at most 8 deep.
  - Detail getters each return `bool` ("has this detail") and write an out value.
  - **Running out of memory (I8):** one immortal static error per code that can arise from OOM
    (`HOST_MEMORY_EXHAUSTED`), and an immortal static trap of the same failure. Every error path that
    fails to allocate returns it; `isoline_error_delete`/`wasm_trap_delete` recognise them and do
    nothing. `isoline_error_new` therefore **never returns NULL**, so a callback's error can never read
    as success. Messages beyond 4 KiB are cut at a UTF-8 boundary.
  - Conversion: one `std::visit` over row tables for each variant (`LoadError`, `InstantiateError`,
    `DefineError`, `CallError`'s `CallFailure`), with `variant_size_v` completeness checks; for the
    enums (`PrepareError`, `KeyError`, `MissReason`, `PrecompiledRefusal`, `StorageErrorCode`,
    `EngineChoiceError`) each enum gains a `Last` constant and its row count is checked against
    `Last + 1` (M4). A struct (`CallError`) is mapped through its `failure` enum.
- **D6 Threading rules (`docs/c-api.md`):**
  - `wasm_engine_t`, `wasm_shared_module_t`, `isoline_error_t` and `isoline_interrupt_handle_t` may be
    used from any thread. A `wasm_module_t` may be read from any thread; its host info is not
    synchronised and belongs to whoever holds that `wasm_module_t`.
  - A store and every reference into it form one unit, used by one thread at a time; the unit may move
    between threads. `isoline_interrupt_handle_interrupt` is the only call allowed while the store runs;
    it is wait-free, lock-free and async-signal-safe.
  - Callbacks run on the thread calling into the store; store finalizers on the thread that calls
    `wasm_store_delete` (or that ends the outermost entry, D7).
  - **Thread preparation is passed through (I2).** `isoline_engine_prepare_thread` returns P7's token;
    in explicit-bounds mode, the only mode P17a offers, the token is empty and nothing checks it. Guard
    mode, a per-thread check with a generation counter, and same-thread token deletion are added later,
    together, as one appended option key with their own tests.
  - **`isoline_cache_t` is internally serialised (I13):** a mutex around each operation, and each
    operation drives on a private event loop created on the calling thread for that operation, so no
    loop is ever touched from two threads and core-cpp's loop affinity holds. Task 20 proves the path
    uses no thread pool (IOCP included) and counts threads on Linux, Windows (wine) and macOS (CI).
- **D7 Re-entrancy (C4).** One `ReentrancyRows` table, one row per call made from inside a host
  callback or a finalizer on the store's own thread, each with its outcome; published in `docs/c-api.md`
  and tested row by row (Task 15 `reentrancy.everyRowBehaves`):

| Call, on the store being driven | Outcome |
|---|---|
| `wasm_func_call`, `isoline_func_call`, `isoline_caller_invoke` | allowed: a nested invocation, charged to `max_nested_invocations` |
| global/table/memory accessors, `*_type`, host-info get/set, `wasm_ref_*`, `wasm_foreign_new` | allowed |
| `wasm_memory_grow`, `wasm_table_grow`, `isoline_*_grow` | allowed; compiled code reloads the memory base after the call (cross-engine test) |
| `wasm_store_delete` | deferred to the end of the outermost entry; later calls on the store return `STORE_DELETED` |
| `*_delete` of a handle, `wasm_engine_delete`, `wasm_module_delete` | allowed (handle or reference count only) |
| `wasm_instance_new`, `wasm_func_new*`, `wasm_{memory,table,global}_new`, `isoline_instance_new`, `isoline_func_new` | refused: `REENTRANT_CALL` (NULL / error), so no store vector grows under an activation |
| `isoline_interrupt_handle_*` | allowed |
| any call on a store from a finalizer run by that store's deletion | refused: `STORE_DELETED` |
| calls on **another** store | allowed (an independent unit) |

- **D8 ABI versioning (I6).**
  - `ISOLINE_ABI_VERSION` in `abi.h` is `(major << 16) | minor`; `isoline_abi_version()` returns the
    library's, `isoline_abi_compatible(headerVersion)` gives the rule: same major, library minor ≥
    header minor, and before 1.0 the minors must be equal.
  - **Library names before 1.0:** SONAME `libisoline_c.so.0.<minor>`; `libisoline_c.0.<minor>.dylib` with
    `-compatibility_version 0.<minor>` and `-current_version 0.<minor>.<patch>`; `isoline_c-0.<minor>.dll`
    (import library `isoline_c.lib`; the static library is therefore `isoline_c_static.lib` on Windows,
    `libisoline_c.a` elsewhere). **From 1.0:** major-only names (`libisoline_c.so.1`,
    `libisoline_c.1.dylib`, `isoline_c-1.dll`) plus one ELF version node per minor that adds symbols.
    ELF version nodes do not exist on Mach-O or PE; there, and for `dlopen`/ctypes users everywhere,
    `isoline_abi_compatible` is the only defence.
  - **Export rules (ELF):** the version script and `--exclude-libs,ALL` always; `-Wl,--no-undefined`
    only in uninstrumented builds, because a sanitizer's or coverage's runtime is the executable's, so an
    instrumented shared library has unresolved runtime symbols (amended 2026-11-27, Unit B Task 5). The
    rows live in `cmake/IsolineCExports.cmake`; the `c-export-rules` fixture holds them to hiding C++.
  - **Install layout:** the headers, `wasm.h` among them, install beneath `<includedir>/isoline/`, so
    this `wasm.h` never collides with Wasmtime's or Wasmer's `include/wasm.h`. pkg-config's `Cflags` is
    `-I${includedir}/isoline` (and `Cflags.private` `-DISOLINE_C_STATIC -DLIBWASM_STATIC`); the CMake
    package `isoline-c` exports `isoline::c` with the same include directory, so `#include <wasm.h>` and
    `#include <isoline/c/isoline.h>` both work (amended 2026-11-27, Unit B Task 5).
  - **One minor rule (pre-1.0):** a release tag freezes the current minor; the first change after a
    release that adds or changes a symbol or layout bumps `ISOLINE_ABI_VERSION_MINOR`. P17b follows it.
  - The version node is `ISOLINE_C_0.<minor>` before 1.0.
  - Options are opaque and keyed, so they grow by rows. Output structs are size-first and only
    appended; an unknown key or a nonzero reserved field is `INVALID_ARGUMENT`. Enum constants are
    append-only.
- **D9 Header lint and ABI checks.**
  - CTest label `lint`. `c-headers-standalone` compiles each header alone, as C11 and C17 with the
    preset's toolchain (GCC, Clang; `clangcl-cross-debug`: clang-cl `/std:c11` and `/std:c17` `/W4 /WX`),
    and as C++23. A `msvc-wine` row family compiles the same TUs with real MSVC 14.51 (`/opt/msvc`
    `cl.exe` under wine) because real MSVC and clang-cl differ on calling-convention placement (M1:
    `__cdecl` in `WASM_API_EXTERN`'s position is C2143 on MSVC, accepted by clang-cl).
  - `c-exported-symbols` compares `nm -D --defined-only` (ELF), `llvm-readobj --coff-exports` (PE) or
    `nm -gU` (Mach-O) of the **shared** library with `src/isoline/c/exported-symbols.txt`, generated
    from the headers by `scripts/c-api-symbols.py` and checked in.
  - `c-noexcept` (C2): every `isoline_` declaration carries `ISOLINE_NOEXCEPT`; every `wasm_` definition's
    body is exactly one `detail::boundary(…)` statement.
  - `c-abi-diff` (I6): `scripts/c-abi-diff.sh` (`abidw` + `abidiff`) lands in Task 23 and runs on
    demand. It becomes a gating CTest only from the first 1.0 release candidate, when the baseline is
    first generated; before 1.0 `layout.def` and `c-exported-symbols` are the gates (abidiff would
    only catch a forgotten regeneration, churn a large abixml on every rebase, and depend on the
    toolchain version).
  - Native CI `msvc-debug` compiles the headers with `cl /std:c11` and `/std:c17` `/W4 /WX`.
- **D10 AOT cache in C is synchronous.**
  - P8's storage and cache are coroutines; the C layer drives each operation to completion on the
    calling thread (D6), with no thread created (spec §9).
  - `isoline_cache_t` wraps `cache::Cache` over `DirectoryCacheStorage`, with the key from
    `loadOrCreateKey`. `isoline_module_new_cached` uses **P8's single path (M5)**: lookup → hit:
    `loadPrecompiled`; miss: `precompile` → seal → store → `loadPrecompiled` of the sealed object, so a
    miss compiles once.
  - `wasm_module_serialize` needs the module's bytes, which P3's `Module` does not keep: on engines that
    can precompile, a C `wasm_module_t` keeps a shared, immutable copy of its bytes (documented cost);
    elsewhere it keeps none and serializes to an empty vector.
  - The MAC key is the engine options' cache key when one is set; otherwise a random per-engine key, so
    serialization round-trips within one process, as the `serialize` example does.
  - Raw bytes never reach code memory unverified: `wasm_module_deserialize` goes through `verifyObject`.
- **D11 Testing.**
  - The C tests in `tests/c/` are plain C11 programs over a header-only harness, `IsolineCTest.h`,
    using only the public headers; they run under every preset, wine and qemu included.
  - **The upstream examples (C1)** run verbatim from `vendor/wasm-c-api/example/`. Each **golden is
    derived from the example's own source** (its fixed strings plus the values the example checks
    itself), written and reviewed by hand. Wasmtime v48.0.0 is a cross-check for the five rows where it
    runs correctly (`callback`, `hello`, `multi`, `reflect`, `serialize`), through
    `scripts/cross-check-wasm-c-api-goldens.py`. Measured (review, `runs/`): Wasmtime aborts or panics on
    `finalize`, `global`, `memory`, `table`, `hostref` and `start` (unimplemented `*_same`,
    `*_set_host_info*`, `wasm_foreign_new`, `wasm_frame_instance`). The odd rows:
    - `trap`: `trap.c` calls `i32`-returning exports with an empty results vector (an upstream bug).
      Isoline sends the upstream fix; until the pin moves, the golden records Isoline's documented
      result-count message (`TrapRows`), with the reason in the row.
    - `finalize`: creates 200'002 instances in one store, past `maxInstances` (10'000). Its row carries
      a per-row limit (`max_instances = 250000`), applied by the example prelude; `wasm_engine_new()`'s
      defaults do not change. Label `memory`, capped.
    - `threads`: needs `pthread.h` and `usleep`, so it is a POSIX-only row built as `gnu11`, compared
      as a sorted line set (its order varies by run); no wine row.
  - **The example prelude (I7):** `tests/c/examples/IsolineExamplePrelude.h`, force-included
    (`-include`) into each example executable. It includes `wasm.h` first (so the macro below never
    touches the declaration), then defines `wasm_engine_new()` to `isoline_example_engine_new()` from
    the test-support static library `isoline_c_example_support`, which calls public `isoline_engine_new`
    with the row's engine and limits, given as compile definitions. One executable per row × engine; no
    environment variable and nothing in `isoline_c`.
  - `ExampleRows` lists example × engine × limits × comparison; `serialize` runs only where
    `isoline_engine_is_available(COMPILED)`.
  - A Python ctypes smoke binding runs on Linux and macOS against the release build. Running it on
    release only is a P17a choice, not a limit (M12): an ASan `.so` loads into plain Python with
    `LD_PRELOAD=$(gcc -print-file-name=libasan.so)` (or clang's `-shared-libasan`) and `detect_leaks=0`;
    P17b adds that Linux variant for its async scenarios.
- **D12 Not in P17a:** guard-page bounds and the thread-preparation check (D6), embedder-provided linear
  memory, poll observers, and the component/WASI/async surface (P17b). Each future addition is a new
  option key.

## File structure

```
vendor/wasm-c-api/                 include/wasm.h, example/*.{c,wat,wasm}, LICENSE, MANIFEST (SHA-256 + 9d6b937)
src/isoline/api/                   Unit A: Extern.hpp, Global/Table/Tag handles, StoreOptions, Externs_test.cpp
src/isoline/c/                     isoline::c — C headers + their C++ implementation
  isoline.h                        umbrella: wasm.h + every isoline/c/*.h of P17a
  abi.h  export.h                  ISOLINE_API, ISOLINE_CALL, ISOLINE_NOEXCEPT, ISOLINE_ABI_VERSION
  error.h  engine.h  store.h  module.h  val.h  func.h  extern.h  instance.h  cache.h
  *.cpp                            one per header, plus Wasm*.cpp for the wasm.h families
  detail/                          Handles.hpp, Boundary.hpp, ErrorRows.*, EnumRows.hpp (CLimitRows, CFeatureRows,
                                   CCpuFeatureRows, ValueKindRows), StoreContext.*, ReentrancyRows.hpp,
                                   PreconditionRows.hpp, Convert.*, SynchronousDrive.*
  abi/layout.def  isoline_c.map  exported-symbols.txt  isoline-c.pc.in  CMakeLists.txt
tests/c/                           IsolineCTest.h, *_test.c, *_test.cpp (C++ probes over isoline_c_static), CMakeLists.txt
tests/c/examples/                  IsolineExamplePrelude.h, ExampleSupport.c, ExampleRows.cmake, golden/*.txt
tests/c/fuzz/                      CApiSequenceFuzzer.cpp, OperationRows.hpp, corpus/
tests/c/bindings/python/smoke.py
scripts/                           c-api-symbols.py, c-api-noexcept.py, c-api-require-reach.py,
                                   cross-check-wasm-c-api-goldens.py, c-abi-diff.sh
docs/c-api.md
```

---

## Unit A — embedding-API additions (reviewed as embedding-API changes, merged as their own PR)

Each Unit A task updates `docs/embedding.md`, and, if P18 has merged, P18's module interface in the
same task (P18's export lint fires there).

### Task 1: Globals, tables, one tag accessor and exports by index

**Files:** Create `src/isoline/api/Extern.hpp`, `api/Externs_test.cpp`; modify `api/Store.{hpp,cpp}`, `docs/embedding.md`

**Interfaces:**
```cpp
namespace isoline::api {
class Global { /* like Memory: store(), address() (GlobalAddr), isOf(StoreId const&) */ };
class Table  { /* like Memory: TableAddr */ };
class Tag    { /* TagAddr + FuncType const& type() */ };
using Extern = std::variant<Function, Table, Memory, Global, Tag>;
enum class GlobalAccessError : uint8_t { ForeignHandle, Immutable, ValueMismatch };
enum class TableAccessError : uint8_t { ForeignHandle, OutOfBounds, ValueMismatch };
enum class ExportAccessError : uint8_t { OutOfRange };
// Instance (tag() now returns the handle; the TagAddr form and its callers are replaced, not kept beside it):
[[nodiscard]] std::optional<Global> global(std::string_view name) const noexcept;
[[nodiscard]] std::optional<Table> table(std::string_view name) const noexcept;
[[nodiscard]] std::optional<Tag> tag(std::string_view name) const noexcept;
[[nodiscard]] std::expected<Extern, ExportAccessError> exportAt(uint32_t index) const noexcept;
// Store (instance-free, any handle of this store; a foreign handle is an error value):
[[nodiscard]] std::expected<Value, GlobalAccessError> globalValue(Global global) const noexcept;
[[nodiscard]] std::expected<void, GlobalAccessError> setGlobal(Global global, Value value) noexcept;
[[nodiscard]] std::expected<uint64_t, TableAccessError> tableSize(Table table) const noexcept;
[[nodiscard]] std::expected<Ref, TableAccessError> tableGet(Table table, uint64_t index) const noexcept;
[[nodiscard]] std::expected<void, TableAccessError> tableSet(Table table, uint64_t index, Ref value) noexcept;
struct GrowthError { enum class Kind : uint8_t { ForeignHandle, Refused } kind; Refusal reason; bool operator==(GrowthError const&) const = default; };
[[nodiscard]] std::expected<uint64_t, GrowthError> growTable(Table table, uint64_t delta, Ref init) noexcept;   // old size
[[nodiscard]] std::expected<GlobalType, GlobalAccessError> globalType(Global global) const noexcept;  // and tableType, tagType
}
```
  Growth goes through the guest's charged path, so limits and refusal reasons are the guest's.
- [ ] **Step 1: Failing tests** (`[api]`, every engine via `GENERATE`): `Externs.exportAtFollowsExportOrder`
  (func, table, memory, global, tag in order → the same alternatives); `Externs.exportAtOutOfRange`;
  `Externs.setImmutableGlobalRefused` (value unchanged); `Externs.setGlobalWrongKindRefused`;
  `Externs.tableGetOutOfBounds` (index = size); `Externs.growTableChargesStoreLimit`;
  `Externs.foreignHandleRefused` (store B's global and table in store A → `ForeignHandle`, no abort).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: skip the store
  check in `tableGet` → `foreignHandleRefused` reads store A's table.
- [ ] **Step 5: Commit** `feat(api): reach globals, tables and tags, and every export by index`.

---

### Task 2: Instance-free memories and host-made externs

**Files:** Modify `src/isoline/api/{Store.hpp, Store.cpp}`, `api/Externs_test.cpp`, `docs/embedding.md`

**Interfaces:**
```cpp
// Store:
[[nodiscard]] std::expected<MemorySize, MemoryAccessError> memorySize(Memory memory) const noexcept;
[[nodiscard]] std::expected<std::span<std::byte>, MemoryAccessError> memoryRange(Memory memory, uint64_t offset, uint64_t length) noexcept;
[[nodiscard]] std::expected<uint64_t, GrowthError> growMemory(Memory memory, uint64_t deltaPages) noexcept;  // old pages
[[nodiscard]] std::expected<Memory, DefineError> defineMemory(MemoryType const& type) noexcept;
[[nodiscard]] std::expected<Table, DefineError> defineTable(TableType const& type, Ref init) noexcept;
[[nodiscard]] std::expected<Global, DefineError> defineGlobal(GlobalType const& type, Value value) noexcept;
```
  `MemoryAccessError` gains `ForeignHandle`. `DefineError` gains `AllocationFailure` and `ValueMismatch`.
  Charges and refusals equal those of a module's own definitions.
- [ ] **Step 1: Failing tests:** `Externs.hostMemoryHasNoInstance` (`defineMemory(1 page)` → `memorySize`
  1, `memoryRange(0, 65536)` valid, past the end `OutOfBounds`); `Externs.growMemoryChargesStoreLimit`
  (`maxMemoryBytes` 2 pages: grow 1 → old 1; again → `Refused{Limit}`); `Externs.defineMemoryOverLimit`
  (`maxMemories` 0 → `LimitExceeded{Memories}`); `Externs.defineGlobalWrongValueKind` (`ValueMismatch`);
  `Externs.foreignMemoryIsAnError` (`memorySize` of store B's memory → `ForeignHandle`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: skip the charge in
  `growMemory` → `growMemoryChargesStoreLimit` fails.
- [ ] **Step 5: Commit** `feat(api): define memories, tables and globals, and reach memories without an instance`.

---

### Task 3: Positional instantiation, calls with no instance, foreign handles as values everywhere — GCC + coverage

**Files:** Modify `src/isoline/api/{Store.hpp, Store.cpp, Imports.hpp, Imports.cpp, CallError.hpp}`, `api/Externs_test.cpp`, `api/Contract_test.cpp`, `docs/embedding.md`

**Interfaces:**
```cpp
// Store:
/// One extern per import, in import order (wasm.h semantics); checked like Imports' definitions.
[[nodiscard]] std::expected<Instance, InstantiateError> instantiateByPosition(Module const& module, std::span<Extern const> imports) noexcept;
/// Invokes any function of this store (host-defined or exported).
[[nodiscard]] std::expected<void, CallError> call(Function function, std::span<Value const> args, std::span<Value> results) noexcept;
// Imports:
Imports& define(std::string module, std::string name, Extern const& value);
```
  `InstantiateError` gains `ImportCountMismatch { uint32_t expected; uint32_t given; }` and
  `ForeignImport` for positional externs of another store. `CallFailure` gains `ForeignHandle`. The
  "checked" `Require`s on foreign handles in `Instance::call`, `Instance::memoryRange` and
  `Instance::memorySize` (P3 `Store.cpp`'s `isOf` checks) become these error values; `Instance::call`
  forwards to `Store::call`. After this task no `Require` in `api/` guards a handle's store.
- [ ] **Step 1: Failing tests:** `Externs.positionalSameNameTwoTypes` (imports `("m","x")` as func and as
  global → the positional form links both, `Imports` reports `Unsatisfied` for one);
  `Externs.positionalCountMismatch` (`ImportCountMismatch{2, 1}`); `Externs.storeCallHostFunction`;
  `Externs.storeCallArgumentMismatch` (no guest entry); `Contract.foreignHandlesAreValues` (`GENERATE`
  over `Instance::call`, `memoryRange`, `memorySize`, `Store::call` with store B's handle →
  `ForeignHandle`, with a counting `setFailHandler` hook at 0).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`.
  Mutation: link positional imports through the name map → `positionalSameNameTwoTypes` fails; restore
  one `Require` → `foreignHandlesAreValues` aborts.
- [ ] **Step 5: Commit** `feat(api): instantiate positionally, call without an instance, report foreign handles as values`.

---

### Task 4: A `Store` constructor with limit overrides; Unit A review and merge

**Files:** Modify `src/isoline/api/{Store.hpp, Store.cpp}`, `api/Store_test.cpp`, `docs/embedding.md`, P18 module interface (if merged: export `Extern`, `Global`, `Table`, `Tag`, `GrowthError`, `StoreOptions`)

**Interfaces:**
```cpp
/// What one store may change about its engine's defaults; never part of the engine's identity.
struct StoreOptions { runtime::StoreLimits limits; IPollObserver* observer = nullptr; };
Store(Engine const& engine, IMemoryAllocator& allocator, StoreOptions const& options);
```
  The existing `Store(engine, allocator, observer)` delegates with the engine's limits. This replaces
  the per-store private `Engine` copy the first draft used (it was not identity-neutral in guard mode).
- [ ] **Step 1: Failing tests:** `Store.limitOverridesAreLocal` (store 1 with `maxMemories` 0 refuses a
  memory module, store 2 of the same engine accepts it); `Store.overridesKeepModulesCompatible` (on every
  engine: a module loaded by the engine instantiates into a store with overrides; settles review
  assumption 2).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine/qemu (`Externs.*`,
  `Store.*`).
- [ ] **Step 5: Commit** `feat(api): let a store override its engine's limits`. Push; open the Unit A PR;
  run `/code-review` as an **embedding-API review** (contracts, error values, naming, docs) with every
  finding addressed; merge (merge commit). Unit B is cut from master after this merge.

---

## Unit B — the C layer

### Task 5: Vendored `wasm.h`, the `isoline_c` targets, library names, exports, clang-tidy configuration (wine/qemu)

**Files:**
- Create: `vendor/wasm-c-api/{include/wasm.h, LICENSE, MANIFEST}`, `src/isoline/c/{CMakeLists.txt, export.h, abi.h, isoline.h, Abi.cpp, isoline_c.map, exported-symbols.txt, isoline-c.pc.in, detail/Boundary.hpp}`, `scripts/c-api-symbols.py` (+ `_test.py`), `tests/c/{CMakeLists.txt, IsolineCTest.h, abi_test.c}`
- Modify: `CMakeLists.txt` (`LANGUAGES C CXX`; tests/c excluded from `CMAKE_C_CLANG_TIDY`), `.clang-tidy` (the I4 options), `src/isoline/CMakeLists.txt`, `cmake/IsolineOptions.cmake` (`ISOLINE_C_API` ON), `tests/CMakeLists.txt`

**Interfaces:**
```c
#define ISOLINE_ABI_VERSION_MAJOR 0
#define ISOLINE_ABI_VERSION_MINOR 1
#define ISOLINE_ABI_VERSION ((ISOLINE_ABI_VERSION_MAJOR << 16) | ISOLINE_ABI_VERSION_MINOR)
/* export.h: ISOLINE_API, ISOLINE_CALL, ISOLINE_NOEXCEPT (noexcept under __cplusplus, else empty) */
ISOLINE_API uint32_t ISOLINE_CALL isoline_abi_version(void) ISOLINE_NOEXCEPT;
ISOLINE_API bool ISOLINE_CALL isoline_abi_compatible(uint32_t headerVersion) ISOLINE_NOEXCEPT;  /* D8 rule */
```
- CMake: `isoline_c_shared` (D8 names: `SOVERSION 0.<minor>`, Mach-O compatibility/current versions,
  `OUTPUT_NAME isoline_c-0.<minor>` on Windows), `isoline_c_static` (INTERFACE `ISOLINE_C_STATIC`,
  `LIBWASM_STATIC`), aliases `isoline::c`, `isoline::c_static`; `isoline-c.pc` with `Libs.private`
  naming the C++ runtime, the Isoline and core-cpp libraries (M3); installed headers.
- C++: `isoline::c::detail::boundary(auto&& body, auto onHostMemoryExhausted) noexcept`, the one wrapper
  every `wasm_` definition consists of; it catches `std::bad_alloc` only.
- C harness: `ISOLINE_TEST_CASE(name)`, `CHECK`, `REQUIRE` (returns from the case),
  `c_test_run_all(argc, argv)` (`-c name` filter; header-only, no `isoline_` prefix); one executable per `*_test.c` as `c_api.<file>`.
- [ ] **Step 1: Failing tests:** `abi.versionMatchesHeader`; `abi.compatibilityRule` (equal true, major+1
  false, minor+1 false, pre-1.0 smaller minor false); `c-api-symbols_test.py` (`isoline_x` from an
  `ISOLINE_API … ISOLINE_NOEXCEPT` declaration; `WASM_DECLARE_VEC(byte, char)` → 5 names);
  `vendor-wasm-c-api-manifest` (label `lint`); `c-library-names` (label `lint`: `readelf -d` SONAME
  `libisoline_c.so.0.1`; the PE import table names `isoline_c-0.1.dll`); `clang-tidy-c-headers` (label
  `lint`: clang-tidy over a TU including every `isoline/c/*.h` reports nothing).
- [ ] **Step 2: Run** `ctest --preset clang-asan -L "c-api|lint"` → FAIL.
- [ ] **Step 3: Implement.** Fetch the `9d6b937` files and write `MANIFEST`. `isoline_c.map`:
  `ISOLINE_C_0.1 { global: wasm_*; isoline_*; local: *; };` with `-Wl,--version-script`,
  `-Wl,--no-undefined`, `-Wl,--exclude-libs,ALL`; Mach-O `-exported_symbols_list` generated from
  `exported-symbols.txt`. `c-api-symbols.py` preprocesses with `-DWASM_API_EXTERN=__isoline_export`; an
  `--implemented` list grows task by task until Task 23 makes it total. The `c-exported-symbols` CTest
  diffs the shared library's exports against the file.
- [ ] **Step 4: Run** → PASS; `clangcl-cross-debug` (wine) and `clang-aarch64-cross` (qemu) run `abi_test`.
  Mutation: remove `local: *` → `c-export-rules` fails (a fixture library with a default-visibility C++
  function and `std::vector` instantiations, built under the same rows; amended 2026-11-27); drop the `ExcludeHeaderFilterRegex` row →
  `clang-tidy-c-headers` fails.
- [ ] **Step 5: Commit** `build(c): add the isoline_c library, its names, export rules and the ABI version`.

---

### Task 6: Header lint, ABI layout rows, `bool`/enum sizes and calling convention — GCC + coverage (wine/qemu)

**Files:** Create `src/isoline/c/abi/layout.def`, `tests/c/{layout_test.c, HeaderLint.cmake, CallingConvention_test.cpp}`; modify `abi.h`, `tests/c/CMakeLists.txt`

**Interfaces:**
- `layout.def`: X-macro rows `ISOLINE_LAYOUT_STRUCT(type, size, align)` +
  `ISOLINE_LAYOUT_FIELD(type, field, offset, size)`, checked by `_Static_assert` in C and `static_assert`
  in C++ over the same definitions. Each struct's field sizes must sum to its size (**no implicit
  padding**, tail included); padding the ABI needs is an explicit `reserved` field that must be zero on
  input. First rows: `wasm_byte_vec_t`, `wasm_val_t` (size 16, align 8, `of` at 8), `wasm_limits_t`.
- `abi.h`: `sizeof(void*) == 8`, `sizeof(bool) == 1`, `sizeof(wasm_valkind_t) == 1`, one branch per
  `__cplusplus`.
- `c-headers-standalone` (label `lint`): one test per header × {c11, c17, cxx23} × toolchain, from a
  generated TU per header with D9's flags; the `msvc-wine` family uses real MSVC.
- [ ] **Step 1: Failing tests:** `layout.rowsMatch` (C and C++); `layout.noImplicitPadding`;
  `layout.boolIsOneByte`; `CallingConvention.callbackRoundTrips` (C++, linked against `isoline_c_static`:
  an `ISOLINE_CALL` callback typedef round-trips through the internal trampoline; no test export);
  `c-headers-standalone.abi.h.c11`.
- [ ] **Step 2: Run** → FAIL.
- [ ] **Step 3: Implement** the rows and the lint. `wasm.h` is linted alone with D9's flags and must stay
  clean (measured clean on all four toolchains). `/Gv` is documented as unsupported: `wasm.h`'s functions
  and callback typedefs cannot carry a convention (real MSVC rejects `__cdecl` there), so no `/Gv` row is
  claimed to prove anything. Fixed-width types, `size_t`, pointers and `bool` (1 byte on SysV x86-64,
  AAPCS64 and MSVC; ctypes `c_bool`, Go `C.bool`, Rust `bool` match) are the only field types.
- [ ] **Step 4: Run** → PASS on `clang-asan`, `gcc-debug`, `clang-coverage`, `clangcl-cross-debug`,
  `msvc-wine` lint rows, `clang-aarch64-cross`. Mutation: change `wasm_val_t`'s offset row to 4 → both
  layout tests fail to compile; append a `uint32_t` after an 8-byte field → `noImplicitPadding` fails.
- [ ] **Step 5: Commit** `test(c): lint every C header alone and pin the ABI layout`.

---

### Task 7: `isoline_error_t`, the error-code table, the immortal OOM error and the boundary

**Files:** Create `src/isoline/c/{error.h, Error.cpp, Error_test.cpp, detail/ErrorRows.hpp, detail/ErrorRows.cpp}`, `tests/c/error_test.c`, `scripts/c-api-noexcept.py` (+ `_test.py`)

**Interfaces:**
```c
typedef uint32_t isoline_error_code_t;
enum isoline_error_code_enum {
  ISOLINE_ERROR_INVALID_ARGUMENT = 1, ISOLINE_ERROR_HOST_MEMORY_EXHAUSTED = 2, ISOLINE_ERROR_UNKNOWN_OPTION = 3,
  ISOLINE_ERROR_UNMET_FEATURE_PREREQUISITE = 4, ISOLINE_ERROR_ENGINE_UNAVAILABLE = 5, ISOLINE_ERROR_MODULE_TOO_LARGE = 6,
  ISOLINE_ERROR_DECODE = 7, ISOLINE_ERROR_VALIDATION = 8, ISOLINE_ERROR_COMPILE_LIMIT_EXCEEDED = 9,
  ISOLINE_ERROR_ENGINE_MISMATCH = 10, ISOLINE_ERROR_FOREIGN_STORE = 11, ISOLINE_ERROR_STORE_DELETED = 12,
  ISOLINE_ERROR_UNKNOWN_IMPORT = 13, ISOLINE_ERROR_INCOMPATIBLE_IMPORT = 14, ISOLINE_ERROR_IMPORT_COUNT_MISMATCH = 15,
  ISOLINE_ERROR_LIMIT_EXCEEDED = 16, ISOLINE_ERROR_ALLOCATION_FAILURE = 17, ISOLINE_ERROR_CALL = 18,
  ISOLINE_ERROR_THREAD_PREPARATION_UNAVAILABLE = 19, ISOLINE_ERROR_CPU_FEATURES_MISSING = 20,
  ISOLINE_ERROR_VALUE_MISMATCH = 21, ISOLINE_ERROR_OUT_OF_BOUNDS = 22, ISOLINE_ERROR_GROWTH_REFUSED = 23,
  ISOLINE_ERROR_IMMUTABLE_GLOBAL = 24, ISOLINE_ERROR_PRECOMPILED_REFUSED = 25, ISOLINE_ERROR_CACHE_KEY = 26,
  ISOLINE_ERROR_CACHE_STORAGE = 27, ISOLINE_ERROR_UNSUPPORTED_VALUE = 28, ISOLINE_ERROR_EMBEDDER = 29,
  ISOLINE_ERROR_REENTRANT_CALL = 30, ISOLINE_ERROR_LAST = ISOLINE_ERROR_REENTRANT_CALL };
typedef struct isoline_error_t isoline_error_t;
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_error_new(isoline_error_code_t code, const char* message, size_t length) ISOLINE_NOEXCEPT;  /* never NULL */
ISOLINE_API void ISOLINE_CALL isoline_error_delete(isoline_error_t* error) ISOLINE_NOEXCEPT;   /* no-op on NULL and immortal errors */
ISOLINE_API isoline_error_code_t ISOLINE_CALL isoline_error_code(const isoline_error_t* error) ISOLINE_NOEXCEPT;
ISOLINE_API uint32_t ISOLINE_CALL isoline_error_detail(const isoline_error_t* error) ISOLINE_NOEXCEPT;   /* the C++ enumerator's number; 0 if none */
ISOLINE_API const char* ISOLINE_CALL isoline_error_code_name(isoline_error_code_t code) ISOLINE_NOEXCEPT;  /* "decode"; NULL if unknown */
ISOLINE_API const char* ISOLINE_CALL isoline_error_message(const isoline_error_t* error) ISOLINE_NOEXCEPT;
ISOLINE_API size_t ISOLINE_CALL isoline_error_message_length(const isoline_error_t* error) ISOLINE_NOEXCEPT;
ISOLINE_API const isoline_error_t* ISOLINE_CALL isoline_error_cause(const isoline_error_t* error) ISOLINE_NOEXCEPT;
```
  (From here on, every `isoline_` declaration ends in `ISOLINE_NOEXCEPT`; the listings below omit it.)
  Detail getters are declared by the task that defines their type: `isoline_error_feature` and
  `isoline_error_limit` in Task 10, `isoline_error_trap` and `isoline_error_refusal` in Task 15,
  `isoline_error_import_index` in Task 13.
- C++: `struct isoline_error_t { isoline_error_code_t code; uint32_t detail; std::string message; std::unique_ptr<isoline_error_t> cause; ErrorDetail extra; bool isImmortal; };`,
  `detail::hostMemoryExhaustedError()` / `…Trap()`
  (immortal statics), and `detail::makeError(…)` overloads per C++ error type, each a row lookup
  (`{code, name, messageOf}`) per D5. Unit A's new alternatives (`ImportCountMismatch`, `ForeignImport`,
  `ForeignHandle`, `AllocationFailure`, `ValueMismatch`) have rows from the start.
- [ ] **Step 1: Failing tests.** `Error_test.cpp`: `ErrorRows.everyAlternativeHasARow` (`variant_size_v`
  per variant; `Last + 1` per enum, M4); `ErrorRows.codesAreUniqueAndStable` (a checked-in `{code, name}`
  list); `Error.causeChainIsBoundedAtEight`; `Error.messageCappedAtUtf8Boundary`;
  `Boundary.badAllocBecomesHostMemoryExhausted` (refusing allocator → the immortal error, process
  continues); `Error.newUnderOomIsImmortalNotNull` (refusing allocator → `isoline_error_new` returns the
  immortal error; `_delete` is a no-op; ASan clean). `error_test.c`: `error.newCopiesMessage`;
  `error.embeddedNulKeptInLength`; `error.nullIsSafe`. `c-api-noexcept_test.py`: a declaration without
  `ISOLINE_NOEXCEPT`, and a `wasm_` body of two statements, are each reported.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: drop a row →
  `everyAlternativeHasARow` fails to compile; return NULL from `isoline_error_new` on OOM →
  `newUnderOomIsImmortalNotNull` fails. `Boundary.logicErrorTerminates` (CTest `WILL_FAIL`): a
  `std::logic_error` inside `boundary` terminates rather than becoming an error.
- [ ] **Step 5: Commit** `feat(c): report errors as values with stable codes, details and a cause chain`.

---

### Task 8: Vectors and names

**Files:** Create `src/isoline/c/{WasmVectors.cpp, detail/Handles.hpp}`, `tests/c/vectors_test.c`

**Interfaces:** every `wasm_*_vec_{new_empty, new_uninitialized, new, copy, delete}` (byte, val, frame,
extern, valtype, functype, globaltype, tabletype, memorytype, tagtype, externtype, importtype,
exporttype, ref) and `wasm_name_*`: about 75 functions, one generated family per element type from a
`VectorRows` X-macro.
- [ ] **Step 1: Failing tests:** `vectors.overflowingSizeIsEmpty` (label `memory`, capped:
  `wasm_byte_vec_new_uninitialized(&v, SIZE_MAX)` → `size == 0 && data == NULL`; the same for
  `wasm_val_vec_new_uninitialized(&v, SIZE_MAX / 8 + 1)`); `vectors.copyIsDeep` (copy a
  `wasm_valtype_vec_t`, delete the original, the copy survives); `vectors.deleteNullDataIsSafe`;
  `vectors.allocationFailureIsEmpty` (refusing allocator → empty, no abort).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** (checked `n * sizeof(T)`). **Step 4: Run** → PASS.
  Mutation: unchecked multiply → `overflowingSizeIsEmpty` trips the cap.
- [ ] **Step 5: Commit** `feat(c): implement wasm.h vectors`.

---

### Task 9: Types, v128, exnref and 64-bit limits — GCC + coverage

**Files:** Create `src/isoline/c/{WasmTypes.cpp, val.h (types part), detail/EnumRows.hpp, detail/Convert.hpp, detail/Convert.cpp}`, `tests/c/types_test.c`

**Interfaces:** every type constructor, accessor, copy, delete and `as_` cast of `wasm.h` (about 55), plus:
```c
enum isoline_valkind_enum { ISOLINE_VALKIND_V128 = 0x7B, ISOLINE_VALKIND_EXNREF = 0xF1 };  /* private range 0xF0-0xFF (M2) */
typedef uint8_t isoline_heap_t;
enum isoline_heap_enum { ISOLINE_HEAP_FUNC, ISOLINE_HEAP_EXTERN, ISOLINE_HEAP_EXN, ISOLINE_HEAP_CONCRETE };
typedef uint8_t isoline_nullability_t;
enum isoline_nullability_enum { ISOLINE_NOT_NULLABLE, ISOLINE_NULLABLE };
ISOLINE_API isoline_nullability_t ISOLINE_CALL isoline_valtype_nullability(const wasm_valtype_t* type);
ISOLINE_API isoline_heap_t ISOLINE_CALL isoline_valtype_heap(const wasm_valtype_t* type);
ISOLINE_API uint32_t ISOLINE_CALL isoline_valtype_concrete_index(const wasm_valtype_t* type);  /* UINT32_MAX unless CONCRETE */
typedef uint8_t isoline_maximum_kind_t; enum isoline_maximum_kind_enum { ISOLINE_MAXIMUM_NONE, ISOLINE_MAXIMUM_GIVEN };
typedef struct isoline_limits64_t { size_t struct_size; uint64_t minimum; uint64_t maximum; isoline_maximum_kind_t maximum_kind; uint8_t reserved[7]; } isoline_limits64_t;
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_memorytype_limits64(const wasm_memorytype_t* type, isoline_limits64_t* out_limits);
ISOLINE_API uint32_t ISOLINE_CALL isoline_memorytype_page_size_log2(const wasm_memorytype_t* type);
ISOLINE_API uint32_t ISOLINE_CALL isoline_memorytype_address_bits(const wasm_memorytype_t* type);  /* 32 or 64 */
```
  C++: `detail::toCType(binary::ValueType)` / `fromCType(wasm_valtype_t const&) -> std::optional<binary::ValueType>`,
  driven by `ValueKindRows`; the same for extern kinds and mutability.
- [ ] **Step 1: Failing tests:** `types.unknownValkindIsNull` (`wasm_valtype_new(77) == NULL`);
  `types.functypeRoundTrip`; `types.limitsClampedFor64` (min `2^33` pages → `wasm_memorytype_limits()->min
  == wasm_limits_max_default`; `isoline_memorytype_limits64` gives `2^33`); `types.v128KindReported`;
  `types.privateKindsOutsideUpstreamSpace` (no row value in 0–3 or 128–129 besides upstream's);
  `types.externtypeCastsRefuseWrongKind`; `types.tagtypeRoundTrip`.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement**; file the upstream wasm-c-api issue on v128/exnref
  kinds (link in `docs/c-api.md`). **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`.
- [ ] **Step 5: Commit** `feat(c): implement wasm.h types, with v128, exnref and 64-bit limits`.

---

### Task 10: Engines and keyed engine options

**Files:** Create `src/isoline/c/{engine.h, Engine.cpp, WasmEngine.cpp}`, `tests/c/engine_test.c`, `tests/c/EngineOptions_test.cpp`; modify `detail/EnumRows.hpp`

**Interfaces:**
```c
typedef uint8_t isoline_execution_engine_t; enum isoline_execution_engine_enum { ISOLINE_EXECUTION_ENGINE_DEFAULT,
  ISOLINE_EXECUTION_ENGINE_REFERENCE, ISOLINE_EXECUTION_ENGINE_FAST, ISOLINE_EXECUTION_ENGINE_COMPILED };
typedef uint8_t isoline_execution_mode_t; enum isoline_execution_mode_enum { ISOLINE_EXECUTION_MODE_PRODUCTION, ISOLINE_EXECUTION_MODE_DETERMINISTIC };
typedef uint32_t isoline_feature_t;     /* stable numbers from CFeatureRows, append-only */
typedef uint8_t isoline_feature_state_t; enum isoline_feature_state_enum { ISOLINE_FEATURE_DISABLED, ISOLINE_FEATURE_ENABLED };
typedef uint8_t isoline_feature_set_t;  enum isoline_feature_set_enum { ISOLINE_FEATURE_SET_WASM3, ISOLINE_FEATURE_SET_ALL };
typedef uint32_t isoline_limit_t;       /* stable numbers from CLimitRows (LimitTable rows + C-layer rows), append-only */
typedef uint8_t isoline_cpu_feature_choice_t; enum isoline_cpu_feature_choice_enum { ISOLINE_CPU_FEATURES_HOST_PROBE,
  ISOLINE_CPU_FEATURES_BASELINE, ISOLINE_CPU_FEATURES_EXPLICIT };
typedef uint32_t isoline_cpu_feature_t; /* stable numbers from CCpuFeatureRows, per architecture */
typedef struct isoline_engine_options_t isoline_engine_options_t;   /* opaque */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_new(isoline_engine_options_t** out_options);  /* chooseEngine's request defaults */
ISOLINE_API void ISOLINE_CALL isoline_engine_options_delete(isoline_engine_options_t* options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_engine(isoline_engine_options_t* options, isoline_execution_engine_t engine);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_mode(isoline_engine_options_t* options, isoline_execution_mode_t mode);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_feature_set(isoline_engine_options_t* options, isoline_feature_set_t set);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_feature(isoline_engine_options_t* options, isoline_feature_t feature, isoline_feature_state_t state);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_add_prerequisites(isoline_engine_options_t* options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_limit(isoline_engine_options_t* options, isoline_limit_t limit, uint64_t value);  /* default store limits */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_module_byte_limit(isoline_engine_options_t* options, uint64_t bytes);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_cpu_features(isoline_engine_options_t* options,
  isoline_cpu_feature_choice_t choice, const isoline_cpu_feature_t* features, size_t count);   /* features only with EXPLICIT */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_new(const isoline_engine_options_t* options, wasm_engine_t** out_engine);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_config_set_engine_options(wasm_config_t* config, const isoline_engine_options_t* options);  /* copied */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_limit(const wasm_engine_t* engine, isoline_limit_t limit, uint64_t* out_value);
ISOLINE_API isoline_execution_engine_t ISOLINE_CALL isoline_engine_execution_engine(const wasm_engine_t* engine);  /* resolved, never DEFAULT */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_availability(isoline_execution_engine_t engine);  /* NULL if built for this target */
typedef struct isoline_thread_preparation_t isoline_thread_preparation_t;
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_prepare_thread(const wasm_engine_t* engine, isoline_thread_preparation_t** out_preparation);
ISOLINE_API void ISOLINE_CALL isoline_thread_preparation_delete(isoline_thread_preparation_t* preparation);
ISOLINE_API const char* ISOLINE_CALL isoline_limit_name(isoline_limit_t limit);      /* the row's name; NULL if unknown */
ISOLINE_API const char* ISOLINE_CALL isoline_feature_name(isoline_feature_t feature);
ISOLINE_API bool ISOLINE_CALL isoline_error_feature(const isoline_error_t* error, isoline_feature_t* out_feature);
ISOLINE_API bool ISOLINE_CALL isoline_error_limit(const isoline_error_t* error, isoline_limit_t* out_limit);
```
  The C engine is built by `api::chooseEngine` (P8-F1) with a C `EngineChoiceEnvironment` over the host
  probes and code memory; bounds are always `BoundsChoice::Explicit` (D12). Every key is checked
  against its row (unknown → `UNKNOWN_OPTION`; out of the row's range, e.g. above `UINT32_MAX` for a
  32-bit limit → `INVALID_ARGUMENT`); every `EngineChoiceError` maps to a code with
  `isoline_error_detail`. `isoline_engine_availability` replaces a `bool` "is available" with the reason.
  Thread preparation is passed through (D6). Decoding limits stay at defaults; they become keys later.
- [ ] **Step 1: Failing tests:** `EngineOptions.defaultsAreChooseEngineDefaults` (C++: the options' request
  equals `EngineChoiceRequest{}`); `EngineOptions.identityMatchesCli` (C++: same choices → the C engine's
  identity equals `isoline aot`'s for every row of P8-F1's table); `engineOptions.unknownKeyRefused`
  (limit key 9999 → `UNKNOWN_OPTION`); `engineOptions.limitOutOfRowRangeRefused`;
  `engineOptions.everyLimitRowSettable` (each row of `isoline_limit_name` set and read back through
  `isoline_engine_limit`); `engine.unmetPrerequisiteRefused` (code 4, feature detail names the missing
  one); `engine.unavailableEngineRefused` (skip with a message where available);
  `engine.explicitCpuFeaturesMissingRefused` (compiled rows: a feature the probe lacks →
  `CPU_FEATURES_MISSING`); `engine.configConsumedOnce`; `engine.prepareThreadTokenNests`.
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** (`CLimitRows`, `CFeatureRows`, `CCpuFeatureRows`,
  `EngineRows`, each with a completeness `static_assert` over its C++ table). **Step 4: Run** → PASS;
  wine. Mutation: hand options to `api::Engine` without `chooseEngine` → `unmetPrerequisiteRefused`
  aborts and `identityMatchesCli` fails.
- [ ] **Step 5: Commit** `feat(c): configure engines through keyed options and the shared engine choice`.

---

### Task 11: Stores, the interrupt handle and host info

**Files:** Create `src/isoline/c/{store.h, Store.cpp, WasmStore.cpp, detail/StoreContext.hpp, detail/StoreContext.cpp}`, `tests/c/store_test.c`

**Interfaces:**
```c
typedef struct isoline_store_options_t isoline_store_options_t;   /* opaque; unset keys inherit the engine's */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_options_new(isoline_store_options_t** out_options);
ISOLINE_API void ISOLINE_CALL isoline_store_options_delete(isoline_store_options_t* options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_options_set_limit(isoline_store_options_t* options, isoline_limit_t limit, uint64_t value);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_new(wasm_engine_t* engine, const isoline_store_options_t* options, wasm_store_t** out_store);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_store_used(const wasm_store_t* store, isoline_limit_t limit, uint64_t* out_used);
typedef struct isoline_interrupt_handle_t isoline_interrupt_handle_t;
ISOLINE_API isoline_interrupt_handle_t* ISOLINE_CALL isoline_store_interrupt_handle(const wasm_store_t* store);  /* own; shares the Interrupter */
ISOLINE_API void ISOLINE_CALL isoline_interrupt_handle_interrupt(const isoline_interrupt_handle_t* handle);      /* any thread, signal-safe */
ISOLINE_API bool ISOLINE_CALL isoline_interrupt_handle_is_interrupted(const isoline_interrupt_handle_t* handle);
ISOLINE_API void ISOLINE_CALL isoline_interrupt_handle_delete(isoline_interrupt_handle_t* handle);               /* not signal-safe */
```
  C++: `struct wasm_store_t { std::shared_ptr<detail::StoreContext> context; };`. `StoreContext` (created
  without `make_shared`, D3) owns, in order: the engine reference, the `HeapMemoryAllocator`, the
  `api::Store` (with `StoreOptions` from the overrides, Task 4), the foreign table, the host-info table,
  the trap-slot stack, and the entry-depth counter and pending-deletion state of D7.
  `detail::EntryGuard`: locks the weak handle once, holds the `shared_ptr` for the whole call, and
  tracks entry depth. Destruction runs finalizers first (foreign-slot order, then host-info insertion
  order) and the `api::Store` last. Store-only tests here; callback cases come in Task 15.
- [ ] **Step 1: Failing tests:** `store.limitsOverridePerStore` (`ISOLINE_LIMIT_MEMORIES = 0` on one store →
  `wasm_memory_new` there returns NULL, while another store of the engine creates one; Task 13 adds the
  instantiation case);
  `store.usedReadsBack`; `store.unknownLimitKeyRefused`; `store.handleAfterDeleteRefuses` (a
  `wasm_memory_t*` from `wasm_memory_new`, store deleted → `wasm_memory_size` 0 and
  `isoline_memory_grow` → `STORE_DELETED`; `wasm_memory_delete` fine);
  `store.hostInfoFinalizerRunsOnceAtDelete`; `store.hostInfoSharedByCopies`; `store.engineMayDieFirst`;
  `store.contextStorageFreedAtDelete` (C++ probe: a live weak handle does not keep the context's bytes,
  counting allocator back at baseline).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS. Mutation: `make_shared` →
  `contextStorageFreedAtDelete` fails; a strong handle → `handleAfterDeleteRefuses` sees a live store.
- [ ] **Step 5: Commit** `feat(c): own stores with per-store limits, a shared interrupt and finalized host info`.

---

### Task 12: Modules — GCC + coverage

**Files:** Create `src/isoline/c/{module.h, Module.cpp, WasmModule.cpp}`, `tests/c/module_test.c`, `tests/c/data/*.wasm` (+ `.wat`)

**Interfaces:** `wasm_module_new`, `_validate`, `_imports`, `_exports`, `_share`, `_obtain`, `_copy`,
`_same`, `_delete` and the host-info functions (per `wasm_module_t` object, M7), plus:
```c
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_new(wasm_engine_t* engine, const uint8_t* bytes, size_t size, wasm_module_t** out_module);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_validate(wasm_engine_t* engine, const uint8_t* bytes, size_t size);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_obtain(wasm_store_t* store, const wasm_shared_module_t* shared, wasm_module_t** out_module);
```
  Load errors convert through Task 7's rows; `DECODE`/`VALIDATION` messages are the C++ ones, and
  `isoline_error_feature` names the required proposal. On engines that can precompile, the C module
  keeps a shared copy of its bytes (D10).
- [ ] **Step 1: Failing tests:** `module.tooLargeRefusedBeforeDecode` (label `memory`, capped: module byte
  limit 1 MiB, a 3 GiB size over a 1-byte buffer → code 6, the buffer never read);
  `module.decodeErrorMessage`; `module.disabledFeatureNamed`; `module.importsDescribeTruthfully`;
  `module.obtainAcrossEngineIdentityRefused` (deterministic → production: NULL, `ENGINE_MISMATCH`);
  `module.sharedAcrossStores`; `module.hostInfoIsPerObject` (a `wasm_module_copy` has its own host info);
  `module.validateDoesNotRetain` (counting allocator back at baseline).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`.
  Mutation: read bytes before the size check → ASan out-of-bounds read.
- [ ] **Step 5: Commit** `feat(c): load, validate, describe and share modules`.

---

### Task 13: Instances and externs, with a minimal `wasm_func_new`

**Files:** Create `src/isoline/c/{instance.h, Instance.cpp, WasmInstance.cpp, WasmExtern.cpp, detail/CallbackHostFunction.hpp}`, `tests/c/instance_test.c`

**Interfaces:** `wasm_instance_new` (a start trap goes to `*trap`; other failures give NULL with a
describing trap, since `wasm.h` has no other channel), `wasm_instance_exports`, every `wasm_extern_*`,
and a minimal `wasm_func_new` (no env, no caller, no trap identity; Task 15 completes it), plus:
```c
typedef struct isoline_tag_t isoline_tag_t;
ISOLINE_API isoline_tag_t* ISOLINE_CALL isoline_extern_as_tag(wasm_extern_t* value);
ISOLINE_API wasm_tagtype_t* ISOLINE_CALL isoline_tag_type(const isoline_tag_t* tag);
ISOLINE_API void ISOLINE_CALL isoline_tag_delete(isoline_tag_t* tag);
ISOLINE_API bool ISOLINE_CALL isoline_error_import_index(const isoline_error_t* error, uint32_t* out_index);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_instance_new(wasm_store_t* store, const wasm_module_t* module,
  const wasm_extern_t* const* imports, size_t import_count, wasm_instance_t** out_instance, wasm_trap_t** out_trap);
```
  `isoline_instance_new` gives an error for link, limit, engine and store failures (with the import
  index), and a trap for initialization failures. Uses Unit A's `instantiateByPosition` and `exportAt`.
- [ ] **Step 1: Failing tests:** `instance.positionalImports`; `instance.importCountMismatch`;
  `instance.incompatibleImportNamesIndex` (index 1); `instance.foreignStoreExternRefused`
  (`FOREIGN_STORE`, no abort); `instance.startTrapReported`; `instance.exportsInOrderWithTag` (5th export
  `WASM_EXTERN_TAG`; `wasm_extern_as_func` of it NULL); `instance.wasmHFailureIsTrap` (unknown import →
  NULL, `*trap` names it); `instance.memoryLimitFromStoreOptions` (Task 11's override → `LIMIT_EXCEEDED`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `feat(c): instantiate positionally and expose every export`.

---

### Task 14: Values, references and foreign objects (wine/qemu)

**Files:** Create `src/isoline/c/{WasmValues.cpp, WasmRefs.cpp, val.h (values part)}`, `tests/c/values_test.c`; modify `detail/StoreContext.*`, `abi/layout.def`

**Interfaces:** `wasm_val_*`, `wasm_ref_*`, every `wasm_X_as_ref[_const]`/`wasm_ref_as_X[_const]`,
`wasm_foreign_*`, plus:
```c
typedef struct isoline_val_t { uint8_t kind; uint8_t reserved[7];   /* reserved must be zero */
  union { int32_t i32; int64_t i64; float f32; double f64; uint8_t v128[16]; wasm_ref_t* ref; } of; } isoline_val_t;  /* 24, align 8 */
ISOLINE_API void ISOLINE_CALL isoline_val_delete(isoline_val_t* value);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_foreign_new(wasm_store_t* store, void* host_info,
  void (ISOLINE_CALL *finalizer)(void*), wasm_foreign_t** out_foreign);
```
  C++: `detail::toValue(StoreContext&, wasm_val_t const&, binary::ValueType const&) -> std::expected<api::Value, isoline_error_t*>`,
  `detail::toCValue`, the same pair for `isoline_val_t`, and `ValueConversionRows`. A NULL `ref` is the
  null of the type's heap; a foreign ref is `Ref{Extern, slot}`; a ref from another store is
  `VALUE_MISMATCH`; a nonzero `reserved` byte is `INVALID_ARGUMENT`.
- [ ] **Step 1: Failing tests:** `values.roundTripEveryKind` (NaN payloads kept); `values.isolineValV128`;
  `values.nonzeroReservedRefused`; `foreign.capRefuses` (label `memory`, capped:
  `ISOLINE_LIMIT_FOREIGN_OBJECTS = 1000` → the 1001st `isoline_foreign_new` gives `LIMIT_EXCEEDED`,
  `wasm_foreign_new` NULL, peak RSS under 64 MiB); `foreign.finalizersInSlotOrder`;
  `refs.sameAcrossCopies`; `refs.foreignStoreRefRefused`; `values.layout` (wine, qemu).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; wine, qemu. Mutation: no
  store check on refs → `foreignStoreRefRefused` passes a foreign address through.
- [ ] **Step 5: Commit** `feat(c): convert values and references, with capped store-lifetime foreign objects`.

---

### Task 15: Functions, host callbacks, traps and the re-entrancy table — GCC + coverage

**Files:** Create `src/isoline/c/{func.h, Func.cpp, WasmFunc.cpp, WasmTrap.cpp, detail/TrapRows.hpp, detail/ReentrancyRows.hpp}`, `tests/c/{func_test.c, reentrancy_test.c}`, `tests/c/TrapSlots_test.cpp`

**Interfaces:** `wasm_func_new` (completed), `_new_with_env`, `_type`, `_param_arity`, `_result_arity`,
`_call`, every `wasm_trap_*` / `wasm_frame_*` (origin NULL, trace empty), plus:
```c
typedef uint8_t isoline_call_failure_t; enum isoline_call_failure_enum { ISOLINE_CALL_FAILURE_TRAP, ISOLINE_CALL_FAILURE_INTERRUPTED,
  ISOLINE_CALL_FAILURE_HOST_FAILURE, ISOLINE_CALL_FAILURE_UNCAUGHT_EXCEPTION, ISOLINE_CALL_FAILURE_ARGUMENT_MISMATCH };
typedef uint8_t isoline_trap_code_t;   /* one constant per runtime::TrapCode, stable numbers in TrapRows */
typedef uint8_t isoline_refusal_t;     /* one constant per runtime::Refusal */
typedef struct isoline_caller_t isoline_caller_t;   /* borrowed for one callback */
typedef wasm_trap_t* (ISOLINE_CALL *isoline_func_callback_t)(void* context, isoline_caller_t* caller,
  const isoline_val_t* arguments, size_t argument_count, isoline_val_t* results, size_t result_count);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_func_new(wasm_store_t* store, const wasm_functype_t* type,
  isoline_func_callback_t callback, void* context, void (ISOLINE_CALL *finalizer)(void*), wasm_func_t** out_func);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_func_call(const wasm_func_t* func, const isoline_val_t* arguments,
  size_t argument_count, isoline_val_t* results, size_t result_count, wasm_trap_t** out_trap);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_caller_invoke(isoline_caller_t* caller, const wasm_func_t* func,
  const isoline_val_t* arguments, size_t argument_count, isoline_val_t* results, size_t result_count, wasm_trap_t** out_trap);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_caller_memory(isoline_caller_t* caller, uint32_t index,
  uint8_t** out_data, size_t* out_size);   /* valid until the next grow or invoke (M10) */
ISOLINE_API wasm_trap_t* ISOLINE_CALL isoline_trap_new_host_trap(wasm_store_t* store, uint32_t subject);
ISOLINE_API isoline_call_failure_t ISOLINE_CALL isoline_trap_failure(const wasm_trap_t* trap);
ISOLINE_API bool ISOLINE_CALL isoline_trap_code(const wasm_trap_t* trap, isoline_trap_code_t* out_code, uint32_t* out_subject);
ISOLINE_API bool ISOLINE_CALL isoline_trap_refused_growth(const wasm_trap_t* trap, isoline_refusal_t* memory, isoline_refusal_t* table);
ISOLINE_API bool ISOLINE_CALL isoline_error_trap(const isoline_error_t* error, const wasm_trap_t** out_trap);   /* borrowed */
ISOLINE_API bool ISOLINE_CALL isoline_error_refusal(const isoline_error_t* error, isoline_refusal_t* out_refusal);
ISOLINE_API bool ISOLINE_CALL isoline_trap_exception(const wasm_trap_t* trap, uint32_t* out_tag, isoline_val_t* payload, size_t payload_capacity, size_t* payload_count);
```
  `isoline_func_new` refuses a type naming a concrete heap with `INVALID_ARGUMENT`. `TrapRows` maps each
  `CallFailure` and `TrapCode` to its C constant and message (the C++ trap text), including Unit A's
  `ForeignHandle` → `ARGUMENT_MISMATCH` and the result-count message D11's `trap` row records.
  Unset results stay default; wrong-kind results become `HostFailure{ResultMismatch}`. `ReentrancyRows`
  implements D7: each row names a C entry and its outcome under an active entry or a deletion.
- [ ] **Step 1: Failing tests:** `func.helloCallback`; `func.hostTrapMessageReachesCaller` (same pointer,
  `"boom"`, `HOST_FAILURE`); `func.hostTrapSubjectPreserved`; `func.nestedTrapStaysNested`
  (`TrapSlots_test.cpp`, over `isoline_c_static`, reads the slot stack empty afterwards);
  `func.finalizerRunsOnceAtStoreDelete`; `func.concreteHostTypeRefused`; `func.wrongResultKindIsHostFailure`;
  `func.v128ThroughWasmHIsArgumentMismatch`; `func.uncaughtExceptionPayload`; `func.refusedGrowthReported`;
  `func.growInsideCallbackSeenByGuest` (every engine: the callback grows memory, the guest stores to the
  new page; settles review assumption 4); `store.deleteInsideCallbackIsDeferred` (the callback deletes
  its own store → the call returns normally, finalizers run once at the outermost return, later calls
  `STORE_DELETED`, ASan clean); `reentrancy.everyRowBehaves` (`GENERATE`-style table walk in C over
  `ReentrancyRows`' published list: each row's call from inside a callback gives its outcome).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `gcc-debug`, `clang-coverage`.
  Mutation: rebuild the callback's trap → `hostTrapMessageReachesCaller` fails on identity; reuse slot
  tokens → `nestedTrapStaysNested` sees a stale trap; release the context at the inner return →
  `deleteInsideCallbackIsDeferred` reports a use-after-free.
- [ ] **Step 5: Commit** `feat(c): host functions with env, caller access, traps that keep their identity, and re-entrancy rules`.

---

### Task 16: Globals, tables and memories

**Files:** Create `src/isoline/c/{extern.h, Extern.cpp, WasmGlobal.cpp, WasmTable.cpp, WasmMemory.cpp}`, `tests/c/externs_test.c`

**Interfaces:** all `wasm_global_*`, `wasm_table_*`, `wasm_memory_*` (instance-free through Unit A), plus:
```c
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_global_set(wasm_global_t* global, const isoline_val_t* value);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_table_grow(wasm_table_t* table, uint64_t delta, wasm_ref_t* init, uint64_t* out_previous_size);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_memory_grow(wasm_memory_t* memory, uint64_t delta_pages, uint64_t* out_previous_pages);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_memory_size_pages(const wasm_memory_t* memory, uint64_t* out_pages);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_table_size(const wasm_table_t* table, uint64_t* out_size);
```
  `wasm_memory_data` is valid until the next grow or call into the store (documented). `wasm_global_set`
  of an immutable global has no effect; `isoline_global_set` reports `IMMUTABLE_GLOBAL`. `wasm_table_set`
  past the end returns false. `wasm_memory_new` over the store's limit returns NULL.
- [ ] **Step 1: Failing tests:** `externs.memoryGrowRefusalReason` (`GROWTH_REFUSED`, `LIMIT`);
  `externs.hostMemoryDataWithoutInstance` (`wasm_memory_new` → `wasm_memory_data_size` 65536, write and
  read back; the `memory.c` pattern); `externs.memoryDataAfterGrowRefetched`; `externs.tableSetPastEndFalse`;
  `externs.tableGrowWithForeignInit`; `externs.immutableGlobalSetRefused`; `externs.globalExternrefRoundTrip`;
  `externs.hostMemoryOverLimitNull`; `externs.memory64SizeBeyond32Bits` (where enabled).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS.
- [ ] **Step 5: Commit** `feat(c): globals, tables and memories, with growth refusals as values`.

---

### Task 17: The precondition table, derived mechanically

**Files:** Create `src/isoline/c/detail/PreconditionRows.hpp`, `tests/c/Preconditions_test.cpp`, `scripts/c-api-require-reach.py` (+ `_test.py`), `tests/c/RequireReach.cmake`

**Interfaces:**
- `PreconditionRows`: one row per `Require` site reachable from a C export,
  `{std::string_view site /* "api/Engine.cpp:28" function name */, std::string_view guard /* the C check */, isoline_error_code_t code}`.
- `scripts/c-api-require-reach.py` (I14): builds the LLVM bitcode of `isoline_c_static` and its
  dependencies (`-emit-llvm` per TU, `llvm-link`), runs `opt -passes=print-callgraph`, and walks every
  path from every symbol in `exported-symbols.txt` to `core::detail::fail`. Every path must pass through
  a function named by a row's `site` **after** that row's C guard (the guard's function is named in the
  row and must dominate the call in the call graph). Indirect calls are treated conservatively: an
  indirect call site reaches every function whose address is taken with a matching signature. The scan
  covers all of `src/isoline/` (`api/`, `runtime/`, `execution/`, `cache/`, `platform/`, …) and the
  vendored core-cpp (EventLoop affinity, P7's alternate stack). A row whose site is unreachable fails
  too, so the table cannot rot. CTest `c-api-require-reach` (label `lint`, `clang-debug`/`clang-asan`).
- [ ] **Step 1: Failing tests:** `preconditions.everyRowRefusesWithoutAbort` (`Preconditions_test.cpp`,
  a C++ binary linked against `isoline_c_static`, so `core::setFailHandler`'s counting hook is the same
  copy the library uses: each row's C call with the violating input returns its code; the count stays 0);
  `hostile.nullEverywhere` (every pointer-taking export, NULL, from a generated table → no crash;
  `_delete(NULL)` is a no-op); `hostile.hugeNames` (label `memory`, capped); `hostile.lyingVectorSizes`
  (`size = 2^40` with 2 real elements → refused by the count check); `c-api-require-reach_test.py` (a
  fixture graph with an unguarded path is reported; a virtual call reaching an unlisted site is reported).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** the missing checks found. **Step 4: Run** → PASS.
  Mutation: delete one row's C check → `everyRowRefusesWithoutAbort` aborts that case and
  `c-api-require-reach` names the path.
- [ ] **Step 5: Commit** `fix(c): refuse every reachable precondition as an error value, proved by call graph`.

From here on, each task that adds an entry point re-runs `c-api-require-reach` and adds its rows.

---

### Task 18: The API-sequence fuzzer and hostile inputs — GCC + coverage

**Files:** Create `tests/c/fuzz/{CApiSequenceFuzzer.cpp, OperationRows.hpp, CMakeLists.txt, corpus/*}`, `tests/c/hostile_test.c` (extended)

**Interfaces:**
- `CApiSequenceFuzzer` (libFuzzer, Clang presets only, links `isoline_c_static`): the input is a byte
  script decoded into a bounded sequence (≤ 256 operations) over `OperationRows`, one row per C entry
  point family: `{name, arity, argumentGenerators}`. Generators produce NULLs, handles of a foreign
  store, handles of a deleted store, lying sizes (`size` ≥ real length, `SIZE_MAX`), nonzero reserved
  bytes, unknown option keys and reentrant calls from a callback. A `setFailHandler` hook that aborts
  turns any reached `Require` into a fuzzer finding; ASan runs with `allocator_may_return_null=1` and
  the 4 GiB RSS cap. Adding an entry point is a row.
- CTest `c_api.fuzz.sequence.smoke` (label `c-api`): 60 s from the checked-in corpus on `clang-asan`;
  CI runs it for 10 minutes nightly.
- [ ] **Step 1: Failing tests:** the fuzzer target builds and its corpus replay
  (`-runs=0` over `corpus/`) passes; a seeded corpus entry that uses a deleted store's function in
  `wasm_func_call` is present.
- [ ] **Step 2: Run** the smoke → note findings. **Step 3: Fix** each finding in the C layer, adding its
  input to the corpus and, where a `Require` was reached, a precondition row. **Step 4: Run** → PASS;
  `gcc-debug` (the fuzzer is skipped there, the C tests run), `clang-coverage`. Mutation: remove the
  foreign-store check in `wasm_func_call` → the fuzzer finds it within the smoke budget from the corpus.
- [ ] **Step 5: Commit** `test(c): fuzz sequences of C API calls with hostile handles and sizes`.

---

### Task 19: Threads, shared modules and the interrupt across threads (TSan, wine)

**Files:** Create `tests/c/threads_test.c` (C11 `<threads.h>` where available, else a CMake-selected `ThreadShim{Posix,Windows}.c`), `tests/c/signal_test.c` (POSIX only, CMake-selected)

**Interfaces:** no new API; this task pins D6 by test, and fixes what the tests find.
- [ ] **Step 1: Failing tests** (label `threading`; every wait has a 10 s deadline and a watchdog):
  `threads.sharedModuleEightStores` (8 threads `obtain` one shared module, each into its own store, 1000
  calls each); `threads.storeMovesBetweenThreads`; `threads.interruptFromOtherThread` (`loop (br 0)`,
  interrupted after 50 ms → `INTERRUPTED`); `threads.interruptFromSignal` (`SIGALRM`);
  `threads.handleOutlivesStore`; `threads.errorsCrossThreads`; `threads.preparationPassedThrough` (a
  token from another thread's preparation is accepted; explicit mode needs none).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement** fixes. **Step 4: Run** → PASS on `clang-asan`,
  `clang-tsan`, wine (`ThreadShimWindows.c`). Mutation: make `interrupt` take the store's lock →
  `interruptFromSignal` deadlocks into the watchdog.
- [ ] **Step 5: Commit** `test(c): pin the C API's threading rules`.

---

### Task 20: The AOT cache and serialization (wine)

**Files:** Create `src/isoline/c/{cache.h, Cache.cpp, WasmSerialize.cpp, detail/SynchronousDrive.hpp, detail/SynchronousDrive.cpp}`, `tests/c/cache_test.c`, `tests/c/CacheThreads_test.cpp`; modify `engine.h` (the cache-key option), `abi/layout.def`, `detail/ErrorRows.cpp` (P8 rows)

**Interfaces:**
```c
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_engine_options_set_cache_key(isoline_engine_options_t* options, const uint8_t* key, size_t size);  /* 32 bytes, copied */
typedef struct isoline_cache_options_t isoline_cache_options_t;   /* opaque: directory (UTF-8 bytes), total and entry byte limits */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_options_new(const char* directory, size_t directory_length, isoline_cache_options_t** out_options);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_options_set_max_total_bytes(isoline_cache_options_t* options, uint64_t bytes);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_options_set_max_entry_bytes(isoline_cache_options_t* options, uint64_t bytes);
ISOLINE_API void ISOLINE_CALL isoline_cache_options_delete(isoline_cache_options_t* options);
typedef struct isoline_cache_t isoline_cache_t;   /* internally serialised (D6) */
typedef struct isoline_cache_statistics_t { size_t struct_size; uint64_t hits; uint64_t misses; uint64_t removed_corrupt;
  uint64_t evicted; uint64_t store_failures; } isoline_cache_statistics_t;   /* output; caller sets struct_size */
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_open(const isoline_cache_options_t* options, isoline_cache_t** out_cache);
ISOLINE_API void ISOLINE_CALL isoline_cache_delete(isoline_cache_t* cache);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_new_cached(wasm_engine_t* engine, isoline_cache_t* cache,
  const uint8_t* bytes, size_t size, wasm_module_t** out_module);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_cache_statistics(const isoline_cache_t* cache, isoline_cache_statistics_t* out_statistics);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_serialize(const wasm_module_t* module, wasm_byte_vec_t* out_bytes);
ISOLINE_API isoline_error_t* ISOLINE_CALL isoline_module_deserialize(wasm_engine_t* engine, const uint8_t* bytes, size_t size, wasm_module_t** out_module);
```
  The key comes from `<directory>/key/` through `loadOrCreateKey`. A failure to store is a statistic, not
  an error (P8). Open failures: `CACHE_STORAGE` / `CACHE_KEY` with `isoline_error_detail` and the P8
  `describe()` as cause. `detail::SynchronousDrive::run(Task<T>) -> T` creates a private event loop on the
  calling thread per operation and an inline blocking executor, and gives up after a bounded number of
  turns without progress (`CACHE_STORAGE`, "no progress"; no `Require`). The directory is
  `std::filesystem::path(std::u8string(…))` (M9). `isoline_module_new_cached` follows D10's single path.
- [ ] **Step 1: Failing tests** (a temporary directory each; compiled engine rows only, skipped elsewhere):
  `cache.missThenHit`; `cache.missCompilesOnce` (C++ probe: one `precompile` per miss);
  `cache.tamperedEntryIsAMiss`; `cache.exposedKeyRefused` (POSIX, 0644 → `CACHE_KEY`);
  `cache.nonAsciiDirectory` (a UTF-8 directory name round-trips on wine); `serialize.roundTripInProcess`;
  `serialize.foreignKeyRefused`; `serialize.randomBytesRefused` (label `memory`, capped; C++ probe over
  P8's seal counter, no test export); `serialize.interpreterEngineEmpty`;
  `cache.olderStatisticsStructGetsPrefix` (`struct_size = offsetof(…, evicted)` → only the prefix
  written; `struct_size = 8192` → `INVALID_ARGUMENT`); `CacheThreads.eightThreadsShareOneCache`
  (`[threading]`, TSan clean, no core-cpp affinity abort); `cache.createsNoThread` (thread count equal
  before and after: `/proc/self/task` on Linux, `CreateToolhelp32Snapshot` under wine, `task_threads`
  on macOS CI; the IOCP path is checked not to call `CreateThreadpoolWait`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS; `clang-tsan`; wine (Windows
  ACL key rows as P8 tests them). Mutation: `acceptFromTrustedChannel` in `deserialize` →
  `foreignKeyRefused` loads; share one loop across operations → `eightThreadsShareOneCache` aborts.
- [ ] **Step 5: Commit** `feat(c): serialize modules and use the AOT cache from C`.

---

### Task 21: The wasm-c-api examples as tests — GCC + coverage (wine/qemu)

**Files:** Create `vendor/wasm-c-api/example/{callback,finalize,global,hello,hostref,memory,multi,reflect,serialize,start,table,threads,trap}.{c,wat,wasm}` (MANIFEST rows), `tests/c/examples/{CMakeLists.txt, ExampleRows.cmake, RunExample.cmake, IsolineExamplePrelude.h, ExampleSupport.c, golden/*.txt}`, `scripts/cross-check-wasm-c-api-goldens.py`

**Interfaces:**
- `ExampleRows.cmake`: rows `name;engines;limits;comparison;reason`. `comparison` is `exact`, `masked`
  (pointer-valued lines) or `sorted-lines` (`threads`). `limits` carries per-row limits (`finalize`:
  `max_instances=250000`). `serialize` only where `COMPILED` is available; `threads` POSIX-only,
  `gnu11`, label `threading`; `finalize` label `memory`. Each row × engine becomes the executable and
  CTest `c_api.example.<name>.<engine>`, built with the prelude (D11) and run with the example's
  directory as working directory.
- `golden/<name>.txt`: written by hand from each example's source, each with a header comment naming
  the source lines it follows; `trap.txt` carries Isoline's result-count message, its row's reason
  naming the upstream fix.
- `scripts/cross-check-wasm-c-api-goldens.py`: downloads Wasmtime v48.0.0 `c-api` (x86_64-linux, SHA-256 in
  `scripts/tools.lock`), builds the five good rows against it, and diffs their masked output with the
  hand-written goldens. Run on re-pinning; not a CTest.
- [ ] **Step 1: Write** the goldens from source; review each against its example by hand; run the
  cross-check script for the five rows → equal. File the upstream PR fixing `trap.c`'s results vector.
- [ ] **Step 2: Run** `ctest --preset clang-asan -R c_api.example` → note failures.
- [ ] **Step 3: Fix** every divergence in the C layer. A golden changes only with a reason in its row.
- [ ] **Step 4: Run** → PASS on every preset; wine runs the 12 non-POSIX rows, qemu all 13 (`threads` with
  `QEMU_CPU=max`). `gcc-debug`, `clang-coverage`. Mutation: let `finalize` use `wasm_engine_new()`'s
  defaults → it fails at instance 10000.
- [ ] **Step 5: Commit** `test(c): run the wasm-c-api examples against goldens derived from their source`.

---

### Task 22: The Python ctypes smoke binding

**Files:** Create `tests/c/bindings/python/{smoke.py, smoke_test_data/*.wasm}`, `tests/c/bindings/CMakeLists.txt`; modify `.github/workflows/build.yml` (label `bindings` on the Linux and macOS release jobs)

**Interfaces:** CTest `c_api.bindings.python`, label `bindings`, registered on release presets only (D11,
M12), running `python3 -I smoke.py --library $<TARGET_FILE:isoline_c_shared> --header-dir <include dir>`.
`smoke.py` declares `wasm_byte_vec_t`, `wasm_val_t` (`ctypes.sizeof == 16`), `isoline_val_t` (24) and
the callback types with `ctypes.CFUNCTYPE`; every callback is wrapped to return a trap on a Python
exception (D4).
- [ ] **Step 1: Write the failing script:** `abi` (version from `abi.h` by regex); `hello`; `trap`
  (`"unreachable"` via `wasm_trap_message`); `error` (`ISOLINE_ERROR_DECODE`, non-empty message);
  `options` (an engine through keyed options); `interrupt` (a `threading.Thread`, 50 ms, `INTERRUPTED`,
  10 s join deadline); `finalizer` (once at `wasm_store_delete`); `exceptionInCallbackIsATrap`.
- [ ] **Step 2: Run** `ctest --preset clang-release -L bindings` → FAIL, then PASS once registered.
- [ ] **Step 3: Fix** what the binding exposes. **Step 4: Run** → PASS; `gcc-release` too.
- [ ] **Step 5: Commit** `test(c): prove the C API from a Python ctypes binding`.

---

### Task 23: ABI versioning, symbol versions and the abidiff script (wine/qemu)

**Files:** Create `scripts/c-abi-diff.sh`, `tests/c/AbiCheck.cmake`, `docs/c-api.md` (section "ABI stability");
modify `src/isoline/c/isoline_c.map` (listed symbols, generated), `scripts/c-api-symbols.py` (`--implemented`
dropped: the list is total), `.github/workflows/build.yml`

**Interfaces:**
- `isoline_c.map`, generated from `exported-symbols.txt` under `ISOLINE_C_0.1`, with a lint that they agree.
- `c-exported-symbols` on PE (`llvm-readobj --coff-exports`, `clangcl-cross-debug`, no wine needed) and
  Mach-O (CI); the total list.
- `scripts/c-abi-diff.sh` (`abidw --headers-dir --drop-private-types`, then `abidiff` against a given
  baseline). Registered as CTest `c-abi-diff` only when `ISOLINE_ABI_VERSION_MAJOR >= 1` or
  `ISOLINE_C_ABI_GATE=ON` (set for release candidates); no baseline is checked in before 1.0 (D9).
  Before adopting it, `abidw` is run with two compilers to confirm deterministic output (assumption 10).
- [ ] **Step 1: Failing checks:** `c-exported-symbols` with the total list (all 293 `wasm.h` functions
  and every `isoline_` one); `abi.symbolVersionsPresent` (`readelf --dyn-syms` shows `@@ISOLINE_C_0.1`
  on each); `c-abi-diff_test` (the script, given two hand-made `.so` files differing by a removed
  symbol, reports it).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.** **Step 4: Run** → PASS on `clang-release`,
  `clangcl-cross-debug` export check, `msvc-wine` header rows, qemu run of the C tests. Mutation: insert a
  field in the middle of `isoline_cache_statistics_t` → `layout.rowsMatch` fails (the pre-1.0 gate).
- [ ] **Step 5: Commit** `build(c): version every exported symbol and add the ABI diff for 1.0`.

---

### Task 24: Documentation, measurement, final verification, PR — GCC + coverage (wine/qemu)

**Files:** `docs/c-api.md` (complete), `docs/embedding.md` (link), `README.md` (C API section), Doxygen review of `src/isoline/c/*.h`

**Interfaces:** `docs/c-api.md` sections: Quick start (C); Model mapping (D2); Ownership and lifetimes
(D3, including what stays UB); Errors (D5; the code table generated from `ErrorCodeRows` between markers,
with a lint that it is current); Threads (D6); Re-entrancy (D7, generated from `ReentrancyRows`); The AOT
cache (D10); ABI stability and library names (D8); Building bindings (pkg-config, static vs shared,
`ISOLINE_C_STATIC`, the static archive's symbols and `Libs.private` (M3), `wasm_*` clashes with any other
runtime in one process, the ctypes example, callbacks must not unwind (M8)); Names (M11's exception
list); Divergences from Wasmtime (aborts that are errors here, store-lifetime handles and externrefs,
no backtraces, private valkinds).
- [ ] **Step 1: Measure.** `bench-c-call`: 10⁶ calls of `(func (result i32) i32.const 1)` through
  `wasm_func_call` and through `Instance::call`, plus an accessor-heavy loop (10⁶ `wasm_global_get`).
  Release build, Callgrind instruction counts; the C layer's overhead per call (lock, conversion) is
  recorded, with no target (settles assumption 9).
- [ ] **Step 2: Docs**, with the code-table and re-entrancy-table lints. Check `wasmtime_` symbol use in
  wasmtime-py, wasmtime-go and wasmtime-dotnet (`nm -u` or source) and state in "Divergences" how much
  of each works on `wasm.h` alone (assumption 8).
- [ ] **Step 3: Full gate.** `clang-asan`, `clang-tsan` (`threading`), `gcc-debug`, `clang-coverage`
  (ratchet), `clang-release` + `bindings`, `clangcl-cross-debug` (wine), `msvc-wine` lint rows,
  `clang-aarch64-cross` (qemu, both CPUs), the fuzzer smoke, `c-api-require-reach`; clang-tidy,
  clang-format.
- [ ] **Step 4: Final review** (`/code-review`), with every finding addressed.
- [ ] **Step 5: Commit** `docs(c): document the C API, its ownership, threading, re-entrancy and ABI rules`;
  push; open the PR.

---

## What P17b consumes

| Need | Seam |
|---|---|
| Errors, codes, details, causes, the immortal OOM error | `isoline_error_t`, `ErrorRows` (append rows) |
| Handle and store-context patterns, whole-call locking | `detail::StoreContext`, `detail::EntryGuard`, `detail::boundary`, D3 |
| Re-entrancy rows | `ReentrancyRows` (D7; P17b appends) |
| Keyed opaque options, layout rows, header lint, symbol list, library names | Tasks 5, 6, 10, 23 |
| Mechanical precondition reach, the API-sequence fuzzer | Tasks 17, 18 (P17b appends rows) |
| Synchronous drive of a coroutine on the calling thread | `detail::SynchronousDrive` (Task 20) |
| Core modules inside components through the cache | `isoline_cache_t` (Task 20) |

## Spec coverage

| Roadmap / spec item | Task |
|---|---|
| Stable C ABI; separate `isoline_c` over the C++ API | 5, 23 |
| C++ API prerequisites for `wasm.h` | 1–4 (Unit A) |
| `wasm.h` as Wasmtime/WAMR/V8 implement it | 8–16, 21 |
| `isoline.h`: engine choice, limits, deterministic budgets | P8-F1, 10, 11 |
| … interrupt, thread preparation | 10, 11, 19 |
| … AOT cache | 20 |
| … WASI 0.3, components | P17b |
| Opaque handles, explicit ownership | 7, 11, 14, 15 |
| No exceptions/types across; errors not aborts | 5, 7, 17, 18 |
| Conformance tests in C; the wasm-c-api examples | every task, 21 |
| ABI stability rules from 1.0 | 6, 23, 24 |
| §7 limits and interrupt | 10, 11, 19 |
| §9 no implicit threads | 20 (`cache.createsNoThread`), Global Constraints |
| §14 one engine identity for C and CLI | P8-F1, 10 (`identityMatchesCli`) |
| Python ctypes usability | 22 |

## Plan review resolution

Review: `…/plans/2026-11-26-isoline-p17-review.md`. Every finding is fixed; none is declined.

- **C1** fixed — goldens derived from source and reviewed by hand; Wasmtime cross-checks the 5 good rows; `trap` (upstream fix sent, Isoline's message until the pin moves), `finalize` (per-row limit), `threads` (POSIX-only, sorted lines) each decided; script renamed `cross-check-wasm-c-api-goldens.py` (D11, Task 21).
- **C2** fixed — `ISOLINE_NOEXCEPT` on `isoline_` declarations; `wasm_` bodies are one `noexcept` `boundary` call; `c-noexcept` lints that shape (Global Constraints, D9, Task 7).
- **C3** fixed — P8 follow-up F1 extracts `api::chooseEngine`, used by the CLI and `isoline_c`; P8's plan carries the dated note; CPU-feature choice in the C options; explicit bounds only (Prerequisite, D2, Task 10).
- **C4** fixed (P17a part) — re-entrancy table with one row per call, each tested; whole-call locking; `store.deleteInsideCallbackIsDeferred` (D3, D7, Tasks 11, 15). P17b carries its own rows.
- **I1** fixed — opaque keyed options and limits over `CLimitRows`/`CFeatureRows`; size-first only for flat output structs; no-implicit-padding rows and zero reserved fields (Global Constraints, D8, Tasks 6, 10, 11, 20).
- **I2** fixed — thread preparation passed through; guard mode and the check come later as one option with a generation counter (D6, Task 10, 19).
- **I3** fixed — Unit A: instance-free memories, globals, tables, host-made externs, positional instantiation, instance-free calls, `Store(…, StoreOptions)`, foreign handles as values everywhere, one tag accessor, `exportAt` without `Require`; reviewed and merged as its own unit; P18 interface in the same tasks (Tasks 1–4).
- **I4** fixed (controller ruling, owner may overrule) — `*IgnoredRegexp: '(wasm|isoline)_.*'` (full-match form, amended 2026-11-27) and `ExcludeHeaderFilterRegex` in the root config; `tests/c/*.c` excluded with the reason (Global Constraints, Task 5).
- **I5** fixed — whole-call lock, no `make_shared`, Wasmtime divergence published, remaining UB stated (D3, Review Focus 1, Task 11).
- **I6** fixed — pre-1.0 SONAME/install name/DLL names, major-only from 1.0, one minor rule; abidiff script lands, gated from the first 1.0 RC (D8, D9, Tasks 5, 23).
- **I7** fixed — no test code in `isoline_c`; example prelude in a test-support static library; probes via C++ binaries over the static target (Global Constraints, D11, Tasks 6, 15, 20, 21).
- **I8** fixed — immortal `HOST_MEMORY_EXHAUSTED` error and trap; `isoline_error_new` never NULL; 4 KiB message cap (D5, Task 7).
- **I9** fixed — tasks reordered (vectors split from types; instances before values, functions and externs; examples after threads and cache); P4 and P6 dependencies stated (Global Constraints, Tasks 8–21).
- **I10** P17b finding; resolved in P17b's D1, D7 and Tasks 5–6.
- **I11** P17b finding; resolved in P17b's D4 and Task 7.
- **I12** P17b finding; resolved in P17b's D9 and Task 4.
- **I13** fixed — cache internally serialised, per-operation loop on the calling thread, no thread pool, thread counts on three OSes (D6, Task 20).
- **I14** fixed — reach derived from the call graph over all of `src/isoline/` and core-cpp, counting hook on the static target, libFuzzer API-sequence harness (Tasks 17, 18).
- **M1** fixed — `/Gv` unsupported and documented; `ISOLINE_CALL` on finalizer parameters; `abi.h` C/C++ assertion branch; real MSVC lint rows (Global Constraints, D9, Task 6).
- **M2** fixed — private valkind range `0xF0`–`0xFF`; upstream issue filed (D2, Task 9).
- **M3** fixed — "exports only" scoped to the shared library; `Libs.private`; clash documented (Global Constraints, Tasks 5, 24).
- **M4** fixed — `Last` constants for the enums; `isoline_error_detail` sub-code (D5, Task 7).
- **M5** fixed — P8's single path; C module keeps its bytes on precompiling engines (D10, Tasks 12, 20).
- **M6** fixed — output `struct_size` set by the caller, bounded to 4 KiB, refusals reported (Global Constraints, Task 20).
- **M7** fixed — module host info per `wasm_module_t` (D2, D6, Task 12).
- **M8** fixed — no unwinding through Isoline, ctypes exception wrapping documented and tested (D4, Tasks 22, 24).
- **M9** fixed — UTF-8 paths via `u8string` (Global Constraints, Task 20).
- **M10** fixed (P17a part) — `has_store_limits` gone with keyed options; `isoline_caller_memory` returns an error; other `bool`s replaced by enums or error-returning getters (Tasks 9, 10, 15, 16). P17b fixes `exit_requested`, `executor_run` and `read_input`.
- **M11** fixed — wasm.h spellings recorded as the documented exception to spelled-out names (Global Constraints, Task 24).
- **M12** fixed — the ctypes reason corrected; P17b adds the ASan `LD_PRELOAD` variant (D11, Task 22).
- **M13** fixed — OOM mid-mutation termination stated as the exception (Global Constraints).

> **Carry from P19 Task 13 (ruling 2026-11-27):** Task 17 also gets the reach lint's contract-violation sink. Add a sink table with `core::detail::fail` as its one row, register the test only on the fallback path, and add a configure stop, "measure the contract violation sink for <compiler>", for native lanes. P19 Task 13 deferred this because `scripts/c-api-require-reach.py` was not on master yet.

> **Carry from P19 PR #15 (2026-11-28):** docs/embedding.md:327-331 says libisoline_c.so binds its contract checks to libstdc++exp's default handler. Today the .so holds no contract checks. When B2 adds engine functions, verify the claim and adjust the wording if needed.
