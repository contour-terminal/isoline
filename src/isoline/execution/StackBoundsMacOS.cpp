// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds on macOS: the calling thread's stack top and size as pthread reports them, one page kept
// out for the guard below it.

#include <cstdint>
#include <expected>
#include <optional>

#include <pthread.h>
#include <unistd.h>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/StackBoundsThread.hpp>

namespace isoline::execution
{

std::expected<std::uintptr_t, StackBoundsError> ThreadStackBounds::lowestUsableAddress() const noexcept
{
    auto const self = ::pthread_self();
    auto const top = reinterpret_cast<std::uintptr_t>(::pthread_get_stackaddr_np(self));
    auto const bytes = static_cast<std::uintptr_t>(::pthread_get_stacksize_np(self));
    return top - bytes + static_cast<std::uintptr_t>(::getpagesize());
}

std::optional<std::uintptr_t> ThreadStackBounds::highestAddress() const noexcept
{
    return reinterpret_cast<std::uintptr_t>(::pthread_get_stackaddr_np(::pthread_self()));
}

bool detail::onMainThread() noexcept
{
    return ::pthread_main_np() == 1;
}

std::optional<std::uintptr_t> ThreadStackBounds::settle(std::uintptr_t /*address*/,
                                                        std::uintptr_t /*lowest*/) const noexcept
{
    // Every thread's stack is settled, all of it. The main thread's is mapped whole when the process starts,
    // and pthread_get_stacksize_np() keeps answering that size whatever RLIMIT_STACK becomes, so every entry
    // is granted it anyway. A lowered limit takes none of it away: setrlimit() (xnu's dosetrlimit(), alike
    // from xnu-8020, macOS 12, to xnu-12377, macOS 26) computes the bytes to protect as the old limit less
    // itself, none. StackBounds.theMainThreadsStackSurvivesALoweredLimit uses it, so that a kernel that
    // begins to is found.
    return std::uintptr_t { 0 };
}

} // namespace isoline::execution
