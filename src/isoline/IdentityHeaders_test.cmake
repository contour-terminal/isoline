# SPDX-License-Identifier: Apache-2.0
#
# identity-headers-std-only (P8 D1, label lint): isoline_identity's headers are standard-library only, and the
# include closure of its headers and of its sources is the library's own header set. Each root header, and each
# source, is compiled alone, with nothing but the include roots (src/ and the identity's generated directory) on
# the include path, and the compiler lists every header it reads (-H, or /showIncludes for an MSVC frontend).
# The check fails when
#   - a header it reads under an include root is no member of the set (the identity's closure reached the
#     engine), whether a header or a source reads it;
#   - a header it reads lies in the project but outside src/ (vendored code such as core-cpp);
#   - a member of the set the closure reaches names, in an #include, anything but an isoline/ header or a
#     standard-library one (ISOLINE_BUILD_IDENTITY_SYSTEM_HEADERS' standard-library row): a system header such
#     as <unistd.h> resolves on the toolchain's path, so the textual check is what catches it.
#
#   cmake -DCOMPILER=<c++> -DFRONTEND=<GNU|MSVC> -DSOURCE_ROOT=<repository> -DHEADER_SET=<file>
#         [-DSOURCE_SET=<file>] [-DSOURCE_INCLUDES=<file>] [-DSOURCE_FLAGS=<file>]
#         [-DSOURCE_SEAMS=<file>] [-DROOTS=<header>]
#         [-DINCLUDE_ROOTS=<file>] -P IdentityHeaders_test.cmake
#
# HEADER_SET is a file of absolute paths, one per line: the library's header set. SOURCE_SET is one too: the
# library's sources, each compiled alone like a root header; what they read is held to the set, but their own
# includes are not (a probe names the operating system's headers). ROOTS is an absolute path, compiled alone;
# every member of the set and every source by default. SOURCE_INCLUDES is a file of the further directories a
# source is compiled with, one per line (the contracts seam's, core-cpp's), SOURCE_FLAGS one of the further
# options of a GNU-style compile, one per line (the standard and the native language features the library
# compiles with, which the contracts seam's header needs), and SOURCE_SEAMS one of the files
# a source may read although they are no member of the set (the contracts seam's headers, which no header of
# the set includes). Whatever a source reads outside the include roots is not held. INCLUDE_ROOTS is a file of the directories on
# the include path, one per line: src/ by default.

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS COMPILER FRONTEND SOURCE_ROOT HEADER_SET)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "IdentityHeaders_test.cmake: ${variable} is not set")
    endif()
endforeach()
set(includeRoots "")
if(DEFINED INCLUDE_ROOTS)
    file(STRINGS "${INCLUDE_ROOTS}" includeRootLines)
else()
    set(includeRootLines "${SOURCE_ROOT}/src")
endif()
foreach(includeRoot IN LISTS includeRootLines)
    file(REAL_PATH "${includeRoot}" includeRoot)
    list(APPEND includeRoots "${includeRoot}")
endforeach()

## @brief Sets @p outVar to TRUE if @p path lies under one of the include roots.
function(isUnderAnIncludeRoot path outVar)
    foreach(includeRoot IN LISTS includeRoots)
        cmake_path(IS_PREFIX includeRoot "${path}" NORMALIZE isUnder)
        if(isUnder)
            set(${outVar} TRUE PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${outVar} FALSE PARENT_SCOPE)
endfunction()
include("${SOURCE_ROOT}/cmake/BuildIdentityExclusions.cmake")

file(STRINGS "${HEADER_SET}" members)
set(normalized "")
foreach(member IN LISTS members)
    file(REAL_PATH "${member}" member)
    list(APPEND normalized "${member}")
endforeach()
set(members ${normalized})
set(sources "")
if(DEFINED SOURCE_SET)
    file(STRINGS "${SOURCE_SET}" sourceLines)
    foreach(source IN LISTS sourceLines)
        file(REAL_PATH "${source}" source)
        list(APPEND sources "${source}")
    endforeach()
endif()
if(NOT DEFINED ROOTS)
    set(ROOTS ${members} ${sources})
endif()
file(REAL_PATH "${SOURCE_ROOT}" sourceRoot)
set(sourceIncludeFlags "")
if(DEFINED SOURCE_INCLUDES)
    file(STRINGS "${SOURCE_INCLUDES}" sourceIncludeLines)
    foreach(sourceInclude IN LISTS sourceIncludeLines)
        list(APPEND sourceIncludeFlags "${sourceInclude}")
    endforeach()
endif()
set(sourceCompileFlags "")
if(DEFINED SOURCE_FLAGS)
    file(STRINGS "${SOURCE_FLAGS}" sourceCompileFlags)
