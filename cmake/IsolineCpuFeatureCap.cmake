# SPDX-License-Identifier: Apache-2.0
#
# isoline_cpu_feature_cap_sources(): which files implement cpuFeatureCapInForce() for a build
# (src/isoline/execution/CpuFeatureCap.hpp). The cap is the tests' (issue #178): with ISOLINE_TEST_CPU_FEATURE_CAP
# on, which is its default only where ISOLINE_TESTING is, the operating system's file reads the environment
# variable ISOLINE_CPU_FEATURE_CAP; with it off, CpuFeatureCapNone.cpp answers none and the environment is never
# read, so that a library built without the tests has no knob that lowers its code selection.
#
# One row of ISOLINE_CPU_FEATURE_CAP_ROWS per kind of build,
#     enabled|operating system|sources
# where enabled is ON or OFF, `*` matches any operating system (Linux, FreeBSD, Apple, Windows or Unknown, as
# src/isoline/CMakeLists.txt names it), the sources are comma-separated and relative to src/isoline/execution,
# and the first matching row wins.

set(ISOLINE_CPU_FEATURE_CAP_ROWS
    "OFF|*|CpuFeatureCapNone.cpp"
    "ON|Windows|CpuFeatureCapOrAbort.cpp,CpuFeatureCapWindows.cpp"
    "ON|Apple|CpuFeatureCapOrAbort.cpp,CpuFeatureCapMacOS.cpp"
    "ON|FreeBSD|CpuFeatureCapOrAbort.cpp,CpuFeatureCapFreeBsd.cpp"
    "ON|*|CpuFeatureCapOrAbort.cpp,CpuFeatureCapPosix.cpp")

# Sets @p outputVariable to the sources of the first row matching @p enabled (a CMake boolean) and
# @p operatingSystem.
function(isoline_cpu_feature_cap_sources enabled operatingSystem outputVariable)
    if(enabled)
        set(enabled ON)
    else()
        set(enabled OFF)
    endif()
    foreach(row IN LISTS ISOLINE_CPU_FEATURE_CAP_ROWS)
        string(REPLACE "|" ";" columns "${row}")
        list(GET columns 0 rowEnabled)
        list(GET columns 1 rowOperatingSystem)
        list(GET columns 2 rowSources)
        if(rowEnabled STREQUAL enabled
           AND (rowOperatingSystem STREQUAL "*" OR rowOperatingSystem STREQUAL operatingSystem))
            string(REPLACE "," ";" sources "${rowSources}")
            set(${outputVariable} "${sources}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    message(FATAL_ERROR "[isoline] no CPU feature cap row for ${enabled} on operating system ${operatingSystem}: "
                        "add one to ISOLINE_CPU_FEATURE_CAP_ROWS (cmake/IsolineCpuFeatureCap.cmake)")
endfunction()
