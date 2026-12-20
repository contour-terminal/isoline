# SPDX-License-Identifier: Apache-2.0

# The C++ binding generator, isoline::wit_generator (P14a D3–D5): WIT worlds to C++ host bindings over the
# component model's typed API. A build tool: it links the WIT reader only, never the engine.
add_library(isoline_wit_generator STATIC)
add_library(isoline::wit_generator ALIAS isoline_wit_generator)
target_sources(isoline_wit_generator
    PRIVATE
        Emitter.cpp
        Generator.cpp
        Names.cpp
        TypeMapping.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Emitter.hpp
            Generator.hpp
            Names.hpp
            TypeMapping.hpp)
target_link_libraries(isoline_wit_generator PUBLIC isoline::wit)
isoline_apply_target_policy(isoline_wit_generator)
isoline_apply_language_features(isoline_wit_generator)

if(ISOLINE_TESTING)
    # The generator's cases are the WIT reader's test binary's too.
    target_sources(isoline_wit_test PRIVATE Names_test.cpp TypeMapping_test.cpp Generator_test.cpp)
    target_link_libraries(isoline_wit_test PRIVATE isoline::wit_generator)

    # The toy world's generated bindings (tests/wit/golden/toy/, Generator.goldenToy), compiled and driven by a
    # guest: what the generated code does, not only what it says.
    file(GLOB isolineToyBindings CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/tests/wit/golden/toy/*.cpp"
         "${PROJECT_SOURCE_DIR}/tests/wit/golden/toy/*/*.cpp")
    add_executable(isoline_wit_bindings_test "${PROJECT_SOURCE_DIR}/tests/wit/roundtrip/ToyBindings_test.cpp"
                                             ${isolineToyBindings})
    target_include_directories(isoline_wit_bindings_test PRIVATE "${PROJECT_SOURCE_DIR}/tests/wit/golden")
    target_link_libraries(isoline_wit_bindings_test PRIVATE isoline::component isoline::component_text
                          isoline::component_async_task isoline::text core::platform Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_wit_bindings_test TEST)
    add_test(NAME isoline_wit_bindings_test COMMAND isoline_wit_bindings_test)
    set_tests_properties(isoline_wit_bindings_test PROPERTIES LABELS unit TIMEOUT 300)
endif()
