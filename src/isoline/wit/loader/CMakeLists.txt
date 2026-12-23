# SPDX-License-Identifier: Apache-2.0

# The WIT package loader, isoline::wit_loader: WIT package directories read through core::fs, for the binding
# generator's tool and an embedder that reads WIT at run time. Apart from isoline_wit, which reads text only.
add_library(isoline_wit_loader STATIC)
add_library(isoline::wit_loader ALIAS isoline_wit_loader)
target_sources(isoline_wit_loader
    PRIVATE
        PackageLoader.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            PackageLoader.hpp)
target_link_libraries(isoline_wit_loader PUBLIC isoline::wit core::async core::fs)
isoline_apply_target_policy(isoline_wit_loader)
isoline_apply_language_features(isoline_wit_loader)

if(ISOLINE_TESTING)
    # The loader's cases are the WIT reader's test binary's too, over the in-memory file system.
    target_sources(isoline_wit_test PRIVATE PackageLoader_test.cpp)
    target_link_libraries(isoline_wit_test PRIVATE isoline::wit_loader isoline_file_testing)
endif()
