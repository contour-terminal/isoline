// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the POSIX rows of ThreadStackBounds share: the main thread's key, and the platform's test for it.

#include <algorithm>
#include <cstdint>
#include <optional>

namespace isoline::execution::detail
{

/// ThreadStackBounds::threadKey() of the process' main thread, the one whose stack follows RLIMIT_STACK;
/// every other thread's key is larger.
inline constexpr auto MainThreadKey = std::uintptr_t { 1 };

/// Whether the calling thread is the process' main thread. CMake-selected with the platform's stack query.
/// @return True on the main thread.
[[nodiscard]] bool onMainThread() noexcept;

/// The most that mainStackLowest() takes the main thread's stack for. Linux keeps at least 128 MiB below its
/// top free of mappings, whatever the limit was when the program started; a limit raised later, or none,
/// promises no more.
inline constexpr auto MostMainStackBytes = std::uintptr_t { 64 } * 1024 * 1024;

/// How far down the main thread's stack may grow on Linux, for a C library that only reports how far it has
/// grown (musl).
/// @param top The address behind the stack's highest byte.
/// @param limitBytes RLIMIT_STACK's soft limit.
/// @return Its lowest usable address.
[[nodiscard]] constexpr std::uintptr_t mainStackLowest(std::uintptr_t top, uint64_t limitBytes) noexcept
{
    return top - std::min(static_cast<std::uintptr_t>(limitBytes), MostMainStackBytes);
}

#ifdef __linux__
/// @return The address behind the highest byte of the main thread's stack, as the kernel laid it out for the
///         program; or none, if the kernel does not say.
[[nodiscard]] std::optional<std::uintptr_t> mainStackTop() noexcept;
#endif

} // namespace isoline::execution::detail
