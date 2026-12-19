# SPDX-License-Identifier: Apache-2.0
#
# Script mode (cmake -P), registered by isoline_add_sharded_test() (cmake/IsolineShardedTest.cmake): fails
# unless the shards of a Catch2 binary's cases together are its unsharded list exactly.
#
#   -DBINARY=<test binary> -DEMULATOR=<|-separated, may be empty> -DARGUMENTS=<|-separated> -DSHARDS=<count>

cmake_minimum_required(VERSION 3.25)

foreach(required BINARY SHARDS)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "IsolineShardedTestCheck: -D${required}= is required")
    endif()
endforeach()
string(REPLACE "|" ";" emulator "${EMULATOR}")
string(REPLACE "|" ";" arguments "${ARGUMENTS}")

# The names of the cases the binary selects with @p extra after the arguments, one per line, into @p out.
function(listCases out)
    execute_process(COMMAND ${emulator} "${BINARY}" ${arguments} --list-tests --verbosity quiet ${ARGN}
                    RESULT_VARIABLE status OUTPUT_VARIABLE listed ERROR_VARIABLE errors)
    # Catch2 exits with the count of cases listed: any status but a crash's (a string) is a listing.
    if(NOT status MATCHES "^[0-9]+$")
        message(FATAL_ERROR "listing ${BINARY} ${ARGN} failed (${status}): ${errors}")
    endif()
    string(REPLACE "\r" "" listed "${listed}")
    string(REGEX REPLACE "\n$" "" listed "${listed}")
    # A case name may hold a ; but no newline: make the lines a CMake list, its ;s escaped.
    string(REPLACE ";" "\\;" listed "${listed}")
    string(REPLACE "\n" ";" listed "${listed}")
    set(${out} "${listed}" PARENT_SCOPE)
endfunction()

listCases(whole)
list(LENGTH whole wholeCount)
if(wholeCount EQUAL 0)
    message(FATAL_ERROR "${BINARY} ${arguments} lists no case")
endif()

set(sharded "")
math(EXPR lastShard "${SHARDS} - 1")
foreach(shard RANGE ${lastShard})
    listCases(cases --shard-count ${SHARDS} --shard-index ${shard})
    list(APPEND sharded ${cases})
endforeach()

set(missing ${whole})
list(REMOVE_ITEM missing ${sharded})
set(twice ${sharded})
list(REMOVE_DUPLICATES twice)
set(duplicated ${sharded})
foreach(name IN LISTS twice)
    list(FIND duplicated "${name}" first)
    list(REMOVE_AT duplicated ${first})
endforeach()
set(extra ${sharded})
list(REMOVE_ITEM extra ${whole})
list(LENGTH sharded shardedCount)
if(missing OR duplicated OR extra)
    list(JOIN missing "\n  " missingText)
    list(JOIN duplicated "\n  " duplicatedText)
    list(JOIN extra "\n  " extraText)
    message(FATAL_ERROR "the ${SHARDS} shards of ${BINARY} list ${shardedCount} cases against ${wholeCount} unsharded\n"
                        "missing:\n  ${missingText}\nmore than once:\n  ${duplicatedText}\nnot in the whole:\n  ${extraText}")
endif()
message(STATUS "${SHARDS} shards partition the ${wholeCount} cases of ${BINARY}")
