# SPDX-License-Identifier: Apache-2.0
#
# Script mode (cmake -P): compiled-skips.txt's rows as CompiledSkips.cmake reads them. A row without an
# architecture adds its skips on every target, a row with one only on that target; with CASE=<case>, a malformed
# row of that case is refused (the test expects the error).
# Script mode starts with every policy unset, so the project's minimum sets them as the build does.
cmake_minimum_required(VERSION 3.25)
include("${CMAKE_CURRENT_LIST_DIR}/CompiledSkips.cmake")

set(architectures X64 Arm64)
if(CASE STREQUAL "unknown-architecture")
    # The architecture as the toolchains spell it, not as compiler::machine::Architecture does.
    isoline_read_compiled_skips(PREFIX skips HOST X64 ARCHITECTURES ${architectures} ROWS "wasm3 core/a 3 aarch64")
    message(FATAL_ERROR "compiled-skips: a row of the architecture aarch64 was accepted")
elseif(CASE STREQUAL "empty-architecture")
    isoline_read_compiled_skips(PREFIX skips HOST X64 ARCHITECTURES ${architectures} ROWS "wasm3 core/a 3 ")
    message(FATAL_ERROR "compiled-skips: a row with a trailing blank was accepted")
elseif(CASE STREQUAL "duplicate")
    isoline_read_compiled_skips(PREFIX skips HOST X64 ARCHITECTURES ${architectures}
                                ROWS "wasm3 core/a 3 Arm64" "wasm3 core/a 4 Arm64")
    message(FATAL_ERROR "compiled-skips: two rows of one file and architecture were accepted")
elseif(CASE STREQUAL "object-outside")
    # object-outside.txt's rows, read by the same function, its messages naming that file.
    isoline_read_compiled_skips(PREFIX outside HOST X64 ARCHITECTURES ${architectures}
                                ROWS "wasm3 core/a 3 X64" "wasm3 core/a 1 X64" FILE tests/spec/object-outside.txt)
    message(FATAL_ERROR "compiled-skips: two object-outside rows of one file and architecture were accepted")
elseif(CASE)
    message(FATAL_ERROR "compiled-skips: unknown CASE '${CASE}'")
endif()

## @brief Fails unless @p name holds @p expected.
function(expect name expected)
    if(NOT "${${name}}" STREQUAL "${expected}")
        message(FATAL_ERROR "compiled-skips: ${name} is '${${name}}', expected '${expected}'")
    endif()
endfunction()

set(rows "wasm3 core/a 3" "wasm3 core/a 2 X64" "wasm3 core/b 5 Arm64" "wasm3 core/c 7")
# On x86-64: core/a's common and x86-64 rows; core/b's arm64 row is not this target's, so it adds nothing.
isoline_read_compiled_skips(PREFIX x64 HOST X64 ARCHITECTURES ${architectures} ROWS ${rows})
expect(x64_wasm3/core/a 5)
expect(x64_wasm3/core/b "")
expect(x64_wasm3/core/c 7)
# On arm64: core/a's common row only, and core/b's.
isoline_read_compiled_skips(PREFIX arm64 HOST Arm64 ARCHITECTURES ${architectures} ROWS ${rows})
expect(arm64_wasm3/core/a 3)
expect(arm64_wasm3/core/b 5)
expect(arm64_wasm3/core/c 7)
# Every file a row names, whatever its architecture, each once: files.txt must import each on every host.
expect(x64Files "wasm3/core/a;wasm3/core/b;wasm3/core/c")
expect(arm64Files "wasm3/core/a;wasm3/core/b;wasm3/core/c")
# On a host no backend generates code for, no target's row applies; the rows are checked all the same.
isoline_read_compiled_skips(PREFIX other HOST "" ARCHITECTURES ${architectures} ROWS ${rows})
expect(other_wasm3/core/a 3)
expect(other_wasm3/core/b "")
message(STATUS "compiled-skips: ok")
