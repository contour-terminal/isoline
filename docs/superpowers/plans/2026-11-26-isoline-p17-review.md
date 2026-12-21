# Isoline P17a / P17b (C API) — plan review, 2026-11-26

**Scope.** P17a (`2026-11-26-isoline-p17a-c-api-core.md`, 20 tasks) and P17b (`…-p17b-c-api-components-wasi.md`, 13 tasks). Checked against:
- roadmap row P17, spec §7, §9 and §14, and the checklist;
- the P3 branch (`~/projects/isoline-p03`: `api/`, `runtime/`, `.clang-tidy`, vendored core-cpp);
- the P5, P7, P8, P11, P12, P14a and P14b plans;
- upstream wasm-c-api at 9d6b937, and Wasmtime v48.0.0 (source and the prebuilt c-api).

**Counts:** 4 Critical, 14 Important, 13 Minor.

## What was measured

| Claim | Result |
|---|---|
| 9d6b937 is upstream `main` ("Add TagType support", 2026-03-19) | **True.** A fresh fetch has HEAD = 9d6b937. |
| Wasmtime v48.0.0 and v51.0.0 vendor exactly this revision | **True.** Line 2 of their `wasm.h` names it. The file is byte-identical to upstream after a 6-line prefix. |
| 293 functions | **True.** 293 `WASM_API_EXTERN` declarations after preprocessing, plus 26 `static inline` helpers, which are not exports. |
| `wasm.h` compiles without warnings | **True.** Clean on GCC 16.2 and Clang 22.1 as C11 and C17 with the plan's flag set, and as C++23. Also clean on clang-cl and MSVC 14.51 (under wine) at `/W4 /WX` as C11 and C17. |
| Wasmtime v48 can record the 13 goldens | **False.** See C1. Outputs are in `/tmp/claude-1000/-home-christianparpart-projects-contour/0aaa1292-6e05-4568-b4b9-1937aa7f6859/scratchpad/runs/`. |
| `noexcept` on every `extern "C"` definition | **False.** Compile error; see C2. |
| The per-task clang-tidy gate can pass on C headers | **False.** See I4. |

## Critical

**C1. The example oracle is unsound; P17a Task 15 cannot complete as written (D10, Task 15).**
- I built the 13 upstream examples against Wasmtime's v48.0.0 c-api and ran them. Six of them abort or panic:
  - `finalize`: `wasm_instance_set_host_info_with_finalizer` is not implemented.
  - `global`, `memory`, `table`: `wasm_{global,memory,table}_same` is not implemented.
  - `hostref`: `wasm_foreign_new` is not implemented.
  - `start`: panic, `wasm_frame_instance` not implemented.

  Wasmtime's `declare_ref!` aborts on every `*_same`, `*_set_host_info*` and `*_as_ref`.
- `threads.c` includes `pthread.h` and `unistd.h` and does not compile as `-std=c11` (`usleep`). So it has no clang-cl/wine row, which contradicts Step 4's "wine and qemu run all 13". Its output order also differs from run to run (verified with two runs).
- `trap.c` calls exports that return `i32` with an empty results vector, which is an upstream bug. Wasmtime's golden would record its own refusal text, "expected 1 results, got 0", twice. That golden tests Wasmtime's wording, not semantics.
- `finalize.c` creates 200,002 instances in one store. P3's default `maxInstances` is 10,000, and `wasm_engine_new()` uses the defaults. So Isoline prints "Error instantiating module 10000!" and exits.
- Only `callback`, `hello`, `multi`, `reflect` and `serialize` produce outputs worth recording; `trap` runs but records its bug.

**Fix:**
- Derive each golden from the example's own source. The output is fixed strings plus values the example checks itself. Review each golden by hand, and use Wasmtime as a cross-check only for the 5 good rows.
- Give each odd row its own decision:
  - `trap`: Isoline's documented mismatch message, or send the upstream fix and re-pin.
  - `finalize`: limits for `wasm_engine_new()`, or a per-row limit.
  - `threads`: a POSIX-only row compared as a sorted line set.
