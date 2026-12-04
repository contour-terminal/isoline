# SPDX-License-Identifier: Apache-2.0
#
# identity-headers-std-only (P8 D1, label lint): isoline_identity's headers are standard-library only, and their
# include closure is the library's own header set. Each root header is compiled alone, with nothing but
# src/ on the include path, and the compiler lists every header it reads (-H, or /showIncludes for an MSVC
# frontend). The check fails when
#   - a header it reads under src/ is no member of the set (the identity's closure reached the engine);
#   - a header it reads lies in the project but outside src/ (vendored code such as core-cpp);
#   - a member of the set the closure reaches names, in an #include, anything but an isoline/ header or a
#     standard-library one (ISOLINE_BUILD_IDENTITY_SYSTEM_HEADERS' standard-library row): a system header such
#     as <unistd.h> resolves on the toolchain's path, so the textual check is what catches it.
#
#   cmake -DCOMPILER=<c++> -DFRONTEND=<GNU|MSVC> -DSOURCE_ROOT=<repository> -DHEADER_SET=<file>
#         [-DROOTS=<header>] [-DINCLUDE_ROOT=<directory>] -P IdentityHeaders_test.cmake
#
# HEADER_SET is a file of absolute paths, one per line: the library's header set. ROOT is an absolute path,
# compiled alone; every member of the set by default. INCLUDE_ROOT is the directory on the include path, src/
# by default.

foreach(variable IN ITEMS COMPILER FRONTEND SOURCE_ROOT HEADER_SET)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "IdentityHeaders_test.cmake: ${variable} is not set")
    endif()
endforeach()
if(NOT DEFINED INCLUDE_ROOT)
    set(INCLUDE_ROOT "${SOURCE_ROOT}/src")
endif()
include("${SOURCE_ROOT}/cmake/BuildIdentityExclusions.cmake")

file(STRINGS "${HEADER_SET}" members)
set(normalized "")
foreach(member IN LISTS members)
    file(REAL_PATH "${member}" member)
    list(APPEND normalized "${member}")
endforeach()
set(members ${normalized})
if(NOT DEFINED ROOTS)
    set(ROOTS ${members})
endif()
file(REAL_PATH "${SOURCE_ROOT}" sourceRoot)
file(REAL_PATH "${INCLUDE_ROOT}" includeRoot)

set(findings "")
set(reached "")
foreach(root IN LISTS ROOTS)
    file(REAL_PATH "${root}" root)
    if(FRONTEND STREQUAL "MSVC")
        execute_process(COMMAND "${COMPILER}" /nologo /std:c++latest /EHsc /Zs /showIncludes /TP "/I${includeRoot}"
                                "${root}"
                        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
        string(APPEND output "\n${errors}")
        set(linePattern "^Note: including file: *(.+)$")
    else()
        execute_process(COMMAND "${COMPILER}" -std=c++23 -fsyntax-only -H -x c++ -Wno-pragma-once-outside-header
                                "-I${includeRoot}" "${root}"
                        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
        string(APPEND output "\n${errors}")
        set(linePattern "^\\.+ (.+)$")
    endif()
    if(NOT status EQUAL 0)
        list(APPEND findings "${root} does not compile alone with only ${includeRoot} on the include path:\n${output}")
        continue()
    endif()
    list(APPEND reached "${root}")
    string(REPLACE "\r" "" output "${output}")
    string(REPLACE "\n" ";" lines "${output}")
    foreach(line IN LISTS lines)
        if(NOT line MATCHES "${linePattern}")
            continue()
        endif()
        string(STRIP "${CMAKE_MATCH_1}" included)
        file(REAL_PATH "${included}" included)
        cmake_path(IS_PREFIX includeRoot "${included}" NORMALIZE isUnderIncludeRoot)
        cmake_path(IS_PREFIX sourceRoot "${included}" NORMALIZE isUnderSourceRoot)
        if(isUnderIncludeRoot OR isUnderSourceRoot)
            list(APPEND reached "${included}")
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES reached)

foreach(file IN LISTS reached)
    cmake_path(IS_PREFIX includeRoot "${file}" NORMALIZE isUnderIncludeRoot)
    if(file IN_LIST members)
        # A member: its own includes are checked below.
    elseif(isUnderIncludeRoot)
        list(APPEND findings "${file} is read, and is not in isoline_identity's header set")
    else()
        list(APPEND findings "${file} is read, and lies in the project outside ${includeRoot}: not standard-library")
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
message(STATUS "identity-headers-std-only: ${count} headers, every one standard-library only and in the set")
