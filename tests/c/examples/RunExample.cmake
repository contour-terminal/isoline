# SPDX-License-Identifier: Apache-2.0
#
# Runs one upstream wasm-c-api example in its own directory and holds its standard output to its golden
# (golden/<name>.txt), as its row's comparison says (ExampleRows.cmake):
#
#   exact          line for line;
#   masked         line for line, after every pointer the example prints (%p: 0x..., glibc's (nil), or MSVC's 16 upper-case hex digits) is
#                  read as <pointer> on both sides;
#   sorted-lines   as a set of lines, sorted, for an example whose threads print in an order no run repeats.
#
# A golden's lines that begin with '#' are its header, which names the source lines it follows, and are no
# output. The example must exit with status 0, or 77 where the host cannot run the row's engine (a skip).
#
#   cmake -DEXAMPLE=<program> -DDIRECTORY=<its directory> -DGOLDEN=<golden> -DCOMPARISON=<mode> [-DEMULATOR=<a|b|c>]
#         -P RunExample.cmake
#
# EMULATOR is a cross build's (qemu, wine), its items separated by |.

foreach(argument IN ITEMS EXAMPLE DIRECTORY GOLDEN COMPARISON)
    if(NOT DEFINED ${argument})
        message(FATAL_ERROR "RunExample: -D${argument}=... is required")
    endif()
endforeach()

string(REPLACE "|" ";" emulator "${EMULATOR}")
execute_process(COMMAND ${emulator} "${EXAMPLE}" WORKING_DIRECTORY "${DIRECTORY}"
                OUTPUT_VARIABLE output ERROR_VARIABLE errors RESULT_VARIABLE status)
# ISOLINE_EXAMPLE_SKIPPED (IsolineExamplePrelude.h): the host cannot run the row's engine. The test's
# SKIP_REGULAR_EXPRESSION reads the line below.
if(status EQUAL 77)
    message(STATUS "RunExample: skipped: ${errors}")
    return()
endif()
if(NOT status EQUAL 0)
    message(FATAL_ERROR "RunExample: ${EXAMPLE} exited with ${status}\n--- stdout:\n${output}\n--- stderr:\n${errors}")
endif()

## @brief Sets @p outVar to @p text's lines, as @p mode compares them.
function(_comparable text mode outVar)
    string(REPLACE ";" "\;" text "${text}")
    string(REPLACE "\r\n" "\n" text "${text}")
    string(REGEX REPLACE "\n$" "" text "${text}")
    string(REPLACE "\n" ";" lines "${text}")
    set(result "")
    foreach(line IN LISTS lines)
        if(mode STREQUAL "masked")
            string(REGEX REPLACE "0x[0-9a-fA-F]+|\\(nil\\)|[0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F]" "<pointer>" line "${line}")
        endif()
        list(APPEND result "${line}")
    endforeach()
    if(mode STREQUAL "sorted-lines")
        list(SORT result)
    endif()
    set(${outVar} "${result}" PARENT_SCOPE)
endfunction()

file(READ "${GOLDEN}" golden)
string(REGEX REPLACE "(^|\n)#[^\n]*" "" golden "${golden}")
string(REGEX REPLACE "^\n+" "" golden "${golden}")

if(NOT COMPARISON MATCHES "^(exact|masked|sorted-lines)$")
    message(FATAL_ERROR "RunExample: no comparison '${COMPARISON}' (exact, masked or sorted-lines)")
endif()
_comparable("${output}" "${COMPARISON}" actual)
_comparable("${golden}" "${COMPARISON}" expected)
if(NOT actual STREQUAL expected)
    string(REPLACE ";" "\n" actualText "${actual}")
    string(REPLACE ";" "\n" expectedText "${expected}")
    message(FATAL_ERROR "RunExample: ${EXAMPLE}'s output differs from ${GOLDEN} (${COMPARISON})\n"
                        "--- expected:\n${expectedText}\n--- actual:\n${actualText}")
endif()
message(STATUS "RunExample: ${EXAMPLE} matches its golden (${COMPARISON})")
