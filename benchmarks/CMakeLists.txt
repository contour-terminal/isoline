# SPDX-License-Identifier: Apache-2.0
#
# The benchmark harness (docs/performance.md): the guests (sources/, built by build-guests.sh into guests/ and
# pinned in guests.lock), the runners scripts/benchmark.py times, and the tests that keep the guests honest.
#
# The guests' tests are part of every testing build: they run the committed guests on every engine of the
# build. The runners are built only with ISOLINE_BENCHMARKS (the one exception, isoline_cache_benchmark below,
# is part of every testing build, so it must compile with every supported compiler, MSVC's included), in the
# trees scripts/benchmark.py configures with its flag table: isoline-benchmark (every Isoline engine and
# dispatch), isoline-benchmark-simd-lanes (the SIMD lane kernels under callgrind),
# isoline-benchmark-memory-paths (the interpreter's memory paths under callgrind) and the WAMR runners
# (wamr/), which download WAMR's pinned source.

add_library(isoline_benchmarks STATIC GuestRun.cpp)
target_include_directories(isoline_benchmarks PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_benchmarks PUBLIC isoline::core)
isoline_apply_target_policy(isoline_benchmarks)

if(ISOLINE_BENCHMARKS)
    # The WAMR runners are C: enabled here only, so that a build without benchmarks needs no C compiler.
    enable_language(C)

    add_executable(isoline-benchmark BenchmarkRunner.cpp)
    target_link_libraries(isoline-benchmark PRIVATE isoline_benchmarks core::platform)
    isoline_apply_target_policy(isoline-benchmark)

    add_executable(isoline-benchmark-simd-lanes SimdLanes.cpp)
    target_link_libraries(isoline-benchmark-simd-lanes PRIVATE isoline::core)
    isoline_apply_target_policy(isoline-benchmark-simd-lanes)

    # The interpreter's memory paths on guests without threads (multi-memory, cross-instance calls), under
    # callgrind: MemoryPaths.cpp says how.
    add_executable(isoline-benchmark-memory-paths MemoryPaths.cpp)
    target_link_libraries(isoline-benchmark-memory-paths PRIVATE isoline::core isoline::text)
    isoline_apply_target_policy(isoline-benchmark-memory-paths)

    add_subdirectory(wamr)
endif()

if(ISOLINE_TESTING)
    # The cache's measurement (docs/cache.md, "Measured"): the throughput of the module hash and of object
    # verification, and a fresh compile against a start from the cache, per module. Built with the tests; the
    # perf entry is a smoke run that proves it works, as it asserts no time, and only a release build runs it
    # (the numbers are taken by hand on a quiet machine, docs/cache.md says how). The 16 MiB smith module is
    # out/corpus/compile-time/smith-16mib.wasm (scripts/make-compile-time-module.py), the one compile time is
    # measured on, and is left out of the smoke run.
    add_executable(isoline_cache_benchmark CacheBenchmark.cpp)
    target_link_libraries(isoline_cache_benchmark PRIVATE isoline_benchmarks isoline::cache isoline::cli core::platform)
    isoline_apply_target_policy(isoline_cache_benchmark)
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME isoline_cache_benchmark_smoke
                 COMMAND isoline_cache_benchmark --smoke
                         --module "richards=${CMAKE_CURRENT_SOURCE_DIR}/guests/js-richards.wasm")
        set_tests_properties(isoline_cache_benchmark_smoke PROPERTIES LABELS perf TIMEOUT 300)
    endif()
    # Isoline's column of the threads benchmarks (benchmark.py threads): the threads lanes' harness on real
    # threads, behind wasmtime-threads-runner's protocol. Built with the tests, whose harness it is.
    add_executable(isoline-threads-runner IsolineThreadsRunner.cpp)
    target_link_libraries(isoline-threads-runner PRIVATE isoline_differential core::platform)
    isoline_apply_target_policy(isoline-threads-runner)
    add_executable(isoline_benchmark_test BenchmarkGuests_test.cpp)
    target_link_libraries(isoline_benchmark_test PRIVATE isoline_benchmarks core::platform Catch2::Catch2WithMain)
    # The committed guests and their lock, read from the source tree.
    # testing/EngineRows.hpp's guard-page row follows the build's rule (cmake/IsolineOptions.cmake).
    target_compile_definitions(isoline_benchmark_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                              ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
    isoline_apply_target_policy(isoline_benchmark_test TEST)
    math(EXPR isolineBenchmarkTimeout "600 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    add_test(NAME isoline_benchmark_test COMMAND isoline_benchmark_test "~[javascript]")
    set_tests_properties(isoline_benchmark_test PROPERTIES LABELS benchmark TIMEOUT ${isolineBenchmarkTimeout})
    # The QuickJS guests' checksums: runs of their own, as each is a JavaScript engine running an Octane
    # benchmark, minutes on every dispatch under a sanitizer; split into isolineJavaScriptParts ctest entries
    # isoline_benchmark_javascript_test.<part>, each running every parts-th guest on a fast engine (813 s on
    # arm64 under ASan whole).
    math(EXPR isolineBenchmarkJavaScriptTimeout "900 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    set(isolineJavaScriptParts 4)
    math(EXPR isolineLastJavaScriptPart "${isolineJavaScriptParts} - 1")
    foreach(part RANGE ${isolineLastJavaScriptPart})
        add_test(NAME isoline_benchmark_javascript_test.${part} COMMAND isoline_benchmark_test "[javascript]")
        set_tests_properties(isoline_benchmark_javascript_test.${part} PROPERTIES LABELS benchmark
                             TIMEOUT ${isolineBenchmarkJavaScriptTimeout}
                             ENVIRONMENT "ISOLINE_JAVASCRIPT_PART=${part};ISOLINE_JAVASCRIPT_PARTS=${isolineJavaScriptParts}")
    endforeach()
    # wamr-classic's options (wamr/ClassicOptions.cmake): Contour's with the fast interpreter off, and a
    # refusal where there is no fast interpreter row to turn off.
    add_test(NAME wamr-classic-options
             COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_SOURCE_DIR}/wamr/ClassicOptions_test.cmake")
    set_tests_properties(wamr-classic-options PROPERTIES LABELS lint PASS_REGULAR_EXPRESSION "wamr-classic-options: ok")
    add_test(NAME wamr-classic-options-refuses
             COMMAND "${CMAKE_COMMAND}" -DCASE=missing -P "${CMAKE_CURRENT_SOURCE_DIR}/wamr/ClassicOptions_test.cmake")
    set_tests_properties(wamr-classic-options-refuses PROPERTIES LABELS lint
                         PASS_REGULAR_EXPRESSION "have no \"WAMR_BUILD_FAST_INTERP 1\" row")
endif()
