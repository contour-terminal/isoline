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
#   cmake -DINPUTS=<inputs.txt> -DOWNED=<owned.txt> -DSOURCE_ROOT=<isoline's source tree>
#         -P check-complete.cmake

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS INPUTS OWNED SOURCE_ROOT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "check-complete.cmake: -D${variable}=... is required")
    endif()
endforeach()
foreach(file IN ITEMS "${INPUTS}" "${OWNED}")
    if(NOT EXISTS "${file}")
        message(FATAL_ERROR "check-complete.cmake: ${file} does not exist; build the tree first")
    endif()
endforeach()

include("${SOURCE_ROOT}/cmake/BuildIdentityExclusions.cmake")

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

list(LENGTH scanned scannedCount)
list(LENGTH hashed hashedCount)
message(STATUS "${scannedCount} files under src/isoline/, ${hashedCount} hashed")
if(failures)
    list(JOIN failures "\n  " text)
    message(FATAL_ERROR "build-identity-complete:\n  ${text}\n"
                        "List the file with the target that compiles or includes it, or add a row to "
                        "cmake/BuildIdentityExclusions.cmake saying why it cannot change what the engine compiles.")
endif()
