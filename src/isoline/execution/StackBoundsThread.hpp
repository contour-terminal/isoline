// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the POSIX rows of ThreadStackBounds share: the main thread's key, and the platform's test for it.

#include <cstdint>

namespace isoline::execution::detail
{

/// ThreadStackBounds::threadKey() of the process' main thread, the one whose stack follows RLIMIT_STACK;
/// every other thread's key is larger.
inline constexpr auto MainThreadKey = std::uintptr_t { 1 };

/// Whether the calling thread is the process' main thread. CMake-selected with the platform's stack query.
/// @return True on the main thread.
[[nodiscard]] bool onMainThread() noexcept;

} // namespace isoline::execution::detail
