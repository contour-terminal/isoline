# SPDX-License-Identifier: Apache-2.0
#
# install-cet-marked: on Linux x86-64, every object of every installed library carries Intel CET's marking,
# IBT and SHSTK in its GNU property note (ISOLINE_CET_MARKING, cmake/IsolineOptions.cmake), read with
# `readelf -n`: an archive's every member, a shared library itself. One unmarked object would leave the
# consumer's binary unmarked, and its process without a shadow stack.
#
#   cmake -DBUILD_DIR=<build> -DPREFIX=<scratch prefix> -DCOMPONENTS=<component|...> -DREADELF=<readelf>
#         [-DCONFIG=<configuration>] [-DUNMARKED_BY_TOOLCHAIN=<reason>] -P tests/cmake/check-cet-marked.cmake

cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineCetNotes.cmake")

# A toolchain whose own objects are unmarked leaves every library it links unmarked: the build marked nothing
# (cmake/IsolineOptions.cmake), and this is a skip that names why, not a pass.
if(UNMARKED_BY_TOOLCHAIN)
    message(STATUS "check-cet-marked: ${UNMARKED_BY_TOOLCHAIN}")
    return()
endif()

foreach(required IN ITEMS BUILD_DIR PREFIX COMPONENTS READELF)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "check-cet-marked: -D${required}=... is required")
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
        message(FATAL_ERROR "check-cet-marked: installing component ${component} failed (exit ${status}):\n${out}\n${err}")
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
    message(FATAL_ERROR "check-cet-marked: ${PREFIX} holds no installed library")
endif()

set(unmarked "")
set(objectCount 0)
foreach(library IN LISTS libraries)
    isoline_unmarked_cet_objects("${READELF}" "${library}" libraryUnmarked libraryObjects)
    list(APPEND unmarked ${libraryUnmarked})
    math(EXPR objectCount "${objectCount} + ${libraryObjects}")
endforeach()
if(objectCount EQUAL 0)
    message(FATAL_ERROR "check-cet-marked: the installed libraries hold no object")
endif()
if(unmarked)
    list(JOIN unmarked "\n  " unmarkedLines)
    message(FATAL_ERROR "check-cet-marked: installed objects lack IBT or SHSTK in their GNU property note "
                        "(-fcf-protection=full, ISOLINE_CET_MARKING):\n  ${unmarkedLines}")
endif()
list(LENGTH libraries libraryCount)
message(STATUS "check-cet-marked: ${objectCount} objects of ${libraryCount} installed libraries are all marked IBT and SHSTK")
