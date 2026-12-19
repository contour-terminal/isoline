# SPDX-License-Identifier: Apache-2.0
#
# build-identity-fixture-project: the build identity's lints over the fixture project in project/, as the
# spec runner's self-test runs the runner over scripts with planted faults. The project is configured with
# Ninja Multi-Config and its hash built for Release; then
#   - check-configured.cmake must pass: the manifest names Release (a multi-config build's $<CONFIG>,
#     where CMAKE_BUILD_TYPE is empty), the fixture's options, the one its parent set as a normal variable
#     among them, its generated header, and Ninja's dependencies of the hash hold every listed file;
#   - check-complete.cmake must fail, naming each planted fault below and nothing it should accept.
#
#   cmake -DSOURCE_DIR=<isoline's source tree> -DWORK_DIR=<scratch directory> -DNINJA=<ninja>
#         -P check-fixture-project.cmake

cmake_minimum_required(VERSION 3.25)

foreach(variable IN ITEMS SOURCE_DIR WORK_DIR NINJA)
    if(NOT DEFINED ${variable})
        message(FATAL_ERROR "check-fixture-project.cmake: -D${variable}=... is required")
    endif()
endforeach()

set(project "${SOURCE_DIR}/tests/build-identity/project")
set(tests "${SOURCE_DIR}/tests/build-identity")

# What the completeness lint must report: the planted faults, one row each.
set(expectedFailures
    "src/isoline/Orphan.hpp: neither hashed"
    "src/isoline/cycle/Private.hpp: neither hashed"
    "src/isoline/cache/Private.hpp: neither hashed"
    "includes src/isoline/text/Private.hpp, which is not hashed"
    "includes src/isoline/testing/Helper.hpp, which is not hashed"
    "includes binary:unlisted/isoline/Unlisted.hpp, which is not hashed"
    "includes nonexistent_library/api.h, which resolves nowhere and no system-header row names"
    "unresolvable include '#include ISOLINE_FIXTURE_HEADER(Engine)'")
# What it must not: the engine's listed files and the consumer's.
set(acceptedFiles
    "src/isoline/Engine.hpp"
    "src/isoline/Engine.cpp"
    "binary:include/isoline/Listed.hpp"
    "src/isoline/text/Text.cpp"
    "src/isoline/kernel/Kernel.cpp"
    "vector")

## @brief Runs @p ARGN, failing the test with @p what unless it exits 0.
function(run what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${what} failed:\n${output}\n${errors}")
    endif()
endfunction()

file(REMOVE_RECURSE "${WORK_DIR}")
run("configuring the fixture"
    "${CMAKE_COMMAND}" -S "${project}" -B "${WORK_DIR}" -G "Ninja Multi-Config" "-DCMAKE_MAKE_PROGRAM=${NINJA}"
    "-DISOLINE_SOURCE_DIR=${SOURCE_DIR}")
run("hashing the fixture's identity"
    "${CMAKE_COMMAND}" --build "${WORK_DIR}" --config Release --target isoline_cache_build_identity)

set(identity "${WORK_DIR}/src/isoline/build-identity/Release")
run("build-identity-configured over the fixture"
    "${CMAKE_COMMAND}" "-DINPUTS=${identity}/inputs.txt" "-DMANIFEST=${identity}/manifest.txt" -DCONFIG=Release
    "-DBINARY_ROOT=${WORK_DIR}" "-DGENERATED_DIRECTORIES=${WORK_DIR}/include" "-DNINJA=${NINJA}"
    -DNINJA_FILE=build-Release.ninja "-DSTAMP=${identity}/hash.stamp"
    "-DREQUIRED_SETTINGS=setting option:ISOLINE_FIXTURE_PARENT_OPTION=ON" -P "${tests}/check-configured.cmake")

execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DINPUTS=${identity}/inputs.txt" "-DOWNED=${identity}/owned.txt"
            "-DINCLUDE_DIRECTORIES=${identity}/include-directories.txt" "-DSOURCE_ROOT=${project}"
            "-DBINARY_ROOT=${WORK_DIR}" -P "${tests}/check-complete.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
string(APPEND output "${errors}")
# CMake wraps a message's lines: join them back before matching.
string(REGEX REPLACE "\n[ ]+" " " output "${output}")
set(failures "")
if(result EQUAL 0)
    list(APPEND failures "the lint passed over the planted faults")
endif()
foreach(expected IN LISTS expectedFailures)
    string(FIND "${output}" "${expected}" position)
    if(position EQUAL -1)
        list(APPEND failures "not reported: ${expected}")
    endif()
endforeach()
foreach(accepted IN LISTS acceptedFiles)
    if(output MATCHES "${accepted}: neither hashed" OR output MATCHES "includes ${accepted}, which")
        list(APPEND failures "reported, but the engine lists it: ${accepted}")
    endif()
endforeach()
if(failures)
    list(JOIN failures "\n  " text)
    message(FATAL_ERROR "build-identity-fixture-project:\n  ${text}\nThe lint said:\n${output}")
endif()
message(STATUS "build-identity-fixture-project: every planted fault reported")
