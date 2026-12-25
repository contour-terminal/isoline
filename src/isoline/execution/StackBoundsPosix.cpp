// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds on Linux: the calling thread's stack as pthread_getattr_np reports it, its guard kept
// out; and the main thread's stack settled by using it, so that a lowered limit takes none of it away.
// Of the main thread's stack, musl only reports how far it has grown, so there the limit says how far it may.

#include <sys/auxv.h>
#include <sys/syscall.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <optional>
#include <ranges>

#include <pthread.h>
#include <unistd.h>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/StackBoundsThread.hpp>

namespace isoline::execution
{

namespace
{
    /// The calling thread's stack as the system reports it.
    struct ReportedStack
    {
        /// Its lowest address, the guard's included where the C library counts it.
        std::uintptr_t lowest = 0;
        std::size_t bytes = 0; ///< Its size.
        std::size_t guard = 0; ///< Its guard's.
    };

    [[nodiscard]] std::expected<ReportedStack, StackBoundsError> reportedStack() noexcept
    {
        // glibc reads the main thread's stack from /proc/self/maps: a sandbox without /proc fails the query.
        auto attributes = pthread_attr_t {};
        if (::pthread_getattr_np(::pthread_self(), &attributes) != 0)
            return std::unexpected { StackBoundsError::Unavailable }; // uncovered(stack-query-refused)
        void* lowest = nullptr;
        auto bytes = std::size_t { 0 };
        auto guard = std::size_t { 0 };
        auto const described = ::pthread_attr_getstack(&attributes, &lowest, &bytes) == 0
                               && ::pthread_attr_getguardsize(&attributes, &guard) == 0;
        ::pthread_attr_destroy(&attributes);
        if (!described)
            return std::unexpected { StackBoundsError::Unavailable }; // uncovered(stack-query-refused)
        return ReportedStack { .lowest = reinterpret_cast<std::uintptr_t>(lowest),
                               .bytes = bytes,
                               .guard = guard };
    }
} // namespace

std::optional<std::uintptr_t> detail::mainStackTop() noexcept
{
    // The kernel puts the program's path at the very top, and nothing but a null pointer above it.
    auto const path = static_cast<std::uintptr_t>(::getauxval(AT_EXECFN));
    if (path == 0)
        return std::nullopt; // uncovered(stack-query-refused)
    auto const end = path + std::strlen(std::bit_cast<char const*>(path)) + 1;
    auto const page = static_cast<std::uintptr_t>(::getpagesize());
    return (end + page - 1) / page * page;
}

std::expected<std::uintptr_t, StackBoundsError> ThreadStackBounds::lowestUsableAddress() const noexcept
{
#ifndef __GLIBC__
    if (threadKey() == detail::MainThreadKey)
    {
        auto const top = detail::mainStackTop();
        auto const limit = answerKey();
        if (!top || !limit)
            return std::unexpected { StackBoundsError::Unavailable };
        return detail::mainStackLowest(*top, *limit);
    }
#endif
    return reportedStack().transform([](ReportedStack const& stack) {
        // The reported stack excludes the guard already on glibc; keeping one more guard's bytes out costs a
        // page and holds wherever a C library counts it in.
        return stack.lowest + stack.guard;
    });
}

std::optional<std::uintptr_t> ThreadStackBounds::highestAddress() const noexcept
{
    auto const stack = reportedStack();
    if (!stack)
        return std::nullopt; // uncovered(stack-query-refused)
    return stack->lowest + stack->bytes;
}

bool detail::onMainThread() noexcept
{
    return static_cast<pid_t>(::syscall(SYS_gettid)) == ::getpid();
}

namespace
{
    /// How much of the stack useStackDownTo() takes at a time, one byte of it written: little enough that a
    /// memory checker does not take the step for a switch of stacks.
    constexpr auto SettleStepBytes = std::size_t { 64 } * 1024;

    /// What settle() keeps free above the stack's lowest usable address: the step that passes the address,
    /// and the frames of the calls.
    constexpr auto SettleMarginBytes = std::uintptr_t { 2 } * SettleStepBytes;

    /// Moves the stack pointer down past @p address and writes there, a step at a time, so that the kernel
    /// grows the main thread's stack to it. The stack pointer itself moves, as kernels before Linux 4.20 grow
    /// the stack for no access far below it. Out of line: what it takes is given back when it returns.
    [[gnu::noinline]] void useStackDownTo(std::uintptr_t address) noexcept
    {
        auto const here = currentStackAddress();
        auto const steps = here > address ? ((here - address) / SettleStepBytes) + 1 : 0;
        for ([[maybe_unused]] auto const step: std::views::iota(std::uintptr_t { 0 }, steps))
        {
            auto volatile* const lowest = static_cast<std::byte*>(__builtin_alloca(SettleStepBytes));
            *lowest = std::byte { 0 };
        }
    }
} // namespace

std::optional<std::uintptr_t> ThreadStackBounds::settle(std::uintptr_t address,
                                                        std::uintptr_t lowest) const noexcept
{
    // Every other thread's stack is a mapping of its own that no limit changes: settled, all of it.
    if (threadKey() != detail::MainThreadKey)
        return std::uintptr_t { 0 };
    if (address < lowest + SettleMarginBytes)
        return std::nullopt;
    // The kernel checks RLIMIT_STACK when it grows the stack, and never takes back what it has grown.
    useStackDownTo(address);
    return address;
}

} // namespace isoline::execution
