// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds on Windows: the calling thread's reservation as GetCurrentThreadStackLimits reports it,
// its lowest pages kept out for the guard page and the stack-overflow guarantee.

#include <cstdint>
#include <expected>
#include <optional>

#include <windows.h>

#include <isoline/execution/StackBounds.hpp>

namespace isoline::execution
{

namespace
{
    /// What the bottom of a Windows thread stack keeps from the thread: the page that never commits, the
    /// guard page above it and the guarantee the stack-overflow exception runs on (SetThreadStackGuarantee),
    /// each a few pages; 64 KiB covers them on every Windows.
    constexpr auto ReservationGuardBytes = std::uintptr_t { 64 } * 1024;

    /// The low end of the calling thread's reservation (a fiber's, while one runs): read from the thread's
    /// own block, without a system call.
    [[nodiscard]] std::uintptr_t reservationLowEnd() noexcept
    {
        auto low = ULONG_PTR {};
        auto high = ULONG_PTR {};
        ::GetCurrentThreadStackLimits(&low, &high);
        return static_cast<std::uintptr_t>(low);
    }
} // namespace

std::expected<std::uintptr_t, StackBoundsError> ThreadStackBounds::lowestUsableAddress() const noexcept
{
    return reservationLowEnd() + ReservationGuardBytes;
}

std::optional<std::uintptr_t> ThreadStackBounds::highestAddress() const noexcept
{
    auto low = ULONG_PTR {};
    auto high = ULONG_PTR {};
    ::GetCurrentThreadStackLimits(&low, &high);
    return static_cast<std::uintptr_t>(high);
}

std::optional<uint64_t> ThreadStackBounds::threadKey() const noexcept
{
    // The answer is this address and a constant: a later thread whose reservation starts here has the same.
    return reservationLowEnd();
}

std::optional<uint64_t> ThreadStackBounds::threadKeySlot() const noexcept
{
    return std::nullopt; // It reads the thread's own block, no slot.
}

std::optional<uint64_t> ThreadStackBounds::answerKey() const noexcept
{
    // A thread's reservation is made once, at its creation: every answer holds for its stack.
    return uint64_t { 0 };
}

std::optional<std::uintptr_t> ThreadStackBounds::settle(std::uintptr_t /*address*/,
                                                        std::uintptr_t /*lowest*/) const noexcept
{
    return std::uintptr_t { 0 }; // Settled, all of it: nothing takes a part of a reservation away.
}

} // namespace isoline::execution
