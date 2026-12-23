# SPDX-License-Identifier: Apache-2.0
#
# GeneratorTool.generateFunctionGuards: isoline_wit_generate()'s helpers. A package's sources are its regular .wit
# files, as the tool's loader reads them (a symlinked one is skipped); and a second call claiming an output directory
# fails the configuration.
#
#   cmake -DSOURCE_ROOT=<tree> -DSCRATCH=<dir> -P …

include("${SOURCE_ROOT}/cmake/IsolineWitGenerate.cmake")

if(CASE STREQUAL "claimTwice")
    isoline_wit_claim_output("${SCRATCH}/out")
    isoline_wit_claim_output("${SCRATCH}/out/../out")
    return()
endif()

file(REMOVE_RECURSE "${SCRATCH}")
file(MAKE_DIRECTORY "${SCRATCH}/package")
file(WRITE "${SCRATCH}/package/real.wit" "package a:b;\n")
file(WRITE "${SCRATCH}/target.wit" "package c:d;\n")
file(CREATE_LINK "${SCRATCH}/target.wit" "${SCRATCH}/package/linked.wit" RESULT linked SYMBOLIC)
file(GLOB candidates "${SCRATCH}/package/*.wit")
isoline_wit_read_sources(sources ${candidates})
if(NOT sources STREQUAL "${SCRATCH}/package/real.wit")
    message(FATAL_ERROR "the sources of a package with a symlinked .wit file (link: ${linked}): ${sources}")
endif()

execute_process(COMMAND ${CMAKE_COMMAND} -DCASE=claimTwice "-DSOURCE_ROOT=${SOURCE_ROOT}" "-DSCRATCH=${SCRATCH}" -P
                        "${CMAKE_CURRENT_LIST_FILE}"
                RESULT_VARIABLE status ERROR_VARIABLE errors)
if(status EQUAL 0 OR NOT errors MATCHES "two calls share the output directory")
    message(FATAL_ERROR "a second claim of one output directory: exit ${status}:\n${errors}")
endif()
