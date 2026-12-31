# SPDX-License-Identifier: Apache-2.0

# The fuzz targets, from the fuzz-target table (tests/fuzz/targets.txt, P15a D1): each distinct target of its rows
# is built once, however many run configurations share it, and in a build without libFuzzer its committed inputs
# replay as a unit test. What a target does beyond that (the object target's mutator, the smoke runs) is its own
# file's (ObjectFuzzers.cmake, ComponentFuzzers.cmake). tests/fuzz/targets_test.py (label lint) checks the table.
#
# Under ISOLINE_FUZZING (the clang-fuzz presets) -fsanitize=fuzzer links libFuzzer's main into each target, which
# calls its main's entry points, and every other Isoline target is only instrumented for it
# (cmake/IsolinePedantic.cmake). In every other build a target links its replay main instead, which runs the inputs
# it is given: so clang-tidy checks the entry points, and the unit run replays the committed inputs through them
# (<target>.replay). A guard-page target (bounds guard-pages, DifferentialFuzzer.cpp built with
# ISOLINE_FUZZ_GUARD_PAGES) is built only without a sanitizer (spec §7, P7 Decision "Sanitizers coexist by mode"):
# in the plain clang-fuzz preset, run with -handle_segv=0 -handle_bus=0 so that libFuzzer leaves the faults to
# Isoline's handler, and in clang-release and clang-debug, whose unit run replays the committed inputs through it
# (label guardpages).

# The mains a target links, one row per value of its main column: the libFuzzer main, the replay main, and what
# its replay runs, the committed inputs alone (inputs) or its seeds too (inputs+seeds).
#   entry: FuzzerEntry.hpp's targets, whose replay main reads the tool's command line (FuzzTools.hpp).
#   component: ComponentFuzzTargets.hpp's, a name and a function, whose replay also runs the seeds, so that the
#   unit run drives them over real inputs.
set(isolineFuzzMains
    "entry|LibFuzzerMain.cpp|FuzzReplayMain.cpp|inputs"
    "component|ComponentLibFuzzerMain.cpp|ComponentFuzzReplayMain.cpp|inputs+seeds")

# The entry targets, which isoline_fuzz_tools_test runs (FuzzToolProcess_test.cpp).
set(isolineFuzzEntryTargets)

## @brief Links @p target with the fuzzing engine: libFuzzer (-fsanitize=fuzzer), or what OSS-Fuzz's
## LIB_FUZZING_ENGINE names (ISOLINE_FUZZING_ENGINE, cmake/IsolineOptions.cmake), whose flags are in CXXFLAGS.
function(isoline_link_fuzzing_engine target)
    if(ISOLINE_OSS_FUZZ)
        target_link_libraries(${target} PRIVATE ${ISOLINE_FUZZING_ENGINE})
    else()
        target_compile_options(${target} PRIVATE ${ISOLINE_FUZZING_ENGINE})
        target_link_options(${target} PRIVATE ${ISOLINE_FUZZING_ENGINE})
    endif()
endfunction()

