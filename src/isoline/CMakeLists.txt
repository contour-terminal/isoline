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

add_library(isoline_core STATIC)

# The target this build's code runs on, chosen here from the compiler's target architecture (its
# predefined macros, so cross and Visual Studio -A builds choose right), so that no source selects
# with #ifdef: the floating-point control register's row (runtime/FloatEnvironment.hpp), exactly one
# per build, and the generated isoline/HostTarget.hpp, which names the architecture and the operating
# system ABI as the compiler describes them (compiler/machine/TargetDescription.hpp). MSVC has no
# inline assembly for arm64's FPCR and defines no __aarch64__, so it takes the portable float row
# there; so does a build for several architectures at once, where one object serves them all and no
# one architecture is the host's. ARM64EC runs x86-64 code under an arm64 ABI no row describes.
include(CheckCXXSymbolExists)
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
check_cxx_symbol_exists(_WIN32 "" ISOLINE_TARGET_WINDOWS)
check_cxx_symbol_exists(__APPLE__ "" ISOLINE_TARGET_APPLE)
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
configure_file(HostTarget.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/HostTarget.hpp" @ONLY)
# The architectures a compiled backend generates code for: compiler/machine/TargetTable.cpp's rows, which
# TargetTable.rowsAreTheBuildsBackends checks this list against (P6 appends Arm64). The other directories
# register the compiled engine's tests (tests/spec's spec.compiled.*) only where the host is among them.
set(isolineCompiledArchitectures X64)
set_property(GLOBAL PROPERTY ISOLINE_COMPILED_ARCHITECTURES ${isolineCompiledArchitectures})
if(isolineHostArchitecture IN_LIST isolineCompiledArchitectures)
    set_property(GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE ON)
else()
    set_property(GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE OFF)
endif()
message(STATUS "[isoline] float control row: ${isolineFloatControl}")
message(STATUS "[isoline] host target: ${ISOLINE_HOST_ARCHITECTURE}, ${ISOLINE_HOST_OPERATING_SYSTEM_ABI}")
# The default shared memory allocator's reservation (runtime/LinearMemory.hpp's ReservedSharedMemoryAllocator):
# VirtualAlloc on Windows, mmap everywhere else. Replaced by P7's IVirtualMemory rows once they land.
if(WIN32)
    set(isolineSharedMemoryReservation runtime/SharedMemoryReservationWindows.cpp)
else()
    set(isolineSharedMemoryReservation runtime/SharedMemoryReservationPosix.cpp)
endif()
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
        enable_language(ASM)
        target_sources(isoline_core PRIVATE ${isolineSharedCopyKernel})
    endif()
    set(isolineHasSharedCopyKernelValue true)
    message(STATUS "[isoline] shared copy kernel: ${isolineSharedCopyKernel} (${isolineSharedCopyKernelAbi})")
    # Only the source that calls the kernel declares it; no header carries the macro.
    set_property(SOURCE runtime/SharedBulk.cpp APPEND PROPERTY COMPILE_DEFINITIONS ISOLINE_HAS_SHARED_COPY_KERNEL=1)
else()
    set(isolineHasSharedCopyKernelValue false)
    set(isolineSharedCopyKernel "none, relaxed C++ steps")
    message(STATUS "[isoline] shared copy kernel: none (relaxed C++ steps)")
endif()
configure_file(runtime/AtomicSupport.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/runtime/AtomicSupport.hpp" @ONLY)
target_sources(isoline_core
    PRIVATE
        Contracts.cpp
        Version.cpp
        api/Engine.cpp
        api/ExecutionEngines.cpp
        api/Extern.cpp
        api/Imports.cpp
        api/Module.cpp
        api/SharedMemory.cpp
        api/Store.cpp
        binary/BranchHints.cpp
        binary/ByteReader.cpp
        binary/Decoder.cpp
        binary/Encoder.cpp
        binary/NameSection.cpp
        binary/Opcode.cpp
        binary/TypeCanon.cpp
        reference/Numerics.cpp
        reference/ReferenceInterpreter.cpp
        reference/Simd.cpp
        ${isolineFloatControl}
        ${isolineSharedMemoryReservation}
        ${isolineParkWakeRows}
        runtime/AtomicAccess.cpp
        runtime/AtomicExecution.cpp
        runtime/ConstantExpression.cpp
        runtime/CountingArena.cpp
        runtime/FloatEnvironment.cpp
        runtime/Forwarders.cpp
        runtime/HostCall.cpp
        runtime/HostFunction.cpp
        runtime/Instantiate.cpp
        runtime/LinearMemory.cpp
        runtime/PollGate.cpp
        runtime/SharedBulk.cpp
        runtime/SharedLinearMemory.cpp
        runtime/Store.cpp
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
            Features.hpp
            api/CallError.hpp
            api/Engine.hpp
            api/EngineIdentity.hpp
            api/ExecutionEngines.hpp
            api/Extern.hpp
            api/Imports.hpp
            api/InterruptWake.hpp
            api/Module.hpp
            api/SharedMemory.hpp
            api/Store.hpp
            api/Types.hpp
            binary/BodyUnits.hpp
            binary/BranchHints.hpp
            binary/ByteReader.hpp
            binary/ByteWriter.hpp
            binary/DecodeError.hpp
            binary/DecodeLimits.hpp
            binary/AtomicAccess.hpp
            binary/MemoryAccess.hpp
            binary/Decoder.hpp
            binary/Encoder.hpp
            binary/Encodings.hpp
            binary/Module.hpp
            binary/NameSection.hpp
            binary/Opcode.hpp
            binary/OpcodeNames.hpp
            binary/Opcodes.def
            binary/TypeCanon.hpp
            binary/Types.hpp
            meta/EnumRows.hpp
            meta/FixedText.hpp
            reference/Numerics.hpp
            reference/ReferenceInterpreter.hpp
            reference/Simd.hpp
            runtime/Abrupt.hpp
            runtime/AtomicAccess.hpp
            runtime/AtomicExecution.hpp
            runtime/AtomicTrapOrder.hpp
            runtime/ConstantExpression.hpp
            runtime/CountingArena.hpp
            runtime/ExecutionMode.hpp
            runtime/FloatEnvironment.hpp
            runtime/Forwarders.hpp
            runtime/HostCall.hpp
            runtime/HostFunction.hpp
            runtime/Instantiate.hpp
            runtime/Interrupt.hpp
            runtime/Limits.hpp
            runtime/LinearMemory.hpp
            runtime/ModuleCode.hpp
            runtime/PollGate.hpp
            runtime/RawValue.hpp
            runtime/Segment.hpp
            runtime/SharedBulk.hpp
            runtime/SharedLinearMemory.hpp
            runtime/SharedMemoryReservation.hpp
            runtime/StableVector.hpp
            runtime/Store.hpp
            runtime/Trap.hpp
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
target_compile_features(isoline_core PUBLIC cxx_std_23)
# Header-based like every target but the module consumers: never scanned for module dependencies, whatever
# CMP0155 says (module isoline is a target of its own, isoline_core_module).
set_target_properties(isoline_core PROPERTIES CXX_SCAN_FOR_MODULES OFF)
target_link_libraries(isoline_core PUBLIC core::base)
isoline_apply_target_policy(isoline_core)
# After the policy: the native features' flags follow the warning set (cmake/IsolineLanguageFeatures.cmake).
isoline_apply_language_features(isoline_core)

add_subdirectory(numerics)
add_subdirectory(compiler)
add_subdirectory(execution)
add_subdirectory(interpreter)
add_subdirectory(text)
add_subdirectory(cli)

# Module isoline: the public names of isoline_core's header set, re-exported by the generated isoline.cppm.
# binary, runtime, validate, interpreter, reference, compiler, execution, numerics and meta are internal:
# isoline::api re-exports what of them is public. isoline::api::engines, the engine rows, is public.
isoline_add_module(
    NAME isoline
    LIBRARY isoline_core
    SOURCE isoline.cppm
    NAMESPACES isoline isoline::api isoline::api::engines isoline::config
    INTERNAL_NAMESPACES isoline::binary isoline::runtime isoline::validate isoline::interpreter isoline::reference
                        isoline::compiler isoline::execution isoline::numerics isoline::meta
    # isoline/Contracts.hpp's: the declarations of the set spell their contracts through them. And
    # isoline/interpreter/DispatchAvailability.hpp's: the spelling of the tail calls the probe row passed with,
    # of the operation bodies' forced inlining where the front end has it, and of the threaded dispatch's
    # function, of the indeterminate invocation, and of the call path's steps kept out of line. And
    # isoline/interpreter/Threaded.hpp's: the threaded dispatch's jump, pc pin and label mark. And
    # isoline/runtime/Segment.hpp's: the forced inlining of the bulk helpers where the attribute exists, and
    # beside it in isoline/runtime/OptimizationBarrier.hpp a stub's settled path kept out of line. And
    # isoline/Inline.hpp's: the forced inlining, cold and hot paths of the component call route.
    DEFINED_MACROS ISOLINE_ALWAYS_INLINE ISOLINE_COLD ISOLINE_HOT ISOLINE_DECLARATION_CONTRACTS ISOLINE_PRE ISOLINE_POST ISOLINE_INTERPRETER_MUSTTAIL
                   ISOLINE_HAS_STD_ATOMIC_REF ISOLINE_HAS_GNU_ATOMIC_BUILTINS ISOLINE_HAS_INTERLOCKED_INTRINSICS
                   ISOLINE_INTERPRETER_BODY ISOLINE_INTERPRETER_THREADED_FUNCTION
                   ISOLINE_INTERPRETER_THREADED_JUMP ISOLINE_INTERPRETER_THREADED_PIN
                   ISOLINE_INTERPRETER_THREADED_MARK ISOLINE_RUNTIME_BULK
                   ISOLINE_INTERPRETER_INDETERMINATE ISOLINE_INTERPRETER_APART ISOLINE_INTERPRETER_COLD
                   ISOLINE_RUNTIME_COLD)

# The C API, a library of its own over isoline_core, with its own C++ tests (src/isoline/c/).
if(ISOLINE_C_API)
    add_subdirectory(c)
endif()

if(ISOLINE_TESTING)
    # Every *_test.cpp under src/isoline/ is one translation unit of the single unit-test binary,
    # except in the directories whose tests link a target of their own and build their own binary
    # (meta/reflection's only where reflection is native, below).
    # Those under a posix/ directory test what only POSIX systems have (signal dispositions), and those under a
    # linux/ directory what only Linux has (glibc's stack query), each added on those alone, so that no test
    # source checks for the platform.
    set(isolineSeparateTestDirectories text cli meta/reflection)
    file(GLOB_RECURSE isolineTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    foreach(directory IN LISTS isolineSeparateTestDirectories)
        list(FILTER isolineTestSources EXCLUDE REGEX "/${directory}/[^/]*_test\\.cpp$")
    endforeach()
    list(FILTER isolineTestSources EXCLUDE REGEX "/(posix|linux)/[^/]*_test\\.cpp$")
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
    # A separate directory's posix/ tests are its own binary's too.
    foreach(directory IN LISTS isolineSeparateTestDirectories)
        list(FILTER isolineTestSources EXCLUDE REGEX "/${directory}/(posix|linux)/[^/]*_test\\.cpp$")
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
    # The compiled-code harness (execution/testing/CompileOne.hpp) and the platform's half of the page
    # protection the code memory tests read (execution/testing/PageProtection.hpp), one row per platform.
    list(APPEND isolineTestSources execution/testing/CompileOne.cpp)
    if(ISOLINE_TARGET_WINDOWS)
        list(APPEND isolineTestSources execution/testing/PageProtectionWindows.cpp)
        set_source_files_properties(execution/testing/PageProtectionWindows.cpp
            PROPERTIES COMPILE_DEFINITIONS "NOMINMAX;WIN32_LEAN_AND_MEAN")
    elseif(ISOLINE_TARGET_APPLE)
        list(APPEND isolineTestSources execution/testing/PageProtectionMacOS.cpp)
    else()
        list(APPEND isolineTestSources execution/testing/PageProtectionLinux.cpp)
    endif()
    # The encoding oracle's samples (compiler/x86_64/EncodingSamples.hpp): test support, built into the unit
    # tests and tests/encoding's isoline_encoding_samples, never into the library.
    list(APPEND isolineTestSources compiler/x86_64/EncodingSamples.cpp)
    add_executable(isoline_test ${isolineTestSources})
    # The text format, which the compiled-code suites build their modules from (execution/testing/CompileOne.hpp).
    target_link_libraries(isoline_test PRIVATE isoline::core isoline::text isoline_small_stack_thread
                                               Catch2::Catch2WithMain)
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
    # (qemu-user, wine), whose guest stack no RLIMIT_STACK sizes.
    if(CMAKE_CROSSCOMPILING_EMULATOR)
        set(isolineTestEmulated 1)
    else()
        set(isolineTestEmulated 0)
    endif()
    target_compile_definitions(isoline_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                                                   ISOLINE_TEST_SYSTEM_NAME="${CMAKE_SYSTEM_NAME}"
                                                   ISOLINE_TEST_HOST_ARCHITECTURE="${isolineHostArchitecture}"
                                                   ISOLINE_TEST_EMULATED=${isolineTestEmulated}
                                                   ISOLINE_CANCELLATION_SWEEP_STRIDE=${isolineSweepStride})
    # The architectures CMake registers the compiled engine's tests for, which TargetTable_test checks against
    # the target table.
    list(JOIN isolineCompiledArchitectures "," isolineCompiledArchitectureList)
    target_compile_definitions(isoline_test
                               PRIVATE ISOLINE_TEST_COMPILED_ARCHITECTURES="${isolineCompiledArchitectureList}")
    isoline_apply_target_policy(isoline_test TEST)
    # The unit run, one test per area: an area is the part of a case's name before its first dot, and
    # isoline_test.<area> runs every case of it ("<area>.*"), so that the areas run in parallel and each has a
    # bound of its own. A row is the area, then its TIMEOUT in seconds when it is not the default, a bound
    # that turns a hang (an interrupt test whose poll went missing) into a failure; ISOLINE_TEST_TIMEOUT_FACTOR
    # multiplies each under an emulator. Then a label besides unit, when it has one: interpreter for the
    # interpreter's own areas (src/isoline/interpreter), which `ctest -L interpreter` selects with the spec
    # suite on that engine. isoline_test.areas checks that every case belongs to a row's area.
    # The hidden cases run apart: the [.contract] ones in tests/CMakeLists.txt, the [perf] ones below. So do
    # the [memory] cases (growth past a store's budgets, hostile deltas), under a hard memory cap, so that a
    # broken bound fails small instead of starving a shared machine.
    set(isolineTestDefaultTimeout 120)
    set(isolineTestAreas
        "AtomicAccess"
        "AtomicTrapOrder"
        "BodyUnits"
        "BoundsChecks|300"
        "BranchHints"
        "Bulk|interpreter"
        "ByteReader"
        "CallingConvention"
        "Calls|300|interpreter"
        "Code|interpreter"
        "CodeBuffer"
        "CodeDump"
        "CodeMap"
        "CodeMemory"
        "CompileCancellation"
        "CompileConfig"
        "CompileError"
        "Compiler|300"
        "ConstantDivision"
        "ConstantExpression"
        "ContextLayout"
        "Contract|300"
        "Contracts"
        "CountingArena"
        "CountingSort"
        "CpuFeatureProbe"
        "CpuFeatures"
        "DecodeError"
        "Decoder"
        "Disassembler"
        "Dispatch|interpreter"
        "Dominators|300"
        "Encoder|300"
        "EncodingSamples"
        "Engine"
        "EnumRows"
        "Exceptions|interpreter"
        "Externs"
        "FeatureSupport"
        "Features"
        "FixedText"
        "FloatEnvironment"
        "Function"
        "FunctionArena"
        "Guards"
        "HeapMemoryAllocator"
        "HostBoundary|interpreter"
        "HostCall"
        "HostContext"
        "HostFunction"
        "HostTarget"
        "Hostile|600"
        "Imports"
        "Instantiate"
        "Interpreter|interpreter"
        "InterpreterThreads|interpreter"
        "Interrupt"
        "Interrupter"
        "KnownStackBounds"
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
        "Memory|interpreter"
        "MemoryAccess"
        "MemoryTranslation|300"
        "Module"
        "ModuleEquality"
        "NameSection"
        "NullNormalization|interpreter"
        "NumericEdges|600"
        "Numerics"
        "Observer"
        "Opcode"
        "OpcodeNames"
        "OperationTable|interpreter"
        "Optimization|300"
        "ParallelMoves"
        "PollGate"
        "PollSiteTable"
        "PolledGrowth"
        "Profiler"
        "ProvidedMemoryAllocator"
        "PublishedLimits"
        "RawValue"
        "Readme"
        "ReallocatingMemoryAllocator"
        "ReferenceAtomics"
        "ReferenceInterpreter|300"
        "Registers"
        "Relaxed"
        "Rewrite"
        "RuntimeStubs"
        "Segment"
        "Selector|600"
        "SharedBulk"
        "SharedLinearMemory"
        "SharedMemory"
        "SharedMemoryLimitTable"
        "Simd|300|interpreter"
        "SimdKernels"
        "SlotCodec|interpreter"
        "SlotCopies"
        "SmallStackThread"
        "SpillSlots"
        "StableVector"
        "StackBounds"
        "Store"
        "StoreForwarding"
        "Subtyping"
        "Tables|interpreter"
        "Target|1200"
        "TargetDescription"
        "TargetTable"
        "ThreadCpuTime"
        "Threads"
        "ThreadsTsan"
        "Trampoline"
        "Translator|300"
        "Trap"
        "TypeCanon"
        "TypeMatching"
        "Types"
        "ValidatedModule"
        "Validator"
        "Value"
        "ValueCheck"
        "ValueWords"
        "Verifier|300"
        "Version"
        "Views"
        "Wait"
        "WaiterTable")
    # The cases of an area that run an entry each, side by side, as the compiler's hostile cases do: a row is
    # the area, the case's name past the area's dot, and the entry's TIMEOUT in seconds. Each runs as
    # isoline_test.<area>.<case>; the area's own entry runs its other cases. The cancellation sweeps, one per
    # phase, the passes' included, each compile a shape again for every question it stops at: under ASan on a
    # loaded 32-core host the verifier's took 30 s, selection's 15 s, encoding's 200 s and allocation's 696 s,
    # whose bound alone stays above the usual 600.
    set(isolineTestAreaCases
        "CompileCancellation|stopsThePassesAtEveryQuestion|600"
        "CompileCancellation|stopsTheVerifierAtEveryQuestion|300"
        "CompileCancellation|stopsSelectionAtEveryQuestion|300"
        "CompileCancellation|stopsAllocationAtEveryQuestion|1200"
        "CompileCancellation|stopsEncodingAtEveryQuestion|600")
    foreach(row IN LISTS isolineTestAreaCases)
        if(row MATCHES "^([A-Za-z]+)\\|([A-Za-z]+)\\|([0-9]+)$")
            set(area "${CMAKE_MATCH_1}")
            set(case "${CMAKE_MATCH_2}")
            math(EXPR timeout "${CMAKE_MATCH_3} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
        else()
            message(FATAL_ERROR "isolineTestAreaCases: expected '<area>|<case>|<seconds>', got '${row}'")
        endif()
        string(APPEND isolineTestAreaApart_${area} " ~\"${area}.${case}\"")
        add_test(NAME isoline_test.${area}.${case} COMMAND isoline_test "~[.] ~[memory] ${area}.${case}")
        set_tests_properties(isoline_test.${area}.${case} PROPERTIES LABELS unit TIMEOUT ${timeout})
    endforeach()
    set(isolineTestAreaNames)
    foreach(row IN LISTS isolineTestAreas)
        if(row MATCHES "^([A-Za-z]+)(\\|([0-9]+))?(\\|(interpreter))?$")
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
        add_test(NAME isoline_test.${area} COMMAND isoline_test "~[.] ~[memory]${isolineTestAreaApart_${area}} ${area}.*")
        set_tests_properties(isoline_test.${area} PROPERTIES LABELS "${labels}" TIMEOUT ${timeout})
    endforeach()
    # A cross build's emulator runs the binary there too; a list, passed with | between its items.
    string(REPLACE ";" "|" isolineAreaEmulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
    string(REPLACE ";" "," isolineTestAreaList "${isolineTestAreaNames}")
    add_test(NAME isoline_test.areas
             COMMAND ${CMAKE_COMMAND} -DTEST_BINARY=$<TARGET_FILE:isoline_test>
                     "-DTEST_EMULATOR=${isolineAreaEmulator}" "-DSELECTION=~[memory]"
                     "-DAREAS=${isolineTestAreaList}" -P "${PROJECT_SOURCE_DIR}/tests/CheckTestAreas.cmake")
    set_tests_properties(isoline_test.areas PROPERTIES LABELS unit)
    isoline_add_capped_test(NAME isoline_test_memory TARGET isoline_test LABELS unit ARGS "[memory]")
    # The cases tagged [threading] or [atomics], whatever their area, run again as a test of their own, labelled
    # threading, which the TSan gate selects (ctest -L threading). The area runs keep them: an area all of whose
    # cases are tagged would otherwise select none, which Catch2 fails.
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
             COMMAND isoline_test "~[.] ~[memory] [threading],~[.] ~[memory] [atomics]")
    math(EXPR isolineThreadingTestTimeout "${isolineTestDefaultTimeout} * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    set_tests_properties(isoline_test.threading PROPERTIES LABELS "unit;threading"
                         TIMEOUT ${isolineThreadingTestTimeout})
    # The system shared memory allocator under an address-space limit (runtime/posix/
    # SharedMemoryReservationPosix_test.cpp), set by the native row of the memory cap (cmake/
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
        add_test(NAME isoline_interrupt_latency COMMAND isoline_test "[perf]~\"Hostile.compileTimeOf16MiBModule\"")
        set_tests_properties(isoline_interrupt_latency PROPERTIES LABELS perf TIMEOUT 300)
        # Spec §10's compile time, on the pinned 16 MiB smith module: the fixture makes it (fetching the pinned
        # wasm-tools), so the perf run measures it rather than skipping it; the case fails when it is missing.
        find_package(Python3 COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME compile-time-module
                     COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/make-compile-time-module.py")
            set_tests_properties(compile-time-module PROPERTIES LABELS perf TIMEOUT 900
                                 FIXTURES_SETUP compileTimeModule)
            add_test(NAME isoline_compile_time COMMAND isoline_test "Hostile.compileTimeOf16MiBModule")
            set_tests_properties(isoline_compile_time PROPERTIES LABELS perf TIMEOUT 300
                                 FIXTURES_REQUIRED compileTimeModule)
        endif()
    endif()

    # The reflection checks (docs/language-features.md), only where reflection is native: their test,
    # and the exhaustive check of meta/EnumTables.def over every header of the libraries, installed or
    # private, but the test helpers' and the checks' own.
    isoline_add_reflection_check(isoline_meta_reflection_test TEST LABELS unit
        SOURCES meta/reflection/EnumReflection_test.cpp meta/reflection/ModuleSurface_test.cpp
                meta/reflection/CApiReflection_test.cpp
        LINK_LIBRARIES isoline::core)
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
        HEADER_TARGETS isoline_core
        HEADER_SETS_ONLY)
    isoline_add_module_surface_reflection(NAME meta-module-surface.reflection MODULE isoline
                                          PROGRAM isoline_meta_surface_reflection)
    # The C API's private headers include its C headers (wasm.h among them): reached through its static
    # library where the C API is built, and left out where it is not.
    set(isolineEnumTablesLinks isoline::cli)
    set(isolineEnumTablesExcludes "/testing/" "^isoline/meta/reflection/" "^isoline/meta/(fallback/)?contracts/")
    if(TARGET isoline::c_static)
        list(APPEND isolineEnumTablesLinks isoline::c_static)
    else()
        list(APPEND isolineEnumTablesExcludes "^isoline/c/")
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
        LINK_LIBRARIES ${isolineEnumTablesLinks} Catch2::Catch2
        HEADER_TARGETS isoline_core isoline_text isoline_cli
        EXCLUDE ${isolineDeclarationContractsExcludes})
    # The test helpers it reads include runtime/testing/SmallStackThread.hpp, whose stack size is the build's
    # host-stack row, as isoline_test's is.
    if(TARGET isoline_declaration_contracts_check)
        target_compile_definitions(isoline_declaration_contracts_check
                                   PRIVATE ISOLINE_SMALL_STACK_BYTES=${isolineSmallStackBytes})
    endif()
endif()

# The component model, on isoline_core.
add_subdirectory(component)

# The exhaustive enum-table checks, only where reflection is native: one translation unit per scope, each
# over its libraries' headers, installed or private, but the test helpers' and the checks' own, against
# that scope's registry (meta/reflection/EnumTablesCheck.cpp). One unit reflecting over every layer at once
# passes a CI runner's memory, so a layer is a row here. Each row: target|scope header|header targets|links|
# excludes, the lists ;-separated within a column.
if(ISOLINE_TESTING)
    list(JOIN isolineEnumTablesLinks "," isolineCoreEnumTablesLinks)
    list(JOIN isolineEnumTablesExcludes "," isolineCoreEnumTablesExcludes)
    set(isolineEnumTablesChecks
        "isoline_enum_tables_check|isoline/meta/reflection/CoreEnumTablesScope.hpp|isoline_core,isoline_text,isoline_cli|${isolineCoreEnumTablesLinks}|${isolineCoreEnumTablesExcludes},^isoline/component/"
        "isoline_component_enum_tables_check|isoline/meta/reflection/ComponentEnumTablesScope.hpp|isoline_component,isoline_component_text|isoline::component,isoline::component_text|/testing/")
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
