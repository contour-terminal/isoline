# SPDX-License-Identifier: Apache-2.0
#
# Which core-cpp a build uses, where its parent project brings none (docs/design/external-core-cpp.md):
#
#   ISOLINE_CORE_CPP_SOURCE_DIR   a core-cpp source tree to build; it overrides the choice below
#   ISOLINE_CORE_CPP=auto         an installed core-cpp if it is suitable, else the pinned release
#   ISOLINE_CORE_CPP=system       an installed one, or a configure error; nothing is downloaded
#   ISOLINE_CORE_CPP=fetch        the pinned release (cmake/IsolineCoreCppPin.cmake)
#
# isoline_choose_core_cpp() decides, isoline_fetch_core_cpp() downloads, and cmake/IsolineDependencies.cmake acts on
# the outcome. An installed package is judged in a directory of its own (cmake/core-cpp-probe/): an imported target is
# visible beneath the directory that found it, so a package that is passed over leaves no core:: target behind to
# collide with the fetched copy's.

include_guard(GLOBAL)

include("${CMAKE_CURRENT_LIST_DIR}/IsolineCoreCppPin.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/IsolineDownload.cmake")

# The pinned release's vendoring archive: every file of core-cpp a build needs, and a MANIFEST of their digests.
set(ISOLINE_CORE_CPP_ARCHIVE "core-cpp-v${ISOLINE_CORE_CPP_VERSION}-vendor.tar.gz")
string(CONCAT ISOLINE_CORE_CPP_URL "https://github.com/contour-terminal/core-cpp/releases/download/"
                                   "v${ISOLINE_CORE_CPP_VERSION}/${ISOLINE_CORE_CPP_ARCHIVE}")

# The core:: targets Isoline's build files link: target|the option that links it, or `engine` for a target every
# build but ISOLINE_BINARY_ONLY links, or `always`. core-cpp-targets (tests/cmake/check-core-cpp-targets.cmake) holds
# the rows to the build files.
set(ISOLINE_CORE_CPP_TARGET_ROWS
    "core::base|always"
    "core::async|engine"
    "core::cli|engine"
    "core::fs|engine"
    "core::http|engine"
    "core::net|engine"
    "core::platform|engine"
    "core::text|engine"
    "core::net_tls|ISOLINE_WITH_TLS"
    "core::testing|ISOLINE_TESTING"
    "core::testing_dialogs|ISOLINE_TESTING")

## @brief Sets @p outVar to the core:: targets this configuration links (ISOLINE_CORE_CPP_TARGET_ROWS).
function(isoline_core_cpp_required_targets outVar)
    set(required "")
    foreach(row IN LISTS ISOLINE_CORE_CPP_TARGET_ROWS)
        string(REPLACE "|" ";" row "${row}")
        list(GET row 0 target)
        list(GET row 1 condition)
        if(condition STREQUAL "always")
            list(APPEND required "${target}")
        elseif(ISOLINE_BINARY_ONLY)
            continue()
        elseif(condition STREQUAL "engine" OR ${condition})
            list(APPEND required "${target}")
        endif()
    endforeach()
    set(${outVar} "${required}" PARENT_SCOPE)
endfunction()

