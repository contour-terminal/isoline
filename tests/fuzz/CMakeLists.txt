# SPDX-License-Identifier: Apache-2.0

# The fuzz targets (docs/fuzzing.md): the module generator, the seeds, what each target does with one input, and
# the eight tools' command lines (FuzzTools.hpp), as a library the unit tests, the tools and the entry points share.

add_library(isoline_fuzz STATIC FuzzTargets.cpp FuzzTools.cpp ModuleGenerator.cpp Seeds.cpp ThreadsGenerator.cpp
            ThreadsLanes.cpp)
target_include_directories(isoline_fuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_fuzz PUBLIC isoline_differential isoline::text core::cli)
isoline_apply_target_policy(isoline_fuzz)

# The tools, one row each: its name and source.
#   isoline-fuzz-module <input> <directory>: the module a differential input generates, as <seed>.wasm, the
#     form of a differential regression.
#   isoline-fuzz-seeds <load|text> <directory> <max-len>: a target's generated seeds, for a campaign or CI.
set(isolineFuzzTools "isoline-fuzz-module|WriteModule.cpp" "isoline-fuzz-seeds|WriteSeeds.cpp")
foreach(row IN LISTS isolineFuzzTools)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 tool)
    list(GET fields 1 source)
    add_executable(${tool} ${source})
    target_link_libraries(${tool} PRIVATE isoline_fuzz)
    isoline_apply_target_policy(${tool} TEST)
endforeach()
# The module writer reads its input whole through core::platform's file system.
target_link_libraries(isoline-fuzz-module PRIVATE core::platform)

add_executable(isoline_fuzz_test FuzzTargets_test.cpp FuzzTools_test.cpp ModuleGenerator_test.cpp OracleReplay_test.cpp)
target_link_libraries(isoline_fuzz_test PRIVATE isoline_fuzz core::platform Catch2::Catch2WithMain)
# FuzzRegressions reads the committed inputs from the source tree.
target_compile_definitions(isoline_fuzz_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_fuzz_test TEST)
math(EXPR isolineFuzzTestTimeout "900 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
# The cases that each take minutes under ASan, run apart so that no test nears its timeout (one row each:
# the case, its timeout in seconds, and how many ctest entries <case>.<part> its seeds are split into, which
# the case reads as ISOLINE_FUZZ_SEED_PART of ISOLINE_FUZZ_SEED_PARTS); isoline_fuzz_test runs the rest.
# canonicalizedModulesAgreeExactlyInLane2 compiles each of its 1'000 modules: 930 s on arm64 under ASan
# whole, so four parts. canonicalizesBeforeEverySink generates and validates its 10'000 modules: 471 s on arm64
# under ASan whole (2026-12-04), and once past its 600-second timeout, so five parts.
# unambiguousRelaxedOperandsHaveOneResult runs the reference twice on each of its 5'000 SIMD modules: 384 s on
# x86-64 under ASan whole, on a loaded machine (2026-12-09), so four parts; canonicalizeCoversVectorLanes
# generates and validates them, 112 s, so two.
set(isolineFuzzTestApartCases
    "ModuleGenerator.canonicalizedModulesKeepTheMemoryOperandRows|900|1"
    "ModuleGenerator.canonicalizeLeavesNoNaNPayloads|900|1"
    "ModuleGenerator.canonicalizedModulesAgreeExactlyInLane2|900|4"
    "ModuleGenerator.canonicalizesBeforeEverySink|600|5"
    "ModuleGenerator.canonicalizeCoversVectorLanes|600|2"
    "ModuleGenerator.unambiguousRelaxedOperandsHaveOneResult|900|4")
set(isolineFuzzTestApart)
foreach(row IN LISTS isolineFuzzTestApartCases)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 case)
    list(GET fields 1 seconds)
    list(GET fields 2 parts)
    math(EXPR timeout "${seconds} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    string(APPEND isolineFuzzTestApart " ~\"${case}\"")
    set(command isoline_fuzz_test "~[.] ~[memory] ~[differential] ~[guardpages] ${case}")
    if(parts EQUAL 1)
        add_test(NAME isoline_fuzz_test.${case} COMMAND ${command})
        set_tests_properties(isoline_fuzz_test.${case} PROPERTIES LABELS unit TIMEOUT ${timeout})
    else()
        math(EXPR lastPart "${parts} - 1")
        foreach(part RANGE ${lastPart})
            add_test(NAME isoline_fuzz_test.${case}.${part} COMMAND ${command})
            set_tests_properties(isoline_fuzz_test.${case}.${part} PROPERTIES LABELS unit TIMEOUT ${timeout}
                                 ENVIRONMENT "ISOLINE_FUZZ_SEED_PART=${part};ISOLINE_FUZZ_SEED_PARTS=${parts}")
        endforeach()
    endif()
