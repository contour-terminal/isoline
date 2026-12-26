# SPDX-License-Identifier: Apache-2.0
#
# WasiBindings.noInternalLinkage (P14a D4): no generated header defines an entity of internal linkage.
#
#   cmake "-DHEADERS=<h>|<h>…" "-DNM=<nm or empty>" "-DOBJECTS=<o>|<o>…" -P NoInternalLinkage_test.cmake
#
# The text: no line of a header starts a namespace-scope `static` (generated code indents what a class holds, so a
# namespace-scope declaration starts its line) and none opens an unnamed namespace. The objects, where NM is set: no
# local text, data or bss symbol in a one-header object but those the compiler's instrumentation adds.

string(REPLACE "|" ";" headers "${HEADERS}")
string(REPLACE "|" ";" objects "${OBJECTS}")
set(findings "")
foreach(header IN LISTS headers)
    file(STRINGS "${header}" lines)
    foreach(line IN LISTS lines)
        if(line MATCHES "^static[ \t]" OR line MATCHES "^(inline[ \t]+)?namespace[ \t]*({|$)")
            string(APPEND findings "  ${header}: ${line}\n")
        endif()
    endforeach()
endforeach()

if(NOT NM STREQUAL "")
    foreach(object IN LISTS objects)
        # A one-header object's name is the header's: bindings-check/<identifier>.cpp.o; wasi:http's sources are not.
        if(NOT object MATCHES "bindings-check")
            continue()
        endif()
        execute_process(COMMAND "${NM}" "${object}" RESULT_VARIABLE status OUTPUT_VARIABLE symbols ERROR_VARIABLE errors)
        if(NOT status EQUAL 0)
            message(FATAL_ERROR "${NM} ${object} failed (${status}):\n${errors}")
        endif()
        string(REPLACE "\n" ";" symbols "${symbols}")
        foreach(symbol IN LISTS symbols)
            if(symbol MATCHES "^[0-9a-fA-F ]* ([tdbr]) (.*)$")
                set(name "${CMAKE_MATCH_2}")
                # What the sanitizers, coverage and the compiler's own bookkeeping add to any object; Mach-O prefixes
                # each name with an underscore and labels a section's start ltmp<N>.
                if(name MATCHES "^_?(asan\\.|__asan|__ubsan|__sancov|__llvm|__profc|__profd|__covrec|\\.L|\\$)" OR name MATCHES "^ltmp[0-9]+$")
                    continue()
                endif()
                # A standard library template instantiated over a closure type of a namespace-scope lambda (std::
                # is_invocable_v, std::__detail::__destructible): GCC 16 with modules emits these as local symbols.
                # They are the standard library's entities, not the header's; the header's own would be named
                # outside std.
                if(name MATCHES "^_?_Z(St|NSt)")
                    continue()
                endif()
                string(APPEND findings "  ${object}: ${symbol}\n")
            endif()
        endforeach()
    endforeach()
endif()

if(findings)
    message(FATAL_ERROR "Generated WASI bindings define entities of internal linkage:\n${findings}")
endif()
