# SPDX-License-Identifier: Apache-2.0
#
# How many executables a Linux build links at once: what the machine's memory holds. Ninja otherwise runs one
# link per processor, and the test executables, which come up for linking together at a build's end, take several
# times a compile's memory each. A GitHub runner (4 processors, 16 GB) linked four at once and ran out: it was shut down
# in the middle of the build, with exit 143 and no error of the build's own (docs/ci.md, "Room for a hosted build").
#
# isoline_links_at_once() decides, isoline_apply_link_pool() asks the machine and sets the pool. Tested by
# tests/cmake/link-pool_test.cmake.

include_guard(GLOBAL)

# The memory one link is given, in MiB: the largest link's peak, isoline_wasi_memory_test's with ASan and GNU ld 2.42
# (7,593,380 KB, 2026-12-26). Thirteen of that tree's links take over 4 GB. Two at once fit a GitHub runner: relinking
# the tree on 4 processors in 14 GiB, two at once swapped 0.2 GB, four at once 8 GB, for 529 seconds against 451.
set(ISOLINE_LINK_MEMORY_MIB 7420)

## @brief Sets @p result to the number of links a machine with @p memoryMib of memory runs at once, one at least: two
## where its whole memory holds two, more only as far as half of it does. A runner has nothing else to do, a larger
## machine has: six links at once beside other builds ran a 46 GB one out of memory (2026-12-26).
function(isoline_links_at_once memoryMib result)
    math(EXPR links "${memoryMib} / ${ISOLINE_LINK_MEMORY_MIB}")
    if(links GREATER 2)
        math(EXPR links "${memoryMib} / 2 / ${ISOLINE_LINK_MEMORY_MIB}")
        if(links LESS 2)
            set(links 2)
        endif()
    endif()
    if(links LESS 1)
        set(links 1)
    endif()
    set(${result} ${links} PARENT_SCOPE)
endfunction()

## @brief Puts every link of the build into a Ninja pool of isoline_links_at_once() jobs. Does nothing where the
## caller chose job pools (CMAKE_JOB_POOLS, CMAKE_JOB_POOL_LINK), with a generator that has none, and on another
## system than Linux, whose linkers take less. A macro: CMAKE_JOB_POOL_LINK is the including directory's.
macro(isoline_apply_link_pool)
    if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
       AND NOT DEFINED CMAKE_JOB_POOLS AND NOT DEFINED CMAKE_JOB_POOL_LINK)
        cmake_host_system_information(RESULT _isolineMemory QUERY TOTAL_PHYSICAL_MEMORY)
        isoline_links_at_once("${_isolineMemory}" _isolineLinks)
        set_property(GLOBAL APPEND PROPERTY JOB_POOLS "isoline_link=${_isolineLinks}")
        set(CMAKE_JOB_POOL_LINK isoline_link)
        message(STATUS "[isoline] Links at once: ${_isolineLinks} (${_isolineMemory} MiB of memory)")
        unset(_isolineLinks)
        unset(_isolineMemory)
    endif()
endmacro()
