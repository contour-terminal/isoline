// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/Random.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/log/LogSink.hpp>
#include <core/net/TerminationRequests.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/Types.hpp>

#include <filesystem>
#include <iostream>
#include <optional>
#include <system_error>

#include <isoline/cli/Entry.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/HandleStream.hpp>
#include <isoline/cli/Host.hpp>
#include <isoline/cli/IsolineApp.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/text/TextLimits.hpp>

// The isoline tool's composition root: the process's environment, executors, file systems, standard
// streams, and the collaborators every verb reaches the host through (ToolEnvironment).
// The platform's entry point (EntryPosix.cpp, EntryWindows.cpp) hands it the command line in UTF-8.
namespace isoline::cli
{

namespace
{
    /// Reports that the host's file system could not be made: on Windows, where the process token cannot be
    /// read (OpenProcessToken, GetTokenInformation).
    /// @param error Why.
    /// @return ToolFailure's value.
    // uncovered-begin(no-native-file-system)
    int noNativeFileSystem(core::fs::FsError const& error)
    {
        std::cerr << "isoline: error: no native file system: " << error.toString() << '\n';
        return static_cast<int>(ExitCode::ToolFailure);
    }
    // uncovered-end(no-native-file-system)

    /// The process's working directory, read without throwing: a removed one is no reason for any command to
    /// fail, only for a relative `--cache-dir` to be refused.
    /// @return The directory; none if it cannot be read.
    std::optional<std::filesystem::path> workingDirectoryOf()
    {
        auto error = std::error_code {};
        auto directory = std::filesystem::current_path(error);
        if (error)
            // uncovered-begin(working-directory-gone)
            return std::nullopt;
        // uncovered-end(working-directory-gone)
        return directory;
    }

    /// Builds the tool's world and runs the command line in it.
    /// @param argc The argument count.
    /// @param argv The arguments.
    /// @return The process's exit status.
    int runToolIn(int argc, char const* argv[])
    {
        useBinaryStandardStreams();
        ignoreBrokenPipeSignal();
        auto const environment = core::LiveEnvironment {};
        // Declared first, so destroyed last: the descriptor file system's closes are queued on its blocking
        // executor, which is drained before its loop goes.
        auto runtime = ToolRuntime {};
        auto const clock = core::platform::SystemWallClock {};
        auto descriptors = core::fs::makeNativeDescriptorFileSystem(
            runtime.home(), runtime.blocking(), clock, core::systemRandom());
        if (!descriptors)
            return noNativeFileSystem(descriptors.error()); // uncovered(no-native-file-system)
        auto const fileSystem = core::platform::NativeFileSystem {};
        auto const streams = StandardStreams {
            .input = std::cin,
            .output = std::cout,
            .outputDevice = core::log::isStdOutTerminal() ? OutputDevice::Terminal : OutputDevice::Other,
        };
        auto const cpuProbe = execution::HostCpuFeatureProbe {};
        auto const pageSizeProbe = execution::HostPageSizeProbe {};
        // Installs nothing until a verb asks for the handler: `compile` and `disassemble` leave the process's
        // signal dispositions alone.
        auto faultHandlers =
            FaultHandlerProvider { execution::FaultHandlerConfig {}, platform::systemFaultInterception() };
        auto tool = ToolEnvironment { .fileSystem = **descriptors,
                                      .random = core::systemRandom(),
                                      .clock = clock,
                                      .cpuProbe = cpuProbe,
                                      .pageSizeProbe = pageSizeProbe,
                                      .faultHandlers = faultHandlers,
                                      .alternateStack = platform::makeSystemAlternateStack(),
                                      .directories = userDirectories(environment),
                                      .workingDirectory = workingDirectoryOf(),
                                      .loop = &runtime.loop(),
                                      .processEnvironment = &environment,
                                      .platformFileSystem = &fileSystem,
                                      .terminationRequests = &core::net::makeTerminationRequests,
                                      .debugClient = [] {
                                          return makeHandleStream(
                                              StreamHandles { .input = core::platform::standardInput(),
                                                              .output = core::platform::standardOutput() });
                                      } };
        auto files = SystemFileAccess { fileSystem, **descriptors, streams, defaultNewFileMode() };
        auto app = IsolineApp {
            environment, files, IsolineApp::Streams { .output = std::cout, .diagnostics = std::cerr },
            runtime,     tool,  isoline::text::TextLimits {},
            Verbs
        };
        return app.run(argc, argv);
    }
} // namespace

int runTool(int argc, char const* argv[])
{
    // What the world's construction throws (the event loop's descriptors, the blocking executor's thread, an
    // allocation) is an internal error of the exit band, not std::terminate's SIGABRT, which is 134: the
    // status a trapped guest will have (P14a).
    try
    {
        return runToolIn(argc, argv);
    }
    catch (...)
    {
        // uncovered-begin(world-construction-throws)
        auto const failure = failureOfCurrentException("isoline");
        std::cerr << failure.message << '\n';
        return static_cast<int>(exitCodeOf(failure.refusal));
    }
    // uncovered-end(world-construction-throws)
}

} // namespace isoline::cli
