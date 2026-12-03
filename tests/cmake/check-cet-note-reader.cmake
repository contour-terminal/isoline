# SPDX-License-Identifier: Apache-2.0
#
# cet-note-reader: the CET note reader install-cet-marked and the configure-time toolchain probe rest on
# (cmake/IsolineCetNotes.cmake), held to two libraries this test links: one compiled -fcf-protection=none, which
# it must name unmarked, and one compiled -fcf-protection=full, which it must find marked, unless the toolchain
# delivers no mark (UNMARKED_BY_TOOLCHAIN), when the probe must say so too. A reader that passed every object
# would let install-cet-marked pass an unmarked package. A missing readelf must probe as unmarked by toolchain,
# "no readelf".
#
#   cmake -DCOMPILER=<c compiler> -DREADELF=<readelf> -DDIRECTORY=<scratch> [-DUNMARKED_BY_TOOLCHAIN=<reason>]
#         -P tests/cmake/check-cet-note-reader.cmake

cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS COMPILER READELF DIRECTORY)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "check-cet-note-reader: -D${required}=... is required")
    endif()
endforeach()
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineCetNotes.cmake")

file(REMOVE_RECURSE "${DIRECTORY}")
file(MAKE_DIRECTORY "${DIRECTORY}")
file(WRITE "${DIRECTORY}/unmarked.c" "int isolineUnmarked(int value) { return value - 1; }\n")
execute_process(COMMAND "${COMPILER}" -fcf-protection=none -fPIC -shared "${DIRECTORY}/unmarked.c"
                        -o "${DIRECTORY}/libunmarked.so"
                RESULT_VARIABLE status ERROR_VARIABLE err)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "check-cet-note-reader: the unmarked library did not link (exit ${status}):\n${err}")
endif()
isoline_unmarked_cet_objects("${READELF}" "${DIRECTORY}/libunmarked.so" unmarked count)
if(NOT count EQUAL 1 OR NOT unmarked STREQUAL "${DIRECTORY}/libunmarked.so")
    message(FATAL_ERROR "check-cet-note-reader: a library compiled -fcf-protection=none reads as marked "
                        "(objects ${count}, unmarked '${unmarked}')")
endif()

# A toolchain without a readelf (find_program's NOTFOUND, or nothing at all): marking off, visibly, never a
# configure error.
foreach(missing IN ITEMS "isolineReadelf-NOTFOUND" "" "${DIRECTORY}/no-such-readelf")
    isoline_probe_cet_marking("${COMPILER}" "" "${missing}" "${DIRECTORY}/probe-no-readelf" outcome reason)
    if(NOT outcome STREQUAL "UnmarkedByToolchain" OR NOT reason MATCHES "^no readelf")
        message(FATAL_ERROR "check-cet-note-reader: a missing readelf ('${missing}') probes as ${outcome}: ${reason}")
    endif()
endforeach()

isoline_probe_cet_marking("${COMPILER}" "" "${READELF}" "${DIRECTORY}/probe" outcome reason)
if(UNMARKED_BY_TOOLCHAIN)
    if(NOT outcome STREQUAL "UnmarkedByToolchain")
        message(FATAL_ERROR "check-cet-note-reader: the build found the toolchain unmarked, the probe now marked")
    endif()
    message(STATUS "check-cet-note-reader: the unmarked library is named; the marked one is not tested, "
                   "${UNMARKED_BY_TOOLCHAIN}")
    return()
endif()
if(NOT outcome STREQUAL "Marked")
    message(FATAL_ERROR "check-cet-note-reader: a library compiled -fcf-protection=full reads as unmarked: ${reason}")
endif()
message(STATUS "check-cet-note-reader: the unmarked library is named, and the marked one passes")
