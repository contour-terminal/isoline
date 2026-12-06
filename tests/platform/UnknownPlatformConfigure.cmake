# SPDX-License-Identifier: Apache-2.0
#
# The platform row's selection (cmake/IsolinePlatform.cmake), in script mode:
#
#   cmake -P tests/platform/UnknownPlatformConfigure.cmake
#
# Each table is rows of inputs and the answer they must get; any row that gets another fails the script.
# The last check runs the script again (-DMODE=require) for a system without a row, and expects that
# configure to fail with the message naming the pair.

cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolinePlatform.cmake")

if(MODE STREQUAL "require")
    isoline_require_platform_row("${SYSTEM}" "${ARCHITECTURE}" system architecture)
    message(STATUS "row: ${system}, ${architecture}")
    return()
endif()

set(failures "")

# (system, architecture → the row's system and architecture, or `-` for none).
set(rowCases
    "Linux"     "X64"      "Linux"   "X64"
    "Linux"     "Arm64"    "Linux"   "Arm64"
    "Linux"     "riscv64"  "Linux"   "Other"
    "MacOS"     "Arm64"    "MacOS"   "Arm64"
    "MacOS"     "x86_64+arm64" "MacOS" "Other"
    "FreeBSD"   "X64"      "FreeBSD" "X64"
    "Windows"   "ARM64"    "Windows" "Other"
    "Windows"   "Arm64"    "Windows" "Arm64"
    "Haiku"     "X64"      "-"       "-"
    "NetBSD"    "Arm64"    "-"       "-"
    "<unrecognized>" "X64" "-"       "-")
while(rowCases)
    list(POP_FRONT rowCases system architecture expectedSystem expectedArchitecture)
    isoline_platform_row("${system}" "${architecture}" actualSystem actualArchitecture error)
    if(expectedSystem STREQUAL "-")
        if(NOT error MATCHES "no platform row for [(]${system}, ")
            list(APPEND failures "(${system}, ${architecture}): expected a refusal naming the pair, got '${error}'")
        endif()
        if(NOT actualSystem STREQUAL "" OR NOT actualArchitecture STREQUAL "")
            list(APPEND failures "(${system}, ${architecture}): a refusal must name no row")
        endif()
    elseif(NOT error STREQUAL "" OR NOT actualSystem STREQUAL expectedSystem
           OR NOT actualArchitecture STREQUAL expectedArchitecture)
        list(APPEND failures "(${system}, ${architecture}): got (${actualSystem}, ${actualArchitecture}) '${error}', "
                             "expected (${expectedSystem}, ${expectedArchitecture})")
    endif()
endwhile()

# (kind, system, architecture → the files, `,`-separated).
set(sourceCases
    "core" "Linux"   "X64"   "VirtualMemoryPosix.cpp,HardwareCapabilitiesNone.cpp,JitMemoryNone.cpp,InstructionCacheCoherent.cpp,MembarrierLinux.cpp,FaultContextLinuxX86_64.cpp,FaultInterceptionPosix.cpp,ForkHandlersPosix.cpp,AlternateStackPosix.cpp,AuxiliaryVectorLinux.cpp,ControlFlowGuardNone.cpp,UnwindRegistrationNone.cpp,ShadowStackStatusLinux.cpp"
    "core" "Linux"   "Arm64" "VirtualMemoryPosix.cpp,HardwareCapabilitiesLinuxArm64.cpp,JitMemoryNone.cpp,InstructionCacheClearCacheArm64.cpp,MembarrierLinux.cpp,FaultContextLinuxArm64.cpp,FaultInterceptionPosix.cpp,ForkHandlersPosix.cpp,AlternateStackPosix.cpp,AuxiliaryVectorLinux.cpp,ControlFlowGuardNone.cpp,UnwindRegistrationNone.cpp,ShadowStackStatusLinux.cpp"
    "core" "Linux"   "Other" "VirtualMemoryPosix.cpp,HardwareCapabilitiesNone.cpp,JitMemoryNone.cpp,InstructionCacheCoherent.cpp,MembarrierLinux.cpp,FaultContextNone.cpp,FaultInterceptionPosix.cpp,ForkHandlersPosix.cpp,AlternateStackPosix.cpp,AuxiliaryVectorLinux.cpp,ControlFlowGuardNone.cpp,UnwindRegistrationNone.cpp,ShadowStackStatusNone.cpp"
    "core" "FreeBSD" "Arm64" "VirtualMemoryPosix.cpp,HardwareCapabilitiesNone.cpp,JitMemoryNone.cpp,InstructionCacheClearCacheArm64.cpp,MembarrierNone.cpp,FaultContextFreeBSDArm64.cpp,FaultInterceptionPosix.cpp,ForkHandlersPosix.cpp,AlternateStackPosix.cpp,AuxiliaryVectorNone.cpp,ControlFlowGuardNone.cpp,UnwindRegistrationNone.cpp,ShadowStackStatusNone.cpp"
    "core" "MacOS"   "X64"   "VirtualMemoryPosix.cpp,HardwareCapabilitiesNone.cpp,JitMemoryMacOS.cpp,InstructionCacheCoherent.cpp,MembarrierNone.cpp,FaultContextMacOSX86_64.cpp,FaultInterceptionPosix.cpp,ForkHandlersPosix.cpp,AlternateStackPosix.cpp,AuxiliaryVectorNone.cpp,ControlFlowGuardNone.cpp,UnwindRegistrationNone.cpp,ShadowStackStatusNone.cpp"
    "core" "MacOS"   "Arm64" "VirtualMemoryPosix.cpp,HardwareCapabilitiesNone.cpp,JitMemoryMacOS.cpp,InstructionCacheMacOSArm64.cpp,MembarrierNone.cpp,FaultContextMacOSArm64.cpp,FaultInterceptionPosix.cpp,ForkHandlersPosix.cpp,AlternateStackPosix.cpp,AuxiliaryVectorNone.cpp,ControlFlowGuardNone.cpp,UnwindRegistrationNone.cpp,ShadowStackStatusNone.cpp"
    "core" "Windows" "X64"   "VirtualMemoryWindows.cpp,HardwareCapabilitiesNone.cpp,JitMemoryNone.cpp,InstructionCacheCoherent.cpp,MembarrierNone.cpp,FaultContextWindowsX86_64.cpp,FaultInterceptionWindows.cpp,ForkHandlersNone.cpp,AlternateStackNone.cpp,AuxiliaryVectorNone.cpp,ControlFlowGuardWindows.cpp,UnwindRegistrationWindows.cpp,ShadowStackStatusWindows.cpp"
    "core" "Windows" "Arm64" "VirtualMemoryWindows.cpp,HardwareCapabilitiesNone.cpp,JitMemoryNone.cpp,InstructionCacheWindowsArm64.cpp,MembarrierNone.cpp,FaultContextWindowsArm64.cpp,FaultInterceptionWindows.cpp,ForkHandlersNone.cpp,AlternateStackNone.cpp,AuxiliaryVectorNone.cpp,ControlFlowGuardWindows.cpp,UnwindRegistrationWindows.cpp,ShadowStackStatusNone.cpp"
    "test" "Windows" "X64"   "testing/BackedMemoryWindows.cpp,testing/VirtualUnwindWindows.cpp,testing/VirtualUnwindWindowsX64.cpp"
    "test" "Windows" "Arm64" "testing/BackedMemoryWindows.cpp,testing/VirtualUnwindWindows.cpp,testing/VirtualUnwindWindowsArm64.cpp"
    "test" "Linux"   "Arm64" "testing/BackedMemoryPosix.cpp,testing/VirtualUnwindNone.cpp")
