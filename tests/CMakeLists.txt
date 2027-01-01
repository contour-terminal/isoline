# SPDX-License-Identifier: Apache-2.0

# Suites that are not unit tests of one module.
# The interleaving scheduler first: the spec harness runs a script's threads on it too.
add_subdirectory(threads)
add_subdirectory(spec)
# Contour's clock extension, componentized with the preview-1 adapter, on a test double of WASI 0.2.
add_subdirectory(component/contour-clock)
# Isoline through `import isoline;` (ISOLINE_MODULES): the in-tree consumers of the module targets.
if(ISOLINE_MODULES)
    add_subdirectory(modules)
endif()
# The C API's C tests and its lints.
if(ISOLINE_C_API)
    add_subdirectory(c)
endif()
# The differential harness: every engine on the same modules, and Wasmtime as the oracle.
add_subdirectory(differential)
# The module generator and the fuzz targets, on the differential harness, and the component model's.
add_subdirectory(fuzz)
# The guest suites: real programs compiled to WebAssembly, run on every engine (docs/javascript-guests.md).
add_subdirectory(guests/quickjs)
# Guests with debug information, and what LLVM says about it.
add_subdirectory(debug-components)
add_subdirectory(debug-guests)
# The state model of the debug server.
add_subdirectory(dap)
add_subdirectory(encoding)
# Compiled code is byte-identical across two processes.
add_subdirectory(determinism)
# The compiler's code dumps and profiler output, for a person or a profiler to read the generated code.
add_subdirectory(inspect)
# Outcomes that end a process: the fault handler's chaining, on a probe of its own.
add_subdirectory(faults)
# The build identity's lints: what its hash tracks, and that it misses no file of the engine.
add_subdirectory(build-identity)
# The documents' generated tables (docs/cache.md, docs/cli.md) are the ones the code reads.
add_subdirectory(cache-doc)
# WASI 0.3: the vendored WIT's and the wasi-testsuite's pins.
add_subdirectory(wasi)

# The documentation examples' harness, whose docs_examples target and doc-source rows the next lines use.
include("${PROJECT_SOURCE_DIR}/examples/cmake/IsolineDocExamples.cmake")
# What the documentation's transcripts run beside the tool (examples/website/check-transcript.py).
add_subdirectory(support)

