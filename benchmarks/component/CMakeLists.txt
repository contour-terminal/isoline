# SPDX-License-Identifier: Apache-2.0
#
# The extension benchmark (plan P11 Task 23, docs/design/component-model.md "Measured against Contour's codec"):
# the C guest of tests/component/extension driven through three call paths, the component's dynamic and typed
# calls and Contour's hand-written codec over its main core module. measure.py counts each phase's
# instructions under callgrind, and times it, with isoline-component-benchmark from a release tree.

add_library(isoline_component_benchmarks STATIC ExtensionBenchmark.cpp AsyncCallBenchmark.cpp)
target_include_directories(isoline_component_benchmarks PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# isoline_benchmarks: configuredForEngine(), which gives the compiled engine its CPU features.
# isoline::component_text: the async call benchmark's guest is component text, read at each run.
target_link_libraries(isoline_component_benchmarks PUBLIC isoline::component isoline_benchmarks
                      PRIVATE isoline::component_text isoline::text)
isoline_apply_target_policy(isoline_component_benchmarks)

add_executable(isoline-component-benchmark ExtensionBenchmarkMain.cpp)
target_link_libraries(isoline-component-benchmark PRIVATE isoline_component_benchmarks core::platform)
isoline_apply_target_policy(isoline-component-benchmark)

# The async call benchmark (P12 D20): measure.py's `run --benchmark async` counts its scenarios' instructions.
add_executable(isoline-component-async-benchmark AsyncCallBenchmarkMain.cpp)
target_link_libraries(isoline-component-async-benchmark PRIVATE isoline_component_benchmarks)
isoline_apply_target_policy(isoline-component-async-benchmark)

if(ISOLINE_TESTING)
    add_executable(isoline_component_benchmark_test ExtensionBenchmark_test.cpp AsyncCallBenchmark_test.cpp)
    target_link_libraries(isoline_component_benchmark_test PRIVATE isoline_component_benchmarks core::platform
                          isoline::component_text isoline::text Catch2::Catch2WithMain)
    # The guests are read from the source tree.
    target_compile_definitions(isoline_component_benchmark_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_component_benchmark_test TEST)
    # One test per area, the part of a case's name before its first dot.
    add_test(NAME isoline_component_benchmark_test COMMAND isoline_component_benchmark_test "~AsyncCallBenchmark.*")
    set_tests_properties(isoline_component_benchmark_test PROPERTIES LABELS benchmark TIMEOUT 600)
    add_test(NAME isoline_component_benchmark_test.AsyncCallBenchmark
             COMMAND isoline_component_benchmark_test "AsyncCallBenchmark.*")
    set_tests_properties(isoline_component_benchmark_test.AsyncCallBenchmark PROPERTIES LABELS benchmark TIMEOUT 600)
    # The runner measure.py drives: a run, its tables, and the command lines it refuses.
    set(isolineGuest "${PROJECT_SOURCE_DIR}/tests/component/extension/guest.wasm")
    add_test(NAME isoline-component-benchmark-runs
             COMMAND isoline-component-benchmark hand-written reference render 2 "${isolineGuest}")
    set_tests_properties(isoline-component-benchmark-runs PROPERTIES LABELS benchmark
                         PASS_REGULAR_EXPRESSION "checksum [0-9a-f]+\ncalls 4\n")
    add_test(NAME isoline-component-benchmark-lists COMMAND isoline-component-benchmark --list)
    set_tests_properties(isoline-component-benchmark-lists PROPERTIES LABELS benchmark
                         PASS_REGULAR_EXPRESSION "path dynamic\npath typed\npath hand-written\nphase load 1000 100\nphase update 1000 100\nphase render 1000 100\nengine reference\nengine interpreter\n")
    add_test(NAME isoline-component-benchmark-usage COMMAND isoline-component-benchmark typed)
    set_tests_properties(isoline-component-benchmark-usage PROPERTIES LABELS benchmark WILL_FAIL TRUE)
    add_test(NAME isoline-component-benchmark-unknown-path
             COMMAND isoline-component-benchmark fused reference render 1 "${isolineGuest}")
    set_tests_properties(isoline-component-benchmark-unknown-path PROPERTIES LABELS benchmark WILL_FAIL TRUE)
    add_test(NAME isoline-component-benchmark-failed-run
             COMMAND isoline-component-benchmark typed reference render 1 "${CMAKE_CURRENT_SOURCE_DIR}/measure.py")
    set_tests_properties(isoline-component-benchmark-failed-run PROPERTIES LABELS benchmark
                         PASS_REGULAR_EXPRESSION "the component did not load")
    add_test(NAME isoline-component-async-benchmark-runs
             COMMAND isoline-component-async-benchmark async-export-returns-at-once reference 2)
    set_tests_properties(isoline-component-async-benchmark-runs PROPERTIES LABELS benchmark
                         PASS_REGULAR_EXPRESSION "checksum 126\ncalls 2\n")
    add_test(NAME isoline-component-async-benchmark-lists COMMAND isoline-component-async-benchmark --list)
    set_tests_properties(isoline-component-async-benchmark-lists PROPERTIES LABELS benchmark
                         PASS_REGULAR_EXPRESSION "scenario sync-export 1000 100\nscenario async-export-returns-at-once 1000 100\nscenario async-export-called-directly 1000 100\nscenario async-host-import-resolves-at-once 1000 100\nengine reference\n")
    add_test(NAME isoline-component-async-benchmark-usage COMMAND isoline-component-async-benchmark sync-export)
    set_tests_properties(isoline-component-async-benchmark-usage PROPERTIES LABELS benchmark WILL_FAIL TRUE)
    add_test(NAME isoline-component-async-benchmark-unknown-scenario
             COMMAND isoline-component-async-benchmark no-such-scenario reference 1)
    set_tests_properties(isoline-component-async-benchmark-unknown-scenario PROPERTIES LABELS benchmark WILL_FAIL TRUE)
    # The instructions per call baseline-instructions.json pins, and the bar, measured under callgrind
    # (measure.py check): a tree not built Release, a cross build and a machine without valgrind skip it, and
    # a tree for another processor or of another compiler skips only the pinned counts. Its self-test
    # needs only Python. The interpreter is named by its path, as tests/CMakeLists.txt's Python tests do.
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME isoline-component-benchmark-instructions
                 COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/measure.py" check
                         --tree "${PROJECT_BINARY_DIR}")
        set_tests_properties(isoline-component-benchmark-instructions PROPERTIES LABELS benchmark TIMEOUT 600
                             SKIP_RETURN_CODE 77)
        add_test(NAME measure-selftest COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/measure_test.py")
        set_tests_properties(measure-selftest PROPERTIES LABELS lint)
    endif()
endif()
