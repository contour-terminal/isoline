# SPDX-License-Identifier: Apache-2.0
#
# Isoline's dependencies: core-cpp, and Catch2 for the tests.
#
# core-cpp is the parent project's when it already defines it (Contour's vendored copy), otherwise what
# cmake/IsolineCoreCpp.cmake chooses: a source tree named by ISOLINE_CORE_CPP_SOURCE_DIR, an installed package, or
# the pinned release, fetched. The rest of the build reads:
#
#   ISOLINE_CORE_CPP_FROM_SOURCE           whether this build compiles core-cpp for itself, so that its sanitizers
#                                          instrument it (cmake/IsolinePedantic.cmake); a parent's is the parent's
#   ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR   core-cpp's source tree, this build's or its parent's, or "" for an
#                                          installed core-cpp
#   ISOLINE_CORE_CPP_INCLUDE_DIRECTORIES   where core-cpp's headers are, the generated core/Config.hpp's included
#   ISOLINE_CORE_CPP_IDENTITY_INPUTS       what the build identity hashes of it

include_guard(GLOBAL)

include(IsolineDownload)
include(IsolineCoreCpp)

set(ISOLINE_CORE_CPP_FROM_SOURCE OFF)
set(ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR "")
set(ISOLINE_CORE_CPP_MANIFEST "")
if(TARGET core::base)
    set(_isolineCoreCppChoice parent)
    message(STATUS "[isoline] core-cpp: from the parent project")
    get_target_property(_isolineCoreBaseIsImported core::base IMPORTED)
    if(_isolineCoreBaseIsImported)
        # The parent's find_package(core-cpp), which set this.
        set(ISOLINE_CORE_CPP_MANIFEST "${core-cpp_MANIFEST}")
    else()
        # A parent's copy is vendored verbatim (Contour's is): its MANIFEST is beside src/, two directories above
        # core::base's.
        get_target_property(_isolineCoreBaseDirectory core::base SOURCE_DIR)
        cmake_path(SET ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR NORMALIZE "${_isolineCoreBaseDirectory}/../..")
        cmake_path(SET ISOLINE_CORE_CPP_MANIFEST NORMALIZE "${_isolineCoreBaseDirectory}/../../MANIFEST")
    endif()
else()
    isoline_choose_core_cpp(_isolineCoreCppChoice _isolineCoreCppNote)
endif()

if(_isolineCoreCppChoice STREQUAL "installed")
    # Judged suitable in a directory of its own; found again here, for the whole build and, since Isoline's targets
    # link it, for the parent project.
    find_package(core-cpp ${ISOLINE_CORE_CPP_VERSION} CONFIG REQUIRED GLOBAL)
    set(ISOLINE_CORE_CPP_MANIFEST "${core-cpp_MANIFEST}")
    message(STATUS "[isoline] core-cpp: installed ${core-cpp_VERSION} (${core-cpp_DIR})")
