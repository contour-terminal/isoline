# SPDX-License-Identifier: Apache-2.0
#
# The build identity's hash (D3 of the AOT cache plan), in script mode: run at build time by the command
# isoline_build_identity() adds (cmake/IsolineBuildIdentity.cmake), and by the test
# build-identity-tracks-sources over a fixture tree.
#
#   cmake -DMANIFEST=<file> -DSOURCE_ROOT=<dir> -DBINARY_ROOT=<dir> -DTEMPLATE=<BuildIdentity.cpp.in>
#         -DOUTPUT=<BuildIdentity.cpp> -DINPUTS=<file> [-DSTAMP=<file>]
#         [-DCOMPILER=<path> -DCOMPILER_VERSION_ARGUMENT=<argument>] -P IsolineBuildIdentityHash.cmake
#
# MANIFEST holds one line per input, as isoline_build_identity() generates it for one configuration:
#     file <absolute path>        a file the engine is built from
#     input <name> <path>         one from outside the trees, hashed under <name> (core-cpp's MANIFEST)
#     setting <name>=<value>      a value its build depends on (compiler, configuration, ISOLINE_* options)
# Each file is named by its path relative to the root it lies under, the binary root (which may lie inside
# the source root) first, as `binary:<path>`, so that moving either tree leaves the identity unchanged. A
# file a row of cmake/BuildIdentityExclusions.cmake matches is refused: the rows say what the engine does
# not list, so one that matches a file it lists is wrong. OUTPUT itself is left out. Where COMPILER is
# given, the SHA-256 of what it prints for COMPILER_VERSION_ARGUMENT is a setting too, read now rather
# than at the configure, so that a compiler upgraded in place changes the identity. The digest is the
# SHA-256 of
#     <path>\t<SHA-256 of the file's content>\n      for every file, sorted by path, then
#     setting <name>=<value>\n                       for every setting, in the manifest's order.
# A tab rather than D3's NUL separates the path from its digest, since a CMake string cannot hold a NUL;
# neither field can hold a newline, and the digest is 64 hex digits, so the text stays unambiguous.
#
# OUTPUT is TEMPLATE configured with the digest, and INPUTS the text that was hashed, which the
# completeness lint reads. Each is written only when its content changes, so an unchanged tree relinks
# nothing. STAMP, where given, is touched every time: the build's record that the hash ran.

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS MANIFEST SOURCE_ROOT BINARY_ROOT TEMPLATE OUTPUT INPUTS)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "IsolineBuildIdentityHash.cmake: -D${variable}=... is required")
    endif()
endforeach()

include("${CMAKE_CURRENT_LIST_DIR}/BuildIdentityExclusions.cmake")

## @brief Writes @p content to @p path unless the file already holds exactly that.
function(_isoline_write_if_changed path content)
    if(EXISTS "${path}")
        file(READ "${path}" existing)
        if(existing STREQUAL content)
            return()
        endif()
    endif()
    file(WRITE "${path}" "${content}")
endfunction()

cmake_path(NORMAL_PATH SOURCE_ROOT OUTPUT_VARIABLE sourceRoot)
cmake_path(NORMAL_PATH BINARY_ROOT OUTPUT_VARIABLE binaryRoot)
cmake_path(NORMAL_PATH OUTPUT OUTPUT_VARIABLE outputPath)

file(STRINGS "${MANIFEST}" manifestLines)
set(fileEntries "")
set(settingsText "")
foreach(line IN LISTS manifestLines)
    if(line STREQUAL "")
        continue()
    elseif(line MATCHES "^file (.+)$")
        cmake_path(NORMAL_PATH CMAKE_MATCH_1 OUTPUT_VARIABLE path)
        if(path STREQUAL outputPath)
            continue()
        endif()
        cmake_path(IS_PREFIX binaryRoot "${path}" NORMALIZE isUnderBinaryRoot)
        cmake_path(IS_PREFIX sourceRoot "${path}" NORMALIZE isUnderSourceRoot)
        if(isUnderBinaryRoot)
            cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${binaryRoot}" OUTPUT_VARIABLE relative)
            set(name "binary:${relative}")
        elseif(isUnderSourceRoot)
            cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${sourceRoot}" OUTPUT_VARIABLE name)
        else()
            message(FATAL_ERROR "[isoline] build identity: ${path} lies under neither the source root "
                                "${sourceRoot} nor the binary root ${binaryRoot}, so no path-independent name names it")
        endif()
        isoline_build_identity_exclusion_of("${name}" exclusion)
        if(NOT exclusion STREQUAL "")
            message(FATAL_ERROR "[isoline] build identity: the engine lists ${name}, which the exclusion row "
                                "'${exclusion}' (cmake/BuildIdentityExclusions.cmake) says it does not")
        endif()
        if(NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
            message(FATAL_ERROR "[isoline] build identity: the input ${name} (${path}) is not a file")
        endif()
        file(SHA256 "${path}" digest)
        list(APPEND fileEntries "${name}\t${digest}")
    elseif(line MATCHES "^input ([^ ]+) (.+)$")
        set(name "${CMAKE_MATCH_1}")
        if(NOT EXISTS "${CMAKE_MATCH_2}" OR IS_DIRECTORY "${CMAKE_MATCH_2}")
            message(FATAL_ERROR "[isoline] build identity: the input ${name} (${CMAKE_MATCH_2}) is not a file")
        endif()
        file(SHA256 "${CMAKE_MATCH_2}" digest)
        list(APPEND fileEntries "${name}\t${digest}")
    elseif(line MATCHES "^setting [^=]+=")
        string(APPEND settingsText "${line}\n")
    else()
        message(FATAL_ERROR "[isoline] build identity: ${MANIFEST}: malformed line '${line}'")
    endif()
endforeach()
# A file listed twice (a source that is also in a header set) is hashed once.
list(REMOVE_DUPLICATES fileEntries)
list(SORT fileEntries)

set(hashedText "")
foreach(entry IN LISTS fileEntries)
    string(APPEND hashedText "${entry}\n")
endforeach()
string(APPEND hashedText "${settingsText}")
if(DEFINED COMPILER)
    execute_process(COMMAND "${COMPILER}" "${COMPILER_VERSION_ARGUMENT}" RESULT_VARIABLE result
                    OUTPUT_VARIABLE versionOutput ERROR_VARIABLE versionErrors)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "[isoline] build identity: ${COMPILER} ${COMPILER_VERSION_ARGUMENT} failed:\n${versionErrors}")
    endif()
    string(SHA256 versionDigest "${versionOutput}")
    string(APPEND hashedText "setting compiler-version-output=${versionDigest}\n")
endif()
string(SHA256 identity "${hashedText}")

# The digest as the initializer of a Digest: 32 bytes, in the order SHA-256 writes them.
set(bytes "")
foreach(offset RANGE 0 62 2)
    string(SUBSTRING "${identity}" ${offset} 2 byte)
    list(APPEND bytes "std::byte {0x${byte}}")
endforeach()
list(JOIN bytes ", " ISOLINE_BUILD_IDENTITY_BYTES)
set(ISOLINE_BUILD_IDENTITY_HEX "${identity}")

_isoline_write_if_changed("${INPUTS}" "${hashedText}")
# configure_file() leaves an unchanged output untouched.
configure_file("${TEMPLATE}" "${OUTPUT}" @ONLY)
if(DEFINED STAMP)
    file(TOUCH "${STAMP}")
endif()
