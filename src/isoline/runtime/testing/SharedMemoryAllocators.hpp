// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>

namespace isoline::runtime::testing
{

/// The system's shared memory allocator (reservedSharedMemoryAllocator()), behind a host cap of the test's
/// choosing, recording every reservation asked for: a FreeBSD-like address-space cap, or the guard-page
/// reservation's size. Tests only.
class RecordingSharedMemoryAllocator final: public ISharedMemoryAllocator
{
  public:
    /// @param reservableBytes What reservableBytes() reports; the default sets no cap.
    explicit RecordingSharedMemoryAllocator(
        uint64_t reservableBytes = std::numeric_limits<uint64_t>::max()) noexcept:
        _reservableBytes { reservableBytes }
    {
    }

    [[nodiscard]] uint64_t reservableBytes() const noexcept override { return _reservableBytes; }

    [[nodiscard]] std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept override
    {
        _reservations.push_back(bytes);
        return reservedSharedMemoryAllocator().reserve(bytes);
    }

    /// The bytes of every reservation asked for, in order.
    /// @return The reservations.
    [[nodiscard]] std::vector<uint64_t> const& reservations() const noexcept { return _reservations; }

  private:
    uint64_t _reservableBytes;
    std::vector<uint64_t> _reservations;
};

/// The system's shared memory allocator, whose reservations refuse, with Embedder, to commit more than a cap:
/// the embedder declining a grow, or a creation, at the commit. Tests only.
class CommitCappedSharedMemoryAllocator final: public ISharedMemoryAllocator
{
  public:
    /// @param commitCapBytes The most bytes a reservation commits.
    explicit CommitCappedSharedMemoryAllocator(uint64_t commitCapBytes) noexcept:
        _commitCapBytes { commitCapBytes }
    {
    }

    [[nodiscard]] uint64_t reservableBytes() const noexcept override
    {
        return reservedSharedMemoryAllocator().reservableBytes();
    }

    [[nodiscard]] std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept override
    {
        return reservedSharedMemoryAllocator().reserve(bytes).transform(
            [this](std::unique_ptr<ISharedMemoryReservation> inner)
                -> std::unique_ptr<ISharedMemoryReservation> {
                return std::make_unique<Reservation>(_commitCapBytes, std::move(inner));
            });
    }

  private:
    /// A reservation that refuses commits past the cap.
    class Reservation final: public ISharedMemoryReservation
    {
      public:
        Reservation(uint64_t commitCapBytes, std::unique_ptr<ISharedMemoryReservation> inner) noexcept:
            _commitCapBytes { commitCapBytes }, _inner { std::move(inner) }
        {
        }

        [[nodiscard]] std::byte* base() const noexcept override { return _inner->base(); }

        [[nodiscard]] uint64_t reservedBytes() const noexcept override { return _inner->reservedBytes(); }

        [[nodiscard]] std::expected<void, Refusal> commit(uint64_t bytes) noexcept override
        {
            if (bytes > _commitCapBytes)
                return std::unexpected { Refusal::Embedder };
            return _inner->commit(bytes);
        }

      private:
        uint64_t _commitCapBytes;
        std::unique_ptr<ISharedMemoryReservation> _inner;
    };

    uint64_t _commitCapBytes;
};

/// The system's shared memory allocator, whose reservations hold a commit on a latch once armed: the window
/// between a grow's commit and its publication of the length, held open for a reader to look into. Every
/// wait is bounded. Tests only.
class BlockingSharedMemoryAllocator final: public ISharedMemoryAllocator
{
  public:
    /// Where the latch is.
    enum class Latch : uint8_t
    {
        Open,     ///< Commits pass.
        Armed,    ///< The next commit holds.
        Held,     ///< A commit is holding.
        Released, ///< The held commit was let go; later commits pass.
    };

    [[nodiscard]] uint64_t reservableBytes() const noexcept override
    {
        return reservedSharedMemoryAllocator().reservableBytes();
    }

    [[nodiscard]] std::expected<std::unique_ptr<ISharedMemoryReservation>, Refusal> reserve(
        uint64_t bytes) noexcept override
    {
        return reservedSharedMemoryAllocator().reserve(bytes).transform(
            [this](std::unique_ptr<ISharedMemoryReservation> inner)
                -> std::unique_ptr<ISharedMemoryReservation> {
                return std::make_unique<Reservation>(*this, std::move(inner));
            });
    }

    /// Makes the next commit hold until release().
    void arm()
    {
        auto const lock = std::scoped_lock { _mutex };
        _latch = Latch::Armed;
    }

    /// Waits until a commit holds on the latch, at most @p timeout.
    /// @return Whether one does.
    [[nodiscard]] bool awaitHeld(std::chrono::milliseconds timeout)
    {
        auto lock = std::unique_lock { _mutex };
        return _changed.wait_for(lock, timeout, [this] { return _latch == Latch::Held; });
    }

    /// Lets the held commit go on.
    void release()
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _latch = Latch::Released;
        }
        _changed.notify_all();
    }

    /// Where the latch is now.
    /// @return The latch.
    [[nodiscard]] Latch latch()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _latch;
    }

  private:
    /// A reservation whose commit waits on its allocator's latch.
    class Reservation final: public ISharedMemoryReservation
    {
      public:
        Reservation(BlockingSharedMemoryAllocator& owner,
                    std::unique_ptr<ISharedMemoryReservation> inner) noexcept:
            _owner { &owner }, _inner { std::move(inner) }
        {
        }

        [[nodiscard]] std::byte* base() const noexcept override { return _inner->base(); }

        [[nodiscard]] uint64_t reservedBytes() const noexcept override { return _inner->reservedBytes(); }

        [[nodiscard]] std::expected<void, Refusal> commit(uint64_t bytes) noexcept override
        {
            _owner->holdIfArmed();
            return _inner->commit(bytes);
        }

      private:
        BlockingSharedMemoryAllocator* _owner;
        std::unique_ptr<ISharedMemoryReservation> _inner;
    };

    /// Holds the calling commit while the latch is armed, until release() or ten seconds.
    void holdIfArmed() noexcept
    {
        auto lock = std::unique_lock { _mutex };
        if (_latch != Latch::Armed)
            return;
        _latch = Latch::Held;
        _changed.notify_all();
        _changed.wait_for(lock, std::chrono::seconds { 10 }, [this] { return _latch == Latch::Released; });
    }

    std::mutex _mutex;
    std::condition_variable _changed;
    Latch _latch = Latch::Open;
};

} // namespace isoline::runtime::testing
