# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineSharedCopyKernel.cmake's decision, run in script mode:
#     cmake -P tests/cmake/shared-copy-kernel_test.cmake
# It drives isoline_shared_copy_kernel_decision() with every target the build knows, against the shipped rows,
# and with tables that are wrong on purpose: a System V kernel for a Win64 target must be refused, whichever
# row selects it. It reports every case whose outcome differs.

cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineSharedCopyKernel.cmake")

# Cases against the shipped rows: architecture|system|frontend|expectedSource|expectedAbi
set(shippedCases
    "x86_64|Windows|MSVC|runtime/SharedCopyX86_64.asm|win64"
    "x86_64|Windows|GNU|runtime/SharedCopyX86_64.S|win64"
    "x86_64|other|GNU|runtime/SharedCopyX86_64.S|sysv"
    "x86_64|other|MSVC||none"
    "arm64|Windows|MSVC||none"
    "arm64|Windows|GNU||none"
    "arm64|other|GNU|runtime/SharedCopyArm64.S|aapcs64"
    "arm64ec|Windows|MSVC||none"
    "several|other|GNU||none"
    "s390x|other|GNU||none"
    "riscv64|other|GNU||none")

# Cases against a table of their own, joined by ',' with '=' for '|': table|architecture|system|frontend|refusal
# where refusal is a regular expression the refusal must match (empty: none).
set(tableCases
    # The finding this guards: the System V kernel selected for every x86-64 GNU target, Windows included.
    "x86_64=*=GNU=runtime/SharedCopyX86_64.S=sysv|x86_64|Windows|GNU|implements the sysv convention, but a x86_64 Windows target calls with win64 or none$"
    "x86_64=Windows=MSVC=runtime/SharedCopyX86_64.S=sysv|x86_64|Windows|MSVC|sysv convention, but a x86_64 Windows"
    "x86_64=*=*=runtime/SharedCopyX86_64.asm=win64|x86_64|other|GNU|win64 convention, but a x86_64 other target calls with sysv or none$"
    "arm64=*=GNU=runtime/SharedCopyArm64.S=aapcs64|arm64|Windows|GNU|aapcs64 convention, but a arm64 Windows target calls with none$"
    "x86_64=*=GNU=runtime/SharedCopyX86_64.S=none|x86_64|other|GNU|names no calling convention$"
    "x86_64=Windows=GNU=-=none|x86_64|other|GNU|^no shared copy kernel row matches x86_64/other/GNU$"
    "x86_64=*=GNU=runtime/SharedCopyX86_64.S=sysv|x86_64|other|GNU|"
    # A kernel on a pair without a convention row: a multi-architecture build, ARM64EC, s390x.
    "*=*=GNU=runtime/SharedCopyX86_64.S=sysv|several|other|GNU|SharedCopyX86_64.S is selected for several/other, whose calling convention"
    "*=*=*=runtime/SharedCopyArm64.S=aapcs64|several|other|GNU|SharedCopyArm64.S is selected for several/other"
    "*=Windows=MSVC=runtime/SharedCopyX86_64.asm=win64|arm64ec|Windows|MSVC|SharedCopyX86_64.asm is selected for arm64ec/Windows"
    "*=*=*=runtime/SharedCopyArm64.S=aapcs64|arm64ec|Windows|GNU|SharedCopyArm64.S is selected for arm64ec/Windows"
    "*=other=*=runtime/SharedCopyX86_64.S=sysv|s390x|other|GNU|is selected for s390x/other, whose calling"
    # Without a kernel such a pair needs no convention row.
    "*=*=*=-=none|several|other|GNU|")

set(failures "")
set(caseCount 0)

foreach(case IN LISTS shippedCases)
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 architecture)
    list(GET fields 1 system)
    list(GET fields 2 frontend)
    list(GET fields 3 expectedSource)
    list(GET fields 4 expectedAbi)
    isoline_shared_copy_kernel_decision(source abi refusal "${architecture}" "${system}" "${frontend}"
                                        "${ISOLINE_SHARED_COPY_KERNEL_ROWS}")
    math(EXPR caseCount "${caseCount} + 1")
    if(NOT source STREQUAL expectedSource OR NOT abi STREQUAL expectedAbi OR refusal)
        list(APPEND failures "${architecture}/${system}/${frontend}: got '${source}' (${abi}) refusal '${refusal}', "
                             "expected '${expectedSource}' (${expectedAbi})")
    endif()
endforeach()

foreach(case IN LISTS tableCases)
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 table)
    list(GET fields 1 architecture)
    list(GET fields 2 system)
    list(GET fields 3 frontend)
    list(LENGTH fields fieldCount)
    set(expectedRefusal "")
    if(fieldCount GREATER 4)
        list(GET fields 4 expectedRefusal)
    endif()
    string(REPLACE "," ";" rows "${table}")
    string(REPLACE "=" "|" rows "${rows}")
    isoline_shared_copy_kernel_decision(source abi refusal "${architecture}" "${system}" "${frontend}" "${rows}")
    math(EXPR caseCount "${caseCount} + 1")
    if(expectedRefusal STREQUAL "")
        if(refusal)
            list(APPEND failures "${table} on ${architecture}/${system}/${frontend}: refused '${refusal}'")
        endif()
    elseif(NOT refusal MATCHES "${expectedRefusal}")
        list(APPEND failures "${table} on ${architecture}/${system}/${frontend}: refusal '${refusal}' does not "
                             "match '${expectedRefusal}'")
    endif()
endforeach()

if(failures)
    list(JOIN failures "\n  " failureText)
    message(FATAL_ERROR "shared-copy-kernel selftest: ${caseCount} cases, failures:\n  ${failureText}")
endif()
message(STATUS "shared-copy-kernel selftest: ${caseCount} cases passed")
