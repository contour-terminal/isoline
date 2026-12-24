# SPDX-License-Identifier: Apache-2.0

# isoline::interpreter: the interpreter, which runs code lowered once, at load, from a
# validated module into register-based operations over frame slots.

set(isolineInterpreterAvailabilityTemplate "${CMAKE_CURRENT_SOURCE_DIR}/DispatchAvailability.hpp.in")
set(isolineInterpreterAvailabilityHeader "${PROJECT_BINARY_DIR}/include/isoline/interpreter/DispatchAvailability.hpp")

# The tail-call dispatch's handler files, one per OperationFamily group (TailCallControl.cpp's FamilyFiles
# names the same): compiled only where a probe row passes. TailCallControl.cpp is the file the probe
# compiles. Where none passes, TailCallUnavailable.cpp stands in for their entry points.
set(isolineTailCallFamilyFiles
    TailCallControl.cpp TailCallNumeric.cpp TailCallMemory.cpp TailCallSimd.cpp TailCallExceptions.cpp
    TailCallAtomics.cpp TailCallAggregates.cpp TailCallDebug.cpp)
set(isolineTailCallUnavailableFiles TailCallUnavailable.cpp)

# The threaded dispatch's files, of production code and of debug code, compiled only where the threaded probe
# passes (ThreadedProbe.cpp is the file it compiles, never part of a build); where it does not,
# ThreadedUnavailable.cpp stands in for their entry points.
set(isolineThreadedFiles ThreadedDispatch.cpp ThreadedDebugDispatch.cpp)
set(isolineThreadedUnavailableFiles ThreadedUnavailable.cpp)

# The compiler's front end, as the threaded probe rows name it (ISOLINE_THREADED_PROBE_FRONTENDS): what CMake
# says, or GNU for a GCC or Clang that does not say (CMake sets CMAKE_CXX_COMPILER_FRONTEND_VARIANT for Clang and,
# in newer releases, for GCC).
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT)
    set(isolineCompilerFrontend "${CMAKE_CXX_COMPILER_FRONTEND_VARIANT}")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(isolineCompilerFrontend GNU)
else()
    set(isolineCompilerFrontend "${CMAKE_CXX_COMPILER_ID}")
endif()

# The dispatch names: each Dispatch enumerator, then how command lines and test names spell it. The one
# source of both: DispatchAvailability.hpp's DispatchNames, and the names of the compiled dispatches the spec
# tests run (ISOLINE_INTERPRETER_DISPATCH_NAMES, below).
set(isolineDispatchNameRows "Switch|switch" "Threaded|threaded" "TailCall|tailcall")

