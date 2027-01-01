# SPDX-License-Identifier: Apache-2.0

# The differential harness: every engine of the build runs the same module and every observable is
# compared exactly (DifferentialRunner.hpp), and Wasmtime is the oracle of results and traps
# (WasmtimeOracle.hpp). Runtime level: it links the engines, not the api.

# The platform's half of ProcessRunner, and of the child that ends abnormally for its test: one row per
# platform.
# The platform's half of runtime/testing/SmallStackThread.hpp too, which runs the compiled participant on the
# stack its grant needs.
if(WIN32)
    set(isolineProcessRunnerSource ProcessRunnerWindows.cpp)
    set(isolineChildAbortSource testing/ChildAbortWindows.cpp)
    set(isolineSmallStackThreadSource "${PROJECT_SOURCE_DIR}/src/isoline/runtime/testing/SmallStackThreadWindows.cpp")
else()
    set(isolineProcessRunnerSource ProcessRunnerPosix.cpp)
    set(isolineChildAbortSource testing/ChildAbortPosix.cpp)
    set(isolineSmallStackThreadSource "${PROJECT_SOURCE_DIR}/src/isoline/runtime/testing/SmallStackThreadPosix.cpp")
endif()

# The platform's half of ThreadsCpuClock, which reads another thread's CPU time: by a thread handle on Windows,
# by the thread's Mach port on macOS (which has no pthread_getcpuclockid()), by its CPU-time clock id on every
# other POSIX system. One row per platform.
if(WIN32)
    set(isolineThreadsCpuClockSource ThreadsCpuClockWindows.cpp)
elseif(ISOLINE_TARGET_APPLE)
    set(isolineThreadsCpuClockSource ThreadsCpuClockMacOS.cpp)
else()
    set(isolineThreadsCpuClockSource ThreadsCpuClockPosix.cpp)
endif()

add_library(isoline_differential STATIC
            Arguments.cpp Comparison.cpp Corpus.cpp Crossings.cpp DifferentialRunner.cpp ObservedReference.cpp
            ProcessRunner.cpp
            Reach.cpp
            ${isolineProcessRunnerSource} RecordingHost.cpp ThreadsCpuClock.cpp ${isolineThreadsCpuClockSource}
            ThreadsObservation.cpp ThreadsRunner.cpp TypedInvocation.cpp WasmtimeOracle.cpp
            WasmtimeThreadsRunner.cpp WorkBudget.cpp
            ${isolineSmallStackThreadSource}
            # The stress lane's collector (underStressCollector()), as the spec runner's stress runs build it.
            "${PROJECT_SOURCE_DIR}/src/isoline/garbagecollection/testing/StressCollector.cpp")
