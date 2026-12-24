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

# The tool (D3): reads WIT package directories through core::fs and writes a world's bindings. The checked-in WASI
# bindings (src/isoline/wasi/generated/) and isoline_wit_generate() (cmake/IsolineWitGenerate.cmake) are its output.
add_executable(isoline-wit-generator main.cpp)
target_link_libraries(isoline-wit-generator PRIVATE isoline::wit_generator isoline::wit_loader core::cli core::net
                                                    core::async core::fs core::platform)
isoline_apply_target_policy(isoline-wit-generator)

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

    # GeneratorTool.cmakeFunction: the same cases over the toy world's bindings as isoline_wit_generate() makes them
    # at build time, so that an embedder's way to bindings is built and run, not only the checked-in golden copy.
    # A cross build runs the tool through its emulator.
    add_executable(isoline_wit_generate_test "${PROJECT_SOURCE_DIR}/tests/wit/roundtrip/ToyBindings_test.cpp")
    # docs/embedding.md shows this call ("Generating bindings for a world").
    # --8<-- [start:wit-generate]
    isoline_wit_generate(TARGET isoline_wit_generate_test
                         WIT "${PROJECT_SOURCE_DIR}/tests/wit/roundtrip"
                         WORLD toy:example/toy@0.1.0
                         NAMESPACE toy::generated
                         INCLUDE_PREFIX toy
                         OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/toy-generated")
    # --8<-- [end:wit-generate]
    target_link_libraries(isoline_wit_generate_test PRIVATE isoline::component_text isoline::text core::platform
                          Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_wit_generate_test TEST)
    add_test(NAME GeneratorTool.cmakeFunction COMMAND isoline_wit_generate_test)
    set_tests_properties(GeneratorTool.cmakeFunction PROPERTIES LABELS unit TIMEOUT 300)

    # GeneratorTool.errorIsPositioned: a WIT error is reported as file:line:column, with exit status 1.
    add_test(NAME GeneratorTool.errorIsPositioned
             COMMAND ${CMAKE_COMMAND} "-DTOOL=$<TARGET_FILE:isoline-wit-generator>"
                     "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}" "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
                     "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/tool-error"
                     -P "${PROJECT_SOURCE_DIR}/tests/wit/GeneratorTool_test.cmake")
    set_tests_properties(GeneratorTool.errorIsPositioned PROPERTIES LABELS unit TIMEOUT 60)

    # GeneratorTool.generateFunctionGuards: isoline_wit_generate() skips symlinked .wit files, as the loader does, and
    # refuses two calls sharing an output directory.
    add_test(NAME GeneratorTool.generateFunctionGuards
             COMMAND ${CMAKE_COMMAND} "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
                     "-DSCRATCH=${CMAKE_CURRENT_BINARY_DIR}/generate-function"
                     -P "${PROJECT_SOURCE_DIR}/tests/wit/GenerateFunction_test.cmake")
    set_tests_properties(GeneratorTool.generateFunctionGuards PROPERTIES LABELS unit TIMEOUT 60)
endif()
