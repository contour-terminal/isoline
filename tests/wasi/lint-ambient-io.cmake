# SPDX-License-Identifier: Apache-2.0
#
# wasi-no-ambient-io (P14a D8, D9): no source under ROOT (src/isoline/wasi/) reaches the clock, randomness, the
# environment, the file system or the standard streams but through WasiServices. One row per banned spelling.
#
#   cmake -DROOT=<src/isoline/wasi> -P lint-ambient-io.cmake
#
# NativeWasiServices.cpp is the one composition point that builds the native services, and is held to the rows
# it does not need.

set(bannedRows
    "std::chrono::system_clock::now|the wall clock"
    "std::chrono::steady_clock::now|the monotonic clock"
    "std::chrono::high_resolution_clock::now|the monotonic clock"
    "std::random_device|randomness"
    "getenv|the environment"
    "std::filesystem::(exists|status|directory_iterator|recursive_directory_iterator|create_directory|remove|rename|current_path|canonical|read_symlink|file_size)|the file system"
    "std::ifstream|the file system"
    "std::ofstream|the file system"
    "fopen|the file system"
    "std::cout|standard output"
    "std::cerr|standard error"
    "std::cin|standard input")

file(GLOB_RECURSE sources "${ROOT}/*.cpp" "${ROOT}/*.hpp")
set(findings "")
foreach(source IN LISTS sources)
    if(source MATCHES "_test\\.cpp$|/testing/")
        continue()
    endif()
    file(STRINGS "${source}" lines)
    set(number 0)
    foreach(line IN LISTS lines)
        math(EXPR number "${number} + 1")
        foreach(row IN LISTS bannedRows)
            string(REPLACE "|" ";" parts "${row}")
            list(POP_BACK parts what)
            list(JOIN parts "|" pattern)
            if(line MATCHES "${pattern}")
                string(APPEND findings "  ${source}:${number}: ${what}: ${line}\n")
            endif()
        endforeach()
    endforeach()
endforeach()
if(findings)
    message(FATAL_ERROR "src/isoline/wasi/ reaches the host past WasiServices:\n${findings}")
endif()