## @brief Writes a DispatchAvailability.hpp from the template to @p header, for @p row, the tail-call probe
## row that passed or is being probed, or "" for none, and isolineThreadedPassed, whether the threaded probe
## passed.
function(isoline_write_dispatch_availability header row)
    set(compiled Switch)
    if(isolineThreadedPassed)
        list(APPEND compiled Threaded)
    endif()
    # Defined everywhere, so that TailCall.hpp, an installed header, reads alike in every build (the public
    # header checks compile it alone): where no row passed it is empty, and no TailCall*.cpp is compiled, whose
    # TailCallControl.cpp refuses a build without a passed row.
    set(ISOLINE_INTERPRETER_MUSTTAIL_DEFINITION
        "// No guaranteed tail call: TailCall is not compiled, and the handlers' header reads as plain calls.\n#define ISOLINE_INTERPRETER_MUSTTAIL")
    if(row)
        list(APPEND compiled TailCall)
        set(ISOLINE_INTERPRETER_MUSTTAIL_DEFINITION "#define ISOLINE_INTERPRETER_MUSTTAIL [[${row}]]")
    endif()
    # The compiled dispatches in the name rows' order, which is the enumerators': the most portable first.
    set(dispatches)
    foreach(nameRow IN LISTS isolineDispatchNameRows)
        string(REPLACE "|" ";" fields "${nameRow}")
        list(GET fields 0 enumerator)
        if(enumerator IN_LIST compiled)
            list(APPEND dispatches "Dispatch::${enumerator}")
        endif()
    endforeach()
    list(JOIN dispatches ", " ISOLINE_INTERPRETER_DISPATCHES)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(ISOLINE_INTERPRETER_THREADED_FUNCTION_DEFINITION
            "#define ISOLINE_INTERPRETER_THREADED_FUNCTION [[gnu::noinline, gnu::noclone]]")
    else()
        set(ISOLINE_INTERPRETER_THREADED_FUNCTION_DEFINITION
            "#define ISOLINE_INTERPRETER_THREADED_FUNCTION [[gnu::noinline]]")
    endif()
    # The spelling of a body always inlined (ISOLINE_INTERPRETER_BODY): MSVC's keyword, since it has no GNU
    # attributes; the GNU attribute under every other compiler, clang-cl's included.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        set(ISOLINE_INTERPRETER_FORCED_BODY "__forceinline")
    else()
        set(ISOLINE_INTERPRETER_FORCED_BODY "[[gnu::always_inline]] inline")
    endif()
    list(TRANSFORM ISOLINE_THREADED_PROBE_FRONTENDS PREPEND "\"" OUTPUT_VARIABLE frontends)
    list(TRANSFORM frontends APPEND "\"")
    list(JOIN frontends ", " ISOLINE_INTERPRETER_THREADED_PROBE_FRONTENDS)
    set(ISOLINE_INTERPRETER_PASSED_PROBE_ROW "${row}")
    # Each item quoted with a prefix and a suffix, never a regex that can match an empty string: some CMake
    # releases (the CI runners') refuse one even where it matched a whole item first.
    list(TRANSFORM ISOLINE_TAILCALL_PROBE_ROWS PREPEND "\"" OUTPUT_VARIABLE rows)
    list(TRANSFORM rows APPEND "\"")
    list(JOIN rows ", " ISOLINE_INTERPRETER_PROBE_ROWS)
    list(TRANSFORM ISOLINE_TAILCALL_PROBE_FAMILIES PREPEND "\"" OUTPUT_VARIABLE families)
    list(TRANSFORM families APPEND "\"")
    list(JOIN families ", " ISOLINE_INTERPRETER_PROBE_FAMILIES)
    set(names)
    foreach(nameRow IN LISTS isolineDispatchNameRows)
        string(REPLACE "|" ";" fields "${nameRow}")
        list(GET fields 0 enumerator)
        list(GET fields 1 name)
        list(APPEND names "{ Dispatch::${enumerator}, \"${name}\" }")
    endforeach()
    list(JOIN names ", " ISOLINE_INTERPRETER_DISPATCH_NAMES)
    configure_file("${isolineInterpreterAvailabilityTemplate}" "${header}" @ONLY)
endfunction()

## @brief Sets @p includesVar and @p linksVar to what a dispatch probe's try_compile needs of core-cpp: its
## headers' include directories, by the paths its build interface names, or, for an imported core::base (an
## installed core-cpp, or a consumer's), the LINK_LIBRARIES that bring its usage requirements.
function(isoline_dispatch_probe_core includesVar linksVar)
    get_target_property(coreBase core::base ALIASED_TARGET)
    if(NOT coreBase)
        set(coreBase core::base)
    endif()
    # An in-tree core::base, which try_compile cannot link, brings its include directories, which it may also
    # leave to a target it links (then none are named here, and its headers are found as installed).
    set(coreLinks "")
    get_target_property(coreImported ${coreBase} IMPORTED)
    if(coreImported)
        set(coreIncludes "")
        set(coreLinks LINK_LIBRARIES ${coreBase})
    else()
        get_target_property(coreIncludes ${coreBase} INTERFACE_INCLUDE_DIRECTORIES)
        if(NOT coreIncludes)
            set(coreIncludes "")
        endif()
        list(TRANSFORM coreIncludes REPLACE "^\\$<BUILD_INTERFACE:(.*)>$" "\\1")
        list(FILTER coreIncludes EXCLUDE REGEX "^\\$<")
    endif()
    set(${includesVar} "${coreIncludes}" PARENT_SCOPE)
    set(${linksVar} "${coreLinks}" PARENT_SCOPE)
endfunction()

## @brief The warnings-as-errors options a dispatch probe adds to the target policy's into @p optionsVar: an
## unknown attribute's included, which the policy may mute, since a compiler that does not know an attribute
## ignores it. clang-cl takes Clang's own -W options beside MSVC's /WX.
function(isoline_dispatch_probe_errors optionsVar)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(${optionsVar} -Werror -Werror=attributes PARENT_SCOPE)
    elseif(MSVC)
        set(${optionsVar} /WX -Werror=unknown-attributes PARENT_SCOPE)
    else()
        set(${optionsVar} -Werror -Werror=unknown-attributes PARENT_SCOPE)
    endif()
