// SPDX-License-Identifier: Apache-2.0
// ThreadStackBounds' keys on POSIX systems. The thread's: a number no other thread of the process has had,
// kept in a pthread key's slot (pthread_self() is reused by a later thread, as its stack is). The answer's:
// RLIMIT_STACK's soft limit, which the main thread's stack extends to, so that a changed limit (setrlimit)
// asks again; none where the limit cannot be read.

#include <sys/resource.h>

#include <atomic>
#include <bit>
#include <cstdint>
#include <optional>

#include <pthread.h>

#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/StackBoundsThread.hpp>

namespace isoline::execution
{

namespace
{
    /// The slot every thread's key is kept in, made by the first that asks and kept for the process.
    /// @return The slot; or none where the process has no pthread key left.
    [[nodiscard]] std::optional<pthread_key_t> keySlot() noexcept
    {
        static auto const slot = []() noexcept -> std::optional<pthread_key_t> {
            auto made = pthread_key_t {};
            if (::pthread_key_create(&made, nullptr) != 0)
                return std::nullopt; // uncovered(thread-key-refused)
            return made;
        }();
        return slot;
    }

    /// The next thread's key: the main thread's is fixed.
    [[nodiscard]] std::uintptr_t nextThreadKey() noexcept
    {
        static constinit auto next = std::atomic<std::uintptr_t> { detail::MainThreadKey + 1 };
        return next.fetch_add(1, std::memory_order_relaxed);
    }
} // namespace

std::optional<uint64_t> ThreadStackBounds::threadKey() const noexcept
{
    auto const slot = keySlot();
    if (!slot)
        return std::nullopt; // uncovered(thread-key-refused)
    if (auto const* const kept = ::pthread_getspecific(*slot); kept != nullptr)
        return std::bit_cast<std::uintptr_t>(kept);
    auto const key = detail::onMainThread() ? detail::MainThreadKey : nextThreadKey();
    if (::pthread_setspecific(*slot, std::bit_cast<void const*>(key)) != 0)
        return std::nullopt; // uncovered(thread-key-refused)
    return key;
}

std::optional<uint64_t> ThreadStackBounds::threadKeySlot() const noexcept
{
    return keySlot().transform([](pthread_key_t slot) { return uint64_t { slot }; });
}

std::optional<uint64_t> ThreadStackBounds::answerKey() const noexcept
{
    auto limit = rlimit {};
    if (::getrlimit(RLIMIT_STACK, &limit) != 0)
        return std::nullopt; // uncovered(stack-limit-refused)
    return static_cast<uint64_t>(limit.rlim_cur);
}

} // namespace isoline::execution
