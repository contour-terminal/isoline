# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineOssFuzz.cmake, run in script mode: cmake -P tests/cmake/oss-fuzz_test.cmake
# No compiler, no network. It reports every case whose outcome differs.

cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineOssFuzz.cmake")
set(failures "")

# <flags>|<sanitizer>: OSS-Fuzz's own flags (infra/base-images/base-builder/Dockerfile), and none.
foreach(row IN ITEMS
        "-O1 -fsanitize=address -fsanitize-address-use-after-scope -fsanitize=fuzzer-no-link|address"
        "-fsanitize=memory -fsanitize-memory-track-origins -fsanitize=fuzzer-no-link|memory"
        "-fsanitize=thread|thread"
        "-fsanitize=fuzzer-no-link,address|address"
        "-fsanitize=array-bounds,bool,null -fno-sanitize-recover=array-bounds,bool -fsanitize=fuzzer-no-link|"
        "-fno-sanitize=address -DNAME=-fsanitize=address|"
        "|")
    string(REGEX MATCH "^(.*)[|]([a-z]*)$" matched "${row}")
    set(flags "${CMAKE_MATCH_1}")
    set(expected "${CMAKE_MATCH_2}")
    isoline_sanitizer_of_flags("${flags}" sanitizer)
    if(NOT "${sanitizer}" STREQUAL "${expected}")
        string(APPEND failures "\n  '${flags}': sanitizer '${sanitizer}', expected '${expected}'")
    endif()
endforeach()

# <LIB_FUZZING_ENGINE>|<list, ","-separated>
foreach(row IN ITEMS "/usr/lib/libFuzzingEngine.a|/usr/lib/libFuzzingEngine.a" "-fsanitize=fuzzer|-fsanitize=fuzzer"
                     "-L/a  -lengine|-L/a,-lengine" "|" "  |")
    string(REGEX MATCH "^(.*)[|](.*)$" matched "${row}")
    set(value "${CMAKE_MATCH_1}")
    set(expected "${CMAKE_MATCH_2}")
    isoline_oss_fuzz_engine("${value}" engine)
    string(REPLACE ";" "," engine "${engine}")
    if(NOT "${engine}" STREQUAL "${expected}")
        string(APPEND failures "\n  engine '${value}': '${engine}', expected '${expected}'")
    endif()
endforeach()

# No switch on: no refusal; each alone: a refusal that names it.
isoline_oss_fuzz_refusal(reason)
if(NOT reason STREQUAL "")
    string(APPEND failures "\n  no switch is on, yet: ${reason}")
endif()
foreach(switch IN LISTS ISOLINE_OSS_FUZZ_REFUSED_SWITCHES)
    set(${switch} ON)
    if(switch STREQUAL "ISOLINE_SANITIZE")
        set(${switch} address)
    endif()
    isoline_oss_fuzz_refusal(reason)
    if(NOT reason MATCHES "${switch}=")
        string(APPEND failures "\n  ${switch}: not refused by name: '${reason}'")
    endif()
    set(${switch} OFF)
endforeach()

if(failures)
    message(FATAL_ERROR "oss-fuzz_test:${failures}")
endif()
message(STATUS "oss-fuzz_test: every case as expected")
