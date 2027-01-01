# SPDX-License-Identifier: Apache-2.0

# The project version, as constants Version.hpp reads.
configure_file(VersionConfig.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/VersionConfig.hpp" @ONLY)
# The compiler's spellings of a forced inline, a cold path and a hot one (isoline/Inline.hpp), fixed per
# build as an installed header's expansion must be.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(ISOLINE_ALWAYS_INLINE_SPELLING "[[msvc::forceinline]]")
    set(ISOLINE_COLD_SPELLING "__declspec(noinline)")
    set(ISOLINE_HOT_SPELLING "")
else()
    set(ISOLINE_ALWAYS_INLINE_SPELLING "[[gnu::always_inline]]")
    set(ISOLINE_COLD_SPELLING "[[gnu::cold, gnu::noinline]]")
    set(ISOLINE_HOT_SPELLING "[[gnu::hot]]")
endif()
configure_file(Inline.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/Inline.hpp" @ONLY)

# isolineBinarySources and isolineBinaryHeaders: the module model, which ISOLINE_BINARY_ONLY builds alone.
include(binary/Sources.cmake)
add_library(isoline_core STATIC)

# The target this build's code runs on, chosen here from the compiler's target architecture (its
# predefined macros, so cross and Visual Studio -A builds choose right), so that no source selects
# with #ifdef: the floating-point control register's row (runtime/FloatEnvironment.hpp), exactly one
# per build, the generated isoline/HostTarget.hpp, which names the architecture and the operating
# system ABI as the compiler describes them (compiler/machine/TargetDescription.hpp), and the platform
# row (platform/PlatformTable.hpp, cmake/IsolinePlatform.cmake), which names the implementation of
# every platform seam. MSVC has no inline assembly for arm64's FPCR and defines no __aarch64__, so it
# takes the portable float row there; so does a build for several architectures at once, where one
# object serves them all and no one architecture is the host's (platform row Other). ARM64EC runs
# x86-64 code under an arm64 ABI no row describes (Other too).
include(CheckCXXSymbolExists)
include(IsolinePlatform)
list(LENGTH CMAKE_OSX_ARCHITECTURES isolineOsxArchitectureCount)
set(isolineHostArchitecture "")
if(isolineOsxArchitectureCount GREATER 1)
    message(STATUS "[isoline] several target architectures (${CMAKE_OSX_ARCHITECTURES}): portable float control row")
    set(isolineFloatControl runtime/FloatControlPortable.cpp)
else()
    check_cxx_symbol_exists(__x86_64__ "" ISOLINE_TARGET_X86_64_GNU)
    check_cxx_symbol_exists(_M_X64 "" ISOLINE_TARGET_X86_64_MSVC)
    check_cxx_symbol_exists(_M_ARM64EC "" ISOLINE_TARGET_ARM64EC)
    check_cxx_symbol_exists(__aarch64__ "" ISOLINE_TARGET_ARM64_GNU)
    check_cxx_symbol_exists(_M_ARM64 "" ISOLINE_TARGET_ARM64_MSVC)
    if((ISOLINE_TARGET_X86_64_GNU OR ISOLINE_TARGET_X86_64_MSVC) AND NOT ISOLINE_TARGET_ARM64EC)
        set(isolineFloatControl runtime/FloatControlX86_64.cpp)
        set(isolineHostArchitecture X64)
    elseif(ISOLINE_TARGET_ARM64_GNU)
        set(isolineFloatControl runtime/FloatControlArm64.cpp)
        set(isolineHostArchitecture Arm64)
    elseif(ISOLINE_TARGET_ARM64_MSVC AND NOT ISOLINE_TARGET_ARM64EC)
        set(isolineFloatControl runtime/FloatControlPortable.cpp)
        set(isolineHostArchitecture Arm64)
    else()
        set(isolineFloatControl runtime/FloatControlPortable.cpp)
    endif()
endif()
# Whether the float row pins the control register (runtime::FloatEnvironmentPinning): every row but the
# portable one. The compiled engine refuses a host whose row is portable (EngineUnavailable's
# FloatEnvironmentUnpinned), because its code would run under a control register the host chose.
if(isolineFloatControl STREQUAL "runtime/FloatControlPortable.cpp")
    set(isolineFloatEnvironmentPinning Portable)
else()
    set(isolineFloatEnvironmentPinning Pinned)
endif()
# __APPLE__ before __linux__/__FreeBSD__, none of which an Apple target defines.
check_cxx_symbol_exists(_WIN32 "" ISOLINE_TARGET_WINDOWS)
check_cxx_symbol_exists(__APPLE__ "" ISOLINE_TARGET_APPLE)
check_cxx_symbol_exists(__linux__ "" ISOLINE_TARGET_LINUX)
check_cxx_symbol_exists(__FreeBSD__ "" ISOLINE_TARGET_FREEBSD)
if(ISOLINE_TARGET_WINDOWS)
    set(isolineHostAbi Windows)
elseif(ISOLINE_TARGET_APPLE)
    set(isolineHostAbi Apple)
else()
    set(isolineHostAbi SystemV)
endif()
if(isolineHostArchitecture)
    set(ISOLINE_HOST_ARCHITECTURE "compiler::machine::Architecture::${isolineHostArchitecture}")
else()
    set(ISOLINE_HOST_ARCHITECTURE "std::nullopt")
endif()
set(ISOLINE_HOST_OPERATING_SYSTEM_ABI "compiler::machine::OperatingSystemAbi::${isolineHostAbi}")
set(ISOLINE_HOST_FLOAT_ENVIRONMENT_PINNING "runtime::FloatEnvironmentPinning::${isolineFloatEnvironmentPinning}")
configure_file(HostTarget.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/HostTarget.hpp" @ONLY)
# The architecture and ABI alone, standard-library only, for isoline_identity: a directory of its own, so that
# the identity's include path reaches none of isoline_core's generated headers (HostTarget.hpp names the runtime).
set(isolineIdentityGeneratedRoot "${PROJECT_BINARY_DIR}/identity-include")
configure_file(HostArchitecture.hpp.in "${isolineIdentityGeneratedRoot}/isoline/HostArchitecture.hpp" @ONLY)
# The architectures a compiled backend generates code for: compiler/machine/TargetTable.cpp's rows, which
# TargetTable.rowsAreTheBuildsBackends checks this list against. The other directories register the
# compiled engine's tests (tests/spec's spec.compiled.*) only where the host is among them and its float
# row is pinned, which is where the compiled engine loads (execution::hostRunsCompiledCode()).
set(isolineCompiledArchitectures X64 Arm64)
set_property(GLOBAL PROPERTY ISOLINE_COMPILED_ARCHITECTURES ${isolineCompiledArchitectures})
# The host's architecture (a machine::Architecture enumerator's name, empty where none is the host's), for the
# tests whose expectation depends on it, such as tests/inspect's assembly dump.
set_property(GLOBAL PROPERTY ISOLINE_HOST_ARCHITECTURE "${isolineHostArchitecture}")
# Where it does not, why: the EngineUnavailableReason a compiled load is refused with (api/Module.hpp).
if(isolineHostArchitecture IN_LIST isolineCompiledArchitectures AND isolineFloatEnvironmentPinning STREQUAL "Pinned")
    set_property(GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE ON)
    set_property(GLOBAL PROPERTY ISOLINE_HOST_COMPILED_UNAVAILABLE "")
else()
    set_property(GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE OFF)
    if(isolineHostArchitecture IN_LIST isolineCompiledArchitectures)
        set_property(GLOBAL PROPERTY ISOLINE_HOST_COMPILED_UNAVAILABLE FloatEnvironmentUnpinned)
    else()
        set_property(GLOBAL PROPERTY ISOLINE_HOST_COMPILED_UNAVAILABLE NoBackendForHost)
    endif()
endif()
# The platform row: a system none of the macros names selects with a name no row has, and fails the
# configure: no row falls back silently. CMake's name for the system only goes into the message, never
# into the selection. An architecture no compiled backend or float row names is the row Other.
if(ISOLINE_TARGET_WINDOWS)
    set(isolineTargetSystem Windows)
elseif(ISOLINE_TARGET_APPLE)
    set(isolineTargetSystem MacOS)
elseif(ISOLINE_TARGET_LINUX)
    set(isolineTargetSystem Linux)
elseif(ISOLINE_TARGET_FREEBSD)
    set(isolineTargetSystem FreeBSD)
else()
    set(isolineTargetSystem "<unrecognized>")
endif()
set(isolineTargetArchitecture Other)
if(isolineHostArchitecture)
    set(isolineTargetArchitecture "${isolineHostArchitecture}")
endif()
isoline_platform_row("${isolineTargetSystem}" "${isolineTargetArchitecture}"
                     ISOLINE_PLATFORM_SYSTEM ISOLINE_PLATFORM_ARCHITECTURE isolinePlatformError)
if(isolinePlatformError)
    message(FATAL_ERROR "${isolinePlatformError} (CMake names the target system '${CMAKE_SYSTEM_NAME}')")
endif()
message(STATUS "[isoline] platform row: ${ISOLINE_PLATFORM_SYSTEM}, ${ISOLINE_PLATFORM_ARCHITECTURE}")
# For the directories that register tests by platform row (tests/faults: the branch-target probe's rows).
set_property(GLOBAL PROPERTY ISOLINE_PLATFORM_ROW "${ISOLINE_PLATFORM_SYSTEM}|${ISOLINE_PLATFORM_ARCHITECTURE}")
message(STATUS "[isoline] float control row: ${isolineFloatControl} (${isolineFloatEnvironmentPinning})")
message(STATUS "[isoline] host target: ${ISOLINE_HOST_ARCHITECTURE}, ${ISOLINE_HOST_OPERATING_SYSTEM_ABI}")
# The park-wake rows a wait parks on so that an interrupt ends it at once (runtime/Waiting.hpp's ParkWakeTable,
# D7): the futex, the eventfd and the pipe on Linux, the pipe on every other POSIX system, none on Windows,
# whose waits park in slices.
if(WIN32)
    set(isolineParkWakeRows runtime/WaitingWindows.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(isolineParkWakeRows runtime/WaitingLinux.cpp runtime/WaitingPosix.cpp)
else()
    set(isolineParkWakeRows runtime/WaitingOtherPosix.cpp runtime/WaitingPosix.cpp)
endif()
add_library(isoline::core ALIAS isoline_core)

# isoline_identity (isoline::identity, P8 D1): the complete, standard-library-only EngineIdentity, the one
# identityOf() the engine and an embedder that never links it both call, the CPU and page-size probes, and the
# published memory layouts. Engine-free: it links core-cpp's base alone, maps no executable memory and installs
# no handler. Its header set is exactly the closure of EngineIdentity.hpp, IdentityOf.hpp and ContextSlot.hpp (the
# cache keys code by a list of context slot imports, #576), which the lint identity-headers-std-only holds it to. Its
# files keep their directories and namespaces; isoline_core links it.
# The target operating system, once, from the compiler's predefined macros: the probes' rows and the execution
# directory's chains are keyed off it.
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
# The page-size probe's row (cmake/IsolinePageSizeProbe.cmake), by the target operating system.
include(IsolinePageSizeProbe)
isoline_page_size_probe_sources(${isolineTargetOperatingSystem} isolinePageSizeProbe isolineOtherPageSizeProbes)
list(TRANSFORM isolineCpuFeatureProbe PREPEND "execution/" OUTPUT_VARIABLE isolineIdentityCpuProbe)
# The tests' CPU feature cap (cmake/IsolineCpuFeatureCap.cmake): the environment's reader where
# ISOLINE_TEST_CPU_FEATURE_CAP is on, none elsewhere; every other row's files are alternatives.
include(IsolineCpuFeatureCap)
isoline_cpu_feature_cap_sources(${ISOLINE_TEST_CPU_FEATURE_CAP} ${isolineTargetOperatingSystem} isolineCpuFeatureCap)
message(STATUS "[isoline] CPU feature cap: ${isolineCpuFeatureCap}")
set(isolineOtherCpuFeatureCaps "")
foreach(row IN LISTS ISOLINE_CPU_FEATURE_CAP_ROWS)
    string(REGEX REPLACE "^.*[|]" "" rowSources "${row}")
    string(REPLACE "," ";" rowSources "${rowSources}")
    foreach(source IN LISTS rowSources)
        if(NOT source IN_LIST isolineCpuFeatureCap)
            list(APPEND isolineOtherCpuFeatureCaps "${CMAKE_CURRENT_SOURCE_DIR}/execution/${source}")
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES isolineOtherCpuFeatureCaps)
list(TRANSFORM isolineCpuFeatureCap PREPEND "execution/")
# The memory layout guard pages use on this host (api/IdentityOf.hpp: hostLayoutRow()), by the target operating system.
if(isolineTargetOperatingSystem STREQUAL "FreeBSD")
    set(isolineHostLayoutRow api/HostLayoutRowFreeBsd.cpp)
    set(isolineOtherHostLayoutRow api/HostLayoutRowDefault.cpp)
else()
    set(isolineHostLayoutRow api/HostLayoutRowDefault.cpp)
    set(isolineOtherHostLayoutRow api/HostLayoutRowFreeBsd.cpp)
endif()
add_library(isoline_identity STATIC)
add_library(isoline::identity ALIAS isoline_identity)
target_sources(isoline_identity
    PRIVATE
        api/IdentityOf.cpp
        ${isolineHostLayoutRow}
        ${isolineIdentityCpuProbe}
        ${isolineCpuFeatureCap}
        execution/HostCpuFeatureProbe.cpp
        execution/${isolinePageSizeProbe}
        runtime/MemoryLayoutTable.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src" "${isolineIdentityGeneratedRoot}"
        FILES
            Features.hpp
            api/EngineIdentity.hpp
            api/EngineUse.hpp
            api/IdentityOf.hpp
            compiler/CompileLimits.hpp
            compiler/CompilerFeatureTable.hpp
            compiler/ObserverPolls.hpp
            compiler/RootPolicy.hpp
            compiler/RowContextEntry.hpp
            compiler/SpeculationBarrier.hpp
            compiler/SpectreGuard.hpp
            compiler/machine/TargetDescription.hpp
            compiler/x86_64/SimdTierTable.hpp
            execution/CpuFeatureCap.hpp
            execution/CpuFeatureProbe.hpp
            execution/PageSizeProbe.hpp
            garbagecollection/CollectorTraits.hpp
            interpreter/DispatchKind.hpp
            meta/EnumRows.hpp
            platform/Platform.hpp
            runtime/ContextSlot.hpp
            runtime/DebugCode.hpp
            runtime/ExecutionEngine.hpp
            runtime/ExecutionMode.hpp
            runtime/MemoryLayoutTable.hpp
            "${isolineIdentityGeneratedRoot}/isoline/HostArchitecture.hpp")
list(TRANSFORM isolineOtherPageSizeProbes PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/execution/")
isoline_build_identity_alternatives(TARGET isoline_identity
    FILES ${isolineOtherPageSizeProbes} "${CMAKE_CURRENT_SOURCE_DIR}/${isolineOtherHostLayoutRow}"
          ${isolineOtherCpuFeatureCaps})
if(isolineTargetOperatingSystem STREQUAL "Windows")
    # <windows.h>'s min and max macros would rewrite std::numeric_limits<>::max() in the headers that follow it.
    set_source_files_properties(execution/CpuFeatureCapWindows.cpp TARGET_DIRECTORY isoline_identity
        PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
endif()
target_compile_features(isoline_identity PUBLIC cxx_std_23)
set_target_properties(isoline_identity PROPERTIES CXX_SCAN_FOR_MODULES OFF)
target_link_libraries(isoline_identity PUBLIC core::base)
isoline_apply_target_policy(isoline_identity)
isoline_apply_language_features(isoline_identity)

# The host-stack rows, one per build flavour: the bytes one nested invocation takes at the most on the
# reference and on the interpreter (runtime/NestedInvocationBytes.hpp, generated from the row), and the stack
# of the tests' small threads (runtime/testing/SmallStackThread.hpp's SmallStackBytes). The engines' bytes are
# the most the hidden case Calls.measureNestingStack measured on the flavour's builds (docs/interpreter.md
# lists each), rounded up by half again to a multiple of 256; Calls.nestingStackCostIsPublished checks every
# build against its row. The small thread holds maxNestedInvocations (100) nestings of the larger engine twice
# over, rounded up to a MiB; a release build's is 512 KiB, where the dispatch files' frames are bounded
# (-Wframe-larger-than=4096, interpreter/CMakeLists.txt). A row is the flavour, then the reference's, the
# interpreter's and the small thread's bytes. A flavour may have a row of its own for one target architecture,
# "<flavour>-<target>", which that target's builds take instead: s390x's ABI gives every frame a 160-byte
# register save area, so its frames are larger than any other target's; arm64's address build has one, as ASan
# grows its frames past x86-64's.
set(isolineNestingRows
    "release|4352|4864|524288"
    "release-s390x|4864|6144|2097152"
    "debug|13056|13056|3145728"
    "address|12288|11520|3145728"
    "address-arm64|15360|23808|5242880"
    "thread|10752|10496|3145728"
    "coverage|7424|7424|2097152")
# The flavour: an instrumented build's (address, thread, coverage) first, then an optimized single-config GCC
# or Clang build's (release); every other is debug, a multi-config generator's included, which may build
# unoptimized, and MSVC's, whose frames no option bounds.
if(ISOLINE_SANITIZE)
    set(isolineNestingFlavour "${ISOLINE_SANITIZE}")
elseif(ISOLINE_COVERAGE)
    set(isolineNestingFlavour coverage)
elseif(CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$"
       AND (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU"
            OR (NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")))
    set(isolineNestingFlavour release)
else()
    set(isolineNestingFlavour debug)
endif()
# The targets with rows of their own: a row is the compiler's predefined macro that names the target, then
# the suffix of its flavours' rows. A build for that target takes the flavour's row with the suffix when there
# is one; chosen by the macros, as the float control row is, so that a cross build chooses right.
set(isolineNestingTargets
    "__s390x__|s390x"
    "__aarch64__|arm64")
list(TRANSFORM isolineNestingRows REPLACE "\\|.*$" "" OUTPUT_VARIABLE isolineNestingFlavours)
foreach(target IN LISTS isolineNestingTargets)
    string(REPLACE "|" ";" fields "${target}")
    list(GET fields 0 macro)
    list(GET fields 1 suffix)
    check_cxx_symbol_exists(${macro} "" ISOLINE_NESTING_TARGET_${suffix})
    if(ISOLINE_NESTING_TARGET_${suffix} AND "${isolineNestingFlavour}-${suffix}" IN_LIST isolineNestingFlavours)
        set(isolineNestingFlavour "${isolineNestingFlavour}-${suffix}")
    endif()
endforeach()
foreach(row IN LISTS isolineNestingRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 flavour)
    if(flavour STREQUAL isolineNestingFlavour)
        set(ISOLINE_NESTING_FLAVOUR "${flavour}")
        list(GET fields 1 ISOLINE_NESTING_REFERENCE_BYTES)
        list(GET fields 2 ISOLINE_NESTING_INTERPRETER_BYTES)
        list(GET fields 3 isolineSmallStackBytes)
    endif()
endforeach()
if(NOT ISOLINE_NESTING_FLAVOUR)
    message(FATAL_ERROR "[isoline] no host-stack row for the build flavour '${isolineNestingFlavour}'")
endif()
message(STATUS "[isoline] host-stack row: ${ISOLINE_NESTING_FLAVOUR}, ${isolineHostArchitecture}")
# The cancellation sweeps' stride per build flavour (compiler/x86_64/CancellationSweep_test.cpp): every Nth
# question of a phase answered Stop, and its last one always. Every question everywhere but under
# ThreadSanitizer, whose instrumented compiles take the full sweep past its 600 s (CI 46260683013).
# A target's own host-stack row (release-s390x) takes its flavour's stride.
set(isolineSweepStrideRows "debug|1" "address|1" "thread|16" "coverage|1" "release|1")
string(REGEX REPLACE "-.*$" "" isolineSweepFlavour "${isolineNestingFlavour}")
foreach(row IN LISTS isolineSweepStrideRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 flavour)
    if(flavour STREQUAL isolineSweepFlavour)
        list(GET fields 1 isolineSweepStride)
    endif()
endforeach()
if(NOT isolineSweepStride)
    message(FATAL_ERROR "[isoline] no cancellation-sweep stride for the build flavour '${isolineNestingFlavour}'")
endif()
# The small threads' stack, for the other test directories that run one (tests/spec's runner).
set_property(GLOBAL PROPERTY ISOLINE_SMALL_STACK_BYTES ${isolineSmallStackBytes})
configure_file(runtime/NestedInvocationBytes.hpp.in
               "${PROJECT_BINARY_DIR}/include/isoline/runtime/NestedInvocationBytes.hpp" @ONLY)
# The optimization barrier (runtime/OptimizationBarrier.hpp): an empty GNU assembly statement on a GNU-compatible
# front end, none elsewhere, decided here so that no installed header tests a compiler's macros.
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT)
    set(isolineBarrierFrontend "${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(isolineBarrierFrontend GNU)
else()
    set(isolineBarrierFrontend "${CMAKE_CXX_COMPILER_ID}")
endif()
if(isolineBarrierFrontend STREQUAL "GNU")
    set(isolineHasOptimizationBarrier true)
    set(isolineOptimizationBarrierStatement "__asm__(\"\" : \"+r\"(value));")
else()
    set(isolineHasOptimizationBarrier false)
    set(isolineOptimizationBarrierStatement "// No barrier: the value goes on as it is.")
endif()
# The attributes the compiler knows, asked of it here, so that no header or source tests a compiler's macros: each
# row is the attribute, the cache variable its probe sets, and the definition it gives where the compiler knows it
# and where it does not. The definitions land in the generated headers: the bulk helpers' forced inlining
# (ISOLINE_RUNTIME_BULK, runtime/Segment.hpp) in OptimizationBarrier.hpp, an indeterminate automatic
# (ISOLINE_INTERPRETER_INDETERMINATE, interpreter/Interpreter.cpp) and the call path's steps kept out of line
# (ISOLINE_INTERPRETER_APART, ISOLINE_INTERPRETER_COLD) in DispatchAvailability.hpp, and a runtime stub's
# settled path kept out of its fast path's frame (ISOLINE_RUNTIME_COLD, execution/RuntimeStubs.cpp) in
# OptimizationBarrier.hpp.
set(isolineAttributeRows
    "gnu::always_inline|ISOLINE_HAS_ALWAYS_INLINE|isolineRuntimeBulkDefinition|ISOLINE_RUNTIME_BULK [[gnu::always_inline]] inline|ISOLINE_RUNTIME_BULK inline"
    "indeterminate|ISOLINE_HAS_INDETERMINATE|ISOLINE_INTERPRETER_INDETERMINATE_DEFINITION|ISOLINE_INTERPRETER_INDETERMINATE [[indeterminate]]|ISOLINE_INTERPRETER_INDETERMINATE"
    "gnu::noinline|ISOLINE_HAS_NOINLINE|ISOLINE_INTERPRETER_APART_DEFINITION|ISOLINE_INTERPRETER_APART [[gnu::noinline]]|ISOLINE_INTERPRETER_APART"
    "gnu::cold|ISOLINE_HAS_COLD|ISOLINE_INTERPRETER_COLD_DEFINITION|ISOLINE_INTERPRETER_COLD [[gnu::cold, gnu::noinline]]|ISOLINE_INTERPRETER_COLD"
    "gnu::cold|ISOLINE_HAS_COLD|ISOLINE_RUNTIME_COLD_DEFINITION|ISOLINE_RUNTIME_COLD [[gnu::cold, gnu::noinline]]|ISOLINE_RUNTIME_COLD")
include(CheckCXXSourceCompiles)
foreach(attributeRow IN LISTS isolineAttributeRows)
    string(REPLACE "|" ";" fields "${attributeRow}")
    list(GET fields 0 attribute)
    list(GET fields 1 probe)
    list(GET fields 2 variable)
    list(GET fields 3 known)
    list(GET fields 4 unknown)
    check_cxx_source_compiles("#if !__has_cpp_attribute(${attribute})\n#error unknown\n#endif\nint main() { return 0; }"
                              ${probe})
    if(${probe})
        set(${variable} "#define ${known}")
    else()
        set(${variable} "#define ${unknown}")
    endif()
endforeach()
configure_file(runtime/OptimizationBarrier.hpp.in
               "${PROJECT_BINARY_DIR}/include/isoline/runtime/OptimizationBarrier.hpp" @ONLY)
# The rows this build does not select are the engine's on another target, and hashed into the build
# identity there (cmake/IsolineBuildIdentity.cmake).
isoline_build_identity_alternatives(TARGET isoline_core
    FILES runtime/FloatControlArm64.cpp runtime/FloatControlPortable.cpp runtime/FloatControlX86_64.cpp)
# How shared memory's bytes are reached atomically (runtime/AtomicSupport.hpp, runtime/AtomicAccess.hpp):
# std::atomic_ref where its probe passes (ISOLINE_ATOMIC_REF_PATH, cmake/IsolineLanguageFeatures.cmake), else the
# front end's own builtins; and the per-target kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5), chosen by
# cmake/IsolineSharedCopyKernel.cmake's rows from the target's architecture, system and front end. A target
# without a kernel, or a build for several architectures at once, copies in relaxed C++ steps.
if(ISOLINE_ATOMIC_REF_PATH STREQUAL "native")
    set(isolineHasStdAtomicRef 1)
else()
    set(isolineHasStdAtomicRef 0)
endif()
if(isolineBarrierFrontend STREQUAL "GNU")
    set(isolineHasGnuAtomicBuiltins 1)
    set(isolineHasInterlockedIntrinsics 0)
elseif(isolineBarrierFrontend STREQUAL "MSVC")
    set(isolineHasGnuAtomicBuiltins 0)
    set(isolineHasInterlockedIntrinsics 1)
else()
    set(isolineHasGnuAtomicBuiltins 0)
    set(isolineHasInterlockedIntrinsics 0)
endif()
include(IsolineSharedCopyKernel)
if(isolineOsxArchitectureCount GREATER 1)
    set(isolineKernelArchitecture several)
elseif((ISOLINE_TARGET_X86_64_GNU OR ISOLINE_TARGET_X86_64_MSVC) AND NOT ISOLINE_TARGET_ARM64EC)
    set(isolineKernelArchitecture x86_64)
elseif(ISOLINE_TARGET_ARM64EC)
    set(isolineKernelArchitecture arm64ec)
else()
    check_cxx_symbol_exists(_M_ARM64 "" ISOLINE_TARGET_ARM64_MSVC)
    if(ISOLINE_TARGET_ARM64_GNU OR ISOLINE_TARGET_ARM64_MSVC)
        set(isolineKernelArchitecture arm64)
    else()
        set(isolineKernelArchitecture "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
endif()
# The compiler's own target decides the convention, not the toolchain's CMAKE_SYSTEM_NAME. Cygwin is not a
# target: its compilers call with the Win64 convention but do not define _WIN32, so this would take it as System V.
check_cxx_symbol_exists(_WIN32 "" ISOLINE_TARGET_WINDOWS)
if(ISOLINE_TARGET_WINDOWS)
    set(isolineKernelSystem Windows)
else()
    set(isolineKernelSystem other)
endif()
isoline_shared_copy_kernel_decision(isolineSharedCopyKernel isolineSharedCopyKernelAbi isolineSharedCopyKernelRefusal
                                    "${isolineKernelArchitecture}" "${isolineKernelSystem}"
                                    "${isolineBarrierFrontend}" "${ISOLINE_SHARED_COPY_KERNEL_ROWS}")
if(isolineSharedCopyKernelRefusal)
    message(FATAL_ERROR "[isoline] ${isolineSharedCopyKernelRefusal} (cmake/IsolineSharedCopyKernel.cmake)")
endif()
if(isolineSharedCopyKernel)
    if(isolineSharedCopyKernel MATCHES "[.]asm$")
        # MASM takes none of the compilers' options that isoline_core's policy gives its sources
        # (cmake/IsolinePedantic.cmake), so the kernel is an object library of its own, warning-free all the same.
        enable_language(ASM_MASM)
        add_library(isoline_shared_copy_kernel OBJECT ${isolineSharedCopyKernel})
        if(ISOLINE_WERROR)
            target_compile_options(isoline_shared_copy_kernel PRIVATE /WX)
        endif()
        target_sources(isoline_core PRIVATE $<TARGET_OBJECTS:isoline_shared_copy_kernel>)
    else()
        # The kernel is chosen by the C++ compiler's target, so the assembler assembles for that target: a
        # cross toolchain that names CMAKE_CXX_COMPILER_TARGET only (cmake/toolchains/aarch64-linux-gnu-clang.cmake)
        # would otherwise hand the host's assembler an aarch64 source.
        if(CMAKE_CXX_COMPILER_TARGET AND NOT CMAKE_ASM_COMPILER_TARGET)
            set(CMAKE_ASM_COMPILER_TARGET "${CMAKE_CXX_COMPILER_TARGET}")
        endif()
        enable_language(ASM)
        target_sources(isoline_core PRIVATE ${isolineSharedCopyKernel})
    endif()
    set(isolineHasSharedCopyKernelValue true)
    message(STATUS "[isoline] shared copy kernel: ${isolineSharedCopyKernel} (${isolineSharedCopyKernelAbi})")
    # The kernel's tiers, best first (runtime/SharedBulk.hpp, sharedBulkTiers()): its companion source, which
    # alone declares its entries, one per tier. Both x86-64 sources share SharedCopyX86_64Tiers.cpp.
    string(REGEX REPLACE "[.](S|asm)$" "Tiers.cpp" isolineSharedCopyTiers "${isolineSharedCopyKernel}")
else()
    set(isolineHasSharedCopyKernelValue false)
    set(isolineSharedCopyTiers runtime/SharedCopyPortableTiers.cpp)
    set(isolineSharedCopyKernel "none, relaxed C++ steps")
    message(STATUS "[isoline] shared copy kernel: none (relaxed C++ steps)")
endif()
# The park-wake and the shared copy kernel's rows this build does not select
# are the engine's on another target, and hashed into the build identity there.
set(isolineOtherThreadsSources
    runtime/WaitingLinux.cpp runtime/WaitingOtherPosix.cpp runtime/WaitingPosix.cpp runtime/WaitingWindows.cpp
    runtime/SharedCopyArm64.S runtime/SharedCopyX86_64.S runtime/SharedCopyX86_64.asm
    runtime/SharedCopyArm64Tiers.cpp runtime/SharedCopyX86_64Tiers.cpp runtime/SharedCopyPortableTiers.cpp)
list(REMOVE_ITEM isolineOtherThreadsSources ${isolineParkWakeRows} ${isolineSharedCopyTiers})
if(isolineHasSharedCopyKernelValue)
    list(REMOVE_ITEM isolineOtherThreadsSources ${isolineSharedCopyKernel})
endif()
isoline_build_identity_alternatives(TARGET isoline_core FILES ${isolineOtherThreadsSources})
target_sources(isoline_core PRIVATE ${isolineSharedCopyTiers})
configure_file(runtime/AtomicSupport.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/runtime/AtomicSupport.hpp" @ONLY)
target_sources(isoline_core
    PRIVATE
        Contracts.cpp
        Version.cpp
        api/CompileConfigOf.cpp
        # Not installed and not exported: the sealing seams (P8 D11), which only the engine and its tests call.
        api/detail/PrecompiledCode.hpp
        api/Engine.cpp
        api/EngineChoice.cpp
        api/ExecutionEngines.cpp
        api/Extern.cpp
        api/Imports.cpp
        api/Module.cpp
        api/RunnableHere.cpp
        api/SharedMemory.cpp
        api/Store.cpp
        api/Roots.cpp
        api/Aggregates.cpp
        ${isolineBinarySources}
        garbagecollection/Collector.cpp
        garbagecollection/CopyingCollector.cpp
        garbagecollection/Heap.cpp
        garbagecollection/HeapMemory.cpp
        garbagecollection/NullCollector.cpp
        garbagecollection/ObjectLayout.cpp
        garbagecollection/Roots.cpp
        object/Payload.cpp
        object/Structure.cpp
        reference/Aggregates.cpp
        reference/Atomics.cpp
        reference/Numerics.cpp
        reference/ReferenceInterpreter.cpp
        reference/Simd.cpp
        ${isolineFloatControl}
        ${isolineParkWakeRows}
        runtime/AtomicAccess.cpp
        runtime/AtomicExecution.cpp
        runtime/ConstantExpression.cpp
        runtime/CountingArena.cpp
        runtime/FloatEnvironment.cpp
        runtime/Forwarders.cpp
        runtime/ContextSlotLease.cpp
        runtime/HostCall.cpp
        runtime/DispatchRows.cpp
        runtime/ExecutionContext.cpp
        runtime/HostFunction.cpp
        runtime/HostRoots.cpp
        runtime/Instantiate.cpp
        runtime/LinearMemory.cpp
        runtime/MemoryLayout.cpp
        runtime/ReservedMemoryAllocator.cpp
        runtime/ReservedSharedMemoryAllocator.cpp
        runtime/PollGate.cpp
        runtime/SharedBulk.cpp
        runtime/SharedLinearMemory.cpp
        runtime/Store.cpp
        runtime/Unwinding.cpp
        runtime/ValueCheck.cpp
        runtime/WaiterTable.cpp
        runtime/Waiting.cpp
        runtime/ValueWords.cpp
        validate/Subtyping.cpp
        validate/TypeMatching.cpp
        validate/ValidatedModule.cpp
        validate/Validator.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/include"
        FILES
            api/CallError.hpp
            api/TypedCall.hpp
            api/Engine.hpp
            api/EngineChoice.hpp
            api/FaultHandlers.hpp
            api/ExecutionEngines.hpp
            api/Extern.hpp
            api/Imports.hpp
            api/Module.hpp
            api/RunnableHere.hpp
            api/SharedMemory.hpp
            api/StackId.hpp
            api/Store.hpp
            api/Roots.hpp
            api/Aggregates.hpp
            api/Types.hpp
            ${isolineBinaryHeaders}
            garbagecollection/CollectionPoll.hpp
            garbagecollection/Collector.hpp
            garbagecollection/CopyingCollector.hpp
            garbagecollection/Heap.hpp
            garbagecollection/HeapMemory.hpp
            garbagecollection/ObjectLayout.hpp
            garbagecollection/Roots.hpp
            garbagecollection/StorageTypes.hpp
            meta/FixedText.hpp
            object/Payload.hpp
            object/PayloadError.hpp
            object/RegisterFiles.hpp
            object/Sections.hpp
            object/Structure.hpp
            reference/Aggregates.hpp
            reference/Atomics.hpp
            reference/Numerics.hpp
            reference/ReferenceInterpreter.hpp
            reference/Simd.hpp
            runtime/Abrupt.hpp
            runtime/AtomicAccess.hpp
            runtime/AtomicExecution.hpp
            runtime/AtomicKernels.hpp
            runtime/AtomicTrapOrder.hpp
            runtime/ConstantExpression.hpp
            runtime/ContextSlotLease.hpp
            runtime/CountingArena.hpp
            runtime/ExecutionContext.hpp
            runtime/FloatEnvironment.hpp
            runtime/Forwarders.hpp
            runtime/HostCall.hpp
            runtime/HostRoots.hpp
            runtime/StoredValues.hpp
            runtime/HostFunction.hpp
            runtime/Instantiate.hpp
            runtime/Interrupt.hpp
            runtime/DebugHook.hpp
            runtime/DispatchRows.hpp
            runtime/InterruptWake.hpp
            runtime/Limits.hpp
            runtime/LinearMemory.hpp
            runtime/MemoryLayout.hpp
            runtime/MemoryView.hpp
            runtime/GcHeapView.hpp
            runtime/TypeId.hpp
            runtime/RefSlot.hpp
            runtime/ModuleCode.hpp
            runtime/PollGate.hpp
            runtime/RawValue.hpp
            runtime/ReservedMemoryAllocator.hpp
            runtime/ReservedSharedMemoryAllocator.hpp
            runtime/Segment.hpp
            runtime/SharedBulk.hpp
            runtime/SharedLinearMemory.hpp
            runtime/StableVector.hpp
            runtime/Store.hpp
            runtime/Trap.hpp
            runtime/TypedHostFrame.hpp
            runtime/TypedHostFunction.hpp
            runtime/TypedValue.hpp
            runtime/Unwinding.hpp
            runtime/Value.hpp
            runtime/ValueCheck.hpp
            runtime/ValueCheckTables.hpp
            runtime/ValueWords.hpp
            runtime/WaiterTable.hpp
            runtime/Waiting.hpp
            runtime/WaitingLinux.hpp
            runtime/WaitingPosix.hpp
            validate/Subtyping.hpp
            validate/TypeMatching.hpp
            validate/ValidatedModule.hpp
            validate/ValidationError.hpp
            validate/Validator.hpp
            Version.hpp
            "${PROJECT_BINARY_DIR}/include/isoline/Contracts.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/HostTarget.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/Inline.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/VersionConfig.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/runtime/NestedInvocationBytes.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/runtime/OptimizationBarrier.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/runtime/AtomicSupport.hpp")
# The platform layer (isoline::platform): its sources and headers, the row's implementation files among them.
add_subdirectory(platform)
target_compile_features(isoline_core PUBLIC cxx_std_23)
# Header-based like every target but the module consumers: never scanned for module dependencies, whatever
# CMP0155 says (module isoline is a target of its own, isoline_core_module).
set_target_properties(isoline_core PROPERTIES CXX_SCAN_FOR_MODULES OFF)
target_link_libraries(isoline_core PUBLIC core::base isoline::identity)
# The object payload names its module by the cache's digest (object/Payload.hpp).
target_link_libraries(isoline_core PUBLIC isoline_cache)
isoline_apply_target_policy(isoline_core)
# After the policy: the native features' flags follow the warning set (cmake/IsolineLanguageFeatures.cmake).
isoline_apply_language_features(isoline_core)
# Its compiles that take the most memory, a few at a time.
include(IsolineCompilePool)
isoline_pool_heavy_compiles(isoline_core "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory(numerics)
add_subdirectory(compiler)
add_subdirectory(execution)
# Fibers (isoline::fiber, P12): after the shared copy kernel's decision, whose target architecture and front end
# its backend's rows are keyed by too.
add_subdirectory(fiber)
set_property(SOURCE api/Store.cpp TARGET_DIRECTORY isoline_core APPEND PROPERTY COMPILE_DEFINITIONS
             "${ISOLINE_FIBER_SWITCH_SITE_DEFINITION}")
add_subdirectory(interpreter)
# Guest debugging (isoline::debug), which engines reach through runtime/DebugHook.hpp alone.
add_subdirectory(debug)
add_subdirectory(text)
# The debug information format DWARF (isoline::dwarf), on the standard library alone.
add_subdirectory(dwarf)
# JSON values (isoline::json), on the standard library alone.
add_subdirectory(json)
# The source behind a module's code (isoline::symbols), on isoline::core and the DWARF reader.
add_subdirectory(symbols)
# The debug server (isoline::dap), on the engine's debugger, symbols and JSON.
add_subdirectory(dap)
# The WIT reader (isoline::wit), on the text format's positions.
add_subdirectory(wit)
# The test support of the code that reaches files through core::fs, before the tool whose tests link it.
if(ISOLINE_TESTING)
    add_subdirectory(testing)
endif()
add_subdirectory(cli)
add_subdirectory(cache)

# Module isoline: the public names of isoline_core's and isoline_identity's header sets, re-exported by the
# generated isoline.cppm.
# binary, runtime, validate, interpreter, reference, compiler, execution, numerics, garbagecollection, meta, platform,
# cache and object are internal:
# isoline::api re-exports what of them is public. isoline::api::engines, the engine rows, is public.
isoline_add_module(
    NAME isoline
    LIBRARY isoline_core
    SOURCE isoline.cppm
    # isoline_identity: the engine identity's closure, split out of isoline_core for the cache's tools.
    HEADER_LIBRARIES isoline_identity
    NAMESPACES isoline isoline::api isoline::api::engines isoline::config isoline::debug
    INTERNAL_NAMESPACES isoline::binary isoline::runtime isoline::validate isoline::interpreter isoline::reference
                        isoline::compiler isoline::execution isoline::fiber isoline::numerics isoline::garbagecollection isoline::meta isoline::platform isoline::cache isoline::object
    # isoline/Contracts.hpp's: the declarations of the set spell their contracts through them. And
    # isoline/interpreter/DispatchAvailability.hpp's: the spelling of the tail calls the probe row passed with,
    # of the operation bodies' forced inlining where the front end has it, and of the threaded dispatch's
    # function, of the indeterminate invocation, and of the call path's steps kept out of line. And
    # isoline/interpreter/Threaded.hpp's: the threaded dispatch's jump, pc pin and label mark. And
    # isoline/runtime/Segment.hpp's: the forced inlining of the bulk helpers where the attribute exists, and
    # beside it in isoline/runtime/OptimizationBarrier.hpp a stub's settled path kept out of line. And
    # isoline/Inline.hpp's: the forced inlining, cold and hot paths of the component call route. And
    # isoline/runtime/TypedValue.hpp's: whether a typed host function's thunk takes V128s as native vectors,
    # which isoline/runtime/TypedHostFunction.hpp reads too. And isoline/compiler/machine/Contracts.hpp's: the
    # parenthesized lists of a PseudoContracts.def row, which each target's Instructions.hpp spreads.
    DEFINED_MACROS ISOLINE_ALWAYS_INLINE ISOLINE_COLD ISOLINE_HOT ISOLINE_DECLARATION_CONTRACTS ISOLINE_PRE ISOLINE_POST ISOLINE_INTERPRETER_MUSTTAIL
                   ISOLINE_TYPED_HOST_NATIVE_VECTORS
                   ISOLINE_HAS_STD_ATOMIC_REF ISOLINE_HAS_GNU_ATOMIC_BUILTINS ISOLINE_HAS_INTERLOCKED_INTRINSICS
                   ISOLINE_INTERPRETER_BODY ISOLINE_INTERPRETER_THREADED_FUNCTION
                   ISOLINE_INTERPRETER_THREADED_JUMP ISOLINE_INTERPRETER_THREADED_PIN
                   ISOLINE_INTERPRETER_THREADED_MARK ISOLINE_RUNTIME_BULK
                   ISOLINE_INTERPRETER_INDETERMINATE ISOLINE_INTERPRETER_APART ISOLINE_INTERPRETER_COLD
                   ISOLINE_RUNTIME_COLD ISOLINE_CONTRACT_LIST)

if(ISOLINE_TESTING)
    # Every *_test.cpp under src/isoline/ is one translation unit of the single unit-test binary,
    # except in the directories whose tests link a target of their own and build their own binary, their
    # subdirectories included (meta/reflection's only where reflection is native, below).
    # Those under a posix/ directory test what only POSIX systems have (signal dispositions), and those under a
    # linux/ directory what only Linux has (glibc's stack query), each added on those alone, so that no test
    # source checks for the platform.
    set(isolineSeparateTestDirectories text dwarf json symbols dap wit wasi cli cache meta/reflection)
    file(GLOB_RECURSE isolineTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    foreach(directory IN LISTS isolineSeparateTestDirectories)
        list(FILTER isolineTestSources EXCLUDE REGEX "/${directory}/([^/]+/)*[^/]*_test\\.cpp$")
    endforeach()
    list(FILTER isolineTestSources EXCLUDE REGEX "/(posix|linux|macos)/[^/]*_test\\.cpp$")
    # The C API's C++ tests link the C library, so they are a binary of their own (src/isoline/c/).
    list(FILTER isolineTestSources EXCLUDE REGEX "^${CMAKE_CURRENT_SOURCE_DIR}/c/")
    # The component model's tests are a binary of their own (component/CMakeLists.txt), as isoline_core
    # links no component code.
    list(FILTER isolineTestSources EXCLUDE REGEX "/component/")
    if(UNIX)
        file(GLOB_RECURSE isolinePosixTestSources CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/*/posix/*_test.cpp")
        list(APPEND isolineTestSources ${isolinePosixTestSources})
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        file(GLOB_RECURSE isolineLinuxTestSources CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/*/linux/*_test.cpp")
        list(APPEND isolineTestSources ${isolineLinuxTestSources})
    endif()
    if(ISOLINE_TARGET_APPLE)
        file(GLOB_RECURSE isolineMacOSTestSources CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/*/macos/*_test.cpp")
        list(APPEND isolineTestSources ${isolineMacOSTestSources})
    endif()
    # A separate directory's posix/ tests are its own binary's too.
    foreach(directory IN LISTS isolineSeparateTestDirectories)
        list(FILTER isolineTestSources EXCLUDE REGEX "/${directory}/(posix|linux|macos)/[^/]*_test\\.cpp$")
    endforeach()
    # runtime/testing/SmallStackThread.hpp, a library of its own: the spec harness runs a script's threads on
    # it too (tests/spec). Its platform's half is one row per platform, and its stack size (SmallStackBytes)
    # the host-stack row's, above. The platform's half of runtime/testing/ThreadCpuTime.hpp is the unit tests'.
    if(WIN32)
        add_library(isoline_small_stack_thread STATIC runtime/testing/SmallStackThreadWindows.cpp)
        list(APPEND isolineTestSources runtime/testing/ThreadCpuTimeWindows.cpp)
        set_source_files_properties(runtime/testing/ThreadCpuTimeWindows.cpp
            PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
    else()
        add_library(isoline_small_stack_thread STATIC runtime/testing/SmallStackThreadPosix.cpp)
        find_package(Threads REQUIRED)
        target_link_libraries(isoline_small_stack_thread PUBLIC Threads::Threads)
        list(APPEND isolineTestSources runtime/testing/ThreadCpuTimePosix.cpp)
    endif()
    target_link_libraries(isoline_small_stack_thread PUBLIC isoline::core)
    target_compile_definitions(isoline_small_stack_thread PUBLIC ISOLINE_SMALL_STACK_BYTES=${isolineSmallStackBytes})
    isoline_apply_target_policy(isoline_small_stack_thread)
    # The compiler's half of runtime/testing/StackAddress.hpp: GCC and Clang's frame-address builtin, or MSVC's
    # (and clang-cl's) return-address intrinsic.
    if(MSVC)
        list(APPEND isolineTestSources runtime/testing/StackAddressMsvc.cpp)
    else()
        list(APPEND isolineTestSources runtime/testing/StackAddressGnu.cpp)
    endif()
    # Where contracts are native, the violation handler the [.contract] cases end through
    # (runtime/testing/ContractViolation.hpp); clang-tidy, which parses no contracts, does not read it.
    if(ISOLINE_CONTRACTS_PATH STREQUAL "native")
        list(APPEND isolineTestSources runtime/testing/ContractViolationHandler.cpp)
        set_source_files_properties(runtime/testing/ContractViolationHandler.cpp PROPERTIES SKIP_LINTING ON)
    endif()
    # The stress collector (garbagecollection/testing/StressCollector.hpp), which the stress runs decorate their
    # collector with.
    list(APPEND isolineTestSources garbagecollection/testing/StressCollector.cpp)
    # The compiled-code harness (execution/testing/CompileOne.hpp) and the platform's half of the page
    # protection the code memory tests read (execution/testing/PageProtection.hpp), one row per platform.
    # The SMT-LIB printer of meanings (compiler/machine/testing/SmtLib.hpp): tests and tools only.
    list(APPEND isolineTestSources compiler/machine/testing/SmtLib.cpp)
    # A meaning's numeric kernels evaluated by numerics (compiler/machine/testing/KernelEvaluation.hpp): tests only.
    list(APPEND isolineTestSources compiler/machine/testing/KernelEvaluation.cpp)
    # One instruction run, for the instruction meanings' checks against the CPU (compiler/machine/testing/ExecuteOne.hpp).
    list(APPEND isolineTestSources compiler/machine/testing/ExecuteOne.cpp)
    list(APPEND isolineTestSources execution/testing/CompileOne.cpp execution/testing/SentinelThunk.cpp
                                   execution/testing/UnwindProbeCode.cpp
                                   execution/testing/ShadowStackCode.cpp)
    if(ISOLINE_TARGET_WINDOWS)
        list(APPEND isolineTestSources execution/testing/PageProtectionWindows.cpp)
        set_source_files_properties(execution/testing/PageProtectionWindows.cpp
            PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
    elseif(ISOLINE_TARGET_APPLE)
        list(APPEND isolineTestSources execution/testing/PageProtectionMacOS.cpp)
    elseif(ISOLINE_TARGET_FREEBSD)
        list(APPEND isolineTestSources execution/testing/PageProtectionFreeBSD.cpp)
    else()
        list(APPEND isolineTestSources execution/testing/PageProtectionLinux.cpp)
    endif()
    # The fiber tests' probes (fiber/testing/CalleeSavedProbe.hpp): the Switch backend's architecture's assembly,
    # chosen by fiber/CMakeLists.txt, or a stub where the build has no Switch backend, whose fiber cases skip.
    list(APPEND isolineTestSources ${isolineFiberTestSources})
    # The hardening helper's runner of the arm64 hardening tests (execution/testing/HardeningHelper.hpp): arm64
    # Linux spawns the helper; every other target runs none.
    if(isolineHostArchitecture STREQUAL "Arm64" AND ISOLINE_TARGET_LINUX)
        set(isolineHardeningHelperRunner execution/testing/HardeningHelperRunner.cpp)
    else()
        set(isolineHardeningHelperRunner execution/testing/HardeningHelperRunnerNone.cpp)
    endif()
    list(APPEND isolineTestSources ${isolineHardeningHelperRunner})
    # The encoding oracles' samples (compiler/x86_64/EncodingSamples.hpp, compiler/arm64/EncodingSamples.hpp,
    # compiler/machine/ShadowStackSamples.hpp): test support, built into the unit tests and tests/encoding's
    # samples programs, never into the library.
    list(APPEND isolineTestSources compiler/x86_64/EncodingSamples.cpp compiler/arm64/EncodingSamples.cpp
                compiler/machine/ShadowStackSamples.cpp)
    # The platform row's test helpers (platform/testing/), one file per seam (cmake/IsolinePlatform.cmake).
    isoline_platform_sources(test "${ISOLINE_PLATFORM_SYSTEM}" "${ISOLINE_PLATFORM_ARCHITECTURE}"
                             isolinePlatformTestSources)
    list(TRANSFORM isolinePlatformTestSources PREPEND platform/)
    list(APPEND isolineTestSources ${isolinePlatformTestSources})
    add_executable(isoline_test ${isolineTestSources})
    # The hardening helper, a process of its own that must die by a signal where its code breaks what the
    # hardening enforces (HardeningHelper.cpp): built where it runs (arm64 Linux), and named to the tests by
    # ISOLINE_HARDENING_HELPER, empty elsewhere.
    if(isolineHardeningHelperRunner STREQUAL "execution/testing/HardeningHelperRunner.cpp")
        add_executable(isoline_hardening_helper
            execution/testing/HardeningHelper.cpp execution/testing/CompileOne.cpp)
        target_link_libraries(isoline_hardening_helper PRIVATE isoline::core isoline::text)
        if(NOT WIN32)
            find_package(Threads REQUIRED)
            target_link_libraries(isoline_hardening_helper PRIVATE Threads::Threads)
        endif()
        isoline_apply_target_policy(isoline_hardening_helper TEST)
        add_dependencies(isoline_test isoline_hardening_helper)
        target_compile_definitions(isoline_test
                                   PRIVATE ISOLINE_HARDENING_HELPER="$<TARGET_FILE:isoline_hardening_helper>")
    else()
        target_compile_definitions(isoline_test PRIVATE ISOLINE_HARDENING_HELPER="")
    endif()
    # The text format, which the compiled-code suites build their modules from (execution/testing/CompileOne.hpp).
    # isoline::cache as well: ObjectLimits_test ties the cache's module limit to the engine's, which only a binary
    # that links both can.
    target_link_libraries(isoline_test PRIVATE isoline::core isoline::text isoline::cache isoline_cache_testing
                                               isoline_small_stack_thread core::platform Catch2::Catch2WithMain)
    target_compile_definitions(isoline_test PRIVATE ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES}
                                                   ISOLINE_TEST_REQUESTS_SHADOW_STACKS=${isolineTestRequestsShadowStacks}
                                                   "ISOLINE_HOST_LAYOUT_ROW_FILE=\"${isolineHostLayoutRow}\"")
    # A function the tests need called, never inlined (the stack painting's calibration): the attribute each
    # compiler frontend spells it with, MSVC's (and clang-cl's) or GCC's and Clang's.
    if(MSVC)
        target_compile_definitions(isoline_test PRIVATE "ISOLINE_TEST_NOINLINE=__declspec(noinline)")
    else()
        target_compile_definitions(isoline_test PRIVATE "ISOLINE_TEST_NOINLINE=[[gnu::noinline]]")
    endif()
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(isoline_test PRIVATE Threads::Threads)
    endif()
    # The source tree, from which tests derive the paths of their data: tests/spec, and docs/embedding.md,
    # whose generated blocks PublishedLimits_test checks against the tables. The operating system the tests
    # run on, by CMake's name for it: what HostTarget_test checks the generated host ABI, which the
    # compiler's predefined macros chose, against.
    # The architecture CMake found a backend's row for (empty where none, as on s390x), which HostTarget_test
    # checks the generated HostArchitecture against; and whether the tests run under a cross build's emulator
    # (qemu-user, wine), whose guest stack no RLIMIT_STACK sizes. Whether this is a build for several
    # architectures at once, whose platform row is Other although each architecture's compile names its own:
    # what PlatformTable_test expects of ThisPlatform then.
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        set(isolineTestEmulated 1)
    else()
        set(isolineTestEmulated 0)
    endif()
    if(isolineOsxArchitectureCount GREATER 1)
        set(isolineTestSeveralArchitectures 1)
    else()
        set(isolineTestSeveralArchitectures 0)
    endif()
    target_compile_definitions(isoline_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                   ISOLINE_TEST_SYSTEM_NAME="${CMAKE_SYSTEM_NAME}"
                                                   ISOLINE_TEST_HOST_ARCHITECTURE="${isolineHostArchitecture}"
                                                   ISOLINE_TEST_EMULATED=${isolineTestEmulated}
                                                   ISOLINE_CANCELLATION_SWEEP_STRIDE=${isolineSweepStride}
                                                   ISOLINE_TEST_SEVERAL_ARCHITECTURES=${isolineTestSeveralArchitectures})
    # The architectures CMake registers the compiled engine's tests for, which TargetTable_test checks against
    # the target table.
    list(JOIN isolineCompiledArchitectures "," isolineCompiledArchitectureList)
    target_compile_definitions(isoline_test
                               PRIVATE ISOLINE_TEST_COMPILED_ARCHITECTURES="${isolineCompiledArchitectureList}")
    isoline_apply_target_policy(isoline_test TEST)
    # The unit run, one test per area: an area is the part of a case's name before its first dot (letters,
    # digits and underscores: X86_64Encoder), and isoline_test.<area> runs every case of it ("<area>.*"), so
    # that the areas run in parallel and each has a bound of its own. A row is the area, then its TIMEOUT in
    # seconds when it is not the default, a bound that turns a hang (an interrupt test whose poll went
    # missing) into a failure; ISOLINE_TEST_TIMEOUT_FACTOR multiplies each under an emulator. Then a label
    # besides unit, when it has one: interpreter for the interpreter's own areas (src/isoline/interpreter),
    # which `ctest -L interpreter` selects with the spec suite on that engine. isoline_test.areas checks that
    # every case belongs to a row's area.
    # The hidden cases run apart: the [.contract] ones in tests/CMakeLists.txt, the [perf] ones below. So do
    # the [memory] cases (growth past a store's budgets, hostile deltas), under a hard memory cap, so that a
    # broken bound fails small instead of starving a shared machine.
    set(isolineTestDefaultTimeout 120)
    set(isolineTestAreas
        "AlternateSignalStack"
        "AlternateStack"
        "ApiAggregates"
        "Arm64Atomics"
        "Arm64Contracts"
        "Arm64Conventions"
        "Arm64Encoder|300"
        "Arm64EncodingSamples"
        "Arm64Exceptions|300"
        "Arm64Executed|600"
        "Arm64Expansion"
        "Arm64Frame|300"
        "Arm64Frames"
        "Arm64Gc|300"
        "Arm64GuardMode|300"
        "Arm64Hardening"
        "Arm64Hostile"
        "Arm64Immediates"
        "Arm64Instructions"
        "Arm64Lowering"
        "Arm64Meanings"
        "Arm64Memory|300"
        "Arm64Registers"
        "Arm64Relaxed|300"
        "Arm64Routines"
        "Arm64Selector"
        "Arm64Sequences"
        "Arm64Simd|900"
        "Arm64Steps"
        "Arm64TailCall|300"
        "Arm64Target|300"
        "Arm64Trampoline|300"
        "Artifact"
        "AtomicAccess"
        "AtomicTrapOrder"
        "BodyUnits"
        "BoundsChecks|300"
        "BranchLayout|300"
        "BranchHints"
        "Bulk|interpreter"
        "ByteReader"
        "Cache"
        "CacheRoundTrip"
        "CallingConvention"
        "Calls|300|interpreter"
        "ChainAction"
        "ChooseEngine"
        "Code|interpreter"
        "CodeBuffer"
        "CodeDump"
        "CodeMap"
        "CodeMapping|interpreter"
        "CodeRegistry"
        "CollectionTrigger"
        "Collector"
        "CompileCancellation"
        "CompileConfig"
        "CompileConfigOf"
        "CompileError"
        "CompiledCodeIndex"
        "CompiledExecutor"
        "CompiledGc"
        "CompiledModuleCode"
        "CompiledRoots"
        "Compiler|300"
        "ConstantDivision"
        "ConstantFolding"
        "ConstantExpression"
        "ContextLayout"
        "ControlFlowGuard"
        "Contract|300"
        "Contracts"
        "CopyingCollector"
        "CountingArena"
        "CountingSort"
        "CpuFeatureCap"
        "CpuFeatureProbe"
        "CpuFeatures"
        "DecodeError"
        "Decoder"
        "Disassembler"
        "DebugCalls|interpreter"
        "DebugGuests|interpreter"
        "Debugger|interpreter"
        "DebugLowering|interpreter"
        "DebugStepping|interpreter"
        "DebugTraps|interpreter"
        "Dispatch|interpreter"
        "Dominators|300"
        "Encoder|300"
        "EncodingSamples"
        "Engine"
        "EnumRows"
        "Exceptions|interpreter"
        "ExecuteOne"
        "ExecutionContext"
        "ExpansionSteps"
        "Externs"
        "FaultClassification"
        "FaultCodes"
        "FaultContext"
        "FaultHandler"
        "FaultInterception"
        "FaultSites"
        "FeatureSupport"
        "Features"
        "Fiber"
        "FiberBackend"
        "FiberSanitizer"
        "FiberStack"
        "FixedText"
        "FrameDescription"
        "FrameLayout"
        "FrameRule"
        "FloatEnvironment"
        "FrameWalker"
        "Function"
        "FunctionArena"
        "GuardMode"
        "Guards"
        "Heap"
        "HeapMemory"
        "HandlerValidation"
        "HardwareCapabilities"
        "HeapMemoryAllocator"
        "HostBoundary|interpreter"
        "HostCall"
        "HostContext"
        "HostExceptions"
        "HostFunction"
        "HostTarget"
        "Hostile|600"
        "Identity"
        "Immediates"
        "Imports"
        "Instantiate"
        "InstructionCache"
        "Interpreter|interpreter"
        "InterpreterGc|interpreter"
        "InterpreterThreads|interpreter"
        "Interrupt"
        "Interrupter"
        "KnownBits"
        "KnownStackBounds"
        "JitMemory"
        "Limits"
        "LinearMemory"
        "LinearScan|300"
        "Linearize|300"
        "LittleEndian|interpreter"
        "Liveness|300"
        "LoopAssignments|300"
        "Lowering|600|interpreter"
        "LoweringRows|interpreter"
        "MachineFunction"
        "MachineVerifier"
        "Meaning"
        "Memory|interpreter"
        "MemoryAccess"
        "MemoryLayout"
        "MemoryLayoutTable"
        "MemoryTranslation|300"
        "Module"
        "ModuleEquality"
        "NameSection"
        "NestedTypedCall|300"
        "NullNormalization|interpreter"
        "NumericEdges|600"
        "NullCollector"
        "Numerics"
        "ObjectLimits"
        "Observer"
        "ObjectLayout"
        "Opcode"
        "OpcodeNames"
        "OperationMeanings"
        "OperationTable|interpreter"
        "OwnedRoot"
        "Optimization|300"
        "PageSizeProbe"
        "ParallelMoves"
        "Passes"
        "PausedGuest|interpreter"
        "Payload"
        "PlatformCodeMemory"
        "PlatformTable"
        "PollGate"
        "PollSites"
        "PollSiteTable"
        "PolledGrowth"
        "PoolValidation"
        "PooledFiberStackAllocator"
        "Precompiled"
        "PrecompiledPlacement"
        "Profiler"
        "ProvidedMemoryAllocator"
        "PublishedLimits"
        "RawValue"
        "ReallocatingMemoryAllocator"
        "RecordingBarrier"
        "Reference"
        "ReferenceAtomics"
        "ReferenceGc"
        "ReferenceInterpreter|300"
        "ReservedSharedMemory"
        "Registers"
        "Relaxed"
        "RelaxedResults"
        "Rewrite"
        "Roots"
        "RootScope"
        "RowContextEntry"
        "RunnableHere"
        "RuntimeStubs"
        "Segment"
        "Selector|600"
        "ShadowStack"
        "ShadowStackStatus"
        "SharedBulk"
        "SharedLinearMemory"
        "SharedMemory"
        "SharedMemoryLimitTable"
        "Simd|300|interpreter"
        "SimdKernels"
        "SimdTierTable"
        "SiteValidation"
        "SlotCodec|interpreter"
        "SlotCopies"
        "SmallStackThread"
        "SpillSlots"
        "Steps"
        "StableVector"
        "StackBounds"
        "StorageTypes"
        "StackMapValidation"
        "StackMaps"
        "StagedFeatures"
        "Stepper"
        "Store"
        "StoredValues"
        "StoreForwarding"
        "StressCollector"
        "Structure"
        "Subtyping"
        "Tables|interpreter"
        "Target|1200"
        "TargetDescription"
        "TargetTable"
        "TernaryLogic"
        "ThreadCpuTime"
        "Threads"
        "ThreadsTsan"
        "Trampoline"
        "Translation"
        "Translator|300"
        "Trap"
        "TypeCanon"
        "TypeMatching"
        "TypedCall|300"
        "TypedEntry"
        "TypedHostContext"
        "TypedHostFunction"
        "TypedHostLeaf"
        "Unwind|300"
        "UnwindExecuted"
        "UnwindItems"
        "UnwindProbe"
        "UnwindRegistration"
        "TypedReferences"
        "Types"
        "ValidatedModule"
        "Validator"
        "Value"
        "ValueCheck"
        "ValueWords"
        "Verifier|300"
        "Version"
        "VirtualMemory"
        "Views"
        "Wait"
        "WaiterTable"
        "WideArithmetic"
        "WindowsUnwind"
        "X86Atomics"
        "X86_64Contracts"
        "X86_64Encoder|300"
        "X86_64Exceptions|300"
        "X86_64Expansion"
        "X86_64Frames"
        "X86_64Gc|300"
        "X86_64Hostile"
        "X86_64MachineVerifier"
        "X86_64Meanings"
        "X86_64Relaxed|300"
        "X86_64Routines"
        "X86_64Selector"
        "X86_64Sequences"
        "X86_64Simd|900"
        "X86_64Steps"
        "X86_64TailCall|300")
    # The cases of an area that run an entry each, side by side, as the compiler's hostile cases do: a row is
    # the area, the case's name past the area's dot, the entry's TIMEOUT in seconds, and, for a case that
    # splits its own work, how many parts it runs in. Each runs as isoline_test.<area>.<case>, a split one as
    # isoline_test.<area>.<case>.<part> with ISOLINE_TEST_PART and ISOLINE_TEST_PARTS set (the case reads
    # them, execution/testing/EnvironmentNumber.hpp); the area's own entry runs its other cases. The cancellation sweeps, one per
    # phase, the passes' included, each compile a shape again for every question it stops at: under ASan on a
    # loaded 32-core host the verifier's took 30 s, selection's 15 s and encoding's 200 s; allocation's, which
    # divides its large shapes (AllocationDivisor), 38 s. The arm64 compiles of the benchmark guests, every guest
    # under two ABIs and two modes, sum to some 900 s under ASan, almost all of it the twelve of the three 1 MiB
    # JavaScript engines: in six parts, two of those twelve each, every part took about 150 s beside the others.
    # arm64's own sweeps took 80 s (encoding's) and 26 s (selection's) under ASan beside the asan suite, and
    # twice that on an arm64 runner, which left their area at its 300 s bound. A row ends in the labels its entry
    # carries besides unit: `interpreter` for a case of the interpreter's own areas, which `ctest -L interpreter`
    # selects as it does their area, and `threading` for a case tagged [threading] or [atomics], which the TSan
    # gate selects (ctest -L threading); isoline_test.threading leaves such a case to its entry, so that it runs
    # once per lane. Hostile.cancelsFromAnotherThread, four compiles of a 200'000-instruction function, took
    # about 70 % of isoline_test.threading (29 of 42 s under ASan, 35 of 50 s under TSan, locally), which put
    # that entry at 61-98 % of its 120 s on green CI runs and past it on a slow runner. Alone it takes 30-33 s
    # locally under ASan and TSan and an estimated 83 s on arm64 ASan, the slowest, which a runner 1.45-1.7 times
    # slower puts past 120 s; 300 s, as its sibling sweeps have, is tighter than the Hostile area's 600 s it ran
    # under. InterpreterThreads.everyRowMatchesReference, every atomic access row through each of the
    # interpreter's three dispatches, is CPU-bound and took 38 % of isoline_test.threading (6.6 of 17.4 s under
    # ASan, locally). At nice 19 beside a loaded host's compiles it starved, 17-32 s a dispatch (71 s wall for
    # 18 s of CPU, alone), which put that entry at 73-98 % of its 120 s. Its own entry keeps the 120 s both
    # entries it ran in have.
    set(isolineTestAreaCases
        "Arm64Target|compilesEveryGuestUnderEveryAbiAndMode|600|6"
        "Arm64Target|stopsEncodingAtEveryQuestion|300"
        "Arm64Target|stopsSelectionAtEveryQuestion|300"
        "CompileCancellation|stopsThePassesAtEveryQuestion|600"
        "CompileCancellation|stopsTheVerifierAtEveryQuestion|300"
        "CompileCancellation|stopsSelectionAtEveryQuestion|300"
        "CompileCancellation|stopsAllocationAtEveryQuestion|300"
        "CompileCancellation|stopsEncodingAtEveryQuestion|600"
        "Hostile|cancelsFromAnotherThread|300|threading"
        "InterpreterThreads|everyRowMatchesReference|120|interpreter|threading")
    # An area's name, and a case's past its area's dot: letters, digits and underscores.
    set(isolineTestName "[A-Za-z][A-Za-z0-9_]*")
    set(isolineThreadingApart "")
    foreach(row IN LISTS isolineTestAreaCases)
        if(row MATCHES "^(${isolineTestName})\\|(${isolineTestName})\\|([0-9]+)(\\|([1-9][0-9]*))?((\\|(interpreter|threading))*)$")
            set(area "${CMAKE_MATCH_1}")
            set(case "${CMAKE_MATCH_2}")
            math(EXPR timeout "${CMAKE_MATCH_3} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
            set(parts "${CMAKE_MATCH_5}")
            string(REGEX MATCHALL "[a-z]+" rowLabels "${CMAKE_MATCH_6}")
            set(labels unit ${rowLabels})
        else()
            message(FATAL_ERROR "isolineTestAreaCases: expected "
                                "'<area>|<case>|<seconds>[|<parts>][|interpreter][|threading]', got '${row}'")
        endif()
        string(APPEND isolineTestAreaApart_${area} " ~\"${area}.${case}\"")
        if("threading" IN_LIST labels)
            string(APPEND isolineThreadingApart " ~\"${area}.${case}\"")
        endif()
        if(NOT parts)
            add_test(NAME isoline_test.${area}.${case} COMMAND isoline_test "~[.] ~[memory] ${area}.${case}")
            set_tests_properties(isoline_test.${area}.${case} PROPERTIES LABELS "${labels}" TIMEOUT ${timeout})
            continue()
        endif()
        math(EXPR lastPart "${parts} - 1")
        foreach(part RANGE ${lastPart})
            add_test(NAME isoline_test.${area}.${case}.${part}
                     COMMAND isoline_test "~[.] ~[memory] ${area}.${case}")
            set_tests_properties(isoline_test.${area}.${case}.${part} PROPERTIES
                                 LABELS "${labels}" TIMEOUT ${timeout}
                                 ENVIRONMENT "ISOLINE_TEST_PART=${part};ISOLINE_TEST_PARTS=${parts}")
        endforeach()
    endforeach()
    set(isolineTestAreaNames)
    foreach(row IN LISTS isolineTestAreas)
        if(row MATCHES "^(${isolineTestName})(\\|([0-9]+))?(\\|(interpreter))?$")
            set(area "${CMAKE_MATCH_1}")
            set(timeout "${CMAKE_MATCH_3}")
            set(labels unit ${CMAKE_MATCH_5})
        else()
            message(FATAL_ERROR "isolineTestAreas: expected '<area>[|<seconds>][|interpreter]', got '${row}'")
        endif()
        if(NOT timeout)
            set(timeout ${isolineTestDefaultTimeout})
        endif()
        math(EXPR timeout "${timeout} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
        list(APPEND isolineTestAreaNames "${area}")
        # The tags and the cases run apart first: Catch2 reads a name pattern to the end of the argument. A name
        # pattern selects hidden cases too, which ~[.] leaves to their own tests.
        add_test(NAME isoline_test.${area} COMMAND isoline_test "~[.] ~[memory] ~[guardpages] ~[shadow-stack]${isolineTestAreaApart_${area}} ${area}.*")
        # An area whose every case skips on this host (no backend to seal code for, or Arm64Executed on a host
        # that runs no arm64 code) exits 4: skipped.
        set_tests_properties(isoline_test.${area} PROPERTIES LABELS "${labels}" TIMEOUT ${timeout}
                                                             SKIP_RETURN_CODE 4)
        # The contract and latency cases run a guard-page engine row too (api/testing/EngineRows.hpp).
        if(ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT)
            set_tests_properties(isoline_test.${area} PROPERTIES
                                 ENVIRONMENT_MODIFICATION "${ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT}")
        endif()
    endforeach()
    # A cross build's emulator runs the binary there too; a list, passed with | between its items.
    string(REPLACE ";" "|" isolineAreaEmulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
    string(REPLACE ";" "," isolineTestAreaList "${isolineTestAreaNames}")
    add_test(NAME isoline_test.areas
             COMMAND ${CMAKE_COMMAND} -DTEST_BINARY=$<TARGET_FILE:isoline_test>
                     "-DTEST_EMULATOR=${isolineAreaEmulator}" "-DSELECTION=~[memory]~[guardpages]~[shadow-stack]"
                     "-DAREAS=${isolineTestAreaList}" -P "${PROJECT_SOURCE_DIR}/tests/CheckTestAreas.cmake")
    set_tests_properties(isoline_test.areas PROPERTIES LABELS unit)
    # isoline_identity's headers are standard-library only, and the closure of its headers and its sources is its
    # header set (IdentityHeaders_test.cmake): every header of the set and every source compiled alone, with only
    # src/ and the identity's generated directory on the include path. A fixture proves each refusal.
    get_target_property(isolineIdentityHeaderSet isoline_identity HEADER_SET)
    set(isolineIdentityHeaders "")
    foreach(header IN LISTS isolineIdentityHeaderSet)
        cmake_path(ABSOLUTE_PATH header BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        list(APPEND isolineIdentityHeaders "${header}")
    endforeach()
    list(JOIN isolineIdentityHeaders "\n" isolineIdentityHeaderLines)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-headers.txt" "${isolineIdentityHeaderLines}\n")
    get_target_property(isolineIdentitySourceList isoline_identity SOURCES)
    set(isolineIdentitySources "")
    foreach(source IN LISTS isolineIdentitySourceList)
        if(source MATCHES "[.]cpp$")
            cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
            list(APPEND isolineIdentitySources "${source}")
        endif()
    endforeach()
    list(JOIN isolineIdentitySources "\n" isolineIdentitySourceLines)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-sources.txt" "${isolineIdentitySourceLines}\n")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-include-roots.txt"
         "${PROJECT_SOURCE_DIR}/src\n${isolineIdentityGeneratedRoot}\n")
    # What a source is compiled with besides the roots: the contracts seam's forwarder and core-cpp's headers; the
    # seam's own headers are the one thing a source may read that the header set does not hold.
    list(JOIN ISOLINE_CORE_CPP_INCLUDE_DIRECTORIES "\n" isolineIdentityCoreCppIncludes)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-source-includes.txt"
         "${ISOLINE_PRIVATE_INCLUDE_DIR}\n${isolineIdentityCoreCppIncludes}\n")
    isoline_language_feature_compile(isolineIdentityStandard isolineIdentityFeatureOptions)
    list(JOIN isolineIdentityFeatureOptions "\n" isolineIdentityFeatureLines)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-source-flags.txt"
         "-std=c++${isolineIdentityStandard}\n${isolineIdentityFeatureLines}\n")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-source-seams.txt"
         "${PROJECT_SOURCE_DIR}/src/isoline/meta/contracts/Check.hpp\n"
         "${PROJECT_SOURCE_DIR}/src/isoline/meta/fallback/contracts/Check.hpp\n")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC" OR MSVC)
        set(isolineIdentityHeadersFrontend MSVC)
    else()
        set(isolineIdentityHeadersFrontend GNU)
    endif()
    set(isolineIdentityHeadersCommand
        ${CMAKE_COMMAND} "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DFRONTEND=${isolineIdentityHeadersFrontend}"
        "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}" "-DHEADER_SET=${CMAKE_CURRENT_BINARY_DIR}/identity-headers.txt"
        "-DSOURCE_SET=${CMAKE_CURRENT_BINARY_DIR}/identity-sources.txt"
        "-DSOURCE_INCLUDES=${CMAKE_CURRENT_BINARY_DIR}/identity-source-includes.txt"
        "-DSOURCE_FLAGS=${CMAKE_CURRENT_BINARY_DIR}/identity-source-flags.txt"
        "-DSOURCE_SEAMS=${CMAKE_CURRENT_BINARY_DIR}/identity-source-seams.txt"
        "-DINCLUDE_ROOTS=${CMAKE_CURRENT_BINARY_DIR}/identity-include-roots.txt")
    add_test(NAME identity-headers-std-only
             COMMAND ${isolineIdentityHeadersCommand} -P "${CMAKE_CURRENT_SOURCE_DIR}/IdentityHeaders_test.cmake")
    # A fixture is a member of the set, so that only what it includes is refused.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-headers-fixtures.txt"
         "${isolineIdentityHeaderLines}\n${PROJECT_SOURCE_DIR}/tests/identity-headers/ReachesTheEngine.hpp\n"
         "${PROJECT_SOURCE_DIR}/tests/identity-headers/NamesACHeader.hpp\n")
    set(isolineIdentityHeadersFixtureCommand
        ${CMAKE_COMMAND} "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DFRONTEND=${isolineIdentityHeadersFrontend}"
        "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}" "-DHEADER_SET=${CMAKE_CURRENT_BINARY_DIR}/identity-headers-fixtures.txt"
        "-DINCLUDE_ROOTS=${CMAKE_CURRENT_BINARY_DIR}/identity-include-roots.txt")
    add_test(NAME identity-headers-std-only.refusesTheEngine
             COMMAND ${isolineIdentityHeadersFixtureCommand}
                     "-DROOTS=${PROJECT_SOURCE_DIR}/tests/identity-headers/ReachesTheEngine.hpp"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/IdentityHeaders_test.cmake")
    set_tests_properties(identity-headers-std-only.refusesTheEngine PROPERTIES
                         PASS_REGULAR_EXPRESSION "binary/Types[.]hpp is read, and is not in isoline_identity's header set")
    add_test(NAME identity-headers-std-only.refusesACHeader
             COMMAND ${isolineIdentityHeadersFixtureCommand}
                     "-DROOTS=${PROJECT_SOURCE_DIR}/tests/identity-headers/NamesACHeader.hpp"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/IdentityHeaders_test.cmake")
    set_tests_properties(identity-headers-std-only.refusesACHeader PROPERTIES
                         PASS_REGULAR_EXPRESSION "NamesACHeader[.]hpp: '#include <stdint[.]h>' names a non-standard header")
    # A source is not a member: what it reads is refused, as an identity source reaching the runtime is.
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/identity-sources-fixtures.txt"
         "${PROJECT_SOURCE_DIR}/tests/identity-headers/SourceReachesTheRuntime.cpp\n")
    add_test(NAME identity-headers-std-only.refusesASourceReachingTheRuntime
             COMMAND ${isolineIdentityHeadersFixtureCommand}
                     "-DSOURCE_SET=${CMAKE_CURRENT_BINARY_DIR}/identity-sources-fixtures.txt"
                     "-DROOTS=${PROJECT_SOURCE_DIR}/tests/identity-headers/SourceReachesTheRuntime.cpp"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/IdentityHeaders_test.cmake")
    set_tests_properties(identity-headers-std-only.refusesASourceReachingTheRuntime PROPERTIES
                         PASS_REGULAR_EXPRESSION
                         "runtime/FloatEnvironment[.]hpp is read, and is not in isoline_identity's header set")
    set_tests_properties(identity-headers-std-only identity-headers-std-only.refusesTheEngine
                         identity-headers-std-only.refusesACHeader
                         identity-headers-std-only.refusesASourceReachingTheRuntime PROPERTIES LABELS lint)
    # The [memory] cases run under the build's memory cap. The heavy ones run an entry each: a row is the area,
    # the case's name past the area's dot and, for a case that splits its own work, how many parts it runs in (as
    # isolineTestAreaCases' rows). They are isoline_test_memory.<area>.<case>[.<part>]; isoline_test_memory runs
    # every other [memory] case, a new one included. Whole, the entry took 283-589 s on CI's macOS runners and then
    # ran past its 600 s, against 31 s for GCC's debug build. The likely cause, read from the sources and not measured
    # there: an unoptimized libc++ constructs a vector's bytes one call each, and Bulk.granulesMatchReference makes 72
    # vectors of 64 MiB per engine. The entries may run side by side: together they held 1.4 GB in an MSVC debug build.
    set(isolineMemoryTestCases
        "Bulk|granulesMatchReference|3"
        "Exceptions|collectionPollsLikeReference"
        "Exceptions|hostileShapesStayLinear")
    set(isolineMemoryApart "")
    foreach(row IN LISTS isolineMemoryTestCases)
        if(NOT row MATCHES "^(${isolineTestName})\\|(${isolineTestName})(\\|([1-9][0-9]*))?$")
            message(FATAL_ERROR "isolineMemoryTestCases: expected '<area>|<case>[|<parts>]', got '${row}'")
        endif()
        set(case "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}")
        set(parts "${CMAKE_MATCH_4}")
        string(APPEND isolineMemoryApart "~\"${case}\"")
        if(NOT parts)
            isoline_add_capped_test(NAME isoline_test_memory.${case} TARGET isoline_test LABELS unit
                                    ARGS "[memory] ${case}")
            continue()
        endif()
        math(EXPR lastPart "${parts} - 1")
        foreach(part RANGE ${lastPart})
            isoline_add_capped_test(NAME isoline_test_memory.${case}.${part} TARGET isoline_test LABELS unit
                                    ARGS "[memory] ${case}")
            # Beside the cap's own variable, which isoline_add_capped_test() may have set.
            set_property(TEST isoline_test_memory.${case}.${part} APPEND PROPERTY
                         ENVIRONMENT "ISOLINE_TEST_PART=${part}" "ISOLINE_TEST_PARTS=${parts}")
        endforeach()
    endforeach()
    isoline_add_capped_test(NAME isoline_test_memory TARGET isoline_test LABELS unit
                            ARGS "[memory]${isolineMemoryApart}")
    # The [guardpages] cases reserve guard-page memories (Wasmtime parity: 4 GiB + 32 MiB of address space
    # each) and run apart, under the same cap and with the guardpages label, which a ThreadSanitizer run
    # excludes (CMakePresets.json): sanitizer jobs do not run guard mode.
    isoline_add_capped_test(NAME isoline_test_guardpages TARGET isoline_test LABELS unit guardpages
                            ARGS "[guardpages]")
    # Where the host's backend withholds guard-page code, its cases skip with the reason
    # (execution/testing/RequireGuardPages.hpp): a run whose every case skipped exits 4, a visible skip.
    set_tests_properties(isoline_test_guardpages PROPERTIES SKIP_RETURN_CODE 4)
    # The [shadow-stack] cases run apart, with the shadow-stack label the clang-cet job selects. Each runs where
    # the process runs on a shadow stack, fails where the build asks for one and the runner could give it but
    # the process has none, and skips with its reason elsewhere (execution/testing/ShadowStacks.hpp): a run
    # whose every case skipped exits 4, a visible skip, as on every build without ISOLINE_SHADOW_STACK.
    add_test(NAME isoline_test_shadow_stack COMMAND isoline_test "[shadow-stack]")
    set_tests_properties(isoline_test_shadow_stack PROPERTIES LABELS "unit;shadow-stack" SKIP_RETURN_CODE 4
                                                              TIMEOUT ${isolineTestDefaultTimeout})
    # The cases tagged [threading] or [atomics], whatever their area, run again as a test of their own, labelled
    # threading, which the TSan gate selects (ctest -L threading). The area runs keep them: an area all of whose
    # cases are tagged would otherwise select none, which Catch2 fails. A case with an entry of its own labelled
    # threading (isolineTestAreaCases) runs there instead.
    # The _Interlocked cell (runtime/AtomicAccess.hpp's InterlockedAtomicCell) is the fallback of an MSVC front end
    # without std::atomic_ref, so no lane selects it: every MSVC and clang-cl has atomic_ref. Each MSVC-front-end
    # build therefore also compiles runtime/AtomicAccess_test.cpp against a runtime/AtomicSupport.hpp that forces the
    # cell, as a binary of its own. It links none of isoline_core, whose AtomicCell differs (one definition rule);
    # the primitives it tests are templates in headers.
    if(isolineHasInterlockedIntrinsics)
        set(isolineForcedAtomicInclude "${PROJECT_BINARY_DIR}/forced-interlocked/include")
        block(SCOPE_FOR VARIABLES)
            set(isolineHasStdAtomicRef 0)
            set(isolineHasGnuAtomicBuiltins 0)
            configure_file(runtime/AtomicSupport.hpp.in
                           "${isolineForcedAtomicInclude}/isoline/runtime/AtomicSupport.hpp" @ONLY)
        endblock()
        add_executable(isoline_interlocked_cell_test runtime/AtomicAccess_test.cpp)
        target_include_directories(isoline_interlocked_cell_test BEFORE PRIVATE "${isolineForcedAtomicInclude}")
        target_include_directories(isoline_interlocked_cell_test
            PRIVATE $<TARGET_PROPERTY:isoline_core,INTERFACE_INCLUDE_DIRECTORIES>)
        target_compile_definitions(isoline_interlocked_cell_test
            PRIVATE $<TARGET_PROPERTY:isoline_core,INTERFACE_COMPILE_DEFINITIONS>)
        target_link_libraries(isoline_interlocked_cell_test PRIVATE Catch2::Catch2WithMain)
        isoline_apply_target_policy(isoline_interlocked_cell_test TEST)
        add_test(NAME isoline_interlocked_cell_test COMMAND isoline_interlocked_cell_test "[atomics]")
        set_tests_properties(isoline_interlocked_cell_test PROPERTIES LABELS "unit;threading")
    endif()
    add_test(NAME isoline_test.threading
             COMMAND isoline_test
                     "~[.] ~[memory]${isolineThreadingApart} [threading],~[.] ~[memory]${isolineThreadingApart} [atomics]")
    math(EXPR isolineThreadingTestTimeout "${isolineTestDefaultTimeout} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    set_tests_properties(isoline_test.threading PROPERTIES LABELS "unit;threading"
                         TIMEOUT ${isolineThreadingTestTimeout})
    # The system virtual memory under an address-space limit (runtime/posix/
    # ReservedSharedMemoryAllocatorPosix_test.cpp), set by the native row of the memory cap (cmake/
    # IsolineCappedTest.cmake): only there, since a sanitizer reserves its shadow past any such limit and a
    # cross build's prlimit would cap the emulator.
    if(isolineMemoryCapKind STREQUAL "native")
        add_test(NAME isoline_test.address_space_limit
                 COMMAND "${ISOLINE_PRLIMIT}" ${isolineMemoryCapValue} -- $<TARGET_FILE:isoline_test>
                         "[address-space-limit]")
        set_tests_properties(isoline_test.address_space_limit PROPERTIES LABELS unit)
    endif()
    # The interrupt latency the specification publishes (p99 interrupt-to-return within 10 ms) is a
    # property of optimized code: measured in release builds only, by the hidden [perf] cases, which
    # the unit run above skips. It asserts wall-clock time, so every test preset but clang-release-perf
    # excludes the perf label (CMakePresets.json): a plain `ctest --preset` on a loaded box, or under an
    # emulator (wine, qemu), does not run it.
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_test(NAME isoline_interrupt_latency
                 COMMAND isoline_test
                         "[perf]~\"Hostile.compileTimeOf16MiBModule\"~\"Hostile.compileTimeOfSimdSmithModule\"")
        set_tests_properties(isoline_interrupt_latency PROPERTIES LABELS perf TIMEOUT 300)
        # Spec §10's compile time, on the pinned 16 MiB smith modules, the scalar one and the SIMD one (P5b Task
        # 27): each fixture makes its module (fetching the pinned wasm-tools), so the perf run measures it rather
        # than skipping it; a case fails when its module is missing. One row per module: the variant of
        # make-compile-time-module.py, the ctest name of its case, and the case.
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            set(isolineCompileTimeModules
                "scalar|isoline_compile_time|Hostile.compileTimeOf16MiBModule"
                "simd|isoline_compile_time_simd|Hostile.compileTimeOfSimdSmithModule")
            foreach(row IN LISTS isolineCompileTimeModules)
                string(REPLACE "|" ";" fields "${row}")
                list(GET fields 0 variant)
                list(GET fields 1 name)
                list(GET fields 2 case)
                add_test(NAME compile-time-module-${variant}
                         COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/make-compile-time-module.py"
                                 --variant ${variant})
                set_tests_properties(compile-time-module-${variant} PROPERTIES LABELS perf TIMEOUT 900
                                     FIXTURES_SETUP compileTimeModule_${variant})
                add_test(NAME ${name} COMMAND isoline_test "${case}")
                set_tests_properties(${name} PROPERTIES LABELS perf TIMEOUT 300
                                     FIXTURES_REQUIRED compileTimeModule_${variant})
            endforeach()
        endif()
    endif()

    # The reflection checks (docs/language-features.md), only where reflection is native: their test,
    # and the exhaustive check of meta/EnumTables.def over every header of the libraries, installed or
    # private, but the test helpers' and the checks' own.
    isoline_add_reflection_check(isoline_meta_reflection_test TEST LABELS unit
        SOURCES meta/reflection/EnumReflection_test.cpp meta/reflection/ModuleSurface_test.cpp
                meta/reflection/CApiReflection_test.cpp meta/reflection/RowReflection_test.cpp
                meta/reflection/BindingsReflection_test.cpp
        LINK_LIBRARIES isoline::core isoline::component)
    # The annotations rehearsal (P19 Task 7): rows derived from enumerator annotations, only where
    # annotations are native.
    isoline_add_reflection_check(isoline_meta_annotations_test TEST LABELS unit FEATURE annotations
        SOURCES meta/reflection/AnnotatedRows_test.cpp
        LINK_LIBRARIES isoline::core)
    # The reflected module surface (P19 Task 9): GCC's members_of over module isoline's public namespaces,
    # compared with the export lint's names by the test meta-module-surface.reflection.
    isoline_add_reflection_check(isoline_meta_surface_reflection PROGRAM
        SOURCES meta/reflection/ModuleSurface.cpp
        LINK_LIBRARIES isoline::core
        UMBRELLA isoline/meta/reflection/ModuleSurfaceUmbrella.hpp
        HEADER_TARGETS isoline_identity isoline_core
        HEADER_SETS_ONLY)
    isoline_add_module_surface_reflection(NAME meta-module-surface.reflection MODULE isoline
                                          PROGRAM isoline_meta_surface_reflection)
    # The C API's private headers include its C headers (wasm.h among them): reached through its static
    # library where the C API is built, and left out where it is not.
    set(isolineDeclarationContractsLinks isoline::cli isoline::cache isoline::dwarf isoline::json isoline::symbols isoline::dap)
    if(TARGET isoline::c_static)
        list(APPEND isolineDeclarationContractsLinks isoline::c_static)
    endif()
    # The C API's enum mirrors and struct members (P19 Task 13), where the C API is built: its C headers read as
    # C++ beside the tables of the C layer that convert them.
    if(TARGET isoline::c_static)
        isoline_add_reflection_check(isoline_c_api_check
            SOURCES meta/reflection/CApiCheck.cpp
            LINK_LIBRARIES isoline::c_static isoline::core)
        # Every C header the C API installs, wasm.h among them, from its header set: a header added there is
        # one whose enumerations the discovery of CApiCheck.cpp walks, without a row.
        if(TARGET isoline_c_api_check)
            _isoline_header_set_include_names(isoline_c_static isolineCApiHeaders "[.]h$")
            set(isolineCApiUmbrella "// Generated from isoline_c_static's header set (src/isoline/CMakeLists.txt).\n#pragma once\n")
            foreach(header IN LISTS isolineCApiHeaders)
                string(APPEND isolineCApiUmbrella "#include <${header}>\n")
            endforeach()
            file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/isoline_c_api_check.headers/isoline/meta/reflection/CApiHeaders.hpp"
                 CONTENT "${isolineCApiUmbrella}" @ONLY)
            target_include_directories(isoline_c_api_check PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/isoline_c_api_check.headers")
        endif()
    endif()
    # The noexcept rule of declaration contracts, only where contracts are native: every header of the
    # libraries, the test helpers' included (Catch2 for their StringMakers), read through the proving
    # expansion of <isoline/Contracts.hpp> (isoline_add_declaration_contracts_proof()).
    set(isolineDeclarationContractsExcludes "")
    if(NOT TARGET isoline::c_static)
        list(APPEND isolineDeclarationContractsExcludes "^isoline/c/")
    endif()
    isoline_add_declaration_contracts_proof(isoline_declaration_contracts_check
        SOURCES meta/reflection/DeclarationContractsCheck.cpp
        LINK_LIBRARIES ${isolineDeclarationContractsLinks} Catch2::Catch2
        HEADER_TARGETS isoline_core isoline_text isoline_cli isoline_cache isoline_dwarf isoline_json isoline_symbols isoline_dap
        EXCLUDE ${isolineDeclarationContractsExcludes})
    # The test helpers it reads include runtime/testing/SmallStackThread.hpp, whose stack size is the build's
    # host-stack row, api/testing/EngineRows.hpp, which reads whether the guard-page rows run, and
    # execution/testing/ShadowStacks.hpp, which reads whether the build asks for shadow stacks, as
    # isoline_test's do; and wasi/http/testing/ServiceWorld.hpp, which names where wasi-testsuite-fetch puts
    # the pinned suite, as isoline_wasi_http_test's does (tests/wasi/ declares that cache entry later).
    if(TARGET isoline_declaration_contracts_check)
        set(isolineContractsWasiTestsuiteDir "${ISOLINE_WASI_TESTSUITE_DIR}")
        if(NOT isolineContractsWasiTestsuiteDir)
            set(isolineContractsWasiTestsuiteDir "${CMAKE_BINARY_DIR}/wasi-testsuite")
        endif()
        target_compile_definitions(isoline_declaration_contracts_check
                                   PRIVATE ISOLINE_WASI_TESTSUITE_DIR="${isolineContractsWasiTestsuiteDir}"
                                           ISOLINE_SMALL_STACK_BYTES=${isolineSmallStackBytes}
                                           ISOLINE_TEST_RUNS_GUARD_PAGES=${ISOLINE_TEST_RUNS_GUARD_PAGES}
                                           ISOLINE_TEST_REQUESTS_SHADOW_STACKS=${isolineTestRequestsShadowStacks})
    endif()
endif()

# The component model, on isoline_core.
add_subdirectory(component)
# The WASI 0.3 host (isoline::wasi, P14a), on the component model.
add_subdirectory(wasi)
# The C API, a library of its own over isoline_core and the component model, with its own C++ tests
# (src/isoline/c/): after them, since it links them.
if(ISOLINE_C_API)
    add_subdirectory(c)
endif()

# The exhaustive enum-table checks, only where reflection is native: one translation unit per scope, each
# over its libraries' headers, installed or private, but the test helpers' and the checks' own, against
# that scope's registry (meta/reflection/EnumTablesCheck.cpp). One unit reflecting over every layer at once
# passes a CI runner's memory, so a layer is a row here. Each row: target|scope header|header targets|links|
# excludes, the lists ;-separated within a column.
if(ISOLINE_TESTING)
    set(isolineEnumTablesChecks
        "isoline_enum_tables_check|isoline/meta/reflection/CoreEnumTablesScope.hpp|isoline_core,isoline_text,isoline_cli,isoline_cache,isoline_dwarf,isoline_json,isoline_symbols,isoline_dap|isoline::cli,isoline::cache,isoline::dwarf,isoline::json,isoline::symbols,isoline::dap|/testing/,^isoline/meta/reflection/,^isoline/meta/(fallback/)?contracts/,^isoline/c/,^isoline/component/,^isoline/wasi/,^isoline/wit/"
        "isoline_component_enum_tables_check|isoline/meta/reflection/ComponentEnumTablesScope.hpp|isoline_component,isoline_component_text|isoline::component,isoline::component_text,isoline::component_async_task|/testing/"
        "isoline_wasi_enum_tables_check|isoline/meta/reflection/WasiEnumTablesScope.hpp|isoline_wasi,isoline_wasi_http|isoline::wasi,isoline::wasi_http|/testing/,/HttpTestRig[.]hpp$"
        "isoline_wit_enum_tables_check|isoline/meta/reflection/WitEnumTablesScope.hpp|isoline_wit,isoline_wit_component,isoline_wit_generator,isoline_wit_loader|isoline::wit,isoline::wit_component,isoline::wit_generator,isoline::wit_loader|/testing/")
    # The C API's scope, where it is built (its directory precedes this block): its private C++ headers include
    # its C headers, wasm.h among them, which its static library's include path reaches.
    if(TARGET isoline::c_static)
        list(APPEND isolineEnumTablesChecks
             "isoline_c_enum_tables_check|isoline/meta/reflection/CEnumTablesScope.hpp|isoline_c_static|isoline::c_static,isoline::core,isoline::wit_component,isoline::wasi_http|/testing/")
    endif()
    foreach(row IN LISTS isolineEnumTablesChecks)
        string(REPLACE "|" ";" columns "${row}")
        list(GET columns 0 checkTarget)
        list(GET columns 1 checkScope)
        list(GET columns 2 checkHeaders)
        list(GET columns 3 checkLinks)
        list(GET columns 4 checkExcludes)
        string(REPLACE "," ";" checkHeaders "${checkHeaders}")
        string(REPLACE "," ";" checkLinks "${checkLinks}")
        string(REPLACE "," ";" checkExcludes "${checkExcludes}")
        isoline_add_reflection_check(${checkTarget}
            SOURCES meta/reflection/EnumTablesCheck.cpp
            LINK_LIBRARIES ${checkLinks}
            UMBRELLA isoline/meta/reflection/EnumTablesUmbrella.hpp
            HEADER_TARGETS ${checkHeaders}
            EXCLUDE ${checkExcludes})
        # Made only where reflection is native.
        if(TARGET ${checkTarget})
            target_compile_definitions(${checkTarget} PRIVATE "ISOLINE_ENUM_TABLES_SCOPE=<${checkScope}>")
        endif()
    endforeach()
endif()

# The build identity of the engine, in the cache library: last, once every directory beneath this one has
# defined its targets and their link libraries, since the identity covers every isoline_* target linked
# into isoline_core (D3 of the AOT cache plan), and core-cpp through its MANIFEST and generated core/Config.hpp (spec §14 rule 4).
isoline_build_identity(TARGET isoline_cache ROOT isoline_core INPUTS ${ISOLINE_CORE_CPP_IDENTITY_INPUTS})
if(TARGET isoline_core_cpp_manifest)
    # A core-cpp somebody works in (ISOLINE_CORE_CPP_SOURCE_DIR): each build takes its digests first.
    add_dependencies(isoline_cache isoline_core_cpp_manifest)
endif()

# Engine-free (P8 rule 0): checked last, so that a link edge any directory adds to isoline_cache is seen.
isoline_check_engine_free_closure(isoline_cache)
if(ISOLINE_TESTING)
    isoline_check_engine_free_closure(isoline_cache_link_probe)
endif()
