# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineCompilePool.cmake, run in script mode:
#
#   cmake -DWORK_DIR=<dir> [-DGENERATOR=<g>] [-DMAKE_PROGRAM=<p>] -P tests/cmake/compile-pool_test.cmake
#
# - The decision: the heavy compiles at once for each machine, of the table below.
# - The table of heavy sources: every one is a file of src/isoline.
# - The build, where the generator is Ninja: in a project laid out as src/isoline, whose library and its twin of a
#   subdirectory compile the heavy sources, the build.ninja limits those and no other. It is only generated, and planned
#   by Ninja, which refuses a dependency on an object no rule makes: no compiler runs. The project says that its host is
#   Linux, so that the test runs on every system.
#
# It reports every case whose outcome differs.

cmake_minimum_required(VERSION 3.25)

set(root "${CMAKE_CURRENT_LIST_DIR}/../..")
cmake_path(NORMAL_PATH root)
set(module "${root}/cmake/IsolineCompilePool.cmake")
if(NOT WORK_DIR)
    message(FATAL_ERROR "compile-pool_test: WORK_DIR is not set")
endif()
include("${module}")

set(failures "")

# --- the decision --------------------------------------------------------------------------------

# <memory in MiB>=<compiles>: next to nothing, a self-hosted slot's 14 GiB, GitHub's runner (15.6 GiB), two compiles'
# worth in half the memory and just below it, 46 and 125 GiB.
foreach(row IN ITEMS 0=1 14336=1 15982=1 18799=1 18800=2 46990=4 128000=13)
    string(REPLACE "=" ";" row "${row}")
    list(GET row 0 memory)
    list(GET row 1 expected)
    isoline_heavy_compiles_at_once(${memory} compiles)
    if(NOT compiles EQUAL expected)
        string(APPEND failures "\n  ${memory} MiB: ${compiles} heavy compiles at once, expected ${expected}")
    endif()
endforeach()

# --- the table -----------------------------------------------------------------------------------

foreach(source IN LISTS ISOLINE_HEAVY_COMPILES)
    if(NOT EXISTS "${root}/src/isoline/${source}")
        string(APPEND failures "\n  ${source}: no file of src/isoline")
    endif()
endforeach()

# --- the build -----------------------------------------------------------------------------------

## @brief Sets @p result to the lines of the statement in @p ninja that builds @p object.
function(statementOf ninja object result)
    string(FIND "${ninja}" "\nbuild ${object}: " begin)
    set(statement "")
    if(NOT begin EQUAL -1)
        string(SUBSTRING "${ninja}" ${begin} -1 statement)
        string(FIND "${statement}" "\n\n" end)
        string(SUBSTRING "${statement}" 0 ${end} statement)
    endif()
    set(${result} "${statement}" PARENT_SCOPE)
endfunction()

