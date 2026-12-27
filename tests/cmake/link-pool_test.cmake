# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineLinkPool.cmake, run in script mode:
#
#   cmake -DWORK_DIR=<dir> [-DGENERATOR=<g>] [-DMAKE_PROGRAM=<p>] -P tests/cmake/link-pool_test.cmake
#
# - The decision: the memory a build may use under each limit, and the links at once for each machine, of the tables
#   below.
# - The pool, where the generator is Ninja and the host Linux: a project of its own (no language, so no compiler) gets
#   it, and one whose caller chose job pools keeps those.
#
# It reports every case whose outcome differs.

cmake_minimum_required(VERSION 3.25)

set(module "${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineLinkPool.cmake")
cmake_path(NORMAL_PATH module)
if(NOT WORK_DIR)
    message(FATAL_ERROR "link-pool_test: WORK_DIR is not set")
endif()
include("${module}")

set(failures "")

# --- the decision --------------------------------------------------------------------------------

# <memory in MiB>=<links>: next to nothing, a small machine, a self-hosted slot's 14 GiB, GitHub's runner (15.6 GiB),
# two links' worth, 24, 46, 48 and 125 GiB.
foreach(row IN ITEMS 0=1 7000=1 14336=1 15974=1 16400=2 24576=2 46990=2 49200=3 128000=7)
    string(REPLACE "=" ";" row "${row}")
    list(GET row 0 memory)
    list(GET row 1 expected)
    isoline_links_at_once(${memory} links)
    if(NOT links EQUAL expected)
        string(APPEND failures "\n  ${memory} MiB: ${links} links at once, expected ${expected}")
    endif()
endforeach()

# <limits in bytes, ","-separated>=<memory in MiB> on a machine with 46990 MiB: none, cgroup v2's "max", a slot's
# 14 GiB, cgroup v1's "unlimited", and the smaller of two.
foreach(row IN ITEMS =46990 max=46990 15032385536=14336 9223372036854771712=46990 max,15032385536=14336
                     17179869184,15032385536=14336)
    string(REGEX MATCH "^(.*)=([0-9]+)$" matched "${row}")
    set(expected ${CMAKE_MATCH_2})
    string(REPLACE "," ";" limits "${CMAKE_MATCH_1}")
    isoline_memory_within(46990 memory ${limits})
    if(NOT memory EQUAL expected)
        string(APPEND failures "\n  limits '${limits}': ${memory} MiB, expected ${expected}")
    endif()
endforeach()

# --- the pool ------------------------------------------------------------------------------------

## @brief Configures a project that applies the pool, with the further arguments @p ARGN, and appends to `failures`
## unless its job pools and its link pool, `<pools>|<link pool>`, match @p expected.
function(expectPool case expected)
    set(source "${WORK_DIR}/${case}")
    file(WRITE "${source}/CMakeLists.txt"
         "cmake_minimum_required(VERSION 3.25)\n"
         "project(pool LANGUAGES NONE)\n"
         "include(\"${module}\")\n"
         "isoline_apply_link_pool()\n"
         "get_property(pools GLOBAL PROPERTY JOB_POOLS)\n"
         "file(WRITE \"\${CMAKE_BINARY_DIR}/pools.txt\" \"\${pools}|\${CMAKE_JOB_POOL_LINK}\")\n")
    set(arguments -G "${GENERATOR}")
    if(MAKE_PROGRAM)
        list(APPEND arguments "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${source}" -B "${source}/build" ${arguments} ${ARGN}
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    set(pools "")
    if(status EQUAL 0)
        file(READ "${source}/build/pools.txt" pools)
    endif()
    if(NOT status EQUAL 0 OR NOT pools MATCHES "${expected}")
        set(failures "${failures}\n  ${case}: '${pools}', expected ${expected}\n${output}" PARENT_SCOPE)
    endif()
endfunction()

if(GENERATOR MATCHES "Ninja" AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    file(REMOVE_RECURSE "${WORK_DIR}")
    expectPool(default "^isoline_link=[1-9][0-9]*\\|isoline_link$")
    expectPool(callers-pools "^\\|own$" -DCMAKE_JOB_POOLS=own=3 -DCMAKE_JOB_POOL_LINK=own)
    # A self-hosted runner slot's 14 GiB (.github/runner/host/isoline-runner-supervise): one link, on any machine.
    set(ENV{ISOLINE_MEMORY_LIMIT_BYTES} 15032385536)
    expectPool(slot-limit "^isoline_link=1\\|isoline_link$")
    unset(ENV{ISOLINE_MEMORY_LIMIT_BYTES})
endif()

if(NOT failures STREQUAL "")
    message(FATAL_ERROR "link-pool_test:${failures}")
endif()
message(STATUS "link-pool_test: passed")
