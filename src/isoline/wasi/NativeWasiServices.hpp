// SPDX-License-Identifier: Apache-2.0
#pragma once
// The native services of the WASI host (D8): the operating system's file system, random source, wall clock
// and standard streams, owned together. The CLI's and the C API's way to a WasiServices without naming
// core-cpp's interfaces.

#include <core/async/IExecutor.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/StandardStreams.hpp>
#include <core/platform/Clock.hpp>

#include <expected>
#include <memory>

#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiServices.hpp>

namespace isoline::wasi
{

/// The native implementations, owned (D8). Made by makeNativeWasiServices().
class NativeWasiServices
{
  public:
    /// The services, over @p loop and @p blocking (which outlive this object).
    /// @param loop Where host tasks run and every operation resumes.
    /// @param blocking Where blocking calls run; at least two threads (core::net::openStandardStreams()).
    /// @param fileSystem The native descriptor file system, made over @p loop and @p blocking.
    /// @param streams The process's standard streams, made over @p loop and @p blocking.
    /// @param terminals Which of them are terminals.
    NativeWasiServices(core::net::EventLoop& loop,
                       core::async::IExecutor& blocking,
                       std::unique_ptr<core::fs::IDescriptorFileSystem> fileSystem,
                       core::net::StandardStreams streams,
                       TerminalPresence terminals) noexcept;

    /// The services; valid while this object lives. Both random sources are the system's: a cryptographically
    /// secure source serves wasi:random/insecure too.
    /// @param recorder Sees every bound call; none when null.
    [[nodiscard]] WasiServices services(ICallRecorder* recorder = nullptr) noexcept;

    /// The services over a file system the caller owns, which outlives them: the CLI's, which opens the key
    /// directory too, so that the key-directory guard compares handles of one file system (D9).
    /// @param loop Where host tasks run and every operation resumes.
    /// @param blocking Where blocking calls run; at least two threads (core::net::openStandardStreams()).
    /// @param fileSystem The descriptor file system; borrowed.
    /// @param streams The process's standard streams, made over @p loop and @p blocking.
    /// @param terminals Which of them are terminals.
    NativeWasiServices(core::net::EventLoop& loop,
                       core::async::IExecutor& blocking,
                       core::fs::IDescriptorFileSystem& fileSystem,
                       core::net::StandardStreams streams,
                       TerminalPresence terminals) noexcept;

  private:
    core::net::EventLoop* _loop;
    core::async::IExecutor* _blocking;
    std::unique_ptr<core::fs::IDescriptorFileSystem> _ownedFileSystem;
    core::fs::IDescriptorFileSystem* _fileSystem;
    core::net::StandardStreams _streams;
    TerminalPresence _terminals;
};

/// The native services over @p loop and @p blocking (D8).
/// @param loop Where host tasks run; outlives the services.
/// @param blocking Where blocking calls run; outlives the services.
/// @return The services; or FileSystemFailed (subject: the file system's error) when the native file system
///         cannot be made.
[[nodiscard]] std::expected<std::unique_ptr<NativeWasiServices>, WasiSetupError> makeNativeWasiServices(
    core::net::EventLoop& loop, core::async::IExecutor& blocking);

/// The native services over @p loop and @p blocking and the caller's @p fileSystem (D8, D9).
/// @param loop Where host tasks run; outlives the services.
/// @param blocking Where blocking calls run, at least two threads; outlives the services.
/// @param fileSystem The descriptor file system the preopens are opened by; outlives the services.
/// @return The services.
[[nodiscard]] std::unique_ptr<NativeWasiServices> makeNativeWasiServices(
    core::net::EventLoop& loop,
    core::async::IExecutor& blocking,
    core::fs::IDescriptorFileSystem& fileSystem);

} // namespace isoline::wasi
