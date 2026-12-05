// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

namespace isoline::cli::testing
{

/// A ToolEnvironment over the in-memory file system, a counting random source, the model's clock, the
/// host's probes, and a fault-handler provider whose interception intercepts nothing.
struct ToolEnvironmentFixture
{
    isoline::testing::MemoryFileSystemFixture files {};       ///< The file system and its executors.
    cache::testing::CountingRandom random { 1 };              ///< What keys and temporaries draw.
    execution::HostCpuFeatureProbe cpuProbe {};               ///< The host's CPU features.
    execution::HostPageSizeProbe pageSizeProbe {};            ///< The host's page size.
    platform::testing::FakeFaultInterception interception {}; ///< Counts installs; intercepts nothing.
    FaultHandlerProvider faultHandlers { execution::FaultHandlerConfig {}, interception }; ///< Never asked.
    /// The environment, with no user directories and no working directory until a case gives some.
    ToolEnvironment environment { .fileSystem = files.model(),
                                  .random = random,
                                  .clock = files.clock(),
                                  .cpuProbe = cpuProbe,
                                  .pageSizeProbe = pageSizeProbe,
                                  .faultHandlers = faultHandlers,
                                  .directories = std::nullopt,
                                  .workingDirectory = std::nullopt };
};

} // namespace isoline::cli::testing
