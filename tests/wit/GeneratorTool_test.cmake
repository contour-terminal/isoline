# SPDX-License-Identifier: Apache-2.0
#
# GeneratorTool.errorIsPositioned: isoline-wit-generator reports a WIT error as `file:line:column: message: subject`,
# the file named as the user named its directory, and exits 1; a command line without a directory exits 2.
#
#   cmake -DTOOL=<isoline-wit-generator> [-DEMULATOR=<emulator>] -DSOURCE_ROOT=<tree> -DSCRATCH=<dir> -P …

string(REPLACE "|" ";" emulator "${EMULATOR}")
set(common --world test:bad/w --namespace test --include-prefix test "--output=${SCRATCH}")

execute_process(COMMAND ${emulator} "${TOOL}" ${common} "${SOURCE_ROOT}/tests/wit/tool/bad"
                RESULT_VARIABLE status ERROR_VARIABLE errors)
if(NOT status EQUAL 1)
    message(FATAL_ERROR "a WIT error: exit ${status}, not 1:\n${errors}")
endif()
string(REGEX REPLACE "\r?\n$" "" errors "${errors}")
set(expected "${SOURCE_ROOT}/tests/wit/tool/bad/bad.wit:4:14: unknown name: foo")
if(NOT errors STREQUAL expected)
    message(FATAL_ERROR "a WIT error:\n  reported: ${errors}\n  expected: ${expected}")
endif()

execute_process(COMMAND ${emulator} "${TOOL}" ${common} RESULT_VARIABLE status ERROR_VARIABLE errors)
if(NOT status EQUAL 2)
    message(FATAL_ERROR "no WIT directory: exit ${status}, not 2:\n${errors}")
endif()
