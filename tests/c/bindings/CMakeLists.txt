# SPDX-License-Identifier: Apache-2.0
#
# Bindings of the C API in other languages, smoke-tested against the shared library (plan P17a, D11): a Python
# ctypes binding (python/smoke.py), label bindings. Registered on uninstrumented builds alone (the plan's release
# presets, and the debug ones without a sanitizer or coverage, macOS CI's macos-clang among them), where the
# library loads into a plain interpreter: a sanitized one needs its runtime preloaded (LD_PRELOAD, and
# detect_leaks=0), which P17b adds for its async scenarios (M12). Linux and macOS: a DLL's dependents beside
# a Windows Python are a later row.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(NOT WIN32 AND NOT ISOLINE_SANITIZE AND NOT ISOLINE_COVERAGE AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME c_api.bindings.python
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/python/smoke.py"
                     --library "$<TARGET_FILE:isoline_c_shared>" --header-dir "${PROJECT_SOURCE_DIR}/src")
    set_tests_properties(c_api.bindings.python PROPERTIES LABELS "bindings;c-api" TIMEOUT 120
                         FAIL_REGULAR_EXPRESSION "FAILED")
endif()
