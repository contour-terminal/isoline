# SPDX-License-Identifier: Apache-2.0

# The debug guests (guests.txt): committed modules with debug information, and llvm-dwarfdump's record of each, which
# the tests of debug information read. isoline_test's area DebugGuests runs them.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    set(isolineDebugGuests "${PROJECT_SOURCE_DIR}/scripts/build-debug-guests")
    # How the script reads LLVM's output, on fixtures, and that the committed files hold together: offline.
    add_test(NAME debug-guests-selftest
             COMMAND "${Python3_EXECUTABLE}" -I "${isolineDebugGuests}_test.py")
    set_tests_properties(debug-guests-selftest PROPERTIES LABELS lint TIMEOUT 60)
    # The committed files are what their sources build, where the pinned wasi-sdk is fetched already; skipped
    # elsewhere, since a test downloads nothing. CI's job "The benchmark guests match their sources" fetches it.
    add_test(NAME debug-guests-current
             COMMAND "${Python3_EXECUTABLE}" -I "${isolineDebugGuests}.py" --check --if-cached)
    set_tests_properties(debug-guests-current PROPERTIES LABELS lint SKIP_RETURN_CODE 77 TIMEOUT 300)
    # The guest of examples/website/debug_source.cpp, made in the same way.
    add_test(NAME debug-guests-example-current
             COMMAND "${Python3_EXECUTABLE}" -I "${isolineDebugGuests}.py" --check --if-cached
                     --guests "${PROJECT_SOURCE_DIR}/examples/website/debug_source")
    set_tests_properties(debug-guests-example-current PROPERTIES LABELS lint SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
