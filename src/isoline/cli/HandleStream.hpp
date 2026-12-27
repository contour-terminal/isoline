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
/// parent process, never a C or C++ stream, which buffers, and translates line ends on Windows. On POSIX they
/// may be the same one, a socket; on Windows not, where a read that waits on a handle holds up a write to it.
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
/// which a pipe or a socket with room takes without waiting. The process must ignore SIGPIPE, which a write
/// to a client that is gone raises (ignoreBrokenPipeSignal()).
///
/// On Windows close() cancels the ReadFile() and the WriteFile() in progress and returns once they ended. The
/// system may not cancel one: then close() returns after five seconds with that call still in progress, on a
/// thread that cannot be joined, and the stream must not be destroyed (runServerJobs() tells of it). The
/// handles are not overlapped ones.
///
/// It is for a parent's pipes and sockets. close() may not end a write to a terminal that takes no more
/// (Ctrl-S): a terminal is ready with less room than a write needs. The poll() of some macOS versions takes
/// no terminal at all, which is Failed there. A pipe and a socket keep what was written when the process
/// ends; of a non-blocking terminal that nobody else has open macOS drops what was not read yet.
/// @param handles The handles; they outlive the stream.
/// @return The stream. No read() and no write() may be in progress when it is destroyed.
/// @throws std::runtime_error Where the system gives no more descriptors.
[[nodiscard]] std::unique_ptr<dap::IByteStream> makeHandleStream(StreamHandles handles);

} // namespace isoline::cli