- Rename the script so it no longer claims to record from Wasmtime.

**C2. "Every `extern "C"` definition is `noexcept`" does not compile (Global Constraints; Task 3 `c-noexcept`).**
- GCC 16 and Clang 22 both reject a `noexcept` definition of a function first declared without it: "exception specification in declaration does not match previous declaration" / "has a different exception specifier". I checked this on `wasm_byte_vec_delete` and on a sample `isoline_` function.
- `wasm.h` is vendored byte for byte, so its 293 functions can never be `noexcept`.

**Fix:**
- `isoline_` declarations carry `ISOLINE_NOEXCEPT` (`noexcept` under `__cplusplus`).
- `wasm_*` definitions stay without `noexcept`, and each body is exactly one `detail::boundary(...)` call, which is itself `noexcept`.
- `c-noexcept` lints that shape instead of the keyword.

**C3. A Compiled engine cannot be built from the C options (Task 7; Tasks 15 `serialize` and 17 depend on it).**
- P5 says `EngineConfig::cpuFeatures` "has no default and is required for Compiled". P5 also adds `codeMemory`, `cpuProbe`, `stackBounds`, `nativeStackBytes`, compile limits and `spectre`. P7 adds guard-page mode.
- P8 builds the identity with `identityOf(IdentityInputs)`. The only code that builds both a config and its identity is `cli::engineConfigFrom(VerbArguments, ToolEnvironment&)`, in the CLI library.
- `isoline_engine_options_t` has none of these fields, and `DEFAULT` resolves to `EngineConfig{}`, which is Reference.
- The builder has to guess whether C probes the host CPU (spec §14 rule 0, and the cache and serialize keys). A wrong guess breaks cache identity.

**Fix:**
- Extract a library-level `EngineChoice` builder, as a P8 follow-up, that both the CLI and `isoline_c` call.
- Add a CPU-feature choice to the C options (host probe, baseline, or explicit set).
- State that P17a offers explicit bounds checks only.

**C4. Re-entrant deletion and driving reach P12's `Require` (P17b D1, D4, D7, Tasks 5–7).**
- P12 D10: "Destroying the store inside an activation or a turn is embedder misuse (`Require`)." P12 D5 also binds the store to the executor thread while tasks are live (`Require`).
- P17b never says what a completion callback, a sync host callback or an async start callback may call: `isoline_component_store_delete`, `isoline_executor_delete`, `run_ready`/`isoline_call_wait` (a nested drive), or `isoline_component_func_call` (a sync drive inside a turn).
- Bindings with a garbage collector delete stores from finalizers, and those can run inside callbacks. So the process aborts on a normal binding pattern.

**Fix:**
- Add a re-entrancy table with one row per call: allowed, refused with a code, or deferred to the end of the outermost drive. Deletion is deferred; nested drives are refused.
- Test each row.

P17a has the same issue, rated Important: `wasm_store_delete` inside a host callback is safe only if every entry point holds the locked `shared_ptr<StoreContext>` for the whole call. Say so in D3, and add `store.deleteInsideCallbackIsDeferred`.

## Important

**I1. Size-first structs are not safe to extend (D7; Tasks 7, 8, 17; P17b Task 9).** Layouts measured on x86-64:
- **Nested by value.** `isoline_store_limits_t` (88 bytes) sits inside `isoline_engine_options_t` at offset 32, and `cache_key` is at 120. When the limits struct grows, every later field moves. The same holds for `isoline_store_options_t`, and for `isoline_wasi_stdio_t` inside `isoline_wasi_options_t`.
- **Tail padding.** `isoline_store_options_t` is 112 bytes with 4 bytes of padding after `max_foreign_objects`. An appended `uint32_t` leaves `sizeof` unchanged, so D7's size check cannot see the new field.
- **Not data-driven.** One C field per `runtime::Limit` breaks LimitTable's "a limit is a row": every new limit becomes an ABI addition, and spec §7 lists more caps to come.

