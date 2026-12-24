# SPDX-License-Identifier: Apache-2.0

# WASI 0.3: the pins of the vendored WIT and of the wasi-testsuite (docs/conformance.md).

# Where scripts/fetch-wasi-testsuite.py unpacks the pinned suite and the runner's virtual environment: the build
# tree, never the source tree. Only the target wasi-testsuite-fetch fills it; a default build and an offline ctest
# need none of it.
set(ISOLINE_WASI_TESTSUITE_DIR "${CMAKE_BINARY_DIR}/wasi-testsuite"
    CACHE PATH "Where the pinned wasi-testsuite is fetched to (target wasi-testsuite-fetch)")

find_package(Python3 COMPONENTS Interpreter)
if(NOT Python3_Interpreter_FOUND)
    return()
endif()

# Fetches the pinned suite by commit, every archive and guest checked against scripts/tools.lock. Not part of
# `all`: the suite's tests depend on it, a build does not.
add_custom_target(wasi-testsuite-fetch
    COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-wasi-testsuite.py"
            --destination "${ISOLINE_WASI_TESTSUITE_DIR}"
    COMMENT "Fetching the pinned wasi-testsuite into ${ISOLINE_WASI_TESTSUITE_DIR}"
    USES_TERMINAL
    VERBATIM)

