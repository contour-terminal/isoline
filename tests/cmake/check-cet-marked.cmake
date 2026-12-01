# SPDX-License-Identifier: Apache-2.0
#
# install-cet-marked: on Linux x86-64, every object of every installed library carries Intel CET's marking,
# IBT and SHSTK in its GNU property note (ISOLINE_CET_MARKING, cmake/IsolineOptions.cmake), read with
# `readelf -n`: an archive's every member, a shared library itself. One unmarked object would leave the
# consumer's binary unmarked, and its process without a shadow stack.
#
#   cmake -DBUILD_DIR=<build> -DPREFIX=<scratch prefix> -DCOMPONENTS=<component|...> -DREADELF=<readelf>
#         [-DCONFIG=<configuration>] -P tests/cmake/check-cet-marked.cmake

cmake_minimum_required(VERSION 3.25)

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
    execute_process(COMMAND "${READELF}" -n --wide "${library}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE notes ERROR_VARIABLE err)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "check-cet-marked: ${READELF} -n ${library} failed (exit ${status}):\n${err}")
    endif()
    # An archive's notes come member by member, each after its own "File: <archive>(<member>)" line; a shared
    # library's, without one, are its own.
    string(REPLACE ";" "\\;" notes "${notes}")
    string(REPLACE "\n" ";" lines "${notes}")
    # Each object is judged when the next starts, and the last at the end: by position, not by name, since
    # an archive may hold two members of one name.
    set(object "")
    set(isMarked OFF)
    if(NOT notes MATCHES "(^|\n)File: ")
        set(object "${library}")
    endif()
    list(APPEND lines "File: <end>")
    foreach(line IN LISTS lines)
        if(line MATCHES "^File: (.*)$")
            if(NOT object STREQUAL "")
                math(EXPR objectCount "${objectCount} + 1")
                if(NOT isMarked)
                    list(APPEND unmarked "${object}")
                endif()
            endif()
            set(object "${CMAKE_MATCH_1}")
            set(isMarked OFF)
        elseif(line MATCHES "x86 feature: ([A-Z, ]*)")
            string(REPLACE ", " ";" features "${CMAKE_MATCH_1}")
            if("IBT" IN_LIST features AND "SHSTK" IN_LIST features)
                set(isMarked ON)
            endif()
        endif()
    endforeach()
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
