// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>

/// A thread of a chosen stack size, for tests that bound how deep the engine nests on the host stack: host
/// re-entries nest an invocation each, and must fit a small thread. The spec harness runs a script's threads
/// on it too (tests/spec/ScriptRunner.cpp), so that each holds the build's nesting bound. The platform's half
/// is CMake-selected (SmallStackThreadPosix.cpp, SmallStackThreadWindows.cpp), in the
/// isoline_small_stack_thread library. Tests only.
namespace isoline::runtime::testing
{

/// Why a SmallStackThread could not run.
enum class SmallStackError : uint8_t
{
    Unavailable, ///< The platform refused a thread of the size (too small for it, or out of resources).
};

/// The stack a test thread gets on this build: its flavour's host-stack row (src/isoline/CMakeLists.txt,
/// isolineNestingRows), which holds StoreLimits::maxNestedInvocations nestings of the engine that takes the
/// most (runtime::nestedInvocationBytes(), measured per flavour), with a margin. 512 KiB on a release build,
/// where the dispatch files' frames are bounded.
inline constexpr auto SmallStackBytes = std::size_t { ISOLINE_SMALL_STACK_BYTES };

/// @p bytes rounded up to whole pages of @p pageBytes: macOS's pthread_attr_setstacksize refuses a size that
/// is not a multiple of the page size (EINVAL; 16 KiB pages on arm64), where Linux and FreeBSD round it
/// themselves.
/// @param bytes The stack a caller asks for.
/// @param pageBytes The page size; 0 when the system names none.
/// @return The least multiple of @p pageBytes at or above @p bytes; @p bytes when there is no page size.
[[nodiscard]] constexpr std::size_t wholePages(std::size_t bytes, std::size_t pageBytes) noexcept
{
    if (pageBytes == 0)
        return bytes;
    return (bytes + pageBytes - 1) / pageBytes * pageBytes;
}

/// Runs @p work on a new thread of @p stackBytes of stack, and returns once it is done: the thread is joined
/// before this returns. @p work must end by itself (a finite guest, a bounded budget).
/// @param stackBytes The thread's stack size, at the least: a platform may round it up to whole pages, as
/// macOS
///                   requires.
/// @param work What it runs.
/// @return Nothing once @p work ran, or why no thread could run it.
[[nodiscard]] std::expected<void, SmallStackError> runOnSmallStack(std::size_t stackBytes,
                                                                   std::function<void()> const& work);

} // namespace isoline::runtime::testing
