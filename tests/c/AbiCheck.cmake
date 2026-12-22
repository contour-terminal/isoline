# SPDX-License-Identifier: Apache-2.0
#
# The C API's ABI diff (plan P17a, D8, D9; scripts/c-abi-diff.sh), where libabigail and ELF are: its selftest
# always, c-abi-diff_test (two builds of a fixture, the second without a symbol, which the script must report, and
# one compared with itself, which it must not); and the gate c-abi-diff from the first 1.0 release candidate
# (ISOLINE_ABI_VERSION_MAJOR >= 1, or ISOLINE_C_ABI_GATE=ON), against src/isoline/c/abi/isoline_c.abi, which is
# written then (`c-abi-diff.sh write`). Before 1.0 layout.def and c-exported-symbols are the gates.
#
# Included by tests/c/CMakeLists.txt, which knows the object format (ISOLINE_C_OBJECT_FORMAT).

option(ISOLINE_C_ABI_GATE "Hold isoline_c's ABI to its baseline (release candidates; always from 1.0)" OFF)
find_program(ISOLINE_ABIDW abidw)
find_program(ISOLINE_ABIDIFF abidiff)
find_program(ISOLINE_BASH bash)
if(NOT ISOLINE_C_OBJECT_FORMAT STREQUAL "elf" OR NOT ISOLINE_ABIDW OR NOT ISOLINE_ABIDIFF OR NOT ISOLINE_BASH)
    message(STATUS "[isoline] c-abi-diff: no libabigail (abidw, abidiff) or no ELF here; not registered")
    return()
endif()

set(isolineAbiDiff "${PROJECT_SOURCE_DIR}/scripts/c-abi-diff.sh")
set(isolineAbiDiffEnvironment "ABIDW=${ISOLINE_ABIDW}" "ABIDIFF=${ISOLINE_ABIDIFF}")
foreach(variant IN ITEMS kept removed)
    add_library(isoline_c_abi_fixture_${variant} SHARED "${CMAKE_CURRENT_SOURCE_DIR}/abi-diff/AbiFixture.c")
    target_compile_options(isoline_c_abi_fixture_${variant} PRIVATE -g)
    set_target_properties(isoline_c_abi_fixture_${variant} PROPERTIES C_VISIBILITY_PRESET hidden)
endforeach()
target_compile_definitions(isoline_c_abi_fixture_removed PRIVATE ISOLINE_FIXTURE_REMOVED)

add_test(NAME c-abi-diff_test.removedSymbolReported
         COMMAND "${ISOLINE_BASH}" "${isolineAbiDiff}" compare "$<TARGET_FILE:isoline_c_abi_fixture_kept>"
                 "$<TARGET_FILE:isoline_c_abi_fixture_removed>" "${CMAKE_CURRENT_SOURCE_DIR}/abi-diff")
set_tests_properties(c-abi-diff_test.removedSymbolReported PROPERTIES LABELS lint
                     ENVIRONMENT "${isolineAbiDiffEnvironment}"
                     PASS_REGULAR_EXPRESSION "isoline_fixture_removed")
add_test(NAME c-abi-diff_test.sameLibraryAgrees
         COMMAND "${ISOLINE_BASH}" "${isolineAbiDiff}" compare "$<TARGET_FILE:isoline_c_abi_fixture_kept>"
                 "$<TARGET_FILE:isoline_c_abi_fixture_kept>" "${CMAKE_CURRENT_SOURCE_DIR}/abi-diff")
set_tests_properties(c-abi-diff_test.sameLibraryAgrees PROPERTIES LABELS lint
                     ENVIRONMENT "${isolineAbiDiffEnvironment}")

get_target_property(isolineAbiName isoline_c_shared ISOLINE_C_ABI_NAME)
if(ISOLINE_C_ABI_GATE OR NOT isolineAbiName MATCHES "^0[.]")
    add_test(NAME c-abi-diff
             COMMAND "${ISOLINE_BASH}" "${isolineAbiDiff}" check "$<TARGET_FILE:isoline_c_shared>"
                     "${PROJECT_SOURCE_DIR}/src/isoline/c" "${PROJECT_SOURCE_DIR}/src/isoline/c/abi/isoline_c.abi")
    set_tests_properties(c-abi-diff PROPERTIES LABELS "lint;c-api" ENVIRONMENT "${isolineAbiDiffEnvironment}")
endif()
