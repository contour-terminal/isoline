# SPDX-License-Identifier: Apache-2.0
#
# The platform row of a build (src/isoline/platform/PlatformTable.hpp), as data: which (operating system,
# architecture) the compiler targets names one row, and that row names the implementation file of each
# platform seam. src/isoline/platform/CMakeLists.txt calls it with what the compiler's predefined macros
# say; tests/platform/UnknownPlatformConfigure.cmake calls it with forced pairs, in script mode.
include_guard(GLOBAL)

# The OperatingSystem and Architecture enumerators (src/isoline/platform/Platform.hpp) a pair may name; any
# other architecture is Other, and any other system has no row.
set(ISOLINE_PLATFORM_SYSTEMS Linux MacOS FreeBSD Windows)
set(ISOLINE_PLATFORM_ARCHITECTURES X64 Arm64)

# The implementation file of each seam, one row per (seam, system, architecture, file), `*` matching any
# system or architecture; a seam's first matching row is the build's. `core` files build into isoline_core,
# `test` files into isoline_test. Relative to src/isoline/platform/.
set(ISOLINE_PLATFORM_SOURCE_ROWS
    "core|VirtualMemory|Windows|*|VirtualMemoryWindows.cpp"
    "core|VirtualMemory|*|*|VirtualMemoryPosix.cpp"
    "core|HardwareCapabilities|Linux|Arm64|HardwareCapabilitiesLinuxArm64.cpp"
    "core|HardwareCapabilities|*|*|HardwareCapabilitiesNone.cpp"
    "core|JitMemory|MacOS|*|JitMemoryMacOS.cpp"
    "core|JitMemory|*|*|JitMemoryNone.cpp"
    "core|InstructionCache|Linux|Arm64|InstructionCacheClearCacheArm64.cpp"
    "core|InstructionCache|FreeBSD|Arm64|InstructionCacheClearCacheArm64.cpp"
    "core|InstructionCache|MacOS|Arm64|InstructionCacheMacOSArm64.cpp"
    "core|InstructionCache|Windows|Arm64|InstructionCacheWindowsArm64.cpp"
    "core|InstructionCache|*|*|InstructionCacheCoherent.cpp"
    "core|Membarrier|Linux|*|MembarrierLinux.cpp"
    "core|Membarrier|*|*|MembarrierNone.cpp"
    "core|FaultContext|Linux|X64|FaultContextLinuxX86_64.cpp"
    "core|FaultContext|Linux|Arm64|FaultContextLinuxArm64.cpp"
    "core|FaultContext|MacOS|X64|FaultContextMacOSX86_64.cpp"
    "core|FaultContext|MacOS|Arm64|FaultContextMacOSArm64.cpp"
    "core|FaultContext|FreeBSD|X64|FaultContextFreeBSDX86_64.cpp"
    "core|FaultContext|FreeBSD|Arm64|FaultContextFreeBSDArm64.cpp"
    "core|FaultContext|Windows|X64|FaultContextWindowsX86_64.cpp"
    "core|FaultContext|Windows|Arm64|FaultContextWindowsArm64.cpp"
    "core|FaultContext|*|*|FaultContextNone.cpp"
    "core|FaultInterception|Windows|*|FaultInterceptionWindows.cpp"
    "core|FaultInterception|*|*|FaultInterceptionPosix.cpp"
    "core|ForkHandlers|Windows|*|ForkHandlersNone.cpp"
    "core|ForkHandlers|*|*|ForkHandlersPosix.cpp"
    "core|AlternateStack|Windows|*|AlternateStackNone.cpp"
    "core|AlternateStack|*|*|AlternateStackPosix.cpp"
    "core|AuxiliaryVector|Linux|*|AuxiliaryVectorLinux.cpp"
    "core|AuxiliaryVector|*|*|AuxiliaryVectorNone.cpp"
    "core|ControlFlowGuard|Windows|X64|ControlFlowGuardWindows.cpp"
    "core|ControlFlowGuard|Windows|Arm64|ControlFlowGuardWindows.cpp"
    "core|ControlFlowGuard|*|*|ControlFlowGuardNone.cpp"
    "core|UnwindRegistration|Windows|X64|UnwindRegistrationWindows.cpp"
    "core|UnwindRegistration|Windows|Arm64|UnwindRegistrationWindows.cpp"
    "core|UnwindRegistration|*|*|UnwindRegistrationNone.cpp"
    "core|ShadowStackStatus|Linux|X64|ShadowStackStatusLinux.cpp"
    "core|ShadowStackStatus|Linux|Arm64|ShadowStackStatusLinux.cpp"
    "core|ShadowStackStatus|Windows|X64|ShadowStackStatusWindows.cpp"
    "core|ShadowStackStatus|*|*|ShadowStackStatusNone.cpp"
    "test|BackedMemory|Windows|*|testing/BackedMemoryWindows.cpp"
    "test|BackedMemory|*|*|testing/BackedMemoryPosix.cpp"
    "test|VirtualUnwindShared|Windows|*|testing/VirtualUnwindWindows.cpp"
    "test|VirtualUnwind|Windows|X64|testing/VirtualUnwindWindowsX64.cpp"
    "test|VirtualUnwind|Windows|Arm64|testing/VirtualUnwindWindowsArm64.cpp"
    "test|VirtualUnwind|*|*|testing/VirtualUnwindNone.cpp")

