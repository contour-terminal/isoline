# SPDX-License-Identifier: Apache-2.0
#
# Reading Intel CET's marking from ELF objects: the GNU property note's "x86 feature" line, which must name
# IBT and SHSTK. Shared by the configure-time toolchain probe (cmake/IsolineOptions.cmake) and the
# install-cet-marked and cet-note-reader tests (tests/cmake/), in project and script mode alike.

include_guard(GLOBAL)

# isoline_unmarked_cet_objects(<readelf> <library> <unmarkedVar> <countVar>)
# Reads `<readelf> -n --wide <library>`: an archive's every member, a shared library itself. Sets <unmarkedVar>
# to the objects whose note lacks IBT or SHSTK (an archive's as "<archive>(<member>)") and <countVar> to the
# objects read. A readelf that fails is a fatal error.
function(isoline_unmarked_cet_objects readelf library unmarkedVar countVar)
    execute_process(COMMAND "${readelf}" -n --wide "${library}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE notes ERROR_VARIABLE err)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "isoline_unmarked_cet_objects: ${readelf} -n ${library} failed (exit ${status}):\n${err}")
    endif()
    # An archive's notes come member by member, each after its own "File: <archive>(<member>)" line; a shared
    # library's, without one, are its own.
    string(REPLACE ";" "\\;" notes "${notes}")
    string(REPLACE "\n" ";" lines "${notes}")
    # Each object is judged when the next starts, and the last at the end: by position, not by name, since
    # an archive may hold two members of one name.
    set(unmarked "")
    set(count 0)
    set(object "")
    set(isMarked OFF)
    if(NOT notes MATCHES "(^|\n)File: ")
        set(object "${library}")
    endif()
    list(APPEND lines "File: <end>")
    foreach(line IN LISTS lines)
        if(line MATCHES "^File: (.*)$")
            if(NOT object STREQUAL "")
                math(EXPR count "${count} + 1")
                if(NOT isMarked)
                    list(APPEND unmarked "${object}")
                endif()
            endif()
            set(object "${CMAKE_MATCH_1}")
            set(isMarked OFF)
        elseif(line MATCHES "x86 feature: ([A-Z, ]*)")
            string(REPLACE ", " ";" features "${CMAKE_MATCH_1}")
            if("IBT" IN_LIST features AND "SHSTK" IN_LIST features)
                set(isMarked ON)
            endif()
        endif()
    endforeach()
    set(${unmarkedVar} "${unmarked}" PARENT_SCOPE)
    set(${countVar} "${count}" PARENT_SCOPE)
endfunction()

# isoline_probe_cet_marking(<compiler> <flags> <readelf> <directory> <outcomeVar> <reasonVar>)
# Links a one-function shared library with <compiler> under <flags> and -fcf-protection=full in <directory>,
# and reads its note: whether the toolchain delivers a marked shared library at all. A library's note is the
# AND of all its inputs, the toolchain's own (crti.o, crtn.o, crtbeginS.o, libgcc) among them, so one
# unmarked object of the toolchain's leaves every library unmarked, however Isoline's objects are compiled.
# Sets <outcomeVar> to Marked or UnmarkedByToolchain, and <reasonVar> to what the linker's cet-report names
# (or the failure) when unmarked. A <readelf> that names nothing (empty, find_program's <var>-NOTFOUND, or no
# file) reads no note: UnmarkedByToolchain, "no readelf", so that marking is off visibly rather than the
# configure failing.
function(isoline_probe_cet_marking compiler flags readelf directory outcomeVar reasonVar)
    if(NOT readelf OR NOT EXISTS "${readelf}")
        set(${outcomeVar} UnmarkedByToolchain PARENT_SCOPE)
        set(${reasonVar} "no readelf (found '${readelf}'), so no note can be read" PARENT_SCOPE)
        return()
    endif()
    file(MAKE_DIRECTORY "${directory}")
    file(WRITE "${directory}/probe.c" "int isolineCetProbe(int value) { return value + 1; }\n")
    separate_arguments(flagList NATIVE_COMMAND "${flags}")
    execute_process(COMMAND "${compiler}" ${flagList} -fcf-protection=full -fPIC -shared "${directory}/probe.c"
                            -o "${directory}/libprobe.so" -Wl,-z,cet-report=warning
                    WORKING_DIRECTORY "${directory}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL 0)
        set(${outcomeVar} UnmarkedByToolchain PARENT_SCOPE)
        set(${reasonVar} "the probe library did not link (exit ${status}): ${err}" PARENT_SCOPE)
        return()
    endif()
    isoline_unmarked_cet_objects("${readelf}" "${directory}/libprobe.so" unmarked count)
    if(NOT unmarked)
        set(${outcomeVar} Marked PARENT_SCOPE)
        set(${reasonVar} "" PARENT_SCOPE)
        return()
    endif()
    # The linker names each unmarked input: "<object>: warning: missing IBT and SHSTK properties".
    string(REGEX MATCHALL "[^\n]*: warning: missing [^\n]*" culprits "${out}\n${err}")
    list(TRANSFORM culprits REPLACE "^.*ld[^:]*: " "")
    list(REMOVE_DUPLICATES culprits)
    list(JOIN culprits "; " culpritText)
    if(culpritText STREQUAL "")
        set(culpritText "the linker named no input")
    endif()
    set(${outcomeVar} UnmarkedByToolchain PARENT_SCOPE)
    set(${reasonVar} "${culpritText}" PARENT_SCOPE)
endfunction()
