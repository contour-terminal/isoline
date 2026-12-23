// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/testing/MemoryStream.hpp>

#include <algorithm>
#include <iterator>
#include <utility>

namespace isoline::dap::testing
{

void MemoryStream::send(std::string_view text)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _toRead += text;
    }
    _changed.notify_all();
}

void MemoryStream::finish()
{
    {
        auto const lock = std::scoped_lock { _mutex };
        if (_state == State::Open)
            _state = State::Finished;
    }
    _changed.notify_all();
}

std::string MemoryStream::takeWritten()
{
    return awaitWritten(std::chrono::seconds { 0 });
}

std::string MemoryStream::awaitWritten(std::chrono::seconds most)
{
    auto written = std::string {};
    {
        auto lock = std::unique_lock { _mutex };
        static_cast<void>(
            _changed.wait_for(lock, most, [this] { return !_written.empty() || _state == State::Closed; }));
        written = std::exchange(_written, {});
    }
    _changed.notify_all();
    return written;
}

bool MemoryStream::awaitClosed(std::chrono::seconds most)
{
    auto lock = std::unique_lock { _mutex };
    return _changed.wait_for(lock, most, [this] { return _state == State::Closed; });
}

std::expected<std::size_t, StreamError> MemoryStream::read(std::span<std::byte> into)
{
    auto lock = std::unique_lock { _mutex };
    _changed.wait(lock, [this] { return !_toRead.empty() || _state != State::Open; });
    if (_toRead.empty() || _state == State::Closed)
        return std::unexpected { StreamError::Closed };
    auto const count = std::min(into.size(), _toRead.size());
    std::ranges::copy(std::as_bytes(std::span { _toRead }.first(count)), into.begin());
    _toRead.erase(0, count);
    return count;
}

std::expected<void, StreamError> MemoryStream::write(std::span<std::byte const> from)
{
    {
        auto lock = std::unique_lock { _mutex };
        _changed.wait(lock, [this] { return _written.size() < _capacity || _state == State::Closed; });
        if (_state == State::Closed)
            return std::unexpected { StreamError::Closed };
        std::ranges::transform(
            from, std::back_inserter(_written), [](std::byte byte) { return static_cast<char>(byte); });
    }
    _changed.notify_all();
    return {};
}

void MemoryStream::close() noexcept
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _state = State::Closed;
    }
    _changed.notify_all();
}

} // namespace isoline::dap::testing
