# SPDX-License-Identifier: Apache-2.0

# Runs the spec runner twice, in two processes, through sealed objects under the fixed test key, and fails unless
# both printed the same SHA-256 for every object (P8 D9: an object is a function of its module, its engine's
# identity and its key, never of the heap or the address space it was made in). Each run writes its objects to a
# directory of its own, which the other never sees.
# Takes RUNNER, EMULATOR (empty on a native build), SCRIPT_DIRECTORIES (a ;-list of <dir>), FEATURES and WORK (a
# scratch directory).
cmake_minimum_required(VERSION 3.25)

foreach(run IN ITEMS first second)
    set(output_${run} "")
    foreach(script IN LISTS SCRIPT_DIRECTORIES)
        execute_process(COMMAND ${EMULATOR} "${RUNNER}" "${script}" 0 --features ${FEATURES} --engine compiled
                                --via-object alternate --write-objects "${WORK}/${run}"
                        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
        if(NOT status EQUAL 0)
            message(FATAL_ERROR "the ${run} run of ${script} failed (${status}):\n${output}\n${errors}")
        endif()
        string(REGEX MATCHALL "object\t[^\n]*" lines "${output}")
        list(APPEND output_${run} ${lines})
    endforeach()
endforeach()
if(output_first STREQUAL "")
    message(FATAL_ERROR "the runs printed no object digest")
endif()
if(NOT output_first STREQUAL output_second)
    message(FATAL_ERROR "two processes sealed different objects:\n${output_first}\n---\n${output_second}")
endif()
list(LENGTH output_first count)
message(STATUS "two processes, the same ${count} objects")
