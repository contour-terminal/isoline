# SPDX-License-Identifier: Apache-2.0
#
# Every switch the build reads, in one place. The defaults describe a consumer build (Isoline added
# by a parent project): no tests, no install rules, no -Werror, no clang-tidy. The presets in
# CMakePresets.json turn the developer settings on.

include_guard(GLOBAL)

include("${CMAKE_CURRENT_LIST_DIR}/IsolineOptionNames.cmake")

isoline_option(ISOLINE_TESTING "Build Isoline's tests and register them with CTest" ${PROJECT_IS_TOP_LEVEL})
# The tests' cap on the CPU features the engine selects (issue #178, src/isoline/execution/CpuFeatureCap.hpp):
# the environment variable ISOLINE_CPU_FEATURE_CAP read by HostCpuFeatureProbe. On only where the tests are, and
# refused without them; a tree that builds the tests and installs the library it ships may turn it off.
isoline_option(ISOLINE_TEST_CPU_FEATURE_CAP
               "Let ISOLINE_CPU_FEATURE_CAP cap the CPU features the engine selects (tests only)" ${ISOLINE_TESTING})
if(ISOLINE_TEST_CPU_FEATURE_CAP AND NOT ISOLINE_TESTING)
    message(FATAL_ERROR "ISOLINE_TEST_CPU_FEATURE_CAP needs ISOLINE_TESTING: the CPU feature cap is the tests' "
                        "alone, and a build without them must not read ISOLINE_CPU_FEATURE_CAP.")
endif()
isoline_option(ISOLINE_BINARY_ONLY
               "Build only the module model with its decoder and encoder (isoline::binary), without engines; for platforms \
these do not support, such as Emscripten"
               OFF)
isoline_option(ISOLINE_WERROR "Treat compiler warnings in Isoline's own targets as errors" OFF)
isoline_option(ISOLINE_CLANG_TIDY "Run clang-tidy on Isoline's own targets as part of the build" OFF)
isoline_option(ISOLINE_COVERAGE "Instrument Isoline's own targets for source-based coverage (Clang)" OFF)
isoline_option(ISOLINE_INSTALL
               "Install Isoline's libraries and headers as the CMake package isoline (cmake/IsolineInstall.cmake)"
               ${PROJECT_IS_TOP_LEVEL})
isoline_option(ISOLINE_MODULES
               "Build the C++ module isoline too; the configure fails on a toolchain that cannot (IsolineModules.cmake)"
               OFF)
isoline_option(ISOLINE_EXPECT_IMPORT_STD
               "Fail, rather than skip, the install test of import std; where the toolchain provides no std module"
               OFF)
isoline_option(ISOLINE_EXPECT_MODULE_SURFACE
               "Fail the configure, rather than leave it out, where the reflected module surface's test cannot run \
(cmake/IsolineModuleSurface.cmake); the native CI rows set it"
               OFF)
isoline_option(ISOLINE_FETCH_DEPS
               "Fetch a dependency (Catch2) with CPM when neither the parent project nor find_package() provides it"
               OFF)

# Where core-cpp comes from when the parent project brings none (cmake/IsolineCoreCpp.cmake).
set_property(GLOBAL APPEND PROPERTY ISOLINE_OPTION_NAMES ISOLINE_CORE_CPP)
set(ISOLINE_CORE_CPP "auto" CACHE STRING
    "Which core-cpp to use: auto (an installed one if suitable, else the pinned release), system (an installed one, or an error) or fetch (the pinned release)")
set_property(CACHE ISOLINE_CORE_CPP PROPERTY STRINGS auto system fetch)
set(ISOLINE_CORE_CPP_SOURCE_DIR "" CACHE PATH
    "A core-cpp source tree to build instead, for work on both projects at once; overrides ISOLINE_CORE_CPP")

isoline_option(ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP
               "Leave core-cpp out of the build identity (cmake/IsolineBuildIdentity.cmake): only for a parent project \
whose core-cpp has no MANIFEST and no core/Config.hpp, whose objects then survive a change of core-cpp (spec §14 rule 4)"
               OFF)

isoline_option(ISOLINE_C_API "Build the C API (wasm.h + isoline.h): the isoline_c shared and static libraries"
               ${PROJECT_IS_TOP_LEVEL})

