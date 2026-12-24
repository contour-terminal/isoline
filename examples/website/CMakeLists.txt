# SPDX-License-Identifier: Apache-2.0
#
# The programs, guests and terminal transcripts the website shows (website/, mkdocs.yml). Its pages hold no code of
# their own: they include the regions these files mark with --8<-- comments. Each program is a documentation example
# and must print exactly its <name>.expected.txt; each transcript's commands run and must print what it says.

find_package(Threads REQUIRED)
# Each program, built and run by the documentation examples' harness (examples/cmake/IsolineDocExamples.cmake): it
# must print exactly <name>.expected.txt.
foreach(name IN ITEMS hello_add taste first_call host_function dynamic_call errors limits fastest_engine
                   engine_choice load_errors call_traps reentrant_host memory_cap declined_grow custom_allocator
                   deterministic_nan life_cycle typed_calls store_limits stack_fit gc_roots debug_guest)
    isoline_add_doc_example(NAME website-${name} SOURCES ${name}.cpp LIBRARIES isoline::text
                            EXPECTED ${name}.expected.txt)
endforeach()
# The examples that start threads, which the threading label runs under ThreadSanitizer too.
foreach(name IN ITEMS interrupt_loop store_per_thread)
    isoline_add_doc_example(NAME website-${name} SOURCES ${name}.cpp LIBRARIES isoline::text Threads::Threads
                            EXPECTED ${name}.expected.txt LABELS threading)
endforeach()
# A debugger for a guest's source, which only Isoline's own tree builds: an installed package's examples have the core
# and text components alone (examples/CMakeLists.txt). Its guest is built by scripts/build-debug-guests.py.
if(TARGET isoline::symbols)
    isoline_add_doc_example(NAME website-debug_source SOURCES debug_source.cpp
                            LIBRARIES isoline::symbols isoline::text EXPECTED debug_source.expected.txt
                            DATA debug_source/inventory.wasm)
    isoline_add_doc_example(NAME website-formatter_rules SOURCES formatter_rules.cpp LIBRARIES isoline::symbols
                            EXPECTED formatter_rules.expected.txt)
    # The guest's source, which the page shows.
    isoline_register_doc_file(PATH debug_source/inventory.cpp TEST docs-example-website-debug_source)
