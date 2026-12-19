# SPDX-License-Identifier: Apache-2.0
#
# isoline-benchmark-wamr: the WAMR runner of the benchmarks, one build per WAMR variant (../CMakeLists.txt
# builds this project as an external project per row of its variant table). It adds WAMR's source tree
# as Contour does (CPM's add_subdirectory, with the variant's options set first) and links its vmlib.
#
#   -D WAMR_SOURCE_DIR=<WAMR's source, patched as the variant asks>
#   -D ISOLINE_WAMR_OPTIONS_FILE=<a file setting ISOLINE_WAMR_OPTIONS_VARIABLE>   (empty: WAMR's defaults)
#   -D ISOLINE_WAMR_OPTIONS_VARIABLE=<the list variable that file sets>
#   -D ISOLINE_WAMR_VARIANT=<the variant's name, which the runner reports>
cmake_minimum_required(VERSION 3.25)
project(isoline-benchmark-wamr LANGUAGES C CXX)
# WAMR's native call trampoline is assembly: MASM's under MSVC (invokeNative_em64.asm), GNU's elsewhere.
if(MSVC)
    enable_language(ASM_MASM)
else()
    enable_language(ASM)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

foreach(required IN ITEMS WAMR_SOURCE_DIR ISOLINE_WAMR_VARIANT)
    if(NOT ${required})
        message(FATAL_ERROR "isoline-benchmark-wamr needs -D ${required}=...")
    endif()
endforeach()

if(ISOLINE_WAMR_OPTIONS_FILE)
    include("${ISOLINE_WAMR_OPTIONS_FILE}")
    foreach(option IN LISTS ${ISOLINE_WAMR_OPTIONS_VARIABLE})
        string(REPLACE " " ";" option "${option}")
        list(GET option 0 name)
        list(GET option 1 value)
        set(${name} ${value} CACHE INTERNAL "Set from ${ISOLINE_WAMR_OPTIONS_FILE}")
    endforeach()
else()
    set(BUILD_SHARED_LIBS OFF CACHE INTERNAL "A static WAMR, as every variant links")
endif()

# WAMR names its platform after the host's system: the target's, for a cross build (Windows from Linux), as a
# native build on the target gets.
if(NOT DEFINED WAMR_BUILD_PLATFORM)
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" WAMR_BUILD_PLATFORM)
endif()

add_subdirectory("${WAMR_SOURCE_DIR}" wamr EXCLUDE_FROM_ALL SYSTEM)
# WASI's sources are C11 (alignof), which WAMR's root CMakeLists (C99) leaves to its products: its Windows one
# (product-mini/platforms/windows) sets C11 and MSVC's C11 atomics, done here for MSVC alike.
if(MSVC)
    set_target_properties(vmlib PROPERTIES C_STANDARD 11)
    target_compile_options(vmlib PRIVATE /experimental:c11atomics)
endif()

add_executable(isoline-benchmark-wamr WamrBenchmarkRunner.cpp)
target_link_libraries(isoline-benchmark-wamr PRIVATE vmlib)
target_compile_definitions(isoline-benchmark-wamr PRIVATE ISOLINE_WAMR_VARIANT="${ISOLINE_WAMR_VARIANT}")
# vmlib is static here, while wasm_export.h declares its API dllimport under MSVC: its calls link directly.
if(MSVC)
    target_compile_definitions(isoline-benchmark-wamr PRIVATE WASM_RUNTIME_API_EXTERN=)
endif()

# The threads benchmarks' runner (P21 D13), in the variant built with shared memories (wamr-threads).
if(WAMR_BUILD_SHARED_MEMORY)
    find_package(Threads REQUIRED)
    add_executable(isoline-threads-wamr WamrThreadsRunner.cpp)
    target_link_libraries(isoline-threads-wamr PRIVATE vmlib Threads::Threads)
endif()
