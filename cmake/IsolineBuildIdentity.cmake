# SPDX-License-Identifier: Apache-2.0
#
# The build identity (D3 of the AOT cache plan): a SHA-256 over everything the engine is built from,
# computed at build time, which the cache puts into every key so that an object compiled by one build is
# never loaded by another (spec §14 rule 4). A dirty tree gets a new identity on every edit.
#
# isoline_build_identity() reads the engine's inputs from the build itself rather than from a list: every
# target named isoline_* in the root's link closure, its sources and every file of its header sets,
# generated ones included. A target a later plan adds under src/isoline/ is in the identity by being
# linked, and the completeness lint (build-identity-complete) fails on any file under src/isoline/ that
# is neither hashed, nor owned by a target outside the engine, nor left out by a row of
# cmake/BuildIdentityExclusions.cmake. The hash itself is cmake/IsolineBuildIdentityHash.cmake.

include_guard(GLOBAL)

include("${CMAKE_CURRENT_LIST_DIR}/BuildIdentityExclusions.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/IsolineLinkedTargets.cmake")

set(ISOLINE_BUILD_IDENTITY_HASH_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/IsolineBuildIdentityHash.cmake")
set(ISOLINE_BUILD_IDENTITY_EXCLUSIONS_FILE "${CMAKE_CURRENT_LIST_DIR}/BuildIdentityExclusions.cmake")
cmake_path(SET ISOLINE_BUILD_IDENTITY_TEMPLATE NORMALIZE
           "${CMAKE_CURRENT_LIST_DIR}/../src/isoline/cache/BuildIdentity.cpp.in")
set(ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY_PROBE "${CMAKE_CURRENT_LIST_DIR}/probes/StandardLibrary.cpp")

# The settings the identity covers besides the files: (name, variable) rows, each hashed as
# `setting <name>=<value>`. The configuration ($<CONFIG>, never CMAKE_BUILD_TYPE, which a multi-config
# generator leaves empty), the standard library (_isoline_build_identity_standard_library()) and every
# ISOLINE_* option are added to them. The frontend variant tells clang from clang-cl, whose compiler id
# and version are the same.
set(ISOLINE_BUILD_IDENTITY_SETTINGS
    "compiler-id" CMAKE_CXX_COMPILER_ID
    "compiler-version" CMAKE_CXX_COMPILER_VERSION
    "compiler-frontend" CMAKE_CXX_COMPILER_FRONTEND_VARIANT)

# The compilers whose version the hash re-reads at build time, so that an upgraded compiler at the same
# path changes the identity without a new configure: (compiler id, the argument that prints the version).
# MSVC has no such argument (cl.exe prints its banner only beside an error); its version is the one the
# configure read, and an upgrade installs it at a new path, which a configure must pick up anyway.
set(ISOLINE_BUILD_IDENTITY_VERSION_ARGUMENTS
    "GNU" "--version"
    "Clang" "--version"
    "AppleClang" "--version")

# The cache types of the ISOLINE_* entries that are options: their values choose what is built. A path
# (FILEPATH, PATH) names a tool or a place, which would make the identity depend on where the tree is,
# and an INTERNAL entry is a result the compiler's own identity already decides. The options
# isoline_option() declared (cmake/IsolineOptions.cmake) are added by name, since a parent project that
# sets one as a normal variable leaves no cache entry (CMP0077); every value is read as a variable, so a
# normal variable wins over the cache, as it does for the build.
set(ISOLINE_BUILD_IDENTITY_OPTION_TYPES BOOL STRING)

## @brief Sets @p outVar to the C++ standard library the compiler builds with, as
## `<library>:<version macros>` (libstdc++, libc++ or msvc-stl), read from a probe compiled with the
## build's own compiler and flags (cmake/probes/StandardLibrary.cpp). Cached under a key of what chooses
## the library (the compiler, its version, target and sysroot, the flags of every configuration), so that
## a change of any of them, -stdlib=libc++ added to CMAKE_CXX_FLAGS say, probes again.
function(_isoline_build_identity_standard_library outVar)
    set(key "${CMAKE_CXX_COMPILER}|${CMAKE_CXX_COMPILER_VERSION}|${CMAKE_CXX_COMPILER_TARGET}|${CMAKE_SYSROOT}")
    string(APPEND key "|${CMAKE_CXX_FLAGS}|${CMAKE_TOOLCHAIN_FILE}")
    foreach(configuration IN LISTS CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE)
        string(TOUPPER "${configuration}" configuration)
        string(APPEND key "|${CMAKE_CXX_FLAGS_${configuration}}")
    endforeach()
    string(SHA256 key "${key}")
    if(DEFINED ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY AND ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY_KEY STREQUAL key)
        set(${outVar} "${ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY}" PARENT_SCOPE)
        return()
    endif()
    set(probeOutput "${CMAKE_BINARY_DIR}/CMakeFiles/isoline-standard-library-probe${CMAKE_EXECUTABLE_SUFFIX}")
    try_compile(compiled SOURCES "${ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY_PROBE}"
                CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON COPY_FILE "${probeOutput}"
                OUTPUT_VARIABLE probeLog)
    set(library "")
    if(compiled)
        file(STRINGS "${probeOutput}" marker REGEX "ISOLINE_STANDARD_LIBRARY[[][^]]*[]]")
        if(marker MATCHES "ISOLINE_STANDARD_LIBRARY[[]([^]]*)[]]")
            set(library "${CMAKE_MATCH_1}")
        endif()
    endif()
    if(library STREQUAL "")
        message(FATAL_ERROR "isoline_build_identity: the standard library probe failed:\n${probeLog}")
    endif()
    message(STATUS "[isoline] build identity: standard library ${library}")
    set(ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY "${library}" CACHE INTERNAL
        "The C++ standard library the build identity names (cmake/IsolineBuildIdentity.cmake)")
    set(ISOLINE_BUILD_IDENTITY_STANDARD_LIBRARY_KEY "${key}" CACHE INTERNAL
        "What the standard library probe ran under, hashed: another key probes again")
    set(${outVar} "${library}" PARENT_SCOPE)
endfunction()

## @brief Records @p FILES, sources of @p TARGET that another platform selects in place of the ones this
## build compiles (one float control row of several), so that the completeness lint accepts them: they
## are the engine's, and hashed where they are selected.
##
##     isoline_build_identity_alternatives(TARGET <target> FILES <file>...)
function(isoline_build_identity_alternatives)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "TARGET" "FILES")
    get_target_property(sourceDirectory ${arg_TARGET} SOURCE_DIR)
    foreach(file IN LISTS arg_FILES)
        cmake_path(ABSOLUTE_PATH file BASE_DIRECTORY "${sourceDirectory}" NORMALIZE)
        set_property(TARGET ${arg_TARGET} APPEND PROPERTY ISOLINE_BUILD_IDENTITY_ALTERNATIVES "${file}")
    endforeach()
