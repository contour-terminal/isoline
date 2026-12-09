# SPDX-License-Identifier: Apache-2.0
#
# Checks that a Mach-O executable exports no symbol beyond ALLOWED: cmake -DNM=<nm> -DEXECUTABLE=<path>
# -DALLOWED=<symbol;...> -P CheckExecutableExports.cmake.
#
# On Apple platforms an executable exports every global symbol unless told otherwise, and dyld coalesces each
# exported weak definition (every C++ inline function and template instantiation) across all loaded images at
# every launch. For the isoline tool that was 2,119 binds and about 9 ms of every start, spent before main().
# The tool exports main alone (src/isoline/cli/CMakeLists.txt); this check keeps it so.

foreach(required NM EXECUTABLE ALLOWED)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "CheckExecutableExports: ${required} is not set")
    endif()
endforeach()

# -g: external symbols only; -U: defined ones only; -j: names alone.
execute_process(COMMAND "${NM}" -g -U -j "${EXECUTABLE}"
                OUTPUT_VARIABLE listing
                ERROR_VARIABLE errors
                RESULT_VARIABLE status)
if(NOT status EQUAL 0)
    message(FATAL_ERROR "CheckExecutableExports: ${NM} could not read ${EXECUTABLE}: ${errors}")
endif()

string(REPLACE "\n" ";" exported "${listing}")
list(FILTER exported EXCLUDE REGEX "^$")
if(NOT exported)
    message(FATAL_ERROR "CheckExecutableExports: ${NM} lists no export of ${EXECUTABLE}, not even main")
endif()
set(extra ${exported})
list(REMOVE_ITEM extra ${ALLOWED})
list(LENGTH extra extraCount)
if(extraCount GREATER 0)
    list(SUBLIST extra 0 10 firstExtras)
    list(JOIN firstExtras "\n  " shown)
    message(FATAL_ERROR "CheckExecutableExports: ${EXECUTABLE} exports ${extraCount} symbols beyond "
                        "${ALLOWED}, the first of them:\n  ${shown}")
endif()
message(STATUS "CheckExecutableExports: ${EXECUTABLE} exports ${exported} alone")
