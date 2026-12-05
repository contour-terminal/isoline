# SPDX-License-Identifier: Apache-2.0

# The object loader's fuzz target (docs/fuzzing.md, "The object loader's target"): what it does with one input
# (ObjectFuzzTargets.hpp), as a library the executable, the seed writer and the unit tests share. Its mains are
# the component targets': a target there is a name and a function (ComponentFuzzTargets.hpp).
add_library(isoline_object_fuzz STATIC ObjectFuzzTargets.cpp)
target_include_directories(isoline_object_fuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_object_fuzz PUBLIC isoline_fuzz)
isoline_apply_target_policy(isoline_object_fuzz TEST)

# The interim seeds, which make-object-corpus.py writes into out/corpus/object/ (never committed).
add_executable(isoline-object-seeds WriteObjectSeeds.cpp)
target_link_libraries(isoline-object-seeds PRIVATE isoline_object_fuzz)
isoline_apply_target_policy(isoline-object-seeds TEST)

target_sources(isoline_fuzz_test PRIVATE ObjectFuzzTargets_test.cpp)
target_link_libraries(isoline_fuzz_test PRIVATE isoline_object_fuzz)

set(isolineObjectCorpus "${PROJECT_SOURCE_DIR}/out/corpus/object")
if(ISOLINE_FUZZING)
    add_executable(isoline_object_fuzzer ObjectFuzzer.cpp ComponentLibFuzzerMain.cpp)
    target_compile_options(isoline_object_fuzzer PRIVATE -fsanitize=fuzzer)
    target_link_options(isoline_object_fuzzer PRIVATE -fsanitize=fuzzer)
    # The smoke run: a minute from the seeds and the committed findings, which must end with exit status 0. The
    # corpus it grows is out/fuzz/object, as a campaign's (docs/fuzzing.md, "Where things go"); two setup tests
    # make it and the seeds first.
    set(isolineObjectWork "${PROJECT_SOURCE_DIR}/out/fuzz/object")
    add_test(NAME object-fuzzer-seeds
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/make-object-corpus.py" "${CMAKE_BINARY_DIR}" "${isolineObjectCorpus}")
    add_test(NAME object-fuzzer-work COMMAND "${CMAKE_COMMAND}" -E make_directory "${isolineObjectWork}")
    set_tests_properties(object-fuzzer-seeds object-fuzzer-work PROPERTIES FIXTURES_SETUP object-fuzzer-inputs LABELS fuzz)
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
