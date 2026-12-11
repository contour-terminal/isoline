# SPDX-License-Identifier: Apache-2.0
#
# The self-test of cmake/IsolineFiberBackend.cmake's decision, run in script mode:
#     cmake -P tests/cmake/fiber-backend_test.cmake
# It drives isoline_fiber_backend_decision() with every target the build knows, against the shipped rows, and
# with tables that are wrong on purpose: the assembly Switch backend selected for a Windows target must be
# refused, whichever row selects it. It reports every case whose outcome differs.

cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/IsolineFiberBackend.cmake")

# Cases against the shipped rows: architecture|system|frontend|expectedBackend|expectedSources (`,` between them)
set(shippedCases
    "x86_64|Linux|GNU|Switch|fiber/SwitchX86_64.S,fiber/SwitchFiber.cpp"
    "x86_64|Apple|GNU|Switch|fiber/SwitchX86_64.S,fiber/SwitchFiber.cpp"
    "x86_64|FreeBSD|GNU|Switch|fiber/SwitchX86_64.S,fiber/SwitchFiber.cpp"
    "arm64|Linux|GNU|Switch|fiber/SwitchArm64.S,fiber/SwitchFiber.cpp"
    "arm64|Apple|GNU|Switch|fiber/SwitchArm64.S,fiber/SwitchFiber.cpp"
    "arm64|FreeBSD|GNU|Switch|fiber/SwitchArm64.S,fiber/SwitchFiber.cpp"
    "x86_64|Windows|MSVC|WindowsFiber|fiber/FiberWindows.cpp"
    "x86_64|Windows|GNU|WindowsFiber|fiber/FiberWindows.cpp"
    "arm64|Windows|MSVC|WindowsFiber|fiber/FiberWindows.cpp"
    "arm64ec|Windows|MSVC|WindowsFiber|fiber/FiberWindows.cpp"
    "s390x|Linux|GNU|UContext|fiber/FiberUContext.cpp"
    "several|Linux|GNU|UContext|fiber/FiberUContext.cpp"
    "s390x|FreeBSD|GNU|UContext|fiber/FiberUContext.cpp"
    "several|Apple|GNU|None|fiber/FiberBackendNone.cpp"
    "x86_64|Unknown|GNU|None|fiber/FiberBackendNone.cpp")

# The backends a target compiles besides its own, against the shipped extra rows (every row that matches adds its
# backend): architecture|system|frontend|expectedBackends|expectedSources (`,` between them, `-` for none). Linux
# and FreeBSD compile the UContext backend beside Switch, so that its fiber cases run there too; macOS does not
# (ucontext is deprecated there, a warning under -Werror), nor does Windows.
set(extraCases
    "x86_64|Linux|GNU|UContext|fiber/FiberUContext.cpp"
    "arm64|Linux|GNU|UContext|fiber/FiberUContext.cpp"
    "x86_64|FreeBSD|GNU|UContext|fiber/FiberUContext.cpp"
    "s390x|Linux|GNU|UContext|fiber/FiberUContext.cpp"
    "arm64|Apple|GNU|-|-"
    "x86_64|Apple|GNU|-|-"
    "x86_64|Windows|MSVC|-|-"
    "arm64|Windows|MSVC|-|-")

# Cases against a table of their own, joined by ',' with '=' for '|' and '+' for the sources' ',':
# table|architecture|system|frontend|refusal, where refusal is a regular expression the refusal must match
# (empty: none).
set(tableCases
    # The finding this guards: the System V / AAPCS64 assembly selected for a Windows target.
    "x86_64=*=*=Switch=fiber/SwitchX86_64.S+fiber/SwitchFiber.cpp|x86_64|Windows|MSVC|^the Switch backend is SysV/AAPCS64 only"
    "*=*=GNU=Switch=fiber/SwitchArm64.S+fiber/SwitchFiber.cpp|arm64|Windows|GNU|^the Switch backend is SysV/AAPCS64 only"
    "x86_64=*=*=Switch=fiber/SwitchX86_64.S+fiber/SwitchFiber.cpp|x86_64|Linux|GNU|"
    # A row without a match, and a backend the enumeration does not know.
    "x86_64=Linux=GNU=Switch=fiber/SwitchX86_64.S+fiber/SwitchFiber.cpp|arm64|Linux|GNU|^no fiber backend row matches arm64/Linux/GNU$"
    "*=*=*=Fibers=fiber/FiberBackendNone.cpp|x86_64|Linux|GNU|^the fiber backend row names Fibers, which is not a FiberBackend"
    # A backend row without sources.
    "*=*=*=None=-|x86_64|Linux|GNU|^the fiber backend row None for x86_64/Linux/GNU names no source$")

set(failures "")
set(caseCount 0)

foreach(case IN LISTS shippedCases)
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 architecture)
    list(GET fields 1 system)
    list(GET fields 2 frontend)
    list(GET fields 3 expectedBackend)
    list(GET fields 4 expectedSources)
    string(REPLACE "," ";" expectedSources "${expectedSources}")
    isoline_fiber_backend_decision(backend sources refusal "${architecture}" "${system}" "${frontend}"
                                   "${ISOLINE_FIBER_BACKEND_ROWS}")
    math(EXPR caseCount "${caseCount} + 1")
    if(NOT backend STREQUAL expectedBackend OR NOT sources STREQUAL expectedSources OR refusal)
        list(JOIN sources "," sourcesText)
        list(APPEND failures "${architecture}/${system}/${frontend}: got ${backend} '${sourcesText}' refusal "
                             "'${refusal}', expected ${expectedBackend}")
    endif()
endforeach()

foreach(case IN LISTS extraCases)
    string(REPLACE "|" ";" fields "${case}")
    list(GET fields 0 architecture)
    list(GET fields 1 system)
    list(GET fields 2 frontend)
    list(GET fields 3 expectedBackends)
    list(GET fields 4 expectedSources)
    foreach(expected IN ITEMS expectedBackends expectedSources)
        if(${expected} STREQUAL "-")
            set(${expected} "")
        endif()
        string(REPLACE "," ";" ${expected} "${${expected}}")
    endforeach()
    isoline_fiber_extra_backends(backends sources "${architecture}" "${system}" "${frontend}"
                                 "${ISOLINE_FIBER_EXTRA_BACKEND_ROWS}")
    math(EXPR caseCount "${caseCount} + 1")
    if(NOT backends STREQUAL expectedBackends OR NOT sources STREQUAL expectedSources)
        list(JOIN backends "," backendsText)
        list(JOIN sources "," sourcesText)
        list(APPEND failures "extra backends of ${architecture}/${system}/${frontend}: got '${backendsText}' "
                             "'${sourcesText}'")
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
    string(REPLACE "+" "," rows "${rows}")
    isoline_fiber_backend_decision(backend sources refusal "${architecture}" "${system}" "${frontend}" "${rows}")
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
    message(FATAL_ERROR "fiber-backend selftest: ${caseCount} cases, failures:\n  ${failureText}")
endif()
message(STATUS "fiber-backend selftest: ${caseCount} cases passed")
