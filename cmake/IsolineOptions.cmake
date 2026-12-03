# SPDX-License-Identifier: Apache-2.0
#
# Every switch the build reads, in one place. The defaults describe a consumer build (Isoline added
# by a parent project): no tests, no install rules, no -Werror, no clang-tidy. The presets in
# CMakePresets.json turn the developer settings on.

include_guard(GLOBAL)

option(ISOLINE_TESTING "Build Isoline's tests and register them with CTest" ${PROJECT_IS_TOP_LEVEL})
option(ISOLINE_WERROR "Treat compiler warnings in Isoline's own targets as errors" OFF)
option(ISOLINE_CLANG_TIDY "Run clang-tidy on Isoline's own targets as part of the build" OFF)
option(ISOLINE_COVERAGE "Instrument Isoline's own targets for source-based coverage (Clang)" OFF)
option(ISOLINE_INSTALL
       "Install Isoline's libraries and headers as the CMake package isoline (cmake/IsolineInstall.cmake)"
       ${PROJECT_IS_TOP_LEVEL})
option(ISOLINE_MODULES
       "Build the C++ module isoline too; the configure fails on a toolchain that cannot (IsolineModules.cmake)"
       OFF)
option(ISOLINE_EXPECT_IMPORT_STD
       "Fail, rather than skip, the install test of import std; where the toolchain provides no std module"
       OFF)
option(ISOLINE_EXPECT_MODULE_SURFACE
       "Fail the configure, rather than leave it out, where the reflected module surface's test cannot run \
(cmake/IsolineModuleSurface.cmake); the native CI rows set it"
       OFF)
option(ISOLINE_FETCH_DEPS
       "Fetch a dependency (Catch2) with CPM when neither the parent project nor find_package() provides it"
       OFF)

option(ISOLINE_C_API "Build the C API (wasm.h + isoline.h): the isoline_c shared and static libraries"
       ${PROJECT_IS_TOP_LEVEL})

option(ISOLINE_BUILD_EXAMPLES "Build the embedding examples of examples/ and register their runs with CTest"
       ${PROJECT_IS_TOP_LEVEL})

set(ISOLINE_EXPECT_LANGUAGE_FEATURES "" CACHE STRING
    "Fail the configure unless every C++26 language feature takes this path: empty (any), native or fallback")
set_property(CACHE ISOLINE_EXPECT_LANGUAGE_FEATURES PROPERTY STRINGS "" native fallback)

option(ISOLINE_FUZZING
       "Build the libFuzzer targets of tests/fuzz, and instrument Isoline's own targets for them (Clang)" OFF)
if(ISOLINE_FUZZING AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "ISOLINE_FUZZING needs Clang: libFuzzer is part of its compiler runtime.")
endif()

# The benchmark runners (benchmarks/CMakeLists.txt): built in the trees scripts/benchmark.py configures with its
# flag table, never by default. Their WAMR runners download WAMR's pinned source.
option(ISOLINE_BENCHMARKS
       "Build the benchmark runners of benchmarks/ (isoline-benchmark and the WAMR runners, which download WAMR)" OFF)

# Windows' hardened build (the windows-cfg-cet CI job): every target compiled and linked with Control Flow Guard,
# so the process enforces it and each indirect call is checked. The probes that need enforcement
# (tests/faults: ControlFlowGuard.*) are registered only here, where they must find it (probe first, then
# require). The same job links CET-compatible too (ISOLINE_SHADOW_STACK, below).
option(ISOLINE_CONTROL_FLOW_GUARD "Compile and link every target with /guard:cf (MSVC, clang-cl)" OFF)
if(ISOLINE_CONTROL_FLOW_GUARD)
    if(NOT MSVC)
        message(FATAL_ERROR "ISOLINE_CONTROL_FLOW_GUARD needs MSVC or clang-cl: it is Windows' Control Flow Guard.")
    endif()
    add_compile_options(/guard:cf)
    add_link_options(/guard:cf)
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

# Intel CET is x86-64's: the flags below apply to a build for it alone. The checks are src/isoline's, cached,
# so the platform row there reads the same answers.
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