## @brief Builds fuzz target <TARGET> from <SOURCE> with the mains of <MAIN> (isolineFuzzMains), linking <DEPENDS>
## (a |-list, or -), and in a build without libFuzzer registers <TARGET>.replay over regressions/<INPUTS> (and, as
## its main says, <SEEDS>, a |-list of directories under the source tree or build:<directory> under this one).
## <BOUNDS> guard-pages builds it with ISOLINE_FUZZ_GUARD_PAGES, and only without a sanitizer. A target of <KIND>
## canary crashes on its marker seed on purpose (CanaryCrashFuzzer.cpp): its replay passes when it reports the
## marker in hex and in Base64.
function(isoline_fuzz_target)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "TARGET;SOURCE;MAIN;DEPENDS;INPUTS;BOUNDS;KIND;SEEDS" "")
    if(arg_BOUNDS STREQUAL "guard-pages" AND NOT ISOLINE_SANITIZE STREQUAL "")
        return()
    endif()
    set(mainRow)
    foreach(row IN LISTS isolineFuzzMains)
        if(row MATCHES "^${arg_MAIN}\\|")
            string(REPLACE "|" ";" mainRow "${row}")
        endif()
    endforeach()
    if(NOT mainRow)
        message(FATAL_ERROR "targets.txt: ${arg_TARGET}'s main '${arg_MAIN}' is no row of isolineFuzzMains")
    endif()
    list(GET mainRow 1 libFuzzerMain)
    list(GET mainRow 2 replayMain)
    list(GET mainRow 3 replays)
    if(ISOLINE_FUZZING)
        add_executable(${arg_TARGET} ${arg_SOURCE} ${libFuzzerMain})
        isoline_link_fuzzing_engine(${arg_TARGET})
    else()
        add_executable(${arg_TARGET} ${arg_SOURCE} ${replayMain})
        target_link_libraries(${arg_TARGET} PRIVATE core::platform)
        set(replayInputs "${CMAKE_CURRENT_SOURCE_DIR}/regressions/${arg_INPUTS}")
        if(replays STREQUAL "inputs+seeds" AND NOT arg_SEEDS STREQUAL "-")
            string(REPLACE "|" ";" seeds "${arg_SEEDS}")
            foreach(seed IN LISTS seeds)
                if(seed MATCHES "^build:(.*)$")
                    list(APPEND replayInputs "${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_MATCH_1}")
                else()
                    list(APPEND replayInputs "${PROJECT_SOURCE_DIR}/${seed}")
                endif()
            endforeach()
        endif()
        set(labels unit)
        if(arg_BOUNDS STREQUAL "guard-pages")
            list(APPEND labels guardpages)
        endif()
        add_test(NAME ${arg_TARGET}.replay COMMAND ${arg_TARGET} ${replayInputs})
        # A target that cannot run on this host exits FuzzerEntry.hpp's ExitSkipped at initialization.
        set_tests_properties(${arg_TARGET}.replay PROPERTIES LABELS "${labels}" TIMEOUT ${isolineFuzzTestTimeout}
                                                             SKIP_RETURN_CODE 4)
        if(arg_KIND STREQUAL "canary")
            set_tests_properties(${arg_TARGET}.replay PROPERTIES PASS_REGULAR_EXPRESSION
                "hex 49534f4c494e452d43414e4152592d31 Base64 SVNPTElORS1DQU5BUlktMQ==")
        endif()
    endif()
    if(arg_BOUNDS STREQUAL "guard-pages")
        target_compile_definitions(${arg_TARGET} PRIVATE ISOLINE_FUZZ_GUARD_PAGES=1)
    endif()
    if(NOT arg_DEPENDS STREQUAL "-")
        string(REPLACE "|" ";" depends "${arg_DEPENDS}")
        target_link_libraries(${arg_TARGET} PRIVATE ${depends})
    endif()
    isoline_apply_target_policy(${arg_TARGET} TEST)
    if(arg_MAIN STREQUAL "entry")
        set(isolineFuzzEntryTargets ${isolineFuzzEntryTargets} ${arg_TARGET} PARENT_SCOPE)
    endif()
endfunction()

# The table: its first row names the columns, which are looked up by name. A line is split at its runs of spaces;
# `#` starts a comment.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/targets.txt")
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/targets.txt" isolineFuzzTableLines ENCODING UTF-8)
set(isolineFuzzColumns)
set(isolineFuzzBuilt)
foreach(line IN LISTS isolineFuzzTableLines)
    string(REGEX REPLACE "#.*$" "" line "${line}")
    string(STRIP "${line}" line)
    if(line STREQUAL "")
        continue()
    endif()
    string(REGEX REPLACE "[ \t]+" ";" fields "${line}")
    if(NOT isolineFuzzColumns)
        set(isolineFuzzColumns ${fields})
        continue()
    endif()
    set(arguments)
    foreach(column IN ITEMS target source main depends inputs bounds kind seeds)
        list(FIND isolineFuzzColumns ${column} index)
        if(index EQUAL -1)
            message(FATAL_ERROR "targets.txt: no column '${column}' (scripts/fuzz-tables.py check says what is wrong)")
        endif()
        list(GET fields ${index} value)
        string(TOUPPER "${column}" keyword)
        list(APPEND arguments ${keyword} "${value}")
    endforeach()
    list(FIND isolineFuzzColumns target index)
    list(GET fields ${index} target)
    if(target IN_LIST isolineFuzzBuilt)
        continue()
    endif()
    list(APPEND isolineFuzzBuilt ${target})
    isoline_fuzz_target(${arguments})
endforeach()
