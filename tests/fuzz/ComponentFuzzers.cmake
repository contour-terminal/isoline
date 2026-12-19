# SPDX-License-Identifier: Apache-2.0

# The component model's fuzz targets (docs/design/component-model.md, "Fuzzing"): what each does with one
# input (ComponentFuzzTargets.hpp), as a library the three executables share.
add_library(isoline_component_fuzz STATIC ComponentFuzzTargets.cpp ComponentAsyncTargets.cpp)
target_include_directories(isoline_component_fuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_component_fuzz PUBLIC isoline::component isoline::component_text isoline::text)
isoline_apply_target_policy(isoline_component_fuzz TEST)

# The text target's seeds: every component form of the imported suites' scripts, one .wat file each, written
# into the build tree (WriteComponentTextSeeds.cpp) whenever a script changes. A whole script is no component
# text, so the scripts themselves would only be refused.
set(isolineComponentFuzzSuites "tests/component-model,tests/component-wasm-tools,tests/component-wasmtime")
string(REPLACE "," ";" isolineComponentFuzzSuiteList "${isolineComponentFuzzSuites}")
list(TRANSFORM isolineComponentFuzzSuiteList PREPEND "${PROJECT_SOURCE_DIR}/")
set(isolineComponentTextSeeds "${CMAKE_CURRENT_BINARY_DIR}/seeds/component_text")
add_executable(isoline-component-fuzz-seeds WriteComponentTextSeeds.cpp)
target_link_libraries(isoline-component-fuzz-seeds PRIVATE isoline_component_fuzz)
isoline_apply_target_policy(isoline-component-fuzz-seeds TEST)
set(isolineComponentScripts)
foreach(suite IN LISTS isolineComponentFuzzSuiteList)
    file(GLOB_RECURSE scripts CONFIGURE_DEPENDS "${suite}/*.wast")
    list(APPEND isolineComponentScripts ${scripts})
endforeach()
add_custom_command(OUTPUT "${isolineComponentTextSeeds}.stamp"
                   COMMAND isoline-component-fuzz-seeds "${isolineComponentTextSeeds}" ${isolineComponentFuzzSuiteList}
                   COMMAND "${CMAKE_COMMAND}" -E touch "${isolineComponentTextSeeds}.stamp"
                   DEPENDS isoline-component-fuzz-seeds ${isolineComponentScripts}
                   COMMENT "Writing the component_text fuzz target's seeds"
                   VERBATIM)
add_custom_target(isoline_component_text_seeds ALL DEPENDS "${isolineComponentTextSeeds}.stamp")

# The three targets are rows of the fuzz-target table (targets.txt, FuzzTargets.cmake): its seeds column names
# the imported component suites, whose binaries are the corpus a campaign starts from, seeds/<inputs> where a
# target needs inputs of its own making, and the text seeds above (build:seeds/component_text). Their replay runs
# the seeds and the regressions through them.

# The targets' own unit test: how component_async decodes an input, and that its scenarios run and agree
# (ComponentAsyncTargets_test.cpp).
add_executable(isoline_component_fuzz_test ComponentAsyncTargets_test.cpp)
target_link_libraries(isoline_component_fuzz_test PRIVATE isoline_component_fuzz Catch2::Catch2WithMain)
isoline_apply_target_policy(isoline_component_fuzz_test TEST)
add_test(NAME isoline_component_fuzz_test COMMAND isoline_component_fuzz_test)
set_tests_properties(isoline_component_fuzz_test PROPERTIES LABELS unit TIMEOUT ${isolineFuzzTestTimeout})
