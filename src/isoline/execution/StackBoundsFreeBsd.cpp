// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds on FreeBSD: the calling thread's stack as pthread_attr_get_np reports it (<pthread_np.h>,
// into attributes pthread_attr_init made), its guard kept out; Unavailable where the query fails.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>

#include <pthread.h>
#include <pthread_np.h>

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
        auto attributes = pthread_attr_t {};
        if (::pthread_attr_init(&attributes) != 0)
            return std::unexpected { StackBoundsError::Unavailable };
        void* lowest = nullptr;
        auto bytes = std::size_t { 0 };
        auto guard = std::size_t { 0 };
        auto const described = ::pthread_attr_get_np(::pthread_self(), &attributes) == 0
                               && ::pthread_attr_getstack(&attributes, &lowest, &bytes) == 0
                               && ::pthread_attr_getguardsize(&attributes, &guard) == 0;
        ::pthread_attr_destroy(&attributes);
        if (!described)
            return std::unexpected { StackBoundsError::Unavailable };
        return ReportedStack { .lowest = reinterpret_cast<std::uintptr_t>(lowest),
                               .bytes = bytes,
                               .guard = guard };
    }
} // namespace

std::expected<std::uintptr_t, StackBoundsError> ThreadStackBounds::lowestUsableAddress() const noexcept
{
    return reportedStack().transform([](ReportedStack const& stack) { return stack.lowest + stack.guard; });
}

std::optional<std::uintptr_t> ThreadStackBounds::highestAddress() const noexcept
{
    auto const stack = reportedStack();
    if (!stack)
        return std::nullopt;
    return stack->lowest + stack->bytes;
}

bool detail::onMainThread() noexcept
{
    return ::pthread_main_np() == 1;
}

std::optional<std::uintptr_t> ThreadStackBounds::settle(std::uintptr_t /*address*/,
                                                        std::uintptr_t /*lowest*/) const noexcept
{
    // The main thread's is not settled here: whether stack it has used survives a lowered RLIMIT_STACK is
    // not established for this system, as it is for Linux. Every other thread's stack is a mapping of its own
    // that no limit changes: settled, all of it.
    if (threadKey() == detail::MainThreadKey)
        return std::nullopt;
    return std::uintptr_t { 0 };
}

} // namespace isoline::execution
