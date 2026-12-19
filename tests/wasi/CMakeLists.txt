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