**Fix:**
- Use opaque options and limits objects with keyed setters, for example `isoline_store_limits_set(limits, isoline_limit_t, uint64_t)` driven by LimitTable. Do the same for features.
- Keep size-first only for flat output structs.
- Have `layout.def` assert no implicit padding, and require explicit reserved fields to be zero.

**I2. Thread preparation (D6; Tasks 7, 16).**
- No C engine can need preparation in P17a. Per P7, only guard mode on POSIX makes a token that holds anything, and guard mode isn't exposed. So the thread-id set and the per-store cache are dead code, and `threads.unpreparedThreadRefused` always skips; its mutation can never fail.
- As designed, the check has two holes: thread ids are reused after a thread exits, and the per-store "last checked id" is not invalidated when that thread's token is deleted.
- P7's `AlternateSignalStack` requires destruction on its own thread, so `isoline_thread_preparation_delete` from another thread aborts.
- The per-store private Engine copy is not identity-neutral in guard mode: P8's FreeBSD `Capped` layout derives the guard from `maxMemoryBytes`.

**Fix:** pass the token through in P17a. Add guard mode and the check together, later, as one appended option, with a generation counter and its own test.

**I3. Gaps in the C++ prerequisites (Tasks 4–5).**
- There is no instance-free `Store::memorySize` or `memoryRange`. P3 has these only on `Instance`, but `wasm_memory_size`, `wasm_memory_data` and `wasm_memory_data_size` on a `wasm_memory_new` memory need them. `memory.c`'s stand-alone memory does exactly that.
- Contracts are mixed. New Store functions return `ForeignHandle`, while `Instance::call`, `memoryRange` and `memorySize` keep a "checked" `Require`. So C checks twice, and `Store::call` with another store's function is unspecified.
- `Instance::tag()` and the new `tagHandle()` sit side by side.
- `exportAt` adds a new `Require`.

**Fix:**
- Land Tasks 4–5 as a P3 follow-up, or as front commits reviewed as embedding-API changes.
- Turn the "checked" foreign-handle preconditions into error values everywhere.
- Add a `Store` constructor that takes `StoreLimits` overrides, instead of a private Engine copy per store.
- Update ErrorRows in Task 5. If P18 has merged, also update its module interface in Tasks 4–5: P18's export lint fires there, not at Task 20.

**On placement:** these additions are embedding-API design, not C glue. P17a may carry them, but they should be reviewed and merged as their own unit.

**I4. The clang-tidy gate cannot pass (Global Constraints; every task).**
- Measured with Isoline's `.clang-tidy` and clang-tidy 22, on a sample `src/isoline/c/*.h` included from C++. These fire as errors: `readability-identifier-naming` (functions, typedefs, structs, `struct_size`) and `modernize-use-using`.
- `HeaderFilterRegex` covers `src/isoline/` and `tests/`. NOLINT is banned, and there is one config.

**Fix (needs owner approval):** in Task 1, add `*IgnoredRegexp: '^(wasm|isoline)_'` for functions, typedefs, structs, members and parameters, and add `src/isoline/c/[^/]+\.h` to `ExcludeHeaderFilterRegex`. Also decide how `tests/c/*.c` is handled: excluded, or a check subset for C.

**I5. Weak handles (D3).** They are feasible and cheap: one `weak_ptr::lock` per entry, about 2 atomic RMW operations; measure it in Task 20. But:
- They differ from Wasmtime. In Wasmtime every `wasm.h` object holds an `Arc` of the store (`crates/c-api/src/store.rs`, v48: "each object is independently owned"). There, `wasm_store_delete` with live externs keeps the store alive, and finalizers run with the last owner. Under Isoline the same code gets errors, and finalizers run at `wasm_store_delete`. This is not in the "Divergences from Wasmtime" list, and it weighs against "existing bindings work with little change".
- Review Focus 1 overpromises. Borrowed pointers (`isoline_caller_t`, result builders, `wasm_memory_data`) and a handle used after its own `_delete` remain UB. Say so.
- Don't create the StoreContext with `make_shared`: weak handles would then pin its storage.
- Every entry must hold the lock for the whole call (see C4).

