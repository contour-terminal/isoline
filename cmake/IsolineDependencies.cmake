# SPDX-License-Identifier: Apache-2.0
#
# Isoline's dependencies: core-cpp, and Catch2 for the tests.
#
# core-cpp is the parent project's when it already defines it (Contour vendors the same tag, in
# lockstep), otherwise the verbatim copy in vendor/core-cpp. Never edit that copy; it is checked
# against its MANIFEST (the vendor-check CI job).

include_guard(GLOBAL)

include(IsolineDownload)

if(NOT TARGET core::base)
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
    if(CORE_CPP_WITH_TEXT AND NOT CORE_CPP_FETCH_DEPS AND NOT TARGET unicode::unicode)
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
    # core-cpp includes its CPM.cmake bootstrap when it fetches a dependency; seeding the bootstrap
    # here is what gives that download its retries.
    if(CORE_CPP_FETCH_DEPS)
        isoline_seed_cpm_bootstrap("${PROJECT_SOURCE_DIR}/vendor/core-cpp/cmake/CPM.cmake")
    endif()
    # The imported targets core-cpp's dependency rows find (Threads, OpenSSL in a TLS build) are made
    # global: the shared C library's PIC twins (cmake/IsolinePicTwins.cmake), declared in src/isoline/c,
    # link what core-cpp's libraries link, and an imported target is otherwise visible in the directory
    # that found it alone. Isoline then finds none of core-cpp's dependencies a second time.
    set(_isolineFindPackageTargetsGlobal "${CMAKE_FIND_PACKAGE_TARGETS_GLOBAL}")
    set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)
    # EXCLUDE_FROM_ALL builds only the core-cpp targets Isoline links; SYSTEM keeps its headers out
    # of Isoline's warning set.
    add_subdirectory("${PROJECT_SOURCE_DIR}/vendor/core-cpp" "${PROJECT_BINARY_DIR}/vendor/core-cpp"
                     SYSTEM EXCLUDE_FROM_ALL)
    set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL "${_isolineFindPackageTargetsGlobal}")
    file(STRINGS "${PROJECT_SOURCE_DIR}/vendor/core-cpp/MANIFEST" _isolineCoreCppRef REGEX "^# ref ")
    string(REPLACE "# ref " "" _isolineCoreCppRef "${_isolineCoreCppRef}")
    message(STATUS "[isoline] core-cpp: vendored ${_isolineCoreCppRef} (vendor/core-cpp)")
    # IsolinePedantic.cmake instruments the vendored copy's targets with Isoline's sanitizers. A
    # parent project's core-cpp is the parent's to instrument.
    set(ISOLINE_VENDORED_CORE_CPP ON)
    set(ISOLINE_CORE_CPP_MANIFEST "${PROJECT_SOURCE_DIR}/vendor/core-cpp/MANIFEST")
else()
    set(ISOLINE_VENDORED_CORE_CPP OFF)
    message(STATUS "[isoline] core-cpp: from the parent project")
    # A parent's copy is vendored verbatim too (Contour's is): its MANIFEST is beside src/, two directories
    # above core::base's.
    get_target_property(_isolineCoreBaseDirectory core::base SOURCE_DIR)
    cmake_path(SET ISOLINE_CORE_CPP_MANIFEST NORMALIZE "${_isolineCoreBaseDirectory}/../../MANIFEST")
endif()
# What the build identity (cmake/IsolineBuildIdentity.cmake) hashes of core-cpp, as name=file rows: its
# MANIFEST, which lists every one of its files with its digest, so that a re-vendored core-cpp is a new
# identity (spec §14 rule 4), and the core/Config.hpp its configure generated, which holds its options
# (CORE_CPP_WITH_*), so that a parent that configures it differently gets another identity too. Only
# ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP leaves them out, for a parent whose core-cpp has neither.
set(ISOLINE_CORE_CPP_IDENTITY_INPUTS "")
if(NOT ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP)
    get_target_property(_isolineCoreBase core::base ALIASED_TARGET)
    if(NOT _isolineCoreBase)
        set(_isolineCoreBase core::base)
    endif()
    get_target_property(_isolineCoreCppHeaders ${_isolineCoreBase} HEADER_SET)
    set(_isolineCoreCppConfig "")
    foreach(_isolineHeader IN LISTS _isolineCoreCppHeaders)
        if(_isolineHeader MATCHES "(^|/)core/Config[.]hpp$")
            set(_isolineCoreCppConfig "${_isolineHeader}")
        endif()
    endforeach()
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
                                "hashes: vendor core-cpp with it (vendor/README.md), or set "
                                "ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP=ON to leave core-cpp out of the identity")
        endif()
        list(APPEND ISOLINE_CORE_CPP_IDENTITY_INPUTS "core-cpp:${_isolineName}=${_isolineFile}")
    endforeach()
else()
    message(STATUS "[isoline] build identity: without core-cpp (ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP)")
endif()

if(ISOLINE_TESTING AND NOT TARGET Catch2::Catch2WithMain)
    # 3.9 at least: from it on, FAIL and SKIP end in Catch::Detail::Unreachable(), so the tests write no code
    # after them, which MSVC refuses as unreachable (C4702); before 3.9, GCC's -Wreturn-type wanted a return there.
    find_package(Catch2 3.9 QUIET)
    if(Catch2_FOUND)
        message(STATUS "[isoline] Catch2: found by find_package(Catch2 3.9), version ${Catch2_VERSION}")
    elseif(ISOLINE_FETCH_DEPS)
        if(NOT COMMAND CPMAddPackage)
            isoline_seed_cpm_bootstrap("${PROJECT_SOURCE_DIR}/vendor/core-cpp/cmake/CPM.cmake")
            include("${PROJECT_SOURCE_DIR}/vendor/core-cpp/cmake/CPM.cmake")
        endif()
        CPMAddPackage(NAME Catch2 VERSION 3.16.1 GITHUB_REPOSITORY catchorg/Catch2
                      EXCLUDE_FROM_ALL YES SYSTEM YES)
        message(STATUS "[isoline] Catch2: fetched by CPM, version 3.16.1")
    else()
        message(FATAL_ERROR
            "ISOLINE_TESTING needs Catch2 3.9 or later, which find_package(Catch2 3.9) did not find. "
            "Install it, set ISOLINE_FETCH_DEPS=ON, or set ISOLINE_TESTING=OFF.")
    endif()
endif()
