// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/Random.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/TerminationRequests.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/FileSystem.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>

#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/dap/ByteStream.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/AlternateStack.hpp>

// What the tool's verbs reach the host through, beside their files and streams.
namespace isoline::cli
{

/// What starts receiving the operator's requests to end the process (`serve`, P14b D1):
/// core::net::makeTerminationRequests in the tool, a double in a test.
using TerminationRequestsFactory =
    std::function<std::expected<std::unique_ptr<core::net::ITerminationRequests>,
                                core::net::TerminationSetupError>(core::net::EventLoop& loop)>;

/// The host's collaborators a verb runs with, every one borrowed from the composition root (main.cpp) and
/// outliving the verbs: the file system the per-user key and cache are opened on (openToolKey(),
/// openToolCache()), the randomness and the time they are made with, the probes an engine is configured
/// from, the process's guest-fault handler, and the alternate signal stack its threads are prepared with.
struct ToolEnvironment
{
    core::fs::IDescriptorFileSystem& fileSystem;    ///< Where the key and the cache are opened.
    core::IRandom& random;                          ///< What a new key and temporaries are drawn from.
    core::platform::IWallClock const& clock;        ///< What files' times are set and judged by.
    execution::ICpuFeatureProbe const& cpuProbe;    ///< The CPU features compiled code may use.
    execution::IPageSizeProbe const& pageSizeProbe; ///< The page size guard pages are laid out in.
    api::IFaultHandlerProvider& faultHandlers;      ///< The process's guest-fault handler.
    /// The alternate signal stack of the thread that calls guest code (Engine::prepareThread() installs one
    /// in guard mode), shared with every engine the verbs configure (EngineConfig::alternateStack).
    std::shared_ptr<platform::IAlternateStack> alternateStack;
    std::optional<UserDirectories> directories; ///< Where the key and cache lie; none if unknown.
    /// What a relative `--cache-dir` is resolved against: the process's working directory, read once by the
    /// composition root without throwing. None (it was removed, or is unreadable): a relative `--cache-dir`
    /// is refused, nothing else needs it.
    std::optional<std::filesystem::path> workingDirectory;
    /// The loop the verbs' tasks run on, where `run` drives a component's store and its WASI host (P14a);
    /// none where no verb runs a component (a test's environment): `run` then refuses one as an internal
    /// error.
    core::net::EventLoop* loop = nullptr;
    /// The process's environment, which `--env NAME` reads a value from (P14a); none: no value is read.
    ::core::Environment const* processEnvironment = nullptr;
    /// The file system a component's TLS trust is read from (`--tls-trust`, P14b D8); none: a component gets
    /// no TLS context, and its `https` requests fail.
    core::platform::FileSystem const* platformFileSystem = nullptr;
    /// Starts receiving termination requests (`serve`, P14b D1); none: `serve` refuses to start.
    TerminationRequestsFactory terminationRequests {};
    /// What wasi:random/insecure draws from in `serve`; none: the host's randomness.
    core::IRandom* insecureRandom = nullptr;
    /// What `serve` reads its requests' deadlines against, on any thread; none: the steady clock.
    core::platform::IClock const* deadlineClock = nullptr;
    /// Makes the stream to the client that started `debug`, once; none: `debug` refuses to start.
    std::function<std::unique_ptr<dap::IByteStream>()> debugClient {};
};

} // namespace isoline::cli
