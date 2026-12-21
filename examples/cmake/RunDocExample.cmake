# SPDX-License-Identifier: Apache-2.0
#
# Runs one documentation example as a reader would, and holds it to what the pages show of it
# (isoline_add_doc_example(), IsolineDocExamples.cmake).
#
#   cmake -DPROGRAM=<program> -DEXPECTED=<file> -DWORK=<directory>
#         [-DEXPECTED_STDERR=<file>] [-DEXIT=<status>] [-DDATA=<file|file|...>] [-DARGS=<argument|argument|...>]
#         [-DEMULATOR=<program|argument|...>] -P RunDocExample.cmake
#
# The program runs in WORK, emptied first and then given a copy of each DATA file and nothing else, so that an example
# that reads a file it does not declare fails here rather than on a reader's machine. It must exit with EXIT (default
# 0), print exactly EXPECTED on stdout, and, when EXPECTED_STDERR is given, exactly that on stderr; stderr is not held
# otherwise, since a cross build's emulator may write its own notes there. Line ends alone are normalized: Windows
# writes CR LF in text mode. EMULATOR is a cross build's emulator, its items separated by |.

cmake_minimum_required(VERSION 3.25)

foreach(required IN ITEMS PROGRAM EXPECTED WORK)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "RunDocExample: -D${required}=... is required")
    endif()
endforeach()
if(NOT DEFINED EXIT)
    set(EXIT 0)
endif()

file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
string(REPLACE "|" ";" data "${DATA}")
foreach(file IN LISTS data)
    file(COPY "${file}" DESTINATION "${WORK}")
endforeach()

string(REPLACE "|" ";" emulator "${EMULATOR}")
string(REPLACE "|" ";" arguments "${ARGS}")
execute_process(COMMAND ${emulator} "${PROGRAM}" ${arguments}
                WORKING_DIRECTORY "${WORK}"
                RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)

## Reads @p file into @p out, with its line ends normalized.
function(read_normalized file out)
    file(READ "${file}" text)
    string(REPLACE "\r\n" "\n" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

string(REPLACE "\r\n" "\n" stdout "${stdout}")
string(REPLACE "\r\n" "\n" stderr "${stderr}")
set(failures "")
if(NOT status STREQUAL EXIT)
    list(APPEND failures "it exited with ${status}, not ${EXIT}")
endif()
read_normalized("${EXPECTED}" expectedStdout)
if(NOT stdout STREQUAL expectedStdout)
    list(APPEND failures "its stdout is not ${EXPECTED}")
endif()
if(DEFINED EXPECTED_STDERR AND NOT EXPECTED_STDERR STREQUAL "")
    read_normalized("${EXPECTED_STDERR}" expectedStderr)
    if(NOT stderr STREQUAL expectedStderr)
        list(APPEND failures "its stderr is not ${EXPECTED_STDERR}")
    endif()
endif()
if(failures)
    list(JOIN failures "\n  " listed)
    message(FATAL_ERROR "RunDocExample: ${PROGRAM} does not do what the pages show:\n  ${listed}\n"
                        "--- stdout:\n${stdout}--- expected stdout (${EXPECTED}):\n${expectedStdout}"
                        "--- stderr:\n${stderr}")
endif()
