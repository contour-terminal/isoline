# SPDX-License-Identifier: Apache-2.0
#
# The warning set, sanitizers, coverage and clang-tidy for Isoline's OWN targets.
#
# Adapted from Contour's cmake/PedanticCompiler.cmake. Unlike there, nothing is directory-scoped:
# isoline_apply_target_policy(<target>) puts the flags on the targets Isoline creates, so the
# vendored core-cpp and a fetched Catch2 are compiled with their own settings, never with -Werror.
# The one exception is the sanitizer set, which the vendored core-cpp's targets get too.
#
# The warning set is data: one list per compiler front end. A flag the compiler does not know is
# dropped at configure time (check_cxx_compiler_flag), so one list serves GCC and Clang alike.

include_guard(GLOBAL)
include(CheckCXXCompilerFlag)

set(_isolineGnuStyleWarnings
    -Wall
    -Wextra
    -pedantic
    -Wduplicate-enum
    -Wduplicated-cond
    -Wextra-semi
    -Wfinal-dtor-non-final-class
    -Wimplicit-fallthrough
    -Wlogical-op
    -Wnewline-eof
    -Wnull-dereference
    -Wpessimizing-move
    -Wredundant-move
    -Wsuggest-destructor-override
    -Wno-unknown-attributes
    -Wno-unknown-pragmas)

# Contour's set also names -Wdangling-reference, which only GCC knows and Contour switches off there
# for its false positives (gcc.gnu.org commit 6b927b12), so it is left out here.

# GCC >= 16 emits -Wnull-dereference false positives from inside libstdc++ and Catch2 headers: kept as
# a warning, but not an error.
set(_isolineGccOverrides
    -Wno-error=null-dereference)

# Test binaries only: Catch2's TEST_CASE expands __COUNTER__, which Clang flags as a C2y extension
# under -pedantic. Contour's test targets carry the same flag.
set(_isolineTestWarnings
    -Wno-c2y-extensions)

# MSVC and clang-cl: /W4 is what -Wall -Wextra means there (clang-cl's -Wall is -Weverything).
set(_isolineMsvcWarnings
    /W4
    /permissive-
    /utf-8
    /Zc:__cplusplus)