# The files the documentation shows that are not docs examples of every tree (isoline_register_doc_source(),
# examples/cmake/IsolineDocExamples.cmake): another phase's test sources, and examples only some hosts run, each with
# the CI job that runs it where this tree does not. Adding one is adding a row.
get_property(isolineDocHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
set(isolineDocInstallCondition "ISOLINE_INSTALL AND ISOLINE_BUILD_EXAMPLES AND NOT CMAKE_CROSSCOMPILING \
AND NOT ISOLINE_SANITIZE AND NOT ISOLINE_COVERAGE AND CMAKE_GENERATOR MATCHES \"^Ninja\"")
set(isolineDocGuardPagesCondition "isolineDocHostRunsCompiledCode AND ISOLINE_TEST_RUNS_GUARD_PAGES")
set(isolineDocCacheCondition "TARGET isoline::cache AND TARGET core::net AND isolineDocHostRunsCompiledCode")
set(isolineDocModulesCondition "TARGET isoline::core_module AND ISOLINE_BUILD_EXAMPLES")
set(isolineDocInstallModulesCondition "${isolineDocInstallCondition} AND ISOLINE_MODULES AND ISOLINE_MODULES_INSTALLABLE")
set(isolineDocSources
    # PATH, TEST, and the variable holding the CONDITION (its LANE in <variable>Lane) or "-"
    "src/isoline/wit/generator/CMakeLists.txt" "GeneratorTool.cmakeFunction" "-"
    "examples/CMakeLists.txt" "install-examples" "isolineDocInstallCondition"
    "examples/website/guard_pages.cpp" "docs-example-website-guard_pages" "isolineDocGuardPagesCondition"
    "examples/website/guard_pages.expected.txt" "docs-example-website-guard_pages" "isolineDocGuardPagesCondition"
    "examples/website/precompiled_cache.cpp" "docs-example-website-precompiled_cache" "isolineDocCacheCondition"
    "examples/website/precompiled_cache.expected.txt" "docs-example-website-precompiled_cache"
        "isolineDocCacheCondition"
    "examples/website/modules/CMakeLists.txt" "docs-example-website-modules" "isolineDocModulesCondition"
    "examples/website/modules/main.cpp" "docs-example-website-modules" "isolineDocModulesCondition"
    "examples/website/modules/main.expected.txt" "docs-example-website-modules" "isolineDocModulesCondition"
    "tests/modules/recipe/CMakeLists.txt" "isoline_recipe_module_test" "isolineDocModulesCondition"
    "tests/consumer/ImportConsumer.cpp" "install-import-std-consumer" "isolineDocInstallModulesCondition"
    "tests/consumer/CMakeLists.txt" "install-import-std-consumer" "isolineDocInstallModulesCondition")
# The job of .github/workflows/build.yml that runs each condition's tests.
set(isolineDocInstallConditionLane linux-clang-modules)
set(isolineDocGuardPagesConditionLane docs)
set(isolineDocCacheConditionLane docs)
set(isolineDocModulesConditionLane linux-clang-modules)
set(isolineDocInstallModulesConditionLane linux-clang-modules)
while(isolineDocSources)
    list(POP_FRONT isolineDocSources rowPath rowTest rowCondition)
    if(rowCondition STREQUAL "-")
        isoline_register_doc_source(PATH "${PROJECT_SOURCE_DIR}/${rowPath}" TEST ${rowTest})
    else()
        isoline_register_doc_source(PATH "${PROJECT_SOURCE_DIR}/${rowPath}" TEST ${rowTest}
                                    CONDITION "${${rowCondition}}" LANE ${${rowCondition}Lane})
    endif()
endwhile()

# The spec runner's self-test: a script with wrong assertions the runner must report and fail on.
# Two are wrong in their values (1 + 2 is not 4, and dividing by zero is no overflow). The rest pin
# each failure assertion's stage: for every kind, one module that fails at its stage (passes) and
# one that fails with the right message at another stage (fails) — a malformed module to
# assert_invalid, an invalid one to assert_malformed, an uninstantiable one to assert_unlinkable and
# an unlinkable one to assert_uninstantiable. Then a definition, instantiated under a name and invoked
# by it and by an either, passes; an assert_exception of a function that returns, an
# assert_invalid_custom of a module without custom sections, and an instance of an unknown
# definition fail. Last, an instance of a named module, which names a definition too, passes.
add_test(NAME spec-selftest COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest" 0 --features wasm2)
# Each failure is pinned by its line, in order, so that one failing for another reason does not pass.
set_tests_properties(spec-selftest PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "spec-selftest.wast:8: 'add': expected i32:4, got i32:3.*spec-selftest.wast:9: expected execute failure 'integer overflow', got execute failure 'integer divide by zero'.*spec-selftest.wast:13: expected validate failure 'magic header not detected', got decode failure.*spec-selftest.wast:15: expected decode failure 'type mismatch', got validate failure.*spec-selftest.wast:17: expected instantiate failure 'unknown import', got link failure.*spec-selftest.wast:19: expected link failure 'out of bounds memory access', got instantiate failure.*spec-selftest.wast:28: expected exception failure '', but it succeeded.*spec-selftest.wast:29: expected custom failure 'x', but it succeeded.*spec-selftest.wast:32: no module definition named X.*passed 13, failed 9, skipped 0")
# The same script, checked for its exit status: a failing script must make the runner fail.
add_test(NAME spec-selftest-exit
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest" 0 --features wasm2)
set_tests_properties(spec-selftest-exit PROPERTIES LABELS unit WILL_FAIL TRUE)

# assert_invalid_custom, under 3.0 (whose branch hints are the custom section Isoline interprets): a
# module whose hint names a non-branch passes with "invalid target", fails with "invalid order" (a
# wrong message), and a malformed module fails it (a load failure is never a custom error).
add_test(NAME spec-selftest-custom
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-custom" 0 --features wasm3)
set_tests_properties(spec-selftest-custom PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "spec-selftest-custom.wast:11: expected custom failure '@metadata.code.branch_hint annotation: invalid order', got custom failure '@metadata.code.branch_hint annotation: invalid target'.*spec-selftest-custom.wast:17: expected custom failure '@metadata.code.branch_hint annotation: invalid target', got decode failure 'magic header not detected'.*passed 1, failed 2, skipped 0")

# The native runner: a .wast script against its oracle. Its first module is given as text and its
# oracle binary agrees, as does the assert_return after it; the oracle's binary of the quote module is
# deliberately another module's, so its parity check fails at the first byte they differ in; the
# oracle skips the last command, which counts against one pinned skip.
add_test(NAME spec-native-parity
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/parity" 1 --features wasm3)
set_tests_properties(spec-native-parity PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "encoding differs from the oracle: 0x20.*passed 2, failed 1, skipped 1")
# An expected divergence: the oracle records the message Isoline reports where it reports another error
# of a malformed module first than the reference does. The assertion with that entry passes, the same
# assertion without it fails, and so does one whose entry is only a prefix of Isoline's message.
add_test(NAME spec-native-divergence
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/divergence" 0 --features wasm3)
set_tests_properties(spec-native-divergence PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "divergence.wast:7: expected decode failure 'unexpected token', got decode failure 'unknown local [$]x at 1:22 of its quoted text'.*divergence.wast:8: expected the recorded divergence 'unknown local' [(]decode stage[)], got 'unknown local [$]x'.*passed 1, failed 2, skipped 0")
# A parity divergence the oracle records, where its binary is known to be wrong: the parity check must
# fail at exactly the recorded offset, and Isoline's encoding must have exactly the recorded digest. The
# modules whose records hold pass; one whose divergence is at another offset fails, and so do one whose
# divergence does not occur, one whose encoding changed behind the offset, and one with no encoding. The
# assert_return still runs.
add_test(NAME spec-native-recorded-parity
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/recorded-parity" 0 --features wasm3)
set_tests_properties(spec-native-recorded-parity PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "recorded-parity.wast:13: expected the recorded parity divergence at 0x1f, got: encoding differs from the oracle: 0x20.*recorded-parity.wast:14: the recorded parity divergence at 0x20 does not occur: the encodings agree.*recorded-parity.wast:16: the recorded parity divergence at 0x17 is stale: Isoline's encoding is now sha256:3bb6f35edaf603fa5e8679c551c1a37bdbb9264115714e5b9fed3dac45566706, not the recorded sha256:5a9722fe6067e5a2dab1195f5875cbdcc684f8956457e5d02d28c8e7cbdc19d6.*recorded-parity.wast:17: the recorded parity divergence at 0x17 cannot be checked: Isoline produces no encoding.*passed 3, failed 4, skipped 0")
# The stages of text errors: a syntax error answers assert_malformed, not assert_malformed_custom; and a
# module given as text reports its error at its line and column in the script, not in the module.
add_test(NAME spec-native-stages
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/stages" 0 --features wasm3)
set_tests_properties(spec-native-stages PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "expected malformed custom failure 'unknown operator', got decode failure 'unknown operator x at 1:18 of its quoted text'.*stages.wast:6: unexpected failure: unknown operator x at 8:22.*passed 1, failed 2, skipped 0")
# The threads proposal's script commands: a thread runs its commands as an agent of its own, the assert_return
# that fails in it is reported at its line, and its module is not the script's; a thread sees no module it
# does not share; the script's current module is untouched by both; a Wait of no thread fails.
add_test(NAME spec-native-threads
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/threads" 0 --features all)
set_tests_properties(spec-native-threads PROPERTIES LABELS "unit;threading"
                     PASS_REGULAR_EXPRESSION "threads.wast:5: 'eight': expected i32:9, got i32:8.*threads.wast:8: no module named Counter.*threads.wast:11: no thread named Nobody.*passed 8, failed 3, skipped 0")
# An oracle whose entries sit on the wrong commands fails the script as a harness failure: here the
# module's binary is moved onto the assert_return after it.
add_test(NAME spec-native-shifted
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/shifted" 0 --features wasm3)
set_tests_properties(spec-native-shifted PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "harness failure: the oracle's entry for command 1 [(]line 4[)] names a binary of a module given as text, but the command on line 6 is an assert_return")
# An oracle that counts other than its script fails the script as a harness failure, running nothing.
add_test(NAME spec-native-miscount
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/miscount" 0 --features wasm3)
set_tests_properties(spec-native-miscount PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "harness failure: the script holds 2 commands, but its oracle counts 3")
add_test(NAME spec-native-miscount-exit
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/miscount" 0 --features wasm3)
set_tests_properties(spec-native-miscount-exit PROPERTIES LABELS unit WILL_FAIL TRUE)

# The pending mechanism (tests/spec/SpecCheck.hpp's PendingRows, `--pending`): while P20 gave the engines GC, a
# module an engine refused for a GC instruction in a body was pending, and so was every command using it. Every
# engine has since lost its row (the fast interpreter's went in P20 Task 17), and the compiled engine, which
# skipped such a module and the commands using it as deferred until then, runs GC since P20b Task 26, so no
# command can pend or skip for GC any more and the gate refuses any pin left. What stays provable, the same
# script on each engine:
# - every engine runs all twelve commands, and a pending pin of one left fails (spec-native-pending-overcount).
# - the valid GC module under an assert_invalid validates on each, and the assertion fails.
# Where no backend generates code for the host, the compiled engine's cases are not registered.
add_test(NAME spec-native-pending-interpreter
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending" 0 --features wasm3
                 --engine interpreter)
set_tests_properties(spec-native-pending-interpreter PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "passed 12, failed 0, skipped 0, pending 0")
add_test(NAME spec-native-pending-overcount
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending" 0 --features wasm3 --pending 1
                 --engine interpreter)
set_tests_properties(spec-native-pending-overcount PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "0 pending, but 1 are pinned")
add_test(NAME spec-native-pending-overcount-exit
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending" 0 --features wasm3 --pending 1
                 --engine interpreter)
set_tests_properties(spec-native-pending-overcount-exit PROPERTIES LABELS unit WILL_FAIL TRUE)
# The reference interpreter executes GC (P20 Task 12): the same script runs every command, none pending.
add_test(NAME spec-native-pending-reference
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending" 0 --features wasm3)
set_tests_properties(spec-native-pending-reference PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "passed 12, failed 0, skipped 0, pending 0")
get_property(pendingHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(pendingHostRunsCompiledCode)
    # The compiled engine executes GC (P20b Task 26): every command runs, none skipped.
    add_test(NAME spec-native-pending-compiled
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending" 0 --features wasm3
                     --engine compiled)
    set_tests_properties(spec-native-pending-compiled PROPERTIES LABELS unit
                         PASS_REGULAR_EXPRESSION "passed 12, failed 0, skipped 0, pending 0")
    add_test(NAME spec-native-pending-invalid-compiled
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending-invalid" 0 --features wasm3
                     --engine compiled)
    set_tests_properties(spec-native-pending-invalid-compiled PROPERTIES LABELS unit
                         PASS_REGULAR_EXPRESSION "pending-invalid.wast:4: expected validate failure 'type mismatch', but it succeeded.*passed 0, failed 1, skipped 0, pending 0")
endif()
# On an engine that runs GC the valid module under an assert_invalid validates, and the assertion fails.
add_test(NAME spec-native-pending-invalid-interpreter
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-native/pending-invalid" 0 --features wasm3
                 --engine interpreter)
set_tests_properties(spec-native-pending-invalid-interpreter PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "pending-invalid.wast:4: expected validate failure 'type mismatch', but it succeeded.*passed 0, failed 1, skipped 0, pending 0")

# The pinned skip count: a script whose oracle skips its one command passes with one skip pinned, and
# fails with none pinned or two.
add_test(NAME spec-skips COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-skips" 1 --features wasm2)
set_tests_properties(spec-skips PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "passed 0, failed 0, skipped 1")
add_test(NAME spec-skips-none COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-skips" 0 --features wasm2)
set_tests_properties(spec-skips-none PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "skipped 1, but 0 skips are pinned")
add_test(NAME spec-skips-fewer COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-skips" 2 --features wasm2)
set_tests_properties(spec-skips-fewer PROPERTIES LABELS unit WILL_FAIL TRUE)

# The feature sets: a module of extended constant expressions, a 3.0 feature, instantiates under
# wasm3 and all, and fails, with the read of its global, under wasm2.
foreach(features IN ITEMS wasm3 all)
    add_test(NAME spec-features-${features}
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-features" 0 --features ${features})
    set_tests_properties(spec-features-${features} PROPERTIES LABELS unit
                         PASS_REGULAR_EXPRESSION "passed 2, failed 0, skipped 0")
endforeach()
add_test(NAME spec-features-wasm2
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-features" 0 --features wasm2)
set_tests_properties(spec-features-wasm2 PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "passed 0, failed 2, skipped 0")

# The component runner (D12), on the reference engine under the component suites' rules. component-good
# passes every command: a component given as text, binary and quote, called with record, option, float
# and integer values, a core trap worded as Wasmtime words it and the locked-down instance after it, a
# definition instantiated twice in stores of their own, the spectest's host functions, a component that
# is malformed, invalid, unlinkable and uninstantiable, and a core module beside them; its components
# given as text agree with the oracle's binaries, one of which (component-good.9.wasm) pads a section size
# so that only the canonical comparison agrees. component-wrong fails exactly one command, line 10's
# wrong expected value, which is pinned by its line and both values.
add_test(NAME spec-selftest-component
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-good" 0
                 --features wasm3 --suite component --engine reference)
set_tests_properties(spec-selftest-component PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "^passed 27, failed 0, skipped 0, pending 0\n$")
add_test(NAME spec-selftest-component-wrong
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-wrong" 0
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-wrong PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "^[^\n]*component-wrong.wast:10: 'add': expected [(]u32.const 5[)], got [(]u32.const 4[)]\npassed 4, failed 1, skipped 0, pending 0\n$")
add_test(NAME spec-selftest-component-wrong-exit
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-wrong" 0
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-wrong-exit PROPERTIES LABELS unit WILL_FAIL TRUE)
# The runner's component feature set admits the staged gates: under --component-features cm-async an async
# lift reaches the validator's async rules (a refused post-return function) rather than the feature gate.
add_test(NAME spec-selftest-component-async
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-async" 0
                 --features wasm3 --suite component --component-features cm-async)
set_tests_properties(spec-selftest-component-async PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "^passed 1, failed 0, skipped 0, pending 0\n$")
# The layer checks: a component value given to a core function or expected of it, a core value given to a
# component function or expected of it, a global read of a component, a call of an export it lacks, a
# register of a component instance, and an assert_exception of a component call that returns, each the
# harness's failure, at its line; a core module's register, a component call and one of a host function it
# re-exports pass.
add_test(NAME spec-selftest-component-layers
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-layers" 0
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-layers PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "component-layers.wast:13: a component value passed to the core function 'f'.*component-layers.wast:14: 'f': a component value expected of a core function.*component-layers.wast:15: a core value passed to the component function 'f'.*component-layers.wast:16: 'f': a core pattern expected of a component function.*component-layers.wast:17: a component exports no global 'g'.*component-layers.wast:18: no export 'three'.*component-layers.wast:19: register: a component instance where a core module is expected.*component-layers.wast:20: expected execute failure 'uncaught exception', but it succeeded.*passed 5, failed 8, skipped 0")
# A component suite's skips: one for a SkipReasons row's reason counts against its pinned skip; one for
# any other reason fails the file.
add_test(NAME spec-selftest-component-skips
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-skips" 1
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-skips PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "passed 0, failed 0, skipped 1")
add_test(NAME spec-selftest-component-bad-skip
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-bad-skip" 1
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-bad-skip PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "skipped for 'because it is hard', which is no SkipReasons row")
add_test(NAME spec-selftest-component-bad-skip-exit
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-bad-skip" 1
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-bad-skip-exit PROPERTIES LABELS unit WILL_FAIL TRUE)
# A component suite's parity divergences: one recorded for a reason no SkipReasons row of a divergence
# gives fails the file; one for a Binary.md reason is admitted, and its record then checked (and fails, as
# the encodings agree).
add_test(NAME spec-selftest-component-bad-parity
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-bad-parity" 0
                 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-bad-parity PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "records a parity divergence for 'because', which is no SkipReasons row")
add_test(NAME spec-selftest-component-recorded-parity
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-recorded-parity"
                 0 --features wasm3 --suite component)
set_tests_properties(spec-selftest-component-recorded-parity PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "the recorded parity divergence at 0x8 does not occur: the encodings agree.*passed 0, failed 1, skipped 0")
# A component under the core suites' rules, whose reasons go unpoliced, fails its file before anything runs.
add_test(NAME spec-selftest-component-core-suite
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-wrong" 0
                 --features wasm3)
set_tests_properties(spec-selftest-component-core-suite PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "command 0 [(]line 3[)] is a component, which runs under the component suites' rules only")
# Under the core suites' rules the same skip passes: their importer words its own reasons.
add_test(NAME spec-selftest-component-core-skip
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-selftest-component/component-bad-skip" 1
                 --features wasm3)
set_tests_properties(spec-selftest-component-core-skip PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "passed 0, failed 0, skipped 1")

# The component model's suites (D12), imported by `scripts/import-spec-tests.py --suite component` into
# tests/<source>/<path>/: one test per row of component-files.txt, named spec.<source>.<path with / as .>,
# run under the component suites' rules with the features the row pins, which fails unless the file skips
# exactly as many commands as the row pins. An `exclude` row names a file that is deliberately not imported.
# The rules each source's files run by: wasm-tools' own tests validate their components and run nothing
# else, so a component of them is instantiated only when a command acts on it.
# The engines a file of the staged async features runs on: the compiled engine only where the core suites run
# it too, a backend generating code for the host (ISOLINE_HOST_RUNS_COMPILED_CODE, tests/spec/CMakeLists.txt).
get_property(componentSpecHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
set(componentSpecEngines reference interpreter)
if(componentSpecHostRunsCompiledCode)
    list(APPEND componentSpecEngines compiled)
endif()
set(componentSuite_component-model component)
set(componentSuite_component-wasm-tools wasm-tools)
set(componentSuite_component-wasmtime component)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS component-files.txt)
file(STRINGS component-files.txt componentSpecFiles REGEX "^[^#]" ENCODING UTF-8)
foreach(entry IN LISTS componentSpecFiles)
    if(entry MATCHES "^[^ ]+ +[^ ]+ +exclude .+$")
        continue()
    endif()
    if(NOT entry MATCHES "^([^ ]+) +([^ ]+) +([0-9]+) +([^ ]+) +([^ ]+)$")
        message(FATAL_ERROR "tests/component-files.txt: expected '<source> <path> <skips> <features> "
                            "<component features>' or '<source> <path> exclude <reason>', got '${entry}'")
    endif()
    if(NOT DEFINED componentSuite_${CMAKE_MATCH_1})
        message(FATAL_ERROR "tests/component-files.txt: no suite for the source '${CMAKE_MATCH_1}'")
    endif()
    string(REPLACE "/" "." testName "spec.${CMAKE_MATCH_1}.${CMAKE_MATCH_2}")
    add_test(NAME ${testName}
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/${CMAKE_MATCH_1}/${CMAKE_MATCH_2}"
                     "${CMAKE_MATCH_3}" --features "${CMAKE_MATCH_4}" --suite "${componentSuite_${CMAKE_MATCH_1}}"
                     --component-features "${CMAKE_MATCH_5}")
    set_tests_properties(${testName} PROPERTIES LABELS component-spec)
    # A file run with the staged async features (P12) runs on every engine, in both modes; every other runs
    # again with every component call on a fiber (`--force-fibers`), so the fiber path passes the suites too.
    set(componentRunArguments "${CMAKE_CURRENT_SOURCE_DIR}/${CMAKE_MATCH_1}/${CMAKE_MATCH_2}" "${CMAKE_MATCH_3}"
        --features "${CMAKE_MATCH_4}" --suite "${componentSuite_${CMAKE_MATCH_1}}"
        --component-features "${CMAKE_MATCH_5}")
    if(CMAKE_MATCH_5 MATCHES "(^|,)cm-async(,|$)")
        foreach(engine IN LISTS componentSpecEngines)
            foreach(mode IN ITEMS production deterministic)
                add_test(NAME ${testName}.${engine}.${mode}
                         COMMAND isoline_spec_runner ${componentRunArguments} --engine ${engine} --mode ${mode})
                set_tests_properties(${testName}.${engine}.${mode} PROPERTIES LABELS component-spec)
            endforeach()
        endforeach()
    else()
        add_test(NAME ${testName}.fibers COMMAND isoline_spec_runner ${componentRunArguments} --force-fibers on)
        set_tests_properties(${testName}.fibers PROPERTIES LABELS component-spec)
    endif()
endforeach()

# The command line: a skip count and a feature set are required, the set must be one it knows, and so
# must every other option's value; no option is given twice.
foreach(usage IN ITEMS "1" "1;--features" "1;--features;wasm4" "x;--features;wasm2" "1;--feature;wasm2"
                       "1;--features;wasm2;--engine;jit" "1;--features;wasm2;--suite;gc"
                       "1;--features;wasm2;--component-features;cm-nope"
                       "1;--features;wasm2;--force-fibers;maybe"
                       "1;--features;wasm2;--features;wasm3" "1;--features;all,-nope" "1;--features;all,simd"
                       "1;--features;wasm3,-reference-types" "1;--features;wasm2;--suite;wasm-toolz")
    string(REPLACE ";" "-" usageName "${usage}")
    add_test(NAME spec-usage-${usageName}
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/spec-skips" ${usage})
    set_tests_properties(spec-usage-${usageName} PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "usage: ")
endforeach()

# Every test that builds a target of this tree (a compile-fail test, the refused lambda) runs ninja in
# it, and two ninja runs in one tree under ctest -j race on its log and its outputs: they share a lock.
set(isolineMainBuildTreeLock isoline-main-build-tree)

# The api's preconditions, which end the process, one case of the canary each: Engine's constructor
# refuses a feature set not closed over its prerequisites, the accessors of a handle whose store is gone
# that return a reference into the store refuse to read it, and Imports refuses a host function of a type
# no store could define; and x86-64's convention table refuses another architecture's convention rather
# than read past its end. Each case is judged by its check's own text (PASS_REGULAR_EXPRESSION, which
# ignores the exit status), so that an abort elsewhere does not pass for it; the line the canary prints
# when the check let the call through fails it. The text around the check is the report row of the
# case's spelling (cmake/IsolineLanguageFeatures.cmake): a Require() reports through core-cpp's fail
# handler, a contract natively through the compiler's violation handler.
# The positions a contract-spelled check must be evaluated in, compiled as the libraries are.
add_library(isoline_canary_check_positions OBJECT canary/CheckPositions.cpp)
target_link_libraries(isoline_canary_check_positions PRIVATE isoline::core)
isoline_apply_target_policy(isoline_canary_check_positions)
_isoline_compile_with_language_features(isoline_canary_check_positions)
if(ISOLINE_CONTRACTS_PATH STREQUAL "native")
    # Compiled with the contracts' flags, which only GCC has: clang-tidy never sees it natively.
    set_target_properties(isoline_canary_check_positions PROPERTIES CXX_CLANG_TIDY "")
endif()
add_executable(isoline_require_canary canary/RequireCanary.cpp)
target_compile_definitions(isoline_require_canary PRIVATE ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
target_link_libraries(isoline_require_canary PRIVATE isoline_canary_check_positions isoline::core isoline::text)
isoline_apply_target_policy(isoline_require_canary TEST)
target_link_libraries(isoline_require_canary PRIVATE Catch2::Catch2) # testing/EngineRows.hpp's StringMaker
# Where contracts are native, the same canary with a violation handler that throws
# (canary/ThrowingHandler.cpp), for the contract-spelled cases: every contract sits in a noexcept
# function, so the exception ends the process where it is thrown, and never reaches main()'s catch.
if(ISOLINE_CONTRACTS_PATH STREQUAL "native")
    add_library(isoline_canary_throwing_handler OBJECT canary/ThrowingHandler.cpp)
    isoline_apply_target_policy(isoline_canary_throwing_handler)
    _isoline_compile_with_language_features(isoline_canary_throwing_handler)
    set_target_properties(isoline_canary_throwing_handler PROPERTIES CXX_CLANG_TIDY "")
    add_executable(isoline_require_canary_throwing_handler canary/RequireCanary.cpp)
    target_link_libraries(isoline_require_canary_throwing_handler
                          PRIVATE isoline_canary_throwing_handler isoline_canary_check_positions isoline::core
                                  isoline::text Catch2::Catch2)
    target_compile_definitions(isoline_require_canary_throwing_handler
                               PRIVATE ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
    isoline_apply_target_policy(isoline_require_canary_throwing_handler TEST)
    # The same, its calls compiled with the compiler's caller-side checking of declaration contracts, which a
    # consumer may turn on: a caller-side `pre` must still end the process, not let the handler's exception
    # reach the canary's try (docs/embedding.md). Rows: compilerId|flag.
    set(isolineContractClientCheckRows "GNU|-fcontracts-client-check=all")
    foreach(row IN LISTS isolineContractClientCheckRows)
        string(REPLACE "|" ";" columns "${row}")
        list(GET columns 0 clientCheckCompiler)
        list(GET columns 1 clientCheckFlag)
        if(clientCheckCompiler STREQUAL CMAKE_CXX_COMPILER_ID)
            add_executable(isoline_require_canary_client_check canary/RequireCanary.cpp)
            target_link_libraries(isoline_require_canary_client_check
                                  PRIVATE isoline_canary_throwing_handler isoline_canary_check_positions isoline::core
                                          isoline::text Catch2::Catch2)
            target_compile_options(isoline_require_canary_client_check PRIVATE ${clientCheckFlag})
            target_compile_definitions(isoline_require_canary_client_check
                                       PRIVATE ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
            isoline_apply_target_policy(isoline_require_canary_client_check TEST)
        endif()
    endforeach()
    # The other half of the lambda rule: a macro in a lambda that is not noexcept, inside a noexcept
    # function's try block, does not compile (canary/LambdaMayThrow.cpp). The target is built by its test
    # alone, which passes on the macro's static_assert.
    add_library(isoline_canary_lambda_may_throw OBJECT EXCLUDE_FROM_ALL canary/LambdaMayThrow.cpp)
    target_link_libraries(isoline_canary_lambda_may_throw PRIVATE isoline::core)
    isoline_apply_target_policy(isoline_canary_lambda_may_throw)
    _isoline_compile_with_language_features(isoline_canary_lambda_may_throw)
    set_target_properties(isoline_canary_lambda_may_throw PROPERTIES CXX_CLANG_TIDY "")
    add_test(NAME contract-lambda-may-throw-refused
             COMMAND "${CMAKE_COMMAND}" --build "${PROJECT_BINARY_DIR}" --target isoline_canary_lambda_may_throw)
    set_tests_properties(contract-lambda-may-throw-refused PROPERTIES LABELS unit TIMEOUT 300
        RESOURCE_LOCK "${isolineMainBuildTreeLock}"
        PASS_REGULAR_EXPRESSION "ISOLINE_PRECONDITION/ISOLINE_INVARIANT need a noexcept function")
endif()
# Sources that must not compile, each built by its test alone, which passes on the message naming why.
# Rows: name|source|feature (empty: on every compiler; else only where that feature is native)|message.
set(isolineCompileFailRows
    "fixed-text-unterminated|compile-fail/FixedTextUnterminated.cpp||fixedTextNeedsANulTerminatedLiteral"
    "annotation-missing|compile-fail/AnnotationMissing.cpp|annotations|Unannotated::Bare has no FixedText annotation"
    "annotation-twice|compile-fail/AnnotationTwice.cpp|annotations|Doubled::Twice has 2 FixedText annotations"
    "declaration-contract-may-throw|compile-fail/DeclarationContractMayThrow.cpp|contracts|ISOLINE_PRE/ISOLINE_POST need a noexcept member function"
    "declaration-contract-on-free-function|compile-fail/DeclarationContractOnFreeFunction.cpp|contracts|ISOLINE_PRE/ISOLINE_POST need a noexcept member function"
    "declaration-contract-on-class-template|compile-fail/DeclarationContractOnClassTemplate.cpp|contracts|ISOLINE_PRE/ISOLINE_POST stay off a class template's members"
    "c-mirror-constant-without-row|compile-fail/CMirrorConstantWithoutRow.cpp|reflection|KindRows: fixture_kind_enum::FIXTURE_KIND_ADDED [(]2[)] has no row"
    "c-layout-member-without-row|compile-fail/CLayoutMemberWithoutRow.cpp|reflection|fixture_limits_t: member added has no ISOLINE_LAYOUT_FIELD row")
foreach(row IN LISTS isolineCompileFailRows)
    string(REPLACE "|" ";" columns "${row}")
    list(GET columns 0 failName)
    list(GET columns 1 failSource)
    list(GET columns 2 failFeature)
    list(GET columns 3 failMessage)
    set(failTarget isoline_compile_fail_${failName})
    string(REPLACE "-" "_" failTarget "${failTarget}")
    if(failFeature STREQUAL "")
        add_library(${failTarget} OBJECT ${failSource})
        target_link_libraries(${failTarget} PRIVATE isoline::core)
        isoline_apply_target_policy(${failTarget})
        set_target_properties(${failTarget} PROPERTIES CXX_CLANG_TIDY "")
    else()
        isoline_add_reflection_check(${failTarget} FEATURE ${failFeature} SOURCES ${failSource}
                                     LINK_LIBRARIES isoline::core)
        if(NOT TARGET ${failTarget})
            continue()
        endif()
        if(failFeature STREQUAL "contracts")
            # Read as the noexcept rule's check reads the headers: through the proving expansion.
            target_include_directories(${failTarget} BEFORE PRIVATE "${ISOLINE_CONTRACTS_PROOF_DIR}")
        endif()
    endif()
    set_target_properties(${failTarget} PROPERTIES EXCLUDE_FROM_ALL ON)
    add_test(NAME compile-fail-${failName}
             COMMAND "${CMAKE_COMMAND}" --build "${PROJECT_BINARY_DIR}" --target ${failTarget})
    set_tests_properties(compile-fail-${failName} PROPERTIES LABELS unit TIMEOUT 300
                         RESOURCE_LOCK "${isolineMainBuildTreeLock}"
                         PASS_REGULAR_EXPRESSION "${failMessage}")
endforeach()

# The consumers of isoline/Contracts.hpp, the generated header that fixes the package's declaration
# contracts, one compile each (tests/contracts-consumer/Consumer.cpp), built by its test alone and never
# linked to isoline::core, whose interface would give it the package's flags. Rows:
# name|path|compilerId|standard|flags|message: where contracts took that path and the compiler is
# compilerId (`*` any), the unit compiles at the standard with the flags; an empty message expects it to
# compile, any other the build to fail naming it. A native package refuses a unit compiled without
# contracts; the fallback asks nothing, so a unit compiled with them reads the same nothing.
set(isolineContractsConsumerRefusal "isoline was built with declaration contracts [(]ISOLINE_DECLARATION_CONTRACTS is 1[)]")
set(isolineContractsConsumerRows
    "cxx23|native|GNU|23||${isolineContractsConsumerRefusal}"
    "without-contracts|native|GNU|26|-fno-contracts|${isolineContractsConsumerRefusal}"
    "as-the-package-asks|native|GNU|26||"
    "cxx23|fallback|*|23||"
    "with-contracts|fallback|GNU|26|-fcontracts|")
foreach(row IN LISTS isolineContractsConsumerRows)
    if(NOT row MATCHES "^([a-z0-9-]+)[|](native|fallback)[|]([^|]+)[|]([0-9]+)[|]([^|]*)[|](.*)$")
        message(FATAL_ERROR "isolineContractsConsumerRows: malformed row: ${row}")
    endif()
    set(consumerName "${CMAKE_MATCH_1}")
    set(consumerPath "${CMAKE_MATCH_2}")
    set(consumerCompiler "${CMAKE_MATCH_3}")
    set(consumerStandard "${CMAKE_MATCH_4}")
    separate_arguments(consumerFlags UNIX_COMMAND "${CMAKE_MATCH_5}")
    set(consumerMessage "${CMAKE_MATCH_6}")
    # A standard this CMake cannot ask the compiler for is left out, as a generate-time error otherwise:
    # Ubuntu 24.04's CMake 3.28 knows no C++26 for GCC 14 (the s390x container).
    if(NOT consumerPath STREQUAL ISOLINE_CONTRACTS_PATH
       OR NOT (consumerCompiler STREQUAL "*" OR consumerCompiler STREQUAL CMAKE_CXX_COMPILER_ID)
       OR NOT "cxx_std_${consumerStandard}" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
        continue()
    endif()
    set(consumerTarget "isoline_contracts_consumer_${consumerName}")
    string(REPLACE "-" "_" consumerTarget "${consumerTarget}")
    add_library(${consumerTarget} OBJECT EXCLUDE_FROM_ALL contracts-consumer/Consumer.cpp)
    target_include_directories(${consumerTarget} PRIVATE "${PROJECT_BINARY_DIR}/include")
    set(consumerExpected 0)
    if(consumerPath STREQUAL "native")
        set(consumerExpected 1)
    endif()
    target_compile_definitions(${consumerTarget} PRIVATE ISOLINE_EXPECTED_DECLARATION_CONTRACTS=${consumerExpected})
    set_target_properties(${consumerTarget} PROPERTIES CXX_STANDARD ${consumerStandard} CXX_STANDARD_REQUIRED ON
                                                       CXX_EXTENSIONS OFF)
    target_compile_options(${consumerTarget} PRIVATE ${consumerFlags})
    isoline_apply_target_policy(${consumerTarget})
    set_target_properties(${consumerTarget} PROPERTIES CXX_CLANG_TIDY "")
    add_test(NAME contracts-consumer-${consumerName}
             COMMAND "${CMAKE_COMMAND}" --build "${PROJECT_BINARY_DIR}" --target ${consumerTarget})
    set_tests_properties(contracts-consumer-${consumerName} PROPERTIES LABELS unit TIMEOUT 300
                         RESOURCE_LOCK "${isolineMainBuildTreeLock}")
    if(NOT consumerMessage STREQUAL "")
        set_tests_properties(contracts-consumer-${consumerName} PROPERTIES PASS_REGULAR_EXPRESSION "${consumerMessage}")
    endif()
endforeach()

# Where contracts are native, the proving <isoline/Contracts.hpp> expands the macros as the installed one does,
# its noexcept proof aside: the proof reads the declarations as they are installed.
if(ISOLINE_CONTRACTS_PATH STREQUAL "native")
    add_test(NAME contracts-expansion
             COMMAND "${CMAKE_COMMAND}" "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
                     "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/contracts-consumer/Expansion.cpp"
                     "-DINSTALLED_DIR=${PROJECT_BINARY_DIR}/include" "-DPROOF_DIR=${ISOLINE_CONTRACTS_PROOF_DIR}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/contracts-expansion.cmake")
    set_tests_properties(contracts-expansion PROPERTIES LABELS lint TIMEOUT 60)
    # A consumer of the other mode's header does not link with this mode's library.
    add_executable(isoline_contracts_mode_mismatch EXCLUDE_FROM_ALL contracts-consumer/Mismatch.cpp)
    target_include_directories(isoline_contracts_mode_mismatch BEFORE PRIVATE "${ISOLINE_CONTRACTS_SUBSTITUTE_DIR}")
    target_link_libraries(isoline_contracts_mode_mismatch PRIVATE isoline::core)
    isoline_apply_target_policy(isoline_contracts_mode_mismatch)
    set_target_properties(isoline_contracts_mode_mismatch PROPERTIES CXX_CLANG_TIDY "")
    add_test(NAME contracts-mode-mismatch
             COMMAND "${CMAKE_COMMAND}" --build "${PROJECT_BINARY_DIR}" --target isoline_contracts_mode_mismatch)
    set_tests_properties(contracts-mode-mismatch PROPERTIES LABELS unit TIMEOUT 300
                         RESOURCE_LOCK "${isolineMainBuildTreeLock}"
                         PASS_REGULAR_EXPRESSION "undefined (reference to|symbol:?) [^\n]*declaration_contracts_0")
endif()

# The cases, read from the table the canary itself includes, one ISOLINE_REQUIRE_CANARY_CASE line each.
set(isolineRequireCanaryTable "${CMAKE_CURRENT_SOURCE_DIR}/canary/RequireCanaryCases.def")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${isolineRequireCanaryTable}")
file(STRINGS "${isolineRequireCanaryTable}" isolineRequireCanaryCases REGEX "^ISOLINE_REQUIRE_CANARY_CASE[(]")
foreach(canaryCase IN LISTS isolineRequireCanaryCases)
    if(NOT canaryCase MATCHES "^ISOLINE_REQUIRE_CANARY_CASE[(][A-Za-z]+, \"([a-z-]+)\", (contract|require|pre|post), \"([^\"]+)\"[)]$")
        message(FATAL_ERROR "RequireCanaryCases.def: malformed case: ${canaryCase}")
    endif()
    set(canaryName "${CMAKE_MATCH_1}")
    set(canarySpelling "${CMAKE_MATCH_2}")
    set(canaryCheck "${CMAKE_MATCH_3}")
    isoline_contract_report_pattern(COMPILER "${CMAKE_CXX_COMPILER_ID}" PATH "${ISOLINE_CONTRACTS_PATH}"
                                    SPELLING ${canarySpelling} OUT_PREFIX canaryPrefix OUT_SUFFIX canarySuffix)
    if(NOT DEFINED canaryPrefix)
        message(FATAL_ERROR "RequireCanaryCases.def: no report row for ${CMAKE_CXX_COMPILER_ID}, "
                            "${ISOLINE_CONTRACTS_PATH}, ${canarySpelling} (cmake/IsolineLanguageFeatures.cmake)")
    endif()
    add_test(NAME isoline_require_canary.${canaryName} COMMAND isoline_require_canary ${canaryName})
    isoline_contract_is_unchecked(COMPILER "${CMAKE_CXX_COMPILER_ID}" PATH "${ISOLINE_CONTRACTS_PATH}"
                                  SPELLING ${canarySpelling} OUT canaryUnchecked)
    if(canaryUnchecked)
        # Nothing is compiled to check it on this path: the case passes on the call going through, and a
        # report of its check fails it.
        set_tests_properties(isoline_require_canary.${canaryName} PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "require-canary: ${canaryName}: the check let the call through"
            FAIL_REGULAR_EXPRESSION "${canaryCheck}")
    else()
        set_tests_properties(isoline_require_canary.${canaryName} PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "${canaryPrefix}${canaryCheck}${canarySuffix}"
            FAIL_REGULAR_EXPRESSION "the check let the call through")
    endif()
    if(TARGET isoline_require_canary_throwing_handler AND NOT canarySpelling STREQUAL "require")
        add_test(NAME isoline_require_canary_throwing_handler.${canaryName}
                 COMMAND isoline_require_canary_throwing_handler ${canaryName})
        set_tests_properties(isoline_require_canary_throwing_handler.${canaryName} PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "throwing-handler: ${canaryCheck}"
            FAIL_REGULAR_EXPRESSION "the check let the call through")
    endif()
    if(TARGET isoline_require_canary_client_check AND canarySpelling MATCHES "^(pre|post)$")
        add_test(NAME isoline_require_canary_client_check.${canaryName}
                 COMMAND isoline_require_canary_client_check ${canaryName})
        set_tests_properties(isoline_require_canary_client_check.${canaryName} PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "throwing-handler: ${canaryCheck}"
            FAIL_REGULAR_EXPRESSION "the check let the call through")
    endif()
endforeach()

# The C++ module support table (cmake/IsolineModuleSupport.cmake), in script mode: its floors, refusals
# and generator rows, and the same-LLVM rule for clang-tidy, each a row of expected verdicts.
add_test(NAME module-support
         COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_SOURCE_DIR}/tests/cmake/module-support_test.cmake")
set_tests_properties(module-support PROPERTIES LABELS lint TIMEOUT 60)

# Which clang-tidy ISOLINE_CLANG_TIDY runs (cmake/IsolineClangTidy.cmake), in script mode: the names tried and the
# refusal of a clang-tidy older than the compiler, each a row of expected verdicts.
add_test(NAME clang-tidy-selection
         COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_SOURCE_DIR}/tests/cmake/clang-tidy-selection_test.cmake")
set_tests_properties(clang-tidy-selection PROPERTIES LABELS lint TIMEOUT 60)

# How check-install tells that an installed file names a path of the build (tests/cmake/check-install-paths.cmake),
# in script mode, beside the install tests that use it and registered with or without them.
add_test(NAME check-install-paths
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/check-install-paths"
                 -P "${PROJECT_SOURCE_DIR}/tests/cmake/check-install-paths_test.cmake")
set_tests_properties(check-install-paths PROPERTIES LABELS lint TIMEOUT 60)
# How a documentation example is run and held to its golden output (examples/cmake/RunDocExample.cmake): a changed
# line, stderr or exit status fails it, and so does a file read that the example does not declare as data.
add_test(NAME docs-example-harness
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/docs-example-harness"
                 -P "${PROJECT_SOURCE_DIR}/tests/cmake/DocExampleHarness_test.cmake")
set_tests_properties(docs-example-harness PROPERTIES LABELS "docs;lint" TIMEOUT 60)
# A compiler the table refuses because CMake cannot scan its modules (Apple Clang, clang-cl) gets the
# tripwire that probes CMake itself, module-scanning-tripwire (cmake/IsolineModules.cmake).
isoline_add_module_tripwires()
# The opt-in, from the other side: a build with ISOLINE_MODULES OFF builds nothing of modules (no module
# target, no scan). It reads the Ninja build files, so it is registered under a Ninja generator only.
if(NOT ISOLINE_MODULES AND CMAKE_GENERATOR MATCHES "^Ninja")
    add_test(NAME modules-off-build
             COMMAND "${CMAKE_COMMAND}" "-DBUILD_DIR=${PROJECT_BINARY_DIR}"
                     -P "${PROJECT_SOURCE_DIR}/tests/cmake/expect-no-module-build.cmake")
    set_tests_properties(modules-off-build PROPERTIES LABELS lint TIMEOUT 60)
endif()

# The binaries the coverage report reads (cmake/IsolineCoverage.cmake): every test executable, and the C
# API's shared library, whose code the C tests reach through it. A test executable of each kind stands for
# the rule that lists it.
set(isolineRequiredCoverageBinaries "$<TARGET_FILE:isoline_test>" "$<TARGET_FILE:isoline_spec_runner>")
if(TARGET isoline_c_shared)
    list(APPEND isolineRequiredCoverageBinaries "$<TARGET_FILE:isoline_c_shared>" "$<TARGET_FILE:isoline_c_test>")
endif()
add_test(NAME coverage-binaries
         COMMAND "${CMAKE_COMMAND}" "-DLIST=${ISOLINE_COVERAGE_BINARIES_FILE}"
                 "-DREQUIRED=${isolineRequiredCoverageBinaries}" -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckCoverageBinaries.cmake")
set_tests_properties(coverage-binaries PROPERTIES LABELS lint)

# The platform row's selection (cmake/IsolinePlatform.cmake), in script mode: an operating system without a
# row fails the configure with a message naming the pair, an unknown architecture maps to Other, and every row
# partitions the row files into the ones it selects and their alternatives (the build identity's excuse).
add_test(NAME platform.unknownPlatformFailsTheConfigure
         COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_SOURCE_DIR}/tests/platform/UnknownPlatformConfigure.cmake")
set_tests_properties(platform.unknownPlatformFailsTheConfigure PROPERTIES LABELS lint TIMEOUT 60)

# Address-space exhaustion is a refusal, never a crash (src/isoline/runtime/ReservedMemoryAllocator.hpp): a
# process of its own under prlimit's 12 GiB address-space cap, so that no setrlimit leaks into another test.
# Natively only: a sanitizer's shadow memory defeats an address-space cap, and a cross build's emulator would
# be capped instead of the test.
if(ISOLINE_PRLIMIT AND NOT CMAKE_CROSSCOMPILING AND NOT ISOLINE_SANITIZE)
    add_executable(isoline_address_space_exhaustion platform/AddressSpaceExhaustion.cpp)
    target_link_libraries(isoline_address_space_exhaustion PRIVATE isoline::core)
    isoline_apply_target_policy(isoline_address_space_exhaustion TEST)
    add_test(NAME platform.addressSpaceExhaustionIsARefusal
             COMMAND "${ISOLINE_PRLIMIT}" --as=12884901888 -- $<TARGET_FILE:isoline_address_space_exhaustion>)
    set_tests_properties(platform.addressSpaceExhaustionIsARefusal PROPERTIES LABELS "unit;guardpages" TIMEOUT 120)
endif()

# The shadow-stack proof (P7 Decisions "Shadow-stack proof: probe first, then require"). The probe program is
# built everywhere, so that a job whose build does not ask for shadow stacks (the arm64 GCS step) can still ask
# whether its runner could enforce them. In a build that asks for them, platform.shadowStackEnforceable says
# whether this runner can, a visible skip with its reason where it cannot; platform.shadowStackEnforced, built
# and run as every test of the build, fails where the runner can but this process runs without, and skips alike
# where it cannot.
add_executable(isoline_shadow_stack_enforcement platform/ShadowStackEnforcement.cpp)
target_link_libraries(isoline_shadow_stack_enforcement PRIVATE isoline::core)
isoline_apply_target_policy(isoline_shadow_stack_enforcement TEST)
if(ISOLINE_SHADOW_STACK)
    # One row per ctest: its name, and the proof the program is asked for.
    foreach(row IN ITEMS "platform.shadowStackEnforceable|enforceable" "platform.shadowStackEnforced|enforced")
        string(REPLACE "|" ";" row "${row}")
        list(GET row 0 name)
        list(GET row 1 proof)
        add_test(NAME ${name} COMMAND isoline_shadow_stack_enforcement ${proof})
        set_tests_properties(${name} PROPERTIES LABELS "unit;shadow-stack" SKIP_RETURN_CODE 77 TIMEOUT 60)
    endforeach()
endif()

# The coverage ratchet's checker, tested on fixture reports: it needs Python, not a coverage build.
# The Python tests name the interpreter by its path, not as the imported target Python3::Interpreter:
# CMake runs an executable target through CMAKE_CROSSCOMPILING_EMULATOR, and a cross build's emulator
# (qemu, wine) cannot run the host's python. A path runs as it is, on the host, in every tree.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME coverage-check-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/coverage-check_test.py")
    set_tests_properties(coverage-check-selftest PROPERTIES LABELS lint)
    # The spec importer's translation: which commands become skip lines, and which fail the import.
    add_test(NAME import-spec-tests-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/import-spec-tests_test.py")
    set_tests_properties(import-spec-tests-selftest PROPERTIES LABELS lint)
    # docs/conformance.md lists exactly the excluded files and the assertions the GC cut skips.
    add_test(NAME conformance-doc-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-conformance.py")
    set_tests_properties(conformance-doc-current PROPERTIES LABELS lint)
    # The derived spec scripts the compiled engine runs are what scripts/derive-spec-tests.py derives from the
    # imports they name; and docs/conformance.md pins the compiled engine's deferred skips as their sum.
    add_test(NAME spec-derived-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/derive-spec-tests.py" --check)
    set_tests_properties(spec-derived-current PROPERTIES LABELS lint)
    add_test(NAME check-conformance-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-conformance_test.py")
    set_tests_properties(check-conformance-selftest PROPERTIES LABELS lint)
    # The Spectre select survives optimization (docs/interpreter.md, "Spectre"): every memory-0 load and
    # store and every bulk operation of an optimized ELF build feeds its access from a sign select under every
    # dispatch it builds: the tail-call handlers, the threaded dispatch's labels and the switch loop's cases, and
    # those of the loops that run debug code
    # (scripts/check-spectre-select.py, which traces the select's value to the access's address),
    # and the checker's own fixtures. Unoptimized, sanitized or coverage builds keep the mask's arithmetic as
    # written, so only an optimized one can lose it. Switch is built always, so every optimized ELF build runs it.
    # Nothing thread-affine is live across a fiber switch (P12 D7, AGENT.md): no thread_local in the library's
    # sources, and the switch sites are the few noinline functions scripts/check-thread-local.py lists, with no
    # errno read after their switch and no JitWriteScope in them; and the checker's own fixtures.
    add_test(NAME check-thread-local
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-thread-local.py")
    set_tests_properties(check-thread-local PROPERTIES LABELS lint)
    add_test(NAME check-thread-local-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-thread-local_test.py")
    set_tests_properties(check-thread-local-selftest PROPERTIES LABELS lint)
    add_test(NAME check-spectre-select-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-spectre-select_test.py")
    set_tests_properties(check-spectre-select-selftest PROPERTIES LABELS lint)
    # The switch dispatch's layout, by which it runs up to a third slower or not (scripts/check-dispatch-layout.py), in
    # an optimized x86-64 build by Clang, whose options set it, and the checker's own fixtures.
    add_test(NAME check-dispatch-layout-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-dispatch-layout_test.py")
    set_tests_properties(check-dispatch-layout-selftest PROPERTIES LABELS lint)
    get_property(isolineDispatchNames GLOBAL PROPERTY ISOLINE_INTERPRETER_DISPATCH_NAMES)
    # The switch and threaded dispatches run debug code in functions of their own.
    set(isolineSpectreDispatches ${isolineDispatchNames})
    foreach(name IN ITEMS switch threaded)
        if(name IN_LIST isolineDispatchNames)
            list(APPEND isolineSpectreDispatches "${name}-debug")
        endif()
    endforeach()
    # The target's objdump where the toolchain names one (CMAKE_OBJDUMP: a cross build's
    # s390x-linux-gnu-objdump), so that the checker reads a cross build's objects, then skips an ISA it has
    # no rule for (SKIP_RETURN_CODE below) rather than failing to read them.
    if(CMAKE_OBJDUMP)
        set(ISOLINE_OBJDUMP "${CMAKE_OBJDUMP}" CACHE FILEPATH "The objdump interpreter-spectre-select reads with")
    endif()
    find_program(ISOLINE_OBJDUMP NAMES objdump llvm-objdump)
    if(isolineDispatchNames AND ISOLINE_OBJDUMP AND NOT WIN32 AND NOT APPLE
       AND CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$" AND NOT ISOLINE_SANITIZE
       AND NOT ISOLINE_COVERAGE)
        add_test(NAME interpreter-spectre-select
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-spectre-select.py"
                         --objdump "${ISOLINE_OBJDUMP}" --dispatches "${isolineSpectreDispatches}"
                         --object "$<TARGET_OBJECTS:isoline_core>")
        # Objects a disassembler reads but the checker has no ISA for (s390x) are a visible skip, not a pass
        # and not a failure: the script's SKIP_STATUS.
        set_tests_properties(interpreter-spectre-select PROPERTIES LABELS "lint;interpreter" SKIP_RETURN_CODE 77)
        # Not in a MinSizeRel build: a compiler that optimizes for size need not align a loop, so the dispatch may cross a
        # line there.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT CMAKE_BUILD_TYPE STREQUAL "MinSizeRel")
            # An object of another ISA is a visible skip, as above, and so is a Clang without the option that keeps the
            # cases' ends apart (src/isoline/interpreter/CMakeLists.txt probes it).
            set(isolineDispatchLayoutSkip)
            if(NOT ISOLINE_CLANG_KEEPS_CASE_ENDS)
                set(isolineDispatchLayoutSkip --skip "this Clang has no -mllvm -enable-tail-merge")
            endif()
            add_test(NAME interpreter-dispatch-layout
                     COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-dispatch-layout.py"
                             --objdump "${ISOLINE_OBJDUMP}" --object "$<TARGET_OBJECTS:isoline_core>"
                             ${isolineDispatchLayoutSkip})
            set_tests_properties(interpreter-dispatch-layout PROPERTIES LABELS "lint;interpreter" SKIP_RETURN_CODE 77)
        endif()
    endif()
    # README.md's badges block is the one scripts/badges.py generates, every static badge's evidence still
    # matches, and the endpoint JSON CI publishes is valid, unknown on a missing or failed input.
    add_test(NAME badges-readme-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/badges.py" readme)
    set_tests_properties(badges-readme-current PROPERTIES LABELS lint)
    add_test(NAME badges-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/badges_test.py")
    set_tests_properties(badges-selftest PROPERTIES LABELS lint)
    # The pinned-tool fetcher's lock rows, digest check and cache, on fixture archives: offline.
    add_test(NAME fetch-tools-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-tools_test.py")
    set_tests_properties(fetch-tools-selftest PROPERTIES LABELS lint)
    # The coverage shards' partition: disjoint, covering the suite, balanced by the measured seconds.
    add_test(NAME ctest-shards-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/ctest-shards_test.py")
    set_tests_properties(ctest-shards-selftest PROPERTIES LABELS lint)
    # The Build workflow's lanes (docs/ci.md): which events run which, and each lane's matrices.
    add_test(NAME ci-plan-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/ci-plan_test.py")
    set_tests_properties(ci-plan-selftest PROPERTIES LABELS lint)
    # The website's pages hold no code of their own, and show every example made for them (scripts/site-gate.sh):
    # the lint's rules; the real run, against the build tree's manifest, is docs-examples-lint (examples/website/).
    add_test(NAME check-site-pages-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-site-pages_test.py")
    # The generated blocks of the documentation stay on their pages (scripts/generated-blocks.txt).
    # A cross build's generator programs run under its emulator (wine, qemu): one argument, split as a shell would.
    set(isolineBlocksEmulator "")
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        string(REPLACE ";" "' '" isolineBlocksEmulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
        set(isolineBlocksEmulator --emulator "'${isolineBlocksEmulator}'")
    endif()
    add_test(NAME generated-blocks-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-generated-blocks.py"
                     --bin-dir "${PROJECT_BINARY_DIR}" ${isolineBlocksEmulator})
    add_test(NAME check-generated-blocks-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-generated-blocks_test.py")
    # A generated block that quotes a CMake file's message (scripts/quote-cmake-message.py).
    add_test(NAME quote-cmake-message-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/quote-cmake-message_test.py")
    # The WASI host's tables of packages and functions, which generated blocks print (scripts/wasi-functions.py).
    add_test(NAME wasi-functions-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/wasi-functions_test.py")
    # The built site's checker (scripts/check-site.py): links, fragments, reachability, the published version.
    add_test(NAME check-site-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-site_test.py")
    set_tests_properties(check-site-pages-selftest generated-blocks-current check-generated-blocks-selftest
                         quote-cmake-message-selftest wasi-functions-selftest check-site-selftest
                         PROPERTIES LABELS "docs;lint")
    # The website's toolchain is pinned by version and hash, every transitive package included, and its MkDocs hook
    # stamps the site with this version and is published only on purpose (website/hooks/isoline.py).
    add_test(NAME docs-requirements-hashed
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-requirements-hashed.py"
                     "${PROJECT_SOURCE_DIR}/scripts/site-requirements.txt")
    add_test(NAME docs-requirements-hashed-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-requirements-hashed_test.py")
    add_test(NAME docs-hook-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/website/hooks/isoline_test.py")
    set_tests_properties(docs-requirements-hashed docs-requirements-hashed-selftest docs-hook-selftest
                         PROPERTIES LABELS "docs;lint")
    # What needs MkDocs itself, at the pinned versions: a Python whose environment has them, such as the venv
    # scripts/site-gate.sh makes from scripts/site-requirements.txt. Without one these are not registered.
    set(ISOLINE_DOCS_PYTHON "" CACHE FILEPATH
        "A Python with the website's pinned toolchain (scripts/site-requirements.txt), for the docs CTests")
    set(isolineDocsReason "ISOLINE_DOCS_PYTHON is not set")
    if(ISOLINE_DOCS_PYTHON)
        execute_process(COMMAND "${ISOLINE_DOCS_PYTHON}" -I -c "import mkdocs, material, pymdownx"
                        RESULT_VARIABLE isolineDocsImport OUTPUT_QUIET ERROR_QUIET)
        if(isolineDocsImport EQUAL 0)
            set(isolineDocsReason "")
        else()
            set(isolineDocsReason "ISOLINE_DOCS_PYTHON (${ISOLINE_DOCS_PYTHON}) cannot import mkdocs")
        endif()
    endif()
    if(isolineDocsReason)
        message(STATUS "[isoline] docs: docs-snippets-options and docs-site-strict not registered: "
                       "${isolineDocsReason}")
    else()
        # The two snippet options the pages rely on hold at the pinned version (scripts/testdata/mkdocs-snippets/).
        add_test(NAME docs-snippets-options
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/mkdocs-snippets_test.py"
                         --python "${ISOLINE_DOCS_PYTHON}")
        # The site itself, strict: a page out of the navigation, a dead link or anchor, a missing include fails it.
        add_test(NAME docs-site-strict
                 COMMAND "${CMAKE_COMMAND}" -E env NO_MKDOCS_2_WARNING=1
                         "${ISOLINE_DOCS_PYTHON}" -m mkdocs build --strict --quiet
                         --config-file "${PROJECT_SOURCE_DIR}/mkdocs.yml" --site-dir "${PROJECT_BINARY_DIR}/docs-site"
                 WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
        set_tests_properties(docs-snippets-options docs-site-strict PROPERTIES LABELS "docs;lint")
        set_tests_properties(docs-site-strict PROPERTIES FIXTURES_SETUP docs-site)
        # The API reference, written into that site by the pinned Doxygen (ISOLINE_DOXYGEN, from
        # scripts/fetch-tools.py --tool doxygen) and held to the surface; then the whole site as it was built: every
        # link and fragment, and every page reached. Without Doxygen the site's links into /api/ cannot hold.
        set(ISOLINE_DOXYGEN "" CACHE FILEPATH
            "The pinned Doxygen (scripts/fetch-tools.py --tool doxygen), for the docs CTests")
        if(ISOLINE_DOXYGEN)
            add_test(NAME docs-doxygen
                     COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/docs-doxygen.py"
                             --doxygen "${ISOLINE_DOXYGEN}" --build-dir "${PROJECT_BINARY_DIR}"
                             --site "${PROJECT_BINARY_DIR}/docs-site")
            add_test(NAME docs-site-check
                     COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-site.py"
                             --allow "${PROJECT_SOURCE_DIR}/scripts/site-unreachable.txt"
                             "${PROJECT_BINARY_DIR}/docs-site")
            set_tests_properties(docs-doxygen docs-site-check PROPERTIES LABELS "docs;lint" TIMEOUT 600)
            set_tests_properties(docs-doxygen PROPERTIES FIXTURES_REQUIRED docs-site FIXTURES_SETUP docs-api)
            set_tests_properties(docs-site-check PROPERTIES FIXTURES_REQUIRED "docs-site;docs-api")
        else()
            message(STATUS "[isoline] docs: docs-doxygen and docs-site-check not registered: "
                           "ISOLINE_DOXYGEN is not set")
        endif()
    endif()
    # The x86-simd-tiers-sde job's runner (P5b D27): each SDE chip's rule, and when a spec directory joins it.
    add_test(NAME simd-tiers-sde-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/simd-tiers-sde_test.py")
    set_tests_properties(simd-tiers-sde-selftest PROPERTIES LABELS lint)
    # Whether a change affects Windows, for the local Windows gate (docs/windows-gate.md): each rule's rows, the
    # diff parser, and the exit codes against a repository of its own.
    add_test(NAME windows-affected-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/windows-affected_test.py")
    set_tests_properties(windows-affected-selftest PROPERTIES LABELS lint)
    # That gate passes only when ctest's report says every selected entry ran, driven with a fake cmake and ctest.
    # The gate is a Linux script (flock, /proc/meminfo).
    if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME windows-gate-selftest
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/windows-gate_test.py")
        set_tests_properties(windows-gate-selftest PROPERTIES LABELS lint)
    endif()
    # The fuzz tables (docs/fuzzing.md, "The fuzz-target table"): tests/fuzz/targets.txt against the harnesses,
    # FuzzTools.hpp, the build presets and the workflow that reads it, and scripts/build-kinds.txt's caps against
    # the capped tests' (scripts/fuzz-tables.py reads both).
    add_test(NAME fuzz-targets-table
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tests/fuzz/targets_test.py")
    add_test(NAME fuzz-build-kinds-table
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/build-kinds_test.py")
    set_tests_properties(fuzz-targets-table fuzz-build-kinds-table PROPERTIES LABELS lint)
    # The dictionaries the table's rows name are what the readers' own tables say.
    add_test(NAME fuzz-dictionaries-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/make-fuzz-dictionaries.py" --check)
    add_test(NAME make-fuzz-dictionaries-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/make-fuzz-dictionaries_test.py")
    set_tests_properties(fuzz-dictionaries-current make-fuzz-dictionaries-selftest PROPERTIES LABELS lint)
    # OSS-Fuzz's build of them (docs/fuzzing.md, "OSS-Fuzz"): each row's fuzzer, options and seed corpus.
    add_test(NAME oss-fuzz-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/oss-fuzz_test.py")
    # The libFuzzer that CI's build of that mode links, in place of the one of OSS-Fuzz's images.
    add_test(NAME oss-fuzz-engine-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/oss-fuzz-engine_test.py")
    set_tests_properties(oss-fuzz-selftest oss-fuzz-engine-selftest PROPERTIES LABELS lint TIMEOUT 120)
    # The fuzz campaign driver (P15a D3-D5; docs/fuzzing.md, "A milestone's campaign"): D4's arithmetic, the hour
    # credit, the findings, the matrix, and the crash custody against a fake fuzzer that prints a marker.
    add_test(NAME fuzz-campaign-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fuzz-campaign_test.py")
    set_tests_properties(fuzz-campaign-selftest PROPERTIES LABELS lint)
    # The fuzz campaign workflow (P15a Task 4): its matrix from the table, sealed uploads only, the custody check after
    # every campaign job, the deploy key in two jobs that run no fuzzer, no traced fuzz step.
    add_test(NAME fuzz-campaign-workflow
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/tests/ci/fuzz_campaign_workflow_test.py")
    set_tests_properties(fuzz-campaign-workflow PROPERTIES LABELS lint)
    # The self-hosted runners' watchdog (docs/ci.md): when it turns the switch off, and that it never turns it on.
    add_test(NAME drop-unused-apt-sources-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/drop-unused-apt-sources_test.py")
    set_tests_properties(drop-unused-apt-sources-selftest PROPERTIES LABELS lint)
    # The hosted runners' builds (docs/ci.md, "Room for a hosted build"): what the script frees, logs and returns.
    add_test(NAME hosted-build-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/hosted-build_test.py")
    set_tests_properties(hosted-build-selftest PROPERTIES LABELS lint)
    # The wait of CI's jobs for their compile cache.
    add_test(NAME wait-for-pace-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/wait-for-pace_test.py")
    set_tests_properties(wait-for-pace-selftest PROPERTIES LABELS lint TIMEOUT 120)
    # The build trees' download (docs/ci.md, "Build once, test in shards"), against a server of its own.
    add_test(NAME fetch-artifact-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-artifact_test.py")
    set_tests_properties(fetch-artifact-selftest PROPERTIES LABELS lint TIMEOUT 120)
    add_test(NAME nightly-run-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/nightly-run_test.py")
    set_tests_properties(nightly-run-selftest PROPERTIES LABELS lint)
    add_test(NAME runner-watchdog-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/runner-watchdog_test.py")
    set_tests_properties(runner-watchdog-selftest PROPERTIES LABELS lint)
    # The project board's automation (docs/project-board.md): the Status transitions, their routes and whole runs,
    # and the project's setup plan, each against a fake GitHub: offline.
    add_test(NAME project-status-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/project-status_test.py")
    add_test(NAME project-setup-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/project-setup_test.py")
    set_tests_properties(project-status-selftest project-setup-selftest PROPERTIES LABELS lint)
    # The quick lane's clang-tidy selection: a change selects every unit that includes it, at any depth.
    add_test(NAME tidy-selection-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/tidy-selection_test.py")
    set_tests_properties(tidy-selection-selftest PROPERTIES LABELS lint)
    # The encoding oracles' checker, against a fake llvm-mc: every way a disassembly must fail it, per triple.
    add_test(NAME check-encodings-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-encodings_test.py")
    set_tests_properties(check-encodings-selftest PROPERTIES LABELS lint)
    # Only verifyObject and acceptFromTrustedChannel parse an object's envelope (P8 D11): no other caller of
    # cache::detail::parseObject hands unverified bytes to the loader. The other seams of the trust boundary
    # have their roots too: detail::sealObject, detail::verifyObject, and the public acceptFromTrustedChannel,
    # whose in-tree callers are named (scripts/check-parse-object-roots.py, over src/ and tests/). And the
    # checker's own fixtures.
    add_test(NAME parse-object-roots
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-parse-object-roots.py"
                     "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/tests")
    set_tests_properties(parse-object-roots PROPERTIES LABELS lint)
    add_test(NAME check-parse-object-roots-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-parse-object-roots_test.py")
    set_tests_properties(check-parse-object-roots-selftest PROPERTIES LABELS lint)
    # Engine-free (P8 rule 0): the cache's link probe holds no engine symbol and no function that maps
    # executable memory or installs a fault handler (scripts/check-engine-free.py), read with nm, or dumpbin
    # where there is none. The probe links core-cpp statically; on a shared build the script refuses to run,
    # since the probe alone would hide the libraries' symbols. And the checker's own fixtures.
    # Portable ranges: no first-party source uses a C++23 range adaptor that a supported standard library lacks
    # (scripts/check-portable-ranges.py; Apple's libc++ lacks views::chunk, enumerate, stride and others, which
    # libstdc++ and MSVC's STL have, so only the macOS lane would notice, after review), and no search algorithm's
    # result is bound to a pointer (MSVC's std::array iterator is none, so only the Windows lane would notice).
    # And its fixtures.
    add_test(NAME check-portable-ranges
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-portable-ranges.py"
                     --root "${PROJECT_SOURCE_DIR}")
    set_tests_properties(check-portable-ranges PROPERTIES LABELS lint)
    add_test(NAME check-portable-ranges-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-portable-ranges_test.py")
    set_tests_properties(check-portable-ranges-selftest PROPERTIES LABELS lint)
    # Lowering as data (#528): its five lists (the selection rows that still name an emitter written in C++, those
    # whose operation has no meaning, the providers that emit code, the pseudos and the routines still expanded by
    # C++) are scripts/lowering-data-lists.txt exactly, which only shrinks against its copy at the merge base of
    # HEAD and origin/master, where git has one (scripts/check-lowering-data.py; CI's vendor-check requires one).
    # And its fixtures.
    add_test(NAME lowering-data-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-lowering-data.py"
                     --root "${PROJECT_SOURCE_DIR}")
    set_tests_properties(lowering-data-current PROPERTIES LABELS lint)
    add_test(NAME lowering-data-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-lowering-data_test.py")
    set_tests_properties(lowering-data-selftest PROPERTIES LABELS lint)
    add_test(NAME check-engine-free-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-engine-free_test.py")
    set_tests_properties(check-engine-free-selftest PROPERTIES LABELS lint)
    if(TARGET isoline_cache_link_probe)
        set(isolineEngineFreeTool "${CMAKE_NM}")
        set(isolineEngineFreeFormat nm)
        if(NOT isolineEngineFreeTool)
            find_program(ISOLINE_DUMPBIN NAMES dumpbin)
            set(isolineEngineFreeTool "${ISOLINE_DUMPBIN}")
            set(isolineEngineFreeFormat dumpbin)
        endif()
        set(isolineEngineFreeLibraries "")
        foreach(library IN ITEMS isoline_cache isoline_identity core::base core::async core::fs core::platform)
            get_target_property(libraryType ${library} TYPE)
            list(APPEND isolineEngineFreeLibraries --library "${library}=${libraryType}")
        endforeach()
        if(isolineEngineFreeTool)
            add_test(NAME cache-engine-free
                     COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-engine-free.py"
                             --tool "${isolineEngineFreeTool}" --format ${isolineEngineFreeFormat}
                             ${isolineEngineFreeLibraries} "$<TARGET_FILE:isoline_cache_link_probe>")
            set_tests_properties(cache-engine-free PROPERTIES LABELS lint TIMEOUT 120 SKIP_RETURN_CODE 77)
        endif()
    endif()
    # A contract is spelled through the seam's macros, never as a raw contract_assert
    # (scripts/check-contract-spelling.py), and the checker's own fixtures.
    add_test(NAME contract-spelling
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-contract-spelling.py")
    set_tests_properties(contract-spelling PROPERTIES LABELS lint)
    add_test(NAME contract-spelling-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-contract-spelling_test.py")
    set_tests_properties(contract-spelling-selftest PROPERTIES LABELS lint)
    # Every caller of a memory's bytes as a span is listed with how it keeps clear of a shared memory, whose
    # bytes are no span (scripts/check-shared-memory-bytes.py, plan D5), and the checker's own fixtures.
    add_test(NAME shared-memory-bytes
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-shared-memory-bytes.py")
    set_tests_properties(shared-memory-bytes PROPERTIES LABELS lint)
    add_test(NAME shared-memory-bytes-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-shared-memory-bytes_test.py")
    set_tests_properties(shared-memory-bytes-selftest PROPERTIES LABELS lint)
    # Every enum-first table reflection cannot reach (in a source file, or in a header's function or
    # class) is a source-local row of src/isoline/meta/EnumTables.def, and docs/language-features.md
    # lists those rows. The lint reads Clang's AST of every source file of this tree, so it runs on Clang
    # trees with the GNU command line alone; the other compilers' sources are the same files, linted on
    # CI's Clang lanes. Each translation unit's result is cached in the build tree. The dumps are CPU-bound
    # (407 s whole on CI's 4-vCPU ASan runner), so they split into isolineEnumTablesParts ctest entries
    # enum-tables-current.<part>, each dumping its share of the units into the cache, and
    # enum-tables-current.merge, the whole check over the cached results (a header's table is indexed in
    # whichever unit); the fixture keeps them in order, and on one CI shard (scripts/ctest-shards.py). Eight parts:
    # with four, a part took 240 to 600 s on hosted runners and two ran into the timeout (run 52049296094).
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU"
       AND CMAKE_EXPORT_COMPILE_COMMANDS)
        set(isolineEnumTablesCommand "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-enum-tables.py"
            --compile-commands "${PROJECT_BINARY_DIR}/compile_commands.json" --clang "${CMAKE_CXX_COMPILER}"
            --jobs 4 --cache "${CMAKE_CURRENT_BINARY_DIR}/enum-tables-cache")
        set(isolineEnumTablesParts 8)
        math(EXPR isolineLastEnumTablesPart "${isolineEnumTablesParts} - 1")
        foreach(part RANGE ${isolineLastEnumTablesPart})
            add_test(NAME enum-tables-current.${part}
                     COMMAND ${isolineEnumTablesCommand} --part ${part} --parts ${isolineEnumTablesParts})
            set_tests_properties(enum-tables-current.${part} PROPERTIES LABELS lint PROCESSORS 4 TIMEOUT 600
                                 FIXTURES_SETUP enum-tables-cache)
        endforeach()
        add_test(NAME enum-tables-current.merge COMMAND ${isolineEnumTablesCommand})
        set_tests_properties(enum-tables-current.merge PROPERTIES LABELS lint PROCESSORS 4 TIMEOUT 600
                             FIXTURES_REQUIRED enum-tables-cache)
        add_test(NAME check-enum-tables-selftest
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-enum-tables_test.py"
                         --clang "${CMAKE_CXX_COMPILER}")
        set_tests_properties(check-enum-tables-selftest PROPERTIES LABELS lint TIMEOUT 300)
    endif()
endif()

# The build-time check of the contracts' flags (cmake/IsolineContractFlags.cmake) on synthetic compile
# commands, in script mode: what it refuses, and that 5,000 entries take it under two seconds.
add_test(NAME contract-flags-selftest
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/contract-flags-selftest"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/contract-flags_test.cmake")
set_tests_properties(contract-flags-selftest PROPERTIES LABELS lint TIMEOUT 120)

# The language-feature decisions (cmake/IsolineLanguageFeatures.cmake), one row per case, in script
# mode: the host's cmake runs it, so it needs no compiler and runs in every tree.
add_test(NAME language-features-selftest
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/language-features_test.cmake")
set_tests_properties(language-features-selftest PROPERTIES LABELS lint)
# The configure-time download's retries (cmake/IsolineDownload.cmake), in script mode, against file:// URLs:
# which failures are transient, the retries and their final failure, an immediate hash mismatch, and the
# CPM.cmake pin it reads.
add_test(NAME download-selftest
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/download_test.cmake")
set_tests_properties(download-selftest PROPERTIES LABELS lint TIMEOUT 60)
# Which core-cpp a build uses (cmake/IsolineCoreCpp.cmake), against small fake packages, and the fetch, against a
# local archive: no compiler and no network.
add_test(NAME core-cpp-choice-selftest
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/core-cpp-choice"
                 "-DGENERATOR=${CMAKE_GENERATOR}" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/core-cpp-choice_test.cmake")
set_tests_properties(core-cpp-choice-selftest PROPERTIES LABELS lint TIMEOUT 300)
# The OSS-Fuzz build mode's decisions (cmake/IsolineOssFuzz.cmake): the engine, the sanitizer, the refused switches.
add_test(NAME oss-fuzz-options-selftest
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/oss-fuzz_test.cmake")
set_tests_properties(oss-fuzz-options-selftest PROPERTIES LABELS lint TIMEOUT 60)
# How many links a build runs at once (cmake/IsolineLinkPool.cmake).
add_test(NAME link-pool-selftest
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/link-pool"
                 "-DGENERATOR=${CMAKE_GENERATOR}" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/link-pool_test.cmake")
set_tests_properties(link-pool-selftest PROPERTIES LABELS lint TIMEOUT 60)
# And how many of the compiles that take the most memory (cmake/IsolineCompilePool.cmake).
add_test(NAME compile-pool-selftest
         COMMAND "${CMAKE_COMMAND}" "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/compile-pool"
                 "-DGENERATOR=${CMAKE_GENERATOR}" "-DMAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/compile-pool_test.cmake")
set_tests_properties(compile-pool-selftest PROPERTIES LABELS lint TIMEOUT 60)
# The core:: targets it asks an installed core-cpp for are those the build files link.
add_test(NAME core-cpp-targets
         COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check-core-cpp-targets.cmake")
set_tests_properties(core-cpp-targets PROPERTIES LABELS lint TIMEOUT 60)
# Whether the reflected module surface's test registers, and when its absence fails the configure
# (cmake/IsolineModuleSurface.cmake), one row per case.
add_test(NAME module-surface-selftest
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/module-surface_test.cmake")
set_tests_properties(module-surface-selftest PROPERTIES LABELS lint)
# Which per-target kernel sharedCopy() takes, and that no row hands a target a kernel of another calling
# convention (cmake/IsolineSharedCopyKernel.cmake), one row per case.
add_test(NAME shared-copy-kernel-selftest
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared-copy-kernel_test.cmake")
set_tests_properties(shared-copy-kernel-selftest PROPERTIES LABELS lint)
# Which fiber backend each target switches with, and that no row hands a Windows target the System V / AAPCS64
# assembly (cmake/IsolineFiberBackend.cmake), one row per case.
add_test(NAME fiber-backend-selftest
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fiber-backend_test.cmake")
set_tests_properties(fiber-backend-selftest PROPERTIES LABELS lint)

# The header check's seal, on a fixture project configured with this build's compiler and generator: a
# target registered after the check fails the configure, naming it; registered before, it configures.
# Natively only: a cross build's compiler needs its toolchain file, and the seal is the same CMake code.
if(NOT CMAKE_CROSSCOMPILING)
    foreach(isolineFixtureOrder IN ITEMS late early)
        add_test(NAME language-features-header-check-sealed-${isolineFixtureOrder}
                 COMMAND "${CMAKE_COMMAND}"
                         -S "${CMAKE_CURRENT_SOURCE_DIR}/cmake/header-check-sealed"
                         -B "${CMAKE_CURRENT_BINARY_DIR}/header-check-sealed-${isolineFixtureOrder}"
                         -G "${CMAKE_GENERATOR}"
                         "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
                         "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                         "-DISOLINE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
                         -DISOLINE_FIXTURE_ORDER=${isolineFixtureOrder}
                         -DISOLINE_REFLECTION=OFF -DISOLINE_ANNOTATIONS=OFF -DISOLINE_CONTRACTS=OFF)
    endforeach()
    set(isolineSealMessage "isoline_apply_language_features[(]fixture_late[)] runs after isoline_add_public_header_check[(]fixture_headers_cxx23[)]")
    # CMake wraps a FATAL_ERROR's text at spaces.
    string(REPLACE " " "[ \n]+" isolineSealMessage "${isolineSealMessage}")
    set_tests_properties(language-features-header-check-sealed-late PROPERTIES LABELS lint
                         PASS_REGULAR_EXPRESSION "${isolineSealMessage}")
    set_tests_properties(language-features-header-check-sealed-early PROPERTIES LABELS lint
                         FAIL_REGULAR_EXPRESSION "${isolineSealMessage}")
    # The declaration-contracts proof reads the test helpers' headers too: a throwing ISOLINE_PRE in a
    # testing/ header of the fixture fails its build (where contracts are native).
    if(ISOLINE_CONTRACTS_PATH STREQUAL "native")
        add_test(NAME language-features-contracts-proof-reads-testing
                 COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                         "-DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/contracts-proof-testing"
                         "-DGENERATOR=${CMAKE_GENERATOR}" "-DCXX_COMPILER=${CMAKE_CXX_COMPILER}"
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/contracts-proof-testing.cmake")
        set_tests_properties(language-features-contracts-proof-reads-testing PROPERTIES LABELS lint TIMEOUT 300
            PASS_REGULAR_EXPRESSION "testing/Throwing[.]hpp:[0-9]+:[0-9]+:[^\n]*required from here")
    endif()
    # isoline_add_reflection_check()'s FEATURE names a feature row, or the configure fails naming it.
    add_test(NAME language-features-reflection-check-feature
             COMMAND "${CMAKE_COMMAND}"
                     -S "${CMAKE_CURRENT_SOURCE_DIR}/cmake/reflection-check-feature"
                     -B "${CMAKE_CURRENT_BINARY_DIR}/reflection-check-feature"
                     -G "${CMAKE_GENERATOR}"
                     "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                     "-DISOLINE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
                     -DISOLINE_REFLECTION=OFF -DISOLINE_ANNOTATIONS=OFF -DISOLINE_CONTRACTS=OFF)
    set_tests_properties(language-features-reflection-check-feature PROPERTIES LABELS lint
                         PASS_REGULAR_EXPRESSION "no feature row[ \n]+\"annotation\"") # CMake wraps at spaces
    # Its options that exclude each other, the same fixture's other cases: each refusal names both.
    foreach(case IN ITEMS test-and-program header-sets-only-and-exclude)
        add_test(NAME language-features-reflection-check-${case}
                 COMMAND "${CMAKE_COMMAND}"
                         -S "${CMAKE_CURRENT_SOURCE_DIR}/cmake/reflection-check-feature"
                         -B "${CMAKE_CURRENT_BINARY_DIR}/reflection-check-${case}"
                         -G "${CMAKE_GENERATOR}"
                         "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                         "-DISOLINE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
                         "-DCASE=${case}"
                         -DISOLINE_REFLECTION=OFF -DISOLINE_ANNOTATIONS=OFF -DISOLINE_CONTRACTS=OFF)
    endforeach()
    set_tests_properties(language-features-reflection-check-test-and-program PROPERTIES LABELS lint
                         PASS_REGULAR_EXPRESSION "TEST[ \n]+and[ \n]+PROGRAM[ \n]+exclude[ \n]+each[ \n]+other")
    set_tests_properties(language-features-reflection-check-header-sets-only-and-exclude PROPERTIES LABELS lint
                         PASS_REGULAR_EXPRESSION "EXCLUDE[ \n]+filters[ \n]+the[ \n]+private[ \n]+headers")
endif()

# The contracts' two refusals, on a parent project with its own core-cpp that adds Isoline with contracts
# native: the configure scan, and the build-time check of the compile commands, which
# tests/cmake/contract-override/Run.cmake runs after a configure that passed. Each way the parent can
# override the semantic fails one of them, naming where it came from; overriding nothing passes both.
# Natively, and where contracts are native: the refusals concern the native path's flags, which only such
# a compiler has.
if(NOT CMAKE_CROSSCOMPILING AND ISOLINE_CONTRACTS_PATH STREQUAL "native")
    set(isolineContractOverrides
        "interface-option|INTERFACE_COMPILE_OPTIONS of core::base [(]fixture_core_base[)], which isoline_identity links: -fcontract-evaluation-semantic=ignore"
        "transitive-option|INTERFACE_COMPILE_OPTIONS of fixture_core_detail, which isoline_identity links: -fcontract-evaluation-semantic=observe"
        "nested-genex-link|INTERFACE_COMPILE_OPTIONS of fixture_core_nested, which isoline_identity links: -fcontract-evaluation-semantic=ignore"
        "direct-link|INTERFACE_COMPILE_OPTIONS of fixture_core_direct, which isoline_identity links: -fno-contracts"
        "config-flags|CMAKE_CXX_FLAGS_DEBUG, as isoline_identity's directory sees it: -fcontract-evaluation-semantic=ignore"
        "target-option|COMPILE_OPTIONS of isoline_core: -fcontracts-definition-check=off"
        "target-flags|COMPILE_FLAGS of isoline_core: -fno-contracts"
        "source-option|COMPILE_OPTIONS of api/Extern[.]cpp in isoline_core: -fcontract-evaluation-semantic=quick_enforce"
        "parent-directory|CMAKE_CXX_FLAGS, as isoline_identity's directory sees it: -fcontract-evaluation-semantic=observe"
        "c-parent|INTERFACE_COMPILE_OPTIONS of core::base [(]fixture_core_base[)], which isoline_identity links: -fcontract-evaluation-semantic=ignore"
        "add-definitions|src/isoline/[A-Za-z/]+[.]cpp is compiled with -fcontract-evaluation-semantic=observe, which is refused"
        "generated-flag|src/isoline/api/Extern[.]cpp is compiled with -fcontract-evaluation-semantic=ignore, which is refused"
        "missing-response-file|missing[.]rsp, which cannot be read"
        "specs-file|src/isoline/[A-Za-z/]+[.]cpp is compiled with -fcontract-evaluation-semantic=ignore [(]from the specs file"
        "edited-response-file|configured and checked.*src/isoline/[A-Za-z/]+[.]cpp is compiled with -fcontract-evaluation-semantic=ignore [(]from the response file"
        "none|")
    foreach(override IN LISTS isolineContractOverrides)
        string(REGEX MATCH "^([^|]+)[|](.*)$" matched "${override}")
        set(overrideCase "${CMAKE_MATCH_1}")
        set(overrideMessage "${CMAKE_MATCH_2}")
        add_test(NAME contract-override-${overrideCase}
                 COMMAND "${CMAKE_COMMAND}"
                         "-DFIXTURE_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/cmake/contract-override"
                         "-DFIXTURE_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/contract-override-${overrideCase}"
                         "-DFIXTURE_GENERATOR=${CMAKE_GENERATOR}"
                         "-DFIXTURE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                         "-DISOLINE_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
                         -DFIXTURE_OVERRIDE=${overrideCase}
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/contract-override/Run.cmake")
        if(overrideMessage STREQUAL "")
            set_tests_properties(contract-override-${overrideCase} PROPERTIES LABELS lint TIMEOUT 300
                                 PASS_REGULAR_EXPRESSION "contract-override: configured and checked"
                                 FAIL_REGULAR_EXPRESSION "CMake Error")
        else()
            # CMake wraps a FATAL_ERROR's text at spaces.
            string(REPLACE " " "[ \n]+" overrideMessage "${overrideMessage}")
            set_tests_properties(contract-override-${overrideCase} PROPERTIES LABELS lint TIMEOUT 300
                                 PASS_REGULAR_EXPRESSION "${overrideMessage}")
        endif()
    endforeach()
    # This tree's own compile commands, through the same check the build runs before compiling Isoline.
    add_test(NAME contract-flags-current
             COMMAND "${CMAKE_COMMAND}" "-DCOMPILE_COMMANDS=${CMAKE_BINARY_DIR}/compile_commands.json"
                     "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                     "-DREFUSED_FLAGS=${PROJECT_BINARY_DIR}/isoline-contract-refused-flags.txt"
                     -P "${PROJECT_SOURCE_DIR}/cmake/IsolineContractFlags.cmake")
    set_tests_properties(contract-flags-current PROPERTIES LABELS lint FAIL_REGULAR_EXPRESSION "CMake Error")
    # The differential corpus generator's entropy, smith flags and validation, with a stand-in wasm-tools.
    add_test(NAME make-differential-corpus-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/make-differential-corpus_test.py")
    set_tests_properties(make-differential-corpus-selftest PROPERTIES LABELS lint)
    # The benchmark script's statistics, gates, pins and report, with fake runners and a fake clock: offline.
    add_test(NAME benchmark-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/benchmark_test.py")
    set_tests_properties(benchmark-selftest PROPERTIES LABELS lint)
    # The compile-time module's generator: its entropy, smith flags and pinned digest, with a stand-in wasm-tools.
    add_test(NAME make-compile-time-module-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/make-compile-time-module_test.py")
    set_tests_properties(make-compile-time-module-selftest PROPERTIES LABELS lint)
endif()

# The arm64 cross scripts' checks, offline on fixtures: the sysroot's completeness (each file the cross build
# needs, by name) and scripts/arm64-cross.sh's refusals (no binfmt registration, an unknown CPU). POSIX sh,
# run on the host by path in every tree but Windows'.
if(NOT CMAKE_HOST_WIN32)
    add_test(NAME make-aarch64-sysroot-selftest
             COMMAND sh "${PROJECT_SOURCE_DIR}/scripts/make-aarch64-sysroot_test.sh")
    add_test(NAME arm64-cross-selftest COMMAND sh "${PROJECT_SOURCE_DIR}/scripts/arm64-cross_test.sh")
    set_tests_properties(make-aarch64-sysroot-selftest arm64-cross-selftest PROPERTIES LABELS lint)
endif()

# The CPU feature probe's selection (cmake/IsolineCpuFeatureProbe.cmake): every build selects its files, and
# an arm64 build on an operating system without a row fails its configure by name.
add_test(NAME CpuFeatureProbe.selectionCoversEveryPair
         COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckCpuFeatureProbeSelection.cmake")
set_tests_properties(CpuFeatureProbe.selectionCoversEveryPair PROPERTIES LABELS unit)
# The tests' CPU feature cap (cmake/IsolineCpuFeatureCap.cmake): a build without it reads no environment.
add_test(NAME CpuFeatureCap.absentWithoutTheTests
         COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckCpuFeatureCapSelection.cmake")
set_tests_properties(CpuFeatureCap.absentWithoutTheTests PROPERTIES LABELS unit)
# A cross build's emulator, for a cmake -P script that runs a test binary itself: a list, passed with | between
# its items (the -P scripts split it again). Defined before its first use, CpuFeatureCap.unknownNameAborts'.
string(REPLACE ";" "|" isolineTestEmulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
# Where the build has the cap, each platform's reader runs with a value in its environment (#185 review): a
# known cap is read and caps the probe; an unknown name aborts, naming the caps. The target's name, so that a
# cross build runs it through its emulator.
if(ISOLINE_TEST_CPU_FEATURE_CAP)
    add_test(NAME CpuFeatureCap.readFromTheEnvironment COMMAND isoline_test "CpuFeatureCap.sse41FromThisProcessEnvironment")
    set_tests_properties(CpuFeatureCap.readFromTheEnvironment PROPERTIES
                         LABELS unit ENVIRONMENT "ISOLINE_CPU_FEATURE_CAP=sse4.1")
    add_test(NAME CpuFeatureCap.unknownNameAborts
             COMMAND ${CMAKE_COMMAND} -DTEST_BINARY=$<TARGET_FILE:isoline_test>
                     "-DTEST_EMULATOR=${isolineTestEmulator}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckCpuFeatureCapRefusal.cmake")
    set_tests_properties(CpuFeatureCap.unknownNameAborts PROPERTIES LABELS unit)
endif()

# The compiler's translation handles every instruction of the features it compiles: no core::todo is
# left under it (MemoryTranslation.everyCompiledOpcodeTranslates runs each of them).
add_test(NAME compiler-translation-no-todo
         COMMAND "${CMAKE_COMMAND}" "-DROOT=${PROJECT_SOURCE_DIR}/src/isoline/compiler/translation"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckNoTodo.cmake")
set_tests_properties(compiler-translation-no-todo PROPERTIES LABELS lint)

# How long the text memory suite may run before its timeout stops it: five minutes natively. Under ASan
# it takes 66 seconds on a workstation and 92 to more than 120 on a CI runner, whose speed varies by
# 1.7 times between runs; its reader cases are a third of that, 200,000 items each. An emulator (qemu,
# wine) runs it slower still, so a cross build allows ten minutes.
set(isolineMemoryTestTimeout 300)
if(CMAKE_CROSSCOMPILING_EMULATOR)
    set(isolineMemoryTestTimeout 600)
endif()

# The export lint's self-test, on its fixture cases (scripts/testdata/module-exports/): registered where the
# lint itself is (module-exports-*, cmake/IsolineModules.cmake), so a lane without the pinned LLVM's Clang
# gains no skipped test. Run by hand without --clang, it exits 77.
if(ISOLINE_MODULE_LINT_CLANG)
    add_test(NAME check-module-exports-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-module-exports_test.py"
                     --clang "${ISOLINE_MODULE_LINT_CLANG}"
                     --work-directory "${CMAKE_CURRENT_BINARY_DIR}/check-module-exports-selftest")
    # Two dozen parses of a few lines each.
    set_tests_properties(check-module-exports-selftest PROPERTIES LABELS lint TIMEOUT 300 SKIP_RETURN_CODE 77)
    # The walk the lint and the docs' tools share (walkSurface(), its AstIndex and visitors; D5 of the P16 plan).
    add_test(NAME check-module-exports-visitor-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-module-exports-visitor_test.py"
                     --clang "${ISOLINE_MODULE_LINT_CLANG}")
    set_tests_properties(check-module-exports-visitor-selftest PROPERTIES LABELS "lint;docs" TIMEOUT 120
                                                                        SKIP_RETURN_CODE 77)
    # The docs coverage check's rules (scripts/check-docs-coverage.py), one case each.
    add_test(NAME check-docs-coverage-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-docs-coverage_test.py"
                     --clang "${ISOLINE_MODULE_LINT_CLANG}")
    set_tests_properties(check-docs-coverage-selftest PROPERTIES LABELS "lint;docs" TIMEOUT 120
                                                                SKIP_RETURN_CODE 77)
    # Every function, type, enumerator and field of the C API's headers carries a doc comment (P16 Task 15), as
    # module isoline's declarations do; wasm.h is upstream's, and not judged.
    if(ISOLINE_C_API)
        add_test(NAME docs-coverage-c
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-docs-coverage.py"
                         --c-header "${PROJECT_SOURCE_DIR}/src/isoline/c/isoline.h"
                         --include-directory "${PROJECT_SOURCE_DIR}/src"
                         --include-directory "${PROJECT_SOURCE_DIR}/vendor/wasm-c-api/include"
                         --clang "${ISOLINE_MODULE_LINT_CLANG}"
                         --work-directory "${CMAKE_CURRENT_BINARY_DIR}/docs-coverage-c")
        set_tests_properties(docs-coverage-c PROPERTIES LABELS "lint;docs" TIMEOUT 120)
    endif()
    # The API reference's surface (scripts/docs-surface.py): its rules on the fixture, and docs/doxygen-surface.cfg
    # and the api-names block current with the isoline module's header set.
    add_test(NAME docs-surface-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/docs-surface_test.py"
                     --clang "${ISOLINE_MODULE_LINT_CLANG}")
    add_test(NAME docs-surface-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/docs-surface.py"
                     --manifest "${PROJECT_BINARY_DIR}/modules/isoline.surface.json"
                     --clang "${ISOLINE_MODULE_LINT_CLANG}"
                     --work-directory "${CMAKE_CURRENT_BINARY_DIR}/docs-surface-current" --check)
    # One parse of the header set, as module-exports-isoline's, and as heavy: alone.
    set_tests_properties(docs-surface-selftest docs-surface-current PROPERTIES LABELS "lint;docs" TIMEOUT 300)
    set_tests_properties(docs-surface-current PROPERTIES RUN_SERIAL TRUE)
    # The reflected module surface's comparison (meta-module-surface.reflection), on the lint's fixture module
    # and stand-ins for the reflection program (scripts/testdata/module-surface/): on every lane with the lint,
    # reflection native or not, since the comparison is Python.
    add_test(NAME compare-module-surface-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/compare-module-surface_test.py"
                     --clang "${ISOLINE_MODULE_LINT_CLANG}"
                     --work-directory "${CMAKE_CURRENT_BINARY_DIR}/compare-module-surface-selftest")
    set_tests_properties(compare-module-surface-selftest PROPERTIES LABELS lint TIMEOUT 300 SKIP_RETURN_CODE 77)
endif()

# The memory bounds: what decoding a module or a component, and instantiating a module, may hold,
# measured by a replaced global operator new (AllocationCounter.cpp). The replacement is program-wide,
# hence a binary of its own. TSan's runtime defines operator new itself, not replaceably, so a TSan
# build leaves it out; the bounds hold under every other build.
if(NOT ISOLINE_SANITIZE STREQUAL "thread")
    # The runtime stubs' refusals out of host memory (StubHostMemory_test.cpp) call them in an instance of the
    # compiled-code harness (execution/testing/CompileOne.hpp), which builds its modules from the text format.
    add_executable(isoline_memory_test
                   memory/AllocationCounter.cpp memory/AmplifyingModules.cpp memory/InterruptWaitFree_test.cpp
                   memory/MemoryBounds_test.cpp memory/StubHostMemory_test.cpp
                   "${PROJECT_SOURCE_DIR}/src/isoline/execution/testing/CompileOne.cpp")
    target_link_libraries(isoline_memory_test PRIVATE isoline::core isoline::text Catch2::Catch2WithMain)
    target_compile_definitions(isoline_memory_test PRIVATE ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
    isoline_apply_target_policy(isoline_memory_test TEST)
    # The [host-memory] cases refuse allocations at every budget. MSVC's debug STL allocates a container
    # proxy in container constructors that are noexcept, where a refusal terminates (a debug-CRT dialog
    # under wine) before Engine::load or Store::instantiate can refuse it, so the Debug configuration of
    # an MSVC or clang-cl build (clangcl-cross-debug, msvc-debug) leaves them out. Every other build runs
    # them, a Windows release build included (clangcl-cross-release, under wine).
    # It measures memory bounds, so it runs under the build's memory cap (cmake/IsolineCappedTest.cmake).
    isoline_add_capped_test(NAME isoline_memory_test TARGET isoline_memory_test LABELS unit
        ARGS "$<IF:$<AND:$<BOOL:${MSVC}>,$<CONFIG:Debug>>,~[host-memory]~[branch-cost]~[lowering-bounds],~[branch-cost]~[lowering-bounds]>")
    # The [lowering-bounds] case lowers the interpreter's hostile shapes, bodies of up to 7 MB, each twice where
    # it passes the default compile budget: about three minutes under ASan, so tests of their own beside the
    # rest of the suite, under the same caps. One test per SECTION of MemoryBounds.fastLoweringIsLinear, read
    # from the source, so that a new section is a test without an edit here (#202): run as one, its seven
    # sections took 133 s on an M1 Max Debug build and 604 s on a fully loaded runner, past the 600 s timeout;
    # apart, ctest spreads them over the cores and caps and times each alone (the longest, the branches to
    # labels of 1'000 values, is 40 % of the whole).
    file(READ memory/MemoryBounds_test.cpp isolineMemoryBoundsSource)
    string(FIND "${isolineMemoryBoundsSource}" "TEST_CASE(\"MemoryBounds.fastLoweringIsLinear\"" loweringBegin)
    if(loweringBegin EQUAL -1)
        message(FATAL_ERROR "[isoline] tests/memory/MemoryBounds_test.cpp has no MemoryBounds.fastLoweringIsLinear")
    endif()
    string(SUBSTRING "${isolineMemoryBoundsSource}" ${loweringBegin} -1 loweringCase)
    string(FIND "${loweringCase}" "\nTEST_CASE(" loweringEnd)
    if(NOT loweringEnd EQUAL -1)
        string(SUBSTRING "${loweringCase}" 0 ${loweringEnd} loweringCase)
    endif()
    string(REGEX MATCHALL "SECTION\\(\"[^\"]+\"\\)" loweringSections "${loweringCase}")
    if(NOT loweringSections)
        message(FATAL_ERROR "[isoline] MemoryBounds.fastLoweringIsLinear has no SECTION to run")
    endif()
    foreach(section IN LISTS loweringSections)
        string(REGEX REPLACE "^SECTION\\(\"([^\"]+)\"\\)$" "\\1" sectionName "${section}")
        string(REGEX REPLACE "[^A-Za-z0-9]+" "-" sectionSlug "${sectionName}")
        string(REGEX REPLACE "^-|-$" "" sectionSlug "${sectionSlug}")
        isoline_add_capped_test(NAME "isoline_lowering_bounds_test.${sectionSlug}" TARGET isoline_memory_test
            LABELS unit ARGS "MemoryBounds.fastLoweringIsLinear" "-c" "${sectionName}")
    endforeach()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS memory/MemoryBounds_test.cpp)
    # The [branch-cost] cases bound validation time: branches whose labels carry a thousand operands,
    # which typed per operand per branch take about 18 s on clang-release, and far longer under a sanitizer
    # or an emulator. Checked in place, as the validator does, they take seconds, which the timeout holds
    # them to. Validator_test counts their type checks, which holds in every build.
    add_test(NAME isoline_branch_cost_test COMMAND isoline_memory_test "[branch-cost]")
    set_tests_properties(isoline_branch_cost_test PROPERTIES LABELS unit TIMEOUT 120)

    # What a component may make the host hold, measured the same way: decoding, validating, planning,
    # instantiating and calling, under hostile inputs (deep and doubling types, deep nesting, exponential
    # instantiation, lying lengths, handles to the store's cap, reverse drops), and the async runtime's task
    # and thread tables as they grow. A binary of its own, since only it links the component model, which the
    # core memory test must not.
    add_executable(isoline_component_memory_test memory/AllocationCounter.cpp memory/ComponentMemory_test.cpp
                   memory/ComponentThreadsMemory_test.cpp)
    # The recursion runs on a thread of a measured stack size (runtime/testing/StackThread.hpp).
    if(WIN32)
        target_sources(isoline_component_memory_test PRIVATE
                       "${PROJECT_SOURCE_DIR}/src/isoline/component/runtime/testing/StackThreadWindows.cpp")
    else()
        target_sources(isoline_component_memory_test PRIVATE
                       "${PROJECT_SOURCE_DIR}/src/isoline/component/runtime/testing/StackThreadPosix.cpp")
    endif()
    target_link_libraries(isoline_component_memory_test PRIVATE isoline::component isoline::component_text isoline::text
                          Catch2::Catch2WithMain core::testing_dialogs)
    isoline_apply_target_policy(isoline_component_memory_test TEST)
    # [host-memory] as isoline_memory_test's, for MSVC's debug STL.
    isoline_add_capped_test(NAME isoline_component_memory_test TARGET isoline_component_memory_test LABELS unit
        ARGS "$<IF:$<AND:$<BOOL:${MSVC}>,$<CONFIG:Debug>>,~[host-memory],>" TIMEOUT ${isolineMemoryTestTimeout})
    # The [heavy] case copies 40 GB (100 hops of a 200 MiB list, twice): an optimized native build without a
    # sanitizer runs it in seconds; a debug or sanitizer build, or one under an emulator (qemu-s390x did not
    # within ten minutes), would not within any timeout.
    if(NOT ISOLINE_SANITIZE AND NOT CMAKE_CROSSCOMPILING_EMULATOR
       AND CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo)$")
        isoline_add_capped_test(NAME isoline_component_memory_test_heavy TARGET isoline_component_memory_test
                                LABELS unit ARGS "[heavy]" TIMEOUT ${isolineMemoryTestTimeout})
    endif()

    # What reading text may hold, measured the same way: a binary of its own, since only it links the
    # text format, which the core memory test must not.
    add_executable(isoline_text_memory_test
                   memory/AllocationCounter.cpp memory/AmplifyingModules.cpp memory/TextMemoryBounds_test.cpp)
    # core::testing_dialogs sends a Windows CRT assert or abort to stderr instead of a modal dialog, which
    # would hold the run until its timeout.
    target_link_libraries(isoline_text_memory_test PRIVATE isoline::text Catch2::Catch2WithMain
                          core::testing_dialogs)
    isoline_apply_target_policy(isoline_text_memory_test TEST)
    add_test(NAME isoline_text_memory_test COMMAND isoline_text_memory_test)
    set_tests_properties(isoline_text_memory_test PROPERTIES LABELS unit TIMEOUT ${isolineMemoryTestTimeout})

    # What reading WIT and serving a WASI guest may hold (P14a Task 20), what a guest may make it hold at the
    # network boundary (P14b Task 19), and what `isoline serve` counts for a request against what one holds,
    # measured the same way: a binary of its own, since only it links the WIT reader, the WASI host and the
    # tool, which the other memory tests must not.
    add_executable(isoline_wasi_memory_test
                   memory/AllocationCounter.cpp memory/WasiMemory_test.cpp memory/WasiNetworkMemory_test.cpp
                   memory/WasiHttpMemory_test.cpp memory/WasiStreamMemory_test.cpp
                   memory/WasiPumpMemory_test.cpp memory/WitMemory_test.cpp
                   memory/ServeMemory_test.cpp)
    target_link_libraries(isoline_wasi_memory_test PRIVATE isoline::cli isoline::wasi isoline::wasi_http isoline::wit
                          isoline_file_testing isoline::component_text isoline::text core::net core::testing
                          core::testing_dialogs Catch2::Catch2WithMain)
    # ServiceWorld.hpp, which the http cases share with isoline_wasi_http_test, names where
    # wasi-testsuite-fetch puts the pinned suite; the memory cases run none of its guests.
    set(isolineMemoryWasiTestsuiteDir "${ISOLINE_WASI_TESTSUITE_DIR}")
    if(NOT isolineMemoryWasiTestsuiteDir)
        set(isolineMemoryWasiTestsuiteDir "${CMAKE_BINARY_DIR}/wasi-testsuite")
    endif()
    target_compile_definitions(isoline_wasi_memory_test
                               PRIVATE ISOLINE_WASI_TESTSUITE_DIR="${isolineMemoryWasiTestsuiteDir}")
    isoline_apply_target_policy(isoline_wasi_memory_test TEST)
    isoline_add_capped_test(NAME isoline_wasi_memory_test TARGET isoline_wasi_memory_test LABELS unit
                            TIMEOUT ${isolineMemoryTestTimeout})
endif()

# The isoline tool, end to end. Compiling tests/cli/hello.wat gives exactly tests/cli/hello.wasm, which
# the pinned wasm-tools made once (`wasm-tools parse tests/cli/hello.wat -o tests/cli/hello.wasm`) and
# which is canonical for this fixture; disassembling it to standard output prints its export; and the
# tool without arguments prints its usage.
add_test(NAME cli-compile
         COMMAND isoline compile "${CMAKE_CURRENT_SOURCE_DIR}/cli/hello.wat" -o "${CMAKE_CURRENT_BINARY_DIR}/hello.wasm")
set_tests_properties(cli-compile PROPERTIES LABELS unit FIXTURES_SETUP cli-hello)
add_test(NAME cli-compile-matches
         COMMAND "${CMAKE_COMMAND}" -E compare_files "${CMAKE_CURRENT_SOURCE_DIR}/cli/hello.wasm"
                 "${CMAKE_CURRENT_BINARY_DIR}/hello.wasm")
set_tests_properties(cli-compile-matches PROPERTIES LABELS unit FIXTURES_REQUIRED cli-hello)
# A path outside ASCII and outside every ANSI code page, given on the command line, names that file: on
# Windows the tool takes its command line in UTF-16 (wmain), which the cross builds check under wine.
add_test(NAME cli-compile-non-ascii
         COMMAND isoline compile "${CMAKE_CURRENT_SOURCE_DIR}/cli/hello.wat"
                 -o "${CMAKE_CURRENT_BINARY_DIR}/héllo-λ-世界.wasm")
set_tests_properties(cli-compile-non-ascii PROPERTIES LABELS unit FIXTURES_SETUP cli-non-ascii)
add_test(NAME cli-compile-non-ascii-matches
         COMMAND "${CMAKE_COMMAND}" -E compare_files "${CMAKE_CURRENT_SOURCE_DIR}/cli/hello.wasm"
                 "${CMAKE_CURRENT_BINARY_DIR}/héllo-λ-世界.wasm")
set_tests_properties(cli-compile-non-ascii-matches PROPERTIES LABELS unit FIXTURES_REQUIRED cli-non-ascii)
add_test(NAME cli-disassemble
         COMMAND isoline disassemble "${CMAKE_CURRENT_SOURCE_DIR}/cli/hello.wasm" -o -)
set_tests_properties(cli-disassemble PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "\\(export \"hello\" \\(func 0\\)\\)")
# `run` calls an export of a text module on every engine and prints its result; the default engine too; a trap
# fails the run. The compiled engine only where it loads: a backend generates code for the host and its float
# row pins the control register (src/isoline/CMakeLists.txt; not MSVC on arm64, which refuses it).
get_property(isolineHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
set(isolineRunEngines reference interpreter)
if(isolineHostRunsCompiledCode)
    list(APPEND isolineRunEngines compiled)
endif()
foreach(isolineRunEngine IN LISTS isolineRunEngines)
    add_test(NAME cli-run-${isolineRunEngine}
             COMMAND isoline run "${CMAKE_CURRENT_SOURCE_DIR}/cli/fib.wat" --engine ${isolineRunEngine}
                     --no-cache --invoke fib 10)
    set_tests_properties(cli-run-${isolineRunEngine} PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "^55\n$")
endforeach()
add_test(NAME cli-run-default COMMAND isoline run "${CMAKE_CURRENT_SOURCE_DIR}/cli/fib.wat" --no-cache --invoke fib 90)
set_tests_properties(cli-run-default PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "^2880067194370816120\n$")
# A run's exit status and streams, by examples/hello's ExpectRun.cmake: PASS_REGULAR_EXPRESSION ignores the
# status and joins the streams. Under a cross build's emulator, which CTest puts before isoline itself but not
# before the script's isoline.
function(isoline_cli_expect_run name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "EXIT;STDOUT;STDERR" "COMMAND")
    set(checks "-DEXIT=${arg_EXIT}")
    foreach(stream IN ITEMS STDOUT STDERR)
        if(DEFINED arg_${stream})
            list(APPEND checks "-D${stream}=${arg_${stream}}")
        endif()
    endforeach()
    list(JOIN arg_COMMAND ";" command)
    add_test(NAME ${name}
             COMMAND "${CMAKE_COMMAND}" "-DCOMMAND=${command}" ${checks}
                     "-DEMULATOR=$<JOIN:$<TARGET_PROPERTY:isoline,CROSSCOMPILING_EMULATOR>,|>"
                     -P "${PROJECT_SOURCE_DIR}/examples/hello/ExpectRun.cmake")
    set_tests_properties(${name} PROPERTIES LABELS unit)
endfunction()
# Where the compiled engine does not load, `run` refuses it with the reason (exit 126, EngineRefused), each
# reason's text as api/Module.hpp's EngineUnavailableTable words it.
get_property(isolineHostCompiledUnavailable GLOBAL PROPERTY ISOLINE_HOST_COMPILED_UNAVAILABLE)
set(isolineUnavailableText_FloatEnvironmentUnpinned "this build cannot pin the floating-point control register")
set(isolineUnavailableText_NoBackendForHost "no compiled backend generates code for this host")
if(isolineHostCompiledUnavailable)
    set(isolineUnavailableText "${isolineUnavailableText_${isolineHostCompiledUnavailable}}")
    isoline_cli_expect_run(cli-run-compiled EXIT 126 STDOUT "^$"
                           STDERR "fib\\.wat: error: the engine cannot run here: ${isolineUnavailableText}\n$"
                           COMMAND $<TARGET_FILE:isoline> run "${CMAKE_CURRENT_SOURCE_DIR}/cli/fib.wat" --engine compiled
                                   --no-cache --invoke fib 10)
endif()
# A trap exits 134 (ExitCode::Trapped, on every OS), its message on standard error.
isoline_cli_expect_run(cli-run-trap EXIT 134 STDOUT "^$" STDERR "fib\\.wat: trap: unreachable\n$"
                       COMMAND $<TARGET_FILE:isoline> run "${CMAKE_CURRENT_SOURCE_DIR}/cli/fib.wat" --no-cache --invoke crash)
# Results that cannot be written fail the run: /dev/full refuses every write (Linux and FreeBSD have it). The
# shell redirects standard output, so the host's alone, not a cross build's.
if(EXISTS /dev/full AND NOT CMAKE_CROSSCOMPILING)
    isoline_cli_expect_run(cli-run-full EXIT 125
                           STDERR "fib\\.wat: error: cannot write its results to standard output\n$"
                           COMMAND sh -c "\"$1\" run \"$2\" --no-cache --invoke fib 10 >/dev/full" sh $<TARGET_FILE:isoline>
                                   "${CMAKE_CURRENT_SOURCE_DIR}/cli/fib.wat")
endif()
# A relative `--cache-dir` is taken below the process's working directory: the first run makes the cache
# there, the second run finds it usable. A process test, as main.cpp's reading of the working directory is reached
# through the executable alone; the compiled engine only where the host runs it and no emulator stands between.
if(isolineHostRunsCompiledCode AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME cli-run-relative-cache-dir
             COMMAND "${CMAKE_COMMAND}" "-DISOLINE=$<TARGET_FILE:isoline>"
                     "-DMODULE=${CMAKE_CURRENT_SOURCE_DIR}/cli/fib.wat"
                     "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/cli-run-relative-cache-dir"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/cli/ExpectRelativeCache.cmake")
    set_tests_properties(cli-run-relative-cache-dir PROPERTIES LABELS unit)
endif()
# Spec section 14's cache invariants, end to end in real processes (cli/cache_invariants.py): each case runs
# the real tool in a home of its own. The guests are compiled by `isoline compile` at build time. The cache
# is the compiled engine's, so only where the host runs compiled code; the cases that need mode bits or FIFOs
# skip themselves (exit 77) on Windows and as root.
if(isolineHostRunsCompiledCode AND Python3_Interpreter_FOUND)
    set(isolineCacheGuests "")
    foreach(isolineCacheGuest IN ITEMS add start)
        set(isolineCacheGuestOutput "${CMAKE_CURRENT_BINARY_DIR}/cli-cache/${isolineCacheGuest}.wasm")
        add_custom_command(OUTPUT "${isolineCacheGuestOutput}"
                           COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/cli-cache"
                           COMMAND isoline compile "${CMAKE_CURRENT_SOURCE_DIR}/cli/${isolineCacheGuest}.wat"
                                   -o "${isolineCacheGuestOutput}"
                           DEPENDS isoline "${CMAKE_CURRENT_SOURCE_DIR}/cli/${isolineCacheGuest}.wat"
                           COMMENT "isoline compile ${isolineCacheGuest}.wat" VERBATIM)
        list(APPEND isolineCacheGuests "${isolineCacheGuestOutput}")
    endforeach()
    add_custom_target(isoline_cache_guests ALL DEPENDS ${isolineCacheGuests})
    add_test(NAME cache.helpers
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/cli/cache_invariants_test.py")
    set_tests_properties(cache.helpers PROPERTIES LABELS "cli;cache" TIMEOUT 60)
    # The script is the one list of cases: configure asks it, and re-runs when it changes.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/cache_invariants.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/cli/cache_invariants.py"
                            --list-cases
                    OUTPUT_VARIABLE isolineCacheCaseNames RESULT_VARIABLE isolineCacheCasesStatus)
    if(NOT isolineCacheCasesStatus EQUAL 0)
        message(FATAL_ERROR "cache_invariants.py --list-cases failed (${isolineCacheCasesStatus})")
    endif()
    string(REGEX REPLACE "\n+$" "" isolineCacheCaseNames "${isolineCacheCaseNames}")
    string(REPLACE "\n" ";" isolineCacheCases "${isolineCacheCaseNames}")
    # A Windows tool under an emulator on a host that is not Windows is given Windows-spelled paths (Z:\...).
    set(isolineCacheWindowsPaths "")
    if(WIN32 AND NOT CMAKE_HOST_WIN32)
        set(isolineCacheWindowsPaths "--windows-paths")
    endif()
    foreach(isolineCacheCase IN LISTS isolineCacheCases)
        add_test(NAME cache.${isolineCacheCase}
                 COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/cli/cache_invariants.py"
                         "--isoline" "$<TARGET_FILE:isoline>"
                         "--emulator" "$<JOIN:$<TARGET_PROPERTY:isoline,CROSSCOMPILING_EMULATOR>,|>"
                         ${isolineCacheWindowsPaths}
                         "--add" "${CMAKE_CURRENT_BINARY_DIR}/cli-cache/add.wasm"
                         "--start" "${CMAKE_CURRENT_BINARY_DIR}/cli-cache/start.wasm"
                         "--scratch" "${CMAKE_CURRENT_BINARY_DIR}/cli-cache/${isolineCacheCase}"
                         ${isolineCacheCase})
        # TIMEOUT: each case is one CTest; a process is bounded by 60 s inside the script, and eviction runs twenty.
        set_tests_properties(cache.${isolineCacheCase} PROPERTIES LABELS "cli;cache" TIMEOUT 600
                             SKIP_RETURN_CODE 77)
    endforeach()
endif()
# `run` for wasi:cli/command components (P14a Task 17) and `serve` for wasi:http/service ones (P14b Task 15), end to
# end in real processes (cli/component_run.py): each
# case writes its guests as component text and runs the real tool in a home of its own. Not under an emulator: the
# cases spawn the tool with POSIX paths.
if(Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/component_run.py")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/cli/component_run.py" --list-cases
                    OUTPUT_VARIABLE isolineComponentCaseNames RESULT_VARIABLE isolineComponentCasesStatus)
    if(NOT isolineComponentCasesStatus EQUAL 0)
        message(FATAL_ERROR "component_run.py --list-cases failed (${isolineComponentCasesStatus})")
    endif()
    string(REGEX REPLACE "\n+$" "" isolineComponentCaseNames "${isolineComponentCaseNames}")
    string(REPLACE "\n" ";" isolineComponentCases "${isolineComponentCaseNames}")
    # The cases name themselves (RunComponent.*, Serve.*); the Serve cases' guests are the pinned wasi-testsuite's,
    # and they skip until wasi-testsuite-fetch ran.
    foreach(isolineComponentCase IN LISTS isolineComponentCases)
        add_test(NAME ${isolineComponentCase}
                 COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/cli/component_run.py"
                         --isoline "$<TARGET_FILE:isoline>"
                         --scratch "${CMAKE_CURRENT_BINARY_DIR}/cli-component/${isolineComponentCase}"
                         --suite "${ISOLINE_WASI_TESTSUITE_DIR}"
                         ${isolineComponentCase})
        set_tests_properties(${isolineComponentCase} PROPERTIES LABELS "cli;unit" TIMEOUT 600
                             SKIP_RETURN_CODE 77)
    endforeach()
endif()
add_test(NAME cli-usage COMMAND isoline)
set_tests_properties(cli-usage PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "isoline: no verb given.*compile.*disassemble")
# PASS_REGULAR_EXPRESSION ignores the exit status: this checks that it is a failure (IsolineApp_test pins
# its value, ToolFailure).
add_test(NAME cli-usage-exit COMMAND isoline)
set_tests_properties(cli-usage-exit PROPERTIES LABELS unit WILL_FAIL TRUE)
# `isoline --help` ends with the exit statuses: docs/cli.md's table, row for row and in its order, which
# Verbs.documentationListsEveryRefusal holds to the Refusals table.
file(STRINGS "${PROJECT_SOURCE_DIR}/docs/cli.md" isolineExitRows REGEX "^\\| [0-9]+ \\| .* \\|$")
set(isolineExitPattern "Exit status:")
foreach(isolineExitRow IN LISTS isolineExitRows)
    string(REGEX REPLACE "^\\| ([0-9]+) \\| (.*) \\|$" "\\1" isolineExitCode "${isolineExitRow}")
    string(REGEX REPLACE "^\\| ([0-9]+) \\| (.*) \\|$" "\\2" isolineExitMeaning "${isolineExitRow}")
    string(REGEX REPLACE "([][.*+?^$()|\\\\])" "\\\\\\1" isolineExitMeaning "${isolineExitMeaning}")
    string(APPEND isolineExitPattern ".*\n +${isolineExitCode}  ${isolineExitMeaning}")
endforeach()
string(APPEND isolineExitPattern "\n")
add_test(NAME isoline-help-lists-exit-codes COMMAND isoline --help)
set_tests_properties(isoline-help-lists-exit-codes PROPERTIES LABELS unit
                     PASS_REGULAR_EXPRESSION "${isolineExitPattern}")
# compile refuses to write a binary to a terminal: run under a pseudo-terminal by Python's pty module,
# on a POSIX host that runs what it builds.
if(UNIX AND NOT CMAKE_CROSSCOMPILING AND Python3_Interpreter_FOUND)
    add_test(NAME cli-binary-to-terminal
             COMMAND "${Python3_EXECUTABLE}" -I -c "import pty, sys; pty.spawn(sys.argv[1:])"
                     "$<TARGET_FILE:isoline>" compile "${CMAKE_CURRENT_SOURCE_DIR}/cli/hello.wat" -o -)
    set_tests_properties(cli-binary-to-terminal PROPERTIES LABELS unit
                         PASS_REGULAR_EXPRESSION "a binary is not written to a terminal")
endif()

# The host-stack rows: unit cases run again under a small main-thread stack.
include("${CMAKE_CURRENT_SOURCE_DIR}/stack/StackLimit.cmake")

# The contract checks of the unit tests: each case tagged [.contract] in isoline_test violates one
# Require on purpose, which ends its process, so the unit run hides it and it runs here, alone in a
# process. Their names start with "Contract.", so no wildcard over an area ("Instantiate.*") reaches
# them. A row passes on the Require's own text, so ending for any other reason fails it, as does a
# case that survives (its FAIL names SURVIVED). The row is the case, then the Require's condition as
# a regular expression.
set(isolineContractRows
    "Contract.Instantiate.codeMustMatchTheExecutor|engineOf\\(code\\.get\\(\\)\\) == executor\\.engine\\(\\)"
    "Contract.Instantiate.nullCodeNeedsTheReference|engineOf\\(code\\.get\\(\\)\\) == executor\\.engine\\(\\)"
    "Contract.Instantiate.referenceCodeIsNull|code == nullptr \\|\\| code->engine\\(\\) != ExecutionEngine::Reference"
    "Contract.PollGate.observedPollNeedsTheStoresCountdown|stepsLeft == reload\\(\\)"
    "Contract.PollGate.commitWithinTheBudget|stepsLeft <= _maxSteps"
    "Contract.PollGate.lendOnlyWhenSettled|_store->_frameAdmission\\.budget == BudgetState::Settled"
    "Contract.PollGate.settleOnlyALease|_store->_frameAdmission\\.budget == BudgetState::Lent"
    "Contract.PollGate.settleNoMoreStepsThanLent|left\\.steps <= lent\\.steps"
    "Contract.PollGate.settleWithinTheStackBudget|left\\.stackValues <= maxStackValues"
    "Contract.SlotCodec.storeIntoItsWidth|slots\\.size\\(\\) == width"
    "Contract.SlotCodec.loadFromItsWidth|slots\\.size\\(\\) == width"
    "Contract.ValueWords.decodeRefusesATypedNull|isStoredForm\\(reference\\)"
    "Contract.Code.everyContainerUsesTheArena|allocateFrom\\(_arena\\.get\\(\\), _bodies\\)"
    "Contract.Code.productionCodeHasNoDebugStop|operation != OperationId::DebugStop \\|\\| debugCode == runtime::DebugCode::Emitted"
    "Contract.CountingArena.releaseOnlyWhatIsReserved|bytes <= _reserved"
    "Contract.Translator.constructOutrunsItsReservation|covers\\(pools\\)"
    "Contract.HostCall.onlyHostFunctions|function\\.host != nullptr"
    "Contract.Wait.oneParkerPerSeam|!anotherParks"
    "Contract.Store.suspendNeedsAFiberWaiter|policyMatchesParkTarget\\(_waitPolicy, \\*_waitEnvironment\\)"
    "Contract.Store.aFiberWaiterNeedsSuspend|policyMatchesParkTarget\\(_waitPolicy, \\*_waitEnvironment\\)"
    "Contract.AtomicExecution.accessOfATableRow|std::less<> \\{\\}\\(&row, table\\) !="
    "Contract.AtomicExecution.readSharedBytesOfAnAccessWidth|bytes\\.size\\(\\) == 16"
    "Contract.AtomicExecution.writeSharedBytesOfAnAccessWidth|bytes\\.size\\(\\) == 16"
    "Contract.Validator.unrunnableWithinTheDefault|UnrunnableProposals\\.includes\\(unrunnable\\)"
    "Contract.HostCall.argumentsAsWideAsTheParams|args\\.size\\(\\) == type\\.params\\.size\\(\\)"
    "Contract.HostCall.resultsAsWideAsTheResults|results\\.size\\(\\) == type\\.results\\.size\\(\\)"
    "Contract.RawValue.globalAssignsItsOwnKind|kindOf\\(value\\) == type\\.type\\.kind"
    "Contract.Store.gcHeapWithinTheOffsetRange|_limits\\.maxGcHeapBytes <= garbagecollection::MaxHeapBytes"
    "Contract.Store.hostRootsWithinTheSlotBits|_limits\\.maxHostRoots <= MaxHostRoots"
    "Contract.RootScope.closedOutOfOrder|\\*_innermost == this"
    "Contract.ReferenceGc.fieldsSpanNeverAliasesTheStack|!_rootSources\\.holdsCellIn\\(std::as_bytes\\(pending\\)\\)"
    "Contract.Store.sharedMemoryHasNoSpan|_memory != nullptr"
    "Contract.Store.addGlobalOfItsOwnKind|kindOf\\(value\\) == type\\.type\\.kind"
    "Contract.Store.internRecursionGroupInGroupForm|std::ranges::all_of\\(group, inGroupForm\\)"
    "Contract.Store.supertypeBeforeItsSubtype|position < depths\\.size\\(\\)"
    "Contract.Store.grownMemoryKeepsItsTail|keepsItsTail\\(memory\\)"
    "Contract.Store.guardPageLayoutIsWellFormed|!services\\.guardPageLayout\\.has_value\\(\\) .. isWellFormed\\(\\*services\\.guardPageLayout\\)"
    "Contract.Store.destroyedMidCall|_threadContext._invocationDepth == 0"
    "Contract.Lowering.dispatchMustBeAvailable|isAvailable\\(config\\.dispatch\\)"
    # IPollObserver: one row per row of runtime::ObserverRefusedEntryPoints.
    "Contract.Observer.growMemory|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.growTable|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.internType|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addHostFunction|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addModuleFunction|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addTable|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addMemory|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.importSharedMemory|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addGlobal|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addTag|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addException|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.addModuleInstance|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.releaseTrailing|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.poll|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.chargeFrame|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.releaseFrame|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.bindDispatch|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.invocation|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.collectWith|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.reserveObject|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.setGlobal|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.tableSet|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.memoryRange|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.instanceCall|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.instanceMemoryRange|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.collect|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.newStruct|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.newArray|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.newArrayFromBytes|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.structSet|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.arraySet|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.arrayReadBytes|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.arrayWriteBytes|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Store.stepBudgetScopeNeedsARunningBudget|store\\.isStepBudgetRunning\\(\\)"
    "Contract.Store.stepBudgetScopeNeedsASettledBudget|store\\.budgetState\\(\\) == BudgetState::Settled"
    "Contract.Store.lentBudgetForbidsStorePolls|_frameAdmission\\.budget == BudgetState::Settled"
    "Contract.Store.lentBudgetForbidsChargingFrames|_frameAdmission\\.budget == BudgetState::Settled"
    "Contract.Store.lentBudgetForbidsReleasingFrames|_frameAdmission\\.budget == BudgetState::Settled"
    # A frame's own check, not ~InvocationScope's (whose text reads "_store->"): through an interpreter's
    # frame, and with both of the states a frame Requires violated at once.
    "Contract.Interpreter.lentBudgetEndsAtAReentryFrame|_frameAdmission\\.budget == BudgetState::Settled"
    "Contract.Observer.chargeFrameWithTheBudgetLent|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Observer.releaseFrameWithTheBudgetLent|_frameAdmission\\.observation == PollObservation::Idle"
    "Contract.Store.invocationEndsSettled|_store->_frameAdmission\\.budget == BudgetState::Settled"
    "Contract.Store.bindOnlyModuleFunctions|!functions\\[first\\]\\.isHost\\(\\)"
    "Contract.Store.bindOnlyExistingFunctions|entries\\.size\\(\\) <= _functions\\.size\\(\\)"
    # GCC 16 with modules prints this expression elaborated: "...FunctionInstance::moduleInstance) ==
    # ((unsigned int)((const uint32_t)moduleInstance))".
    "Contract.Store.bindOnlyTheInstancesOwnFunctions|.*functions.*moduleInstance\\)? == .*moduleInstance"
    # GCC 16 prints this one elaborated too: "...FunctionInstance::codeIndex) == 0".
    "Contract.Store.bindOnlyTheInstancesRun|.*functions.*codeIndex\\)? == 0"
    "Contract.Store.bindOnlyAnUnbrokenRun|.*function.*moduleInstance.*codeIndex.* == .*index"
    "Contract.DispatchRowPool.idleTablesBounded|_limits\\.maxIdleTables <= MaxIdleDispatchRowTables"
    "Contract.Store.bindOnlyWhereRowsAreKept|_dispatchRows\\.has_value\\(\\)"
    "Contract.Store.refusedGrowLeavesTheMemory|_view\\.bytes == before\\.bytes && \\(before\\.bytes == 0 \\|\\| _view\\.base == before\\.base\\)"
    "Contract.Store.grantedGrowReachesItsSize|_view\\.bytes == newBytes"
    "Contract.ObjectLayout.functionTypeHasNoObjects|array != nullptr"
    "Contract.StorageTypes.unpackOnlyPacked|row\\.packed != binary::PackedType::None"
    "Contract.Heap.maxBytesWithinTheOffsetRange|maxBytes <= MaxHeapBytes"
    "Contract.Heap.bumpWholeObjects|bytes >= ObjectHeaderBytes && bytes % ObjectAlignment == 0"
    "Contract.Heap.growOnlyBetweenCollections|_phase == HeapPhase::Allocating"
    "Contract.Heap.oneCollectionAtATime|_phase == HeapPhase::Allocating"
    "Contract.Heap.finishOnlyACollection|_phase == HeapPhase::Collecting"
    "Contract.Heap.offsetInItsRegion|offset >= start && offset - start < region\\.size\\(\\)"
    "Contract.Heap.regionOfTheSizeAsked|!region \\|\\| region->size\\(\\) == size"
    "Contract.Heap.regionAligned|!region \\|\\| std::bit_cast<uintptr_t>\\(region->data\\(\\)\\) % ObjectAlignment == 0"
    "Contract.Roots.referenceWordHasNoTypeIndex|reference\\.heap\\.typeIndex == 0"
    "Contract.Roots.visitedCellHoldsAReference|reference\\.kind <= runtime::LastRefKind"
    "Contract.Roots.listOutlivesItsRegistrations|_lead == nullptr && _first == nullptr"
    "Contract.Roots.onlyTheTailEndsWhileACollectionIsPaused|next == nullptr \\|\\| list\\._unregistering == Unregistering::Any"
    "Contract.Roots.onlyTheTailLinkEndsWhileACollectionIsPaused|next == nullptr \\|\\| list\\._unregistering == Unregistering::Any"
    "Contract.Roots.linkEndsUnlinked|_state == RootSourceLinkState::Unlinked"
    "Contract.Heap.fromSpaceOnlyInACollection|_phase == HeapPhase::Collecting"
    "Contract.CopyingCollector.collectOnlyWhenIdle|_phase == CollectionPhase::Idle"
    "Contract.CopyingCollector.resumeBeforeTheMutator|context\\.heap\\.get\\(\\)\\.usedBytes\\(\\) == _pausedUsedBytes"
    "Contract.Heap.gapFirstInToSpace|_phase == HeapPhase::Collecting && _used == 0 && bytes % ObjectAlignment == 0"
    "Contract.Listing.wholeOperations|row\\.words <= code\\.size\\(\\)"
    "Contract.Interpreter.dispatchMustBeAvailable|isAvailable\\(dispatch\\)"
    "Contract.Interpreter.debugCodeNeedsItsInterpreter|lowered\\.kind\\(\\) == kind"
    "Contract.Interpreter.productionCodeNeedsItsInterpreter|lowered\\.kind\\(\\) == kind"
    # Engine's constructor checks each engine's own precondition through its row (EngineRow::admits).
    "Contract.Engine.interpreterDispatchMustBeAvailable|engines::rowOf\\(_config\\.engine\\)->admits\\(_config\\)"
    "Contract.Engine.debugCodeNeedsTheInterpreter|engines::rowOf\\(_config\\.engine\\)->admits\\(_config\\)"
    "Contract.Engine.deterministicCompiledNeedsAFittingGrant|engines::rowOf\\(_config\\.engine\\)->admits\\(_config\\)"
    "Contract.Store.constructorRefusesAStackFit|options\\.stackFit == StackFit::AsGiven"
    "Contract.Store.debuggerServesOneLiveStore|debugger\\.has_value\\(\\)"
    "Contract.Debugger.outlivesItsStore|_hook->attachment\\(\\) == Attachment::Free"
    "Contract.Store.constructorNeedsAnExecutor|executor\\.has_value\\(\\)"
    "Contract.Engine.knownEngine|engines::rowOf\\(_config\\.engine\\) != nullptr"
    "Contract.Engine.executionEngineNameOfAnEngine|row != nullptr"
    "Contract.Engine.waitInterruptSliceIsPositive|_config\\.waitInterruptSlice\\.count\\(\\) > 0"
    "Contract.Function.moveAssignmentStaysInItsArena|_memory == other\\._memory"
    "Contract.Registers.registerRowOfARegister|reg\\.number < RegistersPerFile"
    "Contract.Arm64Conventions.conventionRowOfAnotherArchitecture|found != ConventionRows\\.end\\(\\)"
    "Contract.Immediates.synthesisOfAValuePastTheWidth|\\(value & ~maskOf\\(width\\)\\) == 0"
    "Contract.Arm64Encoder.faultingAccessWithAVirtualCountdown|address->countdown\\.kind != RegisterKind::Virtual"
    "Contract.Arm64Atomics.operationFormsOfACompareExchange|operation >= binary::AtomicOperation::Add && index < AtomicOperationTable\\.size\\(\\)"
    "Contract.BranchLayout.branchToABlockLeftOut|order\\.position\\(site\\.target\\)\\.has_value\\(\\)"
    "Contract.BranchLayout.conditionIsAnImmediate|condition != nullptr"
    "Contract.BranchLayout.farBranchToALabelNeverBound|index < labelOffsets\\.size\\(\\) && labelOffsets\\[index\\] != Unbound"
    "Contract.BranchLayout.farBranchesCountTheSameEveryPass|farForms\\.empty\\(\\) \\|\\| farForms\\.size\\(\\) == observer\\.farBranches\\.size\\(\\)"
    "Contract.BranchLayout.farBranchWithoutAForm|_observer != nullptr \\|\\| site < _forms\\.size\\(\\)"
    "Contract.BranchLayout.farFormWithoutABranch|observer != nullptr \\|\\| far\\.farBranches\\(\\) == farForms\\.size\\(\\)"
    "Contract.Builder.reserveParametersOnce|capacity == 0"
    "Contract.Function.removeBlocksKeepsTheEntry|index != 0 && index < _blocks\\.size\\(\\) && \\(!previous \\|\\| \\*previous < index\\)"
    "Contract.Function.removeBlocksLeavesNoEdgeIntoThem|target != Unnumbered"
    "Contract.Rewrite.substitutionRefusesACycle|resolve\\(to\\) != from"
    "Contract.Rewrite.substitutionReplacesOnce|index < _next\\.size\\(\\) && _next\\[index\\] == from"
    "Contract.Rewrite.dropsNoParameterOfTheEntry|!isDropped\\(value\\)"
    "Contract.ValidationError.subtypeDeclarationNamesItsSupertype|error\\.supertype\\.has_value\\(\\)"
    "Contract.Lowering.foldedOffsetFitsADisplacement|bits <= Int32Maximum"
    "Contract.CodeBuffer.oneFaultSitePerInstruction|faultSiteAdmissionOf\\(offset\\(\\), _faultSites\\) == FaultSiteAdmission::Admitted"
    "Contract.CodeBuffer.unwindRecordNeedsAnOpenFrame|_openFrame\\.has_value\\(\\)"
    "Contract.CodeBuffer.unwindRecordWithinItsPrologueRange|prologueOffset <= std::numeric_limits<uint8_t>::max\\(\\)"
    "Contract.CodeBuffer.closeFrameNeedsAnOpenFrame|_openFrame\\.has_value\\(\\)"
    "Contract.PlatformCodeMemory.callTargetsMustBeAligned|std::ranges::all_of\\(request\\.callTargets, isAlignedCallTarget\\)"
    "Contract.PlatformCodeMemory.callTargetsLieWithinTheCode|std::ranges::all_of\\(request\\.callTargets, withinTheCode\\)"
    "Contract.PlatformCodeMemory.unwindTableLiesWithinTheCode|liesWithin\\(request\\.unwindTable, request\\.code\\)"
    "Contract.CompiledModuleCode.callTargetsAreTheHostsEntries|code\\.empty\\(\\) \\|\\| compiled\\.callTargets == compiler::hostCallTargetsOf"
    "Contract.CompiledModuleCode.trampolineFollowsZeros|code->codeBytes == 0 \\|\\| compiler::hasZeroEntryPrefix\\(sealed->code\\(\\), code->trampolineOffset\\)"
    "Contract.CompiledModuleCode.unwindTableLiesWithinTheCode|uint64_t \\{ compiled\\.unwindTableOffset \\} \\+ compiled\\.unwindTableBytes <= code\\.size\\(\\)"
    "Contract.WindowsUnwind.framePointerOffsetAtMost240|record\\.size <= MaximumFramePointerOffset"
    "Contract.WindowsUnwind.framePointerOffsetIsAMultipleOf16|record\\.size % 16 == 0"
    "Contract.WindowsUnwind.arm64PairOffsetPastItsForm|value\\.has_value\\(\\)"
    "Contract.WindowsUnwind.arm64RegisterBelowItsBase|value\\.has_value\\(\\)"
    "Contract.WindowsUnwind.arm64AllocationInWholeSlots|value\\.has_value\\(\\)"
    "Contract.WindowsUnwind.arm64LengthInWholeInstructions|frame\\.functionBytes % Arm64InstructionBytes == 0"
    "Contract.WindowsUnwind.arm64OperationHasItsCode|code\\.has_value\\(\\)"
    "Contract.WindowsUnwind.signedFrameWithoutItsSigningRecord|signingAgrees\\(frame, own\\)"
    "Contract.WindowsUnwind.signingRecordInAnUnsignedFrame|signingAgrees\\(frame, own\\)"
    "Contract.CodeRegistry.capacityIsNotZero|capacity != 0"
    "Contract.CodeRegistry.sitesAreSorted|isWellFormed\\(region\\)"
    "Contract.CodeRegistry.removesOnlyAnOccupiedSlot|index < states\\.size\\(\\) && states\\[index\\] == SlotState::Occupied"
    "Contract.AlternateSignalStack.destroyedOnItsOwnThread|_stacks->currentThread\\(\\) == _owner"
    "Contract.AlternateSignalStack.pageSizeIsAPowerOfTwo|std::has_single_bit\\(memory->pageSize\\(\\)\\) && std::has_single_bit\\(memory->allocationGranularity\\(\\)\\)"
    "Contract.Engine.guardPagesNeedTheCompiledEngine|_config\\.engine == ExecutionEngine::Compiled"
    "Contract.Engine.guardPagesNeedAFaultHandler|mode\\.faultHandler != nullptr"
    "Contract.Engine.guardMustBeAPageMultipleOfTheInjectedPageSize|mode\\.layout\\.guardBytes != 0 && mode\\.layout\\.guardBytes % pageSize == 0"
    "Contract.Engine.guardMustNotBeEmpty|mode\\.layout\\.guardBytes != 0 && mode\\.layout\\.guardBytes % pageSize == 0"
    "Contract.CompiledExecutor.storeHasTheExecutorsLayout|store\\.guardPageLayout\\(\\) == _config\\.guardPageLayout"
    "Contract.CompiledExecutor.guardCodeReliesOnTheStoresLayout|compiled\\.boundsMode != compiler::BoundsMode::GuardPages \\|\\| std::optional \\{ compiled\\.layout \\} == _config\\.guardPageLayout"
    "Contract.Engine.guardIsAtMostTwoGiB|mode\\.layout\\.guardBytes <= runtime::MaximumGuardBytes"
    "Contract.Engine.reservationIsWholePages|mode\\.layout\\.reservationBytes % pageSize == 0"
    "Contract.CompileConfig.explicitModeHasNoLayout|boundsMode == BoundsMode::GuardPages \\? runtime::isWellFormed\\(layout\\)"
    "Contract.Engine.faultHandlerReadsTheHostTargetsRegisters|target == nullptr \\|\\| mode\\.faultHandler->roles\\(\\) == target->registerRoles"
    "Contract.CompiledModuleCode.guardCodeNeedsAHandler|!guarded \\|\\| handler != nullptr"
    "Contract.CompiledModuleCode.registeredExactlyWhenItNeedsIt|_registration\\.has_value\\(\\) == needsRegistration\\(\\*_code\\)"
    "Contract.Compiler.trampolineBindsTheTrapExit|trapExitOffset\\.has_value\\(\\)"
    "Contract.CompiledRoots.appendedOnlyWhileInnermost|parked\\.has_value\\(\\) \\|\\| _stack->entries == _depth"
    "Contract.Fiber.resumeOfAFinishedFiber|_phase != Phase::Running && _phase != Phase::Finished"
    "Contract.Fiber.destroyingASuspendedFiber|hasNoLiveFrames\\(\\)"
    "Contract.Fiber.suspendOfAnotherFiber|_switcher->runsTheCaller\\(\\)"
    "Contract.BudgetedFiberStackAllocator.releaseOnlyWhatItHandedOut|_charged >= _chargePerStack"
    "Contract.ExecutionContext.fiberInvocationNeedsARunningBudget|_store->isStepBudgetRunning\\(\\)"
    "Contract.ExecutionContext.switchRequiresASettledBudget|_frameAdmission\\.budget == BudgetState::Settled"
    "Contract.ExecutionContext.hostReturningOnAnotherContext|&returnedOn == &calledOn"
    "Contract.ExecutionContext.interpretedHostReturningOnAnotherContext|&returnedOn == &calledOn"
    "Contract.ExecutionContext.referenceHostReturningOnAnotherContext|&returnedOn == &calledOn"
    "Contract.ExecutionContext.resumeMidInvocationNeedsARunningBudget|&next == &_threadContext \\|\\| next\\._invocationDepth == 0 \\|\\| isStepBudgetRunning\\(\\)"
    "Contract.ExecutionContext.switchIntoAnotherStore|next\\._store == this"
    "Contract.ExecutionContext.storeDestroyedWithAnInvocationOnAnotherStack|_contextsAway == 0"
    "Contract.ExecutionContext.compiledResumeNeedsAPreparedThread|_preparedThreads == nullptr \\|\\| _preparedThreads->currentThread\\(\\) == _thread"
    "Contract.Unwind.contextSlotOnlyWhereTheCodeKeepsIt|frame\\.code\\.code->contextReload == compiler::machine::ContextReload::AfterEveryCall"
    "Contract.Unwind.landingPadWithinItsSite|landingPad >= site\\.firstLandingPad && landingPad - site\\.firstLandingPad < site\\.landingPadCount")
set(isolineContractCases)
foreach(contract IN LISTS isolineContractRows)
    string(FIND "${contract}" "|" separator)
    string(SUBSTRING "${contract}" 0 ${separator} contractCase)
    math(EXPR textBegin "${separator} + 1")
    string(SUBSTRING "${contract}" ${textBegin} -1 contractText)
    list(APPEND isolineContractCases "${contractCase}")
    # The target's name, not its file: only then does CMake run it through CMAKE_CROSSCOMPILING_EMULATOR
    # (qemu, wine) where the tests are cross-compiled.
    add_test(NAME ${contractCase} COMMAND isoline_test "${contractCase}")
    set_tests_properties(${contractCase} PROPERTIES
                         LABELS unit
                         PASS_REGULAR_EXPRESSION "Precondition failed\\. ${contractText}"
                         FAIL_REGULAR_EXPRESSION "SURVIVED"
                         # A case whose subject this host lacks (no backend generates code for it) skips,
                         # and Catch2 exits 4 when every case it ran skipped.
                         SKIP_RETURN_CODE 4)
endforeach()
# A stale read of a from-space the stress collector poisoned and released: only ASan sees it, as a use after
# free (StressCollector.poisonsFromSpace sees the poison itself, through a memory that keeps what it releases).
# ASan exits after its report on Linux but aborts on macOS (abort_on_error defaults on there), a death CTest
# counts as a failure whatever the output: abort_on_error=0 makes it exit on every host.
if(ISOLINE_SANITIZE STREQUAL "address")
    add_test(NAME StressCollector.staleReadAborts COMMAND isoline_test "StressCollector.staleReadAborts")
    set_tests_properties(StressCollector.staleReadAborts PROPERTIES
                         LABELS unit
                         ENVIRONMENT "ASAN_OPTIONS=abort_on_error=0"
                         PASS_REGULAR_EXPRESSION "heap-use-after-free"
                         FAIL_REGULAR_EXPRESSION "SURVIVED")
endif()
# Every [.contract] case of isoline_test has a row above, and every row a case: a case without a row
# would never run.
string(REPLACE ";" "," isolineContractCaseList "${isolineContractCases}")
add_test(NAME contract-rows-complete
         COMMAND ${CMAKE_COMMAND} -DTEST_BINARY=$<TARGET_FILE:isoline_test> "-DTEST_EMULATOR=${isolineTestEmulator}"
                 "-DEXPECTED=${isolineContractCaseList}" -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckContractRows.cmake")
set_tests_properties(contract-rows-complete PROPERTIES LABELS unit)

# The memory-bound cases of the unit tests: each case tagged [.hostile] in isoline_test builds a hostile
# shape that a broken cap would let grow without bound, so the unit run hides them and they run here,
# capped. A sanitizer build caps its resident memory through ASan; any other build its address space
# through prlimit where the host has it; an emulated cross build (wine, qemu) runs them uncapped. The cases'
# own arenas bound nothing: they measure on a budget no shape reaches, so the cap is what keeps a broken bound
# from taking the host.
find_program(ISOLINE_PRLIMIT prlimit)
# One capped ctest entry: @name runs isoline_test's cases of @spec within @seconds (scaled by the flavour's
# ISOLINE_TEST_TIMEOUT_FACTOR).
function(isolineAddHostileTest name spec seconds)
    if(ISOLINE_SANITIZE STREQUAL "address")
        add_test(NAME ${name} COMMAND isoline_test "${spec}")
        set_tests_properties(${name} PROPERTIES
                             ENVIRONMENT "ASAN_OPTIONS=hard_rss_limit_mb=4096:allocator_may_return_null=1")
    elseif(ISOLINE_PRLIMIT AND NOT CMAKE_CROSSCOMPILING AND NOT ISOLINE_SANITIZE STREQUAL "thread")
        add_test(NAME ${name} COMMAND "${ISOLINE_PRLIMIT}" --as=6442450944 -- $<TARGET_FILE:isoline_test> "${spec}")
    else()
        add_test(NAME ${name} COMMAND isoline_test "${spec}")
    endif()
    math(EXPR timeout "${seconds} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    # A case whose subject this host lacks (a SIMD shape where no target the host runs lowers SIMD) skips, and
    # Catch2 exits 4 when every case it ran skipped.
    set_tests_properties(${name} PROPERTIES LABELS unit TIMEOUT ${timeout} SKIP_RETURN_CODE 4)
endfunction()
# The hostile cases, each a compile or translation of millions of body units, run an entry each, side by side:
# one row per case, its name and its seconds; the entry is named after the case, less a "Hostile." prefix.
set(isolineHostileCases
    "Hostile.compilesLargeOrdinaryFunctionsUnderTheDefaultBudget|300"
    "Hostile.liveInEntriesStayWithinTheReservation.dense.Production|300"
    "Hostile.liveInEntriesStayWithinTheReservation.dense.Deterministic|300"
    "Hostile.liveInEntriesStayWithinTheReservation.pastAPowerOfTwo.Production|300"
    "Hostile.liveInEntriesStayWithinTheReservation.pastAPowerOfTwo.Deterministic|300"
    "Hostile.manyTinyFunctionsStayWithinTheArtifactCap|600"
    "Hostile.refusesPastTheMemoryBudget|300"
    "Hostile.refusesTheLargestBodyPastTheDefaultBudget|300"
    "Hostile.specFunctionsStayWithinTheirReservation|900"
    # The weights CompileWeightsWithFeature holds, each measured as its column's weight is, with its feature.
    "Hostile.eachFeatureWeightStaysWithinItsWeight|1200"
    "Hostile.runtimeStubCallsStayWithinTheirWeightUnderWindowsAbi|600"
    # Hostile.everyVectorOpcodeStaysWithinItsWeight, one case per x86-64 SIMD tier above the baseline
    # (x86_64::SimdTierTable): every SIMD opcode's probe within its class's weight at the tier.
    "Hostile.everyVectorOpcodeStaysWithinItsWeight.SSSE3|1200"
    "Hostile.everyVectorOpcodeStaysWithinItsWeight.SSE4.1|1200"
    "Hostile.everyVectorOpcodeStaysWithinItsWeight.SSE4.2|1200"
    "Hostile.everyVectorOpcodeStaysWithinItsWeight.AVX2|1200"
    "Hostile.everyVectorOpcodeStaysWithinItsWeight.AVX-512|1200"
    "Hostile.everyVectorOpcodeStaysWithinItsWeight.AVX-512_full|1200"
    # P5b-a's (P5b Task 8): compiled on every host, run where the host runs compiled code.
    "Hostile.tailCallChainsWithThousandArguments|600"
    "Hostile.fiftyThousandReferenceLocals|600"
    # P5b-b's (P5b Task 16): compiled on every host, run where the host runs compiled code.
    "Hostile.tenThousandCallsInDeepHandlers|600"
    "Hostile.fiftyThousandExnrefLocalsAcrossCalls|600"
    # P5b-c's (P5b Task 27): compiled for every target that lowers SIMD, on every host, run where the host runs
    # compiled SIMD code.
    "Hostile.fiftyThousandVectorsLiveAcrossALoop|600"
    # 317 s in gcc-debug on a Ryzen 9 9950X3D under load (2026-12-19), past 600 on the nightly's GCC debug
    # shard: the budget of everyVectorOpcodeStaysWithinItsWeight, its sibling of like weight.
    "Hostile.manyDistinctShufflesWithinTheArtifactCap|1200"
    "LoopAssignments.refusesPastTheTotalCap|300"
    "MemoryTranslation.wideIndirectCallsRefuseAtThePoolCap|300"
    "Translator.branchArgumentsAreCharged|300"
    # arm64's (P6 Task 15): compiled on every host; its executed large functions run where the host runs
    # arm64 code.
    "Arm64Hostile.threeMebibyteFunctionCompiles.Apple|300"
    "Arm64Hostile.threeMebibyteFunctionCompiles.Windows|300"
    "Arm64Hostile.threeMebibyteFunctionRuns|600"
    "Arm64Hostile.largestBrTable|600"
    "Arm64Hostile.specFunctionsStayWithinTheirReservation|900")
# Hostile.eachWeightClassStaysWithinItsWeight, one case per weight class and column (Hostile_test.cpp registers
# one per row of CompileWeights for x86-64 and, as Arm64Hostile.…, for arm64), named after the row's name, read
# from the table itself: from its opening line to the first line that closes a table, since the header holds
# other tables with names of their own.
set(isolineWeightTable "${PROJECT_SOURCE_DIR}/src/isoline/compiler/Compiler.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${isolineWeightTable}")
file(READ "${isolineWeightTable}" isolineWeightText)
string(FIND "${isolineWeightText}" "inline constexpr auto CompileWeights =" isolineWeightStart)
if(isolineWeightStart EQUAL -1)
    message(FATAL_ERROR "CompileWeights not found in ${isolineWeightTable}")
endif()
string(SUBSTRING "${isolineWeightText}" ${isolineWeightStart} -1 isolineWeightText)
string(FIND "${isolineWeightText}" "\n});" isolineWeightEnd)
string(SUBSTRING "${isolineWeightText}" 0 ${isolineWeightEnd} isolineWeightText)
string(REGEX MATCHALL "\n *\\.name = \"[^\"]+\",\n" isolineWeightRows "${isolineWeightText}")
foreach(row IN LISTS isolineWeightRows)
    string(REGEX REPLACE "^\n *\\.name = \"([^\"]+)\",\n$" "\\1" weightClass "${row}")
    string(REPLACE " " "_" weightClass "${weightClass}")
    list(APPEND isolineHostileCases "Hostile.eachWeightClassStaysWithinItsWeight.${weightClass}|1200"
                                    "Arm64Hostile.eachWeightClassStaysWithinItsWeight.${weightClass}|1200")
endforeach()
# Hostile.hostileShapesStayWithinTheBudget, one case per suite, hostile shape and mode (Hostile_test.cpp
# registers one per row of HostileShapes and of ShapeModes in each of its shapeSuites(): x86-64's, and arm64's
# with and without pads), named after the shape's entry and the mode's suffix, read from the tables themselves.
set(isolineHostileShapeTable "${PROJECT_SOURCE_DIR}/src/isoline/compiler/Hostile_test.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${isolineHostileShapeTable}")
file(STRINGS "${isolineHostileShapeTable}" isolineHostileShapeRows REGEX "\\.entry = \"[a-z_]+\"")
file(STRINGS "${isolineHostileShapeTable}" isolineHostileModeRows REGEX "\\.suffix = \"[A-Za-z]+\"")
if(NOT isolineHostileModeRows)
    message(FATAL_ERROR "ShapeModes not found in ${isolineHostileShapeTable}")
endif()
foreach(row IN LISTS isolineHostileShapeRows)
    string(REGEX MATCH "\\.entry = \"([a-z_]+)\"" match "${row}")
    set(shape "${CMAKE_MATCH_1}")
    foreach(modeRow IN LISTS isolineHostileModeRows)
        string(REGEX MATCH "\\.suffix = \"([A-Za-z]+)\"" match "${modeRow}")
        list(APPEND isolineHostileCases
             "Hostile.hostileShapesStayWithinTheBudget.${shape}.${CMAKE_MATCH_1}|900"
             "Arm64Hostile.hostileShapesStayWithinTheBudget.${shape}.${CMAKE_MATCH_1}|900"
             "Arm64Hostile.hostileShapesStayWithinTheBudgetUnpadded.${shape}.${CMAKE_MATCH_1}|900")
    endforeach()
endforeach()
set(isolineHostileNames "")
foreach(row IN LISTS isolineHostileCases)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 case)
    list(GET fields 1 seconds)
    list(APPEND isolineHostileNames "${case}")
    string(REGEX REPLACE "^Hostile\\." "" entry "${case}")
    string(REGEX REPLACE "^Arm64Hostile\\." "arm64." entry "${entry}")
    isolineAddHostileTest(isoline_hostile.${entry} "${case}" ${seconds})
endforeach()
# Every [.hostile] case has its entry, and every entry a case: a case without one would never run.
string(REPLACE ";" "," isolineHostileCaseList "${isolineHostileNames}")
add_test(NAME hostile-rows-complete
         COMMAND ${CMAKE_COMMAND} -DTEST_BINARY=$<TARGET_FILE:isoline_test> "-DTEST_EMULATOR=${isolineTestEmulator}"
                 "-DSPEC=[.hostile]" "-DEXPECTED=${isolineHostileCaseList}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckContractRows.cmake")
set_tests_properties(hostile-rows-complete PROPERTIES LABELS unit)

# The time-bound cases of the unit tests: each case tagged [.timing] in isoline_test pins a ratio of
# times on a shape that a quadratic pass would blow up, so it runs alone, serially, with a generous
# timeout.
add_test(NAME isoline_timing COMMAND isoline_test "[.timing]")
set_tests_properties(isoline_timing PROPERTIES LABELS unit TIMEOUT 900 RUN_SERIAL TRUE)
