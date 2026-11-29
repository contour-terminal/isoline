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

include(BuildIdentityExclusions)

set(ISOLINE_BUILD_IDENTITY_HASH_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/IsolineBuildIdentityHash.cmake")
set(ISOLINE_BUILD_IDENTITY_EXCLUSIONS_FILE "${CMAKE_CURRENT_LIST_DIR}/BuildIdentityExclusions.cmake")

# The settings the identity covers besides the files: (name, variable) rows, each hashed as
# `setting <name>=<value>`. The configuration ($<CONFIG>, never CMAKE_BUILD_TYPE, which a multi-config
# generator leaves empty) and every ISOLINE_* option are added to them.
set(ISOLINE_BUILD_IDENTITY_SETTINGS
    "compiler-id" CMAKE_CXX_COMPILER_ID
    "compiler-version" CMAKE_CXX_COMPILER_VERSION)

# The cache types of the ISOLINE_* entries that are options: their values choose what is built. A path
# (FILEPATH, PATH) names a tool or a place, which would make the identity depend on where the tree is,
# and an INTERNAL entry is a result the compiler's own identity already decides.
set(ISOLINE_BUILD_IDENTITY_OPTION_TYPES BOOL STRING)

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

## @brief Sets @p outVar to the targets named isoline_* in the link closure of @p root, @p root included.
function(_isoline_build_identity_closure root outVar)
    set(closure ${root})
    set(pending ${root})
    while(pending)
        list(POP_FRONT pending target)
        _isoline_build_identity_linked(${target} linked)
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
## one, made absolute against the target's source directory when it is evaluated.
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
        if(entry MATCHES "[$]<")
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
##  - `twin`: a PIC twin (cmake/IsolinePicTwins.cmake), whose files are its original's, so it owns none;
##  - `other`: an executable or a utility (a test, the tool), @p identityTarget itself, or a library that
##    links @p root or its twin: none of them is linked into the engine;
##  - `engine`: any other library, the engine's own and its link closure's among them.
## A library that neither links the engine nor is linked by it is `engine` here: its files are orphans
## unless the closure hashes them.
function(_isoline_build_identity_owner_kind target root identityTarget outVar)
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
##     isoline_build_identity(TARGET <cache target> ROOT <engine target>)
##
## Called once, last in src/isoline/CMakeLists.txt, after every directory beneath it has defined its
## targets: the closure is read when it is called. It writes, per configuration, the manifest the hash
## reads (the closure's files and the settings), the files the targets outside the closure own and the
## directories that define targets (owned.txt: `file <path>` and `directory engine|other <path>` lines),
## and registers the command that hashes, which every input is a dependency of. The global properties
## ISOLINE_BUILD_IDENTITY_INPUTS (what was hashed, written by the hash) and ISOLINE_BUILD_IDENTITY_OWNED
## name those files for the completeness lint (tests/build-identity/).
function(isoline_build_identity)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "TARGET;ROOT" "")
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
    set(engineDirectories "")
    set(otherDirectories "")
    foreach(target IN LISTS projectTargets)
        get_target_property(alternatives ${target} ISOLINE_BUILD_IDENTITY_ALTERNATIVES)
        if(alternatives)
            list(APPEND owned ${alternatives})
        endif()
        get_target_property(targetDirectory ${target} SOURCE_DIR)
        _isoline_build_identity_owner_kind(${target} ${arg_ROOT} ${arg_TARGET} kind)
        if(kind STREQUAL "other")
            _isoline_build_identity_files_of(${target} owned)
            list(APPEND otherDirectories "${targetDirectory}")
        elseif(kind STREQUAL "engine")
            list(APPEND engineDirectories "${targetDirectory}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES owned)
    list(REMOVE_DUPLICATES engineDirectories)
    list(REMOVE_DUPLICATES otherDirectories)
    list(REMOVE_ITEM otherDirectories ${engineDirectories})

    set(manifest "")
    foreach(file IN LISTS files)
        string(APPEND manifest "file ${file}\n")
    endforeach()
    set(rows ${ISOLINE_BUILD_IDENTITY_SETTINGS})
    while(rows)
        list(POP_FRONT rows name variable)
        string(APPEND manifest "setting ${name}=${${variable}}\n")
    endwhile()
    string(APPEND manifest "setting config=$<CONFIG>\n")
    get_cmake_property(cacheVariables CACHE_VARIABLES)
    list(SORT cacheVariables)
    foreach(variable IN LISTS cacheVariables)
        if(NOT variable MATCHES "^ISOLINE_")
            continue()
        endif()
        get_property(type CACHE ${variable} PROPERTY TYPE)
        if(NOT type IN_LIST ISOLINE_BUILD_IDENTITY_OPTION_TYPES)
            continue()
        endif()
        if("${${variable}}" MATCHES "\n")
            message(FATAL_ERROR "isoline_build_identity: the option ${variable} holds a newline")
        endif()
        string(APPEND manifest "setting option:${variable}=${${variable}}\n")
    endforeach()

    set(ownedText "")
    foreach(file IN LISTS owned)
        string(APPEND ownedText "file ${file}\n")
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
    set(template "${PROJECT_SOURCE_DIR}/src/isoline/cache/BuildIdentity.cpp.in")
    file(GENERATE OUTPUT "${manifestFile}" CONTENT "${manifest}")
    file(GENERATE OUTPUT "${ownedFile}" CONTENT "${ownedText}")

    add_custom_command(
        OUTPUT "${stamp}"
        BYPRODUCTS "${output}" "${inputsFile}"
        COMMAND "${CMAKE_COMMAND}" "-DMANIFEST=${manifestFile}" "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
                "-DBINARY_ROOT=${PROJECT_BINARY_DIR}" "-DTEMPLATE=${template}" "-DOUTPUT=${output}"
                "-DINPUTS=${inputsFile}" "-DSTAMP=${stamp}" -P "${ISOLINE_BUILD_IDENTITY_HASH_SCRIPT}"
        DEPENDS "${manifestFile}" "${template}" "${ISOLINE_BUILD_IDENTITY_HASH_SCRIPT}"
                "${ISOLINE_BUILD_IDENTITY_EXCLUSIONS_FILE}" ${files}
        COMMENT "Hashing the build identity of ${arg_ROOT}"
        VERBATIM)
    # A target of this directory runs the command, so that every generator builds it before the cache
    # library, whose directory is another one.
    add_custom_target(${arg_TARGET}_build_identity DEPENDS "${stamp}")
    add_dependencies(${arg_TARGET} ${arg_TARGET}_build_identity)
    target_sources(${arg_TARGET} PRIVATE "${output}")

    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_INPUTS "${inputsFile}")
    set_property(GLOBAL PROPERTY ISOLINE_BUILD_IDENTITY_OWNED "${ownedFile}")
endfunction()
