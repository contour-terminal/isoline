# SPDX-License-Identifier: Apache-2.0
#
# Runs a program and checks that it exits with 0 and prints exactly what a file holds, which a page of the website
# shows as its output.
#
#   cmake -DPROGRAM=<program> -DEXPECTED=<file> [-DEMULATOR=<program|argument|...>] -P CheckOutput.cmake
#
# Line ends alone are normalized: Windows writes CR LF in text mode.

cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS PROGRAM EXPECTED)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "CheckOutput: -D${required}=... is required")
    endif()
endforeach()

string(REPLACE "|" ";" emulator "${EMULATOR}")
execute_process(COMMAND ${emulator} "${PROGRAM}" RESULT_VARIABLE status OUTPUT_VARIABLE printed ERROR_VARIABLE errors)
file(READ "${EXPECTED}" expected)
string(REPLACE "\r\n" "\n" printed "${printed}")
string(REPLACE "\r\n" "\n" expected "${expected}")
if(NOT status EQUAL 0)
    message(FATAL_ERROR "CheckOutput: ${PROGRAM} exited with ${status}\n--- stderr:\n${errors}")
endif()
if(NOT printed STREQUAL expected)
    message(FATAL_ERROR "CheckOutput: ${PROGRAM} does not print what the website shows.\n"
                        "--- printed:\n${printed}--- ${EXPECTED}:\n${expected}")
endif()
