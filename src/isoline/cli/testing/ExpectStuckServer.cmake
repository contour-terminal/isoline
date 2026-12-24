# SPDX-License-Identifier: Apache-2.0
#
# Runs isoline_cli_stuck_server (StuckServer.cpp) and expects it to end by itself: with the session's exit code,
# 7, and the line it left in its output's buffer.
#
#   cmake -DPROGRAM=<program> [-DEMULATOR=<program|argument|...>] -P ExpectStuckServer.cmake

cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED PROGRAM)
    message(FATAL_ERROR "ExpectStuckServer: -DPROGRAM=... is required")
endif()
string(REPLACE "|" ";" emulator "${EMULATOR}")
execute_process(COMMAND ${emulator} "${PROGRAM}" TIMEOUT 60
                RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT status STREQUAL "7" OR NOT stdout STREQUAL "the session's last line")
    message(FATAL_ERROR "ExpectStuckServer: exit ${status}\n--- stdout:\n${stdout}\n--- stderr:\n${stderr}")
endif()
