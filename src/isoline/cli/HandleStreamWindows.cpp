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

    /// The calls of one direction, made by one thread, and their end, asked for by any.
    class CancellableCalls
    {
      public:
        CancellableCalls() = default;
        CancellableCalls(CancellableCalls const&) = delete;
        CancellableCalls(CancellableCalls&&) = delete;
        CancellableCalls& operator=(CancellableCalls const&) = delete;
        CancellableCalls& operator=(CancellableCalls&&) = delete;
        ~CancellableCalls() = default;

        /// Makes one synchronous call, ReadFile() or WriteFile(), that end() cancels.
        /// @param call Makes it, given where the count of bytes goes. @return its result.
        /// @return The count; or Closed after end() or without a client, else Failed.
        template <typename Call>
        [[nodiscard]] std::expected<std::size_t, dap::StreamError> make(Call const& call)
        {
            // THREAD_TERMINATE is the access CancelSynchronousIo() asks for.
            auto const thread = OpenThread(THREAD_TERMINATE, FALSE, GetCurrentThreadId());
            // A call that could not be ended is not made.
            if (thread == nullptr)
                return std::unexpected { dap::StreamError::Failed };
            auto result =
                std::expected<std::size_t, dap::StreamError> { std::unexpected { dap::StreamError::Closed } };
            if (enter(thread) == State::Calling)
            {
                auto count = DWORD { 0 };
                if (call(&count) != FALSE)
                    result = static_cast<std::size_t>(count);
                else
                    result = std::unexpected { streamErrorOf(GetLastError()) };
                if (leave() == State::Ended && !result)
                    result = std::unexpected { dap::StreamError::Closed };
            }
            CloseHandle(thread);
            return result;
        }

        /// Ends the call in progress and refuses every later one. Returns once none is in progress.
        void end() noexcept
        {
            auto lock = std::unique_lock { _mutex };
            _isEnded = true;
            // Cancelled under the lock, which the calling thread takes before it goes on: so this never
            // reaches what that thread does next.
            while (_calling != nullptr)
            {
                CancelSynchronousIo(_calling);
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
        [[nodiscard]] State enter(HANDLE thread) noexcept
        {
            auto const lock = std::scoped_lock { _mutex };
            if (_isEnded)
                return State::Ended;
            _calling = thread;
            return State::Calling;
        }

        /// The call returned. @return Ended: end() was called meanwhile.
        [[nodiscard]] State leave() noexcept
        {
            auto const lock = std::scoped_lock { _mutex };
            _calling = nullptr;
            _left.notify_all();
            return _isEnded ? State::Ended : State::Calling;
        }

        std::mutex _mutex;             ///< Guards what follows.
        std::condition_variable _left; ///< Notified when a call returned.
        HANDLE _calling = nullptr;     ///< The thread in a call; null: none is.
        bool _isEnded = false;         ///< Whether end() was called.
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
                auto const count = _reads.make([&](DWORD* got) {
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
                auto const count = _writes.make([&](DWORD* put) {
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

        void close() noexcept override
        {
            _reads.end();
            _writes.end();
        }

      private:
        StreamHandles _handles;   ///< What is read and written.
        CancellableCalls _reads;  ///< The calls that read.
        CancellableCalls _writes; ///< The calls that write.
    };
} // namespace

std::unique_ptr<dap::IByteStream> makeHandleStream(StreamHandles handles)
{
    return std::make_unique<HandleStream>(handles);
}

} // namespace isoline::cli
