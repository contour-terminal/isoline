# SPDX-License-Identifier: Apache-2.0

# isoline::execution: what runs compiled code. Sealed executable memory (ICodeMemory), the calling thread's
# stack bounds and the native-stack arithmetic (IStackBounds), the running CPU's features (ICpuFeatureProbe),
# the runtime stubs generated code calls, and the guard-page code registry and fault classification. Each platform's half is one file, chosen here from the compiler's
# target (as runtime/'s FloatControl rows are), so that no source selects with #ifdef: the code memory by
# operating system, the stack bounds by operating system, and the CPU probe by architecture and, on x86-64, by
# the compiler's frontend for CPUID's intrinsic.
# FreeBSD's thread stack query is another function in another header than Linux's (pthread_np.h).
check_cxx_symbol_exists(__FreeBSD__ "" ISOLINE_TARGET_FREEBSD)
# perf's profiler files (Profiler.hpp) are Linux's: every other host's sink refuses profiler output.
check_cxx_symbol_exists(__linux__ "" ISOLINE_TARGET_LINUX)
if(ISOLINE_TARGET_LINUX)
    set(isolineProfilerSink ProfilerSinkLinux.cpp)
else()
    set(isolineProfilerSink ProfilerSinkPortable.cpp)
endif()
if(ISOLINE_TARGET_WINDOWS)
    set(isolineCodeMemory CodeMemoryWindows.cpp)
    set(isolineStackBounds StackBoundsWindows.cpp)
    # <windows.h>'s min and max macros would rewrite std::numeric_limits<>::max() in the headers that follow it.
    set_source_files_properties(CodeMemoryWindows.cpp StackBoundsWindows.cpp TARGET_DIRECTORY isoline_core
        PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
elseif(ISOLINE_TARGET_APPLE)
    set(isolineCodeMemory CodeMemoryPosix.cpp)
    set(isolineStackBounds StackBoundsMacOS.cpp StackBoundsKeyPosix.cpp)
elseif(ISOLINE_TARGET_FREEBSD)
    set(isolineCodeMemory CodeMemoryPosix.cpp)
    set(isolineStackBounds StackBoundsFreeBsd.cpp StackBoundsKeyPosix.cpp)
else()
    set(isolineCodeMemory CodeMemoryPosix.cpp)
    set(isolineStackBounds StackBoundsPosix.cpp StackBoundsKeyPosix.cpp)
endif()
if(isolineHostArchitecture STREQUAL "X64")
    if(MSVC)
        set(isolineCpuFeatureProbe CpuFeatureProbeX86_64.cpp CpuidMsvc.cpp)
    else()
        set(isolineCpuFeatureProbe CpuFeatureProbeX86_64.cpp CpuidGnu.cpp)
    endif()
else()
    set(isolineCpuFeatureProbe CpuFeatureProbePortable.cpp)
endif()
# Where the stack is now: GCC and Clang's frame-address builtin, or MSVC's (and clang-cl's) return-address
# intrinsic.
if(MSVC)
    set(isolineStackAddress StackAddressMsvc.cpp)
else()
    set(isolineStackAddress StackAddressGnu.cpp)
endif()
message(STATUS "[isoline] execution rows: ${isolineCodeMemory}, ${isolineStackBounds}, ${isolineCpuFeatureProbe}, ${isolineProfilerSink}")
target_sources(isoline_core
    PRIVATE
        ${isolineCodeMemory}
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
            RuntimeStubs.hpp
            StackBounds.hpp)