target_include_directories(isoline_differential PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# The build WorkBudget.hpp's BuildCosts row is looked up by: a sanitizer without a row does not compile.
target_compile_definitions(isoline_differential PRIVATE ISOLINE_DIFFERENTIAL_SANITIZER="${ISOLINE_SANITIZE}")
# SmallStackThread.hpp's SmallStackBytes: the host-stack row src/isoline/CMakeLists.txt chose.
get_property(isolineSmallStackBytes GLOBAL PROPERTY ISOLINE_SMALL_STACK_BYTES)
target_compile_definitions(isoline_differential PUBLIC ISOLINE_SMALL_STACK_BYTES=${isolineSmallStackBytes})
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(isoline_differential PUBLIC Threads::Threads)
endif()
# The text format compiles the .wat modules a replay or a test is given; the threads lanes run their agents
# under the interleaving scheduler (tests/threads).
target_link_libraries(isoline_differential PUBLIC isoline::core isoline::text isoline_state_trace isoline_threads_testing)
target_link_libraries(isoline_differential PRIVATE core::platform)
isoline_apply_target_policy(isoline_differential)

# isoline-differential-replay <module> <seed>: prints what every engine observed of one module, the
# lowered listing, and the first divergence (exit status 1), for minimizing and reproducing.
add_executable(isoline-differential-replay Replay.cpp)
target_link_libraries(isoline-differential-replay PRIVATE isoline_differential)
isoline_apply_target_policy(isoline-differential-replay TEST)

# A child for ProcessRunner's test: it prints its arguments and exits with the status its first names, or
# aborts, or sleeps past the test's deadline.
add_executable(isoline_differential_child testing/Child.cpp ${isolineChildAbortSource})
target_include_directories(isoline_differential_child PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/testing")
isoline_apply_target_policy(isoline_differential_child TEST)

# isoline_threads_runner_standin <module> <agents> <seed>: wasmtime-threads-runner's protocol
# (WasmtimeThreadsRunner.hpp) spoken by the reference engine, for the client's test in every build.
add_executable(isoline_threads_runner_standin testing/ThreadsRunnerStandIn.cpp)
target_link_libraries(isoline_threads_runner_standin PRIVATE isoline_differential core::platform)
isoline_apply_target_policy(isoline_threads_runner_standin TEST)

add_executable(isoline_differential_test
               CorpusReplay_test.cpp CrossInstance.cpp CrossInstance_test.cpp DifferentialRunner_test.cpp
               LinkedModules_test.cpp ProcessRunner_test.cpp WasmtimeOracle_test.cpp
               ThreadsCpuClock_test.cpp ThreadsSettle_test.cpp WorkBudget_test.cpp)
target_link_libraries(isoline_differential_test PRIVATE isoline_differential core::platform Catch2::Catch2WithMain)
# The tests read their modules from the source tree: tests/spec's binaries, the edge modules, the
# regressions, and the corpus under out/.
target_compile_definitions(isoline_differential_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_differential_test TEST)

# The unit run: every case but the corpus replay and the [memory] cases. The spec binaries run on every
# engine, both lanes and both observation modes, which takes a while under a sanitizer or an emulator; a
# preset whose sanitizer is too slow for all of them (clang-tsan) compares the sample
# ISOLINE_DIFFERENTIAL_SPEC_SAMPLE names, and every other preset compares them all.
set(ISOLINE_DIFFERENTIAL_SPEC_SAMPLE 1 CACHE STRING
    "The unit run compares the spec binaries whose index is divisible by this: 1 (all), 8 under ThreadSanitizer")
if(NOT ISOLINE_DIFFERENTIAL_SPEC_SAMPLE MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "ISOLINE_DIFFERENTIAL_SPEC_SAMPLE must be a positive whole number, not '${ISOLINE_DIFFERENTIAL_SPEC_SAMPLE}'.")
endif()
math(EXPR isolineDifferentialTimeout "900 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
# ProcessRunner's case starts the child itself, so a cross toolchain's ISOLINE_EMULATED_CHILD_ENVIRONMENT
# (the qemu sysroot) goes with it.
set(isolineDifferentialEnvironment "ISOLINE_DIFFERENTIAL_CHILD=$<TARGET_FILE:isoline_differential_child>")
list(APPEND isolineDifferentialEnvironment "ISOLINE_DIFFERENTIAL_SPEC_SAMPLE=${ISOLINE_DIFFERENTIAL_SPEC_SAMPLE}")
list(APPEND isolineDifferentialEnvironment ${ISOLINE_EMULATED_CHILD_ENVIRONMENT})
# The unit run in shards, which ctest runs side by side, each well within its timeout: one row per shard, its
# name, how many parts it is split into, whether it runs guard pages (guard or plain), and its Catch2 test spec
# (a quoted name holds no space). The spec suite on the interpreters, on the compiled engine, on the compiled
# engine on guard pages, on all three at once on arm64, and in lane 2 under shifted seeds are a shard each,
# split into parts: ctest entries <shard>.<part>, each comparing its share of the runs, a binary in one lane,
# or for the shifted seeds a (binary, shift) run, since call.0's and call_indirect.0's two lanes, or four
# shifts, take over 400 s under AddressSanitizer. DifferentialRunner_test.cpp takes its part through partOf(),
# the one split, which balances the parts by each binary's measured cost (SpecCosts):
# Differential.specPartsTakeEveryBinaryOnce checks that it takes each binary once for any count of parts, and
# Differential.specPartsBalanceTheirCost that 4, 6 and 8 parts cost alike. Each part stays within about 40 %
# of its timeout under ASan on arm64, the slowest. The last row takes every other case, so that a new case
# lands in a shard, and isoline_differential_test.shards checks that the shards list the unit run's cases,
# each once.
#
# The [guardpages] cases run the compiled engine on guard pages (spec §7) and fault on purpose: the guard
# shards carry the guardpages label, which a ThreadSanitizer run excludes (CMakePresets.json), and under
# AddressSanitizer append ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT, which lets Isoline's handler install over
# ASan's. They run uncapped: a spec module of 16 memories reserves 16 × (4 GiB + 32 MiB) of address space under
# Wasmtime parity, past the native memory cap (cmake/IsolineCappedTest.cmake).
set(isolineDifferentialUnit "~[.] ~[memory] ~[differential]")
set(isolineDifferentialShards
    "spec-interpreters|6|plain|\"Differential.agreesOnTheSpecSelftests\""
    "spec-compiled|4|plain|\"Differential.compiledAgreesOnTheSpecSelftests\""
    "spec-guard|8|guard|\"Differential.guardAgreesOnTheSpecSelftests\""
    "spec-arm64|8|plain|\"Differential.compiledAgreesOnTheSpecSelftestsOnArm64\""
    "spec-seeds|12|plain|\"Differential.specLane2HoldsWhateverTheSeed\""
    "guard|1|guard|${isolineDifferentialUnit} [guardpages] ~\"Differential.guardAgreesOnTheSpecSelftests\""
    "rest|1|plain|${isolineDifferentialUnit} ~[guardpages] ~\"Differential.agreesOnTheSpecSelftests\" ~\"Differential.compiledAgreesOnTheSpecSelftests\" ~\"Differential.compiledAgreesOnTheSpecSelftestsOnArm64\" ~\"Differential.specLane2HoldsWhateverTheSeed\"")
# One ctest entry of the unit run: @name runs the cases of @spec, with @environment, on guard pages when
# @bounds is guard.
function(isolineAddDifferentialUnitEntry name spec environment bounds)
    add_test(NAME isoline_differential_test.${name} COMMAND isoline_differential_test "${spec}")
    set(labels unit)
    if(bounds STREQUAL "guard")
        list(APPEND labels guardpages)
        if(ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT)
            set_tests_properties(isoline_differential_test.${name} PROPERTIES
                                 ENVIRONMENT_MODIFICATION "${ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT}")
        endif()
    endif()
    # An entry whose every case skips (the compiled one on a host without compiled code) exits 4: skipped.
    set_tests_properties(isoline_differential_test.${name} PROPERTIES
                         LABELS "${labels}" TIMEOUT ${isolineDifferentialTimeout} SKIP_RETURN_CODE 4
                         ENVIRONMENT "${environment}")
endfunction()
set(isolineDifferentialShardSpecs)
foreach(row IN LISTS isolineDifferentialShards)
    string(REPLACE "|" ";" fields "${row}")
    list(POP_FRONT fields shard parts bounds)
    # The spec is what follows the third bar.
    string(LENGTH "${shard}|${parts}|${bounds}|" specStart)
    string(SUBSTRING "${row}" ${specStart} -1 spec)
    list(APPEND isolineDifferentialShardSpecs "${spec}")
    if(parts EQUAL 1)
        isolineAddDifferentialUnitEntry(${shard} "${spec}" "${isolineDifferentialEnvironment}" ${bounds})
    else()
        math(EXPR lastPart "${parts} - 1")
        foreach(part RANGE ${lastPart})
            isolineAddDifferentialUnitEntry(${shard}.${part} "${spec}"
                "${isolineDifferentialEnvironment};ISOLINE_DIFFERENTIAL_SPEC_PART=${part};ISOLINE_DIFFERENTIAL_SPEC_PARTS=${parts}"
                ${bounds})
        endforeach()
    endif()
endforeach()
add_test(NAME isoline_differential_test.shards
         COMMAND "${CMAKE_COMMAND}" "-DBINARY=$<TARGET_FILE:isoline_differential_test>"
                 "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}" "-DFULL=${isolineDifferentialUnit}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckShards.cmake" -- ${isolineDifferentialShardSpecs})
set_tests_properties(isoline_differential_test.shards PROPERTIES LABELS unit)
# The 64 MiB fill, under the build's memory cap.
isoline_add_capped_test(NAME isoline_differential_test_memory TARGET isoline_differential_test LABELS unit
                        ARGS "[memory]")

# The generated corpus (scripts/make-differential-corpus.py, never committed) on every engine, and Wasmtime
# as the oracle where scripts/fetch-tools.py has fetched it. Label differential, which the test presets
# leave out: CI's differential job runs it, as `ctest -L differential -j<cores>` does locally. One test per
# shard, a contiguous run of seeds each, so that ctest runs them side by side. Lane 1 replays every module;
# lane 2 and the oracle replay the seeds divisible by ISOLINE_DIFFERENTIAL_SAMPLE: 8 on a pull request, 1
# (everything) in the nightly run. Each skips (exit status 4) while out/corpus/differential does not exist.
set(ISOLINE_DIFFERENTIAL_SHARDS 24 CACHE STRING
    "How many ctest entries the differential corpus is split into: each shard ends within half its timeout under ASan")
set(ISOLINE_DIFFERENTIAL_SAMPLE 8 CACHE STRING
    "Lane 2 and the Wasmtime oracle replay the corpus seeds divisible by this: 8 on pull requests, 1 nightly")
math(EXPR isolineCorpusTimeout "3600 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
math(EXPR isolineLastShard "${ISOLINE_DIFFERENTIAL_SHARDS} - 1")
# Each shard records what Wasmtime agreed on in isolineCorpusAgrees, and isoline_differential_corpus.total,
# which requires every shard (a fixture), checks their sum against the pins (CorpusReplay_test.cpp's
# PinnedAgrees): a drop spread over every shard, which no shard's own tolerance sees, fails there.
set(isolineCorpusAgrees "${CMAKE_CURRENT_BINARY_DIR}/corpus-agrees")
set(isolineCorpusEnvironment
    "ISOLINE_DIFFERENTIAL_SHARDS=${ISOLINE_DIFFERENTIAL_SHARDS};ISOLINE_DIFFERENTIAL_SAMPLE=${ISOLINE_DIFFERENTIAL_SAMPLE};ISOLINE_DIFFERENTIAL_AGREES=${isolineCorpusAgrees}")
foreach(shard RANGE ${isolineLastShard})
    set(name isoline_differential_corpus.${shard})
    add_test(NAME ${name} COMMAND isoline_differential_test "CorpusReplay.everyCorpusModuleAgrees")
    set_tests_properties(${name} PROPERTIES
                         LABELS differential TIMEOUT ${isolineCorpusTimeout} SKIP_RETURN_CODE 4
                         FIXTURES_SETUP isolineCorpusShards
                         ENVIRONMENT "ISOLINE_DIFFERENTIAL_SHARD=${shard};${isolineCorpusEnvironment}")
endforeach()
add_test(NAME isoline_differential_corpus.total COMMAND isoline_differential_test "CorpusReplay.everyShardTogetherAgrees")
set_tests_properties(isoline_differential_corpus.total PROPERTIES
                     LABELS differential SKIP_RETURN_CODE 4 FIXTURES_REQUIRED isolineCorpusShards
                     ENVIRONMENT "${isolineCorpusEnvironment}")
# The cross-instance property test at its differential row (CrossInstance_test.cpp's SeedCountTable): many
# random pairs of instances, in CI's differential job and nightly; the unit run compares its few.
add_test(NAME isoline_differential_cross_instance COMMAND isoline_differential_test
         "Differential.crossInstanceTailCallsAgree")
set_tests_properties(isoline_differential_cross_instance PROPERTIES
                     LABELS differential TIMEOUT ${isolineCorpusTimeout}
                     ENVIRONMENT "ISOLINE_CROSS_INSTANCE_SEEDS=differential")
# Wasmtime on the edge modules, where ISOLINE_WASMTIME names it; skipped without it.
add_test(NAME isoline_differential_oracle_edges COMMAND isoline_differential_test
         "WasmtimeOracle.agreesWithTheReferenceOnTheEdges")
set_tests_properties(isoline_differential_oracle_edges PROPERTIES LABELS differential SKIP_RETURN_CODE 4)
