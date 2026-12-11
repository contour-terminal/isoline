# SPDX-License-Identifier: Apache-2.0
#
# Reads tests/spec/compiled-skips.txt's rows: the commands the compiled engine skips beyond files.txt's pins, per
# file, on every target or on one; and tests/spec/object-outside.txt's, of the same shape (the modules the object
# route leaves outside it, per file). Script-mode safe (cmake -P), so that CompiledSkips_test.cmake drives it with
# rows of its own.

## @brief Reads compiled-skips.txt's rows (`<source> <path> <skips> [<architecture>]`) into the caller's scope:
## for each file, the skips the compiled engine adds to files.txt's pin on HOST, as <PREFIX>_<source>/<path>
## (the sum of the file's row without an architecture and its row of HOST; unset when neither exists); and every
## file a row names, whatever its architecture, once each, as <PREFIX>Files. Fails on a malformed row, on an
## architecture ARCHITECTURES does not list, and on two rows of one file and architecture.
## @param PREFIX The variables' prefix.
## @param HOST The architecture the compiled engine generates code for (ISOLINE_HOST_ARCHITECTURE); empty where
##             there is none, so that only the rows without an architecture apply.
## @param ARCHITECTURES The architectures a row may name (ISOLINE_COMPILED_ARCHITECTURES: machine::Architecture's
##                      enumerators).
## @param ROWS The file's rows, comments left out.
## @param FILE The file the rows are of, as its messages name it; tests/spec/compiled-skips.txt when not given.
function(isoline_read_compiled_skips)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "PREFIX;HOST;FILE" "ARCHITECTURES;ROWS")
    if(NOT arg_FILE)
        set(arg_FILE "tests/spec/compiled-skips.txt")
    endif()
    set(files)
    set(seen)
    foreach(entry IN LISTS arg_ROWS)
        if(NOT entry MATCHES "^([^ ]+) +([^ ]+) +([0-9]+)( +([^ ]+))?$")
            message(FATAL_ERROR "${arg_FILE}: expected '<source> <path> <skips> [<architecture>]', "
                                "got '${entry}'")
        endif()
        set(file "${CMAKE_MATCH_1}/${CMAKE_MATCH_2}")
        set(skips "${CMAKE_MATCH_3}")
        set(architecture "${CMAKE_MATCH_5}")
        if(architecture AND NOT architecture IN_LIST arg_ARCHITECTURES)
            list(JOIN arg_ARCHITECTURES ", " known)
            message(FATAL_ERROR "${arg_FILE}: unknown architecture '${architecture}' in '${entry}' "
                                "(one of ${known})")
        endif()
        set(key "${file}@${architecture}")
        if(key IN_LIST seen)
            if(architecture)
                message(FATAL_ERROR "${arg_FILE}: names ${file} twice for ${architecture}")
            endif()
            message(FATAL_ERROR "${arg_FILE}: names ${file} twice for every target")
        endif()
        list(APPEND seen "${key}")
        if(NOT file IN_LIST files)
            list(APPEND files "${file}")
        endif()
        if(architecture AND NOT architecture STREQUAL arg_HOST)
            continue()
        endif()
        if(DEFINED "total_${file}")
            math(EXPR skips "${total_${file}} + ${skips}")
        endif()
        set("total_${file}" "${skips}")
        set("${arg_PREFIX}_${file}" "${skips}" PARENT_SCOPE)
    endforeach()
    set("${arg_PREFIX}Files" "${files}" PARENT_SCOPE)
endfunction()
