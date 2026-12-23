// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>

/// A server of the Debug Adapter Protocol: one client, one program. It knows nothing of files, processes,
/// WASI or the command line, and makes no thread.
namespace isoline::dap
{

/// Why a byte stream gives or takes no more bytes.
enum class StreamError : uint8_t
{
    Closed, ///< The stream is at its end, or was closed.
    Failed, ///< Reading or writing failed.
};

/// A byte stream to one client. read() is called by one thread, write() by another, close() by any.
class IByteStream
{
  public:
    virtual ~IByteStream();

    /// Waits for bytes.
    /// @param into Where they go; not empty.
    /// @return How many were read, at least one; Closed at the end of the stream.
    [[nodiscard]] virtual std::expected<std::size_t, StreamError> read(std::span<std::byte> into) = 0;

    /// Writes all of @p from, and waits where the client takes no more for now.
    /// @param from The bytes.
    /// @return Nothing; or why not all of them were written.
    [[nodiscard]] virtual std::expected<void, StreamError> write(std::span<std::byte const> from) = 0;

    /// Ends a read() and a write() in progress, and every later one, with Closed. From any thread, any number
    /// of times.
    virtual void close() noexcept = 0;
};

} // namespace isoline::dap
