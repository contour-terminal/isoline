# SPDX-License-Identifier: Apache-2.0

# The ahead-of-time cache, isoline::cache: engine-free, so that an embedder's process that never runs the
# engine (Contour's main process) derives keys and checks objects with it. It links core-cpp and nothing of
# the engine; isoline_core will link it, never the reverse. Its BuildIdentity.cpp is generated at build
# time from BuildIdentity.cpp.in by isoline_build_identity() (cmake/IsolineBuildIdentity.cmake), which
# src/isoline/CMakeLists.txt calls once every target of the engine exists.
add_library(isoline_cache STATIC)
add_library(isoline::cache ALIAS isoline_cache)
target_sources(isoline_cache
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            BuildIdentity.hpp
            Digest.hpp
            KeyError.hpp
            KeyId.hpp
            MacKey.hpp
    PRIVATE
        MacKey.cpp)
target_link_libraries(isoline_cache PUBLIC core::base)
isoline_apply_target_policy(isoline_cache)
isoline_apply_language_features(isoline_cache)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the cache's test binary.
    file(GLOB isolineCacheTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_cache_test ${isolineCacheTestSources})
    target_link_libraries(isoline_cache_test PRIVATE isoline::cache Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_cache_test TEST)
    add_test(NAME isoline_cache_test COMMAND isoline_cache_test)
    set_tests_properties(isoline_cache_test PROPERTIES LABELS unit TIMEOUT 120)
endif()
