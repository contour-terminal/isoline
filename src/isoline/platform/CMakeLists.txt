# SPDX-License-Identifier: Apache-2.0
#
# The platform layer, isoline::platform: every OS resource behind an interface. Its sources build into
# isoline_core; which implementation file of each seam a build has is its platform row's
# (cmake/IsolinePlatform.cmake), whose enumerators the parent directory chose from the compiler's target.

# The row as C++: ThisPlatform, PlatformTable's row of this build.
configure_file(ThisPlatform.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/platform/ThisPlatform.hpp" @ONLY)

isoline_platform_sources(core "${ISOLINE_PLATFORM_SYSTEM}" "${ISOLINE_PLATFORM_ARCHITECTURE}" isolinePlatformSources)
message(STATUS "[isoline] platform sources: ${isolinePlatformSources}")
# Every other row's file is the engine's on another platform, and hashed into the build identity there
# (cmake/IsolineBuildIdentity.cmake).
set(isolineOtherPlatformSources "")
foreach(row IN LISTS ISOLINE_PLATFORM_SOURCE_ROWS)
    if(row MATCHES "^core[|].*[|]([^|]+)$" AND NOT CMAKE_MATCH_1 IN_LIST isolinePlatformSources)
        list(APPEND isolineOtherPlatformSources "${CMAKE_CURRENT_SOURCE_DIR}/${CMAKE_MATCH_1}")
    endif()
endforeach()
list(REMOVE_DUPLICATES isolineOtherPlatformSources)
isoline_build_identity_alternatives(TARGET isoline_core FILES ${isolineOtherPlatformSources})
target_sources(isoline_core
    PRIVATE
        HardwareCapabilities.cpp
        InstructionCache.cpp
        JitMemory.cpp
        ShadowStackStatus.cpp
        VirtualMemory.cpp
        ${isolinePlatformSources}
    PUBLIC FILE_SET HEADERS
        FILES
            AlternateStack.hpp
            AuxiliaryVector.hpp
            ChainAction.hpp
            ControlFlowGuard.hpp
            FaultCodes.hpp
            FaultContext.hpp
            FaultInterception.hpp
            ForkHandlers.hpp
            HardwareCapabilities.hpp
            Immortal.hpp
            InstructionCache.hpp
            JitMemory.hpp
            Membarrier.hpp
            NativeFaultContext.hpp
            Platform.hpp
            PlatformTable.hpp
            ShadowStackStatus.hpp
            UnwindRegistration.hpp
            VirtualMemory.hpp
            "${PROJECT_BINARY_DIR}/include/isoline/platform/ThisPlatform.hpp")