endfunction()

## @brief Sets @p resultVar to whether the threaded probe passes: whether ThreadedProbe.cpp, labels as values
## spelled as ThreadedFunction.inc spells them, compiles with the target policy's flags (-Wpedantic among them)
## and warnings as errors. A front end no threaded probe row names is not probed at all.
function(isoline_probe_threaded resultVar)
    set(${resultVar} OFF PARENT_SCOPE)
    if(NOT isolineCompilerFrontend IN_LIST ISOLINE_THREADED_PROBE_FRONTENDS)
        message(STATUS "[isoline] threaded probe: not probed (front end ${isolineCompilerFrontend})")
        return()
    endif()
    isoline_target_policy_flags(compileOptions linkOptions)
    isoline_dispatch_probe_errors(errorOptions)
    list(APPEND compileOptions ${errorOptions})
    # The standard and flags the library compiles at: its headers' declaration contracts need C++26 and the
    # contracts flag where contracts are native.
    isoline_language_feature_compile(probeStandard featureOptions)
    list(APPEND compileOptions ${featureOptions})
    if(CMAKE_BUILD_TYPE)
        set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
    endif()
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    # The probe's own DispatchAvailability.hpp, which Threaded.hpp includes for the function's attributes.
    set(probeInclude "${PROJECT_BINARY_DIR}/dispatch-probe/threaded/include")
    set(isolineThreadedPassed ON)
    isoline_write_dispatch_availability("${probeInclude}/isoline/interpreter/DispatchAvailability.hpp" "")
    # Probed at every configure, never cached, as the tail-call rows are.
    try_compile(probePassed
        SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/ThreadedProbe.cpp"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${probeInclude};${PROJECT_SOURCE_DIR}/src"
        COMPILE_DEFINITIONS ${compileOptions}
        CXX_STANDARD ${probeStandard}
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        OUTPUT_VARIABLE probeOutput
        NO_CACHE)
    if(probePassed)
        message(STATUS "[isoline] threaded probe: passed")
        file(REMOVE "${PROJECT_BINARY_DIR}/dispatch-probe/threaded/output.log")
        set(${resultVar} ON PARENT_SCOPE)
    else()
        message(STATUS "[isoline] threaded probe: failed")
        file(WRITE "${PROJECT_BINARY_DIR}/dispatch-probe/threaded/output.log" "${probeOutput}")
    endif()
endfunction()

