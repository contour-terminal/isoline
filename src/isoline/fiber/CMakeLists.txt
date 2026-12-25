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
# The target's extra backends follow the host's (ISOLINE_FIBER_EXTRA_BACKEND_ROWS), and the None backend, compiled
# into every build (backendOf(FiberBackend::None) always answers), comes last. A C library without makecontext, as
# musl, which only declares it, gets no UContext beside its own backend.
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("
    #include <ucontext.h>
    int main()
    {
        ucontext_t context;
        ucontext_t other;
        makecontext(&context, nullptr, 0);
        return getcontext(&context) + swapcontext(&other, &context);
    }" ISOLINE_HAS_UCONTEXT)
set(isolineExtraFiberRows ${ISOLINE_FIBER_EXTRA_BACKEND_ROWS})
if(NOT ISOLINE_HAS_UCONTEXT)
    list(FILTER isolineExtraFiberRows EXCLUDE REGEX "[|]UContext[|]")
endif()
isoline_fiber_extra_backends(isolineExtraFiberBackends isolineExtraFiberSources "${isolineKernelArchitecture}"
                             "${isolineTargetOperatingSystem}" "${isolineBarrierFrontend}"
                             "${isolineExtraFiberRows}")
set(isolineCompiledFiberBackends ${isolineFiberBackend} ${isolineExtraFiberBackends})
set(isolineCompiledFiberSources ${isolineFiberBackendSources} ${isolineExtraFiberSources} fiber/FiberBackendNone.cpp)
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
foreach(source IN ITEMS SwitchFiber.cpp FiberUContext.cpp FiberWindows.cpp)
    if("fiber/${source}" IN_LIST isolineCompiledFiberSources)
        list(APPEND isolineFiberSwitchSiteSources ${source})
    endif()
endforeach()
set_source_files_properties(${isolineFiberSwitchSiteSources} TARGET_DIRECTORY isoline_core
    PROPERTIES COMPILE_DEFINITIONS "ISOLINE_FIBER_SWITCH_SITE=${isolineFiberSwitchSite}")
# <windows.h>'s min and max macros would rewrite std::numeric_limits<>::max() in the headers that follow it (as
# execution/StackBoundsWindows.cpp's).
if("fiber/FiberWindows.cpp" IN_LIST isolineCompiledFiberSources)
    set_property(SOURCE FiberWindows.cpp TARGET_DIRECTORY isoline_core
        APPEND PROPERTY COMPILE_DEFINITIONS NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
# The switch sites outside this directory, the scheduler's and the store's (scripts/check-thread-local.py's
# SWITCH_SITES), take the same definition.
set(ISOLINE_FIBER_SWITCH_SITE_DEFINITION "ISOLINE_FIBER_SWITCH_SITE=${isolineFiberSwitchSite}" PARENT_SCOPE)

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
# in the architecture's assembly: the Switch backend's System V or AAPCS64, or MASM for Windows x64, whose
# convention keeps rdi, rsi and xmm6 to xmm15 besides; a build without one compiles a stub its skipped cases never
# call. Relative to the parent directory, whose unit-test binary takes them; the MASM probe is an object library of
# its own, since MASM takes none of the compilers' options (as the shared copy kernel's, src/isoline/CMakeLists.txt).
if(isolineTargetOperatingSystem STREQUAL "Windows" AND isolineKernelArchitecture STREQUAL "x86_64"
   AND isolineBarrierFrontend STREQUAL "MSVC")
    enable_language(ASM_MASM)
    add_library(isoline_fiber_probe OBJECT testing/CalleeSavedProbeX86_64.asm)
    if(ISOLINE_WERROR)
        target_compile_options(isoline_fiber_probe PRIVATE /WX)
    endif()
    set(isolineFiberProbe $<TARGET_OBJECTS:isoline_fiber_probe>)
elseif(isolineFiberBackendSources MATCHES "SwitchX86_64[.]S")
    set(isolineFiberProbe fiber/testing/CalleeSavedProbeX86_64.S)
elseif(isolineFiberBackendSources MATCHES "SwitchArm64[.]S")
    set(isolineFiberProbe fiber/testing/CalleeSavedProbeArm64.S)
else()
    set(isolineFiberProbe fiber/testing/CalleeSavedProbeNone.cpp)
endif()
# What the OS knows of a fiber (testing/OsFiberState.hpp): Windows' own fibers, nothing elsewhere.
if(isolineTargetOperatingSystem STREQUAL "Windows")
    set(isolineOsFiberState fiber/testing/OsFiberStateWindows.cpp)
    # The parent directory makes the unit-test binary, so the property is set in its scope.
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/testing/OsFiberStateWindows.cpp" DIRECTORY ..
        PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
else()
    set(isolineOsFiberState fiber/testing/OsFiberStateNone.cpp)
endif()
set(isolineFiberTestSources ${isolineFiberProbe} ${isolineOsFiberState} PARENT_SCOPE)
