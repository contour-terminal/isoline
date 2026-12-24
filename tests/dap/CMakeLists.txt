# SPDX-License-Identifier: Apache-2.0

# The debug server (isoline::dap): the state model of the hand-over between its threads, and that it finds the faults
# it once found. The code's own walk of the same rules is isoline_dap_test's, dap.GateWalk.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME dap-gate-model
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/gate_model_test.py")
    set_tests_properties(dap-gate-model PROPERTIES LABELS lint TIMEOUT 300)
endif()

# The server from outside: a client that shares no code with it starts the built `isoline debug` over two pipes,
# debugs a committed core module and a committed wasip3 component, and expects the process to end by itself.
if(Python3_Interpreter_FOUND AND TARGET isoline)
    set(isolineDapEmulator "")
    foreach(word IN LISTS CMAKE_CROSSCOMPILING_EMULATOR)
        list(APPEND isolineDapEmulator "--emulator=${word}")
    endforeach()
    add_test(NAME dap-end-to-end
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/client.py"
                     --isoline "$<TARGET_FILE:isoline>" --source-root "${PROJECT_SOURCE_DIR}" ${isolineDapEmulator})
    # A sanitizer and an emulator make a launch slow; each wait has its own, much shorter bound.
    set_tests_properties(dap-end-to-end PROPERTIES LABELS e2e TIMEOUT 600)
endif()
