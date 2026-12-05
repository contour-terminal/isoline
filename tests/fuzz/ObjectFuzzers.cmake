# SPDX-License-Identifier: Apache-2.0

# The object loader's fuzz target (docs/fuzzing.md, "The object loader's target"): what it does with one input
# (ObjectFuzzTargets.hpp), as a library the executable, the seed writer and the unit tests share. Its mains are
# the component targets': a target there is a name and a function (ComponentFuzzTargets.hpp).
add_library(isoline_object_fuzz STATIC ObjectFuzzTargets.cpp)
target_include_directories(isoline_object_fuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_object_fuzz PUBLIC isoline_fuzz isoline_cache_testing)
isoline_apply_target_policy(isoline_object_fuzz TEST)

# The seeds this target writes itself, which make-object-corpus.py writes into out/corpus/object/ (never
# committed) beside the spec runner's objects; `isoline-object-seeds stats` reports how far a corpus gets.
add_executable(isoline-object-seeds WriteObjectSeeds.cpp)
target_link_libraries(isoline-object-seeds PRIVATE isoline_object_fuzz)
isoline_apply_target_policy(isoline-object-seeds TEST)

target_sources(isoline_fuzz_test PRIVATE ObjectFuzzTargets_test.cpp)
target_link_libraries(isoline_fuzz_test PRIVATE isoline_object_fuzz)

set(isolineObjectCorpus "${PROJECT_SOURCE_DIR}/out/corpus/object")
if(ISOLINE_FUZZING)
    add_executable(isoline_object_fuzzer ObjectFuzzer.cpp ObjectFuzzerMutator.cpp ComponentLibFuzzerMain.cpp)
    target_compile_options(isoline_object_fuzzer PRIVATE -fsanitize=fuzzer)
    target_link_options(isoline_object_fuzzer PRIVATE -fsanitize=fuzzer)
    # What make-object-corpus.py runs: the seed writer, and the spec runner whose objects it adds.
    add_dependencies(isoline_object_fuzzer isoline-object-seeds)
    if(TARGET isoline_spec_runner)
        add_dependencies(isoline_object_fuzzer isoline_spec_runner)
    endif()
    # The smoke run: a minute from the seeds and the committed findings, which must end with exit status 0. It
    # grows its own corpus, out/fuzz/object-smoke, emptied before each run so that it starts from the seeds
    # alone (a campaign's corpus, out/fuzz/object, is its own: docs/fuzzing.md, "Where things go"). Three setup
    # tests, in order, empty and make that directory and write the seeds.
    set(isolineObjectWork "${PROJECT_SOURCE_DIR}/out/fuzz/object-smoke")
    add_test(NAME object-fuzzer-seeds
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/make-object-corpus.py" "${CMAKE_BINARY_DIR}" "${isolineObjectCorpus}")
    # Writing the seeds runs the seed writer and the spec runner over thirteen spec files; a hang is a failure,
    # and the factor scales it for a slow tree (a sanitizer's).
    math(EXPR isolineObjectSeedsTimeout "300 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    set_tests_properties(object-fuzzer-seeds PROPERTIES TIMEOUT ${isolineObjectSeedsTimeout})
    add_test(NAME object-fuzzer-work-clean COMMAND "${CMAKE_COMMAND}" -E rm -rf "${isolineObjectWork}")
    add_test(NAME object-fuzzer-work COMMAND "${CMAKE_COMMAND}" -E make_directory "${isolineObjectWork}")
    set_tests_properties(object-fuzzer-work PROPERTIES DEPENDS object-fuzzer-work-clean)
    set_tests_properties(object-fuzzer-seeds object-fuzzer-work-clean object-fuzzer-work
                         PROPERTIES FIXTURES_SETUP object-fuzzer-inputs LABELS fuzz)
    add_test(NAME object-fuzzer-smoke
             COMMAND isoline_object_fuzzer -max_total_time=60 -rss_limit_mb=4096 -max_len=1048576 -timeout=10
                     -print_final_stats=1 "${isolineObjectWork}" "${CMAKE_CURRENT_SOURCE_DIR}/regressions/object"
                     "${isolineObjectCorpus}")
    set_tests_properties(object-fuzzer-smoke PROPERTIES FIXTURES_REQUIRED object-fuzzer-inputs LABELS fuzz TIMEOUT 300)
else()
    add_executable(isoline_object_fuzzer ObjectFuzzer.cpp ComponentFuzzReplayMain.cpp)
    add_test(NAME isoline_object_fuzzer.replay
             COMMAND isoline_object_fuzzer "${CMAKE_CURRENT_SOURCE_DIR}/regressions/object")
    set_tests_properties(isoline_object_fuzzer.replay PROPERTIES LABELS unit TIMEOUT 600)
endif()
target_link_libraries(isoline_object_fuzzer PRIVATE isoline_object_fuzz)
isoline_apply_target_policy(isoline_object_fuzzer TEST)
