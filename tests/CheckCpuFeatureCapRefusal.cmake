# SPDX-License-Identifier: Apache-2.0
#
# CpuFeatureCap.unknownNameAborts: isoline_test, with ISOLINE_CPU_FEATURE_CAP naming no cap, must refuse it by
# name and end the process (#185 review). The refusal aborts, and ctest fails a process a signal ended whatever
# its output, so this script runs the case itself and judges its exit and its message.
#
#   cmake -DTEST_BINARY=<isoline_test> [-DTEST_EMULATOR=<a|b|c>] -P CheckCpuFeatureCapRefusal.cmake

string(REPLACE "|" ";" emulator "${TEST_EMULATOR}")
set(ENV{ISOLINE_CPU_FEATURE_CAP} "avx512f")
execute_process(COMMAND ${emulator} "${TEST_BINARY}" "CpuFeatureCap.sse41FromThisProcessEnvironment"
                OUTPUT_VARIABLE output ERROR_VARIABLE output RESULT_VARIABLE result)
if(result EQUAL 0)
    message(FATAL_ERROR "ISOLINE_CPU_FEATURE_CAP=avx512f was not refused: the case exited 0\n${output}")
endif()
if(NOT output MATCHES "ISOLINE_CPU_FEATURE_CAP=avx512f names no CPU feature cap; the caps are baseline, ssse3, sse4\\.1, sse4\\.2, avx2, avx512, avx512-full")
    message(FATAL_ERROR "the refusal did not name the caps (exit ${result}):\n${output}")
endif()
message(STATUS "ISOLINE_CPU_FEATURE_CAP=avx512f refused by name (exit ${result})")