## @brief The platform row of (@p system, @p architecture).
##
## isoline_platform_row(<system> <architecture> <outSystem> <outArchitecture> <outError>)
## Sets <outSystem> and <outArchitecture> to the row's enumerators: <system> itself, and <architecture>
## itself or Other when it is none of ISOLINE_PLATFORM_ARCHITECTURES. A <system> without a row sets
## <outError> to the message naming the pair, and both enumerators empty; otherwise <outError> is empty.
function(isoline_platform_row system architecture outSystem outArchitecture outError)
    if(NOT system IN_LIST ISOLINE_PLATFORM_SYSTEMS)
        set(${outSystem} "" PARENT_SCOPE)
        set(${outArchitecture} "" PARENT_SCOPE)
        list(JOIN ISOLINE_PLATFORM_SYSTEMS ", " systems)
        string(CONCAT message
            "[isoline] no platform row for (${system}, ${architecture}): the operating systems with one are ${systems}. "
            "A new one is an OperatingSystem enumerator (src/isoline/platform/Platform.hpp), its rows of "
            "PlatformTable (PlatformTable.hpp) and of ISOLINE_PLATFORM_SOURCE_ROWS (cmake/IsolinePlatform.cmake)")
        set(${outError} "${message}" PARENT_SCOPE)
        return()
    endif()
    set(${outSystem} "${system}" PARENT_SCOPE)
    if(architecture IN_LIST ISOLINE_PLATFORM_ARCHITECTURES)
        set(${outArchitecture} "${architecture}" PARENT_SCOPE)
    else()
        set(${outArchitecture} Other PARENT_SCOPE)
    endif()
    set(${outError} "" PARENT_SCOPE)
endfunction()

## @brief isoline_platform_row(), failing the configure for a system without a row.
##
## isoline_require_platform_row(<system> <architecture> <outSystem> <outArchitecture>)
function(isoline_require_platform_row system architecture outSystem outArchitecture)
    isoline_platform_row("${system}" "${architecture}" rowSystem rowArchitecture error)
    if(error)
        message(FATAL_ERROR "${error}")
    endif()
    set(${outSystem} "${rowSystem}" PARENT_SCOPE)
    set(${outArchitecture} "${rowArchitecture}" PARENT_SCOPE)
endfunction()

## @brief The implementation files of one row's seams.
##
## isoline_platform_sources(<kind> <system> <architecture> <outVar>)
## Sets <outVar> to the files of kind <kind> (core or test) that ISOLINE_PLATFORM_SOURCE_ROWS selects for
## the row (<system>, <architecture>): one per seam, its first matching row.
function(isoline_platform_sources kind system architecture outVar)
    set(seams "")
    set(sources "")
    foreach(row IN LISTS ISOLINE_PLATFORM_SOURCE_ROWS)
        string(REPLACE "|" ";" fields "${row}")
        list(GET fields 0 rowKind)
        list(GET fields 1 seam)
        list(GET fields 2 rowSystem)
        list(GET fields 3 rowArchitecture)
        list(GET fields 4 source)
        if(NOT rowKind STREQUAL kind OR seam IN_LIST seams)
            continue()
        endif()
        if((rowSystem STREQUAL "*" OR rowSystem STREQUAL system)
           AND (rowArchitecture STREQUAL "*" OR rowArchitecture STREQUAL architecture))
            list(APPEND seams "${seam}")
            list(APPEND sources "${source}")
        endif()
    endforeach()
    set(${outVar} "${sources}" PARENT_SCOPE)
endfunction()

## @brief The implementation files of kind <kind> another row selects in place of this row's.
##
## isoline_platform_alternatives(<kind> <system> <architecture> <outVar>)
## Sets <outVar> to every file of kind <kind> (core or test) that ISOLINE_PLATFORM_SOURCE_ROWS names but
## does not select for the row (<system>, <architecture>), each once: a file this build cannot compile, so
## one that cannot change what it compiles. With isoline_platform_sources()'s, they partition the kind's
## files.
function(isoline_platform_alternatives kind system architecture outVar)
    isoline_platform_sources("${kind}" "${system}" "${architecture}" selected)
    set(alternatives "")
    foreach(row IN LISTS ISOLINE_PLATFORM_SOURCE_ROWS)
        string(REPLACE "|" ";" fields "${row}")
        list(GET fields 0 rowKind)
        list(GET fields 4 source)
        if(rowKind STREQUAL kind AND NOT source IN_LIST selected)
            list(APPEND alternatives "${source}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES alternatives)
    set(${outVar} "${alternatives}" PARENT_SCOPE)
endfunction()
