# SPDX-License-Identifier: Apache-2.0

# WIT's types as the component model's, isoline::wit_component: the seam between the WIT reader and P11's types,
# which the binding generator's runtime and the wasm-tools oracle (tests/wit/oracle/) use. Apart from isoline_wit,
# which links no component code.
add_library(isoline_wit_component STATIC)
add_library(isoline::wit_component ALIAS isoline_wit_component)
target_sources(isoline_wit_component
    PRIVATE
        ComponentTypes.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            ComponentTypes.hpp)
target_link_libraries(isoline_wit_component PUBLIC isoline::wit isoline::component)
isoline_apply_target_policy(isoline_wit_component)
isoline_apply_language_features(isoline_wit_component)

if(ISOLINE_TESTING)
    # The builder's cases are the WIT reader's test binary's too: they read the oracle with P11's decoder.
    target_sources(isoline_wit_test PRIVATE ComponentTypes_test.cpp)
    target_link_libraries(isoline_wit_test PRIVATE isoline::wit_component)
endif()
