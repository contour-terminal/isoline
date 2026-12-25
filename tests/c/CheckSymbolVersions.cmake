# SPDX-License-Identifier: Apache-2.0
#
# abi.symbolVersionsPresent: every symbol of the list is exported by the ELF library at the ABI's version node
# (readelf --dyn-syms shows it as name@@NODE), so a loader binds it to this ABI, and a later minor that adds
# symbols adds a node beside it (plan P17a, D8).
#
#   cmake -DTOOL=<readelf> -DLIBRARY=<library> -DLIST=<exported-symbols.txt> -DNODE=<ISOLINE_C_0.minor> -P CheckSymbolVersions.cmake

cmake_minimum_required(VERSION 3.25) # Script mode has no project policies: IN_LIST needs CMP0057.

foreach(argument IN ITEMS TOOL LIBRARY LIST NODE)
    if(NOT DEFINED ${argument})
        message(FATAL_ERROR "CheckSymbolVersions: -D${argument}=... is required")
    endif()
endforeach()
execute_process(COMMAND "${TOOL}" --dyn-syms --wide "${LIBRARY}" OUTPUT_VARIABLE table RESULT_VARIABLE status)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "CheckSymbolVersions: ${TOOL} --dyn-syms ${LIBRARY} failed (${status})")
endif()
string(REGEX MATCHALL "[A-Za-z_][A-Za-z0-9_]*@@[A-Za-z0-9_.]+" versioned "${table}")
file(STRINGS "${LIST}" symbols REGEX "^[a-z]")
set(missing "")
foreach(symbol IN LISTS symbols)
    if(NOT "${symbol}@@${NODE}" IN_LIST versioned)
        list(APPEND missing "${symbol}")
    endif()
endforeach()
if(missing)
    list(LENGTH missing count)
    list(JOIN missing "\n  " missingLines)
    message(FATAL_ERROR "CheckSymbolVersions: ${count} symbol(s) not at ${NODE}:\n  ${missingLines}")
endif()
list(LENGTH symbols count)
message(STATUS "CheckSymbolVersions: all ${count} symbol(s) at ${NODE}")
