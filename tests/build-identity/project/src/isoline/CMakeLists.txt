# SPDX-License-Identifier: Apache-2.0

add_library(isoline_core STATIC Engine.cpp)
target_sources(isoline_core
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/include"
        FILES
            Engine.hpp
            "${PROJECT_BINARY_DIR}/include/isoline/Listed.hpp")
target_include_directories(isoline_core PRIVATE "${PROJECT_BINARY_DIR}/unlisted")

# A consumer, whose private header the engine includes; a library in a static-library cycle with the
# engine; and the identity's own target, which the engine links: the last two are the engine's.
add_subdirectory(text)
add_subdirectory(cycle)
add_subdirectory(cache)
target_link_libraries(isoline_core PRIVATE isoline_cycle isoline_cache)
# An object library whose objects the engine takes without linking it.
add_subdirectory(kernel)
target_sources(isoline_core PRIVATE $<TARGET_OBJECTS:isoline_kernel>)

isoline_build_identity(TARGET isoline_cache ROOT isoline_core)