# CET marking, by default on Linux x86-64 wherever the compiler takes -fcf-protection=full: every object
# Isoline builds (dependencies built from source too, so the C API's shared library links marked throughout)
# carries IBT and SHSTK in its .note.gnu.property, so that a consumer's binary built for CET stays marked
# when it links the installed package; an unmarked library would silently strip the consumer's shadow stack
# (the loader runs a process with one only where every object is marked). A consumer that links unmarked
# objects loses nothing: the loader leaves CET off for the process either way. install-cet-marked
# (tests/cmake/check-cet-marked.cmake) reads every installed object's note. The build's global flags, as
# ISOLINE_SHADOW_STACK's below, so that they reach every object.
#
# A library's note is the AND of all its inputs, the toolchain's own among them (crti.o, crtn.o, crtbeginS.o,
# libgcc): taking the flag is not delivering the mark. So the toolchain is probed first, linking a one-function
# shared library and reading its note (isoline_probe_cet_marking(), cmake/IsolineCetNotes.cmake). Where it comes
# out unmarked (Debian's glibc ships crti.o and crtn.o without the note, so the gcc:15.2.0 image does), marking
# is off, said so here and by install-cet-marked's skip ("unmarked by toolchain"): the package never claims a
# mark the toolchain cannot deliver.
option(ISOLINE_CET_MARKING
       "Mark every object for Intel CET (-fcf-protection=full) on Linux x86-64 where the toolchain delivers it" ON)
set(isolineCetMarked OFF)
set(isolineCetUnmarkedReason "")
if(ISOLINE_CET_MARKING AND isolineTargetsX64 AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT MSVC)
    check_c_compiler_flag(-fcf-protection=full ISOLINE_C_TAKES_CF_PROTECTION)
    check_cxx_compiler_flag(-fcf-protection=full ISOLINE_CXX_TAKES_CF_PROTECTION)
    if(ISOLINE_C_TAKES_CF_PROTECTION AND ISOLINE_CXX_TAKES_CF_PROTECTION)
        include("${CMAKE_CURRENT_LIST_DIR}/IsolineCetNotes.cmake")
        set(isolineReadelf "${CMAKE_READELF}")
        if(NOT isolineReadelf)
            find_program(isolineReadelf NAMES readelf llvm-readelf)
        endif()
        # Probed once per compiler and flags: the answer is cached with what it was probed for.
        set(isolineCetProbeKey "${CMAKE_C_COMPILER}|${CMAKE_C_FLAGS}|${isolineReadelf}")
        if(NOT ISOLINE_CET_PROBE_KEY STREQUAL isolineCetProbeKey)
            isoline_probe_cet_marking("${CMAKE_C_COMPILER}" "${CMAKE_C_FLAGS}" "${isolineReadelf}"
                                      "${CMAKE_BINARY_DIR}/CMakeFiles/isoline-cet-probe" outcome reason)
            set(ISOLINE_CET_PROBE_KEY "${isolineCetProbeKey}" CACHE INTERNAL "What the CET probe probed")
            set(ISOLINE_CET_PROBE_OUTCOME "${outcome}" CACHE INTERNAL "The CET probe's outcome")
            set(ISOLINE_CET_PROBE_REASON "${reason}" CACHE INTERNAL "Why the CET probe came out unmarked")
        endif()
        if(ISOLINE_CET_PROBE_OUTCOME STREQUAL "Marked")
            foreach(language IN ITEMS C CXX)
                string(APPEND CMAKE_${language}_FLAGS " -fcf-protection=full")
            endforeach()
            set(isolineCetMarked ON)
        else()
            set(isolineCetUnmarkedReason "unmarked by toolchain: ${ISOLINE_CET_PROBE_REASON}")
            message(STATUS "[isoline] CET marking off, ${isolineCetUnmarkedReason}")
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
option(ISOLINE_SHADOW_STACK "Compile and link every target shadow-stack compatible (-fcf-protection=full, /CETCOMPAT)" OFF)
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
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(NOT isolineCetUnmarkedReason STREQUAL "")
            message(FATAL_ERROR "ISOLINE_SHADOW_STACK needs a toolchain that marks what it links; this one is "
                                "${isolineCetUnmarkedReason}")
        endif()
        if(NOT isolineCetMarked)
            foreach(language IN ITEMS C CXX)
                string(APPEND CMAKE_${language}_FLAGS " -fcf-protection=full")
            endforeach()
            set(isolineCetMarked ON)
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

# How many times longer than its own TIMEOUT a unit-test area (src/isoline/CMakeLists.txt) may run: 1 where the
# tests run natively, 4 where CMAKE_CROSSCOMPILING_EMULATOR runs them (qemu, wine), whose slowest area runs about
# 8 times slower than natively and still ends well within it.
if(CMAKE_CROSSCOMPILING_EMULATOR)
    set(isolineDefaultTimeoutFactor 4)
else()
    set(isolineDefaultTimeoutFactor 1)
endif()
set(ISOLINE_TEST_TIMEOUT_FACTOR ${isolineDefaultTimeoutFactor} CACHE STRING
    "The whole number every unit-test area's TIMEOUT is multiplied by: 4 under an emulator, else 1")
if(NOT ISOLINE_TEST_TIMEOUT_FACTOR MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "ISOLINE_TEST_TIMEOUT_FACTOR must be a positive whole number, not '${ISOLINE_TEST_TIMEOUT_FACTOR}'.")
endif()
