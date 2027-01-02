// SPDX-License-Identifier: Apache-2.0
#pragma once
// A queue of a few items a coroutine waits on, its items in the object itself: what a pump (Pump.hpp) and
// what serves it wait on. core::async::AsyncQueue keeps its items in a std::deque. An empty one allocates
// nothing with libc++ and with MSVC's library, and 576 bytes with libstdc++, a map and a first block; the
// first item then allocates 4,096 bytes with libc++, whatever its size, and some 80 with MSVC's library. A
// pump counts for PumpHeldBytes in all, on every platform, so it holds no item in one: an AsyncQueue only
// ends a wait here, closed and never pushed to. What that takes is part of PumpHeldBytes.

#include <core/async/AsyncQueue.hpp>
#include <core/async/IExecutor.hpp>
#include <core/async/Task.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

namespace isoline::wasi
{

/// A queue of at most @p Slots items that one coroutine waits on and any thread adds to. It allocates nothing
/// for its items, and little for a wait. As core::async::AsyncQueue: neither push() nor close() resumes the
/// coroutine, they hand it to the executor it waited on; a full queue gives up its oldest item; and whoever
/// ends the queue has seen its coroutine end first.
/// @tparam T The item.
/// @tparam Slots The most items it holds; not 0.
template <typename T, std::size_t Slots = 1>
    requires(Slots > 0 && std::is_nothrow_move_constructible_v<T>)
class SlotQueue final
{
  public:
    /// @param executor Where a coroutine that waited on no executor is resumed; outlives the queue.
    explicit SlotQueue(core::async::IExecutor& executor) noexcept: _executor { &executor } {}

    SlotQueue(SlotQueue const&) = delete;
    SlotQueue& operator=(SlotQueue const&) = delete;
    SlotQueue(SlotQueue&&) = delete;
    SlotQueue& operator=(SlotQueue&&) = delete;
    ~SlotQueue() = default;

    /// Adds @p value, in place of the oldest item when the queue is full; a closed queue drops it.
    void push(T value)
    {
        auto wait = std::shared_ptr<Signal> {};
        {
            auto const lock = std::scoped_lock { _mutex };
            if (_phase == Phase::Closed)
                return;
            if (_count == Slots)
                std::ignore = takeOldest();
            _items[(_first + _count) % Slots].emplace(std::move(value));
            ++_count;
            wait = std::exchange(_wait, nullptr);
        }
        if (wait)
            wait->close();
    }

    /// Ends the queue: what it holds is dropped, and a coroutine that waits, or asks later, gets nothing.
    void close() noexcept
    {
        auto wait = std::shared_ptr<Signal> {};
        {
            auto const lock = std::scoped_lock { _mutex };
            _phase = Phase::Closed;
            while (_count > 0)
                std::ignore = takeOldest();
            wait = std::exchange(_wait, nullptr);
        }
        if (wait)
            wait->close();
    }

    /// Whether close() was called.
    [[nodiscard]] bool isClosed() const noexcept
    {
        auto const lock = std::scoped_lock { _mutex };
        return _phase == Phase::Closed;
    }

    /// Takes the oldest item, once there is one. One coroutine at a time. Throws
    /// core::async::OperationCancelled when the coroutine is asked to stop and there is neither an item nor
    /// an end.
    /// @return The item, or nothing: the queue is closed.
    [[nodiscard]] core::async::Task<std::optional<T>> pop()
    {
        // Until push() or close() closes the wait. A stop throws here, and leaves a signal no one waits on.
        while (auto const wait = beginWait())
            std::ignore = co_await wait->pop();
        co_return takeNext();
    }

  private:
    /// What one wait ends with: closed, and never pushed to.
    using Signal = core::async::AsyncQueue<uint8_t>;

    /// Whether it takes items.
    enum class Phase : uint8_t
    {
        Open,
        Closed,
    };

    /// Begins a wait, unless pop() has something to give already: an item or the end.
    /// @return What ends the wait; null for none. No one but pop() takes an item, so there is an item or the
    ///         end from then on.
    [[nodiscard]] std::shared_ptr<Signal> beginWait()
    {
        auto const lock = std::scoped_lock { _mutex };
        if (_count > 0 || _phase == Phase::Closed)
            return nullptr;
        _wait = std::make_shared<Signal>(*_executor, core::async::AsyncQueueOptions { .capacity = 1 });
        return _wait;
    }

    /// Takes the oldest item.
    /// @return It; nothing when there is none, as the queue is closed.
    [[nodiscard]] std::optional<T> takeNext() noexcept
    {
        auto const lock = std::scoped_lock { _mutex };
        return _count > 0 ? takeOldest() : std::nullopt;
    }

    /// Takes the oldest item; there is one. Under the lock.
    [[nodiscard]] std::optional<T> takeOldest() noexcept
    {
        auto item = std::exchange(_items[_first], std::nullopt);
        _first = (_first + 1) % Slots;
        --_count;
        return item;
    }

    core::async::IExecutor* _executor;
    mutable std::mutex _mutex; ///< Guards everything below; never held while an executor is called.
    std::array<std::optional<T>, Slots> _items {};
    std::size_t _first = 0; ///< The oldest item's slot.
    std::size_t _count = 0;
    Phase _phase = Phase::Open;
    std::shared_ptr<Signal> _wait {}; ///< The wait in progress, if there is one.
};

} // namespace isoline::wasi
