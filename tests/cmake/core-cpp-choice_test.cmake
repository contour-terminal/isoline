# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineCoreCpp.cmake, run in script mode:
#
#   cmake -DWORK_DIR=<dir> [-DGENERATOR=<g>] [-DMAKE_PROGRAM=<p>] -P tests/cmake/core-cpp-choice_test.cmake
#
# - The choice: each row of the table below configures a project of its own (no language, so no compiler) against a
#   fake core-cpp package, and must end with the choice, or the refusal, the row names. A package that is passed over
#   must leave no core:: target behind.
# - The fetch, from a file:// URL: a good archive, another digest, an archive whose own check fails, one kept from
#   an earlier fetch, and a tree that has its copy, the last two without a download.
#
# It reports every case whose outcome differs.

cmake_minimum_required(VERSION 3.25)

set(module "${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineCoreCpp.cmake")
cmake_path(NORMAL_PATH module)

if(DEFINED FETCH_URL)
    # One fetch in a child process, because a refused one ends it.
    set(ISOLINE_DOWNLOAD_RETRY_DELAYS "")
    include("${module}")
    isoline_fetch_core_cpp(1.2.3 "${FETCH_SHA256}" "${FETCH_URL}" "${FETCH_ROOT}" "${FETCH_CACHE}" source)
    if(NOT EXISTS "${source}/src/core/Marker.hpp")
        message(FATAL_ERROR "the fetch returned ${source}, which holds no src/core/Marker.hpp")
    endif()
    message(STATUS "fetched: ${source}")
    return()
endif()

if(NOT WORK_DIR)
    message(FATAL_ERROR "core-cpp-choice_test: WORK_DIR is not set")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
include("${module}")
include(CMakePackageConfigHelpers)

set(failures "")
set(caseCount 0)
string(REPLACE "." ";" pin "${ISOLINE_CORE_CPP_VERSION}")
list(GET pin 0 major)
list(GET pin 1 minor)
list(GET pin 2 patch)
math(EXPR nextMinor "${minor} + 1")
math(EXPR previousMinor "${minor} - 1")
math(EXPR nextPatch "${patch} + 1")

# --- the choice ----------------------------------------------------------------------------------

## @brief Writes a fake core-cpp package into @p prefix, by the words of @p traits: `version=<x.y.z>` (default the
## pinned one), `without=<target>`, `shared`, `no-manifest`, `no-config-header`, `position-dependent`, `missing-dependency`.
function(fakePackage prefix traits)
    set(package "${prefix}/lib/cmake/core-cpp")
    set(version "${ISOLINE_CORE_CPP_VERSION}")
    set(without "")
    foreach(trait IN LISTS traits)
        if(trait MATCHES "^version=(.+)$")
            set(version "${CMAKE_MATCH_1}")
        elseif(trait MATCHES "^without=(.+)$")
            set(without "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    set(type STATIC)
    if("shared" IN_LIST traits)
        set(type SHARED)
    endif()
    set(independent TRUE)
    if("position-dependent" IN_LIST traits)
        set(independent FALSE)
    endif()
    set(text "")
    if("missing-dependency" IN_LIST traits)
        string(APPEND text "include(CMakeFindDependencyMacro)\nfind_dependency(isoline-no-such-package CONFIG)\n")
    endif()
    foreach(row IN LISTS ISOLINE_CORE_CPP_TARGET_ROWS)
        string(REGEX REPLACE "[|].*$" "" target "${row}")
        if(NOT target STREQUAL without)
            string(APPEND text "add_library(${target} ${type} IMPORTED)\n")
        endif()
    endforeach()
    string(APPEND text
        "set_target_properties(core::base PROPERTIES INTERFACE_INCLUDE_DIRECTORIES \"${prefix}/include\")\n"
        "set(core-cpp_POSITION_INDEPENDENT_CODE ${independent})\n")
    if(NOT "no-manifest" IN_LIST traits)
        string(APPEND text "set(core-cpp_MANIFEST \"\${CMAKE_CURRENT_LIST_DIR}/MANIFEST\")\n")
        file(WRITE "${package}/MANIFEST" "# a fake one\n")
    endif()
    if(NOT "no-config-header" IN_LIST traits)
        file(WRITE "${prefix}/include/core/Config.hpp" "#pragma once\n")
    endif()
    file(WRITE "${package}/core-cppConfig.cmake" "${text}")
    write_basic_package_version_file("${package}/core-cppConfigVersion.cmake" VERSION "${version}"
                                     COMPATIBILITY SameMinorVersion ARCH_INDEPENDENT)
endfunction()

# The project every case configures: what cmake/IsolineDependencies.cmake asks, and the answer, printed.
set(project "${WORK_DIR}/project")
file(WRITE "${project}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.25)
project(core-cpp-choice LANGUAGES NONE)
include("${MODULE}")
isoline_choose_core_cpp(choice note)
if(TARGET core::base)
    message(FATAL_ERROR "a core::base is left behind")
endif()
message(STATUS "choice: ${choice} (${note})")
]=])

