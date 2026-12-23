// SPDX-License-Identifier: Apache-2.0
// The transport over two handles on POSIX: poll() on the handle and on what close() signals.
#include <core/platform/Wakeup.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <expected>
#include <memory>
#include <span>

#include <poll.h>
#include <unistd.h>

#include <isoline/cli/HandleStream.hpp>
#include <isoline/dap/ByteStream.hpp>

namespace isoline::cli
{

namespace
{
    /// What reading or writing fails with where the client is gone: a pipe's, and a socket's.
    constexpr auto ClientGoneErrors = std::to_array<int>({ EPIPE, ECONNRESET });

    /// The errors of a call that is to be made again: a signal came, or the parent made the handle a
    /// non-blocking one, and something else took the bytes or the room.
    constexpr auto PassingErrors = std::to_array<int>({ EINTR, EAGAIN, EWOULDBLOCK });

    /// @param error A failed call's errno.
    /// @return What the stream says of it.
    [[nodiscard]] dap::StreamError streamErrorOf(int error) noexcept
    {
        return std::ranges::contains(ClientGoneErrors, error) ? dap::StreamError::Closed
                                                              : dap::StreamError::Failed;
    }

    class HandleStream final: public dap::IByteStream
    {
      public:
        explicit HandleStream(StreamHandles handles): _handles { handles } {}

        [[nodiscard]] std::expected<std::size_t, dap::StreamError> read(std::span<std::byte> into) override
        {
            while (true)
            {
                if (auto const ready = waitFor(_handles.input, POLLIN); !ready)
                    return std::unexpected { ready.error() };
                auto const count = ::read(_handles.input, into.data(), into.size());
                if (count > 0)
                    return static_cast<std::size_t>(count);
                if (count == 0)
                    return std::unexpected { dap::StreamError::Closed };
                if (auto const error = errno; !std::ranges::contains(PassingErrors, error))
                    return std::unexpected { streamErrorOf(error) };
            }
        }

        [[nodiscard]] std::expected<void, dap::StreamError> write(std::span<std::byte const> from) override
        {
            while (!from.empty())
            {
                if (auto const ready = waitFor(_handles.output, POLLOUT); !ready)
                    return std::unexpected { ready.error() };
                auto const chunk = from.first(std::min<std::size_t>(from.size(), PIPE_BUF));
                auto const count = ::write(_handles.output, chunk.data(), chunk.size());
                if (count >= 0)
                    from = from.subspan(static_cast<std::size_t>(count));
                else if (auto const error = errno; !std::ranges::contains(PassingErrors, error))
                    return std::unexpected { streamErrorOf(error) };
            }
            return {};
        }

        void close() noexcept override { _closed.signal(); }

      private:
        /// Waits until @p handle can be read or written without waiting, or the stream is closed.
        /// @param handle The handle.
        /// @param events What to wait for: POLLIN or POLLOUT.
        /// @return Nothing: the call says what there is, the client's end and an error included; Closed; or
        ///         Failed for what is no handle.
        [[nodiscard]] std::expected<void, dap::StreamError> waitFor(int handle, short events) const noexcept
        {
            // poll() leaves a negative descriptor out, and would wait for close() alone.
            if (handle < 0)
                return std::unexpected { dap::StreamError::Failed };
            auto entries = std::array {
                pollfd { .fd = _closed.nativeHandle(), .events = POLLIN, .revents = 0 },
                pollfd { .fd = handle, .events = events, .revents = 0 },
            };
            while (::poll(entries.data(), entries.size(), -1) < 0)
                if (errno != EINTR)
                    return std::unexpected { dap::StreamError::Failed }; // uncovered(poll-fails)
            auto const& [closed, ready] = entries;
            if (closed.revents != 0)
                return std::unexpected { dap::StreamError::Closed };
            if ((ready.revents & POLLNVAL) != 0)
                return std::unexpected { dap::StreamError::Failed };
            return {};
        }

        StreamHandles _handles;         ///< What is read and written.
        core::platform::Wakeup _closed; ///< Signalled by close() and never reset, so every later wait ends.
    };
} // namespace

std::unique_ptr<dap::IByteStream> makeHandleStream(StreamHandles handles)
{
    return std::make_unique<HandleStream>(handles);
}

} // namespace isoline::cli
