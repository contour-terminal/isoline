# SPDX-License-Identifier: Apache-2.0

# cache-doc-current: docs/cache.md and docs/cli.md print the tables the code reads (CheckDocs.cmake).
add_executable(isoline_doc_tables DocTables.cpp)
target_link_libraries(isoline_doc_tables PRIVATE isoline::core isoline::cache isoline::cli)
isoline_apply_target_policy(isoline_doc_tables)

# A cross build's tool runs under its emulator (qemu, wine), its items separated by |.
string(REPLACE ";" "|" isolineDocEmulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
add_test(NAME cache-doc-current
         COMMAND "${CMAKE_COMMAND}" "-DTOOL=$<TARGET_FILE:isoline_doc_tables>" "-DTOOL_EMULATOR=${isolineDocEmulator}"
                 "-DSOURCE_ROOT=${PROJECT_SOURCE_DIR}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckDocs.cmake")
set_tests_properties(cache-doc-current PROPERTIES LABELS lint TIMEOUT 60)
