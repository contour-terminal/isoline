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
# isoline-benchmark-memory-paths (the interpreter's memory paths under callgrind), isoline-benchmark-fiber-switch
# (a fiber switch's round trip) and the WAMR runners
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

    # Isoline's side of the host call benchmark; Wasmtime's is wasmtime-calls-runner
    # (cmake/IsolineWasmtimeThreadsRunner.cmake).
    add_executable(isoline-calls-runner IsolineCallsRunner.cpp)
    target_link_libraries(isoline-calls-runner PRIVATE isoline_benchmarks isoline_text)
    isoline_apply_target_policy(isoline-calls-runner)

    # The interpreter's memory paths on guests without threads (multi-memory, cross-instance calls), under
    # callgrind: MemoryPaths.cpp says how.
    add_executable(isoline-benchmark-memory-paths MemoryPaths.cpp)
    target_link_libraries(isoline-benchmark-memory-paths PRIVATE isoline::core isoline::text)
    isoline_apply_target_policy(isoline-benchmark-memory-paths)

    # The fiber switch's round trip on the host backend (P12 D20): FiberSwitch.cpp says how. Its smoke run proves
    # it works, and asserts no time; a target without a backend skips.
    add_executable(isoline-benchmark-fiber-switch FiberSwitch.cpp)
    target_link_libraries(isoline-benchmark-fiber-switch PRIVATE isoline::core)
    isoline_apply_target_policy(isoline-benchmark-fiber-switch)
    if(ISOLINE_TESTING)
        add_test(NAME isoline-benchmark-fiber-switch-runs COMMAND isoline-benchmark-fiber-switch --iterations 1000)
        set_tests_properties(isoline-benchmark-fiber-switch-runs PROPERTIES LABELS benchmark TIMEOUT 120
                                                                            SKIP_RETURN_CODE 77)
    endif()

    # The C API's cost over the C++ API (docs/c-api.md, "What the C layer costs"): CApiCalls.cpp says how. Linked
    # against the static library, beside the C++ API it compares with, as the C API's own C++ tests are.
    if(TARGET isoline_c_static)
        add_executable(isoline-benchmark-c-calls CApiCalls.cpp)
        target_link_libraries(isoline-benchmark-c-calls PRIVATE isoline::c_static isoline::core isoline_text)
        isoline_apply_target_policy(isoline-benchmark-c-calls)
        if(ISOLINE_TESTING)
            add_test(NAME isoline-benchmark-c-calls-runs COMMAND isoline-benchmark-c-calls --iterations 1000)
            set_tests_properties(isoline-benchmark-c-calls-runs PROPERTIES LABELS benchmark TIMEOUT 120)
        endif()
    endif()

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
    # The per-request cost of `isoline serve` (docs/performance.md, "isoline serve: a store per request"): a
    # store made and destroyed as serve's makeStore() does, on the wasi-testsuite's http-service.wasm. Built
    # with the tests, as isoline_cache_benchmark is, so that it compiles everywhere; its entry is a smoke run
    # that asserts no time, skipped (77) until wasi-testsuite-fetch ran. The numbers are taken by hand on a
    # quiet machine.
    add_executable(isoline-benchmark-serve-instantiation ServeInstantiationBenchmark.cpp)
    target_link_libraries(isoline-benchmark-serve-instantiation PRIVATE isoline_benchmarks isoline::cli
                                                                        core::platform)
    isoline_apply_target_policy(isoline-benchmark-serve-instantiation)
    add_test(NAME isoline-benchmark-serve-instantiation-runs
             COMMAND isoline-benchmark-serve-instantiation --iterations 3 --engine interpreter
                     --component "${ISOLINE_WASI_TESTSUITE_DIR}/prebuilt/http-service.wasm")
    set_tests_properties(isoline-benchmark-serve-instantiation-runs PROPERTIES LABELS benchmark TIMEOUT 300
                                                                                  SKIP_RETURN_CODE 77)
    # Isoline's column of the threads benchmarks (benchmark.py threads): the threads lanes' harness on real
    # threads, behind wasmtime-threads-runner's protocol. Built with the tests, whose harness it is.
    add_executable(isoline-threads-runner IsolineThreadsRunner.cpp)
    target_link_libraries(isoline-threads-runner PRIVATE isoline_differential core::platform)
    isoline_apply_target_policy(isoline-threads-runner)
    add_executable(isoline_benchmark_test AaSpread_test.cpp BenchmarkGuests_test.cpp CollectionLatency_test.cpp)
    target_link_libraries(isoline_benchmark_test PRIVATE isoline_benchmarks isoline::text core::platform
                                                         Catch2::Catch2WithMain)
    # The committed guests and their lock, read from the source tree.
    # testing/EngineRows.hpp's guard-page row follows the build's rule (cmake/IsolineOptions.cmake).
    target_compile_definitions(isoline_benchmark_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                              ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES})
    isoline_apply_target_policy(isoline_benchmark_test TEST)
    # The cases that run apart from the entry isoline_benchmark_test, each split into ctest entries
    # isoline_benchmark_<name>_test.<part> that run side by side, as src/isoline's split cases are: a row is the
    # name, the case's Catch2 test spec (a tag, or a name without spaces), the entry's TIMEOUT in seconds, and
    # how many parts the case runs in. Each part runs with ISOLINE_TEST_PART and ISOLINE_TEST_PARTS set, which
    # the case reads (EntryPart in BenchmarkGuests_test.cpp), and isoline_benchmark_test runs every other case.
    #  - javascript: the QuickJS guests' checksums, each a JavaScript engine running an Octane benchmark, minutes
    #    on every dispatch under a sanitizer; every parts-th run of a guest on a fast engine (813 s on arm64
    #    under ASan whole).
    #  - checksum: every other guest's run(0) and run(3) on every engine, against the reference; every
    #    parts-th guest. Whole, it took 465 s under ASan on a loaded x86-64 host (load average 47), 113 s of it
    #    the P5b guests' and 12 s the other guests' run(0), which put isoline_benchmark_test, at 387-464 s on an
    #    arm64 runner before them, past its 600 s there. A few guests are most of it (shootout-seqhash 101 s,
    #    sightglass-intgemm-simd 65 s, shootout-ackermann 41 s), so five parts keep the slowest at under a
    #    third of the whole: 144, 64, 96, 47 and 115 s on that host, and 25 s for the entry left.
    set(isolineBenchmarkSplitCases
        "javascript|[javascript]|900|4"
        "checksum|BenchmarkGuests.checksumsAgreeAcrossEngines|600|5")
    set(isolineBenchmarkApart "")
    foreach(row IN LISTS isolineBenchmarkSplitCases)
        if(row MATCHES "^([a-z]+)\\|([^|]+)\\|([0-9]+)\\|([1-9][0-9]*)$")
            set(name "${CMAKE_MATCH_1}")
            set(spec "${CMAKE_MATCH_2}")
            math(EXPR timeout "${CMAKE_MATCH_3} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
            set(parts "${CMAKE_MATCH_4}")
        else()
            message(FATAL_ERROR
                    "isolineBenchmarkSplitCases: expected '<name>|<test spec>|<seconds>|<parts>', got '${row}'")
        endif()
        string(APPEND isolineBenchmarkApart " ~${spec}")
        math(EXPR lastPart "${parts} - 1")
        foreach(part RANGE ${lastPart})
            add_test(NAME isoline_benchmark_${name}_test.${part} COMMAND isoline_benchmark_test "${spec}")
            set_tests_properties(isoline_benchmark_${name}_test.${part} PROPERTIES
                                 LABELS benchmark TIMEOUT ${timeout}
                                 ENVIRONMENT "ISOLINE_TEST_PART=${part};ISOLINE_TEST_PARTS=${parts}")
        endforeach()
    endforeach()
    # The interrupt latency inside a collection (P20 D7; docs/garbage-collection.md): wall-clock time, so a Release
    # build alone measures it, under the perf label every preset but clang-release-perf excludes, as
    # isoline_interrupt_latency is. Its default size is a smoke run's (32 MiB live, 100 interrupts per
    # interpreter); the gate's 512 MiB and 10,000 are set through ISOLINE_COLLECTION_LATENCY_LIVE_MIB and
    # ISOLINE_COLLECTION_LATENCY_INTERRUPTS by hand on the reference machine.
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME isoline_collection_latency COMMAND isoline_benchmark_test "CollectionLatency.interruptP99")
        set_tests_properties(isoline_collection_latency PROPERTIES LABELS perf TIMEOUT 600)
    endif()
    math(EXPR isolineBenchmarkTimeout "600 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    string(STRIP "${isolineBenchmarkApart}" isolineBenchmarkApart)
    add_test(NAME isoline_benchmark_test COMMAND isoline_benchmark_test "${isolineBenchmarkApart}")
    set_tests_properties(isoline_benchmark_test PROPERTIES LABELS benchmark TIMEOUT ${isolineBenchmarkTimeout})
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