endfunction()

## @brief Sets @p outVar to the targets @p target links directly: its LINK_LIBRARIES,
## INTERFACE_LINK_LIBRARIES and INTERFACE_LINK_LIBRARIES_DIRECT, read conservatively
## (_isoline_linked_targets(), every condition counts).
function(_isoline_build_identity_linked target outVar)
    set(linked "")
    foreach(property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES INTERFACE_LINK_LIBRARIES_DIRECT)
        get_target_property(items ${target} ${property})
        if(NOT items)
            continue()
        endif()
        foreach(item IN LISTS items)
            _isoline_linked_targets("${item}" linked)
        endforeach()
    endforeach()
    set(${outVar} "${linked}" PARENT_SCOPE)
endfunction()

## @brief Appends to @p outVar the object libraries @p target compiles in through a $<TARGET_OBJECTS:…> source
## without linking them (the MASM shared copy kernel's, src/isoline/CMakeLists.txt): @p target is built from
## their files as from its own.
function(_isoline_build_identity_object_sources target outVar)
    set(objectLibraries "${${outVar}}")
    get_target_property(sources ${target} SOURCES)
    foreach(source IN LISTS sources)
        if(source MATCHES "^[$]<TARGET_OBJECTS:([^>]+)>$")
            list(APPEND objectLibraries ${CMAKE_MATCH_1})
        endif()
    endforeach()
    set(${outVar} "${objectLibraries}" PARENT_SCOPE)
