# SPDX-License-Identifier: Apache-2.0
#
# isoline_add_sharded_test(): a Catch2 test binary's cases split over several CTest entries, so that a slow
# host (s390x under qemu-user) runs them side by side and no one entry nears its timeout.
#
# Catch2 shards the list of cases in the order it runs them, and that order is random by default (seeded per
# process from 3.9 on): shards of a randomly ordered list overlap and miss cases. Every shard therefore runs
# in declaration order; a shard that selects no case fails as it is (Catch2 3 exits 2 when no test ran, so
# version 2's `--warn NoTests` is neither needed nor accepted). Beside the shards, the lint
# entry <NAME>.partition (cmake/IsolineShardedTestCheck.cmake) lists each shard's cases and fails unless
# together they are the unsharded list exactly: none missing, none twice.

set(isolineShardedTestCheck "${CMAKE_CURRENT_LIST_DIR}/IsolineShardedTestCheck.cmake")

# Adds the CTest entries <NAME>.0 to <NAME>.<SHARDS - 1>, each running TARGET with ARGS on its shard, with
# LABELS and TIMEOUT (default 600 seconds), and the lint entry <NAME>.partition.
function(isoline_add_sharded_test)
    cmake_parse_arguments(PARSE_ARGV 0 sharded "" "NAME;TARGET;SHARDS;TIMEOUT" "ARGS;LABELS")
    if(NOT sharded_NAME OR NOT sharded_TARGET OR NOT sharded_SHARDS)
        message(FATAL_ERROR "isoline_add_sharded_test: NAME, TARGET and SHARDS are required")
    endif()
    if(NOT sharded_TIMEOUT)
        set(sharded_TIMEOUT 600)
    endif()
    set(order --order decl)
    math(EXPR lastShard "${sharded_SHARDS} - 1")
    foreach(shard RANGE ${lastShard})
        add_test(NAME ${sharded_NAME}.${shard}
                 COMMAND ${sharded_TARGET} ${sharded_ARGS} ${order} --shard-count ${sharded_SHARDS}
                         --shard-index ${shard})
        set_tests_properties(${sharded_NAME}.${shard} PROPERTIES LABELS "${sharded_LABELS}"
                                                                 TIMEOUT ${sharded_TIMEOUT})
    endforeach()
    # A list does not survive a -D argument: the emulator's and the arguments' elements travel |-separated.
    string(REPLACE ";" "|" emulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
    string(REPLACE ";" "|" arguments "${sharded_ARGS};${order}")
    add_test(NAME ${sharded_NAME}.partition
             COMMAND "${CMAKE_COMMAND}" "-DBINARY=$<TARGET_FILE:${sharded_TARGET}>" "-DEMULATOR=${emulator}"
                     "-DARGUMENTS=${arguments}" "-DSHARDS=${sharded_SHARDS}" -P "${isolineShardedTestCheck}")
    set_tests_properties(${sharded_NAME}.partition PROPERTIES LABELS lint TIMEOUT 120)
endfunction()
