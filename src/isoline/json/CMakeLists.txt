# SPDX-License-Identifier: Apache-2.0

# JSON values, isoline::json: read, build, change and write them. A library of its own on the standard library alone, for
# what is built beside the engine (a debugger's formatter rules and its protocol); isoline_core never links it.
add_library(isoline_json STATIC)
add_library(isoline::json ALIAS isoline_json)
target_sources(isoline_json
    PRIVATE
        detail/Characters.cpp
        # Not installed: what only the reader and the writer use.
        detail/Characters.hpp
        detail/RealNumber.cpp
        detail/RealNumber.hpp
        ReadError.cpp
        Reader.cpp
        Value.cpp
        Writer.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Limits.hpp
            Position.hpp
            ReadError.hpp
            Reader.hpp
            Value.hpp
            Writer.hpp)
isoline_apply_target_policy(isoline_json)
isoline_apply_language_features(isoline_json)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the JSON library's test binary.
    file(GLOB isolineJsonTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_json_test ${isolineJsonTestSources})
    target_link_libraries(isoline_json_test PRIVATE isoline::json Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_json_test TEST)
    add_test(NAME isoline_json_test COMMAND isoline_json_test)
    math(EXPR isolineJsonTestTimeout "300 * ${ISOLINE_TEST_TIMEOUT_FACTOR}")
    set_tests_properties(isoline_json_test PROPERTIES LABELS unit TIMEOUT ${isolineJsonTestTimeout})
endif()
