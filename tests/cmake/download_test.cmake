# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineDownload.cmake, run in script mode:
#     cmake -P tests/cmake/download_test.cmake
# It needs no network: every download is a file:// URL. It checks which failures are transient, that a
# download retries a transient failure and then fails naming the attempts, that a hash mismatch fails
# at once, and that the vendored core-cpp's CPM.cmake pin still parses. It reports every case whose
# outcome differs.

cmake_minimum_required(VERSION 3.25)

if(DEFINED CHILD)
    # One download in a child process, because a failed one ends the configure (FATAL_ERROR).
    set(ISOLINE_DOWNLOAD_RETRY_DELAYS 0 0 0)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineDownload.cmake")
    if(DEFINED APPEAR_FROM)
        # The URL's file appears before the first retry: a transient failure, then a success.
        function(appearBeforeRetry attempt)
            string(REGEX REPLACE "^file://" "" path "${URL}")
            file(COPY_FILE "${APPEAR_FROM}" "${path}")
        endfunction()
        set(ISOLINE_DOWNLOAD_RETRY_HOOK appearBeforeRetry)
    endif()
    if(DEFINED HASH)
        isoline_download_with_retry("${URL}" "${FILE}" EXPECTED_HASH "${HASH}")
    else()
        isoline_download_with_retry("${URL}" "${FILE}")
    endif()
    return()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineDownload.cmake")

set(failures "")

# Transience rows: code|log|expected. A 404 behind a redirect is judged by its last status line.
set(transientRows
    "22|< HTTP/2 618|TRUE"
    "22|< HTTP/2 302\n< HTTP/2 618|TRUE"
    "22|< HTTP/1.1 503|TRUE"
    "22|< HTTP/2 429|TRUE"
    "22|< HTTP/2 302\n< HTTP/2 404|FALSE"
    "22|< HTTP/2 403|FALSE"
    "7||TRUE"
    "28||TRUE"
    "37||TRUE")
foreach(row IN LISTS transientRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 code)
    list(GET fields 1 log)
    list(GET fields 2 expected)
    string(REPLACE "\\n" "\n" log "${log}")
    isoline_download_is_transient(actual "${code}" "${log}")
    if(NOT actual STREQUAL expected)
        string(APPEND failures "\n  transient(${row}): got ${actual}")
    endif()
endforeach()

set(work "${CMAKE_CURRENT_BINARY_DIR}/isoline-download-test")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}")
file(WRITE "${work}/source.txt" "payload\n")
file(SHA256 "${work}/source.txt" sourceHash)

# Runs one download in a child; sets exitCode and output.
function(runChild)
    execute_process(COMMAND "${CMAKE_COMMAND}" -DCHILD=1 ${ARGN} -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
                    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
    # CMake wraps a message's lines; the checks below match the text with its whitespace collapsed.
    string(REGEX REPLACE "[ \t\r\n]+" " " output "${out}${err}")
    set(exitCode "${result}" PARENT_SCOPE)
    set(output "${output}" PARENT_SCOPE)
endfunction()

# A missing file is a transfer that did not complete: retried three times, then a clear failure, and no
# attempt raises an error of file(DOWNLOAD)'s own, even with a hash to check.
runChild("-DURL=file://${work}/nonexistent" "-DFILE=${work}/missing.out" "-DHASH=SHA256=${sourceHash}")
string(REGEX MATCHALL "retrying in" retries "${output}")
list(LENGTH retries retryCount)
if(exitCode EQUAL 0 OR NOT retryCount EQUAL 3
   OR NOT output MATCHES "could not download .*gave up after 4 attempt"
   OR output MATCHES "[(]file[)]" OR EXISTS "${work}/missing.out")
    string(APPEND failures "\n  missing file: exit ${exitCode}, ${retryCount} retries, output:\n${output}")
endif()

# A download that arrives intact succeeds on the first attempt.
runChild("-DURL=file://${work}/source.txt" "-DFILE=${work}/ok.out" "-DHASH=SHA256=${sourceHash}")
file(SHA256 "${work}/ok.out" okHash)
if(NOT exitCode EQUAL 0 OR output MATCHES "retrying" OR NOT okHash STREQUAL sourceHash)
    string(APPEND failures "\n  intact download: exit ${exitCode}, output:\n${output}")
endif()

# A first attempt that fails and a retry that succeeds end the run without any error: the failed
# attempt must not leave one behind (a file(DOWNLOAD) error is not fatal, so it surfaces at the end).
runChild("-DURL=file://${work}/late.txt" "-DFILE=${work}/late.out" "-DHASH=SHA256=${sourceHash}"
         "-DAPPEAR_FROM=${work}/source.txt")
string(REGEX MATCHALL "retrying in" retries "${output}")
list(LENGTH retries retryCount)
if(NOT exitCode EQUAL 0 OR NOT retryCount EQUAL 1 OR output MATCHES "CMake Error"
   OR NOT EXISTS "${work}/late.out")
    string(APPEND failures "\n  failure then success: exit ${exitCode}, ${retryCount} retries, output:\n${output}")
endif()

# A hash mismatch fails at once: never retried.
string(REPEAT "0" 64 wrongHash)
runChild("-DURL=file://${work}/source.txt" "-DFILE=${work}/mismatch.out" "-DHASH=SHA256=${wrongHash}")
if(exitCode EQUAL 0 OR output MATCHES "retrying" OR NOT output MATCHES "SHA256 mismatch"
   OR EXISTS "${work}/mismatch.out")
    string(APPEND failures "\n  hash mismatch: exit ${exitCode}, output:\n${output}")
endif()

# The vendored bootstrap's pin parses, or isoline_seed_cpm_bootstrap() would stop seeding it.
isoline_read_cpm_pin("${CMAKE_CURRENT_LIST_DIR}/../../vendor/core-cpp/cmake/CPM.cmake" cpm)
if(NOT cpm_VERSION MATCHES "^[0-9]+[.][0-9]+[.][0-9]+$" OR NOT cpm_SHA256 MATCHES "^[0-9a-f]+$"
   OR NOT cpm_URL STREQUAL "https://github.com/cpm-cmake/CPM.cmake/releases/download/v${cpm_VERSION}/CPM.cmake")
    string(APPEND failures "\n  CPM pin: version '${cpm_VERSION}', sha256 '${cpm_SHA256}', url '${cpm_URL}'")
endif()

file(REMOVE_RECURSE "${work}")
if(failures)
    message(FATAL_ERROR "download self-test failed:${failures}")
endif()
message(STATUS "download self-test: every case passed")
