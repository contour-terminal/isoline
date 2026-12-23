# SPDX-License-Identifier: Apache-2.0

# The official WebAssembly spec suite, imported by scripts/import-spec-tests.py into one directory
# per .wast file: the verbatim .wast script with its oracle manifest and the oracle's .wasm files. The
# import is committed, so running it needs neither the network nor wasm-tools.

# The comparison of two engines' states before every instruction, which the differential harness runs too
# (tests/differential).
add_library(isoline_state_trace STATIC StateTrace.cpp)
target_include_directories(isoline_state_trace PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_state_trace PUBLIC isoline::core)
isoline_apply_target_policy(isoline_state_trace)

add_library(isoline_spectest STATIC ComponentSpectest.cpp ComponentValues.cpp Hex.cpp Oracle.cpp ScriptRunner.cpp SpecCheck.cpp
            OutcomeLog.cpp SpecEngine.cpp SteppingHandler.cpp WastReader.cpp)
# The stress collector, which the reference-stress runs name (SpecEngine's CollectorNames): a test-only collector,
# compiled into the unit tests too (src/isoline/CMakeLists.txt).
target_sources(isoline_spectest PRIVATE
               "${PROJECT_SOURCE_DIR}/src/isoline/garbagecollection/testing/StressCollector.cpp")
