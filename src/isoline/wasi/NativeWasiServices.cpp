// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/NativeWasiServices.hpp>

#include <core/Random.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/net/ExecutorAddressResolver.hpp>
#include <core/net/SocketAddress.hpp>
#include <core/platform/Types.hpp>

#include <utility>

namespace isoline::wasi
{

namespace
{
    /// The one wall clock of the process's native services.
    [[nodiscard]] core::platform::IWallClock const& systemWallClock() noexcept
    {
        static auto const clock = core::platform::SystemWallClock {};
        return clock;
    }

    [[nodiscard]] Terminal terminalOf(core::platform::NativeHandle handle) noexcept
    {
        return core::platform::isTerminal(handle) ? Terminal::Present : Terminal::Absent;
    }

    /// Which of the process's standard @p handles are terminals.
    [[nodiscard]] TerminalPresence terminalsOf(core::net::StandardStreamHandles const& handles) noexcept
    {
        return TerminalPresence { .input = terminalOf(handles.input),
                                  .output = terminalOf(handles.output),
                                  .error = terminalOf(handles.error) };
    }

    /// The network seams over @p loop and @p blocking (P14b D3): the system resolver bounds its blocking jobs
    /// by the same count the gate bounds lookups by, so that a cancelled lookup whose getaddrinfo still runs
    /// is counted until it returns.
    [[nodiscard]] NativeNetwork nativeNetworkOf(core::net::EventLoop& loop,
                                                core::async::IExecutor& blocking,
                                                NativeNetworkOptions network)
    {
        auto made = NativeNetwork {};
        made.system = std::make_unique<core::net::ExecutorAddressResolver>(
            blocking,
            std::make_shared<core::net::SystemAddressResolver>(),
            core::net::ExecutorResolverOptions { .maxInFlight = network.maxInFlightLookups });
        made.lookupGate = std::make_unique<policy::LookupGate>(network.maxInFlightLookups);
        made.resolver = policy::makePolicedResolver(*made.system, network.policy, *made.lookupGate);
        made.sockets = policy::makePolicedSocketFactory(loop, std::move(network.policy));
        return made;
    }
} // namespace

NativeWasiServices::NativeWasiServices(core::net::EventLoop& loop,
                                       core::async::IExecutor& blocking,
                                       std::unique_ptr<core::fs::IDescriptorFileSystem> fileSystem,
                                       core::net::StandardStreams streams,
                                       TerminalPresence terminals,
                                       NativeNetworkOptions network):
    _loop { &loop },
    _blocking { &blocking },
    _ownedFileSystem { std::move(fileSystem) },
    _fileSystem { _ownedFileSystem.get() },
    _streams { std::move(streams) },
    _terminals { terminals },
    _network { nativeNetworkOf(loop, blocking, std::move(network)) }
{
}

NativeWasiServices::NativeWasiServices(core::net::EventLoop& loop,
                                       core::async::IExecutor& blocking,
                                       core::fs::IDescriptorFileSystem& fileSystem,
                                       core::net::StandardStreams streams,
                                       TerminalPresence terminals,
                                       NativeNetworkOptions network):
    _loop { &loop },
    _blocking { &blocking },
    _ownedFileSystem { nullptr },
    _fileSystem { &fileSystem },
    _streams { std::move(streams) },
    _terminals { terminals },
    _network { nativeNetworkOf(loop, blocking, std::move(network)) }
{
}

WasiServices NativeWasiServices::services(ICallRecorder* recorder) noexcept
{
    return WasiServices { .loop = *_loop,
                          .blocking = *_blocking,
                          .fileSystem = *_fileSystem,
                          .pathPolicy = core::fs::nativePathPolicy(),
                          .random = core::systemRandom(),
                          .insecureRandom = core::systemRandom(),
                          .wallClock = systemWallClock(),
                          .standardInput = *_streams.input,
                          .standardOutput = *_streams.output,
                          .standardError = *_streams.error,
                          .resolver = *_network.resolver,
                          .sockets = *_network.sockets,
                          .terminals = _terminals,
                          .recorder = recorder };
}

std::expected<std::unique_ptr<NativeWasiServices>, WasiSetupError> makeNativeWasiServices(
    core::net::EventLoop& loop, core::async::IExecutor& blocking, NativeNetworkOptions network)
{
    auto const handles = core::net::processStandardHandles();
    return makeNativeWasiServices(loop,
                                  blocking,
                                  core::net::openStandardStreams(loop, blocking, handles),
                                  terminalsOf(handles),
                                  std::move(network));
}

std::expected<std::unique_ptr<NativeWasiServices>, WasiSetupError> makeNativeWasiServices(
    core::net::EventLoop& loop,
    core::async::IExecutor& blocking,
    core::net::StandardStreams streams,
    TerminalPresence terminals,
    NativeNetworkOptions network)
{
    auto fileSystem =
        core::fs::makeNativeDescriptorFileSystem(loop, blocking, systemWallClock(), core::systemRandom());
    if (!fileSystem)
        // uncovered-begin(no-native-file-system)
        return std::unexpected { WasiSetupError { .failure = WasiSetupFailure::FileSystemFailed,
                                                  .subject = fileSystem.error().toString(),
                                                  .cause = fileSystem.error() } };
    // uncovered-end(no-native-file-system)
    return std::make_unique<NativeWasiServices>(
        loop, blocking, std::move(*fileSystem), std::move(streams), terminals, std::move(network));
}

std::unique_ptr<NativeWasiServices> makeNativeWasiServices(core::net::EventLoop& loop,
                                                           core::async::IExecutor& blocking,
                                                           core::fs::IDescriptorFileSystem& fileSystem,
                                                           NativeNetworkOptions network)
{
    auto const handles = core::net::processStandardHandles();
    return std::make_unique<NativeWasiServices>(loop,
                                                blocking,
                                                fileSystem,
                                                core::net::openStandardStreams(loop, blocking, handles),
                                                terminalsOf(handles),
                                                std::move(network));
}

} // namespace isoline::wasi