## @brief Probes each tail-call row of this compiler's family in turn, and sets @p resultVar to the first that
## compiles the real TailCallControl.cpp with the target policy's flags and warnings as errors, or to "" when
## none does. A compiler no row names is not probed at all: MSVC has no guaranteed tail call, and an attribute
## it does not know compiles into plain calls, so its build is pinned to Switch by the rows themselves.
function(isoline_probe_tail_call resultVar)
    isoline_target_policy_flags(compileOptions linkOptions)
    # Warnings as errors: a compiler that does not know a row's spelling ignores it and compiles plain calls,
    # which are no tail calls at all.
    isoline_dispatch_probe_errors(errorOptions)
    list(APPEND compileOptions ${errorOptions})
    # The standard and flags the library compiles at: its headers' declaration contracts need C++26 and the
    # contracts flag where contracts are native.
    isoline_language_feature_compile(probeStandard featureOptions)
    list(APPEND compileOptions ${featureOptions})
    # The build's own configuration, so that the probe compiles at the build's optimization level. A
    # multi-config generator has none to name; its probe compiles unoptimized, which is the stricter case: a
    # tail call that is guaranteed there (no call inlined away, every local in memory) is guaranteed optimized.
    if(CMAKE_BUILD_TYPE)
        set(CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
    endif()
    # core-cpp's headers, by the paths its build interface names (or an installed package's plain ones).
    isoline_dispatch_probe_core(coreIncludes coreLinks)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    foreach(row families IN ZIP_LISTS ISOLINE_TAILCALL_PROBE_ROWS ISOLINE_TAILCALL_PROBE_FAMILIES)
        string(REPLACE " " ";" families "${families}")
        if(NOT CMAKE_CXX_COMPILER_ID IN_LIST families)
            continue()
        endif()
        string(MAKE_C_IDENTIFIER "${row}" rowName)
        set(probeInclude "${PROJECT_BINARY_DIR}/dispatch-probe/${rowName}/include")
        isoline_write_dispatch_availability(
            "${probeInclude}/isoline/interpreter/DispatchAvailability.hpp" "${row}")
        set(includes "${probeInclude}" "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/include" ${coreIncludes})
        # Probed at every configure, never cached: a row that failed once (the file did not compile then)
        # must not stay failed, nor one that passed stay passed once the file stopped compiling with it.
        try_compile(probePassed
            SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/TailCallControl.cpp"
            CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${includes}"
            COMPILE_DEFINITIONS ${compileOptions}
            ${coreLinks}
            CXX_STANDARD ${probeStandard}
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS OFF
            OUTPUT_VARIABLE probeOutput
            NO_CACHE)
        if(probePassed)
            message(STATUS "[isoline] tail-call probe row ${row}: passed")
            file(REMOVE "${PROJECT_BINARY_DIR}/dispatch-probe/${rowName}/output.log")
            set(${resultVar} "${row}" PARENT_SCOPE)
            return()
        endif()
        message(STATUS "[isoline] tail-call probe row ${row}: failed")
        file(WRITE "${PROJECT_BINARY_DIR}/dispatch-probe/${rowName}/output.log" "${probeOutput}")
    endforeach()
    set(${resultVar} "" PARENT_SCOPE)
endfunction()

if(ISOLINE_INTERPRETER_DISPATCH_THREADED STREQUAL "AUTO")
    # An edit of the file the probe compiles, or of the spelling it includes, probes again.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ThreadedProbe.cpp Threaded.hpp Dispatch.hpp
        DispatchKind.hpp)
    isoline_probe_threaded(isolineThreadedPassed)
elseif(ISOLINE_INTERPRETER_DISPATCH_THREADED STREQUAL "OFF")
    set(isolineThreadedPassed OFF)
else()
    message(FATAL_ERROR "ISOLINE_INTERPRETER_DISPATCH_THREADED must be AUTO or OFF, not '${ISOLINE_INTERPRETER_DISPATCH_THREADED}'.")
endif()

if(ISOLINE_INTERPRETER_DISPATCH_TAILCALL STREQUAL "AUTO")
    # An edit of the file the probe compiles, of the handler it instantiates or of the bodies and registers
    # the handler holds, probes again.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 TailCallControl.cpp TailCall.hpp Operations.hpp Bounds.hpp Context.hpp)
    isoline_probe_tail_call(isolineTailCallRow)
elseif(ISOLINE_INTERPRETER_DISPATCH_TAILCALL STREQUAL "OFF")
    set(isolineTailCallRow "")
else()
    message(FATAL_ERROR "ISOLINE_INTERPRETER_DISPATCH_TAILCALL must be AUTO or OFF, not '${ISOLINE_INTERPRETER_DISPATCH_TAILCALL}'.")
endif()
isoline_write_dispatch_availability("${isolineInterpreterAvailabilityHeader}" "${isolineTailCallRow}")

# The dispatch rows: the dispatches this build compiles, from the most portable to the fastest, and their
# sources. Switch is portable C++ and always the first row.
set(isolineDispatchSources SwitchDispatch.cpp SwitchDebugDispatch.cpp SwitchDispatchCold.cpp)
set(isolineCompiledDispatches Switch)
if(isolineThreadedPassed)
    list(APPEND isolineDispatchSources ${isolineThreadedFiles})
    list(APPEND isolineCompiledDispatches Threaded)
else()
    list(APPEND isolineDispatchSources ${isolineThreadedUnavailableFiles})
endif()
if(isolineTailCallRow)
    list(APPEND isolineDispatchSources ${isolineTailCallFamilyFiles})
    list(APPEND isolineCompiledDispatches TailCall)
else()
    list(APPEND isolineDispatchSources ${isolineTailCallUnavailableFiles})
endif()
message(STATUS "[isoline] interpreter dispatches: ${isolineCompiledDispatches} (tail calls: ${isolineTailCallRow})")
# The names of the compiled dispatches, as the spec runner's --dispatch takes them, for the tests that run
# each one (tests/spec/CMakeLists.txt).
set(isolineDispatchNames)
foreach(nameRow IN LISTS isolineDispatchNameRows)
    string(REPLACE "|" ";" fields "${nameRow}")
    list(GET fields 0 enumerator)
    list(GET fields 1 name)
    if(enumerator IN_LIST isolineCompiledDispatches)
        list(APPEND isolineDispatchNames "${name}")
    endif()
