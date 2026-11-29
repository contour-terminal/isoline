# SPDX-License-Identifier: Apache-2.0

# The build identity's lints (D3 of the AOT cache plan; cmake/IsolineBuildIdentity.cmake).

# The hash over a fixture tree, changed one way per case: what changes the identity, and what does not.
add_test(NAME build-identity-tracks-sources
         COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                 "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/tracks-sources"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/check-tracks-sources.cmake")
set_tests_properties(build-identity-tracks-sources PROPERTIES LABELS lint TIMEOUT 60)

# Every file under src/isoline/ hashed, owned by a target outside the engine, or excluded by a row; read from
# what the build's hash wrote, so it runs after the build.
get_property(isolineBuildIdentityInputs GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_INPUTS)
get_property(isolineBuildIdentityOwned GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_OWNED)
add_test(NAME build-identity-complete
         COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${isolineBuildIdentityInputs}" "-DOWNED=${isolineBuildIdentityOwned}"
                 "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}" -P "${CMAKE_CURRENT_SOURCE_DIR}/check-complete.cmake")
set_tests_properties(build-identity-complete PROPERTIES LABELS lint TIMEOUT 60)
