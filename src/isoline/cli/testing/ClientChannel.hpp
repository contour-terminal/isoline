// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <cstdint>
#include <span>
#include <utility>

// The operating system's channels between a server and the process that started it, for the tests of the
// transport. ClientChannelPosix.cpp and ClientChannelWindows.cpp define them, chosen by CMake.
namespace isoline::cli::testing
{

/// A handle, closed when this goes.
class OwnedHandle
{
  public:
    /// @param handle The handle to own.
    explicit OwnedHandle(core::platform::NativeHandle handle) noexcept: _handle { handle } {}
    OwnedHandle(OwnedHandle const&) = delete;
    OwnedHandle(OwnedHandle&& other) noexcept:
        _handle { std::exchange(other._handle, core::platform::InvalidHandle) }
    {
    }
    OwnedHandle& operator=(OwnedHandle const&) = delete;
    OwnedHandle& operator=(OwnedHandle&&) = delete;
    ~OwnedHandle() { reset(); }

    /// @return The handle.
    [[nodiscard]] core::platform::NativeHandle get() const noexcept { return _handle; }

    /// Closes the handle now.
    void reset() noexcept
    {
        if (_handle != core::platform::InvalidHandle)
            core::platform::platformClose(std::exchange(_handle, core::platform::InvalidHandle));
    }

  private:
    core::platform::NativeHandle _handle;
};

/// What a parent talks to its child over.
enum class ChannelKind : uint8_t
{
    Pipe,   ///< An anonymous pipe.
    Socket, ///< A pair of sockets, as Node.js, and so an editor built on it, gives a child on POSIX.
};

/// One direction between the two, its ends blocking, as a child inherits them.
struct Channel
{
    OwnedHandle read;  ///< Where the bytes come out.
    OwnedHandle write; ///< Where they go in.
};

/// @return The kinds this system has.
[[nodiscard]] std::span<ChannelKind const> channelKinds() noexcept;

/// @param kind One of channelKinds().
/// @return A new channel. @throws std::system_error where the system refuses one.
[[nodiscard]] Channel makeChannel(ChannelKind kind);

} // namespace isoline::cli::testing