while(sourceCases)
    list(POP_FRONT sourceCases kind system architecture expected)
    isoline_platform_sources("${kind}" "${system}" "${architecture}" actual)
    list(JOIN actual "," actual)
    if(NOT actual STREQUAL expected)
        list(APPEND failures "${kind} sources of (${system}, ${architecture}): '${actual}', expected '${expected}'")
    endif()
endwhile()

# For every row and kind, the files it selects and its alternatives (isoline_platform_alternatives()) partition
# the kind's files, each of which exists: the build identity hashes what a row selects and excuses only its
# alternatives (src/isoline/platform/CMakeLists.txt), so a file added to ISOLINE_PLATFORM_SOURCE_ROWS is one
# or the other on every row, never neither, never both.
set(platformDirectory "${CMAKE_CURRENT_LIST_DIR}/../../src/isoline/platform")
foreach(kind IN ITEMS core test)
    set(kindFiles "")
    foreach(row IN LISTS ISOLINE_PLATFORM_SOURCE_ROWS)
        if(row MATCHES "^${kind}[|].*[|]([^|]+)$")
            list(APPEND kindFiles "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES kindFiles)
    foreach(file IN LISTS kindFiles)
        if(NOT EXISTS "${platformDirectory}/${file}")
            list(APPEND failures "${kind} row file ${file} does not exist under src/isoline/platform/")
        endif()
    endforeach()
    foreach(system IN LISTS ISOLINE_PLATFORM_SYSTEMS)
        foreach(architecture IN LISTS ISOLINE_PLATFORM_ARCHITECTURES ITEMS Other)
            isoline_platform_sources("${kind}" "${system}" "${architecture}" selected)
            isoline_platform_alternatives("${kind}" "${system}" "${architecture}" alternatives)
            foreach(file IN LISTS kindFiles)
                set(roles "")
                if(file IN_LIST selected)
                    list(APPEND roles selected)
                endif()
                if(file IN_LIST alternatives)
                    list(APPEND roles alternative)
                endif()
                list(LENGTH roles count)
                if(NOT count EQUAL 1)
                    list(JOIN roles " and " roles)
                    list(APPEND failures "${kind} file ${file} on (${system}, ${architecture}): '${roles}', "
                                         "expected exactly one of selected and alternative")
                endif()
            endforeach()
        endforeach()
    endforeach()
endforeach()

# A configure for a system without a row fails, naming the pair; one with a row passes.
foreach(case IN ITEMS "Haiku|X64|1" "Linux|riscv64|0")
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 system)
    list(GET fields 1 architecture)
    list(GET fields 2 expectedFailure)
    execute_process(COMMAND "${CMAKE_COMMAND}" -DMODE=require "-DSYSTEM=${system}" "-DARCHITECTURE=${architecture}"
                            -P "${CMAKE_CURRENT_LIST_FILE}"
                    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(expectedFailure)
        if(result EQUAL 0 OR NOT output MATCHES "no platform row for [(]${system}, ${architecture}[)]")
            list(APPEND failures "configure for (${system}, ${architecture}) must fail naming the pair: ${result} ${output}")
        endif()
    elseif(NOT result EQUAL 0 OR NOT output MATCHES "row: ${system}, Other")
        list(APPEND failures "configure for (${system}, ${architecture}) must pass to Other: ${result} ${output}")
    endif()
endforeach()

if(failures)
    list(JOIN failures "\n  " text)
    message(FATAL_ERROR "platform selection:\n  ${text}")
endif()
message(STATUS "platform selection: every row as expected")
