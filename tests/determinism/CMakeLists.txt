# SPDX-License-Identifier: Apache-2.0

# The two-process determinism check: isoline_determinism prints the digest of each module's compiled code, and
# CompareRuns.cmake runs it twice and compares, so that output equal within one process (Compiler.isDeterministic)
# is also equal across two, whose heaps and address-space layouts differ. It compiles for x86-64 on every host:
# a cross build runs it under its emulator.
add_executable(isoline_determinism DeterminismMain.cpp)
target_link_libraries(isoline_determinism PRIVATE isoline::core isoline::text core::platform)
isoline_apply_target_policy(isoline_determinism TEST)
set(isolineDeterminismModules
    "${CMAKE_CURRENT_SOURCE_DIR}/calls.wat"
    "${CMAKE_CURRENT_SOURCE_DIR}/memory.wat")
add_test(NAME determinism-two-processes
         COMMAND ${CMAKE_COMMAND} "-DPROGRAM=$<TARGET_FILE:isoline_determinism>"
                 "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}"
                 "-DMODULES=${isolineDeterminismModules}"
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/CompareRuns.cmake")
set_tests_properties(determinism-two-processes PROPERTIES LABELS unit)
# A module it cannot digest ends it with an error that names why.
add_test(NAME determinism-names-its-refusal COMMAND isoline_determinism "${CMAKE_CURRENT_SOURCE_DIR}/missing.wat")
set_tests_properties(determinism-names-its-refusal PROPERTIES
                     LABELS unit PASS_REGULAR_EXPRESSION "missing[.]wat: cannot be read")

# Cross-host determinism of x86-64's code (CrossHostX64_test.cpp): every host that builds the compiler compiles
# the corpus (GoldenMatrix.hpp) for x86-64 to the goldens x64-<row>.sha256 generated on x86-64 Linux. One entry
# per golden, side by side, and one for the other cases, which checks that these lists name every golden of the
# test's GoldenRows, the quick lane's first. The quick lane's rows are the OS ABI rows of the baseline
# configuration; the matrix rows (CPU tiers, bounds layouts, the Spectre guard off, the observer polls) are
# isoline_crosshost_matrix entries, which the pull-request lane leaves out (scripts/ctest-shards.py) and the
# full lane runs, and every pull request of #528 by their label: ctest -L goldens.
# Every cross-host entry compiles the whole spec suite for its row. Under ASan + UBSan they took 720-790 s on the
# desktop runner with the machine otherwise quiet, and timed out at the presets' 900 s under load (#551's runs).
set(isolineCrossHostTimeout 1800)
# A filter that excludes two cases quotes both names: unquoted, Catch2 reads them as one name.
# The case that compiles the corpus with every planned feature runs in parts, an entry each: whole, it took
# 1765 s of that limit on CI's arm64 runner, and passed it on others.
set(isolineCorpusParts 4)
function(isoline_add_corpus_parts test case)
    math(EXPR last "${isolineCorpusParts} - 1")
    foreach(part RANGE ${last})
        add_test(NAME ${test}.corpus.${part} COMMAND ${test} "${case}")
        set_tests_properties(${test}.corpus.${part} PROPERTIES
                             LABELS unit TIMEOUT ${isolineCrossHostTimeout}
                             ENVIRONMENT "ISOLINE_CROSSHOST_PART=${part}/${isolineCorpusParts}")
    endforeach()
endfunction()
add_executable(isoline_crosshost_x64_test CrossHostX64_test.cpp)
target_link_libraries(isoline_crosshost_x64_test PRIVATE isoline::core core::platform Catch2::Catch2WithMain)
target_compile_definitions(isoline_crosshost_x64_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_crosshost_x64_test TEST)
set(isolineCrossHostX64Rows systemv windows)
set(isolineCrossHostX64MatrixRows
    ssse3 sse4.1 sse4.2 avx2 avx512 avx512-full scalar-gfni avx2-gfni-avxvnni zen5 windows-zen5 zen5-guard-parity
    zen5-guard-capped spectre-off polls)
foreach(row IN LISTS isolineCrossHostX64Rows)
    add_test(NAME isoline_crosshost_x64_test.${row}
             COMMAND isoline_crosshost_x64_test "CrossHost.x64CodeIsIdenticalOnEveryHost")
    set_tests_properties(isoline_crosshost_x64_test.${row} PROPERTIES
                         LABELS "unit;goldens" TIMEOUT ${isolineCrossHostTimeout} ENVIRONMENT "ISOLINE_CROSSHOST_ROW=x64-${row}.sha256")
endforeach()
foreach(row IN LISTS isolineCrossHostX64MatrixRows)
    add_test(NAME isoline_crosshost_matrix.x64-${row}
             COMMAND isoline_crosshost_x64_test "CrossHost.x64CodeIsIdenticalOnEveryHost")
    set_tests_properties(isoline_crosshost_matrix.x64-${row} PROPERTIES
                         LABELS "unit;goldens" TIMEOUT ${isolineCrossHostTimeout} ENVIRONMENT "ISOLINE_CROSSHOST_ROW=x64-${row}.sha256")
endforeach()
isoline_add_corpus_parts(isoline_crosshost_x64_test "Compiler.p5CorpusIsByteIdenticalAtAll")
add_test(NAME isoline_crosshost_x64_test COMMAND isoline_crosshost_x64_test "~\"CrossHost.x64CodeIsIdenticalOnEveryHost\"~\"Compiler.p5CorpusIsByteIdenticalAtAll\"")
string(REPLACE ";" "," isolineCrossHostX64RowList "${isolineCrossHostX64Rows};${isolineCrossHostX64MatrixRows}")
set_tests_properties(isoline_crosshost_x64_test PROPERTIES
                     LABELS unit TIMEOUT ${isolineCrossHostTimeout} ENVIRONMENT "ISOLINE_CROSSHOST_ENTRIES=${isolineCrossHostX64RowList}")

# Cross-host determinism of arm64's code (CrossHost_test.cpp): every host that builds the compiler, natively or
# under its emulator, compiles the spec binaries for arm64 to the goldens arm64-<row>.sha256 generated on x86-64.
add_executable(isoline_crosshost_test
               CrossHost_test.cpp
               FloatContraction_test.cpp
               FloatContractionPolicy.cpp
               FloatContractionContracted.cpp)
target_link_libraries(isoline_crosshost_test PRIVATE isoline::core core::platform Catch2::Catch2WithMain)
target_compile_definitions(isoline_crosshost_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
isoline_apply_target_policy(isoline_crosshost_test TEST)
# One entry per golden, side by side, and one for the other cases, which checks that these lists name every
# golden of the test's GoldenRows, the quick lane's first. The matrix rows are isoline_crosshost_matrix entries, as
# x86-64's are.
set(isolineCrossHostRows linux apple windows)
set(isolineCrossHostMatrixRows
    lse cssc lse-cssc apple-lse windows-lse apple-lse-guard-parity apple-lse-guard-capped spectre-off polls)
foreach(row IN LISTS isolineCrossHostRows)
    add_test(NAME isoline_crosshost_test.${row}
             COMMAND isoline_crosshost_test "CrossHost.arm64CodeIsIdenticalOnEveryHost")
    set_tests_properties(isoline_crosshost_test.${row} PROPERTIES
                         LABELS "unit;goldens" TIMEOUT ${isolineCrossHostTimeout} ENVIRONMENT "ISOLINE_CROSSHOST_ROW=arm64-${row}.sha256")
endforeach()
foreach(row IN LISTS isolineCrossHostMatrixRows)
    add_test(NAME isoline_crosshost_matrix.arm64-${row}
             COMMAND isoline_crosshost_test "CrossHost.arm64CodeIsIdenticalOnEveryHost")
    set_tests_properties(isoline_crosshost_matrix.arm64-${row} PROPERTIES
                         LABELS "unit;goldens" TIMEOUT ${isolineCrossHostTimeout} ENVIRONMENT "ISOLINE_CROSSHOST_ROW=arm64-${row}.sha256")
endforeach()
isoline_add_corpus_parts(isoline_crosshost_test "Compiler.p5CorpusIsByteIdenticalAtAllOnArm64")
add_test(NAME isoline_crosshost_test COMMAND isoline_crosshost_test "~\"CrossHost.arm64CodeIsIdenticalOnEveryHost\"~\"Compiler.p5CorpusIsByteIdenticalAtAllOnArm64\"")
string(REPLACE ";" "," isolineCrossHostRowList "${isolineCrossHostRows};${isolineCrossHostMatrixRows}")
set_tests_properties(isoline_crosshost_test PROPERTIES
                     LABELS unit TIMEOUT ${isolineCrossHostTimeout} ENVIRONMENT "ISOLINE_CROSSHOST_ENTRIES=${isolineCrossHostRowList}")

# The contraction check (FloatContraction_test.cpp): a * b + c under the target policy's row and, as its control,
# under the contraction the row forbids, both optimized, since GCC fuses only when it optimizes. One row per
# front end: its optimizing flag, and the flags that allow contraction; MSVC and clang-cl have none, as
# overriding their row's /fp: model is itself a warning (and so an error under /WX): their control stays under
# the policy and the test does not count on it.
if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
    set(isolineContractionOptimized -O2)
    set(isolineContractionAllowed -ffp-contract=fast)
else()
    set(isolineContractionOptimized "")
    set(isolineContractionAllowed "")
endif()
set_source_files_properties(FloatContractionPolicy.cpp PROPERTIES
                            COMPILE_OPTIONS "${isolineContractionOptimized}")
set_source_files_properties(FloatContractionContracted.cpp PROPERTIES
                            COMPILE_OPTIONS "${isolineContractionOptimized};${isolineContractionAllowed}")
# Where the control must fuse: contraction allowed, on arm64, whose base instruction set has the fused
# multiply-add. There the test requires the control's one rounding rather than skipping, so a control that
# stopped fusing (a flag lost, say) fails instead of passing silently; elsewhere it measures.
if(isolineContractionAllowed AND ISOLINE_TARGET_ARM64_GNU)
    target_compile_definitions(isoline_crosshost_test PRIVATE ISOLINE_CONTRACTION_MUST_FUSE=1)
else()
    target_compile_definitions(isoline_crosshost_test PRIVATE ISOLINE_CONTRACTION_MUST_FUSE=0)
endif()

# Objects are deterministic (CompareObjects.cmake): two processes seal the same bytes of the same spec modules
# under the fixed test key. Only where a backend generates code for the host, as the spec runs through objects.
get_property(isolineObjectHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(isolineObjectHostRunsCompiledCode)
    add_test(NAME object-bytes-deterministic
             COMMAND ${CMAKE_COMMAND} "-DRUNNER=$<TARGET_FILE:isoline_spec_runner>"
                     "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}"
                     "-DSCRIPT_DIRECTORIES=${PROJECT_SOURCE_DIR}/tests/spec/wasm3/core/address;${PROJECT_SOURCE_DIR}/tests/spec/wasm3/core/call_indirect;${PROJECT_SOURCE_DIR}/tests/spec/wasm3/core/f64"
                     -DFEATURES=wasm3 "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/objects"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/CompareObjects.cmake")
    set_tests_properties(object-bytes-deterministic PROPERTIES LABELS "unit;object" TIMEOUT 600)
endif()
