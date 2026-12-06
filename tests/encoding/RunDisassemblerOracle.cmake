# SPDX-License-Identifier: Apache-2.0
# The disassembler oracle: isoline_encoding_samples --decoded prints the disassembler's reading of every
# sample's bytes, and scripts/check-encodings.py has llvm-mc read the same bytes and compares the two.
# Inputs: SAMPLES (the program), PYTHON, CHECKER (check-encodings.py), LLVM_MC, OUTPUT (a scratch file).
cmake_minimum_required(VERSION 3.25)

execute_process(COMMAND "${SAMPLES}" --decoded OUTPUT_FILE "${OUTPUT}" RESULT_VARIABLE decoded)
if(NOT decoded EQUAL 0)
    message(FATAL_ERROR "isoline_encoding_samples --decoded failed (${decoded})")
endif()
execute_process(COMMAND "${PYTHON}" -I "${CHECKER}" --input "${OUTPUT}" --llvm-mc "${LLVM_MC}" RESULT_VARIABLE checked)
file(REMOVE "${OUTPUT}")
if(NOT checked EQUAL 0)
    message(FATAL_ERROR "llvm-mc reads the samples otherwise than the disassembler (${checked})")
endif()
