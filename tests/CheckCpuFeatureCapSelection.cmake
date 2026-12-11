# SPDX-License-Identifier: Apache-2.0
#
# Checks cmake/IsolineCpuFeatureCap.cmake's selection (issue #178): a build without the tests' cap
# (ISOLINE_TEST_CPU_FEATURE_CAP off, as it is without ISOLINE_TESTING) selects CpuFeatureCapNone.cpp alone on
# every operating system, and that file reads no environment; a build with it selects each operating system's
# reader, each of which exists.
# Usage: cmake -DSOURCE_DIR=<repository> -P CheckCpuFeatureCapSelection.cmake

cmake_minimum_required(VERSION 3.25)

include("${SOURCE_DIR}/cmake/IsolineCpuFeatureCap.cmake")

# The switch and the operating system, then the files they select.
set(expectations
    "OFF|Linux|CpuFeatureCapNone.cpp"
    "OFF|FreeBSD|CpuFeatureCapNone.cpp"
    "OFF|Apple|CpuFeatureCapNone.cpp"
    "OFF|Windows|CpuFeatureCapNone.cpp"
    "OFF|Unknown|CpuFeatureCapNone.cpp"
    "ON|Linux|CpuFeatureCapOrAbort.cpp,CpuFeatureCapPosix.cpp"
    "ON|FreeBSD|CpuFeatureCapOrAbort.cpp,CpuFeatureCapFreeBsd.cpp"
    "ON|Apple|CpuFeatureCapOrAbort.cpp,CpuFeatureCapMacOS.cpp"
    "ON|Windows|CpuFeatureCapOrAbort.cpp,CpuFeatureCapWindows.cpp")

set(failures)
foreach(expectation IN LISTS expectations)
    string(REPLACE "|" ";" columns "${expectation}")
    list(GET columns 0 enabled)
    list(GET columns 1 operatingSystem)
    list(GET columns 2 expected)
    isoline_cpu_feature_cap_sources(${enabled} ${operatingSystem} sources)
    string(REPLACE ";" "," sources "${sources}")
    if(NOT sources STREQUAL expected)
        list(APPEND failures "${enabled}|${operatingSystem}: expected ${expected}, selected ${sources}")
    endif()
    string(REPLACE "," ";" files "${expected}")
    foreach(file IN LISTS files)
        if(NOT EXISTS "${SOURCE_DIR}/src/isoline/execution/${file}")
            list(APPEND failures "${enabled}|${operatingSystem}: ${file} does not exist")
        endif()
    endforeach()
endforeach()

# What a build without the cap compiles reads no environment: no reader, and not the variable's name.
file(READ "${SOURCE_DIR}/src/isoline/execution/CpuFeatureCapNone.cpp" none)
foreach(reader IN ITEMS "getenv" "environ" "GetEnvironmentVariable" "cpuFeatureCapOrAbort" "CpuFeatureCapVariable")
    string(FIND "${none}" "${reader}" found)
    if(NOT found EQUAL -1)
        list(APPEND failures "CpuFeatureCapNone.cpp names ${reader}")
    endif()
endforeach()

if(failures)
    string(REPLACE ";" "\n  " failures "${failures}")
    message(FATAL_ERROR "CPU feature cap selection:\n  ${failures}")
endif()
list(LENGTH expectations count)
message(STATUS "CPU feature cap selection: ${count} builds as expected")