set(generatorArguments "")
if(GENERATOR)
    list(APPEND generatorArguments -G "${GENERATOR}")
endif()
if(NOT MAKE_PROGRAM AND GENERATOR MATCHES "Ninja")
    # The projects below search no system path for it.
    find_program(MAKE_PROGRAM NAMES ninja ninja-build REQUIRED)
endif()
if(MAKE_PROGRAM)
    list(APPEND generatorArguments "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
endif()

## @brief Configures the project against a package with @p traits (`none`: no package at all) and @p arguments, and
## records a failure unless it ends in @p outcome (`installed`, `fetch`, `source`, or `refused` for a configure error)
## and says @p words.
function(chooses name traits arguments outcome words)
    set(prefix "${WORK_DIR}/${name}/prefix")
    file(MAKE_DIRECTORY "${prefix}")
    if(NOT traits STREQUAL "none")
        fakePackage("${prefix}" "${traits}")
    endif()
    # A core-cpp installed on this machine is none of the test's.
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -S "${project}" -B "${WORK_DIR}/${name}/build" ${generatorArguments}
                "-DMODULE=${module}" "-DCMAKE_PREFIX_PATH=${prefix}" -DCMAKE_FIND_USE_CMAKE_SYSTEM_PATH=OFF
                -DCMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH=OFF -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF
                -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF ${arguments}
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    string(REGEX REPLACE "[ \t\r\n]+" " " output "${output}")
    math(EXPR count "${caseCount} + 1")
    set(caseCount ${count} PARENT_SCOPE)
    set(actual refused)
    if(status EQUAL 0 AND output MATCHES "choice: ([a-z]+) ")
        set(actual "${CMAKE_MATCH_1}")
    endif()
    string(FIND "${output}" "${words}" at)
    if(at EQUAL -1 OR NOT actual STREQUAL outcome)
        set(failures "${failures}\n  ${name}: wanted ${outcome} ('${words}'), got ${actual} (exit ${status}): ${output}"
            PARENT_SCOPE)
    endif()
endfunction()

# What makes a package unsuitable: name|traits (,-separated)|options (,-separated)|reason. Every row is asked twice:
# `auto` fetches and says why, and `system` refuses with the same words.
set(series "${major}.${minor}")
set(unsuitableRows
    "none-installed|none||none installed"
    "next-minor|version=${major}.${nextMinor}.0||installed ${major}.${nextMinor}.0 passed over: needs ${ISOLINE_CORE_CPP_VERSION} or a newer ${series}"
    "no-text|without=core::text||passed over: it has no core::text"
    "no-tls|without=core::net_tls|-DISOLINE_WITH_TLS=ON|passed over: it has no core::net_tls"
    "no-testing|without=core::testing|-DISOLINE_TESTING=ON|passed over: it has no core::testing"
    "shared|shared||passed over: its core::base is a shared library"
    "no-manifest|no-manifest||passed over: it has no MANIFEST"
    "no-config-header|no-config-header||passed over: it has no core/Config.hpp"
    "missing-dependency|missing-dependency||isoline-no-such-package")
if(minor GREATER 0)
    list(APPEND unsuitableRows
        "previous-minor|version=${major}.${previousMinor}.9||needs ${ISOLINE_CORE_CPP_VERSION} or a newer ${series}")
endif()
if(patch GREATER 0)
    list(APPEND unsuitableRows
        "older-patch|version=${series}.0||needs ${ISOLINE_CORE_CPP_VERSION} or a newer ${series}")
endif()
# On ELF alone a shared library asks for position-independent code. This test runs on the host, whose object format is
# also that of the project it configures.
set(positionDependent "passed over: its libraries are not position-independent")
if(NOT CMAKE_HOST_APPLE AND NOT CMAKE_HOST_WIN32)
    list(APPEND unsuitableRows "position-dependent|position-dependent|-DISOLINE_C_API=ON|${positionDependent}")
else()
    chooses(position-dependent-elsewhere position-dependent "-DISOLINE_CORE_CPP=auto;-DISOLINE_C_API=ON" installed "")
endif()
foreach(row IN LISTS unsuitableRows)
    string(REPLACE "|" ";" row "${row}")
    list(GET row 0 name)
    list(GET row 1 traits)
    list(GET row 2 options)
    list(GET row 3 reason)
    string(REPLACE "," ";" traits "${traits}")
    string(REPLACE "," ";" options "${options}")
    chooses("${name}-auto" "${traits}" "-DISOLINE_CORE_CPP=auto;${options}" fetch "${reason}")
    chooses("${name}-system" "${traits}" "-DISOLINE_CORE_CPP=system;${options}" refused "${reason}")
endforeach()

foreach(mode IN ITEMS auto system)
    chooses("suitable-${mode}" "" "-DISOLINE_CORE_CPP=${mode};-DISOLINE_C_API=ON;-DISOLINE_TESTING=ON" installed "")
    chooses("newer-patch-${mode}" "version=${series}.${nextPatch}" "-DISOLINE_CORE_CPP=${mode}" installed "")
    # What the configuration does not link is not asked for.
    chooses("no-tls-unused-${mode}" "without=core::net_tls" "-DISOLINE_CORE_CPP=${mode}" installed "")
    chooses("no-text-binary-only-${mode}" "without=core::text" "-DISOLINE_CORE_CPP=${mode};-DISOLINE_BINARY_ONLY=ON"
            installed "")
    chooses("position-dependent-no-c-api-${mode}" position-dependent "-DISOLINE_CORE_CPP=${mode}" installed "")
endforeach()
chooses(fetch-ignores-installed "" -DISOLINE_CORE_CPP=fetch fetch "choice: fetch ()")
chooses(unknown-mode "" -DISOLINE_CORE_CPP=vendored refused "must be auto, system or fetch")

# An instrumented build compiles core-cpp itself.
foreach(instrumentation IN ITEMS ISOLINE_SANITIZE=address ISOLINE_SANITIZE=thread ISOLINE_FUZZING=ON)
    string(MAKE_C_IDENTIFIER "${instrumentation}" name)
    chooses("${name}-auto" "" "-DISOLINE_CORE_CPP=auto;-D${instrumentation}" fetch "instruments core-cpp too")
    chooses("${name}-system" "" "-DISOLINE_CORE_CPP=system;-D${instrumentation}" refused "is not instrumented")
endforeach()

# A source tree overrides the choice, whatever it is.
file(WRITE "${WORK_DIR}/checkout/cmake/CoreCppModules.cmake" "")
foreach(mode IN ITEMS auto system fetch)
    chooses("source-${mode}" "" "-DISOLINE_CORE_CPP=${mode};-DISOLINE_CORE_CPP_SOURCE_DIR=${WORK_DIR}/checkout" source "")
endforeach()
chooses(source-elsewhere "" "-DISOLINE_CORE_CPP=auto;-DISOLINE_CORE_CPP_SOURCE_DIR=${WORK_DIR}/project" refused "is no core-cpp source tree")

# --- the fetch -----------------------------------------------------------------------------------

## @brief Makes the archive @p outVar names, of a tree whose own check ends with @p checkStatement.
function(fakeArchive name checkStatement outVar)
    set(tree "${WORK_DIR}/archives/${name}/core-cpp-v1.2.3")
    file(WRITE "${tree}/src/core/Marker.hpp" "#pragma once\n")
    file(WRITE "${tree}/cmake/CoreCppVendor.cmake" "${checkStatement}\n")
    set(archive "${WORK_DIR}/archives/${name}.tar.gz")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar czf "${archive}" core-cpp-v1.2.3
                    WORKING_DIRECTORY "${WORK_DIR}/archives/${name}" COMMAND_ERROR_IS_FATAL ANY)
    set(${outVar} "${archive}" PARENT_SCOPE)
