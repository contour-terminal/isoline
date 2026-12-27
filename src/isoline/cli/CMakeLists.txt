# SPDX-License-Identifier: Apache-2.0

# The isoline command-line tool, isoline::cli: its verbs as a library, which the tests drive over an
# in-memory file system, and the executable around them. It builds on the text format and core-cpp's
# command-line scaffold, neither of which an embedder of isoline::core links.

# What the executable asks of the host at startup that differs by platform (the mode of a new file,
# binary standard streams): one file per platform, chosen here rather than by #ifdef, and linked into
# the executable and the tests only, never into isoline_cli, since reading the umask changes
# process-global state.
if(WIN32)
    set(isolineCliHost HostWindows.cpp)
    # The entry point, the executable's alone: wmain(), which takes the command line in UTF-16.
    set(isolineCliEntry EntryWindows.cpp)
    # The transport over the standard handles, which the library holds: it changes nothing of the process.
    set(isolineCliHandleStream HandleStreamWindows.cpp)
else()
    set(isolineCliHost HostPosix.cpp)
    set(isolineCliEntry EntryPosix.cpp)
    set(isolineCliHandleStream HandleStreamPosix.cpp)
endif()

# Which operating system's user directories (UserDirectories.hpp) the tool uses: every table is in the
# header, so that each is tested on every host; this chooses the host's.
if(WIN32)
    set(isolineCliUserDirectoryRows UserDirectoryRowsWindows.cpp)
elseif(APPLE)
    set(isolineCliUserDirectoryRows UserDirectoryRowsDarwin.cpp)
else()
    set(isolineCliUserDirectoryRows UserDirectoryRowsPosix.cpp)
endif()

add_library(isoline_cli STATIC)
add_library(isoline::cli ALIAS isoline_cli)
target_sources(isoline_cli
    PRIVATE
        AotVerb.cpp
        ComponentRun.cpp
        ComponentSupport.cpp
        DebugLauncher.cpp
        DebugLog.cpp
        DebugStreams.cpp
        DebugVerb.cpp
        EngineChoice.cpp
        FaultHandlerProvider.cpp
        FileAccess.cpp
        GrantOptions.cpp
        GuestDrive.cpp
        ${isolineCliHandleStream}
        IsolineApp.cpp
        LaunchArguments.cpp
        ModuleRun.cpp
        NetworkOptions.cpp
        Reference.cpp
        RunFailures.cpp
        RequestWatchdog.cpp
        RunVerb.cpp
        ServeBounds.cpp
        ServeLifecycle.cpp
        ServeVerb.cpp
        ServerThreads.cpp
        ToolCache.cpp
        ToolRuntime.cpp
        UserDirectories.cpp
        ${isolineCliUserDirectoryRows}
        ValueText.cpp
        VerbArguments.cpp
        VerbSupport.cpp
        Verbs.cpp
    PUBLIC FILE_SET HEADERS
        BASE_DIRS "${PROJECT_SOURCE_DIR}/src"
        FILES
            ComponentFeatures.hpp
            ComponentRun.hpp
            ComponentSupport.hpp
            DebugLauncher.hpp
            DebugLog.hpp
            DebugStreams.hpp
            EngineChoice.hpp
            FaultHandlerProvider.hpp
            FeatureChoices.hpp
            FileAccess.hpp
            GrantOptions.hpp
            GuestDrive.hpp
            HandleStream.hpp
            IsolineApp.hpp
            LaunchArguments.hpp
            ModuleRun.hpp
            Reactor.hpp
            NetworkOptions.hpp
            Reference.hpp
            RequestWatchdog.hpp
            RunFailures.hpp
            ServeBounds.hpp
            ServeLifecycle.hpp
            ServerThreads.hpp
            ToolCache.hpp
            ToolEnvironment.hpp
            ToolRuntime.hpp
            UserDirectories.hpp
            ValueText.hpp
            VerbArguments.hpp
            VerbSupport.hpp
            Verbs.hpp)
