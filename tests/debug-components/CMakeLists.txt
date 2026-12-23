# SPDX-License-Identifier: Apache-2.0

# The debug components (components.txt): committed wasip3 commands, which isoline_wasi_test's area ComponentDebug runs
# under a debugger.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    # The committed files are what their sources build, where the pinned wasi-sdk is fetched already; skipped
    # elsewhere, since a test downloads nothing. CI's job "The benchmark guests match their sources" fetches it.
    add_test(NAME debug-components-current
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/build-debug-components.py"
                     --check --if-cached)
    set_tests_properties(debug-components-current PROPERTIES LABELS lint SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