# Floating-point contraction: off for every Isoline target, so that no compiler fuses a multiply and
# an add into one fused multiply-add (one rounding instead of two). WebAssembly's f32 and f64
# arithmetic is one correctly rounded operation per instruction, and the shared float kernels
# (src/isoline/numerics/Float.hpp) are that operation; GCC contracts by default (-ffp-contract=fast)
# wherever the target has an FMA instruction (arm64, s390x, x86-64 with -mfma), Clang within an
# expression (-ffp-contract=on). One row per front end, applied unprobed, as a dropped flag would
# be a silent semantic change:
#  - GCC and Clang: -ffp-contract=off.
#  - MSVC: /fp:precise, its default, named explicitly; since Visual Studio 2022 17.0 it generates no
#    contractions (only /fp:contract or /fp:fast does).
#  - clang-cl: its default is Clang's -ffp-model=precise, which contracts within an expression, so the
#    GCC-style flag turns contraction off, passed through /clang:. Not after an explicit /fp:precise:
#    Clang reports overriding the model it names (-Woverriding-option), which /WX makes an error.
#  - Any other front end stops the configure: it has no row, and its default may contract (Intel's
#    icx and icpx default to -fp-model=fast), so building with it would change results silently.
set(_isolineGnuStyleFloatPolicy -ffp-contract=off)
set(_isolineMsvcFloatPolicy /fp:precise)
set(_isolineClangClFloatPolicy /clang:-ffp-contract=off)
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(_isolineFloatPolicy ${_isolineClangClFloatPolicy})
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(_isolineFloatPolicy ${_isolineMsvcFloatPolicy})
elseif(CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    set(_isolineFloatPolicy ${_isolineGnuStyleFloatPolicy})
else()
    message(FATAL_ERROR "[isoline] no floating-point contraction row for the compiler "
                        "'${CMAKE_CXX_COMPILER_ID}': add one to cmake/IsolinePedantic.cmake.")
endif()

## @brief Appends to @p outVar each flag of the remaining arguments the C++ compiler accepts.
function(_isoline_supported_flags outVar)
    set(accepted "")
    foreach(flag IN LISTS ARGN)
        string(REGEX REPLACE "[^A-Za-z0-9_]" "_" probe "ISOLINE_HAS_FLAG${flag}")
        check_cxx_compiler_flag("${flag}" ${probe})
        if(${probe})
            list(APPEND accepted "${flag}")
        endif()
    endforeach()
    set(${outVar} ${${outVar}} ${accepted} PARENT_SCOPE)
endfunction()

set(ISOLINE_COMPILE_OPTIONS "")
set(ISOLINE_LINK_OPTIONS "")
set(ISOLINE_TEST_COMPILE_OPTIONS "")

if(MSVC)
    _isoline_supported_flags(ISOLINE_COMPILE_OPTIONS ${_isolineMsvcWarnings})
    list(APPEND ISOLINE_COMPILE_OPTIONS ${_isolineFloatPolicy})
    if(ISOLINE_WERROR)
        list(APPEND ISOLINE_COMPILE_OPTIONS /WX)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    _isoline_supported_flags(ISOLINE_COMPILE_OPTIONS -fdiagnostics-color=always ${_isolineGnuStyleWarnings})
    list(APPEND ISOLINE_COMPILE_OPTIONS ${_isolineFloatPolicy})
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        _isoline_supported_flags(ISOLINE_COMPILE_OPTIONS ${_isolineGccOverrides})
    endif()
    _isoline_supported_flags(ISOLINE_TEST_COMPILE_OPTIONS ${_isolineTestWarnings})
    if(ISOLINE_WERROR)
        list(APPEND ISOLINE_COMPILE_OPTIONS -Werror)
    endif()
else()
    message(STATUS "[isoline] pedantic warnings: unsupported compiler ${CMAKE_CXX_COMPILER_ID}")
endif()

if(ISOLINE_SANITIZE STREQUAL "address")
    # ASan and UBSan compose; ASan and TSan do not. The runtime has to be linked in, so the same
    # flags go onto the link line.
    set(_isolineSanitizerFlags -fsanitize=address,undefined -fno-sanitize-recover=undefined
                               -fno-omit-frame-pointer)
elseif(ISOLINE_SANITIZE STREQUAL "thread")
    set(_isolineSanitizerFlags -fsanitize=thread -fno-omit-frame-pointer)
elseif(ISOLINE_SANITIZE STREQUAL "")
    set(_isolineSanitizerFlags "")
else()
    message(FATAL_ERROR "ISOLINE_SANITIZE must be empty, address or thread, not '${ISOLINE_SANITIZE}'.")
endif()
if(_isolineSanitizerFlags AND MSVC)
    message(FATAL_ERROR "ISOLINE_SANITIZE is supported with GCC and Clang only.")
endif()
list(APPEND ISOLINE_COMPILE_OPTIONS ${_isolineSanitizerFlags})
list(APPEND ISOLINE_LINK_OPTIONS ${_isolineSanitizerFlags})

# Fuzzing: every Isoline target is instrumented for libFuzzer's coverage feedback, which the fuzzer-no-link
# runtime serves to the executables that are not fuzz targets; the targets themselves add -fsanitize=fuzzer,
# which links libFuzzer's main (tests/fuzz/CMakeLists.txt).
if(ISOLINE_FUZZING)
    list(APPEND ISOLINE_COMPILE_OPTIONS -fsanitize=fuzzer-no-link)
    list(APPEND ISOLINE_LINK_OPTIONS -fsanitize=fuzzer-no-link)
    # Vendored core-cpp too, whose code the engine runs: its compiled libraries, as for the sanitizers below.
    if(ISOLINE_VENDORED_CORE_CPP)
        get_property(_isolineFuzzedCoreCppTargets GLOBAL PROPERTY CORE_CPP_TARGETS)
        foreach(coreCppTarget IN LISTS _isolineFuzzedCoreCppTargets)
            target_compile_options(${coreCppTarget} PRIVATE -fsanitize=fuzzer-no-link)
        endforeach()
    endif()
endif()

# The vendored core-cpp is compiled with the same sanitizers, so no core-cpp code runs uninstrumented
# beside Isoline's (the mix that makes TSan report races that are not there). As a subproject
# core-cpp refuses CORE_CPP_SANITIZERS; it names its compiled libraries in the global property
# CORE_CPP_TARGETS for a parent to instrument instead.
if(_isolineSanitizerFlags AND ISOLINE_VENDORED_CORE_CPP)
    get_property(_isolineCoreCppTargets GLOBAL PROPERTY CORE_CPP_TARGETS)
    foreach(coreCppTarget IN LISTS _isolineCoreCppTargets)
        target_compile_options(${coreCppTarget} PRIVATE ${_isolineSanitizerFlags})
    endforeach()
endif()

if(ISOLINE_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ISOLINE_COVERAGE needs Clang (source-based coverage).")
    endif()
    # Atomic counters: the [threading] tests run guests on several threads at once, and plain
    # increments race and lose counts, so a count derived by subtraction wraps past zero.
    list(APPEND ISOLINE_COMPILE_OPTIONS -fprofile-instr-generate -fcoverage-mapping -fprofile-update=atomic)
    list(APPEND ISOLINE_LINK_OPTIONS -fprofile-instr-generate)
endif()

set(ISOLINE_CLANG_TIDY_COMMAND "")
if(ISOLINE_CLANG_TIDY)
    find_program(ISOLINE_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
    set(ISOLINE_CLANG_TIDY_COMMAND "${ISOLINE_CLANG_TIDY_EXE}")
    message(STATUS "[isoline] clang-tidy: ${ISOLINE_CLANG_TIDY_EXE}")
endif()

message(STATUS "[isoline] compile options: ${ISOLINE_COMPILE_OPTIONS}")

## @brief The compile and link options Isoline's policy gives every target it applies to: the warnings,
## the float policy, sanitizers and coverage, as isoline_apply_target_policy() applies them. What a
## configure-time probe compiles with, so that it decides as the real build would.
##
## isoline_target_policy_flags(<compileOptionsVar> <linkOptionsVar>)
function(isoline_target_policy_flags compileOptionsVar linkOptionsVar)
    set(${compileOptionsVar} ${ISOLINE_COMPILE_OPTIONS} PARENT_SCOPE)
    set(${linkOptionsVar} ${ISOLINE_LINK_OPTIONS} PARENT_SCOPE)
endfunction()

## @brief Applies Isoline's warning set, sanitizers, coverage and clang-tidy to @p target.
##
## isoline_apply_target_policy(<target> [TEST])
## TEST marks a test binary, which additionally gets the test-only warning adjustments and, where
## core-cpp provides it, core::testing_dialogs: on Windows a failed assertion, std::abort() or a crash
## then reports to stderr and ends the process, instead of opening a dialog (the Debug CRT's abort
## dialog, Windows Error Reporting) that waits for a click and holds the run until its timeout.
function(isoline_apply_target_policy target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "TEST" "" "")
    isoline_target_policy_flags(compileOptions linkOptions)
    target_compile_options(${target} PRIVATE ${compileOptions})
    if(arg_TEST)
        target_compile_options(${target} PRIVATE ${ISOLINE_TEST_COMPILE_OPTIONS})
        if(TARGET core::testing_dialogs)
            target_link_libraries(${target} PRIVATE core::testing_dialogs)
        endif()
    endif()
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "EXECUTABLE")
        target_link_options(${target} PRIVATE ${linkOptions})
    endif()
    if(ISOLINE_CLANG_TIDY_COMMAND)
        set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${ISOLINE_CLANG_TIDY_COMMAND}")
    endif()
endfunction()
