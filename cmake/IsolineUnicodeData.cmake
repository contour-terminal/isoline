# SPDX-License-Identifier: Apache-2.0
#
# The Unicode data a fetched libunicode generates its tables from, taken from scripts/fetch-tools.py's cache
# instead of www.unicode.org at every configure.
#
# libunicode's configure (0.10.0) downloads UCD.zip, IdnaMappingTable.txt and, with its tests, IdnaTestV2.txt
# from www.unicode.org unless LIBUNICODE_UCD_DIR names an extracted UCD and LIBUNICODE_IDNA_DIR a directory
# holding the IDNA files. unicode.org times out on, or refuses, GitHub's runners, and libunicode gives a download
# one attempt. So the three are pinned in scripts/tools.lock (unicode-ucd, unicode-idna-mapping,
# unicode-idna-test), fetched by fetch-tools.py (retried, verified, and kept in one cache every tree and worktree
# shares), and handed to libunicode from there:
# - CI fetches them before it configures (.github/actions/unicode-data, cached by actions/cache) and sets
#   ISOLINE_REQUIRE_UNICODE_DATA: the configure only looks the copies up, and fails, naming the fetch, when the
#   cache lacks one, rather than reach unicode.org. ISOLINE_UNICODE_DATA_CACHE names the cache it fetched into.
# - Isoline's own configure (the top-level project) fetches what the cache lacks.
# - A parent project's configure only looks the copies up, and lets libunicode download what is missing, as it
#   did before: a consumer's configure writes nothing outside its trees.
# The cache is ISOLINE_UNICODE_DATA_CACHE when that environment variable is set, else fetch-tools.py's own
# (~/.cache/isoline-tools).

include_guard(GLOBAL)

# The lock's tools: the UCD, then the IDNA files libunicode reads from one directory.
set(isolineUnicodeDataTools unicode-ucd unicode-idna-mapping unicode-idna-test)

## @brief Points libunicode's LIBUNICODE_UCD_DIR and LIBUNICODE_IDNA_DIR at the Unicode data fetch-tools.py
## pinned, fetching it first where the file's header says so; called before core-cpp's CPM row configures
## libunicode. A value the user set (one this function did not) is kept. The IDNA files are copied into one
## directory of the build tree, since fetch-tools.py keeps each in a tree of its own.
function(isoline_use_pinned_unicode_data)
    set(required "$ENV{ISOLINE_REQUIRE_UNICODE_DATA}")
    set(arguments "")
    if(DEFINED ENV{ISOLINE_UNICODE_DATA_CACHE} AND NOT "$ENV{ISOLINE_UNICODE_DATA_CACHE}" STREQUAL "")
        list(APPEND arguments --cache "$ENV{ISOLINE_UNICODE_DATA_CACHE}")
    endif()
    if(required OR NOT PROJECT_IS_TOP_LEVEL)
        list(APPEND arguments --cached)
    endif()
    find_package(Python3 COMPONENTS Interpreter)
    set(missing "")
    foreach(tool IN LISTS isolineUnicodeDataTools)
        set(path "")
        if(Python3_Interpreter_FOUND)
            execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-tools.py"
                                    --tool ${tool} ${arguments}
                            OUTPUT_VARIABLE path OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE lookup)
            if(NOT lookup EQUAL 0)
                set(path "")
            endif()
        endif()
        if(path)
            set(${tool} "${path}")
        else()
            list(APPEND missing ${tool})
        endif()
    endforeach()

    if(missing)
        list(JOIN missing " " missingTools)
        set(fetch "for tool in ${missingTools}; do python3 -I scripts/fetch-tools.py --tool $tool; done")
        # A tree whose libunicode was configured before (a build tree a CI shard unpacked, its configure re-run) holds
        # the tables libunicode generated, and libunicode downloads nothing then: the values it has are kept.
        if(required AND DEFINED CACHE{LIBUNICODE_UCD_DIR})
            message(STATUS "[isoline] libunicode: no pinned Unicode data (${missingTools}) for this reconfigure; "
                           "the tree keeps the data it was configured with")
            return()
        endif()
        if(required)
            message(FATAL_ERROR "[isoline] libunicode: ISOLINE_REQUIRE_UNICODE_DATA is set, and the cache of "
                                "scripts/fetch-tools.py holds no ${missingTools}: libunicode would download them "
                                "from www.unicode.org. Fetch them first: `${fetch}`")
        endif()
        message(STATUS "[isoline] libunicode: no pinned Unicode data (${missingTools}); libunicode downloads it "
                       "from www.unicode.org. To fetch it once instead: `${fetch}`")
        return()
    endif()

    cmake_path(GET unicode-ucd PARENT_PATH ucdDirectory)
    set(idnaDirectory "${PROJECT_BINARY_DIR}/unicode-data/idna")
    file(MAKE_DIRECTORY "${idnaDirectory}")
    list(SUBLIST isolineUnicodeDataTools 1 -1 idnaTools)
    foreach(tool IN LISTS idnaTools)
        cmake_path(GET ${tool} FILENAME name)
        file(COPY_FILE "${${tool}}" "${idnaDirectory}/${name}" ONLY_IF_DIFFERENT)
    endforeach()
    # libunicode declares both as cache entries, and under its policies (CMake 3.14) a cache entry replaces a
    # normal variable: they are set as cache entries here, replacing only a value this function set before.
    foreach(row IN ITEMS "LIBUNICODE_UCD_DIR|${ucdDirectory}" "LIBUNICODE_IDNA_DIR|${idnaDirectory}")
        string(REPLACE "|" ";" row "${row}")
        list(GET row 0 variable)
        list(GET row 1 directory)
        if(NOT DEFINED CACHE{${variable}} OR "$CACHE{${variable}}" STREQUAL "$CACHE{_ISOLINE_${variable}}")
            set(${variable} "${directory}" CACHE PATH "Path to libunicode's Unicode data (Isoline: the pinned copy)"
                FORCE)
            set(_ISOLINE_${variable} "${directory}" CACHE INTERNAL "The ${variable} Isoline set")
        endif()
    endforeach()
    message(STATUS "[isoline] libunicode: the pinned Unicode data (${ucdDirectory}, ${idnaDirectory})")
endfunction()