endforeach()
add_test(NAME isoline_fuzz_test COMMAND isoline_fuzz_test "~[.] ~[memory] ~[differential] ~[guardpages]${isolineFuzzTestApart}")
set_tests_properties(isoline_fuzz_test PROPERTIES LABELS unit TIMEOUT ${isolineFuzzTestTimeout})
# The [guardpages] cases run the compiled engine on guard pages and fault on purpose: apart, with the
# guardpages label (which a ThreadSanitizer run excludes), and under AddressSanitizer with Isoline's handler
# allowed over its own (ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT). Where the host runs no compiled code every
# case skips (exit status 4).
# Differential.guardOutOfBoundsAgrees runs its 1'000 seeds in ISOLINE_GUARD_SEED_SHARDS shards side by side
# (under ASan, about 90 s each with all four running at once), each a test of its own; the other cases run in
# one more.
set(ISOLINE_GUARD_SEED_SHARDS 4 CACHE STRING
    "How many ctest entries Differential.guardOutOfBoundsAgrees's seeds are split into")
set(isolineGuardOutOfBounds "\"Differential.guardOutOfBoundsAgrees\"")
add_test(NAME isoline_fuzz_test_guardpages
         COMMAND isoline_fuzz_test "~[.] ~[memory] ~[differential] [guardpages] ~${isolineGuardOutOfBounds}")
set(isolineGuardFuzzTests isoline_fuzz_test_guardpages)
math(EXPR isolineLastGuardSeedShard "${ISOLINE_GUARD_SEED_SHARDS} - 1")
foreach(shard RANGE ${isolineLastGuardSeedShard})
    set(name isoline_fuzz_test_guardpages.out-of-bounds.${shard})
    add_test(NAME ${name} COMMAND isoline_fuzz_test "${isolineGuardOutOfBounds}")
    set_tests_properties(${name} PROPERTIES
                         ENVIRONMENT "ISOLINE_GUARD_SEED_SHARD=${shard};ISOLINE_GUARD_SEED_SHARDS=${ISOLINE_GUARD_SEED_SHARDS}")
    list(APPEND isolineGuardFuzzTests ${name})
endforeach()
set_tests_properties(${isolineGuardFuzzTests} PROPERTIES
                     LABELS "unit;guardpages" TIMEOUT ${isolineFuzzTestTimeout} SKIP_RETURN_CODE 4)
if(ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT)
    set_tests_properties(${isolineGuardFuzzTests} PROPERTIES
                         ENVIRONMENT_MODIFICATION "${ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT}")
endif()
# The hostile seeds lower within the compile budget, under the build's memory cap.
isoline_add_capped_test(NAME isoline_fuzz_test_memory TARGET isoline_fuzz_test LABELS unit ARGS "[memory]"
                        TIMEOUT ${isolineFuzzTestTimeout})
# The generator's import-free modules against Wasmtime, where ISOLINE_WASMTIME names it; skipped without it.
# Label oracle-nightly, which only the nightly differential run selects.
add_test(NAME isoline_fuzz_oracle COMMAND isoline_fuzz_test "GeneratedOracle.agreesWithWasmtime")
set_tests_properties(isoline_fuzz_oracle PROPERTIES LABELS oracle-nightly SKIP_RETURN_CODE 4 TIMEOUT 3600)

