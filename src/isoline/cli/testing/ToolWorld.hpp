// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/fs/testing/InMemoryDescriptorFileSystem.hpp>

#include <filesystem>
#include <optional>
#include <sstream>
#include <string>

#include <isoline/cli/FeatureChoices.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>

namespace isoline::cli::testing
{

/// The tool's world on a real loop: a user with a home in an in-memory file system, and what was printed.
struct ToolWorld
{
    ToolRuntime runtime {};
    ToolEnvironmentFixture tool {};
    core::fs::testing::InMemoryDescriptorFileSystem fileSystem { runtime.home(),
                                                                 runtime.blocking(),
                                                                 tool.files.clock() };
    MemoryFiles files {};
    std::ostringstream output {};
    std::ostringstream diagnostics {};
    ToolEnvironment environment { .fileSystem = fileSystem,
                                  .random = tool.random,
                                  .clock = tool.files.clock(),
                                  .cpuProbe = tool.cpuProbe,
                                  .pageSizeProbe = tool.pageSizeProbe,
                                  .faultHandlers = tool.faultHandlers,
                                  .alternateStack = tool.alternateStack,
                                  .directories = directories(),
                                  .workingDirectory = std::nullopt,
                                  .loop = &runtime.loop() };

    ToolWorld() { fileSystem.addDirectory(root() + "home/user"); }

    /// @return The model's root in a path, which it spells without its leading slash.
    [[nodiscard]] static std::string root()
    {
        return std::filesystem::path { "/" }.is_absolute() ? std::string {} : std::string { "C:/" };
    }

    /// @return Where the user's key and cache lie.
    [[nodiscard]] static UserDirectories directories()
    {
        auto const home = root().empty() ? std::string { "/home/user" } : root() + "home/user";
        return UserDirectories { .keyBase = std::filesystem::path { home + "/.config" },
                                 .keyPath = { "isoline" },
                                 .cacheBase = std::filesystem::path { home + "/.cache" },
                                 .cachePath = { "isoline" } };
    }

    /// @return The home directory of its user, as a path of the host.
    [[nodiscard]] static std::string home()
    {
        return root().empty() ? std::string { "/home/user" } : root() + "home/user";
    }

    /// @return The context a verb runs with.
    [[nodiscard]] VerbContext context()
    {
        return VerbContext { .files = files,
                             .output = output,
                             .diagnostics = diagnostics,
                             .environment = environment,
                             .features = FeatureChoice::All,
                             .limits = {},
                             .objects = {} };
    }
};

} // namespace isoline::cli::testing
