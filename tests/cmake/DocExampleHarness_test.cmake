# SPDX-License-Identifier: Apache-2.0
#
# The documentation examples' runner (examples/cmake/RunDocExample.cmake), in script mode:
#
#   cmake -DWORK_DIRECTORY=<scratch directory> -P tests/cmake/DocExampleHarness_test.cmake
#
# Each row runs the runner on a stand-in example (cmake itself, as `cmake -E ...` or doc-example/print.cmake) and says
# whether the runner must pass it. A row that gets the other answer fails the script.

cmake_minimum_required(VERSION 3.25)

if(NOT WORK_DIRECTORY)
    message(FATAL_ERROR "DocExampleHarness: -DWORK_DIRECTORY=... is required")
endif()

set(runner "${CMAKE_CURRENT_LIST_DIR}/../../examples/cmake/RunDocExample.cmake")
set(fixtures "${CMAKE_CURRENT_LIST_DIR}/doc-example")
set(print "-P|${fixtures}/print.cmake")
set(failures "")

## Runs the runner as the row @p name, with the -D arguments that follow, and records a failure unless it passes
## (@p expected PASS) or fails (FAIL) and, when it fails, prints @p needle.
function(harness_case name expected needle)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=${CMAKE_COMMAND}" "-DWORK=${WORK_DIRECTORY}/${name}"
                            ${ARGN} -P "${runner}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(expected STREQUAL "PASS" AND NOT status EQUAL 0)
        set(failures "${failures}\n  ${name}: refused, expected to pass:\n${output}" PARENT_SCOPE)
    elseif(expected STREQUAL "FAIL" AND status EQUAL 0)
        set(failures "${failures}\n  ${name}: passed, expected to be refused" PARENT_SCOPE)
    elseif(expected STREQUAL "FAIL" AND NOT output MATCHES "${needle}")
        set(failures "${failures}\n  ${name}: refused without saying '${needle}':\n${output}" PARENT_SCOPE)
    endif()
endfunction()

harness_case(matching PASS "" "-DARGS=-E|echo|hello" "-DEXPECTED=${fixtures}/hello.txt")
harness_case(one-line-different FAIL "its stdout is not [^\n]*hello-world.txt"
             "-DARGS=-E|echo|hello" "-DEXPECTED=${fixtures}/hello-world.txt")
# A golden written with CR LF, as a Windows checkout may hold it, written here: the repository holds LF alone.
file(WRITE "${WORK_DIRECTORY}/hello-crlf.txt" "hello\r\n")
harness_case(crlf PASS "" "-DARGS=-E|echo|hello" "-DEXPECTED=${WORK_DIRECTORY}/hello-crlf.txt")
harness_case(stderr-matching PASS "" "-DARGS=-DTEXT=hello|-DERROR=oops|${print}" "-DEXPECTED=${fixtures}/hello.txt"
             "-DEXPECTED_STDERR=${fixtures}/oops.txt")
harness_case(stderr-different FAIL "its stderr is not" "-DARGS=-DTEXT=hello|-DERROR=other|${print}"
             "-DEXPECTED=${fixtures}/hello.txt" "-DEXPECTED_STDERR=${fixtures}/oops.txt")
harness_case(stderr-unchecked-without-golden PASS "" "-DARGS=-DTEXT=hello|-DERROR=noise|${print}"
             "-DEXPECTED=${fixtures}/hello.txt")
harness_case(wrong-exit FAIL "it exited with 1, not 0" "-DARGS=-DTEXT=hello|-DEXIT=1|${print}"
             "-DEXPECTED=${fixtures}/hello.txt")
harness_case(expected-exit PASS "" "-DARGS=-DTEXT=hello|-DEXIT=1|${print}" "-DEXPECTED=${fixtures}/hello.txt"
             "-DEXIT=1")
harness_case(declared-data PASS "" "-DARGS=-E|cat|data.txt" "-DDATA=${fixtures}/data.txt"
             "-DEXPECTED=${fixtures}/data.txt")
# The run starts in an empty directory: a file the example does not declare is not there, even one beside it.
harness_case(read-outside-data FAIL "it exited with" "-DARGS=-E|cat|data.txt" "-DEXPECTED=${fixtures}/data.txt")
harness_case(read-by-source-path FAIL "it exited with" "-DARGS=-E|cat|../data.txt" "-DDATA=${fixtures}/hello.txt"
             "-DEXPECTED=${fixtures}/data.txt")

if(failures)
    message(FATAL_ERROR "DocExampleHarness:${failures}")
endif()
