# SPDX-License-Identifier: Apache-2.0
#
# wasmtime-threads-runner (benchmarks/WasmtimeThreadsRunner.cpp, P21 D14): Wasmtime's side of lane T2 and of
# the threads benchmarks, linking the pinned prebuilt Wasmtime C API (scripts/tools.lock's wasmtime-c-api).
# Built only where the archive can be linked as it is: a Release configuration (the archive is built against
# the release CRT, so never MSVC's /MDd), no sanitizer (Rust's code is not instrumented, and no Isoline test
# binary may link it), no CET marking (ISOLINE_SHADOW_STACK refuses an unmarked input at link, and the
# archive's objects carry no IBT or SHSTK property), and the host's own architecture (the archive is the
# host's). Where it is not built, ISOLINE_WASMTIME_THREADS_RUNNER_SKIPPED says why, and the T2 test and
# benchmark.py skip Wasmtime, naming it.
#
# Included before tests/ and benchmarks/, so that both see whether the target exists.

set(ISOLINE_WASMTIME_C_API "" CACHE PATH
    "The extracted Wasmtime C API for wasmtime-threads-runner; empty: the pinned one, once fetch-tools.py fetched it")

# The system libraries the static archive needs, by platform: one row each.
set(isolineWasmtimeCApiLinuxLibraries pthread dl m)
set(isolineWasmtimeCApiDarwinLibraries "-framework CoreFoundation")
set(isolineWasmtimeCApiWindowsLibraries ws2_32 advapi32 userenv ntdll shell32 ole32 bcrypt)

## @brief Sets @p outVariable to why wasmtime-threads-runner cannot be built here, or to empty when it can.
function(isoline_wasmtime_threads_runner_refusal outVariable)
    set(refusal "")
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
        set(refusal "the build type is '${CMAKE_BUILD_TYPE}', not Release")
    elseif(ISOLINE_SANITIZE)
        set(refusal "the build runs the ${ISOLINE_SANITIZE} sanitizer")
    elseif(ISOLINE_SHADOW_STACK)
        set(refusal "the build marks every input for CET and refuses an unmarked one at link, which the archive is")
    elseif(CMAKE_CROSSCOMPILING)
        set(refusal "the build is a cross build, and the archive is the host's")
    elseif(CMAKE_MSVC_RUNTIME_LIBRARY MATCHES "Debug")
        set(refusal "the build links MSVC's debug CRT, which the archive does not")
    elseif(NOT DEFINED isolineWasmtimeCApi${CMAKE_SYSTEM_NAME}Libraries)
        set(refusal "no row names ${CMAKE_SYSTEM_NAME}'s system libraries")
    endif()
    set(${outVariable} "${refusal}" PARENT_SCOPE)
endfunction()

isoline_wasmtime_threads_runner_refusal(ISOLINE_WASMTIME_THREADS_RUNNER_SKIPPED)
set(isolineWasmtimeCApi "${ISOLINE_WASMTIME_C_API}")
if(NOT ISOLINE_WASMTIME_THREADS_RUNNER_SKIPPED AND NOT isolineWasmtimeCApi)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-tools.py"
                                --tool wasmtime-c-api --cached
                        OUTPUT_VARIABLE isolineWasmtimeCApiLibrary OUTPUT_STRIP_TRAILING_WHITESPACE
                        RESULT_VARIABLE isolineWasmtimeCApiLookup)
        if(isolineWasmtimeCApiLookup EQUAL 0 AND isolineWasmtimeCApiLibrary)
            # fetch-tools.py names the archive, <c-api>/lib/libwasmtime.a: the C API is two levels up.
            cmake_path(GET isolineWasmtimeCApiLibrary PARENT_PATH isolineWasmtimeCApiLibraryDirectory)
            cmake_path(GET isolineWasmtimeCApiLibraryDirectory PARENT_PATH isolineWasmtimeCApi)
        endif()
    endif()
    if(NOT isolineWasmtimeCApi)
        set(ISOLINE_WASMTIME_THREADS_RUNNER_SKIPPED
            "no Wasmtime C API: `python3 -I scripts/fetch-tools.py --tool wasmtime-c-api`, or -DISOLINE_WASMTIME_C_API")
    endif()
endif()

if(ISOLINE_WASMTIME_THREADS_RUNNER_SKIPPED)
    message(STATUS "wasmtime-threads-runner is not built: ${ISOLINE_WASMTIME_THREADS_RUNNER_SKIPPED}")
    return()
endif()

find_library(isolineWasmtimeCApiArchive NAMES libwasmtime.a wasmtime.lib PATHS "${isolineWasmtimeCApi}/lib"
             NO_DEFAULT_PATH REQUIRED)

## @brief Adds the runner @p target of @p source, which links the Wasmtime C API.
function(isoline_add_wasmtime_runner target source)
    add_executable(${target} "${PROJECT_SOURCE_DIR}/benchmarks/${source}")
    target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/benchmarks")
    target_include_directories(${target} SYSTEM PRIVATE "${isolineWasmtimeCApi}/include")
    target_link_libraries(${target} PRIVATE core::platform "${isolineWasmtimeCApiArchive}"
                                            ${isolineWasmtimeCApi${CMAKE_SYSTEM_NAME}Libraries})
    if(WIN32)
        # The archive is static: its declarations carry no dllimport.
        target_compile_definitions(${target} PRIVATE WASM_API_EXTERN= WASI_API_EXTERN=)
    endif()
    isoline_apply_target_policy(${target})
    message(STATUS "${target} links ${isolineWasmtimeCApiArchive}")
endfunction()

isoline_add_wasmtime_runner(wasmtime-threads-runner WasmtimeThreadsRunner.cpp)
# Wasmtime's side of the host call benchmark (docs/design/typed-host-calls.md).
isoline_add_wasmtime_runner(wasmtime-calls-runner WasmtimeCallsRunner.cpp)
