# SPDX-License-Identifier: Apache-2.0
#
# Which clang-tidy ISOLINE_CLANG_TIDY runs (cmake/IsolinePedantic.cmake): the compiler's own LLVM's where Clang
# compiles. An older clang-tidy than the compiler parses neither the standard library the compiler is given
# (Ubuntu 24.04's /usr/bin/clang-tidy, LLVM 18, finds no std::expected in libstdc++ 14's <expected> with clang++-22's
# flags) nor .clang-tidy's newer keys, and a build that found it on the PATH failed on the first source including
# <expected>. Pure: tests/cmake/clang-tidy-selection_test.cmake drives both functions in script mode.

## @brief Sets @p outVar to the names find_program() tries for clang-tidy, best first: clang-tidy-<major> of a Clang
## compiler's own LLVM, then plain clang-tidy.
##
## isoline_clang_tidy_names(COMPILER_ID <id> VERSION <compiler version> OUT <var>)
function(isoline_clang_tidy_names)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "COMPILER_ID;VERSION;OUT" "")
    set(names clang-tidy)
    if(arg_COMPILER_ID STREQUAL "Clang" AND arg_VERSION MATCHES "^([0-9]+)")
        set(names clang-tidy-${CMAKE_MATCH_1} clang-tidy)
    endif()
    set(${arg_OUT} "${names}" PARENT_SCOPE)
endfunction()

## @brief Decides whether a clang-tidy may run beside the compiler: for Clang, its LLVM major must be at least the
## compiler's. Other compilers' versions (GCC's, Apple's) say nothing about LLVM's, so they refuse none.
##
## isoline_clang_tidy_refusal(COMPILER_ID <id> VERSION <compiler version>
##                            TIDY_VERSION_OUTPUT <what `clang-tidy --version` printed> OUT_REASON <var>)
## Sets OUT_REASON to why the clang-tidy is refused, or to "" where it is accepted.
function(isoline_clang_tidy_refusal)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "COMPILER_ID;VERSION;TIDY_VERSION_OUTPUT;OUT_REASON" "")
    set(reason "")
    if(arg_COMPILER_ID STREQUAL "Clang" AND arg_VERSION MATCHES "^([0-9]+)")
        set(compilerMajor "${CMAKE_MATCH_1}")
        string(REGEX MATCH "LLVM version ([0-9]+)" ignored "${arg_TIDY_VERSION_OUTPUT}")
        set(tidyMajor "${CMAKE_MATCH_1}")
        if(tidyMajor STREQUAL "")
            set(reason "clang-tidy printed no 'LLVM version' to compare with Clang ${arg_VERSION}")
        elseif(tidyMajor LESS compilerMajor)
            set(reason "clang-tidy is LLVM ${tidyMajor}, older than Clang ${arg_VERSION}, so it cannot parse what "
                       "the compiler is given (install clang-tidy-${compilerMajor})")
        endif()
    endif()
    string(JOIN "" reason ${reason})
    set(${arg_OUT_REASON} "${reason}" PARENT_SCOPE)
endfunction()
