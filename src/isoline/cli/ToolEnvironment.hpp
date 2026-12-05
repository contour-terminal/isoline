// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Random.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/platform/Clock.hpp>

#include <filesystem>
#include <optional>

#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>

// What the tool's verbs reach the host through, beside their files and streams.
namespace isoline::cli
{

/// The host's collaborators a verb runs with, every one borrowed from the composition root (main.cpp) and
/// outliving the verbs: the file system the per-user key and cache are opened on (openToolKey(),
/// openToolCache()), the randomness and the time they are made with, the probes an engine is configured
/// from, and the process's guest-fault handler.
struct ToolEnvironment
{
    core::fs::IDescriptorFileSystem& fileSystem;    ///< Where the key and the cache are opened.
    core::IRandom& random;                          ///< What a new key and temporaries are drawn from.
    core::platform::IWallClock const& clock;        ///< What files' times are set and judged by.
    execution::ICpuFeatureProbe const& cpuProbe;    ///< The CPU features compiled code may use.
    execution::IPageSizeProbe const& pageSizeProbe; ///< The page size guard pages are laid out in.
    api::IFaultHandlerProvider& faultHandlers;      ///< The process's guest-fault handler.
    std::optional<UserDirectories> directories;     ///< Where the key and cache lie; none if unknown.
    /// What a relative `--cache-dir` is resolved against: the process's working directory, read once by the
    /// composition root without throwing. None (it was removed, or is unreadable): a relative `--cache-dir`
    /// is refused, nothing else needs it.
    std::optional<std::filesystem::path> workingDirectory;
};

} // namespace isoline::cli
