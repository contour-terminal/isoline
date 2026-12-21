# SPDX-License-Identifier: Apache-2.0
#
# The documentation examples' harness: every program a page of the website shows is built as every example is, and
# run as a reader would run it, by RunDocExample.cmake. Each is one row, isoline_add_doc_example(); the rows together
# are written to a manifest that the pages' lint reads, so that a page includes only what is tested.

include_guard(GLOBAL)

# Every example program, for scripts/site-gate.sh, which builds nothing else of the tree.
if(NOT TARGET docs_examples)
    add_custom_target(docs_examples)
endif()

## @brief Records the file @p path as part of the CTest @p ctest, of @p kind (source, expected, data or registered),
## for the manifest isoline_write_doc_examples_manifest() writes; the optional fourth argument is the build.yml job
## that runs @p ctest where this tree does not (isoline_register_doc_source()), "-" for none.
function(isoline_doc_examples_record path ctest kind)
    set(lane "-")
    if(ARGC GREATER 3)
        set(lane "${ARGV3}")
    endif()
    cmake_path(ABSOLUTE_PATH path BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    set_property(GLOBAL APPEND PROPERTY ISOLINE_DOC_EXAMPLES_ROWS "${path}\t${ctest}\t${kind}\t${lane}")
endfunction()

## @brief Builds a documentation example and registers its run.
##
## isoline_add_doc_example(NAME <name> SOURCES <file>... LIBRARIES <target>... EXPECTED <file>
##                         [EXPECTED_STDERR <file>] [DATA <file>...] [ARGS <argument>...] [EXIT <status>]
##                         [TIMEOUT <seconds>] [LABELS <label>...])
## isoline_add_doc_example(NAME <name> TARGET <target> SOURCES <file>... EXPECTED <file> ...)
##
## The program is the target docs_example_<name>, built with the policy of Isoline's own targets inside its tree
## (isoline_example_policy()); or, with TARGET, a target the example's own CMakeLists.txt defines as a reader would
## write it, which a page shows (SOURCES then only records its sources). Its run is the CTest docs-example-<name>, labelled docs-examples (with unit and example,
## the labels every example run has) and LABELS. The run happens in an empty directory holding only DATA, under a
## cross build's emulator, within TIMEOUT seconds (default 30), and must exit with EXIT (default 0) and print exactly
## EXPECTED, and EXPECTED_STDERR on stderr if given.
function(isoline_add_doc_example)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "NAME;TARGET;EXPECTED;EXPECTED_STDERR;EXIT;TIMEOUT"
                          "SOURCES;LIBRARIES;DATA;ARGS;LABELS")
    set(requiredArguments NAME SOURCES EXPECTED)
    if(NOT arg_TARGET)
        list(APPEND requiredArguments LIBRARIES)
    endif()
    foreach(required IN LISTS requiredArguments)
        if(NOT arg_${required})
            message(FATAL_ERROR "isoline_add_doc_example: ${required} is required")
        endif()
    endforeach()
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "isoline_add_doc_example(${arg_NAME}): unknown arguments ${arg_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT DEFINED arg_EXIT)
        set(arg_EXIT 0)
    endif()
    if(NOT DEFINED arg_TIMEOUT)
        set(arg_TIMEOUT 30)
    endif()

    set(target "docs_example_${arg_NAME}")
    if(arg_TARGET)
        set(target "${arg_TARGET}")
    endif()
    set(test "docs-example-${arg_NAME}")
    # Beside this file, found from the function: a variable set where the file is included would be empty in every
    # directory the include guard kept it from being included again, and `cmake -P ""` passes, running nothing.
    set(runner "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/RunDocExample.cmake")
    if(NOT EXISTS "${runner}")
        message(FATAL_ERROR "isoline_add_doc_example(${arg_NAME}): no runner at '${runner}'")
    endif()
    if(NOT arg_TARGET)
        add_executable(${target} ${arg_SOURCES})
        target_link_libraries(${target} PRIVATE ${arg_LIBRARIES})
    endif()
    isoline_example_policy(${target})
    add_dependencies(docs_examples ${target})

    set(data "")
    foreach(file IN LISTS arg_DATA)
        cmake_path(ABSOLUTE_PATH file BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        list(APPEND data "${file}")
        isoline_doc_examples_record("${file}" ${test} data)
    endforeach()
    set(expectedStderr "")
    if(arg_EXPECTED_STDERR)
        cmake_path(ABSOLUTE_PATH arg_EXPECTED_STDERR BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
        set(expectedStderr "${arg_EXPECTED_STDERR}")
        isoline_doc_examples_record("${arg_EXPECTED_STDERR}" ${test} expected)
    endif()
    cmake_path(ABSOLUTE_PATH arg_EXPECTED BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    isoline_doc_examples_record("${arg_EXPECTED}" ${test} expected)
    foreach(source IN LISTS arg_SOURCES)
        isoline_doc_examples_record("${source}" ${test} source)
    endforeach()

    list(JOIN data "|" dataArgument)
    list(JOIN arg_ARGS "|" argsArgument)
    add_test(NAME ${test}
             COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:${target}>"
                     "-DEXPECTED=${arg_EXPECTED}" "-DEXPECTED_STDERR=${expectedStderr}" "-DEXIT=${arg_EXIT}"
                     "-DDATA=${dataArgument}" "-DARGS=${argsArgument}"
                     "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/${test}.work"
                     # A cross build's emulator, which CTest would put before the program but not before this
                     # script's program.
                     "-DEMULATOR=$<JOIN:$<TARGET_PROPERTY:${target},CROSSCOMPILING_EMULATOR>,|>"
                     -P "${runner}")
    set_tests_properties(${test} PROPERTIES LABELS "unit;example;docs-examples;${arg_LABELS}"
                                            TIMEOUT ${arg_TIMEOUT})
endfunction()

## @brief Records @p path as a file a page may show that a CTest other than an example's checks (a transcript, a
## build script), so that the pages' lint accepts an include of it.
##
## isoline_register_doc_file(PATH <file> TEST <ctest>)
function(isoline_register_doc_file)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "PATH;TEST" "")
    if(NOT arg_PATH OR NOT arg_TEST)
        message(FATAL_ERROR "isoline_register_doc_file: PATH and TEST are required")
    endif()
    isoline_doc_examples_record("${arg_PATH}" ${arg_TEST} registered)
endfunction()

## @brief Records @p PATH as a file a page shows that the CTest @p TEST checks, though not every tree registers it:
## a source of another phase's test (an install test, a module consumer), or an example only some hosts run.
##
## isoline_register_doc_source(PATH <file> TEST <ctest> [CONDITION <cmake condition> LANE <build.yml job>])
##
## Without CONDITION, @p TEST runs wherever this tree builds the docs examples. With it, @p TEST runs only where
## CONDITION holds, and LANE names the job of .github/workflows/build.yml that runs it there; the row is recorded
## whether or not CONDITION holds here, so that the pages' lint accepts the file in every tree, and the lint holds
## LANE to the workflow (doc-source-lane-missing). Where CONDITION holds, @p TEST must exist by the end of the
## configure. Called from tests/CMakeLists.txt, beside the install tests, since tests/consumer is a project of its
## own.
function(isoline_register_doc_source)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "PATH;TEST;CONDITION;LANE" "")
    if(NOT arg_PATH OR NOT arg_TEST)
        message(FATAL_ERROR "isoline_register_doc_source: PATH and TEST are required")
    endif()
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "isoline_register_doc_source(${arg_PATH}): unknown arguments ${arg_UNPARSED_ARGUMENTS}")
    endif()
    if(DEFINED arg_CONDITION AND NOT arg_LANE)
        message(FATAL_ERROR "isoline_register_doc_source(${arg_PATH}): a CONDITION needs the LANE running ${arg_TEST}")
    endif()
    if(arg_LANE AND NOT DEFINED arg_CONDITION)
        message(FATAL_ERROR "isoline_register_doc_source(${arg_PATH}): a LANE without a CONDITION says nothing")
    endif()
    set(holds ON)
    set(lane "-")
    if(DEFINED arg_CONDITION)
        cmake_language(EVAL CODE "if(${arg_CONDITION})\nset(holds ON)\nelse()\nset(holds OFF)\nendif()")
        set(lane "${arg_LANE}")
    endif()
    isoline_doc_examples_record("${arg_PATH}" ${arg_TEST} registered "${lane}")
    if(holds)
        get_property(expected GLOBAL PROPERTY ISOLINE_DOC_SOURCE_TESTS)
        if(NOT expected)
            cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL isoline_check_doc_source_tests)
        endif()
        set_property(GLOBAL APPEND PROPERTY ISOLINE_DOC_SOURCE_TESTS "${arg_TEST}")
    endif()