endfunction()

## @brief Fetches @p url with the digest @p sha256 beneath @p root, keeping archives in @p cache, and records a failure
## unless it succeeds exactly if @p outcome is `fetched`, and says @p words.
function(fetches name url sha256 root cache outcome words)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DFETCH_URL=${url}" "-DFETCH_SHA256=${sha256}" "-DFETCH_ROOT=${root}"
                            "-DFETCH_CACHE=${cache}" -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    string(REGEX REPLACE "[ \t\r\n]+" " " output "${output}")
    math(EXPR count "${caseCount} + 1")
    set(caseCount ${count} PARENT_SCOPE)
    set(actual refused)
    if(status EQUAL 0)
        set(actual fetched)
    endif()
    string(FIND "${output}" "${words}" at)
    if(at EQUAL -1 OR NOT actual STREQUAL outcome)
        set(failures "${failures}\n  fetch ${name}: wanted ${outcome} ('${words}'), got ${actual}: ${output}" PARENT_SCOPE)
    endif()
endfunction()

fakeArchive(good "message(STATUS checked)" good)
fakeArchive(damaged "message(FATAL_ERROR \"a file differs\")" damaged)
file(SHA256 "${good}" goodHash)
file(SHA256 "${damaged}" damagedHash)
string(REPEAT "0" 64 otherHash)
# file:// and a path: three slashes before a drive letter, two before a leading slash.
set(scheme "file://")
if(NOT WORK_DIR MATCHES "^/")
    set(scheme "file:///")
