# Isoline P19: C++26 Reflection, Annotations and Contracts, with a Fallback — Implementation Plan

> **2026-11-27 naming ruling:** interpreter/ → reference/, fastinterpreter/ → interpreter/, ExecutionEngine::Fast → Interpreter (P4 Task 15b).

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Compilers that support C++26 reflection (P2996), annotations (P3394) and contracts (P2900) use them: reflection checks Isoline's hand-maintained tables more strongly than C++23 can, and contracts carry the preconditions they can carry safely. Every other compiler builds the same library through a fallback. Installed and packaged builds included (owner, Q1), no check is weaker on either path.

**Architecture:**
- **One probe table.** `cmake/IsolineLanguageFeatures.cmake` has one row per (feature, compiler), each with a minimum version and a `try_compile` probe. It selects `native` or `fallback` per feature, and the CMake-selected files behind the `isoline::meta` seam follow that choice.
- **Reflection only adds `static_assert`s.** They run in compile-only translation units. The sources of truth (the tables and `Opcodes.def`) stay in a form every compiler reads, and no shipped value is computed by reflection, so the object code is the same on both paths.
- **Contracts sit in implementation files, and only inside `noexcept` functions.** Two private macros expand to `contract_assert` (native) or `core::Require` (fallback). The native expansion first proves at compile time that the enclosing function is `noexcept`, so a throwing violation handler terminates exactly where `Require` aborts. Sites in functions that may throw stay `Require` on every path, listed as lint rows.
- **The semantic is pinned to `enforce`.** A deferred configure scan refuses any other semantic, in Isoline's options and those of everything it links. Installed headers stay C++23.
- **The switch.** One consumer-floor data row lists, per compiler, the first released version with reflection and contracts. Two final, trigger-gated tasks read it, then make annotations the source, move preconditions into `pre`, and delete the fallback.

**Tech Stack:**
- C++23 everywhere. C++26 on native paths: GCC ≥ 16.2 with `-std=c++26 -freflection` and `-fcontracts`.
- CMake ≥ 3.25: `try_compile`, `cmake_language(DEFER)`, script-mode tests.
- Catch2 v3.
- Python 3 (`-I`) for one lint.
- The `gcc:16.2.0` container, pinned by digest.
- core-cpp, vendored and unchanged.

**Spec:** the owner's request (2026-11-27): *"Prepare for compile-time reflection and annotations in a way that supporting compilers will be using these language features, while others have the fallback"*, widened the same day: *"I also very much care about C++26 Contracts."*
- Owner answers (2026-11-27): Q1, contracts ON wherever supported, installed builds included; Q2, consumers move to C++26 when GCC, Clang, Apple Clang and MSVC all ship reflection and contracts in a released version.
- Spec: `/home/christianparpart/projects/contour/docs/superpowers/specs/2026-11-25-cpp-wasm-runtime-design.md` §6.
- Binding: the P19 row of `2026-11-25-isoline-roadmap.md` and "P19 contracts" in `2026-11-25-isoline-roadmap-crossplan-notes.md`.
- Rules: `/home/christianparpart/projects/isoline-p03/AGENT.md`, `isoline-brief-checklist.md`.
- Design review: `2026-11-27-isoline-p19-review.md`, resolved at the end of this file.

