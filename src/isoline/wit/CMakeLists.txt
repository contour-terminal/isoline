# SPDX-License-Identifier: Apache-2.0

# The WIT reader, isoline::wit: WIT text to a syntax tree and a resolved package graph. A library of
# its own on the text format's positions only, so that an embedder that binds no WIT never links it, and so that the
# binding generator, a build tool, links nothing of the engine.
add_library(isoline_wit STATIC)
add_library(isoline::wit ALIAS isoline_wit)
target_sources(isoline_wit
    PRIVATE
        Functions.cpp
        Lexer.cpp
        Parser.cpp
        Resolver.cpp
        TypeTable.cpp
        Version.cpp
        WitError.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Ast.hpp
            Functions.hpp
            Lexer.hpp
            Parser.hpp
            Resolve.hpp
            Tokens.hpp
            TypeTable.hpp
            Version.hpp
            WitError.hpp
            WitLimits.hpp)
target_link_libraries(isoline_wit PUBLIC isoline::text)
isoline_apply_target_policy(isoline_wit)
isoline_apply_language_features(isoline_wit)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the WIT reader's test binary.
    file(GLOB isolineWitTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_wit_test ${isolineWitTestSources})
    # The wit-parser ui corpus (tests/wit/corpus/, imported by tests/wit/import-wit-corpus.py) and its runner.
    target_sources(isoline_wit_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/wit/CorpusRunner_test.cpp")
    target_link_libraries(isoline_wit_test PRIVATE isoline::wit Catch2::Catch2WithMain core::testing_dialogs)
    # The source tree, from which the tests read the vendored WIT (wit/wasi/).
    target_compile_definitions(isoline_wit_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_wit_test TEST)
    add_test(NAME isoline_wit_test COMMAND isoline_wit_test)
    set_tests_properties(isoline_wit_test PROPERTIES LABELS unit TIMEOUT 300)
endif()

# The package loader (core::fs) and the component types (P11), each a library of its own beside the reader.
add_subdirectory(loader)
add_subdirectory(component)
add_subdirectory(generator)
