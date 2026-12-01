# SPDX-License-Identifier: Apache-2.0
#
# Configure-time downloads that survive a transient failure, and the CPM.cmake bootstrap fetched through
# them.
#
# GitHub's release-asset CDN fails a download now and then for reasons of its own: HTTP 618
# ("jwt:expired") when it rejects the signed redirect it sent the client to, a 5xx, or a dropped
# connection. A plain file(DOWNLOAD) turns each of those into a failed configure, so every download the
# configure makes goes through isoline_download_with_retry() instead. The policy is
# scripts/fetch-tools.py's (DOWNLOAD_RETRY_DELAYS and TRANSIENT_HTTP_STATUSES there): four attempts,
# 2, 4 and 8 seconds apart, each a new request, so a signed redirect is fetched afresh.
#
# Usable in script mode: the self-test (tests/cmake/download_test.cmake) drives it with cmake -P.

include_guard(GLOBAL)

## Seconds to wait before each retry of a download that failed transiently: one entry per retry, so a
## download is attempted once more than the list is long. A script may set its own list before calling
## isoline_download_with_retry(); the self-test sets zeros so that it does not sleep.
if(NOT DEFINED ISOLINE_DOWNLOAD_RETRY_DELAYS)
    set(ISOLINE_DOWNLOAD_RETRY_DELAYS 2 4 8)
endif()

## Whether a failed download is worth another attempt.
## @param outVar   Set to TRUE or FALSE.
## @param code     The curl code from file(DOWNLOAD)'s STATUS.
## @param log      file(DOWNLOAD)'s LOG, which holds the HTTP status line(s).
##
## curl's 22 is an HTTP error status, judged by the last status line of the log (a redirect comes first):
## 429 is rate limiting, 618 GitHub's expired signed redirect, and every 5xx is the server's fault; any
## other status, a 404 among them, fails at once. Every other curl code is a transfer that did not
## complete -- no connection, a reset, a timeout -- and is retried.
function(isoline_download_is_transient outVar code log)
    if(NOT code EQUAL 22)
        set(${outVar} TRUE PARENT_SCOPE)
        return()
    endif()
    string(REGEX MATCHALL "HTTP/[0-9.]+ [0-9][0-9][0-9]" statusLines "${log}")
    list(POP_BACK statusLines lastStatusLine)
    string(REGEX REPLACE "^.* " "" httpStatus "${lastStatusLine}")
    if(httpStatus MATCHES "^(429|618|5[0-9][0-9])$")
        set(${outVar} TRUE PARENT_SCOPE)
    else()
        set(${outVar} FALSE PARENT_SCOPE)
    endif()
endfunction()

## Downloads a URL to a file, retrying a transient failure after each of ISOLINE_DOWNLOAD_RETRY_DELAYS.
##
##     isoline_download_with_retry(<url> <file> [EXPECTED_HASH <ALGO>=<hex>] [INACTIVITY_TIMEOUT <seconds>]
##                                 [NAME <what, for the error message>] [HINT <how to recover>])
##
## EXPECTED_HASH is checked here, not by file(DOWNLOAD): given it, file(DOWNLOAD) raises an error of its
## own on a failed attempt, and that error fails the configure at its end even when a retry succeeds. A
## file already there with that hash is not fetched again, and a download that arrives with another hash
## fails the configure at once, never retried. A failure that is not transient, or the last transient
## one, fails the configure naming the URL, the file, the status and the attempts made. A failed
## attempt's partial file is removed before the next.
##
## ISOLINE_DOWNLOAD_RETRY_HOOK, when set, names a command called with the attempt number before each
## retry; the self-test uses it to make a failed URL succeed on the next attempt.
function(isoline_download_with_retry url file)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "EXPECTED_HASH;INACTIVITY_TIMEOUT;NAME;HINT" "")
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "isoline_download_with_retry: unknown arguments: ${arg_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT arg_NAME)
        set(arg_NAME "${url}")
    endif()
    set(hashAlgorithm "")
    set(expectedHash "")
    if(arg_EXPECTED_HASH)
        if(NOT arg_EXPECTED_HASH MATCHES "^([A-Z0-9_]+)=([0-9a-fA-F]+)$")
            message(FATAL_ERROR "isoline_download_with_retry: EXPECTED_HASH must be <ALGO>=<hex>, not '${arg_EXPECTED_HASH}'")
        endif()
        set(hashAlgorithm "${CMAKE_MATCH_1}")
        string(TOLOWER "${CMAKE_MATCH_2}" expectedHash)
        if(EXISTS "${file}")
            file(${hashAlgorithm} "${file}" existingHash)
            if(existingHash STREQUAL expectedHash)
                return()
            endif()
        endif()
    endif()
    set(extraArgs "")
    if(arg_INACTIVITY_TIMEOUT)
        list(APPEND extraArgs INACTIVITY_TIMEOUT "${arg_INACTIVITY_TIMEOUT}")
    endif()

    set(delays ${ISOLINE_DOWNLOAD_RETRY_DELAYS})
    set(attempt 0)
    while(TRUE)
        math(EXPR attempt "${attempt} + 1")
        file(DOWNLOAD "${url}" "${file}" ${extraArgs} STATUS status LOG log)
        list(GET status 0 code)
        if(code EQUAL 0)
            if(expectedHash STREQUAL "")
                return()
            endif()
            file(${hashAlgorithm} "${file}" actualHash)
            if(actualHash STREQUAL expectedHash)
                return()
            endif()
            file(REMOVE "${file}")
            message(FATAL_ERROR
                "could not download ${arg_NAME}: ${hashAlgorithm} mismatch (not retried)\n"
                "  from: ${url}\n"
                "  expected: ${expectedHash}\n"
                "  actual:   ${actualHash}\n"
                "${arg_HINT}")
        endif()
        file(REMOVE "${file}")
        isoline_download_is_transient(transient "${code}" "${log}")
        list(LENGTH delays retriesLeft)
        if(NOT transient OR retriesLeft EQUAL 0)
            break()
        endif()
        list(POP_FRONT delays delay)
        message(STATUS "[isoline] downloading ${arg_NAME} failed (${status}); retrying in ${delay} s")
        execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep "${delay}")
        if(ISOLINE_DOWNLOAD_RETRY_HOOK)
            cmake_language(CALL "${ISOLINE_DOWNLOAD_RETRY_HOOK}" "${attempt}")
        endif()
    endwhile()

    if(transient)
        set(verdict "gave up after ${attempt} attempt(s)")
    else()
        set(verdict "not retried: the failure is not transient")
    endif()
    message(FATAL_ERROR
        "could not download ${arg_NAME}: ${status} (${verdict})\n"
        "  from: ${url}\n"
        "  into: ${file}\n"
        "${arg_HINT}")