# The fuzz targets, one row each: its name, its source, its committed inputs (regressions/<inputs>), and
# whether it runs guard pages (guard or plain). Each source defines the target's FuzzerEntry (FuzzerEntry.hpp),
# and a main is linked with it. Under ISOLINE_FUZZING (the clang-fuzz presets) -fsanitize=fuzzer links
# libFuzzer's main into them, which calls LibFuzzerMain.cpp's entry points, and every other Isoline target is
# only instrumented for it (cmake/IsolinePedantic.cmake). In every other build they link FuzzReplayMain.cpp
# instead, which runs the inputs it is given: so clang-tidy checks the entry points, and the unit run replays
# the committed inputs through them.
#
# isoline_differential_guard_fuzzer is the differential target with the compiled engine on guard pages
# beside the others (ISOLINE_FUZZ_GUARD_PAGES; DifferentialFuzzer.cpp). It is built only without a sanitizer
# (spec §7, P7 Decision "Sanitizers coexist by mode"): in the plain clang-fuzz preset, run with
# -handle_segv=0 -handle_bus=0 so that libFuzzer leaves the faults to Isoline's handler, and in clang-release
# and clang-debug, whose unit run replays the committed inputs through it (label guardpages).
set(isolineFuzzTargets
    "isoline_differential_fuzzer|DifferentialFuzzer.cpp|differential|plain"
    "isoline_differential_guard_fuzzer|DifferentialFuzzer.cpp|differential|guard"
    "isoline_load_fuzzer|LoadFuzzer.cpp|load|plain"
    "isoline_compile_fuzzer|CompileFuzzer.cpp|compile|plain"
    "isoline_text_fuzzer|TextFuzzer.cpp|text|plain"
    "isoline_disassembler_fuzzer|DisassemblerFuzzer.cpp|disassembler|plain"
    "isoline_threads_fuzzer|ThreadsFuzzer.cpp|threads|plain")
set(isolineFuzzToolTargets isoline-fuzz-module isoline-fuzz-seeds)
foreach(row IN LISTS isolineFuzzTargets)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 target)
    list(GET fields 1 source)
    list(GET fields 2 inputs)
    list(GET fields 3 bounds)
    if(bounds STREQUAL "guard" AND NOT ISOLINE_SANITIZE STREQUAL "")
        continue()
    endif()
    set(labels unit)
    if(bounds STREQUAL "guard")
        list(APPEND labels guardpages)
    endif()
    if(ISOLINE_FUZZING)
        add_executable(${target} ${source} LibFuzzerMain.cpp)
        target_compile_options(${target} PRIVATE -fsanitize=fuzzer)
        target_link_options(${target} PRIVATE -fsanitize=fuzzer)
    else()
        add_executable(${target} ${source} FuzzReplayMain.cpp)
        target_link_libraries(${target} PRIVATE core::platform)
        add_test(NAME ${target}.replay COMMAND ${target} "${CMAKE_CURRENT_SOURCE_DIR}/regressions/${inputs}")
        # A target that cannot run on this host exits FuzzerEntry.hpp's ExitSkipped at initialization.
        set_tests_properties(${target}.replay PROPERTIES LABELS "${labels}" TIMEOUT ${isolineFuzzTestTimeout}
                                                         SKIP_RETURN_CODE 4)
    endif()
    if(bounds STREQUAL "guard")
        target_compile_definitions(${target} PRIVATE ISOLINE_FUZZ_GUARD_PAGES=1)
    endif()
    target_link_libraries(${target} PRIVATE isoline_fuzz)
    isoline_apply_target_policy(${target} TEST)
    list(APPEND isolineFuzzToolTargets ${target})
endforeach()