# Every MANIFEST row of wit/wasi/<release>/ matches its file, and no .wit file there is unlisted.
add_test(NAME wasi-wit-vendored-copy
         COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/vendor-wasi-wit.py" --check)
# The wasi-testsuite's pins are complete: both archives, every guest's digest, and a hash on every requirement.
add_test(NAME wasi-testsuite-lock
         COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-wasi-testsuite.py" --verify-only)
set_tests_properties(wasi-wit-vendored-copy wasi-testsuite-lock PROPERTIES LABELS lint TIMEOUT 60)

# The pinned wasi-testsuite's groups against `isoline run` (P14a D12; run-wasi-testsuite.py): one CTest per group
# P14a serves (label wasi-suite), each skipped (77, "wasi-testsuite not fetched") until wasi-testsuite-fetch ran, and
# wasi-suite-skips-are-zero over their reports. The runner's per-test timeout is 30 s times the scale: a sanitized
# build compiles and runs slower (4), a cross build's tests run under an emulator (10).
if(CMAKE_CROSSCOMPILING)
    set(isolineWasiSuiteTimeoutScale 10)
elseif(ISOLINE_SANITIZE)
    set(isolineWasiSuiteTimeoutScale 4)
else()
    set(isolineWasiSuiteTimeoutScale 1)
endif()
set(ISOLINE_WASI_SUITE_TIMEOUT_SCALE "${isolineWasiSuiteTimeoutScale}"
    CACHE STRING "The wasi-testsuite's per-test timeout, in units of 30 s (P14a D12)")
set(isolineWasiSuiteWork "${CMAKE_BINARY_DIR}/wasi-suite")
# Every fetched guest listed once in SuiteGroups.py, every row's guest present.
add_test(NAME SuiteGroups.complete
         COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/run-wasi-testsuite.py" --check-groups
                 --suite "${ISOLINE_WASI_TESTSUITE_DIR}")
set_tests_properties(SuiteGroups.complete PROPERTIES LABELS "wasi-suite" TIMEOUT 60 SKIP_RETURN_CODE 77)
if(NOT CMAKE_CROSSCOMPILING AND TARGET isoline)
    set(isolineWasiSuiteReports "")
    foreach(isolineWasiSuiteGroup IN ITEMS cli clocks random filesystem sockets http)
        set(isolineWasiSuiteReport "${isolineWasiSuiteWork}/report-${isolineWasiSuiteGroup}.json")
        add_test(NAME wasi-suite-${isolineWasiSuiteGroup}
                 COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/run-wasi-testsuite.py"
                         --isoline "$<TARGET_FILE:isoline>" --suite "${ISOLINE_WASI_TESTSUITE_DIR}"
                         --work "${isolineWasiSuiteWork}/${isolineWasiSuiteGroup}"
                         --groups ${isolineWasiSuiteGroup} --report "${isolineWasiSuiteReport}"
                         --call-log-dir "${isolineWasiSuiteWork}/call-logs")
        set_tests_properties(wasi-suite-${isolineWasiSuiteGroup} PROPERTIES
                             LABELS "wasi-suite" TIMEOUT 3600 SKIP_RETURN_CODE 77
                             ENVIRONMENT "ISOLINE_WASI_SUITE_TIMEOUT_SCALE=${ISOLINE_WASI_SUITE_TIMEOUT_SCALE}"
                             FIXTURES_SETUP wasi-suite-reports)
        list(APPEND isolineWasiSuiteReports "${isolineWasiSuiteReport}")
    endforeach()
    # Every pinned guest imports WASI 0.2.9 (tests/wasi/README.md), which D13's exception serves: a guest stopped at a
    # 0.2 import outside it is held as a NeedsWasi029Layer skip by the group tests, and this test fails on it.
    add_test(NAME wasi-suite-skips-are-zero
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/run-wasi-testsuite.py"
                     --check-skips ${isolineWasiSuiteReports})
    set_tests_properties(wasi-suite-skips-are-zero PROPERTIES LABELS "wasi-suite" TIMEOUT 60 SKIP_RETURN_CODE 77
                         FIXTURES_REQUIRED wasi-suite-reports)

    # The mechanical 100 % check (P14a D11, Task 19; every package since P14b Task 18) on this OS: every bound function
    # reached by the groups' runs (their call logs) or covered by a substitute (tests/wasi/Substitutes.hpp) that passed
    # in the JUnit reports of isoline_wasi_test and isoline_wasi_http_test, one directory of them per OS. It writes the
    # table to the build tree; docs/wasi-coverage.md is CI's merge of every OS's.
    if(TARGET isoline_wasi_test AND TARGET isoline_wasi_http_test)
        string(TOLOWER "${CMAKE_SYSTEM_NAME}" isolineWasiCoverageSystem)
        set(isolineWasiCoverageJunit "${isolineWasiSuiteWork}/junit-${isolineWasiCoverageSystem}")
        # Catch2 writes no report into a directory that does not exist, and the groups make it only when the
        # suite is fetched: without the suite (CI's coverage and sanitizer lanes) the reports need it all the same.
        add_test(NAME wasi-coverage-work COMMAND "${CMAKE_COMMAND}" -E make_directory "${isolineWasiCoverageJunit}")
        set_tests_properties(wasi-coverage-work PROPERTIES LABELS "wasi-suite" FIXTURES_SETUP wasi-coverage-work)
        foreach(isolineWasiCoverageBinary IN ITEMS isoline_wasi_test isoline_wasi_http_test)
            add_test(NAME wasi-coverage-junit-${isolineWasiCoverageBinary}
                     COMMAND ${isolineWasiCoverageBinary}
                             --reporter "junit::out=${isolineWasiCoverageJunit}/${isolineWasiCoverageBinary}.xml")
            set_tests_properties(wasi-coverage-junit-${isolineWasiCoverageBinary} PROPERTIES
                                 LABELS "wasi-suite" TIMEOUT 300
                                 FIXTURES_SETUP wasi-coverage-junit FIXTURES_REQUIRED wasi-coverage-work)
        endforeach()
        add_test(NAME wasi-coverage
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/wasi-coverage.py"
                         --bound "${PROJECT_SOURCE_DIR}/src/isoline/wasi/generated/BoundFunctions.cpp"
                         --substitutes "${CMAKE_CURRENT_SOURCE_DIR}/Substitutes.hpp"
                         --logs "${isolineWasiCoverageSystem}=${isolineWasiSuiteWork}/call-logs"
                         --junit "${isolineWasiCoverageSystem}=${isolineWasiCoverageJunit}"
                         --output "${isolineWasiSuiteWork}/wasi-coverage.md")
        set_tests_properties(wasi-coverage PROPERTIES LABELS "wasi-suite" TIMEOUT 60 SKIP_RETURN_CODE 77
                             FIXTURES_REQUIRED "wasi-suite-reports;wasi-coverage-junit")
    endif()
endif()
