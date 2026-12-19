# SPDX-License-Identifier: Apache-2.0

# isoline_inspect: the compiler's code dumps (compiler/CodeDump.hpp) of a module, for a person to read, until the
# isoline CLI's `compile --dump` takes them over (docs/inspecting-generated-code.md). It compiles for this host's
# target, so its tests run where the host runs compiled code.
add_executable(isoline_inspect InspectMain.cpp)
target_link_libraries(isoline_inspect PRIVATE isoline::core isoline::text core::platform)
isoline_apply_target_policy(isoline_inspect TEST)

get_property(isolineHostRunsCompiledCode GLOBAL PROPERTY ISOLINE_HOST_RUNS_COMPILED_CODE)
if(isolineHostRunsCompiledCode AND NOT CMAKE_CROSSCOMPILING)
    # Each row: a test's name, the tool's arguments after the module (| between them), and what its output
    # must match.
    set(isolineInspectTests
        "map|--dump=map|00000000  16        pad            -      pad.*function       1      square\n.*trap exit      -      trap exit.*entry adapter  3      switch \\(entry adapter\\)"
        "map-of-the-function-an-index-names|--dump=map|--function=3|  function       3      switch\n$"
        "hex-of-one-function|--dump=hex|--function=switch|^switch \\(function, 0x[0-9a-f]+, [0-9]+ bytes\\):\n  [0-9a-f]+  "
    )
    # The instruction square's assembly dump shows, per architecture that has a disassembler
    # (compiler/CodeDump.cpp's DisassemblerRows): the asm row runs where the host's architecture has one, and
    # elsewhere the dump is checked to be refused.
    set(isolineInspectMultiplyX64 "imul")
    get_property(isolineHostArchitecture GLOBAL PROPERTY ISOLINE_HOST_ARCHITECTURE)
    if(DEFINED isolineInspectMultiply${isolineHostArchitecture})
        list(APPEND isolineInspectTests
             "asm-of-one-function|--dump=asm|--function=square|^square \\(function, .*\n  [0-9a-f]+  .*${isolineInspectMultiply${isolineHostArchitecture}} ")
    else()
        add_test(NAME inspect-refuses-asm-without-a-disassembler
                 COMMAND isoline_inspect "${CMAKE_CURRENT_SOURCE_DIR}/named.wat" --dump=asm --function=square)
        set_tests_properties(inspect-refuses-asm-without-a-disassembler PROPERTIES
                             LABELS unit PASS_REGULAR_EXPRESSION "has no disassembler")
    endif()
    foreach(row IN LISTS isolineInspectTests)
        string(REPLACE "|" ";" fields "${row}")
        list(POP_FRONT fields name)
        list(POP_BACK fields expected)
        add_test(NAME inspect-${name}
                 COMMAND isoline_inspect "${CMAKE_CURRENT_SOURCE_DIR}/named.wat" ${fields})
        set_tests_properties(inspect-${name} PROPERTIES LABELS unit PASS_REGULAR_EXPRESSION "${expected}")
    endforeach()
    add_test(NAME inspect-refuses-an-unknown-function
             COMMAND isoline_inspect "${CMAKE_CURRENT_SOURCE_DIR}/named.wat" --function=nothing)
    set_tests_properties(inspect-refuses-an-unknown-function PROPERTIES LABELS unit WILL_FAIL TRUE)
endif()

# Whether perf attributes samples in generated code to its symbols, through a perf map and through a jitdump
# (execution/Profiler.hpp): label perf, which the test presets leave out, and skipped where perf is absent or
# may not record. It asserts no time, only where the samples landed, so any core serves.
if(isolineHostRunsCompiledCode AND NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        foreach(output IN ITEMS perf-map jitdump)
            add_test(NAME perf-attribution-${output}
                     COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/check-perf-attribution.py"
                             --inspect "$<TARGET_FILE:isoline_inspect>"
                             --module "${CMAKE_CURRENT_SOURCE_DIR}/hot.wat"
                             --profile ${output} --symbol hot_loop
                             --scratch "${CMAKE_CURRENT_BINARY_DIR}/perf-${output}")
            set_tests_properties(perf-attribution-${output} PROPERTIES LABELS perf SKIP_RETURN_CODE 77 TIMEOUT 300)
        endforeach()
    endif()
endif()