endfunction()

## Reads the CPM.cmake pin -- version, SHA-256 and URL -- from a copy of core-cpp's cmake/CPM.cmake
## bootstrap, so that the pin stays in one place: the vendored file.
## @param bootstrap  Path to core-cpp's cmake/CPM.cmake.
## @param prefix     Sets <prefix>_VERSION, <prefix>_SHA256 and <prefix>_URL; all three empty when the
##                   file no longer reads as expected.
function(isoline_read_cpm_pin bootstrap prefix)
    file(READ "${bootstrap}" text)
    set(version "")
    set(sha256 "")
    set(url "")
    if(text MATCHES "set\\(CPM_DOWNLOAD_VERSION ([0-9.]+)\\)")
        set(version "${CMAKE_MATCH_1}")
    endif()
    if(text MATCHES "set\\(CPM_HASH_SUM \"([0-9a-f]+)\"\\)")
        set(sha256 "${CMAKE_MATCH_1}")
    endif()
    if(text MATCHES "set\\(CPM_DOWNLOAD_URL[ \t\r\n]+\"([^\"]+)\"\\)")
        string(REPLACE "\${CPM_DOWNLOAD_VERSION}" "${version}" url "${CMAKE_MATCH_1}")
    endif()
    if(version STREQUAL "" OR sha256 STREQUAL "" OR NOT url MATCHES "^https://")
        set(version "")
        set(sha256 "")
        set(url "")
    endif()
    set(${prefix}_VERSION "${version}" PARENT_SCOPE)
    set(${prefix}_SHA256 "${sha256}" PARENT_SCOPE)
    set(${prefix}_URL "${url}" PARENT_SCOPE)
endfunction()

## Fetches the CPM.cmake bootstrap, with retries, into the place core-cpp's cmake/CPM.cmake downloads it
## to, before that file runs. Its own file(DOWNLOAD) then finds the file with the expected hash and makes
## no request: core-cpp's copy is vendored verbatim and cannot carry the retry itself.
## @param bootstrap  Path to core-cpp's cmake/CPM.cmake, whose pin and download location are used.
##
## A no-op once CPM is loaded. A bootstrap whose pin no longer reads as expected is left to download on
## its own, without retries; the download self-test fails on that, so it is never silent for long.
function(isoline_seed_cpm_bootstrap bootstrap)
    if(COMMAND CPMAddPackage)
        return()
    endif()
    isoline_read_cpm_pin("${bootstrap}" cpm)
    if(cpm_VERSION STREQUAL "")
        message(STATUS "[isoline] CPM.cmake: the pin in ${bootstrap} did not parse; downloading without retries")
        return()
    endif()
    # The location core-cpp's bootstrap computes, in the same order.
    if(CPM_SOURCE_CACHE)
        set(location "${CPM_SOURCE_CACHE}/cpm/CPM_${cpm_VERSION}.cmake")
    elseif(DEFINED ENV{CPM_SOURCE_CACHE})
        set(location "$ENV{CPM_SOURCE_CACHE}/cpm/CPM_${cpm_VERSION}.cmake")
    else()
        set(location "${CMAKE_BINARY_DIR}/cmake/CPM_${cpm_VERSION}.cmake")
    endif()
    get_filename_component(location "${location}" ABSOLUTE)
    # The same bound on a stalled transfer as core-cpp's own download.
    set(bound "")
    if(DEFINED PACE_FETCH_SILENCE_SECONDS)
        set(bound INACTIVITY_TIMEOUT "${PACE_FETCH_SILENCE_SECONDS}")
    elseif(DEFINED FASTCACHED_FETCH_SILENCE_SECONDS)
        set(bound INACTIVITY_TIMEOUT "${FASTCACHED_FETCH_SILENCE_SECONDS}")
    endif()
    isoline_download_with_retry("${cpm_URL}" "${location}"
        EXPECTED_HASH "SHA256=${cpm_SHA256}"
        ${bound}
        NAME "the CPM.cmake bootstrap"
        HINT "Re-run the configure, point CPM_SOURCE_CACHE at a directory that already holds the bootstrap, or provide every dependency and set ISOLINE_FETCH_DEPS=OFF.")
endfunction()