> **2026-11-27 owner ruling (scope):** P19 counts as done on the roadmap once Tasks 9, 9b, 10, 11, 12 and 13 have landed. Task 14 moves into P14 (its bindings task carries the reflection check). Tasks 15 and 16 stay parked as trigger tasks. A CI canary row (Task 8's GCC 16 lane plus the consumer-floor table) reports when another compiler gains reflection or contracts, and that is when they are dispatched.

## Measured on GCC 16.2.1 20260819 (Fedora) and Clang 22.1.8, 2026-11-27

These probes ran in the session scratchpad. They used master `b50de78`'s tree, read through `git archive` and `git show b50de78:` (the `isoline-p03` checkout is on a stale branch). No repository was touched.

**Reflection and annotations**

| Fact | Consequence |
|---|---|
| `-std=c++26 -freflection` defines `__cpp_impl_reflection` and `__cpp_lib_reflection` 202603L, `__cpp_expansion_statements` 202506L and `__cpp_lib_define_static` 202506L. Everything Part A uses works: `^^`, splices, `enumerators_of`, `identifier_of`, `display_string_of`, `define_static_array`, `define_static_string`, `nonstatic_data_members_of`, `offset_of`, `type_of`, `members_of(^^namespace)` (variables included), `template_of`, `template_arguments_of`, `is_scoped_enum_type`, `constant_of`, `extract`, `is_noexcept`, `access_context::current().scope()`, `template for`, and `std::meta::exception` in `consteval` | — |
| `#include <meta>` compiles without `-freflection`; `__cpp_annotations` and `__cpp_impl_annotations` are undefined although annotations work | probes compile an expression, never test a macro or a header |
| An annotation value must be structural. A `std::string_view` member is rejected; a `FixedText<N>` holding `char data[N]` works (`[[=FixedText{"beta"}]]`, read back through `[:constant_of(a):].view()`) | Task 7 |
| Under `-std=c++23`, `[[=x]]` is a `-Wc++26-extensions` warning, so an error under `-Werror`; `pre(...)` is an error | the C++23 header check catches both |
| `template for` over a `consteval` local needs `static constexpr`. `std::format` and `std::to_string` are not constexpr; a concatenated `std::string` works as a `static_assert` message | Task 3's helpers |
| Reflection needs no runtime library. A reflection TU over master's headers: 16 enum-first tables discovered and 471 opcode identifiers checked, in 1.16 s and 345 MB, against 0.49 s and 199 MB for the C++23 parse | cost accepted |
| 470 of 471 `Opcodes.def` names are the PascalCase of their mnemonic; the exception is `SelectTyped` for `select_t` | Task 4 |

**Contracts**

| Fact | Consequence |
|---|---|
| `-fcontracts` needs `-std=c++26`. `__cpp_contracts` and `__cpp_lib_contracts` are 202502L. The default semantic is `enforce`. The report is two lines: `contract violation in function <sig> at <file>:<line>: <cond>`, then `[assertion_kind: assert, semantic: enforce, mode: predicate_false, terminating: yes]`. It ends with SIGABRT | the native report row |
| `quick_enforce` gives SIGABRT with no report. `observe` continues. `ignore` skips. `-fcontracts-definition-check=off` silences a `pre` on a definition (exit 0), not a body `contract_assert`. `-fcontracts-client-check=none` does not silence `contract_assert` | the refused-spellings rows (D6) |
| **A throwing `handle_contract_violation` lets a caller catch and continue past the check in a function that may throw; inside a `noexcept` function it terminates** | C1: contracts only in `noexcept` functions (D3) |
| `static_assert(std::meta::is_noexcept(std::meta::access_context::current().scope()))` before `contract_assert` compiles in noexcept functions, members, constructors, lambdas and templates, and fails in a throwing function | the native macro proves D3 at compile time; contracts native needs reflection native |
| **On master, 10 of the 65 `Require` sites in `.cpp` files are in `noexcept` functions:** `api/Engine.cpp:28,34`, `api/Extern.cpp:21,32,38`, `api/Store.cpp:293,563`, `reference/Simd.cpp:1091` and `runtime/Store.cpp:618,761`. The other 55 are in functions that may throw (most allocate) | Tasks 5 and 6: 10 contract sites, 55 `Require` rows |
| P2900 makes a predicate see `*this` and locals as const: ReferenceInterpreter.cpp:494's non-const `instance()` call is rejected. A `contract_assert` in a lambda does not implicitly capture (TypeCanon.cpp:27 is rejected) | the compiler enforces half of I2; both sites are throwing anyway |
| Without `-fcontracts` at link, or `-lstdc++exp`, the link fails with `undefined reference to handle_contract_violation`. `-lstdc++exp` alone fixes it | `stdc++exp`, linked PRIVATE (M9) |
| A macro-wrapped `contract_assert(cond)` reports `cond` as written at the use site, with the use site's line | the canary's `${check}` regexes carry over unchanged |
| **Mixed semantics:** an inline header function compiled `ignore` in one TU and `enforce` in another keeps the linker's pick; the `ignore` copy won (exit 0) | no contract in any installed or inline header |
| `pre` on a non-inline declaration is evaluated in the callee's TU: a library compiled `enforce` aborts under a caller compiled `ignore`, but not the reverse | Task 16 |
| A violation in constant evaluation is diagnosed in a `constexpr` initializer but not inside `static_assert(g(3) == 3)` | contracts never replace a `static_assert` |

**Tooling and CI**

| Fact | Consequence |
|---|---|
| `-freflection -fcontracts` combine. clang-format 22 keeps all the syntax valid; it formats an annotation as `X[[= Doc { 1 }]]` | one native lane, no format exception |
| Clang 22.1.8 has neither flag. The `gcc:16.2.0` multi-arch index digest is `sha256:b560ecf8f694944afa8137ba7462a73f75bb799880535fcd7e0dfc890ba8b27a` (created 2026-11-24, Debian trixie) | Task 8 |

## Global Constraints

- **Workspace:**
  - Repository `contour-terminal/isoline`, worktree `~/projects/isoline-p19`, branch `feature/cxx26-language-features` from `origin/master` (`b50de78` or later).
  - Every `file:line` here is b50de78's. Re-derive them with `git show <base>:<path>` if master moved.
  - Rebase, never merge; fetch and rebase before every push. Never push to master. This plan is local and untracked.
- **Installed headers stay C++23 on every compiler.** No reflection syntax, annotation, `pre`, `post`, `contract_assert`, `ISOLINE_PRECONDITION` or `ISOLINE_INVARIANT` in any `.hpp` of `isoline_core`'s `HEADER_SET`. Installed headers include nothing under `meta/` except `meta/EnumRows.hpp`. `isoline_public_headers_cxx23` (Task 2) and the Task 6 lint prove both until Task 15/16's trigger.
- **The source of truth stays where every compiler reads it:** table rows, `EnumTables.def`, `Opcodes.def`. Reflection only adds `static_assert`s (D2).
- **Platform and compiler differences live in CMake-selected files or data rows, never `#ifdef` in logic.** The probe table decides, and CMake adds the files. The only generated file is a one-line forwarder (D4).
- **Options:** `ISOLINE_REFLECTION`, `ISOLINE_ANNOTATIONS` and `ISOLINE_CONTRACTS`.
  - Each is a STRING `AUTO|ON|OFF`, default `AUTO`, which turns a feature on wherever a measured row and its probe pass, installed and packaged builds included (Q1).
  - `ON` fails configure when no row or probe passes.
  - `OFF` forces the fallback.
  - `annotations` and `contracts` require reflection native.
- **Contracts never weaken a check.**
  - A conversion changes a precondition's spelling, never whether it is checked or what it refuses.
  - A check stays an always-on abort, and host misuse that C input reaches stays an error value (P17's rule).
  - `contract_assert` appears only in `noexcept` functions (D3).
  - Conditions are side-effect free (D3).
  - The semantic is `enforce` on every build, and the deferred scan refuses anything else (D6). This holds for any build of Isoline, consumers' included.
- **Equivalence:**
  - The reflection path changes no object code.
  - On both paths every check terminates where `Require` aborts, proven by the 16 canary cases and a throwing-handler canary.
  - The two report channels are a documented difference (D7), not an equivalence.
- **Zero warnings** (`-Werror`, `/W4 /WX`) on every lane, native TUs included. No `#pragma` mutes, no `NOLINT`. clang-tidy never sees a native TU, because only GCC compiles them; the fallback TUs are tidied on the Clang lanes.
- **Data-driven:** these are all table rows:
  - the feature, semantic, refused-spelling, report and consumer-floor rows;
  - registry rows, discovered namespaces and opcode name exceptions;
  - throwing-site rows, lint rules and CI matrix columns.

  Adding a compiler, feature, table, namespace or lane means adding a row.
- **Names, spelled out (owner):** `isoline_apply_language_features`, `gcc-cxx26`, `gcc-fallback`, `EnumTables.def`. Headers are `.hpp` with `#pragma once`; every new declaration has a Doxygen `///` comment.
- **Gates (owner, 2026-11-26):**
  - **Every task:** the full `clang-asan` suite, clang-tidy in the build, `/usr/bin/clang-format` (22) and `editorconfig-checker`.
  - **From Task 2 on:** also the full `gcc-cxx26` (local `/usr/bin/g++` 16.2.1) and `gcc-fallback` suites. `gcc-fallback` is the local stand-in for CI's GCC 14 lane.
  - **Tasks 3, 5 and 8:** `gcc-debug` and `clang-coverage`. The local `gcc-debug` is `AUTO`, so it resolves to native.
  - **Tasks 1, 4, 7 and 8:** `msvc-wine` (real `cl.exe`, /W4 /WX) and `clangcl-cross-debug`.
  - **The msvc-wine toolchain (I7):**
    - Its source is P18's `cmake/toolchains/windows-msvc-wine-cross.cmake` and `msvc-wine-common.cmake`, and P17a carries a byte-identical copy until P18 merges.
    - P19 uses whichever has reached master first.
    - If neither has when a gate runs, configure with `-DCMAKE_TOOLCHAIN_FILE=~/projects/isoline-p18/cmake/toolchains/windows-msvc-wine-cross.cmake`, uncommitted.
    - P19 never commits a third copy.
  - No qemu lane.
- Build (niced, serialized): `unset CONTOUR_PANE CONTOUR_DAEMON CONTOUR_MUX; flock -o ~/.cache/isoline-build.lock nice -n 19 ionice -c 3 cmake --build --preset <p> -j4`.
- Checklist `isoline-brief-checklist.md` applies.
  - **Break every check, refusal and probe once on purpose and report the mutation.**
  - Include what you use. No `std::jthread`, no `| std::ranges::to`, no `std::views::enumerate`. Range-based loops only, `consteval` included.
  - Scratch files go under the worktree's `out/` or `.superpowers/`.
- **CI:**
  - `build.yml` runs on master pushes, PRs and `workflow_dispatch`. Dispatch with `gh workflow run build.yml --ref feature/cxx26-language-features`.
  - **"Required"** means no `continue-on-error` and the merge-when-green rule. The repository has no branch protection to enforce it.
- Commits use Conventional Commits and end with `Signed-off-by: Christian Parpart <christian@parpart.family>`, with no other trailers. A pre-existing fix is its own front commit.

## Decisions

Each one names what it rejected.

- **D1 One probe table; rows per compiler; detection by compiling.**
  - **Feature rows** have the columns `feature compilerId minimumVersion standard flags linkLibraries requires probe`.
    - The contracts row's flags include `-fcontract-evaluation-semantic=enforce`, so the probe tests the semantic Isoline uses.
    - A probe that passes on a compiler without a row, or below the row's minimum, resolves to `fallback` with the reason "measure <compilerId> <version> and add its row". This is because every flag, library and report format is that compiler's data (I5).
  - **The consumer-floor table** (Q2): `compilerId firstReleaseWithReflectionAndContracts`. The rows are GNU `16.2`, Clang empty, AppleClang empty and MSVC empty. Tasks 15 and 16 trigger when no row is empty. Configure prints `[isoline] C++26 consumer floor: pending Clang, AppleClang, MSVC`.
  - *Rejected:* `__cpp_annotations` (undefined), header presence (`<meta>` compiles without the flag), inline probe strings, and a compiler-blind AUTO.
- **D2 Reflection verifies; it adds `static_assert`s only, until the switch.**
  - **What C++23 cannot check, and these add:**
    - that each `LastX` really is the last enumerator, with values dense from 0;
    - that every enum-first table is registered, and no registry row is stale;
    - that `Opcode` holds exactly `Opcodes.def`'s enumerators by name;
    - later: layout member coverage (P5), variant rows by alternative (P11), C enum mirrors and C struct members (P17), generated bindings (P14).
  - *Rejected:*
    - **Deriving shipped values.** That would mean two producers per value.
    - **A golden dump as an equivalence proof (I3).** Both dumps read the same rows through one registry, so they cannot diverge; the claim is dropped. A dump returns once, in Task 15 Step 1, as the before/after proof of the switch, where the two sides really have different sources.
- **D3 Contracts: option (a), narrowed. Body assertions in `noexcept` functions of implementation files, through two private macros; no `pre`/`post` before the switch.**
  - **The macros.** `<isoline/meta/Check.hpp>` is private and never installed, and it includes `<core/Assert.hpp>` itself. It defines `ISOLINE_PRECONDITION(cond)` (entry: the first statements, reading only parameters and `*this`) and `ISOLINE_INVARIANT(cond)` (elsewhere).
  - **Native expansion:** `do { static_assert(std::meta::is_noexcept(std::meta::access_context::current().scope()), "ISOLINE_PRECONDITION/ISOLINE_INVARIANT need a noexcept function: keep Require and add a throwing-site row"); contract_assert(cond); } while (0)`.
  - **Fallback expansion:** `Require(cond)`.
  - **Why `noexcept` only (C1):** a violation handler the embedder installs, which is one per program, may throw. Inside a `noexcept` function its exception terminates exactly where `core::detail::fail` (itself `noexcept`) aborts. Elsewhere it would let a caller continue (measured). Isoline cannot forbid a throwing handler, so it confines contracts to where one cannot matter. `docs/embedding.md` says a throwing handler is unsupported.
  - **Sites in functions that may throw keep `Require` on every path.** Each is listed as a row of `scripts/contract-spelling-rows.txt` (`file | function | count | reason`). The native build is the oracle: the static_assert names every site in a throwing function.
  - **Side-effect-free conditions (I2).** A condition only reads, so `ignore` (were it ever reached), repetition or omission changes nothing.
    - The compiler enforces half natively: a predicate sees `*this` and locals as const.
    - The rest is a review step.
    - Instantiate.cpp:198's `_store.internType(...)`, the only interning on that path, is hoisted into a local before its `Require` (Task 6's front commit).
  - **Why (a):** every contract compiles under Isoline's own flags, so the mixed-semantics hazard cannot reach it. The fallback is exactly today's `Require`.
  - **Why no `pre` yet:** an installed declaration must parse as C++23, and a fallback `pre` would expand to nothing.
  - *Rejected (b), a macro spelling `pre(...)` in public headers:*
    - P18 D5 refuses macros in public headers.
    - The embedder's TU would decide the expansion, so first declarations would differ across TUs (ill-formed NDR).
    - The fallback drops the check.
  - *Rejected (c), `core::Require` becoming `contract_assert`:*
    - It expands in 15 installed inline headers, where the embedder's semantic would decide (measured).
    - It changes every core-cpp consumer.
    - It would also need a `noexcept` guarantee core-cpp cannot give from a macro. Nothing is asked of core-cpp.
- **D4 The seam.**
  - **`src/isoline/meta/`** holds the C++23 pieces:
    - `EnumRows.hpp` and `FixedText.hpp`, installed (C++23, header-checked; final fix wave, C2: module isoline's surface is `isoline_core`'s header set, so every header it reaches is installed, `binary/OpcodeNames.hpp` and `runtime/ValueCheckTables.hpp` too);
    - `EnumTables.def`, private.
  - Nothing under `meta/contracts/`, `meta/fallback/` or `meta/reflection/` is installed.
  - **`meta/reflection/`** holds the reflection native files.
  - **`meta/contracts/Check.hpp`** is the contracts native header, and **`meta/fallback/contracts/Check.hpp`** the fallback.
  - **Selection:**
    - Reflection is selected by `target_sources`, and its check targets exist only with `ISOLINE_TESTING` (M5).
    - Contracts are selected by a generated one-line forwarder, `${PROJECT_BINARY_DIR}/private/isoline/meta/Check.hpp`, on a PRIVATE include directory outside the `FILE_SET`'s `BASE_DIRS`.
  - `isoline_test`'s glob excludes `/meta/reflection/`, as it excludes `/posix/` (M1).
  - `isoline::meta` is internal for P18's lint.
  - *Rejected:* two same-named headers on alternative include paths, and `#if __cpp_contracts`.
- **D5 What the canary proves, per case.**
  - **A `spelling` column.** `RequireCanaryCases.def` gains a third column, `contract` or `require`, filled by measuring which macro the case's site uses. Report rows `(compilerId, path, spelling) → prefix, suffix` give each case its PASS regex. Natively, 13 cases are expected `contract` (Engine.cpp:28 and Extern.cpp:21,32,38, reached through the accessors and `Imports::define`), and 3 `require` (Imports.cpp:107,119).
  - **A throwing-handler canary.** `isoline_require_canary_throwing_handler` is the canary plus `tests/canary/ThrowingHandler.cpp`, whose `handle_contract_violation` prints `throwing-handler: <comment>` and throws. It runs each `contract` case inside `try { … } catch (...) { puts("the check let the call through (the handler's exception was caught)"); }`. PASS is `throwing-handler: ${check}`, and FAIL is "the check let the call through". It runs on native lanes only.
- **D6 The semantic is pinned `enforce`, and anything else is refused wherever it comes from (I1).**
  - **Semantic rows** (per `compilerId`):

    | Semantic | Verdict | Reason |
    |---|---|---|
    | `enforce` | selected | reports the condition, then terminates |
    | `quick_enforce` | not offered | no report: no canary can tell which check fired |
    | `observe` | refused | continues past a violated precondition |
    | `ignore` | refused | does not evaluate the check |

  - **Refused-spelling rows** (GNU): `-fcontract-evaluation-semantic=(ignore|observe|quick_enforce)`; `-fcontracts-definition-check=off` (it silences a definition's `pre`, as measured; it matters from Task 16, and is refused now so no build depends on it); `-fno-contracts` (a clearer message than the compile error).
  - **`isoline_apply_language_features()`** adds the semantic flag as its last PRIVATE option. That is not last on the command line, because linked INTERFACE options and later `target_compile_options` follow it.
  - **The guarantee is the deferred scan.** `cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR} CALL isoline_refuse_contract_overrides)` runs after the whole project has configured, Isoline as a subproject included. It scans `CMAKE_CXX_FLAGS`, `CMAKE_CXX_FLAGS_<CONFIG>`, `COMPILE_OPTIONS` of each contracts target and of its directories, and `INTERFACE_COMPILE_OPTIONS` of every target in its `LINK_LIBRARIES` closure, `core::base` included. Generator expressions are matched as text, conservatively. Any refused spelling is a `FATAL_ERROR` naming the target or variable and the row's reason.
  - Isoline defines no `handle_contract_violation`.
- **D7 Two report channels natively (I6), documented, not hidden.**
  - On a native-contracts build, the 10 contract sites report through `handle_contract_violation` (GCC's default prints to stderr), then terminate.
  - The 55 throwing-site and 15 header `Require`s still report through `core::setFailHandler`.
  - An embedder's fail handler therefore no longer sees the contract sites on GCC ≥ 16.2. `docs/embedding.md` and `docs/language-features.md` say so.
  - `Contract_test.cpp`'s `FailedChecks` comment (b50de78:1351) names the split.
  - P17a's counting hook sees only `Require`-spelled sites natively. A contract site that fires still terminates, so a missing C guard still fails its test (cross-plan line).
- **D8 A native-contracts target compiles as C++26 and links `stdc++exp` PRIVATE (M9).**
  - Its `target_compile_features(PUBLIC cxx_std_23)` stays.
  - A static library's PRIVATE link items reach consumers as `$<LINK_ONLY:…>`, so installed packages carry it without leaking it into the compile interface.
  - Tests and header-only consumers stay C++23.
- **D9 The CI lane follows P18's container pattern.**
  - Job `linux-gcc-cxx26` uses the digest-pinned `gcc:16.2.0` and a matrix with the columns `preset`, `compiler`, `cmake` and `ninja`.
  - The tools come from trixie's apt (`cmake: apt`) until P18's pinned archives are on master; Task 9 switches it.
  - It is a required job (no `continue-on-error`; merge-when-green).
- **D10 Two switches, one floor row.** Task 15 (reflection and annotations) and Task 16 (contracts) both read the consumer-floor table. Task 16 also needs the contracts runtime out of `libstdc++exp`.
- **D11 core-cpp is out of scope.** P13's `ErrorStatusRow` is a cross-plan note.

## File structure

```
cmake/IsolineLanguageFeatures.cmake        feature/semantic/refused-spelling/report/consumer-floor rows, the decision function,
                                             isoline_apply_language_features(), isoline_add_reflection_check(), the deferred scan
cmake/probes/reflection.cpp, annotations.cpp, contracts.cpp
src/isoline/meta/EnumRows.hpp (installed), EnumRows_test.cpp, EnumTables.def, FixedText.hpp (installed), FixedText_test.cpp
src/isoline/meta/contracts/Check.hpp, src/isoline/meta/fallback/contracts/Check.hpp
src/isoline/meta/reflection/EnumReflection.hpp, EnumReflection_test.cpp, EnumTablesCheck.cpp, OpcodesCheck.cpp,
                            AnnotatedRows.hpp, AnnotatedRows_test.cpp
src/isoline/binary/OpcodeNames.hpp, OpcodeNames_test.cpp, DecoderTables.hpp; src/isoline/runtime/ValueCheckTables.hpp
scripts/check-contract-spelling.py (+ _test.py, testdata/contract-spelling/<case>/), scripts/contract-spelling-rows.txt
tests/cmake/language-features_test.cmake, tests/cmake/contract-override/ (parent-project fixture)
tests/canary/ThrowingHandler.cpp; RequireCanaryCases.def (+ spelling column)
docs/language-features.md; docs/embedding.md (handler and channels)
CMakePresets.json (+ gcc-cxx26, gcc-fallback); .github/workflows/build.yml (+ linux-gcc-cxx26)
```

## Review Focus

1. **A throwing violation handler in a consumer program** (Q1 puts contracts in consumers' builds). Expected: termination at every contract site; no site in a throwing function uses a contract. Pinned by the native macro's `static_assert` and D5's throwing-handler canary (Task 5).
2. **A parent project overriding the semantic.** For example `-fcontract-evaluation-semantic=ignore` on its own `core::base`, in `CMAKE_CXX_FLAGS`, or in a later `target_compile_options` on `isoline_core`. Expected: a configure `FATAL_ERROR` naming the source. Pinned by Task 5's `contract-override` fixture rows.
3. **The native lane silently falling back** after a GCC update, or AUTO going native on an unmeasured compiler. Expected: `gcc-cxx26` sets `ON`, so FATAL; an unmeasured compiler resolves to fallback with "measure …". Pinned by Task 2's rows and Task 8's run.
4. **An unregistered table or an unclassified namespace** from a later phase. Expected: the `gcc-cxx26` build fails naming it. Pinned by Task 3's mutations; the cross-plan block makes it each phase's duty.
5. **A C++26 construct leaking into an installed header** through a helper. Expected: `isoline_public_headers_cxx23` or the lint fails. Pinned by Tasks 2 and 6.

---

## Part A: P19a, now (branch `feature/cxx26-language-features`, from master)

### Task 1: One C++23 checker for enum-indexed tables, every existing check on it, and the missing checks

**Files:**
- Create: `src/isoline/meta/EnumRows.hpp`, `src/isoline/meta/EnumRows_test.cpp`
- **Front commit 1** (missing checks):
  - `binary/BranchHints.hpp`: `LastCustomErrorCode` and the size half for CustomErrorTable.
  - `binary/Decoder.cpp`: the size half for ExternKinds against `LastExternKind`.
  - `validate/ValidationError.hpp`: `NumberNames` moves from `typeText`'s body to namespace scope beside `AbstractHeapTypeNames` (b50de78:269), with a check of one entry per `ValueKind` through `V128`.
- **Front commit 2** (sentinels): `LastAbstractHeapType` (`binary/Types.hpp`), `LastRefKind` (`runtime/Value.hpp`), `LastHeapRank` (`validate/Subtyping.hpp`), `LastVectorShape` (`binary/MemoryAccess.hpp`), `LastSimdShape` (`reference/Simd.hpp`), and `LastOpcode = static_cast<Opcode>(OpcodeCount - 1)` (`binary/Opcode.hpp`). In C++23 `LastOpcode` is a tautology; its consumer is Task 3's last-enumerator check, where it is not one.
- **Conversion**, each `static_assert` keeping its message:
  - `Features.hpp`, `binary/DecodeError.hpp`, `binary/Opcode.hpp` (SignatureTable), `binary/Opcode.cpp` (OpcodeTable) and `binary/MemoryAccess.hpp`;
  - `runtime/Trap.hpp`, `runtime/Limits.hpp` (two tables), `runtime/Interrupt.hpp` and `runtime/Instantiate.hpp`;
  - `validate/ValidationError.hpp`, `validate/Subtyping.hpp`, `runtime/ValueCheck.cpp`, `runtime/Store.cpp` (`Usages`) and `reference/Simd.cpp` (Evaluator);
  - `src/isoline/CMakeLists.txt` (FILE_SET += `meta/EnumRows.hpp`).

**Interfaces:**
- Produces:
```cpp
namespace isoline::meta
{
/// Whether @p rows hold one row per enumerator of decltype(Last), 0 through @p Last, each at its enumerator's index.
/// @param rows The table. @param key The member naming each row's enumerator.
/// @return Whether every row is in place and none is missing or extra.
template <auto Last, typename Row, std::size_t Count>
[[nodiscard]] consteval bool rowsAtEnumeratorIndex(std::array<Row, Count> const& rows, decltype(Last) Row::*key) noexcept;
/// Whether a table of @p count entries has one entry per enumerator 0 through @p Last.
template <auto Last> [[nodiscard]] consteval bool sizedByEnum(std::size_t count) noexcept;
}
```
- [ ] **Step 1: Failing tests** (`EnumRows_test.cpp`, label `unit`). The fixture is `enum class Fixture : uint8_t { A, B, C }` with `LastFixture = C`, and rows `{ Fixture code; int payload; }`: `EnumRows.acceptsRowsInOrder`, `refusesSwappedRows`, `refusesAMissingLastRow`, `refusesAnExtraRow` and `sizedByEnum`. Each is a `STATIC_REQUIRE` or `STATIC_REQUIRE_FALSE`.
- [ ] **Step 2: Run** `out/clang-asan/src/isoline/isoline_test "EnumRows.*"` → FAIL.
- [ ] **Step 3: Implement** the front commits, then the helper and the conversion. If P18 is on master, add `isoline::meta` to the `isoline` row's `INTERNAL_NAMESPACES`.
- [ ] **Step 4: Run** → PASS. Mutations:
  - swap two TrapTable rows → its message;
  - drop the helper's size half → `refusesAMissingLastRow` fails;
  - delete CustomErrorTable's last row, or a `NumberNames` entry → the new check fails.

  **Gate:** `clang-asan`, `gcc-debug`, `clang-coverage`, `msvc-wine` and `clangcl-cross-debug`.
- [ ] **Step 5: Commit** `fix: check the enum tables that had no or only half a check`, then `refactor: name the last enumerator of every enum a table is indexed by`, then `refactor(meta): one checker for the tables indexed by an enum`.

---

### Task 2: The probe table, the options, the consumer floor, the presets and the C++23 header check

**Files:**
- Create: `cmake/IsolineLanguageFeatures.cmake`, `cmake/probes/{reflection,annotations,contracts}.cpp`, `tests/cmake/language-features_test.cmake`, `docs/language-features.md`
- Modify: `cmake/IsolineOptions.cmake`, `CMakeLists.txt` (`include(IsolineLanguageFeatures)` after `IsolinePedantic`), `src/isoline/CMakeLists.txt`, `tests/CMakeLists.txt`, `CMakePresets.json`

**Interfaces:**
- Produces:
```cmake
# Feature rows: feature     compilerId minimumVersion standard flags                                          linkLibraries requires   probe
#               reflection  GNU        16.2           26       -freflection                                   ""            ""         cmake/probes/reflection.cpp
#               annotations GNU        16.2           26       -freflection                                   ""            reflection cmake/probes/annotations.cpp
#               contracts   GNU        16.2           26       -freflection;-fcontracts;-fcontract-evaluation-semantic=enforce
#                                                                                                             stdc++exp     reflection cmake/probes/contracts.cpp
# Consumer-floor rows (Q2): compilerId firstReleaseWithReflectionAndContracts — GNU 16.2; Clang ""; AppleClang ""; MSVC ""
isoline_language_feature_decision(<optionValue> <hasRow> <versionMeetsRow> <probePassed> <requirementNative> OUT_PATH OUT_REASON)
# Results (INTERNAL cache): ISOLINE_<FEATURE>_PATH = native | fallback; one status line per feature, one for the floor.
```
  - **Probes**, which use what Part A uses:
    - reflection: `enumerators_of` into a `static constexpr` `define_static_array` iterated by `template for`; `identifier_of`; `members_of` over a namespace; `offset_of`; `is_noexcept(access_context::current().scope())`;
    - annotations: `[[=FixedText{"x"}]]` read back through `constant_of`;
    - contracts: `pre`, `post(r: …)`, `contract_assert` and `<contracts>`, linked.
  - **`isoline_public_headers_cxx23`:** an OBJECT library with one generated TU per `.hpp` of `isoline_core`'s `HEADER_SET`. It uses `CXX_STANDARD 23`, `CXX_EXTENSIONS OFF` and the policy, links `isoline::core` for its interface usage requirements only, and is built in ALL.
  - **Presets:** `gcc-cxx26` is `gcc-debug` with all three options `ON`, and `gcc-fallback` is `gcc-debug` with all three `OFF`. Each has build and test presets.
- [ ] **Step 1: Failing test** `language-features-selftest` (label `lint`), with one row per case:

  | option | row | version | probe | requirement | expected |
  |---|---|---|---|---|---|
  | AUTO | yes | ≥ | pass | — | native |
  | AUTO | yes | ≥ | fail | — | fallback "probe failed: <first diagnostic>" |
  | AUTO | no | — | pass | — | fallback "measure Clang 23.0 and add its row" |
  | AUTO | yes | < | pass | — | fallback "below GNU 16.2" |
  | ON | yes | ≥ | fail | — | FATAL naming the probe |
  | ON | no | — | pass | — | FATAL "no measured row" |
  | OFF | yes | ≥ | pass | — | fallback "ISOLINE_<X>=OFF" |
  | ON | yes | ≥ | pass | reflection fallback | FATAL "needs reflection" |
  | maybe | — | — | — | — | FATAL "must be AUTO, ON or OFF" |

  Plus a floor row: three empty compilers → status "pending Clang, AppleClang, MSVC".
- [ ] **Step 2: Run** `ctest --preset clang-asan -R language-features` → FAIL.
- [ ] **Step 3: Implement.** `docs/language-features.md` gets the options, the rows and the measured facts (abridged).
  The probe always runs. With no row, a passing probe gives "measure <compiler> <version> and add its row", and a failing one gives "no measured row for <compiler> <version>".
- [ ] **Step 4: Run.** `clang-asan` configures with three "no measured row for Clang 22.1" lines, `gcc-cxx26` with three native lines, and `gcc-fallback` with three OFF lines. Mutations:
  - a typo in `probes/reflection.cpp` → `gcc-cxx26` FATAL;
  - `[[=1]]` on an enumerator in `api/Types.hpp` → `isoline_public_headers_cxx23` fails on `gcc-cxx26`;
  - raise the GNU row's minimum to 16.3 → `gcc-cxx26` FATAL "below GNU 16.3";
  - drop `stdc++exp` → the contracts probe fails to link.
- [ ] **Step 5: Commit** `build: probe C++26 reflection, annotations and contracts per compiler`.

---

### Task 3: The registry, discovery, and the exhaustive reflection checks

**Files:**
- Create: `src/isoline/meta/EnumTables.def`, `src/isoline/meta/reflection/{EnumReflection.hpp, EnumReflection_test.cpp, EnumTablesCheck.cpp}`, `src/isoline/runtime/ValueCheckTables.hpp`, `src/isoline/binary/DecoderTables.hpp`
- Modify: `runtime/ValueCheck.cpp` and `binary/Decoder.cpp`. RankTable and ReferenceTable move to `isoline::runtime`, and ExternKinds to `isoline::binary`, at namespace scope, unchanged, in their own `refactor` commit (M2). Also `cmake/IsolineLanguageFeatures.cmake` (`isoline_add_reflection_check`) and `src/isoline/CMakeLists.txt` (the glob excludes `/meta/reflection/`; check targets only with `ISOLINE_TESTING`).

**Interfaces:**
- Consumes: `ISOLINE_REFLECTION_PATH` (Task 2), the sentinels and `rowsAtEnumeratorIndex` (Task 1).
- Produces:
```
ISOLINE_ENUM_TABLE(Table, Last, key)          // indexed by an enum: one row per enumerator, at its index; Last is the final enumerator
ISOLINE_SIZED_TABLE(Table, Last)              // one entry per enumerator 0..Last, no row struct; Last is the final enumerator
ISOLINE_PREFIX_TABLE(Table, Last, "reason")   // one entry per enumerator 0..Last, Last not final (NumberNames: Ref is spelled apart)
ISOLINE_KEYED_TABLE(Table, "reason")          // enum-first rows keyed, not indexed
```
  - **Rows on master:**
    - `ENUM_TABLE`: FeatureTable, CustomErrorTable, DecodeErrorTable, SignatureTable, OpcodeTable, TrapTable, LimitTable, RefusalTable, PollSiteTable, LinkErrorTable, ValidationErrorTable, HeapTable, RankTable, ReferenceTable and ExternKinds.
    - `SIZED_TABLE`: MemoryLaneWidthByShape and AbstractHeapTypeNames.
    - `PREFIX_TABLE`: NumberNames.
    - `KEYED_TABLE`: OpcodeCrossRequirements, MemoryAccessTable, AddressBoundTable and MemoryBoundTable, each with its relation as the reason.
    - **Function-local tables are not rows** (M3): `Store.cpp`'s `Usages` and `Simd.cpp`'s Evaluator stay checked in place by Task 1's helper, and `docs/language-features.md` says reflection cannot reach them.
```cpp
namespace isoline::meta::reflection   // C++26, never installed
{
/// Why @p Enum's enumerators are not 0, 1, … with @p last final (or, for a prefix table, merely dense through it); empty when fine.
template <typename Enum> consteval std::string enumeratorsProblem(std::meta::info last, bool lastMustBeFinal);
/// Why @p Table is not one row per enumerator at its index, naming the row and enumerator; empty when it is.
template <auto const& Table, auto Last, auto Key> consteval std::string indexedTableProblem();
/// Every namespace-scope std::array<Row, N> variable in @p namespaces and their nested namespaces (detail included,
/// testing excluded) whose Row's first member is a scoped enum.
consteval std::vector<std::meta::info> discoveredTables(std::span<std::meta::info const> namespaces);
/// Namespaces directly under @p root that are neither in @p namespaces nor named detail, testing or meta.
consteval std::vector<std::meta::info> unclassifiedNamespaces(std::meta::info root, std::span<std::meta::info const> namespaces);
}
```
  - `EnumTablesCheck.cpp` includes a CMake-generated umbrella header: the `HEADER_SET` plus the private table headers.
  - `DiscoveredNamespaces = { ^^isoline, ^^isoline::api, ^^isoline::binary, ^^isoline::reference, ^^isoline::runtime, ^^isoline::validate }`.
  - Its `static_assert`s:
    - per row: its problems are empty;
    - discovered ⊆ `ENUM` ∪ `KEYED`;
    - every `ENUM`/`KEYED` row is discovered;
    - `unclassifiedNamespaces(^^isoline, …)` is empty.
  - Each message names the table and the enumerator.
  - `isoline_meta_reflection_test` is a Catch2 executable with the native flags and label `unit`.
- [ ] **Step 1: Failing tests:** `EnumReflection.lastThatIsNotLastIsNamed`, `gapIsNamed`, `prefixMayStopEarly`, `misplacedRowIsNamed`, `discoversTablesInNestedNamespaces` (a `detail` child is found, a `testing` child is not) and `unclassifiedNamespaceIsNamed` (a fixture root with an extra child). Each uses fixtures in the test file.
- [ ] **Step 2: Run** `out/gcc-cxx26/src/isoline/isoline_meta_reflection_test` → FAIL.
- [ ] **Step 3: Implement** with `std::views::iota`/`core::views::enumerate` in `consteval` loops and `access_context::unchecked()`.
- [ ] **Step 4: Run** → PASS. Mutations:
  - Append `Extra` to `TrapCode`, plus a row → C++23 builds, and `gcc-cxx26` fails naming `TrapCode::Extra`. Record this in the docs as what reflection adds.
  - An unregistered enum-first table in `runtime/` → fails.
  - A stale row → fails.
  - `namespace isoline::probe {}` → fails.

  **Gate:** `clang-asan`, `gcc-cxx26`, `gcc-fallback`, `gcc-debug` and `clang-coverage`.
- [ ] **Step 5: Commit** `refactor: move the cpp-local enum tables into private headers`, then `test(meta): check every enum-indexed table exhaustively where reflection is available`.

---

### Task 4: `Opcodes.def`: names checked on every compiler, the enum's identity by reflection

**Files:**
- Create: `src/isoline/binary/OpcodeNames.hpp` (private), `src/isoline/binary/OpcodeNames_test.cpp`, `src/isoline/meta/reflection/OpcodesCheck.cpp`
- Modify: `src/isoline/binary/Opcode.cpp`

**Interfaces:**
- Produces:
```cpp
namespace isoline::binary
{
/// Every Opcode enumerator's name as Opcodes.def spells it (#Name), in enumerator order.
inline constexpr auto OpcodeNames = std::to_array<std::string_view>({ /* from Opcodes.def */ });
/// An Opcode whose name is not its mnemonic in PascalCase, and why.
struct OpcodeNameException { std::string_view name; std::string_view text; std::string_view reason; };
inline constexpr auto OpcodeNameExceptions = std::to_array<OpcodeNameException>({
    { .name = "SelectTyped", .text = "select_t",
      .reason = "typed select shares select's text; Opcodes.def names it after the binary grammar's select t*" },
});
/// Whether @p name is @p text with each '.'- or '_'-separated part capitalized and the separators dropped; no allocation.
[[nodiscard]] consteval bool namedByRule(std::string_view name, std::string_view text) noexcept;
}
```
  - **C++23 `static_assert`s in `Opcode.cpp`:** every name is `namedByRule` or matches exactly one exception row on both name and text, and every exception row is used exactly once.
  - **Reflection (`OpcodesCheck.cpp`):** `enumerators_of(^^Opcode).size() == OpcodeNames.size()`, and `identifier_of(e_i) == OpcodeNames[i]`.
- [ ] **Step 1: Failing tests:** `OpcodeNames.followTheirMnemonics` (a loop over all 471, `INFO(name, text)`), `everyExceptionIsUsedOnce` and `ruleRejectsAWrongName` (`STATIC_REQUIRE_FALSE(namedByRule("I32Sub", "i32.add"))`, `STATIC_REQUIRE(namedByRule("I64ExtendI32S", "i64.extend_i32_s"))`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement.**
- [ ] **Step 4: Run** → PASS. Mutations:
  - `I32Add`'s text set to `"i32.sub"` → fails everywhere;
  - an unused exception row → fails;
  - `Bogus,` added by hand after the `#include` in `Opcode.hpp` → C++23 builds, and `gcc-cxx26` fails naming `Bogus`.

  **Gate:** `clang-asan`, `gcc-cxx26`, `msvc-wine` and `clangcl-cross-debug`.
- [ ] **Step 5: Commit** `test(binary): check every opcode name against its mnemonic, and the enum against Opcodes.def`.

---

### Task 5: The contracts seam: the noexcept-proving macros, the refused overrides, the canary on both paths

**Files:**
- Create: `src/isoline/meta/contracts/Check.hpp`, `src/isoline/meta/fallback/contracts/Check.hpp`, `tests/canary/ThrowingHandler.cpp`, `tests/cmake/contract-override/` (fixture project)
- Modify:
  - `cmake/IsolineLanguageFeatures.cmake`: the semantic, refused-spelling and report rows; `isoline_apply_language_features()`; the deferred scan; the forwarder.
  - `src/isoline/CMakeLists.txt`.
  - `tests/CMakeLists.txt`.
  - `tests/canary/RequireCanaryCases.def`: the `spelling` column, and the parser regex in `tests/CMakeLists.txt` to match.
  - The 4 canary sites in `noexcept` functions: `api/Engine.cpp:28`, `api/Extern.cpp:21,32,38`, each swapping `#include <core/Assert.hpp>` for `#include <isoline/meta/Check.hpp>` on the same line (M6).
  - `src/isoline/api/Contract_test.cpp` (the `FailedChecks` comment, b50de78:1351).
  - `docs/embedding.md`: a throwing handler is unsupported; the two channels.
  - `docs/language-features.md`.

**Interfaces:**
- Consumes: `ISOLINE_CONTRACTS_PATH` (Task 2).
- Produces: the macros (D3), `isoline_apply_language_features(<target>)` (D4, D6, D8) and `isoline_refuse_contract_overrides()` (D6, deferred). Report rows:
```cmake
# compilerId path     spelling prefix                                                 suffix
#  *         fallback *        "Precondition failed[.] "                              ""
#  GNU       native   require  "Precondition failed[.] "                              ""
#  GNU       native   contract "contract violation in function [^\n]* at [^\n]*: "    "\n\\[assertion_kind: assert, semantic: enforce, mode: predicate_false, terminating: yes\\]"
```
- [ ] **Step 1: Failing tests.**
  - Selftest semantic rows: `observe`, `ignore` and `quick_enforce` FATAL with their reasons, and `enforce` accepted.
  - The `contract-override` configure tests (label `lint`, native lanes) each configure the fixture and expect FATAL naming the source. The fixture defines its own `core::base`, which Isoline then uses, with:
    - (a) `INTERFACE_COMPILE_OPTIONS -fcontract-evaluation-semantic=ignore`;
    - (b) the same in `CMAKE_CXX_FLAGS_DEBUG`;
    - (c) `target_compile_options(isoline_core PRIVATE -fcontracts-definition-check=off)` after `add_subdirectory`.
  - On `gcc-cxx26`, the 13 `contract` canary cases fail until the sites are converted.
  - `isoline_require_canary_throwing_handler` is registered for the `contract` cases.
- [ ] **Step 2: Run** `ctest --preset gcc-cxx26 -R "canary|language-features|contract-override"` → FAIL.
- [ ] **Step 3: Implement.** Convert the 4 sites with `ISOLINE_PRECONDITION`. Fill the `spelling` column by running each case natively.
- [ ] **Step 4: Run** → every canary case passes on `gcc-cxx26`, `gcc-fallback` and `clang-asan`; the throwing-handler cases and the override rows pass natively. Mutations:
  - Select `observe` → every native `contract` case reports "the check let the call through".
  - Drop the native macro's `static_assert` and remove `noexcept` from `Function::type()` → the throwing-handler case FAILs with "the handler's exception was caught". With the `static_assert` back, the build names the site.
  - Delete the scan's `INTERFACE_COMPILE_OPTIONS` walk → override row (a) passes configure, and the test fails.
  - Flip one case's `spelling` → that case fails.
  - Drop `stdc++exp` → the canary fails to link.
  - `#include <isoline/meta/Check.hpp>` from `api/Store.hpp` → `isoline_public_headers_cxx23` fails.

  **Gate:** `clang-asan`, `gcc-cxx26`, `gcc-fallback`, `gcc-debug` and `clang-coverage`.
- [ ] **Step 5: Commit** `feat(meta): check preconditions as C++26 contracts in noexcept functions where the compiler has them`.

---

### Task 6: The sweep, the side-effect rule, and the lint that keeps it so

**Files:**
- Modify (front commit): `runtime/Instantiate.cpp:198`. Hoist `_store.internType(storeForm(type))` into `auto const interned = …;` before its `Require`. This is the only side effect among master's conditions (I2).
- Create: `scripts/check-contract-spelling.py`, `_test.py`, `testdata/contract-spelling/<case>/`, `scripts/contract-spelling-rows.txt`
- Modify:
  - **The other 6 `noexcept` sites:** `api/Engine.cpp:34`, `api/Store.cpp:293,563`, `reference/Simd.cpp:1091` and `runtime/Store.cpp:618,761`. The include swap is per file, on the same line; `Check.hpp` brings `Require` for the sites a file keeps.
  - `tests/CMakeLists.txt`.

**Interfaces:**
- Consumes: the macros (Task 5).
- Produces:
  - **The rule.** An entry check becomes `ISOLINE_PRECONDITION`, any other `ISOLINE_INVARIANT`, and only in a `noexcept` function. Every other `.cpp` `Require` stays, with a row `file | function | count | reason`. The reasons are "allocates (std::bad_alloc reaches the P17 boundary)", "calls a function that may throw" and "a throwing interface". Measured: 55 sites in 11 files (Imports.cpp 106/107/119/124, Module.cpp, TypeCanon.cpp, Numerics.cpp, ReferenceInterpreter.cpp, Simd.cpp, Instantiate.cpp, runtime/Store.cpp, Subtyping.cpp, ValidatedModule.cpp and Validator.cpp).
  - **How the rows are made:** convert every site temporarily, and build `gcc-cxx26`. The static_assert names each throwing site; revert those, grouped by function.
  - **Lint rows** (`contract-spelling` and `contract-spelling-selftest`, label `lint`):

    | Scope | Forbidden | Message |
    |---|---|---|
    | `src/isoline/**/*.cpp` minus `testing/`, `*_test.cpp` | `\bRequire\(`/`\bGuarantee\(` beyond the file's row counts, or a row whose function the file no longer has | "use ISOLINE_PRECONDITION/ISOLINE_INVARIANT in a noexcept function, or add a row" |
    | `src/isoline/**/*.{hpp,def}` minus the two `Check.hpp` | `ISOLINE_PRECONDITION`, `ISOLINE_INVARIANT`, `contract_assert`, and `\)\s*(const\s*)?(noexcept\s*)?(pre\|post)\s*\(` (a contract specifier after a declarator, not `loop.post(`) | "contracts stay out of headers until P19 Task 16" |
    | installed headers | `#include <isoline/meta/` other than `EnumRows.hpp` | "an installed header includes only meta/EnumRows.hpp" |

  - The 15 installed-header `Require`s stay. They are `binary/Module.hpp:201,202,203,217,218,232,233,402,417,418`, `reference/Simd.hpp:82,96`, `runtime/Store.hpp:442`, `validate/Subtyping.hpp:86` and `validate/ValidatedModule.hpp:78`, and the lint prints the count.
  - **The first to become `pre` at Task 16:** `Engine::Engine` (Engine.cpp:28), `StoreLink::owner()`, `Function::type()` and `Tag::type()` (Extern.cpp:21,32,38). These are `noexcept` accessors behind installed declarations.
- [ ] **Step 1: Failing tests:** selftest cases `require-in-cpp`, `require-over-its-row-count`, `stale-row`, `contract-in-header`, `loop-post-is-not-a-contract` (0), `meta-include-in-installed-header` and `seam-headers-exempt` (0). `contract-spelling` fails on the tree.
- [ ] **Step 2: Run** `ctest --preset clang-asan -L lint -R contract-spelling` → FAIL.
- [ ] **Step 3: Implement** the front commit, the lint, the rows and the 6 conversions.
- [ ] **Step 4: Review step (I2):** read all 65 conditions. Each calls only const, side-effect-free functions; record "reviewed: 65, hoisted: 1" in the commit body.
- [ ] **Step 5: Run** the full suites on `clang-asan`, `gcc-cxx26` and `gcc-fallback`.

  **Performance (M8):** `reference/Simd.cpp:1091` is a per-lane check. Run `valgrind --tool=callgrind` of `isoline_spec_runner` over the pinned `simd_lane.wast` and `simd_shuffle.wast`, release builds of `gcc-cxx26` and `gcc-fallback` (`-DCMAKE_BUILD_TYPE=Release` into `out/`). An instruction delta above 1 % is explained in the commit body.

  Mutations:
  - an extra `Require(` in `runtime/Store.cpp` → the lint names the file and its row;
  - `ISOLINE_INVARIANT` in `runtime/Store.hpp` → the lint and the header check fail.
- [ ] **Step 6: Commit** `fix(runtime): intern outside the check that compares the interned type`, then `refactor: spell the preconditions of noexcept functions through the contracts seam`.

---

### Task 7: Annotations, rehearsed: `FixedText` and rows derived from enumerator annotations

**Files:**
- Create: `src/isoline/meta/FixedText.hpp`, `FixedText_test.cpp`, `src/isoline/meta/reflection/AnnotatedRows.hpp`, `AnnotatedRows_test.cpp`
- Modify: `cmake/IsolineLanguageFeatures.cmake` (`AnnotatedRows_test.cpp` only where annotations are native), `docs/language-features.md`

**Interfaces:**
- Produces:
```cpp
namespace isoline::meta   // C++23, every compiler, private until Task 15
{
/// A string literal held by value. It is structural, so it can be an annotation value or a template argument;
/// std::string_view is neither.
template <std::size_t N> struct FixedText
{
    char data[N] {};
    /// Implicit on purpose: Tag<"x"> converts a literal (no google-/hicpp- explicit check is enabled).
    constexpr FixedText(char const (&text)[N]) noexcept;
    [[nodiscard]] constexpr std::string_view view() const noexcept;   ///< Without the terminating NUL.
};
}
namespace isoline::meta::reflection   // C++26
{
/// Each enumerator's one FixedText<N> annotation (any N), as text, in declaration order.
template <typename Enum> inline constexpr std::span<std::string_view const> annotatedTexts = /* define_static_array */;
/// Each enumerator's one annotation of exactly type @p Annotation (structural), in declaration order.
template <typename Enum, typename Annotation> inline constexpr std::span<Annotation const> annotatedRows = /* … */;
/// Why some enumerator lacks exactly one such annotation (FixedText<N> when @p Annotation is void); empty when none does.
template <typename Enum, typename Annotation = void> consteval std::string annotationProblem();
}
```
- [ ] **Step 1: Failing tests:**
  - every lane: `FixedText.viewExcludesTheTerminator` and `FixedText.isATemplateArgument` (`template <FixedText T> struct Tag {}; Tag<"x">`);
  - native: `AnnotatedRows.textsDeriveTheHandTable` (`enum class RehearsalCode : uint8_t { BadToken [[=FixedText{"bad token"}]], Unterminated [[=FixedText{"unterminated string"}]] }` against a hand array), `missingAnnotationIsNamed`, `twoAnnotationsAreNamed` and `scalarAnnotations` (`struct Weight { uint8_t value; }`).
- [ ] **Step 2: Run** → FAIL. **Step 3: Implement**, and document the structural rule with the measured `std::string_view` rejection.
- [ ] **Step 4: Run** → PASS. Mutations:
  - a count above one ignored → `twoAnnotationsAreNamed` fails;
  - `view()` keeps the NUL → `viewExcludesTheTerminator` fails.

  **Gate:** `clang-asan`, `gcc-cxx26`, `msvc-wine` and `clangcl-cross-debug`.
- [ ] **Step 5: Commit** `feat(meta): derive rows from enumerator annotations, rehearsed on a fixture`.

---

### Task 8: The GCC 16 CI lane; end of P19a

**Files:**
- Modify: `.github/workflows/build.yml`, `docs/language-features.md` (the CI matrix, and what "required" means)

**Interfaces:**
- Produces job `linux-gcc-cxx26`:
  - `runs-on: ubuntu-24.04`, `timeout-minutes: 120`;
  - `container: gcc:16.2.0@sha256:b560ecf8f694944afa8137ba7462a73f75bb799880535fcd7e0dfc890ba8b27a`, with the comment "the tag's index digest, Debian trixie; GCC 16.2 is the first release with -freflection and -fcontracts";
  - `strategy.matrix.include: [{ preset: gcc-cxx26, compiler: g++, cmake: apt, ninja: apt }]`.
  - **Steps:**
    1. `apt-get install -y --no-install-recommends cmake ninja-build python3` (only for `apt` columns).
    2. Show the tools.
    3. `cmake --preset gcc-cxx26 -DCMAKE_CXX_COMPILER=g++ -DISOLINE_FETCH_DEPS=ON`.
    4. Build.
    5. `ctest --preset gcc-cxx26 --output-on-failure`.
  - No `continue-on-error`.
- [ ] **Step 1: Failing check:**
  - locally, the YAML loads, the presets exist, and `skopeo inspect --raw docker://docker.io/library/gcc:16.2.0 | sha256sum` equals the pin;
  - optionally, `podman run` the pinned image through configure and build;
  - then dispatch.
- [ ] **Step 2: Run** CI and read `gh run view --log-failed`. **Step 3: Fix** the environment issues.
- [ ] **Step 4: Run** → green everywhere. `linux-gcc-cxx26` logs three native lines, and `linux-gcc` (GCC 14) logs three "below GNU 16.2" fallbacks. Mutation: the digest's last hex digit → the pull fails.

  **Gate (end of P19a):** every lane above, a final dispatch, and the final `/code-review` with every finding addressed.
- [ ] **Step 5: Commit** `ci: build and test the C++26 reflection and contracts path on GCC 16`.

---

## Part B: triggered tasks (each its own branch `feature/cxx26-<phase>` from master once its trigger holds)

A phase that lands after P19a carries the "P19 contracts" in its own PR:
- it registers its tables;
- it classifies its namespaces;
- it spells its `noexcept` checks through the seam, and lists its throwing `Require`s.

A phase that lands before P19a is swept by Tasks 3 and 6. Each task below adds what only reflection can check about that phase's data, with steps in Task 3's shape.

### Task 9: P18: modules, the internal namespace, pinned tools, and the reflected module surface

**Trigger:** P18 and P19a both on master.

- **Internal namespace:** `isoline::meta` in the `isoline` row's `INTERNAL_NAMESPACES`, unless already there.
- **Pinned tools:** `linux-gcc-cxx26` switches to `cmake: pinned` and `ninja: pinned` through `scripts/fetch-tools.py`.
- **A modules row:** `gcc-cxx26-modules` (`gcc-cxx26` + `ISOLINE_MODULES=ON`, `ISOLINE_EXPECT_IMPORT_STD=ON`) builds and runs `isoline_module_test` against a C++26, contracts-native `isoline_core`.
- **The surface cross-check:**
  - `check-module-exports.py --list [--kinds …]` prints the lint's public names.
  - `isoline_meta_surface_reflection` prints `members_of` over the row's `NAMESPACES` (internal, `detail` and `testing` excluded).
  - Test `meta-module-surface.reflection` (label `lint`) compares the two.
  - Step 1 measures whether `members_of` reports using-declarations. If it does not, the comparison drops `UsingDecl`. Record the result.
- **The msvc-wine gate** now uses the toolchain from master.
- Mutation: a public function declared only under `#if defined(__GNUC__) && !defined(__clang__)` → the surface test names it.
- Commit `test(meta): the reflected module surface equals the export lint's`.

### Task 9b: Declaration contracts now — `ISOLINE_PRE`/`ISOLINE_POST`, fixed per installed package (owner ruling 2026-11-27)

**Why now:** waiting for every compiler (Task 16's trigger) may take years. The owner ruled that GCC 16 builds get `pre`/`post` today, through macros that are no-ops elsewhere.

**The ODR safeguard (the reason D3 rejected header macros):** the expansion is fixed per installed package, never per consumer TU.
- A generated, installed `isoline/Contracts.hpp` records the package's contracts mode: `ISOLINE_DECLARATION_CONTRACTS` = 1 for a GCC 16 native-contracts build, 0 otherwise.
- `#error` if a consumer's `__cpp_contracts` / `-fcontracts` state disagrees with the recorded mode. P19a's isolineConfig.cmake FATAL is the CMake-side twin.

**Macros** (in that header, no compiler-macro conditionals; Task 9's lint stays green):
- `ISOLINE_PRE(condition)` → `pre(condition)` or nothing.
- `ISOLINE_POST(result, condition)` → `post(result: condition)` or nothing.

**Rules, all from P19a and never weakened:**
- **Only on `noexcept` functions.** A reflection check, extending the native macro's `static_assert`, refuses `ISOLINE_PRE`/`ISOLINE_POST` on anything else.
- **The body check stays** wherever the fallback needs it: `Require`, or `ISOLINE_PRECONDITION`. A declaration contract is an addition, not a replacement, until Task 16.
- **Never on host misuse reachable from C.** That stays an error value (crossplan notes). Shipped builds enforce; the semantic is pinned to `enforce` (D6).
- **The `contract-in-header` lint row** changes from "no contracts in headers" to "contracts in headers only through `ISOLINE_PRE`/`ISOLINE_POST`".

**Conversions:**
1. Task 6's list first: `Engine::Engine`, `StoreLink::owner()`, `Function::type()`, `Tag::type()`.
2. `post` on encoders and the lowering's size bounds: the LEB128/`encodedSize` family, `CodeWords` bounds, `FixedText` sizes.

Each conversion gets a canary row: violate it under `gcc-cxx26` (death test) and confirm it is a no-op under `gcc-fallback`.

**Steps:**
1. Failing tests: the canary rows, a header-check fixture that `#error`s on a mismatched consumer, and a lint selftest.
2. Implement.
3. Gates: clang-asan, gcc-cxx26, gcc-cxx26-modules, gcc-modules, msvc-wine-debug, format and editorconfig.
4. Commit: `feat(meta): declaration contracts on GCC 16 through ISOLINE_PRE and ISOLINE_POST`.

**Task 16 then shrinks** to replacing the macros with the keywords and deleting the fallback.

---

### Task 10: P5: ContextLayout member by member, and the compiler's tables

**Trigger:** P5 merged.

- **Rows:** `ISOLINE_LAYOUT_TABLE(Record, Table)` rows for `PendingAbrupt`, `ExecutionState` and `InstanceContext`; `ENUM_TABLE` rows for CompileErrorTable, the FeatureSupport rows and the `RuntimeStub` rows; `^^isoline::compiler` in `DiscoveredNamespaces`, if P5's PR did not add them.
- **`layoutProblem<Record, Table>()`:**
  - the member count equals the row count;
  - row i's offset, size and alignment equal `offset_of`, `size_of` and `alignment_of` of member i;
  - the field enumerator's identifier is the member's identifier with its first letter capitalized;
  - `memberCount<Record>()` equals the member count (a cross-check of P5's aggregate-init count).
- There is no dump. P5's `context-layout.golden` stays P5's.
- **Contract sweep:** `compiler/**/*.cpp`.
- Mutation: two same-size members' rows and enumerators swapped consistently → the fallback passes, and reflection names the member.
- Commit `test(meta): check the compiler's context layout member by member`.

### Task 11: P10: the text format's tables and the CLI's

**Trigger:** P10 merged.

- Register `TextErrorTable` and every enum-first table under `isoline::text` and `isoline::cli`, and add both namespaces to `DiscoveredNamespaces`.
- The CLI's name-keyed option and verb tables get no reflection row: reflection adds nothing a C++23 check cannot. Their exit-code-indexed `Refusals` is registered. P8 Task 13 re-registers in its own PR.
- **Contract sweep:** `text/` and `cli/`.
- Mutation: a `TextErrorCode` appended past its `Last` → `gcc-cxx26` fails.
- Commit `test(meta): check the text format's and the CLI's tables`.

### Task 12: P11: component tables, and variant-indexed rows that name their alternative

**Trigger:** P11 merged.

- **Register** `RelationErrorMessages`, `ComponentFeatureTable`, the `ComponentLimit` table, `CoreTrapWording` and every other enum-first table under `isoline::component`.
- **New kind** `ISOLINE_VARIANT_TABLE(Table, Variant, alternative, firstAlternative)` for:
  - DefinitionSectionTable and DefinitionDeclarationTable (`component/binary/Grammar.hpp`);
  - NameAttributeTable, CoreModuleDeclarationTable and DefinedValueTypeTable (`firstAlternative = 1`) (`component/binary/Component.hpp`).
- **Rows name their alternative.** Today a trailing comment names the alternative. This task replaces it with a `std::string_view alternative` member; `DefinitionDeclarationTable` becomes a row struct.
  - The fallback keeps the size check.
  - Reflection checks that `display_string_of(template_arguments_of(dealias(^^Variant))[firstAlternative + i])` ends with `"::" + row.alternative`.
- **Contract sweep:** `component/`.
- Mutation: two rows swapped together with their names → reflection fails, and the fallback passes.
- Commit `test(meta): check the component tables, variant rows by alternative`.

### Task 13: P17: C enum mirrors, C struct members, and the reach lint's sink

**Trigger:** P17a merged (its Tasks 6, 7 and 17 on master).

- **Mirrors.** `ISOLINE_C_MIRROR(CEnum, CppEnum, Rows)`: reflection runs `enumerators_of` on the C enumeration (the C header compiled as C++ in the check TU) and on the C++ enum. Every enumerator on both sides appears in exactly one row.
- **Layouts.** For each `layout.def` struct, the field rows name every member of the C struct, in order.
- **Reach lint.** The sinks of `c-api-require-reach.py` become a table, with `core::detail::fail` as its one row. The test is registered only where `ISOLINE_CONTRACTS_PATH` is `fallback`; where native, configure stops with "measure the contract violation sink for <compiler>". Today it runs on Clang lanes only.
- **Targets.** `isoline_c` targets call `isoline_apply_language_features()`. Its `noexcept` boundary functions are natural contract sites, but host misuse stays an error value.
- Mutation: a constant added to a mirrored C enum without a row → it is named.
- Commit `test(meta): check the C API's enum mirrors and struct members`.

### Task 14: P14: generated bindings against their WIT descriptors

**Trigger:** P14a Task 10 merged.

- **The generator emits descriptors.** It writes `inline constexpr auto <Type>Fields = std::to_array<std::string_view>({ … })`, in WIT order, beside each generated record, enum, flags and variant.
- **Reflection checks each generated type against its descriptor:** members by identifier and count, enumerators, and variant alternatives by type. The generator's golden regeneration stays the fallback.
- **Contract sweep:** `wit/` and `wasi/`.
- Mutation: a hand-reordered field of a checked-in record → it is named.
- Commit `test(meta): check the generated WIT bindings against their descriptors`.

### Task 15: The reflection switch: annotations become the source, the fallback is deleted

**Trigger:** the consumer-floor table (D1) has no empty row, and every CI compiler row passes the reflection and annotations probes.

- **Step 1: record the snapshot.**
  - Add `isoline_meta_dump` (fallback). It prints every registry table as tab-separated `table index value text`, and for `OpcodeTable` also `OpcodeNames[i]`.
  - Commit its output as `tests/meta/golden/tables.tsv`.
  - The golden is the switch's proof: its two sides really do have different sources (D2).
- **The rehearsed shape (Task 7, `meta/reflection/AnnotatedRows.hpp`, `AnnotatedRows_test.cpp`'s `RehearsalTrap`):**
  a row annotation is a class template over the text's length (`TextRow<N>{FixedText<N>, Detail}`), found by
  its template's key (`^^TextRow`, any N) and projected onto the hand row type
  (`annotatedRows<Enum, Row, ^^TextRow, Project>`, `Project(enumerator, annotation) -> Row`);
  `derivedTableProblem<Enum, ^^TextRow, Project>(Table)` compares column by column and names the row,
  enumerator and column. Follow that shape for `TrapText`; bind splices to short locals (clang-format 22
  splits a long `[:x:]` into something that no longer parses).
- **Step 2: convert one table and the opcodes; the golden is unchanged.**
  - The enum table's rows move onto its enumerators as annotations (`[[=TrapText{FixedText{"out of bounds memory access"}, …}]]`).
  - Tables are derived with `annotatedRows`, keeping their names and types.
  - `Opcodes.def` becomes `enum class Opcode` with one `[[=OpcodeRow{…}]]` each.
- **Step 3:** convert the rest; the golden is unchanged.
- **Step 4: delete the fallback.**
  - Delete `EnumRows.hpp`'s hand checks, the `ENUM` rows and the X-macro includers. The reflection rows become floors.
  - `ISOLINE_REFLECTION` and `ISOLINE_ANNOTATIONS` stay accepted, with a deprecation message, for one minor release (the stability rule after 0.9.0).
  - Mutation: drop one annotation → `annotationProblem` names it.
- **Step 5:** commit `refactor(meta): annotations are the source of every enum table`.

### Task 16: The contracts switch: preconditions move into `pre`, `Require` leaves where it can

**Trigger:** all three hold:
1. The consumer-floor table has no empty row.
2. Every CI compiler row passes the contracts probe, and its report and its throwing-handler behaviour are measured (report rows per compiler).
3. The contracts runtime is out of `libstdc++exp` (and its equivalents).

- **Step 1 measures** two things per compiler:
  - Where a non-inline `pre` is evaluated. GCC 16.2 evaluates it in the callee. A caller-side compiler keeps a body `contract_assert` beside the `pre`, documented at the declaration.
  - That `-fcontracts-definition-check=off` is still refused.
- **Conversions:**
  - `ISOLINE_PRECONDITION` becomes `pre(cond)` on the first declaration, Task 6's list first. **Only on `noexcept` functions (C1)**: the native macro's `static_assert` becomes a reflection check over every function that carries a `pre`.
  - `ISOLINE_INVARIANT` becomes `contract_assert`.
  - A header `Require` in non-inline `noexcept` code becomes `contract_assert`. Inline header functions keep `Require`, with a row, because their semantic is the caller's.
  - Throwing sites keep `Require` and their rows.
- **Canary:** `RequireCanaryCases.def`'s `spelling` gains `pre`.
- **Deletions:** the macros, `meta/fallback/contracts/` and the fallback report row. The contracts option is deprecated as in Task 15.
- **Steps 1–5:** the measurement; the canary per compiler red then green; conversion by directory; deletion; commit `refactor: Isoline's noexcept preconditions are C++26 contracts`.

---

## Dependencies at a glance

| Task | Needs | Lands |
|---|---|---|
| 1–8 (P19a) | master `b50de78`+ | now, one PR |
| 9 | P18 + P19a | after both |
| 10 / 11 / 12 / 13 / 14 | P5 / P10 / P11 / P17a / P14a Task 10, each + P19a | after that phase |
| 15 | the consumer-floor row complete + every row's reflection probe | late |
| 16 | the same + every row's contracts probe and report + a non-experimental runtime | late |

## Spec coverage

- **"Supporting compilers will be using these language features":** AUTO goes native on every measured row, installed builds included (Q1); Tasks 2, 3, 4, 5 and 8.
- **"Others have the fallback":** each task's fallback path. Reflection changes no object code (D2). Contracts terminate on both paths where `Require` aborted (D5).
- **Annotations:** Task 7, then Task 15.
- **Contracts:** Tasks 5, 6 and 16.
  - The shipped semantic is `enforce`, guaranteed against overrides by D6's deferred scan, and proven by the canary plus the override fixture.
  - A throwing handler is covered by C1's `noexcept` rule and the throwing-handler canary.
  - The channels are documented (D7).
- **The data the request names:**
  - enum tables: Tasks 1 and 3, then 10–13;
  - layouts: Task 10;
  - X-macros: Task 4 (`RequireCanaryCases.def` drives CTest; reflection adds nothing there);
  - P18's lint: Task 9;
  - generated boundaries: Tasks 13 and 14; the CLI: Task 11;
  - core-cpp: D11.
- **Infrastructure:**
  - one probe table with compiler rows: Task 2;
  - public headers stay C++23: Tasks 2 and 6;
  - P18 interplay: D4 and Task 9;
  - CI pinning: D9 and Tasks 8 and 9;
  - msvc-wine: Global Constraints (I7);
  - the switch: D10 and Tasks 15 and 16.

## Design review resolution (`2026-11-27-isoline-p19-review.md`)

- **C1** fixed. Contracts only in `noexcept` functions, which the native macro proves at compile time. Measured on master: 10 sites qualify and 55 keep `Require` with rows. A throwing-handler canary (D5). `docs/embedding.md` says a throwing handler is unsupported. Task 16 inherits the rule.
- **I1** fixed. D6's deferred scan covers `CMAKE_CXX_FLAGS[_<CONFIG>]`, directory and target options and linked INTERFACE options. Refused spellings are rows, including `-fcontracts-definition-check=off` (measured to silence `pre`). The parent-`core::base` fixture is a test row.
- **I2** fixed. Side-effect-free conditions: the compiler enforces const access natively (measured), the 65 sites get a review step, and Instantiate.cpp:198 is hoisted.
- **I3** fixed. The golden equivalence and every "regenerate the golden" duty are dropped. The snapshot returns only at Task 15 Step 1.
- **I4** fixed. Every reference is regenerated from `b50de78`. The `isOf` entries are gone, `Store.hpp:442`, 15 header `Require`s, and 6 canary sites across 16 cases.
- **I5** fixed. Compiler and minimum-version columns on the feature, semantic and report rows; an unmeasured compiler goes to fallback with "measure …". The semantic is in the probe, and there is one `standard` column.
- **I6** fixed. D7 documents the two channels, `FailedChecks` is updated, and a cross-plan line covers P17a.
- **I7** fixed. P18's toolchain is the source and P17a carries a copy. P19 uses whichever is on master, falls back to an uncommitted local path, and never commits a copy of its own.
- **M1** fixed: the glob excludes `/meta/reflection/`.
- **M2** fixed: the moved tables' namespaces, discovery recursing into `detail`, and a root parameter.
- **M3** fixed:
  - `AbstractHeapTypeNames` and `NumberNames` are registered (`NumberNames` as a `PREFIX` table with a new check);
  - five sentinels are added;
  - `LastOpcode`'s tautology is stated;
  - `LOCAL` rows are dropped.
- **M4** fixed:
  - the seam headers are exempt;
  - the `post` pattern requires a declarator position;
  - installed headers may include only `meta/EnumRows.hpp`.
- **M5** fixed: check targets only with `ISOLINE_TESTING`.
- **M6** fixed: the include swaps are one-for-one on the same line, and `Check.hpp` brings `Require`.
- **M7** fixed: "required" is defined.
- **M8** fixed: callgrind for Simd.cpp:1091.
- **M9** fixed: `stdc++exp` is PRIVATE (`$<LINK_ONLY>` for consumers).
- **Q1 and Q2** answered by the owner and applied (Global Constraints, D1, D10).