## @brief Sets @p outVar to the path of the core/Config.hpp of the core-cpp whose core::base is a target here, or to ""
## if it has none: a header of its header set, or, for an installed core-cpp, a file of its include directories.
function(isoline_core_cpp_config_header outVar)
    set(${outVar} "" PARENT_SCOPE)
    get_target_property(base core::base ALIASED_TARGET)
    if(NOT base)
        set(base core::base)
    endif()
    get_target_property(headers ${base} HEADER_SET)
    foreach(header IN LISTS headers)
        if(header MATCHES "(^|/)core/Config[.]hpp$")
            set(${outVar} "${header}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    get_target_property(imported ${base} IMPORTED)
    get_target_property(directories ${base} INTERFACE_INCLUDE_DIRECTORIES)
    if(imported AND directories)
        foreach(directory IN LISTS directories)
            if(EXISTS "${directory}/core/Config.hpp")
                set(${outVar} "${directory}/core/Config.hpp" PARENT_SCOPE)
                return()
            endif()
        endforeach()
    endif()
endfunction()

## @brief Sets @p outVar to why the core-cpp package find_package() has just loaded in the calling directory does not
## suit this build, or to "" if it does.
function(isoline_core_cpp_unsuitable outVar)
    set(${outVar} "" PARENT_SCOPE)
    isoline_core_cpp_required_targets(required)
    foreach(target IN LISTS required)
        if(NOT TARGET ${target})
            set(${outVar} "it has no ${target}" PARENT_SCOPE)
            return()
        endif()
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "SHARED_LIBRARY")
            # It could be upgraded beneath an Isoline whose compiled-code cache would not notice.
            set(${outVar} "its ${target} is a shared library, and Isoline needs static ones" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    isoline_core_cpp_config_header(config)
    if(NOT core-cpp_MANIFEST OR NOT EXISTS "${core-cpp_MANIFEST}")
        set(${outVar} "it has no MANIFEST, which the build identity hashes" PARENT_SCOPE)
    elseif(config STREQUAL "")
        set(${outVar} "it has no core/Config.hpp, which the build identity hashes" PARENT_SCOPE)
    elseif(ISOLINE_C_API AND NOT ISOLINE_BINARY_ONLY AND NOT APPLE AND NOT WIN32
           AND NOT core-cpp_POSITION_INDEPENDENT_CODE)
        string(CONCAT reason "its libraries are not position-independent, which the C API's shared library needs "
                             "(ISOLINE_C_API)")
        set(${outVar} "${reason}" PARENT_SCOPE)
    endif()
endfunction()

## @brief Sets @p outVersion to the version of the installed core-cpp find_package() finds, or to "" if there is none,
## @p outDirectory to its package directory, and @p outReason to why it does not suit this build, or to "" if it does.
function(isoline_probe_core_cpp outVersion outDirectory outReason)
    add_subdirectory("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/core-cpp-probe" "${PROJECT_BINARY_DIR}/core-cpp-probe"
                     EXCLUDE_FROM_ALL)
    foreach(answer IN ITEMS Version Directory Reason)
        get_property(value GLOBAL PROPERTY ISOLINE_CORE_CPP_PROBE_${answer})
        set(${out${answer}} "${value}" PARENT_SCOPE)
    endforeach()
endfunction()

## @brief Decides which core-cpp this build uses, and stops the configure where the choice cannot be met.
## @param outChoice Receives `source` (ISOLINE_CORE_CPP_SOURCE_DIR), `installed` or `fetch`.
## @param outNote   Receives, for the status line of `fetch`, why nothing installed is used, or "".
function(isoline_choose_core_cpp outChoice outNote)
    set(${outNote} "" PARENT_SCOPE)
    set(modes auto system fetch)
    if(NOT ISOLINE_CORE_CPP IN_LIST modes)
        message(FATAL_ERROR "ISOLINE_CORE_CPP must be auto, system or fetch, not '${ISOLINE_CORE_CPP}'.")
    endif()
    if(ISOLINE_CORE_CPP_SOURCE_DIR)
        if(NOT EXISTS "${ISOLINE_CORE_CPP_SOURCE_DIR}/cmake/CoreCppModules.cmake")
            message(FATAL_ERROR "ISOLINE_CORE_CPP_SOURCE_DIR ('${ISOLINE_CORE_CPP_SOURCE_DIR}') is no core-cpp "
                                "source tree: it has no cmake/CoreCppModules.cmake.")
        endif()
        set(${outChoice} source PARENT_SCOPE)
        return()
    endif()

    # core-cpp has to be compiled with the instrumentation Isoline is (cmake/IsolinePedantic.cmake).
    set(instrumentation "")
    if(ISOLINE_SANITIZE)
        set(instrumentation "ISOLINE_SANITIZE=${ISOLINE_SANITIZE}")
    elseif(ISOLINE_FUZZING)
        set(instrumentation "ISOLINE_FUZZING")
    endif()
    if(instrumentation AND ISOLINE_CORE_CPP STREQUAL "system")
        message(FATAL_ERROR "ISOLINE_CORE_CPP=system does not go with ${instrumentation}: an installed core-cpp is "
                            "not instrumented. Use ISOLINE_CORE_CPP=fetch.")
    endif()
    set(${outChoice} fetch PARENT_SCOPE)
    if(ISOLINE_CORE_CPP STREQUAL "fetch")
        return()
    endif()
    if(instrumentation)
        set(${outNote} "${instrumentation} instruments core-cpp too" PARENT_SCOPE)
        return()
    endif()

    isoline_probe_core_cpp(version directory reason)
    if(version AND NOT reason)
        set(${outChoice} installed PARENT_SCOPE)
        return()
    endif()
    if(version)
        set(note "installed ${version} passed over: ${reason}")
    else()
        set(note "none installed")
    endif()
    if(ISOLINE_CORE_CPP STREQUAL "system")
        set(where "")
        if(directory)
            set(where " (${directory})")
        endif()
        message(FATAL_ERROR "ISOLINE_CORE_CPP=system found no suitable core-cpp: ${note}${where}. Install core-cpp "
                            "${ISOLINE_CORE_CPP_VERSION}, or a later patch release of it, as docs/building.md says.")
    endif()
    set(${outNote} "${note}" PARENT_SCOPE)
endfunction()

## @brief Sets @p outVar to the directory that keeps core-cpp's archive between build trees, or to "" for none: the
## environment variable ISOLINE_CORE_CPP_ARCHIVE_DIR (CI's, .github/actions/unicode-data), else CPM_SOURCE_CACHE.
function(isoline_core_cpp_archive_directory outVar)
    set(directory "")
    if(NOT "$ENV{ISOLINE_CORE_CPP_ARCHIVE_DIR}" STREQUAL "")
        set(directory "$ENV{ISOLINE_CORE_CPP_ARCHIVE_DIR}")
    elseif(CPM_SOURCE_CACHE)
        set(directory "${CPM_SOURCE_CACHE}/isoline-core-cpp")
    elseif(NOT "$ENV{CPM_SOURCE_CACHE}" STREQUAL "")
        set(directory "$ENV{CPM_SOURCE_CACHE}/isoline-core-cpp")
    endif()
    if(directory)
        get_filename_component(directory "${directory}" ABSOLUTE)
    endif()
    set(${outVar} "${directory}" PARENT_SCOPE)
endfunction()

## @brief Provides core-cpp's release archive @p version, with the digest @p sha256, as a source tree beneath
## @p root, and sets @p outVar to that tree.
##
## A tree unpacked before from an archive with that digest is used as it is, without the network. Otherwise the archive
## comes from @p cache, the directory that keeps archives between build trees ("" for none), or from @p url, and is
## then kept in @p cache. The unpacked tree has passed the check of its own MANIFEST, once.
function(isoline_fetch_core_cpp version sha256 url root cache outVar)
    set(name "core-cpp-v${version}")
    set(source "${root}/${name}")
    set(stamp "${root}/${name}.sha256")
    set(${outVar} "${source}" PARENT_SCOPE)
    if(EXISTS "${stamp}" AND IS_DIRECTORY "${source}")
        file(READ "${stamp}" unpacked)
        if(unpacked STREQUAL sha256)
            return()
        endif()
    endif()

    set(archive "${root}/${name}-vendor.tar.gz")
    set(kept "")
    if(cache)
        set(kept "${cache}/${name}-vendor.tar.gz")
    endif()
    set(isKept OFF)
    if(kept AND EXISTS "${kept}")
        file(SHA256 "${kept}" keptHash)
        if(keptHash STREQUAL sha256)
            set(isKept ON)
            file(MAKE_DIRECTORY "${root}")
            file(COPY_FILE "${kept}" "${archive}")
        endif()
    endif()
    if(NOT isKept)
        string(CONCAT hint
            "Install core-cpp ${version} (docs/building.md), or set CPM_SOURCE_CACHE to a directory that keeps the "
            "archive between build trees, or point ISOLINE_CORE_CPP_SOURCE_DIR at a core-cpp source tree.")
        isoline_download_with_retry("${url}" "${archive}" EXPECTED_HASH "SHA256=${sha256}" INACTIVITY_TIMEOUT 60
                                    NAME "core-cpp ${version}" HINT "${hint}")
        if(kept)
            # Beside its place and renamed, since another tree's configure may be reading it.
            string(RANDOM LENGTH 12 suffix)
            file(MAKE_DIRECTORY "${cache}")
            file(COPY_FILE "${archive}" "${kept}.${suffix}")
            file(RENAME "${kept}.${suffix}" "${kept}")
        endif()
    endif()

    # The stamp goes first and comes last, so that it never vouches for a tree that is not whole.
    set(unpacking "${root}/${name}.unpacking")
    file(REMOVE "${stamp}")
    file(REMOVE_RECURSE "${source}" "${unpacking}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${unpacking}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -DMODE=check "-DDEST=${unpacking}/${name}"
                            -P "${unpacking}/${name}/cmake/CoreCppVendor.cmake"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "[isoline] core-cpp ${version}'s archive does not match its own MANIFEST:\n${output}")
    endif()
    file(RENAME "${unpacking}/${name}" "${source}")
    file(REMOVE_RECURSE "${unpacking}")
    file(WRITE "${stamp}" "${sha256}")
endfunction()

## @brief isoline_fetch_core_cpp() for the pinned release, beneath this build tree.
function(isoline_fetch_pinned_core_cpp outVar)
    isoline_core_cpp_archive_directory(cache)
    isoline_fetch_core_cpp("${ISOLINE_CORE_CPP_VERSION}" "${ISOLINE_CORE_CPP_SHA256}" "${ISOLINE_CORE_CPP_URL}"
        "${PROJECT_BINARY_DIR}/_deps/isoline-core-cpp" "${cache}" source)
    set(${outVar} "${source}" PARENT_SCOPE)
endfunction()

# `cmake -DARCHIVE_DIR=<dir> -P cmake/IsolineCoreCpp.cmake` keeps the pinned archive in <dir>, for CI to cache before
# anything is configured.
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    isoline_download_with_retry("${ISOLINE_CORE_CPP_URL}" "${ARCHIVE_DIR}/${ISOLINE_CORE_CPP_ARCHIVE}"
        EXPECTED_HASH "SHA256=${ISOLINE_CORE_CPP_SHA256}" INACTIVITY_TIMEOUT 60
        NAME "core-cpp ${ISOLINE_CORE_CPP_VERSION}")
endif()