# The verbs are coroutines (D13): they read through core::fs, and the tool runs them on a core::net loop; the
# per-user key and cache they open are isoline::cache's (ToolCache.hpp); `run` serves a component with the WASI host
# (isoline::wasi, ComponentRun.hpp). The debug server's transport implements isoline::dap's byte stream (HandleStream.hpp).
target_link_libraries(isoline_cli PUBLIC isoline::dap isoline::text isoline::component_text isoline::cache isoline::wasi isoline::wasi_http core::cli core::platform core::async core::fs core::net core::http)
isoline_apply_target_policy(isoline_cli)

# The tool's reference for docs/cli.md, from its own rows (Reference.hpp): scripts/generated-blocks.txt runs it for
# the page's cli-verbs and cli-options blocks. Built with the tool, never installed.
add_executable(isoline_cli_reference ReferenceMain.cpp)
target_link_libraries(isoline_cli_reference PRIVATE isoline::cli)
isoline_apply_target_policy(isoline_cli_reference)

add_executable(isoline main.cpp ${isolineCliEntry} ${isolineCliHost})
target_link_libraries(isoline PRIVATE isoline::cli)
isoline_apply_target_policy(isoline)
# A Mach-O executable exports every global symbol, and dyld coalesces each exported weak definition (every C++
# inline function and template instantiation) across all loaded images at every launch: 2,119 binds in a release
# build, about 9 ms of every start of the tool, spent before main(). So the tool exports main alone, and the
# isoline-exports-main-only test holds it to exported-symbols.txt.
# The invariant this rests on: no definition in the executable may be one another image must bind to, which is
# more than the tool looking no symbol up in itself (no dlsym). A replaced global operator new or delete, or a
# sanitizer hook such as __asan_default_options, is such a definition; hidden, the other images keep binding to
# the default, silently. Defining one here means adding it to exported-symbols.txt and to this option.
# __mh_execute_header, the linker-defined Mach-O header symbol, is exported by name too: ld64 (Xcode 16) keeps it
# exported under an export list, ld-prime (Xcode 26) honours the list strictly and drops it, so naming it makes both
# produce the same export set, the one exported-symbols.txt holds. It binds nothing weak, so it costs no launch time.
if(ISOLINE_C_OBJECT_FORMAT STREQUAL "macho")
    isoline_apply_build_options(isoline LINK "-Wl,-exported_symbol,_main" "-Wl,-exported_symbol,__mh_execute_header")
endif()
# The tool's own tests run it as a process, so its main() and entry points are reached through it alone.
isoline_coverage_binary(isoline)

