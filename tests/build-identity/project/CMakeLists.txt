# SPDX-License-Identifier: Apache-2.0
#
# The build identity's negative fixture (tests/build-identity/check-fixture-project.cmake): a small engine
# whose identity must be complete in every way below but one per planted file, which the completeness lint
# must report. Configured with Ninja Multi-Config, so that the configuration the manifest names is the
# build's $<CONFIG>, not CMAKE_BUILD_TYPE (empty there).
cmake_minimum_required(VERSION 3.25)
project(isoline_build_identity_fixture LANGUAGES CXX)

include("${ISOLINE_SOURCE_DIR}/cmake/IsolineBuildIdentity.cmake")

set(ISOLINE_FIXTURE_OPTION ON CACHE BOOL "An option of the fixture, which the identity must name")

# A generated header in the engine's header set, and one the engine includes that no header set lists.
configure_file(src/isoline/Listed.hpp.in "${PROJECT_BINARY_DIR}/include/isoline/Listed.hpp" @ONLY)
configure_file(src/isoline/Unlisted.hpp.in "${PROJECT_BINARY_DIR}/unlisted/isoline/Unlisted.hpp" @ONLY)

add_subdirectory(src/isoline)
