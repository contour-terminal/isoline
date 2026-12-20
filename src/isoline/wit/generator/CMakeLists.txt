# SPDX-License-Identifier: Apache-2.0

# The C++ binding generator, isoline::wit_generator (P14a D3–D5): WIT worlds to C++ host bindings over the
# component model's typed API. A build tool: it links the WIT reader only, never the engine.
add_library(isoline_wit_generator STATIC)
add_library(isoline::wit_generator ALIAS isoline_wit_generator)
target_sources(isoline_wit_generator
    PRIVATE
        Emitter.cpp
        Names.cpp
        TypeMapping.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Emitter.hpp
            Names.hpp
            TypeMapping.hpp)
target_link_libraries(isoline_wit_generator PUBLIC isoline::wit)
isoline_apply_target_policy(isoline_wit_generator)
isoline_apply_language_features(isoline_wit_generator)

if(ISOLINE_TESTING)
    # The generator's cases are the WIT reader's test binary's too.
    target_sources(isoline_wit_test PRIVATE Names_test.cpp TypeMapping_test.cpp)
    target_link_libraries(isoline_wit_test PRIVATE isoline::wit_generator)

endif()
