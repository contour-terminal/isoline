# SPDX-License-Identifier: Apache-2.0
#
# build-identity-complete (D3 of the AOT cache plan): every file under src/isoline/ is accounted for by the
# build identity. A file is
#   - hashed: in INPUTS, the text the hash read (cmake/IsolineBuildIdentityHash.cmake), or
#   - left out by a row of cmake/BuildIdentityExclusions.cmake, or
#   - owned by a target outside the engine's link closure, or another platform's alternative to a source
#     of the engine: in OWNED, which isoline_build_identity() writes, or
#   - in a directory whose nearest target-defining enclosing directory defines no target of the engine
#     (a private header of the text format), which OWNED names too.
# Any other file is an orphan: a header the engine includes but no header set lists, say, whose edits
# would not change the identity. The orphans are printed, and fail the test; so does an exclusion row
# that matches no file, which is stale or misspelt.
#
# The target lists are checked against what the hashed files include, too: every `#include "..."` and
# `#include <...>` of every hashed file is resolved as the compiler would, against the including file's
# directory (quoted only) and then the engine's include directories (INCLUDE_DIRECTORIES, one per line).
# A file it reaches under src/isoline/ or the binary tree must be hashed, a generated header (the output
# of a configured `.in` template, a `binary:` row) as much as a source; one in a vendored dependency's
# tree, or in the one the build unpacked core-cpp into, is core-cpp's, which its MANIFEST covers. A quoted include that resolves nowhere fails, and so
# does an angle one unless a row of ISOLINE_BUILD_IDENTITY_SYSTEM_HEADERS names it a toolchain header: the
# lint cannot see what it reaches. So does an include whose operand is neither <...> nor "..."
# (`#include ISOLINE_HEADER(x)`), which only the preprocessor could resolve.
#
#   cmake -DINPUTS=<inputs.txt> -DOWNED=<owned.txt> -DINCLUDE_DIRECTORIES=<include-directories.txt>
#         -DSOURCE_ROOT=<isoline's source tree> -DBINARY_ROOT=<its build tree> -P check-complete.cmake

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS INPUTS OWNED INCLUDE_DIRECTORIES SOURCE_ROOT BINARY_ROOT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "check-complete.cmake: -D${variable}=... is required")
    endif()
endforeach()
foreach(file IN ITEMS "${INPUTS}" "${OWNED}" "${INCLUDE_DIRECTORIES}")
    if(NOT EXISTS "${file}")
        message(FATAL_ERROR "check-complete.cmake: ${file} does not exist; build the tree first")
    endif()
endforeach()

# The rows of this tree, beside the script: a fixture project's source root holds none of its own.
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/BuildIdentityExclusions.cmake")

# Every name the hash read: `<path>\t<digest>` lines, then the settings.
set(hashed "")
file(STRINGS "${INPUTS}" inputLines)
foreach(line IN LISTS inputLines)
    if(line MATCHES "^([^\t]+)\t[0-9a-f]+$")
        list(APPEND hashed "${CMAKE_MATCH_1}")
    endif()
endforeach()

# The files other targets own, and the directories that define targets: `file <path>` and
# `directory engine|other <path>` lines.
set(owned "")
set(alternatives "")
set(ownerDirectories "")
file(STRINGS "${OWNED}" ownedLines)
foreach(line IN LISTS ownedLines)
    if(line MATCHES "^file (.+)$")
        set(path "${CMAKE_MATCH_1}")
        cmake_path(IS_PREFIX SOURCE_ROOT "${path}" NORMALIZE isUnderSourceRoot)
        if(isUnderSourceRoot)
            cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${SOURCE_ROOT}" OUTPUT_VARIABLE relative)
            list(APPEND owned "${relative}")
        endif()
    elseif(line MATCHES "^alternative (.+)$")
        # Another platform's source of the engine, which this host does not hash: read textually below.
        cmake_path(RELATIVE_PATH CMAKE_MATCH_1 BASE_DIRECTORY "${SOURCE_ROOT}" OUTPUT_VARIABLE relative)
        list(APPEND alternatives "${relative}")
    elseif(line MATCHES "^directory (engine|other) (.+)$")
        set(kind "${CMAKE_MATCH_1}")
        cmake_path(RELATIVE_PATH CMAKE_MATCH_2 BASE_DIRECTORY "${SOURCE_ROOT}" OUTPUT_VARIABLE relative)
        list(APPEND ownerDirectories "${relative}")
        set(kindOf_${relative} "${kind}")
    elseif(NOT line STREQUAL "")
        message(FATAL_ERROR "check-complete.cmake: ${OWNED}: malformed line '${line}'")
    endif()