# TLS for wasi:http's `https` (P14b D8): core-cpp's core::net_tls over the system's OpenSSL, the trust from each OS's
# store. Off by default, as core-cpp's; on in every preset that runs the WASI suite and in release packages. Without
# it an `https` request is `configuration-error`.
isoline_option(ISOLINE_WITH_TLS "Build wasi:http's https client over core-cpp's core::net_tls (system OpenSSL)" OFF)

isoline_option(ISOLINE_BUILD_EXAMPLES "Build the embedding examples of examples/ and register their runs with CTest"
               ${PROJECT_IS_TOP_LEVEL})

set_property(GLOBAL APPEND PROPERTY ISOLINE_OPTION_NAMES ISOLINE_EXPECT_LANGUAGE_FEATURES ISOLINE_SANITIZE)
set(ISOLINE_EXPECT_LANGUAGE_FEATURES "" CACHE STRING
    "Fail the configure unless every C++26 language feature takes this path: empty (any), native or fallback")
set_property(CACHE ISOLINE_EXPECT_LANGUAGE_FEATURES PROPERTY STRINGS "" native fallback)

# OSS-Fuzz's build (docs/fuzzing.md, "OSS-Fuzz"): the fuzz targets with the compiler, the flags and the engine it
# gives. Normal variables, which the declarations below leave alone: ISOLINE_FUZZING, no control-flow marking (a
# flag of ours), and ISOLINE_SANITIZE as the sanitizer CXXFLAGS already hold, for which IsolinePedantic.cmake then
# adds no flag.
isoline_option(ISOLINE_OSS_FUZZ
               "Build the fuzz targets as OSS-Fuzz does: its flags alone, the engine from LIB_FUZZING_ENGINE" OFF)
set(ISOLINE_FUZZING_ENGINE -fsanitize=fuzzer)
if(ISOLINE_OSS_FUZZ)
    include("${CMAKE_CURRENT_LIST_DIR}/IsolineOssFuzz.cmake")
    isoline_oss_fuzz_refusal(isolineOssFuzzRefusal)
    if(isolineOssFuzzRefusal)
        message(FATAL_ERROR "${isolineOssFuzzRefusal}")
    endif()
    # Kept in the cache: a later configure of the tree may run without the variable.
    set(ISOLINE_LIB_FUZZING_ENGINE "$ENV{LIB_FUZZING_ENGINE}" CACHE STRING
        "What ISOLINE_OSS_FUZZ links each fuzz target with, from LIB_FUZZING_ENGINE")
    isoline_oss_fuzz_engine("${ISOLINE_LIB_FUZZING_ENGINE}" ISOLINE_FUZZING_ENGINE)
    if(NOT ISOLINE_FUZZING_ENGINE)
        message(FATAL_ERROR "ISOLINE_OSS_FUZZ needs LIB_FUZZING_ENGINE in the environment: the engine to link, such "
                            "as -fsanitize=fuzzer.")
    endif()
    isoline_sanitizer_of_flags("${CMAKE_CXX_FLAGS}" ISOLINE_SANITIZE)
    set(ISOLINE_FUZZING ON)
    set(ISOLINE_CONTROL_FLOW_MARKING OFF)
    message(STATUS "[isoline] OSS-Fuzz build: engine ${ISOLINE_FUZZING_ENGINE}, sanitizer '${ISOLINE_SANITIZE}'")
endif()

isoline_option(ISOLINE_FUZZING
               "Build the libFuzzer targets of tests/fuzz, and instrument Isoline's own targets for them (Clang)" OFF)
if(ISOLINE_FUZZING AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "ISOLINE_FUZZING needs Clang: libFuzzer is part of its compiler runtime.")
endif()

# The benchmark runners (benchmarks/CMakeLists.txt): built in the trees scripts/benchmark.py configures with its
# flag table, never by default. Their WAMR runners download WAMR's pinned source.
isoline_option(ISOLINE_BENCHMARKS
               "Build the benchmark runners of benchmarks/ (isoline-benchmark and the WAMR runners, which download WAMR)" OFF)

