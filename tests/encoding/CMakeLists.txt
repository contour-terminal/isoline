# SPDX-License-Identifier: Apache-2.0

# The encoding oracles' samples: every row of src/isoline/compiler/x86_64/Encodings.def (`--target x86_64`)
# and of src/isoline/compiler/arm64/Encodings.def (`--target arm64`), encoded and rendered as the text it is
# meant to be, one `hex<TAB>intended<TAB>row` line per sample. scripts/check-encodings.py has llvm-mc
# disassemble the hex and compares its text with the intended one; x86_64.golden and arm64.golden are the
# cached copies of that agreement, which Encoder.matchesTheCachedAgreement and
# Arm64Encoder.matchesTheCachedAgreement check offline.
add_executable(isoline_encoding_samples
    EncodingSamplesMain.cpp
    "${PROJECT_SOURCE_DIR}/src/isoline/compiler/x86_64/EncodingSamples.cpp"
    "${PROJECT_SOURCE_DIR}/src/isoline/compiler/arm64/EncodingSamples.cpp")
target_link_libraries(isoline_encoding_samples PRIVATE isoline::core)
isoline_apply_target_policy(isoline_encoding_samples TEST)

# The arm64 sequences Isoline carries encoded (compiler/machine/ShadowStack.hpp's GCS row), one line per
# instruction word; arm64-sequences.golden is the cached agreement, which ShadowStack.gcsRowMatchesTheOracle checks
# offline.
add_executable(isoline_arm64_samples
    Arm64SamplesMain.cpp
    "${PROJECT_SOURCE_DIR}/src/isoline/compiler/machine/ShadowStackSamples.cpp")
target_link_libraries(isoline_arm64_samples PRIVATE isoline::core)
isoline_apply_target_policy(isoline_arm64_samples TEST)

# The oracles themselves (label oracle, so `ctest -L oracle` runs them alone), registered wherever an llvm-mc is at
# hand: -DISOLINE_LLVM_MC=<path>, or else the pinned one when scripts/fetch-tools.py has fetched it into its
# cache (`fetch-tools.py --tool llvm-mc`; nothing is downloaded at configure time). The offline ctest never
# needs it. An llvm-mc that is given must be usable: a path that names nothing, or no Python to run the
# checker, fails the configure rather than leave a CI lane with no oracle to run. A cross build's samples run
# under its emulator, so the oracle runs on native trees only.
set(ISOLINE_LLVM_MC "" CACHE FILEPATH
    "llvm-mc for the encoding oracles (tests/encoding); empty: the pinned one, once fetch-tools.py fetched it")
find_package(Python3 COMPONENTS Interpreter)
set(isolineLlvmMc "${ISOLINE_LLVM_MC}")
if(ISOLINE_LLVM_MC)
    if(NOT EXISTS "${ISOLINE_LLVM_MC}")
        message(FATAL_ERROR "ISOLINE_LLVM_MC=${ISOLINE_LLVM_MC} names no file")
    endif()
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR "ISOLINE_LLVM_MC is given, but there is no Python to run scripts/check-encodings.py")
    endif()
    if(CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "ISOLINE_LLVM_MC is given to a cross build, whose samples cannot run on this host")
    endif()
elseif(Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/fetch-tools.py"
                            --tool llvm-mc --cached
                    OUTPUT_VARIABLE isolineLlvmMc OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE isolineLlvmMcLookup)
    if(NOT isolineLlvmMcLookup EQUAL 0)
        set(isolineLlvmMc "")
    endif()
endif()
if(isolineLlvmMc)
    message(STATUS "The encoding oracles (ctest -L oracle) run ${isolineLlvmMc}")
    add_test(NAME encoding-oracle.x86_64
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-encodings.py"
                     --architecture x86_64
                     --samples "$<TARGET_FILE:isoline_encoding_samples>"
                     --llvm-mc "${isolineLlvmMc}"
                     --golden "${CMAKE_CURRENT_SOURCE_DIR}/x86_64.golden")
    # arm64's, which also has llvm-mc assemble every logical immediate of LogicalImmediates.def and checks it
    # chooses the row's canonical encoding.
    add_test(NAME encoding-oracle.arm64
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-encodings.py"
                     --architecture arm64
                     --samples "$<TARGET_FILE:isoline_encoding_samples>"
                     --llvm-mc "${isolineLlvmMc}"
                     --golden "${CMAKE_CURRENT_SOURCE_DIR}/arm64.golden"
                     --logical-immediates
                         "${PROJECT_SOURCE_DIR}/src/isoline/compiler/arm64/LogicalImmediates.def")
    # Every value of arm64's VectorModifiedImmediates.def, as the movi, mvni or fmov writing it: llvm-mc must read
    # each as the instruction its value spells. The whole table, so no golden: the unit tests re-derive the
    # table and sample its rows through arm64.golden.
    add_test(NAME encoding-oracle.arm64-vector-immediates
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-encodings.py"
                     --architecture arm64-vector-immediates
                     --samples "$<TARGET_FILE:isoline_encoding_samples>"
                     --llvm-mc "${isolineLlvmMc}")
    # arm64's encoded sequences, read by llvm-mc as aarch64 with FEAT_GCS.
    add_test(NAME encoding-oracle.arm64-sequences
             COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/check-encodings.py"
                     --architecture arm64-sequences
                     --samples "$<TARGET_FILE:isoline_arm64_samples>"
                     --llvm-mc "${isolineLlvmMc}"
                     --golden "${CMAKE_CURRENT_SOURCE_DIR}/arm64-sequences.golden")
    # The disassembler on the same samples: what it reads in the encoder's bytes is what llvm-mc reads.
    add_test(NAME disassembler-oracle
             COMMAND ${CMAKE_COMMAND} "-DSAMPLES=$<TARGET_FILE:isoline_encoding_samples>"
                     "-DPYTHON=${Python3_EXECUTABLE}" "-DCHECKER=${PROJECT_SOURCE_DIR}/scripts/check-encodings.py"
                     "-DLLVM_MC=${isolineLlvmMc}" "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/decoded-samples.txt"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/RunDisassemblerOracle.cmake")
    set_tests_properties(encoding-oracle.x86_64 encoding-oracle.arm64 encoding-oracle.arm64-vector-immediates
                         encoding-oracle.arm64-sequences disassembler-oracle PROPERTIES LABELS oracle)
endif()
