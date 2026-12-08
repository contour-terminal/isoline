# SPDX-License-Identifier: Apache-2.0

# The deterministic interleaving scheduler (D10): agents, each a store on a test-created thread, serialized
# through one baton and switched only at Wasm-level schedule points, with a virtual clock. The spec runner's
# seeded runs (tests/spec, D15) and the litmus rows run on it.
find_package(Threads REQUIRED)
add_library(isoline_threads_testing STATIC InterleavingScheduler.cpp)
target_include_directories(isoline_threads_testing PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_threads_testing PUBLIC isoline::core Threads::Threads)
isoline_apply_target_policy(isoline_threads_testing)

add_executable(isoline_threads_test CompiledThreads_test.cpp InterleavingScheduler_test.cpp Litmus_test.cpp)
target_link_libraries(isoline_threads_test PRIVATE isoline_threads_testing isoline::text Catch2::Catch2WithMain)
isoline_apply_target_policy(isoline_threads_test TEST)
# Every case drives several threads, so the TSan gate (ctest -L threading) runs them all. The litmus rows run
# as a test of their own: IRIW's 25,200 interleavings take the longest (17 s under ASan), so it may run
# beside the rest, bounded by ten times that.
add_test(NAME isoline_threads_test COMMAND isoline_threads_test "~Litmus.*")
set_tests_properties(isoline_threads_test PROPERTIES LABELS "unit;threading")
math(EXPR isolineLitmusTimeout "300 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
add_test(NAME isoline_threads_test.litmus COMMAND isoline_threads_test "Litmus.*")
set_tests_properties(isoline_threads_test.litmus PROPERTIES LABELS "unit;threading" TIMEOUT ${isolineLitmusTimeout})
