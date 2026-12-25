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
    # The component, async and WASI binding (P17b Task 13): the test components compiled by isoline_c_test_components.
    add_test(NAME c_api.bindings.python_component
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/python/smoke_component.py"
                     --library "$<TARGET_FILE:isoline_c_shared>" --header-dir "${PROJECT_SOURCE_DIR}/src"
                     --components "${isolineCTestComponentDir}")
    set_tests_properties(c_api.bindings.python_component PROPERTIES LABELS "bindings;c-api" TIMEOUT 120
                         FAIL_REGULAR_EXPRESSION "FAILED")
endif()

# The ASan variant (M12): the component binding's async scenarios under AddressSanitizer, in a plain interpreter
# with the compiler's shared ASan runtime preloaded (LD_PRELOAD; DYLD_INSERT_LIBRARIES on macOS, where a
# SIP-protected interpreter under /usr/bin or /System drops it, so only another one is used) and leaks not checked
# (the interpreter's own are not ours). Registered where the runtime is found.
if(ISOLINE_SANITIZE STREQUAL "address" AND NOT WIN32 AND NOT CMAKE_CROSSCOMPILING)
    set(isolineAsanRuntime "")
    if(APPLE)
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-resource-dir
                        OUTPUT_VARIABLE isolineResourceDir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        set(isolinePreloadVariable DYLD_INSERT_LIBRARIES)
        set(isolineAsanCandidates "${isolineResourceDir}/lib/darwin/libclang_rt.asan_osx_dynamic.dylib")
    else()
        # The runtime of the compiler that built the library, and no other: a Clang build finding GCC's libasan
        # (on the same library path) would preload a runtime the library's instrumentation does not match.
        set(isolinePreloadVariable LD_PRELOAD)
        set(isolineAsanCandidates "")
        set(isolineAsanNames "")
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-runtime-dir
                            OUTPUT_VARIABLE isolineRuntimeDir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            set(isolineAsanNames libclang_rt.asan.so "libclang_rt.asan-${CMAKE_SYSTEM_PROCESSOR}.so")
            foreach(isolineAsanName IN LISTS isolineAsanNames)
                list(APPEND isolineAsanCandidates "${isolineRuntimeDir}/${isolineAsanName}")
            endforeach()
        elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            set(isolineAsanNames libasan.so)
        endif()
        foreach(isolineAsanName IN LISTS isolineAsanNames)
            execute_process(COMMAND "${CMAKE_CXX_COMPILER}" "-print-file-name=${isolineAsanName}"
                            OUTPUT_VARIABLE isolineAsanPath OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            # GCC's libasan.so may be a linker script naming the shared object (INPUT ( /usr/lib64/libasan.so.8 )),
            # which the dynamic loader cannot preload: the object it names is.
            if(IS_ABSOLUTE "${isolineAsanPath}" AND EXISTS "${isolineAsanPath}")
                file(READ "${isolineAsanPath}" isolineAsanHead LIMIT 4 HEX)
                if(NOT isolineAsanHead STREQUAL "7f454c46")
                    file(STRINGS "${isolineAsanPath}" isolineAsanScript REGEX "(INPUT|GROUP)")
                    if(isolineAsanScript MATCHES "(/[^ )]+[.]so[^ )]*)")
                        set(isolineAsanPath "${CMAKE_MATCH_1}")
                    else()
                        set(isolineAsanPath "")
                    endif()
                endif()
            endif()
            list(APPEND isolineAsanCandidates "${isolineAsanPath}")
        endforeach()
    endif()
    foreach(isolineAsanPath IN LISTS isolineAsanCandidates)
        # -print-file-name answers the bare name when it finds nothing: only an absolute path is a runtime.
        if(NOT isolineAsanRuntime AND IS_ABSOLUTE "${isolineAsanPath}" AND EXISTS "${isolineAsanPath}")
            set(isolineAsanRuntime "${isolineAsanPath}")
        endif()
    endforeach()
    # A framework build of Python on macOS starts its interpreter through a stub that drops DYLD_ variables: the
    # interpreter itself (Resources/Python.app) is run.
    set(isolineAsanPython "${Python3_EXECUTABLE}")
    if(APPLE)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -I -c
                                "import os, sys; p = os.path.join(sys.base_prefix, 'Resources', 'Python.app', 'Contents', 'MacOS', 'Python'); print(p if os.path.exists(p) else sys.executable)"
                        OUTPUT_VARIABLE isolineAsanPython OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    if(isolineAsanRuntime AND isolineAsanPython AND NOT (APPLE AND isolineAsanPython MATCHES "^/(usr|System)/"))
        add_test(NAME c_api.bindings.python_asan
                 COMMAND "${CMAKE_COMMAND}" -E env "${isolinePreloadVariable}=${isolineAsanRuntime}"
                         "ASAN_OPTIONS=detect_leaks=0"
                         "${isolineAsanPython}" -I "${CMAKE_CURRENT_SOURCE_DIR}/python/smoke_component.py"
                         --library "$<TARGET_FILE:isoline_c_shared>" --header-dir "${PROJECT_SOURCE_DIR}/src"
                         --components "${isolineCTestComponentDir}")
        set_tests_properties(c_api.bindings.python_asan PROPERTIES LABELS "bindings;c-api" TIMEOUT 300
                             FAIL_REGULAR_EXPRESSION "FAILED;ERROR: AddressSanitizer;runtime error:")
    else()
        message(STATUS "[isoline] c_api.bindings.python_asan not registered: no shared ASan runtime found, or a "
                       "SIP-protected interpreter")
    endif()
endif()
