# SPDX-License-Identifier: Apache-2.0
#
# core-cpp-targets: ISOLINE_CORE_CPP_TARGET_ROWS (cmake/IsolineCoreCpp.cmake), the core:: targets an installed core-cpp
# must have, names every core:: target Isoline's build files link and no other. And the documented commands that unpack
# core-cpp's release name the pinned one (cmake/IsolineCoreCppPin.cmake).
#
#   cmake -DSOURCE_DIR=<isoline> -P tests/cmake/check-core-cpp-targets.cmake
#
# A target counts as linked where a target_link_libraries() of a CMakeLists.txt or a CMake module names it. Left out are
# the projects of their own beneath tests/cmake/ and tests/build-identity/, which define stand-ins.

cmake_minimum_required(VERSION 3.25)
if(NOT EXISTS "${SOURCE_DIR}/cmake/IsolineCoreCpp.cmake")
    message(FATAL_ERROR "check-core-cpp-targets: SOURCE_DIR ('${SOURCE_DIR}') is not Isoline's source tree")
endif()
include("${SOURCE_DIR}/cmake/IsolineCoreCpp.cmake")

set(listed "")
foreach(row IN LISTS ISOLINE_CORE_CPP_TARGET_ROWS)
    string(REGEX REPLACE "[|].*$" "" target "${row}")
    list(APPEND listed "${target}")
endforeach()

set(files "")
foreach(directory IN ITEMS benchmarks examples src tests)
    file(GLOB_RECURSE found "${SOURCE_DIR}/${directory}/CMakeLists.txt" "${SOURCE_DIR}/${directory}/*.cmake")
    list(APPEND files ${found})
endforeach()
file(GLOB found "${SOURCE_DIR}/cmake/*.cmake")
list(APPEND files ${found})
list(FILTER files EXCLUDE REGEX "/tests/(cmake|build-identity)/|/cmake/IsolineCoreCpp[.]cmake$")

set(linked "")
set(problems "")
foreach(file IN LISTS files)
    file(READ "${file}" text)
    string(REGEX REPLACE "(^|\n)[ \t]*#[^\n]*" "\\1" text "${text}")
    # The operands of target_link_libraries(), wherever the call wraps.
    string(REGEX MATCHALL "target_link_libraries[ \t\r\n]*[(][^)]*[)]" calls "${text}")
    foreach(call IN LISTS calls)
        string(REGEX REPLACE "#[^\n]*" "" call "${call}")
        string(REGEX MATCHALL "core::[a-z_]+" names "${call}")
        foreach(name IN LISTS names)
            list(APPEND linked "${name}")
            if(NOT name IN_LIST listed)
                file(RELATIVE_PATH path "${SOURCE_DIR}" "${file}")
                string(APPEND problems "\n  ${path} links ${name}, which has no row")
            endif()
        endforeach()
    endforeach()
endforeach()
foreach(target IN LISTS listed)
    if(NOT target IN_LIST linked)
        string(APPEND problems "\n  ${target} has a row, and no build file links it")
    endif()
endforeach()
if(problems)
    message(FATAL_ERROR "check-core-cpp-targets: ISOLINE_CORE_CPP_TARGET_ROWS (cmake/IsolineCoreCpp.cmake) is not what "
                        "the build links:${problems}")
endif()
foreach(path IN ITEMS docs/building.md docs/modules.md examples/website/commands/install.sh)
    file(READ "${SOURCE_DIR}/${path}" text)
    string(REGEX MATCHALL "core-cpp-v[0-9]+[.][0-9]+[.][0-9]+" releases "${text}")
    if(NOT releases)
        message(FATAL_ERROR "check-core-cpp-targets: ${path} names no core-cpp release to install")
    endif()
    list(REMOVE_DUPLICATES releases)
    if(NOT releases STREQUAL "core-cpp-v${ISOLINE_CORE_CPP_VERSION}")
        message(FATAL_ERROR "check-core-cpp-targets: ${path} names ${releases}, and the pin is "
                            "${ISOLINE_CORE_CPP_VERSION} (cmake/IsolineCoreCppPin.cmake)")
    endif()
endforeach()
list(LENGTH listed count)
message(STATUS "check-core-cpp-targets: ${count} targets, each linked and each with a row")