**I6. ABI versioning (D7, Task 19).**
- There is no SONAME, install name or DLL name, and ELF version nodes don't exist on Mach-O or PE.

**Proposal:**
- Before 1.0: `libisoline_c.so.0.<minor>`, `libisoline_c.0.<minor>.dylib` (with `-compatibility_version`/`-current_version`), and `isoline_c-0.<minor>.dll`.
- From 1.0: major-only names, plus one ELF node per minor that adds symbols.
- `isoline_abi_compatible` stays the only defence for `dlopen`/ctypes users.

**abidiff before 1.0 costs more than it gives:**
- The baseline is regenerated in the same commit, so the check can only catch a forgotten regeneration.
- It duplicates the `layout.def` and exported-symbol checks. The Task 19 mutation, a field added in the middle of a struct, already fails `layout.def`.
- It churns a large abixml in every task and every P17a/P17b rebase.
- abidw output depends on the toolchain version.

Land the script, and gate from the first 1.0 release candidate. P17b's "0.1, or 0.2 if a release came between" needs one rule.

**I7. Test-only code ships in the library (Task 15, Tasks 2, 11, 17 probes).**
- The `ISOLINE_C_DEFAULT_ENGINE` selector and the `isoline_test_*` exports are compiled in under `ISOLINE_TESTING`. So the library the tests check is not the library that ships, and the symbol list and ABI baseline depend on the configuration.

**Fix:**
- Put an example prelude in a test-support static library and force-include it. It redirects `wasm_engine_new()` to a helper over public `isoline_engine_new`, so the examples stay verbatim.
- Reach the probes from C++ test binaries linked against the static target.

**I8. Running out of memory while creating an error (D5, Task 3).**
- `isoline_error_new` and every error path allocate. On OOM they either return NULL or throw inside the catch. In P17b, a callback's NULL `isoline_error_t*` means success, so an OOM failure becomes a success.

**Fix:**
- Use an immortal static `HOST_MEMORY_EXHAUSTED` error (and trap) that `_delete` recognises.
- `isoline_error_new` never returns NULL.
- Cap the message length.

**I9. Task order and sizes.**

P17a inverts dependencies:
- Task 8's tests use functions, modules and instances from Tasks 9, 11 and 13.
- Task 10 uses globals (Task 12) and funcs (Task 11).
- Tasks 11–12 need instances (Task 13) for guest→host calls and exported externs.
- Task 15 needs Tasks 16–17 (`threads`, `serialize`).

Proposed order: 6, 7, 8 (store-only tests), 9, 13 (with a minimal `func_new`), 10, 11, 12, 14, 16, 17, 15, 18, 19, 20. Every task after 14 updates the precondition rows. Task 6 is about 130 functions; split vectors from types.

P17b: Task 2's tests need Task 4 (`isoline_component_func_arguments`, `finish`, calls), and Task 3 needs Task 4 too. Merge Task 2 into Task 4, or unit-test the builder in C++ first.

Dependency claims: P17a also needs P4 (the FAST row) and P6 (the qemu compiled rows).

**I10. Async usability (P17b D1, D7, Task 5–6).**
- `CallbackInterruptWake` runs the embedder's wake inside `isoline_interrupt_handle_interrupt`, which P17a promises is wait-free and signal-safe. A Python wake needs the GIL and blocks; a Go wake on a foreign thread is costly. **Fix:** add a built-in wake handle (an eventfd, pipe or Windows event, as `LoopInterruptWake`'s SystemPipe does). That serves asyncio `add_reader`, a Go `os.File` and tokio `AsyncFd`, and keeps the C-function wake optional.
- "Owning thread = the first driver": say whether that is permanent. P12 binds the store to the executor thread while tasks are live. Go then needs `runtime.LockOSThread`, and tokio needs a pinned task. Refuse other threads with an error.
- `run_ready` returns `size_t`, so it cannot report the refused second driver.
- `isoline_call_wait` on a pumped executor needs a timed block that P12 lacks: `driveUntil` has no timeout and returns `NothingToRun`. The C layer needs a condvar signalled from its wake trampoline.
- Destruction of an executor whose stores are still alive is deferred, so it keeps calling `wake(context)` after the embedder has freed `context`. Add a context finalizer.
- For a store deleted with calls in flight, specify the call state (FAILED, trap "store deleted") and that completions run at the next drive. `isoline_executor_delete` must reclaim bridge frames that were never drained; add a test with LSan.
- The event-loop executor, which WASI requires, has no pollable handle. Foreign event loops must dedicate a thread to it and marshal every store call there; document this, or expose the handle.

