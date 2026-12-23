// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

#include <isoline/dap/ByteStream.hpp>

namespace isoline::dap::testing
{

/// A byte stream in memory, and the client's side of it: what the client sends is read, what is written it
/// takes.
class MemoryStream final: public IByteStream
{
  public:
    /// The client sends @p text.
    void send(std::string_view text);

    /// The client sends no more: a read past what it sent gives Closed.
    void finish();

    /// Takes what was written since the last call.
    [[nodiscard]] std::string takeWritten();

    [[nodiscard]] std::expected<std::size_t, StreamError> read(std::span<std::byte> into) override;
    [[nodiscard]] std::expected<void, StreamError> write(std::span<std::byte const> from) override;
    void close() noexcept override;

  private:
    /// How far the stream has ended.
    enum class State : uint8_t
    {
        Open,
        Finished, ///< The client sends no more, and still takes what is written.
        Closed,   ///< Nothing goes either way.
    };

    std::mutex _mutex;                ///< Guards what follows.
    std::condition_variable _changed; ///< Notified when there is more to read, or the state changed.
    std::string _toRead;              ///< Sent and not yet read.
    std::string _written;             ///< Written and not yet taken.
    State _state = State::Open;       ///< How far it has ended.
};

} // namespace isoline::dap::testing
