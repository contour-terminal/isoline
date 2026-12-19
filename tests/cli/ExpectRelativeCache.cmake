# SPDX-License-Identifier: Apache-2.0
#
# `isoline run` with a relative `--cache-dir`, as a process: the tool's composition root reads the working
# directory (main.cpp) and the verb resolves the directory below it, so that the first run makes the cache
# there. The second run must leave that one entry and say nothing; it cannot tell a hit from a recompile
# that replaces the entry (the unit test Run.secondRunHitsTheCache does), so the wiring proven here is the
# first run's, and the second shows the directory stays usable. The tool's per-user directories point into
# SCRATCH, so that the test never touches the user's own key or cache.
#
#   cmake -DISOLINE=<program> -DMODULE=<module.wat> -DSCRATCH=<directory> [-DEMULATOR=<program|argument|...>]
#         -P ExpectRelativeCache.cmake

cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS ISOLINE MODULE SCRATCH)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "ExpectRelativeCache: -D${required}=... is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}/home" "${SCRATCH}/work")
foreach(variable IN ITEMS HOME USERPROFILE XDG_CONFIG_HOME XDG_CACHE_HOME APPDATA LOCALAPPDATA)
    set(ENV{${variable}} "${SCRATCH}/home")
endforeach()
string(REPLACE "|" ";" emulator "${EMULATOR}")

function(run_tool expectedFiles)
    execute_process(COMMAND ${emulator} "${ISOLINE}" run "${MODULE}" --engine compiled --cache-dir cache
                            --invoke fib 10
                    WORKING_DIRECTORY "${SCRATCH}/work"
                    RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT status STREQUAL "0" OR NOT stdout STREQUAL "55\n" OR NOT stderr STREQUAL "")
        message(FATAL_ERROR "ExpectRelativeCache: exit ${status}\n--- stdout:\n${stdout}--- stderr:\n${stderr}")
    endif()
    file(GLOB_RECURSE entries "${SCRATCH}/work/cache/*.isoline")
    list(LENGTH entries count)
    if(NOT count EQUAL expectedFiles)
        message(FATAL_ERROR "ExpectRelativeCache: ${count} entries below ${SCRATCH}/work/cache, expected ${expectedFiles}")
    endif()
endfunction()

run_tool(1)
run_tool(1)
