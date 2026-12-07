# SPDX-License-Identifier: Apache-2.0
#
# clang-tidy-selection: cmake/IsolineClangTidy.cmake's names and refusals, row by row.
#
#   cmake -P tests/cmake/clang-tidy-selection_test.cmake
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineClangTidy.cmake")

set(failures "")

# compiler id|compiler version|expected names, comma-separated
set(nameRows
    "Clang|22.1.8|clang-tidy-22,clang-tidy"
    "Clang|19.1.0|clang-tidy-19,clang-tidy"
    "GNU|16.2.1|clang-tidy"
    "AppleClang|17.0.0|clang-tidy"
    "MSVC|19.44.35207|clang-tidy")
foreach(row IN LISTS nameRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 compilerId)
    list(GET fields 1 version)
    list(GET fields 2 expected)
    string(REPLACE "," ";" expected "${expected}")
    isoline_clang_tidy_names(COMPILER_ID "${compilerId}" VERSION "${version}" OUT names)
    if(NOT names STREQUAL expected)
        string(APPEND failures "\n  names for ${compilerId} ${version}: '${names}', expected '${expected}'")
    endif()
endforeach()

# compiler id|compiler version|`clang-tidy --version` output|a word the refusal must hold, or - for accepted
set(refusalRows
    "Clang|22.1.8|Ubuntu LLVM version 22.1.8|-"
    "Clang|22.1.8|LLVM version 23.0.0git|-"
    "Clang|22.1.8|Ubuntu LLVM version 18.1.3|older than Clang 22.1.8"
    "Clang|22.1.8|LLVM version 20.1.8|install clang-tidy-22"
    "Clang|22.1.8|clang-tidy, no version|printed no 'LLVM version'"
    "GNU|16.2.1|Ubuntu LLVM version 18.1.3|-"
    "AppleClang|17.0.0|Homebrew LLVM version 21.1.0|-")
foreach(row IN LISTS refusalRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 compilerId)
    list(GET fields 1 version)
    list(GET fields 2 tidyOutput)
    list(GET fields 3 expected)
    isoline_clang_tidy_refusal(COMPILER_ID "${compilerId}" VERSION "${version}" TIDY_VERSION_OUTPUT "${tidyOutput}"
                               OUT_REASON reason)
    if(expected STREQUAL "-")
        if(NOT reason STREQUAL "")
            string(APPEND failures "\n  ${compilerId} ${version} with '${tidyOutput}': refused ('${reason}')")
        endif()
    else()
        string(FIND "${reason}" "${expected}" position)
        if(position EQUAL -1)
            string(APPEND failures "\n  ${compilerId} ${version} with '${tidyOutput}': reason '${reason}', expected "
                                   "one naming '${expected}'")
        endif()
    endif()
endforeach()

if(failures)
    message(FATAL_ERROR "clang-tidy-selection:${failures}")
endif()
message(STATUS "clang-tidy-selection: every row holds")
