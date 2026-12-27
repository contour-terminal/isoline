# SPDX-License-Identifier: Apache-2.0
#
# The upstream wasm-c-api examples, verbatim from vendor/wasm-c-api/example/, run against goldens derived from
# their own source (plan P17a, D11; the rows: ExampleRows.cmake). Each is compiled with the example prelude
# force-included (IsolineExamplePrelude.h), which gives its wasm_engine_new() the row's engine and limits through
# the test-support library isoline_c_example_support, and linked against the shared library, as a C program
# would be. The examples are upstream's code: they compile with warnings off, for these targets only.

include("${CMAKE_CURRENT_SOURCE_DIR}/ExampleRows.cmake")

set(isolineExampleDirectory "${PROJECT_SOURCE_DIR}/vendor/wasm-c-api/example")
set(isolineExamplePrelude "${CMAKE_CURRENT_SOURCE_DIR}/IsolineExamplePrelude.h")

# The engine constants by name.
set(isolineExampleEngineRows
    "reference|ISOLINE_EXECUTION_ENGINE_REFERENCE"
    "interpreter|ISOLINE_EXECUTION_ENGINE_INTERPRETER"
    "compiled|ISOLINE_EXECUTION_ENGINE_COMPILED")

add_library(isoline_c_example_support STATIC ExampleSupport.c IsolineExamplePrelude.h)
target_link_libraries(isoline_c_example_support PUBLIC isoline::c)
isoline_apply_target_policy(isoline_c_example_support)

foreach(row IN LISTS ISOLINE_C_EXAMPLE_ROWS)
    string(REPLACE "|" ";" fields "${row}")
    list(GET fields 0 name)
    list(GET fields 1 engines)
    list(GET fields 2 limitsField)
    list(GET fields 3 comparison)
    list(GET fields 4 extraLabels)
    # threads needs pthread.h and usleep: POSIX only, compiled as gnu11.
    if(name STREQUAL "threads" AND WIN32)
        continue()
    endif()
    set(labels c-api)
    if(NOT extraLabels STREQUAL "-")
        string(REPLACE "," ";" extraLabels "${extraLabels}")
        list(APPEND labels ${extraLabels})
    endif()
    # The row's limits, as the initializer pairs the prelude reads: ",ISOLINE_LIMIT_<NAME>,<value>" each.
    set(limits "")
    if(NOT limitsField STREQUAL "-")
        string(REPLACE "+" ";" limitsField "${limitsField}")
        foreach(limit IN LISTS limitsField)
            if(NOT limit MATCHES "^([a-z_]+)=([0-9]+)$")
                message(FATAL_ERROR "tests/c/examples: the row ${name} has no limit '${limit}' (<limit>=<value>)")
            endif()
            string(TOUPPER "${CMAKE_MATCH_1}" limitName)
            string(APPEND limits ",ISOLINE_LIMIT_${limitName},${CMAKE_MATCH_2}")
        endforeach()
    endif()
    string(REPLACE "," ";" engines "${engines}")
    foreach(engine IN LISTS engines)
        set(constant "")
        foreach(engineRow IN LISTS isolineExampleEngineRows)
            if(engineRow MATCHES "^${engine}[|](.+)$")
                set(constant "${CMAKE_MATCH_1}")
            endif()
        endforeach()
        if(NOT constant)
            message(FATAL_ERROR "tests/c/examples: the row ${name} names no engine '${engine}'")
        endif()
        set(target c_api_example_${name}_${engine})
        # A source of the row's name beside this file wraps an upstream example, which it includes from there.
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${name}.c")
            add_executable(${target} "${CMAKE_CURRENT_SOURCE_DIR}/${name}.c")
            target_include_directories(${target} PRIVATE "${isolineExampleDirectory}")
        else()
            add_executable(${target} "${isolineExampleDirectory}/${name}.c")
        endif()
        target_link_libraries(${target} PRIVATE isoline_c_example_support isoline::c)
        target_compile_definitions(${target} PRIVATE "ISOLINE_EXAMPLE_ENGINE=${constant}"
                                                     "ISOLINE_EXAMPLE_LIMITS=${limits}")
        target_include_directories(${target} PRIVATE "${PROJECT_SOURCE_DIR}/vendor/wasm-c-api/include")
        if(MSVC)
            target_compile_options(${target} PRIVATE /W0 "/FI${isolineExamplePrelude}")
        else()
            target_compile_options(${target} PRIVATE -w -include "${isolineExamplePrelude}")
        endif()
        if(name STREQUAL "threads")
            set_target_properties(${target} PROPERTIES C_STANDARD 11 C_EXTENSIONS ON)
            find_package(Threads REQUIRED)
            target_link_libraries(${target} PRIVATE Threads::Threads)
        endif()
        set_target_properties(${target} PROPERTIES
            LINKER_LANGUAGE CXX
            # Beside the shared library, so that a Windows program finds the DLL in its own directory.
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
        # The sanitizers' and coverage's runtime, as the C tests link them; no warning policy: upstream's code.
        isoline_apply_target_policy(${target} TEST)
        target_compile_options(${target} PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/WX-,-Wno-error>)
        # A row labelled memory runs under the build's memory cap, as isoline_add_capped_test() runs a program.
        set(cap "")
        if("memory" IN_LIST labels AND isolineMemoryCapMechanism STREQUAL "prlimit")
            set(cap "${ISOLINE_PRLIMIT}" ${isolineMemoryCapValue} --)
        endif()
        add_test(NAME c_api.example.${name}.${engine}
                 COMMAND ${cap} "${CMAKE_COMMAND}" "-DEXAMPLE=$<TARGET_FILE:${target}>" "-DDIRECTORY=${isolineExampleDirectory}"
                         "-DGOLDEN=${CMAKE_CURRENT_SOURCE_DIR}/golden/${name}.txt" "-DCOMPARISON=${comparison}"
                         "-DEMULATOR=${isolineExampleEmulator}"
                         -P "${CMAKE_CURRENT_SOURCE_DIR}/RunExample.cmake")
        set_tests_properties(c_api.example.${name}.${engine} PROPERTIES LABELS "${labels}" TIMEOUT 300
                             SKIP_REGULAR_EXPRESSION "RunExample: skipped")
        if("memory" IN_LIST labels AND isolineMemoryCapMechanism STREQUAL "environment")
            set_tests_properties(c_api.example.${name}.${engine} PROPERTIES ENVIRONMENT "${isolineMemoryCapValue}")
        endif()
    endforeach()
endforeach()