endfunction()

## @brief Sets @p outVar to the targets named isoline_* in the link closure of @p root, @p root included, and
## the object libraries whose objects a member takes.
function(_isoline_build_identity_closure root outVar)
    set(closure ${root})
    set(pending ${root})
    while(pending)
        list(POP_FRONT pending target)
        _isoline_build_identity_linked(${target} linked)
        _isoline_build_identity_object_sources(${target} linked)
        foreach(candidate IN LISTS linked)
            if(candidate MATCHES "^isoline_" AND NOT candidate IN_LIST closure)
                list(APPEND closure ${candidate})
                list(APPEND pending ${candidate})
            endif()
        endforeach()
    endwhile()
    set(${outVar} "${closure}" PARENT_SCOPE)
endfunction()

## @brief Appends to @p outVar the files @p target is built from, as absolute paths: its SOURCES and the
## files of every one of its header and module file sets. An entry that is a generator expression stays
## one, made absolute against the target's source directory when it is evaluated; a $<TARGET_OBJECTS:…>
## source is left out, its object library's own files standing for it in the closure.
function(_isoline_build_identity_files_of target outVar)
    set(files "${${outVar}}")
    get_target_property(sourceDirectory ${target} SOURCE_DIR)
    set(entries "")
    get_target_property(sources ${target} SOURCES)
    if(sources)
        list(APPEND entries ${sources})
    endif()
    foreach(kind IN ITEMS HEADER CXX_MODULE)
        set(setNames "")
        foreach(property IN ITEMS ${kind}_SETS INTERFACE_${kind}_SETS)
            get_target_property(names ${target} ${property})
            if(names)
                list(APPEND setNames ${names})
            endif()
        endforeach()
        list(REMOVE_DUPLICATES setNames)
        foreach(setName IN LISTS setNames)
            get_target_property(setFiles ${target} ${kind}_SET_${setName})
            if(setFiles)
                list(APPEND entries ${setFiles})
            endif()
        endforeach()
    endforeach()
    foreach(entry IN LISTS entries)
        if(entry MATCHES "^[$]<TARGET_OBJECTS:[^>]+>$")
            continue()
        elseif(entry MATCHES "[$]<")
            list(APPEND files "$<PATH:ABSOLUTE_PATH,NORMALIZE,${entry},${sourceDirectory}>")
        else()
            cmake_path(ABSOLUTE_PATH entry BASE_DIRECTORY "${sourceDirectory}" NORMALIZE)
            list(APPEND files "${entry}")
        endif()
    endforeach()
    set(${outVar} "${files}" PARENT_SCOPE)
endfunction()

## @brief Appends to @p outVar every buildsystem target of @p directory and of the directories beneath it.
function(_isoline_build_identity_targets_under directory outVar)
    set(targets "${${outVar}}")
    get_directory_property(own DIRECTORY "${directory}" BUILDSYSTEM_TARGETS)
    list(APPEND targets ${own})
    get_directory_property(subdirectories DIRECTORY "${directory}" SUBDIRECTORIES)
    foreach(subdirectory IN LISTS subdirectories)
        _isoline_build_identity_targets_under("${subdirectory}" targets)
    endforeach()
    set(${outVar} "${targets}" PARENT_SCOPE)
endfunction()