# Windows' hardened build (the windows-cfg-cet CI job): every target compiled and linked with Control Flow Guard,
# so the process enforces it and each indirect call is checked. The probes that need enforcement
# (tests/faults: ControlFlowGuard.*) are registered only here, where they must find it (probe first, then
# require). The same job links CET-compatible too (ISOLINE_SHADOW_STACK, below).
isoline_option(ISOLINE_CONTROL_FLOW_GUARD "Compile and link every target with /guard:cf (MSVC, clang-cl)" OFF)
if(ISOLINE_CONTROL_FLOW_GUARD)
    if(NOT MSVC)
        message(FATAL_ERROR "ISOLINE_CONTROL_FLOW_GUARD needs MSVC or clang-cl: it is Windows' Control Flow Guard.")
    endif()
    # The build's global flags, as ISOLINE_SHADOW_STACK's below: every object needs them, dependencies built from
    # source too, and none is recorded with an installed target. As target options they would also hold a
    # $<COMPILE_LANGUAGE> (MASM, the shared copy kernel's assembler, takes no /guard:cf), which file(GENERATE)
    # evaluates once per enabled language: install-forbidden-options' record of them would differ per language.
    foreach(language IN ITEMS C CXX)
        string(APPEND CMAKE_${language}_FLAGS " /guard:cf")
    endforeach()
    foreach(kind IN ITEMS EXE SHARED MODULE)
        string(APPEND CMAKE_${kind}_LINKER_FLAGS " /guard:cf")
    endforeach()
endif()

set(ISOLINE_SANITIZE "" CACHE STRING
    "Sanitizer mode for Isoline's own targets: empty, address (ASan + UBSan) or thread")
set_property(CACHE ISOLINE_SANITIZE PROPERTY STRINGS "" address thread)

# Whether this build's tests run guard-page mode, whose faults need Isoline's handler (spec §7): every build
# but ThreadSanitizer's. The one rule behind both halves of it: the tests that fault on purpose carry the
# guardpages label, which clang-tsan's test preset excludes (CMakePresets.json), and the engine rows of the
# contract cases read it as ISOLINE_TEST_RUNS_GUARD_PAGES (api/testing/EngineRows.hpp). Under AddressSanitizer
# such a test appends ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT to the environment's ASAN_OPTIONS, which lets
# Isoline's handler install over ASan's; every other fault still chains to ASan's.
if(ISOLINE_SANITIZE STREQUAL "thread")
    set(ISOLINE_TEST_RUNS_GUARD_PAGES 0)
else()
    set(ISOLINE_TEST_RUNS_GUARD_PAGES 1)
endif()
set(ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT "")
if(ISOLINE_SANITIZE STREQUAL "address")
    set(ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT "ASAN_OPTIONS=string_append::allow_user_segv_handler=1")
endif()

# The architecture decides the control-flow marking and whether shadow stacks are Intel CET's. The checks are
# src/isoline's, cached, so the platform row there reads the same answers.
include(CheckCXXSymbolExists)
include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)
check_cxx_symbol_exists(__x86_64__ "" ISOLINE_TARGET_X86_64_GNU)
check_cxx_symbol_exists(_M_X64 "" ISOLINE_TARGET_X86_64_MSVC)
check_cxx_symbol_exists(_M_ARM64EC "" ISOLINE_TARGET_ARM64EC)
set(isolineTargetsX64 OFF)
if((ISOLINE_TARGET_X86_64_GNU OR ISOLINE_TARGET_X86_64_MSVC) AND NOT ISOLINE_TARGET_ARM64EC)
    set(isolineTargetsX64 ON)
endif()

# Control-flow marking, by default on Linux x86-64 and arm64 wherever the compiler takes the marking's flag:
# every object Isoline builds (dependencies built from source too, so the C API's shared library links marked
# throughout) carries the architecture's features in its .note.gnu.property (cmake/IsolineControlFlowNotes.cmake):
# Intel CET's IBT and SHSTK (-fcf-protection=full), arm64's BTI and PAC (-mbranch-protection=standard, GCS too
# where the toolchain delivers it). A consumer's binary built for them stays marked when it links the installed
# package; an unmarked library would silently strip the consumer's shadow stack (the loader runs a process with
# one only where every object is marked) or its landing pads (glibc maps an unmarked library without PROT_BTI).
# A consumer that links unmarked objects loses nothing: the loader leaves the protection off either way.
# install-control-flow-marked (tests/cmake/check-control-flow-marked.cmake) reads every installed object's note.
# The build's global flags, as ISOLINE_SHADOW_STACK's below, so that they reach every object.
#
# A library's note is the AND of all its inputs, the toolchain's own among them (crti.o, crtn.o, crtbeginS.o,
# libgcc): taking the flag is not delivering the mark. So the toolchain is probed first, linking a one-function
# shared library and reading its note (isoline_probe_marking()). Where it comes out unmarked (Debian's glibc
# ships crti.o and crtn.o without the CET note, so the gcc:15.2.0 image does), marking is off, said so here and
# by install-control-flow-marked's skip ("unmarked by toolchain"): the package never claims a mark the toolchain
# cannot deliver.
isoline_option(ISOLINE_CONTROL_FLOW_MARKING
               "Mark every object for its architecture's control-flow protection on Linux where the toolchain delivers it"
               ON)
