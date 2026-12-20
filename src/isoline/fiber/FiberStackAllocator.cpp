// SPDX-License-Identifier: Apache-2.0
#include <isoline/fiber/FiberStackAllocator.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <iterator>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::fiber
{

namespace
{
    /// @p bytes rounded up to a multiple of @p unit.
    /// @param bytes The size.
    /// @param unit A power of two.
    /// @return The rounded size.
    [[nodiscard]] constexpr uint64_t roundUp(uint64_t bytes, uint64_t unit) noexcept
    {
        return (bytes + unit - 1) / unit * unit;
    }
} // namespace

std::expected<FiberStack, FiberError> SystemFiberStackAllocator::allocate(FiberStackConfig config)
{
    Require(config.usableBytes != 0);
    switch (_placement)
    {
        case StackPlacement::Isoline: return reserve(roundUp(config.usableBytes, _memory->pageSize()));
        case StackPlacement::System:
            // The size asked for, so that a pooled stack fits() exactly the requests it was made for; the OS
            // call rounds its reservation up to the allocation granularity (64 KiB on Windows).
            return FiberStack::systemPlaced(config.usableBytes);
    }
    return std::unexpected { FiberError::Unsupported }; // uncovered(exhaustive-switch)
}

std::expected<FiberStack, FiberError> SystemFiberStackAllocator::reserve(uint64_t usableBytes)
{
    auto const reservationBytes = roundUp(FiberGuardBytes + usableBytes, _memory->allocationGranularity());
    auto const reservation = _memory->reserve(reservationBytes);
    if (!reservation)
        return std::unexpected { FiberError::OutOfAddressSpace };
    auto const usable =
        platform::Region { .base = reservation->base + FiberGuardBytes, .bytes = usableBytes };
    if (!_memory->protect(usable, platform::Protection::ReadWrite))
    {
        std::ignore = _memory->release(*reservation);
        return std::unexpected { FiberError::CommitRefused };
    }
    auto shadowStack = std::optional<ShadowStackRegion> {};
    if (_shadowStacks->enforcement() == platform::ShadowStackEnforcement::Enforced)
    {
        // As large as the usable stack (D5), as the kernel sizes a thread's: every frame pushes at least the
        // 8 bytes its return address takes on the shadow stack, and a signal frame lands on it too.
        auto const mapped = _shadowStacks->map(usableBytes);
        if (!mapped)
        {
            std::ignore = _memory->release(*reservation);
            return std::unexpected { FiberError::ShadowStackUnavailable };
        }
        shadowStack = *mapped;
    }
    return FiberStack { *_memory, *_shadowStacks, *reservation, usableBytes, shadowStack };
}

void SystemFiberStackAllocator::release(FiberStack /*stack*/) noexcept
{
    // The stack's destructor, as this returns, gives back what it owns.
}

PooledFiberStackAllocator::~PooledFiberStackAllocator()
{
    for (auto& stack: _pool)
        _upstream->release(std::move(stack));
}

std::expected<FiberStack, FiberError> PooledFiberStackAllocator::allocate(FiberStackConfig config)
{
    // So that release(), which must not throw, never grows the pool.
    _pool.reserve(_config.capacity);
    auto const match = std::ranges::find_if(std::views::reverse(_pool),
                                            [&](FiberStack const& pooled) { return pooled.fits(config); });
    if (match == std::views::reverse(_pool).end())
        return _upstream->allocate(config);
    auto stack = std::move(*match);
    _pool.erase(std::next(match).base());
    auto renewed = stack.renewShadowStack();
    if (!renewed)
    {
        _upstream->release(std::move(stack));
        return std::unexpected { renewed.error() };
    }
    return stack;
}

void PooledFiberStackAllocator::release(FiberStack stack) noexcept
{
    if (_pool.size() >= _config.capacity || _pool.size() >= _pool.capacity())
    {
        _upstream->release(std::move(stack));
        return;
    }
    if (_pool.size() >= _config.residentLimit && stack.placement() == StackPlacement::Isoline
        && !stack.decommit())
    {
        _upstream->release(std::move(stack));
        return;
    }
    _pool.push_back(std::move(stack));
}

std::expected<FiberStack, FiberError> BudgetedFiberStackAllocator::allocate(FiberStackConfig config)
{
    if (_chargePerStack > _budgetBytes - _charged)
        return std::unexpected { FiberError::BudgetSpent };
    _charged += _chargePerStack;
    auto stack = _upstream->allocate(config);
    if (!stack)
        _charged -= _chargePerStack;
    return stack;
}

void BudgetedFiberStackAllocator::release(FiberStack stack) noexcept
{
    // Only a stack it handed out; what can be checked is that one stack's charge is held.
    ISOLINE_PRECONDITION(_charged >= _chargePerStack);
    _charged -= _chargePerStack;
    _upstream->release(std::move(stack));
}

} // namespace isoline::fiber
