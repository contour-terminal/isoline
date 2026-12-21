// SPDX-License-Identifier: Apache-2.0
#pragma once
// A store's budget of host bytes (P14b): what one kind of host object a guest makes holds together, counted
// where it is made and given back where it goes, so that no number of objects within their own bounds can
// make the host hold more than the budget's cap.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace isoline::wasi
{

/// What a budget answered.
enum class BudgetAnswer : uint8_t
{
    Refused = 0, ///< Past the cap: nothing was taken.
    Taken,       ///< Counted.
};

/// The bytes held against one cap. Thread-safe: an object may go on another thread than it was made on.
class HostByteBudget
{
  public:
    /// @param cap The most bytes held at once.
    explicit HostByteBudget(std::size_t cap) noexcept: _cap { cap } {}

    /// Counts @p bytes in, unless they would pass the cap.
    [[nodiscard]] BudgetAnswer take(std::size_t bytes) noexcept
    {
        auto held = _held.load(std::memory_order_relaxed);
        do
        {
            if (bytes > _cap || held > _cap - bytes)
                return BudgetAnswer::Refused;
        } while (!_held.compare_exchange_weak(held, held + bytes, std::memory_order_relaxed));
        return BudgetAnswer::Taken;
    }

    /// Counts @p bytes, taken before, out.
    void give(std::size_t bytes) noexcept { _held.fetch_sub(bytes, std::memory_order_relaxed); }

    /// The bytes held now.
    [[nodiscard]] std::size_t held() const noexcept { return _held.load(std::memory_order_relaxed); }

    /// The cap.
    [[nodiscard]] std::size_t cap() const noexcept { return _cap; }

  private:
    std::size_t _cap;
    std::atomic<std::size_t> _held { 0 };
};

/// The bytes one object holds against a budget, given back when it goes. Without a budget (an object the
/// host made from what a peer sent, bounded by core::http's limits), it counts nothing and refuses nothing.
class HostBytesCharge
{
  public:
    HostBytesCharge() noexcept = default;

    /// A charge of nothing yet, against @p budget.
    explicit HostBytesCharge(std::shared_ptr<HostByteBudget> budget) noexcept: _budget { std::move(budget) }
    {
    }

    HostBytesCharge(HostBytesCharge const&) = delete;
    HostBytesCharge& operator=(HostBytesCharge const&) = delete;
    HostBytesCharge(HostBytesCharge&& other) noexcept:
        _budget { std::move(other._budget) }, _bytes { std::exchange(other._bytes, 0) }
    {
    }
    HostBytesCharge& operator=(HostBytesCharge&& other) noexcept
    {
        if (this != &other)
        {
            release();
            _budget = std::move(other._budget);
            _bytes = std::exchange(other._bytes, 0);
        }
        return *this;
    }
    ~HostBytesCharge() { release(); }

    /// Makes the charge @p bytes: takes what it grows by, gives back what it shrinks by.
    /// @return Taken; or Refused, the charge unchanged, when growing would pass the cap.
    [[nodiscard]] BudgetAnswer resize(std::size_t bytes) noexcept
    {
        if (_budget == nullptr)
            return BudgetAnswer::Taken;
        if (bytes > _bytes)
        {
            if (_budget->take(bytes - _bytes) == BudgetAnswer::Refused)
                return BudgetAnswer::Refused;
        }
        else
            _budget->give(_bytes - bytes);
        _bytes = bytes;
        return BudgetAnswer::Taken;
    }

    /// The budget it counts against; null for none.
    [[nodiscard]] std::shared_ptr<HostByteBudget> const& budget() const noexcept { return _budget; }

    /// The bytes it holds.
    [[nodiscard]] std::size_t bytes() const noexcept { return _bytes; }

  private:
    void release() noexcept
    {
        if (_budget != nullptr && _bytes > 0)
            _budget->give(_bytes);
        _bytes = 0;
    }

    std::shared_ptr<HostByteBudget> _budget;
    std::size_t _bytes = 0;
};

} // namespace isoline::wasi
