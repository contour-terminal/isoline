# SPDX-License-Identifier: Apache-2.0
#
# control-flow-note-reader: the note reader install-control-flow-marked and the configure-time toolchain probe
# rest on (cmake/IsolineControlFlowNotes.cmake), held for the build's MARKING to two libraries this test links:
# one compiled with the row's unmarked flag, which it must name unmarked, and one compiled with its marking flag,
# which it must find marked, unless the toolchain delivers no mark (UNMARKED_BY_TOOLCHAIN), when the probe must
# say so too. A reader that passed every object would let install-control-flow-marked pass an unmarked package.
# A missing readelf must probe as unmarked by toolchain, "no readelf". FLAGS carries a cross build's target,
# sysroot and linker.
#
#   cmake -DMARKING=<X86Cet|Arm64BranchProtection> -DCOMPILER=<c compiler> -DREADELF=<readelf> -DDIRECTORY=<scratch>
#         [-DFLAGS=<compiler flags>] [-DUNMARKED_BY_TOOLCHAIN=<reason>]
#         -P tests/cmake/check-control-flow-note-reader.cmake

cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS MARKING COMPILER READELF DIRECTORY)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "check-control-flow-note-reader: -D${required}=... is required")
    endif()
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineControlFlowNotes.cmake")
isoline_marking_row(${MARKING} row)
separate_arguments(flagList NATIVE_COMMAND "${FLAGS}")

file(REMOVE_RECURSE "${DIRECTORY}")
file(MAKE_DIRECTORY "${DIRECTORY}")
file(WRITE "${DIRECTORY}/unmarked.c" "int isolineUnmarked(int value) { return value - 1; }\n")
execute_process(COMMAND "${COMPILER}" ${flagList} ${rowUnmarkedFlag} -fPIC -shared "${DIRECTORY}/unmarked.c"
                        -o "${DIRECTORY}/libunmarked.so"
                RESULT_VARIABLE status ERROR_VARIABLE err)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "check-control-flow-note-reader: the unmarked library did not link (exit ${status}):\n${err}")
endif()
isoline_unmarked_objects(${MARKING} "${READELF}" "${DIRECTORY}/libunmarked.so" unmarked count)
if(NOT count EQUAL 1 OR NOT unmarked STREQUAL "${DIRECTORY}/libunmarked.so")
    message(FATAL_ERROR "check-control-flow-note-reader: a library compiled ${rowUnmarkedFlag} reads as marked "
                        "(objects ${count}, unmarked '${unmarked}')")
endif()

# A toolchain without a readelf (find_program's NOTFOUND, or nothing at all): marking off, visibly, never a
# configure error.
foreach(missing IN ITEMS "isolineReadelf-NOTFOUND" "" "${DIRECTORY}/no-such-readelf")
    isoline_probe_marking(${MARKING} "${COMPILER}" "${FLAGS}" "${missing}" "${DIRECTORY}/probe-no-readelf" outcome reason)
    if(NOT outcome STREQUAL "UnmarkedByToolchain" OR NOT reason MATCHES "^no readelf")
        message(FATAL_ERROR "check-control-flow-note-reader: a missing readelf ('${missing}') probes as ${outcome}: ${reason}")
    endif()
endforeach()

isoline_probe_marking(${MARKING} "${COMPILER}" "${FLAGS}" "${READELF}" "${DIRECTORY}/probe" outcome reason)
if(UNMARKED_BY_TOOLCHAIN)
    if(NOT outcome STREQUAL "UnmarkedByToolchain")
        message(FATAL_ERROR "check-control-flow-note-reader: the build found the toolchain unmarked, the probe now marked")
    endif()
    message(STATUS "check-control-flow-note-reader: the unmarked library is named; the marked one is not tested, "
                   "${UNMARKED_BY_TOOLCHAIN}")
    return()
endif()
if(NOT outcome STREQUAL "Marked")
    message(FATAL_ERROR "check-control-flow-note-reader: a library compiled ${rowFlag} reads as unmarked: ${reason}")
endif()
message(STATUS "check-control-flow-note-reader: the unmarked library is named, and the marked one passes")
