# SPDX-License-Identifier: Apache-2.0
#
# install-control-flow-marked: on Linux x86-64 and arm64, every object of every installed library carries the
# architecture's marking in its GNU property note, IBT and SHSTK (X86Cet) or BTI and PAC (Arm64BranchProtection)
# (ISOLINE_CONTROL_FLOW_MARKING, cmake/IsolineOptions.cmake), read with `readelf -n`: an archive's every member, a
# shared library itself. One unmarked object would leave the consumer's binary unmarked, and its process without
# a shadow stack or its landing pads unenforced.
#
#   cmake -DBUILD_DIR=<build> -DPREFIX=<scratch prefix> -DCOMPONENTS=<component|...> -DREADELF=<readelf>
#         -DMARKING=<X86Cet|Arm64BranchProtection> [-DCONFIG=<configuration>] [-DUNMARKED_BY_TOOLCHAIN=<reason>]
#         -P tests/cmake/check-control-flow-marked.cmake

cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineControlFlowNotes.cmake")

# A toolchain whose own objects are unmarked leaves every library it links unmarked: the build marked nothing
# (cmake/IsolineOptions.cmake), and this is a skip that names why, not a pass.
if(UNMARKED_BY_TOOLCHAIN)
    message(STATUS "check-control-flow-marked: ${UNMARKED_BY_TOOLCHAIN}")
    return()
endif()

foreach(required IN ITEMS BUILD_DIR PREFIX COMPONENTS READELF MARKING)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "check-control-flow-marked: -D${required}=... is required")
    endif()
endforeach()
set(configArgs "")
if(CONFIG)
    set(configArgs --config "${CONFIG}")
endif()

file(REMOVE_RECURSE "${PREFIX}")
string(REPLACE "|" ";" components "${COMPONENTS}")
foreach(component IN LISTS components)
    execute_process(COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --prefix "${PREFIX}" --component "${component}"
                            ${configArgs}
                    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "check-control-flow-marked: installing component ${component} failed (exit ${status}):\n${out}\n${err}")
    endif()
endforeach()

file(GLOB_RECURSE candidates LIST_DIRECTORIES false "${PREFIX}/*.a" "${PREFIX}/*.so" "${PREFIX}/*.so.*")
set(libraries "")
foreach(candidate IN LISTS candidates)
    if(NOT IS_SYMLINK "${candidate}")
        list(APPEND libraries "${candidate}")
    endif()
endforeach()
if(NOT libraries)
    message(FATAL_ERROR "check-control-flow-marked: ${PREFIX} holds no installed library")
endif()

set(unmarked "")
set(objectCount 0)
foreach(library IN LISTS libraries)
    isoline_unmarked_objects(${MARKING} "${READELF}" "${library}" libraryUnmarked libraryObjects)
    list(APPEND unmarked ${libraryUnmarked})
    math(EXPR objectCount "${objectCount} + ${libraryObjects}")
endforeach()
if(objectCount EQUAL 0)
    message(FATAL_ERROR "check-control-flow-marked: the installed libraries hold no object")
endif()
if(unmarked)
    list(JOIN unmarked "\n  " unmarkedLines)
    isoline_marking_row(${MARKING} row)
    message(FATAL_ERROR "check-control-flow-marked: installed objects lack one of ${rowFeatures} in their GNU "
                        "property note (${rowFlag}, ISOLINE_CONTROL_FLOW_MARKING):\n  ${unmarkedLines}")
endif()
list(LENGTH libraries libraryCount)
# Every library of the build, a copy: nothing consumes it. A failed check leaves it, to look at.
file(REMOVE_RECURSE "${PREFIX}")
isoline_marking_row(${MARKING} row)
list(JOIN rowFeatures " and " featureText)
message(STATUS "check-control-flow-marked: ${objectCount} objects of ${libraryCount} installed libraries are all "
               "marked ${featureText}")
