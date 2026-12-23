// SPDX-License-Identifier: Apache-2.0
// The transport over two handles on Windows: synchronous ReadFile() and WriteFile(), which close() cancels.
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <ranges>
#include <span>

#include <isoline/cli/HandleStream.hpp>
#include <isoline/dap/ByteStream.hpp>

// windows.h defines min and max as macros, which break std::min wherever it follows; NOMINMAX leaves them
// out.
#define NOMINMAX
#include <windows.h>

namespace isoline::cli
{

namespace
{
    /// The most bytes one call reads or writes.
    constexpr auto MaxCallBytes = std::size_t { 65536 };

    /// How long close() waits for a call to end before it cancels again. A cancellation that comes just
    /// before the call began to wait cancels nothing, and nothing tells of that.
    constexpr auto CancelAgainAfter = std::chrono::milliseconds { 1 };

    /// How often close() cancels before it gives up on a call that no cancellation ends: within five seconds,
    /// as the system's timer makes each wait up to 16 milliseconds long.
    constexpr auto MaxCancels = 300;

    /// What reading or writing fails with where the client is gone, or the input is at its end.
    constexpr auto ClientGoneErrors = std::to_array<DWORD>(
        { ERROR_BROKEN_PIPE, ERROR_HANDLE_EOF, ERROR_NO_DATA, ERROR_PIPE_NOT_CONNECTED });

    /// @param error A failed call's GetLastError().
    /// @return What the stream says of it.
    [[nodiscard]] dap::StreamError streamErrorOf(DWORD error) noexcept
    {
        return std::ranges::contains(ClientGoneErrors, error) ? dap::StreamError::Closed
                                                              : dap::StreamError::Failed;
    }

    /// Which way a call moves bytes.
    enum class Direction : uint8_t
    {
        Read,
        Write,
    };

    /// The calls of a stream, one at a time in each direction, and their end, asked for by any thread.
    class CancellableCalls
    {
      public:
        /// Makes one synchronous call, ReadFile() or WriteFile(), that end() cancels.
        /// @param direction Which of the two; one thread at a time makes those of a direction.
        /// @param call Makes it, given where the count of bytes goes. @return its result.
        /// @return The count; or Closed after end() or without a client, else Failed.
        template <typename Call>
        [[nodiscard]] std::expected<std::size_t, dap::StreamError> make(Direction direction, Call const& call)
        {
            // THREAD_TERMINATE is the access CancelSynchronousIo() asks for.
            auto* const thread = OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId());
            // A call that could not be ended is not made.
            if (thread == nullptr)
                return std::unexpected { dap::StreamError::Failed };
            auto result =
                std::expected<std::size_t, dap::StreamError> { std::unexpected { dap::StreamError::Closed } };
            if (enter(direction, thread) == State::Calling)
            {
                auto count = DWORD { 0 };
                if (call(&count) != FALSE)
                    result = static_cast<std::size_t>(count);
                else
                    result = std::unexpected { streamErrorOf(GetLastError()) };
                if (leave(direction) == State::Ended && !result)
                    result = std::unexpected { dap::StreamError::Closed };
            }
            CloseHandle(thread);
            return result;
        }

        /// Refuses every later call and cancels those in progress, both directions alike: one that cannot be
        /// cancelled holds up neither the other's end nor, for longer than MaxCancels tries, the caller.
        void end() noexcept
        {
            auto lock = std::unique_lock { _mutex };
            _isEnded = true;
            for ([[maybe_unused]] auto const attempt: std::views::iota(0, MaxCancels))
            {
                auto const isCalling = [](HANDLE thread) {
                    return thread != nullptr;
                };
                if (std::ranges::none_of(_calling, isCalling))
                    return;
                // Cancelled under the lock, which a calling thread takes before it goes on: so this never
                // reaches what that thread does next.
                for (auto* const thread: _calling | std::views::filter(isCalling))
                    CancelSynchronousIo(thread);
                _left.wait_for(lock, CancelAgainAfter);
            }
        }

      private:
        /// Whether calls are made.
        enum class State : uint8_t
        {
            Calling, ///< They are.
            Ended,   ///< end() was called.
        };

        /// Begins a call on @p thread, unless they were ended.
        [[nodiscard]] State enter(Direction direction, HANDLE thread) noexcept
        {
            auto const lock = std::scoped_lock { _mutex };
            if (_isEnded)
                return State::Ended;
            _calling[static_cast<std::size_t>(direction)] = thread;
            return State::Calling;
        }

        /// The call returned. @return Ended: end() was called meanwhile.
        [[nodiscard]] State leave(Direction direction) noexcept
        {
            auto const lock = std::scoped_lock { _mutex };
            _calling[static_cast<std::size_t>(direction)] = nullptr;
            _left.notify_all();
            return _isEnded ? State::Ended : State::Calling;
        }

        std::mutex _mutex;                 ///< Guards what follows.
        std::condition_variable _left;     ///< Notified when a call returned.
        std::array<HANDLE, 2> _calling {}; ///< The thread in a call, by Direction; null: none is.
        bool _isEnded = false;             ///< Whether end() was called.
    };

    /// @param size A count of bytes.
    /// @return It, as much of it as one call takes.
    [[nodiscard]] DWORD callBytes(std::size_t size) noexcept
    {
        return static_cast<DWORD>(std::min(size, MaxCallBytes));
    }

    class HandleStream final: public dap::IByteStream
    {
      public:
        explicit HandleStream(StreamHandles handles) noexcept: _handles { handles } {}

        [[nodiscard]] std::expected<std::size_t, dap::StreamError> read(std::span<std::byte> into) override
        {
            while (true)
            {
                auto const count = _calls.make(Direction::Read, [&](DWORD* got) {
                    return ReadFile(_handles.input, into.data(), callBytes(into.size()), got, nullptr);
                });
                if (!count || *count > 0)
                    return count;
                // Nothing read: the end of a file. A pipe gives it for a write of no bytes, and has more.
                if (GetFileType(_handles.input) != FILE_TYPE_PIPE)
                    return std::unexpected { dap::StreamError::Closed };
            }
        }

        [[nodiscard]] std::expected<void, dap::StreamError> write(std::span<std::byte const> from) override
        {
            while (!from.empty())
            {
                auto const count = _calls.make(Direction::Write, [&](DWORD* put) {
                    return WriteFile(_handles.output, from.data(), callBytes(from.size()), put, nullptr);
                });
                if (!count)
                    return std::unexpected { count.error() };
                // A pipe in PIPE_NOWAIT mode without room takes nothing, and would be asked for ever.
                if (*count == 0)
                    return std::unexpected { dap::StreamError::Failed };
                from = from.subspan(*count);
            }
            return {};
        }

        void close() noexcept override { _calls.end(); }

      private:
        StreamHandles _handles;  ///< What is read and written.
        CancellableCalls _calls; ///< The calls on them.
    };
} // namespace

std::unique_ptr<dap::IByteStream> makeHandleStream(StreamHandles handles)
{
    return std::make_unique<HandleStream>(handles);
}

} // namespace isoline::cli