endif()
set(nowhere "${scheme}${WORK_DIR}/nowhere.tar.gz")

fetches(good "${scheme}${good}" "${goodHash}" "${WORK_DIR}/fetch-good" "${WORK_DIR}/kept" fetched "fetched: ")
fetches(again-without-a-download "${nowhere}" "${goodHash}" "${WORK_DIR}/fetch-good" "" fetched "fetched: ")
fetches(from-the-kept-archive "${nowhere}" "${goodHash}" "${WORK_DIR}/fetch-kept" "${WORK_DIR}/kept" fetched "fetched: ")
fetches(another-digest "${scheme}${good}" "${otherHash}" "${WORK_DIR}/fetch-other" "${WORK_DIR}/kept-other" refused
        "SHA256 mismatch")
fetches(damaged "${scheme}${damaged}" "${damagedHash}" "${WORK_DIR}/fetch-damaged" "" refused
        "does not match its own MANIFEST")
# Refused again the next time, not taken for the tree of an earlier success.
fetches(damaged-again "${nowhere}" "${damagedHash}" "${WORK_DIR}/fetch-damaged" "" refused
        "does not match its own MANIFEST")
# The three ways out.
foreach(words IN ITEMS "Install core-cpp 1.2.3" CPM_SOURCE_CACHE ISOLINE_CORE_CPP_SOURCE_DIR)
    fetches("unreachable: ${words}" "${nowhere}" "${goodHash}" "${WORK_DIR}/fetch-nowhere" "" refused "${words}")
endforeach()
# Another pin of the same version replaces the tree.
fetches(replaced "${scheme}${damaged}" "${damagedHash}" "${WORK_DIR}/fetch-good" "" refused "does not match its own MANIFEST")
if(EXISTS "${WORK_DIR}/fetch-other/core-cpp-v1.2.3" OR EXISTS "${WORK_DIR}/kept-other/core-cpp-v1.2.3-vendor.tar.gz"
   OR EXISTS "${WORK_DIR}/fetch-damaged/core-cpp-v1.2.3")
    string(APPEND failures "\n  a refused fetch left its tree or kept its archive")
endif()

if(failures)
    message(FATAL_ERROR "core-cpp-choice_test: ${caseCount} case(s), of which these went wrong:${failures}")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
message(STATUS "core-cpp-choice_test: all ${caseCount} cases passed")
