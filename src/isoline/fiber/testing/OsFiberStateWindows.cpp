// SPDX-License-Identifier: Apache-2.0
// Windows' view of the calling execution: the current fiber's stack bounds and whether the thread is a fiber.
#include <cstdint>
#include <optional>

#include <windows.h>

#include <isoline/fiber/testing/OsFiberState.hpp>

namespace isoline::fiber::testing
{

std::optional<StackRange> osCurrentStackRange() noexcept
{
    auto low = ULONG_PTR {};
    auto high = ULONG_PTR {};
    ::GetCurrentThreadStackLimits(&low, &high);
    return StackRange { .low = static_cast<std::uintptr_t>(low), .high = static_cast<std::uintptr_t>(high) };
}

std::optional<ThreadFiberState> osThreadFiberState() noexcept
{
    return ::IsThreadAFiber() != FALSE ? ThreadFiberState::Fiber : ThreadFiberState::Thread;
}

} // namespace isoline::fiber::testing
