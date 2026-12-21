// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/NativeWasiServices.hpp>

#include <core/Random.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/fs/PathPolicy.hpp>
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
} // namespace

NativeWasiServices::NativeWasiServices(core::net::EventLoop& loop,
                                       core::async::IExecutor& blocking,
                                       std::unique_ptr<core::fs::IDescriptorFileSystem> fileSystem,
                                       core::net::StandardStreams streams,
                                       TerminalPresence terminals) noexcept:
    _loop { &loop },
    _blocking { &blocking },
    _ownedFileSystem { std::move(fileSystem) },
    _fileSystem { _ownedFileSystem.get() },
    _streams { std::move(streams) },
    _terminals { terminals }
{
}

NativeWasiServices::NativeWasiServices(core::net::EventLoop& loop,
                                       core::async::IExecutor& blocking,
                                       core::fs::IDescriptorFileSystem& fileSystem,
                                       core::net::StandardStreams streams,
                                       TerminalPresence terminals) noexcept:
    _loop { &loop },
    _blocking { &blocking },
    _ownedFileSystem { nullptr },
    _fileSystem { &fileSystem },
    _streams { std::move(streams) },
    _terminals { terminals }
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
                          .terminals = _terminals,
                          .recorder = recorder };
}

std::expected<std::unique_ptr<NativeWasiServices>, WasiSetupError> makeNativeWasiServices(
    core::net::EventLoop& loop, core::async::IExecutor& blocking)
{
    auto fileSystem =
        core::fs::makeNativeDescriptorFileSystem(loop, blocking, systemWallClock(), core::systemRandom());
    if (!fileSystem)
        return std::unexpected { WasiSetupError { .failure = WasiSetupFailure::FileSystemFailed,
                                                  .subject = fileSystem.error().toString(),
                                                  .cause = fileSystem.error() } };
    auto const handles = core::net::processStandardHandles();
    return std::make_unique<NativeWasiServices>(loop,
                                                blocking,
                                                std::move(*fileSystem),
                                                core::net::openStandardStreams(loop, blocking, handles),
                                                terminalsOf(handles));
}

std::unique_ptr<NativeWasiServices> makeNativeWasiServices(core::net::EventLoop& loop,
                                                           core::async::IExecutor& blocking,
                                                           core::fs::IDescriptorFileSystem& fileSystem)
{
    auto const handles = core::net::processStandardHandles();
    return std::make_unique<NativeWasiServices>(loop,
                                                blocking,
                                                fileSystem,
                                                core::net::openStandardStreams(loop, blocking, handles),
                                                terminalsOf(handles));
}

} // namespace isoline::wasi