# The system by the compiler's own macro, as the platform row reads it (src/isoline/CMakeLists.txt), never by
# CMAKE_SYSTEM_NAME; and the arm64 check src/isoline's row makes too, by the same cached name.
check_cxx_symbol_exists(__aarch64__ "" ISOLINE_TARGET_ARM64_GNU)
check_cxx_symbol_exists(__linux__ "" ISOLINE_TARGET_LINUX)
set(isolineMarking "")
if(ISOLINE_TARGET_LINUX AND NOT MSVC)
    if(isolineTargetsX64)
        set(isolineMarking X86Cet)
    elseif(ISOLINE_TARGET_ARM64_GNU)
        set(isolineMarking Arm64BranchProtection)
    endif()
endif()
set(isolineControlFlowMarked OFF)
set(isolineControlFlowUnmarkedReason "")
if(ISOLINE_CONTROL_FLOW_MARKING AND NOT isolineMarking STREQUAL "")
    include("${CMAKE_CURRENT_LIST_DIR}/IsolineControlFlowNotes.cmake")
    isoline_marking_row(${isolineMarking} isolineMarkingRow)
    check_c_compiler_flag(${isolineMarkingRowFlag} ISOLINE_C_TAKES_${isolineMarking}_MARKING)
    check_cxx_compiler_flag(${isolineMarkingRowFlag} ISOLINE_CXX_TAKES_${isolineMarking}_MARKING)
    if(ISOLINE_C_TAKES_${isolineMarking}_MARKING AND ISOLINE_CXX_TAKES_${isolineMarking}_MARKING)
        set(isolineReadelf "${CMAKE_READELF}")
        if(NOT isolineReadelf)
            find_program(isolineReadelf NAMES readelf llvm-readelf)
        endif()
        # The probe links as the build does: a cross build's target, sysroot and linker are not in CMAKE_C_FLAGS.
        set(isolineProbeFlags "${CMAKE_C_FLAGS}")
        if(CMAKE_C_COMPILER_TARGET AND CMAKE_C_COMPILER_ID MATCHES "Clang")
            string(APPEND isolineProbeFlags " --target=${CMAKE_C_COMPILER_TARGET}")
        endif()
        if(CMAKE_SYSROOT)
            string(APPEND isolineProbeFlags " --sysroot=${CMAKE_SYSROOT}")
        endif()
        if(CMAKE_LINKER_TYPE STREQUAL "LLD")
            string(APPEND isolineProbeFlags " -fuse-ld=lld")
        endif()
        # Probed once per compiler and flags: the answer is cached with what it was probed for.
        set(isolineMarkingProbeKey "${isolineMarking}|${CMAKE_C_COMPILER}|${isolineProbeFlags}|${isolineReadelf}")
        if(NOT ISOLINE_MARKING_PROBE_KEY STREQUAL isolineMarkingProbeKey)
            isoline_probe_marking(${isolineMarking} "${CMAKE_C_COMPILER}" "${isolineProbeFlags}" "${isolineReadelf}"
                                  "${CMAKE_BINARY_DIR}/CMakeFiles/isoline-marking-probe" outcome reason)
            set(ISOLINE_MARKING_PROBE_KEY "${isolineMarkingProbeKey}" CACHE INTERNAL "What the marking probe probed")
            set(ISOLINE_MARKING_PROBE_OUTCOME "${outcome}" CACHE INTERNAL "The marking probe's outcome")
            set(ISOLINE_MARKING_PROBE_REASON "${reason}" CACHE INTERNAL "Why the marking probe came out unmarked")
        endif()
        if(ISOLINE_MARKING_PROBE_OUTCOME STREQUAL "Marked")
            foreach(language IN ITEMS C CXX)
                string(APPEND CMAKE_${language}_FLAGS " ${isolineMarkingRowFlag}")
            endforeach()
            set(isolineControlFlowMarked ON)
        else()
            set(isolineControlFlowUnmarkedReason "unmarked by toolchain: ${ISOLINE_MARKING_PROBE_REASON}")
            message(STATUS "[isoline] ${isolineMarking} marking off, ${isolineControlFlowUnmarkedReason}")
        endif()
    endif()