target_include_directories(isoline_spectest PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# The component model's suites run through the same reader and runner (D12), so the harness links it.
target_link_libraries(isoline_spectest PUBLIC isoline_state_trace isoline::core isoline::text isoline::component isoline::component_text)
# A script's threads run on std::threads, each waiting for its agent on a thread of the host-stack row's stack
# (ScriptRunner).
find_package(Threads REQUIRED)
target_link_libraries(isoline_spectest PUBLIC Threads::Threads isoline_small_stack_thread)
# ThreadSchedule::Interleaved runs each batch of a script's threads on the interleaving scheduler (D15).
target_link_libraries(isoline_spectest PUBLIC isoline_threads_testing)
isoline_apply_target_policy(isoline_spectest)

# The runner runs a Deterministic compiled script on a thread of the stack its grant needs
# (runtime/testing/SmallStackThread.hpp), which it reaches through the harness's isoline_small_stack_thread.
add_executable(isoline_spec_runner SpecRunner.cpp)
target_link_libraries(isoline_spec_runner PRIVATE isoline_spectest core::platform)
# TEST: it is run by ctest alone, so a failing spec file must end it rather than open a dialog.
isoline_apply_target_policy(isoline_spec_runner TEST)

target_link_libraries(isoline_spec_runner PRIVATE isoline_cache_testing)

# Verifies the objects `isoline_spec_runner --write-objects` wrote (VerifyObjects.cpp).
add_executable(isoline_verify_objects VerifyObjects.cpp)
target_link_libraries(isoline_verify_objects PRIVATE isoline_cache_testing core::platform)
isoline_apply_target_policy(isoline_verify_objects TEST)

add_executable(isoline_spectest_test
               ComponentSpectest_test.cpp
               ComponentValues_test.cpp
               CoreTrapWording_test.cpp
               Oracle_test.cpp
               OutcomeLog_test.cpp
               ScriptRunner_test.cpp
               SpecCheck_test.cpp
               SpecThreads_test.cpp
               SpecEngine_test.cpp
               SpecFeatures_test.cpp
               SpecSimdProbe_test.cpp
               StateTrace_test.cpp
               SteppingHandler_test.cpp
               WastReader_test.cpp
               # Spec.simdUnderAMaskedProbe compiles x86-64 code through the compiled-code harness's seam.
               "${PROJECT_SOURCE_DIR}/src/isoline/execution/testing/CompileOne.cpp")
target_link_libraries(isoline_spectest_test PRIVATE isoline_spectest core::platform Catch2::Catch2WithMain)
# WastReader.ordinalsMatchWasmTools reads its fixture, tests/spec/ordinals, from the source tree.
target_compile_definitions(isoline_spectest_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_spectest_test TEST)
# The cases tagged [threading] or [atomics] run again as a test of their own, labelled threading, which the TSan
# gate selects (ctest -L threading).
add_test(NAME isoline_spectest_test COMMAND isoline_spectest_test)
add_test(NAME isoline_spectest_test.threading COMMAND isoline_spectest_test "[threading],[atomics]")
math(EXPR isolineSpecUnitTestTimeout "600 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
set_tests_properties(isoline_spectest_test PROPERTIES LABELS unit TIMEOUT ${isolineSpecUnitTestTimeout})
set_tests_properties(isoline_spectest_test.threading PROPERTIES LABELS "unit;threading"
                     TIMEOUT ${isolineSpecUnitTestTimeout})
# The hidden cases of a thread stuck past its interrupt, which end the process: each judged by the run's report
# alone (PASS_REGULAR_EXPRESSION, which ignores the exit status), which only the abort path prints, naming the
# stuck thread (each up to the `;` of the report, which would split the property into a list whose every item
# alone passes). Each aborts within a second; its own bound fails a run that hangs instead, long before the
# preset's.
math(EXPR isolineSpecAbandonTimeout "30 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
add_test(NAME isoline_spectest_test.abandon
         COMMAND isoline_spectest_test "ScriptRunner.abortsOverAThreadStuckPastItsInterrupt")
set_tests_properties(isoline_spectest_test.abandon PROPERTIES LABELS "unit;threading" TIMEOUT ${isolineSpecAbandonTimeout}
                     PASS_REGULAR_EXPRESSION "stuck.wast:1: the thread of command 0 did not end within 200 ms of its interrupt")
add_test(NAME isoline_spectest_test.abandonNested
         COMMAND isoline_spectest_test "ScriptRunner.abortsNamingTheInnermostStuckThread")
set_tests_properties(isoline_spectest_test.abandonNested PROPERTIES LABELS "unit;threading"
                     TIMEOUT ${isolineSpecAbandonTimeout}
                     PASS_REGULAR_EXPRESSION "nested.wast:2: the thread of command 1 did not end within 200 ms of its interrupt")

# The feature set each suite source runs with: the 3.0 release its own standard, a proposal's suite
# every feature Isoline knows, as its tests build on 3.0.
set(specFeatures_wasm3 wasm3)
set(specFeatures_wide-arithmetic all)
set(specFeatures_custom-page-sizes all)
set(specFeatures_compact-imports all)
set(specFeatures_threads all)
# The suite sources whose scripts that start threads run again under so many seeds, their threads interleaved
# by the deterministic scheduler (D15): what each litmus `either` set must hold under too.
set(specSeeds_threads 64)
# The suite sources the compiled engine does not run, as specUncompiled_<source> "<why>": none since P21b,
# whose compiler runs the threads suite too.

# The bound of one spec file's test: four times the slowest one under ASan (return_call_ref, 30 s), so that a
# hang fails instead of running to the preset's limit; ISOLINE_TEST_TIMEOUT_FACTOR multiplies it under an
# emulator, as it does each unit-test area's.
math(EXPR isolineSpecTestTimeout "120 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")

# The bound of a run that stops at every instruction (SpecRunner --debug): 15 times as
# much, over twice the slowest one under ASan with five beside it (return_call_ref's step run, 13 minutes).
math(EXPR isolineSpecEveryStopTimeout "15 * ${isolineSpecTestTimeout}")
# Reading every value at every instruction of the suite takes six hours under ASan, most of it in eight scripts that
# recurse or loop for long. The ASan build reads every stop of a script's first million and every 64th after
# (StateTrace.hpp's LeadingStops), every other build the sample, and the nightly differential run every stop, as
# spec.debug-nightly-* (label debug-nightly, which every preset leaves out).
string(FIND "${ISOLINE_SANITIZE}" address specDebugLeadingStops)
if(specDebugLeadingStops EQUAL -1)
    set(specDebugLeadingStops OFF)
else()
    set(specDebugLeadingStops ON)
endif()
# The runner's status for a script no two engines' states can be compared on, as it starts threads (SpecRunner.cpp's
# SeveralAgentsStatus), which its test counts as skipped.
set(specSeveralAgentsStatus 5)

# The guard-page layouts the compiled engine's spec runs leave bounds checks to (SpecRunner --bounds), by the
# name a test carries: Wasmtime parity (checks elided) and Contour's 32 MiB cap (index checked, offsets
# folded). Their faults need Isoline's handler over AddressSanitizer's (ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT).
set(specGuardLayouts parity capped)
set(specGuardEnvironment "${ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT}")
# A guard-page run on a host whose backend withholds guard-page code exits with this status (SpecRunner.cpp's
# GuardPageCodeWithheldStatus), which its test counts as skipped.
set(specGuardWithheldStatus 4)

## @brief Registers the test of one imported .wast file on one engine: the reference interpreter as
## spec.<source>.<path with / as .> (label spec), the interpreter under a dispatch as
## spec.interpreter.<dispatch>.<source>.<path> (labels spec and interpreter) and, on debug code, as
## spec.interpreter-debug.<dispatch>.<source>.<path> (labels spec and interpreter), the compiled one in an execution mode
## as spec.compiled.<mode>.<source>.<path> (labels spec and compiled), and the compiled one on guard pages of a
## layout in a mode as spec.compiled-guard.<layout>.<mode>.<source>.<path> (labels spec, compiled and
## guardpages). The compiled engine's code also goes through sealed objects (SpecRunner --via-object: precompile,
## seal under a fixed test key, verify or accept from the trusted channel, load), as
## spec.compiled-object.<mode>.<source>.<path> (labels spec and object) and, on guard pages,
## spec.compiled-object-guard.<layout>.<mode>.<source>.<path> (labels spec, object and guardpages). Each fails unless the file's script skips exactly as many commands as files.txt pins, the same
## on every engine, and exactly as many are pending on the engine; the compiled engine skips besides the commands on modules its compiler defers
## (compiled-skips.txt), in either bounds mode. A source with a count in specSeeds_<source> runs each script
## that starts threads again under that many seeds (isoline_spec_runner --seeds).
## The reference interpreter also runs every file under the stress collector, as spec.reference-stress.<source>.<path>
## (label spec), the interpreter on every dispatch, as spec.interpreter-stress.<dispatch>.<source>.<path> (labels
## spec and interpreter), and the compiled engine in each mode, as spec.compiled-stress.<mode>.<source>.<path>
## (labels spec and compiled).
## Debug code also runs every file with its state before an instruction compared with the reference interpreter's, as
## spec.debug-compare.<dispatch>.<source>.<path>, on the first dispatch under the stress collector, every stop collecting
## too, as spec.debug-compare-stress.*; and there under a debugger that steps through it, compared with a run without
## one, as spec.debug-step-stress.<dispatch>.<source>.<path>; all in an ASan build alone and at every stop of the first
## million, then every 64th; on every dispatch and at every stop as spec.debug-nightly-<compare|step>.* (label debug-nightly alone); and
## with the first 4096 states and every 64th after compared, as
## spec.debug-sample.<dispatch>.<source>.<path>, which stands in for all of these in CI's quick lane
## (scripts/ctest-shards.py). Each has the labels spec and interpreter.
## @param engine debug-nightly-compare, debug-nightly-step, debug-compare, debug-compare-stress,
##               debug-step-stress, debug-sample, reference, reference-stress, interpreter, interpreter-debug,
##               interpreter-stress, compiled, compiled-stress,
##               compiled-guard, compiled-object or compiled-object-guard.
## @param variant The interpreter's dispatch (switch, threaded or tailcall), the compiled engine's mode
##                (production or deterministic), the guard-page run's <layout>.<mode> (specGuardLayouts);
##                empty for the reference.
## @param pending How many commands files.txt pins pending on the engine.
function(isoline_add_spec_test engine variant source path skips pending)
    # Every object-route run pins how many modules fall outside the route (object-outside.txt): none unless a row says.
    set(outsideArguments --expect-outside 0)
    if(DEFINED "specObjectOutside_${source}/${path}")
        set(outsideArguments --expect-outside ${specObjectOutside_${source}/${path}})
    endif()
    string(REPLACE "/" "." testName "${source}.${path}")
    set(engineArguments)
    set(seedArguments)
    if(DEFINED specSeeds_${source})
        set(seedArguments --seeds ${specSeeds_${source}})
    endif()
    if(engine STREQUAL "reference")
        set(testName "spec.${testName}")
        set(labels spec)
    elseif(engine STREQUAL "reference-stress")
        # The whole suite under the stress collector (P20 Task 12): a collection at every safepoint, moving every
        # object and poisoning from-space, so that a root the reference interpreter fails to report reads poison.
        set(testName "spec.${engine}.${testName}")
        set(engineArguments --collector stress)
        set(labels spec)
    elseif(engine STREQUAL "interpreter")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine ${engine} --dispatch ${variant})
        set(labels spec ${engine})
    elseif(engine STREQUAL "interpreter-debug")
        # The whole suite on debug code (issue #17), whose bodies are lowered apart and run by loops of their own.
        # Not under seeds: the scheduler of an interleaved run observes the store's polls, and debug code has no
        # observer-only poll sites, so such a store refuses a module with atomics (ObserverPollsMissing).
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine interpreter --dispatch ${variant} --debug-code emitted)
        set(seedArguments)
        set(labels spec interpreter)
    elseif(engine MATCHES "^debug-nightly-(compare|step)$")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine interpreter --dispatch ${variant} --debug-code emitted --debug ${CMAKE_MATCH_1})
        set(seedArguments)
        set(labels debug-nightly)
    elseif(engine MATCHES "^debug-(compare|sample|step)(-stress)?$")
        # Not under seeds, as on debug code without a debugger.
        set(debugRun "${CMAKE_MATCH_1}")
        set(debugStress "${CMAKE_MATCH_2}")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine interpreter --dispatch ${variant} --debug-code emitted)
        set(seedArguments)
        if(debugRun STREQUAL "sample")
            list(APPEND engineArguments --debug compare --debug-sample sparse)
        else()
            list(APPEND engineArguments --debug ${debugRun} --debug-sample leading)
        endif()
        if(debugStress)
            list(APPEND engineArguments --collector stress)
        endif()
        set(labels spec interpreter)
    elseif(engine STREQUAL "interpreter-stress")
        # The whole suite under the stress collector on every dispatch (P20 Task 17), as the reference's: a root
        # the interpreter fails to report, or a heap window or display index it fails to read again after a
        # safepoint, reads poison.
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine interpreter --dispatch ${variant} --collector stress)
        set(labels spec interpreter)
    elseif(engine STREQUAL "compiled")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine ${engine} --mode ${variant})
        set(labels spec ${engine})
    elseif(engine STREQUAL "compiled-stress")
        # The whole suite under the stress collector on compiled code (P20b Task 26): a root a stack map leaves
        # out, in either mode's root policy (D6), reads poison.
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine compiled --mode ${variant} --collector stress)
        set(labels spec compiled)
    elseif(engine STREQUAL "compiled-object")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine compiled --mode ${variant} --via-object alternate ${outsideArguments})
        set(labels spec object)
    else()
        set(testName "spec.${engine}.${variant}.${testName}")
        string(REPLACE "." ";" layoutAndMode "${variant}")
        list(GET layoutAndMode 0 layout)
        list(GET layoutAndMode 1 mode)
        set(engineArguments --engine compiled --mode ${mode} --bounds guard-${layout})
        set(labels spec compiled guardpages)
        if(engine STREQUAL "compiled-object-guard")
            list(APPEND engineArguments --via-object alternate ${outsideArguments})
            set(labels spec object guardpages)
        endif()
    endif()
    add_test(NAME ${testName}
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/${source}/${path}" "${skips}"
                     --features "${specFeatures_${source}}" --pending "${pending}" ${engineArguments} ${seedArguments})
    set_tests_properties(${testName} PROPERTIES LABELS "${labels}" TIMEOUT ${isolineSpecTestTimeout})
    if(engine MATCHES "^debug-")
        set_tests_properties(${testName} PROPERTIES TIMEOUT ${isolineSpecEveryStopTimeout})
    endif()
    if(engine MATCHES "^debug-(nightly-)?(compare|sample)")
        set_tests_properties(${testName} PROPERTIES SKIP_RETURN_CODE ${specSeveralAgentsStatus})
    endif()
    if(engine MATCHES "-guard$")
        set_tests_properties(${testName} PROPERTIES SKIP_RETURN_CODE ${specGuardWithheldStatus})
        if(specGuardEnvironment)
            set_tests_properties(${testName} PROPERTIES ENVIRONMENT_MODIFICATION "${specGuardEnvironment}")
        endif()
    endif()
