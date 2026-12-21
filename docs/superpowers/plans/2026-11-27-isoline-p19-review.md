# Review: Isoline P19 plan (2026-11-27) — NEEDS REVISION (1 Critical, 7 Important, 9 Minor)
(Saved by the controller from the design reviewer's report; the reviewer role is read-only.)

## Critical
- C1. A throwing contract-violation handler lets the native path continue past Isoline's checks (measured: GCC 16.2.1 -fcontracts enforce, throwing handler → caller catches, continues). core::detail::fail is noexcept → terminate. Sites on master: Imports::define (Imports.cpp:106,107,119,124), runtime::Store::internType (Store.cpp:197–203), internTypes() (Instantiate.cpp:198). A noexcept-lambda wrapper is rejected by GCC 16 ("not implicitly captured by a contract assertion"). Fix: measure + native canary with a throwing handler; contract_assert only inside noexcept functions; sites in throwing functions keep a natively-Require spelling via a lint data row (file, function, reason); docs/embedding.md: a throwing handler is unsupported; Task 17's `pre` inherits the rule.

## Important
- I1. The pinned semantic isn't last on the compile line (CMAKE_CXX_FLAGS → -std → directory → target PRIVATE → linked INTERFACE): a parent core::base with -fcontract-evaluation-semantic=ignore, or a later target_compile_options, wins. Fix: deferred refusal (cmake_language(DEFER DIRECTORY ${CMAKE_SOURCE_DIR})) scanning isoline_core's COMPILE_OPTIONS + INTERFACE options of everything it links; refused spellings as table rows (+ -fcontracts-definition-check= as a T17 row); selftest row with a parent core::base carrying ignore.
- I2. Conditions with side effects: Instantiate.cpp:198 Require(_store.internType(...) == _types[index]) is the only interning; under P2900 ignore skips it, evaluation may repeat, an exception in the condition is a violation. Fix: Task 7 rule — conditions call only side-effect-free functions; hoist this call; review step across all 65 sites.
- I3. The golden-dump equivalence can't catch a divergence (both dumps read the same rows through the same registry). Fix: drop meta-golden.reflection and the equivalence claim; record the fallback snapshot at Task 16 Step 1; remove the "regenerate the golden" duty from every phase. Reflection's value is the static_asserts (LastX not last, unregistered/stale tables).
- I4. Stale references: Task 7's file:line from an older branch (a8b6eb2). On master b50de78: api/Store.cpp has no Require at 323/350/361 (foreign handles are values since 6cf9995); runtime/Store.cpp 319→none, 327→328; Store.hpp 433→442; 15 installed header Requires (not 11); ~6 canary sites (not 16). Regenerate from b50de78; delete the isOf entries.
- I5. AUTO ignores the compiler but every row is GCC data (-freflection, -fcontract-evaluation-semantic, stdc++exp, GCC report format). Fix: compiler + minimum-version column on feature/semantic/report rows; a passing probe on an unmeasured compiler resolves to fallback with "measure <compiler>"; put the semantic flag into the contracts probe; one `standard` column.
- I6. Two violation channels natively (.cpp → handle_contract_violation; 15 header Requires → core::setFailHandler); embedders' fail handler stops seeing most checks on GCC ≥ 16.2; FailedChecks' comment and P17a's counting hook go stale; "identical on both paths" is false at this seam. Fix: document the split, update the comment, cross-plan line for P17a.
- I7. msvc-wine gate not on master (toolchain on feature/cxx-modules windows-msvc-wine-cross.cmake and feature/c-api msvc-wine-common.cmake). Name its source; agree with P18/P17a which lands it.

## Minor
- M1. isoline_test globs *_test.cpp under src/isoline/ → exclude /meta/reflection/ like /posix/.
- M2. Namespace of the moved tables; discovery recursion into detail; unclassifiedNamespaces needs a root parameter.
- M3. Registry gaps: AbstractHeapTypeNames (ValidationError.hpp:268), NumberNames (no check); sentinels LastAbstractHeapType, LastRefKind, LastHeapRank, LastVectorShape, LastSimdShape; LastOpcode = OpcodeCount-1 is tautological in C++23; LOCAL_TABLE rows unchecked → verify or drop.
- M4. Lint rows: exempt the seam headers; \bpost\s*\( matches loop.post( (core-cpp EventLoop/Strand); installed headers include nothing under meta/ except EnumRows.hpp.
- M5. Reflection check targets only when ISOLINE_TESTING.
- M6. Replace #include <core/Assert.hpp> in the 14 files so lines don't shift (keep it where core::unreachable/todo are used).
- M7. "Required" CI = no continue-on-error + merge-when-green (no branch protection); say so.
- M8. Task 7 converts per-instruction interpreter checks → callgrind gcc-cxx26 vs gcc-fallback.
- M9. Link stdc++exp PRIVATE.

## Owner questions (answered 2026-11-27)
- Q1: owner chose contracts ON wherever supported (installed builds included) — reviewer had recommended OFF outside the presets; the owner's choice binds; C1/I1/I6 must therefore be solid for consumer builds too.
- Q2: consumers move to C++26 when GCC, Clang, Apple Clang and MSVC all ship reflection + contracts in a released version (one data row both final switches read).
