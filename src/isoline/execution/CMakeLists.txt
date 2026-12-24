# SPDX-License-Identifier: Apache-2.0

# isoline::execution: what runs compiled code. Sealed executable memory (ICodeMemory, PlatformCodeMemory,
# whose platform half is platform/'s seams), the calling thread's stack bounds and the native-stack
# arithmetic (IStackBounds), the runtime stubs generated code calls, and the guard-page code registry and fault
# classification. Each platform's half is one file, chosen here from the compiler's target (as runtime/'s
# FloatControl rows are), so that no source selects with #ifdef: the stack bounds by operating system. The
# running CPU's features (ICpuFeatureProbe) and the page size (IPageSizeProbe) are isoline_identity's, whose
# rows the parent directory chooses, with the target operating system every chain below is keyed off
# (isolineTargetOperatingSystem).
# perf's profiler files (Profiler.hpp) are Linux's: every other host's sink refuses profiler output.
if(ISOLINE_TARGET_LINUX)
    set(isolineProfilerSink ProfilerSinkLinux.cpp)
else()
    set(isolineProfilerSink ProfilerSinkPortable.cpp)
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
# Where the stack is now: GCC and Clang's frame-address builtin, or MSVC's (and clang-cl's) return-address
# intrinsic.
if(MSVC)
    set(isolineStackAddress StackAddressMsvc.cpp)
else()
    set(isolineStackAddress StackAddressGnu.cpp)
endif()
# The frame walker's return-address strip (FrameWalker.hpp): xpaclri where the float row is arm64's, the one
# arm64 target GCC or Clang builds, whose return addresses may be signed; the address itself everywhere else
# (MSVC on arm64 takes the portable float row, so runs no compiled code to walk).
if(isolineFloatControl STREQUAL "runtime/FloatControlArm64.cpp")
    set(isolineReturnAddress ReturnAddressArm64.cpp)
else()
    set(isolineReturnAddress ReturnAddressPortable.cpp)
endif()
message(STATUS "[isoline] execution rows: ${isolineStackBounds}, ${isolineCpuFeatureProbe}, ${isolineProfilerSink}, ${isolineReturnAddress}")
# The files the chains above and the CPU probe's other rows pick on another platform are the engine's there,
# and hashed into the build identity there (cmake/IsolineBuildIdentity.cmake).
set(isolineExecutionChoices
    StackBoundsFreeBsd.cpp StackBoundsKeyPosix.cpp StackBoundsMacOS.cpp StackBoundsPosix.cpp StackBoundsWindows.cpp
    StackAddressGnu.cpp StackAddressMsvc.cpp ProfilerSinkLinux.cpp ProfilerSinkPortable.cpp
    ReturnAddressArm64.cpp ReturnAddressPortable.cpp)
foreach(row IN LISTS ISOLINE_CPU_FEATURE_PROBE_ROWS)
    string(REGEX REPLACE "^.*[|]" "" rowSources "${row}")
    string(REPLACE "," ";" rowSources "${rowSources}")
    list(APPEND isolineExecutionChoices ${rowSources})
endforeach()
list(REMOVE_DUPLICATES isolineExecutionChoices)
set(isolineOtherExecutionSources "")
foreach(source IN LISTS isolineExecutionChoices)
    if(NOT source IN_LIST isolineStackBounds AND NOT source IN_LIST isolineCpuFeatureProbe
       AND NOT source STREQUAL isolineStackAddress AND NOT source STREQUAL isolineProfilerSink
       AND NOT source STREQUAL isolineReturnAddress)
        list(APPEND isolineOtherExecutionSources "${CMAKE_CURRENT_SOURCE_DIR}/${source}")
    endif()
endforeach()
isoline_build_identity_alternatives(TARGET isoline_core FILES ${isolineOtherExecutionSources})
target_sources(isoline_core
    PRIVATE
        ${isolineStackBounds}
        ${isolineStackAddress}
        ${isolineProfilerSink}
        ${isolineReturnAddress}
        AlternateSignalStack.cpp
        CodeRegistry.cpp
        CompiledCodeIndex.cpp
        TypedLane.cpp
            CompiledExecutor.cpp
        CompiledModuleCode.cpp
        CompiledRoots.cpp
        FaultClassification.cpp
        FaultHandler.cpp
        FrameWalker.cpp
        PlatformCodeMemory.cpp
        Profiler.cpp
        ProfilerFiles.cpp
        ReentryLane.cpp
        RuntimeStubs.cpp
        StackBounds.cpp
        Unwinder.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            AlternateSignalStack.hpp
            CodeMemory.hpp
            CodeRegistry.hpp
            CompiledCodeIndex.hpp
            CompiledExecutor.hpp
            CompiledModuleCode.hpp
            FaultClassification.hpp
            FaultHandler.hpp
            FrameWalker.hpp
            InlineCells.hpp
            Profiler.hpp
            ProfilerFiles.hpp
            PlatformCodeMemory.hpp
            ReentryLane.hpp
            RuntimeStubs.hpp
            StackBounds.hpp
            StackBoundsThread.hpp
            TypedLane.hpp
            Unwinder.hpp)
