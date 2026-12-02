# SPDX-License-Identifier: Apache-2.0
#
# Runs a command and checks how it ended: its exit status, and what it wrote to each stream.
#
#   cmake "-DCOMMAND=<program;argument;...>" -DEXIT=<status> [-DSTDOUT=<regex>] [-DSTDERR=<regex>]
#         [-DEMULATOR=<program|argument|...>] -P ExpectRun.cmake
#
# EMULATOR is a cross build's emulator (qemu, wine: the program's CROSSCOMPILING_EMULATOR), its items separated
# by |; the program runs under it. CTest prefixes a test's own command with it, but this script is that
# command, so it must prefix the program itself.
#
# Each regex must match its stream's whole text somewhere (anchor it with ^ and $ to match all of it); a
# stream without one is not checked. Unlike PASS_REGULAR_EXPRESSION, which ignores the exit status and joins
# the streams, this tells a failure from a success and stdout from stderr.

cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS COMMAND EXIT)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "ExpectRun: -D${required}=... is required")
    endif()
endforeach()

string(REPLACE "|" ";" emulator "${EMULATOR}")
execute_process(COMMAND ${emulator} ${COMMAND} RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)

# Windows writes a line end as CR LF in text mode; the regexes speak of LF alone.
string(REPLACE "\r\n" "\n" stdout "${stdout}")
string(REPLACE "\r\n" "\n" stderr "${stderr}")

set(failures "")
if(NOT status STREQUAL EXIT)
    list(APPEND failures "it exited with ${status}, not ${EXIT}")
endif()
foreach(stream IN ITEMS STDOUT STDERR)
    string(TOLOWER "${stream}" text)
    if(DEFINED ${stream} AND NOT "${${text}}" MATCHES "${${stream}}")
        list(APPEND failures "its ${text} does not match '${${stream}}'")
    endif()
endforeach()
if(failures)
    list(JOIN failures "\n  " listed)
    message(FATAL_ERROR "ExpectRun: ${COMMAND}:\n  ${listed}\n--- stdout:\n${stdout}--- stderr:\n${stderr}")
endif()