endif()

# Shadow stacks (the clang-cet preset, the linux-shadow-stack and windows-cfg-cet CI jobs): every target compiled
# and linked so that the process may run on a shadow stack, which the trampoline's save and the trap exit's
# unwind keep balanced (compiler/machine/ShadowStack.hpp). GCC and Clang mark each object for CET
# (-fcf-protection=full), and the link refuses an unmarked input (-z cet-report=error), which would leave the
# whole binary unmarked and glibc running it without one; MSVC and clang-cl link /CETCOMPAT. No sanitizer: their
# runtimes are not marked. A build of it registers the enforcement ctests (tests/platform/ShadowStackEnforcement.cpp),
# and its [shadow-stack] cases fail rather than skip on a runner that could enforce but did not
# (ISOLINE_TEST_REQUESTS_SHADOW_STACKS, execution/testing/ShadowStacks.hpp). x86-64 only: CET is Intel's (arm64's
# Guarded Control Stack is probed by the arm64 job's GCS step, docs/platform.md, and needs no flag here yet).
isoline_option(ISOLINE_SHADOW_STACK "Compile and link every target shadow-stack compatible (-fcf-protection=full, /CETCOMPAT)" OFF)
set(isolineTestRequestsShadowStacks 0)
if(ISOLINE_SHADOW_STACK)
    if(ISOLINE_SANITIZE)
        message(FATAL_ERROR "ISOLINE_SHADOW_STACK takes no sanitizer: their runtimes are not marked for shadow stacks.")
    endif()
    if(NOT isolineTargetsX64)
        message(FATAL_ERROR "ISOLINE_SHADOW_STACK is for x86-64 builds: Intel CET's shadow stack (-fcf-protection, "
                            "/CETCOMPAT) exists on no other architecture.")
    endif()
    # The build's global flags, not target options: every object of the build needs them, dependencies built
    # from source too (Catch2, core-cpp), and none is recorded with an installed target.
    if(MSVC)
        foreach(kind IN ITEMS EXE SHARED MODULE)
            string(APPEND CMAKE_${kind}_LINKER_FLAGS " /CETCOMPAT")
        endforeach()
    elseif(ISOLINE_TARGET_LINUX)
        if(NOT isolineControlFlowUnmarkedReason STREQUAL "")
            message(FATAL_ERROR "ISOLINE_SHADOW_STACK needs a toolchain that marks what it links; this one is "
                                "${isolineControlFlowUnmarkedReason}")
        endif()
        if(NOT isolineControlFlowMarked)
            foreach(language IN ITEMS C CXX)
                string(APPEND CMAKE_${language}_FLAGS " -fcf-protection=full")
            endforeach()
            set(isolineControlFlowMarked ON)
        endif()
        foreach(kind IN ITEMS EXE SHARED MODULE)
            string(APPEND CMAKE_${kind}_LINKER_FLAGS " -Wl,-z,cet-report=error")
        endforeach()
    else()
        message(FATAL_ERROR "ISOLINE_SHADOW_STACK is for Linux (GCC, Clang) and Windows (MSVC, clang-cl) builds.")
    endif()
    set(isolineTestRequestsShadowStacks 1)
endif()

# The C++26 language features' options, ISOLINE_<FEATURE> (AUTO, ON or OFF, default AUTO), are defined by
# cmake/IsolineLanguageFeatures.cmake from its feature rows, so that a feature is one row there; see
# docs/language-features.md.

# The interpreter's tail-call dispatch (interpreter/CMakeLists.txt): AUTO compiles it where a probe
# row below passes, OFF never does, which leaves the portable Switch dispatch alone.
set(ISOLINE_INTERPRETER_DISPATCH_TAILCALL AUTO CACHE STRING
    "The interpreter's TailCall dispatch: AUTO (where a probe row passes) or OFF")
set_property(CACHE ISOLINE_INTERPRETER_DISPATCH_TAILCALL PROPERTY STRINGS AUTO OFF)

# The interpreter's threaded dispatch (interpreter/CMakeLists.txt): AUTO compiles it where the threaded probe
# passes, OFF never does.
set(ISOLINE_INTERPRETER_DISPATCH_THREADED AUTO CACHE STRING
    "The interpreter's Threaded dispatch: AUTO (where the labels-as-values probe passes) or OFF")
