# SPDX-License-Identifier: Apache-2.0
#
# Checks cmake/IsolineCpuFeatureProbe.cmake's selection: every (architecture, operating system, frontend) a
# build can be selects the probe files spelled here, each of which exists, and an arm64 build on an operating
# system without a row fails its configure with a message that names the pair.
# Usage: cmake -DSOURCE_DIR=<repository> -P CheckCpuFeatureProbeSelection.cmake
# It runs itself once per pair, with -DSELECT=<architecture|operating system|frontend>, so that a failing
# selection fails a process of its own.

cmake_minimum_required(VERSION 3.25)

include("${SOURCE_DIR}/cmake/IsolineCpuFeatureProbe.cmake")

if(DEFINED SELECT)
    string(REPLACE "|" ";" pair "${SELECT}")
    list(GET pair 0 architecture)
    list(GET pair 1 operatingSystem)
    list(GET pair 2 frontend)
    isoline_cpu_feature_probe_sources(${architecture} ${operatingSystem} ${frontend} sources)
    string(REPLACE ";" "," sources "${sources}")
    message(STATUS "selected ${sources}")
    return()
endif()

# The pair, then the files it selects, or `fails` and what the message names.
set(expectations
    "X64|Linux|Gnu|CpuFeatureProbeX86_64.cpp,CpuidGnu.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "X64|Apple|Gnu|CpuFeatureProbeX86_64.cpp,CpuidGnu.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "X64|Windows|Msvc|CpuFeatureProbeX86_64.cpp,CpuidMsvc.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "X64|Windows|Gnu|CpuFeatureProbeX86_64.cpp,CpuidGnu.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Linux|Gnu|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64Linux.cpp,CpuidNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|FreeBSD|Gnu|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64FreeBSD.cpp,CpuidNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Apple|Gnu|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64MacOS.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Windows|Msvc|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64Windows.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp"
    "None|Linux|Gnu|CpuFeatureProbePortable.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "None|Unknown|Gnu|CpuFeatureProbePortable.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Unknown|Gnu|fails|no CPU feature probe row for architecture Arm64 on operating system Unknown")

set(failures)
foreach(expectation IN LISTS expectations)
    string(REPLACE "|" ";" columns "${expectation}")
    list(SUBLIST columns 0 3 pair)
    list(GET columns 3 expected)
    string(REPLACE ";" "|" select "${pair}")
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${SOURCE_DIR}" "-DSELECT=${select}"
                            -P "${CMAKE_CURRENT_LIST_FILE}"
                    OUTPUT_VARIABLE output
                    ERROR_VARIABLE output
                    RESULT_VARIABLE status)
    string(REGEX REPLACE "[ \t\r\n]+" " " output "${output}")
    if(expected STREQUAL "fails")
        list(GET columns 4 named)
        if(status EQUAL 0)
            list(APPEND failures "${select}: selected, but has no row (${output})")
        elseif(NOT output MATCHES "${named}")
            list(APPEND failures "${select}: failed without naming the pair (${output})")
        endif()
        continue()
    endif()
    # The whole selection, anchored, its dots literal: a row selecting more files, or others, does not match.
    string(REPLACE "." "\\." expectedPattern "${expected}")
    if(NOT status EQUAL 0 OR NOT output MATCHES "-- selected ${expectedPattern} ?$")
        list(APPEND failures "${select}: expected ${expected} (${status}: ${output})")
    endif()
    string(REPLACE "," ";" files "${expected}")
    foreach(file IN LISTS files)
        if(NOT EXISTS "${SOURCE_DIR}/src/isoline/execution/${file}")
            list(APPEND failures "${select}: ${file} does not exist")
        endif()
    endforeach()
endforeach()
if(failures)
    string(REPLACE ";" "\n  " failures "${failures}")
    message(FATAL_ERROR "CPU feature probe selection:\n  ${failures}")
endif()
list(LENGTH expectations count)
message(STATUS "CPU feature probe selection: ${count} pairs as expected")