elseif(_isolineCoreCppChoice MATCHES "^(source|fetch)$")
    set(ISOLINE_CORE_CPP_FROM_SOURCE ON)
    # Only the modules Isoline links are wanted. Normal variables override core-cpp's option()
    # defaults (CMP0077) without writing into the cache.
    set(CORE_CPP_TESTING OFF)
    set(CORE_CPP_CATCH2_MAIN OFF)
    set(CORE_CPP_BUILD_EXAMPLES OFF)
    # Install rules for core-cpp's targets exactly when Isoline has its own: core-cpp's
    # CoreCppInstall.cmake says "a parent that exports targets of its own linking core-cpp's turns it
    # on", because CMake refuses an export set (isolineCoreTargets) whose targets link a target in no
    # export set. The rules never run with Isoline's: EXCLUDE_FROM_ALL below leaves them out of this
    # build's install, so Isoline does not install core-cpp; a packager installs it first.
    set(CORE_CPP_INSTALL ${ISOLINE_INSTALL})
    set(CORE_CPP_WITH_TUI OFF)
    set(CORE_CPP_WITH_TUI_OUTPUT OFF)
    set(CORE_CPP_WITH_TUI_CORE OFF)
    set(CORE_CPP_WITH_TLS ${ISOLINE_WITH_TLS})
    # core::text: IDNA domain names for the wasi:sockets name lookup (P14b). It brings libunicode, which
    # core-cpp finds or, with CORE_CPP_FETCH_DEPS, fetches through its own CPM row, built SYSTEM and with its
    # own warning set: never Isoline's -Werror or clang-tidy.
    set(CORE_CPP_WITH_TEXT ON)
    if(ISOLINE_BINARY_ONLY)
        # The module model needs core::base alone.
        set(CORE_CPP_WITH_TEXT OFF)
        set(CORE_CPP_INSTALL OFF)
    endif()
    set(CORE_CPP_WITH_SYSTEMD OFF)
    set(CORE_CPP_FETCH_DEPS ${ISOLINE_FETCH_DEPS})
    # libunicode (0.10.0, for core::text) is a first-party Contour library that few distributions package
    # (Fedora does not): as Catch2 below, a default build fetches it through core-cpp's own CPM row when
    # find_package() does not find it, whatever ISOLINE_FETCH_DEPS says. The pin stays core-cpp's. Only
    # libunicode turns fetching on: core-cpp's other rows Isoline needs (Threads, OpenSSL) are never fetched.
    # With ISOLINE_CORE_CPP=system nothing turns it on: that build downloads no dependency by itself.
    if(CORE_CPP_WITH_TEXT AND NOT CORE_CPP_FETCH_DEPS AND NOT TARGET unicode::unicode
       AND NOT ISOLINE_CORE_CPP STREQUAL "system")
        find_package(libunicode 0.10.0 QUIET)
        if(NOT libunicode_FOUND)
            message(STATUS "[isoline] libunicode: find_package(libunicode 0.10.0) did not find it; "
                           "fetching it through core-cpp's row")
            set(CORE_CPP_FETCH_DEPS ON)
        endif()
    endif()
    # A fetched libunicode generates its tables from Unicode data its configure downloads from www.unicode.org;
    # the copy scripts/fetch-tools.py pinned and cached is handed to it instead (cmake/IsolineUnicodeData.cmake).
    if(CORE_CPP_WITH_TEXT AND CORE_CPP_FETCH_DEPS AND NOT TARGET unicode::unicode)
        include(IsolineUnicodeData)
        isoline_use_pinned_unicode_data()
    endif()
    set(_isolineCoreCppBinaryDirectory "${PROJECT_BINARY_DIR}/_deps/isoline-core-cpp/build")
    if(_isolineCoreCppChoice STREQUAL "source")
        cmake_path(SET ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR NORMALIZE "${ISOLINE_CORE_CPP_SOURCE_DIR}")
        message(STATUS "[isoline] core-cpp: built from ${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR} "
                       "(ISOLINE_CORE_CPP_SOURCE_DIR)")
        # A tree somebody works in: a checkout has no MANIFEST, and a copy's own goes stale with the first edit. So
        # the digests are taken here, now and again in every build.
        set(ISOLINE_CORE_CPP_MANIFEST "${PROJECT_BINARY_DIR}/_deps/isoline-core-cpp/MANIFEST")
        set(_isolineHashCoreCpp "${CMAKE_COMMAND}" -DMODE=manifest "-DSOURCE=${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}"
            "-DOUTPUT=${ISOLINE_CORE_CPP_MANIFEST}"
            -P "${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}/cmake/CoreCppVendor.cmake")
        execute_process(COMMAND ${_isolineHashCoreCpp} RESULT_VARIABLE _isolineHashStatus
                        OUTPUT_VARIABLE _isolineHashOutput ERROR_VARIABLE _isolineHashOutput)
        if(NOT _isolineHashStatus EQUAL 0)
            message(FATAL_ERROR "[isoline] hashing ISOLINE_CORE_CPP_SOURCE_DIR failed; core-cpp 0.28.0 is the first "
                                "that can (cmake/CoreCppVendor.cmake, MODE=manifest):\n${_isolineHashOutput}")
        endif()
        add_custom_target(isoline_core_cpp_manifest COMMAND ${_isolineHashCoreCpp}
                          BYPRODUCTS "${ISOLINE_CORE_CPP_MANIFEST}"
                          COMMENT "Hashing core-cpp's sources for the build identity" VERBATIM)
    else()
        isoline_fetch_pinned_core_cpp(ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR)
        set(ISOLINE_CORE_CPP_MANIFEST "${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}/MANIFEST")
        if(_isolineCoreCppNote)
            set(_isolineCoreCppNote " (${_isolineCoreCppNote})")
        endif()
        message(STATUS "[isoline] core-cpp: fetched v${ISOLINE_CORE_CPP_VERSION}${_isolineCoreCppNote}")
    endif()
    # core-cpp includes its CPM.cmake bootstrap when it fetches a dependency; seeding the bootstrap
    # here is what gives that download its retries.
    if(CORE_CPP_FETCH_DEPS)
        isoline_seed_cpm_bootstrap("${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}/cmake/CPM.cmake")
    endif()
    # The imported targets core-cpp's dependency rows find (Threads, OpenSSL in a TLS build) are made
    # global: the shared C library's PIC twins (cmake/IsolinePicTwins.cmake), declared in src/isoline/c,
    # link what core-cpp's libraries link, and an imported target is otherwise visible in the directory
    # that found it alone. Isoline then finds none of core-cpp's dependencies a second time.
    set(_isolineFindPackageTargetsGlobal "${CMAKE_FIND_PACKAGE_TARGETS_GLOBAL}")
    set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)
    # EXCLUDE_FROM_ALL builds only the core-cpp targets Isoline links; SYSTEM keeps its headers out
    # of Isoline's warning set.
    add_subdirectory("${ISOLINE_CORE_CPP_RESOLVED_SOURCE_DIR}" "${_isolineCoreCppBinaryDirectory}"
                     SYSTEM EXCLUDE_FROM_ALL)
    set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL "${_isolineFindPackageTargetsGlobal}")
