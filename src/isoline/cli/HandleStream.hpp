// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <memory>

#include <isoline/dap/ByteStream.hpp>

// The transport of a server that a parent process starts and talks to over the server's standard input and
// output. HandleStreamPosix.cpp and HandleStreamWindows.cpp define it, chosen by CMake.
namespace isoline::cli
{

/// The two handles a client is reached by: core::platform::standardInput() and standardOutput() for the
/// parent process, never a C or C++ stream, which buffers, and translates line ends on Windows. They may be
/// the same one (a socket).
struct StreamHandles
{
    core::platform::NativeHandle input;  ///< What the client's bytes are read from.
    core::platform::NativeHandle output; ///< What is written to the client.
};

/// A byte stream over @p handles whose close() ends a read() and a write() that wait, which closing a handle
/// does not.
///
/// The handles are blocking ones, as a parent hands them down, and stay so: their flags are shared with the
/// parent. They are borrowed, never closed. A client that is gone, in the middle of a write too, is Closed.
///
/// On POSIX it waits by poll() for the handle or for close(), and writes at most PIPE_BUF bytes at a time,
/// which a pipe with room takes without waiting. The process must ignore SIGPIPE, which a write to a client
/// that is gone raises (ignoreBrokenPipeSignal()). A macOS terminal, which poll() does not take, is Failed.
/// On Windows close() cancels the ReadFile() and the WriteFile() in progress, and returns once they ended.
/// The handles are not overlapped ones.
/// @param handles The handles; they outlive the stream.
/// @return The stream. No read() and no write() may be in progress when it is destroyed.
/// @throws std::runtime_error Where the system gives no more descriptors.
[[nodiscard]] std::unique_ptr<dap::IByteStream> makeHandleStream(StreamHandles handles);

} // namespace isoline::cli