endfunction()

# The modules the object route leaves outside it, per file (`<source> <path> <count> [<architecture>]`; derived
# files have the source `derived/<source>`; a file without a row has none): `--via-object` falls back to the engine's
# own code for a module the object route's api::Engine cannot decode or validate (a Staged feature's, which the
# compiler compiles but the engine does not offer: typed references where no value of a concrete type occurs, wide
# arithmetic, tail calls, until their rows flipped with P5b Task 9, which emptied the file), and the runner fails on
# any count but the pinned one, so the fallback cannot widen unseen.
# A row naming an architecture (X64 or Arm64, as compiled-skips.txt names them) counts on that target alone: a
# feature staged for one target first compiles, and so falls back, there alone (CompilerFeatureTable's lowered
# column). Every row the host counts must name a file the object route runs.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS object-outside.txt)
file(STRINGS object-outside.txt specObjectOutsideRows REGEX "^[^#]" ENCODING UTF-8)
include("${CMAKE_CURRENT_SOURCE_DIR}/CompiledSkips.cmake")
get_property(specObjectOutsideArchitectures GLOBAL PROPERTY ISOLINE_COMPILED_ARCHITECTURES)
get_property(specObjectOutsideHost GLOBAL PROPERTY ISOLINE_HOST_ARCHITECTURE)
# The same rows as compiled-skips.txt's, read alike (CompiledSkips_test.cmake pins how): every row's file is one
# the object route must run, its count the host's.
isoline_read_compiled_skips(PREFIX specObjectOutside HOST "${specObjectOutsideHost}"
                            ARCHITECTURES ${specObjectOutsideArchitectures} ROWS ${specObjectOutsideRows}
                            FILE tests/spec/object-outside.txt)