endforeach()

## @brief Sets @p outVar to `engine` or `other`, the kind of the nearest directory that defines targets and
## encloses @p file, or to "" if none does.
function(ownerKindOf file outVar)
    set(nearest "")
    foreach(directory IN LISTS ownerDirectories)
        string(LENGTH "${directory}" length)
        string(LENGTH "${nearest}" nearestLength)
        string(FIND "${file}" "${directory}/" position)
        if(position EQUAL 0 AND length GREATER nearestLength)
            set(nearest "${directory}")
        endif()
    endforeach()
    if(nearest STREQUAL "")
        set(${outVar} "" PARENT_SCOPE)
    else()
        set(${outVar} "${kindOf_${nearest}}" PARENT_SCOPE)
    endif()
endfunction()

set(usedRows "")
set(orphans "")
file(GLOB_RECURSE scanned LIST_DIRECTORIES false RELATIVE "${SOURCE_ROOT}" "${SOURCE_ROOT}/src/isoline/*")
list(SORT scanned)
foreach(file IN LISTS scanned)
    if(file IN_LIST hashed)
        continue()
    endif()
    isoline_build_identity_exclusion_of("${file}" exclusion)
    if(NOT exclusion STREQUAL "")
        list(APPEND usedRows "${exclusion}")
        continue()
    endif()
    if(file IN_LIST owned)
        continue()
    endif()
    # A file no target lists, in a directory none of whose targets is the engine's: a private header of
    # the text format, say.
    ownerKindOf("${file}" ownerKind)
    if(ownerKind STREQUAL "other")
        continue()
    endif()
    list(APPEND orphans "${file}")
endforeach()

## @brief Sets @p outVar to the name the hash gives @p path (`binary:<relative>` under the binary root, which
## may lie inside the source root, else relative to the source root), or to "" outside both.
function(nameOf path outVar)
    cmake_path(IS_PREFIX BINARY_ROOT "${path}" NORMALIZE isUnderBinaryRoot)
    cmake_path(IS_PREFIX SOURCE_ROOT "${path}" NORMALIZE isUnderSourceRoot)
    if(isUnderBinaryRoot)
        cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${BINARY_ROOT}" OUTPUT_VARIABLE relative)
        set(${outVar} "binary:${relative}" PARENT_SCOPE)
    elseif(isUnderSourceRoot)
        cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${SOURCE_ROOT}" OUTPUT_VARIABLE relative)
        set(${outVar} "${relative}" PARENT_SCOPE)
    else()
        set(${outVar} "" PARENT_SCOPE)
    endif()
endfunction()

file(STRINGS "${INCLUDE_DIRECTORIES}" includeDirectories)
list(REMOVE_ITEM includeDirectories "")
list(REMOVE_DUPLICATES includeDirectories)

