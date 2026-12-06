# SPDX-License-Identifier: Apache-2.0
#
# build-identity-configured: what isoline_build_identity() handed the hash (cmake/IsolineBuildIdentity.cmake)
# is what the build is, read from the files the build wrote rather than from the function's own lists:
#   - INPUTS, the text the hash read, holds `setting config=<CONFIG>` (the configuration this test runs
#     for), at least one `setting option:` row, the compiler and the standard library;
#   - every input of REQUIRED_INPUTS (core-cpp:MANIFEST, core-cpp:Config.hpp where core-cpp is in the
#     identity) is hashed, and every row of REQUIRED_SETTINGS (exact `setting ...` lines) is there;
#   - every generated header under GENERATED_DIRECTORIES is hashed, as a `binary:` row;
#   - where NINJA is given, every file of MANIFEST is an input of the hash's STAMP as Ninja sees it
#     (`ninja -t inputs`), so that editing one reruns the hash.
#
#   cmake -DINPUTS=<inputs.txt> -DMANIFEST=<manifest.txt> -DCONFIG=<configuration>
#         -DBINARY_ROOT=<build tree> -DGENERATED_DIRECTORIES=<dir>[;<dir>...]
#         [-DREQUIRED_INPUTS=<name>[;<name>...]] [-DREQUIRED_SETTINGS=<line>[;<line>...]]
#         [-DNINJA=<ninja> -DNINJA_FILE=<build.ninja> -DSTAMP=<hash.stamp>] -P check-configured.cmake

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS INPUTS MANIFEST CONFIG BINARY_ROOT GENERATED_DIRECTORIES)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "check-configured.cmake: -D${variable}=... is required")
    endif()
endforeach()
foreach(file IN ITEMS "${INPUTS}" "${MANIFEST}")
    if(NOT EXISTS "${file}")
        message(FATAL_ERROR "check-configured.cmake: ${file} does not exist; build the tree first")
    endif()
endforeach()

file(STRINGS "${INPUTS}" inputLines)
set(failures "")

# The settings: name|regular expression its row must match, at least once.
set(requiredRows
    "the configuration|^setting config=${CONFIG}$"
    "an option|^setting option:ISOLINE_[A-Z0-9_]+="
    "the compiler|^setting compiler-id=."
    "the standard library|^setting standard-library=.")
foreach(row IN LISTS requiredRows)
    string(REGEX MATCH "^([^|]+)[|](.+)$" ignored "${row}")
    set(what "${CMAKE_MATCH_1}")
    set(pattern "${CMAKE_MATCH_2}")
    set(found OFF)
    foreach(line IN LISTS inputLines)
        if(line MATCHES "${pattern}")
            set(found ON)
            break()
        endif()
    endforeach()
    if(NOT found)
        list(APPEND failures "no row names ${what} (${pattern})")
    endif()
endforeach()

# The inputs from outside the trees, each a `<name>\t<digest>` row, and the settings, each a line exactly.
foreach(input IN LISTS REQUIRED_INPUTS)
    set(found OFF)
    foreach(line IN LISTS inputLines)
        if(line MATCHES "^([^\t]+)\t[0-9a-f]+$" AND CMAKE_MATCH_1 STREQUAL input)
            set(found ON)
            break()
        endif()
    endforeach()
    if(NOT found)
        list(APPEND failures "the input ${input} is not hashed")
    endif()
endforeach()
foreach(setting IN LISTS REQUIRED_SETTINGS)
    if(NOT setting IN_LIST inputLines)
        list(APPEND failures "no row reads '${setting}'")
    endif()
endforeach()

# The generated headers, each a binary: row.
foreach(directory IN LISTS GENERATED_DIRECTORIES)
    file(GLOB_RECURSE generated LIST_DIRECTORIES false "${directory}/*")
    foreach(header IN LISTS generated)
        cmake_path(RELATIVE_PATH header BASE_DIRECTORY "${BINARY_ROOT}" OUTPUT_VARIABLE relative)
        set(found OFF)
        foreach(line IN LISTS inputLines)
            if(line MATCHES "^binary:([^\t]+)\t" AND CMAKE_MATCH_1 STREQUAL relative)
                set(found ON)
                break()
            endif()
        endforeach()
        if(NOT found)
            list(APPEND failures "the generated header binary:${relative} is not hashed")
        endif()
    endforeach()
endforeach()

# The hash command's dependencies, as the generator wrote them.
if(DEFINED NINJA)
    cmake_path(RELATIVE_PATH STAMP BASE_DIRECTORY "${BINARY_ROOT}" OUTPUT_VARIABLE stampTarget)
    execute_process(COMMAND "${NINJA}" -C "${BINARY_ROOT}" -f "${NINJA_FILE}" -t inputs "${stampTarget}"
                    RESULT_VARIABLE result OUTPUT_VARIABLE ninjaOutput ERROR_VARIABLE ninjaErrors)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "check-configured.cmake: ninja -t inputs ${stampTarget} failed:\n${ninjaErrors}")
    endif()
    string(REPLACE "\n" ";" ninjaInputs "${ninjaOutput}")
    set(dependencies "")
    foreach(input IN LISTS ninjaInputs)
        if(input STREQUAL "")
            continue()
        endif()
        cmake_path(ABSOLUTE_PATH input BASE_DIRECTORY "${BINARY_ROOT}" NORMALIZE)
        list(APPEND dependencies "${input}")
    endforeach()
    # -t inputs leaves out a file that is the output of a phony edge: one CMake lists as a configure
    # dependency (CMAKE_CONFIGURE_DEPENDS, the interpreter's probe files). The edge's own inputs, which
    # -t query lists, hold it, and editing it reruns the hash all the same.
    execute_process(COMMAND "${NINJA}" -C "${BINARY_ROOT}" -f "${NINJA_FILE}" -t query "${stampTarget}"
                    RESULT_VARIABLE result OUTPUT_VARIABLE queryOutput ERROR_VARIABLE queryErrors)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "check-configured.cmake: ninja -t query ${stampTarget} failed:\n${queryErrors}")
    endif()
    string(REPLACE "\n" ";" queryLines "${queryOutput}")
    set(section "")
    foreach(line IN LISTS queryLines)
        if(line MATCHES "^  ([a-z]+):")
            set(section "${CMAKE_MATCH_1}")
        elseif(section STREQUAL "input" AND line MATCHES "^    (\\| )?([^|].*)$")
            set(input "${CMAKE_MATCH_2}")
            cmake_path(ABSOLUTE_PATH input BASE_DIRECTORY "${BINARY_ROOT}" NORMALIZE)
            list(APPEND dependencies "${input}")
        endif()
    endforeach()
    file(STRINGS "${MANIFEST}" manifestLines)
    foreach(line IN LISTS manifestLines)
        # if() evaluates both sides of an OR, and a failed MATCHES clears CMAKE_MATCH_1: one regex.
        if(line MATCHES "^(file|input [^ ]+) (.+)$")
            cmake_path(SET listed NORMALIZE "${CMAKE_MATCH_2}")
            if(NOT listed IN_LIST dependencies)
                list(APPEND failures "${listed} is hashed but no dependency of the hash: editing it would not rerun it")
            endif()
        endif()
    endforeach()
endif()

if(failures)
    list(JOIN failures "\n  " text)
    message(FATAL_ERROR "build-identity-configured:\n  ${text}")
endif()
message(STATUS "build-identity-configured: ${INPUTS} names the configuration ${CONFIG}")