endfunction()

## @brief The tests of @p directory and of every directory below it, appended to @p outVar.
function(isoline_doc_tests_below directory outVar)
    get_property(isolineDocTestsHere DIRECTORY "${directory}" PROPERTY TESTS)
    set(isolineDocTestsFound ${${outVar}} ${isolineDocTestsHere})
    get_property(subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(subdirectory IN LISTS subdirectories)
        isoline_doc_tests_below("${subdirectory}" isolineDocTestsFound)
    endforeach()
    set(${outVar} ${isolineDocTestsFound} PARENT_SCOPE)
endfunction()

## @brief Fails the configure if a test isoline_register_doc_source() expects here, its condition holding, was never
## registered. Deferred to the end of the top-level directory, after the install tests (cmake/IsolineInstall.cmake).
function(isoline_check_doc_source_tests)
    get_property(expected GLOBAL PROPERTY ISOLINE_DOC_SOURCE_TESTS)
    set(registered "")
    isoline_doc_tests_below("${CMAKE_SOURCE_DIR}" registered)
    foreach(test IN LISTS expected)
        if(NOT test IN_LIST registered)
            message(FATAL_ERROR "isoline_register_doc_source: its condition holds, but no test ${test} is registered")
        endif()
    endforeach()
endfunction()

## @brief Writes the manifest of every file isoline_add_doc_example() and isoline_register_doc_file() recorded, one
## row per file, `<path relative to @p sourceDirectory>\t<ctest>\t<kind>\t<lane>`, sorted, to @p file.
##
## isoline_write_doc_examples_manifest(<file> <sourceDirectory>)
function(isoline_write_doc_examples_manifest file sourceDirectory)
    get_property(rows GLOBAL PROPERTY ISOLINE_DOC_EXAMPLES_ROWS)
    set(relativeRows "")
    foreach(row IN LISTS rows)
        string(REPLACE "\t" ";" fields "${row}")
        list(GET fields 0 path)
        list(GET fields 1 ctest)
        list(GET fields 2 kind)
        list(GET fields 3 lane)
        cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${sourceDirectory}")
        list(APPEND relativeRows "${path}\t${ctest}\t${kind}\t${lane}")
    endforeach()
    list(SORT relativeRows)
    list(JOIN relativeRows "\n" text)
    file(CONFIGURE OUTPUT "${file}" CONTENT "${text}\n" @ONLY)
endfunction()
