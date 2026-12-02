// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/Random.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/log/LogSink.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <iostream>

#include <isoline/cli/Entry.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/Host.hpp>
#include <isoline/cli/IsolineApp.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/text/TextLimits.hpp>

// The isoline tool's composition root: the process's environment, executors, file systems and standard
// streams.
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
} // namespace

int runTool(int argc, char const* argv[])
{
    useBinaryStandardStreams();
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
    auto files = SystemFileAccess { fileSystem, **descriptors, streams, defaultNewFileMode() };
    auto app = IsolineApp {
        environment, files,    IsolineApp::Streams { .output = std::cout, .diagnostics = std::cerr },
        runtime,     cpuProbe, isoline::text::TextLimits {},
        Verbs
    };
    return app.run(argc, argv);
}

} // namespace isoline::cli
