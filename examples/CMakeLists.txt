# SPDX-License-Identifier: Apache-2.0
#
# Isoline's examples: programs that embed Isoline, as a project outside its tree would.
#
# Each builds in two ways:
#   - inside Isoline's tree, with ISOLINE_BUILD_EXAMPLES (on in every developer build), against the targets the
#     tree defines, with Isoline's own warnings, sanitizers and clang-tidy;
#   - on its own, against an installed Isoline:
#       cmake -S examples -B build -DCMAKE_PREFIX_PATH=<isoline's install prefix>
#     which finds the package as any embedder does (find_package(isoline CONFIG)).

cmake_minimum_required(VERSION 3.25)

if(NOT TARGET isoline::core)
    # --8<-- [start:installed]
    project(isoline_examples LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    find_package(isoline 0.1 CONFIG REQUIRED COMPONENTS core text)
    # --8<-- [end:installed]
    enable_testing()
endif()

## @brief Gives an example @p target the treatment of Isoline's own targets when built inside its tree (warnings,
## -Werror, sanitizers, clang-tidy); standalone, only the usual warnings.
##
## isoline_example_policy(<target>)
function(isoline_example_policy target)
    if(COMMAND isoline_apply_target_policy)
        isoline_apply_target_policy(${target})
    elseif(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

include("${CMAKE_CURRENT_LIST_DIR}/cmake/IsolineDocExamples.cmake")

add_subdirectory(hello)
add_subdirectory(website)

# Every file a page of the website may show, and the CTest that holds it (scripts/check-site-pages.py reads it).
isoline_write_doc_examples_manifest("${PROJECT_BINARY_DIR}/docs-examples-manifest.txt" "${PROJECT_SOURCE_DIR}")
