# SPDX-License-Identifier: Apache-2.0
#
# The per-target fiber backend of isoline::fiber (src/isoline/fiber/FiberBackend.hpp, P12 D3): which backend a
# target's fibers switch with by default, and the sources that implement it. FiberBackendTable is the same table
# as rows of C++; the configure writes the decision into FiberBackendChoice.hpp. tests/cmake/fiber-backend_test.cmake
# drives the decision row by row, the bad tables included.

# The backend rows, first match wins:
#     architecture|system|frontend|backend|sources
# architecture is x86_64 or arm64 (an ARM64EC build and a build for several architectures at once are neither:
# they take the last row); system is the target operating system (Linux, Apple, FreeBSD, Windows, Unknown);
# frontend is the compiler's front-end variant (GNU or MSVC); `*` matches anything. backend is a FiberBackend
# enumerator; sources, `,` between them, are relative to src/isoline/ and implement it. A `.S` source is
# preprocessed GNU assembly in the System V (x86-64) or AAPCS64 (arm64) convention.
#
# Task 2 of P12 gives Windows the WindowsFiber row and the other targets UContext; until then they have no
# backend, and a fiber is refused (FiberError::Unsupported).
set(ISOLINE_FIBER_BACKEND_ROWS
    "x86_64|Linux|GNU|Switch|fiber/SwitchX86_64.S,fiber/SwitchFiber.cpp"
    "x86_64|Apple|GNU|Switch|fiber/SwitchX86_64.S,fiber/SwitchFiber.cpp"
    "x86_64|FreeBSD|GNU|Switch|fiber/SwitchX86_64.S,fiber/SwitchFiber.cpp"
    "arm64|Linux|GNU|Switch|fiber/SwitchArm64.S,fiber/SwitchFiber.cpp"
    "arm64|Apple|GNU|Switch|fiber/SwitchArm64.S,fiber/SwitchFiber.cpp"
    "arm64|FreeBSD|GNU|Switch|fiber/SwitchArm64.S,fiber/SwitchFiber.cpp"
    "*|*|*|None|fiber/FiberBackendNone.cpp")

# The FiberBackend enumerators a row may name, in the enumeration's order (FiberBackend.hpp).
set(ISOLINE_FIBER_BACKENDS None Switch WindowsFiber UContext)

# Every source a row may select: those this build does not select are the engine's on another target
# (isoline_build_identity_alternatives()).
set(ISOLINE_FIBER_BACKEND_SOURCES
    fiber/FiberBackendNone.cpp fiber/SwitchArm64.S fiber/SwitchFiber.cpp fiber/SwitchX86_64.S)

# Decides the fiber backend of a target from @p rows.
#     isoline_fiber_backend_decision(<backend> <sources> <refusal> <architecture> <system> <frontend> <rows>)
# Sets <backend> to the row's backend, <sources> to its sources (a list), and <refusal> to why the row may not be
# used for the target (empty where it may); the configure turns a refusal into a FATAL_ERROR.
function(isoline_fiber_backend_decision backendVariable sourcesVariable refusalVariable architecture system
         frontend rows)
    set(backend None)
    set(sources "")
    set(refusal "")
    set(matched FALSE)
    foreach(row IN LISTS rows)
        string(REPLACE "|" ";" fields "${row}")
        list(GET fields 0 rowArchitecture)
        list(GET fields 1 rowSystem)
        list(GET fields 2 rowFrontend)
        list(GET fields 3 rowBackend)
        list(GET fields 4 rowSources)
        if((rowArchitecture STREQUAL "*" OR rowArchitecture STREQUAL architecture)
           AND (rowSystem STREQUAL "*" OR rowSystem STREQUAL system)
           AND (rowFrontend STREQUAL "*" OR rowFrontend STREQUAL frontend))
            set(backend "${rowBackend}")
            if(NOT rowSources STREQUAL "-")
                string(REPLACE "," ";" sources "${rowSources}")
            endif()
            set(matched TRUE)
            break()
        endif()
    endforeach()
    if(NOT matched)
        set(refusal "no fiber backend row matches ${architecture}/${system}/${frontend}")
    elseif(NOT backend IN_LIST ISOLINE_FIBER_BACKENDS)
        list(JOIN ISOLINE_FIBER_BACKENDS ", " backendsText)
        set(refusal "the fiber backend row names ${backend}, which is not a FiberBackend (${backendsText})")
    elseif(NOT sources)
        set(refusal "the fiber backend row ${backend} for ${architecture}/${system}/${frontend} names no source")
    else()
        # The assembly saves the System V or AAPCS64 callee-saved registers and keeps no Windows TIB, SEH chain
        # or stack bounds: a Windows target switches with the OS's fibers (D3).
        foreach(source IN LISTS sources)
            if(source MATCHES "[.]S$" AND system STREQUAL "Windows")
                string(CONCAT refusal "the Switch backend is SysV/AAPCS64 only: ${source} is selected for "
                                      "${architecture}/${system}, whose fibers are the OS's (WindowsFiber)")
                break()
            endif()
        endforeach()
    endif()
    set(${backendVariable} "${backend}" PARENT_SCOPE)
    set(${sourcesVariable} "${sources}" PARENT_SCOPE)
    set(${refusalVariable} "${refusal}" PARENT_SCOPE)
endfunction()
