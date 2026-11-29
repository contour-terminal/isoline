# SPDX-License-Identifier: Apache-2.0
#
# What the build identity (cmake/IsolineBuildIdentity.cmake, D3 of the AOT cache plan) leaves out on
# purpose, as data: one row per kind of file under src/isoline/ that is not hashed although no target
# other than the engine's owns it,
#     name|reason|pattern
# where pattern is a regular expression over the file's path relative to the source root (a generated
# file's as `binary:<path relative to the binary root>`), and the reason says why its content cannot
# change what the engine compiles. The pattern is the last field, so it may hold a `|` of its own; no
# field may hold a `;`, which would split the row.
#
# Read by both sides of the rule: the hashing script drops a listed file a row matches, and the
# completeness lint (tests/build-identity/check-complete.cmake) accepts it, so the two cannot disagree.
# Files that another target owns (the text format, the tool, the C API, the test binaries) need no row:
# the lint accepts those by their owner. A row that matches no file is stale, and the lint says so.
#
# Not files, and left out on purpose too (D3): the compiler's flags and LTO. The engine's output is a
# function of its inputs and its tables (P5's I9), not of how the engine itself was compiled. core-cpp is
# not left out: spec §14 rule 4 wins over D3, and its MANIFEST, which lists every one of its files with
# its digest, is hashed as one input.

include_guard(GLOBAL)

set(ISOLINE_BUILD_IDENTITY_EXCLUSIONS
    "tests|a test exercises the engine, and is never linked into it|_test[.]cpp$"
    "test-support|test helpers are linked into test binaries alone|(^|/)testing/"
    "build-description|the build's flags are excluded on purpose (I9), and what a CMakeLists.txt lists is hashed through its targets|(^|/)CMakeLists[.]txt$"
    "configure-template|a template is hashed through what it generates, which the identity lists with its target|[.]in$"
    "module-interface|a module interface unit re-exports a header set whose files are hashed, and compiles none of the engine's code|[.]cppm$"
    "reflection-checks|the reflection checks, built where reflection is native, read the libraries' headers and are linked into nothing|^src/isoline/meta/reflection/"
    "configure-probe|a configure-time probe is compiled by try_compile alone, and decides which of the engine's files compile, each hashed where it does|^src/isoline/interpreter/ThreadedProbe[.]cpp$"
    "enum-tables|the table of enum-first tables is read by the reflection checks alone|^src/isoline/meta/EnumTables[.]def$")

## @brief Sets @p outVar to the name of the first row of ISOLINE_BUILD_IDENTITY_EXCLUSIONS whose pattern
## matches @p path (relative to the source root, or `binary:`-prefixed), or to "" if none does.
function(isoline_build_identity_exclusion_of path outVar)
    foreach(row IN LISTS ISOLINE_BUILD_IDENTITY_EXCLUSIONS)
        if(NOT row MATCHES "^([^|]+)[|]([^|]+)[|](.+)$")
            message(FATAL_ERROR "ISOLINE_BUILD_IDENTITY_EXCLUSIONS: malformed row '${row}' (name|reason|pattern)")
        endif()
        set(name "${CMAKE_MATCH_1}")
        if(path MATCHES "${CMAKE_MATCH_3}")
            set(${outVar} "${name}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${outVar} "" PARENT_SCOPE)
endfunction()
