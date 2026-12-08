# SPDX-License-Identifier: Apache-2.0
#
# isoline_cpu_feature_probe_sources(): which files implement HostCpuFeatureProbe, cpuid() and the operating
# system's readers (readHardwareCapabilityWord(), readSysctlFlag(), readProcessorFeature()) for a build
# (src/isoline/execution/CpuFeatureProbe.hpp). A build is named by the compiler's target, never by
# CMAKE_SYSTEM_PROCESSOR: its architecture (X64, Arm64, or None for one without a compiler), its operating
# system (Linux, FreeBSD, Apple, Windows, or Unknown) and its compiler's frontend (Gnu or Msvc), as
# src/isoline/CMakeLists.txt and src/isoline/execution/CMakeLists.txt read them from the predefined macros.
#
# One row of ISOLINE_CPU_FEATURE_PROBE_ROWS per kind of build,
#     architecture|operating system|frontend|sources
# where `*` matches any, the sources are comma-separated and relative to src/isoline/execution, and the
# first matching row wins. A build no row matches fails the configure with a named message, so that an
# architecture with a compiler never falls back to the empty set silently. A new operating system is a row.

set(ISOLINE_CPU_FEATURE_PROBE_ROWS
    "X64|*|Msvc|CpuFeatureProbeX86_64.cpp,CpuidMsvc.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "X64|*|Gnu|CpuFeatureProbeX86_64.cpp,CpuidGnu.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Linux|*|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64Linux.cpp,CpuidNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|FreeBSD|*|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64FreeBSD.cpp,CpuidNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Apple|*|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64MacOS.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,ProcessorFeaturesNone.cpp"
    "Arm64|Windows|*|CpuFeatureProbeArm64.cpp,CpuFeatureProbeArm64Windows.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp"
    "None|*|*|CpuFeatureProbePortable.cpp,CpuidNone.cpp,HardwareCapabilitiesNone.cpp,SysctlNone.cpp,ProcessorFeaturesNone.cpp")

# Sets @p outputVariable to the sources of the first row matching @p architecture, @p operatingSystem and
# @p frontend; fails the configure when none does.
function(isoline_cpu_feature_probe_sources architecture operatingSystem frontend outputVariable)
    foreach(row IN LISTS ISOLINE_CPU_FEATURE_PROBE_ROWS)
        string(REPLACE "|" ";" columns "${row}")
        list(GET columns 0 rowArchitecture)
        list(GET columns 1 rowOperatingSystem)
        list(GET columns 2 rowFrontend)
        list(GET columns 3 rowSources)
        if((rowArchitecture STREQUAL "*" OR rowArchitecture STREQUAL architecture)
           AND (rowOperatingSystem STREQUAL "*" OR rowOperatingSystem STREQUAL operatingSystem)
           AND (rowFrontend STREQUAL "*" OR rowFrontend STREQUAL frontend))
            string(REPLACE "," ";" sources "${rowSources}")
            set(${outputVariable} "${sources}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    message(FATAL_ERROR "[isoline] no CPU feature probe row for architecture ${architecture} on operating "
                        "system ${operatingSystem} (frontend ${frontend}): add one to "
                        "ISOLINE_CPU_FEATURE_PROBE_ROWS (cmake/IsolineCpuFeatureProbe.cmake)")
endfunction()
