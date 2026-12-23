# SPDX-License-Identifier: Apache-2.0

# The debug server (isoline::dap): the state model of the hand-over between its threads, and that it finds the faults
# it once found. The code's own walk of the same rules is isoline_dap_test's, dap.GateWalk.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME dap-gate-model
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/gate_model_test.py")
    set_tests_properties(dap-gate-model PROPERTIES LABELS lint TIMEOUT 300)
endif()
