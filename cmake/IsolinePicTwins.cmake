# SPDX-License-Identifier: Apache-2.0
#
# isoline_pic_twins(): position-independent copies of static libraries, for a shared library to link.
#
# A static library is compiled once, for every program that links it. Compiling isoline_core position
# independent so that the shared C library can link it would therefore change the code of the CLI, the
# tests and every C++ or static C embedder too, and PIC is not free: Clang's PIC call round trip
# (Latency.callRoundTrip) measured about 2 ns of 70 slower than PIE on x86-64 (plan P17a, Unit B Task 5).
# Performance at or above Wasmtime's is Isoline's bar, so no embedder pays that for a library it may not
# use. Instead, the shared library links a twin of each static library it is built over: the same
# sources, compiled with the same settings, plus -fPIC.
#
# A twin is EXCLUDE_FROM_ALL, so it is built only when the shared library is. No twin is made where the
# build is position independent already: CMAKE_POSITION_INDEPENDENT_CODE (a consumer asking for PIC
# everywhere), or an object format whose code is position independent regardless (Mach-O; PE, where PIC
# is no compiler mode at all). Those are the rows below.
#
# tests/c/CheckPicTwins.cmake holds a twin to its original, from Ninja's own compile commands.

include_guard(GLOBAL)

# The object formats whose code a compiler makes position independent only when asked: format|reason.
set(ISOLINE_PIC_TWIN_FORMAT_ROWS
    "elf|code is position dependent (PIE, in an executable) unless compiled -fPIC")

# What a twin copies from its original (and COMPILE_DEFINITIONS from its original's directory too, below).
# Usage requirements that name targets (LINK_LIBRARIES, INTERFACE_LINK_LIBRARIES) are copied with each
# library that has a twin replaced by it.
set(_isolinePicTwinProperties
    COMPILE_DEFINITIONS
    COMPILE_FEATURES
    COMPILE_OPTIONS
    CXX_EXTENSIONS
    CXX_SCAN_FOR_MODULES
    CXX_STANDARD
    CXX_STANDARD_REQUIRED
    CXX_VISIBILITY_PRESET
    C_EXTENSIONS
    C_STANDARD
    INCLUDE_DIRECTORIES
    INTERFACE_COMPILE_DEFINITIONS
    INTERFACE_COMPILE_FEATURES
    INTERFACE_COMPILE_OPTIONS
    INTERFACE_INCLUDE_DIRECTORIES
    INTERFACE_LINK_DIRECTORIES
    INTERFACE_LINK_OPTIONS
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
    MSVC_RUNTIME_LIBRARY
    SYSTEM
    VISIBILITY_INLINES_HIDDEN)

# What a twin copies from each of its original's sources (set in the original's directory).
set(_isolinePicTwinSourceProperties
    COMPILE_DEFINITIONS
    COMPILE_FLAGS
    COMPILE_OPTIONS
    INCLUDE_DIRECTORIES)

## @brief Sets @p outVar to whether this build makes PIC twins at all (the rows above, and no
## CMAKE_POSITION_INDEPENDENT_CODE).
function(isoline_pic_twins_wanted outVar)
    if(APPLE)
        set(format macho)
    elseif(WIN32)
        set(format pe)
    else()
        set(format elf)
    endif()
    set(wanted OFF)
    foreach(row IN LISTS ISOLINE_PIC_TWIN_FORMAT_ROWS)
        if(row MATCHES "^([a-z]+)[|]" AND CMAKE_MATCH_1 STREQUAL format)
            set(wanted ON)
        endif()
    endforeach()
    if(CMAKE_POSITION_INDEPENDENT_CODE)
        set(wanted OFF)
    endif()
    set(${outVar} ${wanted} PARENT_SCOPE)
endfunction()

# What an interface twin copies from its original, besides INTERFACE_LINK_LIBRARIES (mapped).
set(_isolinePicTwinInterfaceProperties
    INTERFACE_COMPILE_DEFINITIONS
    INTERFACE_COMPILE_FEATURES
    INTERFACE_COMPILE_OPTIONS
    INTERFACE_INCLUDE_DIRECTORIES
    INTERFACE_LINK_DIRECTORIES
    INTERFACE_LINK_OPTIONS
    INTERFACE_SOURCES
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES)