## @brief Sets @p outVar to whether @p target owns files the build identity of @p root need not hash:
##  - `engine`: a member of @p closure, the root's link closure, always: @p identityTarget too once the
##    engine links it, and a library in a static-library cycle with the root, although it links the root;
##  - `twin`: a PIC twin (cmake/IsolinePicTwins.cmake), whose files are its original's, so it owns none;
##  - `other`: an executable or a utility (a test, the tool), @p identityTarget itself, or a library that
##    links @p root or its twin: none of them is linked into the engine;
##  - `engine`: any other library.
## Past the membership test the decision reads no closure: a library that neither links the engine nor is
## linked by it is `engine` here, so a walk that missed a library leaves its files orphans, not excused.
function(_isoline_build_identity_owner_kind target root identityTarget closure outVar)
    if(target IN_LIST closure)
        set(${outVar} engine PARENT_SCOPE)
        return()
    endif()
    get_target_property(twinOf ${target} ISOLINE_PIC_TWIN_OF)
    get_target_property(type ${target} TYPE)
    if(twinOf)
        set(${outVar} twin PARENT_SCOPE)
        return()
    endif()
    if(type STREQUAL "EXECUTABLE" OR type STREQUAL "UTILITY" OR target STREQUAL identityTarget)
        set(${outVar} other PARENT_SCOPE)
        return()
    endif()
    # The library's whole link closure, any target, for root or root's twin.
    set(seen ${target})
    set(pending ${target})
    while(pending)
        list(POP_FRONT pending current)
        _isoline_build_identity_linked(${current} linked)
        foreach(candidate IN LISTS linked)
            if(candidate IN_LIST seen)
                continue()
            endif()
            get_target_property(candidateTwinOf ${candidate} ISOLINE_PIC_TWIN_OF)
            if(candidate STREQUAL root OR candidateTwinOf STREQUAL root)
                set(${outVar} other PARENT_SCOPE)
                return()
            endif()
            list(APPEND seen ${candidate})
            list(APPEND pending ${candidate})
        endforeach()
    endwhile()
    set(${outVar} engine PARENT_SCOPE)
endfunction()