if(ISOLINE_TESTING)
    # Every *_test.cpp in this directory is one translation unit of the tool's test binary, and on POSIX
    # those of posix/ too, which use what only POSIX systems have: file modes, the umask, /dev/null, and
    # /dev/full where the host has it (Linux; not macOS, where its case is skipped).
    file(GLOB isolineCliTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp")
    if(UNIX)
        file(GLOB isolineCliPosixTestSources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/posix/*_test.cpp")
        list(APPEND isolineCliTestSources ${isolineCliPosixTestSources})
    endif()
    # The platform's half of runtime/testing/SmallStackThread.hpp, selected as the unit tests select it: `run`
    # is tested on a thread of a small stack.
    if(WIN32)
        set(isolineCliSmallStackThread "${PROJECT_SOURCE_DIR}/src/isoline/runtime/testing/SmallStackThreadWindows.cpp")
        set(isolineCliClientChannel testing/ClientChannelWindows.cpp)
    else()
        set(isolineCliSmallStackThread "${PROJECT_SOURCE_DIR}/src/isoline/runtime/testing/SmallStackThreadPosix.cpp")
        set(isolineCliClientChannel testing/ClientChannelPosix.cpp)
    endif()
    add_executable(isoline_cli_test ${isolineCliTestSources} ${isolineCliHost} ${isolineCliClientChannel}
                   testing/DebugClient.cpp "${PROJECT_SOURCE_DIR}/src/isoline/dap/testing/MemoryStream.cpp"
                   "${isolineCliSmallStackThread}")
    # The file-system test support drives core::fs tasks on this thread, over the native file system or the
    # in-memory model; the cache's key custody is what the user directories feed (openUserDirectory).
    target_link_libraries(isoline_cli_test PRIVATE isoline::cli isoline_cache_testing isoline_file_testing core::testing
                          Catch2::Catch2WithMain)
    # Where SystemFileAccess's tests write their files, under the build tree, and the source tree, whose
    # docs/cli.md the exit status table is checked in.
    # The small thread's stack is the build's host-stack row, as isoline_test's is.
    get_property(isolineCliSmallStackBytes GLOBAL PROPERTY ISOLINE_SMALL_STACK_BYTES)
    target_compile_definitions(isoline_cli_test PRIVATE
                               ISOLINE_CLI_SCRATCH_DIR="${CMAKE_CURRENT_BINARY_DIR}/scratch"
                               ISOLINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
                               ISOLINE_SMALL_STACK_BYTES=${isolineCliSmallStackBytes})
    isoline_apply_target_policy(isoline_cli_test TEST)
    add_test(NAME isoline_cli_test COMMAND isoline_cli_test "~[guardpages]")
    set_tests_properties(isoline_cli_test PROPERTIES LABELS unit TIMEOUT 120)
    # A server's thread that nothing ends, and the end of the process under it: a process of its own.
    add_executable(isoline_cli_stuck_server testing/StuckServer.cpp)
    target_link_libraries(isoline_cli_stuck_server PRIVATE isoline::cli isoline_cache_testing isoline_file_testing
                          core::testing)
    isoline_apply_target_policy(isoline_cli_stuck_server TEST)
    string(REPLACE ";" "|" isolineCliEmulator "${CMAKE_CROSSCOMPILING_EMULATOR}")
    add_test(NAME cli-stuck-server
             COMMAND "${CMAKE_COMMAND}" "-DPROGRAM=$<TARGET_FILE:isoline_cli_stuck_server>"
                     "-DEMULATOR=${isolineCliEmulator}"
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/testing/ExpectStuckServer.cmake")
    set_tests_properties(cli-stuck-server PROPERTIES LABELS unit TIMEOUT 120)
    # The [guardpages] cases reserve guard-page memories and install the process's real fault handler, so
    # they run apart, under the memory cap and with the guardpages label (sanitizer jobs do not run guard
    # mode); where the host's backend withholds guard-page code, every case skips, a run that exits 4.
    isoline_add_capped_test(NAME isoline_cli_test_guardpages TARGET isoline_cli_test LABELS unit guardpages
                            ARGS "[guardpages]")
    set_tests_properties(isoline_cli_test_guardpages PROPERTIES SKIP_RETURN_CODE 4)
    # The tool exports main alone on Mach-O (see the link option above), so that dyld coalesces no weak definition
    # at its launch: exactly what exported-symbols.txt lists, by the C API's own export check
    # (scripts/c-api-symbols.py, as tests/c registers it for the shared library). Python and nm are required: a
    # lint that quietly goes unregistered checks nothing.
    if(ISOLINE_C_OBJECT_FORMAT STREQUAL "macho")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        find_program(ISOLINE_CLI_EXPORT_TOOL NAMES nm REQUIRED)
        add_test(NAME isoline-exports-main-only
                 COMMAND "${Python3_EXECUTABLE}" -I "${PROJECT_SOURCE_DIR}/scripts/c-api-symbols.py" exports
                         --format macho --tool "${ISOLINE_CLI_EXPORT_TOOL}"
                         --list "${CMAKE_CURRENT_SOURCE_DIR}/exported-symbols.txt" "$<TARGET_FILE:isoline>")
        set_tests_properties(isoline-exports-main-only PROPERTIES LABELS lint)
    endif()
endif()