endforeach()
set_property(GLOBAL PROPERTY ISOLINE_INTERPRETER_DISPATCH_NAMES ${isolineDispatchNames})

# The frame-size rows of the dispatch files, per build flavour: an optimized build without sanitizers or
# coverage keeps each frame within 4 KiB (a deep host re-entry nests these frames on a small thread); a
# sanitizer, coverage or unoptimized build, whose frames carry redzones and counters, records its frame
# sizes instead (-fstack-usage writes a .su file beside each object).
set(isolineOptimized "$<CONFIG:Release,RelWithDebInfo,MinSizeRel>")
if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU" OR (NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT
                                                          AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"))
    if(ISOLINE_SANITIZE OR ISOLINE_COVERAGE)
        set(isolineDispatchFrameOptions -fstack-usage)
    else()
        set(isolineDispatchFrameOptions "$<IF:${isolineOptimized},-Wframe-larger-than=4096,-fstack-usage>")
    endif()
    # Source properties are per directory: these are the ones of isoline_core's, which compiles the files, and
    # its PIC twin copies them (cmake/IsolinePicTwins.cmake).
    set_property(SOURCE ${isolineDispatchSources} TARGET_DIRECTORY isoline_core
                 APPEND PROPERTY COMPILE_OPTIONS ${isolineDispatchFrameOptions})
    # GCC's SLP vectorizer packs the registers (State) into vector registers and unpacks them around every
    # operation, in every dispatch: vector moves on every dispatch, and a dispatch tail too large to duplicate
    # (issue #21). The scalar dispatch files' registers are kept scalars; the files that hold the SIMD bodies
    # (isolineSimdDispatchSources: the switch and threaded dispatches' out-of-line families, and the tail-call
    # SIMD handlers) keep the vectorizer, which lane-wise code may want.
    set(isolineSimdDispatchSources SwitchDispatchCold.cpp TailCallSimd.cpp)
    set(isolineScalarDispatchSources ${isolineDispatchSources})
    list(REMOVE_ITEM isolineScalarDispatchSources ${isolineSimdDispatchSources})
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set(isolineNoSlpOption -fno-tree-slp-vectorize)
    else()
        set(isolineNoSlpOption -fno-slp-vectorize)
    endif()
    set_property(SOURCE ${isolineScalarDispatchSources} TARGET_DIRECTORY isoline_core
                 APPEND PROPERTY COMPILE_OPTIONS ${isolineNoSlpOption})
endif()
# The dispatch loops' layout, so that how fast one runs does not hang on what is linked before it. Clang merges the
# ends the switch's cases share into one block, a store and an advance of pc, that runs into the dispatch. The front
# end fetches the two fast only where both lie in one 64-byte line, one function address in four; at the others a
# guest took up to a third more cycles for the same instructions. Unmerged, every case has its own end and jumps to
# the dispatch, which lies on a line of its own; and the loops' functions start on a line, so that code linked before
# them moves nothing within its line. scripts/check-dispatch-layout.py holds Clang's x86-64 objects to it. MSVC has
# no option for either. The option that keeps the ends apart is LLVM's own, with no promise to stay, so it is probed:
# a Clang without it builds without it, and the check is skipped (tests/CMakeLists.txt).
# The trusted header words (ISOLINE_INTERPRETER_TRUSTED_HEADER_WORDS): the switch is told that no other word comes,
# and drops its range check on every operation: 9 % fewer cycles with the above under Clang, 5 % under GCC 16
# (geomeans over the shootout guests). MSVC's loop took 3 to 5 % more with it, so it keeps the check.
include(CheckCXXSourceCompiles)
set(isolineSwitchLoopSources SwitchDispatch.cpp SwitchDebugDispatch.cpp)
set(isolineLoopSources ${isolineSwitchLoopSources})
if(isolineThreadedPassed)
    list(APPEND isolineLoopSources ${isolineThreadedFiles})
