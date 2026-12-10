# SPDX-License-Identifier: Apache-2.0
#
# Cross-compiles FreeBSD aarch64 executables with the host's clang and lld, against the FreeBSD base sysroot
# that scripts/make-freebsd-aarch64-sysroot.sh creates: FreeBSD's own libc++, libcxxrt and C library, as the
# target's base system links them.
#
# Where the sysroot lives is ISOLINE_FREEBSD_AARCH64_SYSROOT -- a cache variable, else the environment variable
# of the same name, else ~/.cache/isoline/sysroot-freebsd-aarch64-<release> (the script's default).
#
# No emulator: the tree is built here and tested on FreeBSD, the build tree at the same absolute path (the
# FreeBSD aarch64 CI job hands it to an emulated FreeBSD VM, .github/actions/freebsd). The test commands name
# the host's Python by its path; the VM makes that path resolve.
#
# @see docs/cross-compiling.md

set(CMAKE_SYSTEM_NAME FreeBSD)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

if(NOT DEFINED ISOLINE_FREEBSD_AARCH64_SYSROOT)
    if(DEFINED ENV{ISOLINE_FREEBSD_AARCH64_SYSROOT})
        set(ISOLINE_FREEBSD_AARCH64_SYSROOT "$ENV{ISOLINE_FREEBSD_AARCH64_SYSROOT}")
    else()
        execute_process(COMMAND "${CMAKE_CURRENT_LIST_DIR}/../../scripts/make-freebsd-aarch64-sysroot.sh" --release
                        OUTPUT_VARIABLE isolineFreeBsdRelease OUTPUT_STRIP_TRAILING_WHITESPACE)
        set(ISOLINE_FREEBSD_AARCH64_SYSROOT "$ENV{HOME}/.cache/isoline/sysroot-freebsd-aarch64-${isolineFreeBsdRelease}")
    endif()
endif()
set(ISOLINE_FREEBSD_AARCH64_SYSROOT "${ISOLINE_FREEBSD_AARCH64_SYSROOT}" CACHE PATH "The FreeBSD aarch64 sysroot")
if(NOT IS_DIRECTORY "${ISOLINE_FREEBSD_AARCH64_SYSROOT}/usr/include/c++/v1")
    message(FATAL_ERROR "ISOLINE_FREEBSD_AARCH64_SYSROOT=${ISOLINE_FREEBSD_AARCH64_SYSROOT} is no FreeBSD aarch64 "
                        "sysroot; create it with scripts/make-freebsd-aarch64-sysroot.sh")
endif()
set(CMAKE_SYSROOT "${ISOLINE_FREEBSD_AARCH64_SYSROOT}")

# Dependencies come from the sysroot, never from the host; programs (Python, the tools) from the host.
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

find_program(CMAKE_C_COMPILER NAMES clang REQUIRED)
find_program(CMAKE_CXX_COMPILER NAMES clang++ REQUIRED)
set(CMAKE_C_COMPILER_TARGET aarch64-unknown-freebsd14)
set(CMAKE_CXX_COMPILER_TARGET aarch64-unknown-freebsd14)
set(CMAKE_LINKER_TYPE LLD)
