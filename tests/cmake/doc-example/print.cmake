# SPDX-License-Identifier: Apache-2.0
#
# A stand-in example for DocExampleHarness_test.cmake: prints TEXT on stdout, ERROR on stderr, and exits with EXIT.
#
#   cmake -DTEXT=<text> [-DERROR=<text>] [-DEXIT=<status>] -P print.cmake

execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "${TEXT}")
if(ERROR)
    message("${ERROR}")
endif()
if(EXIT)
    message(FATAL_ERROR "exiting with failure")
endif()