endif()
set(seams "")
if(DEFINED SOURCE_SEAMS)
    file(STRINGS "${SOURCE_SEAMS}" seamLines)
    foreach(seam IN LISTS seamLines)
        file(REAL_PATH "${seam}" seam)
        list(APPEND seams "${seam}")
    endforeach()
endif()
set(msvcIncludeFlags "")
set(gnuIncludeFlags "")
foreach(includeRoot IN LISTS includeRoots)
    list(APPEND msvcIncludeFlags "/I${includeRoot}")
    list(APPEND gnuIncludeFlags "-I${includeRoot}")
endforeach()

set(findings "")
set(reached "")
foreach(root IN LISTS ROOTS)
    file(REAL_PATH "${root}" root)
    set(rootIsSource FALSE)
    if(root IN_LIST sources)
        set(rootIsSource TRUE)
    endif()
    set(msvcFlags ${msvcIncludeFlags})
    set(gnuFlags ${gnuIncludeFlags})
    if(rootIsSource)
        foreach(sourceInclude IN LISTS sourceIncludeFlags)
            list(APPEND msvcFlags "/I${sourceInclude}")
            list(APPEND gnuFlags "-I${sourceInclude}")
        endforeach()
        list(APPEND gnuFlags ${sourceCompileFlags})
    endif()
    if(FRONTEND STREQUAL "MSVC")
        execute_process(COMMAND "${COMPILER}" /nologo /std:c++latest /EHsc /Zs /showIncludes /TP ${msvcFlags}
                                "${root}"
                        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
        string(APPEND output "\n${errors}")
        set(linePattern "^Note: including file: *(.+)$")
    else()
        execute_process(COMMAND "${COMPILER}" -std=c++23 -fsyntax-only -H -x c++ -Wno-pragma-once-outside-header
                                ${gnuFlags} "${root}"
                        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
        string(APPEND output "\n${errors}")
        set(linePattern "^\\.+ (.+)$")
    endif()
    if(NOT status EQUAL 0)
        list(APPEND findings "${root} does not compile alone with only ${includeRoots} on the include path:\n${output}")
        continue()
    endif()
    if(NOT root IN_LIST sources)
        list(APPEND reached "${root}")
    endif()
    string(REPLACE "\r" "" output "${output}")
    string(REPLACE "\n" ";" lines "${output}")
    foreach(line IN LISTS lines)
        if(NOT line MATCHES "${linePattern}")
            continue()
        endif()
        string(STRIP "${CMAKE_MATCH_1}" included)
        file(REAL_PATH "${included}" included)
        isUnderAnIncludeRoot("${included}" isUnderIncludeRoot)
        cmake_path(IS_PREFIX sourceRoot "${included}" NORMALIZE isUnderSourceRoot)
        if(rootIsSource)
            # What a source reads is held to the set where it lies under an include root; its seam and what is
            # outside the roots (core-cpp, the system's) are its own business.
            if(isUnderIncludeRoot AND NOT included IN_LIST seams)
                list(APPEND reached "${included}")
            endif()
        elseif(isUnderIncludeRoot OR isUnderSourceRoot)
            list(APPEND reached "${included}")
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES reached)

foreach(file IN LISTS reached)
    isUnderAnIncludeRoot("${file}" isUnderIncludeRoot)
    if(file IN_LIST members)
        # A member: its own includes are checked below.
    elseif(isUnderIncludeRoot)
        list(APPEND findings "${file} is read, and is not in isoline_identity's header set")
    else()
        list(APPEND findings "${file} is read, and lies in the project outside ${includeRoots}: not standard-library")
        continue()
    endif()
    # The textual check: every #include of the file names an isoline/ header or a standard-library one.
    file(STRINGS "${file}" directives REGEX "^[ \t]*#[ \t]*include")
    foreach(directive IN LISTS directives)
        if(directive MATCHES "#[ \t]*include[ \t]*<([^>]+)>")
            set(operand "${CMAKE_MATCH_1}")
            if(operand MATCHES "^isoline/")
                continue()
            endif()
            isoline_build_identity_system_header_of("${operand}" kind)
            if(kind STREQUAL "standard-library")
                continue()
            endif()
        endif()
        list(APPEND findings "${file}: '${directive}' names a non-standard header")
    endforeach()
endforeach()

if(findings)
    list(JOIN findings "\n  " report)
    message(FATAL_ERROR "identity-headers-std-only: isoline_identity's headers leave the standard library:\n  "
                        "${report}")
endif()
list(LENGTH reached count)
list(LENGTH sources sourceCount)
message(STATUS "identity-headers-std-only: ${count} headers, every one standard-library only and in the set, "
               "${sourceCount} sources reading the set alone")