get_property(specDispatches GLOBAL PROPERTY ISOLINE_INTERPRETER_DISPATCH_NAMES)
if(NOT specDispatches)
    message(FATAL_ERROR "tests/spec: no interpreter dispatch is compiled, so no spec.interpreter.* test would run; "
                        "src/isoline/interpreter/CMakeLists.txt must set ISOLINE_INTERPRETER_DISPATCH_NAMES first")
endif()

# The commands the compiled engine skips beyond files.txt's, per file: those on a module whose compiler
# refuses a feature it defers to P5b, and on every module importing from one (`<source> <path> <skips>
# [<architecture>]`, a file without a row skips none). A row naming an architecture adds its skips on that target
# alone: a feature staged for one target while the other's lowering is open (CompilerFeatureTable's lowered
# column). docs/conformance.md pins their totals per target.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS compiled-skips.txt)
file(STRINGS compiled-skips.txt specCompiledSkipRows REGEX "^[^#]" ENCODING UTF-8)
get_property(specCompiledArchitectures GLOBAL PROPERTY ISOLINE_COMPILED_ARCHITECTURES)
get_property(specHostArchitecture GLOBAL PROPERTY ISOLINE_HOST_ARCHITECTURE)
isoline_read_compiled_skips(PREFIX specCompiledSkips HOST "${specHostArchitecture}"
                            ARCHITECTURES ${specCompiledArchitectures} ROWS ${specCompiledSkipRows})
