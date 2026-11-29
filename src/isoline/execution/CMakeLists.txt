# SPDX-License-Identifier: Apache-2.0

# isoline::execution: what runs compiled code. Sealed executable memory (ICodeMemory, PlatformCodeMemory,
# whose platform half is platform/'s seams), the calling thread's stack bounds and the native-stack
# arithmetic (IStackBounds), the running CPU's features (ICpuFeatureProbe), the runtime stubs generated code
# calls, and the guard-page code registry and fault classification. Each platform's half is one file, chosen
# here from the compiler's target (as runtime/'s FloatControl rows are), so that no source selects with
# #ifdef: the stack bounds by operating system, and the CPU probe by architecture, operating system and, on
# x86-64, the compiler's frontend for CPUID's intrinsic.
# The target operating system, once, from the compiler's predefined macros; every chain below is keyed off it.
check_cxx_symbol_exists(__FreeBSD__ "" ISOLINE_TARGET_FREEBSD)
# perf's profiler files (Profiler.hpp) are Linux's: every other host's sink refuses profiler output.
check_cxx_symbol_exists(__linux__ "" ISOLINE_TARGET_LINUX)
if(ISOLINE_TARGET_LINUX)
    set(isolineProfilerSink ProfilerSinkLinux.cpp)
else()
    set(isolineProfilerSink ProfilerSinkPortable.cpp)
endif()
if(ISOLINE_TARGET_WINDOWS)
    set(isolineTargetOperatingSystem Windows)
elseif(ISOLINE_TARGET_APPLE)
    set(isolineTargetOperatingSystem Apple)
elseif(ISOLINE_TARGET_FREEBSD)
    set(isolineTargetOperatingSystem FreeBSD)
elseif(ISOLINE_TARGET_LINUX)
    set(isolineTargetOperatingSystem Linux)
else()
    set(isolineTargetOperatingSystem Unknown)
endif()
# FreeBSD's thread stack query is another function in another header than Linux's (pthread_np.h).
if(isolineTargetOperatingSystem STREQUAL "Windows")
    set(isolineStackBounds StackBoundsWindows.cpp)
    # <windows.h>'s min and max macros would rewrite std::numeric_limits<>::max() in the headers that follow it.
    set_source_files_properties(StackBoundsWindows.cpp TARGET_DIRECTORY isoline_core
        PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
elseif(isolineTargetOperatingSystem STREQUAL "Apple")
    set(isolineStackBounds StackBoundsMacOS.cpp StackBoundsKeyPosix.cpp)
elseif(isolineTargetOperatingSystem STREQUAL "FreeBSD")
    set(isolineStackBounds StackBoundsFreeBsd.cpp StackBoundsKeyPosix.cpp)
else()
    set(isolineStackBounds StackBoundsPosix.cpp StackBoundsKeyPosix.cpp)
endif()
# The CPU probe's row (cmake/IsolineCpuFeatureProbe.cmake), by the compiler's target architecture, operating
# system and frontend; a build of a compiled architecture on an operating system without a row fails here.
if(isolineHostArchitecture)
    set(isolineProbeArchitecture ${isolineHostArchitecture})
else()
    set(isolineProbeArchitecture None)
endif()
if(MSVC)
    set(isolineCompilerFrontend Msvc)
else()
    set(isolineCompilerFrontend Gnu)
endif()
include(IsolineCpuFeatureProbe)
isoline_cpu_feature_probe_sources(
    ${isolineProbeArchitecture} ${isolineTargetOperatingSystem} ${isolineCompilerFrontend} isolineCpuFeatureProbe)
# Where the stack is now: GCC and Clang's frame-address builtin, or MSVC's (and clang-cl's) return-address
# intrinsic.
if(MSVC)
    set(isolineStackAddress StackAddressMsvc.cpp)
else()
    set(isolineStackAddress StackAddressGnu.cpp)
endif()
message(STATUS "[isoline] execution rows: ${isolineStackBounds}, ${isolineCpuFeatureProbe}, ${isolineProfilerSink}")
# The files the chains above and the CPU probe's other rows pick on another platform are the engine's there,
# and hashed into the build identity there (cmake/IsolineBuildIdentity.cmake).
set(isolineExecutionChoices
    StackBoundsFreeBsd.cpp StackBoundsKeyPosix.cpp StackBoundsMacOS.cpp StackBoundsPosix.cpp StackBoundsWindows.cpp
    StackAddressGnu.cpp StackAddressMsvc.cpp ProfilerSinkLinux.cpp ProfilerSinkPortable.cpp)
foreach(row IN LISTS ISOLINE_CPU_FEATURE_PROBE_ROWS)
    string(REGEX REPLACE "^.*[|]" "" rowSources "${row}")
    string(REPLACE "," ";" rowSources "${rowSources}")
    list(APPEND isolineExecutionChoices ${rowSources})
endforeach()
list(REMOVE_DUPLICATES isolineExecutionChoices)
set(isolineOtherExecutionSources "")
foreach(source IN LISTS isolineExecutionChoices)
    if(NOT source IN_LIST isolineStackBounds AND NOT source IN_LIST isolineCpuFeatureProbe
       AND NOT source STREQUAL isolineStackAddress AND NOT source STREQUAL isolineProfilerSink)
        list(APPEND isolineOtherExecutionSources "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    endif()
endforeach()
isoline_build_identity_alternatives(TARGET isoline_core FILES ${isolineOtherExecutionSources})
target_sources(isoline_core
    PRIVATE
        ${isolineStackBounds}
        ${isolineCpuFeatureProbe}
        ${isolineStackAddress}
        ${isolineProfilerSink}
        AlternateSignalStack.cpp
        CodeRegistry.cpp
        CompiledExecutor.cpp
        CompiledModuleCode.cpp
        FaultClassification.cpp
        FaultHandler.cpp
        PlatformCodeMemory.cpp
        Profiler.cpp
        ProfilerFiles.cpp
        RuntimeStubs.cpp
        StackBounds.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            AlternateSignalStack.hpp
            CodeMemory.hpp
            CodeRegistry.hpp
            CompiledExecutor.hpp
            CompiledModuleCode.hpp
            CpuFeatureProbe.hpp
            FaultClassification.hpp
            FaultHandler.hpp
            InlineCells.hpp
            Profiler.hpp
            ProfilerFiles.hpp
            PlatformCodeMemory.hpp
            RuntimeStubs.hpp
            StackBounds.hpp)