## @brief Generates the project for a machine with @p memoryMib of memory, by a CMake that calls itself
## @p version (empty: its own), with the further arguments @p ARGN, and appends to `failures` unless both targets' heavy compiles are
## limited as @p expected: `pool <depth>`, `chain` or `none`.
function(expectBuild case memoryMib version expected)
    set(source "${WORK_DIR}/${case}")
    set(files Light.cpp ${ISOLINE_HEAVY_COMPILES})
    foreach(file IN LISTS files)
        file(WRITE "${source}/${file}" "")
    endforeach()
    set(setVersion "")
    if(version)
        set(setVersion "set(CMAKE_VERSION ${version})\n")
    endif()
    list(TRANSFORM files PREPEND "../" OUTPUT_VARIABLE twinFiles)
    list(JOIN files " " files)
    list(JOIN twinFiles " " twinFiles)
    file(WRITE "${source}/CMakeLists.txt"
         "cmake_minimum_required(VERSION 3.25)\n"
         "set(CMAKE_CXX_COMPILER_FORCED ON)\n"
         "project(pool LANGUAGES CXX)\n"
         "set(CMAKE_CXX_SCAN_FOR_MODULES OFF)\n"
         "set(CMAKE_HOST_SYSTEM_NAME Linux)\n"
         "${setVersion}"
         "include(\"${module}\")\n"
         "function(isoline_build_memory result)\n"
         "    set(\${result} ${memoryMib} PARENT_SCOPE)\n"
         "endfunction()\n"
         "isoline_apply_compile_pool()\n"
         "add_library(original STATIC ${files})\n"
         "isoline_pool_heavy_compiles(original \"\${CMAKE_CURRENT_SOURCE_DIR}\")\n"
         "file(WRITE \"\${CMAKE_BINARY_DIR}/extension.txt\" \"\${CMAKE_CXX_OUTPUT_EXTENSION}\")\n"
         "add_subdirectory(c)\n")
    file(WRITE "${source}/c/CMakeLists.txt"
         "add_library(twin STATIC ${twinFiles})\n"
         "isoline_pool_heavy_compiles(twin \"\${PROJECT_SOURCE_DIR}\")\n")
    set(arguments -G "${GENERATOR}" "-DCMAKE_CXX_COMPILER=${CMAKE_COMMAND}")
    if(MAKE_PROGRAM)
        list(APPEND arguments "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -S "${source}" -B "${source}/build" ${arguments} ${ARGN}
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT status EQUAL 0)
        set(failures "${failures}\n  ${case}: not configured\n${output}" PARENT_SCOPE)
        return()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${source}/build" -- -n
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT status EQUAL 0)
        string(APPEND failures "\n  ${case}: Ninja refuses the build\n${output}")
    endif()

    file(READ "${source}/build/extension.txt" extension)
    file(READ "${source}/build/build.ninja" ninja)
    # One spelling on every system: Windows' generator writes paths with backslashes.
    string(REPLACE "\\" "/" ninja "${ninja}")
    string(REPLACE "\r" "" ninja "${ninja}")
    # The pools' declarations are in a file of their own.
    file(READ "${source}/build/CMakeFiles/rules.ninja" rules)
    string(REPLACE "\r" "" rules "${rules}")
    set(depth "")
    if("${ninja}${rules}" MATCHES "\npool isoline_heavy_compile\n  depth = ([0-9]+)")
        set(depth ${CMAKE_MATCH_1})
    endif()
    # The twin's chain goes on from the original's.
    set(previous "")
    foreach(prefix IN ITEMS "CMakeFiles/original.dir/" "c/CMakeFiles/twin.dir/__/")
        foreach(file IN ITEMS Light.cpp ${ISOLINE_HEAVY_COMPILES})
            statementOf("${ninja}" "${prefix}${file}${extension}" statement)
            set(actual none)
            if(statement MATCHES "\n  pool = isoline_heavy_compile(\n|$)")
                set(actual "pool ${depth}")
            elseif(previous)
                string(FIND "${statement}" "${previous}" position)
                if(NOT position EQUAL -1)
                    set(actual chain)
                endif()
            endif()
            set(wanted "${expected}")
            if(file STREQUAL "Light.cpp" OR (expected STREQUAL "chain" AND NOT previous))
                set(wanted none)
            endif()
            if(NOT statement OR NOT actual STREQUAL wanted)
                string(APPEND failures "\n  ${case}: ${prefix}${file}: ${actual}, expected ${wanted}\n${statement}")
            endif()
            if(NOT file STREQUAL "Light.cpp")
                set(previous "${prefix}${file}${extension}")
            endif()
        endforeach()
    endforeach()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

if(GENERATOR STREQUAL "Ninja")
    file(REMOVE_RECURSE "${WORK_DIR}")
    # A CMake without a source file's pool: the runner images'.
    expectBuild(chain 14336 3.31.6 chain)
    expectBuild(no-chain-of-four 46990 3.31.6 none)
    expectBuild(callers-pool 14336 "" none -DCMAKE_JOB_POOLS=own=3 -DCMAKE_JOB_POOL_COMPILE=own)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.2)
        expectBuild(pool 14336 "" "pool 1")
        expectBuild(pool-of-four 46990 "" "pool 4")
    else()
        expectBuild(own-chain 14336 "" chain)
    endif()
endif()

if(NOT failures STREQUAL "")
    message(FATAL_ERROR "compile-pool_test:${failures}")
endif()
message(STATUS "compile-pool_test: passed")
