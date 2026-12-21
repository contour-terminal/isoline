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
                   deterministic_nan)
    isoline_add_doc_example(NAME website-${name} SOURCES ${name}.cpp LIBRARIES isoline::text
                            EXPECTED ${name}.expected.txt)
endforeach()
# The examples that start threads, which the threading label runs under ThreadSanitizer too.
foreach(name IN ITEMS interrupt_loop store_per_thread)
    isoline_add_doc_example(NAME website-${name} SOURCES ${name}.cpp LIBRARIES isoline::text Threads::Threads
                            EXPECTED ${name}.expected.txt LABELS threading)
endforeach()
# The header the programs share is part of each, and a page links it.
isoline_register_doc_file(PATH Guest.hpp TEST docs-example-website-first_call)

# The transcripts need the tool, which only Isoline's own tree builds, and a host that runs it and has the compiled
# engine, whose objects one of them makes. The shell they show is a POSIX one.
get_property(hostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(TARGET isoline AND hostRunsCompiledCode AND NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        set(checkTranscript "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/check-transcript.py"
                            --isoline "$<TARGET_FILE:isoline>")
        file(GLOB transcripts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.console")
        file(GLOB guests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.wat")
        foreach(transcript IN LISTS transcripts)
            cmake_path(GET transcript STEM name)
            add_test(NAME docs-transcript-${name} COMMAND ${checkTranscript} "${transcript}")
            set_tests_properties(docs-transcript-${name} PROPERTIES LABELS "unit;example;docs-examples")
            isoline_register_doc_file(PATH "${transcript}" TEST docs-transcript-${name})
            # Each transcript runs beside a copy of every guest of cli/ (check-transcript.py).
            foreach(guest IN LISTS guests)
                isoline_register_doc_file(PATH "${guest}" TEST docs-transcript-${name})
            endforeach()
        endforeach()
        # The check itself: a transcript that says 6 x 7 is 41 must be refused, with the line it got wrong.
        add_test(NAME docs-transcript-check-refuses
                 COMMAND ${checkTranscript} "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wrong.console")
        set_tests_properties(docs-transcript-check-refuses PROPERTIES LABELS "unit;example;docs;lint"
                             PASS_REGULAR_EXPRESSION "-41\n\\+42")
        # The pages and the README against what is tested (scripts/check-site-pages.py): here, where every file a
        # page shows, the transcripts included, is a row of the manifest.
        add_test(NAME docs-examples-lint
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-site-pages.py"
                         --manifest "${PROJECT_BINARY_DIR}/docs-examples-manifest.txt" "${PROJECT_SOURCE_DIR}")
        set_tests_properties(docs-examples-lint PROPERTIES LABELS "docs;lint")
    endif()
endif()
