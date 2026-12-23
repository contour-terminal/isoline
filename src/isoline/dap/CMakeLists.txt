# SPDX-License-Identifier: Apache-2.0

# The server of the Debug Adapter Protocol, isoline::dap: a library of its own on isoline::core and isoline::json,
# which never link it. It knows nothing of files, processes, WASI or the command line, and makes no thread.
add_library(isoline_dap STATIC)
add_library(isoline::dap ALIAS isoline_dap)
target_sources(isoline_dap
    PRIVATE
        ByteStream.cpp
        # Not installed: what the session is made of.
        detail/Events.cpp
        detail/Events.hpp
        detail/Gate.cpp
        detail/Gate.hpp
        detail/Output.cpp
        detail/Output.hpp
        detail/Reading.cpp
        detail/Reading.hpp
        detail/Requests.cpp
        detail/Requests.hpp
        detail/SessionLogic.cpp
        detail/SessionLogic.hpp
        detail/StopFilter.hpp
        Framing.cpp
        Protocol.hpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            ByteStream.hpp
            Debuggee.hpp
            Framing.hpp
            Limits.hpp
            SessionEnd.hpp
            WaitClock.hpp)
target_link_libraries(isoline_dap PUBLIC isoline::core isoline::json)
isoline_apply_target_policy(isoline_dap)
# After the policy, as isoline_core: its checks are spelled through the contracts seam too.
isoline_apply_language_features(isoline_dap)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the server's test binary.
    file(GLOB isolineDapTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    add_executable(isoline_dap_test ${isolineDapTestSources} testing/MemoryStream.cpp
                   testing/World.cpp)
    # core::testing_dialogs sends a Windows CRT assert or abort to stderr instead of a modal dialog, which
    # would hold the run until its timeout.
    target_link_libraries(isoline_dap_test PRIVATE isoline::dap Catch2::Catch2WithMain core::testing_dialogs)
    isoline_apply_target_policy(isoline_dap_test TEST)
    add_test(NAME isoline_dap_test COMMAND isoline_dap_test)
    set_tests_properties(isoline_dap_test PROPERTIES LABELS unit TIMEOUT 300)
endif()