**I11. Pending host-call lifetime (P17b D4, Task 7).**
- `release` on the executor thread can race `complete_staged` or `fail` on a worker. That is a use-after-free of the C handle, exactly the race class Review Focus 1 names.

**Fix:** reference-count the pending handle (`_copy`), or require that release happen after the last completion, on the completing thread. Add a race test.

**I12. WIT signature strings (P17b Task 3).**
- P14a offers `ComponentTypeBuilder::function(FunctionId)` over a resolved package, not a bare `func(...)` string. The C layer must wrap the string in a synthetic package.
- A bare signature cannot name records, variants or enums, or the host resource types Task 3 defines (`own<r>`).
- Parse-error positions, such as the test's "position 9", must be mapped back to the user's string.

**Fix:** decide the unit before Task 3, for example an interface text with one callback per function name.

**I13. `isoline_cache_t` threading (D6, D9, Task 17).** It is unspecified.
- If the cache holds an EventLoop and is shared across threads, which is natural for 8 stores on 8 threads, core-cpp's loop-affinity checks abort.
- `cache.createsNoThread` reads `/proc` only, but core-cpp's IOCP backend calls `CreateThreadpoolWait`.

**Fix:** decide between internally serialized and single-thread with an error on misuse, verify that the cache path avoids the thread pool, and count threads on Windows and macOS too.

**I14. The precondition table is complete only by review (Task 14).**
- The reach file is written by hand, and the scan covers only `api/` and `runtime/`. It misses `execution/`, `cache/`, `platform/` and `component/`, plus core-cpp's EventLoop affinity, P7's alternate stack, and P12's Fiber and executor-thread `Require`s.
- The `setFailHandler` counting hook can't reach the shared library's hidden copy of core-cpp.

**Fix:**
- Derive reachability mechanically: the call graph of the `isoline_c` bitcode (`opt -passes=print-callgraph` or a clang AST pass), from every export to `core::detail::fail`. Every path must pass through a listed row; treat virtual calls conservatively.
- Add a libFuzzer harness that drives sequences of C API calls with NULLs, foreign stores, deleted stores and lying sizes. None is planned.

## Minor

- **M1 /Gv and calling convention.**
  - On x64, `__cdecl` differs only from `/Gv`'s `__vectorcall`. Real MSVC rejects `__cdecl` in `WASM_API_EXTERN`'s position (C2143); clang-cl accepts it. So `wasm.h`'s functions and callback typedefs cannot be pinned, and a `/Gv` consumer breaks anyway. The `/Gv` lint row proves nothing for `wasm.h`.
  - Keep `ISOLINE_CALL`, but document `/Gv` as unsupported. Apply `ISOLINE_CALL` to the plain `void (*finalizer)(void*)` parameters too (`isoline_foreign_new`, `isoline_func_new`, and P17b ×4).
  - `bool`/`_Bool` is 1 byte on SysV x86-64, AAPCS64 and MSVC, and ctypes `c_bool`, Go `C.bool` and Rust `bool` match. Layouts of fixed-width types, `size_t` and pointers agree across MSVC and GCC/Clang.
  - `abi.h` needs a `_Static_assert`/`static_assert` branch on `__cplusplus` for the C++23 lint.
