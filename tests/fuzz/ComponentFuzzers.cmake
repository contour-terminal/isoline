# SPDX-License-Identifier: Apache-2.0

# The component model's fuzz targets (docs/design/component-model.md, "Fuzzing"): what each does with one
# input (ComponentFuzzTargets.hpp), as a library the three executables share.
add_library(isoline_component_fuzz STATIC ComponentFuzzTargets.cpp)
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

# The targets, one row each: its name, its source, its committed findings (regressions/<inputs>), and its
# seeds, directories read recursively, of the source tree unless absolute: the imported component suites,
# whose binaries are the corpus a campaign starts from, seeds/<inputs> where a target needs inputs of its own
# making, and the text seeds above. Under ISOLINE_FUZZING (the clang-fuzz presets) -fsanitize=fuzzer links libFuzzer's main into them,
# which calls ComponentLibFuzzerMain.cpp's entry point, and every other Isoline target is only instrumented
# for it (cmake/IsolinePedantic.cmake). In every other build they link ComponentFuzzReplayMain.cpp instead,
# which runs the inputs it is given: so clang-tidy checks the targets, and the unit run replays the seeds and
# the regressions through them.
set(isolineComponentFuzzTargets
    "isoline_component_decode_fuzzer|ComponentDecodeFuzzer.cpp|component_decode|tests/component,${isolineComponentFuzzSuites}"
    "isoline_component_lift_fuzzer|ComponentLiftFuzzer.cpp|component_lift|tests/fuzz/seeds/component_lift"
    "isoline_component_text_fuzzer|ComponentTextFuzzer.cpp|component_text|tests/component,${isolineComponentTextSeeds}")
foreach(row IN LISTS isolineComponentFuzzTargets)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 target)
    list(GET fields 1 source)
    list(GET fields 2 inputs)
    list(GET fields 3 seeds)
    if(ISOLINE_FUZZING)
        add_executable(${target} ${source} ComponentLibFuzzerMain.cpp)
        target_compile_options(${target} PRIVATE -fsanitize=fuzzer)
        target_link_options(${target} PRIVATE -fsanitize=fuzzer)
    else()
        add_executable(${target} ${source} ComponentFuzzReplayMain.cpp)
        target_link_libraries(${target} PRIVATE core::platform)
        string(REPLACE "," ";" seedList "${seeds}")
        set(seedDirectories)
        foreach(seed IN LISTS seedList)
            if(NOT IS_ABSOLUTE "${seed}")
                set(seed "${PROJECT_SOURCE_DIR}/${seed}")
            endif()
            list(APPEND seedDirectories "${seed}")
        endforeach()
        add_test(NAME ${target}.replay
                 COMMAND ${target} ${seedDirectories} "${CMAKE_CURRENT_SOURCE_DIR}/regressions/${inputs}")
        set_tests_properties(${target}.replay PROPERTIES LABELS unit TIMEOUT 600)
    endif()
    target_link_libraries(${target} PRIVATE isoline_component_fuzz)
    isoline_apply_target_policy(${target} TEST)
endforeach()