# How CompiledSkips.cmake reads the rows: an architecture's row on its target alone, and a malformed architecture
# name, a trailing blank or two rows of one file and architecture refused at configure time.
add_test(NAME spec-compiled-skips-rows
         COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/CompiledSkips_test.cmake")
set_tests_properties(spec-compiled-skips-rows PROPERTIES LABELS lint PASS_REGULAR_EXPRESSION "compiled-skips: ok")
foreach(case IN ITEMS unknown-architecture empty-architecture duplicate object-outside)
    add_test(NAME spec-compiled-skips-refuses-${case}
             COMMAND "${CMAKE_COMMAND}" -DCASE=${case} -P "${CMAKE_CURRENT_SOURCE_DIR}/CompiledSkips_test.cmake")
endforeach()
set_tests_properties(spec-compiled-skips-refuses-unknown-architecture PROPERTIES LABELS lint
                     PASS_REGULAR_EXPRESSION "unknown architecture 'aarch64'")
set_tests_properties(spec-compiled-skips-refuses-empty-architecture PROPERTIES LABELS lint
                     PASS_REGULAR_EXPRESSION "\\[<architecture>\\]', got 'wasm3 core/a 3 '")
set_tests_properties(spec-compiled-skips-refuses-duplicate PROPERTIES LABELS lint
                     PASS_REGULAR_EXPRESSION "names wasm3/core/a twice for Arm64")
set_tests_properties(spec-compiled-skips-refuses-object-outside PROPERTIES LABELS lint
                     PASS_REGULAR_EXPRESSION "tests/spec/object-outside.txt: names wasm3/core/a twice for X64")
# The compiled engine's tests run where a backend generates code for the host and its float row pins the
# control register (src/isoline/CMakeLists.txt).
get_property(specHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
set(specCompiledModes production deterministic)

# One test per imported .wast file and engine, in files.txt's order (isoline_add_spec_test()). An `exclude`
# row names a file that is deliberately not imported; a row may pin pending counts per engine,
# `pending reference:<n> interpreter:<n>`.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS files.txt)
file(STRINGS files.txt specFiles REGEX "^[^#]" ENCODING UTF-8)
list(GET specDispatches 0 specDebugDispatch)
foreach(entry IN LISTS specFiles)
    if(entry MATCHES "^[^ ]+ +[^ ]+ +exclude .+$")
        continue()
    endif()
    if(NOT entry MATCHES "^([^ ]+) +([^ ]+) +([0-9]+)( +pending +reference:([0-9]+) +interpreter:([0-9]+))?$")
        message(FATAL_ERROR "tests/spec/files.txt: expected '<source> <path> <skips>', '<source> <path> <skips> "
                            "pending reference:<n> interpreter:<n>' or '<source> <path> exclude <reason>', "
                            "got '${entry}'")
    endif()
    set(source "${CMAKE_MATCH_1}")
    set(path "${CMAKE_MATCH_2}")
    set(skips "${CMAKE_MATCH_3}")
    set(referencePending 0)
    set(interpreterPending 0)
    if(CMAKE_MATCH_4)
        set(referencePending "${CMAKE_MATCH_5}")
        set(interpreterPending "${CMAKE_MATCH_6}")
    endif()
    if(NOT DEFINED specFeatures_${source})
        message(FATAL_ERROR "tests/spec/files.txt: no feature set for the suite source '${source}'")
    endif()
    isoline_add_spec_test(reference "" "${source}" "${path}" "${skips}" "${referencePending}")
    isoline_add_spec_test(reference-stress "" "${source}" "${path}" "${skips}" "${referencePending}")
    foreach(dispatch IN LISTS specDispatches)
        isoline_add_spec_test(interpreter "${dispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
        isoline_add_spec_test(interpreter-debug "${dispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
        isoline_add_spec_test(interpreter-stress "${dispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
        # The first dispatch's states are compared with every stop collecting, below: the same states.
        if(specDebugLeadingStops AND NOT dispatch STREQUAL specDebugDispatch)
            isoline_add_spec_test(debug-compare "${dispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
        endif()
        isoline_add_spec_test(debug-nightly-compare "${dispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
        isoline_add_spec_test(debug-nightly-step "${dispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
    endforeach()
    # Collecting at a stop reads the stops' own records, which every dispatch shares, and so does the debugger that
    # steps: on one of them. So the sample. The nightly run steps on the others.
    isoline_add_spec_test(debug-sample "${specDebugDispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
    if(specDebugLeadingStops)
        isoline_add_spec_test(debug-compare-stress "${specDebugDispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
        isoline_add_spec_test(debug-step-stress "${specDebugDispatch}" "${source}" "${path}" "${skips}" "${interpreterPending}")
    endif()
    list(REMOVE_ITEM specCompiledSkipFiles "${source}/${path}")
    if(DEFINED specUncompiled_${source})
        continue()
    endif()
    if(specHostRunsCompiledCode)
        set(compiledSkips "${skips}")
        if(DEFINED "specCompiledSkips_${source}/${path}")
            math(EXPR compiledSkips "${skips} + ${specCompiledSkips_${source}/${path}}")
        endif()
        foreach(mode IN LISTS specCompiledModes)
            # The compiled engine defers a GC module, so its commands skip there (compiled-skips.txt) rather
            # than pend.
            isoline_add_spec_test(compiled "${mode}" "${source}" "${path}" "${compiledSkips}" 0)
            isoline_add_spec_test(compiled-stress "${mode}" "${source}" "${path}" "${compiledSkips}" 0)
            foreach(layout IN LISTS specGuardLayouts)
                isoline_add_spec_test(compiled-guard "${layout}.${mode}" "${source}" "${path}" "${compiledSkips}" 0)
            endforeach()
        endforeach()
        # Through sealed objects, in the production mode: what an object carries is mode-independent, and
        # the deterministic mode's code is the same sealing route over other code.
        list(REMOVE_ITEM specObjectOutsideFiles "${source}/${path}")
        isoline_add_spec_test(compiled-object production "${source}" "${path}" "${compiledSkips}" 0)
        foreach(layout IN LISTS specGuardLayouts)
            isoline_add_spec_test(compiled-object-guard "${layout}.production" "${source}" "${path}"
                                  "${compiledSkips}" 0)
        endforeach()
    endif()
endforeach()
if(specCompiledSkipFiles)
    message(FATAL_ERROR "tests/spec/compiled-skips.txt: no files.txt row imports ${specCompiledSkipFiles}")
endif()

# The derivations the compiled engine runs of imported files that use a feature it defers
# (scripts/derive-spec-tests.py, tests/spec/derived/files.txt): on the reference interpreter as
# spec.derived.<source>.<path>, which shows the derivation meaningful, and on the compiled engine in both modes as
# spec.compiled.<mode>.derived.<source>.<path>, and on guard pages of each layout as
# spec.compiled-guard.<layout>.<mode>.derived.<source>.<path> (the production mode also through sealed objects, as
# spec.compiled-object[-guard].*); spec-derived-current fails when a derivation is
# stale.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS derived/files.txt)
file(STRINGS derived/files.txt specDerivedFiles REGEX "^[^#]" ENCODING UTF-8)
foreach(entry IN LISTS specDerivedFiles)
    if(NOT entry MATCHES "^([^ ]+) +([^ ]+) +([0-9]+)$")
        message(FATAL_ERROR "tests/spec/derived/files.txt: expected '<source> <path> <skips>', got '${entry}'")
    endif()
    set(source "${CMAKE_MATCH_1}")
    set(path "${CMAKE_MATCH_2}")
    set(skips "${CMAKE_MATCH_3}")
    string(REPLACE "/" "." derivedName "derived.${source}.${path}")
    set(derivedArguments "${CMAKE_CURRENT_SOURCE_DIR}/derived/${source}/${path}" "${skips}" --features
                         "${specFeatures_${source}}")
    set(derivedOutside --expect-outside 0)
    if(DEFINED "specObjectOutside_derived/${source}/${path}")
        set(derivedOutside --expect-outside ${specObjectOutside_derived/${source}/${path}})
    endif()
    list(REMOVE_ITEM specObjectOutsideFiles "derived/${source}/${path}")
    add_test(NAME spec.${derivedName} COMMAND isoline_spec_runner ${derivedArguments})
    set_tests_properties(spec.${derivedName} PROPERTIES LABELS spec)
    if(specHostRunsCompiledCode)
        foreach(mode IN LISTS specCompiledModes)
            add_test(NAME spec.compiled.${mode}.${derivedName}
                     COMMAND isoline_spec_runner ${derivedArguments} --engine compiled --mode ${mode})
            set_tests_properties(spec.compiled.${mode}.${derivedName} PROPERTIES LABELS "spec;compiled")
            if(mode STREQUAL "production")
                add_test(NAME spec.compiled-object.${mode}.${derivedName}
                         COMMAND isoline_spec_runner ${derivedArguments} --engine compiled --mode ${mode}
                                 --via-object alternate ${derivedOutside})
                set_tests_properties(spec.compiled-object.${mode}.${derivedName} PROPERTIES LABELS "spec;object")
            endif()
            foreach(layout IN LISTS specGuardLayouts)
                set(guardName spec.compiled-guard.${layout}.${mode}.${derivedName})
                add_test(NAME ${guardName}
                         COMMAND isoline_spec_runner ${derivedArguments} --engine compiled --mode ${mode}
                                 --bounds guard-${layout})
                set_tests_properties(${guardName} PROPERTIES LABELS "spec;compiled;guardpages"
                                     SKIP_RETURN_CODE ${specGuardWithheldStatus})
                if(specGuardEnvironment)
                    set_tests_properties(${guardName} PROPERTIES ENVIRONMENT_MODIFICATION "${specGuardEnvironment}")
                endif()
                if(mode STREQUAL "production")
                    set(objectGuardName spec.compiled-object-guard.${layout}.${mode}.${derivedName})
                    add_test(NAME ${objectGuardName}
                             COMMAND isoline_spec_runner ${derivedArguments} --engine compiled --mode ${mode}
                                     --bounds guard-${layout} --via-object alternate ${derivedOutside})
                    set_tests_properties(${objectGuardName} PROPERTIES LABELS "spec;object;guardpages"
                                         SKIP_RETURN_CODE ${specGuardWithheldStatus})
                    if(specGuardEnvironment)
                        set_tests_properties(${objectGuardName} PROPERTIES
                                             ENVIRONMENT_MODIFICATION "${specGuardEnvironment}")
                    endif()
                endif()
            endforeach()
        endforeach()
    endif()
endforeach()
if(specHostRunsCompiledCode AND specObjectOutsideFiles)
    message(FATAL_ERROR "tests/spec/object-outside.txt: no object-route run covers ${specObjectOutsideFiles}")
endif()

# --write-objects: the runner writes the sealed object of each module of one spec file to a directory, which
# tests/fuzz seeds its object corpus from, and a second process verifies every one of them under the test key.
if(specHostRunsCompiledCode)
    set(specObjectDirectory "${CMAKE_CURRENT_BINARY_DIR}/objects")
    add_test(NAME spec.write-objects.write
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/address" 0
                     --features "${specFeatures_wasm3}" --engine compiled --via-object alternate
                     --write-objects "${specObjectDirectory}")
    set_tests_properties(spec.write-objects.write PROPERTIES
                         LABELS "spec;object" TIMEOUT ${isolineSpecTestTimeout}
                         FIXTURES_SETUP isoline-spec-objects PASS_REGULAR_EXPRESSION "object\t[^\t]+[.]isoline\t[0-9a-f]+"
                         FAIL_REGULAR_EXPRESSION "failed [1-9]")
    add_test(NAME spec.write-objects.verify COMMAND isoline_verify_objects "${specObjectDirectory}")
    set_tests_properties(spec.write-objects.verify PROPERTIES
                         LABELS "spec;object" FIXTURES_REQUIRED isoline-spec-objects
                         PASS_REGULAR_EXPRESSION "verified [1-9][0-9]*")
    # Each route of --via-object runs a whole file, and its count line says which way the objects came back:
    # `sealed` verifies every one, `channel` accepts every one, `alternate` does both; none falls outside
    # the object route (a module its engine could not load would run on engine code instead, masked). The
    # regular expressions replace the exit status, so a failed command fails them too.
    foreach(route IN ITEMS sealed channel alternate)
        add_test(NAME spec.object-route.${route}
                 COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/address" 0
                         --features "${specFeatures_wasm3}" --engine compiled --via-object ${route})
    endforeach()
    set(specRouteLine "objects: [1-9][0-9]* modules through sealed objects, ")
    set_tests_properties(spec.object-route.sealed PROPERTIES PASS_REGULAR_EXPRESSION
                         "${specRouteLine}[1-9][0-9]* verified, 0 accepted from the channel, 0 outside")
    set_tests_properties(spec.object-route.channel PROPERTIES PASS_REGULAR_EXPRESSION
                         "${specRouteLine}0 verified, [1-9][0-9]* accepted from the channel, 0 outside")
    set_tests_properties(spec.object-route.alternate PROPERTIES PASS_REGULAR_EXPRESSION
                         "${specRouteLine}[1-9][0-9]* verified, [1-9][0-9]* accepted from the channel, 0 outside")
    set_tests_properties(spec.object-route.sealed spec.object-route.channel spec.object-route.alternate
                         PROPERTIES LABELS "spec;object" TIMEOUT ${isolineSpecTestTimeout}
                         FAIL_REGULAR_EXPRESSION "failed [1-9]")
    # The runner refuses what would write nothing: objects need the object route.
    add_test(NAME spec.write-objects.needs-route
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/address" 0
                     --features "${specFeatures_wasm3}" --engine compiled --write-objects "${specObjectDirectory}")
    set_tests_properties(spec.write-objects.needs-route PROPERTIES
                         LABELS "spec;object" PASS_REGULAR_EXPRESSION "--write-objects needs --via-object")
    # An objects directory that cannot be made is reported as a value, with its reason, and fails the run.
    add_test(NAME spec.write-objects.bad-directory
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/address" 0
                     --features "${specFeatures_wasm3}" --engine compiled --via-object alternate
                     --write-objects "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt/objects")
    set_tests_properties(spec.write-objects.bad-directory PROPERTIES
                         LABELS "spec;object" PASS_REGULAR_EXPRESSION "cannot create .*CMakeLists.txt/objects")
endif()

# --debug compare: the runner compares debug code's state before every instruction with the reference interpreter's
# (StateTrace). Its count line says how many states it compared, so that a run that compared none shows. A script that
# starts threads is skipped, and the options that make no sense are refused.
set(specDebugCompare --engine interpreter --debug-code emitted --debug compare)
add_test(NAME spec.debug.compares
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0 --features "${specFeatures_wasm3}"
                 ${specDebugCompare})
set_tests_properties(spec.debug.compares PROPERTIES
                     PASS_REGULAR_EXPRESSION
                     "debug: [1-9][0-9]+ of [1-9][0-9]+ states compared, positions, locals and operands, none differs"
                     FAIL_REGULAR_EXPRESSION "failed [1-9];verdicts differ;states differ;are pinned")
# A planted difference is found, at its stop, and fails the run: the expression replaces the exit status, which the
# second row holds it to.
add_test(NAME spec.debug.finds-a-difference
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0 --features "${specFeatures_wasm3}"
                 ${specDebugCompare} --debug-plant 100)
set_tests_properties(spec.debug.finds-a-difference PROPERTIES
                     PASS_REGULAR_EXPRESSION "the states differ at stop 100\nreference: depth [0-9]+\n  frame 0")
add_test(NAME spec.debug.fails-over-a-difference
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0 --features "${specFeatures_wasm3}"
                 ${specDebugCompare} --debug-plant 100)
set_tests_properties(spec.debug.fails-over-a-difference PROPERTIES WILL_FAIL TRUE)
add_test(NAME spec.debug.misses-no-plant
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0 --features "${specFeatures_wasm3}"
                 ${specDebugCompare} --debug-plant 1000000000)
set_tests_properties(spec.debug.misses-no-plant PROPERTIES
                     PASS_REGULAR_EXPRESSION "the state planted at stop 1000000000 was not found")
# So does a step run whose debugger lost a stop, took an entry for a step, showed a wrong value or gave a wrong reason.
set(specDebugFaults lost entry value reason)
set(specDebugFaultStop_lost 100)
set(specDebugFaultStop_entry 0)
set(specDebugFaultStop_value 100)
set(specDebugFaultStop_reason 100)
set(specDebugFault_lost "the debugger reports [0-9]+ stops, [0-9]+ entries, [0-9]+ throws, [0-9]+ traps, but the engine has")
set(specDebugFault_entry "${specDebugFault_lost}")
set(specDebugFault_value "does not hold: stop 100: (local|operand) 0 of frame 0")
set(specDebugFault_reason "does not hold: stop 100: a throw is reported where there is none")
set(specDebugFaultTests)
foreach(fault IN LISTS specDebugFaults)
    foreach(check IN ITEMS finds fails-over)
        add_test(NAME spec.debug.step-${check}-${fault}
                 COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0
                         --features "${specFeatures_wasm3}" --engine interpreter --debug-code emitted --debug step
                         --debug-plant ${fault}:${specDebugFaultStop_${fault}})
        list(APPEND specDebugFaultTests spec.debug.step-${check}-${fault})
    endforeach()
    set_tests_properties(spec.debug.step-finds-${fault} PROPERTIES PASS_REGULAR_EXPRESSION "${specDebugFault_${fault}}")
    set_tests_properties(spec.debug.step-fails-over-${fault} PROPERTIES WILL_FAIL TRUE)
endforeach()
set_tests_properties(${specDebugFaultTests} PROPERTIES LABELS "spec;interpreter" TIMEOUT ${isolineSpecTestTimeout})
# A sample that reads no stop of a script that has some fails: this one's first is past the script's end.
foreach(run IN ITEMS compare step)
    add_test(NAME spec.debug.${run}-reads-something
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0
                     --features "${specFeatures_wasm3}" --engine interpreter --debug-code emitted --debug ${run}
                     --debug-sample 1000000000)
    set_tests_properties(spec.debug.${run}-reads-something PROPERTIES
                         PASS_REGULAR_EXPRESSION "the sample read none of [1-9][0-9]* stops"
                         LABELS "spec;interpreter" TIMEOUT ${isolineSpecTestTimeout})
endforeach()
# A sampled run says which bound ended the reading of every stop.
add_test(NAME spec.debug.names-the-bound
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/fac" 0 --features "${specFeatures_wasm3}"
                 ${specDebugCompare} --debug-sample sparse)
set_tests_properties(spec.debug.names-the-bound PROPERTIES
                     PASS_REGULAR_EXPRESSION "none differs; every 64th after 4096 stops"
                     LABELS "spec;interpreter" TIMEOUT ${isolineSpecTestTimeout})
add_test(NAME spec.debug.skips-threads
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/threads/core/threads/LB" 0
                 --features "${specFeatures_threads}" ${specDebugCompare})
set_tests_properties(spec.debug.skips-threads PROPERTIES
                     PASS_REGULAR_EXPRESSION "skipped, no two engines interleave a script's threads alike")
add_test(NAME spec.debug.needs-debug-code
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0 --features "${specFeatures_wasm3}"
                 --engine interpreter --debug compare)
set_tests_properties(spec.debug.needs-debug-code PROPERTIES PASS_REGULAR_EXPRESSION "--debug needs --debug-code emitted")
add_test(NAME spec.debug.sample-needs-debug
         COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/wasm3/core/gc/array" 0 --features "${specFeatures_wasm3}"
                 --debug-sample 2)
set_tests_properties(spec.debug.sample-needs-debug PROPERTIES PASS_REGULAR_EXPRESSION "--debug-sample needs --debug")
set_tests_properties(spec.debug.compares spec.debug.skips-threads spec.debug.needs-debug-code
                     spec.debug.sample-needs-debug spec.debug.finds-a-difference
                     spec.debug.misses-no-plant spec.debug.fails-over-a-difference
                     PROPERTIES LABELS "spec;interpreter" TIMEOUT ${isolineSpecTestTimeout})
