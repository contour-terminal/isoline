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