endif()
# The guard-page example needs a host that runs compiled code, and, under AddressSanitizer, permission to install its
# fault handler over the sanitizer's (ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT); ThreadSanitizer's lane runs none.
get_property(hostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(hostRunsCompiledCode AND ISOLINE_TEST_RUNS_GUARD_PAGES)
    isoline_add_doc_example(NAME website-guard_pages SOURCES guard_pages.cpp LIBRARIES isoline::text
                            EXPECTED guard_pages.expected.txt LABELS guardpages)
    if(ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT)
        set_tests_properties(docs-example-website-guard_pages
                             PROPERTIES ENVIRONMENT_MODIFICATION "${ISOLINE_GUARD_PAGES_TEST_ENVIRONMENT}")
    endif()
endif()
# The C API's programs, C11 over the shared library, as the C tests are (tests/c/): linked by the C++ driver for a
# sanitizer's C++ half, and beside the library so that a Windows program finds the DLL in its own directory. The
# quick start is docs/c-api.md's; the others website/embedding-c.md's: wasm.h alone (c_hello), and isoline.h's limits
# (c_limits). Only Isoline's own tree builds the C API.
if(TARGET isoline::c)
    foreach(name IN ITEMS c_quickstart c_hello c_limits)
        isoline_add_doc_example(NAME website-${name} SOURCES ${name}.c LIBRARIES isoline::c
                                EXPECTED ${name}.expected.txt)
        set_target_properties(docs_example_website-${name} PROPERTIES
            LINKER_LANGUAGE CXX RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin")
    endforeach()
endif()
# The component model's and the cache's examples, which only Isoline's own tree builds: an installed package
# exports the core and text components alone (examples/CMakeLists.txt). The cache's compiles, so it needs a host
# that runs compiled code.
if(TARGET isoline::component_text)
    isoline_add_doc_example(NAME website-component_call SOURCES component_call.cpp
                            LIBRARIES isoline::component isoline::component_text isoline::text
                            EXPECTED component_call.expected.txt)
    isoline_add_doc_example(NAME website-component_host SOURCES component_host.cpp
                            LIBRARIES isoline::component isoline::component_text isoline::text
                            EXPECTED component_host.expected.txt)
    isoline_add_doc_example(NAME website-async_host SOURCES async_host.cpp LIBRARIES isoline::component
                            EXPECTED async_host.expected.txt)
endif()
# Serving the WASI host from C++ (website/wasi/permissions.md): the peek guest of the transcripts, run with three
# grants, one of them the directory data/. The WASI services block on a thread pool of their own.
if(TARGET isoline::wasi AND TARGET isoline::component_text)
    isoline_add_doc_example(NAME website-wasi_command SOURCES wasi_command.cpp
                            LIBRARIES isoline::wasi isoline::component isoline::component_text isoline::text
                                      Threads::Threads
                            EXPECTED wasi_command.expected.txt DATA cli/peek.wat cli/data LABELS threading)
endif()
if(TARGET isoline::cache AND TARGET core::net AND hostRunsCompiledCode)
    isoline_add_doc_example(NAME website-precompiled_cache SOURCES precompiled_cache.cpp
                            LIBRARIES isoline::cache isoline::text core::net EXPECTED precompiled_cache.expected.txt)
endif()
# The objects' examples (website/cache/embedding.md): seal, verify, a tampered object and a rotated key, each in
# memory and on the compiled engine.
if(TARGET isoline::cache AND hostRunsCompiledCode)
    foreach(name IN ITEMS seal_and_verify refused_tamper key_rotation)
        isoline_add_doc_example(NAME website-${name} SOURCES ${name}.cpp LIBRARIES isoline::cache isoline::text
                                EXPECTED ${name}.expected.txt)
    endforeach()
    # The header they share is part of each, and the page shows its sealing and loading.
    isoline_register_doc_file(PATH Objects.hpp TEST docs-example-website-seal_and_verify)
endif()
# A target of this build that imports module isoline, as a reader's would (docs/modules.md): in Isoline's own tree
# alone, not against an installed module (install-examples), whose consumers the install tests build.
if(TARGET isoline::core_module)
    get_target_property(isolineModuleIsImported isoline::core_module IMPORTED)
    if(NOT isolineModuleIsImported)
        add_subdirectory(modules)
    endif()
endif()
# The header the programs share is part of each, and a page links it.
isoline_register_doc_file(PATH Guest.hpp TEST docs-example-website-first_call)

# The transcripts need the tool, which only Isoline's own tree builds, and a host that runs it and has the compiled
# engine, whose objects one of them makes. The shell they show is a POSIX one.
if(TARGET isoline AND hostRunsCompiledCode AND NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        set(checkTranscript "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/check-transcript.py"
                            --isoline "$<TARGET_FILE:isoline>")
        # With the tests, the transcripts prove that the tool's key and cache stay in their scratch directory.
        if(TARGET docs_env_printer)
            list(APPEND checkTranscript --env-printer "$<TARGET_FILE:docs_env_printer>")
        endif()
        file(GLOB transcripts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.console")
        # The fixtures every transcript finds beside it (check-transcript.py, FIXTURES): the guests, an object
        # sealed under a key no run has (foreign.isoline; remade with `isoline aot gcd.wat -o foreign.isoline` under
        # a throwaway key when the object format changes), and the files the WASI guests are granted or kept from:
        # data/, whose escape is a symbolic link to secret.txt beside it.
        file(GLOB guests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.wat"
             "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.isoline" "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.txt")
        file(GLOB_RECURSE grantedFiles CONFIGURE_DEPENDS LIST_DIRECTORIES false
             "${CMAKE_CURRENT_SOURCE_DIR}/cli/data/*")
        list(APPEND guests ${grantedFiles})
        foreach(transcript IN LISTS transcripts)
            cmake_path(GET transcript STEM name)
            add_test(NAME docs-transcript-${name} COMMAND ${checkTranscript} "${transcript}")
            set_tests_properties(docs-transcript-${name} PROPERTIES LABELS "unit;example;docs-examples")
            isoline_register_doc_file(PATH "${transcript}" TEST docs-transcript-${name})
            # Each transcript runs beside a copy of every fixture of cli/ (check-transcript.py).
            foreach(guest IN LISTS guests)
                isoline_register_doc_file(PATH "${guest}" TEST docs-transcript-${name})
            endforeach()
        endforeach()
        # The check itself: a transcript that says 6 x 7 is 41 must be refused, with the line it got wrong.
        add_test(NAME docs-transcript-check-refuses
                 COMMAND ${checkTranscript} "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wrong.console")
        set_tests_properties(docs-transcript-check-refuses PROPERTIES LABELS "unit;example;docs;lint"
                             PASS_REGULAR_EXPRESSION "-41\n\\+42")
        # The checker's rules, against stand-in tools: streams, exit statuses, the deadline, the environment.
        add_test(NAME check-transcript-selftest
                 COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/check-transcript_test.py")
        set_tests_properties(check-transcript-selftest PROPERTIES LABELS "docs;lint"
                             ENVIRONMENT PYTHONDONTWRITEBYTECODE=1)
        # The pages and the README against what is tested (scripts/check-site-pages.py): here, where every file a
        # page shows, the transcripts included, is a row of the manifest.
        add_test(NAME docs-examples-lint
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-site-pages.py"
                         --manifest "${PROJECT_BINARY_DIR}/docs-examples-manifest.txt" "${PROJECT_SOURCE_DIR}")
        set_tests_properties(docs-examples-lint PROPERTIES LABELS "docs;lint")
    endif()
endif()
