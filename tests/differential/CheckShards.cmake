# SPDX-License-Identifier: Apache-2.0
#
# isoline_differential_test.shards: that the unit run's shards (CMakeLists.txt's isolineDifferentialShards) list
# every case of the unit run, each in one shard alone, so that no new case is left out of ctest.
#
#   cmake -DBINARY=<test binary> -DEMULATOR=<emulator, or empty> -DFULL=<the unit run's test spec>
#         -P CheckShards.cmake -- <shard spec>...

cmake_minimum_required(VERSION 3.25)

function(listCases spec outputVariable)
    execute_process(COMMAND ${EMULATOR} "${BINARY}" "${spec}" --list-tests --verbosity quiet
                    OUTPUT_VARIABLE listing RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "listing '${spec}' failed: ${status}")
    endif()
    string(REPLACE "\r" "" listing "${listing}")
    string(STRIP "${listing}" listing)
    string(REPLACE "\n" ";" cases "${listing}")
    set(${outputVariable} "${cases}" PARENT_SCOPE)
endfunction()

listCases("${FULL}" expected)
set(listed)
set(index 0)
set(afterDashes OFF)
while(index LESS CMAKE_ARGC)
    set(argument "${CMAKE_ARGV${index}}")
    if(afterDashes)
        listCases("${argument}" cases)
        list(APPEND listed ${cases})
    elseif(argument STREQUAL "--")
        set(afterDashes ON)
    endif()
    math(EXPR index "${index} + 1")
endwhile()

list(LENGTH expected expectedCount)
list(LENGTH listed listedCount)
set(sortedListed ${listed})
list(SORT sortedListed)
set(sortedExpected ${expected})
list(SORT sortedExpected)
if(NOT sortedListed STREQUAL sortedExpected)
    set(missing ${expected})
    list(REMOVE_ITEM missing ${listed})
    message(FATAL_ERROR
            "the shards list ${listedCount} cases, the unit run ${expectedCount}; not in any shard: ${missing}")
endif()
message(STATUS "${expectedCount} cases, each in one shard")