endif()
set(isolineLoopLayoutOptions -falign-functions=64)
set(isolineSwitchLayoutOptions -falign-loops=64)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        # clang-cl takes Clang's own spellings behind /clang:, and -mllvm as it is.
        list(TRANSFORM isolineLoopLayoutOptions PREPEND "/clang:")
        list(TRANSFORM isolineSwitchLayoutOptions PREPEND "/clang:")
    endif()
    # LLVM refuses an option it does not know, whatever the source.
    set(isolineRequiredFlags "${CMAKE_REQUIRED_FLAGS}")
    string(APPEND CMAKE_REQUIRED_FLAGS " -mllvm -enable-tail-merge=0")
    check_cxx_source_compiles("int main() { return 0; }" ISOLINE_CLANG_KEEPS_CASE_ENDS)
    set(CMAKE_REQUIRED_FLAGS "${isolineRequiredFlags}")
    if(ISOLINE_CLANG_KEEPS_CASE_ENDS)
        list(APPEND isolineSwitchLayoutOptions -mllvm -enable-tail-merge=0)
    else()
        message(STATUS "[isoline] switch dispatch: this Clang has no -mllvm -enable-tail-merge, so the loop's speed "
                       "depends on where it is linked")
    endif()
    set_property(SOURCE ${isolineSwitchLoopSources} TARGET_DIRECTORY isoline_core
                 APPEND PROPERTY COMPILE_OPTIONS ${isolineSwitchLayoutOptions})
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set_property(SOURCE ${isolineLoopSources} TARGET_DIRECTORY isoline_core
                 APPEND PROPERTY COMPILE_OPTIONS ${isolineLoopLayoutOptions})
    set_property(SOURCE SwitchDispatch.cpp TARGET_DIRECTORY isoline_core
                 APPEND PROPERTY COMPILE_DEFINITIONS ISOLINE_INTERPRETER_TRUSTED_HEADER_WORDS)
endif()
# The forced-body row: the files whose operation bodies and call steps are always inlined
# (ISOLINE_INTERPRETER_BODY, DispatchAvailability.hpp): the dispatch files and the call path's
# (Interpreter.cpp), in an optimized build without sanitizers or coverage only, under every compiler. There every
# body's locals share the frame's slots, while a sanitizer's redzones, coverage's counters or an unoptimized build
# give each its own, and a loop with every body inlined would take a frame of hundreds of KiB (a host re-entry
# nests one per level). MSVC's inliner, left to itself, stops after the switch's first cases and calls every
# later body, State through memory around each call.
set(isolineForcedBodySources ${isolineDispatchSources} Interpreter.cpp)
if(NOT ISOLINE_SANITIZE AND NOT ISOLINE_COVERAGE)
    set_property(SOURCE ${isolineForcedBodySources} TARGET_DIRECTORY isoline_core
                 APPEND PROPERTY COMPILE_DEFINITIONS "$<${isolineOptimized}:ISOLINE_INTERPRETER_FORCED_BODIES>")
endif()

target_sources(isoline_core
    PRIVATE
        Code.cpp
        Dispatch.cpp
        Interpreter.cpp
        Listing.cpp
        Lowering.cpp
        SlotCodec.cpp
        ${isolineDispatchSources}
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src" "${PROJECT_BINARY_DIR}/include"
        FILES
            AggregateOperations.hpp
            AggregateTable.hpp
            Backends.hpp
            Bounds.hpp
            Code.hpp
            Context.hpp
            Dispatch.hpp
            InlineAtomics.def
            Interpreter.hpp
            LittleEndian.hpp
            Listing.hpp
            Lowering.hpp
            LoweringAllocator.hpp
            LoweringTable.hpp
            Operations.def
            Operations.hpp
            PlacedOperation.hpp
            SlotCodec.hpp
            TailCall.hpp
            Threaded.hpp
            ThreadedFunction.inc
            "${isolineInterpreterAvailabilityHeader}")


# The dispatch files this build does not select are the engine's where another compiler's probes pass, and
# hashed into the build identity there (cmake/IsolineBuildIdentity.cmake).
set(isolineUnselectedDispatchSources
    ${isolineThreadedFiles} ${isolineThreadedUnavailableFiles}
    ${isolineTailCallFamilyFiles} ${isolineTailCallUnavailableFiles})
list(REMOVE_ITEM isolineUnselectedDispatchSources ${isolineDispatchSources})
list(TRANSFORM isolineUnselectedDispatchSources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
isoline_build_identity_alternatives(TARGET isoline_core FILES ${isolineUnselectedDispatchSources})
