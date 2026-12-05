# SPDX-License-Identifier: Apache-2.0
#
# Checks that the cases of a Catch2 binary a test spec selects, [.contract] by default, are exactly the
# expected ones: each is a ctest entry of its own, so a case without one would never run.
# Usage: cmake -DTEST_BINARY=<isoline_test> [-DTEST_EMULATOR=<command|argument|...>] [-DSPEC=<test spec>]
#        -DEXPECTED=<case,case,...> -P CheckContractRows.cmake
# TEST_EMULATOR is a cross build's emulator (qemu, wine), its items separated by |; empty for a native build.

cmake_minimum_required(VERSION 3.25)

string(REPLACE "|" ";" emulator "${TEST_EMULATOR}")
if(NOT DEFINED SPEC)
    set(SPEC "[.contract]")
endif()
execute_process(COMMAND ${emulator} "${TEST_BINARY}" "${SPEC}" --list-tests --verbosity quiet
                OUTPUT_VARIABLE listing
                RESULT_VARIABLE status)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "listing the ${SPEC} cases failed (${status}):\n${listing}")
endif()
string(REGEX REPLACE "\r?\n" ";" actual "${listing}")
list(TRANSFORM actual STRIP)
list(REMOVE_ITEM actual "")
list(SORT actual)
string(REPLACE "," ";" expected "${EXPECTED}")
list(SORT expected)
if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "the ${SPEC} cases and their rows in tests/CMakeLists.txt differ\n"
                        "  cases: ${actual}\n  rows:  ${expected}")
endif()