# The threads lanes (P21 D10): the generator's shapes and every lane on every engine. Every case drives
# several threads, so the TSan gate (ctest -L threading) runs them all. The stand-in speaks the Wasmtime
# runner's protocol; the real runner, where a Release build has it, is named by ISOLINE_WASMTIME_THREADS_RUNNER.
add_executable(isoline_threads_lanes_test ThreadsGenerator_test.cpp ThreadsLanes_test.cpp)
target_link_libraries(isoline_threads_lanes_test PRIVATE isoline_fuzz Catch2::Catch2WithMain)
add_dependencies(isoline_threads_lanes_test isoline_threads_runner_standin)
isoline_apply_target_policy(isoline_threads_lanes_test TEST)
# The cases that take minutes under a sanitizer once the compiled participants joined (one per CPU feature set,
# two on arm64), run apart as isoline_fuzz_test's are (one row each: the case, the entry's name, and how many
# entries <name>.<part> its inputs are split into, which requireLaneAgrees() reads as ISOLINE_FUZZ_SEED_PART of
# ISOLINE_FUZZ_SEED_PARTS); isoline_threads_lanes_test runs the rest. T1's 1'000 inputs took 253 s whole under
# x86-64 ASan (2026-12-08), so four parts; raceFreeModeIsScheduleIndependent 86 s.
set(isolineThreadsLanesApartCases
    "Differential.threadsT1EveryEngineMatchesReference|t1|4"
    "ModuleGenerator.raceFreeModeIsScheduleIndependent|raceFreeModeIsScheduleIndependent|1")
set(isolineThreadsLanesEnvironment
    "ISOLINE_THREADS_RUNNER_STANDIN=$<TARGET_FILE:isoline_threads_runner_standin>;${ISOLINE_EMULATED_CHILD_ENVIRONMENT}")
set(isolineThreadsLanesApart)
foreach(row IN LISTS isolineThreadsLanesApartCases)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 case)
    list(GET fields 1 name)
    list(GET fields 2 parts)
    string(APPEND isolineThreadsLanesApart " ~\"${case}\"")
    if(parts EQUAL 1)
        add_test(NAME isoline_threads_lanes_test.${name} COMMAND isoline_threads_lanes_test "${case}")
        set_tests_properties(isoline_threads_lanes_test.${name} PROPERTIES
                             LABELS "unit;threading" TIMEOUT ${isolineFuzzTestTimeout}
                             ENVIRONMENT "${isolineThreadsLanesEnvironment}")
    else()
        math(EXPR lastPart "${parts} - 1")
        foreach(part RANGE ${lastPart})
            add_test(NAME isoline_threads_lanes_test.${name}.${part} COMMAND isoline_threads_lanes_test "${case}")
            set_tests_properties(isoline_threads_lanes_test.${name}.${part} PROPERTIES
                                 LABELS "unit;threading" TIMEOUT ${isolineFuzzTestTimeout}
                                 ENVIRONMENT "${isolineThreadsLanesEnvironment};ISOLINE_FUZZ_SEED_PART=${part};ISOLINE_FUZZ_SEED_PARTS=${parts}")
        endforeach()
    endif()
endforeach()
string(STRIP "${isolineThreadsLanesApart}" isolineThreadsLanesApart)
add_test(NAME isoline_threads_lanes_test COMMAND isoline_threads_lanes_test "${isolineThreadsLanesApart}")
set_tests_properties(isoline_threads_lanes_test PROPERTIES
                     LABELS "unit;threading" TIMEOUT ${isolineFuzzTestTimeout}
                     ENVIRONMENT "${isolineThreadsLanesEnvironment}")
# Lane T2 against Wasmtime (Differential.threadsT2RaceFreeMatchesWasmtime), where the build has the runner
# (cmake/IsolineWasmtimeThreadsRunner.cmake); the case skips, naming why, everywhere else.
if(TARGET wasmtime-threads-runner)
    add_dependencies(isoline_threads_lanes_test wasmtime-threads-runner)
    set_property(TEST isoline_threads_lanes_test APPEND PROPERTY ENVIRONMENT
                 "ISOLINE_WASMTIME_THREADS_RUNNER=$<TARGET_FILE:wasmtime-threads-runner>")
