// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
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
    /// @param capacity How many bytes may be written and not taken before a write waits.
    explicit MemoryStream(std::size_t capacity = std::numeric_limits<std::size_t>::max()):
        _capacity { capacity }
    {
    }

    /// The client sends @p text.
    void send(std::string_view text);

    /// The client sends no more: a read past what it sent gives Closed.
    void finish();

    /// Takes what was written since the last call.
    [[nodiscard]] std::string takeWritten();

    /// Waits for something written, and takes it.
    /// @param most How long to wait.
    /// @return It; empty where nothing came in time, or the stream is closed and all was taken.
    [[nodiscard]] std::string awaitWritten(std::chrono::seconds most);

    /// Waits until the stream is closed.
    /// @param most How long to wait.
    /// @return Whether it is.
    [[nodiscard]] bool awaitClosed(std::chrono::seconds most);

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

    std::size_t _capacity;            ///< How much may be written and not taken.
    std::mutex _mutex;                ///< Guards what follows.
    std::condition_variable _changed; ///< Notified when there is more to read, or the state changed.
    std::string _toRead;              ///< Sent and not yet read.
    std::string _written;             ///< Written and not yet taken.
    State _state = State::Open;       ///< How far it has ended.
};

} // namespace isoline::dap::testing
