# SPDX-License-Identifier: Apache-2.0

# The WIT reader's and the binding generator's fuzz targets (P14a Task 20): what each does with one input
# (WitFuzzTargets.hpp), as a library the two executables, rows of targets.txt, and the batch writer share. Their seeds
# are the vendored WIT, the wit-parser corpus and what campaigns added (seeds/wit_reader), each file one input.
add_library(isoline_wit_fuzz STATIC WitFuzzTargets.cpp)
target_include_directories(isoline_wit_fuzz PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(isoline_wit_fuzz PUBLIC isoline::wit isoline::wit_generator)
isoline_apply_target_policy(isoline_wit_fuzz TEST)

# Generator.generatedCodeAlwaysCompiles: the bindings of every world of the first isolineWitBindingBatchFiles files of
# the fuzz corpus that resolve, written at build time (WriteWitBindingBatch.cpp) and compiled as one translation unit
# under the project's warnings as errors. Not under libFuzzer, whose builds compile only the targets. A cross build
# runs the writer through its emulator.
if(NOT ISOLINE_FUZZING)
    # 180: the corpus holds 181 files that generate since the generator refuses the resources of interfaces a world
    # only exports (a guest's resources have no binding); a file added to the corpus may raise it again.
    set(isolineWitBindingBatchFiles 180)
    set(isolineWitBatchCorpora "${PROJECT_SOURCE_DIR}/wit" "${PROJECT_SOURCE_DIR}/tests/wit/corpus/ui"
                               "${CMAKE_CURRENT_SOURCE_DIR}/seeds/wit_reader"
                               "${CMAKE_CURRENT_SOURCE_DIR}/regressions/wit_reader"
                               "${CMAKE_CURRENT_SOURCE_DIR}/regressions/wit_generator")
    set(isolineWitBatchInputs)
    foreach(corpus IN LISTS isolineWitBatchCorpora)
        file(GLOB_RECURSE inputs CONFIGURE_DEPENDS "${corpus}/*")
        list(APPEND isolineWitBatchInputs ${inputs})
    endforeach()
    add_executable(isoline-wit-binding-batch WriteWitBindingBatch.cpp)
    target_link_libraries(isoline-wit-binding-batch PRIVATE isoline_wit_fuzz)
    isoline_apply_target_policy(isoline-wit-binding-batch TEST)
    set(isolineWitBatch "${CMAKE_CURRENT_BINARY_DIR}/wit-binding-batch")
    add_custom_command(OUTPUT "${isolineWitBatch}/batch.cpp"
                       COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:isoline-wit-binding-batch>
                               "${isolineWitBatch}" ${isolineWitBindingBatchFiles} ${isolineWitBatchCorpora}
                       DEPENDS isoline-wit-binding-batch ${isolineWitBatchInputs}
                       COMMENT "Generating the bindings of the WIT fuzz corpus"
                       VERBATIM)
    add_executable(isoline_wit_binding_batch_test WitBindingBatch_test.cpp "${isolineWitBatch}/batch.cpp")
    target_include_directories(isoline_wit_binding_batch_test PRIVATE "${isolineWitBatch}" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(isoline_wit_binding_batch_test
                               PRIVATE ISOLINE_WIT_BINDING_BATCH_FILES=${isolineWitBindingBatchFiles})
    target_link_libraries(isoline_wit_binding_batch_test PRIVATE isoline::component isoline::component_async_task
                          Catch2::Catch2WithMain)
    isoline_apply_target_policy(isoline_wit_binding_batch_test TEST)
    # MSVC's object format holds 2^16 sections unless told otherwise; 200 worlds' bindings instantiate more.
    if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(isoline_wit_binding_batch_test PRIVATE /bigobj)
    endif()
    add_test(NAME Generator.generatedCodeAlwaysCompiles COMMAND isoline_wit_binding_batch_test)
    set_tests_properties(Generator.generatedCodeAlwaysCompiles PROPERTIES LABELS unit TIMEOUT 60)
endif()
