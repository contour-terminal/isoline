# SPDX-License-Identifier: Apache-2.0
#
# The module model, its decoder and its encoder as a library of their own (isoline::binary), for a program that makes
# or reads modules and runs none, on platforms the engines do not support, such as Emscripten. Only with
# ISOLINE_BINARY_ONLY, which builds nothing else: in every other build these sources are isoline_core's.

include("${CMAKE_CURRENT_LIST_DIR}/Sources.cmake")
set(isolineSourceDirectory "${PROJECT_SOURCE_DIR}/src/isoline")
list(TRANSFORM isolineBinarySources PREPEND "${isolineSourceDirectory}/")
list(TRANSFORM isolineBinaryHeaders PREPEND "${isolineSourceDirectory}/")

add_library(isoline_binary STATIC)
add_library(isoline::binary ALIAS isoline_binary)
target_sources(isoline_binary
    PRIVATE
        ${isolineBinarySources}
        "${isolineSourceDirectory}/Contracts.cpp"
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/include"
        FILES
            ${isolineBinaryHeaders}
            "${isolineSourceDirectory}/Features.hpp"
            "${isolineSourceDirectory}/meta/EnumRows.hpp"
            "${PROJECT_BINARY_DIR}/include/isoline/Contracts.hpp")
target_compile_features(isoline_binary PUBLIC cxx_std_23)
set_target_properties(isoline_binary PROPERTIES CXX_SCAN_FOR_MODULES OFF)
target_link_libraries(isoline_binary PUBLIC core::base)
isoline_apply_target_policy(isoline_binary)
isoline_apply_language_features(isoline_binary)

if(ISOLINE_TESTING)
    # The unit tests of this directory that need no other part of Isoline.
    file(GLOB isolineBinaryTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    list(FILTER isolineBinaryTestSources EXCLUDE REGEX "/(BranchHints|Decoder|Corpus|Types)_test[.]cpp$")
    add_executable(isoline_binary_tests ${isolineBinaryTestSources})
    target_link_libraries(isoline_binary_tests PRIVATE isoline::binary Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_binary_tests TEST)
    _isoline_compile_with_language_features(isoline_binary_tests)
    add_test(NAME isoline-binary-tests COMMAND isoline_binary_tests)
endif()
