# SPDX-License-Identifier: Apache-2.0

# The deterministic interleaving scheduler (D10): agents, each a store on a test-created thread, serialized
# through one baton and switched only at Wasm-level schedule points, with a virtual clock. The spec runner's
# seeded runs (tests/spec, D15) and the litmus rows run on it.
find_package(Threads REQUIRED)
add_library(isoline_threads_testing STATIC InterleavingScheduler.cpp)
target_include_directories(isoline_threads_testing PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_threads_testing PUBLIC isoline::core Threads::Threads)
isoline_apply_target_policy(isoline_threads_testing)

add_executable(isoline_threads_test CompiledThreads_test.cpp InterleavingScheduler_test.cpp Litmus_test.cpp
                                    LitmusHardware_test.cpp)
target_link_libraries(isoline_threads_test PRIVATE isoline_threads_testing isoline::text core::platform
                                                   Catch2::Catch2WithMain)
# The T3 litmus rows instantiate the in-guest iteration harness, a template the test fills per agent.
target_compile_definitions(isoline_threads_test
                           PRIVATE ISOLINE_LITMUS_HARNESS="${CMAKE_CURRENT_SOURCE_DIR}/LitmusHarness.wat")
isoline_apply_target_policy(isoline_threads_test TEST)
# Every case drives several threads, so the TSan gate (ctest -L threading) runs them all. The litmus rows run
# as a test of their own: IRIW's 25,200 interleavings take the longest (17 s under ASan), so it may run
# beside the rest, bounded by ten times that.
add_test(NAME isoline_threads_test COMMAND isoline_threads_test "~Litmus.*")
set_tests_properties(isoline_threads_test PROPERTIES LABELS "unit;threading")
math(EXPR isolineLitmusTimeout "300 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
add_test(NAME isoline_threads_test.litmus COMMAND isoline_threads_test "Litmus.*" "~[hardware]")
set_tests_properties(isoline_threads_test.litmus PROPERTIES LABELS "unit;threading" TIMEOUT ${isolineLitmusTimeout})
# The T3 rows (D16): compiled code on real threads, ISOLINE_LITMUS_ITERATIONS iterations a row (10^6 unless set),
# on native hardware only, as qemu's TCG does not model weak ordering and an emulated run would prove nothing.
# Their spin barrier parks on a loaded host, which may take minutes for 10^6 iterations; bounded by 20. A host
# that runs no compiled code (hostRunsCompiledCode(): MSVC's arm64, whose float row is portable) skips every
# row, which Catch2 reports with exit code 4: a skip, not a failure.
if(NOT CMAKE_CROSSCOMPILING_EMULATOR)
    add_test(NAME isoline_threads_test.litmus-hardware COMMAND isoline_threads_test "[hardware]")
    set_tests_properties(isoline_threads_test.litmus-hardware PROPERTIES LABELS "unit;threading;litmus"
                         TIMEOUT 1200 RUN_SERIAL TRUE SKIP_RETURN_CODE 4)
endif()
