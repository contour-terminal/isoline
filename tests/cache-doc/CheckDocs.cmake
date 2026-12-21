# SPDX-License-Identifier: Apache-2.0
#
# cache-doc-current: the tables docs/cache.md and docs/cli.md print are the ones the code reads. Each
# generated table sits between two marker lines, as every generated block of the documentation does
# (scripts/generated-blocks.txt, whose rows name this lint as the owner of these),
#     <!-- NAME:begin -->
#     <!-- NAME:end -->
# and this script regenerates the same text and compares it with what lies between them:
#   envelope                   isoline_doc_tables envelope        (cache::EnvelopeFields)         docs/cache.md
#   payload-sections           isoline_doc_tables payload-sections (object::PayloadSections)      docs/cache.md
#   build-identity-exclusions  ISOLINE_BUILD_IDENTITY_EXCLUSIONS  (cmake/BuildIdentityExclusions.cmake)  docs/cache.md
#   build-identity-headers     ISOLINE_BUILD_IDENTITY_SYSTEM_HEADERS (the same file)                 docs/cache.md
#   cli-exit-codes             isoline_doc_tables exit-codes      (cli::Refusals)                 docs/cli.md
# A row added to a table is therefore a failure of this lint until the document says it. A marker that is
# missing, or a block with no table, fails too.
#
#   cmake -DTOOL=<isoline_doc_tables> -DSOURCE_ROOT=<dir> [-DTOOL_EMULATOR=<a|b|c>] [-DUPDATE=ON] -P CheckDocs.cmake
#
# With -DUPDATE=ON the blocks are rewritten to what the code says, instead of compared: how a table that
# changed is brought up to date (the surrounding prose is the author's to revise).
#
# Data-driven: a table is a row of ISOLINE_GENERATED_TABLES below (name, document, how it is generated).

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS TOOL SOURCE_ROOT)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "cache-doc-current: -D${variable}= is required")
    endif()
endforeach()

string(REPLACE "|" ";" emulator "${TOOL_EMULATOR}")

include("${SOURCE_ROOT}/cmake/BuildIdentityExclusions.cmake")

## The text of a table the tool prints.
function(isoline_table_from_tool name outVar)
    execute_process(COMMAND ${emulator} "${TOOL}" "${name}" OUTPUT_VARIABLE text RESULT_VARIABLE status)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "cache-doc-current: ${TOOL} ${name} failed (${status})")
    endif()
    set(${outVar} "${text}" PARENT_SCOPE)
endfunction()

## The markdown table of rows `name|reason|pattern`, as the build identity's data holds them.
function(isoline_table_from_rows rows outVar)
    set(table "| Name | Why it is left out | Pattern |\n| --- | --- | --- |\n")
    foreach(row IN LISTS rows)
        if(NOT row MATCHES "^([^|]+)[|]([^|]+)[|](.+)$")
            message(FATAL_ERROR "cache-doc-current: malformed row '${row}'")
        endif()
        string(REPLACE "|" "\\|" pattern "${CMAKE_MATCH_3}")
        string(APPEND table "| ${CMAKE_MATCH_1} | ${CMAKE_MATCH_2} | `${pattern}` |\n")
    endforeach()
    set(${outVar} "${table}" PARENT_SCOPE)
endfunction()

## Rows: name,document,kind,source (comma-separated, as a semicolon would split the list): how a table is generated (tool: the tool prints the table named
## `source`; rows: a CMake list variable of `name|reason|pattern` rows).
set(ISOLINE_GENERATED_TABLES
    "envelope,docs/cache.md,tool,envelope"
    "payload-sections,docs/cache.md,tool,payload-sections"
    "build-identity-exclusions,docs/cache.md,rows,ISOLINE_BUILD_IDENTITY_EXCLUSIONS"
    "build-identity-headers,docs/cache.md,rows,ISOLINE_BUILD_IDENTITY_SYSTEM_HEADERS"
    "cli-exit-codes,docs/cli.md,tool,exit-codes")

set(failures "")
foreach(table IN LISTS ISOLINE_GENERATED_TABLES)
    string(REPLACE "," ";" table "${table}")
    list(GET table 0 name)
    list(GET table 1 document)
    list(GET table 2 kind)
    list(GET table 3 source)
    if(kind STREQUAL "tool")
        isoline_table_from_tool("${source}" expected)
    else()
        isoline_table_from_rows("${${source}}" expected)
    endif()
    file(READ "${SOURCE_ROOT}/${document}" text)
    set(begin "<!-- ${name}:begin -->\n")
    set(end "<!-- ${name}:end -->\n")
    string(FIND "${text}" "${begin}" beginAt)
    string(FIND "${text}" "${end}" endAt)
    if(beginAt EQUAL -1 OR endAt EQUAL -1 OR endAt LESS beginAt)
        string(APPEND failures "${document}: no block between '${begin}' and '${end}'\n")
        continue()
    endif()
    string(LENGTH "${begin}" beginLength)
    math(EXPR contentAt "${beginAt} + ${beginLength}")
    math(EXPR contentLength "${endAt} - ${contentAt}")
    string(SUBSTRING "${text}" ${contentAt} ${contentLength} actual)
    if(UPDATE AND NOT actual STREQUAL expected)
        string(SUBSTRING "${text}" 0 ${contentAt} before)
        string(SUBSTRING "${text}" ${endAt} -1 after)
        file(WRITE "${SOURCE_ROOT}/${document}" "${before}${expected}${after}")
        message(STATUS "cache-doc-current: rewrote the block '${name}' of ${document}")
    elseif(NOT actual STREQUAL expected)
        string(APPEND failures "${document}: the block '${name}' is out of date.\n--- expected (from the code)\n${expected}--- found\n${actual}")
    endif()
endforeach()

if(failures)
    message(FATAL_ERROR "cache-doc-current:\n${failures}")
endif()
message(STATUS "cache-doc-current: ok")