## @brief Gives @p TARGET (the cache library) the build identity of @p ROOT (isoline_core): the source
## BuildIdentity.cpp, generated at build time from src/isoline/cache/BuildIdentity.cpp.in.
##
##     isoline_build_identity(TARGET <cache target> ROOT <engine target> [INPUTS <name>=<file>...])
##
## INPUTS are files the engine is built from that belong to no target of this project, each under the name
## the hash gives it: core-cpp's MANIFEST, which lists every one of its files with its digest.
##
## Where the build writes such a file (isoline_core_cpp_manifest, cmake/IsolineDependencies.cmake), the caller makes
## TARGET depend on what writes it.
##
## Called once, last in src/isoline/CMakeLists.txt, after every directory beneath it has defined its
## targets: the closure is read when it is called. It writes, per configuration, the manifest the hash
## reads (the closure's files and the settings), the files the targets outside the closure own and the
## directories that define targets (owned.txt: `file <path>`, `alternative <path>` and `directory engine|other <path>` lines),
## and registers the command that hashes, which every input is a dependency of. The global properties
## ISOLINE_BUILD_IDENTITY_INPUTS (what was hashed, written by the hash), _OWNED, _MANIFEST,
## _INCLUDE_DIRECTORIES (where the engine's includes resolve) and _STAMP name those files for the lints
## (tests/build-identity/).
function(isoline_build_identity)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "TARGET;ROOT" "INPUTS")
    if(NOT TARGET "${arg_TARGET}" OR NOT TARGET "${arg_ROOT}")
        message(FATAL_ERROR "isoline_build_identity: TARGET and ROOT must name targets")
    endif()

    get_property(isMultiConfig GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(directory "${CMAKE_CURRENT_BINARY_DIR}/build-identity")
    if(isMultiConfig)
        string(APPEND directory "/$<CONFIG>")
    endif()

    # The engine: its files, hashed.
    _isoline_build_identity_closure(${arg_ROOT} closure)
    set(files "")
    foreach(target IN LISTS closure)
        _isoline_build_identity_files_of(${target} files)
    endforeach()
    list(REMOVE_DUPLICATES files)

    # Everything else under this directory: the files their owners excuse from the hash, and the
    # directories that define targets, each the engine's or another's. A file no target lists, a library's
    # private header, belongs to the nearest of them that encloses it. Which targets excuse is decided
    # without the closure (_isoline_build_identity_owner_kind()), so that a closure that missed a library
    # leaves that library's files orphans rather than excused.
    _isoline_build_identity_targets_under("${CMAKE_CURRENT_SOURCE_DIR}" projectTargets)
    set(owned "")
    set(alternativeFiles "")
    set(engineDirectories "")
    set(otherDirectories "")
    foreach(target IN LISTS projectTargets)
        get_target_property(alternatives ${target} ISOLINE_BUILD_IDENTITY_ALTERNATIVES)
        if(alternatives)
            list(APPEND owned ${alternatives})
            list(APPEND alternativeFiles ${alternatives})
        endif()
        get_target_property(targetDirectory ${target} SOURCE_DIR)
        _isoline_build_identity_owner_kind(${target} ${arg_ROOT} ${arg_TARGET} "${closure}" kind)
        if(kind STREQUAL "other")
            _isoline_build_identity_files_of(${target} owned)
            list(APPEND otherDirectories "${targetDirectory}")
        elseif(kind STREQUAL "engine")
            list(APPEND engineDirectories "${targetDirectory}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES owned)
    list(REMOVE_DUPLICATES alternativeFiles)
    list(REMOVE_DUPLICATES engineDirectories)
    list(REMOVE_DUPLICATES otherDirectories)
    list(REMOVE_ITEM otherDirectories ${engineDirectories})

    set(manifest "")
    foreach(file IN LISTS files)
        string(APPEND manifest "file ${file}\n")
    endforeach()
    foreach(input IN LISTS arg_INPUTS)
        if(NOT input MATCHES "^([^= ]+)=(.+)$")
            message(FATAL_ERROR "isoline_build_identity: INPUTS '${input}' is not <name>=<file>")
        endif()
        string(APPEND manifest "input ${CMAKE_MATCH_1} ${CMAKE_MATCH_2}\n")
        list(APPEND files "${CMAKE_MATCH_2}")
    endforeach()
    set(rows ${ISOLINE_BUILD_IDENTITY_SETTINGS})
    while(rows)
        list(POP_FRONT rows name variable)
        string(APPEND manifest "setting ${name}=${${variable}}\n")
    endwhile()
    _isoline_build_identity_standard_library(standardLibrary)
    string(APPEND manifest "setting standard-library=${standardLibrary}\n")
    string(APPEND manifest "setting config=$<CONFIG>\n")
    get_property(optionNames GLOBAL PROPERTY ISOLINE_OPTION_NAMES)
    get_cmake_property(cacheVariables CACHE_VARIABLES)
    foreach(variable IN LISTS cacheVariables)
        if(NOT variable MATCHES "^ISOLINE_")
            continue()
        endif()
        get_property(type CACHE ${variable} PROPERTY TYPE)
        if(type IN_LIST ISOLINE_BUILD_IDENTITY_OPTION_TYPES)
            list(APPEND optionNames ${variable})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES optionNames)
    list(SORT optionNames)
    foreach(variable IN LISTS optionNames)
        if("${${variable}}" MATCHES "\n")
            message(FATAL_ERROR "isoline_build_identity: the option ${variable} holds a newline")
        endif()
        string(APPEND manifest "setting option:${variable}=${${variable}}\n")
    endforeach()

    set(ownedText "")
    foreach(file IN LISTS owned)
        string(APPEND ownedText "file ${file}\n")
    endforeach()
    foreach(file IN LISTS alternativeFiles)
        string(APPEND ownedText "alternative ${file}\n")
    endforeach()
    foreach(kind IN ITEMS engine other)
        foreach(ownerDirectory IN LISTS ${kind}Directories)
            string(APPEND ownedText "directory ${kind} ${ownerDirectory}\n")
        endforeach()
    endforeach()

    set(manifestFile "${directory}/manifest.txt")
    set(ownedFile "${directory}/owned.txt")
    set(inputsFile "${directory}/inputs.txt")
    set(output "${directory}/BuildIdentity.cpp")
    set(stamp "${directory}/hash.stamp")
    set(includeDirectoriesFile "${directory}/include-directories.txt")
    set(template "${ISOLINE_BUILD_IDENTITY_TEMPLATE}")
    file(GENERATE OUTPUT "${manifestFile}" CONTENT "${manifest}")
    file(GENERATE OUTPUT "${ownedFile}" CONTENT "${ownedText}")
    # Where the engine's includes resolve, for the lint's walk of them: every closure target's include
    # directories, usage requirements included, in order.
    set(includeDirectories "")
    foreach(target IN LISTS closure)
        string(APPEND includeDirectories "$<JOIN:$<TARGET_PROPERTY:${target},INCLUDE_DIRECTORIES>,\n>\n")
    endforeach()
    file(GENERATE OUTPUT "${includeDirectoriesFile}" CONTENT "${includeDirectories}" TARGET ${arg_ROOT})

    # The compiler's version, re-read by the hash where a row says how; the compiler is a dependency, so
    # an upgrade in place reruns it.
    set(versionArguments "")
    set(rows ${ISOLINE_BUILD_IDENTITY_VERSION_ARGUMENTS})
    while(rows)
        list(POP_FRONT rows compilerId argument)
        if(compilerId STREQUAL CMAKE_CXX_COMPILER_ID)
            set(versionArguments "-DCOMPILER=${CMAKE_CXX_COMPILER}" "-DCOMPILER_VERSION_ARGUMENT=${argument}")
        endif()
    endwhile()
    set(compilerDependency "")
    if(versionArguments)
        set(compilerDependency "${CMAKE_CXX_COMPILER}")
    endif()

    add_custom_command(
        OUTPUT "${stamp}"
        BYPRODUCTS "${output}" "${inputsFile}"
        COMMAND "${CMAKE_COMMAND}" "-DMANIFEST=${manifestFile}" "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
                "-DBINARY_ROOT=${PROJECT_BINARY_DIR}" "-DTEMPLATE=${template}" "-DOUTPUT=${output}"
                "-DINPUTS=${inputsFile}" "-DSTAMP=${stamp}" ${versionArguments}
                -P "${ISOLINE_BUILD_IDENTITY_HASH_SCRIPT}"
        DEPENDS "${manifestFile}" "${template}" "${ISOLINE_BUILD_IDENTITY_HASH_SCRIPT}"
                "${ISOLINE_BUILD_IDENTITY_EXCLUSIONS_FILE}" ${compilerDependency} ${files}
        COMMENT "Hashing the build identity of ${arg_ROOT}"
        VERBATIM)
    # A target of this directory runs the command, so that every generator builds it before the cache
    # library, whose directory is another one.
    add_custom_target(${arg_TARGET}_build_identity DEPENDS "${stamp}")
    add_dependencies(${arg_TARGET} ${arg_TARGET}_build_identity)
    target_sources(${arg_TARGET} PRIVATE "${output}")
    # The PIC twin (cmake/IsolinePicTwins.cmake) copied the target's sources before this one was added: it
    # compiles the same identity, once the shared library links the target.
    if(TARGET ${arg_TARGET}_pic)
        add_dependencies(${arg_TARGET}_pic ${arg_TARGET}_build_identity)
        target_sources(${arg_TARGET}_pic PRIVATE "${output}")
    endif()

    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_INPUTS "${inputsFile}")
    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_OWNED "${ownedFile}")
    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_MANIFEST "${manifestFile}")
    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_INCLUDE_DIRECTORIES "${includeDirectoriesFile}")
    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_STAMP "${stamp}")
endfunction()
