// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <optional>

#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/testing/FakeAlternateStack.hpp>
#include <isoline/platform/testing/FakeFaultInterception.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

namespace isoline::cli::testing
{

/// A CPU probe that reports one fixed set of features.
class FixedCpuFeatureProbe final: public execution::ICpuFeatureProbe
{
  public:
    /// @param features What the probe reports.
    explicit FixedCpuFeatureProbe(compiler::machine::CpuFeatures features) noexcept: _features { features } {}

    /// @return The features it was made with.
    [[nodiscard]] compiler::machine::CpuFeatures features() const noexcept override { return _features; }

  private:
    compiler::machine::CpuFeatures _features; ///< What it reports.
};

/// A ToolEnvironment over the in-memory file system, a counting random source, the model's clock, a CPU
/// probe that reports fixed features (the host's unless a case gives some), the host's page size, and a
/// fault-handler provider whose interception intercepts nothing, and a fake alternate signal stack.
struct ToolEnvironmentFixture
{
    /// A fixture whose CPU probe reports @p cpuFeatures.
    /// @param cpuFeatures The features compiled code may use; the host's by default.
    explicit ToolEnvironmentFixture(
        compiler::machine::CpuFeatures cpuFeatures = execution::HostCpuFeatureProbe {}.features()) noexcept:
        cpuProbe { cpuFeatures }
    {
    }

    isoline::testing::MemoryFileSystemFixture files {};       ///< The file system and its executors.
    cache::testing::CountingRandom random { 1 };              ///< What keys and temporaries draw.
    FixedCpuFeatureProbe cpuProbe;                            ///< The CPU features compiled code may use.
    execution::HostPageSizeProbe pageSizeProbe {};            ///< The host's page size.
    platform::testing::FakeFaultInterception interception {}; ///< Counts installs; intercepts nothing.
    FaultHandlerProvider faultHandlers { execution::FaultHandlerConfig {}, interception }; ///< Never asked.
    /// The alternate signal stack of no thread: records what a prepared thread installs.
    std::shared_ptr<platform::testing::FakeAlternateStack> alternateStack =
        std::make_shared<platform::testing::FakeAlternateStack>();
    /// The environment, with no user directories and no working directory until a case gives some.
    ToolEnvironment environment { .fileSystem = files.model(),
                                  .random = random,
                                  .clock = files.clock(),
                                  .cpuProbe = cpuProbe,
                                  .pageSizeProbe = pageSizeProbe,
                                  .faultHandlers = faultHandlers,
                                  .alternateStack = alternateStack,
                                  .directories = std::nullopt,
                                  .workingDirectory = std::nullopt };
};

} // namespace isoline::cli::testing
