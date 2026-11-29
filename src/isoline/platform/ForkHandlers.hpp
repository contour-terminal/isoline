// SPDX-License-Identifier: Apache-2.0
#pragma once

// What runs in the child of a fork(): the one thread that forked is the child's only thread, so state other
// threads were in the middle of (a fault inside the fault handler's entry, say) must be reset there. POSIX
// registers it with pthread_atfork (ForkHandlersPosix.cpp); Windows has no fork, so nothing runs
// (ForkHandlersNone.cpp).

#include <expected>

namespace isoline::platform
{

/// A function the child of every later fork() runs, before fork() returns in it: async-signal-safe.
using ForkChildHandler = void (*)() noexcept;

/// Runs @p handler in the child of every fork() from now on.
/// @param handler The function (not null).
/// @return Nothing; or the system's error number when it refused (ENOMEM).
[[nodiscard]] std::expected<void, int> runInForkChildren(ForkChildHandler handler) noexcept;

} // namespace isoline::platform
