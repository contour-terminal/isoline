> **2026-11-27 naming ruling:** interpreter/ → reference/, fastinterpreter/ → interpreter/, ExecutionEngine::Fast → Interpreter (P4 Task 15b).

Cross-plan from P17a Unit A pre-flight (P8 has no lane yet; carry into P8's pre-flight):
**Noted for P8** (no lane yet): with per-store `maxMemoryBytes` overrides, a guard derived from the engine's `maxMemoryBytes` (FreeBSD `Capped`) does not hold for a store that raises it. Guard mode must refuse such overrides through the R11 factory.
P14 (from core-cpp P13 T16 review, 2026-11-27): core::http::HttpClient::send() waits for the whole request upload before returning the response head — WASI 0.3 guests that await the response before finishing their body stream need the head delivered first (P13 T17 may change this; check before P14b's http tasks). firstByte timing follows wasmtime (upload counts).

## P16 (docs site) — controller rulings 2026-11-27
- One site from master with a version stamp until 1.0; whether 1.0 gets a frozen copy is an owner question at 1.0 (cost if wrong: one task then).
- P16a may deploy the 0.x site once merged, clearly marked pre-1.0.
- Two PRs (P16a now, P16b later) — same shape as P17a/P17b.
- GitHub Pages ("GitHub Actions" source) needs an admin setting on contour-terminal/isoline before P16 Task 9's deploy check — owner action.

## P16 contracts (docs site) — binding on other phases, 2026-11-27
- **P18 carry (D5 of the P16 plan):** a front commit in `scripts/check-module-exports.py` exposes `walkSurface(manifest, clang, workDirectory, dumpSizeLimitBytes, visitor)` (`visitor.onDeclaration(node, qualifiedName, header, isDefinition)`, `visitor.onUsingTarget(usingNode, targetNode)`) and keeps the dump alive as an `AstIndex` (node id → node; redeclaration chains via `previousDecl`); `collectSurface` becomes one visitor over it. P16 Task 2 (Doxygen surface) and Task 8 (docs coverage) are further visitors. P16 Task 2 also waits on P18's `fetch-tools.py` rewrite and adds a `{versionWithUnderscores}` template.
- **"Public"** = P18's module surface + the targets of `isoline::api`'s using-declarations. `isoline::text` is internal (ruling); a P18 module row for it later makes it public with no P16 edit. `src/isoline/cli/` is never API.
- **Every phase that adds a `docs/*.md` after P16a lands** (P4, P5, P7, P8, P11–P14, P17, P18 as applicable) adds its nav row in `mkdocs.yml` (or an `exclude_docs` entry with a reason) and writes its fences in P16's classes: example includes from `examples/`, command files under `docs/snippets/commands/` (checked, not run), or a block registered in `docs/generated-blocks.txt`. `mkdocs build --strict` and `docs-examples-lint` fail otherwise.
- **P8:** Task 13's replacement of `VerbRow`/`VerbOptions`/`Refusals` ports `src/isoline/cli/Reference.cpp` (P16 Task 11) in the same commit; P8 owns the `cli-exit-codes` block of `docs/cli.md` from then on (its Task 17 generator replaces P16's row in `docs/generated-blocks.txt`); `cache-doc-current`'s block is registered there with generator `-`. Until P8 lands, P16 generates `cli-exit-codes` from P10's `Refusals`.
- **P4/P15b:** the benchmark block marker is `benchmark` (`<!-- benchmark:begin -->`), as P4's `benchmark.py report` writes it. P15b owns the `benchmark`, `security-facts` (docs/security-model.md) and `tiers` (docs/platforms.md) blocks; P16 owns those pages' structure, prose and nav. P16's `owned-block-missing` rule refuses a page that loses the markers.
- **P15b:** an announcement `docs/announcements/<slug>.md` needs a `docs/news/<slug>.md` include page and nav row (P16 rule `news-unlisted`). The readiness command is `mkdocs build --strict && ctest -L docs-examples && python3 -I scripts/check-site.py --live https://contour-terminal.github.io/isoline --expect-version <v>`. The hook stamps the commit from `GITHUB_SHA`, else git, else `unknown`, so the archive check builds the site without `.git`.
- **Doc sources from other phases** (P17a's examples, P18's consumers) are registered from `tests/CMakeLists.txt` with `isoline_register_doc_source(PATH TEST [CONDITION LANE])`; a conditional row must name a `build.yml` job that runs it.
- 2026-11-27 controller: P16 plan revised (18 tasks: P16a 1–7, P16a2 8–11, P16b 12–18) after the design review; Task 2 stays in P16a, so P16a merges after P18. The lane stays unstarted — the owner scheduled P16 late (before 1.0); a scoped re-review of the revision runs when the lane opens.

## P13 → P8

- **`DescriptorStat::access == nullopt` means "cannot judge" and must be refused.** core-cpp v0.24.0 reports nullopt where it cannot read an object's access (an unreadable ACL, a Windows DACL that withholds `READ_CONTROL`, a FreeBSD/macOS `statAt` without a handle). P8's key directory and key file checks fail closed on it, exactly as on `AccessScope::Shared` or `ForeignOwner`; only `AccessScope::OwnerOnly` passes. Check through the opened handle's `stat()`, never `statAt`.
- `OpenFlags::OwnerOnly` requires `Create | Exclusive`; P8's temp-file-then-rename write uses exactly that.

## P19 contracts (C++26 reflection, annotations and contracts) — binding on other phases, 2026-11-27 (revised after the design review)
Plan: `2026-11-27-isoline-p19-reflection-and-contracts.md`. Each rule applies to a phase from the moment P19a (Tasks 1–8) is on master; a phase that lands earlier is swept by P19a's Tasks 3 and 6. Owner: contracts are ON wherever the compiler supports them, installed and packaged builds included (Q1); consumers move to C++26 when GCC, Clang, Apple Clang and MSVC all ship reflection and contracts in a released version — one consumer-floor row in `cmake/IsolineLanguageFeatures.cmake` that P19 Tasks 15 and 16 read (Q2).
- **New preconditions are written so they can become contracts.** In a `.cpp`, inside a `noexcept` function: `ISOLINE_PRECONDITION(cond)` for an entry check (the first statements, reading only parameters and `*this`; P19 Task 16 moves it into `pre`), `ISOLINE_INVARIANT(cond)` for any other, both from `<isoline/meta/Check.hpp>` (the native expansion refuses to compile in a function that may throw). In a function that may throw (one that allocates, or calls one that may throw), `Require` stays and gets a row in `scripts/contract-spelling-rows.txt` (`file | function | count | reason`). Conditions are side-effect free (they read; nothing is interned, allocated or advanced in one). Never a contract or those macros in a `.hpp`/`.def`. One condition per check, one check per line. A check stays an always-on abort; host misuse C input can reach stays an error value, never a contract.
- **Every library target that compiles those macros** calls `isoline_apply_language_features(<target>)` (P8 `isoline_cache`, P11/P12 `isoline_component`, P14 `isoline_wasi`, P17 `isoline_c`): the private include directory, C++26 + `-fcontracts` + pinned `enforce` where contracts are native, `stdc++exp` PRIVATE. No phase sets a contract semantic, `-fcontracts-definition-check` or `-fno-contracts` anywhere Isoline's targets can see it — P19's deferred configure scan refuses it, including on linked INTERFACE options.
- **No phase defines `handle_contract_violation`**, and embedders are told a throwing one is unsupported (`docs/embedding.md`).
- **Every new enum-first table is registered in `src/isoline/meta/EnumTables.def` in the same PR** (`ISOLINE_ENUM_TABLE`, `ISOLINE_SIZED_TABLE`, `ISOLINE_PREFIX_TABLE` with the reason, `ISOLINE_KEYED_TABLE` with the reason) and checked in C++23 by `meta::rowsAtEnumeratorIndex<LastX>` or `meta::sizedByEnum<LastX>` (one `inline constexpr auto LastX` sentinel per indexed enum, no `Count` enumerator). A table inside a function is checked in place by the same helper; reflection cannot reach it. The gcc-cxx26 build fails on an unregistered table and on a stale row. There is no golden to regenerate.
- **Every new namespace directly under `isoline`** (P5 `compiler`, P7 `platform`, P8 `cache`, P10 `text`/`cli`, P11 `component`, P14 `wit`/`wasi`, P17 `c`) is added to `DiscoveredNamespaces` in `src/isoline/meta/reflection/EnumTablesCheck.cpp` in the same PR; discovery recurses into nested namespaces (`detail` included), never into `testing`.
- **Tables must be reflection-checkable:** rows are namespace-scope `inline constexpr std::array` of a struct whose *first* member is the indexing enum; a table indexed by a `std::variant`'s alternatives names its alternative in a `std::string_view alternative` member, not a comment (P11; P19 Task 12); a layout table has one row per member, in member order, its field enum's enumerators named as the members with the first letter capitalized (P5's `ContextLayout` already is; P17a's `layout.def` follows the C struct's order); a C enumeration that mirrors a C++ enum has a row table naming both sides (P17); generated types carry a WIT-order descriptor `<Type>Fields` (P14's generator).
- **Annotation-readiness (P19 Task 15):** a row's text member is `std::string_view` today, but annotation values must be structural (`std::string_view` is rejected, measured on GCC 16.2.1); the switch carries text as `isoline::meta::FixedText<N>`. Do not design rows that need a non-structural value other than text.
- **P18:** `isoline::meta` is an internal namespace — add it to the `isoline` row's `INTERNAL_NAMESPACES` (P18's rebase if P19a lands first, else P19 Task 1). `src/isoline/meta/EnumRows.hpp` is installed and C++23 and the only `meta/` header an installed header may include. P19 Task 9 adds `check-module-exports.py --list` and switches `linux-gcc-cxx26` to `fetch-tools.py`'s pinned CMake/Ninja.
- **msvc-wine toolchain (P18, P17a, P19):** P18's `cmake/toolchains/windows-msvc-wine-cross.cmake` and `msvc-wine-common.cmake` are the source; P17a carries a byte-identical copy until P18 merges; P19 uses whichever reached master first and commits no copy of its own.
- **P5:** `ContextLayout`'s three tables get `ISOLINE_LAYOUT_TABLE` rows (P19 Task 10); `rowsCoverEveryMember` stays the fallback; dropping its aggregate-init `memberCount` once the reflection lane covers member identity is P5's call.
- **P17a:** natively (GCC ≥ 16.2) the contract-spelled sites report through `handle_contract_violation`, not `core::setFailHandler`, so `Preconditions_test`'s counting hook sees only `Require`-spelled sites there; a contract site that fires still terminates, so a missing C guard still fails the test. `PreconditionRows` sites are re-derived from master after P19a (lines did not move: P19a's include swaps are one-for-one). `c-api-require-reach.py`'s sink becomes a table (`core::detail::fail`); where contracts are native the test is not registered until that compiler's violation sink is measured and added (P19 Task 13). The C boundary's `noexcept` functions are natural contract sites.
- **P16:** `docs/language-features.md` (P19a) gets its nav row and P16 fence classes when P16a lands.
- **core-cpp (note only, out of P19's scope):** P13's `ErrorStatusRow`/`errorStatusTable()` is the same shape (enum-keyed rows); core-cpp may adopt the checker and the probe-table pattern in its own repository. P19 asks nothing of core-cpp: `core::Require` stays as it is (P19 D3 rejects expanding it to `contract_assert`).

**2026-11-27 (P19 Task 5 review, I5):** a throwing contract-violation handler can be caught by a `try` block or function-try-block inside a noexcept function, and execution then continues past the failed check. P17's C boundary (noexcept with a catch-all) is therefore **not** a place for contract macros: the boundary turns misuse into error values, and `ISOLINE_PRECONDITION`/`ISOLINE_INVARIANT` stay in code with no enclosing try. P19 Task 6 adds the lint row that enforces this.

**2026-11-27 (P19 Task 6 review):** P19a's contract sweep made `Store::define(nullptr)` and `ThreadPreparation(nullptr)` contracts (they aborted before and terminate now; the declarations say "checked: not null"). **P17's C boundary must check both and return error values first**, since host misuse reachable from C is an error value. The sweep also shifted lines in `binary/Encoder.cpp`, `reference/Simd.cpp`, `text/FloatLiteral.cpp` and `api/Store.cpp`, so the earlier P17a line "lines did not move: P19a's include swaps are one-for-one" no longer holds; expect mechanical conflicts there at rebase.

**2026-11-27 (P5 Task 9 review, I1; for P6 and P7):** P5's plan I8 said a two-value host return is "never a hidden-pointer return under MSVC". That is wrong for x64: MSVC x64 returns any aggregate over 8 bytes through a hidden pointer in rcx (given back in rax), and shifts the arguments by one. The return rule is now a `machine::ConventionRow` field, `aggregateResults` {SplitAcrossRegisters, HiddenPointerBeyond} with `aggregateRegisterBytes`, `resultAreaPointer` and `pointerReturned`; `assignCall()` places a whole call. **P6:** the Aapcs64 row is HiddenPointerBeyond 16 with `resultAreaPointer` x8 and `pointerReturned` No. **P7:** any stub or trampoline signature with a two-word return under Windows must take the hidden pointer, or return one word. Also from that review (I2): `FrameLayout` now carries the outgoing area (with the host shadow space) and the spill range; `checkFrame(rule, stackRule, hostRow, cost, frame)` checks call-site alignment; and `ITarget` gains `stackRule()` and `conventionRow()`.
- 2026-11-27 (P19a merged, a5df1621): Store::define, ThreadPreparation, the Engine constructor and the Extern accessors carry contracts. Every P17 C wrapper null-checks those arguments first and returns an error value; a contract abort reachable from C is a bug.

**2026-11-27 (P11 Task 15 fix 1, I1; for P5 and P9):** a component hop (a lowered import calling back into a guest) takes 4.6 KB of host stack with clang release, 5.4 KB with MSVC release, 8.2 KB GCC debug, 11.5 KB clang-asan and 15.6 KB MSVC debug (Reference engine; table and formula in isoline's docs/embedding.md: stack ≥ hops × bytes per hop + reserve). The component store's core store now nests at most `ComponentLimits::maxNestedCalls` = 80 (a LimitTable row), below the core default 100, so 80 hops fit 1 MiB with a 2× margin in release builds. **P5:** add a byte-based stack backstop through `IStackBounds`, measured with component hops (not core-only nesting), so a debug or raised-limit build traps instead of overflowing. **P9:** Contour runs component calls on a thread whose stack is sized by that formula (`maxNestedCalls` × the build's bytes per hop + reserve), never on a default 1 MiB Windows thread in a debug build.
- 2026-11-27 (P19 scope, owner): P19 is done on the roadmap after Tasks 9, 9b, 10, 11, 12 and 13. Task 14 moves into P14a's bindings task. Tasks 15 and 16 are parked triggers, dispatched when the consumer-floor table gains a compiler.
- ~~2026-11-27 owner ruling (performance): a benchmark miss against Wasmtime does not block the merge; the merge is followed by a 'tune to at least Wasmtime, ideally significantly faster' PR. arm64 follows the same rule after x86-64. (P4 against WAMR likewise; P6 arm64 after P5)~~ **Superseded** by the owner's standing rule of 2026-11-28 (match or beat the reference before merging; no tune-later PRs), applied by the controller on 2026-11-30: the bar is merge-blocking. arm64 still follows x86-64.
- 2026-11-27: the pace-cc absolute-path bug is filed as LASTRADA-Software/pace#1785; the MSVC/clang-cl crosses stay uncached until it is fixed.
- **P19 Task 13 → P17a Task 17 (2026-11-27):** the reach lint's contract-violation sink moved into P17a Task 17, which also writes scripts/c-api-require-reach.py; see the note in the P17a plan. It no longer belongs to P19.

## 2026-11-29 — Distribution and packaging (owner accepted)

Contour (and every consumer) finds an installed Isoline first, else CPM builds the pinned release tarball (SHA-256); Contour CI caches that install prefix per Isoline version + toolchain. Distributions package Isoline separately (`cmake(isoline)`); Flathub builds it as a module from the tarball; vcpkg gets an overlay port, later upstream. No vendoring, no prebuilt C++ binaries by default (C++ ABI); attested prebuilt binaries are revisited with the C API (P17).

**New Isoline task before P9 (packaging):** engine selection option (build only the engines a consumer uses); shared-library build with a versioned soname (stable from 0.9.0) + pkg-config; offline configure (`ISOLINE_FETCH_DEPS=OFF`) + optional system core-cpp (else `bundled(core-cpp)`); release tarballs with SHA-256 + GitHub attestations; a vcpkg port and a Flatpak module snippet tested in CI. Measure: Isoline's share of a Contour Release build, all engines vs interpreter-only.

**Release executables (owner, 2026-11-29):** every Isoline release, from the first one on, ships prebuilt `isoline` executables next to the source archives for the supported platforms: latest Windows, macOS, Fedora and Ubuntu, each x86-64 and arm64. Linux: one portable glibc-floor tarball per architecture, run on the latest Fedora and Ubuntu before the draft. The pre-P9 packaging task builds the first version of this release workflow; P15b Task 26 hardens it (reproducible, attested, glibc floor lint).

## 2026-11-29 — frame descriptions are code ranges (P7 Task 4 ruling)

`CompiledCode::frames` holds one `FrameDescription` per contiguous code range: one for each function body, each adapter, the trampoline, **and each out-of-line slow path** (P7 Task 4 moved the entry poll's slow path to the end of the function). P8 D8/I9's validator checks that the ranges are sorted, disjoint and cover every code byte that can be on a stack. It never assumes one range per function. P6 Task 9's arm64 frames follow the same rule.

## 2026-11-30 — P20 (Wasm 3.0 GC): asks of P5b and P12

Plan: `2026-11-30-isoline-p20-garbage-collection.md` (revised after its design review). P20a lands the interpreters; P20b the compilers on top of P5b.

**P5b must provide** (P20b Tasks 22 and 25 extend it; P5b's spelling wins):
1. Per-site stack maps: `StackMapEntry { uint32_t codeOffset; uint32_t firstSlot; uint16_t slotCount; uint16_t opaqueCount; }` over `std::vector<StackMapSlot>`, `StackMapSlot { int32_t frameOffset; SlotForm form; }`, `enum class SlotForm : uint8_t { OneWord, TwoWord }` (the two-word typed-funcref spill), in `CompiledCode::stackMaps`, sorted by code offset with total-order tie-breaks. `opaqueCount` counts the non-reference Wasm values at the site (P3's opaque-item accounting).
2. References live across a safepoint sit in spill slots, never in callee-saved registers; two operands may share a spill slot (P20's root visitor forwards a cell once, however often it is reported).
3. The CallHost and stub paths record the exit frame pointer and return address in `ExecutionState`.
4. `FrameDescription` gains the frame's spill range (`spillOffset`, `spillBytes`, frame-pointer-relative) from `FrameLayout`, so P8's loader can check every stack-map slot against it. If P5b does not, P20b Task 25 adds it.

**P12 must provide:**
- a suspended fiber's invocation keeps its `RootSourceRegistration`; a cancelled fiber unregisters;
- a resumed fiber reloads the heap base, bound and display index (the safepoint-reload set), and first completes a paused collection;
- **P20 Task 20 (fiber roots) belongs to whichever of P20a and P12 lands second.** If P20a merges first, P12 carries Task 20 as its own task; if P12 merges first, P20a runs it before its gate.

**Rules other phases inherit from P20** (from master once P20a merges):
- every null reference is stored as its hierarchy's bottom (`none`, `noextern`, `nofunc`, `noexn`); a null funcref reads back as `nofunc` at the API;
- P3's sweep rule changes: a poll that traps **pauses** the collection, and the next heap access (guest re-entry, host return into guest code, host handle use, API call) completes it; `PollSite::Sweep` becomes `PollSite::Collection` and charges no steps; GC work is charged at allocation (`PollSite::Allocation`, one step per 64 bytes);
- "no collection under a host function" ends with P20 Task 13 (host handles).

## 2026-11-30 — P21 (threads: shared memory and atomics): asks of P5, P6, P7, P11, P12 and P14

Plan: `2026-11-30-isoline-p21-threads.md` (revised after its design review). P21a lands the interpreters on master; P21b the compilers after P5–P8 (and P12 for `WaitPolicy::Suspend`). Each predecessor's spelling wins.

**P5 must provide:**
1. `Effect::Atomic`, appended after `Call`: it reads and writes memory, invalidates the shared memories' `ReadsContext` values, and is never removed, merged, or reordered across a memory effect. Its set: every atomic instruction, `wait`, `notify`, `atomic.fence`, `memory.size` on a shared memory, and, under `CompileConfig::observerPolls = ObserverPolls::Emitted`, every schedule-point poll (`PollSiteRow::schedulePoint = Yes`). An atomic's own bounds check reads the bound after its poll.
2. `memory.size` on a shared memory lowers as a seq_cst load of the length (`mov` on x86-64, `ldar` on arm64) and refreshes the cached bound.
3. The `InstanceContext` memory slot is a pointer, so P21b can point it at a P5-layout `MemoryView` embedded in the store-independent `SharedLinearMemory` (whose `bytes` is the memory's own atomic length). P21a uses no `MemoryView`.
4. `CompileConfig` gains `observerPolls`; fixed-register operands cover `cmpxchg`'s `rax` and `rep movsb`'s `rdi`/`rsi`/`rcx`.

**P6 must provide:**
1. The "no atomics" rejection of `Lse` is lifted: P21 Task 17 appends `CpuFeature::Lse` in `compiler/machine/TargetDescription.hpp`, with the arm64 probes.
2. Post-register-allocation pseudo-instructions with fixed registers, expanded after allocation, so each LL/SC loop is one pseudo with no spill between `ldaxr` and `stlxr`; and a machine-verifier hook that can refuse any instruction inside an exclusive pair.

**P7 must provide:**
1. `MemoryRequest` gains `Sharing`. A shared request is reserved once and never moved: explicit mode reserves the effective maximum plus the required tail; guard mode (memory32) reserves the index range plus the guard.
2. `IVirtualMemory` reports how many bytes it can reserve (FreeBSD's address-space cap, `RLIMIT_AS`); P21 clamps a shared memory's effective maximum to it, and to the defining store's remaining budget, at creation, and reports the clamp.
3. Every atomic memory instruction is a recorded fault site (`TargetFaultRow`), LL/SC halves included; uncommitted shared pages fault to `OutOfBoundsMemoryAccess`; `boundsStrategyFor` sees `Sharing`.
4. If P7 has merged when P21a rebases, P21a's throwaway reservation files are replaced by `IVirtualMemory` at that rebase.

**P11 must provide:** an explicit, named refusal of a shared memory as a canon option's `memory` (at component validation or instantiation), not an incidental `std::nullopt` from `HostContext::callerMemory`, which returns `std::nullopt` for shared memories from P21a on.

**P12 must provide:**
1. `api::IInterruptWake` keeps its D6 contract (wait-free, allocation-free, async-signal-safe; the `Interrupter` shares ownership). P21 adds park-wake rows on it (futex and eventfd on Linux, `SystemPipe` on other POSIX) so `interrupt()` ends a parked `wait` without slices; Windows and macOS use slices. If P21a lands first, P21 Task 8 introduces the interface in P12's spelling and P12 rebases onto it.
2. `ConcurrencyError` gains `BlockingWaitOnExecutor`: `createConcurrent` refuses `WaitPolicy::Block`. An executor store's default wait policy is `Trap` until P21b Task 19 and `Suspend` after it (master has no `StoreError` and no fallible `Store` factory, so the refusal lives here).
3. The fiber API exposes `suspendUntil(IWakeSource&)` and a cross-thread `resume` that posts to the store's `IExecutor`.

**P14 must provide:** a WASI host function called from a guest whose memory is shared refuses with a named error (at link time where the import's memory is known), never a raw span.

**Rule other phases inherit from P21** (from master once P21a merges): `MemoryInstance::bytes()` and `HostContext::callerMemory` are for unshared memories only; shared bytes are reached through `runtime/AtomicAccess.hpp` and `SharedBulk` (or `api::SharedMemory`), and a lint lists every caller. `PollSiteRow` carries `emission` and `schedulePoint` columns; a new poll site states both.

## 2026-11-30 — P5b (compiler language completion): nulls on every engine, and asks of P5, P6, P7 and P20

Plan: `2026-11-30-isoline-p05b-compiler-language-completion.md` (revised after its design review). Controller ruling on the review's Critical 3: P5b drops its two-word Ref split.

**Rule for all engines (from master once P5b-a Task 1 merges, or P20a, whichever is first):** P20's null rule now covers every value, not just heap fields. Every null is stored as its hierarchy's bottom (`NoFunc`, `NoExtern`, `NoExn`; `None` once P20 adds it) with `typeIndex` 0. That covers `ref.null t` (concrete `t` included), a defaulted local, table element or global, `table.grow`/`table.fill`, a host-supplied null (normalized on entry at the API and C boundary), and a null exception payload. The rule binds the reference interpreter, the fast interpreter (`SlotCodec`), the compiled engines, `Value` encode/decode, tables, globals and the host boundary. One table decides it: `runtime::bottomOf(HeapType)`, in P20a's spelling if P20a lands first. A reference's RefWord (`kind | heap.kind << 8 | address << 32`) is then exact, and no engine rebuilds a null from an immediate. It is visible at the API: a null funcref reads back as `nofunc`. Spec `assert_return` matching compares nulls by hierarchy and stays correct; a test pins it.

**P5 must provide** (or accept, as P5b amends it):
1. The one-word RefWord stays the compiled reference form everywhere: registers, spills, tables, globals, host scratch.
2. `RestoreInstanceContext` after every dispatched call stays, because P5b's per-module context slot relies on it. Both `Registers.hpp` pinned-register `static_assert`s gain an exemption for `InstanceContext` in the context-reload `WasmInternal` row.
3. A module with no `return_call_indirect`, `return_call_ref` or `return_call` to an import compiles to P5's exact bytes at `features = all() − {GC, Threads}`. A byte-identity test of P5's corpus holds P5b to this.
4. Performance: P5b measures against P5's like-for-like baseline (Wasmtime with `-O memory-reservation=0 -O memory-guard-size=0 -O signals-based-traps=n`). P5's own 1.74× tuning is not P5b's bar.

**P6 must provide:** x16/x17 remain encoder scratch. P5b moves an indirect tail-call target into x16 as the last instruction before `br x16`, and the machine verifier refuses any write to x16/x17 in between. "No literal pools" is amended for V128 only: one per-module pool reached with `adrp` + `ldr q`, with no literal islands. On arm64 `WasmInternal` keeps d8–d15 preserved for F32/F64, and preserves no V128.

**P7 must provide:**
1. A pop-N row in `ShadowStackRow` (CET `incssp`, GCS `gcspopm`), driven by the unwinder's *physical* frame count, which P5b keeps apart from the logical count.
2. Epilogue records for tail calls, plus "link-only" code ranges for a resized stack-argument area, under the frames-are-code-ranges rule.
3. On Windows x64, UNWIND_INFO v1 with `rex.w jmp` tail jumps (self-tail calls included) that pass P7's canonical-epilogue single-stepping test.
4. The `platform` PAC strip for the walker.

**P20 must accept** (P5b's spelling wins; P20 Task 22 adapts):
1. `StackMapEntry` counts are `uint32_t` (50'000 locals exceed `uint16_t`). Slots are a plain `std::vector<int32_t>` of one-word RefWord spill slots, so `SlotForm`/`TwoWordReference` is not needed for compiled frames. Host scratch stays `RawValueCell`.
2. Root-set slots are dedicated, never shared between operands. A spill slot *is* the root cell, and a local is written at `local.set`.
3. `FrameDescription` gains `spillOffset`/`spillBytes` in P5b-b (P20 ask 4 answered there).
4. Every `CallDispatched` return address is a mapped site. A host tail-call site is `Discarded`, with zero roots. If P20a lands first, host sites gain maps, and P5b's sweep step-count tests compare `Collection` visits and `Allocation` charges instead.
5. Whichever of P5b-c and P20b lands second owns the compiled `v128` GC field accesses.

## 2026-11-30 20:25 — P20 × P21: one refusal for not-yet-runnable proposals

P20 refuses GC constructs after validation (`UnsupportedGarbageCollection`, C detail 31); P21 refuses threads instructions before typing (`UnsupportedInstruction`, C detail 30, which collides with P20's `NonFunctionType` 30). Whichever of the two branches lands second unifies them: one proposal-keyed set, checked **after** typing so real invalidity errors still win, one error code ("unsupported construct of proposal <name>") whose kind is not `Invalid`, and unique C detail numbers.
- P5 carries: `isoline compile --dump`, `isoline run --perf-map/--jitdump` (P5 Task 18b step 4), moved to P8 by ruling 2026-12-01.
- P5 → P6 carry (2026-12-01): the x86-64 adapters' unsynchronized_pool_resource sits outside maxCompileBytes (final-review D3 remainder); fixing it changes ITarget, so P6 does it at its rebase onto P5 for both targets.

## 2026-12-04 — P21 Task 10 → P17b: the `isoline_shared_memory_*` hook list

P21a Task 10 lands the C++ surface (`api::SharedMemory`, `Imports::define(module, name, SharedMemory)`,
`Instance::sharedMemory(name)`, `Memory::sharing()`, `StoreOptions::waitPolicy`/`waitEnvironment`,
`EngineConfig::waitInterruptSlice`) and the C error rows only (`MemoryAccessError::SharedMemory`/`Unaligned`,
`InvalidSharedMemory`, `SharedMemoryError` → `ISOLINE_ERROR_INVALID_ARGUMENT` / `ALLOCATION_FAILURE`; the four
threads traps travel as `ISOLINE_ERROR_CALL` + `isoline_error_trap`, `CApi.trapRowsMirrorThreads`). P17b adds the
C surface, mirroring `wasmtime_sharedmemory_*` (Wasmtime 50.0.3 `wasmtime/sharedmemory.h`), each a thin
boundary over the C++ call named:

| C function (P17b) | Wasmtime counterpart | C++ |
|---|---|---|
| `isoline_memorytype_new_shared(limits, addressBits, pageSizeLog2, out)` or a `shared` argument to `isoline_memorytype_new` | `wasmtime_memorytype_new(…, shared, …)` | `MemoryType::sharing` |
| `isoline_memorytype_is_shared(type)` | `wasmtime_memorytype_isshared` | `MemoryType::sharing` |
| `isoline_shared_memory_new(engine, type, options, out)` | `wasmtime_sharedmemory_new` | `SharedMemory::create` |
| `isoline_shared_memory_clone` / `_delete` | `wasmtime_sharedmemory_clone` / `_delete` | copy / destroy |
| `isoline_shared_memory_type(memory)` | `wasmtime_sharedmemory_type` | `SharedMemory::type` |
| `isoline_shared_memory_data_size(memory)` | `wasmtime_sharedmemory_data_size` | `sizeBytes` |
| `isoline_shared_memory_effective_maximum_pages(memory)` | none (Isoline's D4 clamp) | `effectiveMaximumPages` |
| `isoline_shared_memory_grow(memory, delta, out_old)` | `wasmtime_sharedmemory_grow` | `grow` |
| `isoline_shared_memory_read` / `_write(memory, offset, bytes, length)` | none (Wasmtime hands out `wasmtime_sharedmemory_data`, a raw pointer; Isoline never does, D5) | `read` / `write` |
| `isoline_shared_memory_atomic_load{8,16,32,64}` / `_store{…}` | none | `atomicLoad<T>` / `atomicStore<T>` |
| `isoline_shared_memory_notify(memory, offset, count, out_woken)` | none | `notify` |
| `isoline_imports_define_shared_memory(imports, module, name, memory)` / an extern kind for it | `WASMTIME_EXTERN_SHAREDMEMORY` | `Imports::define` |
| `isoline_instance_shared_memory(instance, name, out)` | `wasmtime_instance_export_get` (sharedmemory kind) | `Instance::sharedMemory` |
| `isoline_store_options_set_wait_policy`, `_set_wait_environment` | none | `StoreOptions::waitPolicy`, `waitEnvironment` |
| `isoline_engine_config_set_wait_interrupt_slice` | none | `EngineConfig::waitInterruptSlice` |
| `isoline_memory_is_shared(memory)` | none | `Memory::sharing` |

The enum mirrors these need (`isoline_wait_policy_t`, a sharing constant) go into `c/detail/EnumRows.hpp` with
the functions, so no C constant exists before a function takes it.