set_property(CACHE ISOLINE_INTERPRETER_DISPATCH_THREADED PROPERTY STRINGS AUTO OFF)

# The threaded probe rows: the compiler front ends (CMAKE_CXX_COMPILER_FRONTEND_VARIANT) that have labels as
# values, a GNU extension. The probe compiles ThreadedProbe.cpp, the spelling ThreadedDispatch.cpp uses, with the
# target policy's own flags and warnings as errors, wherever the build's front end is one of them. A front end no
# row names is not probed, and gets no Threaded dispatch: MSVC's, cl.exe's and clang-cl's alike.
set(ISOLINE_THREADED_PROBE_FRONTENDS "GNU")

# The tail-call probe rows: a spelling of a guaranteed tail call, and the compiler families (CMAKE_CXX_COMPILER_ID)
# that have it. The probe tries, in order, the rows whose families name the build's compiler: it compiles the
# real TailCallControl.cpp with each spelling, with the target policy's own flags and warnings as errors, and
# the first that compiles is the build's. A compiler no row names is not probed, and gets Switch alone: MSVC,
# which has no guaranteed tail call. GCC has one from 15 on, so GCC 14 passes no row, nor does GCC with
# AddressSanitizer, which keeps the handler's locals addressable across the tail call. Each compiler takes its
# own spelling, though GCC 15 and later accept Clang's too.
set(ISOLINE_TAILCALL_PROBE_ROWS "gnu::musttail" "clang::musttail")
set(ISOLINE_TAILCALL_PROBE_FAMILIES "GNU" "Clang AppleClang")

# How many times longer than its own TIMEOUT a test may run: every TIMEOUT a test row sets (the unit-test areas of
# src/isoline/CMakeLists.txt, the fuzz, spec, differential, threads and benchmark rows) is multiplied by it. Its
# default is the product of the rows below that apply to the build, each how many times slower than a native
# uninstrumented build its tests run, with a margin: CMAKE_CROSSCOMPILING_EMULATOR's (qemu, wine), whose slowest
# area runs about 8 times slower and still ends well within 4; AddressSanitizer's and ThreadSanitizer's, about 2
# to 3 times slower on x86-64 and arm64 alike, which took Translator past 300 s and Disassembler past 120 s on a
# loaded arm64 runner; coverage instrumentation's; MSVC's Debug build, unoptimized and with its run-time checks,
# whose ModuleGenerator.canonicalizedModulesAgreeExactlyInLane2 parts took 757 s of their 900 and past it on
# Windows ARM64 (full lane 49527124654). A row is <variable>|<the value it must have, or * for any true
# one>|<factor>; a new slow mode is a row.
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(isolineMsvcDebug ON)
else()
    set(isolineMsvcDebug OFF)
endif()
set(isolineTimeoutFactorRows
    "CMAKE_CROSSCOMPILING_EMULATOR|*|4"
    "ISOLINE_SANITIZE|address|3"
    "ISOLINE_SANITIZE|thread|3"
    "ISOLINE_COVERAGE|*|2"
    "isolineMsvcDebug|*|2")
set(isolineDefaultTimeoutFactor 1)
foreach(row IN LISTS isolineTimeoutFactorRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 variable)
    list(GET fields 1 value)
    list(GET fields 2 factor)
    if(value STREQUAL "*")
        set(applies "${${variable}}")
    elseif("${${variable}}" STREQUAL value)
        set(applies ON)
    else()
        set(applies OFF)
    endif()
    if(applies)
        math(EXPR isolineDefaultTimeoutFactor "${isolineDefaultTimeoutFactor} * ${factor}")
    endif()
endforeach()
set(ISOLINE_TEST_TIMEOUT_FACTOR ${isolineDefaultTimeoutFactor} CACHE STRING
    "The whole number every test row's TIMEOUT is multiplied by: by default the product of isolineTimeoutFactorRows' rows that apply (an emulator 4, ASan or TSan 3, coverage 2, MSVC Debug 2)")
if(NOT ISOLINE_TEST_TIMEOUT_FACTOR MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "ISOLINE_TEST_TIMEOUT_FACTOR must be a positive whole number, not '${ISOLINE_TEST_TIMEOUT_FACTOR}'.")
endif()
