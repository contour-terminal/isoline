# SPDX-License-Identifier: Apache-2.0
#
# Isoline's own C examples of components, async and WASI (plan P17b Task 13), in the upstream examples' style
# (one main, printing its steps) and run as those are (../examples/RunExample.cmake): each in the directory of the
# compiled test components (tests/c/data/components/, built by isoline_c_test_components), its standard output
# held line for line to golden/<name>.txt, a golden written by hand from its source. One row each,
#
#   name|labels
#
#   labels   CTest labels beyond c-api, comma-separated; none: -.
#
# Each row is the program c_api_isoline_example_<name> and the test c_api.isoline_example.<name>. Unlike the
# upstream examples they are Isoline's code, so they build under its warning policy.
set(isolineIsolineExampleRows
    "component_hello|-"
    "async_host|threading"
    "wasi_command|-")

find_package(Threads REQUIRED)
foreach(row IN LISTS isolineIsolineExampleRows)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 name)
    list(GET fields 1 extraLabels)
    set(labels c-api)
    if(NOT extraLabels STREQUAL "-")
        string(REPLACE "," ";" extraLabels "${extraLabels}")
        list(APPEND labels ${extraLabels})
    endif()
    set(target c_api_isoline_example_${name})
    add_executable(${target} "${CMAKE_CURRENT_SOURCE_DIR}/${name}.c")
    target_link_libraries(${target} PRIVATE isoline::c Threads::Threads)
    add_dependencies(${target} isoline_c_test_components)
    set_target_properties(${target} PROPERTIES
        LINKER_LANGUAGE CXX
        # Beside the shared library, so that a Windows program finds the DLL in its own directory.
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
    isoline_apply_target_policy(${target} TEST)
    add_test(NAME c_api.isoline_example.${name}
             COMMAND "${CMAKE_COMMAND}" "-DEXAMPLE=$<TARGET_FILE:${target}>" "-DDIRECTORY=${isolineCTestComponentDir}"
                     "-DGOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/golden/${name}.txt" "-DCOMPARISON=exact"
                     "-DEMULATOR=${isolineExampleEmulator}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/../examples/RunExample.cmake")
    set_tests_properties(c_api.isoline_example.${name} PROPERTIES LABELS "${labels}" TIMEOUT 120)
endforeach()