# The include closure: each hashed file's includes, resolved; a resolved file in the engine's trees must be
# hashed itself, which makes the check transitive.
set(includeFailures "")
foreach(name IN LISTS hashed)
    if(name MATCHES "^binary:(.+)$")
        set(path "${BINARY_ROOT}/${CMAKE_MATCH_1}")
    elseif(name MATCHES ":")
        # An input from outside the trees (core-cpp's MANIFEST), which includes nothing.
        continue()
    else()
        set(path "${SOURCE_ROOT}/${name}")
    endif()
    file(STRINGS "${path}" includeLines REGEX "^[ \t]*#[ \t]*include([ \t]|[<\"])")
    cmake_path(GET path PARENT_PATH includingDirectory)
    foreach(line IN LISTS includeLines)
        if(NOT line MATCHES "^[ \t]*#[ \t]*include[ \t]*([<\"])([^>\"]+)[>\"]")
            string(STRIP "${line}" line)
            list(APPEND includeFailures "${name}: unresolvable include '${line}': its operand is neither <...> nor \"...\"")
            continue()
        endif()
        set(delimiter "${CMAKE_MATCH_1}")
        set(included "${CMAKE_MATCH_2}")
        set(candidates ${includeDirectories})
        if(delimiter STREQUAL "\"")
            list(PREPEND candidates "${includingDirectory}")
        endif()
        set(resolved "")
        foreach(candidate IN LISTS candidates)
            if(EXISTS "${candidate}/${included}" AND NOT IS_DIRECTORY "${candidate}/${included}")
                cmake_path(SET resolved NORMALIZE "${candidate}/${included}")
                break()
            endif()
        endforeach()
        if(resolved STREQUAL "")
            set(systemHeader "")
            if(delimiter STREQUAL "<")
                isoline_build_identity_system_header_of("${included}" systemHeader)
            endif()
            if(systemHeader STREQUAL "")
                list(APPEND includeFailures
                     "${name} includes ${included}, which resolves nowhere and no system-header row names")
            endif()
            continue()
        endif()
        nameOf("${resolved}" resolvedName)
        if(resolvedName STREQUAL "" OR resolvedName MATCHES "^binary:(vendor|_deps/isoline-core-cpp)/")
            continue()
        endif()
        if(NOT resolvedName MATCHES "^(src/isoline/|binary:)")
            continue()
        endif()
        if(NOT resolvedName IN_LIST hashed)
            list(APPEND includeFailures "${name} includes ${resolvedName}, which is not hashed")
        endif()
    endforeach()
endforeach()

# The same for the alternatives of other platforms, which no host but theirs hashes: a macOS or FreeBSD or
# Windows source's angle include that resolves nowhere needs its system-header row too, or the lint passes
# here and fails on that host (what Linux, wine and qemu runs alone would never show). Read textually,
# unresolved angle includes only; their quoted and in-tree ones are the selecting host's to check.
foreach(name IN LISTS alternatives)
    file(STRINGS "${SOURCE_ROOT}/${name}" includeLines REGEX "^[ \t]*#[ \t]*include[ \t]*<[^>]+>")
    foreach(line IN LISTS includeLines)
        string(REGEX REPLACE "^[ \t]*#[ \t]*include[ \t]*<([^>]+)>.*$" "\\1" included "${line}")
        set(found FALSE)
        foreach(candidate IN LISTS includeDirectories)
            if(EXISTS "${candidate}/${included}" AND NOT IS_DIRECTORY "${candidate}/${included}")
                set(found TRUE)
                break()
            endif()
        endforeach()
        if(found)
            continue()
        endif()
        isoline_build_identity_system_header_of("${included}" systemHeader)
        if(systemHeader STREQUAL "")
            list(APPEND includeFailures
                 "${name} (another platform's alternative) includes ${included}, which resolves nowhere and no system-header row names")
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES includeFailures)

set(failures "")
foreach(row IN LISTS ISOLINE_BUILD_IDENTITY_EXCLUSIONS)
    string(REGEX REPLACE "[|].*$" "" name "${row}")
    if(NOT name IN_LIST usedRows)
        list(APPEND failures "the exclusion row '${name}' matches no file under src/isoline/: stale or misspelt")
    endif()
endforeach()
foreach(orphan IN LISTS orphans)
    list(APPEND failures "${orphan}: neither hashed, nor owned by a target outside the engine, nor excluded by a row")
endforeach()
list(APPEND failures ${includeFailures})

list(LENGTH scanned scannedCount)
list(LENGTH hashed hashedCount)
message(STATUS "${scannedCount} files under src/isoline/, ${hashedCount} hashed")
if(failures)
    list(JOIN failures "\n  " text)
    message(FATAL_ERROR "build-identity-complete:\n  ${text}\n"
                        "List the file with the target that compiles or includes it (a header in its header set, "
                        "a private one as a source), or add a row to cmake/BuildIdentityExclusions.cmake saying "
                        "why it cannot change what the engine compiles.")
endif()
