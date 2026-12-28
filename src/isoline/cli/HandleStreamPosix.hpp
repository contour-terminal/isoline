// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>

#include <isoline/dap/ByteStream.hpp>

// What the POSIX half of the transport (HandleStreamPosix.cpp) decides without a descriptor, for its tests:
// when a call fails that way is the kernel's to choose.
namespace isoline::cli
{

/// What a read() or a write() that failed means for the stream.
/// @param error The call's errno.
/// @return Closed for a client that is gone, Failed for any other end; nothing where the call is to be made
///         again: a signal came, or somebody else took the bytes or the room.
[[nodiscard]] std::optional<dap::StreamError> streamErrorAfter(int error) noexcept;

} // namespace isoline::cli