## @brief Sets @p outVar to what a twin links in place of the INTERFACE library @p target (no alias, not
## imported): @p target itself where nothing it links, transitively, is one of @p originals, and otherwise
## <target>_pic, an INTERFACE library made here that links the twins instead. Without it an original
## reached through an interface library (isoline_wasi links isoline_component_async_task, which links
## isoline_component and core-cpp-async) would be linked into the shared library as it is, not position
## independent.
function(_isoline_pic_interface_twin target originals outVar)
    get_property(known GLOBAL PROPERTY ISOLINE_PIC_INTERFACE_TWIN_${target} SET)
    if(known)
        get_property(answer GLOBAL PROPERTY ISOLINE_PIC_INTERFACE_TWIN_${target})
        set(${outVar} ${answer} PARENT_SCOPE)
        return()
    endif()
    # Met again while its own links are mapped, it stands for itself: a cycle adds nothing to reach.
    set_property(GLOBAL PROPERTY ISOLINE_PIC_INTERFACE_TWIN_${target} ${target})
    set(answer ${target})
    get_target_property(linked ${target} INTERFACE_LINK_LIBRARIES)
    if(linked)
        _isoline_pic_twin_map("${linked}" "${originals}" mapped)
        if(NOT mapped STREQUAL linked)
            set(answer ${target}_pic)
            add_library(${answer} INTERFACE)
            foreach(property IN LISTS _isolinePicTwinInterfaceProperties)
                get_target_property(value ${target} ${property})
                if(NOT value STREQUAL "value-NOTFOUND")
                    set_property(TARGET ${answer} PROPERTY ${property} "${value}")
                endif()
            endforeach()
            set_property(TARGET ${answer} PROPERTY INTERFACE_LINK_LIBRARIES "${mapped}")
        endif()
    endif()
    set_property(GLOBAL PROPERTY ISOLINE_PIC_INTERFACE_TWIN_${target} ${answer})
    set(${outVar} ${answer} PARENT_SCOPE)
endfunction()

## @brief Replaces, in the list @p items, each target of @p originals by its twin (<target>_pic), inside
## $<LINK_ONLY:...> too, and each INTERFACE library that links one by its interface twin
## (_isoline_pic_interface_twin), and sets @p outVar to the result.
function(_isoline_pic_twin_map items originals outVar)
    set(mapped "")
    foreach(item IN LISTS items)
        set(inner "${item}")
        set(linkOnly OFF)
        if(item MATCHES "^[$]<LINK_ONLY:(.+)>$")
            set(inner "${CMAKE_MATCH_1}")
            set(linkOnly ON)
        endif()
        # An imported target is visible in the directory that found it alone, unless it is global, and the
        # twins are made in the caller's: what the originals link must be visible there (core-cpp's
        # dependencies are global, cmake/IsolineDependencies.cmake).
        if(inner MATCHES "::" AND NOT TARGET ${inner})
            message(FATAL_ERROR "isoline_pic_twins: ${inner}, which an original links, is no target here; "
                                "make it visible in this directory first")
        endif()
        if(TARGET ${inner})
            get_target_property(aliased ${inner} ALIASED_TARGET)
            if(aliased)
                set(inner ${aliased})
            endif()
            get_target_property(type ${inner} TYPE)
            get_target_property(imported ${inner} IMPORTED)
            set(replacement "")
            if(inner IN_LIST originals)
                set(replacement "${inner}_pic")
            elseif(type STREQUAL "INTERFACE_LIBRARY" AND NOT imported)
                _isoline_pic_interface_twin(${inner} "${originals}" interfaceTwin)
                if(NOT interfaceTwin STREQUAL inner)
                    set(replacement "${interfaceTwin}")
                endif()
            endif()
            if(replacement)
                set(item "${replacement}")
                if(linkOnly)
                    set(item "$<LINK_ONLY:${item}>")
                endif()
            endif()
        endif()
        list(APPEND mapped "${item}")
    endforeach()
    set(${outVar} "${mapped}" PARENT_SCOPE)
endfunction()

