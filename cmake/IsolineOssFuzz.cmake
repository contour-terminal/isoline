# SPDX-License-Identifier: Apache-2.0
#
# The OSS-Fuzz build mode's decisions (ISOLINE_OSS_FUZZ, cmake/IsolineOptions.cmake; docs/fuzzing.md, "OSS-Fuzz").
# OSS-Fuzz gives the compiler, every sanitizer and coverage flag (CC, CXX, CFLAGS, CXXFLAGS) and the engine to link
# (LIB_FUZZING_ENGINE), and a build that adds flags of its own is refused or misjudged there. Pure: functions of
# their arguments alone, which tests/cmake/oss-fuzz_test.cmake calls in script mode.

include_guard(GLOBAL)

# The switches that would add flags of Isoline's own, or build what no fuzz target needs: each refused beside
# ISOLINE_OSS_FUZZ.
set(ISOLINE_OSS_FUZZ_REFUSED_SWITCHES
    ISOLINE_WERROR ISOLINE_CLANG_TIDY ISOLINE_SANITIZE ISOLINE_COVERAGE ISOLINE_SHADOW_STACK
    ISOLINE_CONTROL_FLOW_GUARD ISOLINE_BINARY_ONLY)

## @brief Why ISOLINE_OSS_FUZZ cannot be with the switches set in the caller's scope: the first that is on.
## @param outReason Set to the reason, or to "" when none is.
function(isoline_oss_fuzz_refusal outReason)
    set(reason "")
    foreach(switch IN LISTS ISOLINE_OSS_FUZZ_REFUSED_SWITCHES)
        if(reason STREQUAL "" AND ${switch})
            set(reason "ISOLINE_OSS_FUZZ does not go with ${switch}=${${switch}}: OSS-Fuzz's own flags decide")
        endif()
    endforeach()
    set(${outReason} "${reason}" PARENT_SCOPE)
endfunction()

## @brief What a fuzz target links as its engine: @p value (LIB_FUZZING_ENGINE) as a list. OSS-Fuzz
## gives -fsanitize=fuzzer for libFuzzer, whose archive its Clang brings, and a library's path for its other engines;
## CI's job gives the path of the libFuzzer it builds (scripts/oss-fuzz-engine.py).
## @param value The variable's value.
## @param outEngine Set to the list; empty when @p value names nothing.
function(isoline_oss_fuzz_engine value outEngine)
    separate_arguments(engine UNIX_COMMAND "${value}")
    set(${outEngine} "${engine}" PARENT_SCOPE)
endfunction()

## @brief Which sanitizer @p flags compile with, as ISOLINE_SANITIZE names it: address, thread, memory, or "" for
## none that needs Isoline's help (UndefinedBehaviorSanitizer alone, the fuzzer's coverage). The fiber switch's hooks
## and the guard-page targets depend on it, whoever gave the flag.
## @param flags The compiler's flags, a command line.
## @param outSanitizer Set to the name.
function(isoline_sanitizer_of_flags flags outSanitizer)
    set(sanitizer "")
    separate_arguments(flags UNIX_COMMAND "${flags}")
    foreach(flag IN LISTS flags)
        if(flag MATCHES "^-fsanitize=(.*)$")
            string(REPLACE "," ";" names "${CMAKE_MATCH_1}")
            foreach(name IN ITEMS address thread memory)
                if(name IN_LIST names)
                    set(sanitizer ${name})
                endif()
            endforeach()
        endif()
    endforeach()
    set(${outSanitizer} "${sanitizer}" PARENT_SCOPE)
endfunction()
