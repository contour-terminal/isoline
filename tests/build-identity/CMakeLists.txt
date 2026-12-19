# SPDX-License-Identifier: Apache-2.0

# The build identity's lints (D3 of the AOT cache plan; cmake/IsolineBuildIdentity.cmake).

# The hash over a fixture tree, changed one way per case: what changes the identity, and what does not.
add_test(NAME build-identity-tracks-sources
         COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                 "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/tracks-sources"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/check-tracks-sources.cmake")
set_tests_properties(build-identity-tracks-sources PROPERTIES LABELS lint TIMEOUT 60)

# The files isoline_build_identity() wrote for this tree; the hash writes inputs.txt, so these run after
# the build.
foreach(file IN ITEMS INPUTS OWNED MANIFEST INCLUDE_DIRECTORIES STAMP)
    get_property(isolineBuildIdentity${file} GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_${file})
endforeach()

# Every file under src/isoline/, and every file the hashed ones include, hashed, owned by a target outside
# the engine, or excluded by a row.
add_test(NAME build-identity-complete
         COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${isolineBuildIdentityINPUTS}" "-DOWNED=${isolineBuildIdentityOWNED}"
                 "-DINCLUDE_DIRECTORIES=${isolineBuildIdentityINCLUDE_DIRECTORIES}"
                 "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}" "-DBINARY_ROOT=${PROJECT_BINARY_DIR}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/check-complete.cmake")
set_tests_properties(build-identity-complete PROPERTIES LABELS lint TIMEOUT 60)

# What the configure handed the hash, read back from the build: the configuration ctest runs for, the
# options, the generated headers of include/ and private/, and, under Ninja, the hash's dependencies.
set(isolineNinjaArguments "")
if(CMAKE_GENERATOR MATCHES "Ninja")
    set(isolineNinjaFile build.ninja)
    if(CMAKE_GENERATOR STREQUAL "Ninja Multi-Config")
        set(isolineNinjaFile "build-$<CONFIG>.ninja")
    endif()
    set(isolineNinjaArguments "-DNINJA=${CMAKE_MAKE_PROGRAM}" "-DNINJA_FILE=${isolineNinjaFile}"
                              "-DSTAMP=${isolineBuildIdentitySTAMP}")
endif()
# core-cpp's inputs, unless the build leaves core-cpp out (ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP).
set(isolineRequiredInputs "")
if(NOT ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP)
    set(isolineRequiredInputs "core-cpp:MANIFEST;core-cpp:Config.hpp")
endif()
add_test(NAME build-identity-configured
         COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${isolineBuildIdentityINPUTS}"
                 "-DMANIFEST=${isolineBuildIdentityMANIFEST}" "-DCONFIG=$<CONFIG>"
                 "-DBINARY_ROOT=${PROJECT_BINARY_DIR}" "-DREQUIRED_INPUTS=${isolineRequiredInputs}"
                 "-DGENERATED_DIRECTORIES=${PROJECT_BINARY_DIR}/include\;${PROJECT_BINARY_DIR}/private"
                 ${isolineNinjaArguments} -P "${CMAKE_CURRENT_SOURCE_DIR}/check-configured.cmake")
set_tests_properties(build-identity-configured PROPERTIES LABELS lint TIMEOUT 60)

# Both lints over a fixture project with planted faults, configured with Ninja Multi-Config.
find_program(ISOLINE_NINJA NAMES ninja ninja-build)
if(ISOLINE_NINJA)
    add_test(NAME build-identity-fixture-project
             COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${PROJECT_SOURCE_DIR}"
                     "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/fixture-project" "-DNINJA=${ISOLINE_NINJA}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/check-fixture-project.cmake")
    set_tests_properties(build-identity-fixture-project PROPERTIES LABELS lint TIMEOUT 300)
else()
    message(STATUS "[isoline] build-identity-fixture-project not registered: no ninja, which it configures with")
endif()