endif()
# A smoke run of each threads lane under libFuzzer, as CI's fuzz smoke job runs it: label fuzz-smoke, which
# no test preset selects; `ctest --test-dir out/clang-fuzz-asan -L fuzz-smoke` runs them. ISOLINE_FUZZ_SMOKE_SECONDS
# is each run's length.
if(ISOLINE_FUZZING)
    set(ISOLINE_FUZZ_SMOKE_SECONDS 60 CACHE STRING "How long each fuzz-smoke CTest fuzzes, in seconds")
    math(EXPR isolineFuzzSmokeTimeout "${ISOLINE_FUZZ_SMOKE_SECONDS} + 300")
    foreach(lane IN ITEMS t1 t2 t2s)
        set(corpus "${CMAKE_CURRENT_BINARY_DIR}/smoke/threads-${lane}")
        add_test(NAME isoline_threads_fuzzer.smoke.${lane}
                 COMMAND "${CMAKE_COMMAND}" -E env ISOLINE_FUZZ_LANE=${lane}
                         "$<TARGET_FILE:isoline_threads_fuzzer>" -max_total_time=${ISOLINE_FUZZ_SMOKE_SECONDS}
                         -max_len=4096 -timeout=30 -rss_limit_mb=2048 -print_final_stats=1 "-artifact_prefix=${corpus}-"
                         "${corpus}" "${CMAKE_CURRENT_SOURCE_DIR}/regressions/threads")
        set_tests_properties(isoline_threads_fuzzer.smoke.${lane} PROPERTIES
                             LABELS fuzz-smoke TIMEOUT ${isolineFuzzSmokeTimeout})
        file(MAKE_DIRECTORY "${corpus}")
    endforeach()
endif()

# The eight tools as a person runs them (FuzzToolProcess_test.cpp): -h, an unknown option, and SIGINT and SIGTERM,
# which testing/StopProbe<platform>.cpp sends. One row per platform.
if(WIN32)
    set(isolineStopProbeSource testing/StopProbeWindows.cpp)
else()
    set(isolineStopProbeSource testing/StopProbePosix.cpp)
endif()
if(ISOLINE_FUZZING)
    set(isolineFuzzLibFuzzer 1)
    # A target for the test alone, which raises a stop signal from inside an input (testing/StopProbeFuzzer.cpp).
    add_executable(isoline_fuzz_stop_probe testing/StopProbeFuzzer.cpp LibFuzzerMain.cpp)
    target_compile_options(isoline_fuzz_stop_probe PRIVATE -fsanitize=fuzzer)
    target_link_options(isoline_fuzz_stop_probe PRIVATE -fsanitize=fuzzer)
    target_link_libraries(isoline_fuzz_stop_probe PRIVATE isoline_fuzz)
    isoline_apply_target_policy(isoline_fuzz_stop_probe TEST)
    list(APPEND isolineFuzzToolTargets isoline_fuzz_stop_probe)
else()
    set(isolineFuzzLibFuzzer 0)
endif()
add_executable(isoline_fuzz_tools_test FuzzToolProcess_test.cpp ${isolineStopProbeSource})
target_link_libraries(isoline_fuzz_tools_test PRIVATE isoline_fuzz core::platform Catch2::Catch2WithMain)
target_compile_definitions(isoline_fuzz_tools_test PRIVATE
    ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    ISOLINE_FUZZ_TOOL_DIRECTORY="$<TARGET_FILE_DIR:isoline-fuzz-seeds>"
    ISOLINE_EXECUTABLE_SUFFIX="${CMAKE_EXECUTABLE_SUFFIX}"
    ISOLINE_FUZZ_LIBFUZZER=${isolineFuzzLibFuzzer})
add_dependencies(isoline_fuzz_tools_test ${isolineFuzzToolTargets})
isoline_apply_target_policy(isoline_fuzz_tools_test TEST)
add_test(NAME isoline_fuzz_tools_test COMMAND isoline_fuzz_tools_test)
# The tools it starts are a cross toolchain's, so its ISOLINE_EMULATED_CHILD_ENVIRONMENT goes with them.
set_tests_properties(isoline_fuzz_tools_test PROPERTIES
                     LABELS unit TIMEOUT ${isolineFuzzTestTimeout}
                     ENVIRONMENT "${ISOLINE_EMULATED_CHILD_ENVIRONMENT}")

# The component model's fuzz targets, with mains of their own (ComponentFuzzers.cmake).
include(ComponentFuzzers.cmake)

# The object loader's fuzz target, which shares the component targets' mains (ObjectFuzzers.cmake).
include(ObjectFuzzers.cmake)
