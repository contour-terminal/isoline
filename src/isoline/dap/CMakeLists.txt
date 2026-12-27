# SPDX-License-Identifier: Apache-2.0

# The server of the Debug Adapter Protocol, isoline::dap: a library of its own on isoline::core, isoline::symbols,
# isoline::text and isoline::json, which never link it. It knows nothing of files, processes, WASI or the command line, and makes no thread.
add_library(isoline_dap STATIC)
add_library(isoline::dap ALIAS isoline_dap)
target_sources(isoline_dap
    PRIVATE
        Address.cpp
        ByteStream.cpp
        # Not installed: what the session is made of.
        detail/BreakpointRequests.cpp
        detail/BreakpointRequests.hpp
        detail/Breakpoints.cpp
        detail/Breakpoints.hpp
        detail/ClientFiles.cpp
        detail/ClientFiles.hpp
        detail/ClientPositions.hpp
        detail/Console.cpp
        detail/Console.hpp
        detail/Disassembly.cpp
        detail/Disassembly.hpp
        detail/EngineHandlers.cpp
        detail/EngineHandlers.hpp
        detail/Events.cpp
        detail/Events.hpp
        detail/FrameNames.cpp
        detail/FrameNames.hpp
        detail/Gate.cpp
        detail/Gate.hpp
        detail/HitCondition.cpp
        detail/HitCondition.hpp
        detail/HitFrame.cpp
        detail/HitFrame.hpp
        detail/LogMessage.cpp
        detail/LogMessage.hpp
        detail/Memories.cpp
        detail/Memories.hpp
        detail/ModuleView.hpp
        detail/Naming.cpp
        detail/Naming.hpp
        detail/Output.cpp
        detail/Output.hpp
        detail/Reading.cpp
        detail/Reading.hpp
        detail/References.cpp
        detail/References.hpp
        detail/Requests.cpp
        detail/Requests.hpp
        detail/SessionLogic.cpp
        detail/SessionLogic.hpp
        detail/ShownName.cpp
        detail/ShownName.hpp
        detail/StopFilter.hpp
        detail/StoppedException.cpp
        detail/StoppedException.hpp
        detail/Variables.cpp
        detail/Variables.hpp
        Framing.cpp
        Protocol.hpp
        Session.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            Address.hpp
            ByteStream.hpp
            # For launchers that run components, which link isoline::component.
            ComponentThreads.hpp
            Debuggee.hpp
            Framing.hpp
            Limits.hpp
            Session.hpp
            SessionEnd.hpp
            WaitClock.hpp)
target_link_libraries(isoline_dap PUBLIC isoline::core isoline::dwarf isoline::json isoline::symbols isoline::text)
isoline_apply_target_policy(isoline_dap)
# After the policy, as isoline_core: its checks are spelled through the contracts seam too.
isoline_apply_language_features(isoline_dap)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the server's test binary.
    file(GLOB isolineDapTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_dap_test ${isolineDapTestSources} testing/BreakpointsRequest.cpp testing/Editor.cpp testing/MemoryStream.cpp
                   testing/Programs.cpp testing/World.cpp
                   # The debug guests, and the walks through them.
                   "${PROJECT_SOURCE_DIR}/src/isoline/dwarf/testing/DebugGuest.cpp"
                   "${PROJECT_SOURCE_DIR}/src/isoline/symbols/testing/LiveGuest.cpp"
                   "${PROJECT_SOURCE_DIR}/src/isoline/symbols/testing/SourceComments.cpp"
                   "${PROJECT_SOURCE_DIR}/src/isoline/symbols/testing/SourceText.cpp"
                   "${PROJECT_SOURCE_DIR}/src/isoline/symbols/testing/TestModule.cpp"
                   "${PROJECT_SOURCE_DIR}/src/isoline/symbols/testing/Walks.cpp")
    # core::testing_dialogs sends a Windows CRT assert or abort to stderr instead of a modal dialog, which
    # would hold the run until its timeout. The guests of testing/Programs.cpp are core modules and components in the
    # text formats, and a program of the wasi-sdk with the WASI host over in-memory services.
    target_link_libraries(isoline_dap_test PRIVATE isoline::dap isoline::text isoline::component
                          isoline::component_text isoline::wasi isoline_file_testing core::net core::testing
                          core::testing_dialogs Catch2::Catch2WithMain)
    # Where tests/debug-components/ is.
    target_compile_definitions(isoline_dap_test PRIVATE ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    isoline_apply_target_policy(isoline_dap_test TEST)
    add_test(NAME isoline_dap_test COMMAND isoline_dap_test)
    set_tests_properties(isoline_dap_test PROPERTIES LABELS unit TIMEOUT 300)
endif()