## @brief Declares <target>_pic for each static library target of the remaining arguments: its PIC twin.
##
## isoline_pic_twins(<target>... [EXTRA_OPTIONS <option>...])
## EXTRA_OPTIONS are compile options the twins get and their originals do not (they reach no executable).
## The twins link one another where their originals do. Clang-tidy runs on the originals alone, which
## compile the same sources.
function(isoline_pic_twins)
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "" "EXTRA_OPTIONS")
    set(originals "")
    foreach(target IN LISTS arg_UNPARSED_ARGUMENTS)
        get_target_property(aliased ${target} ALIASED_TARGET)
        if(aliased)
            set(target ${aliased})
        endif()
        get_target_property(type ${target} TYPE)
        if(NOT type STREQUAL "STATIC_LIBRARY")
            message(FATAL_ERROR "isoline_pic_twins(${target}): ${type} is no static library")
        endif()
        list(APPEND originals ${target})
    endforeach()

    foreach(target IN LISTS originals)
        set(twin ${target}_pic)
        get_target_property(sourceDir ${target} SOURCE_DIR)
        get_target_property(sources ${target} SOURCES)
        set(absoluteSources "")
        foreach(source IN LISTS sources)
            if(NOT source MATCHES "^[$]<")
                cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${sourceDir}" NORMALIZE)
            endif()
            list(APPEND absoluteSources "${source}")
        endforeach()
        add_library(${twin} STATIC EXCLUDE_FROM_ALL ${absoluteSources})
        # A header the build generates (libunicode's tables) is made by a rule of its original's directory, which
        # nothing in the twin's waits for: the twin is compiled after its original, which has waited for it.
        # Only then, as the wait keeps the two from being compiled side by side.
        foreach(source IN LISTS absoluteSources)
            if(NOT source MATCHES "^[$]<")
                get_property(isGenerated SOURCE "${source}" TARGET_DIRECTORY ${target} PROPERTY GENERATED)
                if(isGenerated)
                    add_dependencies(${twin} ${target})
                    break()
                endif()
            endif()
        endforeach()
        # A source's own options are properties of its target's directory, which the twin's is not: each is
        # copied there, so that the twin compiles every source as its original does. COMPILE_FLAGS is the
        # older, string-valued spelling of COMPILE_OPTIONS, still used by dependencies: libunicode gives
        # convert.cpp its -msse4.1 so.
        foreach(source IN LISTS absoluteSources)
            if(source MATCHES "^[$]<")
                continue()
            endif()
            foreach(sourceProperty IN LISTS _isolinePicTwinSourceProperties)
                get_property(value SOURCE "${source}" TARGET_DIRECTORY ${target} PROPERTY ${sourceProperty})
                if(value)
                    set_property(SOURCE "${source}" TARGET_DIRECTORY ${twin} PROPERTY ${sourceProperty} "${value}")
                endif()
            endforeach()
        endforeach()
        foreach(property IN LISTS _isolinePicTwinProperties)
            get_target_property(value ${target} ${property})
            if(NOT value STREQUAL "value-NOTFOUND")
                set_property(TARGET ${twin} PROPERTY ${property} "${value}")
            endif()
        endforeach()
        # A directory's COMPILE_DEFINITIONS (add_definitions(-D...), add_compile_definitions()) reach its
        # targets when they are compiled, not through their own property, so the twin, made in another
        # directory, gets those of its original's directory as its own: libunicode's directory defines
        # _GLIBCXX_DEBUG in a debug build. A definition the two directories share is passed once.
        get_directory_property(directoryDefinitions DIRECTORY "${sourceDir}" COMPILE_DEFINITIONS)
        if(directoryDefinitions)
            set_property(TARGET ${twin} APPEND PROPERTY COMPILE_DEFINITIONS ${directoryDefinitions})
        endif()
        # So is a directory's CMAKE_COLOR_DIAGNOSTICS, a variable read when its targets are generated (libunicode
        # sets it ON): where the twin's directory differs, the twin gets the flag CMake would have added, ahead
        # of the copied COMPILE_OPTIONS, where CMake places it. As SHELL: options, which CMake does not merge with
        # an equal plain option: libunicode's COMPILE_OPTIONS hold GCC's -fdiagnostics-color=always as well, which
        # its original is passed twice, and the twin would otherwise be passed once.
        get_directory_property(originalColor DIRECTORY "${sourceDir}" DEFINITION CMAKE_COLOR_DIAGNOSTICS)
        if(NOT "${originalColor}" STREQUAL "" AND NOT "${originalColor}" STREQUAL "${CMAKE_COLOR_DIAGNOSTICS}")
            set(colorSuffix "")
            if(NOT originalColor)
                set(colorSuffix _OFF)
            endif()
            set(colorOptions "")
            foreach(language IN ITEMS C CXX)
                foreach(colorOption IN LISTS CMAKE_${language}_COMPILE_OPTIONS_COLOR_DIAGNOSTICS${colorSuffix})
                    list(APPEND colorOptions "$<$<COMPILE_LANGUAGE:${language}>:SHELL:${colorOption}>")
                endforeach()
            endforeach()
            get_target_property(twinOptions ${twin} COMPILE_OPTIONS)
            if(twinOptions STREQUAL "twinOptions-NOTFOUND")
                set(twinOptions "")
            endif()
            set_property(TARGET ${twin} PROPERTY COMPILE_OPTIONS ${colorOptions} ${twinOptions})
        endif()
        foreach(property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(value ${target} ${property})
            if(NOT value STREQUAL "value-NOTFOUND")
                _isoline_pic_twin_map("${value}" "${originals}" value)
                set_property(TARGET ${twin} PROPERTY ${property} "${value}")
            endif()
        endforeach()
        set_target_properties(${twin} PROPERTIES
            POSITION_INDEPENDENT_CODE ON
            CXX_CLANG_TIDY ""
            ISOLINE_PIC_TWIN_OF ${target})
        if(arg_EXTRA_OPTIONS)
            target_compile_options(${twin} PRIVATE ${arg_EXTRA_OPTIONS})
        endif()
    endforeach()
endfunction()
