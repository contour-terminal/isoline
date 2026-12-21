# SPDX-License-Identifier: Apache-2.0
#
# The programs, guests and terminal transcripts the website shows (website/, mkdocs.yml). Its pages hold no code of
# their own: they include the regions these files mark with --8<-- comments. Each program is built as every example
# is and must print exactly its <name>.expected.txt; each transcript's commands run and must print what it says.

## @brief Builds <name>.cpp and holds its output to <name>.expected.txt.
##
## website_program(<name>)
function(website_program name)
    set(target "website_${name}")
    add_executable(${target} ${name}.cpp)
    target_link_libraries(${target} PRIVATE isoline::text)
    isoline_example_policy(${target})
    add_dependencies(website_examples ${target})
    add_test(NAME example.website.${name}
             COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:${target}>"
                     "-DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/${name}.expected.txt"
                     "-DEMULATOR=$<JOIN:$<TARGET_PROPERTY:${target},CROSSCOMPILING_EMULATOR>,|>"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckOutput.cmake")
    set_tests_properties(example.website.${name} PROPERTIES LABELS "unit;example")
endfunction()

# Every program, for scripts/site-gate.sh, which builds nothing else of the tree.
add_custom_target(website_examples)

find_package(Threads REQUIRED)
foreach(name IN ITEMS taste first_call host_function dynamic_call errors limits fastest_engine)
    website_program(${name})
endforeach()
target_link_libraries(website_limits PRIVATE Threads::Threads)

# The transcripts need the tool, which only Isoline's own tree builds, and a host that runs it and has the compiled
# engine, whose objects one of them makes. The shell they show is a POSIX one.
get_property(hostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(TARGET isoline AND hostRunsCompiledCode AND NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        set(checkTranscript "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/check-transcript.py"
                            --isoline "$<TARGET_FILE:isoline>")
        file(GLOB transcripts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cli/*.console")
        foreach(transcript IN LISTS transcripts)
            cmake_path(GET transcript STEM name)
            add_test(NAME example.website.cli.${name} COMMAND ${checkTranscript} "${transcript}")
            set_tests_properties(example.website.cli.${name} PROPERTIES LABELS "unit;example")
        endforeach()
        # The check itself: a transcript that says 6 x 7 is 41 must be refused, with the line it got wrong.
        add_test(NAME example.website.cli-check-refuses
                 COMMAND ${checkTranscript} "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/wrong.console")
        set_tests_properties(example.website.cli-check-refuses PROPERTIES LABELS "unit;example"
                             PASS_REGULAR_EXPRESSION "-41\n\\+42")
    endif()
endif()
