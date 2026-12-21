# SPDX-License-Identifier: Apache-2.0
#
# GeneratorTool.errorIsPositioned: isoline-wit-generator reports a WIT error as `file:line:column: message: subject`,
# the file named as the user named its directory, and exits 1; a command line without a directory exits 2. The output
# directory is made where it is missing, and one that cannot be opened exits 1.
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

# The output directory is made where it is missing, with every directory a generated path needs.
set(toy --world toy:example/toy@0.1.0 --namespace toy --include-prefix toy)
file(REMOVE_RECURSE "${SCRATCH}/made")
execute_process(COMMAND ${emulator} "${TOOL}" ${toy} "--output=${SCRATCH}/made/below" "${SOURCE_ROOT}/tests/wit/roundtrip"
                RESULT_VARIABLE status ERROR_VARIABLE errors)
if(NOT status EQUAL 0 OR NOT EXISTS "${SCRATCH}/made/below/example/host.hpp")
    message(FATAL_ERROR "a missing output directory: exit ${status}:\n${errors}")
endif()

# An output that is no directory is reported, with exit status 1.
file(WRITE "${SCRATCH}/a-file" "")
execute_process(COMMAND ${emulator} "${TOOL}" ${toy} "--output=${SCRATCH}/a-file" "${SOURCE_ROOT}/tests/wit/roundtrip"
                RESULT_VARIABLE status ERROR_VARIABLE errors)
if(NOT status EQUAL 1 OR NOT errors MATCHES "a-file: cannot open the output directory")
    message(FATAL_ERROR "an output that is a file: exit ${status}, not 1:\n${errors}")
endif()