endif()

# Where core-cpp's headers are: for a source tree src/ and the directory its configure generated core/Config.hpp in.
isoline_core_cpp_config_header(_isolineCoreCppConfig)
set(ISOLINE_CORE_CPP_INCLUDE_DIRECTORIES "")
if(_isolineCoreCppConfig)
    cmake_path(GET _isolineCoreCppConfig PARENT_PATH _isolineCoreCppInclude)
    cmake_path(GET _isolineCoreCppInclude PARENT_PATH _isolineCoreCppInclude)
    list(APPEND ISOLINE_CORE_CPP_INCLUDE_DIRECTORIES "${_isolineCoreCppInclude}")
endif()
get_target_property(_isolineCoreBaseIsImported core::base IMPORTED)
if(NOT _isolineCoreBaseIsImported)
    get_target_property(_isolineCoreBaseDirectory core::base SOURCE_DIR)
    cmake_path(GET _isolineCoreBaseDirectory PARENT_PATH _isolineCoreCppInclude)
    list(PREPEND ISOLINE_CORE_CPP_INCLUDE_DIRECTORIES "${_isolineCoreCppInclude}")
endif()

# What the build identity (cmake/IsolineBuildIdentity.cmake) hashes of core-cpp, as name=file rows: its
# MANIFEST, which lists every one of its files with its digest, so that another core-cpp is a new
# identity (spec §14 rule 4), and the core/Config.hpp its configure generated, which holds its options
# (CORE_CPP_WITH_*), so that a parent that configures it differently gets another identity too. Only
# ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP leaves them out, for a parent whose core-cpp has neither.
set(ISOLINE_CORE_CPP_IDENTITY_INPUTS "")
if(NOT ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP)
    foreach(_isolineInput IN ITEMS "MANIFEST|${ISOLINE_CORE_CPP_MANIFEST}" "Config.hpp|${_isolineCoreCppConfig}")
        string(REPLACE "|" ";" _isolineInput "${_isolineInput}")
        list(GET _isolineInput 0 _isolineName)
        list(LENGTH _isolineInput _isolineFields)
        set(_isolineFile "")
        if(_isolineFields GREATER 1)
            list(GET _isolineInput 1 _isolineFile)
        endif()
        if(_isolineFile STREQUAL "" OR NOT EXISTS "${_isolineFile}")
            message(FATAL_ERROR "[isoline] core-cpp has no ${_isolineName} (${_isolineFile}), which the build identity "
                                "hashes: use a core-cpp that has it (docs/building.md), or set "
                                "ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP=ON to leave core-cpp out of the identity")
        endif()
        list(APPEND ISOLINE_CORE_CPP_IDENTITY_INPUTS "core-cpp:${_isolineName}=${_isolineFile}")
    endforeach()
else()
    message(STATUS "[isoline] build identity: without core-cpp (ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP)")
endif()

if(ISOLINE_TESTING AND NOT TARGET Catch2::Catch2WithMain)
    find_package(Catch2 3 QUIET)
    if(Catch2_FOUND)
        message(STATUS "[isoline] Catch2: found by find_package(Catch2 3), version ${Catch2_VERSION}")
    elseif(ISOLINE_FETCH_DEPS)
        if(NOT COMMAND CPMAddPackage)
            isoline_seed_cpm_bootstrap("${PROJECT_SOURCE_DIR}/cmake/portable/CPM.cmake")
            include("${PROJECT_SOURCE_DIR}/cmake/portable/CPM.cmake")
        endif()
        CPMAddPackage(NAME Catch2 VERSION 3.8.0 GITHUB_REPOSITORY catchorg/Catch2
                      EXCLUDE_FROM_ALL YES SYSTEM YES)
        message(STATUS "[isoline] Catch2: fetched by CPM, version 3.8.0")
    else()
        message(FATAL_ERROR
            "ISOLINE_TESTING needs Catch2 v3, which find_package(Catch2 3) did not find. "
            "Install it, set ISOLINE_FETCH_DEPS=ON, or set ISOLINE_TESTING=OFF.")
    endif()
endif()
