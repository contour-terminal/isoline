# SPDX-License-Identifier: Apache-2.0

# isoline::fiber (P12 D3, D4, D5, D7): fiber stacks and their pool, the switch backends, the fibers' shadow
# stacks and the sanitizers' hooks. Each platform's half is one file, chosen here from the compiler's target, so
# that no source selects with #ifdef: the backend by cmake/IsolineFiberBackend.cmake's rows (keyed by the
# architecture, target operating system and front end the parent directory decided), the shadow-stack allocator
# by operating system, and the sanitizer hooks by ISOLINE_SANITIZE.
include(IsolineFiberBackend)
isoline_fiber_backend_decision(isolineFiberBackend isolineFiberBackendSources isolineFiberBackendRefusal
                               "${isolineKernelArchitecture}" "${isolineTargetOperatingSystem}"
                               "${isolineBarrierFrontend}" "${ISOLINE_FIBER_BACKEND_ROWS}")
if(isolineFiberBackendRefusal)
    message(FATAL_ERROR "[isoline] ${isolineFiberBackendRefusal} (cmake/IsolineFiberBackend.cmake)")
endif()
# The None backend is compiled into every build (backendOf(FiberBackend::None) always answers), after the host's.
set(isolineCompiledFiberBackends ${isolineFiberBackend})
set(isolineCompiledFiberSources ${isolineFiberBackendSources} fiber/FiberBackendNone.cpp)
list(APPEND isolineCompiledFiberBackends None)
list(REMOVE_DUPLICATES isolineCompiledFiberBackends)
list(REMOVE_DUPLICATES isolineCompiledFiberSources)
list(TRANSFORM isolineCompiledFiberBackends PREPEND "FiberBackend::" OUTPUT_VARIABLE isolineCompiledFiberBackendList)
list(JOIN isolineCompiledFiberBackendList ", " isolineCompiledFiberBackendList)
message(STATUS "[isoline] fiber backend: ${isolineFiberBackend} (${isolineFiberBackendSources})")
configure_file(FiberBackendChoice.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/fiber/FiberBackendChoice.hpp" @ONLY)

# The assembly is chosen by the C++ compiler's target, so the assembler assembles for that target (as the shared
# copy kernel's, src/isoline/CMakeLists.txt).
if(isolineFiberBackendSources MATCHES "[.]S(;|$)")
    if(CMAKE_CXX_COMPILER_TARGET AND NOT CMAKE_ASM_COMPILER_TARGET)
        set(CMAKE_ASM_COMPILER_TARGET "${CMAKE_CXX_COMPILER_TARGET}")
    endif()
    enable_language(ASM)
endif()

# Linux maps a fiber its own shadow stack (map_shadow_stack(2)); every other system has none to map.
if(isolineTargetOperatingSystem STREQUAL "Linux")
    set(isolineShadowStackAllocator ShadowStackAllocatorLinux.cpp)
else()
    set(isolineShadowStackAllocator ShadowStackAllocatorNone.cpp)
endif()

# The sanitizer's hooks, by ISOLINE_SANITIZE (validated by cmake/IsolinePedantic.cmake): sanitizer | source |
# FiberSanitizerHooks. A build without one compiles no source: its hooks are FiberSanitizer.hpp's inline no-ops,
# so that the switch sites call nothing around the switch (D20).
set(isolineFiberSanitizerRows "address|FiberSanitizerAddress.cpp|Present" "thread|FiberSanitizerThread.cpp|Present"
                              "||Absent")
set(isolineFiberSanitizer "")
set(isolineFiberSanitizerHooks "")
foreach(row IN LISTS isolineFiberSanitizerRows)
    if(NOT row MATCHES "^([^|]*)[|]([^|]*)[|]([^|]*)$")
        message(FATAL_ERROR "[isoline] the fiber sanitizer row '${row}' is no 'sanitizer|source|hooks'")
    endif()
    if("${CMAKE_MATCH_1}" STREQUAL "${ISOLINE_SANITIZE}")
        set(isolineFiberSanitizer "${CMAKE_MATCH_2}")
        set(isolineFiberSanitizerHooks "${CMAKE_MATCH_3}")
    endif()
endforeach()
if(NOT isolineFiberSanitizerHooks)
    message(FATAL_ERROR "[isoline] no fiber sanitizer row for ISOLINE_SANITIZE '${ISOLINE_SANITIZE}'")
endif()
configure_file(FiberSanitizerChoice.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/fiber/FiberSanitizerChoice.hpp"
               @ONLY)

# A switch site is never inlined (D7): the front end's spelling of noinline.
if(isolineBarrierFrontend STREQUAL "MSVC")
    set(isolineFiberSwitchSite "__declspec(noinline)")
else()
    set(isolineFiberSwitchSite "[[gnu::noinline]]")
endif()
set(isolineFiberSwitchSiteSources Fiber.cpp)
if("fiber/SwitchFiber.cpp" IN_LIST isolineFiberBackendSources)
    list(APPEND isolineFiberSwitchSiteSources SwitchFiber.cpp)
endif()
set_source_files_properties(${isolineFiberSwitchSiteSources} TARGET_DIRECTORY isoline_core
    PROPERTIES COMPILE_DEFINITIONS "ISOLINE_FIBER_SWITCH_SITE=${isolineFiberSwitchSite}")

# The files the choices above take on another platform are the engine's there, and hashed into the build identity
# there (cmake/IsolineBuildIdentity.cmake).
set(isolineOtherFiberSources ${ISOLINE_FIBER_BACKEND_SOURCES})
list(REMOVE_ITEM isolineOtherFiberSources ${isolineCompiledFiberSources})
foreach(source IN ITEMS ShadowStackAllocatorLinux.cpp ShadowStackAllocatorNone.cpp FiberSanitizerAddress.cpp
                        FiberSanitizerThread.cpp)
    if(NOT source STREQUAL isolineShadowStackAllocator AND NOT source STREQUAL isolineFiberSanitizer)
        list(APPEND isolineOtherFiberSources fiber/${source})
    endif()
endforeach()
isoline_build_identity_alternatives(TARGET isoline_core FILES ${isolineOtherFiberSources})

list(TRANSFORM isolineCompiledFiberSources PREPEND "${PROJECT_SOURCE_DIR}/src/isoline/")
target_sources(isoline_core
    PRIVATE
        ${isolineCompiledFiberSources}
        ${isolineShadowStackAllocator}
        ${isolineFiberSanitizer}
        Fiber.cpp
        FiberBackend.cpp
        FiberStack.cpp
        FiberStackAllocator.cpp
    PUBLIC FILE_SET HEADERS
        FILES
            Fiber.hpp
            FiberBackend.hpp
            FiberError.hpp
            FiberSanitizer.hpp
            FiberStack.hpp
            FiberStackAllocator.hpp
            ShadowStackAllocator.hpp
            SwitchFiberAbi.hpp
            "${PROJECT_BINARY_DIR}/include/isoline/fiber/FiberBackendChoice.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/fiber/FiberSanitizerChoice.hpp")

# The fiber tests' probes of the callee-saved registers and the shadow-stack pointer (testing/CalleeSavedProbe.hpp),
# in the Switch backend's assembly; a build without it compiles a stub its skipped cases never call. Relative to
# the parent directory, whose unit-test binary takes them.
if(isolineFiberBackendSources MATCHES "SwitchX86_64[.]S")
    set(isolineFiberTestSources fiber/testing/CalleeSavedProbeX86_64.S PARENT_SCOPE)
elseif(isolineFiberBackendSources MATCHES "SwitchArm64[.]S")
    set(isolineFiberTestSources fiber/testing/CalleeSavedProbeArm64.S PARENT_SCOPE)
else()
    set(isolineFiberTestSources fiber/testing/CalleeSavedProbeNone.cpp PARENT_SCOPE)
endif()
