// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds on Linux: the calling thread's stack as pthread_getattr_np reports it, its guard kept
// out, remembered per thread while the stack's soft limit holds.

#include <sys/resource.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>

#include <pthread.h>

#include <isoline/execution/StackBounds.hpp>

namespace isoline::execution
{

namespace
{

    /// The calling thread's stack as the system reports it now.
    std::expected<std::uintptr_t, StackBoundsError> queryLowestUsableAddress() noexcept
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
        // The reported stack excludes the guard already on glibc; keeping one more guard's bytes out costs a
        // page and holds wherever a C library counts it in.
        return reinterpret_cast<std::uintptr_t>(lowest) + guard;
    }

    /// What the calling thread last learned of its stack, and the RLIMIT_STACK soft limit it learned it
    /// under.
    struct KnownStack
    {
        rlim_t softLimit = 0;      ///< The limit at the query.
        std::uintptr_t lowest = 0; ///< Its answer.
    };

    /// The calling thread's answer, kept for the next outermost entry: the main thread's query reads and
    /// parses /proc/self/maps, some 100'000 instructions an entry, where the entry itself takes about a
    /// thousand. A thread's stack does not move for its life; the main thread's extent is the soft limit,
    /// capped by the mapping below the stack, so the answer holds while the limit does: the kernel places
    /// mappings below the limit's extent as it was at exec, and while the limit is unchanged glibc's cap is
    /// too. A changed limit (setrlimit) queries again. A refusal is never kept, so a sandbox that refuses is
    /// asked again.
    thread_local constinit auto knownStack = std::optional<KnownStack> {};

} // namespace

std::expected<std::uintptr_t, StackBoundsError> ThreadStackBounds::lowestUsableAddress() const noexcept
{
    auto limit = rlimit {};
    if (::getrlimit(RLIMIT_STACK, &limit) != 0)
        return queryLowestUsableAddress(); // uncovered(stack-limit-refused)
    if (knownStack && knownStack->softLimit == limit.rlim_cur)
        return knownStack->lowest;
    auto const lowest = queryLowestUsableAddress();
    if (lowest)
        knownStack = KnownStack { .softLimit = limit.rlim_cur, .lowest = *lowest };
    return lowest;
}

} // namespace isoline::execution