- **M2** `ISOLINE_V128 = 4` and `ISOLINE_EXNREF = 130` take values from upstream's `wasm_valkind_t` space, where 128 and 129 are already used. Use a private range, or coordinate with upstream.
- **M3** The static target exports every internal C++ symbol, so "exports only `wasm_*`/`isoline_*`" is false for it. `Libs.private` needs the C++ runtime plus the Isoline and core-cpp libraries, and `wasm_*` clashes with any other runtime in the same process.
- **M4** P3 `PrepareError` and P8 `KeyError`, `MissReason`, `PrecompiledRefusal` and `StorageErrorCode` are enums, and `CallError` is a struct, so `variant_size_v` completeness doesn't apply. Require `Last*` constants, and expose a stable detail sub-code.
- **M5** `wasm_module_serialize` needs the original bytes, which P3 `Module` doesn't keep. On a miss, `isoline_module_new_cached` compiles twice; use P8's single path (precompile → seal → store → `loadPrecompiled`).
- **M6** Output structs trust a `struct_size` set by the caller and return `void`. Bound it (for example ≤ 4 KiB) and say who sets it.
- **M7** Module host info is shared across stores and threads while D6 calls `wasm_module_t` readable from any thread. Keep host info per `wasm_module_t`.
- **M8** Callbacks must not unwind or longjmp (Lua's `lua_error`, C++ throws, Rust panics). ctypes turns a Python exception into a NULL return, which reads as success. Document both for binding authors.
- **M9** The `std::filesystem::path` values made from C bytes (grants, cache directory) must use `u8string` on Windows; otherwise the ANSI code page applies.
- **M10** Owner's bool rule and consistency:
  - `has_store_limits` and `exit_requested` are bool fields.
  - `isoline_caller_memory` reports success as `bool`.
  - `executor_run` treats TIMED_OUT as success, while `call_wait` returns it as an error.
  - `read_input` blocks on the loop thread and cannot signal would-block or an error.
- **M11** The plan mirrors `wasm.h` spellings in `isoline_` names: `func`, `val`, `valtype`, `memorytype`, `stdio`, `heap`. Record this as the documented exception to "names spelled out".
- **M12** Running the Python ctypes test on release builds only is acceptable for P17a, but its stated reason is wrong. An ASan `.so` does load into plain Python with `LD_PRELOAD=$(gcc -print-file-name=libasan.so)` (or clang's `-shared-libasan` runtime) and `detect_leaks=0`. Add that Linux variant for P17b's async scenarios.
- **M13** Running out of host memory midway through a store change terminates the process; that is P3's documented policy, and `Instance::call` is `noexcept`. State this exception to the "no abort" promise.

## Assumptions still open, and how to settle them

1. **A Compiled engine built from C (C3).** Read P5 and P8's landed `EngineConfig`, `identityOf` and `engineConfigFrom`, and decide the C default.
2. **A per-store Engine copy is cheap and doesn't change identity.** Instantiate an engine-A module into a store whose private engine is B, on every engine.
3. **core-cpp creates no threads on Windows and macOS.** Trace the IOCP paths the cache reaches, and count threads per OS.
4. **Compiled code reloads the memory base after a host call that grows memory.** Cross-engine test: a callback calls `wasm_memory_grow`, then the guest touches the new page.
5. **P11's ValueBuilder reports errors at each step, not only at finish.** Read P11's landed API.
6. **P12's PumpedExecutor has a timed wait.** It doesn't; the C layer needs its own condvar (I10).
7. **P14a can parse bare WIT function signatures.** It can't (I12).
8. **"Existing bindings work with little change".** wasmtime-py, wasmtime-go and wasmtime-dotnet mostly call `wasmtime.h`. Check their `nm -u` or source for `wasmtime_` symbols.
9. **The cost of `weak_ptr::lock`.** Task 20 measures calls; also measure accessor-heavy loops.
10. **abidw output is deterministic.** Run it with two compilers before adopting it.
11. **Upstream's valkind plans.** Check the wasm-c-api issues for v128 and exnref.
12. **P14a and P14b seam names.** Every cited name exists in the current drafts, but both plans are still in review.