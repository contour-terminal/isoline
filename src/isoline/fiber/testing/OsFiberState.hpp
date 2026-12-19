// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the OS knows of the calling execution's fiber, for the fiber tests of a backend whose fibers are the
// OS's (WindowsFiber): OsFiberStateWindows.cpp on Windows, OsFiberStateNone.cpp elsewhere, where the OS knows
// none. Test support, linked into no shipped binary.

#include <cstdint>
#include <optional>

namespace isoline::fiber::testing
{

/// The bounds of a stack.
struct StackRange
{
    std::uintptr_t low = 0;  ///< Its lowest address.
    std::uintptr_t high = 0; ///< One past its highest.
};

/// What the OS takes the calling thread's execution for.
enum class ThreadFiberState : uint8_t
{
    Thread, ///< A thread, which is no fiber.
    Fiber,  ///< One of the OS's fibers (a thread converted to one, or a fiber it made).
};

/// The bounds of the stack the caller runs on, as the OS reports them (Windows' GetCurrentThreadStackLimits,
/// which follows the current fiber).
/// @return Them; none where the OS reports no fiber's.
[[nodiscard]] std::optional<StackRange> osCurrentStackRange() noexcept;

/// What the OS takes the calling thread's execution for (Windows' IsThreadAFiber).
/// @return It; none where the OS has no fibers.
[[nodiscard]] std::optional<ThreadFiberState> osThreadFiberState() noexcept;

} // namespace isoline::fiber::testing
