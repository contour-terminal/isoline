# SPDX-License-Identifier: Apache-2.0

# The official WebAssembly spec suite, imported by scripts/import-spec-tests.py into one directory
# per .wast file: the verbatim .wast script with its oracle manifest and the oracle's .wasm files. The
# import is committed, so running it needs neither the network nor wasm-tools.

add_library(isoline_spectest STATIC ComponentSpectest.cpp ComponentValues.cpp Hex.cpp Oracle.cpp SpecCheck.cpp SpecEngine.cpp
            WastReader.cpp)
target_include_directories(isoline_spectest PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# The component model's suites run through the same reader and runner (D12), so the harness links it.
target_link_libraries(isoline_spectest PUBLIC isoline::core isoline::text isoline::component isoline::component_text)
isoline_apply_target_policy(isoline_spectest)

# The runner runs a Deterministic compiled script on a thread of the stack its grant needs
# (runtime/testing/SmallStackThread.hpp), the platform's half selected as the unit tests select it.
if(WIN32)
    set(specSmallStackThread "${PROJECT_SOURCE_DIR}/src/isoline/runtime/testing/SmallStackThreadWindows.cpp")
else()
    set(specSmallStackThread "${PROJECT_SOURCE_DIR}/src/isoline/runtime/testing/SmallStackThreadPosix.cpp")
endif()
get_property(specSmallStackBytes GLOBAL PROPERTY ISOLINE_SMALL_STACK_BYTES)
add_executable(isoline_spec_runner SpecRunner.cpp "${specSmallStackThread}")
target_link_libraries(isoline_spec_runner PRIVATE isoline_spectest)
target_compile_definitions(isoline_spec_runner PRIVATE ISOLINE_SMALL_STACK_BYTES=${specSmallStackBytes})
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(isoline_spec_runner PRIVATE Threads::Threads)
endif()
# TEST: it is run by ctest alone, so a failing spec file must end it rather than open a dialog.
isoline_apply_target_policy(isoline_spec_runner TEST)

add_executable(isoline_spectest_test
               ComponentSpectest_test.cpp
               ComponentValues_test.cpp
               CoreTrapWording_test.cpp
               Oracle_test.cpp
               SpecCheck_test.cpp
               SpecEngine_test.cpp
               SpecFeatures_test.cpp
               WastReader_test.cpp)
target_link_libraries(isoline_spectest_test PRIVATE isoline_spectest Catch2::Catch2WithMain)
# WastReader.ordinalsMatchWasmTools reads its fixture, tests/spec/ordinals, from the source tree.
target_compile_definitions(isoline_spectest_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_spectest_test TEST)
add_test(NAME isoline_spectest_test COMMAND isoline_spectest_test)
math(EXPR isolineSpecUnitTestTimeout "600 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
set_tests_properties(isoline_spectest_test PROPERTIES LABELS unit TIMEOUT ${isolineSpecUnitTestTimeout})

# The feature set each suite source runs with: the 3.0 release its own standard, a proposal's suite
# every feature Isoline knows, as its tests build on 3.0.
set(specFeatures_wasm3 wasm3)
set(specFeatures_wide-arithmetic all)
set(specFeatures_custom-page-sizes all)
set(specFeatures_compact-imports all)

# The bound of one spec file's test: four times the slowest one under ASan (return_call_ref, 30 s), so that a
# hang fails instead of running to the preset's limit; ISOLINE_TEST_TIMEOUT_FACTOR multiplies it under an
# emulator, as it does each unit-test area's.
math(EXPR isolineSpecTestTimeout "120 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")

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
## spec.interpreter.<dispatch>.<source>.<path> (labels spec and interpreter), the compiled one in an execution mode
## as spec.compiled.<mode>.<source>.<path> (labels spec and compiled), and the compiled one on guard pages of a
## layout in a mode as spec.compiled-guard.<layout>.<mode>.<source>.<path> (labels spec, compiled and
## guardpages). Each fails unless the file's script skips exactly as many commands as files.txt pins, the same
## on every engine; the compiled engine skips besides the commands on modules its compiler defers
## (compiled-skips.txt), in either bounds mode.
## @param engine reference, interpreter, compiled or compiled-guard.
## @param variant The interpreter's dispatch (switch, threaded or tailcall), the compiled engine's mode
##                (production or deterministic), the guard-page run's <layout>.<mode> (specGuardLayouts);
##                empty for the reference.
function(isoline_add_spec_test engine variant source path skips)
    string(REPLACE "/" "." testName "${source}.${path}")
    set(engineArguments)
    if(engine STREQUAL "reference")
        set(testName "spec.${testName}")
        set(labels spec)
    elseif(engine STREQUAL "interpreter")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine ${engine} --dispatch ${variant})
        set(labels spec ${engine})
    elseif(engine STREQUAL "compiled")
        set(testName "spec.${engine}.${variant}.${testName}")
        set(engineArguments --engine ${engine} --mode ${variant})
        set(labels spec ${engine})
    else()
        set(testName "spec.${engine}.${variant}.${testName}")
        string(REPLACE "." ";" layoutAndMode "${variant}")
        list(GET layoutAndMode 0 layout)
        list(GET layoutAndMode 1 mode)
        set(engineArguments --engine compiled --mode ${mode} --bounds guard-${layout})
        set(labels spec compiled guardpages)
    endif()
    add_test(NAME ${testName}
             COMMAND isoline_spec_runner "${CMAKE_CURRENT_SOURCE_DIR}/${source}/${path}" "${skips}"
                     --features "${specFeatures_${source}}" ${engineArguments})
    set_tests_properties(${testName} PROPERTIES LABELS "${labels}" TIMEOUT ${isolineSpecTestTimeout})
    if(engine STREQUAL "compiled-guard")
        set_tests_properties(${testName} PROPERTIES SKIP_RETURN_CODE ${specGuardWithheldStatus})
        if(specGuardEnvironment)
            set_tests_properties(${testName} PROPERTIES ENVIRONMENT_MODIFICATION "${specGuardEnvironment}")
        endif()
    endif()
endfunction()

get_property(specDispatches GLOBAL PROPERTY ISOLINE_INTERPRETER_DISPATCH_NAMES)
if(NOT specDispatches)
    message(FATAL_ERROR "tests/spec: no interpreter dispatch is compiled, so no spec.interpreter.* test would run; "
                        "src/isoline/interpreter/CMakeLists.txt must set ISOLINE_INTERPRETER_DISPATCH_NAMES first")
endif()

# The commands the compiled engine skips beyond files.txt's, per file: those on a module whose compiler
# refuses a feature it defers to P5b, and on every module importing from one (`<source> <path> <skips>`, a
# file without a row skips none). docs/conformance.md pins their total.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS compiled-skips.txt)
file(STRINGS compiled-skips.txt specCompiledSkipRows REGEX "^[^#]" ENCODING UTF-8)
foreach(entry IN LISTS specCompiledSkipRows)
    if(NOT entry MATCHES "^([^ ]+) +([^ ]+) +([0-9]+)$")
        message(FATAL_ERROR "tests/spec/compiled-skips.txt: expected '<source> <path> <skips>', got '${entry}'")
    endif()
    set("specCompiledSkips_${CMAKE_MATCH_1}/${CMAKE_MATCH_2}" "${CMAKE_MATCH_3}")
    list(APPEND specCompiledSkipFiles "${CMAKE_MATCH_1}/${CMAKE_MATCH_2}")
endforeach()
# The compiled engine's tests run where a backend generates code for the host and its float row pins the
# control register (src/isoline/CMakeLists.txt).
get_property(specHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
set(specCompiledModes production deterministic)

# One test per imported .wast file and engine, in files.txt's order (isoline_add_spec_test()). An `exclude`
# row names a file that is deliberately not imported.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS files.txt)
file(STRINGS files.txt specFiles REGEX "^[^#]" ENCODING UTF-8)
foreach(entry IN LISTS specFiles)
    if(entry MATCHES "^[^ ]+ +[^ ]+ +exclude .+$")
        continue()
    endif()
    if(NOT entry MATCHES "^([^ ]+) +([^ ]+) +([0-9]+)$")
        message(FATAL_ERROR "tests/spec/files.txt: expected '<source> <path> <skips>' "
                            "or '<source> <path> exclude <reason>', got '${entry}'")
    endif()
    set(source "${CMAKE_MATCH_1}")
    set(path "${CMAKE_MATCH_2}")
    set(skips "${CMAKE_MATCH_3}")
    if(NOT DEFINED specFeatures_${source})
        message(FATAL_ERROR "tests/spec/files.txt: no feature set for the suite source '${source}'")
    endif()
    isoline_add_spec_test(reference "" "${source}" "${path}" "${skips}")
    foreach(dispatch IN LISTS specDispatches)
        isoline_add_spec_test(interpreter "${dispatch}" "${source}" "${path}" "${skips}")
    endforeach()
    list(REMOVE_ITEM specCompiledSkipFiles "${source}/${path}")
    if(specHostRunsCompiledCode)
        set(compiledSkips "${skips}")
        if(DEFINED "specCompiledSkips_${source}/${path}")
            math(EXPR compiledSkips "${skips} + ${specCompiledSkips_${source}/${path}}")
        endif()
        foreach(mode IN LISTS specCompiledModes)
            isoline_add_spec_test(compiled "${mode}" "${source}" "${path}" "${compiledSkips}")
            foreach(layout IN LISTS specGuardLayouts)
                isoline_add_spec_test(compiled-guard "${layout}.${mode}" "${source}" "${path}" "${compiledSkips}")
            endforeach()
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
# spec.compiled-guard.<layout>.<mode>.derived.<source>.<path>; spec-derived-current fails when a derivation is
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
    add_test(NAME spec.${derivedName} COMMAND isoline_spec_runner ${derivedArguments})
    set_tests_properties(spec.${derivedName} PROPERTIES LABELS spec)
    if(specHostRunsCompiledCode)
        foreach(mode IN LISTS specCompiledModes)
            add_test(NAME spec.compiled.${mode}.${derivedName}
                     COMMAND isoline_spec_runner ${derivedArguments} --engine compiled --mode ${mode})
            set_tests_properties(spec.compiled.${mode}.${derivedName} PROPERTIES LABELS "spec;compiled")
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
            endforeach()
        endforeach()
    endif()
endforeach()
