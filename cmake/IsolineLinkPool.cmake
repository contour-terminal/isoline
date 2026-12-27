# SPDX-License-Identifier: Apache-2.0
#
# How many executables a Linux build links at once: what the memory it may use holds. Ninja otherwise runs one
# link per processor, and the test executables, which come up for linking together at a build's end, take several
# times a compile's memory each. A GitHub runner (4 processors, 16 GB) linked four at once and ran out: it was shut down
# in the middle of the build, with exit 143 and no error of the build's own (docs/ci.md, "Room for a hosted build").
#
# isoline_memory_within() and isoline_links_at_once() decide, isoline_apply_link_pool() asks the machine and sets the
# pool. Tested by tests/cmake/link-pool_test.cmake.

include_guard(GLOBAL)

# The memory one link is given, in MiB, a little over the largest link's peak: isoline_c_test's in a gcc-14 debug build,
# 8.4 GB. The largest ASan link takes 7.8 GB (isoline_wasi_memory_test, GNU ld 2.42, 2026-12-26), and thirteen of that
# tree's links take over 4 GB. A GitHub runner (15.6 GiB) so links one at a time: two of the largest at once, 16.5 GB,
# would not fit beside the system, and the container jobs have no added swap.
set(ISOLINE_LINK_MEMORY_MIB 8200)

# Where Linux says how much memory this process's cgroup may use, in bytes: cgroup v2, then v1.
set(ISOLINE_CGROUP_LIMIT_FILES /sys/fs/cgroup/memory.max /sys/fs/cgroup/memory/memory.limit_in_bytes)

## @brief Sets @p result to the memory a build may use, in MiB: the machine's @p physicalMib, or the smallest of the
## further arguments, limits in bytes, that is smaller. A limit that is no number (cgroup v2's "max", an absent file's
## nothing) is none, and so is one beyond the machine's memory (cgroup v1's for "unlimited").
function(isoline_memory_within physicalMib result)
    set(memory ${physicalMib})
    foreach(limit IN LISTS ARGN)
        if(limit MATCHES "^[0-9]+$")
            math(EXPR limitMib "${limit} / 1048576")
            if(limitMib LESS memory)
                set(memory ${limitMib})
            endif()
        endif()
    endforeach()
    set(${result} ${memory} PARENT_SCOPE)
endfunction()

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

## @brief Puts every link of the build into a Ninja pool of isoline_links_at_once() jobs, sized by the machine's
## memory within the cgroup's limit and ISOLINE_MEMORY_LIMIT_BYTES, the environment's: a self-hosted runner slot's,
## whose container need not show its cgroup's (.github/runner/host/isoline-runner-supervise). Does nothing where the
## caller chose job pools (CMAKE_JOB_POOLS, CMAKE_JOB_POOL_LINK), with a generator that has none, and on another
## system than Linux, whose linkers take less. A macro: CMAKE_JOB_POOL_LINK is the including directory's.
macro(isoline_apply_link_pool)
    if(CMAKE_GENERATOR MATCHES "Ninja" AND CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
       AND NOT DEFINED CMAKE_JOB_POOLS AND NOT DEFINED CMAKE_JOB_POOL_LINK)
        cmake_host_system_information(RESULT _isolineMemory QUERY TOTAL_PHYSICAL_MEMORY)
        set(_isolineLimits "$ENV{ISOLINE_MEMORY_LIMIT_BYTES}")
        foreach(_isolineFile IN LISTS ISOLINE_CGROUP_LIMIT_FILES)
            if(EXISTS "${_isolineFile}")
                file(READ "${_isolineFile}" _isolineLimit)
                string(STRIP "${_isolineLimit}" _isolineLimit)
                list(APPEND _isolineLimits "${_isolineLimit}")
            endif()
        endforeach()
        isoline_memory_within("${_isolineMemory}" _isolineMemory ${_isolineLimits})
        isoline_links_at_once("${_isolineMemory}" _isolineLinks)
        set_property(GLOBAL APPEND PROPERTY JOB_POOLS "isoline_link=${_isolineLinks}")
        set(CMAKE_JOB_POOL_LINK isoline_link)
        message(STATUS "[isoline] Links at once: ${_isolineLinks} (${_isolineMemory} MiB of memory)")
        unset(_isolineLinks)
        unset(_isolineMemory)
        unset(_isolineLimits)
        unset(_isolineLimit)
        unset(_isolineFile)
    endif()
endmacro()
