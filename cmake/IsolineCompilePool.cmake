# SPDX-License-Identifier: Apache-2.0
#
# How many of the compiles that take the most memory a Linux build runs at once: what half the memory it may use holds.
# Every other compile keeps a processor each. A GitHub runner (4 processors, 16 GB) compiled both files below at once,
# in two builds that had 0.6 and 0.9 GiB left (docs/ci.md, "Room for a hosted build").
#
# isoline_heavy_compiles_at_once() decides, isoline_apply_compile_pool() asks the machine and makes the pool, and
# isoline_pool_heavy_compiles() puts a target's heavy files into it. Tested by tests/cmake/compile-pool_test.cmake.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/IsolineLinkPool.cmake")

# The sources whose compiles take several times any other's memory, relative to src/isoline: each instantiates a step
# interpreter for every row of StepRows.def. Peak working sets, estimated on Windows with clang++ 22 and clang-asan's
# -O0, -g, ASan and UBSan (2026-12-31): 4632 MiB (x86_64) and 4305 (arm64). The third largest of isoline_core's 208
# took 1721, the dispatch files of interpreter/ up to 1054, and the median 566.
set(ISOLINE_HEAVY_COMPILES
    compiler/x86_64/StepInterpreter.cpp
    compiler/arm64/StepInterpreter.cpp)

# The memory one of them is given, in MiB: a little over the larger estimate.
set(ISOLINE_HEAVY_COMPILE_MEMORY_MIB 4700)

## @brief Sets @p result to the number of heavy compiles a machine with @p memoryMib of memory runs at once: as many as
## half of it holds, one at least. The other half is for the compiles and the link beside them.
function(isoline_heavy_compiles_at_once memoryMib result)
    math(EXPR compiles "${memoryMib} / 2 / ${ISOLINE_HEAVY_COMPILE_MEMORY_MIB}")
    if(compiles LESS 1)
        set(compiles 1)
    endif()
    set(${result} ${compiles} PARENT_SCOPE)
endfunction()

## @brief Makes the Ninja pool of isoline_heavy_compiles_at_once() jobs, sized by isoline_build_memory(), for
## isoline_pool_heavy_compiles(). Does nothing where the caller chose job pools (CMAKE_JOB_POOLS,
## CMAKE_JOB_POOL_COMPILE), with a generator that has none, and on another system than Linux. Before CMake 4.2 it makes
## none of more than one job, which isoline_pool_heavy_compiles() could not apply.
function(isoline_apply_compile_pool)
    if(NOT CMAKE_GENERATOR MATCHES "Ninja" OR NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux"
       OR DEFINED CMAKE_JOB_POOLS OR DEFINED CMAKE_JOB_POOL_COMPILE)
        return()
    endif()
    isoline_build_memory(memory)
    isoline_heavy_compiles_at_once("${memory}" compiles)
    if(CMAKE_VERSION VERSION_LESS 4.2 AND compiles GREATER 1)
        message(STATUS "[isoline] Heavy compiles at once: not limited (${compiles} would be, by CMake 4.2 or later)")
        return()
    endif()
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS "isoline_heavy_compile=${compiles}")
    set_property(GLOBAL PROPERTY ISOLINE_HEAVY_COMPILES_AT_ONCE ${compiles})
    message(STATUS "[isoline] Heavy compiles at once: ${compiles} (${memory} MiB of memory)")
endfunction()

## @brief Limits @p target's compiles of ISOLINE_HEAVY_COMPILES, sources below @p sourceRoot, to the pool, where
## isoline_apply_compile_pool() made one.
##
## A source file has a pool of its own since CMake 4.2 alone (JOB_POOL_COMPILE), and the runner images have 3.31.
## There a pool of one is a chain instead: each file's object depends on the one before it, a target's first on the
## last of the target this was called for before, which must not depend on @p target. The chain costs a rebuild of
## the later files when an earlier one changes, and an earlier one that fails hides the later ones' errors. It names
## objects as those releases of CMake do; a wrong name would be an error of Ninja's.
function(isoline_pool_heavy_compiles target sourceRoot)
    get_property(compiles GLOBAL PROPERTY ISOLINE_HEAVY_COMPILES_AT_ONCE)
    if(NOT compiles)
        return()
    endif()
    list(TRANSFORM ISOLINE_HEAVY_COMPILES PREPEND "${sourceRoot}/" OUTPUT_VARIABLE sources)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 4.2)
        set_property(SOURCE ${sources} TARGET_DIRECTORY ${target} PROPERTY JOB_POOL_COMPILE isoline_heavy_compile)
        return()
    endif()
    if(NOT CMAKE_GENERATOR STREQUAL "Ninja" OR CMAKE_UNITY_BUILD)
        return()
    endif()
    get_target_property(sourceDirectory ${target} SOURCE_DIR)
    get_target_property(binaryDirectory ${target} BINARY_DIR)
    get_property(previous GLOBAL PROPERTY ISOLINE_LAST_HEAVY_COMPILE)
    foreach(source IN LISTS sources)
        if(previous)
            set_property(SOURCE "${source}" TARGET_DIRECTORY ${target} APPEND PROPERTY OBJECT_DEPENDS "${previous}")
        endif()
        file(RELATIVE_PATH object "${sourceDirectory}" "${source}")
        string(REPLACE "../" "__/" object "${object}")
        set(previous
            "${binaryDirectory}/CMakeFiles/${target}.dir/${object}${CMAKE_CXX_OUTPUT_EXTENSION}")
    endforeach()
    set_property(GLOBAL PROPERTY ISOLINE_LAST_HEAVY_COMPILE "${previous}")
endfunction()
