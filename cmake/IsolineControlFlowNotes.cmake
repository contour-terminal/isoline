# SPDX-License-Identifier: Apache-2.0
#
# Reading control-flow protection marking from ELF objects: the GNU property note's feature line, which must
# name every feature of the architecture's marking. Shared by the configure-time toolchain probe
# (cmake/IsolineOptions.cmake) and the install-control-flow-marked and control-flow-note-reader tests
# (tests/cmake/), in project and script mode alike.

include_guard(GLOBAL)

# The markings, one row each: what the note's feature line starts with, the features it must name, the flag that
# marks an object and the one that leaves it unmarked, and the linker's report of unmarked inputs with the line
# that report prints. A new architecture is a new row.
#
# X86Cet: Intel CET, indirect branch tracking and the shadow stack.
# Arm64BranchProtection: BTI landing pads and PAC return signing. -mbranch-protection=standard also asks GCS
# (Clang 20+, GCC 15+), which the note carries where every input has it; it is not required, since no shipping
# GCC carries it in its own crtbeginS.o and crtendS.o (libgcc's startup objects, not glibc's) yet, and
# requiring it would leave BTI and PAC unmarked too.
set(isolineMarkingX86CetNote "x86 feature: ")
set(isolineMarkingX86CetFeatures IBT SHSTK)
set(isolineMarkingX86CetFlag "-fcf-protection=full")
set(isolineMarkingX86CetUnmarkedFlag "-fcf-protection=none")
set(isolineMarkingX86CetReport "-Wl,-z,cet-report=warning")
set(isolineMarkingArm64BranchProtectionNote "[Aa][Aa]rch64 feature: ")
set(isolineMarkingArm64BranchProtectionFeatures BTI PAC)
set(isolineMarkingArm64BranchProtectionFlag "-mbranch-protection=standard")
set(isolineMarkingArm64BranchProtectionUnmarkedFlag "-mbranch-protection=none")
set(isolineMarkingArm64BranchProtectionReport "-Wl,-z,bti-report=warning")
set(isolineMarkings X86Cet Arm64BranchProtection)

# isoline_marking_row(<marking> <prefix>)
# Sets <prefix>Note, <prefix>Features, <prefix>Flag, <prefix>UnmarkedFlag and <prefix>Report to <marking>'s row.
# An unknown marking is a fatal error.
function(isoline_marking_row marking prefix)
    if(NOT marking IN_LIST isolineMarkings)
        message(FATAL_ERROR "isoline_marking_row: '${marking}' is none of ${isolineMarkings}")
    endif()
    foreach(column IN ITEMS Note Features Flag UnmarkedFlag Report)
        set(${prefix}${column} "${isolineMarking${marking}${column}}" PARENT_SCOPE)
    endforeach()
endfunction()

# isoline_unmarked_objects(<marking> <readelf> <library> <unmarkedVar> <countVar>)
# Reads `<readelf> -n --wide <library>`: an archive's every member, a shared library itself. Sets <unmarkedVar>
# to the objects whose note lacks one of <marking>'s features (an archive's as "<archive>(<member>)") and
# <countVar> to the objects read. A readelf that fails is a fatal error.
function(isoline_unmarked_objects marking readelf library unmarkedVar countVar)
    isoline_marking_row(${marking} row)
    execute_process(COMMAND "${readelf}" -n --wide "${library}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE notes ERROR_VARIABLE err)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "isoline_unmarked_objects: ${readelf} -n ${library} failed (exit ${status}):\n${err}")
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
        elseif(line MATCHES "${rowNote}([A-Z, ]*)")
            string(REPLACE ", " ";" features "${CMAKE_MATCH_1}")
            set(isMarked ON)
            foreach(feature IN LISTS rowFeatures)
                if(NOT feature IN_LIST features)
                    set(isMarked OFF)
                endif()
            endforeach()
        endif()
    endforeach()
    set(${unmarkedVar} "${unmarked}" PARENT_SCOPE)
    set(${countVar} "${count}" PARENT_SCOPE)
endfunction()

# isoline_probe_marking(<marking> <compiler> <flags> <readelf> <directory> <outcomeVar> <reasonVar>)
# Links a one-function shared library with <compiler> under <flags> (a cross build's target, sysroot and
# linker among them) and <marking>'s flag in <directory>, and reads its note: whether the toolchain delivers a
# marked shared library at all. A library's note is the AND of all its inputs, the toolchain's own (crti.o,
# crtn.o, crtbeginS.o, libgcc) among them, so one unmarked object of the toolchain's leaves every library
# unmarked, however Isoline's objects are compiled. Sets <outcomeVar> to Marked or UnmarkedByToolchain, and
# <reasonVar> to what the linker's report names (or the failure) when unmarked. A <readelf> that names nothing
# (empty, find_program's <var>-NOTFOUND, or no file) reads no note: UnmarkedByToolchain, "no readelf", so that
# marking is off visibly rather than the configure failing.
function(isoline_probe_marking marking compiler flags readelf directory outcomeVar reasonVar)
    isoline_marking_row(${marking} row)
    if(NOT readelf OR NOT EXISTS "${readelf}")
        set(${outcomeVar} UnmarkedByToolchain PARENT_SCOPE)
        set(${reasonVar} "no readelf (found '${readelf}'), so no note can be read" PARENT_SCOPE)
        return()
    endif()
    file(MAKE_DIRECTORY "${directory}")
    file(WRITE "${directory}/probe.c" "int isolineMarkingProbe(int value) { return value + 1; }\n")
    separate_arguments(flagList NATIVE_COMMAND "${flags}")
    execute_process(COMMAND "${compiler}" ${flagList} ${rowFlag} -fPIC -shared "${directory}/probe.c"
                            -o "${directory}/libprobe.so" ${rowReport}
                    WORKING_DIRECTORY "${directory}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL 0)
        set(${outcomeVar} UnmarkedByToolchain PARENT_SCOPE)
        set(${reasonVar} "the probe library did not link (exit ${status}): ${err}" PARENT_SCOPE)
        return()
    endif()
    isoline_unmarked_objects(${marking} "${readelf}" "${directory}/libprobe.so" unmarked count)
    if(NOT unmarked)
        set(${outcomeVar} Marked PARENT_SCOPE)
        set(${reasonVar} "" PARENT_SCOPE)
        return()
    endif()
    # The linker names each unmarked input: GNU ld "<object>: warning: missing IBT and SHSTK properties", lld
    # "warning: <object>: -z bti-report: file does not have GNU_PROPERTY_AARCH64_FEATURE_1_BTI property".
    string(REGEX MATCHALL "[^\n]*warning: [^\n]*(missing|does not have)[^\n]*" culprits "${out}\n${err}")
    list(TRANSFORM culprits REPLACE "^.*ld[^:]*: " "")
    list(REMOVE_DUPLICATES culprits)
    list(JOIN culprits "; " culpritText)
    if(culpritText STREQUAL "")
        set(culpritText "the linker named no input")
    endif()
    set(${outcomeVar} UnmarkedByToolchain PARENT_SCOPE)
    set(${reasonVar} "${culpritText}" PARENT_SCOPE)
endfunction()
